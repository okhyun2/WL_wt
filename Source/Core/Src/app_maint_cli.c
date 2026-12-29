/* app_maint_cli.c -- 계량기 UART 현장 유지보수 CLI (WLWT 프로토콜) */
#include "app_maint_cli.h"

#if (APP_SUPPORT_MAINT_CLI == 1)

#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#include "main.h"
#include "app_build_config.h"
#include "app_hw.h"
#include "app_log.h"
#include "app_aux.h"
#include "app_meter_storage.h"
#include "app_system.h"   /* [PROV-WARN] App_SystemSerialProvisioned */
#include "app_comm_param.h"
#include "app_meter_server_format.h"
#include "app_meter.h"
#include "app_nbiot.h"

#define MCLI_TAG            "MCLI"

/* ---- static buffers (스택 1KB 제약) ---- */
static char     s_line[APP_MAINT_CLI_MAX_LINE];
static uint16_t s_lineLen;
static uint8_t  s_windowOpen;
static uint8_t  s_session;
static uint16_t s_confirmToken;
/* [MCLI-EARLY-LATCH] 부팅 초반에 포착한 매직 (세션은 준비 시점에 연다) */
static uint8_t  s_pendingSession = 0u;
/* [MCLI-RX-DIAG] 창 동안 실제로 수신한 바이트 수. 매직 실패가 "배선"인지
 * "펌웨어 수신"인지 로그만으로 구분하기 위한 계측값. */
static uint32_t s_windowRxBytes = 0u;
/* [MCLI-RX-TRACE 2026-11-30] "매직이 실제로 들어왔는가" 를 로그로 판정하기 위한 추적.
 *  rx 바이트 수만으로는 "수신은 되는데 매직이 아님" 과 "아예 수신 없음" 이 구분되지
 *  않는다. 진행 일치 최대값(max/4)과 첫 수신 바이트(head)를 남겨 배선/타이밍/파싱을
 *  현장에서 즉시 가른다.
 *    rx=0            -> 배선/포트 문제 (TX/RX 교차, GND 공통)
 *    rx>0, max=0     -> 수신은 되나 매직 문자 아님 (baud 불일치 등)
 *    0<max<4         -> 매직 일부만 도달 (프레임 절단/타이밍)
 *    max=4           -> 매직 수신 완료 */
static uint8_t  s_magicMaxMatched = 0u;
static uint8_t  s_rxHead[8];
static uint8_t  s_rxHeadLen = 0u;
/* [MCLI-FAST-RX 2026-11-30] ORE/FE/NE/PE 누적 횟수. 0 이 아니면 수신이 밀렸다는 뜻. */
static uint32_t s_rxErrorCount = 0u;
/* [MCLI-TX-DIAG 2026-11-30] 송신 성공/실패 누적. 장치는 ACK 를 5번 보냈다고 세지만
 * PC 에는 0바이트가 도착하는 상황이 있어(실측 15:31), "펌웨어가 실제로 PA2 로
 * 내보냈는가" 와 "배선이 끊겼는가" 를 로그만으로 가르기 위한 계측값.
 *   tx_ok>0, PC 수신 0  -> 배선(PA2 -> 어댑터 RX)
 *   tx_fail>0           -> HAL 이 송신을 거부(BUSY/ERROR), 펌웨어 문제 */
static uint32_t s_txOkCount = 0u;
static uint32_t s_txFailCount = 0u;
static uint32_t s_lastRxMs;

/* [0069] 키 -> 필드 식별자. 테이블 순서와 switch 가 어긋나지 않도록
 * 인덱스 대신 이 enum 으로 분기한다(순서 변경에 안전). */
typedef enum
{
    MCLI_F_FW_VER = 0,
    MCLI_F_IMEI,
    MCLI_F_IMSI,
    MCLI_F_DEV_SERIAL,
    MCLI_F_ICCID,
    MCLI_F_RSRP,
    MCLI_F_METERING_H,
    MCLI_F_REPORTING_H,
    MCLI_F_SPREAD_H,
    MCLI_F_OFFPEAK_ONLY,
    MCLI_F_OFFPEAK_START,
    MCLI_F_OFFPEAK_END,
    MCLI_F_SERIAL_NO,           /* [DEV-SERIAL20] 단말기번호 뒤 10자리 (쓰기 가능) */
    MCLI_F_METER_KIND,          /* [METER-KIND] 지원 계량기 종류 (0=meter, 1=sc1xx) */
    MCLI_F_BUZZER,              /* [BUZZER-POLICY] 부저 사용 on/off (EEPROM 1bit) */
    MCLI_F_RSRP_WEAK,           /* [COMM-THRESH] 약전계 RSRP 임계값 (dBm) */
    MCLI_F_RSSI_WEAK,           /* [COMM-THRESH] 약전계 RSSI 임계값 (dBm) */
    MCLI_F_RSRP_XWEAK,          /* [COMM-THRESH] 극약전계 RSRP 임계값 (dBm, offPeakOnly) */
    MCLI_F_SNR_XWEAK,           /* [SNR-XWEAK] 극약전계 SNR 임계값 (dB) */
    MCLI_F_SERVER_DOMAIN,       /* [DEVCFG-NET] 서버 도메인 (문자열) */
    MCLI_F_SERVICE_PORT,        /* [DEVCFG-NET] service UDP 포트 */
    MCLI_F_MGMT_PORT,           /* [DEVCFG-NET] mgmt UDP 포트 */
    MCLI_F_QREP_PORT,           /* [DEVCFG-NET] 품질리포트 UDP 포트 */
    MCLI_F_QREP_DOMAIN,           /* [DEVCFG-QREP] 품질리포트 전용 호스트 */
    MCLI_F_MGMT_DOMAIN,         /* [DEVCFG-MGMT-INDEP] 관제 전용 호스트 (서비스와 독립) */
    MCLI_F_PLATFORM_DOMAIN,     /* [PLATFORM-CFG] 플랫폼 등록 서버 */
    MCLI_F_PLATFORM_PORT,       /* [PLATFORM-CFG] 플랫폼 등록 포트 */
    MCLI_F_PLATFORM_SERVCODE,   /* [SERVCODE-CFG] 플랫폼 서비스 코드 4자 (A-Z0-9) */
    MCLI_F_RSRP_MARGIN,         /* [DEVCFG-NET] 약전계 복귀 여유 (dB) */
    MCLI_F_PRE_ABORT_RSRP,      /* [DEVCFG-NET] pre-attach 중단 RSRP */
    MCLI_F_PRE_ABORT_RSSI,      /* [DEVCFG-NET] pre-attach 중단 RSSI */
    MCLI_F_RSRP_CACHED,         /* [DEVCFG-RSRP] QREP 전송 시점 캐시, 읽기 전용 */
    MCLI_F_WEAK_REPORT,         /* [WEAK-REPORT] 약전계 보고 주기(사다리 기준) */
    MCLI_F_BATT_MV,
    MCLI_F_REC_COUNT
} McliField_t;

/* [CFG-CAT 2026-12-03] 설정 항목 성격 구분. PC 툴이 "운영 설정"과 "장치 설정"을
 * 별도 화면(탭)으로 나눠 보여줄 수 있게 키 단위로 분류한다.
 *   INFO : 조회 전용(버전/식별자/배터리/레코드 수)
 *   OP   : 운영 파라미터(검침·보고 주기, 분산, 심야 창) — 서버 하향/전계 적응이 바꾸는 값
 *   DEV  : 장치 설정(계량기 종류, 부저, 약전계 임계값) — 설치 특성, 자동 변경 없음
 * 조회: `CFG`(전체, 하위호환) / `CFG OP` / `CFG DEV` / `CFG INFO` */
typedef enum
{
    MCLI_CAT_INFO = 0,
    MCLI_CAT_OP,
    MCLI_CAT_DEV
} McliCategory_t;

#define MCLI_CAT_ALL   (0xFFu)

typedef struct
{
    const char *p_key;
    uint8_t     writable;
    McliField_t field;
    McliCategory_t cat;
} McliKeyInfo_t;

static const McliKeyInfo_t kMcliKeys[] =
{
    { "fw_ver",           0u, MCLI_F_FW_VER, MCLI_CAT_INFO  },
    { "imei",             0u, MCLI_F_IMEI, MCLI_CAT_INFO  },
    { "imsi",             0u, MCLI_F_IMSI, MCLI_CAT_INFO  },
    { "dev_serial",       1u, MCLI_F_DEV_SERIAL, MCLI_CAT_INFO  },   /* [DEV-SERIAL20] SET 허용(양산 주입) */
    { "metering_h",       1u, MCLI_F_METERING_H, MCLI_CAT_OP    },
    { "reporting_h",      1u, MCLI_F_REPORTING_H, MCLI_CAT_OP    },
    { "spread_h",         1u, MCLI_F_SPREAD_H, MCLI_CAT_OP    },
    { "serial_no",        1u, MCLI_F_SERIAL_NO, MCLI_CAT_INFO  },
    { "meter_kind",       1u, MCLI_F_METER_KIND, MCLI_CAT_DEV   },
    { "buzzer",           1u, MCLI_F_BUZZER, MCLI_CAT_DEV   },
    { "rsrp_weak",        1u, MCLI_F_RSRP_WEAK, MCLI_CAT_DEV   },
    { "rssi_weak",        1u, MCLI_F_RSSI_WEAK, MCLI_CAT_DEV   },
    { "rsrp_xweak",       1u, MCLI_F_RSRP_XWEAK, MCLI_CAT_DEV   },
    { "snr_xweak",        1u, MCLI_F_SNR_XWEAK,  MCLI_CAT_DEV   },
    { "weak_report_h",    1u, MCLI_F_WEAK_REPORT, MCLI_CAT_DEV  },
    { "server_domain",    1u, MCLI_F_SERVER_DOMAIN,  MCLI_CAT_DEV },
    { "service_port",     1u, MCLI_F_SERVICE_PORT,   MCLI_CAT_DEV },
    { "mgmt_port",        1u, MCLI_F_MGMT_PORT,      MCLI_CAT_DEV },
    { "qrep_port",        1u, MCLI_F_QREP_PORT,      MCLI_CAT_DEV },
    { "qrep_domain",      1u, MCLI_F_QREP_DOMAIN,     MCLI_CAT_DEV },
    { "mgmt_domain",      1u, MCLI_F_MGMT_DOMAIN,   MCLI_CAT_DEV },
    { "platform_domain",  1u, MCLI_F_PLATFORM_DOMAIN, MCLI_CAT_DEV },
    { "platform_port",    1u, MCLI_F_PLATFORM_PORT,   MCLI_CAT_DEV },
    { "platform_servcode",1u, MCLI_F_PLATFORM_SERVCODE, MCLI_CAT_DEV },
    { "rsrp_margin",      1u, MCLI_F_RSRP_MARGIN,    MCLI_CAT_DEV },
    { "pre_abort_rsrp",   1u, MCLI_F_PRE_ABORT_RSRP, MCLI_CAT_DEV },
    { "pre_abort_rssi",   1u, MCLI_F_PRE_ABORT_RSSI, MCLI_CAT_DEV },
    { "rsrp_cached",      0u, MCLI_F_RSRP_CACHED, MCLI_CAT_INFO  },
    /* [OFFPEAK-CAT 2026-12-04] OP -> DEV: 설치 시 고정하는 창/모드 값이고
     * 적응 알고리즘이 임의로 바꾸는 운영 파라미터가 아니다. PC 툴 "장치" 탭과 일치. */
    { "offpeak_only",       1u, MCLI_F_OFFPEAK_ONLY, MCLI_CAT_DEV    },
    { "offpeak_start",      1u, MCLI_F_OFFPEAK_START, MCLI_CAT_DEV    },
    { "offpeak_end",        1u, MCLI_F_OFFPEAK_END, MCLI_CAT_DEV    },
    { "batt_mv",          0u, MCLI_F_BATT_MV, MCLI_CAT_INFO  },
    { "rec_count",        0u, MCLI_F_REC_COUNT, MCLI_CAT_INFO  },
    { "iccid",            0u, MCLI_F_ICCID, MCLI_CAT_INFO  },
    { "rsrp",             0u, MCLI_F_RSRP, MCLI_CAT_INFO  },
};

/* ============================================================
 *  UART 저수준
 * ============================================================ */
static void McliUartOpen(void)
{
    (void)HAL_UART_AbortReceive(APP_UART_METER_HANDLE);
    (void)HAL_UART_DeInit(APP_UART_METER_HANDLE);

    APP_UART_METER_HANDLE->Init.BaudRate     = APP_MAINT_CLI_BAUD;
    APP_UART_METER_HANDLE->Init.WordLength   = UART_WORDLENGTH_8B;
    APP_UART_METER_HANDLE->Init.StopBits     = UART_STOPBITS_1;
    APP_UART_METER_HANDLE->Init.Parity       = UART_PARITY_NONE;
    APP_UART_METER_HANDLE->Init.Mode         = UART_MODE_TX_RX;
    APP_UART_METER_HANDLE->Init.HwFlowCtl    = UART_HWCONTROL_NONE;
    APP_UART_METER_HANDLE->Init.OverSampling = UART_OVERSAMPLING_16;

    if (HAL_UART_Init(APP_UART_METER_HANDLE) != HAL_OK)
    {
        APP_LOGW(MCLI_TAG, "[MCLI] uart open failed");
        return;
    }

    /* [MCLI-ORE-CLEAR 2026-11-30] 1200bps 계량기 구간에서 남은 ORE/FE/NE/PE 와
     * RX 데이터를 지우고 시작한다. 종전에는 DeInit/Init 만 해서 프레이밍 오류
     * 상태가 남았고, App_FsmMeterReinitUart() 가 같은 이유로 수행하는
     * 플래그 클리어 + RX 플러시와 비대칭이었다. */
    __HAL_UART_CLEAR_FLAG(APP_UART_METER_HANDLE,
                          UART_CLEAR_OREF | UART_CLEAR_FEF | UART_CLEAR_NEF | UART_CLEAR_PEF);
    __HAL_UART_SEND_REQ(APP_UART_METER_HANDLE, UART_RXDATA_FLUSH_REQUEST);

    APP_LOGN(MCLI_TAG, "[MCLI] window open baud=%lu", (unsigned long)APP_MAINT_CLI_BAUD);
}

static void McliUartClose(void)
{
    (void)HAL_UART_AbortReceive(APP_UART_METER_HANDLE);
    (void)HAL_UART_DeInit(APP_UART_METER_HANDLE);

    APP_UART_METER_HANDLE->Init.BaudRate     = APP_METER_BAUDRATE_FOR_KIND(App_DeviceConfigGetMeterKind());
    APP_UART_METER_HANDLE->Init.WordLength   = UART_WORDLENGTH_8B;
    APP_UART_METER_HANDLE->Init.StopBits     = UART_STOPBITS_1;
    APP_UART_METER_HANDLE->Init.Parity       = UART_PARITY_NONE;
    APP_UART_METER_HANDLE->Init.Mode         = UART_MODE_TX_RX;
    APP_UART_METER_HANDLE->Init.HwFlowCtl    = UART_HWCONTROL_NONE;
    APP_UART_METER_HANDLE->Init.OverSampling = UART_OVERSAMPLING_16;

    (void)HAL_UART_Init(APP_UART_METER_HANDLE);
    APP_LOGN(MCLI_TAG, "[MCLI] window closed, meter uart restored baud=%lu",
             (unsigned long)APP_METER_BAUDRATE);
}
 
static HAL_StatusTypeDef McliWriteEx(const char *p_text)
{
    HAL_StatusTypeDef st;

    if (p_text == NULL) { return HAL_ERROR; }

    st = HAL_UART_Transmit(APP_UART_METER_HANDLE,
                           (uint8_t *)p_text,
                           (uint16_t)strlen(p_text),
                           APP_MAINT_CLI_TX_TIMEOUT_MS);
    if (st == HAL_OK)
    {
        s_txOkCount++;
    }
    else
    {
        s_txFailCount++;
        /* HAL 이 거부한 경우에만 상태를 남긴다(정상 시 로그 없음). */
        APP_LOGW(MCLI_TAG, "[MCLI] tx FAIL st=%d gState=%d RxState=%d err=0x%08lX",
                 (int)st,
                 (int)APP_UART_METER_HANDLE->gState,
                 (int)APP_UART_METER_HANDLE->RxState,
                 (unsigned long)APP_UART_METER_HANDLE->ErrorCode);
    }
    return st;
}

/* [PROV-WARN 2026-12-03] 미주입 상태를 세션 시작 전에 알린다.
 * 툴 로그창에 그대로 보이므로 현장에서 재주입 누락을 즉시 인지할 수 있다.
 * 프로토콜 응답(OK/ERR)에는 손대지 않는다 — PC 툴 파싱을 깨지 않기 위함. */
static void McliWarnIfUnprovisioned(void)
{
    uint8_t serial20[APP_DEVICE_SERIAL_LEN];
    uint8_t state;

    /* [DEV-SERIAL20 2026-12-29] 'F' 표기 폐지 - 뒤 10자리의 우편 000 / 통신사 0 유무로 판정.
     * 미주입·부분 주입 모두 WARN 만 남기고 전송/응답에는 손대지 않는다. */
    App_MeterServerBuildDeviceSerial(serial20);
    state = App_MeterServerSerialProvisionState(serial20);
    if (state != APP_DEVICE_SERIAL_STATE_PROVISIONED)
    {
        APP_LOGW(MCLI_TAG, "[MCLI] WARN dev_serial %s (%.*s) -> SET serial_no <10 digits>",
                 App_MeterServerSerialProvisionName(state),
                 (int)APP_DEVICE_SERIAL_LEN, (const char *)serial20);
    }
}

static void McliWrite(const char *p_text)
{
    (void)McliWriteEx(p_text);
}

static void McliWriteU32(const char *p_key, uint32_t value)
{
    char buf[48];
    (void)snprintf(buf, sizeof(buf), "%s=%lu\r\n", p_key, (unsigned long)value);
    McliWrite(buf);
}

/* ============================================================
 *  BCD -> 숫자 문자열
 * ============================================================ */
static uint16_t McliBcdToStr(const uint8_t *p_bcd, uint16_t byteCount,
                             char *p_out, uint16_t outSize)
{
    uint16_t i;
    uint16_t n = 0u;

    if ((p_bcd == NULL) || (p_out == NULL) || (outSize == 0u)) { return 0u; }

    for (i = 0u; (i < byteCount) && ((n + 1u) < outSize); i++)
    {
        uint8_t hi = (uint8_t)(p_bcd[i] >> 4);
        uint8_t lo = (uint8_t)(p_bcd[i] & 0x0Fu);

        if (hi <= 9u) { p_out[n++] = (char)('0' + hi); }
        if ((lo <= 9u) && ((n + 1u) < outSize)) { p_out[n++] = (char)('0' + lo); }
    }
    p_out[n] = '\0';
    return n;
}

/* ============================================================
 *  CFG 출력
 * ============================================================ */
/* [0069] GET <key> 단일 조회. CFG 와 같은 소스를 읽어 한 줄만 돌려준다.
 * 분기는 인덱스가 아니라 McliField_t 로 수행하므로 테이블 순서가 바뀌어도 안전하다.
 * 반환: 1=출력함, 0=알 수 없는 키. */
static uint8_t McliEmitOneValue(int8_t keyIdx)
{
    AppMeterServerFormatOptions_t opt;
    AppDeviceConfig_t dev;
    const AppBc95Quality_t *p_q;
    char num[40];
    char buf[96];
    uint32_t mv = 0u;
    uint32_t vdda = 0u;

    if ((keyIdx < 0) || ((uint8_t)keyIdx >= (uint8_t)(sizeof(kMcliKeys) / sizeof(kMcliKeys[0]))))
    {
        return 0u;
    }

    (void)memset(&opt, 0, sizeof(opt));
    (void)App_MeterServerOptionsLoad(&opt);
    (void)memset(&dev, 0, sizeof(dev));
    (void)App_DeviceConfigLoad(&dev);

    switch (kMcliKeys[(uint8_t)keyIdx].field)
    {
        case MCLI_F_FW_VER:
            (void)snprintf(buf, sizeof(buf), "OK %s\r\n", APP_FW_VERSION_STRING);
            break;

        case MCLI_F_IMEI:
            (void)McliBcdToStr(&opt.mobileIdBcd[0], APP_BC95_IMEI_BCD_BYTES, num, sizeof(num));
            (void)snprintf(buf, sizeof(buf), "OK %s\r\n", num);
            break;

        case MCLI_F_IMSI:
            (void)McliBcdToStr(&opt.mobileIdBcd[APP_BC95_IMEI_BCD_BYTES],
                               APP_BC95_IMSI_BCD_BYTES, num, sizeof(num));
            (void)snprintf(buf, sizeof(buf), "OK %s\r\n", num);
            break;

        case MCLI_F_DEV_SERIAL:
            (void)snprintf(buf, sizeof(buf), "OK %.*s\r\n",
                           (int)APP_DEVICE_SERIAL_LEN, (const char *)opt.deviceSerial);
            break;

        case MCLI_F_ICCID:
        {
            char iccidBuf[APP_NBIOT_SIM_ICCID_BUF_SIZE];
            if (App_NBIoTGetSimIccid(iccidBuf, sizeof(iccidBuf)) == APP_TRUE)
            {
                (void)snprintf(buf, sizeof(buf), "OK %s\r\n", iccidBuf);
            }
            else
            {
                (void)snprintf(buf, sizeof(buf), "OK n/a\r\n");
            }
            break;
        }

        case MCLI_F_RSRP:
            p_q = App_Bc95AtGetQuality();
            if ((p_q != NULL) && (p_q->valid != 0u))
            {
                (void)snprintf(buf, sizeof(buf), "OK %d\r\n", (int)p_q->rsrpDbm);
            }
            else
            {
                (void)snprintf(buf, sizeof(buf), "OK n/a\r\n");
            }
            break;

        case MCLI_F_METERING_H:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n", (unsigned)opt.meteringPeriodHours);
            break;
        case MCLI_F_REPORTING_H:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n", (unsigned)opt.reportingPeriodHours);
            break;
        case MCLI_F_SPREAD_H:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n", (unsigned)opt.reportingSpreadHours);
            break;
        case MCLI_F_SERIAL_NO:
            /* [DEV-SERIAL20] serial_no = 단말기번호 뒤 10자리 (우편3 + 망·통신사1 + 일련번호6) */
            (void)snprintf(buf, sizeof(buf), "OK %.10s\r\n",
                           (const char *)&opt.deviceSerial[APP_DEVICE_SERIAL_HEAD_LEN]);
            break;
        case MCLI_F_RSRP_CACHED:
        {
            int16_t cachedRsrp = 0;
            uint32_t cachedDay = 0u;

            if (App_DeviceConfigGetCachedRsrp(&cachedRsrp, &cachedDay) == APP_STATUS_OK)
            {
                (void)snprintf(buf, sizeof(buf), "OK %d\r\n", (int)cachedRsrp);
            }
            else
            {
                (void)snprintf(buf, sizeof(buf), "OK n/a\r\n");
            }
            break;
        }
        case MCLI_F_OFFPEAK_ONLY:
            (void)snprintf(buf, sizeof(buf), "OK %s\r\n",
                           App_MeterServerOffPeakModeName(opt.offPeakMode));
            break;
        case MCLI_F_OFFPEAK_START:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n", (unsigned)opt.offPeakStartHour);
            break;
        case MCLI_F_OFFPEAK_END:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n", (unsigned)opt.offPeakEndHour);
            break;

        case MCLI_F_METER_KIND:
            (void)snprintf(buf, sizeof(buf), "OK %s\r\n",
                           App_DeviceConfigMeterKindName(dev.meterKind));
            break;

        case MCLI_F_BUZZER:
            (void)snprintf(buf, sizeof(buf), "OK %s\r\n",
                           (App_DeviceConfigGetBuzzerEnabled() == APP_TRUE) ? "on" : "off");
            break;

        case MCLI_F_SNR_XWEAK:
        {
            AppCommSignalThreshold_t th;

            App_DeviceConfigGetCommThresholds(&th);
            (void)snprintf(buf, sizeof(buf), "OK %d\r\n", (int)th.snrExtremeWeakDb);
            break;
        }

        case MCLI_F_WEAK_REPORT:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n",
                           (unsigned)App_DeviceConfigGetWeakReportHours());
            break;

        case MCLI_F_RSRP_WEAK:
        case MCLI_F_RSSI_WEAK:
        case MCLI_F_RSRP_XWEAK:
        {
            AppCommSignalThreshold_t th;
            int32_t v;

            App_DeviceConfigGetCommThresholds(&th);
            if (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_RSRP_WEAK)
            {
                v = (int32_t)th.rsrpWeakDbm;
            }
            else if (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_RSSI_WEAK)
            {
                v = (int32_t)th.rssiWeakDbm;
            }
            else
            {
                v = (int32_t)th.rsrpExtremeWeakDbm;
            }
            (void)snprintf(buf, sizeof(buf), "OK %ld\r\n", (long)v);
            break;
        }

        case MCLI_F_SERVER_DOMAIN:
            (void)snprintf(buf, sizeof(buf), "OK %s\r\n", App_DeviceConfigGetServerDomain());
            break;

        case MCLI_F_QREP_DOMAIN:
            (void)snprintf(buf, sizeof(buf), "OK %s\r\n", App_DeviceConfigGetQrepDomain());
            break;

        case MCLI_F_PLATFORM_DOMAIN:
            (void)snprintf(buf, sizeof(buf), "OK %s\r\n", App_DeviceConfigGetPlatformDomain());
            break;

        case MCLI_F_PLATFORM_PORT:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n", (unsigned)App_DeviceConfigGetPlatformPort());
            break;

        case MCLI_F_MGMT_DOMAIN:
            (void)snprintf(buf, sizeof(buf), "OK %s\r\n", App_DeviceConfigGetMgmtDomain());
            break;

        case MCLI_F_SERVICE_PORT:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n", (unsigned)App_DeviceConfigGetServicePort());
            break;

        case MCLI_F_MGMT_PORT:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n", (unsigned)App_DeviceConfigGetMgmtPort());
            break;

        case MCLI_F_QREP_PORT:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n", (unsigned)App_DeviceConfigGetQrepPort());
            break;

        case MCLI_F_RSRP_MARGIN:
        case MCLI_F_PRE_ABORT_RSRP:
        case MCLI_F_PRE_ABORT_RSSI:
        {
            AppCommSignalThreshold_t th;
            int32_t v;

            App_DeviceConfigGetCommThresholds(&th);
            if (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_RSRP_MARGIN)
            {
                v = (int32_t)th.recoverMarginDb;
            }
            else if (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_PRE_ABORT_RSRP)
            {
                v = (int32_t)th.preAttachAbortRsrp;
            }
            else
            {
                v = (int32_t)th.preAttachAbortRssi;
            }
            (void)snprintf(buf, sizeof(buf), "OK %ld\r\n", (long)v);
            break;
        }

        case MCLI_F_BATT_MV:
            if (Battery_ReadVoltage_mV(&mv, &vdda) == HAL_OK)
            {
                (void)snprintf(buf, sizeof(buf), "OK %lu\r\n", (unsigned long)mv);
            }
            else
            {
                (void)snprintf(buf, sizeof(buf), "OK 0\r\n");
            }
            break;

        case MCLI_F_REC_COUNT:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n", (unsigned)App_MeterStorageCount());
            break;

        default:
            return 0u;
    }

    McliWrite(buf);
    return 1u;
}

/* [CFG-CAT] cat=MCLI_CAT_ALL 이면 전체 — 기존 `CFG` 응답과 동일하다(하위호환).
 * 분류별 조회는 `CFG OP` / `CFG DEV` / `CFG INFO`. */
static uint8_t McliCatMatch(uint8_t want, McliCategory_t cat)
{
    return (uint8_t)((want == (uint8_t)MCLI_CAT_ALL) || (want == (uint8_t)cat));
}

static void McliEmitConfig(uint8_t cat)
{
    AppMeterServerFormatOptions_t opt;
    AppDeviceConfig_t dev;
    char num[40];
    char buf[96];
    uint32_t mv = 0u;
    uint32_t vdda = 0u;

    if (App_MeterServerOptionsLoad(&opt) != APP_STATUS_OK)
    {
        McliWrite("ERR 5 load\r\n");
        return;
    }

    (void)memset(&dev, 0, sizeof(dev));
    (void)App_DeviceConfigLoad(&dev);

    McliWrite("OK\r\n");

    /* ---------- INFO : 조회 전용 ---------- */
    if (McliCatMatch(cat, MCLI_CAT_INFO) != 0u)
    {
        McliWrite("fw_ver=" APP_FW_VERSION_STRING "\r\n");

        /* [FLASH-KB 2026-12-21] 부품 Flash 크기(KB)를 앱이 직접 보고한다.
         *  UART 부트로더는 시스템 메모리 raw read 를 거부하고(-r/-r32 실패),
         *  -ob displ 의 Flash 크기는 Device ID 추정값이라 128K 부품에도 192K 로
         *  찍힌다. 공장 기록 레지스터(0x1FF8007C)는 앱 모드에서 제약 없이 읽힌다.
         *  PC 툴은 이 값을 칩 정보 표시와 "이미지가 부품에 들어가는가" 사전 검사에
         *  쓴다. 값이 비정상이면 0 을 보고해 툴이 판정 포기 표시를 하게 한다. */
        {
            uint32_t flashKb = (uint32_t)(*(volatile uint16_t *)0x1FF8007Cu);

            if ((flashKb < 32u) || (flashKb > 512u))
            {
                flashKb = 0u;
            }

            (void)snprintf(buf, sizeof(buf), "flash_kb=%lu\r\n",
                           (unsigned long)flashKb);
            McliWrite(buf);
        }

        (void)McliBcdToStr(&opt.mobileIdBcd[0], APP_BC95_IMEI_BCD_BYTES, num, sizeof(num));
        (void)snprintf(buf, sizeof(buf), "imei=%s\r\n", num);
        McliWrite(buf);

        (void)McliBcdToStr(&opt.mobileIdBcd[APP_BC95_IMEI_BCD_BYTES],
                           APP_BC95_IMSI_BCD_BYTES, num, sizeof(num));
        (void)snprintf(buf, sizeof(buf), "imsi=%s\r\n", num);
        McliWrite(buf);

        (void)snprintf(buf, sizeof(buf), "dev_serial=%.*s\r\n",
                       (int)APP_DEVICE_SERIAL_LEN, (const char *)opt.deviceSerial);
        McliWrite(buf);

        /* [DEV-SERIAL20] serial_no = 단말기번호 뒤 10자리 (종전 device config 6자리는 미사용). */
        (void)snprintf(buf, sizeof(buf), "serial_no=%.10s\r\n",
                       (const char *)&opt.deviceSerial[APP_DEVICE_SERIAL_HEAD_LEN]);
        McliWrite(buf);

        {
            char iccidBuf[APP_NBIOT_SIM_ICCID_BUF_SIZE];

            if (App_NBIoTGetSimIccid(iccidBuf, sizeof(iccidBuf)) == APP_TRUE)
            {
                (void)snprintf(buf, sizeof(buf), "iccid=%s\r\n", iccidBuf);
                McliWrite(buf);
            }
            else
            {
                McliWrite("iccid=n/a\r\n");
            }
        }

        {
            const AppBc95Quality_t *p_q = App_Bc95AtGetQuality();

            if ((p_q != NULL) && (p_q->valid != 0u))
            {
                (void)snprintf(buf, sizeof(buf), "rsrp=%d\r\n", (int)p_q->rsrpDbm);
                McliWrite(buf);
            }
            else
            {
                McliWrite("rsrp=n/a\r\n");
            }
        }
    }

    /* ---------- DEV : 장치 설정 ---------- */
    if (McliCatMatch(cat, MCLI_CAT_DEV) != 0u)
    {
        AppCommSignalThreshold_t th;

        (void)snprintf(buf, sizeof(buf), "meter_kind=%s\r\n",
                       App_DeviceConfigMeterKindName(dev.meterKind));
        McliWrite(buf);

        (void)snprintf(buf, sizeof(buf), "buzzer=%s\r\n",
                       (App_DeviceConfigGetBuzzerEnabled() == APP_TRUE) ? "on" : "off");
        McliWrite(buf);

        App_DeviceConfigGetCommThresholds(&th);
        (void)snprintf(buf, sizeof(buf), "rsrp_weak=%d\r\n",  (int)th.rsrpWeakDbm);
        McliWrite(buf);
        (void)snprintf(buf, sizeof(buf), "rssi_weak=%d\r\n",  (int)th.rssiWeakDbm);
        McliWrite(buf);
        (void)snprintf(buf, sizeof(buf), "rsrp_xweak=%d\r\n", (int)th.rsrpExtremeWeakDbm);
        McliWrite(buf);
        (void)snprintf(buf, sizeof(buf), "snr_xweak=%d\r\n", (int)th.snrExtremeWeakDb);
        McliWrite(buf);
        McliWriteU32("weak_report_h", (uint32_t)App_DeviceConfigGetWeakReportHours());
        (void)snprintf(buf, sizeof(buf), "rsrp_margin=%u\r\n", (unsigned)th.recoverMarginDb);
        McliWrite(buf);
        (void)snprintf(buf, sizeof(buf), "pre_abort_rsrp=%d\r\n", (int)th.preAttachAbortRsrp);
        McliWrite(buf);
        (void)snprintf(buf, sizeof(buf), "pre_abort_rssi=%d\r\n", (int)th.preAttachAbortRssi);
        McliWrite(buf);

        {
            AppDevCfgNet_t net;

            App_DeviceConfigGetNet(&net);
            (void)snprintf(buf, sizeof(buf), "server_domain=%s\r\n", net.serverDomain);
            McliWrite(buf);
            (void)snprintf(buf, sizeof(buf), "service_port=%u\r\n", (unsigned)net.servicePort);
            McliWrite(buf);
            (void)snprintf(buf, sizeof(buf), "mgmt_port=%u\r\n", (unsigned)net.mgmtPort);
            McliWrite(buf);
            (void)snprintf(buf, sizeof(buf), "qrep_port=%u\r\n", (unsigned)net.qrepPort);
            McliWrite(buf);
            (void)snprintf(buf, sizeof(buf), "qrep_domain=%s\r\n", net.qrepDomain);
            McliWrite(buf);
            (void)snprintf(buf, sizeof(buf), "mgmt_domain=%s\r\n", net.mgmtDomain);
            McliWrite(buf);
            (void)snprintf(buf, sizeof(buf), "platform_domain=%s\r\n", net.platformDomain);
            McliWrite(buf);
            (void)snprintf(buf, sizeof(buf), "platform_port=%u\r\n", (unsigned)net.platformPort);
            McliWrite(buf);
            /* [SERVCODE-CFG 2026-12-15] AT+QLWEPNS=0,<code> 에 쓰이는 4자 코드 */
            (void)snprintf(buf, sizeof(buf), "platform_servcode=%s\r\n", net.servCode);
            McliWrite(buf);
        }

        /* [OFFPEAK-CAT 2026-12-04] OP -> DEV 이동. 사용자 의도(auto/on/off)와
         * 실효값(offpeak_active)을 함께 보여준다. */
        {
            AppMeterServerFormatOptions_t oopt;

            if (App_MeterServerOptionsLoad(&oopt) == APP_STATUS_OK)
            {
                McliWrite("offpeak_only=");
                McliWrite(App_MeterServerOffPeakModeName(oopt.offPeakMode));
                McliWrite("\r\n");
                McliWriteU32("offpeak_active", (uint32_t)oopt.offPeakOnly);
                McliWriteU32("offpeak_start", oopt.offPeakStartHour);
                McliWriteU32("offpeak_end",   oopt.offPeakEndHour);
            }
        }
    }

    /* ---------- OP : 운영 파라미터 ---------- */
    if (McliCatMatch(cat, MCLI_CAT_OP) != 0u)
    {
        McliWriteU32("metering_h",        opt.meteringPeriodHours);
        McliWriteU32("reporting_h",       opt.reportingPeriodHours);
        McliWriteU32("spread_h",          opt.reportingSpreadHours);
        /* [OFFPEAK-CAT 2026-12-04] offpeak_* 3종은 DEV 로 이동했다(아래 DEV 블록). */
    }

    /* ---------- INFO (계속) : 측정값 ---------- */
    if (McliCatMatch(cat, MCLI_CAT_INFO) != 0u)
    {
        int16_t cachedRsrp = 0;
        uint32_t cachedDay = 0u;

        if (App_DeviceConfigGetCachedRsrp(&cachedRsrp, &cachedDay) == APP_STATUS_OK)
        {
            (void)snprintf(buf, sizeof(buf), "rsrp_cached=%d\r\n", (int)cachedRsrp);
        }
        else
        {
            (void)snprintf(buf, sizeof(buf), "rsrp_cached=n/a\r\n");
        }
        McliWrite(buf);
        if (Battery_ReadVoltage_mV(&mv, &vdda) == HAL_OK)
        {
            McliWriteU32("batt_mv", mv);
        }
        else
        {
            McliWrite("batt_mv=0\r\n");
        }

        McliWriteU32("rec_count", (uint32_t)App_MeterStorageCount());
    }

    McliWrite(".\r\n");
}

/* ============================================================
 *  SET 처리
 * ============================================================ */
/* [COMM-THRESH 2026-12-03] 부호 있는 10진 파싱(-140 ~ -40 dBm). 실패 시 0 반환. */
static uint8_t McliParseI32(const char *p_text, int32_t *p_value)
{
    const char *p = p_text;
    int32_t v = 0;
    uint8_t neg = 0u;
    uint8_t digits = 0u;

    if ((p == NULL) || (p_value == NULL)) { return 0u; }

    if (*p == '-') { neg = 1u; p++; }
    else if (*p == '+') { p++; }

    while ((*p >= '0') && (*p <= '9'))
    {
        v = (v * 10) + (int32_t)(*p - '0');
        p++;
        digits++;
        if (digits > 4u) { return 0u; }
    }

    if ((digits == 0u) || (*p != '\0')) { return 0u; }

    *p_value = (neg != 0u) ? -v : v;
    return 1u;
}

static uint8_t McliParseU32(const char *p_text, uint32_t *p_value)
{
    char *end = NULL;
    unsigned long v;

    if ((p_text == NULL) || (p_value == NULL) || (*p_text == '\0')) { return 0u; }

    v = strtoul(p_text, &end, 10);
    if ((end == p_text) || (*end != '\0')) { return 0u; }

    *p_value = (uint32_t)v;
    return 1u;
}

static int8_t McliLookupKey(const char *p_key)
{
    uint8_t i;
    for (i = 0u; i < (uint8_t)(sizeof(kMcliKeys) / sizeof(kMcliKeys[0])); i++)
    {
        if (strcmp(kMcliKeys[i].p_key, p_key) == 0) { return (int8_t)i; }
    }
    return -1;
}

static void McliApplyOption(AppMeterServerFormatOptions_t *p_opt,
                            McliField_t field, uint32_t v)
{
    switch (field)
    {
        case MCLI_F_METERING_H:        p_opt->meteringPeriodHours  = (uint8_t)v; break;
        case MCLI_F_REPORTING_H:       p_opt->reportingPeriodHours = (uint8_t)v; break;
        case MCLI_F_SPREAD_H:          p_opt->reportingSpreadHours = (uint8_t)v; break;
        case MCLI_F_OFFPEAK_START:       p_opt->offPeakStartHour       = (uint8_t)v; break;
        case MCLI_F_OFFPEAK_END:         p_opt->offPeakEndHour         = (uint8_t)v; break;
        default: break;
    }
}

static void McliHandleSet(const char *p_key, const char *p_val)
{
    AppMeterServerFormatOptions_t opt;
    AppDeviceConfig_t dev;
    uint32_t v = 0u;
    int8_t keyIdx = McliLookupKey(p_key);
    McliField_t field;

    if (keyIdx < 0)              { McliWrite("ERR 1 unknown_key\r\n"); return; }
    if (kMcliKeys[(uint8_t)keyIdx].writable == 0u)
    {
        McliWrite("ERR 2 readonly\r\n"); return;
    }

    /* [DEV-SERIAL20 2026-12-29] SET dev_serial <20자리> — 양산 주입(20자리 전체 기록).
     * 문자열이므로 숫자 파싱 전에 처리한다. 형식 검증 실패는 ERR 3. */
    if (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_DEV_SERIAL)
    {
        if (App_MeterServerOptionsSetDeviceSerial(p_val) == APP_STATUS_OK)
        {
            McliWrite("OK\r\n");
        }
        else
        {
            McliWrite("ERR 3 bad_value\r\n");
        }
        return;
    }

    /* [DEV-SERIAL20] SET serial_no <10자리> — 뒤 10자리만 교체(앞 10자리 유지).
     * 종전 "6자리 일련번호 주입" 의미는 폐지. 검증 실패(비숫자·길이·우편 000·통신사 0/8/9·
     * 일련번호 000000)는 ERR 3. */
    if (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_SERIAL_NO)
    {
        if (App_MeterServerOptionsSetSerialNo(p_val) == APP_STATUS_OK)
        {
            McliWrite("OK\r\n");
        }
        else
        {
            McliWrite("ERR 3 bad_value\r\n");
        }
        return;
    }

    /* [SNR-XWEAK 2026-12-04] 극약전계 SNR 임계값. 0 도 유효한 값이므로 음수 전용
     * 임계값 그룹(-140..-40)과 분리한다. 허용 -30..30 dB. */
    if (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_SNR_XWEAK)
    {
        int32_t v = 0;
        AppCommSignalThreshold_t th;

        if (McliParseI32(p_val, &v) == 0u)          { McliWrite("ERR 3 bad_value\r\n"); return; }
        if ((v < -30) || (v > 30))                  { McliWrite("ERR 5 range\r\n");     return; }

        App_DeviceConfigGetCommThresholds(&th);
        th.snrExtremeWeakDb = (int8_t)v;

        if (App_DeviceConfigSetCommThresholds(&th) == APP_STATUS_OK)
        {
            App_CommSignalThresholdsReload();
            McliWrite("OK\r\n");
        }
        else
        {
            McliWrite("ERR 5 range\r\n");
        }
        return;
    }

    /* [WEAK-REPORT 2026-12-04] 약전계 보고 주기 — 적응 사다리 기준값. */
    if (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_WEAK_REPORT)
    {
        int32_t v = 0;

        if ((McliParseI32(p_val, &v) == 0u) || (v <= 0)) { McliWrite("ERR 3 bad_value\r\n"); return; }

        if (App_DeviceConfigSetWeakReportHours((uint8_t)v) == APP_STATUS_OK)
        {
            /* 사다리 기준값이 바뀌면 다음 판정부터 반영된다. */
            McliWrite("OK\r\n");
        }
        else
        {
            McliWrite("ERR 5 range\r\n");
        }
        return;
    }

    /* [COMM-THRESH 2026-12-03] 약전계 판정 임계값. 음수 dBm 필수, -140..-40 범위.
     * 극약전계(xweak)는 반드시 약전계(rsrp_weak) 이하(=더 음수)여야 저장된다. */
    if ((kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_RSRP_WEAK) ||
        (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_RSSI_WEAK) ||
        (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_RSRP_XWEAK))
    {
        int32_t v = 0;
        AppCommSignalThreshold_t th;

        if ((McliParseI32(p_val, &v) == 0u) || (v >= 0))
        {
            McliWrite("ERR 3 bad_value\r\n"); return;
        }

        App_DeviceConfigGetCommThresholds(&th);

        if (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_RSRP_WEAK)
        {
            th.rsrpWeakDbm = (int8_t)v;
        }
        else if (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_RSSI_WEAK)
        {
            th.rssiWeakDbm = (int8_t)v;
        }
        else
        {
            th.rsrpExtremeWeakDbm = (int8_t)v;
        }

        if (App_DeviceConfigSetCommThresholds(&th) == APP_STATUS_OK)
        {
            App_CommSignalThresholdsReload();
            McliWrite("OK\r\n");
        }
        else
        {
            McliWrite("ERR 5 range\r\n");
        }
        return;
    }

    /* [DEVCFG-MGMT-INDEP 2026-12-03] 관제 전용 호스트 — 서비스 도메인과 독립.
     * 편의를 위해 "auto" 는 공장 기본값(APP_DEFAULT_MGMT_DOMAIN)으로 되돌리는 별칭으로 둔다. */
    if (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_MGMT_DOMAIN)
    {
        AppDevCfgNet_t net;

        App_DeviceConfigGetNet(&net);
        (void)memset(net.mgmtDomain, 0, sizeof(net.mgmtDomain));

        if (strcmp(p_val, "auto") == 0)
        {
            (void)memcpy(net.mgmtDomain, APP_DEFAULT_MGMT_DOMAIN,
                         strlen(APP_DEFAULT_MGMT_DOMAIN));
        }
        else
        {
            if ((strlen(p_val) == 0u) || (strlen(p_val) >= (size_t)APP_DEVCFG_DOMAIN_LEN))
            {
                McliWrite("ERR 3 bad_value\r\n"); return;
            }
            (void)memcpy(net.mgmtDomain, p_val, strlen(p_val));
        }

        McliWrite((App_DeviceConfigSetNet(&net) == APP_STATUS_OK) ? "OK\r\n" : "ERR 5 range\r\n");
        return;
    }

    /* [DEVCFG-NET 2026-12-03] 서버 도메인 / 포트 / 계량기 baud.
     * 개별 키 하나만 바꾸므로 현재 설정을 읽어 해당 항목만 교체한 뒤 통째로 저장한다. */
    /* [OFFPEAK-MODE 2026-12-04] offpeak_only 는 문자열 3택.
     *  auto = 적응 알고리즘이 실효값 결정, on/off = 사용자 강제. */
    if (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_OFFPEAK_ONLY)
    {
        AppMeterServerFormatOptions_t opt;
        uint8_t mode;

        if (strcmp(p_val, "auto") == 0)      { mode = APP_OFFPEAK_MODE_AUTO; }
        else if (strcmp(p_val, "on") == 0)   { mode = APP_OFFPEAK_MODE_ON; }
        else if (strcmp(p_val, "off") == 0)  { mode = APP_OFFPEAK_MODE_OFF; }
        else { McliWrite("ERR 3 bad_value\r\n"); return; }

        if (App_MeterServerOptionsLoad(&opt) != APP_STATUS_OK)
        {
            McliWrite("ERR 5 load\r\n"); return;
        }
        opt.offPeakMode = mode;
        McliWrite((App_MeterServerOptionsUpdate(&opt) == APP_STATUS_OK) ? "OK\r\n" : "ERR 5 range\r\n");
        return;
    }

    switch (kMcliKeys[(uint8_t)keyIdx].field)
    {
        /* [SERVCODE-CFG 2026-12-15] 서비스 코드: 정확히 4자, 영문 대문자/숫자만.
         * 도메인/포트와 달리 "빈 값=기본값" 을 허용하지 않는다(모뎀 AT 인자라
         * 빈 문자열이면 AT+QLWEPNS=0, 가 되어 파라미터 오류가 난다). */
        case MCLI_F_PLATFORM_SERVCODE:
        {
            AppDevCfgNet_t net;

            App_DeviceConfigGetNet(&net);
            (void)memset(net.servCode, 0, sizeof(net.servCode));
            if (strlen(p_val) != (size_t)APP_DEVCFG_SERVCODE_LEN)
            {
                McliWrite("ERR 3 bad_value\r\n"); return;
            }
            (void)memcpy(net.servCode, p_val, (size_t)APP_DEVCFG_SERVCODE_LEN);
            if (App_DeviceConfigSetNet(&net) != APP_STATUS_OK)
            {
                McliWrite("ERR 3 bad_value\r\n"); return;
            }
            McliWrite("OK\r\n");
            return;
        }
        case MCLI_F_QREP_DOMAIN:
        case MCLI_F_PLATFORM_DOMAIN:
        case MCLI_F_PLATFORM_PORT:
        case MCLI_F_SERVER_DOMAIN:
        case MCLI_F_SERVICE_PORT:
        case MCLI_F_MGMT_PORT:
        case MCLI_F_QREP_PORT:
        {
            AppDevCfgNet_t net;
            uint32_t tv = 0u;

            App_DeviceConfigGetNet(&net);

            if ((kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_SERVER_DOMAIN) ||
                (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_QREP_DOMAIN) ||
                (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_PLATFORM_DOMAIN))
            {
                if ((strlen(p_val) == 0u) || (strlen(p_val) >= (size_t)APP_DEVCFG_DOMAIN_LEN))
                {
                    McliWrite("ERR 3 bad_value\r\n"); return;
                }
                if (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_SERVER_DOMAIN)
                {
                    (void)memset(net.serverDomain, 0, sizeof(net.serverDomain));
                    (void)memcpy(net.serverDomain, p_val, strlen(p_val));
                }
                else if (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_QREP_DOMAIN)
                {
                    (void)memset(net.qrepDomain, 0, sizeof(net.qrepDomain));
                    (void)memcpy(net.qrepDomain, p_val, strlen(p_val));
                }
                else
                {
                    (void)memset(net.platformDomain, 0, sizeof(net.platformDomain));
                    (void)memcpy(net.platformDomain, p_val, strlen(p_val));
                }
            }
            else
            {
                if (McliParseU32(p_val, &tv) == 0u) { McliWrite("ERR 3 bad_value\r\n"); return; }

                if (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_SERVICE_PORT)      { net.servicePort = (uint16_t)tv; }
                else if (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_MGMT_PORT)    { net.mgmtPort    = (uint16_t)tv; }
                else if (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_QREP_PORT)    { net.qrepPort    = (uint16_t)tv; }
                else if (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_PLATFORM_PORT){ net.platformPort = (uint16_t)tv; }
            }

            if (App_DeviceConfigSetNet(&net) == APP_STATUS_OK)
            {
                McliWrite("OK\r\n");
            }
            else
            {
                McliWrite("ERR 5 range\r\n");
            }
            return;
        }

        case MCLI_F_RSRP_MARGIN:
        case MCLI_F_PRE_ABORT_RSRP:
        case MCLI_F_PRE_ABORT_RSSI:
        {
            AppCommSignalThreshold_t th;
            int32_t v = 0;

            if (McliParseI32(p_val, &v) == 0u) { McliWrite("ERR 3 bad_value\r\n"); return; }

            App_DeviceConfigGetCommThresholds(&th);
            if (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_RSRP_MARGIN)
            {
                if (v < 0) { McliWrite("ERR 3 bad_value\r\n"); return; }
                th.recoverMarginDb = (uint8_t)v;
            }
            else if (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_PRE_ABORT_RSRP)
            {
                if (v >= 0) { McliWrite("ERR 3 bad_value\r\n"); return; }
                th.preAttachAbortRsrp = (int8_t)v;
            }
            else
            {
                if (v >= 0) { McliWrite("ERR 3 bad_value\r\n"); return; }
                th.preAttachAbortRssi = (int8_t)v;
            }

            if (App_DeviceConfigSetCommThresholds(&th) == APP_STATUS_OK)
            {
                App_CommSignalThresholdsReload();
                McliWrite("OK\r\n");
            }
            else
            {
                McliWrite("ERR 5 range\r\n");
            }
            return;
        }

        default:
            break;
    }

    /* [BUZZER-POLICY 2026-12-03] on/off(또는 1/0). EEPROM device config ioFlags bit0 저장. */
    if (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_BUZZER)
    {
        uint8_t enable;
        uint32_t tv = 0u;

        if ((strcmp(p_val, "on") == 0) || (strcmp(p_val, "true") == 0) || (strcmp(p_val, "1") == 0))
        {
            enable = APP_TRUE;
        }
        else if ((strcmp(p_val, "off") == 0) || (strcmp(p_val, "false") == 0) || (strcmp(p_val, "0") == 0))
        {
            enable = APP_FALSE;
        }
        else if (McliParseU32(p_val, &tv) != 0u)
        {
            enable = (tv != 0u) ? APP_TRUE : APP_FALSE;
        }
        else
        {
            McliWrite("ERR 3 bad_value\r\n"); return;
        }

        if (App_DeviceConfigSetBuzzerEnabled(enable) == APP_STATUS_OK)
        {
            McliWrite("OK\r\n");
        }
        else
        {
            McliWrite("ERR 4 save_fail\r\n");
        }
        return;
    }
 
    /* [METER-KIND 2026-12-03] 숫자(0/1)와 이름(meter/normal, sc1xx/sc1xxx) 모두 허용. */
    if (kMcliKeys[(uint8_t)keyIdx].field == MCLI_F_METER_KIND)
    {
        uint8_t kind;
        uint32_t tv = 0u;

        if ((strcmp(p_val, "meter") == 0) || (strcmp(p_val, "normal") == 0))
        {
            kind = (uint8_t)APP_METER_KIND_NORMAL;
        }
        else if ((strcmp(p_val, "sc1xx") == 0) || (strcmp(p_val, "sc1xxx") == 0))
        {
            kind = (uint8_t)APP_METER_KIND_SC1XXX;
        }
        else if ((McliParseU32(p_val, &tv) != 0u) && (tv <= 1u))
        {
            kind = (uint8_t)tv;
        }
        else
        {
            McliWrite("ERR 3 bad_value\r\n"); return;
        }

        if (App_DeviceConfigSetMeterKind(kind) == APP_STATUS_OK)
        {
            McliWrite("OK\r\n");
            APP_LOGN("MCLI", "[MeterKind] set %s -> next meter probe applies",
                     App_DeviceConfigMeterKindName(kind));
        }
        else
        {
            McliWrite("ERR 9 save\r\n");
        }
        return;
    }

    if (McliParseU32(p_val, &v) == 0u) { McliWrite("ERR 3 bad_value\r\n"); return; }

    field = kMcliKeys[(uint8_t)keyIdx].field;

    (void)dev;   /* [PROD-SLIM] MCLI device config 항목 없음 */

    if (App_MeterServerOptionsLoad(&opt) != APP_STATUS_OK)
    {
        McliWrite("ERR 5 load\r\n"); return;
    }

    McliApplyOption(&opt, field, v);

    if (App_MeterServerOptionsValidate(&opt) != APP_STATUS_OK)
    {
        McliWrite("ERR 3 bad_value\r\n"); return;
    }
    if (App_MeterServerOptionsSave(&opt) != APP_STATUS_OK)
    {
        McliWrite("ERR 6 save\r\n"); return;
    }
    McliWrite("OK\r\n");
}

/* ============================================================
 *  ERASE / FW / EXIT
 * ============================================================ */
static void McliHandleErase(const char *p_arg)
{
    char buf[40];
    uint8_t all = 0u;

    if (strcmp(p_arg, "ALL") == 0)      { all = 1u; }
    else if (strcmp(p_arg, "CFG") != 0) { McliWrite("ERR 7 bad_arg\r\n"); return; }

    s_confirmToken = (uint16_t)((HAL_GetTick() % 9000u) + 1000u);
    (void)snprintf(buf, sizeof(buf), "CONFIRM %u %s\r\n",
                   (unsigned)s_confirmToken, all ? "ALL" : "CFG");
    McliWrite(buf);
}

static void McliHandleConfirm(const char *p_tok)
{
    uint32_t v = 0u;
    AppMeterServerFormatOptions_t opt;
    AppDeviceConfig_t dev;

    if ((McliParseU32(p_tok, &v) == 0u) || ((uint16_t)v != s_confirmToken))
    {
        McliWrite("ERR 8 bad_token\r\n");
        return;
    }
    s_confirmToken = 0u;

    if (App_MeterServerOptionsClear() != APP_STATUS_OK)
    {
        McliWrite("ERR 9 clear\r\n"); return;
    }
    (void)App_DeviceConfigClear();
    (void)memset(&dev, 0, sizeof(dev));
    App_DeviceConfigSetDefaults(&dev);
    (void)App_DeviceConfigSave(&dev);
    (void)memset(&opt, 0, sizeof(opt));
    App_MeterServerOptionsSetDefaults(&opt);
    (void)App_MeterServerOptionsSave(&opt);

    McliWrite("OK\r\n");
    APP_LOGN(MCLI_TAG, "[MCLI] erase cfg done");
}

static void McliHandleEraseAll(void)
{
    if (App_MeterStorageClearAll() != APP_STATUS_OK)
    {
        McliWrite("ERR 10 clear_data\r\n");
        return;
    }
    McliWrite("OK\r\n");
    APP_LOGN(MCLI_TAG, "[MCLI] erase all done");
}

static void McliEnterBootloader(void)
{
    McliWrite("WLWT-FW\r\n");
    APP_LOGN(MCLI_TAG, "[MCLI] fw: BOOT0 set -> reset");

    /* C6(10uF) 충전으로 BOOT0 를 리셋 구간까지 유지시킨다. */
    App_HwSetChargeBoot0(GPIO_PIN_SET);
    HAL_Delay(APP_MAINT_CLI_BOOT0_HOLD_MS);
    NVIC_SystemReset();
    while (1) { }
}

/* ============================================================
 *  라인 처리
 * ============================================================ */
static void McliProcessLine(void)
{
    /* [MCLI-HANDSHAKE-IDEMPOTENT 2026-11-30] PC 도구는 WLWT 프레임을 반복 전송한다.
     * 세션 중에도 매직 프레임이 오면 응답을 다시 보내 핸드셰이크를 멱등하게 만든다.
     * 종전에는 세션 개방 시 "1회만" WLWT-READY 를 보냈고, PC 가 그 한 줄을 놓치면
     * 장치가 아무 응답 없이 20초를 기다리다 세션을 닫았다(실측 2026-11-30 14:16:
     * early session open -> session idle timeout, 그 사이 PC 수신 0건). */
    if (strncmp(s_line, "WLWT", 4u) == 0)
    {
        McliWrite("WLWT-READY\r\n");
        return;
    }

    char *p_key;
    char *p_val;
    char *p_sp;

    s_line[s_lineLen] = '\0';
    if (s_lineLen == 0u) { return; }

    /* [MCLI-JUNK-LINE 2026-11-30] 매직 프레임의 잔여 바이트(0x01 0x00 CR LF)나 회선
     * 잡음이 세션 첫 줄로 들어오면 "ERR 1 unknown_cmd" 를 내보내고, PC 는 그것을
     * 방금 보낸 명령(CFG)의 응답으로 오해한다(실측 16:53:21: WLWT-READY 직후
     * ERR 1 unknown_cmd -> 설정 조회 실패). 출력 가능한 ASCII 가 아닌 문자가
     * 하나라도 있으면 응답 없이 조용히 버린다. */
    {
        uint16_t i;
        for (i = 0u; i < s_lineLen; i++)
        {
            uint8_t c = (uint8_t)s_line[i];
            if ((c < 0x20u) || (c > 0x7Eu))
            {
                return;
            }
        }
    }

    /* 매직 프레임: "WLWT" + 임의 바이트 */
    if ((s_lineLen >= 4u) &&
        (s_line[0] == 'W') && (s_line[1] == 'L') &&
        (s_line[2] == 'W') && (s_line[3] == 'T'))
    {
        s_session = 1u;
        McliWrite("WLWT-READY\r\n");
        APP_LOGN(MCLI_TAG, "] magic accepted -> session");
        return;
    }

    if (strcmp(s_line, "CFG") == 0)      { McliEmitConfig(MCLI_CAT_ALL); return; }
    if (strncmp(s_line, "CFG ", 4) == 0)
    {
        const char *p_cat = &s_line[4];

        if (strcmp(p_cat, "OP") == 0)      { McliEmitConfig(MCLI_CAT_OP);   return; }
        if (strcmp(p_cat, "DEV") == 0)     { McliEmitConfig(MCLI_CAT_DEV);  return; }
        if (strcmp(p_cat, "INFO") == 0)    { McliEmitConfig(MCLI_CAT_INFO); return; }
        if (strcmp(p_cat, "ALL") == 0)     { McliEmitConfig(MCLI_CAT_ALL);  return; }
        McliWrite("ERR 7 bad_arg\r\n");
        return;
    }

    if (strcmp(s_line, "EXIT") == 0)
    {
        McliWrite("BYE\r\n");
        HAL_Delay(50u);
        NVIC_SystemReset();
        while (1) { }
    }
    if (strcmp(s_line, "FW") == 0)       { McliEnterBootloader(); return; }

    if (strncmp(s_line, "ERASE ", 6) == 0)
    {
        McliHandleErase(&s_line[6]);
        return;
    }
    if (strncmp(s_line, "CONFIRM ", 8) == 0)
    {
        McliHandleConfirm(&s_line[8]);
        return;
    }
    if (strncmp(s_line, "GET ", 4) == 0)
    {
        p_key = &s_line[4];
        if (McliEmitOneValue(McliLookupKey(p_key)) == 0u)
        {
            McliWrite("ERR 1 unknown_key\r\n");
        }
        return;
    }
    if (strncmp(s_line, "SET ", 4) == 0)
    {
        p_key = &s_line[4];
        p_sp = strchr(p_key, ' ');
        if (p_sp == NULL) { McliWrite("ERR 3 bad_value\r\n"); return; }
        *p_sp = '\0';
        p_val = p_sp + 1;
        McliHandleSet(p_key, p_val);
        return;
    }

    McliWrite("ERR 1 unknown_cmd\r\n");
}

/* 창 동안 매직을 기다린다. 발견 시 1 반환. */
static void McliRxTraceReset(void)
{
    s_magicMaxMatched = 0u;
    s_rxHeadLen = 0u;
    s_rxErrorCount = 0u;
    s_txOkCount = 0u;
    s_txFailCount = 0u;
    (void)memset(s_rxHead, 0xFF, sizeof(s_rxHead));
}

static void McliLogRxTrace(const char *p_where, uint8_t found)
{
    const char *p_state;

    if (found != 0u)
    {
        p_state = "RECEIVED";
    }
    else if (s_windowRxBytes == 0u)
    {
        p_state = "NO_DATA(check wiring)";
    }
    else if (s_magicMaxMatched == 0u)
    {
        p_state = "NOT_RECEIVED(rx ok, magic absent)";
    }
    else
    {
        p_state = "PARTIAL(magic cut)";
    }

    APP_LOGN(MCLI_TAG,
             "[MCLI] %s rx=%lu bytes magic=%s max=%u/4 err=%lu head=%02X %02X %02X %02X %02X %02X %02X %02X",
             p_where, (unsigned long)s_windowRxBytes, p_state,
             (unsigned)s_magicMaxMatched, (unsigned long)s_rxErrorCount,
             (unsigned)s_rxHead[0], (unsigned)s_rxHead[1],
             (unsigned)s_rxHead[2], (unsigned)s_rxHead[3],
             (unsigned)s_rxHead[4], (unsigned)s_rxHead[5],
             (unsigned)s_rxHead[6], (unsigned)s_rxHead[7]);
}

/* [MCLI-FAST-RX 2026-11-30] RXNE 를 직접 폴링해 1바이트를 꺼낸다.
 * 종전 HAL_UART_Receive(...,1,20ms) 는 호출당 오버헤드가 커서, 115200(87us/바이트)
 * 연속 수신에서 데이터 레지스터가 덮여 쓰였다(오버런). 실측 2026-11-30 14:50:
 * PC 가 800ms 동안 3프레임(24바이트)을 보냈는데 장치 로그에는 rx=4 bytes,
 * head=57 4C 57 4C (4번째가 'T'(0x54) 가 아닌 'L'(0x4C)) 로 찍혔다.
 * RDR 직접 읽기는 수 us 라 오버런이 발생하지 않는다.
 * 반환: 1=바이트 있음, 0=없음. 오류 플래그는 개수만 세고 지운다. */
static uint8_t McliPollByte(uint8_t *p_ch)
{
    UART_HandleTypeDef *h = APP_UART_METER_HANDLE;

    if (__HAL_UART_GET_FLAG(h, UART_FLAG_ORE) != 0u)
    {
        s_rxErrorCount++;
        __HAL_UART_CLEAR_FLAG(h,
            UART_CLEAR_OREF | UART_CLEAR_FEF | UART_CLEAR_NEF | UART_CLEAR_PEF);
        return 0u;
    }
    if (__HAL_UART_GET_FLAG(h, UART_FLAG_RXNE) == 0u)
    {
        return 0u;
    }
    *p_ch = (uint8_t)(h->Instance->RDR & 0xFFu);
    return 1u;
}

static uint8_t McliWaitMagic(uint32_t budgetMs)
{
    uint8_t ch;
    uint8_t matched = 0u;
    uint32_t start = HAL_GetTick();

    while ((HAL_GetTick() - start) < budgetMs)
    {
        if (McliPollByte(&ch) == 0u)
        {
            continue;
        }
        s_windowRxBytes++;

        /* 첫 바이트들을 보관한다(수신 내용 파악용). */
        if (s_rxHeadLen < (uint8_t)sizeof(s_rxHead))
        {
            s_rxHead[s_rxHeadLen] = ch;
            s_rxHeadLen++;
        }

        /* "WLWT" 진행 매칭. 루프 안에서는 로그를 남기지 않는다 - 로그 1줄 출력이
         * 수 ms 를 잡아먹어 그 사이 들어온 바이트를 놓친다(자기 유발 오버런).
         * 진행도는 s_magicMaxMatched 에만 기록하고 창 종료 후 1회 출력한다. */
        if (ch == (uint8_t)"WLWT"[matched])
        {
            matched++;

            if (matched > s_magicMaxMatched)
            {
                s_magicMaxMatched = matched;
            }
            if (matched >= 4u)
            {
                /* [MCLI-FRAME-TAIL 2026-11-30] 매직 4바이트를 인식한 즉시 프레임
                 * 꼬리(0x01 0x00 CR LF)를 비운다. 남겨두면 세션 첫 줄이 잡음이 되어
                 * 불필요한 ERR 응답이 나간다. 수 us 뒤 도착분은 위 잡음 필터가 거른다. */
                __HAL_UART_CLEAR_FLAG(APP_UART_METER_HANDLE,
                    UART_CLEAR_OREF | UART_CLEAR_FEF | UART_CLEAR_NEF | UART_CLEAR_PEF);
                __HAL_UART_SEND_REQ(APP_UART_METER_HANDLE, UART_RXDATA_FLUSH_REQUEST);
                return 1u;
            }
        }
        else
        {
            matched = (ch == (uint8_t)'W') ? 1u : 0u;
        }
    }
    return 0u;
}

static void McliRunSession(uint32_t idleTimeoutMs)
{
    uint8_t ch;
    uint8_t echoCount = 0u;
    uint8_t gotFirstLine = 0u;
    uint32_t lastEchoMs = HAL_GetTick();

    s_lineLen = 0u;
    s_lastRxMs = HAL_GetTick();

    while ((HAL_GetTick() - s_lastRxMs) < idleTimeoutMs)
    {
        if (McliPollByte(&ch) == 0u)
        {
            /* [MCLI-READY-ECHO] PC 가 첫 명령을 보내기 전까지만 ACK 를 반복한다. */
            if ((gotFirstLine == 0u) && (echoCount < APP_MAINT_CLI_READY_ECHO_MAX) &&
                ((HAL_GetTick() - lastEchoMs) >= APP_MAINT_CLI_READY_ECHO_MS))
            {
                McliWrite("WLWT-READY\r\n");
                lastEchoMs = HAL_GetTick();
                echoCount++;
            }
            continue;
        }

        s_lastRxMs = HAL_GetTick();

        if ((ch == '\r') || (ch == '\n'))
        {
            gotFirstLine = 1u;
            McliProcessLine();
            s_lineLen = 0u;
            continue;
        }
        if (s_lineLen < (APP_MAINT_CLI_MAX_LINE - 1u))
        {
            s_line[s_lineLen++] = (char)ch;
        }
        else
        {
            s_lineLen = 0u;   /* 오버런: 라인 폐기 */
        }
    }
    APP_LOGN(MCLI_TAG, "[MCLI] session idle timeout");
    APP_LOGN(MCLI_TAG, "[MCLI] session idle timeout (idle=%lu ms, ready_echo=%u)",
             (unsigned long)idleTimeoutMs, (unsigned)echoCount);
}

/* ============================================================
 *  공개 API
 * ============================================================ */
void App_MaintCliInit(void)
{
    s_lineLen = 0u;
    s_windowOpen = 0u;
    s_session = 0u;
    s_confirmToken = 0u;
    s_pendingSession = 0u;
    s_windowRxBytes = 0u;
    s_lastRxMs = 0u;
}

uint8_t App_MaintCliIsWindowOpen(void)
{
    return s_windowOpen;
}

void App_MaintCliServiceWindow(void)
{
    uint8_t found = 0u;

    s_windowOpen = 1u;
    s_windowRxBytes = 0u;
    McliRxTraceReset();
    APP_LOGN(MCLI_TAG, "[MCLI] service window pending=%u", (unsigned)s_pendingSession);
    McliUartOpen();

    if (s_pendingSession != 0u)
    {
        /* [MCLI-EARLY-LATCH] 부팅 초반에 이미 매직을 받았다. 여기서는 기다리지 않고
         * 바로 세션을 연다. 이 시점은 identity/ADC 가 모두 유효하다. */
        s_pendingSession = 0u;
        found = 1u;
        APP_LOGN(MCLI_TAG, "[MCLI] magic latched at boot -> session now (no wait)");
    }
    else
    {
        APP_LOGN(MCLI_TAG, "[MCLI] entry window %u ms", (unsigned)APP_MAINT_CLI_WINDOW_MS);
        found = McliWaitMagic(APP_MAINT_CLI_WINDOW_MS);
    }

    if (found != 0u)
    {
        s_session = 1u;
        McliWarnIfUnprovisioned();
        McliWrite("WLWT-READY\r\n");
        APP_LOGN(MCLI_TAG, "[MCLI] magic accepted -> session (rx=%lu bytes)",
                 (unsigned long)s_windowRxBytes);
        McliRunSession(APP_MAINT_CLI_IDLE_TIMEOUT_MS);
        s_session = 0u;
        (void)App_Bc95AtDiscardStaleRx();
    }
    else
    {
        /* rx=0 이면 배선/포트 문제, rx>0 이면 수신은 되나 매직 불일치/타이밍 문제다. */
        APP_LOGN(MCLI_TAG, "[MCLI] no magic in window -> normal boot (rx=%lu bytes)",
                 (unsigned long)s_windowRxBytes);
    }

    McliLogRxTrace("service window", found);
    McliUartClose();
    s_windowOpen = 0u;
}

uint8_t App_MaintCliEarlyListen(uint32_t listenMs)
{
    uint8_t found;

    if (listenMs == 0u) { return 0u; }

    s_windowRxBytes = 0u;
    McliRxTraceReset();
    s_windowOpen = 1u;
    McliUartOpen();
    found = McliWaitMagic(listenMs);

#if (APP_MAINT_CLI_EARLY_SESSION_NOW == APP_TRUE)
    if (found != 0u)
    {
        /* [MCLI-EARLY-SESSION] 래치 즉시 세션을 연다. 이 시점에 EEPROM/ADC 는 준비됨.
         * 계량기 UART 는 아직 아무도 쓰지 않고 WWDG 도 미가동이라 블로킹이 안전하다.
         * idle 은 화면 조작 시간을 담도록 길게 잡는다. */
        s_session = 1u;
        McliWarnIfUnprovisioned();
        McliWrite("WLWT-READY\r\n");
        APP_LOGN(MCLI_TAG, "[MCLI] early session open (latch -> session now, no defer)");
        McliRunSession(APP_MAINT_CLI_EARLY_SESSION_IDLE_MS);
        s_session = 0u;
        (void)App_Bc95AtDiscardStaleRx();
    }
#endif

    McliUartClose();
    s_windowOpen = 0u;

#if (APP_MAINT_CLI_EARLY_SESSION_NOW == APP_TRUE)
    /* 세션은 위에서 이미 소진했다. pending 을 세우지 않으므로 뒤쪽 창은 정상 대기한다. */
    (void)found;
#else
    if (found != 0u)
    {
        s_pendingSession = 1u;
    }
#endif
    APP_LOGN(MCLI_TAG, "[MCLI] early listen %u ms -> %s (rx=%lu bytes)",
             (unsigned)listenMs,
             (found != 0u) ? "latched" : "none",
             (unsigned long)s_windowRxBytes);
    McliLogRxTrace("early listen", found);
    return found;
}

void App_MaintCliPoll(void)
{
    /* 창/세션은 부팅 구간에서 동기 처리하므로 메인 루프에서는 할 일이 없다. */
    if (s_windowOpen != 0u) { return; }
}

#else  /* APP_SUPPORT_MAINT_CLI == 0 */
typedef int app_maint_cli_translation_unit_not_empty;
#endif
