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

typedef struct APP_METER_STORAGE_PACKED
{
    uint16_t seq;               // 저장 순번
    uint8_t srcType;            // 0:digital_uart, 1:SC1000/1200
    uint8_t flags;              // bit0:valid, bit1:sent, bit2:time_valid, bit3:reading_valid
    uint8_t ts[6];              // YY/MM/DD/hh/mm/ss
    uint32_t meterId;           // 정규화된 기물번호
    uint32_t readingScaled;     // 공통 스케일 정수값(예: 0.001 단위)
    uint8_t meterStatus;        // 정규화된 공통 상태비트
    uint8_t meterBattery;       // 계량기 배터리 상태/정규화값
    uint8_t meterType;          // 서버 5.4용
    uint8_t caliberDecimal;     // 서버 5.4용 (구경/소수점)
    uint8_t crc8;
    uint8_t reserved;
} AppMeterStorageRecord_t;

typedef struct
{
    uint8_t initialized;
    uint8_t head;
    uint8_t count;
    uint16_t nextSeq;
} AppMeterStorageInfo_t;

AppStatus_t App_StorageDataEepromRead(uint32_t offset, void *p_data, uint32_t sizeBytes);
AppStatus_t App_StorageDataEepromWrite(uint32_t offset, const void *p_data, uint32_t sizeBytes);
void App_MeterStorageInfo(void);
AppStatus_t App_MeterStorageInit(void);
uint8_t App_MeterStorageIsInitialized(void);
AppStatus_t App_MeterStoragePush(const AppMeterStorageRecord_t *p_record);
AppStatus_t App_MeterStoragePeekOldest(AppMeterStorageRecord_t *p_record);
AppStatus_t App_MeterStorageReadAt(uint8_t logicalIndex, AppMeterStorageRecord_t *p_record);
AppStatus_t App_MeterStorageDeleteOldest(uint8_t deleteCount);
AppStatus_t App_MeterStorageMarkOldestSent(uint8_t sentCount);
AppStatus_t App_MeterStorageMarkOldestUnsentSent(uint8_t sentCount);
AppStatus_t App_MeterStorageDeleteOldestSent(uint8_t *p_deletedCount);
/* [MGMT-DELETE-SENT-ONLY 2026-11-27] SENT(전송 완료) 플래그가 붙은 선두 레코드만, 최대
 * maxCount 개까지 삭제한다. service 가 아직 전송하지 않은(unsent) 레코드는 남겨 두어
 * 다음 service wake 가 이어서 보낼 수 있게 한다. 한 패킷에 실린 개수(recordCount)로
 * 상한을 걸어, 스토리지가 패킷 용량보다 많을 때 보내지 않은 레코드까지 지우는 것을 막는다. */
AppStatus_t App_MeterStorageDeleteOldestSentMax(uint8_t maxCount, uint8_t *p_deletedCount);
uint8_t App_MeterStorageCount(void);
AppStatus_t App_MeterStorageClearAll(void);
AppStatus_t App_MeterStorageGetInfo(AppMeterStorageInfo_t *p_info);
void App_MeterStoragePrintRecord(const AppMeterStorageRecord_t *p_record);


/* ================================================================
 *  Device Config (Bank1)
 * ================================================================ */
#define APP_DEVICE_CONFIG_MAGIC         (0x44434647u)   /* 'DCFG' */
#define APP_DEVICE_CONFIG_VERSION       (0x01u)

/* [DEVCFG-FIELDS 2026-11-30] reserved[32] 배치. 구조체 크기(39B)와 슬롯 레이아웃을
 * 바꾸지 않고 필드를 추가하기 위해 reserved 를 이름 붙여 쓴다(마이그레이션 불필요).
 *   1     reset_enable (기존, app_maint_cli.c)
 *   2..11 dev_serial20 : 단말 식별자 20자리 BCD (10B). ICCID 기반.
 *   12    rsrp_dbm     : QREP 전송 시점 RSRP + 128 (0xFF = 없음)
 *   13    rsrp_day_key : 저장한 날짜 코드 하위 8bit */
#define APP_DEVCFG_RESET_ENABLE_IDX    (1u)
#define APP_DEVCFG_DEVSERIAL20_IDX     (2u)
#define APP_DEVCFG_DEVSERIAL20_LEN     (10u)
#define APP_DEVCFG_RSRP_DBM_IDX        (12u)
#define APP_DEVCFG_RSRP_DAY_KEY_IDX    (13u)

//If APP_STORAGE_CONFIG_SLOT_COUNT:4 -> Max 1KByte/4 = 256Byte
typedef struct APP_METER_STORAGE_PACKED
{
    uint8_t  bootCountValid;
    uint32_t bootCount;
    uint8_t  logLevel;
    uint8_t  linkType;          /* 0:LoRa, 1:NB-IoT */
    uint8_t  reserved[32];      /* 향후 확장용 */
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
