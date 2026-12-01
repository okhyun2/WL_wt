#ifndef APP_METER_STORAGE_H
#define APP_METER_STORAGE_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include "app_error.h"

#define APP_METER_STORAGE_MAGIC                 (0x4D535447u)
#define APP_METER_STORAGE_VERSION               (0x01u)
#define APP_METER_STORAGE_MAX_RECORDS           (72u)
#define APP_METER_STORAGE_META_SLOT_COUNT       (80u)

#define APP_METER_STORAGE_FLAG_VALID            (1u << 0)
#define APP_METER_STORAGE_FLAG_SENT             (1u << 1)
#define APP_METER_STORAGE_FLAG_TIME_VALID       (1u << 2)
#define APP_METER_STORAGE_FLAG_READING_VALID    (1u << 3)
/* [[PlaceholderRecord]] 검침 실패(무응답/파싱오류) 시 치환 레코드임을 표시하는 플래그.
 * 이 플래그가 세팅된 레코드는 meterId/readingScaled/meterBattery 가 sentinel 값이다. */
#define APP_METER_STORAGE_FLAG_READ_FAILED      (1u << 4)

#define APP_METER_STORAGE_STATUS_OVERFLOW       (1u << 7)
#define APP_METER_STORAGE_STATUS_REVERSE_FLOW   (1u << 6)
#define APP_METER_STORAGE_STATUS_LEAK           (1u << 5)
#define APP_METER_STORAGE_STATUS_LOW_BATTERY    (1u << 4)

#define APP_METER_STORAGE_METER_TYPE_DIGITAL_UART   (0x01u)
#define APP_METER_STORAGE_METER_TYPE_SC1XXX         (0x02u)
#define APP_METER_STORAGE_CALIBER_UNKNOWN           (0x0Fu)

/* [[PlaceholderRecord]] 검침 실패 시 채우는 sentinel 값.
 * 서버/관제 프로토콜에서 "측정 불가"를 나타내는 값으로 합의되면 이 값들만 교체하면 된다. */
#define APP_METER_STORAGE_METERID_INVALID       (0xFFFFFFFFu)
#define APP_METER_STORAGE_READING_INVALID       (0xFFFFFFFFu)
#define APP_METER_STORAGE_BATTERY_INVALID        (0xFFu)

#if defined(__GNUC__)
#define APP_METER_STORAGE_PACKED __attribute__((packed))
#else
#define APP_METER_STORAGE_PACKED
#endif

typedef enum
{
    APP_METER_STORAGE_SRC_DIGITAL_UART = 0u,
    APP_METER_STORAGE_SRC_SC1XXX = 1u,
} AppMeterStorageSource_t;

/* [PROD-EXPLICIT 2026-12-01] 39B reserved 를 이름 있는 필드로 전개.
 * 크기(39B)는 유지한다. 같은 바이트를 여러 주체가 각자의 이름으로 쓰고 있어
 * (상호 배타 아님) 뷰로 분리했다.
 *   app      : 리셋 허용 / 단말 20자리 / RSRP 캐시
 *   simGuard : 유심 교체 지문 (marker, len, ICCID ASCII)
 *   nfc      : NFC 진단/리셋 추적 + 적응 통신 정책 캐시
 * 주의: app / simGuard / nfc 는 같은 바이트를 겹쳐 쓴다. */
typedef union APP_METER_STORAGE_PACKED
{
    uint8_t raw[39];

    struct
    {
        uint8_t  resetEnable;      /* [0]  NFC 원격 리셋 허용 */
        uint8_t  devSerial20[10];  /* [1..10] 단말 식별자 20자리 BCD */
        uint8_t  rsrpDbm;          /* [11] QREP 시점 RSRP+128 (0xFF=없음) */
        uint8_t  rsrpDayKey;       /* [12] 저장 날짜 코드 하위 8bit */
        uint8_t  unused[26];       /* [13..38] */
    } app;

    struct
    {
        uint8_t  simMarker;        /* [0]  APP_SIM_GUARD_MARKER */
        uint8_t  simIccidLen;      /* [1]  ICCID 길이 */
        uint8_t  simIccid[20];     /* [2..21] ICCID ASCII */
        uint8_t  unused[17];       /* [22..38] */
    } simGuard;

    struct
    {
        uint8_t  diagProfile;      /* [0]  */
        uint8_t  aliasResetEnable; /* [1]  app.resetEnable 별칭 — 직접 쓰지 말 것 */
        uint8_t  resetTrackValid;  /* [2]  */
        uint8_t  resetTrackReason; /* [3]  */
        uint8_t  commMarker;       /* [4]  */
        uint8_t  commStrongReport; /* [5]  */
        uint8_t  commWeakReport;   /* [6]  */
        uint8_t  commStrongTxMin;  /* [7]  */
        uint8_t  commWeakTxMin;    /* [8]  */
        uint8_t  commStrongMMin;   /* [9]  */
        uint8_t  commWeakMMin;     /* [10] */
        uint8_t  commFlags;        /* [11] */
        uint8_t  unused[27];       /* [12..38] */
    } nfc;
} AppDeviceConfig_t;

/* Bank1 low-level EEPROM I/O */
AppStatus_t App_StorageConfigEepromRead (uint32_t offset, void *p_data, uint32_t sizeBytes);
AppStatus_t App_StorageConfigEepromWrite(uint32_t offset, const void *p_data, uint32_t sizeBytes);

/* 공용 슬롯 헬퍼 (Options 모듈에서도 사용) */
typedef struct
{
    uint32_t regionOffset;
    uint32_t regionSize;
    uint8_t  slotCount;
    uint8_t  payloadSize;
    uint8_t  latestSlotIndex;
    uint16_t latestSeq;
    uint8_t  initialized;
} AppConfigSlotRegion_t;

AppStatus_t App_ConfigSlotInit (AppConfigSlotRegion_t *p_region);
AppStatus_t App_ConfigSlotLoad (AppConfigSlotRegion_t *p_region, void *p_payload, uint8_t *p_found);
AppStatus_t App_ConfigSlotSave (AppConfigSlotRegion_t *p_region, const void *p_payload);
AppStatus_t App_ConfigSlotClear(AppConfigSlotRegion_t *p_region);

/* Device Config API */
void        App_DeviceConfigSetDefaults(AppDeviceConfig_t *p_config);
AppStatus_t App_DeviceConfigInit (void);
AppStatus_t App_DeviceConfigLoad (AppDeviceConfig_t *p_config);
AppStatus_t App_DeviceConfigSave (const AppDeviceConfig_t *p_config);
AppStatus_t App_DeviceConfigClear(void);

/* [SIM-GUARD] 유심(USIM/ICCID) 변경 감지 시 EEPROM 전체 초기화.
 * 부팅 시 ICCID 확보 직후 1회 호출. 반환값:
 *   APP_STATUS_OK               : 변화 없음(또는 최초 기준 기록만 수행)
 *   APP_STATUS_INIT_FAILED      : ICCID 미확보 - 아직 판단 불가(다음 부팅 재시도)
 *   APP_STATUS_NOT_INITIALIZED  : 유심이 바뀌어 EEPROM 을 초기화했다 */
AppStatus_t App_SimIdentityGuardCheck(void);
void        App_DeviceConfigInfo (void);
void App_DeviceConfigDump(const AppDeviceConfig_t *p_config);

/* [DEVCFG-DEVSERIAL20 2026-11-30] 단말 식별자 20자리 BCD 캐시.
 * ICCID(19~20자리) 같은 ASCII 숫자열을 20자리 BCD 10B 로 예약 저장한다.
 * 20자리 미만은 나머지 니블을 0xF 로 채운다. 변경이 없으면 EEPROM write 를 생략한다.
 * options.deviceSerialBcd(5B)는 서버 패킷 규격값(장치코드+USIM serial)이므로 별개다. */
AppStatus_t App_DeviceConfigSetDevSerial20FromAscii(const char *p_asciiDigits);
AppStatus_t App_DeviceConfigGetDevSerial20Ascii(char *p_out, uint16_t outSize);

/* [DEVCFG-RSRP 2026-11-30] QREP 전송 시점의 RSRP 캐시(1일 1회 갱신).
 * 부팅 초반 MCLI 조회에서 모뎀 없이 "마지막 전송 시점의 무선품질"을 보여주기 위함. */
AppStatus_t App_DeviceConfigSetCachedRsrp(int16_t rsrpDbm, uint32_t dayKey);
AppStatus_t App_DeviceConfigGetCachedRsrp(int16_t *p_rsrpDbm, uint32_t *p_dayKey);

#ifdef __cplusplus
}
#endif

#endif /* APP_METER_STORAGE_H */
