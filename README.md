# ESP32-QSPI-BLE-Tetris

ESP32-S3 + 3.5" QSPI 디스플레이로 구동되는 테트리스 게임.
IINE L1161 BLE 게임패드로 조작하며, LVGL 8.3.9 기반 UI를 사용합니다.

---

## 스크린샷

| 실물 | 웹 프리뷰 (`index.html`) |
|------|--------------------------|
| <img src="screenshot1.JPG" width="320"> | <img src="screenshot2.png" width="320"> |

---

## 화면 구성

| 상태 | 설명 |
|------|------|
| **스플래시** | 테트로미노 장식 + "TETRIS" 펄스 애니메이션 + BLE 스캔 상태 표시 |
| **게임 중** | 10×20 보드 (좌) + 사이드바 SCORE / LEVEL / LINES / BLE (우) |
| **라인 클리어** | 채워진 행이 피스 색상 ↔ 흰색으로 플래시 후 페이드 아웃 (400ms) |
| **게임오버** | 점수·레벨 표시 + 레벨별 응원 메시지 + 페이드인 오버레이 |

---

## 조작법

| 입력 | 동작 |
|------|------|
| D-pad ←/→ | 좌우 이동 (꾹 누르면 auto-repeat) |
| D-pad ↓ | 소프트 드롭 |
| D-pad ↑ / A / B | 회전 |
| 아무 버튼 (스플래시) | 게임 시작 |
| B (게임오버) | 재시작 |

---

## 하드웨어

| 항목 | 사양 |
|------|------|
| MCU | ESP32-S3 Dual-Core LX7 @ 240 MHz |
| Flash | 16 MB |
| PSRAM | 8 MB OPI |
| 디스플레이 | 3.5" TFT, AXS15231B, QSPI, 320×480 portrait |
| 컬러 포맷 | RGB565 big-endian |
| 백라이트 | GPIO1, LEDC PWM |
| 게임패드 | IINE L1161 (BLE HID, "Xbox Wireless Controller" 광고명) |

---

## 소프트웨어 스택

```
ESP32_Retro_Game.ino    ← 앱: 스플래시·게임 UI, BLE Central, 게임 루프
tetris.c / tetris.h     ← 테트리스 엔진 (0xjmux/tetris MIT, ESP32 수정판)
         │
    BSP Layer
esp_bsp.c/h             ← QSPI 디스플레이, 백라이트 PWM, 터치 I2C 초기화
display.h               ← 핀 정의, 해상도 (320×480), 컬러 포맷
         │
esp_lcd_axs15231b.c/h   ← AXS15231B QSPI 패널 드라이버 (67-cmd init)
esp_lcd_touch.c/h       ← 정전식 터치 드라이버
         │
lv_port.c/h             ← LVGL ↔ 하드웨어 브릿지 (FreeRTOS, DMA flush, TE vsync)
lv_conf.h               ← LVGL v8.3.9 설정
```

**필수**
- `esp32:esp32` board package v3.3.6
- `lvgl` v8.3.9

---

## 빌드 & 업로드

```bash
# 컴파일
arduino-cli compile \
  --fqbn esp32:esp32:esp32s3:CDCOnBoot=cdc,FlashSize=16M,PartitionScheme=app3M_fat9M_16MB,PSRAM=opi \
  .

# 업로드 (포트는 환경에 따라 조정)
arduino-cli upload \
  -p /dev/cu.usbmodem1101 \
  --fqbn esp32:esp32:esp32s3:CDCOnBoot=cdc,FlashSize=16M,PartitionScheme=app3M_fat9M_16MB,PSRAM=opi \
  .

# 시리얼 모니터
arduino-cli monitor -p /dev/cu.usbmodem1101 -c baudrate=115200
```

> 업로드 실패 시 보드의 **Boot + RST** 버튼을 동시에 눌러 부트로더 모드로 진입

---

## BLE 연결

**IINE L1161** — BLE HID Central로 자동 스캔·연결 (5초마다 재시도)

| 항목 | 값 |
|------|-----|
| 광고 이름 | `Xbox Wireless Controller` |
| HID Service UUID | `0x1812` |
| 보안 | `ESP_LE_AUTH_BOND` |
| Report 크기 | 17 bytes |
| D-pad / HAT | `report[12]` |
| 버튼 | `report[13]` |

---

## 파일 구성

```
ESP32_Retro_Game/
├── ESP32_Retro_Game.ino    # 메인 펌웨어
├── tetris.h                # 테트리스 엔진 헤더
├── tetris.c                # 테트리스 엔진 구현
├── esp_bsp.c/h             # BSP (디스플레이 + 터치 초기화)
├── esp_lcd_axs15231b.c/h   # QSPI 패널 드라이버
├── esp_lcd_touch.c/h       # 터치 드라이버
├── lv_port.c/h             # LVGL 포트
├── lv_conf.h               # LVGL 설정
├── display.h               # 핀/해상도 정의
├── bsp_err_check.h         # ESP-IDF 에러 매크로
└── CLAUDE.md               # Claude Code 작업 가이드
```

---

## 테트리스 엔진 수정 사항

원본 [0xjmux/tetris](https://github.com/0xjmux/tetris) (MIT) 대비 변경점:

- 보드 크기: 10×20 (320×480 디스플레이에 맞게, `#ifdef ESP_PLATFORM` 8열 오버라이드 제거)
- `get_elapsed_us`: `tv_sec` 포함 계산으로 초 경계 타이밍 버그 수정
- `create_game`: `last_gravity_tick_usec` 초기화 추가
- 초기 낙하 속도: 0.5초/칸 (`GRAVITY_TICK_RATE_INITIAL = 500000`)
