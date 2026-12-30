#ifndef APP_BUILD_CONFIG_H
#define APP_BUILD_CONFIG_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

/**
 * @file    app_build_config.h
 * @brief   Application-wide build configuration and constant definitions.
 */

#define APP_FALSE                                   (0u)
#define APP_TRUE                                    (1u)

#define APP_NAME_STRING                             "WaterLink"

///////////////////////////////////////////////////////////////////////////////////////////////////////
/* ================================================================
 *  EPC Test Mode (시험용 빌드 옵션)
 * ================================================================ */
#define APP_EPC_TEST_MODE_ENABLE                    (APP_FALSE)   /* 1:시험 코드 포함, 0:완전 제거 */

#if (APP_EPC_TEST_MODE_ENABLE == APP_TRUE)
#define APP_EPC_LOG_TAG                             "EPC"
#define APP_SELFDIAG_LOG_TAG                        "SELFDIAG"   /* 신규: TEST3 자가진단 전용 로그 태그 */

#define APP_EPC_ACTIVE_TEST_ID                      (7)   /* 1:시험1, 2:시험2, 3:시험3(자가진단), 7:시험7(통신파라미터), 12:시험12(전원이상/복구) */

#if (APP_EPC_ACTIVE_TEST_ID == 1u)
#define APP_EPC_TEST_ID_STRING                      "TEST1"
#define APP_EPC_TEST1_METERING_PERIOD_SEC           (10u)

#elif (APP_EPC_ACTIVE_TEST_ID == 2u)
#define APP_EPC_TEST_ID_STRING                      "TEST2"
#define APP_EPC_TEST2_METERING_PERIOD_SEC           (10u)

#elif (APP_EPC_ACTIVE_TEST_ID == 3u)                              
#define APP_EPC_TEST_ID_STRING                      "TEST3"
#define APP_EPC_TEST3_SELFDIAG_PERIOD_SEC           (10u)  /* 자가진단 반복 주기(초) */
#define APP_EPC_TEST3_DUT_LABEL                     "SAMPLE-03"  /* SAMPLE-01:DUT-C, SAMPLE-02:DUT-B, SAMPLE-03:DUT-A 시료 식별 라벨: 보드마다 값 변경 */
#define APP_EPC_TEST3_WATCHDOG_DISABLE_EXTERNAL_FEED (APP_FALSE) /* DUT-C 외부 watchdog test . APP_TRUE:watchdog no feed*/

#elif (APP_EPC_ACTIVE_TEST_ID == 7u)
#define APP_EPC_TEST_ID_STRING                      "TEST7"

/* ----------------------------------------------------------------
 *  TEST7: 시험 조건 전송 주기 단축 (서비스/관리 전송: 1시간 -> 10분)
 *  App_FsmTxScheduleCheckDue / EnsureInitialized / ConsumeDueNow 에서
 *  #ifdef 로 참조하는 디버그 오버라이드 매크로. periodHours(EEPROM)보다
 *  우선 적용되어 다음 due 시각 계산까지 그대로 반영된다.
 * ---------------------------------------------------------------- */
#define APP_EPC_TEST7_TX_PERIOD_MIN                 (2u)   /* 시험 조건 전송 주기(분) */
#define APP_DEBUG_TX_PERIOD_MS                       (APP_EPC_TEST7_TX_PERIOD_MIN * 60000u)   /* service TX */
#define APP_DEBUG_MGMT_TX_PERIOD_MS                  (APP_EPC_TEST7_TX_PERIOD_MIN * 60000u)   /* management TX */

#define APP_EPC_TEST7_METERING_PERIOD_MIN (1u)  /* 검침 주기(분) */
#define APP_DEBUG_METER_PERIOD_MS   (APP_EPC_TEST7_METERING_PERIOD_MIN * 60000u)

#elif (APP_EPC_ACTIVE_TEST_ID == 12u)
#define APP_EPC_TEST_ID_STRING                      "TEST12"

/* ----------------------------------------------------------------
 *  TEST12: 전원 이상 및 복구 신뢰성
 *  부팅 카운터(EEPROM) 읽기 -> +1 증가 -> 저장 -> 판정 로그 출력까지만
 *  수행하고, MX_WWDG_Init() 호출 이전에 정지한다(워치독 미기동 상태).
 *  -> 이후 전원 재인가(리셋)만이 다음 사이클을 유발하는 유일한 트리거.
 * ---------------------------------------------------------------- */
#define APP_EPC_TEST12_UART_FLUSH_DELAY_MS           (50u)

#endif
#endif
///////////////////////////////////////////////////////////////////////////////////////////////////////
/* ============================================================
 *  [FW-UPD] NB-IoT OTA 펌웨어 업데이트 (6.9) 빌드 스위치
 *  - 기본: #undef (비활성) -- 관련 코드/AT 명령 등록/리셋 동작이 모두
 *    컴파일에서 제거되어 바이너리에 남지 않는다.
 *  - 활성화: 아래 주석을 해제한다 (#define). 부트로더 사이드
 *    (SUPPORT_BOOTLOADER_UPDATE)와 별개 스위치다.
 * ============================================================ */
/* [DBG-NBIOT-ALWAYS-ON] 벤치 시험용: NB-IoT 모듈 전원(EN)을 항상 ON 으로 유지한다.
 * 1 로 두면 App_GpioLpSetNbiotPowered(0) 요청을 무시하고 EN/NRST 를 계속 구동하며,
 * STOP 진입 시에도 NB-IoT 인터페이스를 격리하지 않는다.
 * 부작용: 소프트웨어 파워사이클(App_HwNbiotPowerCycle)이 실제 전원을 못 끊으므로
 * 모듈 무응답 복구 경로가 동작하지 않고, STOP 구간에서도 모듈 대기전류가 소모된다.
 * 출하 빌드는 반드시 0. */
//TODO del . debug
#define APP_DEBUG_NBIOT_ALWAYS_ON                   (APP_FALSE)

/* [DBG-NO-STOP] 벤치 시험용: STOP(딥슬립) 진입을 실제로 수행하지 않고 active wait 로
 * 대체한다. 1 이면 STOP 직전에 준비/알람 무장은 그대로 하되 CPU 를 재우지 않고,
 * RTC 알람 플래그가 뜰 때까지 WWDG 를 계속 먹이며 대기한다. 대기 후의 복구/웨이크
 * 처리 경로는 실 STOP 과 동일하므로 FSM 스케줄 동작은 바뀌지 않는다.
 * 부작용: 대기 구간 소모전류가 STOP 대비 수 mA 수준으로 커진다(벤치 전원 전용).
 * 출하 빌드는 반드시 (0). */
//TODO del . debug
#define APP_DEBUG_NO_STOP                           (APP_FALSE)
#define APP_DEBUG_NO_STOP_WAIT_SLICE_MS             (50u)
#define APP_DEBUG_NO_STOP_WAIT_MAX_MS               (7200000u)   /* 2h: 최장 정기 주기 상한 */

/* [FOTA 2026-11-24] 기기(앱) FOTA 제공 여부 — 단일 마스터 스위치.
 *  0 = 미제공(기본). 부트로더 UDP 다운로드(boot_udp_dl.c)와 앱측 6.9 FW_BEGIN
 *      처리 코드가 전부 컴파일에서 제외되어 바이너리에 남지 않는다.
 *  1 = 제공. 아래 APP_NBIOT_FW_UPD_ENABLE 이 자동으로 켜진다.
 *  ※ 모듈(BC95) FOTA — AT+QLWFOTAIND / QLWEVTIND:5 hold — 는 모뎀 벤더 기능으로
 *    이 스위치와 무관하다(아래 APP_MODULE_DFOTA_URC_ENABLE 이 따로 제어). */
#define APP_SUPPORT_FOTA                           (0)
#if (APP_SUPPORT_FOTA == 1)
#define APP_NBIOT_FW_UPD_ENABLE                     (1)
#endif
 
/* [DFOTA-SWITCH 2026-11-26] 모듈(BC95-GV) DFOTA 대응 기능 전체 마스터 스위치.
 *  모듈 FOTA 는 모뎀 벤더 기능이라 서버가 개시하면 모듈이 스스로 delta 를 받고
 *  REBOOT_CAUSE_SECURITY_FOTA_UPGRADE 로 리부트한다. 아래 코드는 그 개시를 URC 로
 *  통보받았을 때 단말이 모듈 제어(AT 송신/리셋/전원차단)를 멈추고 완료를 기다리는
 *  보호 로직 전체를 담당한다.
 *   APP_FALSE (기본 = 0) : 관련 로직을 컴파일에서 제외한다. 호출부는 무동작/FALSE
 *                          스텁을 보게 되며, AT+QLWFOTAIND=0 으로 URC 보고도 끈다.
 *   APP_TRUE  (= 1)      : 기존 DFOTA 대응 로직 전체를 포함한다.
 *  ※ 장치(앱) FOTA 는 위 APP_SUPPORT_FOTA 마스터 스위치로 별도 제어한다. */
#define APP_SUPPORT_DFOTA                           (0)

#if (APP_SUPPORT_DFOTA == 1)
#define APP_MODULE_DFOTA_URC_ENABLE                 (APP_TRUE)
#else
#define APP_MODULE_DFOTA_URC_ENABLE                 (APP_FALSE)
#endif

/* [DFOTA-GUARD 2026-11-26] DFOTA hold 상한(분). 0 = 무제한(재부팅 배너까지).
 *  APP_SUPPORT_DFOTA == 0 이면 실제로 사용되지 않는다(참조 매크로만 유지). */
#define APP_MODULE_DFOTA_HOLD_TIMEOUT_MIN           (30u)

#if (APP_MODULE_DFOTA_URC_ENABLE == APP_TRUE)
/* [MOD-DFOTA 2026-11-25] 모듈 DFOTA URC 수신 대기 창(초). 0 = 창 없음(출하 기본).
 *  창 길이만큼 세션 종료가 늦어져 소모전류/주기 예산이 늘어난다. */
#define APP_MODULE_DFOTA_LISTEN_SEC                 (10*60u)

/* [DFOTA-MCURST 2026-12-08] 모듈 FOTA 완료(재부팅 배너 확인) 후 MCU(앱) 소프트 리셋 여부.
 *  0 = 미수행. 업데이트된 모듈 상태로 이번 세션을 계속 진행한다.
 *  1 = 수행(기본). 모듈 업그레이드는 모듈 NV 설정(AUTOCONNECT 등)을
 *      기본값으로 되돌리므로, 재부팅해 부팅 시퀀스의 provisioning/steering 을 다시 태운다. */
#define APP_MODULE_DFOTA_MCU_RESET_AFTER_UPDATE     (1)
#define APP_MODULE_DFOTA_MCU_RESET_DELAY_MS         (200u)
#endif //(APP_MODULE_DFOTA_URC_ENABLE == APP_TRUE)
 
/* f/w 버전 체계: "0x71.5.1" (major=0x71, minor, patch).
 * 바이너리 2바이트 필드(NFC 서울/검침 서버 포맷 firmwareVersion)는 major, minor만
 * 전송(0x71, 5) — patch는 문자열(로그/QREP)에서만 표기된다. */
/* [FW-VER-STR 2026-12-02] 버전 문자열을 숫자 정의에서 자동 생성한다.
 * 종전에는 숫자 3개와 문자열 "0x71.5.1" 을 따로 관리해, 버전을 올릴 때
 * 한쪽만 고치면 부팅 로그/QREP/MCLI 표시가 서로 어긋났다.
 *
 * 주의: 전처리 문자열화(#)는 토큰을 그대로 옮기므로 접미사(u)·괄호가 있으면
 *       "(0x71)" 처럼 찍힌다. 그래서 숫자 원본(TOKEN)은 접미사와 괄호 없이 두고,
 *       타입이 필요한 곳에서는 사용처의 (uint8_t)/(unsigned) 캐스트로 처리한다.
 *       MAJOR 는 "0x71" 처럼 헥스 리터럴로 유지해야 문자열 앞에 "0x" 가 붙는다.
 *       MINOR/PATCH 는 10진 리터럴이다. */
#define APP_FW_VERSION_MAJOR_TOKEN                  0x71
#define APP_FW_VERSION_MINOR_TOKEN                  5
#define APP_FW_VERSION_PATCH_TOKEN                  1

#define APP_FW_VER_STRINGIFY_(x)                    #x
#define APP_FW_VER_STRINGIFY(x)                     APP_FW_VER_STRINGIFY_(x)

#define APP_FW_VERSION_MAJOR                        (APP_FW_VERSION_MAJOR_TOKEN)
#define APP_FW_VERSION_MINOR                        (APP_FW_VERSION_MINOR_TOKEN)
#define APP_FW_VERSION_PATCH                        (APP_FW_VERSION_PATCH_TOKEN)

/* -> "0x71.5.1" (major 헥스 + minor.patch 10진) */
#define APP_FW_VERSION_STRING \
    APP_FW_VER_STRINGIFY(APP_FW_VERSION_MAJOR_TOKEN) \
    "." APP_FW_VER_STRINGIFY(APP_FW_VERSION_MINOR_TOKEN) \
    "." APP_FW_VER_STRINGIFY(APP_FW_VERSION_PATCH_TOKEN)
 
/* [DNS-ONLY 2026-12-03] DNS 경로만 사용한다. 서버 호스트는 device config 의 런타임
 * 값(App_DeviceConfigGetServerDomain)이 우선이고, 아래 define 은 기본값이다.
 * 종전 NBIOT_SUPPORT_DNS 스위치는 항상 정의된 채 #else 가 죽은 코드였으므로 제거했다. */
#define APP_MGMT_SERVER_DOMAIN        "acorp2.iptime.org" //TODO test server
//#define APP_MGMT_SERVER_DOMAIN        "dev-aro.com" //TODO test server
//#define APP_SERVICE_SERVER_DOMAIN     "acorp2.iptime.org" //TODO test server
//#define APP_SERVICE_SERVER_DOMAIN     "dev-aro.com" //TODO test server
#define APP_QUALITY_REPORT_DOMAIN       "acorp2.iptime.org" //TODO test server

//#define APP_MGMT_SERVER_DOMAIN        "59.27.15.61" //fix. our mgmt server 
#define APP_SERVICE_SERVER_DOMAIN     "59.27.15.61" //nofix. our service server
//#define APP_QUALITY_REPORT_DOMAIN     "10.120.182.10" //fix. LGU server
#define APP_MGMT_SERVER_PORT           (6001u)  //fix. our mgmt server port
#define APP_SERVICE_SERVER_PORT        (7001u)  //nofix. our service server port
#define APP_QUALITY_REPORT_PORT        (50000u) //fix. LGU server port

/* [DEVCFG-NET 2026-12-03] 서버 접속 기본값. device config(devcfg[64..121])에
 * 저장된 값이 없을 때만 쓰인다. MCLI `set server_domain` / `set service_port` 등으로
 * 현장에서 바꿀 수 있고, 저장값이 있으면 그 값이 우선한다. */
#define APP_DEFAULT_SERVER_DOMAIN      APP_SERVICE_SERVER_DOMAIN
#define APP_DEFAULT_SERVICE_PORT       APP_SERVICE_SERVER_PORT
#define APP_DEFAULT_MGMT_DOMAIN        APP_MGMT_SERVER_DOMAIN
#define APP_DEFAULT_MGMT_PORT          APP_MGMT_SERVER_PORT
#define APP_DEFAULT_QREP_PORT          APP_QUALITY_REPORT_PORT
#define APP_DEFAULT_QREP_DOMAIN        APP_QUALITY_REPORT_DOMAIN
/* [PLATFORM-CFG 2026-12-04] 플랫폼(LGU) 등록 서버/포트 기본값.
 * EEPROM device config 에 저장되며 MCLI `platform_domain` / `platform_port` 로 바꾼다. */
#define APP_BC95_PLATFORM_LGU_SERVER_IP_STRING      "lbk.onem2mstp.uplus.co.kr"
#define APP_BC95_PLATFORM_LGU_SERVER_PORT             (5783u)
//#define APP_BC95_PLATFORM_LGU_SERVER_IP_STRING      "mef.onem2mstp.uplus.co.kr"
//#define APP_BC95_PLATFORM_LGU_SERVER_PORT           (443u)
#define APP_DEFAULT_PLATFORM_DOMAIN    APP_BC95_PLATFORM_LGU_SERVER_IP_STRING
#define APP_DEFAULT_PLATFORM_PORT      APP_BC95_PLATFORM_LGU_SERVER_PORT

/* BC95-GV board-aligned platform provisioning defaults */
#define APP_BC95_PLATFORM_LGU_BOOTSTRAP_MODE        "BS"            //fix
#define APP_BC95_PLATFORM_LGU_LWM2M_MODE            "LWM2M"         //fix
#define APP_BC95_PLATFORM_LGU_EPNS_STRING           "ASN_CSE-D-8931f40c9a-ADJ1"
/* [SERVCODE-CFG 2026-12-15] LG U+ 플랫폼 서비스 코드. AT+QLWEPNS=0,<code> 에 들어간다.
 * 종전에는 이 매크로가 유일한 값이었으나, 이제 EEPROM(devcfg[226..229])에서 읽는다.
 * 이 매크로는 "기본값" 이며 PC 툴(platform_servcode) / MCLI 로 현장에서 바꿀 수 있다.
 * 규칙: 정확히 4자, 영문 대문자/숫자만(특수문자 불가). 슬롯이 비면 이 값이 쓰인다. */
#define APP_BC95_PLATFORM_LGU_SERVCODE_STRING       "ADJ1"          //default. service-code
#define APP_BC95_PLATFORM_LGU_MODEL_STRING          "ACO-WT-NB26"     //fix. device name
//realtime 생성.
//#define APP_BC95_PLATFORM_LGU_MBSPS_STRING          "ADJ1,4323800010,01226680136,919592,ACO-WT-NB26" //QLWMBSPS:<serv_code>,<ser_no>,<ctn>,<iccid>,<model>
#define APP_BC95_PLATFORM_LGU_NBAND_STRING          "5"
/* boot info banner ([[BootInfo]]) : 단말 정적 정보. 모듈 동적 정보는 AT 조회, 실패 시 아래 폴백 상수 사용 */
#define APP_BOOT_INFO_DEVICE_MODEL_STRING           APP_BC95_PLATFORM_LGU_MODEL_STRING /* 단말 모델명 */
#define APP_BOOT_INFO_MODULE_NAME_STRING            "BC95-GV"               /* 폴백: AT+CGMM 실패 시 */
#define APP_BOOT_INFO_MODULE_FW_STRING              "BC95GVBAR02A02_LGU"    /* 폴백: AT+QGMR 실패 시 */
#define APP_BOOT_INFO_MODULE_MAKER_STRING           "Quectel"               /* 폴백: AT+CGMI 실패 시 */

#define APP_SUPERLOOP_IDLE_DELAY_MS                 (1u)

#define APP_DEFAULT_RTC_YEAR                        (2026)
#define APP_DEFAULT_RTC_MONTH                       (1)
#define APP_DEFAULT_RTC_DAY                         (1)
#define APP_DEFAULT_RTC_HOUR                        (0)
#define APP_DEFAULT_RTC_MIN                         (0)
#define APP_DEFAULT_RTC_SEC                         (0)

#define APP_CLOCK_MSI_RANGE_BOOT                    RCC_MSIRANGE_5
#define APP_CLOCK_SYSCLK_BOOT_HZ                    (2097000u)
#define APP_CLOCK_HCLK_BOOT_HZ                      (APP_CLOCK_SYSCLK_BOOT_HZ)
#define APP_CLOCK_PCLK1_BOOT_HZ                     (APP_CLOCK_SYSCLK_BOOT_HZ)
#define APP_CLOCK_PCLK2_BOOT_HZ                     (APP_CLOCK_SYSCLK_BOOT_HZ)
#define APP_CLOCK_FLASH_LATENCY_BOOT                FLASH_LATENCY_0
#define APP_CLOCK_LSE_NOMINAL_HZ                    (32768u)
#define APP_CLOCK_LSE_DRIVE                         RCC_LSEDRIVE_MEDIUMHIGH
/* RV3032 CLKOUT(32.768kHz)을 LSE 소스로 사용: APP_TRUE=LSE bypass(외부 클럭 입력),
   APP_FALSE=보드 크리스털 발진(기존 동작). bypass에서는 LSEDRV가 무의미함 */
#define APP_CLOCK_LSE_BYPASS_ENABLE                 (APP_TRUE) /* V0.4 board: RV-3032 CLKOUT supplies 32.768kHz to LSE input */
/* [V0.4 eRTC] RV-3032 CLKOUT(32.768kHz) 확인을 I2C1로 수행. V0.3 보드(RV-3032 없음)에서는
 * I2C NACK -> 자동 스킵(LSI 유지)하므로 단일 빌드로 혼재 운용 가능. */
#define APP_ERTC_ENABLE                             (APP_TRUE)
#define APP_CLOCK_LSI_NOMINAL_HZ                    (APP_CLOCK_LSE_NOMINAL_HZ)
#define APP_CLOCK_SYSTICK_HZ                        (1000u)
#define APP_CLOCK_LSE_READY_TIMEOUT_MS              (8000u)
#define APP_CLOCK_LSE_RETRY_COUNT                   (3u)
#define APP_CLOCK_LSE_RETRY_OFF_DELAY_MS            (100u)
#define APP_CLOCK_LSE_RETRY_ON_DELAY_MS             (500u)
#define APP_CLOCK_LSE_POST_READY_SETTLE_MS          (300u)
/* 부팅 시 LSE를 블로킹 대기하지 않기 위한 백그라운드 정책 (신규) */
#define APP_CLOCK_LSE_BG_POLL_PERIOD_MS              (200u)
#define APP_CLOCK_LSE_BG_TOTAL_TIMEOUT_MS            (10000u)
#define APP_CLOCK_LSE_CSS_ARM_DELAY_MS              (2000u)  /* 전환 후 CSS 무장 전 추가 안정화 대기 */
#define APP_CLOCK_LSE_CSS_ARM_RECHECK_MS            (50u)    /* 안정화 대기 중 LSERDY 재확인 주기 */

#define APP_DEBUG_UART_TIMEOUT_MS                   (100u)
#define APP_DEBUG_CONSOLE_RX_LINE_SIZE              (64u)
#define APP_DEBUG_CONSOLE_EOL                       "\r\n"
#define APP_LOG_BUFFER_SIZE                         (192u)
#define APP_LOG_HEXDUMP_BYTES_PER_LINE              (16u)

/* [PROD-PER-CONFIG 2026-12-21] 이 값은 IDE 구성별 -D 로 정한다.
 *   App128 / Boot+App128 : -DAPP_BUILD_IS_PRODUCTION=APP_TRUE   (128KB 부품 양산)
 *   그 외(192KB, Debug 등): -DAPP_BUILD_IS_PRODUCTION=APP_FALSE  (디버깅 허용)
 *  종전에는 여기서 무조건 (APP_FALSE) 로 덮어써서 -D 가 무효였다
 *  (컴파일러 경고 "redefined" 후 헤더 값이 이겼다). 그래서 #ifndef 로 감싼다.
 *  -D 가 없을 때(구성 누락·외부 빌드)의 기본값은 디버깅 가능한 APP_FALSE. */
#ifndef APP_BUILD_IS_PRODUCTION
#define APP_BUILD_IS_PRODUCTION                     (APP_FALSE) //if true. change swd&debug pin -> analog input.(=disable swd&debug).
#endif

#if (APP_BUILD_IS_PRODUCTION == APP_TRUE)
/* [STORAGE-MODE 0164] 창고(출하 대기) 모드 - 활성 스위치.
 * 0(기본) = 종전 동작. 이 패치의 상태기/게이트 코드는 컴파일에서 제외된다.
 * 1       = 활성. (0163 의 [[MeterProbeFront]] 실측 위치 변경 위에서 동작)
 * 빌드 옵션으로 덮어쓸 수 있게 #ifndef 로 둔다(-DAPP_STORAGE_MODE_ENABLE=1). */
#define APP_STORAGE_MODE_ENABLE   APP_TRUE
/* APP_TRUE: APP_LOGT/D/I 호출과 포맷 문자열을 빌드에서 제거(flash 절감). SWD 핀 설정과 무관. 검증용 빌드는 APP_FALSE. */
#define APP_LOG_STRIP_VERBOSE                       (APP_TRUE) //APP_FALSE:w/ INFO. no bootloader(release), APP_TRUE: w/NOTICE App192
#define APP_BUILD_DEBUG_ENABLED                     (APP_FALSE) //del timestamp
/* [2026-11-05] 디버깅/추적 코드 게이트 — AckDbg/EvtTrace/RxProbe/probe 카운터/트레이스 상수.
 * 제품 빌드에서 끄면 관련 전역·함수·로그가 모두 컴파일에서 제외된다. */
#undef NBIOT_TRACE_DEBUG
/* 가속 테스트(검침,주기보고,MGMT보고)시: define */
#undef APP_TEST_PERIOD_ACCEL //PRODUCT-> #undef
#define APP_TEST_SERVER_TX_BUZZER_ENABLE            (APP_FALSE)
#define APP_POLICY_SERVICE_ACK_TIMEOUT_MS          (40000u)
#else
/* [STORAGE-MODE 0164] 창고(출하 대기) 모드 - 활성 스위치.
 * 0(기본) = 종전 동작. 이 패치의 상태기/게이트 코드는 컴파일에서 제외된다.
 * 1       = 활성. (0163 의 [[MeterProbeFront]] 실측 위치 변경 위에서 동작)
 * 빌드 옵션으로 덮어쓸 수 있게 #ifndef 로 둔다(-DAPP_STORAGE_MODE_ENABLE=1). */
#define APP_STORAGE_MODE_ENABLE   APP_FALSE
/* APP_TRUE: APP_LOGT/D/I 호출과 포맷 문자열을 빌드에서 제거(flash 절감). SWD 핀 설정과 무관. 검증용 빌드는 APP_FALSE. */
#ifndef APP_LOG_STRIP_VERBOSE
#define APP_LOG_STRIP_VERBOSE                       (APP_FALSE) //APP_FALSE:w/ INFO. no bootloader(release), APP_TRUE: w/NOTICE App192
#endif // APP_LOG_STRIP_VERBOSE
#define APP_BUILD_DEBUG_ENABLED                     (APP_TRUE)
/* [2026-11-05] 디버깅/추적 코드 게이트 — AckDbg/EvtTrace/RxProbe/probe 카운터/트레이스 상수.
 * 제품 빌드에서 끄면 관련 전역·함수·로그가 모두 컴파일에서 제외된다. */
#undef NBIOT_TRACE_DEBUG
/* 가속 테스트(검침,주기보고,MGMT보고)시: define */
#undef APP_TEST_PERIOD_ACCEL //PRODUCT-> #undef
#define APP_TEST_SERVER_TX_BUZZER_ENABLE            (APP_TRUE)
//LGU NBIOT Certification 40000u:규격, 3000:테스트
//#define APP_POLICY_SERVICE_ACK_TIMEOUT_MS          (40000u) 
#define APP_POLICY_SERVICE_ACK_TIMEOUT_MS          (3000u)
#endif //(APP_BUILD_IS_PRODUCTION == APP_TRUE)

//////////////////////////////////////////////////////////////////////////////////////

#define SUPPORT_EEPROM
#undef SUPPORT_FALASH

/* [METER-KIND 2026-12-03] 계량기 종류는 런타임 선택이다(EEPROM device config).
 *  두 종류를 모두 빌드에 포함하고, 부팅 시 저장값으로 분기한다.
 *  기본값 = APP_METER_KIND_DEFAULT (아래 매크로, 현재 1=sc1xx).
 *  [METER-KIND-DEFAULT 2026-12-30] 이 매크로는 실제로 참조된다:
 *    - App_DeviceConfigSetDefaults() : device cfg 신규 생성 시 meterKind 초기값
 *    - App_DeviceConfigGetMeterKind() 폴백 : 슬롯 무효/미설정 레코드 시 반환값
 *  ioFlags 의 METER_KIND_VALID 마커가 세워진 저장값은 빌드 기본값보다 우선한다.
 *  변경: MCLI `set meter_kind sc1xx` / `set meter_kind 1` (또는 `meter`/`0`). */
#define APP_METER_KIND_DEFAULT              (1u)   /* AppMeterKind_t: 0=meter, 1=sc1xx */
 
/* [BUZZER-POLICY 2026-12-03] 부저 출력 정책.
 *  울리는 시점은 두 곳뿐이다.
 *   ① 부팅 1회  — App_SystemInit(): device config 로드 직후
 *   ② NB-IoT 서버 전송 성공 1회 — service / mgmt / mgmt2 / qrep 공통
 *  on/off 는 EEPROM device config 의 ioFlags bit0 에 저장한다(1bit).
 *  변경: MCLI `set buzzer on|off` (또는 on/off 대신 1/0).
 *  CLI 진입음, 셀프테스트 확인음, 오류 경고음은 이 정책에서 제외(무음)했다. */
#define APP_BUZZER_BOOT_BEEP_COUNT          (2u)
#define APP_BUZZER_SERVER_TX_BEEP_COUNT     (1u)
#define APP_BUZZER_BEEP_ON_MS               (80u)
#define APP_BUZZER_BEEP_OFF_MS              (50u)
/* [PROV-WARN 2026-12-03] 단말기번호 미주입('F') 부팅 경고 — 길게 1회. */
#define APP_BUZZER_PROVISION_WARN_ON_MS     (1200u)
#define APP_BUZZER_PROVISION_WARN_OFF_MS    (0u)
#define APP_BUZZER_ENABLE_DEFAULT           (APP_TRUE)
 
/* [TRACE-COMP-GATE] 주기 반복 컴포넌트의 trace comp 로그 게이트:
 * meter/rtc/housekeeping/watchdog 등 주기 세션마다 동일 전이 시퀀스를
 * 반복 출력해 13.4h 실측에서 로그의 ~9%(5,044/55,707)를 차지했다.
 * 이벤트성 컴포넌트(nfc/nbiot) 전이는 이상 세션 식별 가치가 있어 유지.
 * 1로 세팅하면 기존대로 전량 출력(회귀 시 사용). 기본 OFF. */
#define APP_FSM_TRACE_PERIODIC_COMP (0u)   /* 1 = 주기 컴포넌트 trace comp 재활성화 */

//NBIoT simulation code
#undef NBIoT_SIMULATION_CODE

#undef SUPPORT_SELFTEST
#define APP_WAKE_DATA_COLLECTION_ALWAYS_ENABLE       (APP_TRUE)
#if defined(SUPPORT_SELFTEST) || (APP_WAKE_DATA_COLLECTION_ALWAYS_ENABLE == APP_TRUE)
#define APP_SELFTEST_FAIL_STOPS_BOOT                (APP_FALSE)
#define APP_SELFTEST_BUZZER_BOOT_BEEP_COUNT         (2u)
#define APP_SELFTEST_BUZZER_ERROR_BEEP_COUNT        (3u)
#define APP_SELFTEST_BUZZER_BEEP_ON_MS              (80u)
#define APP_SELFTEST_BUZZER_BEEP_OFF_MS             (50u)
#define APP_SELFTEST_BUZZER_ERROR_ON_MS             (60u)
#define APP_SELFTEST_BUZZER_ERROR_OFF_MS            (60u)
#define APP_SELFTEST_I2C_READY_TRIALS               (2u)
#define APP_SELFTEST_I2C_READY_TIMEOUT_MS           (20u)
#define APP_SELFTEST_UART_TIMEOUT_MS                (100u)
#define APP_SELFTEST_UART_REPLY_METER_NORMAL_TIMEOUT_MS          (1200u)
#define APP_SELFTEST_UART_REPLY_METER_SC1xxx_TIMEOUT_MS          (800u)
#define APP_SELFTEST_UART_METER_NORMAL_EXPECTED_RX_MIN_LEN (21u)
#define APP_SELFTEST_UART_METER_LOOP_EXPECTED_RX_MIN_LEN (5u)
#define APP_SELFTEST_UART_METER_REINIT_PREP_DELAY_MS             (20u)
#define APP_SELFTEST_UART_METER_REINIT_SETTLE_DELAY_MS           (100u)
#define APP_SELFTEST_UART_METER_POST_NBIOT_SETTLE_DELAY_MS       (300u)
/* [[METER-GUARD 2026-11-27]] 정기 검침 wake(NBIOT 전원 차단 직후)의 계량기 UART 가드.*/
/* 실험치로 권장 적용. */
#define APP_FSM_METER_WAKE_POST_NBIOT_GUARD_MS                   (1000u)
#define APP_FSM_METER_WAKE_ATTEMPTS                              (3u)
#define APP_FSM_METER_WAKE_RETRY_DELAY_MS                        (1200u)

#define APP_SELFTEST_UART_METER_POST_CFUN_FAIL_SETTLE_DELAY_MS   (2500u)
#define APP_SELFTEST_UART_METER_SC1xxx_EXPECTED_RX_MIN_LEN (15u)
#define APP_SELFTEST_UART_RX_BUFFER_SIZE            (32u)

#define APP_SELFTEST_NFC_I2C_ADDRESS_7BIT           (0x54u)
#define APP_SELFTEST_AUX_I2C_ADDRESS_7BIT           (0x44u)   /* [SHT40] V0.4 센서 교체: SHTC3(0x70) -> SHT40(0x44) */

#endif /* SUPPORT_SELFTEST || APP_WAKE_DATA_COLLECTION_ALWAYS_ENABLE */

/* ----------------------------------------------------------------
 * Test option: buzzer notification on successful server transmit
 *  - APP_TRUE : service/mgmt server 전송 성공 시 1회 부저
 *  - APP_FALSE: 비활성
 * ---------------------------------------------------------------- */
#define APP_TEST_SERVER_TX_BUZZER_ON_MS             (80u)
#define APP_TEST_SERVER_TX_BUZZER_OFF_MS            (40u)

/* ----------------------------------------------------------------
 * Management TX only: append temp_humi, self-test summary trailer
 * ---------------------------------------------------------------- */
#define APP_MGMT_TX_APPEND_ENV_ENABLE               (APP_TRUE)
#define APP_MGMT_TX_ENV_TAG                         (0xD1u)
#define APP_MGMT_TX_ENV_PAYLOAD_LEN                 (5u)
#define APP_MGMT_TX_APPEND_SELFTEST_ENABLE          (APP_TRUE)
#define APP_MGMT_TX_SELFTEST_TAG                    (0xD2u)
#define APP_MGMT_TX_SELFTEST_PAYLOAD_LEN            (7u)
#define APP_MGMT_TX_APPEND_SERVICE_STAT_ENABLE      (APP_TRUE)
#define APP_MGMT_TX_SERVICE_STAT_TAG                (0xD3u)
#define APP_MGMT_TX_SERVICE_STAT_PAYLOAD_LEN        (3u)  

/* [LSE-STUCK] device-health 트레일러(tag 0xD4): LSE 확정 실패 시에만 부가.
 * 정상 단말 프레임은 1바이트도 변하지 않는다(조건부 append).
 * payload(1바이트): bit0=LSE_FAIL. 영구 sleep 게이트는 기본 FALSE -
 * 서버 판정 플로우 실측 후 TRUE 전환한다. */
#define APP_MGMT_TX_APPEND_HEALTH_ENABLE            (APP_TRUE)
#define APP_MGMT_TX_HEALTH_TAG                      (0xD4u)
#define APP_MGMT_TX_HEALTH_PAYLOAD_LEN              (1u)
#define APP_CLOCK_LSE_STUCK_PERMA_SLEEP_ENABLE      (APP_FALSE)

/* NFC production hardening */
#define APP_NFC_MASTER_KEY_BYTES                      { 0x2B, 0x7E, 0x15, 0x16, 0x28, 0xAE, 0xD2, 0xA6, 0xAB, 0xF7, 0x15, 0x88, 0x09, 0xCF, 0x4F, 0x3C }
#define APP_NFC_TEMP_THRESHOLD_MIN_X10               (-400)
#define APP_NFC_TEMP_THRESHOLD_MAX_X10               (1250)
#define APP_NFC_REPORT_INTERVAL_MIN_SEC              (10u)
#define APP_NFC_REPORT_INTERVAL_MAX_SEC              (86400u)
#define APP_NFC_TEST_MODE_FIELD_REFRESH_ENABLE      (0u) //0:disable(default), 1:enable. refresh ms tx nfc. for kc identify
#define APP_NFC_TEST_MODE_REFRESH_MS                (100u)


/* [MGMT-SCHEDULE] mgmt 전송도 QREP과 동일한 일 단위 독립 스케줄로 운용한다.
 * - 주기: INTERVAL_DAYS(1=매일, 2=이틀 간격), 2일 주기 시 DAY_PARITY로
 *   전송일을 홀수날/짝수날로 강제한다(달력 기준 - 설치 시점 무관).
 * - 서버 옵션(managementReportingPeriodHours)은 스케줄에 반영되지 않는다.
 * - wake(AlarmB)은 service/mgmt/qrep due의 최솟값으로 결정된다. */
#define APP_MGMT_TX_INTERVAL_DAYS                   (1u)   /* 1=하루 1회, 2=2일 1회 */
#define APP_MGMT_TX_DAY_PARITY                      (0u)   /* 0=짝수날, 1=홀수날 */
/* [MGMT-WINDOW] 새벽 전송 윈도우(02~04시) + catch-up. QREP과 동일 정책:
 * due일이라도 윈도우 밖이면 대기하고, 만료+1일 경과 시 윈도우 무시 즉시 전송. */
#define APP_MGMT_TX_WINDOW_START_HOUR               (2u)   /* 새벽 윈도우 02시 */
#define APP_MGMT_TX_WINDOW_END_HOUR                 (4u)   /* ~ 04시 (04시 포함) */
#define APP_MGMT_TX_CATCHUP_EXTRA_DAYS              (1u)   /* 만료 후 1일 경과 시 즉시 전송 */
/* [MGMT-WINDOW-DUE 2026-11-26] mgmt 하루 1회 발화 판정을 "다음 due 시각 비교" 가 아니라
 * 윈도우(02~06시) 판정으로 수행한다.
 *  배경(실측 11-25~26 로그): 무상태 next-due 계산은 항상 "미래" 시각을 돌려주고(지난 회차는
 *  내일로 넘김), 그 값과 now 를 비교하는 decide-wake 판정은 구조적으로 TRUE 가 될 수 없다.
 *  게다가 AlarmB 라우팅은 g_appFsmRtcMgmtTxWakePending 을 무조건 FALSE 로 덮어쓴다.
 *  결과: 12시간 무중단 로그에서 정기 mgmt 발화 0회(부팅 강제 1회만), 02:11 due 그대로 통과.
 *  APP_TRUE : 윈도우 판정 사용(하루 1회, 날짜 단위 dedupe). 출하 권장.
 *  APP_FALSE: 종전 동작(정기 발화 불가 - 회귀 비교용). */
//TODO del . debug
#define APP_FSM_MGMT_WINDOW_DUE_ENABLE              (APP_TRUE)

/* [TX-AFTER-METER 2026-11-26] AlarmA+AlarmB 충돌 시 검침 직후 같은 wake 에서 전송 판정을
 * 이어간다(60초 WUT 미루기 제거).
 *  배경(실측 11-26 02:11/04:24): 60초 뒤 WUT 로 미루는 사이 mgmt/qrep 의 무상태 due 재계산이
 *  "이미 지난 회차" 로 판정해 당일 전송이 소실됐다(mgmt 0회 / qrep 은 창 판정 덕에 생존).
 *  APP_TRUE : 인라인 처리(wake 1회, 검침값 즉시 전송). 출하 권장.
 *  APP_FALSE: 종전 60초 defer 동작(회귀 비교용). */
//TODO del . debug
#define APP_FSM_TX_AFTER_METER_ENABLE               (APP_TRUE)

/* [QUALITY-REPORT 2026-11-09] NB-IoT 단말 품질리포트 (규격 v1.8, MSG Ver.04)
 * 목적지/주기/새벽 윈도우는 고정값(컴파일타임 확정, NFC/서버 설정 아님). */
#define APP_QUALITY_REPORT_MSG_VER                  (0x04u)
#define APP_QUALITY_REPORT_INTERVAL_DAYS            (1u)   /* 1=하루 1회, 2=2일 1회 */
#define APP_QUALITY_REPORT_DAY_PARITY               (0u)   /* 0=짝수날, 1=홀수날 */
#define APP_QUALITY_REPORT_WINDOW_START_HOUR        (4u)   /* 새벽 윈도우 02시 */
#define APP_QUALITY_REPORT_WINDOW_END_HOUR          (6u)   /* ~ 06시 (04시 포함) */
#define APP_QUALITY_REPORT_CATCHUP_EXTRA_DAYS       (1u)   /* 만료 후 1일 경과 시 윈도우 무시 즉시 전송 */
#define APP_QUALITY_REPORT_MODEL_STRING             APP_BC95_PLATFORM_LGU_MODEL_STRING
/* [QREP-FW-REV 2026-12-01] FW 필드 규격 한도 (LGU+ 품질리포트)
 *  - 필드 전체: 단말FW '/' 모듈FW, 최대 20B
 *  - 단말FW "0x71.5.1/" 이 9B 이므로 모듈 리비전은 11B 까지 들어간다.
 *  - 모듈 AT+CGMR 은 "SEBoot,V100R001C00" 처럼 접두어가 붙어 20B 이므로,
 *    응답을 받을 버퍼는 그보다 커야 접두어를 뗀 뒤 리비전을 온전히 남길 수 있다. */
#define APP_QUALITY_REPORT_FW_FIELD_MAX             (20u)
#define APP_QUALITY_REPORT_MODULE_FW_MAX            (11u)

/* [DELAY-WFI 2026-12-17] 선택형 WFI 대기(App_DelaySleep) 사용 여부.
 *  - 대상: app_gpio_lp.c NB-IoT 격리 1초, app_fsm.c 검침 wake 125ms/300ms 시퀀스
 *  - APP_FALSE 로 두면 App_DelaySleep 이 HAL_Delay 로 폴백한다(코드 수정 불필요).
 *  - 전역 HAL_Delay 오버라이드가 아니므로 영향 범위는 위 호출부로 한정된다. */
#define APP_DELAY_WFI_ENABLE                        (APP_TRUE)

#define APP_FSM_USE_WFI_IDLE                        (APP_TRUE)
#define APP_FSM_IDLE_DELAY_MS                       (1u)
#define APP_FSM_BOOT_RESET_HOLD_MS                  (1000u)
#define APP_FSM_DEBUG_POLL_PERIOD_MS                (1u)
#define APP_FSM_HOUSEKEEPING_PERIOD_MS              (500u)
#define APP_FSM_METER_PERIOD_MS                     (500u)
#if (APP_NFC_TEST_MODE_FIELD_REFRESH_ENABLE == 1u)
#define APP_FSM_NFC_PERIOD_MS                       (APP_NFC_TEST_MODE_REFRESH_MS)
#else
#define APP_FSM_NFC_PERIOD_MS                       (500u)
#endif
#define APP_FSM_AUX_PERIOD_MS                       (1000u)
#define APP_FSM_NBIOT_PERIOD_MS                     (500u)
#define APP_FSM_SERVER_PERIOD_MS                    (1000u)
#define APP_FSM_RTC_PERIOD_MS                       (1000u)
#define APP_FSM_LPTIM_PERIOD_MS                     (1000u)
#define APP_FSM_WATCHDOG_PERIOD_MS                  (1000u)
#define APP_FSM_STORAGE_PERIOD_MS                   (500u)

/* ================================================================
 *  Periodic Self-Diagnostics on Meter Wake (운영 모드 상시 자가진단)
 * ================================================================ */
#define APP_SELFDIAG_PERIODIC_ON_METER_WAKE_ENABLE   (APP_TRUE)   /* 1:검침 웨이크업 시 주기적 자가진단 활성화, 0:완전 비활성화 */
#define APP_SELFDIAG_PERIODIC_WAKE_INTERVAL_HOURS    (24u)        /* 최소 실행 간격(시간). 24=하루 1회 (문서화 용도) */

#define APP_RTC_LSE_ASYNC_PREDIV                    (127u)
#define APP_RTC_LSE_SYNC_PREDIV                     (255u)
#define APP_RTC_LSI_ASYNC_PREDIV                    (127u)
#define APP_RTC_LSI_SYNC_PREDIV                     (288u)
#define APP_RTC_WAKEUP_PERIOD_MS                    (60*60*1000u) //1h
//#define APP_RTC_WAKEUP_PERIOD_MS                    (0u) // test/debug/fallback only
#define APP_RTC_WAKEUP_PERIOD_TEST_FALLBACK_ONLY    (APP_TRUE)
#define APP_RTC_ALARM_COLLISION_TX_DELAY_SEC        (60u)

/* NBIoT 부팅 시 최초 연결 지연용 고정 오프셋 범위(초) */
#define APP_NBIOT_BOOT_OFFSET_MAX_SEC               (5u)
/* NBIoT 통신 충돌 방지용 장치별 오프셋/지터 설정 */
#define APP_NBIOT_XMIT_OFFSET_MAX_SEC               (60u)   /* 장치별 고정 오프셋 범위(0~60초) */
#define APP_NBIOT_XMIT_JITTER_MAX_SEC               (10u)    /* 매 주기 추가되는 랜덤 지터(0~10초) */

#define APP_WATCHDOG_EXTERNAL_FEED_PULSE_MS         (50u)
#define APP_WATCHDOG_EXTERNAL_FEED_DUTY_PERCENT     (50u)
#define APP_WATCHDOG_EXTERNAL_FEED_BOOT_PRIME_CNT   (1u)

#define APP_LP_STOP_MIN_IDLE_QUALIFY_COUNT          (2u)
#define APP_LP_STOP_DEBUG_DRY_RUN                   (APP_FALSE)
#define APP_LP_TEST_FORCE_ADC_FULL_OFF_BEFORE_STOP  (APP_TRUE)
#define APP_NFC_ENTER_STANDBY_BEFORE_MCU_STOP      (APP_TRUE)

/* LGU+ Step1 Carrier Mandatory Layer */
#define APP_NBIOT_MANDATORY_LAYER_ENABLE           (APP_TRUE)
#define APP_NBIOT_ATTACH_TIMEOUT_MS                (60000u)
#define APP_NBIOT_ATTACH_TOTAL_FAIL_LIMIT_MS       (600000u)
#define APP_NBIOT_ATTACH_SW_RESET_MAX              (3u)
#define APP_NBIOT_ATTACH_HW_RESET_MAX              (1u)
#define APP_NBIOT_DETACH_WAIT_CEREG0_MS            (15000u)
#define APP_NBIOT_DETACH_POLL_INTERVAL_MS          (1000u)
/* detach 중 ready/home/CGATT=1 고착이면 장시간 대기하지 않고 CFUN=0으로 이행 */
#define APP_NBIOT_DETACH_READY_STUCK_POLL_MAX      (4u)
#define APP_NBIOT_AT_NORESP_RETRY_MAX              (3u)
#define APP_NBIOT_SW_RESET_SETTLE_MS               (1500u)
#define APP_NBIOT_HW_RESET_SETTLE_MS               (2000u)

/* OPS-01/02 period policy defaults (allowed values: 1/2/3/4/6/8/12/24h. default:meter-1h, report-4h) */
#define APP_POLICY_DEFAULT_METERING_PERIOD_HOURS   (1u)
#define APP_POLICY_DEFAULT_REPORTING_PERIOD_HOURS  (4u)
#define APP_POLICY_DEFAULT_REPORT_SPREAD_HOURS     (0u) /* 0: legacy fixed spread fallback */
#define APP_POLICY_DELETE_AFTER_UDP_SEND_SUCCESS   (APP_FALSE)
/* [ACK 정책 분리 2026-11-04] 기존 APP_POLICY_WAIT_SERVER_ACK_ENABLE는
   ServiceTx/MgmtTx 공용 UDP ACK 대기 플래그였음(단일 App_Bc95AtUdpSendOnce 공유).
   경로별 제어를 위해 둘로 분리 — 기본값은 기존 동작 보존(둘 다 TRUE). */
#define APP_POLICY_WAIT_MGMT_ACK_ENABLE            (APP_TRUE)  /* [[MgmtTx]] mgmt 서버 ACK 대기 */
#define APP_POLICY_WAIT_SERVICE_ACK_ENABLE         (APP_TRUE)  /* [[ServiceTx]] service 서버 ACK 대기 */
/* [ACK 정책 상수 정리 2026-11-05] 경로별 2종 체계(MGMT / SERVICE)로 통합.
 * 실측(2026-11-05): mgmt NSORF 수신은 폴링 1회차(220~250ms)에 완료, 정상 세션
 * EVTIND 4→3 평균 2.0s → 타임아웃은 여유 있는 30s 유지(이상 세션은 NRB 에스컬레이션).
 * 파생 DEFAULT_* 매크로는 사용처(옵션 기본값 초기화)에서 인라인 계산으로 대체하고 삭제.
 * 이전 공용 마스터(옵션 기본용)도 삭제 — 옵션 기본값은 경로별 플래그를 직접 사용. */
/* [MGMT 경로] raw UDP(NSOST→NSORF) ACK 대기 — WAIT_MGMT_ACK_ENABLE과 짝 */
#define APP_POLICY_MGMT_ACK_TIMEOUT_MS             (3000u)
#define APP_POLICY_MGMT_ACK_POLL_MS                (100u)
/* [SERVICE 경로] 플랫폼 UL(QLWULDATAEX) 후 앱 ACK(+NNMI) 대기 — QLWULDATASTATUS=4(1차 ACK) 이후.
 * 서버가 DL 응답을 생성해 단말 +NNMI로 도달하기까지의 상한. 0이 아닌 값 유지 필요. */
/* [ACK-40S 2026-11-24] NBIoT 예외처리 시나리오 v01.07.00 <4. UDP - UL> 기준 40초.
 * 종전 3초는 서버 응답이 조금만 늦어도 성공한 UL 을 실패로 오판해 불필요한 재전송
 * (중복 검침)을 유발했다. 재시도 횟수(UDP_SEND_RETRY_MAX=3)는 그대로, 대기만 40초.
 * 40s x 3회 = 최대 120초 소요 - 주기/부팅 예산 확인 필요. */
#define APP_POLICY_SERVICE_ACK_POLL_MS             (100u)
/* 공용: NSORF 읽기 요청 바이트(경로 무관) */
#define APP_POLICY_SERVER_ACK_READ_BYTES           (64u)
/* [SPREAD-600S 2026-11-24] 서비스 최적화 가이드 v01.00.00 <2. 전송 시점 분산>:
 * "단말 Serial Number 를 활용하여 1/600(초)로 분산" 예시값 적용.
 * 적용처(모두 단말 고유 UID 해시 기반):
 *   ① 일 스케줄 고정 오프셋 - APP_FSM_TX_DEVICE_SPREAD_MAX_MS (= 이 값 x 1000)
 *   ② 재시도 지터 - App_FsmTxScheduleApplyRetryJitter() 의 나머지 연산
 * 종전 폭은 60s(고정 오프셋) / 300s(재시도 지터) 였다. */
#define APP_POLICY_REPORT_SPREAD_MAX_SEC           (600u)
#define APP_POLICY_REPORT_SPREAD_FALLBACK_MS       (APP_POLICY_REPORT_SPREAD_MAX_SEC * 1000u)

/* [[DEV-SERIAL20 2026-12-29]] 단말기번호 20자리 체계
 *  (「수도계량기 원격검침 서버 수신용 데이터포맷 V1.5」 5.6 / 6.4 대응)
 *
 *   전체 20자리 ASCII, 좌측 0 패딩 없음.  예: 26AW1000420621000123
 *     앞 10자리(제조·이력, 서버 미전송) = 년도2 + 제조사1 + 모델1 + HW리비전1 + 생산LOT5
 *     뒤 10자리(장치 식별, 서버 전송)   = 우편앞3 + 망·통신사1 + 일련번호6
 *   서버에는 뒤 10자리만 5바이트 BCD 로 전송한다(규격 5.6절 단말기 정보 8B).
 *
 *   뒤 10자리 주입 : MCLI `SET dev_serial <20자리>`(전체) / `SET serial_no <10자리>`(뒤만)
 *   미주입 표시    : 우편 000 + 통신사 0. 종전 'F' 미주입 표기·좌측 '0' 패딩 10자리 본문
 *                    (26AU000001)은 폐지. */
#define APP_DEVICE_SERIAL_LEN                      (20u)  /* 전체 길이 (패딩 없음) */
#define APP_DEVICE_SERIAL_HEAD_LEN                 (10u)  /* 제조·이력 10자리 (서버 미전송) */
#define APP_DEVICE_SERIAL_TAIL_LEN                 (10u)  /* 장치 식별 10자리 (BCD 5B 로 전송) */
#define APP_DEVICE_SERIAL_YEAR_STR                 "26"   /* 제조년도 2자리 (20xx의 하위 2자리) */
#define APP_DEVICE_SERIAL_COMPANY_STR              "A"    /* 제조사(위탁사) 코드 1자리 (영문 대문자) */
#define APP_DEVICE_SERIAL_MODEL_STR                "W"    /* 모델 1자리: W=NB-IoT형, L=LTE형 (제품 라인 빌드) */
#define APP_DEVICE_SERIAL_HW_REV_DEFAULT           "0"    /* HW 리비전 1자리, '0'=미입력 */
#define APP_DEVICE_SERIAL_LOT_DEFAULT              "00000"/* 생산 LOT 5자리, '00000'=미입력 */
#define APP_DEVICE_SERIAL_SN_DIGITS                (6u)   /* 일련번호 자리수 (000001~999999) */
#define APP_DEVICE_SERIAL_POSTAL_LEN               (3u)   /* 설치지역 = 우편번호 앞 3자리 */
#define APP_DEVICE_SERIAL_CODE_UNPROV              '0'    /* 망·통신사 코드 0 = 미주입 (8·9 = 예약) */
#define APP_DEVICE_SERIAL_UNPROV_POSTAL            "000"  /* 우편 000 = 미주입 (실재하지 않는 접두) */
/* 미주입 기본값의 앞 10자리: HW 0, LOT 00000 (아직 입력되지 않음) */
#define APP_DEVICE_SERIAL_HEAD_DEFAULT             (APP_DEVICE_SERIAL_YEAR_STR \
                                                    APP_DEVICE_SERIAL_COMPANY_STR \
                                                    APP_DEVICE_SERIAL_MODEL_STR \
                                                    APP_DEVICE_SERIAL_HW_REV_DEFAULT \
                                                    APP_DEVICE_SERIAL_LOT_DEFAULT)
 
#define APP_POLICY_NBIOT_BOOTRACK_REG_SERVPLATFORM (APP_TRUE) //default: TRUE


/* ================================================================
 *  Comm Parameter Auto-Tuning (무선환경 기반 통신 파라미터 자동설정)
 * ================================================================ */
#define APP_COMM_PARAM_AUTOTUNE_ENABLE          (APP_TRUE) //default:TRUE

#define APP_EPC_TEST_MODE_SIGNAL_WEAK_ENABLE    (APP_FALSE) 
/* [COMM-THRESH 2026-12-03] 아래 세 값은 "기본값"이다. 실제 판정은 EEPROM device config
 * 에 저장된 런타임 값(없으면 이 기본값)으로 한다.
 *   rsrp_weak  : RSRP 약전계 판정 (기본 -110 dBm)
 *   rssi_weak  : RSSI 약전계 판정 (기본 -100 dBm)  — 판정은 둘 중 하나만 걸려도 weak
 *   rsrp_xweak : 극약전계(offPeakOnly) 판정 (기본 -120 dBm)
 * 변경: MCLI `set rsrp_weak -105` / `set rssi_weak -95` / `set rsrp_xweak -118` */
#define APP_COMM_RSSI_WEAK_DBM            (-100)
#define APP_COMM_RSRP_WEAK_DBM            (-110)

/*
 * Pre-attach weak-signal fast abort policy
 * - bring-up 직후 AT+CSQ로 1차 선별
 * - 약전계면 짧은 camp probe 후 NUESTATS=CELL로 최종 확인
 * - confirmed weak/not-camped 이면 긴 attach wait로 들어가지 않고 이번 wake attach를 조기 종료
 */
#define APP_BC95_PRE_ATTACH_RSSI_WEAK_DBM          (-106)
#define APP_BC95_PRE_ATTACH_CAMP_PROBE_TIMEOUT_MS (6000u)
#define APP_BC95_PRE_ATTACH_ABORT_RSSI_DBM        (-108)
#define APP_BC95_PRE_ATTACH_ABORT_RSRP_DBM        (-118)
#define APP_BC95_PRE_ATTACH_NUESTATS_RETRY_MAX    (1u)

#define APP_COMM_SUCCESS_STREAK_NEEDED          (2u)
#define APP_COMM_GOOD_MAX_ATTEMPT_IDX           (2u)   /* 0,1,2 = 1~3차 성공 -> HIGH */

/*
 * Adaptive policy v2
 * - service 우선, mgmt는 정책 입력에서 제외
 * - 배터리 우선: 악화는 빠르게(1h -> 4h), 회복은 느리게(4h -> 1h)
 * - 추가 wake/probe 없이 service TX 1회에서 얻는 quality + retry/fail 비용만 사용
 */
#define APP_COMM_SIGNAL_RECOVER_MARGIN_DB       (5)    /* weak -> strong 복귀 여유폭 */
#define APP_COMM_COST_SCORE_MAX                 (7u)
#define APP_COMM_COST_WEAK_ENTER_THRESHOLD      (2u)   /* cost score >= 2 => weak(4h) */
#define APP_COMM_COST_STRONG_EXIT_THRESHOLD     (0u)   /* cost score == 0 => strong(1h) */
#define APP_COMM_COST_OFFPEAK_ONLY_THRESHOLD      (5u)   /* extreme poor + LOW 일 때만 offPeakOnly */
#define APP_COMM_COST_FAIL_PENALTY              (3u)   /* 전체 실패 */
#define APP_COMM_COST_RETRY_PENALTY             (2u)   /* 2차 이상 성공 */
#define APP_COMM_COST_WEAK_SUCCESS_PENALTY      (1u)   /* weak but 1차 성공 */
#define APP_COMM_COST_GOOD_RECOVERY_REWARD      (1u)   /* strong + 1차 성공 */
#define APP_COMM_SERVICE_EXPENSIVE_ATTEMPT_IDX  (1u)   /* 0=1차 성공, 1=2차 성공 */

/* v2.1: attach / DNS / UDP retry + same-wake abort */
#define APP_COMM_ATTACH_SLOW_MS                      (20000u)
#define APP_COMM_DNS_SLOW_MS                         (8000u)
#define APP_COMM_COST_ATTACH_SLOW_PENALTY           (1u)
#define APP_COMM_COST_DNS_SLOW_PENALTY              (1u)
#define APP_COMM_COST_UDP_RETRY_PENALTY             (1u)
#define APP_COMM_COST_ABORT_REMAINING_TX_THRESHOLD  (4u)

/* extreme weak -> offPeakOnly */
#define APP_COMM_EXTREME_WEAK_RSRP_DBM              (-120)
/* [SNR-XWEAK 2026-12-04] 극약전계 SNR 임계값(DEFAULT). 실제 판정값은 EEPROM
 * (AppDeviceConfig_t.snrExtremeWeakDb)에서 오며 MCLI `snr_xweak` / PC 툴로 조정한다.
 * RSRP 기준(APP_COMM_EXTREME_WEAK_RSRP_DBM)과 OR 로 묶인다. */
#define APP_COMM_EXTREME_WEAK_SNR_DB                (0)

/* DNS cache */
#define APP_BC95_DNS_CACHE_TTL_MS                   (86400000u) /* 24h */

#define APP_COMM_ADAPTIVE_STRONG_REPORT_HOURS       (APP_POLICY_DEFAULT_REPORTING_PERIOD_HOURS)
#define APP_COMM_ADAPTIVE_WEAK_REPORT_HOURS         (4u)   /* 약전계 시 4시간. 사용자 설정. */
#define APP_COMM_ADAPTIVE_BYPASS_OFFPEAK_ONLY_DEFAULT (APP_FALSE)  /* APP_FALSE-> offPeakOnly 정상 동작: 통신 성공 상태가 LOW일 때 비혼잡 전송 모드(01:00~04:00) 적용 */

#if (APP_EPC_TEST_MODE_SIGNAL_WEAK_ENABLE == APP_TRUE)
#define APP_COMM_ADAPTIVE_TEST_OVERRIDE_ENABLE      (APP_TRUE)
#define APP_COMM_ADAPTIVE_STRONG_TX_PERIOD_MIN      (0u)   /* 0 = hour 기반 정상 스케줄 사용 */
#define APP_COMM_ADAPTIVE_WEAK_TX_PERIOD_MIN        (0u)
#define APP_COMM_ADAPTIVE_STRONG_METER_PERIOD_MIN   (0u)
#define APP_COMM_ADAPTIVE_WEAK_METER_PERIOD_MIN     (0u)
#else
#define APP_COMM_ADAPTIVE_TEST_OVERRIDE_ENABLE      (APP_FALSE)
#endif

/* legacy alias */
#define APP_COMM_PERIOD_WEAK_HOURS              (APP_COMM_ADAPTIVE_WEAK_REPORT_HOURS)

#define APP_COMM_OFFPEAK_START_HOUR               (1u)   /* 01:00 비혼잡 창 시작 */
#define APP_COMM_OFFPEAK_END_HOUR                 (4u)   /* 04:00 비혼잡 창 끝(exclusive) */

#define APP_MSGQ_DEPTH                              (16u)
#define APP_MSGQ_CAPACITY                           (APP_MSGQ_DEPTH)

/* ===== [MAINT-CLI] 계량기 UART(USART2) 현장 유지보수 CLI =====
 * 1: 포함(출하 기본), 0: 미포함.
 * 부팅 알림음 직후 3초간 USART2 를 115200 8N1 로 열어 매직("WLWT")을 기다린다.
 * 창이 지나면 계량기 규격(1200 8N1)으로 복귀하므로 평상 동작에는 영향이 없다.
 * 스택이 1KB 이므로 CLI 버퍼는 전부 static(.bss) 이다. */
#define APP_SUPPORT_MAINT_CLI                       (1)

#define APP_MAINT_CLI_BAUD                          (115200u)
#define APP_MAINT_CLI_WINDOW_MS                     (3000u)   /* 진입창 길이 */
#define APP_MAINT_CLI_READY_BEEP_MS                 (80u)
/* [MCLI-EARLY-LATCH 2026-11-30] 리셋 직후 매직을 먼저 "포착"만 하고 세션은
 * f/w 준비 시점(정체성/ADC 유효)까지 미룬다. 종전에는 창이 BootTrack(attach 최대
 * 600s)+provisioning+USIM 조회 뒤에야 열려 진입 시점이 19초~가변이고, attach 실패 시
 * 창이 아예 없었다. PC 도구는 리셋 전부터 WLWT 를 스트리밍하므로 부팅 초반에 잡으면
 * 시점 의존이 사라지고, 세션은 준비 완료 후 열린다.
 * 위치는 App_SystemInit() 직후(모듈 초기화 완료 + 로그레벨 확정, FSM 진입 전). */
#define APP_MAINT_CLI_EARLY_LISTEN                  (APP_TRUE)
/* [MCLI-LISTEN-LONG 2026-11-30] 800ms -> 2000ms. PC 는 250ms 간격으로 프레임을
 * 반복 전송하므로 창이 길수록 재시도 기회가 많다(5프레임 -> 8프레임). 오버런으로
 * 일부 바이트를 잃어도 다음 프레임에서 매직을 다시 시도할 수 있다. */
#define APP_MAINT_CLI_EARLY_LISTEN_MS               (2000u)
/* [MCLI-EARLY-SESSION 2026-11-30] early listen 에서 매직을 잡으면 "그 자리에서" 세션을 연다.
 * 위 EARLY_LISTEN 주석은 세션을 f/w 준비 시점까지 미루는 설계였으나, 그 "준비 시점" 창은
 * 주기 wake 수집 경로(App_SystemRunWakeDataCollection)에만 있어서 현장에서 실제로 쓰는
 * 자석 리셋 부팅(BootTrack 경로)에서는 세션이 결코 열리지 않았다(실측 2026-11-30 14:01:
 * early listen rx=4 로 래치 성공, 그러나 "magic latched at boot" 로그 없음).
 * 이 지점은 App_SystemInit() 이후라 스토리지/ADC/EEPROM 이 모두 준비되어 있고,
 * MX_WWDG_Init() 은 main 루프 직전이라 워치독이 아직 돌지 않아 블로킹 대기가 안전하다. */
#define APP_MAINT_CLI_EARLY_SESSION_NOW              (APP_TRUE)
/* [MCLI-EARLY-IDLE 2026-11-30] early 세션의 무응답 종료 시간.
 * 종전 20초는 PC 화면에서 "설정 읽기" 를 누르기까지의 사람 시간을 담지 못했다.
 * 세션이 닫히면 계량기 UART 가 1200bps 로 복원되므로 그 뒤에 보낸 명령은 전부 깨진다. */
#define APP_MAINT_CLI_EARLY_SESSION_IDLE_MS          (120000u)
/* [MCLI-READY-ECHO 2026-11-30] 세션이 열린 뒤 PC 가 첫 명령을 보낼 때까지 ACK 를
 * 주기적으로 다시 보낸다. PC 는 프레임 전송 직전에 수신 버퍼를 비우므로(drain)
 * 개방 시점의 ACK 한 줄을 놓칠 수 있고, 그러면 양쪽이 서로를 기다리며 세션이 닫힌다
 * (실측 2026-11-30 14:16: early session open -> session idle timeout, PC 수신 0건).
 * 첫 명령이 오면 즉시 중단한다 - 명령 응답 파싱을 방해하지 않기 위함. */
#define APP_MAINT_CLI_READY_ECHO_MS                  (2000u)
#define APP_MAINT_CLI_READY_ECHO_MAX                 (5u)
#define APP_MAINT_CLI_IDLE_TIMEOUT_MS               (20000u)  /* 세션 무응답 종료 */
#define APP_MAINT_CLI_RX_SLICE_MS                   (20u)     /* 1바이트 수신 타임아웃 */
#define APP_MAINT_CLI_TX_TIMEOUT_MS                 (100u)
#define APP_MAINT_CLI_MAX_LINE                      (128u)
#define APP_MAINT_CLI_BOOT0_HOLD_MS                 (1000u)   /* C6 10uF 충전 유지 */

#define APP_STORAGE_LAYOUT_REV                      (1u)
#define APP_STORAGE_DATA_EEPROM_SLOT_COUNT          (2u)
#define APP_STORAGE_DATA_EEPROM_SLOT_SIZE_BYTES     (64u)
#define APP_STORAGE_FLASH_PARTITION_PAGE_COUNT      (8u)
#define APP_STORAGE_FLASH_RECORD_STRIDE_BYTES       (FLASH_PAGE_SIZE)
#define APP_STORAGE_PARAM_FLAGS_VALID               (0x00000001u)

#define APP_STORAGE_EEPROM_TOTAL_SIZE_BYTES             (6u * 1024u)
/* [EEPROM-LAYOUT-168 2026-12-16] 6KB 재배분: 검침 record 72(BANK2 3KB) -> 168(7일 보관).
 *
 *   +0x0000(0)     config    1152B   4 slot x 288B   (payload <= 276, 현재 230)
 *   +0x0480(1152)  options    512B   4 slot x 128B   (payload <= 116, 현재  56)
 *   +0x0680(1664)  reserve    192B   미사용 (신규 영역 / 레이아웃 서술자용)
 *   +0x0740(1856)  meta       256B   16 slot x 16B
 *   +0x0840(2112)  record    4032B   168 slot x 24B  = 7일 x 24건
 *   +0x1800(6144)  끝
 *
 * 레이아웃 근거(실측): 두 에이징 보드 모두 1시간 1건 = 정확히 24건/일, 부팅/검침
 * 실패로 인한 여분 레코드 0건. 168 = 24 x 7 이므로 주 단위 정렬이 유지된다.
 *
 * 주의: record 영역은 0x08080C00(구 BANK2 시작)을 넘어선다. STM32L0 EEPROM 은
 * 바이트 단위 program 이고 뱅크 분리는 RWW 용도라 program 동작/내구에 차이가 없다.
 * 따라서 아래 BANK1/BANK2 이름은 이제 물리 뱅크가 아니라 '주소 범위 구분'으로만 쓴다. */
#define APP_STORAGE_CONFIG_EEPROM_OFFSET_BYTES          (0)
#define APP_STORAGE_CONFIG_EEPROM_SIZE_BYTES            (1152u)
#define APP_STORAGE_METER_OPTION_EEPROM_OFFSET_BYTES    (APP_STORAGE_CONFIG_EEPROM_OFFSET_BYTES + APP_STORAGE_CONFIG_EEPROM_SIZE_BYTES)
#define APP_STORAGE_METER_OPTION_EEPROM_SIZE_BYTES      (512u)
#define APP_STORAGE_RESERVED_EEPROM_OFFSET_BYTES        (APP_STORAGE_METER_OPTION_EEPROM_OFFSET_BYTES + APP_STORAGE_METER_OPTION_EEPROM_SIZE_BYTES)
#define APP_STORAGE_RESERVED_EEPROM_SIZE_BYTES          (192u)
/* BANK2(record) 시작 = config + options + reserve = 1856 */
#define APP_STORAGE_METER_DATA_EEPROM_OFFSET_BYTES      (APP_STORAGE_RESERVED_EEPROM_OFFSET_BYTES + APP_STORAGE_RESERVED_EEPROM_SIZE_BYTES)
#define APP_STORAGE_METER_DATA_EEPROM_SIZE_BYTES        (4288u)          /* meta 256 + record 4032 */

#define APP_STORAGE_CONFIG_SLOT_COUNT                           (4u)
#define APP_STORAGE_OPTION_SLOT_COUNT                           (4u)

/* ===== [TX-PATH-GATE 2026-11-16] 전송 경로별 컴파일 타임 스위치 =====
 * APP_TX_SERVICE_ENABLE : 서비스 플랫폼(LwM2M/CoAP) 전송 경로 on/off.
 *   0이면 service wake(정기/부팅)의 platform TX를 스킵. mgmt/QREP는 영향 없음.
 * APP_TX_MGMT_ENABLE    : 관제 mgmt UDP 전송 경로 on/off.
 *   0이면 정기 mgmt due/부팅 mgmt live 전송을 모두 스킵.
 * APP_TX_QREP_ENABLE    : 품질리포트(quality report) 전송 on/off.
 *   0이면 리포트를 만들지/보내지 않는다. mgmt와 독립적으로 판정·전송된다
 *   (mgmt 전송 결과/활성 여부에 의존하지 않음).
 * 셋 모두 1(기본)이면 현행 동작과 100% 동일. */
/* [MGMT-MULTI-PACKET 2026-11-30] mgmt 세션 1회에서 패킷을 연속 전송한다.
 * 1패킷은 MAX_RECORDS_NBIOT(24건) = 128B 버퍼 한계라, 적재분이 24건을 넘으면
 * 남은 레코드가 다음 날로 이월됐다(실측 11-30 02:11 - saved cnt=25 -> 1건 이월).
 * 1일 24건 생산이므로 상시 1~3건 지연이 구조적으로 발생하고, mgmt 가 이틀
 * 실패하면 48건 -> 168슬롯 rolling 덮어쓰기로 unsent 레코드가 소실된다.
 * 첫 패킷은 종전대로 전체(unsentOnly=FALSE), 이후 패킷은 미전송분(unsentOnly=TRUE)
 * 부터 시작해 중복을 만들지 않는다. 진행(삭제)이 없으면 즉시 중단한다. */
#define APP_MGMT_MULTI_PACKET_ENABLE                (APP_TRUE)
#define APP_MGMT_PACKET_LOOP_MAX                    (8u)
#define APP_TX_SERVICE_ENABLE                       (1u)
#define APP_TX_MGMT_ENABLE                          (1u)
#define APP_TX_QREP_ENABLE                          (1u)

#if !defined(STM32L073xx)
#error "This project requires STM32L073xx device support."
#endif

#ifdef __cplusplus
}
#endif

#endif /* APP_BUILD_CONFIG_H */
