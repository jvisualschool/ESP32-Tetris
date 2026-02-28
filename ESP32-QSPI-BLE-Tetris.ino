/* ============================================================================
 *  ESP32-S3 Retro Tetris  v2
 *  Display  : AXS15231B QSPI, 320×480 portrait, RGB565
 *  Input    : IINE L1161 BLE HID gamepad
 *  Engine   : 0xjmux/tetris (MIT), adapted for 10×20 board
 *
 *  Controls:
 *    D-pad Left/Right   – move
 *    D-pad Down         – soft drop
 *    D-pad Up  / A btn  – rotate
 *    Any key (splash)   – start game
 *    B btn (game over)  – restart
 * ============================================================================
 */

#include <Arduino.h>
#include <lvgl.h>
#include <BLEDevice.h>
#include <BLEUtils.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>

#include "display.h"
#include "esp_bsp.h"
#include "lv_port.h"

extern "C" {
#include "tetris.h"
}

/* ── Display: portrait 320×480, no rotation ───────────────────────────────── */
#define LVGL_PORT_ROTATION_DEGREE 0

/* ── Tetris board layout ───────────────────────────────────────────────────── */
#define CELL_SIZE  24
#define BOARD_X    0
#define BOARD_Y    0
#define BOARD_W    (TETRIS_COLS * CELL_SIZE)                    /* 240 px */
#define BOARD_H    (TETRIS_ROWS * CELL_SIZE)                    /* 480 px */
#define SIDEBAR_X  BOARD_W
#define SIDEBAR_W  (EXAMPLE_LCD_QSPI_H_RES - BOARD_W)          /*  80 px */

/* ── HID report indices (IINE L1161) ──────────────────────────────────────── */
#define GP_LX_IDX    1
#define GP_LY_IDX    3
#define GP_HAT_IDX  12
#define GP_BTN_IDX  13
#define GP_BTN2_IDX 14

#define HAT_NEUTRAL 0
#define HAT_N  1
#define HAT_E  3
#define HAT_S  5
#define HAT_W  7
#define BTN_A  0x01
#define BTN_B  0x02

/* ── Piece colors ──────────────────────────────────────────────────────────── */
static const lv_color_t PIECE_COLORS[7] = {
    LV_COLOR_MAKE(0x00, 0xE0, 0x00),  /* S – green  */
    LV_COLOR_MAKE(0xFF, 0x28, 0x28),  /* Z – red    */
    LV_COLOR_MAKE(0xAA, 0x00, 0xFF),  /* T – purple */
    LV_COLOR_MAKE(0xFF, 0x88, 0x00),  /* L – orange */
    LV_COLOR_MAKE(0x00, 0x55, 0xFF),  /* J – blue   */
    LV_COLOR_MAKE(0xFF, 0xDD, 0x00),  /* SQ– yellow */
    LV_COLOR_MAKE(0x00, 0xEE, 0xFF),  /* I – cyan   */
};
static const lv_color_t BG_CELL  = LV_COLOR_MAKE(0x18, 0x18, 0x18);
static const lv_color_t BG_BOARD = LV_COLOR_MAKE(0x0A, 0x0A, 0x0A);

/* ── App state ─────────────────────────────────────────────────────────────── */
enum AppState { STATE_SPLASH, STATE_PLAYING };
static AppState app_state = STATE_SPLASH;

/* ── Game state ────────────────────────────────────────────────────────────── */
static TetrisGame *tg          = nullptr;
static bool        game_running = false;

/* ── Line clear animation ──────────────────────────────────────────────────── */
static bool            line_clearing  = false;
static uint8_t         clr_rows[4]    = {};
static uint8_t         clr_count      = 0;
static uint32_t        clr_start_ms   = 0;
static enum piece_type clr_piece_type = S_PIECE;
static const uint32_t  CLR_ANIM_MS    = 400;

/* ── Input state ───────────────────────────────────────────────────────────── */
struct GPState {
    volatile uint8_t hat   = HAT_NEUTRAL;
    volatile uint8_t btns  = 0;
    volatile bool    fresh = false;
};
static GPState gp;

static uint8_t          prev_hat       = HAT_NEUTRAL;
static uint8_t          prev_btns      = 0;
static enum player_move held_dir       = T_NONE;
static uint32_t         move_repeat_at = 0;
static const uint32_t REPEAT_FIRST_MS  = 200;
static const uint32_t REPEAT_RATE_MS   =  80;

/* ── LVGL handles ──────────────────────────────────────────────────────────── */
static lv_obj_t *splash_screen     = nullptr;
static lv_obj_t *game_screen       = nullptr;

/* splash */
static lv_obj_t *splash_ble_lbl    = nullptr;
static lv_obj_t *splash_start_lbl  = nullptr;

/* game board */
static lv_obj_t *board_cells[TETRIS_ROWS][TETRIS_COLS];
static lv_obj_t *score_label       = nullptr;
static lv_obj_t *level_label       = nullptr;
static lv_obj_t *lines_label       = nullptr;
static lv_obj_t *ble_label         = nullptr;
static lv_obj_t *gameover_obj      = nullptr;

/* ── BLE state ─────────────────────────────────────────────────────────────── */
static BLEAdvertisedDevice *targetDevice = nullptr;
static BLEClient           *pClient      = nullptr;
static bool doConnect      = false;
static bool connected      = false;
static bool scanning       = false;
static uint32_t lastReconnect  = 0;
static bool prev_connected     = false;

/* ════════════════════════════════════════════════════════════════════════════
 *  BLE Callbacks
 * ════════════════════════════════════════════════════════════════════════════ */

void notifyCallback(BLERemoteCharacteristic *, uint8_t *pData,
                    size_t length, bool) {
    if (length < 15) return;

    uint8_t cur_hat  = pData[GP_HAT_IDX] & 0x0F;
    uint8_t cur_btns = pData[GP_BTN_IDX];

    /* 값이 바뀔 때만 fresh=true — 릴리즈(hat=0) 포함해서 정확히 감지 */
    if (cur_hat != gp.hat || cur_btns != gp.btns) {
        gp.hat   = cur_hat;
        gp.btns  = cur_btns;
        gp.fresh = true;
    }
}

static bool enableCCCD(BLERemoteCharacteristic *pChar) {
    BLERemoteDescriptor *pDesc = pChar->getDescriptor(BLEUUID((uint16_t)0x2902));
    if (!pDesc) return false;
    uint8_t on[] = {0x01, 0x00};
    pDesc->writeValue(on, 2, true);
    return true;
}

class ClientCallbacks : public BLEClientCallbacks {
    void onConnect(BLEClient *) override    { Serial.println("[BLE] Connected"); }
    void onDisconnect(BLEClient *) override { Serial.println("[BLE] Disconnected"); connected = false; }
};

class AdvertisedDeviceCallbacks : public BLEAdvertisedDeviceCallbacks {
    void onResult(BLEAdvertisedDevice dev) override {
        if (!dev.haveName()) return;
        if (dev.getName() == "Xbox Wireless Controller") {
            Serial.printf("[BLE] Found (RSSI %d)\n", dev.getRSSI());
            BLEDevice::getScan()->stop();
            scanning = false;
            if (targetDevice) delete targetDevice;
            targetDevice = new BLEAdvertisedDevice(dev);
            doConnect = true;
        }
    }
};

static void connectToServer() {
    Serial.println("[BLE] Connecting...");
    BLESecurity *pSec = new BLESecurity();
    pSec->setAuthenticationMode(ESP_LE_AUTH_BOND);
    pSec->setCapability(ESP_IO_CAP_NONE);
    pSec->setInitEncryptionKey(ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK);
    pSec->setRespEncryptionKey(ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK);

    pClient = BLEDevice::createClient();
    pClient->setClientCallbacks(new ClientCallbacks());
    if (!pClient->connect(targetDevice)) {
        Serial.println("[BLE] FAILED");
        connected = false; delete pSec; return;
    }
    connected = true;
    delay(1000);

    BLERemoteService *pSvc = pClient->getService(BLEUUID((uint16_t)0x1812));
    if (!pSvc) { Serial.println("[BLE] HID service not found"); delete pSec; return; }

    auto *chars = pSvc->getCharacteristics();
    if (chars) {
        int n = 0;
        for (auto &pair : *chars) {
            BLERemoteCharacteristic *c = pair.second;
            if (c->canNotify()) {
                c->registerForNotify(notifyCallback);
                delay(100);
                enableCCCD(c);
                n++;
            }
        }
        Serial.printf("[BLE] Subscribed to %d char(s)\n", n);
    }
    delete pSec;
}

static void startBLEScan() {
    if (scanning) return;
    scanning = true;
    BLEScan *pScan = BLEDevice::getScan();
    pScan->clearResults();
    pScan->start(10, false);
    Serial.println("[BLE] Scanning...");
}

static void processBLE() {
    if (doConnect) { doConnect = false; connectToServer(); return; }
    if (!connected && !doConnect && !scanning) {
        if (millis() - lastReconnect > 5000) {
            lastReconnect = millis();
            startBLEScan();
        }
    }
}

/* ════════════════════════════════════════════════════════════════════════════
 *  Tetris input  (change-detect + auto-repeat)
 * ════════════════════════════════════════════════════════════════════════════ */

static enum player_move poll_tetris_move() {
    /* gp.fresh=true 는 컨트롤러 상태가 바뀌었을 때만 — 같은 값 반복 전송 무시 */
    if (!gp.fresh) {
        /* 방향 유지 중 → 타이머 auto-repeat */
        if (held_dir != T_NONE && millis() >= move_repeat_at) {
            move_repeat_at = millis() + REPEAT_RATE_MS;
            return held_dir;
        }
        return T_NONE;
    }
    gp.fresh = false;

    uint8_t hat  = gp.hat;
    uint8_t btns = gp.btns;

    /* 회전: A·B 버튼 또는 ↑ 상승 에지만 (repeat 없음) */
    bool rot_now  = ((btns & (BTN_A | BTN_B)) != 0);
    bool rot_prev = ((prev_btns & (BTN_A | BTN_B)) != 0);
    bool up_now   = (hat == HAT_N);
    if ((rot_now && !rot_prev) || (up_now && prev_hat != HAT_N)) {
        prev_hat = hat; prev_btns = btns;
        held_dir = T_NONE;
        move_repeat_at = 0;
        return T_UP;
    }

    /* 방향 이동 */
    enum player_move new_dir = T_NONE;
    if      (hat == HAT_W) new_dir = T_LEFT;
    else if (hat == HAT_E) new_dir = T_RIGHT;
    else if (hat == HAT_S) new_dir = T_DOWN;

    prev_hat = hat; prev_btns = btns;

    if (new_dir != held_dir) {
        held_dir = new_dir;
        if (new_dir != T_NONE) {
            move_repeat_at = millis() + REPEAT_FIRST_MS;
            return new_dir;          /* 방향 전환 시 즉시 1회 */
        }
        move_repeat_at = 0;          /* hat=0 → 릴리즈 감지, repeat 중단 */
    }

    /* 같은 방향 유지 → auto-repeat */
    if (held_dir != T_NONE && millis() >= move_repeat_at) {
        move_repeat_at = millis() + REPEAT_RATE_MS;
        return held_dir;
    }
    return T_NONE;
}

/* ════════════════════════════════════════════════════════════════════════════
 *  Splash screen
 * ════════════════════════════════════════════════════════════════════════════ */

/* 테트로미노 블록 하나 그리기 (splash 장식용) */
static lv_obj_t *make_block(lv_obj_t *par, int x, int y, int sz, lv_color_t col) {
    lv_obj_t *b = lv_obj_create(par);
    lv_obj_set_size(b, sz - 1, sz - 1);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_bg_color(b, col, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_border_opa(b, LV_OPA_0, 0);
    lv_obj_set_style_radius(b, 3, 0);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    return b;
}

static void create_splash_ui(lv_obj_t *scr) {
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), 0);

    const int BS = 18;  /* block size for deco pieces */
    const int cx = EXAMPLE_LCD_QSPI_H_RES / 2;

    /* ── 장식 블록: I · T · S · Z · SQ pieces ── */
    /* I piece (cyan, horizontal) */
    int ix = cx - 2 * BS;
    for (int i = 0; i < 4; i++)
        make_block(scr, ix + i * BS, 40, BS, PIECE_COLORS[6]);

    /* T piece (purple) — stem 아래쪽, I piece와 겹치지 않도록 y=70 기준 */
    int tx = cx - BS / 2 - BS;
    make_block(scr, tx,        70, BS, PIECE_COLORS[2]);
    make_block(scr, tx + BS,   70, BS, PIECE_COLORS[2]);
    make_block(scr, tx + 2*BS, 70, BS, PIECE_COLORS[2]);
    make_block(scr, tx + BS,   70 + BS, BS, PIECE_COLORS[2]);  /* stem 아래 */

    /* SQ piece (yellow, top-right) */
    int qx = cx + 2 * BS;
    make_block(scr, qx,      40, BS, PIECE_COLORS[5]);
    make_block(scr, qx + BS, 40, BS, PIECE_COLORS[5]);
    make_block(scr, qx,      40 + BS, BS, PIECE_COLORS[5]);
    make_block(scr, qx + BS, 40 + BS, BS, PIECE_COLORS[5]);

    /* S piece (green, bottom-left area) — I piece(x:124-196)와 겹치지 않게 좌측으로 */
    int sx = cx - 5 * BS;
    make_block(scr, sx + BS, 55, BS, PIECE_COLORS[0]);
    make_block(scr, sx + 2*BS, 55, BS, PIECE_COLORS[0]);
    make_block(scr, sx,       55 + BS, BS, PIECE_COLORS[0]);
    make_block(scr, sx + BS,  55 + BS, BS, PIECE_COLORS[0]);

    /* L piece (orange, far right) */
    int lx = cx + 4 * BS;
    make_block(scr, lx,      50, BS, PIECE_COLORS[3]);
    make_block(scr, lx,      50 + BS, BS, PIECE_COLORS[3]);
    make_block(scr, lx,      50 + 2*BS, BS, PIECE_COLORS[3]);
    make_block(scr, lx + BS, 50 + 2*BS, BS, PIECE_COLORS[3]);

    /* ── 구분선 ── */
    lv_obj_t *line = lv_obj_create(scr);
    lv_obj_set_size(line, 260, 2);
    lv_obj_align(line, LV_ALIGN_TOP_MID, 0, 112);
    lv_obj_set_style_bg_color(line, lv_color_hex(0x333333), 0);
    lv_obj_set_style_border_opa(line, LV_OPA_0, 0);
    lv_obj_set_style_radius(line, 0, 0);
    lv_obj_clear_flag(line, LV_OBJ_FLAG_SCROLLABLE);

    /* ── TETRIS 타이틀 ── */
    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "TETRIS");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0x00FFCC), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 122);

    /* 타이틀 글로우 애니메이션 */
    lv_anim_t ag;
    lv_anim_init(&ag);
    lv_anim_set_var(&ag, title);
    lv_anim_set_values(&ag, LV_OPA_COVER, LV_OPA_50);
    lv_anim_set_time(&ag, 1200);
    lv_anim_set_playback_time(&ag, 1200);
    lv_anim_set_repeat_count(&ag, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_exec_cb(&ag, [](void *obj, int32_t v) {
        lv_obj_set_style_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
    });
    lv_anim_start(&ag);

    /* ── 부제목 ── */
    lv_obj_t *sub = lv_label_create(scr);
    lv_label_set_text(sub, "ESP32-S3 Edition");
    lv_obj_set_style_text_font(sub, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(sub, lv_color_hex(0x555555), 0);
    lv_obj_align(sub, LV_ALIGN_TOP_MID, 0, 180);

    /* ── 구분선 2 ── */
    lv_obj_t *line2 = lv_obj_create(scr);
    lv_obj_set_size(line2, 260, 2);
    lv_obj_align(line2, LV_ALIGN_TOP_MID, 0, 208);
    lv_obj_set_style_bg_color(line2, lv_color_hex(0x333333), 0);
    lv_obj_set_style_border_opa(line2, LV_OPA_0, 0);
    lv_obj_set_style_radius(line2, 0, 0);
    lv_obj_clear_flag(line2, LV_OBJ_FLAG_SCROLLABLE);

    /* ── BLE 아이콘 + 상태 ── */
    lv_obj_t *ble_icon = lv_label_create(scr);
    lv_label_set_text(ble_icon, LV_SYMBOL_BLUETOOTH);
    lv_obj_set_style_text_font(ble_icon, &lv_font_montserrat_40, 0);
    lv_obj_set_style_text_color(ble_icon, lv_color_hex(0x4488FF), 0);
    lv_obj_align(ble_icon, LV_ALIGN_TOP_MID, 0, 240);

    /* BLE 아이콘 블링크 */
    lv_anim_t ab;
    lv_anim_init(&ab);
    lv_anim_set_var(&ab, ble_icon);
    lv_anim_set_values(&ab, LV_OPA_COVER, LV_OPA_20);
    lv_anim_set_time(&ab, 700);
    lv_anim_set_playback_time(&ab, 700);
    lv_anim_set_repeat_count(&ab, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_exec_cb(&ab, [](void *obj, int32_t v) {
        lv_obj_set_style_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
    });
    lv_anim_start(&ab);

    splash_ble_lbl = lv_label_create(scr);
    lv_label_set_text(splash_ble_lbl, "Scanning for gamepad...");
    lv_obj_set_style_text_font(splash_ble_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(splash_ble_lbl, lv_color_hex(0x888888), 0);
    lv_obj_set_style_text_align(splash_ble_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(splash_ble_lbl, LV_ALIGN_TOP_MID, 0, 296);

    /* ── 게임 시작 안내 ── */
    splash_start_lbl = lv_label_create(scr);
    lv_label_set_text(splash_start_lbl, "Press any button to start");
    lv_obj_set_style_text_font(splash_start_lbl, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(splash_start_lbl, lv_color_hex(0x00FFCC), 0);
    lv_obj_set_style_text_align(splash_start_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(splash_start_lbl, LV_ALIGN_TOP_MID, 0, 350);
    lv_obj_set_style_opa(splash_start_lbl, LV_OPA_0, 0);  /* 연결 전 숨김 */

    /* ── 조작법 힌트 ── */
    lv_obj_t *ctrl = lv_label_create(scr);
    lv_label_set_text(ctrl,
        LV_SYMBOL_LEFT LV_SYMBOL_RIGHT " Move   " LV_SYMBOL_DOWN " Drop\n"
        LV_SYMBOL_UP " / A Rotate   B Restart");
    lv_obj_set_style_text_font(ctrl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(ctrl, lv_color_hex(0x444444), 0);
    lv_obj_set_style_text_align(ctrl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(ctrl, LV_ALIGN_BOTTOM_MID, 0, -24);
}

/* ════════════════════════════════════════════════════════════════════════════
 *  Game screen UI
 * ════════════════════════════════════════════════════════════════════════════ */

static void create_tetris_ui(lv_obj_t *scr) {
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), 0);

    /* ── 보드 배경 ── */
    lv_obj_t *board_bg = lv_obj_create(scr);
    lv_obj_set_size(board_bg, BOARD_W, BOARD_H);
    lv_obj_set_pos(board_bg, BOARD_X, BOARD_Y);
    lv_obj_set_style_bg_color(board_bg, BG_BOARD, 0);
    lv_obj_set_style_border_opa(board_bg, LV_OPA_0, 0);
    lv_obj_set_style_radius(board_bg, 0, 0);
    lv_obj_set_style_pad_all(board_bg, 0, 0);
    lv_obj_clear_flag(board_bg, LV_OBJ_FLAG_SCROLLABLE);

    /* ── 보드 셀 10×20 ── */
    for (int r = 0; r < TETRIS_ROWS; r++) {
        for (int c = 0; c < TETRIS_COLS; c++) {
            lv_obj_t *cell = lv_obj_create(scr);
            lv_obj_set_size(cell, CELL_SIZE - 2, CELL_SIZE - 2);
            lv_obj_set_pos(cell,
                           BOARD_X + c * CELL_SIZE + 1,
                           BOARD_Y + r * CELL_SIZE + 1);
            lv_obj_set_style_bg_color(cell, BG_CELL, 0);
            lv_obj_set_style_bg_opa(cell, LV_OPA_COVER, 0);
            lv_obj_set_style_border_opa(cell, LV_OPA_0, 0);
            lv_obj_set_style_radius(cell, 3, 0);
            lv_obj_clear_flag(cell, LV_OBJ_FLAG_SCROLLABLE);
            board_cells[r][c] = cell;
        }
    }

    /* ── 사이드바 ── */
    lv_obj_t *sidebar = lv_obj_create(scr);
    lv_obj_set_size(sidebar, SIDEBAR_W, BOARD_H);
    lv_obj_set_pos(sidebar, SIDEBAR_X, 0);
    lv_obj_set_style_bg_color(sidebar, lv_color_hex(0x080808), 0);
    lv_obj_set_style_bg_opa(sidebar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(sidebar, lv_color_hex(0x282828), 0);
    lv_obj_set_style_border_width(sidebar, 1, 0);
    lv_obj_set_style_border_side(sidebar, LV_BORDER_SIDE_LEFT, 0);
    lv_obj_set_style_radius(sidebar, 0, 0);
    lv_obj_set_style_pad_all(sidebar, 4, 0);
    lv_obj_clear_flag(sidebar, LV_OBJ_FLAG_SCROLLABLE);

    /* SCORE */
    lv_obj_t *sc_hdr = lv_label_create(sidebar);
    lv_label_set_text(sc_hdr, "SCORE");
    lv_obj_set_style_text_font(sc_hdr, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(sc_hdr, lv_color_hex(0x555555), 0);
    lv_obj_align(sc_hdr, LV_ALIGN_TOP_MID, 0, 10);

    score_label = lv_label_create(sidebar);
    lv_label_set_text(score_label, "0");
    lv_obj_set_style_text_font(score_label, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(score_label, lv_color_hex(0xFFFF00), 0);
    lv_obj_align(score_label, LV_ALIGN_TOP_MID, 0, 28);

    /* LEVEL */
    lv_obj_t *lv_hdr = lv_label_create(sidebar);
    lv_label_set_text(lv_hdr, "LEVEL");
    lv_obj_set_style_text_font(lv_hdr, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lv_hdr, lv_color_hex(0x555555), 0);
    lv_obj_align(lv_hdr, LV_ALIGN_TOP_MID, 0, 70);

    level_label = lv_label_create(sidebar);
    lv_label_set_text(level_label, "1");
    lv_obj_set_style_text_font(level_label, &lv_font_montserrat_22, 0);
    lv_obj_set_style_text_color(level_label, lv_color_hex(0x00FFAA), 0);
    lv_obj_align(level_label, LV_ALIGN_TOP_MID, 0, 88);

    /* LINES */
    lv_obj_t *ln_hdr = lv_label_create(sidebar);
    lv_label_set_text(ln_hdr, "LINES");
    lv_obj_set_style_text_font(ln_hdr, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(ln_hdr, lv_color_hex(0x555555), 0);
    lv_obj_align(ln_hdr, LV_ALIGN_TOP_MID, 0, 130);

    lines_label = lv_label_create(sidebar);
    lv_label_set_text(lines_label, "0");
    lv_obj_set_style_text_font(lines_label, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(lines_label, lv_color_hex(0xAAFFFF), 0);
    lv_obj_align(lines_label, LV_ALIGN_TOP_MID, 0, 148);

    /* BLE 상태 (하단) */
    ble_label = lv_label_create(sidebar);
    lv_label_set_text(ble_label, LV_SYMBOL_BLUETOOTH "\nScan");
    lv_obj_set_style_text_font(ble_label, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(ble_label, lv_color_hex(0x334466), 0);
    lv_obj_set_style_text_align(ble_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(ble_label, LV_ALIGN_BOTTOM_MID, 0, -10);
}

/* ════════════════════════════════════════════════════════════════════════════
 *  Render helpers  (LVGL lock 필요)
 * ════════════════════════════════════════════════════════════════════════════ */

/* 착지할 피스가 채우는 행 목록 계산 (잠금 전 호출) */
static uint8_t get_clearing_rows(uint8_t out[4]) {
    uint8_t count = 0;
    const TetrisPiece tp = tg->active_piece;

    /* 피스가 닿는 행 수집 */
    uint8_t pr[NUM_CELLS_IN_TETROMINO]; uint8_t pn = 0;
    for (int i = 0; i < NUM_CELLS_IN_TETROMINO; i++) {
        int8_t row = (int8_t)(tp.loc.row + TETROMINOS[tp.ptype][tp.orientation][i].row);
        if (row < 0 || row >= TETRIS_ROWS) continue;
        bool dup = false;
        for (int j = 0; j < pn; j++) if (pr[j] == (uint8_t)row) { dup = true; break; }
        if (!dup) pr[pn++] = (uint8_t)row;
    }
    /* 각 행이 피스 포함 시 꽉 차는지 확인 */
    for (int ri = 0; ri < pn; ri++) {
        uint8_t row = pr[ri];
        int filled = 0;
        for (int c = 0; c < TETRIS_COLS; c++) {
            if (tg->board.board[row][c] != -1) { filled++; continue; }
            for (int i = 0; i < NUM_CELLS_IN_TETROMINO; i++) {
                int8_t pr2 = (int8_t)(tp.loc.row + TETROMINOS[tp.ptype][tp.orientation][i].row);
                int8_t pc2 = (int8_t)(tp.loc.col + TETROMINOS[tp.ptype][tp.orientation][i].col);
                if (pr2 == (int8_t)row && pc2 == (int8_t)c) { filled++; break; }
            }
        }
        if (filled == TETRIS_COLS && count < 4) out[count++] = row;
    }
    return count;
}

static void render_board() {
    for (int r = 0; r < TETRIS_ROWS; r++) {
        for (int c = 0; c < TETRIS_COLS; c++) {
            int8_t val = tg->active_board.board[r][c];
            lv_color_t col = (val >= 0 && val < 7) ? PIECE_COLORS[val] : BG_CELL;
            lv_obj_set_style_bg_color(board_cells[r][c], col, 0);
        }
    }
}

/* 라인 클리어 플래시 렌더링 */
static void render_board_flash(uint32_t elapsed) {
    for (int r = 0; r < TETRIS_ROWS; r++) {
        bool is_clr = false;
        for (int i = 0; i < clr_count; i++)
            if (clr_rows[i] == r) { is_clr = true; break; }
        for (int c = 0; c < TETRIS_COLS; c++) {
            lv_color_t col;
            if (is_clr) {
                /* 0–280ms: 흰색 ↔ 피스색 교번 (56ms 주기) */
                /* 280–400ms: 흰색 → 검정 페이드 */
                if (elapsed < 280) {
                    bool white = ((elapsed / 56) % 2 == 0);
                    col = white ? lv_color_hex(0xFFFFFF) : PIECE_COLORS[clr_piece_type];
                } else {
                    uint32_t t = elapsed - 280;
                    uint8_t  v = (t >= 120) ? 0 : (uint8_t)(255 * (120 - t) / 120);
                    col = LV_COLOR_MAKE(v, v, (uint8_t)(v / 2));
                }
            } else {
                int8_t val = tg->active_board.board[r][c];
                col = (val >= 0 && val < 7) ? PIECE_COLORS[val] : BG_CELL;
            }
            lv_obj_set_style_bg_color(board_cells[r][c], col, 0);
        }
    }
}

static void update_sidebar() {
    char buf[16];
    snprintf(buf, sizeof(buf), "%lu", (unsigned long)tg->score);
    lv_label_set_text(score_label, buf);

    snprintf(buf, sizeof(buf), "%lu", (unsigned long)tg->level);
    lv_label_set_text(level_label, buf);

    uint32_t total = (tg->level - 1) * 10 + tg->lines_cleared_since_last_level;
    snprintf(buf, sizeof(buf), "%lu", (unsigned long)total);
    lv_label_set_text(lines_label, buf);
}

static const char *encourage_msg(uint32_t level) {
    if (level <= 1) return "Don't give up!";
    if (level <= 2) return "You're getting there!";
    if (level <= 4) return "Great effort!";
    if (level <= 6) return "Nice game! Keep it up!";
    if (level <= 9) return "You're on fire!";
    return "Absolute legend!";
}

static void show_game_over() {
    gameover_obj = lv_obj_create(game_screen);
    lv_obj_set_size(gameover_obj, 220, 190);
    lv_obj_set_pos(gameover_obj, (BOARD_W - 220) / 2, (BOARD_H - 190) / 2);
    lv_obj_set_style_bg_color(gameover_obj, lv_color_hex(0x06060F), 0);
    lv_obj_set_style_bg_opa(gameover_obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(gameover_obj, lv_color_hex(0xFF6600), 0);
    lv_obj_set_style_border_width(gameover_obj, 2, 0);
    lv_obj_set_style_radius(gameover_obj, 12, 0);
    lv_obj_clear_flag(gameover_obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_opa(gameover_obj, LV_OPA_0, 0);  /* 페이드인 시작 */

    /* "GAME OVER" */
    lv_obj_t *go_lbl = lv_label_create(gameover_obj);
    lv_label_set_text(go_lbl, "GAME OVER");
    lv_obj_set_style_text_font(go_lbl, &lv_font_montserrat_22, 0);
    lv_obj_set_style_text_color(go_lbl, lv_color_hex(0xFF6600), 0);
    lv_obj_align(go_lbl, LV_ALIGN_TOP_MID, 0, 10);

    /* 구분선 */
    lv_obj_t *sep = lv_obj_create(gameover_obj);
    lv_obj_set_size(sep, 180, 1);
    lv_obj_align(sep, LV_ALIGN_TOP_MID, 0, 38);
    lv_obj_set_style_bg_color(sep, lv_color_hex(0x333333), 0);
    lv_obj_set_style_border_opa(sep, LV_OPA_0, 0);
    lv_obj_set_style_radius(sep, 0, 0);
    lv_obj_clear_flag(sep, LV_OBJ_FLAG_SCROLLABLE);

    /* SCORE 레이블 */
    lv_obj_t *sc_hdr = lv_label_create(gameover_obj);
    lv_label_set_text(sc_hdr, "SCORE");
    lv_obj_set_style_text_font(sc_hdr, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(sc_hdr, lv_color_hex(0x666666), 0);
    lv_obj_align(sc_hdr, LV_ALIGN_TOP_MID, 0, 45);

    char buf[24];
    snprintf(buf, sizeof(buf), "%lu", (unsigned long)tg->score);
    lv_obj_t *sc_val = lv_label_create(gameover_obj);
    lv_label_set_text(sc_val, buf);
    lv_obj_set_style_text_font(sc_val, &lv_font_montserrat_22, 0);
    lv_obj_set_style_text_color(sc_val, lv_color_hex(0xFFDD00), 0);
    lv_obj_align(sc_val, LV_ALIGN_TOP_MID, 0, 60);

    /* LEVEL */
    snprintf(buf, sizeof(buf), "Level  %lu", (unsigned long)tg->level);
    lv_obj_t *lv_val = lv_label_create(gameover_obj);
    lv_label_set_text(lv_val, buf);
    lv_obj_set_style_text_font(lv_val, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lv_val, lv_color_hex(0x00FFAA), 0);
    lv_obj_align(lv_val, LV_ALIGN_TOP_MID, 0, 90);

    /* 응원 메시지 */
    lv_obj_t *enc = lv_label_create(gameover_obj);
    lv_label_set_text(enc, encourage_msg(tg->level));
    lv_obj_set_style_text_font(enc, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(enc, lv_color_hex(0x88FFEE), 0);
    lv_obj_set_style_text_align(enc, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(enc, 200);
    lv_obj_align(enc, LV_ALIGN_TOP_MID, 0, 115);

    /* 재시작 힌트 */
    lv_obj_t *hint = lv_label_create(gameover_obj);
    lv_label_set_text(hint, LV_SYMBOL_PLAY "  B = Play Again");
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(0x44AA44), 0);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -10);

    /* 페이드인 애니메이션 */
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, gameover_obj);
    lv_anim_set_values(&a, LV_OPA_0, LV_OPA_COVER);
    lv_anim_set_time(&a, 350);
    lv_anim_set_exec_cb(&a, [](void *obj, int32_t v) {
        lv_obj_set_style_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
    });
    lv_anim_start(&a);
}

/* ════════════════════════════════════════════════════════════════════════════
 *  New game
 * ════════════════════════════════════════════════════════════════════════════ */

static void start_new_game() {
    if (tg) { end_game(tg); tg = nullptr; }
    if (gameover_obj) { lv_obj_del(gameover_obj); gameover_obj = nullptr; }

    tg = create_game();
    srand((unsigned int)esp_random());
    create_rand_piece(tg);

    game_running   = true;
    line_clearing  = false;
    clr_count      = 0;
    prev_hat       = HAT_NEUTRAL;
    prev_btns      = 0;
    held_dir       = T_NONE;
    move_repeat_at = 0;
    gp.fresh       = false;

    Serial.println("[GAME] New game started");
}

/* ════════════════════════════════════════════════════════════════════════════
 *  Arduino setup / loop
 * ════════════════════════════════════════════════════════════════════════════ */

void setup() {
    Serial.begin(115200);
    delay(400);
    Serial.println("\n=== ESP32-S3 Tetris v2 ===");

    bsp_display_cfg_t cfg = {
        .lvgl_port_cfg = ESP_LVGL_PORT_INIT_CONFIG(),
        .buffer_size   = EXAMPLE_LCD_QSPI_H_RES * EXAMPLE_LCD_QSPI_V_RES,
        .rotate        = LV_DISP_ROT_NONE,
    };
    bsp_display_start_with_config(&cfg);
    bsp_display_backlight_on();

    /* BLE */
    BLEDevice::init("");
    BLEScan *pScan = BLEDevice::getScan();
    pScan->setAdvertisedDeviceCallbacks(new AdvertisedDeviceCallbacks());
    pScan->setInterval(45);
    pScan->setWindow(15);
    pScan->setActiveScan(true);
    pScan->start(0, nullptr, false);

    /* LVGL 화면 2개 생성 */
    bsp_display_lock(0);
    splash_screen = lv_obj_create(NULL);
    game_screen   = lv_obj_create(NULL);
    create_splash_ui(splash_screen);
    create_tetris_ui(game_screen);
    lv_disp_load_scr(splash_screen);   /* 스플래시 먼저 */
    bsp_display_unlock();

    app_state = STATE_SPLASH;
    Serial.println("=== Splash ready ===");
}

void loop() {
    processBLE();

    /* ── BLE 연결 상태 변화 ── */
    if (connected != prev_connected) {
        prev_connected = connected;
        bsp_display_lock(0);

        /* 스플래시 레이블 업데이트 */
        if (splash_ble_lbl)
            lv_label_set_text(splash_ble_lbl,
                connected ? "Gamepad Connected!" : "Scanning for gamepad...");
        if (splash_start_lbl)
            lv_obj_set_style_opa(splash_start_lbl,
                connected ? LV_OPA_COVER : LV_OPA_0, 0);

        /* 게임 화면 BLE 레이블 업데이트 */
        if (ble_label) {
            lv_label_set_text(ble_label,
                connected ? LV_SYMBOL_BLUETOOTH "\nOK"
                          : LV_SYMBOL_BLUETOOTH "\nScan");
            lv_obj_set_style_text_color(ble_label,
                lv_color_hex(connected ? 0x4488FF : 0x334466), 0);
        }
        bsp_display_unlock();
    }

    /* ════════ STATE_SPLASH ════════ */
    if (app_state == STATE_SPLASH) {
        if (connected && gp.fresh) {
            gp.fresh  = false;
            prev_btns = gp.btns;
            prev_hat  = gp.hat;

            /* 아무 키나 누르면 게임 시작 */
            bsp_display_lock(0);
            lv_scr_load_anim(game_screen, LV_SCR_LOAD_ANIM_FADE_ON, 400, 0, false);
            bsp_display_unlock();

            start_new_game();
            app_state = STATE_PLAYING;
        }
        delay(16);
        return;
    }

    /* ════════ STATE_PLAYING: 라인 클리어 애니메이션 ════════ */
    if (line_clearing) {
        uint32_t elapsed = millis() - clr_start_ms;
        bsp_display_lock(0);
        render_board_flash(elapsed);
        bsp_display_unlock();

        if (elapsed >= CLR_ANIM_MS) {
            line_clearing = false;
            bsp_display_lock(0);
            check_and_spawn_new_piece(tg);
            render_active_board(tg);
            render_board();
            update_sidebar();
            if (check_game_over(tg)) {
                game_running = false;
                show_game_over();
                Serial.printf("[GAME] Over – score=%lu level=%lu\n",
                              (unsigned long)tg->score, (unsigned long)tg->level);
            }
            bsp_display_unlock();
        }
        delay(16); return;
    }

    /* ════════ STATE_PLAYING: 일반 틱 ════════ */
    if (game_running) {
        enum player_move move = poll_tetris_move();

        bsp_display_lock(0);

        /* 중력 */
        check_do_piece_gravity(tg);

        /* 플레이어 입력 */
        switch (move) {
        case T_UP:
            if (test_piece_rotate(&tg->board, tg->active_piece))
                tg->active_piece.orientation = (tg->active_piece.orientation + 1) % 4;
            break;
        case T_DOWN:
            if (check_valid_move(tg, T_DOWN))
                tg->active_piece.loc.row += 1;
            break;
        case T_LEFT:
            if (check_valid_move(tg, T_LEFT))
                tg->active_piece.loc.col -= 1;
            break;
        case T_RIGHT:
            if (check_valid_move(tg, T_RIGHT))
                tg->active_piece.loc.col += 1;
            break;
        default: break;
        }

        /* active_board 갱신 */
        render_active_board(tg);

        /* 피스 착지 감지 */
        if (!tg->active_piece.falling) {
            clr_count = get_clearing_rows(clr_rows);
            if (clr_count > 0) {
                /* 라인 클리어 → 애니메이션 시작 */
                clr_piece_type = tg->active_piece.ptype;
                line_clearing  = true;
                clr_start_ms   = millis();
                render_board_flash(0);
                update_sidebar();
                bsp_display_unlock();
                delay(16); return;
            }
            /* 라인 없음: 즉시 잠금 후 게임오버 체크 */
            check_and_spawn_new_piece(tg);
            render_active_board(tg);
            if (check_game_over(tg)) {
                game_running = false;
                render_board();
                update_sidebar();
                show_game_over();
                Serial.printf("[GAME] Over – score=%lu level=%lu\n",
                              (unsigned long)tg->score, (unsigned long)tg->level);
                bsp_display_unlock();
                delay(16); return;
            }
        }

        render_board();
        update_sidebar();
        bsp_display_unlock();

    } else {
        /* 게임오버: B 버튼 → 재시작 */
        if (gp.fresh) {
            gp.fresh = false;
            bool b_now  = (gp.btns & BTN_B) != 0;
            bool b_prev = (prev_btns & BTN_B) != 0;
            if (b_now && !b_prev) {
                bsp_display_lock(0);
                start_new_game();
                render_board();
                update_sidebar();
                bsp_display_unlock();
            }
            prev_btns = gp.btns;
        }
    }

    delay(16);
}
