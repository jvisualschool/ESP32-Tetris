/* ============================================================================
 *  ESP32-S3 QSPI Smart Display + BLE Gamepad  v2.0
 *  2-page LVGL UI: Gamepad Visualizer / Serial Monitor
 *
 *  Page 1: IINE gamepad image + animated button highlights (A / B / D-pad)
 *  Page 2: Terminal-style scrolling gamepad event log
 *  Touch: swipe left/right to switch pages
 *
 *  Startup: full-screen "waiting" overlay → celebration on connect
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
#include "iine_img.h"   // auto-generated: 480×320 RGB565

// ── Display orientation ───────────────────────────────────────────────────────
#define LVGL_PORT_ROTATION_DEGREE  90

// ── HID report byte indices ───────────────────────────────────────────────────
#define GP_LX_IDX    1
#define GP_LY_IDX    3
#define GP_HAT_IDX  12
#define GP_BTN_IDX  13
#define GP_BTN2_IDX 14

#define HAT_NEUTRAL  0
#define BTN_A  0x01
#define BTN_B  0x02
#define BTN_X  0x04
#define BTN_Y  0x08

// ── Button overlay positions (IINE2.gif, 480×320) ────────────────────────────
// A button  (same radius as D-pad arrows)
#define OV_A_X   368
#define OV_A_Y    91
#define OV_A_R    24

// B button  (same radius as D-pad arrows)
#define OV_B_X   368
#define OV_B_Y   228
#define OV_B_R    24

// D-pad arrow centers
#define OV_HAT_CX  154
#define OV_HAT_CY  157   // 137 + 20
#define OV_HAT_U_Y  90
#define OV_HAT_D_Y 224
#define OV_HAT_L_X  87   // 92 - 5
#define OV_HAT_R_X 231   // 216 + 15
#define OV_HAT_R    24

// ── Monitor page ──────────────────────────────────────────────────────────────
#define MON_LINES   12
#define MON_LINE_W  46
#define DISP_W      480
#define DISP_H      320

// ═════════════════════════════════════════════════════════════════════════════
//  State
// ═════════════════════════════════════════════════════════════════════════════

enum Page { PAGE_GAMEPAD = 0, PAGE_MONITOR, PAGE_COUNT };
static Page current_page     = PAGE_GAMEPAD;
static int  target_brightness  = 100;
static int  current_brightness = 100;

struct GPState {
    volatile uint8_t lx    = 128, ly = 128;
    volatile uint8_t hat   = HAT_NEUTRAL;
    volatile uint8_t btns  = 0, btns2 = 0;
    volatile uint8_t raw[17] = {};
    volatile bool    fresh = false;
};
static GPState gp;

// ── LVGL handles ──────────────────────────────────────────────────────────────
static lv_obj_t *screens[PAGE_COUNT];

// Page 1: button overlays
static lv_obj_t *ov_a  = nullptr;
static lv_obj_t *ov_b  = nullptr;
static lv_obj_t *ov_hu = nullptr;   // hat up
static lv_obj_t *ov_hd = nullptr;   // hat down
static lv_obj_t *ov_hl = nullptr;   // hat left
static lv_obj_t *ov_hr = nullptr;   // hat right
static lv_obj_t *gp_status_lbl  = nullptr;
static lv_obj_t *osd_overlay = nullptr;       // 5-bar brightness OSD
static lv_obj_t *osd_segs[5] = {};
static lv_obj_t *osd_pct_lbl = nullptr;
static uint32_t  bright_hide_at = 0;

// Page 2: monitor
static lv_obj_t *mon_labels[MON_LINES];
static char          mon_buf[MON_LINES][MON_LINE_W];
static volatile int  mon_head = 0;   // circular write pointer

// Connection / celebration overlay (lives in lv_layer_top)
static lv_obj_t *conn_overlay  = nullptr;
static lv_obj_t *conn_lbl      = nullptr;
static lv_obj_t *conn_sub      = nullptr;
static lv_obj_t *celeb_overlay = nullptr;

// ── BLE state ─────────────────────────────────────────────────────────────────
static BLEAdvertisedDevice *targetDevice = nullptr;
static BLEClient           *pClient      = nullptr;
static bool doConnect     = false;
static bool connected     = false;
static bool scanning      = false;
static uint32_t lastReconnect = 0;
static bool prev_connected    = false;
static bool celebrated        = false;   // ran celebration once

// forward decls
static void switch_to_page(Page p, bool forward);
static void mon_append(const char *msg);

// ═════════════════════════════════════════════════════════════════════════════
//  BLE callbacks
// ═════════════════════════════════════════════════════════════════════════════

void notifyCallback(BLERemoteCharacteristic *, uint8_t *pData,
                    size_t length, bool) {
    if (length < 15) return;

    uint8_t cur_btns = pData[GP_BTN_IDX];
    uint8_t cur_hat  = pData[GP_HAT_IDX] & 0x0F;

    static uint8_t prev_btns = 0;
    static uint8_t prev_hat  = HAT_NEUTRAL;
    bool btns_changed = (cur_btns != prev_btns);
    bool hat_changed  = (cur_hat  != prev_hat);

    // Idle guard
    if (!btns_changed && !hat_changed) {
        bool lx_mid = (pData[GP_LX_IDX] == 0x7F || pData[GP_LX_IDX] == 0x80);
        bool ly_mid = (pData[GP_LY_IDX] == 0x7F || pData[GP_LY_IDX] == 0x80);
        if (lx_mid && ly_mid && cur_hat == HAT_NEUTRAL &&
            cur_btns == 0 && pData[GP_BTN2_IDX] == 0) return;
    }

    // Log button changes
    if (btns_changed) {
        static const struct { uint8_t mask; const char *name; } btns_map[] = {
            {BTN_A,"A"},{BTN_B,"B"},{BTN_X,"X"},{BTN_Y,"Y"},
            {0x10,"LB"},{0x20,"RB"}
        };
        char buf[MON_LINE_W];
        for (auto &bm : btns_map) {
            if ((cur_btns & bm.mask) && !(prev_btns & bm.mask)) {
                snprintf(buf, sizeof(buf), "[%s] PRESS", bm.name);
                Serial.printf("[GP] %s\n", buf);
                mon_append(buf);
            } else if (!(cur_btns & bm.mask) && (prev_btns & bm.mask)) {
                snprintf(buf, sizeof(buf), "[%s] release", bm.name);
                Serial.printf("[GP] %s\n", buf);
                mon_append(buf);
            }
        }
        prev_btns = cur_btns;
    }

    // Log hat changes
    if (hat_changed) {
        static const char *hat_name[] = {
            "---","N","NE","E","SE","S","SW","W","NW"
        };
        char buf[MON_LINE_W];
        snprintf(buf, sizeof(buf), "[HAT] %s",
                 cur_hat < 9 ? hat_name[cur_hat] : "?");
        Serial.printf("[GP] %s\n", buf);
        if (cur_hat != HAT_NEUTRAL) mon_append(buf);
        prev_hat = cur_hat;
    }

    gp.lx    = pData[GP_LX_IDX];
    gp.ly    = pData[GP_LY_IDX];
    gp.hat   = cur_hat;
    gp.btns  = cur_btns;
    gp.btns2 = pData[GP_BTN2_IDX];
    for (int i = 0; i < 17 && i < (int)length; i++) gp.raw[i] = pData[i];
    gp.fresh = true;
}

bool enableCCCD(BLERemoteCharacteristic *pChar) {
    BLERemoteDescriptor *pDesc = pChar->getDescriptor(BLEUUID((uint16_t)0x2902));
    if (!pDesc) return false;
    uint8_t on[] = {0x01, 0x00};
    pDesc->writeValue(on, 2, true);
    return true;
}

class ClientCallbacks : public BLEClientCallbacks {
    void onConnect(BLEClient *)    override { Serial.println("[BLE] Connected"); }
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

void connectToServer() {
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

    int subscribed = 0;
    auto *chars = pSvc->getCharacteristics();
    if (chars) {
        for (auto &pair : *chars) {
            BLERemoteCharacteristic *c = pair.second;
            if (c->canNotify()) {
                c->registerForNotify(notifyCallback);
                delay(100);
                enableCCCD(c);
                subscribed++;
            }
        }
    }
    Serial.printf("[BLE] Subscribed to %d char(s)\n", subscribed);
    delete pSec;
}

void startBLEScan() {
    if (scanning) return;
    scanning = true;
    BLEScan *pScan = BLEDevice::getScan();
    pScan->clearResults();
    pScan->start(10, false);
    Serial.println("[BLE] Scanning...");
}

void processBLE() {
    if (doConnect) { doConnect = false; connectToServer(); return; }
    if (!connected && !doConnect && !scanning) {
        if (millis() - lastReconnect > 5000) {
            lastReconnect = millis();
            startBLEScan();
        }
    }
}

// ═════════════════════════════════════════════════════════════════════════════
//  Monitor log helpers
// ═════════════════════════════════════════════════════════════════════════════

static void mon_append(const char *msg) {
    // Write to circular buffer
    snprintf(mon_buf[mon_head], MON_LINE_W, "%s", msg);
    mon_head = (mon_head + 1) % MON_LINES;
}

static void mon_refresh_labels() {
    if (!mon_labels[0]) return;
    int head = mon_head;   // snapshot to avoid race
    for (int i = 0; i < MON_LINES; i++) {
        int idx = (head + i) % MON_LINES;
        lv_label_set_text(mon_labels[i], mon_buf[idx]);
        // Oldest (i=0) is darkest, newest (i=MON_LINES-1) is brightest
        uint32_t col;
        if      (i == MON_LINES - 1) col = 0x00FF88;
        else if (i >= MON_LINES - 4) col = 0x00BB55;
        else if (i >= MON_LINES - 8) col = 0x006633;
        else                          col = 0x003322;
        lv_obj_set_style_text_color(mon_labels[i], lv_color_hex(col), 0);
    }
}

// ═════════════════════════════════════════════════════════════════════════════
//  Touch gesture
// ═════════════════════════════════════════════════════════════════════════════

static void create_brightness_osd() {
    lv_obj_t *top = lv_layer_top();

    osd_overlay = lv_obj_create(top);
    lv_obj_set_size(osd_overlay, 78, 240);
    lv_obj_align(osd_overlay, LV_ALIGN_RIGHT_MID, -18, 0);
    lv_obj_set_style_bg_color(osd_overlay,     lv_color_hex(0x111111), 0);
    lv_obj_set_style_bg_opa(osd_overlay,       LV_OPA_80,              0);
    lv_obj_set_style_border_color(osd_overlay, lv_color_hex(0x555555), 0);
    lv_obj_set_style_border_width(osd_overlay, 1,                      0);
    lv_obj_set_style_radius(osd_overlay,       10,                     0);
    lv_obj_set_style_pad_all(osd_overlay,      6,                      0);
    lv_obj_clear_flag(osd_overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(osd_overlay, LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_GESTURE_BUBBLE);

    lv_obj_t *icon = lv_label_create(osd_overlay);
    lv_label_set_text(icon, LV_SYMBOL_IMAGE);
    lv_obj_set_style_text_font(icon,  &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(icon, lv_color_hex(0xFFCC00), 0);
    lv_obj_align(icon, LV_ALIGN_TOP_MID, 0, 2);

    // 5 segments: index 4=top(100%), index 0=bottom(20%)
    for (int i = 4; i >= 0; i--) {
        int row = 4 - i;
        osd_segs[i] = lv_obj_create(osd_overlay);
        lv_obj_set_size(osd_segs[i], 60, 28);
        lv_obj_align(osd_segs[i], LV_ALIGN_TOP_MID, 0, 26 + row * 36);
        lv_obj_set_style_bg_color(osd_segs[i],     lv_color_hex(0x2A2A00), 0);
        lv_obj_set_style_bg_opa(osd_segs[i],       LV_OPA_COVER,           0);
        lv_obj_set_style_border_color(osd_segs[i], lv_color_hex(0x555500), 0);
        lv_obj_set_style_border_width(osd_segs[i], 1,                      0);
        lv_obj_set_style_radius(osd_segs[i],       4,                      0);
        lv_obj_clear_flag(osd_segs[i], LV_OBJ_FLAG_SCROLLABLE);
        char txt[6];
        snprintf(txt, sizeof(txt), "%d%%", (i + 1) * 20);
        lv_obj_t *sl = lv_label_create(osd_segs[i]);
        lv_label_set_text(sl, txt);
        lv_obj_set_style_text_font(sl,  &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(sl, lv_color_hex(0x888800), 0);
        lv_obj_align(sl, LV_ALIGN_CENTER, 0, 0);
    }

    osd_pct_lbl = lv_label_create(osd_overlay);
    lv_label_set_text(osd_pct_lbl, "100%");
    lv_obj_set_style_text_font(osd_pct_lbl,  &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(osd_pct_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(osd_pct_lbl, LV_ALIGN_BOTTOM_MID, 0, -2);
}

static void show_brightness_osd(int pct) {
    if (!osd_overlay || !osd_pct_lbl) return;
    char buf[8];
    snprintf(buf, sizeof(buf), "%d%%", pct);
    lv_label_set_text(osd_pct_lbl, buf);
    for (int i = 0; i < 5; i++) {
        if (!osd_segs[i]) continue;
        bool lit = (i + 1) * 20 <= pct;
        lv_obj_set_style_bg_color(osd_segs[i],
            lv_color_hex(lit ? 0xFFCC00 : 0x2A2A00), 0);
        lv_obj_set_style_border_color(osd_segs[i],
            lv_color_hex(lit ? 0xFFAA00 : 0x555500), 0);
        lv_obj_t *sl = lv_obj_get_child(osd_segs[i], 0);
        if (sl) lv_obj_set_style_text_color(sl,
            lv_color_hex(lit ? 0x000000 : 0x888800), 0);
    }
    lv_obj_clear_flag(osd_overlay, LV_OBJ_FLAG_HIDDEN);
    bright_hide_at = millis() + 1500;
}

static void screen_gesture_cb(lv_event_t *e) {
    lv_indev_t *indev = lv_indev_get_act();
    if (!indev) return;
    lv_dir_t dir = lv_indev_get_gesture_dir(indev);
    if (dir == LV_DIR_LEFT)
        switch_to_page((Page)((current_page + 1) % PAGE_COUNT), true);
    else if (dir == LV_DIR_RIGHT)
        switch_to_page((Page)((current_page + PAGE_COUNT - 1) % PAGE_COUNT), false);
    else if (dir == LV_DIR_TOP) {
        target_brightness = (target_brightness + 20 > 100) ? 100 : target_brightness + 20;
        show_brightness_osd(target_brightness);
    } else if (dir == LV_DIR_BOTTOM) {
        target_brightness = (target_brightness - 20 < 20) ? 20 : target_brightness - 20;
        show_brightness_osd(target_brightness);
    }
}

static void set_gesture_bubble(lv_obj_t *obj) {
    lv_obj_add_flag(obj, LV_OBJ_FLAG_GESTURE_BUBBLE);
    uint32_t cnt = lv_obj_get_child_cnt(obj);
    for (uint32_t i = 0; i < cnt; i++)
        set_gesture_bubble(lv_obj_get_child(obj, i));
}

static void switch_to_page(Page p, bool forward) {
    if (p == current_page) return;
    current_page = p;
    lv_scr_load_anim(screens[p],
        forward ? LV_SCR_LOAD_ANIM_MOVE_LEFT : LV_SCR_LOAD_ANIM_MOVE_RIGHT,
        250, 0, false);
}

// ═════════════════════════════════════════════════════════════════════════════
//  Button overlay helpers
// ═════════════════════════════════════════════════════════════════════════════

static lv_obj_t *make_circle_overlay(lv_obj_t *parent,
                                     lv_coord_t cx, lv_coord_t cy, lv_coord_t r) {
    lv_obj_t *c = lv_obj_create(parent);
    lv_coord_t d = r * 2;
    lv_obj_set_size(c, d, d);
    lv_obj_set_pos(c, cx - r, cy - r);
    lv_obj_set_style_radius(c, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_opa(c, LV_OPA_0, 0);
    lv_obj_set_style_shadow_opa(c, LV_OPA_0, 0);
    lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(c, LV_OBJ_FLAG_GESTURE_BUBBLE);
    return c;
}

// Animate a button overlay: pressed = glow on, released = fade off
static void animate_overlay(lv_obj_t *obj, bool pressed,
                             lv_color_t col, lv_opa_t max_opa) {
    if (!obj) return;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    if (pressed) {
        lv_obj_set_style_bg_color(obj, col, 0);
        lv_obj_set_style_shadow_color(obj, col, 0);
        lv_obj_set_style_shadow_width(obj, 20, 0);
        lv_obj_set_style_shadow_spread(obj, 6, 0);
        lv_anim_set_values(&a, LV_OPA_TRANSP, max_opa);
        lv_anim_set_time(&a, 80);
        lv_anim_set_playback_time(&a, 0);
        lv_anim_set_repeat_count(&a, 1);
    } else {
        lv_anim_set_values(&a, (int32_t)lv_obj_get_style_bg_opa(obj, 0), LV_OPA_TRANSP);
        lv_anim_set_time(&a, 180);
        lv_anim_set_playback_time(&a, 0);
        lv_anim_set_repeat_count(&a, 1);
    }
    lv_anim_set_exec_cb(&a, [](void *obj, int32_t v) {
        lv_obj_set_style_bg_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
        lv_obj_set_style_shadow_opa((lv_obj_t *)obj, (lv_opa_t)(v / 2), 0);
    });
    lv_anim_start(&a);
}

// ═════════════════════════════════════════════════════════════════════════════
//  Connection overlay  (top-layer, shown while waiting)
// ═════════════════════════════════════════════════════════════════════════════

static void create_conn_overlay() {
    lv_obj_t *top = lv_layer_top();

    conn_overlay = lv_obj_create(top);
    lv_obj_set_size(conn_overlay, LV_PCT(100), LV_PCT(100));
    lv_obj_align(conn_overlay, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(conn_overlay, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(conn_overlay, LV_OPA_COVER, 0);
    lv_obj_set_style_border_opa(conn_overlay, LV_OPA_0, 0);
    lv_obj_set_style_radius(conn_overlay, 0, 0);
    lv_obj_clear_flag(conn_overlay, LV_OBJ_FLAG_SCROLLABLE);

    // Controller icon area
    lv_obj_t *icon_box = lv_obj_create(conn_overlay);
    lv_obj_set_size(icon_box, 160, 80);
    lv_obj_align(icon_box, LV_ALIGN_CENTER, 0, -50);
    lv_obj_set_style_bg_color(icon_box, lv_color_hex(0x111111), 0);
    lv_obj_set_style_border_color(icon_box, lv_color_hex(0x444444), 0);
    lv_obj_set_style_border_width(icon_box, 2, 0);
    lv_obj_set_style_radius(icon_box, 12, 0);
    lv_obj_clear_flag(icon_box, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *icon_lbl = lv_label_create(icon_box);
    lv_label_set_text(icon_lbl, LV_SYMBOL_BLUETOOTH);
    lv_obj_set_style_text_font(icon_lbl, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(icon_lbl, lv_color_hex(0x4488FF), 0);
    lv_obj_align(icon_lbl, LV_ALIGN_CENTER, 0, 0);

    // Blink the icon
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, icon_lbl);
    lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_30);
    lv_anim_set_time(&a, 800);
    lv_anim_set_playback_time(&a, 800);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_exec_cb(&a, [](void *obj, int32_t v) {
        lv_obj_set_style_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
    });
    lv_anim_start(&a);

    conn_lbl = lv_label_create(conn_overlay);
    lv_label_set_text(conn_lbl, "Turn on IINE L1161");
    lv_obj_set_style_text_font(conn_lbl, &lv_font_montserrat_22, 0);
    lv_obj_set_style_text_color(conn_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(conn_lbl, LV_ALIGN_CENTER, 0, 20);

    conn_sub = lv_label_create(conn_overlay);
    lv_label_set_text(conn_sub, "Scanning BLE...");
    lv_obj_set_style_text_font(conn_sub, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(conn_sub, lv_color_hex(0x888888), 0);
    lv_obj_align(conn_sub, LV_ALIGN_CENTER, 0, 52);

    // Dot animation at bottom
    lv_obj_t *dots = lv_label_create(conn_overlay);
    lv_label_set_text(dots, ". . . . .");
    lv_obj_set_style_text_font(dots, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(dots, lv_color_hex(0x333333), 0);
    lv_obj_align(dots, LV_ALIGN_BOTTOM_MID, 0, -20);
}

// ═════════════════════════════════════════════════════════════════════════════
//  Celebration animation
// ═════════════════════════════════════════════════════════════════════════════

// Timer callback to hide celeb overlay
static void celeb_hide_cb(lv_timer_t *timer) {
    if (celeb_overlay) {
        lv_obj_del(celeb_overlay);
        celeb_overlay = nullptr;
    }
    lv_timer_del(timer);
}

static void show_celebration() {
    lv_obj_t *top = lv_layer_top();

    // Hide connection overlay
    if (conn_overlay) {
        lv_obj_del(conn_overlay);
        conn_overlay = nullptr;
    }

    // Full-screen flash overlay
    celeb_overlay = lv_obj_create(top);
    lv_obj_set_size(celeb_overlay, LV_PCT(100), LV_PCT(100));
    lv_obj_align(celeb_overlay, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(celeb_overlay, lv_color_hex(0x001A00), 0);
    lv_obj_set_style_bg_opa(celeb_overlay, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(celeb_overlay, lv_color_hex(0x00FF44), 0);
    lv_obj_set_style_border_width(celeb_overlay, 4, 0);
    lv_obj_set_style_radius(celeb_overlay, 0, 0);
    lv_obj_clear_flag(celeb_overlay, LV_OBJ_FLAG_SCROLLABLE);

    // Flash the border
    lv_anim_t ab;
    lv_anim_init(&ab);
    lv_anim_set_var(&ab, celeb_overlay);
    lv_anim_set_values(&ab, 4, 12);
    lv_anim_set_time(&ab, 200);
    lv_anim_set_playback_time(&ab, 200);
    lv_anim_set_repeat_count(&ab, 4);
    lv_anim_set_exec_cb(&ab, [](void *obj, int32_t v) {
        lv_obj_set_style_border_width((lv_obj_t *)obj, v, 0);
    });
    lv_anim_start(&ab);

    // "CONNECTED!" label
    lv_obj_t *lbl = lv_label_create(celeb_overlay);
    lv_label_set_text(lbl, "CONNECTED !");
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_40, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(0x00FF44), 0);
    lv_obj_align(lbl, LV_ALIGN_CENTER, 0, -30);

    // Fade-in animation for label
    lv_anim_t al;
    lv_anim_init(&al);
    lv_anim_set_var(&al, lbl);
    lv_anim_set_values(&al, LV_OPA_TRANSP, LV_OPA_COVER);
    lv_anim_set_time(&al, 400);
    lv_anim_set_exec_cb(&al, [](void *obj, int32_t v) {
        lv_obj_set_style_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
    });
    lv_anim_start(&al);

    // Sub message
    lv_obj_t *sub = lv_label_create(celeb_overlay);
    lv_label_set_text(sub, "IINE L1161  Ready!");
    lv_obj_set_style_text_font(sub, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(sub, lv_color_hex(0xAAFFCC), 0);
    lv_obj_align(sub, LV_ALIGN_CENTER, 0, 20);

    // Stars: 6 small circles burst outward from center
    static const struct { int dx, dy; uint32_t col; } stars[] = {
        { -160, -60,  0xFFFF00 },
        {  160, -60,  0x00FFFF },
        { -160,  60,  0xFF44FF },
        {  160,  60,  0xFF8800 },
        {    0, -90,  0xFFFFFF },
        {    0,  90,  0x44FF44 },
    };
    const int star_sz = 14;
    const int init_x  = DISP_W / 2 - star_sz / 2;
    const int init_y  = DISP_H / 2 - star_sz / 2;

    for (auto &s : stars) {
        lv_obj_t *star = lv_obj_create(celeb_overlay);
        lv_obj_set_size(star, star_sz, star_sz);
        lv_obj_set_pos(star, init_x, init_y);
        lv_obj_set_style_bg_color(star, lv_color_hex(s.col), 0);
        lv_obj_set_style_bg_opa(star, LV_OPA_COVER, 0);
        lv_obj_set_style_border_opa(star, LV_OPA_0, 0);
        lv_obj_set_style_radius(star, LV_RADIUS_CIRCLE, 0);
        lv_obj_clear_flag(star, LV_OBJ_FLAG_SCROLLABLE);

        // Slide X
        lv_anim_t ax;
        lv_anim_init(&ax);
        lv_anim_set_var(&ax, star);
        lv_anim_set_values(&ax, init_x, init_x + s.dx);
        lv_anim_set_time(&ax, 700);
        lv_anim_set_path_cb(&ax, lv_anim_path_ease_out);
        lv_anim_set_exec_cb(&ax, [](void *obj, int32_t v) {
            lv_obj_set_x((lv_obj_t *)obj, v);
        });
        lv_anim_start(&ax);

        // Slide Y
        lv_anim_t ay;
        lv_anim_init(&ay);
        lv_anim_set_var(&ay, star);
        lv_anim_set_values(&ay, init_y, init_y + s.dy);
        lv_anim_set_time(&ay, 700);
        lv_anim_set_path_cb(&ay, lv_anim_path_ease_out);
        lv_anim_set_exec_cb(&ay, [](void *obj, int32_t v) {
            lv_obj_set_y((lv_obj_t *)obj, v);
        });
        lv_anim_start(&ay);

        // Fade out
        lv_anim_t af;
        lv_anim_init(&af);
        lv_anim_set_var(&af, star);
        lv_anim_set_values(&af, LV_OPA_COVER, LV_OPA_TRANSP);
        lv_anim_set_time(&af, 900);
        lv_anim_set_delay(&af, 400);
        lv_anim_set_exec_cb(&af, [](void *obj, int32_t v) {
            lv_obj_set_style_bg_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
        });
        lv_anim_start(&af);
    }

    // Fade out the whole overlay after 2.5 s
    lv_anim_t ao;
    lv_anim_init(&ao);
    lv_anim_set_var(&ao, celeb_overlay);
    lv_anim_set_values(&ao, LV_OPA_COVER, LV_OPA_TRANSP);
    lv_anim_set_time(&ao, 600);
    lv_anim_set_delay(&ao, 1900);
    lv_anim_set_exec_cb(&ao, [](void *obj, int32_t v) {
        lv_obj_set_style_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
    });
    lv_anim_start(&ao);

    // Delete overlay after 2.6 s
    lv_timer_create(celeb_hide_cb, 2600, nullptr);
}

// ═════════════════════════════════════════════════════════════════════════════
//  PAGE 1 — GAMEPAD VISUALIZER
// ═════════════════════════════════════════════════════════════════════════════

static void create_gamepad_screen() {
    lv_obj_t *scr = screens[PAGE_GAMEPAD];
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    // Full-screen gamepad image
    lv_obj_t *img = lv_img_create(scr);
    lv_img_set_src(img, &iine_img);
    lv_obj_align(img, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_flag(img, LV_OBJ_FLAG_GESTURE_BUBBLE);

    // Button overlays (transparent until pressed)
    ov_a  = make_circle_overlay(scr, OV_A_X, OV_A_Y, OV_A_R);
    ov_b  = make_circle_overlay(scr, OV_B_X, OV_B_Y, OV_B_R);
    ov_hu = make_circle_overlay(scr, OV_HAT_CX, OV_HAT_U_Y, OV_HAT_R);
    ov_hd = make_circle_overlay(scr, OV_HAT_CX, OV_HAT_D_Y, OV_HAT_R);
    ov_hl = make_circle_overlay(scr, OV_HAT_L_X, OV_HAT_CY, OV_HAT_R);
    ov_hr = make_circle_overlay(scr, OV_HAT_R_X, OV_HAT_CY, OV_HAT_R);

    create_brightness_osd();

    // Status bar — 10px above bottom edge
    lv_obj_t *bar = lv_obj_create(scr);
    lv_obj_set_size(bar, LV_PCT(100), 28);
    lv_obj_align(bar, LV_ALIGN_BOTTOM_MID, 0, -10);
    lv_obj_set_style_bg_color(bar, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_70, 0);
    lv_obj_set_style_border_opa(bar, LV_OPA_0, 0);
    lv_obj_set_style_radius(bar, 0, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(bar, LV_OBJ_FLAG_GESTURE_BUBBLE);

    gp_status_lbl = lv_label_create(bar);
    lv_label_set_text(gp_status_lbl, LV_SYMBOL_BLUETOOTH "  Waiting for gamepad...");
    lv_obj_set_style_text_font(gp_status_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(gp_status_lbl, lv_color_hex(0x888888), 0);
    lv_obj_align(gp_status_lbl, LV_ALIGN_CENTER, 0, 0);

    // Page indicator dot
    lv_obj_t *dot_bar = lv_label_create(scr);
    lv_label_set_text(dot_bar, LV_SYMBOL_BULLET "  . ");
    lv_obj_set_style_text_font(dot_bar, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(dot_bar, lv_color_hex(0x444444), 0);
    lv_obj_align(dot_bar, LV_ALIGN_BOTTOM_RIGHT, -8, -5);
    lv_obj_add_flag(dot_bar, LV_OBJ_FLAG_GESTURE_BUBBLE);
}

// ═════════════════════════════════════════════════════════════════════════════
//  PAGE 2 — SERIAL MONITOR
// ═════════════════════════════════════════════════════════════════════════════

static void create_monitor_screen() {
    lv_obj_t *scr = screens[PAGE_MONITOR];
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x000A00), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    // Title bar
    lv_obj_t *hdr = lv_obj_create(scr);
    lv_obj_set_size(hdr, LV_PCT(100), 36);
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_bg_color(hdr, lv_color_hex(0x001800), 0);
    lv_obj_set_style_bg_opa(hdr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(hdr, lv_color_hex(0x00AA00), 0);
    lv_obj_set_style_border_width(hdr, 0, 0);
    lv_obj_set_style_border_side(hdr, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(hdr, 1, 0);
    lv_obj_set_style_radius(hdr, 0, 0);
    lv_obj_set_style_pad_all(hdr, 0, 0);
    lv_obj_clear_flag(hdr, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *hdr_lbl = lv_label_create(hdr);
    lv_label_set_text(hdr_lbl, LV_SYMBOL_KEYBOARD "  GAMEPAD  MONITOR");
    lv_obj_set_style_text_font(hdr_lbl, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(hdr_lbl, lv_color_hex(0x00FF44), 0);
    lv_obj_align(hdr_lbl, LV_ALIGN_LEFT_MID, 16, 0);

    lv_obj_t *pg_dot = lv_label_create(hdr);
    lv_label_set_text(pg_dot, ".  " LV_SYMBOL_BULLET);
    lv_obj_set_style_text_font(pg_dot, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(pg_dot, lv_color_hex(0x444444), 0);
    lv_obj_align(pg_dot, LV_ALIGN_RIGHT_MID, -12, 0);

    // Log area
    lv_obj_t *log_area = lv_obj_create(scr);
    lv_obj_set_size(log_area, LV_PCT(100), 320 - 36 - 28);
    lv_obj_align(log_area, LV_ALIGN_TOP_MID, 0, 36);
    lv_obj_set_style_bg_color(log_area, lv_color_hex(0x000A00), 0);
    lv_obj_set_style_bg_opa(log_area, LV_OPA_COVER, 0);
    lv_obj_set_style_border_opa(log_area, LV_OPA_0, 0);
    lv_obj_set_style_radius(log_area, 0, 0);
    lv_obj_set_style_pad_left(log_area, 16, 0);
    lv_obj_set_style_pad_top(log_area, 6, 0);
    lv_obj_set_style_pad_right(log_area, 8, 0);
    lv_obj_set_style_pad_bottom(log_area, 4, 0);
    lv_obj_clear_flag(log_area, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(log_area, LV_OBJ_FLAG_GESTURE_BUBBLE);

    int line_h = (320 - 36 - 28 - 10) / MON_LINES;
    for (int i = 0; i < MON_LINES; i++) {
        mon_labels[i] = lv_label_create(log_area);
        lv_label_set_text(mon_labels[i], "");
        lv_obj_set_style_text_font(mon_labels[i], &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(mon_labels[i], lv_color_hex(0x335533), 0);
        lv_obj_align(mon_labels[i], LV_ALIGN_TOP_LEFT, 0, i * line_h);
        lv_obj_add_flag(mon_labels[i], LV_OBJ_FLAG_GESTURE_BUBBLE);
    }

    // Bottom hint bar
    lv_obj_t *hint = lv_obj_create(scr);
    lv_obj_set_size(hint, LV_PCT(100), 28);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(hint, lv_color_hex(0x001000), 0);
    lv_obj_set_style_bg_opa(hint, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(hint, lv_color_hex(0x003300), 0);
    lv_obj_set_style_border_width(hint, 1, 0);
    lv_obj_set_style_border_side(hint, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_radius(hint, 0, 0);
    lv_obj_set_style_pad_all(hint, 0, 0);
    lv_obj_clear_flag(hint, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(hint, LV_OBJ_FLAG_GESTURE_BUBBLE);

    lv_obj_t *hint_lbl = lv_label_create(hint);
    lv_label_set_text(hint_lbl, LV_SYMBOL_LEFT " Swipe: Gamepad View");
    lv_obj_set_style_text_font(hint_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(hint_lbl, lv_color_hex(0x445544), 0);
    lv_obj_align(hint_lbl, LV_ALIGN_CENTER, 0, 0);
}

// ═════════════════════════════════════════════════════════════════════════════
//  Gamepad input → UI update  (called with LVGL lock held)
// ═════════════════════════════════════════════════════════════════════════════

// Hat → which overlays are active
static void apply_hat(uint8_t hat) {
    bool u = (hat==1||hat==2||hat==8);
    bool r = (hat==3||hat==2||hat==4);
    bool d = (hat==5||hat==4||hat==6);
    bool l = (hat==7||hat==6||hat==8);

    static bool prev_u=false, prev_r=false, prev_d=false, prev_l=false;
    if (u != prev_u) { animate_overlay(ov_hu, u, lv_color_hex(0xFFFFFF), LV_OPA_70); prev_u=u; }
    if (d != prev_d) { animate_overlay(ov_hd, d, lv_color_hex(0xFFFFFF), LV_OPA_70); prev_d=d; }
    if (l != prev_l) { animate_overlay(ov_hl, l, lv_color_hex(0xFFFFFF), LV_OPA_70); prev_l=l; }
    if (r != prev_r) { animate_overlay(ov_hr, r, lv_color_hex(0xFFFFFF), LV_OPA_70); prev_r=r; }
}

static void processGamepadInput() {
    if (!gp.fresh) return;
    gp.fresh = false;

    const uint8_t btns = gp.btns;
    static uint8_t prev_btns = 0;
    static uint8_t prev_hat  = HAT_NEUTRAL;

    // A button
    bool a_now = (btns & BTN_A) != 0;
    bool a_prev= (prev_btns & BTN_A) != 0;
    if (a_now != a_prev)
        animate_overlay(ov_a, a_now, lv_color_hex(0xFFFFFF), LV_OPA_70);

    // B button
    bool b_now = (btns & BTN_B) != 0;
    bool b_prev= (prev_btns & BTN_B) != 0;
    if (b_now != b_prev)
        animate_overlay(ov_b, b_now, lv_color_hex(0xFFFFFF), LV_OPA_70);

    // D-pad
    if (gp.hat != prev_hat) {
        apply_hat(gp.hat);
        prev_hat = gp.hat;
    }

    // Status label
    if (gp_status_lbl) {
        lv_label_set_text(gp_status_lbl,
            connected
                ? LV_SYMBOL_BLUETOOTH "  IINE L1161  Connected"
                : LV_SYMBOL_BLUETOOTH "  Waiting for gamepad...");
        lv_obj_set_style_text_color(gp_status_lbl,
            lv_color_hex(connected ? 0x00FF88 : 0x666666), 0);
    }

    // Refresh monitor page if visible
    if (current_page == PAGE_MONITOR)
        mon_refresh_labels();

    prev_btns = btns;
}

// ═════════════════════════════════════════════════════════════════════════════
//  SETUP
// ═════════════════════════════════════════════════════════════════════════════

void setup() {
    Serial.begin(115200);
    delay(600);
    Serial.println("\n=== ESP32-S3 IINE Gamepad Monitor v2.0 ===");

    // Clear monitor buffer
    for (int i = 0; i < MON_LINES; i++) mon_buf[i][0] = '\0';

    bsp_display_cfg_t cfg = {
        .lvgl_port_cfg = ESP_LVGL_PORT_INIT_CONFIG(),
        .buffer_size   = EXAMPLE_LCD_QSPI_H_RES * EXAMPLE_LCD_QSPI_V_RES,
#if LVGL_PORT_ROTATION_DEGREE == 90
        .rotate = LV_DISP_ROT_90,
#elif LVGL_PORT_ROTATION_DEGREE == 270
        .rotate = LV_DISP_ROT_270,
#elif LVGL_PORT_ROTATION_DEGREE == 180
        .rotate = LV_DISP_ROT_180,
#else
        .rotate = LV_DISP_ROT_NONE,
#endif
    };
    bsp_display_start_with_config(&cfg);
    bsp_display_backlight_on();

    // BLE init
    BLEDevice::init("");
    BLEScan *pScan = BLEDevice::getScan();
    pScan->setAdvertisedDeviceCallbacks(new AdvertisedDeviceCallbacks());
    pScan->setInterval(45);
    pScan->setWindow(15);
    pScan->setActiveScan(true);
    pScan->start(0, nullptr, false);

    bsp_display_lock(0);

    // Create screens
    for (int i = 0; i < PAGE_COUNT; i++) {
        screens[i] = lv_obj_create(NULL);
        lv_obj_set_style_bg_opa(screens[i], LV_OPA_COVER, 0);
    }
    create_gamepad_screen();
    create_monitor_screen();

    // Register touch gestures on all screens
    for (int i = 0; i < PAGE_COUNT; i++) {
        lv_obj_add_flag(screens[i], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(screens[i], screen_gesture_cb, LV_EVENT_GESTURE, NULL);
        uint32_t cnt = lv_obj_get_child_cnt(screens[i]);
        for (uint32_t c = 0; c < cnt; c++)
            set_gesture_bubble(lv_obj_get_child(screens[i], c));
    }

    lv_disp_load_scr(screens[PAGE_GAMEPAD]);

    // Show connection waiting overlay
    create_conn_overlay();

    bsp_display_unlock();
    Serial.println("=== UI Ready ===");
}

// ═════════════════════════════════════════════════════════════════════════════
//  LOOP
// ═════════════════════════════════════════════════════════════════════════════

void loop() {
    processBLE();

    // Connection state change
    if (connected != prev_connected) {
        prev_connected = connected;
        if (connected && !celebrated) {
            celebrated = true;
            bsp_display_lock(0);
            show_celebration();
            mon_append("=== CONNECTED ===");
            bsp_display_unlock();
        } else if (!connected) {
            celebrated = false;
            bsp_display_lock(0);
            // Re-show connection overlay if disconnected after use
            if (!conn_overlay) create_conn_overlay();
            if (conn_lbl) lv_label_set_text(conn_lbl, "Disconnected");
            if (conn_sub)  lv_label_set_text(conn_sub,  "Reconnecting...");
            mon_append("=== DISCONNECTED ===");
            mon_refresh_labels();
            bsp_display_unlock();
        }
    }

    // Gamepad input → visuals
    if (gp.fresh) {
        bsp_display_lock(0);
        processGamepadInput();
        bsp_display_unlock();
    }

    // Refresh monitor page periodically (catch appended messages)
    static uint32_t last_mon_refresh = 0;
    if (current_page == PAGE_MONITOR && millis() - last_mon_refresh > 100) {
        last_mon_refresh = millis();
        bsp_display_lock(0);
        mon_refresh_labels();
        bsp_display_unlock();
    }

    // Smooth backlight transition (1% per 10 ms)
    if (current_brightness != target_brightness) {
        current_brightness += (current_brightness < target_brightness) ? 1 : -1;
        bsp_display_brightness_set(current_brightness);
    }

    // Auto-hide brightness OSD
    if (bright_hide_at && millis() > bright_hide_at) {
        bright_hide_at = 0;
        bsp_display_lock(0);
        if (osd_overlay) lv_obj_add_flag(osd_overlay, LV_OBJ_FLAG_HIDDEN);
        bsp_display_unlock();
    }

    delay(10);
}
