# WL_wt 현장 유지보수 도구 (PC 앱)

계량기 UART(USART2 / PA2·PA3)로 접속해 **설정 조회·변경, 공장 초기화, 펌웨어 업데이트**를
수행하는 현장 설치자용 GUI 도구입니다.

- 실행 환경: Windows 10/11 (Python 3.9+ 또는 빌드된 exe)
- 접속: USB-시리얼 **3.3V TTL** (PC TX→PA3, PC RX→PA2, GND 공통)
- 통신: 앱 모드 **115200 8N1**, 펌웨어 기록 **115200 8E1** (자동 전환)

## 빌드 방법 (Anaconda)

```
1) setup_env.bat   → conda env "wlwt_field" 생성 (최초 1회)
2) build_exe.bat   → dist\WLWT_FieldTool.exe 생성
3) run_app.bat     → 소스에서 바로 실행 (개발/확인용)
```

수동으로 하려면 Anaconda Prompt 에서:

```
conda env create -f environment.yml
conda activate wlwt_field
pyinstaller --onefile --noconsole --name WLWT_FieldTool wlwt_field_tool.py
```

자세한 절차와 문제 해결은 `CONDA_BUILD_GUIDE.md` 참조.

## 실행 전 준비

| 항목 | 내용 |
|---|---|
계량기 선 | **분리 필수** (같은 버스 충돌 방지) |
STM32CubeProgrammer | 펌웨어 업데이트 시 필요 (ST 공식 사이트에서 설치) |
배터리 | 2.7V 미만이면 펌웨어 업데이트 차단 (경고 후 확인 시 진행) |

## 사용 순서

1. **연결 준비** — 포트 선택 후 [포트 열기]
2. **장치 진입** — 자석을 3초 대고 뗀 뒤, 삐 소리 후 3초 안에 [장치 진입 시도]
3. **상태 확인** — [설정 읽기] 로 현재 값 확인
4. **설정 변경** — 값 수정 후 [적용] (단말이 검증 후 저장·재확인)
5. **공장 초기화** — 필요한 경우에만. 설정만 / 전체(검침 이력 포함)
6. **펌웨어 업데이트** — 파일 선택 후 [시작]. 소거→기록→검증 단계가 표시됨

## 펌웨어 업데이트 절차 (내부 동작)

```
[시작] → 장치에 FW 명령 → BOOT0 SET → 1초 대기 → 리셋
       → PC: 포트를 8E1 로 전환
       → STM32CubeProgrammer CLI 실행 (-e all -w fw.bin 0x08000000 -v -rst)
       → 소거(20%) → 기록(35~90%) → 검증(95%) → 완료(100%)
       → 포트 8N1 복원 → 장치 재진입 → 버전 확인
```

## 실패 시 대응

| 증상 | 조치 |
|---|---|
장치 무응답 | 자석으로 다시 리셋 후 재시도 (30초 간격, 3회까지) |
포트 안 열림 | 다른 프로그램이 COM 포트 점유 중인지 확인 |
기록 실패 | **케이블 그대로** 재시도 (ROM 부트로더는 항상 살아 있음) |
버전 미확인 | 자석으로 재진입 → 3단계에서 `fw_ver` 확인 |

## 프로토콜 (펌웨어 구현 규격)

라인 기반 ASCII. 모든 응답은 `\r\n` 종료.

| PC → | 장치 → | 의미 |
|---|---|---|
`WLWT\x01\x00\r\n` | `WLWT-READY\r\n` | 매직 / 유지보수 모드 확인 |
`CFG\r\n` | `OK\r\n` + `key=value` 줄들 + `.\r\n` | 설정 전체 조회 |
`GET <key>\r\n` | `OK <value>\r\n` | 개별 조회 (모든 키 지원) |
`SET <key> <value>\r\n` | `OK\r\n` / `ERR <코드> <사유>\r\n` | 설정 변경 |
`ERASE CFG|ALL\r\n` | `CONFIRM <토큰>\r\n` | 초기화 1단계 |
`CONFIRM <토큰>\r\n` | `OK\r\n` | 초기화 2단계 |
`FW\r\n` | `WLWT-FW\r\n` → 리셋 | BOOT0 진입 |
`EXIT\r\n` | `BYE\r\n` → 리셋 | 세션 종료 |

### config 키

`fw_ver, dev_serial, imei, imsi, iccid, metering_h, reporting_h, spread_h,
ack_wait, ack_timeout_s, ack_poll_100ms, delete_after_send, night_only,
night_start, night_end, rsrp, batt_mv, rec_count, log_level, reset_enable`

- `batt_mv` 는 **밀리볼트 정수**입니다 (예: `3592` = 3.59V).
- `serial_no` 는 **숫자 10자리**입니다 ([DEV-SERIAL20 2026-12-29]) — 우편3 + 망·통신사1(1~7) + 일련번호6, 예: `SET serial_no 0621000123`. 우편 `000`·통신사 `0/8/9`·일련번호 `000000` 은 거부됩니다. 20자리 전체 주입(양산)은 `SET dev_serial <20자리>` 를 사용합니다.
- `rsrp` 는 dBm 정수, 값이 없으면 `n/a` 를 반환합니다.

## 주의

- 자석 리셋은 **POR** 을 유발해 provisioning 캐시가 초기화됩니다.
  부팅이 15~20초 길어지고 배터리를 소모하므로 **재시도는 간격을 두십시오.**
- 진입 창은 **피에조 신호 시점부터 3초**입니다.
