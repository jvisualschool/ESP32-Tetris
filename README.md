# ESP32 BLE Monitor CC

ESP32-S3 기반 BLE 게임패드 시각화 디스플레이 프로젝트.
IINE L1161 컨트롤러와 BLE로 연결하여 버튼 입력을 3.5인치 TFT 디스플레이에 실시간 표시합니다.

---

## 스크린샷

| 실물 | 브라우저 미리보기 |
|------|------------------|
| ![hardware](screenshot/screenshot1.JPG) | ![preview](screenshot/screenshot2.png) |

---

## 화면 구성

| 페이지 | 설명 |
|--------|------|
| **Page 1 — Gamepad** | 컨트롤러 이미지 위에 버튼 눌림을 반투명 글로우로 표시 |
| **Page 2 — Monitor** | 게임패드 이벤트를 터미널 스타일 12줄 롤링 로그로 표시 |

- **좌우 스와이프** → 페이지 전환
- **상하 스와이프** → 화면 밝기 ±20% (5단 세그먼트 OSD)
- **BLE 연결 대기** → 상단 레이어에 블루투스 아이콘 + 스캔 메시지
- **연결 성공** → 초록 플래시 + "CONNECTED !" + 별 파티클 애니메이션

---

## 하드웨어

| 항목 | 사양 |
|------|------|
| MCU | ESP32-S3 Dual-Core LX7 @ 240 MHz |
| Flash | 16 MB |
| PSRAM | 8 MB OPI |
| 디스플레이 | 3.5" TFT, AXS15231B, QSPI, 320×480 (90° 회전 → 480×320) |
| 컬러 포맷 | RGB565, `LV_COLOR_16_SWAP=1` (big-endian) |
| 백라이트 | GPIO1, LEDC PWM |
| 터치 | I2C (SCL=GPIO8, SDA=GPIO4) |

---

## 소프트웨어 스택

```
ESP32_BLE_Monitor.ino   ← 앱: UI + BLE Central 로직
         │
    BSP Layer
   esp_bsp.c/h             ← QSPI 디스플레이, 백라이트 PWM, 터치 I2C 초기화
   display.h               ← 핀 정의, 해상도, 컬러 포맷
         │
   esp_lcd_axs15231b.c/h   ← AXS15231B QSPI 패널 드라이버 (67-cmd init)
   esp_lcd_touch.c/h       ← 정전식 터치 드라이버
         │
   lv_port.c/h             ← LVGL ↔ 하드웨어 브릿지 (FreeRTOS, DMA flush, TE vsync)
   lv_conf.h               ← LVGL v8.3.9 설정
```

**필수 라이브러리**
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
  -p /dev/cu.usbmodem2101 \
  --fqbn esp32:esp32:esp32s3:CDCOnBoot=cdc,FlashSize=16M,PartitionScheme=app3M_fat9M_16MB,PSRAM=opi \
  .

# 시리얼 모니터
arduino-cli monitor -p /dev/cu.usbmodem2101 -c baudrate=115200
```

> 업로드 실패 시 보드의 **Boot + RST** 버튼을 동시에 눌러 부트로더 모드로 진입

---

## 이미지 변환

컨트롤러 배경 이미지(`IINE2.gif`)를 LVGL RGB565 C 배열로 변환합니다.

```bash
python3 convert_iine.py
```

- 출력: `iine_img.h` (307 KB, 480×320 RGB565 big-endian)
- 미리보기: `preview_iine.png`

---

## BLE 연결 대상

**IINE L1161** (Xbox Wireless Controller 모드)

| 항목 | 값 |
|------|-----|
| HID Service UUID | `0x1812` |
| 보안 | `ESP_LE_AUTH_BOND` |
| Report 크기 | 17 bytes |
| 조이스틱 X | `report[1]` |
| 조이스틱 Y | `report[2]` |
| D-pad / HAT | `report[12]` |
| 버튼 | `report[13]` |

---

## 브라우저 미리보기

`index.html`을 브라우저로 열면 오버레이 위치를 확인하고 클릭/키보드로 눌림 효과를 테스트할 수 있습니다.

```
키보드: ←↑↓→  +  A / B
```

---

## 파일 구성

```
ESP32_BLE_Monitor/
├── ESP32_BLE_Monitor.ino   # 메인 펌웨어
├── esp_bsp.c/h                # BSP (디스플레이 + 터치 초기화)
├── esp_lcd_axs15231b.c/h      # QSPI 패널 드라이버
├── esp_lcd_touch.c/h          # 터치 드라이버
├── lv_port.c/h                # LVGL 포트
├── lv_conf.h                  # LVGL 설정
├── display.h                  # 핀/해상도 정의
├── iine_img.h                 # 변환된 배경 이미지 (auto-generated)
├── convert_iine.py            # GIF → RGB565 변환 스크립트
├── IINE2.gif                  # 원본 컨트롤러 이미지
├── preview_iine.png           # 변환 미리보기
├── index.html                 # 브라우저 오버레이 미리보기
└── screenshot/
    ├── screenshot1.JPG        # 실물 동작 사진
    └── screenshot2.png        # 브라우저 미리보기 화면
```
