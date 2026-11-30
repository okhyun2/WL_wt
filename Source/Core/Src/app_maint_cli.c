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
#include "app_meter_server_format.h"
#include "app_meter.h"
#include "app_nbiot.h"

/* NFC device config 의 resetEnable 과 같은 reserved 인덱스.
 * 원본 정의: nfc_app_control_command.c 의 NFC_APP_CTRL_DEVICE_RESERVED_RESET_ENABLE_IDX (1U).
 * 해당 매크로가 헤더에 노출되어 있지 않아 같은 값을 로컬 상수로 둔다.
 * 원본 인덱스가 바뀌면 이 값도 반드시 함께 바꿔야 한다. */
#define MCLI_DEVCFG_RESERVED_RESET_ENABLE_IDX   (1U)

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
    MCLI_F_ACK_WAIT,
    MCLI_F_ACK_TIMEOUT_S,
    MCLI_F_ACK_POLL,
    MCLI_F_DELETE_AFTER_SEND,
    MCLI_F_NIGHT_ONLY,
    MCLI_F_NIGHT_START,
    MCLI_F_NIGHT_END,
    MCLI_F_LOG_LEVEL,
    MCLI_F_SVC_ACK_WAIT,        /* [MCLI-SEMANTIC 2026-11-27] service 전용 ACK 3종 */
    MCLI_F_SVC_ACK_TIMEOUT_S,
    MCLI_F_SVC_ACK_POLL,
    MCLI_F_LINK_TYPE,           /* device config: 0=LoRa, 1=NB-IoT */
    MCLI_F_BOOT_COUNT,          /* device config: 읽기 전용 */
    MCLI_F_DEV_SERIAL20,        /* [DEVCFG-DEVSERIAL20] EEPROM 캐시, 읽기 전용 */
    MCLI_F_RSRP_CACHED,         /* [DEVCFG-RSRP] QREP 전송 시점 캐시, 읽기 전용 */
    MCLI_F_BATT_MV,
    MCLI_F_REC_COUNT,
    MCLI_F_RESET_ENABLE
} McliField_t;

typedef struct
{
    const char *p_key;
    uint8_t     writable;
    McliField_t field;
} McliKeyInfo_t;

static const McliKeyInfo_t kMcliKeys[] =
{
    { "fw_ver",           0u, MCLI_F_FW_VER           },
    { "imei",             0u, MCLI_F_IMEI             },
    { "imsi",             0u, MCLI_F_IMSI             },
    { "dev_serial",       0u, MCLI_F_DEV_SERIAL       },
    { "metering_h",       1u, MCLI_F_METERING_H       },
    { "reporting_h",      1u, MCLI_F_REPORTING_H      },
    { "spread_h",         1u, MCLI_F_SPREAD_H         },
    { "ack_wait",         1u, MCLI_F_ACK_WAIT         },
    { "ack_timeout_s",    1u, MCLI_F_ACK_TIMEOUT_S    },
    { "ack_poll_100ms",   1u, MCLI_F_ACK_POLL         },
    { "svc_ack_wait",     1u, MCLI_F_SVC_ACK_WAIT     },
    { "svc_ack_timeout_s",1u, MCLI_F_SVC_ACK_TIMEOUT_S},
    { "svc_ack_poll_100ms",1u,MCLI_F_SVC_ACK_POLL     },
    { "link_type",        1u, MCLI_F_LINK_TYPE        },
    { "boot_count",       0u, MCLI_F_BOOT_COUNT       },
    { "dev_serial20",     0u, MCLI_F_DEV_SERIAL20     },
    { "rsrp_cached",      0u, MCLI_F_RSRP_CACHED      },
    { "delete_after_send",1u, MCLI_F_DELETE_AFTER_SEND},
    { "night_only",       1u, MCLI_F_NIGHT_ONLY       },
    { "night_start",      1u, MCLI_F_NIGHT_START      },
    { "night_end",        1u, MCLI_F_NIGHT_END        },
    { "log_level",        1u, MCLI_F_LOG_LEVEL        },
    { "batt_mv",          0u, MCLI_F_BATT_MV          },
    { "rec_count",        0u, MCLI_F_REC_COUNT        },
    { "iccid",            0u, MCLI_F_ICCID            },
    { "rsrp",             0u, MCLI_F_RSRP             },
    { "reset_enable",     1u, MCLI_F_RESET_ENABLE     }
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

    APP_UART_METER_HANDLE->Init.BaudRate     = APP_METER_BAUDRATE;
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
            (void)McliBcdToStr(opt.deviceSerialBcd, (uint16_t)sizeof(opt.deviceSerialBcd),
                               num, sizeof(num));
            (void)snprintf(buf, sizeof(buf), "OK %s\r\n", num);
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
        case MCLI_F_ACK_WAIT:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n", (unsigned)opt.ackWaitEnabled);
            break;
        case MCLI_F_ACK_TIMEOUT_S:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n", (unsigned)opt.ackTimeoutSec);
            break;
        case MCLI_F_ACK_POLL:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n", (unsigned)opt.ackPoll100Ms);
            break;
        case MCLI_F_SVC_ACK_WAIT:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n", (unsigned)opt.svcAckWaitEnabled);
            break;
        case MCLI_F_SVC_ACK_TIMEOUT_S:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n", (unsigned)opt.svcAckTimeoutSec);
            break;
        case MCLI_F_SVC_ACK_POLL:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n", (unsigned)opt.svcAckPoll100Ms);
            break;
        case MCLI_F_LINK_TYPE:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n", (unsigned)dev.linkType);
            break;
        case MCLI_F_BOOT_COUNT:
            (void)snprintf(buf, sizeof(buf), "OK %lu\r\n", (unsigned long)dev.bootCount);
            break;
        case MCLI_F_DEV_SERIAL20:
            if (App_DeviceConfigGetDevSerial20Ascii(num, sizeof(num)) == APP_STATUS_OK)
            {
                (void)snprintf(buf, sizeof(buf), "OK %s\r\n", num);
            }
            else
            {
                (void)snprintf(buf, sizeof(buf), "OK n/a\r\n");
            }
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
        case MCLI_F_DELETE_AFTER_SEND:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n", (unsigned)opt.deleteAfterSend);
            break;
        case MCLI_F_NIGHT_ONLY:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n", (unsigned)opt.nightOnly);
            break;
        case MCLI_F_NIGHT_START:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n", (unsigned)opt.nightStartHour);
            break;
        case MCLI_F_NIGHT_END:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n", (unsigned)opt.nightEndHour);
            break;

        case MCLI_F_LOG_LEVEL:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n", (unsigned)dev.logLevel);
            break;

        case MCLI_F_RESET_ENABLE:
            (void)snprintf(buf, sizeof(buf), "OK %u\r\n",
                           (unsigned)((dev.reserved[MCLI_DEVCFG_RESERVED_RESET_ENABLE_IDX] != 0u) ? 1u : 0u));
            break;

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

static void McliEmitConfig(void)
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

    McliWrite("fw_ver=" APP_FW_VERSION_STRING "\r\n");

    (void)McliBcdToStr(&opt.mobileIdBcd[0], APP_BC95_IMEI_BCD_BYTES, num, sizeof(num));
    (void)snprintf(buf, sizeof(buf), "imei=%s\r\n", num);
    McliWrite(buf);

    (void)McliBcdToStr(&opt.mobileIdBcd[APP_BC95_IMEI_BCD_BYTES],
                       APP_BC95_IMSI_BCD_BYTES, num, sizeof(num));
    (void)snprintf(buf, sizeof(buf), "imsi=%s\r\n", num);
    McliWrite(buf);

    (void)McliBcdToStr(opt.deviceSerialBcd, (uint16_t)sizeof(opt.deviceSerialBcd),
                       num, sizeof(num));
    (void)snprintf(buf, sizeof(buf), "dev_serial=%s\r\n", num);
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

    McliWriteU32("metering_h",        opt.meteringPeriodHours);
    McliWriteU32("reporting_h",       opt.reportingPeriodHours);
    McliWriteU32("spread_h",          opt.reportingSpreadHours);
    McliWriteU32("ack_wait",          opt.ackWaitEnabled);
    McliWriteU32("ack_timeout_s",     opt.ackTimeoutSec);
    McliWriteU32("ack_poll_100ms",    opt.ackPoll100Ms);
    McliWriteU32("svc_ack_wait",      opt.svcAckWaitEnabled);
    McliWriteU32("svc_ack_timeout_s", opt.svcAckTimeoutSec);
    McliWriteU32("svc_ack_poll_100ms",opt.svcAckPoll100Ms);
    McliWriteU32("delete_after_send", opt.deleteAfterSend);
    McliWriteU32("night_only",        opt.nightOnly);
    McliWriteU32("night_start",       opt.nightStartHour);
    McliWriteU32("night_end",         opt.nightEndHour);
    McliWriteU32("log_level",         dev.logLevel);
    McliWriteU32("link_type",         dev.linkType);
    McliWriteU32("boot_count",        dev.bootCount);

    /* [DEVCFG-DEVSERIAL20 / DEVCFG-RSRP] EEPROM 캐시 - 모뎀 없이 조회 가능 */
    {
        char s20[32];

        if (App_DeviceConfigGetDevSerial20Ascii(s20, sizeof(s20)) == APP_STATUS_OK)
        {
            (void)snprintf(buf, sizeof(buf), "dev_serial20=%s\r\n", s20);
        }
        else
        {
            (void)snprintf(buf, sizeof(buf), "dev_serial20=n/a\r\n");
        }
        McliWrite(buf);
    }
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
    }

    McliWriteU32("reset_enable",
                 (uint32_t)((dev.reserved[MCLI_DEVCFG_RESERVED_RESET_ENABLE_IDX] != 0u) ? 1u : 0u));

    if (Battery_ReadVoltage_mV(&mv, &vdda) == HAL_OK)
    {
        McliWriteU32("batt_mv", mv);
    }
    else
    {
        McliWrite("batt_mv=0\r\n");
    }

    McliWriteU32("rec_count", (uint32_t)App_MeterStorageCount());
    McliWrite(".\r\n");
}

/* ============================================================
 *  SET 처리
 * ============================================================ */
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
        case MCLI_F_ACK_WAIT:          p_opt->ackWaitEnabled       = (uint8_t)v; break;
        case MCLI_F_ACK_TIMEOUT_S:     p_opt->ackTimeoutSec        = (uint8_t)v; break;
        case MCLI_F_ACK_POLL:          p_opt->ackPoll100Ms         = (uint8_t)v; break;
        case MCLI_F_SVC_ACK_WAIT:      p_opt->svcAckWaitEnabled    = (uint8_t)v; break;
        case MCLI_F_SVC_ACK_TIMEOUT_S: p_opt->svcAckTimeoutSec     = (uint8_t)v; break;
        case MCLI_F_SVC_ACK_POLL:      p_opt->svcAckPoll100Ms      = (uint8_t)v; break;
        case MCLI_F_DELETE_AFTER_SEND: p_opt->deleteAfterSend      = (uint8_t)v; break;
        case MCLI_F_NIGHT_ONLY:        p_opt->nightOnly            = (uint8_t)v; break;
        case MCLI_F_NIGHT_START:       p_opt->nightStartHour       = (uint8_t)v; break;
        case MCLI_F_NIGHT_END:         p_opt->nightEndHour         = (uint8_t)v; break;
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
    if (McliParseU32(p_val, &v) == 0u) { McliWrite("ERR 3 bad_value\r\n"); return; }

    field = kMcliKeys[(uint8_t)keyIdx].field;

    /* log_level / reset_enable / link_type 은 device config 쪽 */
    if ((field == MCLI_F_LOG_LEVEL) || (field == MCLI_F_RESET_ENABLE) ||
        (field == MCLI_F_LINK_TYPE))
    {
        if (((field == MCLI_F_RESET_ENABLE) || (field == MCLI_F_LINK_TYPE)) && (v > 1u))
        {
            McliWrite("ERR 3 bad_value\r\n"); return;
        }
        (void)memset(&dev, 0, sizeof(dev));
        if (App_DeviceConfigLoad(&dev) != APP_STATUS_OK)
        {
            McliWrite("ERR 5 load\r\n"); return;
        }
        if (field == MCLI_F_LOG_LEVEL)
        {
            dev.logLevel = (uint8_t)v;
        }
        else if (field == MCLI_F_LINK_TYPE)
        {
            dev.linkType = (uint8_t)v;
        }
        else
        {
            dev.reserved[MCLI_DEVCFG_RESERVED_RESET_ENABLE_IDX] = (uint8_t)(v != 0u ? 1u : 0u);
        }
        if (App_DeviceConfigSave(&dev) != APP_STATUS_OK)
        {
            McliWrite("ERR 6 save\r\n"); return;
        }
        McliWrite("OK\r\n");
        return;
    }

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
        APP_LOGN(MCLI_TAG, "[MCLI] magic accepted -> session");
        return;
    }

    if (strcmp(s_line, "CFG") == 0)      { McliEmitConfig(); return; }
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
