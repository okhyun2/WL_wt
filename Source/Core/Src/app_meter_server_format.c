#include "app_nbiot.h"   /* [[DEV-SERIAL]] App_NBIoTGetSimSerial */
#include "app_meter_server_format.h"

#include <string.h>
#include <stdio.h>

#include "app_build_config.h"
#include "app_meter_storage.h"
#include "app_log.h"
#include "app_aux.h"    /* [[BATT-MEAS]] Battery_ReadVoltage_Averaged_mV */

#define APP_METER_SERVER_FORMAT_FIXED_LORA_QUALITY_BYTES   (2u)
#define APP_METER_SERVER_FORMAT_FIXED_NBIOT_QUALITY_BYTES  (10u)
#define APP_METER_SERVER_FORMAT_FIXED_NBIOT_MOBILE_ID_BYTES (16u)

uint8_t App_MeterServerOptionsIsPeriodSupported(uint8_t hours)
{
    switch (hours)
    {
        case 1u:
        case 2u:
        case 3u:
        case 4u:
        case 6u:
        case 8u:
        case 12u:
        case 24u:
        case 72u:
            return APP_TRUE;
        default:
            return APP_FALSE;
    }
}

uint8_t App_MeterServerOptionsNormalizePeriod(uint8_t hours)
{
    return (App_MeterServerOptionsIsPeriodSupported(hours) == APP_TRUE)
           ? hours
           : (uint8_t)APP_POLICY_DEFAULT_METERING_PERIOD_HOURS;
}

static uint8_t App_MeterServerOptionsIsBinaryFlag(uint8_t value)
{
    return (uint8_t)((value == 0u) || (value == 1u));
}

static uint8_t App_MeterServerOptionsNormalizeBinaryFlag(uint8_t value, uint8_t defaultValue)
{
    return (App_MeterServerOptionsIsBinaryFlag(value) == APP_TRUE) ? value : defaultValue;
}

AppStatus_t App_MeterServerOptionsValidate(AppMeterServerFormatOptions_t *p_options)
{
    uint8_t originalMetering;
    uint8_t originalReporting;
    uint8_t originalSpread;
    uint8_t originalAckWait;
    uint8_t originalAckTimeoutSec;
    uint8_t originalAckPoll100Ms;
    uint8_t originalDeleteAfterSend;

    APP_RETURN_IF_FALSE(p_options != NULL, APP_STATUS_INVALID_PARAM);

    originalMetering = p_options->meteringPeriodHours;
    originalReporting = p_options->reportingPeriodHours;
    originalSpread = p_options->reportingSpreadHours;
    originalAckWait = p_options->ackWaitEnabled;
    originalAckTimeoutSec = p_options->ackTimeoutSec;
    originalAckPoll100Ms = p_options->ackPoll100Ms;
    originalDeleteAfterSend = p_options->deleteAfterSend;

    p_options->meteringPeriodHours =
        (App_MeterServerOptionsIsPeriodSupported(originalMetering) == APP_TRUE)
        ? originalMetering
        : (uint8_t)APP_POLICY_DEFAULT_METERING_PERIOD_HOURS;

    p_options->reportingPeriodHours =
        (App_MeterServerOptionsIsPeriodSupported(originalReporting) == APP_TRUE)
        ? originalReporting
        : (uint8_t)APP_POLICY_DEFAULT_REPORTING_PERIOD_HOURS;

    if ((originalSpread == 0u) ||
        ((App_MeterServerOptionsIsPeriodSupported(originalSpread) == APP_TRUE) &&
         (originalSpread <= p_options->reportingPeriodHours)))
    {
        p_options->reportingSpreadHours = originalSpread;
    }
    else
    {
        p_options->reportingSpreadHours = (uint8_t)APP_POLICY_DEFAULT_REPORT_SPREAD_HOURS;
        if ((p_options->reportingSpreadHours != 0u) &&
            (p_options->reportingSpreadHours > p_options->reportingPeriodHours))
        {
            p_options->reportingSpreadHours = p_options->reportingPeriodHours;
        }
    }

    p_options->ackWaitEnabled = App_MeterServerOptionsNormalizeBinaryFlag(originalAckWait,
                                                                          (uint8_t)APP_POLICY_WAIT_MGMT_ACK_ENABLE);
    p_options->ackTimeoutSec = (originalAckTimeoutSec != 0u)
                               ? originalAckTimeoutSec
                               : (uint8_t)(APP_POLICY_MGMT_ACK_TIMEOUT_MS / 1000u);
    p_options->ackPoll100Ms = (originalAckPoll100Ms != 0u)
                              ? originalAckPoll100Ms
                              : (uint8_t)(APP_POLICY_MGMT_ACK_POLL_MS / 100u);
    /* service 쌍 정규화: mgmt와 동일 규칙 (service 값이 0이면 기본값 폴백) */
    if (p_options->svcAckTimeoutSec == 0u)
    {
        p_options->svcAckTimeoutSec = (uint8_t)(APP_POLICY_SERVICE_ACK_TIMEOUT_MS / 1000u);
    }
    if (p_options->svcAckPoll100Ms == 0u)
    {
        p_options->svcAckPoll100Ms = (uint8_t)(APP_POLICY_MGMT_ACK_POLL_MS / 100u);
    }
    if (((uint32_t)p_options->svcAckPoll100Ms * 100u) > ((uint32_t)p_options->svcAckTimeoutSec * 1000u))
    {
        p_options->svcAckPoll100Ms = (uint8_t)(p_options->svcAckTimeoutSec * 10u);
        if (p_options->svcAckPoll100Ms == 0u) { p_options->svcAckPoll100Ms = 1u; }
    }
    if (((uint32_t)p_options->ackPoll100Ms * 100u) > ((uint32_t)p_options->ackTimeoutSec * 1000u))
    {
        p_options->ackPoll100Ms = (uint8_t)(p_options->ackTimeoutSec * 10u);
        if (p_options->ackPoll100Ms == 0u)
        {
            p_options->ackPoll100Ms = 1u;
        }
    }
    p_options->deleteAfterSend = App_MeterServerOptionsNormalizeBinaryFlag(originalDeleteAfterSend,
                                                                            (uint8_t)APP_POLICY_DELETE_AFTER_UDP_SEND_SUCCESS);

    if ((originalMetering != p_options->meteringPeriodHours) ||
        (originalReporting != p_options->reportingPeriodHours) ||
        (originalSpread != p_options->reportingSpreadHours) ||
        (originalAckWait != p_options->ackWaitEnabled) ||
        (originalAckTimeoutSec != p_options->ackTimeoutSec) ||
        (originalAckPoll100Ms != p_options->ackPoll100Ms) ||
        (originalDeleteAfterSend != p_options->deleteAfterSend))
    {
        APP_LOGD("OPT", "opt fix m=%u>%u r=%u>%u s=%u>%u aw=%u>%u at=%u>%u ap=%u>%u d=%u>%u",
                 (unsigned)originalMetering,
                 (unsigned)p_options->meteringPeriodHours,
                 (unsigned)originalReporting,
                 (unsigned)p_options->reportingPeriodHours,
                 (unsigned)originalSpread,
                 (unsigned)p_options->reportingSpreadHours,
                 (unsigned)originalAckWait,
                 (unsigned)p_options->ackWaitEnabled,
                 (unsigned)originalAckTimeoutSec,
                 (unsigned)p_options->ackTimeoutSec,
                 (unsigned)originalAckPoll100Ms,
                 (unsigned)p_options->ackPoll100Ms,
                 (unsigned)originalDeleteAfterSend,
                 (unsigned)p_options->deleteAfterSend);
    }

    return APP_STATUS_OK;
}

static void App_MeterServerFormatU32ToLe(uint32_t value, uint8_t *p_out)
{
    p_out[0] = (uint8_t)(value & 0xFFu);
    p_out[1] = (uint8_t)((value >> 8) & 0xFFu);
    p_out[2] = (uint8_t)((value >> 16) & 0xFFu);
    p_out[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static void App_MeterServerFormatU16ToLe(uint16_t value, uint8_t *p_out)
{
    p_out[0] = (uint8_t)(value & 0xFFu);
    p_out[1] = (uint8_t)((value >> 8) & 0xFFu);
}

static void App_MeterServerFormatEncodeBcdBe(uint32_t value, uint8_t *p_out, uint8_t digitBytes)
{
    uint8_t digits[10];
    int32_t index;
    uint8_t digitIndex;

    for (index = 0; index < 10; index++)
    {
        digits[index] = 0u;
    }

    for (index = 9; index >= 0; index--)
    {
        digits[index] = (uint8_t)(value % 10u);
        value /= 10u;
    }

    digitIndex = (uint8_t)(10u - (digitBytes * 2u));
    for (index = 0; index < digitBytes; index++)
    {
        p_out[index] = (uint8_t)((digits[digitIndex] << 4) | digits[digitIndex + 1u]);
        digitIndex = (uint8_t)(digitIndex + 2u);
    }
}

static uint8_t App_MeterServerFormatCalcChecksum(const uint8_t *p_packet, uint16_t startIndex, uint16_t endIndex)
{
    uint32_t sum;
    uint16_t index;

    sum = 0u;
    for (index = startIndex; index < endIndex; index++)
    {
        sum += p_packet[index];
    }

    return (uint8_t)(sum & 0xFFu);
}

static AppStatus_t App_MeterServerFormatAppendBytes(uint8_t *p_packet,
                                                    uint16_t packetCapacity,
                                                    uint16_t *p_cursor,
                                                    const uint8_t *p_data,
                                                    uint16_t dataLength)
{
    APP_RETURN_IF_FALSE((p_packet != NULL) && (p_cursor != NULL), APP_STATUS_INVALID_PARAM);
    APP_RETURN_IF_FALSE(((uint32_t)(*p_cursor) + dataLength) <= packetCapacity, APP_STATUS_BUFFER_OVERFLOW);

    if ((p_data != NULL) && (dataLength > 0u))
    {
        (void)memcpy(&p_packet[*p_cursor], p_data, dataLength);
        *p_cursor = (uint16_t)(*p_cursor + dataLength);
    }

    return APP_STATUS_OK;
}

/* [DEV-SERIAL-LOG-ONCE] 일련번호 NOTICE 로그를 "값이 바뀔 때 1회"로 제한한다.
 * BuildDeviceSerialBcd 는 SetDefaults()/OptionsLoad() 마다 호출되므로 매번 찍으면
 * 한 세션에 40줄 이상이 DevSerial 로 도배되어 다른 로그를 가린다
 * (실측 2026-11-24: code+usim 29회 + rebuild 4회 + keep 4회 + not-ready 반복).
 * 값이 같으면 침묵하므로 정상 부팅에서는 "USIM 확보 전(FF) 1회 + 확보 후(실값) 1회"만 남는다. */
static uint8_t s_appDevSerialLoggedValid = APP_FALSE;
static uint8_t s_appDevSerialLogged[5];
/* [DEV-SERIAL-ONCE] USIM 미확보 경고 전용 플래그.
 * LogDeviceSerialOnce() 는 USIM 확보 시에만 호출되므로 위 플래그는 not-ready 구간에서
 * 계속 FALSE 로 남는다 -> 0029 의 가드가 무력화되어 같은 경고가 부팅당 5회 반복됐다
 * (실측 2026-11-24 16:22 로그: code-only 3쌍 + 2쌍). 별도 플래그로 1회만 남긴다.
 * static 이므로 전원 사이클마다 자동 초기화된다(= 부팅당 1회). */
static uint8_t s_appDevSerialNotReadyLogged = APP_FALSE;
/* [DEV-SERIAL-REBUILD-ONCE] OptionsLoad() 는 부팅 1회에 2회 이상 호출되지만 EEPROM
 * 저장을 하지 않으므로 같은 (eeprom -> fresh) 조합이 매 호출 반복 출력된다(실측 2줄).
 * 값 보정(memcpy)은 그대로 수행하고 로그만 부팅당 1회로 제한한다. */
static uint8_t s_appDevSerialRebuildLogged = APP_FALSE;
 
static void App_MeterServerLogDeviceSerialOnce(const uint8_t serialBcd[5], const char *p_simSerial)
{
    if ((s_appDevSerialLoggedValid == APP_TRUE) &&
        (memcmp(s_appDevSerialLogged, serialBcd, 5u) == 0))
    {
        return;
    }

    (void)memcpy(s_appDevSerialLogged, serialBcd, 5u);
    s_appDevSerialLoggedValid = APP_TRUE;

    APP_LOGN("FMT", "[[DevSerial]] %02X %02X %02X %02X %02X (code+usim %s)",
             (unsigned)serialBcd[0], (unsigned)serialBcd[1], (unsigned)serialBcd[2],
             (unsigned)serialBcd[3], (unsigned)serialBcd[4],
             (p_simSerial != NULL) ? p_simSerial : "(not ready)");
}

/* [[DEV-SERIAL]] 단말기 일련번호(5B BCD) 생성.
 *   byte0   = 장치코드 (APP_POLICY_DEFAULT_DEVICE_CODE_BCD, BCD 2자리)
 *   byte1~4 = USIM serial 8자리 → BCD 4바이트 (예: "12345678" -> 0x12 0x34 0x56 0x78)
 * USIM serial 은 AT+NCCID? 로 읽은 ICCID 의 [10..17] 이며 app_nbiot 이 RAM 캐시한다.
 * 아직 확보 전(부팅 초기/모뎀 전원 전)이면 byte1~4 를 0xFF 로 채워 "미확보"를 표시한다
 * - 유효하지 않은 일련번호를 임의 값으로 채워 서버에 다른 단말로 보이는 것보다 안전하다.
 * 옵션은 패킷 빌드 시마다 SetDefaults 로 재구성되므로, ICCID 캐시가 채워진 뒤
 * 다음 빌드부터 자동으로 정상 값이 실린다. */
void App_MeterServerBuildDeviceSerialBcd(uint8_t serialBcd[5])
{
    static const uint8_t kDeviceCode[1] = APP_POLICY_DEFAULT_DEVICE_CODE_BCD;
    char simSerial[APP_NBIOT_SIM_SERIAL_BUF_SIZE];
    uint8_t i;
    uint8_t hi;
    uint8_t lo;

    if (serialBcd == NULL)
    {
        return;
    }

    serialBcd[0] = kDeviceCode[0];
    (void)memset(&serialBcd[1], 0xFF, 4u);

    if (App_NBIoTGetSimSerial(simSerial, sizeof(simSerial)) != APP_TRUE)
    {
        if (s_appDevSerialNotReadyLogged == APP_FALSE)
        {
            s_appDevSerialNotReadyLogged = APP_TRUE;
            APP_LOGW("FMT", "deviceSerial: USIM serial not ready -> code only (0x%02X FF FF FF FF)",
                     (unsigned)serialBcd[0]);
        }
        return;
    }

    for (i = 0u; i < 4u; i++)
    {
        hi = (uint8_t)simSerial[i * 2u];
        lo = (uint8_t)simSerial[(i * 2u) + 1u];

        if ((hi < (uint8_t)'0') || (hi > (uint8_t)'9') ||
            (lo < (uint8_t)'0') || (lo > (uint8_t)'9'))
        {
            APP_LOGW("FMT", "deviceSerial: USIM serial not numeric -> code only");
            (void)memset(&serialBcd[1], 0xFF, 4u);
            return;
        }

        serialBcd[1u + i] = (uint8_t)((((uint8_t)(hi - (uint8_t)'0')) << 4) |
                                       ((uint8_t)(lo - (uint8_t)'0')));
    }

    App_MeterServerLogDeviceSerialOnce(serialBcd, simSerial);
}

/* [BATT-MEAS] 단말 배터리 전압(0.1V 단위) 실측.
 * 종전에는 SetDefaults 가 volt=36(3.6V) 고정값을 넣어, 실제 측정값(예: vb=3606mV)과
 * 무관하게 서버에는 항상 3.6V/정상으로 보고됐다(실측 2026-11-24: 자가진단 3606mV,
 * 서버 화면 3.6V 고정). ADC 실패/미준비 구간에서만 종전 고정값으로 폴백한다.
 * SetDefaults 는 패킷 빌드마다 호출되므로 ADC 반복 측정(HAL_Delay 포함)을 피하려고
 * 측정값을 60초 캐시한다. */
#define APP_METER_SERVER_BATTERY_VOLT_FALLBACK_X10   (36u)
#define APP_METER_SERVER_BATTERY_VOLT_MAX_X10        (63u)      /* 6bit 필드 상한 */
#define APP_METER_SERVER_BATTERY_CACHE_MS            (60000u)

static uint8_t  s_meterServerBattVoltX10 = (uint8_t)APP_METER_SERVER_BATTERY_VOLT_FALLBACK_X10;
static uint32_t s_meterServerBattTickMs  = 0u;
static uint8_t  s_meterServerBattValid   = APP_FALSE;
static uint8_t  s_meterServerBattLogged  = APP_FALSE;

static uint8_t App_MeterServerReadBatteryVoltX10(void)
{
    uint32_t nowMs = HAL_GetTick();
    uint32_t vbatMv = 0u;
    uint32_t voltX10;

    if ((s_meterServerBattValid == APP_TRUE) &&
        ((uint32_t)(nowMs - s_meterServerBattTickMs) < (uint32_t)APP_METER_SERVER_BATTERY_CACHE_MS))
    {
        return s_meterServerBattVoltX10;
    }

    if (Battery_ReadVoltage_Averaged_mV(NULL, NULL, NULL, &vbatMv) != HAL_OK)
    {
        /* ADC 미준비/측정 실패 - 종전 고정값 유지(캐시 갱신 안 함 -> 다음 호출 재시도) */
        return (uint8_t)APP_METER_SERVER_BATTERY_VOLT_FALLBACK_X10;
    }

    voltX10 = (vbatMv + 50u) / 100u;
    if (voltX10 > (uint32_t)APP_METER_SERVER_BATTERY_VOLT_MAX_X10)
    {
        voltX10 = (uint32_t)APP_METER_SERVER_BATTERY_VOLT_MAX_X10;
    }

    s_meterServerBattTickMs  = nowMs;
    s_meterServerBattValid   = APP_TRUE;

    /* [BATT-LOAD] 첫 측정은 값이 종전 고정값과 같아도 1회 남긴다(실측 경로가 실제로 도는지
     * 로그로 확인할 수 있어야 한다 - 36->36 이면 침묵해서 패치 탑재 여부를 판별할 수 없었다).
     * 이후에는 값이 바뀔 때만 기록해 60초 캐시 만료마다 도배되는 것을 막는다. */
    if ((s_meterServerBattLogged == APP_FALSE) || ((uint8_t)voltX10 != s_meterServerBattVoltX10))
    {
        s_meterServerBattLogged = APP_TRUE;
        APP_LOGN("FMT", "[[BattMeas]] terminal battery=%u.%uV (prev %u.%uV, vbat=%lumV)",
                 (unsigned)(voltX10 / 10u), (unsigned)(voltX10 % 10u),
                 (unsigned)(s_meterServerBattVoltX10 / 10u), (unsigned)(s_meterServerBattVoltX10 % 10u),
                 (unsigned long)vbatMv);
    }
    s_meterServerBattVoltX10 = (uint8_t)voltX10;
    return s_meterServerBattVoltX10;
}

#if (APP_DEBUG_IMEI_TRACE == APP_TRUE)
/* [IMEI-DBG] DP4: 패킷에 실리는 mobileIdBcd 선두 8B(IMEI)가 전부 0 인지 검사. */
static uint8_t App_MeterServerFormatImeiAllZero(const uint8_t *p_mobileId)
{
    uint32_t i;
    for (i = 0u; i < 8u; i++)
    {
        if (p_mobileId[i] != 0u) { return 0u; }
    }
    return 1u;
}
#endif

void App_MeterServerOptionsSetDefaults(AppMeterServerFormatOptions_t *p_options)
{
    if (p_options == NULL)
    {
        return;
    }

    (void)memset(p_options, 0, sizeof(*p_options));
    p_options->linkHeader = APP_METER_SERVER_FORMAT_HEADER_NBIOT;
    p_options->command = APP_METER_SERVER_FORMAT_COMMAND_PERIOD_REPORT;

    p_options->wirelessQuality[0] = 0;
    p_options->mobileIdBcd[0] = 0;
    /* [[DEV-SERIAL]] 일련번호 = 장치코드 + USIM serial 로 런타임 생성.
     * 고정 매크로(APP_POLICY_DEFAULT_DEVICE_SERIAL_BCD)는 더 이상 쓰지 않는다. */
    App_MeterServerBuildDeviceSerialBcd(p_options->deviceSerialBcd);

    p_options->firmwareVersion[0] = (uint8_t)APP_FW_VERSION_MAJOR;
    p_options->firmwareVersion[1] = (uint8_t)APP_FW_VERSION_MINOR;

    p_options->terminalBattery.b.alarm = 0;
    /* [BATT-MEAS] 고정 36 대신 ADC 실측값(0.1V). 실패 시 36 폴백. */
    p_options->terminalBattery.b.volt = App_MeterServerReadBatteryVoltX10();

    p_options->meteringPeriodHours = (uint8_t)APP_POLICY_DEFAULT_METERING_PERIOD_HOURS;
    p_options->reportingPeriodHours = (uint8_t)APP_POLICY_DEFAULT_REPORTING_PERIOD_HOURS;
    p_options->reportingSpreadHours = (uint8_t)APP_POLICY_DEFAULT_REPORT_SPREAD_HOURS;
    p_options->ackWaitEnabled = (uint8_t)APP_POLICY_WAIT_MGMT_ACK_ENABLE;
    p_options->ackTimeoutSec = (uint8_t)(APP_POLICY_MGMT_ACK_TIMEOUT_MS / 1000u);
    p_options->ackPoll100Ms = (uint8_t)(APP_POLICY_MGMT_ACK_POLL_MS / 100u);
    p_options->svcAckWaitEnabled = (uint8_t)APP_POLICY_WAIT_SERVICE_ACK_ENABLE;
    p_options->svcAckTimeoutSec = (uint8_t)(APP_POLICY_SERVICE_ACK_TIMEOUT_MS / 1000u);
    p_options->svcAckPoll100Ms = (uint8_t)(APP_POLICY_MGMT_ACK_POLL_MS / 100u);
    p_options->deleteAfterSend = (uint8_t)APP_POLICY_DELETE_AFTER_UDP_SEND_SUCCESS;
    p_options->nightOnly      = APP_FALSE;
    p_options->nightStartHour = (uint8_t)APP_COMM_NIGHT_START_HOUR;
    p_options->nightEndHour   = (uint8_t)APP_COMM_NIGHT_END_HOUR;
    (void)App_MeterServerOptionsValidate(p_options);
}

static AppStatus_t App_MeterServerFormatBuildInternal(const AppMeterServerFormatOptions_t *p_options,
                                                      uint8_t *p_packet,
                                                      uint16_t packetCapacity,
                                                      AppMeterServerFormatResult_t *p_result,
                                                      uint8_t clearOnSuccess,
                                                      uint8_t unsentOnly)
{
    AppMeterStorageInfo_t info;
    AppMeterStorageRecord_t latestRecord;
    AppMeterStorageRecord_t record;
    AppMeterStorageRecord_t prevRecord;
    uint16_t cursor;
    uint16_t lengthIndex;
    uint8_t qualityLength;
    uint8_t mobileIdLength;
    uint8_t maxRecordCount;
    uint8_t usedRecordCount;
    uint8_t availableRecordCount;
    uint8_t startLogicalIndex;
    uint8_t logicalIndex;
    uint8_t basePos;
    uint8_t packetMeterIdBcd[4];
    uint8_t valueBytes[4];
    uint8_t deltaBytes[2];
    uint32_t baseValue;
    uint32_t prevValue;
    uint32_t curValue;
    uint32_t deltaValue;
    AppStatus_t status;

    APP_RETURN_IF_FALSE((p_options != NULL) && (p_packet != NULL) && (p_result != NULL), APP_STATUS_INVALID_PARAM);
    APP_RETURN_IF_FALSE((p_options->linkHeader == APP_METER_SERVER_FORMAT_HEADER_LORA) ||
                        (p_options->linkHeader == APP_METER_SERVER_FORMAT_HEADER_NBIOT),
                        APP_STATUS_INVALID_PARAM);

    status = App_MeterStorageGetInfo(&info);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
    APP_LOGN("MSTOR", "[[Stor]] saved cnt=%d(%s)", info.count, (info.count > 0)? "build":"skip");
    APP_RETURN_IF_FALSE(info.count > 0u, APP_STATUS_INVALID_PARAM);

    startLogicalIndex = 0u;
    availableRecordCount = info.count;
    if (unsentOnly == APP_TRUE)
    {
        uint8_t foundUnsent = APP_FALSE;
        for (logicalIndex = 0u; logicalIndex < info.count; logicalIndex++)
        {
            status = App_MeterStorageReadAt(logicalIndex, &record);
            APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
            if ((record.flags & APP_METER_STORAGE_FLAG_SENT) == 0u)
            {
                startLogicalIndex = logicalIndex;
                availableRecordCount = (uint8_t)(info.count - logicalIndex);
                foundUnsent = APP_TRUE;
                break;
            }
        }
        APP_LOGN("MSTOR", "[[Stor]] unsent cnt=%u(%s)",
                 (unsigned int)availableRecordCount,
                 (foundUnsent == APP_TRUE) ? "build" : "skip");
        APP_RETURN_IF_FALSE(foundUnsent == APP_TRUE, APP_STATUS_INVALID_PARAM);
    }

    qualityLength = (p_options->linkHeader == APP_METER_SERVER_FORMAT_HEADER_LORA)
                    ? APP_METER_SERVER_FORMAT_FIXED_LORA_QUALITY_BYTES
                    : APP_METER_SERVER_FORMAT_FIXED_NBIOT_QUALITY_BYTES;
    mobileIdLength = (p_options->linkHeader == APP_METER_SERVER_FORMAT_HEADER_NBIOT)
                     ? APP_METER_SERVER_FORMAT_FIXED_NBIOT_MOBILE_ID_BYTES
                     : 0u;
    maxRecordCount = (p_options->linkHeader == APP_METER_SERVER_FORMAT_HEADER_LORA)
                     ? APP_METER_SERVER_FORMAT_MAX_RECORDS_LORA
                     : APP_METER_SERVER_FORMAT_MAX_RECORDS_NBIOT;
    usedRecordCount = (availableRecordCount < maxRecordCount) ? availableRecordCount : maxRecordCount;

    /* ACK 성공 후 FIFO 정리를 위해 oldest pending batch부터 전송한다.
     * latestRecord 는 이번 배치 안에서 가장 최신(=batch tail) 레코드를 사용한다.
     */
    status = App_MeterStorageReadAt((uint8_t)(startLogicalIndex + usedRecordCount - 1u), &latestRecord);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    (void)memset(p_result, 0, sizeof(*p_result));
    (void)memset(p_packet, 0, packetCapacity);

    cursor = 0u;

    /* ---------- 헤더부 (문서 6.4절 순서) ---------- */

    /* [0] 메시지 헤더 */
    p_packet[cursor++] = p_options->linkHeader;

    /* [1] 메시지 길이 (나중에 채움) */
    lengthIndex = cursor;
    p_packet[cursor++] = 0u;

    /* [2] 메시지 형식(커맨드) */
    p_packet[cursor++] = p_options->command;

    /* [3..] 이동통신 ID (NB-IoT만, 16B = IMEI 8 + IMSI 8) */
    status = App_MeterServerFormatAppendBytes(p_packet,
                                              packetCapacity,
                                              &cursor,
                                              p_options->mobileIdBcd,
                                              mobileIdLength);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
#if (APP_DEBUG_IMEI_TRACE == APP_TRUE)
    if ((mobileIdLength != 0u) && (App_MeterServerFormatImeiAllZero(p_options->mobileIdBcd) != 0u))
    {
        APP_LOGW("FMT", "[[ImeiDbg]] DP4 service packet IMEI=0 cmd=0x%02X mobileIdLen=%u",
                 (unsigned)p_options->command, (unsigned)mobileIdLength);
    }
#endif
 
    /* 무선품질 정보 (LoRa 2B / NB-IoT 10B) */
    status = App_MeterServerFormatAppendBytes(p_packet,
                                              packetCapacity,
                                              &cursor,
                                              p_options->wirelessQuality,
                                              qualityLength);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    /* 단말기 정보 (8B): 일련번호(5) + F/W(2) + 배터리(1) */
    status = App_MeterServerFormatAppendBytes(p_packet,
                                              packetCapacity,
                                              &cursor,
                                              p_options->deviceSerialBcd,
                                              sizeof(p_options->deviceSerialBcd));
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
    status = App_MeterServerFormatAppendBytes(p_packet,
                                              packetCapacity,
                                              &cursor,
                                              p_options->firmwareVersion,
                                              sizeof(p_options->firmwareVersion));
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
    p_packet[cursor++] = p_options->terminalBattery.value;

    /* 계량기 정보 (7B): 기물번호(4 BCD) + 형식(1) + 구경/소수점(1) + 상태(1) */
    App_MeterServerFormatEncodeBcdBe(latestRecord.meterId, packetMeterIdBcd, (uint8_t)sizeof(packetMeterIdBcd));
    status = App_MeterServerFormatAppendBytes(p_packet, packetCapacity, &cursor,
                                              packetMeterIdBcd, sizeof(packetMeterIdBcd));
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
    p_packet[cursor++] = latestRecord.meterType;
    p_packet[cursor++] = latestRecord.caliberDecimal;
    p_packet[cursor++] = latestRecord.meterStatus;

    /* 검침 및 보고 주기 (2B) */
    p_packet[cursor++] = p_options->meteringPeriodHours;
    p_packet[cursor++] = p_options->reportingPeriodHours;

    /* 검침 시간 (6B): YY MM DD HH MM SS */
    status = App_MeterServerFormatAppendBytes(p_packet, packetCapacity, &cursor,
                                              latestRecord.ts, sizeof(latestRecord.ts));
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    /* ---------- 검침 데이터부 (문서 5.8절) ---------- */

    /* 검침 주기(1B) + 데이터 개수(1B) + 기준 검침값 위치(1B) */
    p_packet[cursor++] = p_options->meteringPeriodHours;
    p_packet[cursor++] = usedRecordCount;

    /* 기준 검침값 위치: 이번 배치의 가장 최신 레코드부터 첫 valid 레코드 찾기 */
    basePos = 0xFFu;
    baseValue = 0xFFFFFFFFu;
    for (logicalIndex = 0u; logicalIndex < usedRecordCount; logicalIndex++)
    {
        status = App_MeterStorageReadAt((uint8_t)(startLogicalIndex + (usedRecordCount - 1u) - logicalIndex), &record);
        APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

        if ((record.flags & APP_METER_STORAGE_FLAG_READING_VALID) != 0u)
        {
            basePos = logicalIndex;
            baseValue = record.readingScaled;
            break;
        }
    }
    p_packet[cursor++] = basePos;

    /* 기준 검침값(4B, LE) */
    App_MeterServerFormatU32ToLe(baseValue, valueBytes);
    status = App_MeterServerFormatAppendBytes(p_packet, packetCapacity, &cursor,
                                              valueBytes, sizeof(valueBytes));
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    /* 차이값 n개: 이전 데이터(=직전 logicalIndex)와의 차이
     *  - logicalIndex < basePos : 검침 실패(0xFFFF)
     *  - logicalIndex == basePos: 기준점이므로 0
     *  - logicalIndex >  basePos: prevValue - curValue
     *  - 현재 record가 invalid면 0xFFFF, prevValue는 그대로 유지(다음 valid까지)
     */
    prevValue = baseValue;
    for (logicalIndex = 0u; logicalIndex < usedRecordCount; logicalIndex++)
    {
        status = App_MeterStorageReadAt((uint8_t)(startLogicalIndex + (usedRecordCount - 1u) - logicalIndex), &record);
        APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

        if (basePos == 0xFFu)
        {
            /* 기준 검침값이 없으면 모든 차이값 0xFFFF */
            deltaValue = 0xFFFFu;
        }
        else if (logicalIndex < basePos)
        {
            deltaValue = 0xFFFFu;
        }
        else if (logicalIndex == basePos)
        {
            deltaValue = 0u;
            prevValue = baseValue;
        }
        else if ((record.flags & APP_METER_STORAGE_FLAG_READING_VALID) == 0u)
        {
            deltaValue = 0xFFFFu;
            /* prevValue는 유지: 다음 valid 레코드와 비교 시점에서도 가장 가까운 valid 기준 */
        }
        else
        {
            curValue = record.readingScaled;
            if (prevValue < curValue)
            {
                /* 단조감소 위배 -> 검침 실패로 표시 */
                deltaValue = 0xFFFFu;
            }
            else
            {
                deltaValue = prevValue - curValue;
                if (deltaValue > 0xFFFEu)
                {
                    deltaValue = 0xFFFFu;
                }
                else
                {
                    prevValue = curValue;  /* 다음 비교 기준 갱신 */
                }
            }
        }

        App_MeterServerFormatU16ToLe((uint16_t)deltaValue, deltaBytes);
        status = App_MeterServerFormatAppendBytes(p_packet, packetCapacity, &cursor,
                                                  deltaBytes, sizeof(deltaBytes));
        APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
    }

    /* ---------- 메시지 길이 / 체크섬 ---------- */

    /* 메시지 길이: 길이 필드 다음부터 체크섬 직전까지의 바이트 수 */
    p_packet[lengthIndex] = (uint8_t)(cursor - (lengthIndex + 1u));

    /* 체크섬: 메시지 길이 필드 '다음'부터 체크섬 직전까지의 합 */
    p_result->checksum = App_MeterServerFormatCalcChecksum(p_packet,
                                                           (uint16_t)(lengthIndex + 1u),
                                                           cursor);

    APP_RETURN_IF_FALSE((uint32_t)cursor < packetCapacity, APP_STATUS_BUFFER_OVERFLOW);
    p_packet[cursor++] = p_result->checksum;

    p_result->payloadLength = p_packet[lengthIndex];
    p_result->packetLength  = cursor;
    p_result->recordCount   = usedRecordCount;
    p_result->cleared       = APP_FALSE;

    (void)prevRecord;  /* reserved for future use */

    if (clearOnSuccess == APP_TRUE)
    {
        status = App_MeterStorageClearAll();
        APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
        p_result->cleared = APP_TRUE;
    }

    return APP_STATUS_OK;
}

AppStatus_t App_MeterServerFormatBuildFromStorage(const AppMeterServerFormatOptions_t *p_options,
                                                  uint8_t *p_packet,
                                                  uint16_t packetCapacity,
                                                  AppMeterServerFormatResult_t *p_result)
{
    return App_MeterServerFormatBuildInternal(p_options, p_packet, packetCapacity, p_result, APP_FALSE, APP_FALSE);
}

AppStatus_t App_MeterServerFormatBuildFromUnsentStorage(const AppMeterServerFormatOptions_t *p_options,
                                                        uint8_t *p_packet,
                                                        uint16_t packetCapacity,
                                                        AppMeterServerFormatResult_t *p_result)
{
    return App_MeterServerFormatBuildInternal(p_options, p_packet, packetCapacity, p_result, APP_FALSE, APP_TRUE);
}

AppStatus_t App_MeterServerFormatBuildFromRecord(const AppMeterServerFormatOptions_t *p_options,
                                                 const AppMeterStorageRecord_t *p_record,
                                                 uint8_t *p_packet,
                                                 uint16_t packetCapacity,
                                                 AppMeterServerFormatResult_t *p_result)
{
    uint16_t cursor;
    uint16_t lengthIndex;
    uint8_t qualityLength;
    uint8_t mobileIdLength;
    uint8_t packetMeterIdBcd[4];
    uint8_t valueBytes[4];
    uint8_t deltaBytes[2];
    uint8_t basePos;
    uint32_t baseValue;
    uint16_t deltaValue;
    AppStatus_t status;

    APP_RETURN_IF_FALSE((p_options != NULL) && (p_record != NULL) && (p_packet != NULL) && (p_result != NULL), APP_STATUS_INVALID_PARAM);
    APP_RETURN_IF_FALSE((p_options->linkHeader == APP_METER_SERVER_FORMAT_HEADER_LORA) ||
                        (p_options->linkHeader == APP_METER_SERVER_FORMAT_HEADER_NBIOT),
                        APP_STATUS_INVALID_PARAM);

    qualityLength = (p_options->linkHeader == APP_METER_SERVER_FORMAT_HEADER_LORA)
                    ? APP_METER_SERVER_FORMAT_FIXED_LORA_QUALITY_BYTES
                    : APP_METER_SERVER_FORMAT_FIXED_NBIOT_QUALITY_BYTES;
    mobileIdLength = (p_options->linkHeader == APP_METER_SERVER_FORMAT_HEADER_NBIOT)
                     ? APP_METER_SERVER_FORMAT_FIXED_NBIOT_MOBILE_ID_BYTES
                     : 0u;

    (void)memset(p_result, 0, sizeof(*p_result));
    (void)memset(p_packet, 0, packetCapacity);
    cursor = 0u;

    p_packet[cursor++] = p_options->linkHeader;
    lengthIndex = cursor;
    p_packet[cursor++] = 0u;
    p_packet[cursor++] = p_options->command;

    status = App_MeterServerFormatAppendBytes(p_packet, packetCapacity, &cursor,
                                              p_options->mobileIdBcd, mobileIdLength);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
#if (APP_DEBUG_IMEI_TRACE == APP_TRUE)
    if ((mobileIdLength != 0u) && (App_MeterServerFormatImeiAllZero(p_options->mobileIdBcd) != 0u))
    {
        APP_LOGW("FMT", "[[ImeiDbg]] DP4 mgmt packet IMEI=0 cmd=0x%02X mobileIdLen=%u",
                 (unsigned)p_options->command, (unsigned)mobileIdLength);
    }
#endif
    status = App_MeterServerFormatAppendBytes(p_packet, packetCapacity, &cursor,
                                              p_options->wirelessQuality, qualityLength);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
    status = App_MeterServerFormatAppendBytes(p_packet, packetCapacity, &cursor,
                                              p_options->deviceSerialBcd, sizeof(p_options->deviceSerialBcd));
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
    status = App_MeterServerFormatAppendBytes(p_packet, packetCapacity, &cursor,
                                              p_options->firmwareVersion, sizeof(p_options->firmwareVersion));
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
    p_packet[cursor++] = p_options->terminalBattery.value;

    App_MeterServerFormatEncodeBcdBe(p_record->meterId, packetMeterIdBcd, (uint8_t)sizeof(packetMeterIdBcd));
    status = App_MeterServerFormatAppendBytes(p_packet, packetCapacity, &cursor,
                                              packetMeterIdBcd, sizeof(packetMeterIdBcd));
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
    p_packet[cursor++] = p_record->meterType;
    p_packet[cursor++] = p_record->caliberDecimal;
    p_packet[cursor++] = p_record->meterStatus;

    p_packet[cursor++] = p_options->meteringPeriodHours;
    p_packet[cursor++] = p_options->reportingPeriodHours;

    status = App_MeterServerFormatAppendBytes(p_packet, packetCapacity, &cursor,
                                              p_record->ts, sizeof(p_record->ts));
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    p_packet[cursor++] = p_options->meteringPeriodHours;
    p_packet[cursor++] = 1u;

    if ((p_record->flags & APP_METER_STORAGE_FLAG_READING_VALID) != 0u)
    {
        basePos = 0u;
        baseValue = p_record->readingScaled;
        deltaValue = 0u;
    }
    else
    {
        basePos = 0xFFu;
        baseValue = 0xFFFFFFFFu;
        deltaValue = 0xFFFFu;
    }

    p_packet[cursor++] = basePos;
    App_MeterServerFormatU32ToLe(baseValue, valueBytes);
    status = App_MeterServerFormatAppendBytes(p_packet, packetCapacity, &cursor,
                                              valueBytes, sizeof(valueBytes));
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
    App_MeterServerFormatU16ToLe(deltaValue, deltaBytes);
    status = App_MeterServerFormatAppendBytes(p_packet, packetCapacity, &cursor,
                                              deltaBytes, sizeof(deltaBytes));
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    p_packet[lengthIndex] = (uint8_t)(cursor - (lengthIndex + 1u));
    p_result->checksum = App_MeterServerFormatCalcChecksum(p_packet,
                                                           (uint16_t)(lengthIndex + 1u),
                                                           cursor);
    APP_RETURN_IF_FALSE((uint32_t)cursor < packetCapacity, APP_STATUS_BUFFER_OVERFLOW);
    p_packet[cursor++] = p_result->checksum;

    p_result->payloadLength = p_packet[lengthIndex];
    p_result->packetLength = cursor;
    p_result->recordCount = 1u;
    p_result->cleared = APP_FALSE;
    return APP_STATUS_OK;
}

AppStatus_t App_MeterServerFormatBuildFromStorageAndClear(const AppMeterServerFormatOptions_t *p_options,
                                                          uint8_t *p_packet,
                                                          uint16_t packetCapacity,
                                                          AppMeterServerFormatResult_t *p_result)
{
    return App_MeterServerFormatBuildInternal(p_options, p_packet, packetCapacity, p_result, APP_TRUE, APP_FALSE);
}

/* ================================================================
 *  Options 영구 저장 (Bank1, app_meter_storage의 슬롯 헬퍼 사용)
 * ================================================================ */
static AppConfigSlotRegion_t g_appMeterServerOptionsRegion =
{
    .regionOffset    = APP_STORAGE_METER_OPTION_EEPROM_OFFSET_BYTES,  /* 1024 */
    .regionSize      = APP_STORAGE_METER_OPTION_EEPROM_SIZE_BYTES,    /* 1024 */
    .slotCount       = APP_STORAGE_OPTION_SLOT_COUNT,
    .payloadSize     = (uint8_t)sizeof(AppMeterServerFormatOptions_t),
    .latestSlotIndex = 0u,
    .latestSeq       = 0u,
    .initialized     = APP_FALSE,
};

AppStatus_t App_MeterServerOptionsInit(void)
{
    return App_ConfigSlotInit(&g_appMeterServerOptionsRegion);
}

AppStatus_t App_MeterServerOptionsLoad(AppMeterServerFormatOptions_t *p_options)
{
    uint8_t found;
    AppStatus_t status;
    uint8_t serialPersistNeeded = APP_FALSE;   /* [DEV-SERIAL-PERSIST] rebuild 결과 EEPROM 반영 필요 */

    APP_RETURN_IF_FALSE(p_options != NULL, APP_STATUS_INVALID_PARAM);

    status = App_ConfigSlotLoad(&g_appMeterServerOptionsRegion, p_options, &found);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    if (found == APP_FALSE)
    {
        App_MeterServerOptionsSetDefaults(p_options);
        return APP_STATUS_NOT_INITIALIZED;
    }

    APP_RETURN_IF_FALSE(App_MeterServerOptionsValidate(p_options) == APP_STATUS_OK, APP_STATUS_INVALID_PARAM);

    /* [DEV-SERIAL] deviceSerialBcd 는 장치코드 + USIM ICCID 파생값이므로 EEPROM 값을 신뢰하지 않는다.
     * 이 필드는 OptionsSave() 가 옵션 구조체 전체를 저장할 때 함께 기록되므로, USIM serial 확보
     * 이전 시점(부팅 초기/모뎀 전)에 한 번이라도 저장되면 "46 FF FF FF FF" 가 EEPROM 에 고정되고
     * found=TRUE 경로에서는 SetDefaults() 가 다시 불리지 않아 영구히 복구되지 않는다.
     * 실측 2026-11-24: 패킷 빌드 경로(app_nbiot)는 SetDefaults() 없이 Load() 만 호출하므로
     * 서버에는 계속 장치코드만("46") 실렸고, 로그의 USIM serial(02132125)과 모순됐다.
     * USIM serial 이 확보된 경우에만 EEPROM 값을 덮어쓴다(미확보 시 기존 값 유지). */
    {
        uint8_t freshSerial[5];
        uint8_t freshValid;

        App_MeterServerBuildDeviceSerialBcd(freshSerial);
        freshValid = (uint8_t)(((freshSerial[1] != 0xFFu) || (freshSerial[2] != 0xFFu) ||
                                (freshSerial[3] != 0xFFu) || (freshSerial[4] != 0xFFu)) ? 1u : 0u);

        if (freshValid != 0u)
        {
            if (memcmp(p_options->deviceSerialBcd, freshSerial, sizeof(freshSerial)) != 0)
            {
                if (s_appDevSerialRebuildLogged == APP_FALSE)
                {
                    s_appDevSerialRebuildLogged = APP_TRUE;
                    APP_LOGN("FMT", "[[DevSerial]] rebuild %02X %02X %02X %02X %02X (eeprom %02X %02X %02X %02X %02X)",
                             (unsigned)freshSerial[0], (unsigned)freshSerial[1],
                             (unsigned)freshSerial[2], (unsigned)freshSerial[3],
                             (unsigned)freshSerial[4],
                             (unsigned)p_options->deviceSerialBcd[0], (unsigned)p_options->deviceSerialBcd[1],
                             (unsigned)p_options->deviceSerialBcd[2], (unsigned)p_options->deviceSerialBcd[3],
                             (unsigned)p_options->deviceSerialBcd[4]);
                }

                (void)memcpy(p_options->deviceSerialBcd, freshSerial, sizeof(freshSerial));
                serialPersistNeeded = APP_TRUE;
            }
        }
        else if (s_appDevSerialNotReadyLogged == APP_FALSE)
        {
            s_appDevSerialNotReadyLogged = APP_TRUE;
            /* USIM 확보 전에는 매 Load 마다 같은 경고가 반복되므로 최초 1회만 남긴다. */
            APP_LOGW("FMT", "[[DevSerial]] USIM serial not ready -> keep eeprom %02X %02X %02X %02X %02X",
                     (unsigned)p_options->deviceSerialBcd[0], (unsigned)p_options->deviceSerialBcd[1],
                     (unsigned)p_options->deviceSerialBcd[2], (unsigned)p_options->deviceSerialBcd[3],
                     (unsigned)p_options->deviceSerialBcd[4]);
        }
    }

    /* [BATT-LOAD] terminalBattery.volt 도 deviceSerialBcd 와 같은 문제였다.
     * SetDefaults() 에만 실측값을 넣어 두면 found=TRUE 경로에서는 영원히 실행되지 않아,
     * EEPROM 에 굳은 36(3.6V) 이 계속 전송된다 - 실측 2026-11-24 로그에 [[BattMeas]] 가
     * 한 번도 없고 서버 화면도 3.6V 고정이었다(SetDefaults 미호출의 증거).
     * 배터리 전압은 저장 대상이 아니라 "측정 시점 값" 이므로 Load 시점에 매번 갱신한다.
     * alarm 비트는 임계 기준이 확정되지 않아 손대지 않는다(기존 값 유지). */
    {
        uint8_t measuredVoltX10 = App_MeterServerReadBatteryVoltX10();

        p_options->terminalBattery.b.volt = (uint8_t)(measuredVoltX10 & 0x3Fu);
    }

    /* [DEV-SERIAL-PERSIST] rebuild 한 deviceSerialBcd 를 EEPROM 에 1회 반영한다.
     *
     * 왜 필요한가: rebuild 는 지금까지 RAM 사본만 고쳤으므로(저장 없음) 매 Load 마다
     * EEPROM 의 옛 값("46 FF FF FF FF")을 다시 읽어 같은 보정을 반복했다. 그 결과
     * OptionsSave() 를 호출하는 다른 경로(예: 주기 설정 변경)가 나중에 실행되기 전까지
     * EEPROM 은 계속 stale 상태로 남고, 그 사이 재부팅하면 다시 보정이 필요했다.
     *
     * 저장 시점을 배터리 갱신 뒤로 미룬 이유: 그 앞에서 저장하면 terminalBattery.volt 가
     * 아직 옛 값이라 방금 측정한 값이 EEPROM 에서 한 번 되돌아간다.
     *
     * 쓰기 횟수: memcmp 불일치일 때만 이 플래그가 서고, 저장이 성공하면 다음 Load 부터는
     * EEPROM 값과 일치해 더 이상 쓰지 않는다(부팅당 최대 1회). 저장 실패 시에는 플래그가
     * 다음 Load 에서 다시 서므로 자연 재시도된다. */
    if (serialPersistNeeded != APP_FALSE)
    {
        if (App_MeterServerOptionsSave(p_options) == APP_STATUS_OK)
        {
            APP_LOGN("FMT", "[[DevSerial]] persisted to eeprom (%02X %02X %02X %02X %02X)",
                     (unsigned)p_options->deviceSerialBcd[0], (unsigned)p_options->deviceSerialBcd[1],
                     (unsigned)p_options->deviceSerialBcd[2], (unsigned)p_options->deviceSerialBcd[3],
                     (unsigned)p_options->deviceSerialBcd[4]);
        }
        else
        {
            APP_LOGW("FMT", "[[DevSerial]] persist fail -> retry on next load");
        }
    }

    return APP_STATUS_OK;
}

AppStatus_t App_MeterServerOptionsSave(const AppMeterServerFormatOptions_t *p_options)
{
    AppMeterServerFormatOptions_t temp;

    APP_RETURN_IF_FALSE(p_options != NULL, APP_STATUS_INVALID_PARAM);

    temp = *p_options;
    APP_RETURN_IF_FALSE(App_MeterServerOptionsValidate(&temp) == APP_STATUS_OK, APP_STATUS_INVALID_PARAM);
    return App_ConfigSlotSave(&g_appMeterServerOptionsRegion, &temp);
}

AppStatus_t App_MeterServerOptionsClear(void)
{
    return App_ConfigSlotClear(&g_appMeterServerOptionsRegion);
}

void App_MeterServerOptionsInfo(void)
{
    APP_LOGD("OPT", "EEP opt addr=0x%08lx size=%lu slot(n=%u sz=%lu)",
             (uint32_t)(DATA_EEPROM_BASE + APP_STORAGE_METER_OPTION_EEPROM_OFFSET_BYTES),
             (uint32_t)APP_STORAGE_METER_OPTION_EEPROM_SIZE_BYTES,
             (unsigned)APP_STORAGE_OPTION_SLOT_COUNT,
             (uint32_t)sizeof(AppMeterServerFormatOptions_t));
}

static void App_MeterServerFormatDumpHex(const char *p_tag,
                                         const char *p_name,
                                         const uint8_t *p_data,
                                         uint32_t length)
{
    char     line[3 * 16 + 1];      /* "XX " * 16 + null */
    uint32_t i;
    uint32_t pos;

    pos = 0u;
    line[0] = '\0';
    for (i = 0u; i < length; i++)
    {
        pos += (uint32_t)snprintf(&line[pos], sizeof(line) - pos, "%02X ", p_data[i]);
        if (((i + 1u) % 16u == 0u) || ((i + 1u) == length))
        {
            APP_LOGD(p_tag, "  %s[%02lu..]: %s",
                     p_name, (uint32_t)(i - (i % 16u)), line);
            pos = 0u;
            line[0] = '\0';
        }
    }
}

void App_MeterServerOptionsDump(const AppMeterServerFormatOptions_t *p_options)
{
    if (p_options == NULL)
    {
        APP_LOGD("OPT", "dump null");
        return;
    }

    APP_LOGD("OPT", "=== Meter opt ===");
    APP_LOGD("OPT", "  linkHeader : 0x%02X (%s)",
             p_options->linkHeader,
             (p_options->linkHeader == APP_METER_SERVER_FORMAT_HEADER_LORA)  ? "LoRa"  :
             (p_options->linkHeader == APP_METER_SERVER_FORMAT_HEADER_NBIOT) ? "NB-IoT": "unknown");
    APP_LOGD("OPT", "  cmd : 0x%02X", p_options->command);

#if (APP_LOG_LEVEL == APP_LOG_LEVEL_E_DEBUG)
    App_MeterServerFormatDumpHex("OPT", "wirelessQuality",
                                 p_options->wirelessQuality,
                                 sizeof(p_options->wirelessQuality));

    App_MeterServerFormatDumpHex("OPT", "mobileIdBcd",
                                 p_options->mobileIdBcd,
                                 sizeof(p_options->mobileIdBcd));

    App_MeterServerFormatDumpHex("OPT", "deviceSerialBcd",
                                 p_options->deviceSerialBcd,
                                 sizeof(p_options->deviceSerialBcd));
#endif //(APP_LOG_LEVEL == APP_LOG_LEVEL_E_DEBUG)

    APP_LOGD("OPT", "  fw : %u.%u",
             (unsigned)p_options->firmwareVersion[0],
             (unsigned)p_options->firmwareVersion[1]);

    APP_LOGD("OPT", "  batt : raw=0x%02X volt=%u(x0.1V) alarm=%u",
             p_options->terminalBattery.value,
             (unsigned)p_options->terminalBattery.b.volt,
             (unsigned)p_options->terminalBattery.b.alarm);

    APP_LOGD("OPT", "  meter_h : %u", (unsigned)p_options->meteringPeriodHours);
    APP_LOGD("OPT", "  report_h: %u", (unsigned)p_options->reportingPeriodHours);
    APP_LOGD("OPT", "  spread_h: %u (%s)",
             (unsigned)p_options->reportingSpreadHours,
             (p_options->reportingSpreadHours == 0u) ? "legacy/default" : "configured");
    APP_LOGD("OPT", "  ack_en : %u", (unsigned)p_options->ackWaitEnabled);
    APP_LOGD("OPT", "  ack_to : %u", (unsigned)p_options->ackTimeoutSec);
    APP_LOGD("OPT", "  ack_p  : %u", (unsigned)p_options->ackPoll100Ms);
    APP_LOGD("OPT", "  del_tx : %u", (unsigned)p_options->deleteAfterSend);

    APP_LOGD("OPT", "  slot(i=%u s=%u)",
             (unsigned)g_appMeterServerOptionsRegion.latestSlotIndex,
             (unsigned)g_appMeterServerOptionsRegion.latestSeq);
    APP_LOGD("OPT", "  nightOnly : %u (%02u~%02u)",
             (unsigned)p_options->nightOnly, (unsigned)p_options->nightStartHour, (unsigned)p_options->nightEndHour);
}

/* ================================================================
 *  Options 필드 빌더 구현
 * ================================================================ */
void App_MeterServerOptionsSetLink(AppMeterServerFormatOptions_t *p_options,
                                   uint8_t linkHeader,
                                   uint8_t command)
{
    if (p_options == NULL) { return; }
    p_options->linkHeader = linkHeader;
    p_options->command    = command;
}

void App_MeterServerOptionsSetWirelessQuality(AppMeterServerFormatOptions_t *p_options,
                                              const uint8_t *p_quality,
                                              uint8_t length)
{
    uint8_t copyLen;

    if ((p_options == NULL) || (p_quality == NULL) || (length == 0u))
    {
        return;
    }

    copyLen = (length > sizeof(p_options->wirelessQuality))
              ? (uint8_t)sizeof(p_options->wirelessQuality)
              : length;

    (void)memset(p_options->wirelessQuality, 0, sizeof(p_options->wirelessQuality));
    (void)memcpy(p_options->wirelessQuality, p_quality, copyLen);
}

void App_MeterServerOptionsSetMobileId(AppMeterServerFormatOptions_t *p_options,
                                       const uint8_t *p_imeiBcd8,
                                       const uint8_t *p_imsiBcd8)
{
    if (p_options == NULL) { return; }

    (void)memset(p_options->mobileIdBcd, 0, sizeof(p_options->mobileIdBcd));

    if (p_imeiBcd8 != NULL)
    {
        (void)memcpy(&p_options->mobileIdBcd[0], p_imeiBcd8, 8u);
    }
    if (p_imsiBcd8 != NULL)
    {
        (void)memcpy(&p_options->mobileIdBcd[8], p_imsiBcd8, 8u);
    }
}

void App_MeterServerOptionsSetDeviceInfo(AppMeterServerFormatOptions_t *p_options,
                                         const uint8_t *p_serialBcd5,
                                         uint8_t fwMajor,
                                         uint8_t fwMinor)
{
    if (p_options == NULL) { return; }

    if (p_serialBcd5 != NULL)
    {
        (void)memcpy(p_options->deviceSerialBcd, p_serialBcd5,
                     sizeof(p_options->deviceSerialBcd));
    }
    p_options->firmwareVersion[0] = fwMajor;
    p_options->firmwareVersion[1] = fwMinor;
}

void App_MeterServerOptionsSetBattery(AppMeterServerFormatOptions_t *p_options,
                                      uint8_t voltX10,
                                      uint8_t alarm)
{
    if (p_options == NULL) { return; }

    p_options->terminalBattery.value   = 0u;
    p_options->terminalBattery.b.volt  = (uint8_t)(voltX10 & 0x3Fu);   /* 6bit */
    p_options->terminalBattery.b.alarm = (uint8_t)(alarm   & 0x01u);   /* 1bit */
}

void App_MeterServerOptionsSetPeriod(AppMeterServerFormatOptions_t *p_options,
                                     uint8_t meteringHours,
                                     uint8_t reportingHours)
{
    if (p_options == NULL) { return; }
    p_options->meteringPeriodHours  = meteringHours;
    p_options->reportingPeriodHours = reportingHours;
    (void)App_MeterServerOptionsValidate(p_options);
}

void App_MeterServerOptionsSetTxPeriods(AppMeterServerFormatOptions_t *p_options,
                                        uint8_t meteringHours,
                                        uint8_t reportingHours)
{
    if (p_options == NULL) { return; }
    p_options->meteringPeriodHours = meteringHours;
    p_options->reportingPeriodHours = reportingHours;
    (void)App_MeterServerOptionsValidate(p_options);
}

void App_MeterServerOptionsSetSpread(AppMeterServerFormatOptions_t *p_options,
                                     uint8_t spreadHours)
{
    if (p_options == NULL) { return; }
    p_options->reportingSpreadHours = spreadHours;
    (void)App_MeterServerOptionsValidate(p_options);
}

void App_MeterServerOptionsSetPolicy(AppMeterServerFormatOptions_t *p_options,
                                     uint8_t ackWaitEnabled,
                                     uint8_t ackTimeoutSec,
                                     uint8_t ackPoll100Ms,
                                     uint8_t deleteAfterSend)
{
    if (p_options == NULL) { return; }
    p_options->ackWaitEnabled = ackWaitEnabled;
    p_options->ackTimeoutSec = ackTimeoutSec;
    p_options->ackPoll100Ms = ackPoll100Ms;
    p_options->deleteAfterSend = deleteAfterSend;
    (void)App_MeterServerOptionsValidate(p_options);
}

void App_MeterServerOptionsSetNightOnly(AppMeterServerFormatOptions_t *p_options,
                                        uint8_t nightOnly, uint8_t nightStartHour, uint8_t nightEndHour)
{
    if (p_options == NULL) { return; }
    p_options->nightOnly      = nightOnly;
    p_options->nightStartHour = nightStartHour;
    p_options->nightEndHour   = nightEndHour;
    (void)App_MeterServerOptionsValidate(p_options);
}

uint32_t App_MeterServerOptionsGetReportingSpreadMs(const AppMeterServerFormatOptions_t *p_options)
{
    if (p_options == NULL)
    {
        App_ErrorRecord(APP_STATUS_INVALID_PARAM, __FILE__, __LINE__);
        return APP_POLICY_REPORT_SPREAD_FALLBACK_MS;
    }

    if (p_options->reportingSpreadHours == 0u)
    {
        return APP_POLICY_REPORT_SPREAD_FALLBACK_MS;
    }

    return ((uint32_t)p_options->reportingSpreadHours * 60u * 60u * 1000u);
}

uint32_t App_MeterServerOptionsGetAckTimeoutMs(const AppMeterServerFormatOptions_t *p_options)
{
    if (p_options == NULL)
    {
        App_ErrorRecord(APP_STATUS_INVALID_PARAM, __FILE__, __LINE__);
        return APP_POLICY_MGMT_ACK_TIMEOUT_MS;
    }

    return ((uint32_t)p_options->ackTimeoutSec * 1000u);
}

uint32_t App_MeterServerOptionsGetAckPollMs(const AppMeterServerFormatOptions_t *p_options)
{
    if (p_options == NULL)
    {
        App_ErrorRecord(APP_STATUS_INVALID_PARAM, __FILE__, __LINE__);
        return APP_POLICY_MGMT_ACK_POLL_MS;
    }

    return ((uint32_t)p_options->ackPoll100Ms * 100u);
}

/* ----------------------------------------------------------------
 *  Update: 현재 EEPROM 값과 비교해서 다를 때만 저장
 *  - 같은 값을 매번 쓰는 것을 방지 (셀 수명 보호)
 * ---------------------------------------------------------------- */
AppStatus_t App_MeterServerOptionsUpdate(const AppMeterServerFormatOptions_t *p_options)
{
    AppMeterServerFormatOptions_t current;
    AppMeterServerFormatOptions_t temp;
    AppStatus_t status;

    APP_RETURN_IF_FALSE(p_options != NULL, APP_STATUS_INVALID_PARAM);

    temp = *p_options;
    APP_RETURN_IF_FALSE(App_MeterServerOptionsValidate(&temp) == APP_STATUS_OK, APP_STATUS_INVALID_PARAM);

    status = App_MeterServerOptionsLoad(&current);
    if ((status == APP_STATUS_OK) &&
        (memcmp(&current, &temp, sizeof(current)) == 0))
    {
        APP_LOGD("OPT", "update: no change");
        return APP_STATUS_OK;
    }

    APP_LOGD("OPT", "update: write");
    return App_MeterServerOptionsSave(&temp);
}

////////////////////////////////////////////////////////////////////////////////
void App_ReservedEepromInfo(void)
{
    APP_LOGD("OPT", "EEP rsvd addr=0x%08lx size=%lu",
             (uint32_t)(DATA_EEPROM_BASE + APP_STORAGE_RESERVED_EEPROM_OFFSET_BYTES),
             (uint32_t)APP_STORAGE_RESERVED_EEPROM_SIZE_BYTES);
}

