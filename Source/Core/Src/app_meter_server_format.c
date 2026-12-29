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

/* [DEV-SERIAL20 2026-12-29] 옵션 슬롯 영역 — 파일 아래에서 초기화한다. BuildDeviceSerial 이
 * 슬롯을 직접 읽어 주입값을 판정하므로 여기서 먼저 선언해 둔다(tentative definition). */
static AppConfigSlotRegion_t g_appMeterServerOptionsRegion;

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

AppStatus_t App_MeterServerOptionsValidate(AppMeterServerFormatOptions_t *p_options)
{
    uint8_t originalMetering;
    uint8_t originalReporting;
    uint8_t originalSpread;

    APP_RETURN_IF_FALSE(p_options != NULL, APP_STATUS_INVALID_PARAM);

    /* [DEV-SERIAL20 2026-12-29] deviceSerial 형식 보증: 비어 있거나 형식이 무효한 값
     * (구 10자리 시절 좌측 0 패딩 값, 0x00/0xFF 등)은 미주입 기본값으로 바꾼다. */
    if (App_MeterServerSerialFormatValid(p_options->deviceSerial) != APP_TRUE)
    {
        App_MeterServerSerialBuildDefault(p_options->deviceSerial);
    }

    originalMetering = p_options->meteringPeriodHours;
    originalReporting = p_options->reportingPeriodHours;
    originalSpread = p_options->reportingSpreadHours;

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

    if ((originalMetering != p_options->meteringPeriodHours) ||
        (originalReporting != p_options->reportingPeriodHours) ||
        (originalSpread != p_options->reportingSpreadHours))
    {
        APP_LOGD("OPT", "opt fix m=%u>%u r=%u>%u sp=%u>%u",
                 (unsigned)originalMetering,
                 (unsigned)p_options->meteringPeriodHours,
                 (unsigned)originalReporting,
                 (unsigned)p_options->reportingPeriodHours,
                 (unsigned)originalSpread,
                 (unsigned)p_options->reportingSpreadHours);
    }

    /* [PROD-FIXED 2026-12-01] 비혼잡전용(offPeakOnly)은 FALSE 고정.
     * 학습(사다리)/NFC/CLI 어느 경로로 들어온 값도 여기서 되돌린다.
     *
     * [NIGHT-WINDOW-DISPLAY 2026-12-01] 종전에는 시작/종료 시각까지 0/0/0 으로 지웠기
     * 때문에 저장값·MCLI·현장툴 어디에도 설계값(01~04)이 남지 않았다(실측 15:51
     * 로그 offpeak_start=0 offpeak_end=0, 현장툴 동일). offPeakOnly 가 항상 FALSE 라
     * app_fsm 의 야간 윈도우 분기(App_FsmIsInNightWindow 등)는 진입하지 않으므로
     * 시작/종료 시각은 순수 표시용 값이다. 저장값과 무관하게 규격 설계값으로
     * 고정해 표시가 흔들리지 않게 한다. */
    /* [OFFPEAK-MODE 2026-12-04] 위 고정은 폐기. 모드가 의도를 소유하고,
     * 창 시작/종료는 사용자 설정을 유지한다(범위/폭만 검증). */
    if (p_options->offPeakMode > APP_OFFPEAK_MODE_OFF)
    {
        p_options->offPeakMode = APP_OFFPEAK_MODE_AUTO;
    }
    if (p_options->offPeakMode == APP_OFFPEAK_MODE_ON)
    {
        p_options->offPeakOnly = APP_TRUE;
    }
    else if (p_options->offPeakMode == APP_OFFPEAK_MODE_OFF)
    {
        p_options->offPeakOnly = APP_FALSE;
    }
    if ((p_options->offPeakStartHour >= 24u) || (p_options->offPeakEndHour >= 24u) ||
        (p_options->offPeakStartHour == p_options->offPeakEndHour))
    {
        p_options->offPeakStartHour = (uint8_t)APP_COMM_OFFPEAK_START_HOUR;
        p_options->offPeakEndHour   = (uint8_t)APP_COMM_OFFPEAK_END_HOUR;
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

    /* [BCD-GUARD 2026-12-17] digitBytes>5 면 digitIndex(uint8) 가 랩어라운드되어 digits[] 밖을
     *  읽는다. 아래 루프가 10자리를 모두 채우므로 0 초기화 루프는 불필요(삭제). */
    if ((p_out == NULL) || (digitBytes == 0u) || (digitBytes > 5u))
    {
        return;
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

static const uint8_t g_appMeterServerFwRevision[2] = {
    (uint8_t)APP_FW_VERSION_MAJOR,
    (uint8_t)APP_FW_VERSION_MINOR
};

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

/* [DEV-SERIAL20 2026-12-29] 단말기번호 20자리 체계.
 *   앞 10자리(제조·이력) = 년도2 + 제조사1 + 모델1 + HW리비전1 + LOT5
 *   뒤 10자리(장치 식별) = 우편3 + 망·통신사1 + 일련번호6 -> 서버에는 5B BCD 로 전송
 * 미주입 기본값은 26AW000000 + 0000 + MCU UID 유도 6자리.
 * 종전 10자리 본문(26AU000001, 좌측 '0' 패딩 20자리)과 'F' 미주입 표기는 폐지. */
static uint8_t s_appOptionsSeededLogged = APP_FALSE;   /* [SLOT-SEED] 기본값 기록 로그 1회 */
static uint8_t s_appDevSerialLoggedValid = APP_FALSE;
static uint8_t s_appDevSerialLogged[APP_DEVICE_SERIAL_LEN];
static uint8_t s_appDevSerialRebuildLogged = APP_FALSE;
static uint8_t s_appDevSerialBcdBadLogged = APP_FALSE;

static void App_MeterServerLogDeviceSerialOnce(const uint8_t serialAscii[APP_DEVICE_SERIAL_LEN])
{
    if ((s_appDevSerialLoggedValid == APP_TRUE) &&
        (memcmp(s_appDevSerialLogged, serialAscii, (size_t)APP_DEVICE_SERIAL_LEN) == 0))
    {
        return;
    }

    (void)memcpy(s_appDevSerialLogged, serialAscii, (size_t)APP_DEVICE_SERIAL_LEN);
    s_appDevSerialLoggedValid = APP_TRUE;

    APP_LOGN("FMT", "[DevSerial] %.20s", (const char *)serialAscii);
}

/* [SERIAL-UNPROV 2026-12-02] 미주입 보드의 일련번호 6자리를 MCU UID 에서 유도한다.
 *
 * 왜 필요한가: 미주입 장치는 지금까지 전부 "000000" 이라 여러 대가 서버/현장에서
 * 같은 단말기번호로 보였다. UID 는 웨이퍼 좌표가 섞인 96bit 고유값이므로 보드마다
 * 다른 6자리를 만들 수 있다. 다만 10^6 공간이라 "유일성 보장"은 아니다(충돌 가능) -
 * 그래서 이 값은 표시/식별 전용이다(UL 여부와 무관).
 *
 * app_clock.c 의 App_ClockGetDeviceUidHash() 는 HW CRC(hcrc) 를 쓰므로 부팅 극초반
 * (옵션 슬롯 Load 시점)에 호출하면 초기화 순서에 의존한다. 여기서는 CRC 없이
 * 워드 3개를 직접 읽어 자체 애벌런치 믹싱만 사용한다. */
static uint32_t App_MeterServerSerialMix32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x85EBCA6Bu;
    x ^= x >> 13;
    x *= 0xC2B2AE35u;
    x ^= x >> 16;
    return x;
}

static uint32_t App_MeterServerSerialUid6Digits(void)
{
    /* [SERIAL-XOR 2026-12-09] UID 96bit 전체 바이트를 XOR 접기해 6자리를 유도한다.
     *  12B -> 3B 접기(acc[0..2], 24bit) 후 아발란치 1회, 마지막에 %1e6.
     *  주의: 12B 를 1B 로 접으면 값이 256가지뿐이라 보드 간 충돌이 매우 잦다.
     *  STM32L0 UID 는 연속 12B 가 아니다(0x00~0x07, 0x14~0x17). */
    const volatile uint8_t *p_uid = (const volatile uint8_t *)UID_BASE;
    static const uint8_t kUidOffset[12] = {
        0x00u, 0x01u, 0x02u, 0x03u, 0x04u, 0x05u, 0x06u, 0x07u,
        0x14u, 0x15u, 0x16u, 0x17u
    };
    uint8_t  acc[3] = {0u, 0u, 0u};
    uint8_t  i;
    uint32_t v;
 
    for (i = 0u; i < 12u; i++)
    {
        acc[i % 3u] ^= p_uid[kUidOffset[i]];
    }

    v = ((uint32_t)acc[0] << 16) | ((uint32_t)acc[1] << 8) | ((uint32_t)acc[2]);
    return App_MeterServerSerialMix32(v) % 1000000u;
}

/* ================================================================
 *  [DEV-SERIAL20 2026-12-29] 단말기번호 20자리 — 검증 / 주입 상태 / BCD / 기본값
 * ================================================================ */
static uint8_t App_MeterServerSerialIsDigit(uint8_t c)
{
    return ((c >= (uint8_t)'0') && (c <= (uint8_t)'9')) ? APP_TRUE : APP_FALSE;
}

/* 형식 검증 (20자리 ASCII, 좌측 패딩 없음)
 *   1~2 숫자(년도) · 3 영문 대문자(제조사) · 4 'W'|'L'(모델)
 *   5~10 숫자(HW 리비전, LOT) · 11~20 숫자(우편 3 + 망·통신사 1 + 일련번호 6) */
uint8_t App_MeterServerSerialFormatValid(const uint8_t serialAscii[APP_DEVICE_SERIAL_LEN])
{
    uint8_t i;

    if (serialAscii == NULL)
    {
        return APP_FALSE;
    }
    if ((App_MeterServerSerialIsDigit(serialAscii[0]) != APP_TRUE) ||
        (App_MeterServerSerialIsDigit(serialAscii[1]) != APP_TRUE))
    {
        return APP_FALSE;
    }
    if ((serialAscii[2] < (uint8_t)'A') || (serialAscii[2] > (uint8_t)'Z'))
    {
        return APP_FALSE;
    }
    if ((serialAscii[3] != (uint8_t)'W') && (serialAscii[3] != (uint8_t)'L'))
    {
        return APP_FALSE;
    }
    for (i = 4u; i < (uint8_t)APP_DEVICE_SERIAL_LEN; i++)
    {
        if (App_MeterServerSerialIsDigit(serialAscii[i]) != APP_TRUE)
        {
            return APP_FALSE;
        }
    }
    return APP_TRUE;
}

/* 주입 상태 판정 — 'F' 표기 대신 뒤 10자리의 우편·통신사 코드로 판정한다.
 *   미주입   : 우편 000 그리고 통신사 0 -> 부팅 WARN, 전송은 정상
 *   부분 주입: 우편/통신사 중 한쪽만 0   -> 별도 WARN, 전송은 정상 (정책: WARN only)
 *   주입됨   : 우편 != 000 그리고 통신사 1~7 */
uint8_t App_MeterServerSerialProvisionState(const uint8_t serialAscii[APP_DEVICE_SERIAL_LEN])
{
    const uint8_t *p_tail;
    uint8_t postalUnprov;
    uint8_t carrier;

    if (App_MeterServerSerialFormatValid(serialAscii) != APP_TRUE)
    {
        return APP_DEVICE_SERIAL_STATE_INVALID;
    }

    p_tail = &serialAscii[APP_DEVICE_SERIAL_HEAD_LEN];
    postalUnprov = ((p_tail[0] == (uint8_t)'0') &&
                    (p_tail[1] == (uint8_t)'0') &&
                    (p_tail[2] == (uint8_t)'0')) ? APP_TRUE : APP_FALSE;
    carrier = p_tail[APP_DEVICE_SERIAL_POSTAL_LEN];

    if ((postalUnprov == APP_TRUE) && (carrier == (uint8_t)APP_DEVICE_SERIAL_CODE_UNPROV))
    {
        return APP_DEVICE_SERIAL_STATE_UNPROVISIONED;
    }
    if ((postalUnprov == APP_TRUE) || (carrier == (uint8_t)APP_DEVICE_SERIAL_CODE_UNPROV))
    {
        return APP_DEVICE_SERIAL_STATE_PARTIAL;
    }
    if ((carrier < (uint8_t)'1') || (carrier > (uint8_t)'7'))
    {
        return APP_DEVICE_SERIAL_STATE_INVALID;   /* 8·9 예약 코드 */
    }
    return APP_DEVICE_SERIAL_STATE_PROVISIONED;
}

const char *App_MeterServerSerialProvisionName(uint8_t state)
{
    switch (state)
    {
        case APP_DEVICE_SERIAL_STATE_PROVISIONED:   return "provisioned";
        case APP_DEVICE_SERIAL_STATE_UNPROVISIONED: return "unprovisioned";
        case APP_DEVICE_SERIAL_STATE_PARTIAL:       return "partial";
        default:                                    return "invalid";
    }
}

/* 뒤 10자리(ASCII 숫자 10개) -> BCD 5바이트, 앞자리부터 두 자리씩 패킹.
 * 규격 5.6절 예: 0001234501 -> 00 01 23 45 01
 * 기존 App_MeterServerFormatEncodeBcdBe() 는 uint32 경유(최대 4,294,967,295)라
 * 10자리 값(예 9997999999)을 담지 못한다. ASCII 자리에서 바로 패킹한다. */
uint8_t App_MeterServerFormatEncodeSerialTailBcd(const uint8_t serialAscii[APP_DEVICE_SERIAL_LEN],
                                                  uint8_t p_bcd5[5])
{
    const uint8_t *p_digits;
    uint8_t i;

    if ((serialAscii == NULL) || (p_bcd5 == NULL))
    {
        return APP_FALSE;
    }

    p_digits = &serialAscii[APP_DEVICE_SERIAL_HEAD_LEN];
    for (i = 0u; i < (uint8_t)APP_DEVICE_SERIAL_TAIL_LEN; i++)
    {
        if (App_MeterServerSerialIsDigit(p_digits[i]) != APP_TRUE)
        {
            return APP_FALSE;
        }
    }
    for (i = 0u; i < 5u; i++)
    {
        p_bcd5[i] = (uint8_t)(((p_digits[2u * i] - (uint8_t)'0') << 4) |
                              (p_digits[(2u * i) + 1u] - (uint8_t)'0'));
    }
    return APP_TRUE;
}

/* 미주입 기본값 20자리 = 26AW000000 + 0000 + UID 유도 6자리. 예: 26AW0000000000315317
 * 앞 10자리의 HW 0·LOT 00000 은 "미입력", 뒤 10자리의 우편 000·통신사 0 이 미주입 표시다. */
void App_MeterServerSerialBuildDefault(uint8_t serialAscii[APP_DEVICE_SERIAL_LEN])
{
    char sn[APP_DEVICE_SERIAL_SN_DIGITS + 1u];

    if (serialAscii == NULL)
    {
        return;
    }

    (void)memcpy(&serialAscii[0], APP_DEVICE_SERIAL_HEAD_DEFAULT,
                 (size_t)APP_DEVICE_SERIAL_HEAD_LEN);
    (void)memcpy(&serialAscii[APP_DEVICE_SERIAL_HEAD_LEN],
                 APP_DEVICE_SERIAL_UNPROV_POSTAL "0",
                 (size_t)(APP_DEVICE_SERIAL_POSTAL_LEN + 1u));
    (void)snprintf(sn, sizeof(sn), "%06lu", (unsigned long)App_MeterServerSerialUid6Digits());
    (void)memcpy(&serialAscii[APP_DEVICE_SERIAL_HEAD_LEN + APP_DEVICE_SERIAL_POSTAL_LEN + 1u],
                 sn, (size_t)APP_DEVICE_SERIAL_SN_DIGITS);
}
/* 현재 유효한 20자리 단말기번호.
 *   1) 옵션 슬롯에 형식이 유효한 값(주입값)이 있으면 그 값
 *   2) 없거나 무효면 미주입 기본값
 * 옵션 슬롯을 직접 읽어(ConfigSlotLoad) 판정한다 — OptionsLoad() 를 부르지 않는다
 * (Load 는 시드 저장·배터리 측정으로 EEPROM 쓰기를 동반하고, SetDefaults 경유 시 재귀한다).
 * QLWMBSPS ser_no 처럼 옵션을 따로 로드하지 않는 호출부가 이 함수로 현재 값을 얻는다. */
void App_MeterServerBuildDeviceSerial(uint8_t serialAscii[APP_DEVICE_SERIAL_LEN])
{
    AppMeterServerFormatOptions_t stored;
    uint8_t found = APP_FALSE;

    if (serialAscii == NULL)
    {
        return;
    }

    (void)memset(&stored, 0, sizeof(stored));
    if ((App_ConfigSlotLoad(&g_appMeterServerOptionsRegion, &stored, &found) == APP_STATUS_OK) &&
        (found == APP_TRUE) &&
        (App_MeterServerSerialFormatValid(stored.deviceSerial) == APP_TRUE))
    {
        (void)memcpy(serialAscii, stored.deviceSerial, (size_t)APP_DEVICE_SERIAL_LEN);
    }
    else
    {
        App_MeterServerSerialBuildDefault(serialAscii);
    }

    App_MeterServerLogDeviceSerialOnce(serialAscii);
}

/* 단말기 정보 8바이트(규격 5.6절): 일련번호 5B BCD + F/W 2B + 배터리 1B.
 * 일련번호 = 단말기번호 뒤 10자리. 프레임 길이/오프셋을 고정하기 위해 인코딩이 실패해도
 * 5B 를 0 으로 채워 같은 길이로 적재한다(OptionsValidate 가 형식을 보장하므로 정상 경로에서는
 * 발생하지 않는다). */
static AppStatus_t App_MeterServerFormatAppendDeviceInfo(uint8_t *p_packet,
                                                          uint16_t packetCapacity,
                                                          uint16_t *p_cursor,
                                                          const AppMeterServerFormatOptions_t *p_options)
{
    uint8_t serialBcd5[5];
    AppStatus_t status;

    if (App_MeterServerFormatEncodeSerialTailBcd(p_options->deviceSerial, serialBcd5) != APP_TRUE)
    {
        (void)memset(serialBcd5, 0, sizeof(serialBcd5));
        if (s_appDevSerialBcdBadLogged == APP_FALSE)
        {
            s_appDevSerialBcdBadLogged = APP_TRUE;
            APP_LOGW("FMT", "[DevSerial] bad format -> serial bcd zeros (%.*s)",
                     (int)APP_DEVICE_SERIAL_LEN, (const char *)p_options->deviceSerial);
        }
    }

    status = App_MeterServerFormatAppendBytes(p_packet, packetCapacity, p_cursor,
                                              serialBcd5, (uint16_t)sizeof(serialBcd5));
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
    status = App_MeterServerFormatAppendBytes(p_packet, packetCapacity, p_cursor,
                                              g_appMeterServerFwRevision,
                                              (uint16_t)sizeof(g_appMeterServerFwRevision));
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
    p_packet[(*p_cursor)++] = p_options->terminalBattery.value;

    return APP_STATUS_OK;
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
        APP_LOGN("FMT", "[BattMeas] terminal battery=%u.%uV (prev %u.%uV, vbat=%lumV)",
                 (unsigned)(voltX10 / 10u), (unsigned)(voltX10 % 10u),
                 (unsigned)(s_meterServerBattVoltX10 / 10u), (unsigned)(s_meterServerBattVoltX10 % 10u),
                 (unsigned long)vbatMv);
    }
    s_meterServerBattVoltX10 = (uint8_t)voltX10;
    return s_meterServerBattVoltX10;
}

const char *App_MeterServerOffPeakModeName(uint8_t mode)
{
    switch (mode)
    {
        case APP_OFFPEAK_MODE_ON:  return "on";
        case APP_OFFPEAK_MODE_OFF: return "off";
        default:                   return "auto";
    }
}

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
    /* [DEV-SERIAL20] 미주입 기본값(26AW000000 + 0000 + UID6). 주입값은 옵션 슬롯에 있고
     * 이 함수는 "기본값" 이므로 슬롯을 읽지 않는 BuildDefault 를 쓴다(재귀 방지). */
    App_MeterServerSerialBuildDefault(p_options->deviceSerial);

    p_options->terminalBattery.b.alarm = 0;
    /* [BATT-MEAS] 고정 36 대신 ADC 실측값(0.1V). 실패 시 36 폴백. */
    p_options->terminalBattery.b.volt = App_MeterServerReadBatteryVoltX10();

    p_options->meteringPeriodHours = (uint8_t)APP_POLICY_DEFAULT_METERING_PERIOD_HOURS;
    p_options->reportingPeriodHours = (uint8_t)APP_POLICY_DEFAULT_REPORTING_PERIOD_HOURS;
    p_options->reportingSpreadHours = (uint8_t)APP_POLICY_DEFAULT_REPORT_SPREAD_HOURS;
    p_options->offPeakMode      = APP_OFFPEAK_MODE_AUTO;
    p_options->offPeakOnly      = APP_FALSE;
    p_options->offPeakStartHour = (uint8_t)APP_COMM_OFFPEAK_START_HOUR;
    p_options->offPeakEndHour   = (uint8_t)APP_COMM_OFFPEAK_END_HOUR;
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
    APP_LOGN("MSTOR", "[Stor] saved cnt=%d(%s)", info.count, (info.count > 0)? "build":"skip");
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
        APP_LOGN("MSTOR", "[Stor] unsent cnt=%u(%s)",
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

    /* 무선품질 정보 (LoRa 2B / NB-IoT 10B) */
    status = App_MeterServerFormatAppendBytes(p_packet,
                                              packetCapacity,
                                              &cursor,
                                              p_options->wirelessQuality,
                                              qualityLength);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    /* 단말기 정보 (8B): 일련번호 5B BCD(뒤 10자리) + F/W(2) + 배터리(1) — 규격 5.6절
     * [DEV-SERIAL20 2026-12-29] 종전 20자리 ASCII(20B) 적재에서 규격 8B 로 교정. */
    status = App_MeterServerFormatAppendDeviceInfo(p_packet, packetCapacity, &cursor, p_options);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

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
    status = App_MeterServerFormatAppendBytes(p_packet, packetCapacity, &cursor,
                                              p_options->wirelessQuality, qualityLength);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
    /* [DEV-SERIAL20] 단말기 정보 8B: 일련번호 5B BCD(뒤 10자리) + F/W(2) + 배터리(1) */
    status = App_MeterServerFormatAppendDeviceInfo(p_packet, packetCapacity, &cursor, p_options);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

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
static void App_MeterServerOptionsFillDefaultsSlot(void *p_payload)
{
    App_MeterServerOptionsSetDefaults((AppMeterServerFormatOptions_t *)p_payload);
}

static AppConfigSlotRegion_t g_appMeterServerOptionsRegion =
{
    .regionOffset    = APP_STORAGE_METER_OPTION_EEPROM_OFFSET_BYTES,  /* 1152 */
    .regionSize      = APP_STORAGE_METER_OPTION_EEPROM_SIZE_BYTES,    /*  512 */
    .slotCount       = APP_STORAGE_OPTION_SLOT_COUNT,
    .payloadSize     = (uint8_t)sizeof(AppMeterServerFormatOptions_t),
    .latestSlotIndex = 0u,
    .latestSeq       = 0u,
    .initialized     = APP_FALSE,
    .fillDefaults    = App_MeterServerOptionsFillDefaultsSlot,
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
        /* [SLOT-SEED 2026-12-02] 옵션 슬롯 4개가 모두 무효(빈 EEPROM 또는 구조체 크기 변경)면
         * 기본값을 1회 기록하고 OK 를 돌려준다.
         *
         * 종전에는 SetDefaults 후 NOT_INITIALIZED 를 반환했는데, 패킷 빌드 경로만 이를
         * 허용했고 MCLI(GET/SET)는 곧바로 "ERR 5 load" 로 실패했다. 실측 2026-12-02 13:15:
         * deviceSerialBcd[5] -> deviceSerial[10] 로 옵션 구조체가 5B 커지자 payloadSize
         * 불일치로 전 슬롯이 무효가 되어 현장툴 "설정 읽기"와 serial_no 주입이 모두 막혔다.
         *
         * Save() 는 Validate 만 하고 Load 를 부르지 않으므로 재귀가 없다. 기록에 성공하면
         * 슬롯이 유효해져 다음 Load 부터는 이 분기를 타지 않는다(부팅당 최대 1회 write). */
        App_MeterServerOptionsSetDefaults(p_options);

        if (App_MeterServerOptionsSave(p_options) == APP_STATUS_OK)
        {
            if (s_appOptionsSeededLogged == APP_FALSE)
            {
                s_appOptionsSeededLogged = APP_TRUE;
                APP_LOGW("OPT", "[OptionsSeed] no valid slot (new/size-changed) -> defaults saved (%luB)",
                         (unsigned long)sizeof(AppMeterServerFormatOptions_t));
            }
            return APP_STATUS_OK;
        }
        return APP_STATUS_NOT_INITIALIZED;
    }

    APP_RETURN_IF_FALSE(App_MeterServerOptionsValidate(p_options) == APP_STATUS_OK, APP_STATUS_INVALID_PARAM);

    /* [DEV-SERIAL20 2026-12-29] 종전 [DevSerial] rebuild(매 Load 마다 재조립)는 폐지.
     * deviceSerial 이 비어 있거나 형식이 무효일 때만(구 10자리 시절 좌측 0 패딩 값,
     * 0x00/0xFF 등) 미주입 기본값으로 채운다. 주입값(20자리)은 그대로 유지한다. */
    if (App_MeterServerSerialFormatValid(p_options->deviceSerial) != APP_TRUE)
    {
        uint8_t freshSerial[APP_DEVICE_SERIAL_LEN];

        App_MeterServerSerialBuildDefault(freshSerial);

        if (memcmp(p_options->deviceSerial, freshSerial, (size_t)APP_DEVICE_SERIAL_LEN) != 0)
        {
            if (s_appDevSerialRebuildLogged == APP_FALSE)
            {
                s_appDevSerialRebuildLogged = APP_TRUE;
                APP_LOGW("FMT", "[DevSerial] invalid stored -> default %.20s",
                         (const char *)freshSerial);
            }
            (void)memcpy(p_options->deviceSerial, freshSerial, (size_t)APP_DEVICE_SERIAL_LEN);
            serialPersistNeeded = APP_TRUE;
        }
    }

    /* [BATT-LOAD] terminalBattery.volt 도 deviceSerial 과 같은 문제였다.
     * SetDefaults() 에만 실측값을 넣어 두면 found=TRUE 경로에서는 영원히 실행되지 않아,
     * EEPROM 에 굳은 36(3.6V) 이 계속 전송된다 - 실측 2026-11-24 로그에 [[BattMeas]] 가
     * 한 번도 없고 서버 화면도 3.6V 고정이었다(SetDefaults 미호출의 증거).
     * 배터리 전압은 저장 대상이 아니라 "측정 시점 값" 이므로 Load 시점에 매번 갱신한다.
     * alarm 비트는 임계 기준이 확정되지 않아 손대지 않는다(기존 값 유지). */
    {
        uint8_t measuredVoltX10 = App_MeterServerReadBatteryVoltX10();

        p_options->terminalBattery.b.volt = (uint8_t)(measuredVoltX10 & 0x3Fu);
    }

    /* [DEV-SERIAL-PERSIST] rebuild 한 deviceSerial 을 EEPROM 에 1회 반영한다.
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
            APP_LOGN("FMT", "[DevSerial] persisted to eeprom (%.20s)",
                     (const char *)p_options->deviceSerial);
        }
        else
        {
            APP_LOGW("FMT", "[DevSerial] persist fail -> retry on next load");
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

/* ================================================================
 *  [DEV-SERIAL20 2026-12-29] 단말기번호 주입 / 수정 (MCLI PC 툴)
 * ================================================================ */
static void App_MeterServerLogDeviceSerialUpdated(const uint8_t serialAscii[APP_DEVICE_SERIAL_LEN])
{
    APP_LOGN("FMT", "[DevSerial] updated %.10s %.10s",
             (const char *)&serialAscii[0],
             (const char *)&serialAscii[APP_DEVICE_SERIAL_HEAD_LEN]);
}

/* `SET dev_serial <20자리>` — 양산 주입. 20자리 전체를 기록한다.
 * 앞 10자리 형식(년도2·제조사1·모델 W|L·HW1·LOT5) + 뒤 10자리 숫자 10자리를 검증한다.
 * 미주입 표기(우편 000 + 통신사 0)도 허용한다(미주입 상태로 되돌리는 용도). */
AppStatus_t App_MeterServerOptionsSetDeviceSerial(const char *p_serial20)
{
    AppMeterServerFormatOptions_t opt;
    uint8_t v[APP_DEVICE_SERIAL_LEN];
    AppStatus_t status;

    APP_RETURN_IF_FALSE(p_serial20 != NULL, APP_STATUS_INVALID_PARAM);
    APP_RETURN_IF_FALSE(strlen(p_serial20) == (size_t)APP_DEVICE_SERIAL_LEN, APP_STATUS_INVALID_PARAM);

    (void)memcpy(v, p_serial20, (size_t)APP_DEVICE_SERIAL_LEN);
    APP_RETURN_IF_FALSE(App_MeterServerSerialFormatValid(v) == APP_TRUE, APP_STATUS_INVALID_PARAM);

    status = App_MeterServerOptionsLoad(&opt);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    if (memcmp(opt.deviceSerial, v, (size_t)APP_DEVICE_SERIAL_LEN) == 0)
    {
        return APP_STATUS_OK;   /* 변화 없음 — EEPROM 쓰기 생략 */
    }

    (void)memcpy(opt.deviceSerial, v, (size_t)APP_DEVICE_SERIAL_LEN);
    status = App_MeterServerOptionsSave(&opt);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    App_MeterServerLogDeviceSerialUpdated(opt.deviceSerial);
    return APP_STATUS_OK;
}

/* `SET serial_no <10자리>` — 뒤 10자리만 교체(앞 10자리 유지).
 * 검증: 숫자 10자리, 설치지역(우편 앞 3자리) 000 거부, 망·통신사 1~7 만, 일련번호 000000 거부.
 * 종전 "6자리 일련번호 주입" 의미는 폐지. */
AppStatus_t App_MeterServerOptionsSetSerialNo(const char *p_tail10)
{
    AppMeterServerFormatOptions_t opt;
    uint8_t tail[APP_DEVICE_SERIAL_TAIL_LEN];
    uint8_t i;
    AppStatus_t status;

    APP_RETURN_IF_FALSE(p_tail10 != NULL, APP_STATUS_INVALID_PARAM);
    APP_RETURN_IF_FALSE(strlen(p_tail10) == (size_t)APP_DEVICE_SERIAL_TAIL_LEN, APP_STATUS_INVALID_PARAM);

    (void)memcpy(tail, p_tail10, (size_t)APP_DEVICE_SERIAL_TAIL_LEN);
    for (i = 0u; i < (uint8_t)APP_DEVICE_SERIAL_TAIL_LEN; i++)
    {
        APP_RETURN_IF_FALSE((tail[i] >= (uint8_t)'0') && (tail[i] <= (uint8_t)'9'),
                            APP_STATUS_INVALID_PARAM);
    }
    /* 설치지역 = 우편번호 앞 3자리. 000 은 실재하지 않는 접두(미주입 표지)라 거부 */
    APP_RETURN_IF_FALSE(memcmp(&tail[0], APP_DEVICE_SERIAL_UNPROV_POSTAL,
                               (size_t)APP_DEVICE_SERIAL_POSTAL_LEN) != 0, APP_STATUS_INVALID_PARAM);
    /* 망·통신사: 1~7 만 (0=미주입, 8·9=예약) */
    APP_RETURN_IF_FALSE((tail[APP_DEVICE_SERIAL_POSTAL_LEN] >= (uint8_t)'1') &&
                        (tail[APP_DEVICE_SERIAL_POSTAL_LEN] <= (uint8_t)'7'),
                        APP_STATUS_INVALID_PARAM);
    /* 일련번호 000000 거부 */
    APP_RETURN_IF_FALSE(memcmp(&tail[APP_DEVICE_SERIAL_POSTAL_LEN + 1u], "000000",
                               (size_t)APP_DEVICE_SERIAL_SN_DIGITS) != 0, APP_STATUS_INVALID_PARAM);

    status = App_MeterServerOptionsLoad(&opt);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    if (memcmp(&opt.deviceSerial[APP_DEVICE_SERIAL_HEAD_LEN], tail,
               (size_t)APP_DEVICE_SERIAL_TAIL_LEN) == 0)
    {
        return APP_STATUS_OK;   /* 변화 없음 — EEPROM 쓰기 생략 */
    }

    (void)memcpy(&opt.deviceSerial[APP_DEVICE_SERIAL_HEAD_LEN], tail,
                 (size_t)APP_DEVICE_SERIAL_TAIL_LEN);
    status = App_MeterServerOptionsSave(&opt);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    App_MeterServerLogDeviceSerialUpdated(opt.deviceSerial);
    return APP_STATUS_OK;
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

    App_MeterServerFormatDumpHex("OPT", "deviceSerial",
                                 p_options->deviceSerial,
                                 sizeof(p_options->deviceSerial));
#endif //(APP_LOG_LEVEL == APP_LOG_LEVEL_E_DEBUG)

    APP_LOGD("OPT", "  fw : %u.%u",
             (unsigned)APP_FW_VERSION_MAJOR,
             (unsigned)APP_FW_VERSION_MINOR);

    APP_LOGD("OPT", "  batt : raw=0x%02X volt=%u(x0.1V) alarm=%u",
             p_options->terminalBattery.value,
             (unsigned)p_options->terminalBattery.b.volt,
             (unsigned)p_options->terminalBattery.b.alarm);

    APP_LOGD("OPT", "  meter_h : %u", (unsigned)p_options->meteringPeriodHours);
    APP_LOGD("OPT", "  report_h: %u", (unsigned)p_options->reportingPeriodHours);
    APP_LOGD("OPT", "  spread_h: %u (%s)",
             (unsigned)p_options->reportingSpreadHours,
             (p_options->reportingSpreadHours == 0u) ? "legacy/default" : "configured");
    APP_LOGD("OPT", "  slot(i=%u s=%u)",
             (unsigned)g_appMeterServerOptionsRegion.latestSlotIndex,
             (unsigned)g_appMeterServerOptionsRegion.latestSeq);
    APP_LOGD("OPT", "  offPeakOnly : %u (%02u~%02u)",
             (unsigned)p_options->offPeakOnly, (unsigned)p_options->offPeakStartHour, (unsigned)p_options->offPeakEndHour);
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
        (void)memcpy(p_options->deviceSerial, p_serialBcd5,
                     sizeof(p_options->deviceSerial));
    }
    (void)fwMajor;   /* F/W 는 빌드 상수 고정 */
    (void)fwMinor;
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

void App_MeterServerOptionsSetOffPeakOnly(AppMeterServerFormatOptions_t *p_options,
                                        uint8_t offPeakOnly, uint8_t offPeakStartHour, uint8_t offPeakEndHour)
{
    if (p_options == NULL) { return; }
    p_options->offPeakOnly      = offPeakOnly;
    p_options->offPeakStartHour = offPeakStartHour;
    p_options->offPeakEndHour   = offPeakEndHour;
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
    /* [ACK-FIXED 2026-12-02] 옵션 구조체가 아니라 컴파일 상수를 쓴다. */
    (void)p_options;
    return APP_POLICY_MGMT_ACK_TIMEOUT_MS;
}

uint32_t App_MeterServerOptionsGetAckPollMs(const AppMeterServerFormatOptions_t *p_options)
{
    (void)p_options;
    return APP_POLICY_MGMT_ACK_POLL_MS;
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

