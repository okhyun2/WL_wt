#include "app_meter_storage.h"

#include <stddef.h>
#include <string.h>

#include "app_build_config.h"
#include "app_log.h"
#include "app_nbiot.h"            /* [SIM-GUARD] App_NBIoTGetSimIccid / ForceReadSimIccid */
#include "app_meter_server_format.h"  /* [SIM-GUARD] App_MeterServerOptionsClear */

/* [SERVCODE-CFG 2026-12-15] 기본 서비스 코드 길이 검사.
 *  #if 로는 sizeof 를 쓸 수 없으므로(전처리기는 sizeof 를 평가하지 않는다),
 *  파일 스코프 typedef 의 배열 크기로 검사한다. 길이가 APP_DEVCFG_SERVCODE_LEN 과
 *  다르면 -1 이 되어 "size of array is negative" 로 컴파일이 막힌다. */
typedef char app_devcfg_servcode_len_check
    [(sizeof(APP_BC95_PLATFORM_LGU_SERVCODE_STRING) == (APP_DEVCFG_SERVCODE_LEN + 1u)) ? 1 : -1];

typedef struct APP_METER_STORAGE_PACKED
{
    uint32_t magic;
    uint8_t version;
    uint8_t head;
    uint8_t count;
    uint8_t reserved0;
    uint16_t nextSeq;
    uint16_t metaSeq;
    uint16_t crc16;
    uint8_t reserved1[2];
} AppMeterStorageMetaSlot_t;

enum
{
    APP_METER_STORAGE_META_REGION_SIZE = (APP_METER_STORAGE_META_SLOT_COUNT * (uint32_t)sizeof(AppMeterStorageMetaSlot_t)),
    APP_METER_STORAGE_RECORD_REGION_OFFSET = APP_METER_STORAGE_META_REGION_SIZE,
    APP_METER_STORAGE_RECORD_SLOT_SIZE = (uint32_t)sizeof(AppMeterStorageRecord_t),
    APP_METER_STORAGE_RECORD_REGION_SIZE = (APP_METER_STORAGE_MAX_RECORDS * APP_METER_STORAGE_RECORD_SLOT_SIZE)
};

typedef char AppMeterStorageLayoutCheck_t[
    ((APP_METER_STORAGE_RECORD_REGION_OFFSET + APP_METER_STORAGE_RECORD_REGION_SIZE) <= APP_STORAGE_METER_DATA_EEPROM_SIZE_BYTES) ? 1 : -1];

static struct
{
    AppMeterStorageInfo_t info;
    uint16_t metaSeq;
    uint8_t metaSlotIndex;
    /* [BOOT-LOG-DEFER 2026-12-16] App_MeterStorageInit() 은 App_LogInit() 보다 먼저
     * 실행되므로(app_system.c:2408 vs :2462) 이 시점의 APP_LOGW 는 로그 모듈이
     * 'initialized == FALSE' 라 전부 버려진다(App_LogWrite 첫 게이트).
     * 실측: 소거 EEPROM 첫 부팅에서 'meta lost ... fresh start' 와 [[ProvWarn]] 이
     * 함께 사라졌다. 복구/검증 결과를 여기에 남겼다가 로그가 살아난 뒤
     * App_MeterStorageInfo() 에서 1회 출력한다. */
    uint8_t  bootRecover;        /* 0=없음, 1=record 스캔 복구, 2=빈 저장소 */
    uint8_t  bootRecoverCount;   /* 복구된 레코드 수 */
    uint16_t bootRecoverSeq;     /* 복구 기준 최신 seq */
    uint8_t  verifyFailCount;    /* 부팅 후 write-verify 불일치 횟수 */
} g_appMeterStorageContext;

static AppStatus_t App_StorageDataEepromWriteVerified(uint32_t offset, const void *p_data, uint32_t sizeBytes);
static void App_MeterStorageBuildHexText(const uint8_t *p_bytes, uint32_t sizeBytes, char *p_out);

/* [CRC-CHAIN 2026-12-16] 헤더/페이로드를 나눠 이어 계산할 수 있는 형태.
 * 종전에는 header+payload 를 합친 임시 버퍼(268B)를 스택에 두고 한 번에 계산했다.
 * payload 상한이 276 으로 늘어 그 버퍼가 커지므로 체인 방식으로 바꿔 스택을 줄인다. */
static uint16_t App_MeterStorageCrc16CcittUpdate(uint16_t crc, const uint8_t *p_data, uint32_t length)
{
    uint32_t index;
    uint8_t bit;

    for (index = 0u; index < length; index++)
    {
        crc ^= ((uint16_t)p_data[index] << 8);
        for (bit = 0u; bit < 8u; bit++)
        {
            if ((crc & 0x8000u) != 0u)
            {
                crc = (uint16_t)((crc << 1) ^ 0x1021u);
            }
            else
            {
                crc <<= 1;
            }
        }
    }

    return crc;
}

static uint16_t App_MeterStorageCrc16Ccitt(const uint8_t *p_data, uint32_t length)
{
    return App_MeterStorageCrc16CcittUpdate(0xFFFFu, p_data, length);
}

static uint8_t App_MeterStorageCalcRecordCrc8(const AppMeterStorageRecord_t *p_record)
{
    const uint8_t *p_bytes;
    uint8_t crc;
    uint32_t index;

    p_bytes = (const uint8_t *)p_record;
    crc = 0u;
    for (index = 0u; index < (sizeof(AppMeterStorageRecord_t) - 2u); index++)
    {
        crc ^= p_bytes[index];
    }

    return crc;
}

static uint32_t App_MeterStorageGetRecordOffset(uint8_t physicalIndex)
{
    return (APP_METER_STORAGE_RECORD_REGION_OFFSET + ((uint32_t)physicalIndex * APP_METER_STORAGE_RECORD_SLOT_SIZE));
}

static uint8_t App_MeterStorageGetPhysicalIndex(uint8_t logicalIndex)
{
    return (uint8_t)((g_appMeterStorageContext.info.head + logicalIndex) % APP_METER_STORAGE_MAX_RECORDS);
}

static uint8_t App_MeterStorageIsMetaValid(const AppMeterStorageMetaSlot_t *p_slot)
{
    AppMeterStorageMetaSlot_t temp;
    uint16_t crc;

    if (p_slot == NULL)
    {
        return APP_FALSE;
    }

    if ((p_slot->magic != APP_METER_STORAGE_MAGIC) || (p_slot->version != APP_METER_STORAGE_VERSION))
    {
        return APP_FALSE;
    }

    if ((p_slot->head >= APP_METER_STORAGE_MAX_RECORDS) || (p_slot->count > APP_METER_STORAGE_MAX_RECORDS))
    {
        return APP_FALSE;
    }

    temp = *p_slot;
    temp.crc16 = 0u;
    crc = App_MeterStorageCrc16Ccitt((const uint8_t *)&temp, sizeof(temp));
    return (crc == p_slot->crc16) ? APP_TRUE : APP_FALSE;
}

static AppStatus_t App_MeterStorageCommitMeta(void)
{
    AppMeterStorageMetaSlot_t slot;
    uint32_t offset;

    (void)memset(&slot, 0, sizeof(slot));
    slot.magic = APP_METER_STORAGE_MAGIC;
    slot.version = APP_METER_STORAGE_VERSION;
    slot.head = g_appMeterStorageContext.info.head;
    slot.count = g_appMeterStorageContext.info.count;
    slot.nextSeq = g_appMeterStorageContext.info.nextSeq;
    slot.metaSeq = (uint16_t)(g_appMeterStorageContext.metaSeq + 1u);
    slot.crc16 = 0u;
    slot.crc16 = App_MeterStorageCrc16Ccitt((const uint8_t *)&slot, sizeof(slot));

    g_appMeterStorageContext.metaSlotIndex = (uint8_t)((g_appMeterStorageContext.metaSlotIndex + 1u) % APP_METER_STORAGE_META_SLOT_COUNT);
    offset = ((uint32_t)g_appMeterStorageContext.metaSlotIndex) * sizeof(AppMeterStorageMetaSlot_t);

    APP_RETURN_IF_FALSE(App_StorageDataEepromWriteVerified(offset, &slot, sizeof(slot)) == APP_STATUS_OK,
                        APP_STATUS_INIT_FAILED);
    g_appMeterStorageContext.metaSeq = slot.metaSeq;
    return APP_STATUS_OK;
}

/* [MSTOR-RECOVER 2026-12-16] F2: meta 슬롯 전멸 시 record 영역에서 상태 재구성.
 * meta 슬롯을 80 -> 16 으로 줄이면서 'meta 소실 시 record 가 통째로 고아가 되는'
 * 위험이 1728B -> 4032B 로 커졌다. 무효 슬롯만 있으면 종전에는 head=count=0 으로
 * 리셋해 다음 Push 가 head=0 부터 덮어써 이력이 전부 사라졌다. */
static uint8_t App_MeterStorageIsRecordValid(const AppMeterStorageRecord_t *p_record)
{
    if ((p_record->flags & APP_METER_STORAGE_FLAG_VALID) == 0u)
    {
        return APP_FALSE;
    }
    if (App_MeterStorageCalcRecordCrc8(p_record) != p_record->crc8)
    {
        return APP_FALSE;
    }
    /* ts 는 TIME_VALID 가 있을 때만 범위 검사한다. 시각 미확정 레코드(0x00 등)를
     * 무효로 만들면 연속 구간 스캔이 조기에 끊긴다. */
    if ((p_record->flags & APP_METER_STORAGE_FLAG_TIME_VALID) != 0u)
    {
        if ((p_record->ts[1] < 1u) || (p_record->ts[1] > 12u) ||
            (p_record->ts[2] < 1u) || (p_record->ts[2] > 31u) ||
            (p_record->ts[3] > 23u) || (p_record->ts[4] > 59u) || (p_record->ts[5] > 59u))
        {
            return APP_FALSE;
        }
    }
    return APP_TRUE;
}

static AppStatus_t App_MeterStorageRecoverFromRecords(void)
{
    AppMeterStorageRecord_t record;
    uint8_t  found     = APP_FALSE;
    uint8_t  bestIndex = 0u;
    uint16_t bestSeq   = 0u;
    uint16_t scanIndex;
    uint16_t recovered = 0u;
    uint8_t  physical;

    /* 1) 전체 record 를 훑어 '가장 최신 seq' 슬롯을 찾는다(직렬 산술, uint16 랩 안전). */
    for (scanIndex = 0u; scanIndex < (uint16_t)APP_METER_STORAGE_MAX_RECORDS; scanIndex++)
    {
        physical = (uint8_t)scanIndex;
        if (App_StorageDataEepromRead(App_MeterStorageGetRecordOffset(physical),
                                      &record, sizeof(record)) != APP_STATUS_OK)
        {
            continue;
        }
        if (App_MeterStorageIsRecordValid(&record) != APP_TRUE)
        {
            continue;
        }
        if ((found == APP_FALSE) || ((uint16_t)(record.seq - bestSeq) < 0x8000u))
        {
            bestSeq   = record.seq;
            bestIndex = physical;
            found     = APP_TRUE;
        }
    }

    if (found == APP_FALSE)
    {
        g_appMeterStorageContext.bootRecover      = 2u;
        g_appMeterStorageContext.bootRecoverCount = 0u;
        g_appMeterStorageContext.bootRecoverSeq   = 0u;
        /* 부팅 경로에서는 로그 모듈이 아직 초기화 전이라 이 줄은 버려진다.
         * 실제 보고는 App_MeterStorageInfo() 의 지연 출력이 담당한다. */
        APP_LOGW("MSTOR", "meta lost + no valid record -> fresh start");
        g_appMeterStorageContext.info.head    = 0u;
        g_appMeterStorageContext.info.count   = 0u;
        g_appMeterStorageContext.info.nextSeq = 1u;
        g_appMeterStorageContext.metaSeq      = 0u;
        return APP_STATUS_OK;
    }

    /* 2) 최신 슬롯에서 뒤로 한 칸씩 물러나며 seq 가 연속인 구간만 센다.
     *    torn write(CRC8 불일치)나 빈 슬롯을 만나면 거기서 멈춘다. */
    while (recovered < (uint16_t)APP_METER_STORAGE_MAX_RECORDS)
    {
        physical = (uint8_t)(((uint16_t)bestIndex +
                              (uint16_t)APP_METER_STORAGE_MAX_RECORDS - recovered) %
                             (uint16_t)APP_METER_STORAGE_MAX_RECORDS);
        if (App_StorageDataEepromRead(App_MeterStorageGetRecordOffset(physical),
                                      &record, sizeof(record)) != APP_STATUS_OK)
        {
            break;
        }
        if (App_MeterStorageIsRecordValid(&record) != APP_TRUE)
        {
            break;
        }
        if (record.seq != (uint16_t)(bestSeq - recovered))
        {
            break;
        }
        recovered++;
    }

    g_appMeterStorageContext.info.head =
        (uint8_t)(((uint16_t)bestIndex + 1u) % (uint16_t)APP_METER_STORAGE_MAX_RECORDS);
    g_appMeterStorageContext.info.count   = (uint8_t)recovered;
    g_appMeterStorageContext.info.nextSeq = (uint16_t)(bestSeq + 1u);
    g_appMeterStorageContext.metaSeq      = 0u;

    g_appMeterStorageContext.bootRecover      = 1u;
    g_appMeterStorageContext.bootRecoverCount = (uint8_t)recovered;
    g_appMeterStorageContext.bootRecoverSeq   = bestSeq;

    /* 부팅 경로에서는 로그 모듈이 아직 초기화 전이라 이 줄은 버려진다.
     * 실제 보고는 App_MeterStorageInfo() 의 지연 출력이 담당한다. */
    APP_LOGW("MSTOR", "meta lost -> recovered count=%u/%u head=%u nextSeq=%u (best idx=%u seq=%u)",
             (unsigned int)recovered, (unsigned int)APP_METER_STORAGE_MAX_RECORDS,
             (unsigned int)g_appMeterStorageContext.info.head,
             (unsigned int)g_appMeterStorageContext.info.nextSeq,
             (unsigned int)bestIndex, (unsigned int)bestSeq);

    /* 3) 복구 결과를 새 meta 슬롯에 1회 기록해 정상 상태로 되돌린다. */
    return App_MeterStorageCommitMeta();
}

static AppStatus_t App_MeterStorageLoadLatestMeta(void)
{
    AppMeterStorageMetaSlot_t slot;
    AppMeterStorageMetaSlot_t bestSlot;
    uint8_t found;
    uint32_t slotIndex;
    uint32_t offset;

    found = APP_FALSE;
    (void)memset(&bestSlot, 0, sizeof(bestSlot));

    for (slotIndex = 0u; slotIndex < APP_METER_STORAGE_META_SLOT_COUNT; slotIndex++)
    {
        offset = slotIndex * sizeof(AppMeterStorageMetaSlot_t);
        if (App_StorageDataEepromRead(offset, &slot, sizeof(slot)) != APP_STATUS_OK)
        {
            continue;
        }

        if (App_MeterStorageIsMetaValid(&slot) != APP_TRUE)
        {
            continue;
        }

        //이미 찾은 최신 슬롯(bestSlot)과 새로 읽은 슬롯(slot)의 시퀀스 번호를 비교하여, 새로 읽은 슬롯이 더 최신 데이터인지를 판별
        if ((found == APP_FALSE) || ((uint16_t)(slot.metaSeq - bestSlot.metaSeq) < 0x8000u))
        {
            bestSlot = slot;
            g_appMeterStorageContext.metaSlotIndex = (uint8_t)slotIndex;
            found = APP_TRUE;
        }
    }

    if (found == APP_FALSE)
    {
        /* [MSTOR-RECOVER] 무효 meta 만 있으면 record 영역에서 재구성한다. */
        return App_MeterStorageRecoverFromRecords();
    }

    g_appMeterStorageContext.info.head = bestSlot.head;
    g_appMeterStorageContext.info.count = bestSlot.count;
    g_appMeterStorageContext.info.nextSeq = bestSlot.nextSeq;
    g_appMeterStorageContext.metaSeq = bestSlot.metaSeq;
    return APP_STATUS_OK;
}

/* [REC-RAW 2026-12-16] 읽기 전에 목적지 버퍼를 센티널로 채우고, 읽은 뒤 남은
 * 센티널 개수를 센다. 배경: 실기 로그에서 저장 성공(write-verify OK) 직후의 최신
 * 슬롯이 CRC 불일치로 읽히고, 그 24B 가 직전 로그 문자열과 일치했다. 두 가설을
 * 가르는 계측이다.
 *   stale != 0 -> 읽기가 버퍼를 채우지 않았다(H1). 이 경우 MarkSent 계열이
 *                 스택 잔여물을 그대로 EEPROM 에 되쓰는 경로가 생긴다.
 *   stale == 0 -> EEPROM 실물이 그 내용이다(H2, 레코드 영역 오염).
 * 0xA5 는 정상 레코드(seq/flags/ts/CRC)에 우연히 24바이트 전부 나올 수 없다.
 * 반환값과 동작은 종전과 동일하다 - 관측만 추가했다. */
#define APP_METER_STORAGE_READ_SENTINEL     (0xA5u)

static AppStatus_t App_MeterStorageReadPhysical(uint8_t physicalIndex, AppMeterStorageRecord_t *p_record)
{
    AppStatus_t status;
    const uint8_t *p_bytes;
    uint32_t stale = 0u;
    uint32_t offset;
    uint32_t index;

    APP_RETURN_IF_FALSE(p_record != NULL, APP_STATUS_INVALID_PARAM);

    (void)memset(p_record, APP_METER_STORAGE_READ_SENTINEL, sizeof(*p_record));
    status = App_StorageDataEepromRead(App_MeterStorageGetRecordOffset(physicalIndex), p_record, sizeof(*p_record));

    p_bytes = (const uint8_t *)p_record;
    for (index = 0u; index < (uint32_t)sizeof(*p_record); index++)
    {
        if (p_bytes[index] == (uint8_t)APP_METER_STORAGE_READ_SENTINEL)
        {
            stale++;
        }
    }
    /* [STALE-EXACT 2026-12-17] 판정을 '센티널이 하나라도 남았는가'에서
     * '버퍼가 통째로 미충전인가'로 바꾼다. H1(읽기 미실행)은 24B 전부가
     * 센티널이므로 stale == sizeof(*p_record) 이고, 정상 레코드에서 필드 값이
     * 우연히 0xA5 인 경우는 stale 이 1~2 에 그친다. 실기 379건 전수 확인 결과
     * 0xA5 는 seq 하위 바이트(offset 0)에서만 나왔고 seq 256마다 1회 꼴로
     * 재발하므로, 종전 조건은 주기적 오탐을 만들었다(seq=165 가 그 예). */
    if ((status == APP_STATUS_OK) && (stale == (uint32_t)sizeof(*p_record)))
    {
        offset = App_MeterStorageGetRecordOffset(physicalIndex);
        APP_LOGW("MSTOR", "ReadPhysical stale: phys=%u off=%lu addr=0x%08lX size=%u stale=%lu (buffer untouched)",
                 (unsigned int)physicalIndex,
                 (unsigned long)offset,
                 (unsigned long)(DATA_EEPROM_BASE + APP_STORAGE_METER_DATA_EEPROM_OFFSET_BYTES + offset),
                 (unsigned int)sizeof(*p_record),
                 (unsigned long)stale);
    }
    else if ((status == APP_STATUS_OK) && (stale != 0u))
    {
        /* 부분 일치는 정상 레코드의 우연한 필드값이다. 동작에는 영향이 없으므로
         * 현장 로그를 오염시키지 않도록 DEBUG 로만 남긴다. */
        offset = App_MeterStorageGetRecordOffset(physicalIndex);
        APP_LOGD("MSTOR", "ReadPhysical sentinel byte hit (benign): phys=%u off=%lu hits=%lu",
                 (unsigned int)physicalIndex,
                 (unsigned long)offset,
                 (unsigned long)stale);
    }

    return status;
}

/* [REC-WTAG 2026-12-16] 레코드 쓰기는 push / mark / markold 세 경로뿐이다.
 * 실기에서 slot 2 가 로그 문자열 24B 로 덮여 있었고(0188 로 EEPROM 실물임을 확인),
 * 어느 경로가 그 내용을 썼는지 알 수 없었다. 쓰기 직전 내용을 태그와 함께 남긴다.
 * 쓰기 횟수와 동작은 종전과 완전히 동일하다 - 관측만 추가했다. */
static AppStatus_t App_MeterStorageWritePhysical(uint8_t physicalIndex,
                                                 const AppMeterStorageRecord_t *p_record,
                                                 const char *p_tag)
{
    char text[((uint32_t)sizeof(AppMeterStorageRecord_t) * 2u) + 1u];
    uint8_t crcCalc;

    APP_RETURN_IF_FALSE(p_record != NULL, APP_STATUS_INVALID_PARAM);

    crcCalc = App_MeterStorageCalcRecordCrc8(p_record);
    App_MeterStorageBuildHexText((const uint8_t *)p_record, (uint32_t)sizeof(*p_record), text);
    /* [EEPROM-WORD 2026-12-17] w/b/s 는 부팅 후 누적 program 계측 (w=WORD, b=BYTE, s=skip).
     *  레코드 1건이 24B 이므로 WORD 화가 정상이면 w 가 6씩 증가하고 b 는 늘지 않는다. */
    APP_LOGD("MSTOR", "WritePhysical: tag=%s phys=%u seq=%u fl=0x%02X crc=0x%02X calc=0x%02X hex=%s w=%lu b=%lu s=%lu",
             (p_tag != NULL) ? p_tag : "?",
             (unsigned int)physicalIndex,
             (unsigned int)p_record->seq,
             (unsigned int)p_record->flags,
             (unsigned int)p_record->crc8,
             (unsigned int)crcCalc,
             text,
             (unsigned long)App_StorageEepromGetWordOps(),
             (unsigned long)App_StorageEepromGetByteOps(),
             (unsigned long)App_StorageEepromGetSkipOps());

    /* VALID 비트가 없거나 CRC8 이 맞지 않는 내용을 굳히려는 경우.
     * MarkSent 계열은 읽은 레코드를 CRC 재계산 후 되쓰므로, 이미 깨진 슬롯을
     * '정상 CRC 를 가진 쓰레기'로 승격시킬 수 있다. 그 순간을 잡는다. */
    if (((p_record->flags & APP_METER_STORAGE_FLAG_VALID) == 0u) || (crcCalc != p_record->crc8))
    {
        APP_LOGW("MSTOR", "WritePhysical INCONSISTENT tag=%s phys=%u fl=0x%02X crc=0x%02X calc=0x%02X",
                 (p_tag != NULL) ? p_tag : "?",
                 (unsigned int)physicalIndex,
                 (unsigned int)p_record->flags,
                 (unsigned int)p_record->crc8,
                 (unsigned int)crcCalc);
    }

    return App_StorageDataEepromWrite(App_MeterStorageGetRecordOffset(physicalIndex), p_record, sizeof(*p_record));
}

AppStatus_t App_StorageDataEepromRead(uint32_t offset, void *p_data, uint32_t sizeBytes)
{
#ifdef SUPPORT_EEPROM
    uint32_t address;

    APP_RETURN_IF_FALSE(p_data != NULL, APP_STATUS_INVALID_PARAM);
    APP_RETURN_IF_FALSE((offset + sizeBytes) >= offset, APP_STATUS_INVALID_PARAM);
    APP_RETURN_IF_FALSE((offset + sizeBytes) <= APP_STORAGE_METER_DATA_EEPROM_SIZE_BYTES, APP_STATUS_INVALID_PARAM);

    address = DATA_EEPROM_BASE + APP_STORAGE_METER_DATA_EEPROM_OFFSET_BYTES + offset;
    (void)memcpy(p_data, (const void *)address, sizeBytes);
    return APP_STATUS_OK;
#else
    (void)offset;
    (void)p_data;
    (void)sizeBytes;
    return APP_STATUS_NOT_INITIALIZED;
#endif
}

/* [EEPROM-WORD 2026-12-17] EEPROM program 누적 계측 (진단용).
 *  - w=WORD program 횟수, b=BYTE program 횟수, s=기존 값과 같아 건너뛴 칸 수.
 *  - Program() 반환값만 보면 "쓸 게 없어서 안 쓴 것"과 "쓰기가 사라진 것"이 구분되지 않는다.
 *    WritePhysical 로그에 함께 실어 EEPROM 실제 갱신량을 추적한다. */
static uint32_t s_eepromWordOps;
static uint32_t s_eepromByteOps;
static uint32_t s_eepromSkipOps;

uint32_t App_StorageEepromGetWordOps(void)  { return s_eepromWordOps; }
uint32_t App_StorageEepromGetByteOps(void)  { return s_eepromByteOps; }
uint32_t App_StorageEepromGetSkipOps(void)  { return s_eepromSkipOps; }

AppStatus_t App_StorageDataEepromWrite(uint32_t offset, const void *p_data, uint32_t sizeBytes)
{
#ifdef SUPPORT_EEPROM
    const uint8_t *p_bytes;
    uint32_t address;
    uint32_t index;
    uint32_t addr;
    uint32_t word;
    uint32_t step;
    uint8_t  unlocked = APP_FALSE;
    HAL_StatusTypeDef hal;
 
    APP_RETURN_IF_FALSE(p_data != NULL, APP_STATUS_INVALID_PARAM);
    APP_RETURN_IF_FALSE((offset + sizeBytes) >= offset, APP_STATUS_INVALID_PARAM);
    APP_RETURN_IF_FALSE((offset + sizeBytes) <= APP_STORAGE_METER_DATA_EEPROM_SIZE_BYTES, APP_STATUS_INVALID_PARAM);

    p_bytes = (const uint8_t *)p_data;
    address = DATA_EEPROM_BASE + APP_STORAGE_METER_DATA_EEPROM_OFFSET_BYTES + offset;

    /* [EEPROM-WORD 2026-12-17] 바이트 단위 프로그램(1회 약 3.2ms) -> 4B 정렬 구간은 WORD 단위,
     *  기존 값과 같으면 건너뛴다(쓰기 시간/전류/내구 절감). 정렬되지 않은 앞뒤 자투리만 BYTE.
     *  쓸 칸이 하나도 없으면 Unlock/Lock 자체를 생략한다.
     *  L0 data EEPROM 은 쓰기 시 자동 소거되므로 별도 erase 불필요(종전과 동일).
     *
     *  !! 정렬 조건((addr & 3u) == 0u)을 제거하지 말 것 !!
     *  Cortex-M0+ 는 비정렬 32bit 접근에서 UsageFault(HardFault)를 낸다. HAL 의
     *  IS_FLASH_DATA_ADDRESS() 는 주소 범위만 검사하고 정렬은 보지 않으므로
     *  (stm32l0xx_hal_flash_ex.h), 이 조건이 유일한 방어선이다. */
    index = 0u;
    while (index < sizeBytes)
    {
        addr = address + index;

        if (((addr & 3u) == 0u) && ((sizeBytes - index) >= 4u))
        {
            (void)memcpy(&word, &p_bytes[index], 4u);
            step = 4u;
            if (*(volatile const uint32_t *)addr == word)
            {
                s_eepromSkipOps += 4u;
                index += step;
                continue;
            }
        }
        else
        {
            word = (uint32_t)p_bytes[index];
            step = 1u;
            if (*(volatile const uint8_t *)addr == (uint8_t)word)
            {
                s_eepromSkipOps++;
                index += step;
                continue;
            }
        }

        if (unlocked != APP_TRUE)
        {
            APP_RETURN_IF_HAL_ERROR(HAL_FLASHEx_DATAEEPROM_Unlock(), APP_STATUS_INIT_FAILED);
            unlocked = APP_TRUE;
        }

        hal = HAL_FLASHEx_DATAEEPROM_Program((step == 4u) ? FLASH_TYPEPROGRAMDATA_WORD
                                                          : FLASH_TYPEPROGRAMDATA_BYTE,
                                             addr, word);
        if (hal != HAL_OK)
        {
            (void)HAL_FLASHEx_DATAEEPROM_Lock();
            App_ErrorRecord(APP_STATUS_INIT_FAILED, __FILE__, __LINE__);
            return APP_STATUS_INIT_FAILED;
        }
        if (step == 4u) { s_eepromWordOps++; } else { s_eepromByteOps++; }
        index += step;
    }
    if (unlocked == APP_TRUE)
    {
        APP_RETURN_IF_HAL_ERROR(HAL_FLASHEx_DATAEEPROM_Lock(), APP_STATUS_INIT_FAILED);
    }
    return APP_STATUS_OK;
#else
    (void)offset;
    (void)p_data;
    (void)sizeBytes;
    return APP_STATUS_NOT_INITIALIZED;
#endif
}

void App_MeterStorageInfo(void)
{
    APP_LOGI("STOR", "EEPROM meter map: address:0x%08lx, size:%lubyte",
             DATA_EEPROM_BASE + APP_STORAGE_METER_DATA_EEPROM_OFFSET_BYTES,
             APP_STORAGE_METER_DATA_EEPROM_SIZE_BYTES);
    APP_LOGI("STOR", "  meta: address:0x%08lx, size:%lubyte, slot(count:%d, size:%lubyte)",
             DATA_EEPROM_BASE + APP_STORAGE_METER_DATA_EEPROM_OFFSET_BYTES,
             APP_METER_STORAGE_META_REGION_SIZE,
             APP_METER_STORAGE_META_SLOT_COUNT,
             (uint32_t)sizeof(AppMeterStorageMetaSlot_t));

    APP_LOGI("STOR", "  record: address:0x%08lx, size:%lubyte, slot(count:%d, size:%lubyte)",
             DATA_EEPROM_BASE + APP_STORAGE_METER_DATA_EEPROM_OFFSET_BYTES + APP_METER_STORAGE_RECORD_REGION_OFFSET,
             APP_METER_STORAGE_RECORD_REGION_SIZE,
             APP_METER_STORAGE_MAX_RECORDS,
             APP_METER_STORAGE_RECORD_SLOT_SIZE);

    /* [REC-WTAG 2026-12-16] 부팅 시 레코드 슬롯 전수를 훑어 CRC 가 깨진 슬롯을
     * 남긴다. 손상이 한 건인지 번지는지, 어느 phys 인지 매 부팅 비교하기 위한 것.
     * 읽기는 EEPROM 내구에 영향이 없고 168슬롯 4KB memcpy 수준이다. 최대 8건만
     * 전문을 찍고 나머지는 개수로 요약한다. */
    {
        AppMeterStorageRecord_t scanRec;
        char scanText[((uint32_t)sizeof(AppMeterStorageRecord_t) * 2u) + 1u];
        uint32_t badTotal = 0u;
        uint32_t badLogged = 0u;
        uint8_t scanIdx;

        for (scanIdx = 0u; scanIdx < g_appMeterStorageContext.info.count; scanIdx++)
        {
            uint8_t phys = (uint8_t)((g_appMeterStorageContext.info.head + scanIdx) %
                                     APP_METER_STORAGE_MAX_RECORDS);
            if (App_StorageDataEepromRead(App_MeterStorageGetRecordOffset(phys), &scanRec,
                                          sizeof(scanRec)) != APP_STATUS_OK)
            {
                break;
            }
            if (((scanRec.flags & APP_METER_STORAGE_FLAG_VALID) != 0u) &&
                (App_MeterStorageCalcRecordCrc8(&scanRec) == scanRec.crc8))
            {
                continue;
            }
            badTotal++;
            if (badLogged < 8u)
            {
                badLogged++;
                App_MeterStorageBuildHexText((const uint8_t *)&scanRec,
                                             (uint32_t)sizeof(scanRec), scanText);
                APP_LOGW("STOR", "  boot rec bad: idx=%u phys=%u seq=%u fl=0x%02X crc=0x%02X hex=%s",
                         (unsigned int)scanIdx, (unsigned int)phys,
                         (unsigned int)scanRec.seq, (unsigned int)scanRec.flags,
                         (unsigned int)scanRec.crc8, scanText);
            }
        }
        if (badTotal != 0u)
        {
            APP_LOGW("STOR", "  boot rec scan: %lu bad / %u (logged %lu)",
                     (unsigned long)badTotal,
                     (unsigned int)g_appMeterStorageContext.info.count,
                     (unsigned long)badLogged);
        }
    }

    /* [REC-RAW 2026-12-16] TU 간 패킹/정렬 불일치 여부를 부팅 1회 확인한다.
     * 24B 가 아니거나 crc8 이 offset 22 가 아니면 레이아웃이 어긋난 빌드다. */
    APP_LOGI("STOR", "  layout: sizeof(rec)=%u off(seq)=%u off(flags)=%u off(ts)=%u off(crc8)=%u",
             (unsigned int)sizeof(AppMeterStorageRecord_t),
             (unsigned int)offsetof(AppMeterStorageRecord_t, seq),
             (unsigned int)offsetof(AppMeterStorageRecord_t, flags),
             (unsigned int)offsetof(AppMeterStorageRecord_t, ts),
             (unsigned int)offsetof(AppMeterStorageRecord_t, crc8));

    /* [BOOT-LOG-DEFER] 부팅 초반(로그 초기화 전)에 발생한 복구/검증 결과를 여기서 보고.
     * 정상 부팅(둘 다 0)에서는 아무것도 출력하지 않는다. */
    if (g_appMeterStorageContext.bootRecover != 0u)
    {
        APP_LOGW("STOR", "boot recovery: %s recovered=%u lastSeq=%u",
                 (g_appMeterStorageContext.bootRecover == 2u) ? "empty(fresh-start)" : "record-scan",
                 (unsigned int)g_appMeterStorageContext.bootRecoverCount,
                 (unsigned int)g_appMeterStorageContext.bootRecoverSeq);
    }
    if (g_appMeterStorageContext.verifyFailCount != 0u)
    {
        APP_LOGW("STOR", "boot write-verify: %u mismatch(es) before log ready",
                 (unsigned int)g_appMeterStorageContext.verifyFailCount);
    }
}

AppStatus_t App_MeterStorageInit(void)
{
    (void)memset(&g_appMeterStorageContext, 0, sizeof(g_appMeterStorageContext));
    APP_RETURN_IF_FALSE(App_MeterStorageLoadLatestMeta() == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    g_appMeterStorageContext.info.initialized = APP_TRUE;

    if (g_appMeterStorageContext.metaSeq == 0u)
    {
        APP_RETURN_IF_FALSE(App_MeterStorageCommitMeta() == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    }

    return APP_STATUS_OK;
}

uint8_t App_MeterStorageIsInitialized(void)
{
    return g_appMeterStorageContext.info.initialized;
}

AppStatus_t App_MeterStoragePush(const AppMeterStorageRecord_t *p_record)
{
    AppMeterStorageRecord_t temp;
    uint8_t writeIndex;

    APP_LOGD("MSTOR", "Record current saved count=%u/%u(%s)", App_MeterStorageCount(), APP_METER_STORAGE_MAX_RECORDS,
        (App_MeterStorageCount() == APP_METER_STORAGE_MAX_RECORDS) ? "rolling":"static");

    if (App_MeterStorageIsInitialized() != APP_TRUE)
    {
        APP_RETURN_IF_FALSE(App_MeterStorageInit() == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    }

    APP_RETURN_IF_FALSE(p_record != NULL, APP_STATUS_INVALID_PARAM);

#if (APP_METER_STORAGE_REQUIRE_TIME_VALID != 0)
    /* [MSTOR-TIMEVALID 2026-12-14] 시각이 확정되지 않은 레코드는 저장하지 않는다.
     * 배경: 부팅 1차 실측([[MeterProbeFront]])이 망 동기(TimeSync) 이전에 실행되므로
     * eRTC 가 DEFAULT(2026-01-01) 인 상태에서 저장이 일어난다. flags 에 TIME_VALID 가
     * 없어 서버에서 걸러지더라도 기기 이력에는 2026-01-01 데이터가 누적된다.
     * 실측값 자체는 버리지 않는다 - 전송 경로가 App_MeterRestampRecord() 로 시각을
     * 재기록한 뒤 보내므로 서버 수신 데이터는 정상이다. */
    if ((p_record->flags & APP_METER_STORAGE_FLAG_TIME_VALID) == 0u)
    {
#if (APP_METER_STORAGE_TIMEVALID_EXEMPT_READ_FAILED != 0)
        if ((p_record->flags & APP_METER_STORAGE_FLAG_READ_FAILED) != 0u)
        {
            APP_LOGW("MSTOR", "store read-failed record WITHOUT TIME_VALID (exempt on)");
        }
        else
#endif
        {
            APP_LOGW("MSTOR", "skip store: no TIME_VALID src=%u meterType=%u ts=%02u/%02u/%02u %02u:%02u:%02u flags=0x%02X",
                     (unsigned int)p_record->srcType,
                     (unsigned int)p_record->meterType,
                     (unsigned int)p_record->ts[0], (unsigned int)p_record->ts[1], (unsigned int)p_record->ts[2],
                     (unsigned int)p_record->ts[3], (unsigned int)p_record->ts[4], (unsigned int)p_record->ts[5],
                     (unsigned int)p_record->flags);
            return APP_STATUS_OK;
        }
    }
#endif

    temp = *p_record;
    temp.flags |= APP_METER_STORAGE_FLAG_VALID;
    temp.seq = g_appMeterStorageContext.info.nextSeq;
    temp.crc8 = 0u;
    temp.crc8 = App_MeterStorageCalcRecordCrc8(&temp);

    if (g_appMeterStorageContext.info.count < APP_METER_STORAGE_MAX_RECORDS)
    {
        writeIndex = App_MeterStorageGetPhysicalIndex(g_appMeterStorageContext.info.count);
        APP_RETURN_IF_FALSE(App_MeterStorageWritePhysical(writeIndex, &temp, "push") == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
        g_appMeterStorageContext.info.count++;
    }
    else
    {
        writeIndex = g_appMeterStorageContext.info.head;
        APP_RETURN_IF_FALSE(App_MeterStorageWritePhysical(writeIndex, &temp, "push") == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
        g_appMeterStorageContext.info.head = (uint8_t)((g_appMeterStorageContext.info.head + 1u) % APP_METER_STORAGE_MAX_RECORDS);
    }

    g_appMeterStorageContext.info.nextSeq++;
    APP_RETURN_IF_FALSE(App_MeterStorageCommitMeta() == APP_STATUS_OK, APP_STATUS_INIT_FAILED);

    /* [REC-SEQ 2026-12-16] Push 성공 후 '저장된' 값을 남긴다. 종전 로그는 Push 이전
     * 원본(app_meter.c 의 덤프)만 찍혀 항상 seq=0 / valid=0 이었고, 실제 저장 seq 와
     * nextSeq 증가, 그리고 옵션 무변경 skip(0186) 효과를 로그로 볼 수 없었다. */
    APP_LOGI("MSTOR", "Record save count=%u/%u(%s) idx=%u seq=%u fl=0x%02X crc=0x%02X head=%u nextSeq=%u",
        App_MeterStorageCount(), APP_METER_STORAGE_MAX_RECORDS,
        (App_MeterStorageCount() == APP_METER_STORAGE_MAX_RECORDS) ? "rolling":"static",
        (unsigned int)writeIndex, (unsigned int)temp.seq, (unsigned int)temp.flags,
        (unsigned int)temp.crc8, (unsigned int)g_appMeterStorageContext.info.head,
        (unsigned int)g_appMeterStorageContext.info.nextSeq);
 
    return APP_STATUS_OK;
}

AppStatus_t App_MeterStoragePeekOldest(AppMeterStorageRecord_t *p_record)
{
    if (App_MeterStorageIsInitialized() != APP_TRUE)
    {
        APP_RETURN_IF_FALSE(App_MeterStorageInit() == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    }

    APP_RETURN_IF_FALSE(g_appMeterStorageContext.info.count != 0u, APP_STATUS_NOT_INITIALIZED);
    return App_MeterStorageReadPhysical(g_appMeterStorageContext.info.head, p_record);
}

/* [REC-RAW 2026-12-16] 24B 를 16진 48자로 붙여 한 줄에 남긴다.
 * APP_LOG_BUFFER_SIZE(192) 안에 모듈/태그까지 포함해 들어간다. */
static void App_MeterStorageBuildHexText(const uint8_t *p_bytes, uint32_t sizeBytes, char *p_out)
{
    static const char kHexDigits[] = "0123456789ABCDEF";
    uint32_t cursor = 0u;
    uint32_t index;

    if (p_out == NULL)
    {
        return;
    }
    p_out[0] = '\0';
    if ((p_bytes == NULL) || (sizeBytes > (uint32_t)sizeof(AppMeterStorageRecord_t)))
    {
        return;
    }
    for (index = 0u; index < sizeBytes; index++)
    {
        p_out[cursor++] = kHexDigits[(p_bytes[index] >> 4) & 0x0Fu];
        p_out[cursor++] = kHexDigits[p_bytes[index] & 0x0Fu];
    }
    p_out[cursor] = '\0';
}

static void App_MeterStorageLogRawHex(const char *p_tag, const uint8_t *p_bytes, uint32_t sizeBytes)
{
    char text[((uint32_t)sizeof(AppMeterStorageRecord_t) * 2u) + 1u];
 
    App_MeterStorageBuildHexText(p_bytes, sizeBytes, text);
    APP_LOGW("MSTOR", "%s: %s", p_tag, text);
}

static void App_MeterStorageLogReadAtRaw(uint8_t logicalIndex, uint8_t physicalIndex,
                                         const AppMeterStorageRecord_t *p_record)
{
    uint8_t rawA[sizeof(AppMeterStorageRecord_t)];
    uint8_t rawB[sizeof(AppMeterStorageRecord_t)];
    const uint8_t *p_bytes = (const uint8_t *)p_record;
    uint32_t offset = App_MeterStorageGetRecordOffset(physicalIndex);
    uint32_t stale = 0u;
    uint32_t index;
    AppStatus_t statusA;
    AppStatus_t statusB;

    for (index = 0u; index < (uint32_t)sizeof(*p_record); index++)
    {
        if (p_bytes[index] == (uint8_t)APP_METER_STORAGE_READ_SENTINEL)
        {
            stale++;
        }
    }

    APP_LOGW("MSTOR", "ReadAt diag: idx=%u phys=%u off=%lu addr=0x%08lX size=%u stale=%lu",
             (unsigned int)logicalIndex,
             (unsigned int)physicalIndex,
             (unsigned long)offset,
             (unsigned long)(DATA_EEPROM_BASE + APP_STORAGE_METER_DATA_EEPROM_OFFSET_BYTES + offset),
             (unsigned int)sizeof(*p_record),
             (unsigned long)stale);

    (void)memset(rawA, 0x00, sizeof(rawA));
    (void)memset(rawB, 0x00, sizeof(rawB));
    statusA = App_StorageDataEepromRead(offset, rawA, sizeof(rawA));
    statusB = App_StorageDataEepromRead(offset, rawB, sizeof(rawB));

    App_MeterStorageLogRawHex("ReadAt rawA", rawA, (uint32_t)sizeof(rawA));
    App_MeterStorageLogRawHex("ReadAt rawB", rawB, (uint32_t)sizeof(rawB));
    APP_LOGW("MSTOR", "ReadAt raw: stA=%d stB=%d %s recbuf%s",
             (int)statusA, (int)statusB,
             (memcmp(rawA, rawB, sizeof(rawA)) == 0) ? "A==B(EEPROM 동일)" : "A!=B(읽기경로)",
             (memcmp(rawA, p_bytes, sizeof(rawA)) == 0) ? "=rawA" : "!=rawA");
}

AppStatus_t App_MeterStorageReadAt(uint8_t logicalIndex, AppMeterStorageRecord_t *p_record)
{
    uint8_t physicalIndex;

    if (App_MeterStorageIsInitialized() != APP_TRUE)
    {
        APP_RETURN_IF_FALSE(App_MeterStorageInit() == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    }

    APP_RETURN_IF_FALSE(p_record != NULL, APP_STATUS_INVALID_PARAM);

    /* [NFC-DIAG 2026-12-16] 실패 사유를 남긴다. 실기 로그에서 NFC 스냅샷이
     * last-good 캐시로 대체되는데(= 이 함수 실패) 사유를 알 수 없었다.
     * 반환값은 종전과 완전히 동일하다 - 분기만 나눴다. */
    if (logicalIndex >= g_appMeterStorageContext.info.count)
    {
        APP_LOGW("MSTOR", "ReadAt range: idx=%u count=%u head=%u",
                 (unsigned int)logicalIndex,
                 (unsigned int)g_appMeterStorageContext.info.count,
                 (unsigned int)g_appMeterStorageContext.info.head);
        return APP_STATUS_INVALID_PARAM;
    }
 
    physicalIndex = App_MeterStorageGetPhysicalIndex(logicalIndex);
    {
        AppStatus_t readStatus = App_MeterStorageReadPhysical(physicalIndex, p_record);
        if (readStatus != APP_STATUS_OK)
        {
            APP_LOGW("MSTOR", "ReadAt eeprom fail: idx=%u phys=%u st=%d count=%u",
                     (unsigned int)logicalIndex, (unsigned int)physicalIndex,
                     (int)readStatus, (unsigned int)g_appMeterStorageContext.info.count);
            return APP_STATUS_INIT_FAILED;
        }
    }

    {
        uint8_t crcCalc = App_MeterStorageCalcRecordCrc8(p_record);
        if (p_record->crc8 != crcCalc)
        {
            APP_LOGW("MSTOR", "ReadAt crc: idx=%u phys=%u got=0x%02X calc=0x%02X seq=%u fl=0x%02X ts=%02u/%02u/%02u %02u:%02u:%02u",
                     (unsigned int)logicalIndex, (unsigned int)physicalIndex,
                     (unsigned int)p_record->crc8, (unsigned int)crcCalc,
                     (unsigned int)p_record->seq, (unsigned int)p_record->flags,
                     (unsigned int)p_record->ts[0], (unsigned int)p_record->ts[1],
                     (unsigned int)p_record->ts[2], (unsigned int)p_record->ts[3],
                     (unsigned int)p_record->ts[4], (unsigned int)p_record->ts[5]);
            /* [REC-RAW 2026-12-16] CRC 불일치 시 같은 슬롯을 원시 버퍼로 2회 더
             * 읽어 비교한다. 두 번이 다르면 EEPROM 이 아니라 읽기 경로/캐시 문제이고,
             * 두 번이 같으면서 p_record 와 다르면 첫 읽기가 실패한 것이다. */
            App_MeterStorageLogReadAtRaw(logicalIndex, physicalIndex, p_record);
            return APP_STATUS_INIT_FAILED;
        }
    }

    return APP_STATUS_OK;
}

AppStatus_t App_MeterStorageDeleteOldest(uint8_t deleteCount)
{
    if (App_MeterStorageIsInitialized() != APP_TRUE)
    {
        APP_RETURN_IF_FALSE(App_MeterStorageInit() == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    }

    APP_RETURN_IF_FALSE(deleteCount != 0u, APP_STATUS_INVALID_PARAM);

    if (deleteCount >= g_appMeterStorageContext.info.count)
    {
        g_appMeterStorageContext.info.head = 0u;
        g_appMeterStorageContext.info.count = 0u;
    }
    else
    {
        g_appMeterStorageContext.info.head = (uint8_t)((g_appMeterStorageContext.info.head + deleteCount) % APP_METER_STORAGE_MAX_RECORDS);
        g_appMeterStorageContext.info.count = (uint8_t)(g_appMeterStorageContext.info.count - deleteCount);
    }

    APP_RETURN_IF_FALSE(App_MeterStorageCommitMeta() == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    return APP_STATUS_OK;
}

AppStatus_t App_MeterStorageMarkOldestSent(uint8_t sentCount)
{
    AppMeterStorageRecord_t record;
    uint8_t logicalIndex;
    uint8_t physicalIndex;

    if (App_MeterStorageIsInitialized() != APP_TRUE)
    {
        APP_RETURN_IF_FALSE(App_MeterStorageInit() == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    }

    APP_RETURN_IF_FALSE((sentCount != 0u) && (sentCount <= g_appMeterStorageContext.info.count), APP_STATUS_INVALID_PARAM);

    for (logicalIndex = 0u; logicalIndex < sentCount; logicalIndex++)
    {
        physicalIndex = App_MeterStorageGetPhysicalIndex(logicalIndex);
        APP_RETURN_IF_FALSE(App_MeterStorageReadPhysical(physicalIndex, &record) == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
        record.flags |= APP_METER_STORAGE_FLAG_SENT;
        record.crc8 = 0u;
        record.crc8 = App_MeterStorageCalcRecordCrc8(&record);
        APP_RETURN_IF_FALSE(App_MeterStorageWritePhysical(physicalIndex, &record, "mark") == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    }

    return APP_STATUS_OK;
}

AppStatus_t App_MeterStorageMarkOldestUnsentSent(uint8_t sentCount)
{
    AppMeterStorageRecord_t record;
    uint8_t logicalIndex;
    uint8_t firstUnsentIndex = 0xFFu;
    uint8_t unsentCount = 0u;
    uint8_t markCount;
    uint8_t physicalIndex;

    if (App_MeterStorageIsInitialized() != APP_TRUE)
    {
        APP_RETURN_IF_FALSE(App_MeterStorageInit() == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    }

    APP_RETURN_IF_FALSE(sentCount != 0u, APP_STATUS_INVALID_PARAM);

    for (logicalIndex = 0u; logicalIndex < g_appMeterStorageContext.info.count; logicalIndex++)
    {
        physicalIndex = App_MeterStorageGetPhysicalIndex(logicalIndex);
        APP_RETURN_IF_FALSE(App_MeterStorageReadPhysical(physicalIndex, &record) == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
        if ((record.flags & APP_METER_STORAGE_FLAG_SENT) == 0u)
        {
            firstUnsentIndex = logicalIndex;
            unsentCount = (uint8_t)(g_appMeterStorageContext.info.count - logicalIndex);
            break;
        }
    }

    APP_RETURN_IF_FALSE((firstUnsentIndex != 0xFFu) && (sentCount <= unsentCount), APP_STATUS_INVALID_PARAM);

    for (markCount = 0u; markCount < sentCount; markCount++)
    {
        logicalIndex = (uint8_t)(firstUnsentIndex + markCount);
        physicalIndex = App_MeterStorageGetPhysicalIndex(logicalIndex);
        APP_RETURN_IF_FALSE(App_MeterStorageReadPhysical(physicalIndex, &record) == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
        record.flags |= APP_METER_STORAGE_FLAG_SENT;
        record.crc8 = 0u;
        record.crc8 = App_MeterStorageCalcRecordCrc8(&record);
        APP_RETURN_IF_FALSE(App_MeterStorageWritePhysical(physicalIndex, &record, "markold") == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    }

    return APP_STATUS_OK;
}

AppStatus_t App_MeterStorageDeleteOldestSent(uint8_t *p_deletedCount)
{
    AppMeterStorageRecord_t record;
    uint8_t deleteCount = 0u;
    uint8_t logicalIndex;
    uint8_t physicalIndex;

    if (App_MeterStorageIsInitialized() != APP_TRUE)
    {
        APP_RETURN_IF_FALSE(App_MeterStorageInit() == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    }

    APP_RETURN_IF_FALSE(p_deletedCount != NULL, APP_STATUS_INVALID_PARAM);
    *p_deletedCount = 0u;

    for (logicalIndex = 0u; logicalIndex < g_appMeterStorageContext.info.count; logicalIndex++)
    {
        physicalIndex = App_MeterStorageGetPhysicalIndex(logicalIndex);
        APP_RETURN_IF_FALSE(App_MeterStorageReadPhysical(physicalIndex, &record) == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
        if ((record.flags & APP_METER_STORAGE_FLAG_SENT) == 0u)
        {
            break;
        }
        deleteCount++;
    }

    if (deleteCount == 0u)
    {
        return APP_STATUS_OK;
    }

    APP_RETURN_IF_FALSE(App_MeterStorageDeleteOldest(deleteCount) == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    *p_deletedCount = deleteCount;
    return APP_STATUS_OK;
}

AppStatus_t App_MeterStorageDeleteOldestSentMax(uint8_t maxCount, uint8_t *p_deletedCount)
{
    AppMeterStorageRecord_t record;
    uint8_t deleteCount = 0u;
    uint8_t logicalIndex;
    uint8_t physicalIndex;

    if (App_MeterStorageIsInitialized() != APP_TRUE)
    {
        APP_RETURN_IF_FALSE(App_MeterStorageInit() == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    }

    APP_RETURN_IF_FALSE(p_deletedCount != NULL, APP_STATUS_INVALID_PARAM);
    *p_deletedCount = 0u;

    if (maxCount == 0u)
    {
        return APP_STATUS_OK;
    }

    for (logicalIndex = 0u; logicalIndex < g_appMeterStorageContext.info.count; logicalIndex++)
    {
        if (deleteCount >= maxCount)
        {
            break;
        }
        physicalIndex = App_MeterStorageGetPhysicalIndex(logicalIndex);
        APP_RETURN_IF_FALSE(App_MeterStorageReadPhysical(physicalIndex, &record) == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
        if ((record.flags & APP_METER_STORAGE_FLAG_SENT) == 0u)
        {
            break;
        }
        deleteCount++;
    }

    if (deleteCount == 0u)
    {
        return APP_STATUS_OK;
    }

    APP_RETURN_IF_FALSE(App_MeterStorageDeleteOldest(deleteCount) == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    *p_deletedCount = deleteCount;
    return APP_STATUS_OK;
}

uint8_t App_MeterStorageCount(void)
{
    return g_appMeterStorageContext.info.count;
}

AppStatus_t App_MeterStorageClearAll(void)
{
    if (App_MeterStorageIsInitialized() != APP_TRUE)
    {
        APP_RETURN_IF_FALSE(App_MeterStorageInit() == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    }

    g_appMeterStorageContext.info.head = 0u;
    g_appMeterStorageContext.info.count = 0u;
    APP_RETURN_IF_FALSE(App_MeterStorageCommitMeta() == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    return APP_STATUS_OK;
}

AppStatus_t App_MeterStorageGetInfo(AppMeterStorageInfo_t *p_info)
{
    if (App_MeterStorageIsInitialized() != APP_TRUE)
    {
        APP_RETURN_IF_FALSE(App_MeterStorageInit() == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    }

    APP_RETURN_IF_FALSE(p_info != NULL, APP_STATUS_INVALID_PARAM);
    *p_info = g_appMeterStorageContext.info;
    return APP_STATUS_OK;
}

static const char *App_MeterStorageGetSourceString(uint8_t srcType)
{
    switch (srcType)
    {
        case APP_METER_STORAGE_SRC_DIGITAL_UART:
            return "DIGITAL_UART";

        case APP_METER_STORAGE_SRC_SC1XXX:
            return "SC1XXX";

        default:
            return "UNKNOWN";
    }
}

void App_MeterStoragePrintRecord(const AppMeterStorageRecord_t *p_record)
{
    if(p_record == NULL) return;

    APP_LOGI("MSTOR",
             "rec seq=%u src=%s(%u) flags=0x%02X ts=%02u/%02u/%02u %02u:%02u:%02u",
             (unsigned int)p_record->seq,
             App_MeterStorageGetSourceString(p_record->srcType),
             (unsigned int)p_record->srcType,
             (unsigned int)p_record->flags,
             (unsigned int)p_record->ts[0],
             (unsigned int)p_record->ts[1],
             (unsigned int)p_record->ts[2],
             (unsigned int)p_record->ts[3],
             (unsigned int)p_record->ts[4],
             (unsigned int)p_record->ts[5]);

    APP_LOGI("MSTOR",
             "rec id=%lu reading=%lu caldec=0x%02X status=0x%02X batt=0x%02X type=0x%02X crc=0x%02X rsv=0x%02X",
             (unsigned long)p_record->meterId,
             (unsigned long)p_record->readingScaled,
             (unsigned int)p_record->caliberDecimal,
             (unsigned int)p_record->meterStatus,
             (unsigned int)p_record->meterBattery,
             (unsigned int)p_record->meterType,
             (unsigned int)p_record->crc8,
             (unsigned int)p_record->reserved);

    APP_LOGI("MSTOR",
             "rec flags: valid=%u sent=%u time_valid=%u reading_valid=%u overflow=%u reverse=%u leak=%u low_batt=%u",
             (unsigned int)((p_record->flags & APP_METER_STORAGE_FLAG_VALID) != 0u),
             (unsigned int)((p_record->flags & APP_METER_STORAGE_FLAG_SENT) != 0u),
             (unsigned int)((p_record->flags & APP_METER_STORAGE_FLAG_TIME_VALID) != 0u),
             (unsigned int)((p_record->flags & APP_METER_STORAGE_FLAG_READING_VALID) != 0u),
             (unsigned int)((p_record->meterStatus & APP_METER_STORAGE_STATUS_OVERFLOW) != 0u),
             (unsigned int)((p_record->meterStatus & APP_METER_STORAGE_STATUS_REVERSE_FLOW) != 0u),
             (unsigned int)((p_record->meterStatus & APP_METER_STORAGE_STATUS_LEAK) != 0u),
             (unsigned int)((p_record->meterStatus & APP_METER_STORAGE_STATUS_LOW_BATTERY) != 0u));
}

/* ================================================================
 *  Bank1 Low-level EEPROM I/O
 * ================================================================ */
/* Bank1 전체(CONFIG + OPTION + RESERVED = 3KB) 범위 내 임의 offset 접근 */
#define APP_STORAGE_BANK1_SIZE_BYTES    (APP_STORAGE_CONFIG_EEPROM_SIZE_BYTES + \
                                         APP_STORAGE_METER_OPTION_EEPROM_SIZE_BYTES + \
                                         APP_STORAGE_RESERVED_EEPROM_SIZE_BYTES)

AppStatus_t App_StorageConfigEepromRead(uint32_t offset, void *p_data, uint32_t sizeBytes)
{
#ifdef SUPPORT_EEPROM
    uint32_t address;

    APP_RETURN_IF_FALSE(p_data != NULL, APP_STATUS_INVALID_PARAM);
    APP_RETURN_IF_FALSE((offset + sizeBytes) >= offset, APP_STATUS_INVALID_PARAM);
    APP_RETURN_IF_FALSE((offset + sizeBytes) <= APP_STORAGE_BANK1_SIZE_BYTES,
                        APP_STATUS_INVALID_PARAM);

    address = DATA_EEPROM_BASE + offset;     /* Bank1 시작 = DATA_EEPROM_BASE + 0 */
    (void)memcpy(p_data, (const void *)address, sizeBytes);
    return APP_STATUS_OK;
#else
    (void)offset; (void)p_data; (void)sizeBytes;
    return APP_STATUS_NOT_INITIALIZED;
#endif
}

AppStatus_t App_StorageConfigEepromWrite(uint32_t offset, const void *p_data, uint32_t sizeBytes)
{
#ifdef SUPPORT_EEPROM
    const uint8_t *p_bytes;
    uint32_t address;
    uint32_t i;

    APP_RETURN_IF_FALSE(p_data != NULL, APP_STATUS_INVALID_PARAM);
    APP_RETURN_IF_FALSE((offset + sizeBytes) >= offset, APP_STATUS_INVALID_PARAM);
    APP_RETURN_IF_FALSE((offset + sizeBytes) <= APP_STORAGE_BANK1_SIZE_BYTES,
                        APP_STATUS_INVALID_PARAM);

    p_bytes = (const uint8_t *)p_data;
    address = DATA_EEPROM_BASE + offset;

    APP_RETURN_IF_HAL_ERROR(HAL_FLASHEx_DATAEEPROM_Unlock(), APP_STATUS_INIT_FAILED);
    for (i = 0u; i < sizeBytes; i++)
    {
        if (*(volatile uint8_t *)(address + i) == p_bytes[i])
        {
            continue;
        }
        if (HAL_FLASHEx_DATAEEPROM_Program(FLASH_TYPEPROGRAMDATA_BYTE,
                                           address + i,
                                           p_bytes[i]) != HAL_OK)
        {
            (void)HAL_FLASHEx_DATAEEPROM_Lock();
            App_ErrorRecord(APP_STATUS_INIT_FAILED, __FILE__, __LINE__);
            return APP_STATUS_INIT_FAILED;
        }
    }
    APP_RETURN_IF_HAL_ERROR(HAL_FLASHEx_DATAEEPROM_Lock(), APP_STATUS_INIT_FAILED);
    return APP_STATUS_OK;
#else
    (void)offset; (void)p_data; (void)sizeBytes;
    return APP_STATUS_NOT_INITIALIZED;
#endif
}

/* [EEPROM-VERIFY 2026-12-16] F3: 쓰기 직후 readback 비교.
 * 종전에는 Program() 반환값(HAL_OK)만 확인하고 재읽기 비교가 없었다. 기록 순간의
 * 실패(부분 program, 전원 이상)는 다음 부팅의 CRC 에서야 드러나고, 그때 meta 까지
 * 깨졌다면 F2 복구에 의존해야 한다. 여기서 1회 재기록까지 시도해 확률을 낮춘다.
 * 읽기는 EEPROM 내구에 영향이 없고 24B 기준 수십 us 다. */
#define APP_STORAGE_VERIFY_MAX_BYTES    (32u)   /* meta 16B / record 24B */

static AppStatus_t App_StorageDataEepromWriteVerified(uint32_t offset, const void *p_data, uint32_t sizeBytes)
{
    uint8_t  rb[APP_STORAGE_VERIFY_MAX_BYTES];
    uint32_t attempt;

    if (sizeBytes > (uint32_t)sizeof(rb))
    {
        return App_StorageDataEepromWrite(offset, p_data, sizeBytes);
    }

    for (attempt = 0u; attempt < 2u; attempt++)
    {
        if (App_StorageDataEepromWrite(offset, p_data, sizeBytes) != APP_STATUS_OK)
        {
            return APP_STATUS_INIT_FAILED;
        }
        (void)memset(rb, 0x00, sizeof(rb));
        if ((App_StorageDataEepromRead(offset, rb, sizeBytes) == APP_STATUS_OK) &&
            (memcmp(rb, p_data, sizeBytes) == 0))
        {
            return APP_STATUS_OK;
        }
        g_appMeterStorageContext.verifyFailCount++;
        APP_LOGW("MSTOR", "eeprom verify mismatch off=%lu size=%lu retry=%u",
                 (unsigned long)offset, (unsigned long)sizeBytes, (unsigned int)attempt);
    }

    App_ErrorRecord(APP_STATUS_INIT_FAILED, __FILE__, __LINE__);
    return APP_STATUS_INIT_FAILED;
}

/* ================================================================
 *  공용 슬롯 wear-leveling 헬퍼
 * ================================================================ */
#define APP_CONFIG_SLOT_MAGIC           (0x53434647u)   /* 'SCFG' */
#define APP_CONFIG_SLOT_VERSION         (0x01u)
/* config 영역 slot stride = 1152 / 4 = 288 이므로 payload 상한 = 288 - 12 = 276.
 * 종전 256 은 stride 288 슬롯을 전부 무효로 만든다(범위 검사에서 탈락). */
#define APP_CONFIG_SLOT_PAYLOAD_MAX     (276u)

typedef struct APP_METER_STORAGE_PACKED
{
    uint32_t magic;
    uint8_t  version;
    uint8_t  payloadSize;
    uint16_t seq;
    uint16_t crc16;
    uint8_t  reserved[2];
} AppConfigSlotHeader_t;

static uint32_t App_ConfigSlotStride(const AppConfigSlotRegion_t *p_region)
{
    return (p_region->regionSize / p_region->slotCount);
}

static AppStatus_t App_ConfigSlotReadSlot(const AppConfigSlotRegion_t *p_region,
                                          uint8_t slotIndex,
                                          AppConfigSlotHeader_t *p_header,
                                          void *p_payload)
{
    uint32_t base = p_region->regionOffset +
                    ((uint32_t)slotIndex * App_ConfigSlotStride(p_region));

    APP_RETURN_IF_FALSE(App_StorageConfigEepromRead(base, p_header,
                        sizeof(*p_header)) == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    APP_RETURN_IF_FALSE(App_StorageConfigEepromRead(base + sizeof(*p_header),
                        p_payload, p_region->payloadSize) == APP_STATUS_OK,
                        APP_STATUS_INIT_FAILED);
    return APP_STATUS_OK;
}

static AppStatus_t App_ConfigSlotWriteSlot(const AppConfigSlotRegion_t *p_region,
                                           uint8_t slotIndex,
                                           const AppConfigSlotHeader_t *p_header,
                                           const void *p_payload)
{
    AppConfigSlotHeader_t rbHeader;
    uint8_t  rbPayload[APP_CONFIG_SLOT_PAYLOAD_MAX];
    uint32_t base = p_region->regionOffset +
                    ((uint32_t)slotIndex * App_ConfigSlotStride(p_region));
    uint8_t  attempt;

    /* [EEPROM-VERIFY] header/payload 를 2회로 나눠 쓰므로, 두 번 다 쓴 뒤
     * 실제 EEPROM 내용을 다시 읽어 비교한다. 불일치면 1회 재기록. */
    for (attempt = 0u; attempt < 2u; attempt++)
    {
        APP_RETURN_IF_FALSE(App_StorageConfigEepromWrite(base, p_header,
                            sizeof(*p_header)) == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
        APP_RETURN_IF_FALSE(App_StorageConfigEepromWrite(base + sizeof(*p_header),
                            p_payload, p_region->payloadSize) == APP_STATUS_OK,
                            APP_STATUS_INIT_FAILED);

        (void)memset(&rbHeader, 0, sizeof(rbHeader));
        (void)memset(rbPayload, 0, sizeof(rbPayload));
        if ((App_StorageConfigEepromRead(base, &rbHeader, sizeof(rbHeader)) == APP_STATUS_OK) &&
            (App_StorageConfigEepromRead(base + sizeof(*p_header), rbPayload,
                                         p_region->payloadSize) == APP_STATUS_OK) &&
            (memcmp(&rbHeader, p_header, sizeof(rbHeader)) == 0) &&
            (memcmp(rbPayload, p_payload, p_region->payloadSize) == 0))
        {
            return APP_STATUS_OK;
        }
        g_appMeterStorageContext.verifyFailCount++;
        APP_LOGW("CFG", "slot verify mismatch slot=%u retry=%u",
                 (unsigned int)slotIndex, (unsigned int)attempt);
    }

    App_ErrorRecord(APP_STATUS_INIT_FAILED, __FILE__, __LINE__);
    return APP_STATUS_INIT_FAILED;
}

static uint8_t App_ConfigSlotIsValid(const AppConfigSlotHeader_t *p_header,
                                     const void *p_payload,
                                     uint8_t expectedPayloadSize)
{
    AppConfigSlotHeader_t tmp;
    uint16_t crc;

    /* [CFG-MIGRATE 2026-12-16] 저장된 payloadSize 가 현재보다 '작으면' 유효로 본다.
     * 종전에는 != 비교라 구조체에 필드가 하나 늘면 4슬롯 전부 무효가 되어 현장 설정
     * (서버 도메인/servcode/임계값)이 기본값으로 되돌아갔다(실측 [[OptionsSeed]]). */
    if ((p_header->magic != APP_CONFIG_SLOT_MAGIC) ||
        (p_header->version != APP_CONFIG_SLOT_VERSION) ||
        (p_header->payloadSize == 0u) ||
        /* payloadSize 는 uint8_t(<=255) 이므로 276 초과 검사는 항상 거짓이다.
         * 상한은 호출자(Init/Save/FindLatest)가 p_region->payloadSize 로 이미 검사한다. */
        (p_header->payloadSize > expectedPayloadSize))
    {
        return APP_FALSE;
    }

    /* CRC 는 '저장된' 크기로 계산한다(현재 크기로 계산하면 구 슬롯이 항상 탈락). */
    tmp = *p_header;
    tmp.crc16 = 0u;
    crc = App_MeterStorageCrc16Ccitt((const uint8_t *)&tmp, sizeof(tmp));
    crc = App_MeterStorageCrc16CcittUpdate(crc, (const uint8_t *)p_payload, p_header->payloadSize);
    return (crc == p_header->crc16) ? APP_TRUE : APP_FALSE;
}

static AppStatus_t App_ConfigSlotFindLatest(AppConfigSlotRegion_t *p_region,
                                            void *p_payloadOut,
                                            uint8_t *p_foundOut,
                                            uint8_t *p_migratedOut)
{
    AppConfigSlotHeader_t header;
    AppConfigSlotHeader_t bestHeader;
    uint8_t  payload[APP_CONFIG_SLOT_PAYLOAD_MAX];
    uint8_t  found = APP_FALSE;
    uint8_t  bestPayloadSize = 0u;
    uint8_t  bestIndex = 0u;
    uint8_t  i;

    if (p_migratedOut != NULL)
    {
        *p_migratedOut = APP_FALSE;
    }
    APP_RETURN_IF_FALSE(p_region->payloadSize <= APP_CONFIG_SLOT_PAYLOAD_MAX,
                        APP_STATUS_INVALID_PARAM);

    (void)memset(&bestHeader, 0, sizeof(bestHeader));

    for (i = 0u; i < p_region->slotCount; i++)
    {
        if (App_ConfigSlotReadSlot(p_region, i, &header, payload) != APP_STATUS_OK)
        {
            continue;
        }
        if (App_ConfigSlotIsValid(&header, payload, p_region->payloadSize) != APP_TRUE)
        {
            continue;
        }
        if ((found == APP_FALSE) ||
            ((uint16_t)(header.seq - bestHeader.seq) < 0x8000u))
        {
            bestHeader      = header;
            bestPayloadSize = header.payloadSize;
            bestIndex       = i;
            p_region->latestSlotIndex = i;
            found = APP_TRUE;
        }
    }

    if (found == APP_TRUE)
    {
        /* [CFG-STACK 2026-12-16] bestPayload[276] 사본을 없앴다 - 최신 슬롯의 payload 를
         * 1회 재읽기한다. EEPROM byte read 라 비용은 미미하고 스택이 276B 줄어든다.
         * 재읽기 실패는 조용히 기본값으로 대체하지 않고 오류로 올린다(설정 유실 방지). */
        if (App_ConfigSlotReadSlot(p_region, bestIndex, &header, payload) != APP_STATUS_OK)
        {
            return APP_STATUS_INIT_FAILED;
        }
        if ((header.seq != bestHeader.seq) || (header.payloadSize != bestPayloadSize))
        {
            APP_LOGW("CFG", "slot re-read mismatch idx=%u seq=%u/%u size=%u/%u",
                     (unsigned int)bestIndex,
                     (unsigned int)header.seq, (unsigned int)bestHeader.seq,
                     (unsigned int)header.payloadSize, (unsigned int)bestPayloadSize);
            return APP_STATUS_INIT_FAILED;
        }

        if (bestPayloadSize < p_region->payloadSize)
        {
            /* [CFG-MIGRATE] 기본값으로 채운 뒤 저장분만 덮어쓴다 -> 신규 필드는 기본값.
             * 0 으로 채우면 임계값 0dBm 같은 위험한 값이 되므로 콜백이 필요하다. */
            if (p_region->fillDefaults != NULL)
            {
                p_region->fillDefaults(p_payloadOut);
            }
            else
            {
                (void)memset(p_payloadOut, 0, p_region->payloadSize);
            }
            (void)memcpy(p_payloadOut, payload, bestPayloadSize);
            p_region->latestSeq = bestHeader.seq;
            if (p_migratedOut != NULL)
            {
                *p_migratedOut = APP_TRUE;
            }
            APP_LOGW("CFG", "slot migrate: stored=%uB current=%uB seq=%u",
                     (unsigned int)bestPayloadSize, (unsigned int)p_region->payloadSize,
                     (unsigned int)bestHeader.seq);
        }
        else
        {
            (void)memcpy(p_payloadOut, payload, p_region->payloadSize);
            p_region->latestSeq = bestHeader.seq;
        }
    }
    *p_foundOut = found;
    return APP_STATUS_OK;
}

AppStatus_t App_ConfigSlotInit(AppConfigSlotRegion_t *p_region)
{
    uint8_t scratch[APP_CONFIG_SLOT_PAYLOAD_MAX];
    uint8_t found;

    APP_RETURN_IF_FALSE(p_region != NULL, APP_STATUS_INVALID_PARAM);
    APP_RETURN_IF_FALSE(p_region->slotCount > 0u, APP_STATUS_INVALID_PARAM);
    APP_RETURN_IF_FALSE(p_region->payloadSize <= APP_CONFIG_SLOT_PAYLOAD_MAX,
                        APP_STATUS_INVALID_PARAM);

    APP_RETURN_IF_FALSE(App_ConfigSlotFindLatest(p_region, scratch, &found, NULL)
                        == APP_STATUS_OK, APP_STATUS_INIT_FAILED);

    if (found == APP_FALSE)
    {
        p_region->latestSlotIndex = (uint8_t)(p_region->slotCount - 1u);
        p_region->latestSeq       = 0u;
    }
    p_region->initialized = APP_TRUE;
    return APP_STATUS_OK;
}

AppStatus_t App_ConfigSlotLoad(AppConfigSlotRegion_t *p_region,
                               void *p_payload, uint8_t *p_found)
{
    uint8_t found    = APP_FALSE;
    uint8_t migrated = APP_FALSE;

    APP_RETURN_IF_FALSE((p_region != NULL) && (p_payload != NULL) && (p_found != NULL),
                        APP_STATUS_INVALID_PARAM);
    if (p_region->initialized != APP_TRUE)
    {
        APP_RETURN_IF_FALSE(App_ConfigSlotInit(p_region) == APP_STATUS_OK,
                            APP_STATUS_INIT_FAILED);
    }

    APP_RETURN_IF_FALSE(App_ConfigSlotFindLatest(p_region, p_payload, &found, &migrated)
                        == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    *p_found = found;

    /* [CFG-MIGRATE] 구 슬롯을 읽었으면 현재 크기로 1회 재저장해 다음 부팅부터 정상화. */
    if ((found == APP_TRUE) && (migrated == APP_TRUE))
    {
        if (App_ConfigSlotSave(p_region, p_payload) != APP_STATUS_OK)
        {
            APP_LOGW("CFG", "slot migrate save failed -> retry on next boot");
        }
    }
    return APP_STATUS_OK;
}

AppStatus_t App_ConfigSlotSave(AppConfigSlotRegion_t *p_region, const void *p_payload)
{
    AppConfigSlotHeader_t header;
    uint16_t crc;
    uint8_t  nextSlot;

    APP_RETURN_IF_FALSE((p_region != NULL) && (p_payload != NULL),
                        APP_STATUS_INVALID_PARAM);
    if (p_region->initialized != APP_TRUE)
    {
        APP_RETURN_IF_FALSE(App_ConfigSlotInit(p_region) == APP_STATUS_OK,
                            APP_STATUS_INIT_FAILED);
    }

    nextSlot = (uint8_t)((p_region->latestSlotIndex + 1u) % p_region->slotCount);

    (void)memset(&header, 0, sizeof(header));
    header.magic       = APP_CONFIG_SLOT_MAGIC;
    header.version     = APP_CONFIG_SLOT_VERSION;
    header.payloadSize = p_region->payloadSize;
    header.seq         = (uint16_t)(p_region->latestSeq + 1u);
    header.crc16       = 0u;

    crc = App_MeterStorageCrc16Ccitt((const uint8_t *)&header, sizeof(header));
    crc = App_MeterStorageCrc16CcittUpdate(crc, (const uint8_t *)p_payload, p_region->payloadSize);
    header.crc16 = crc;

    APP_RETURN_IF_FALSE(App_ConfigSlotWriteSlot(p_region, nextSlot, &header, p_payload)
                        == APP_STATUS_OK, APP_STATUS_INIT_FAILED);

    p_region->latestSlotIndex = nextSlot;
    p_region->latestSeq       = header.seq;
    return APP_STATUS_OK;
}

AppStatus_t App_ConfigSlotClear(AppConfigSlotRegion_t *p_region)
{
    uint8_t  zero = 0x00u;
    uint32_t i;

    APP_RETURN_IF_FALSE(p_region != NULL, APP_STATUS_INVALID_PARAM);

    for (i = 0u; i < p_region->regionSize; i++)
    {
        APP_RETURN_IF_FALSE(App_StorageConfigEepromWrite(
                                p_region->regionOffset + i, &zero, 1u)
                            == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    }
    p_region->latestSlotIndex = (uint8_t)(p_region->slotCount - 1u);
    p_region->latestSeq       = 0u;
    return APP_STATUS_OK;
}

/* ================================================================
 *  Device Config (Bank1)
 * ================================================================ */
static void App_DeviceConfigFillDefaultsSlot(void *p_payload)
{
    App_DeviceConfigSetDefaults((AppDeviceConfig_t *)p_payload);
}

static AppConfigSlotRegion_t g_appDeviceConfigRegion =
{
    .regionOffset    = APP_STORAGE_CONFIG_EEPROM_OFFSET_BYTES,   /* 0 */
    .regionSize      = APP_STORAGE_CONFIG_EEPROM_SIZE_BYTES,     /* 1152 */
    .slotCount       = APP_STORAGE_CONFIG_SLOT_COUNT,            /* 4 */
    .payloadSize     = (uint8_t)sizeof(AppDeviceConfig_t),
    .latestSlotIndex = 0u,
    .latestSeq       = 0u,
    .initialized     = APP_FALSE,
    .fillDefaults    = App_DeviceConfigFillDefaultsSlot,
};

void App_DeviceConfigSetDefaults(AppDeviceConfig_t *p_config)
{
    if (p_config == NULL) { return; }

    (void)memset(p_config, 0, sizeof(*p_config));

    /* [SNR-XWEAK 2026-12-04] 극약전계 SNR 임계값 기본값. memset 이 0 이므로 값은
     * 이미 맞지만, 매크로를 바꿀 때 자동 반영되도록 명시한다. */
    p_config->snrExtremeWeakDb = (int8_t)APP_COMM_EXTREME_WEAK_SNR_DB;

    /* [METER-KIND-DEFAULT 2026-12-30] 기본 = 빌드 설정(APP_METER_KIND_DEFAULT).
     * 종전에는 APP_METER_KIND_NORMAL 하드코딩이라 빌드 기본값(1=sc1xx)이 무시됐다. */
    p_config->meterKind = (uint8_t)APP_METER_KIND_DEFAULT;
    /* [BUZZER-POLICY 2026-12-03] 기본 = 부저 사용(ON). VALID 마커를 함께 세워
     * "미설정(0x00)" 과 "사용자가 끔(0x02)" 을 구분한다. 실제 값은 bit0 한 비트.
     * [METER-KIND-VALID] meterKind 도 VALID 마커(bit2)를 함께 세워 신규 레코드는
     * "설정됨" 으로 기록한다. */
    p_config->ioFlags = (uint8_t)(APP_DEVCFG_IOFLAG_VALID |
                                  APP_DEVCFG_IOFLAG_METER_KIND_VALID |
                                  (((APP_BUZZER_ENABLE_DEFAULT) == APP_TRUE) ? APP_DEVCFG_IOFLAG_BUZZER_EN : 0u));

    /* [COMM-THRESH 2026-12-03] 약전계 판정 임계값 기본값 + 마커. */
    p_config->rsrpWeakDbm        = (int8_t)APP_COMM_RSRP_WEAK_DBM;
    p_config->rssiWeakDbm        = (int8_t)APP_COMM_RSSI_WEAK_DBM;
    p_config->rsrpExtremeWeakDbm = (int8_t)APP_COMM_EXTREME_WEAK_RSRP_DBM;
    p_config->commTuneMarker     = APP_DEVCFG_COMMTUNE_MARKER;
    p_config->preAttachAbortRsrp = (int8_t)APP_BC95_PRE_ATTACH_ABORT_RSRP_DBM;
    p_config->preAttachAbortRssi = (int8_t)APP_BC95_PRE_ATTACH_ABORT_RSSI_DBM;
    p_config->recoverMarginDb    = (uint8_t)APP_COMM_SIGNAL_RECOVER_MARGIN_DB;

    /* [DEVCFG-NET] 레이아웃 버전 + 서버/baud 기본값. */
    p_config->cfgVersion         = APP_DEVCFG_VERSION;
    {
        size_t dlen = strlen(APP_DEFAULT_SERVER_DOMAIN);

        if (dlen >= (size_t)APP_DEVCFG_DOMAIN_LEN) { dlen = (size_t)APP_DEVCFG_DOMAIN_LEN - 1u; }
        (void)memcpy(p_config->serverDomain, APP_DEFAULT_SERVER_DOMAIN, dlen);
    }
    p_config->servicePortLe[0]   = (uint8_t)(APP_DEFAULT_SERVICE_PORT & 0xFFu);
    p_config->servicePortLe[1]   = (uint8_t)((APP_DEFAULT_SERVICE_PORT >> 8) & 0xFFu);
    p_config->mgmtPortLe[0]      = (uint8_t)(APP_DEFAULT_MGMT_PORT & 0xFFu);
    p_config->mgmtPortLe[1]      = (uint8_t)((APP_DEFAULT_MGMT_PORT >> 8) & 0xFFu);
    p_config->qrepPortLe[0]      = (uint8_t)(APP_DEFAULT_QREP_PORT & 0xFFu);
    p_config->qrepPortLe[1]      = (uint8_t)((APP_DEFAULT_QREP_PORT >> 8) & 0xFFu);
    p_config->meterBaudLe[0]     = 0u;   /* 0 = 계량기 종류 기반 자동 */
    p_config->meterBaudLe[1]     = 0u;
    p_config->meterBaudLe[2]     = 0u;
    p_config->meterBaudLe[3]     = 0u;
    p_config->recoverMarginDb    = (uint8_t)APP_COMM_SIGNAL_RECOVER_MARGIN_DB;
    p_config->preAttachAbortRsrp = (int8_t)APP_BC95_PRE_ATTACH_ABORT_RSRP_DBM;
    p_config->preAttachAbortRssi = (int8_t)APP_BC95_PRE_ATTACH_ABORT_RSSI_DBM;
    p_config->netMarker          = APP_DEVCFG_NET_MARKER;
    {
        size_t qlen = strlen(APP_DEFAULT_QREP_DOMAIN);

        if (qlen >= (size_t)APP_DEVCFG_DOMAIN_LEN) { qlen = (size_t)APP_DEVCFG_DOMAIN_LEN - 1u; }
        (void)memcpy(p_config->qrepDomain, APP_DEFAULT_QREP_DOMAIN, qlen);
    }

    /* [PLATFORM-CFG 2026-12-04] 플랫폼 등록 서버 기본값 */
    {
        size_t plen = strlen(APP_DEFAULT_PLATFORM_DOMAIN);

        if (plen >= (size_t)APP_DEVCFG_DOMAIN_LEN) { plen = (size_t)APP_DEVCFG_DOMAIN_LEN - 1u; }
        (void)memset(p_config->platformDomain, 0, sizeof(p_config->platformDomain));
        (void)memcpy(p_config->platformDomain, APP_DEFAULT_PLATFORM_DOMAIN, plen);
    }

    /* [DEVCFG-MGMT-INDEP 2026-12-03] 관제 서버는 서비스 서버와 **독립** 운영한다.
     * 종전에는 빈 값이면 서비스 도메인을 상속했으나, 두 서버를 따로 두는 운용이
     * 확정되어 자기 기본값(APP_DEFAULT_MGMT_DOMAIN)을 저장한다.
     * 서비스 도메인을 바꿔도 관제 주소는 따라 움직이지 않는다. */
    {
        size_t mlen = strlen(APP_DEFAULT_MGMT_DOMAIN);

        if (mlen >= (size_t)APP_DEVCFG_DOMAIN_LEN) { mlen = (size_t)APP_DEVCFG_DOMAIN_LEN - 1u; }
        (void)memset(p_config->mgmtDomain, 0, sizeof(p_config->mgmtDomain));
        (void)memcpy(p_config->mgmtDomain, APP_DEFAULT_MGMT_DOMAIN, mlen);
    }

    /* [SERVCODE-CFG 2026-12-15] 플랫폼 서비스 코드 기본값.
     * 매크로 길이 검사는 파일 스코프 typedef(app_devcfg_servcode_len_check)가 한다.
     * #if 는 sizeof 를 평가할 수 없어 "missing binary operator before token (" 가 난다. */
    (void)memcpy(p_config->servCode, APP_BC95_PLATFORM_LGU_SERVCODE_STRING,
                 (size_t)APP_DEVCFG_SERVCODE_LEN);

    /* [PROD-SPLIT 2026-12-01] 겹침 제거 전에는 simMarker(0xA5)가 resetEnable 자리에
     * 있어 provision 이후 실효값이 항상 '허용'이었다. 필드를 분리하면서 현장 동작이
     * 바뀌지 않도록 같은 기본값(허용)으로 둔다. 원격 리셋을 막으려면 0u. */
    p_config->nfc.resetEnable = 1u;
}

AppStatus_t App_DeviceConfigInit(void)
{
    return App_ConfigSlotInit(&g_appDeviceConfigRegion);
}

AppStatus_t App_DeviceConfigLoad(AppDeviceConfig_t *p_config)
{
    uint8_t found;
    AppStatus_t status;

    APP_RETURN_IF_FALSE(p_config != NULL, APP_STATUS_INVALID_PARAM);

    status = App_ConfigSlotLoad(&g_appDeviceConfigRegion, p_config, &found);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    if (found == APP_FALSE)
    {
        App_DeviceConfigSetDefaults(p_config);
        return APP_STATUS_NOT_INITIALIZED;
    }

    if (p_config->cfgVersion != APP_DEVCFG_VERSION)
    {
        p_config->cfgVersion = APP_DEVCFG_VERSION;
    }

    return APP_STATUS_OK;
}

AppStatus_t App_DeviceConfigSave(const AppDeviceConfig_t *p_config)
{
    APP_RETURN_IF_FALSE(p_config != NULL, APP_STATUS_INVALID_PARAM);
    return App_ConfigSlotSave(&g_appDeviceConfigRegion, p_config);
}

/* ================================================================
 * [SIM-GUARD] 유심 변경 감지 -> EEPROM 전체 초기화
 *
 * 왜 필요한가: EEPROM 에는 유심에서 파생된 값이 섞여 저장된다.
 *   - meter options : deviceSerialBcd(= 장치코드 + ICCID[10..17]), 주기, ACK 설정
 *   - meter records : 168슬롯 검침 이력(이전 유심/계량기 기준)
 * 유심을 교체하면 이전 유심의 파생값이 그대로 남아, 새 유심인데 서버에는
 * 옛 일련번호로 보고되는 등 추적 불가 상태가 된다.
 *
 * 지문(fingerprint)은 AppDeviceConfig_t 의 reserved[32] 를 쓴다.
 *   reserved[0]      = APP_SIM_GUARD_MARKER (지문 유효)
 *   reserved[1]      = 길이
 *   reserved[2..]    = ICCID ASCII
 * 구조체 크기(39B)를 바꾸지 않으므로 기존 EEPROM 과 호환되며,
 * 종전 펌웨어가 남긴 reserved 는 0 이라 "지문 없음 = 최초 실행" 으로 판정된다.
 *
 * 초기화 범위: meter options + meter records + device config(유심 지문).
 * (초기화로 로그 레벨이 기본값으로 떨어지면 이후 디버깅 자체가 불가능해진다).
 * ================================================================ */
#define APP_SIM_GUARD_MARKER        (0xA5u)
#define APP_SIM_GUARD_ICCID_MAX     (20u)     /* reserved[2..21] */

static uint8_t App_SimGuardFingerprintValid(const AppDeviceConfig_t *p_config)
{
    return (uint8_t)((p_config->simGuard.simMarker == APP_SIM_GUARD_MARKER) ? 1u : 0u);
}

static void App_SimGuardWriteFingerprint(AppDeviceConfig_t *p_config, const char *p_iccid)
{
    size_t len = strlen(p_iccid);

    if (len > (size_t)APP_SIM_GUARD_ICCID_MAX) { len = (size_t)APP_SIM_GUARD_ICCID_MAX; }

    p_config->simGuard.simMarker = APP_SIM_GUARD_MARKER;
    p_config->simGuard.simIccidLen    = (uint8_t)len;
    (void)memset(p_config->simGuard.simIccid, 0, sizeof(p_config->simGuard.simIccid));
    (void)memcpy(p_config->simGuard.simIccid, p_iccid, len);
}

static uint8_t App_SimGuardFingerprintEquals(const AppDeviceConfig_t *p_config, const char *p_iccid)
{
    uint8_t len = p_config->simGuard.simIccidLen;
    size_t curLen = strlen(p_iccid);

    if ((size_t)len != curLen) { return APP_FALSE; }
    if (len == 0u)             { return APP_FALSE; }
    return (uint8_t)((memcmp(&p_config->simGuard.simIccid, p_iccid, (size_t)len) == 0)
                     ? APP_TRUE : APP_FALSE);
}

AppStatus_t App_SimIdentityGuardCheck(void)
{
    AppDeviceConfig_t config;
    char    iccid[APP_NBIOT_SIM_ICCID_BUF_SIZE];
    uint8_t hadFingerprint;

    if (App_NBIoTGetSimIccid(iccid, sizeof(iccid)) != APP_TRUE)
    {
        /* [SIM-GUARD-FORCE-READ] 캐시가 비어 있으면 직접 1회 조회한다.
         *
         * 왜 필요한가: ICCID 캐시는 App_NbiotSyncPlatformParams() 가 채우는데,
         * 그 함수는 provisioning 단계 안에서 호출된다. provisioning 은 attach 가
         * 성공해야 도달하므로, 정지(가입 일시정지)/해지 유심처럼 HSS 가 attach 를
         * 거부하는 경우 ICCID 캐시가 영원히 비어 있게 된다.
         * 그 상태로 두면 "유심 교체"를 영원히 감지할 수 없다(실측 로그 2026-11-24:
         * attach=13273ms 성공 후 000003 에서야 첫 [[Usim]] ICCID= 가 찍힘).
         *
         * AT+NCCID?/AT+CIMI/AT+CGSN 은 모두 SIM 카드/모뎀 로컬 판독이라
         * 네트워크 등록 여부와 무관하게 동작한다(CPIN=READY 만 확인되면 된다).
         * 그래서 attach 실패 경로에서도 여기서 직접 읽어 판정할 수 있다. */
        APP_LOGN("SIMG", "[[SimGuard]] iccid cache empty -> force read (attach may have failed)");
        (void)App_NBIoTForceReadSimIccid();
        if (App_NBIoTGetSimIccid(iccid, sizeof(iccid)) != APP_TRUE)
        {
            /* 여기까지 실패하면 유심 미삽입/모뎀 무응답 - 교체로 오판하지 않는다. */
            APP_LOGW("SIMG", "[[SimGuard]] iccid unavailable after force read -> keep EEPROM");
            return APP_STATUS_INIT_FAILED;
        }
    }

    (void)memset(&config, 0, sizeof(config));
    if (App_DeviceConfigLoad(&config) != APP_STATUS_OK)
    {
        /* 설정 슬롯을 읽지 못하면 지문 판정 불가 - 초기화하지 않고 보류. */
        APP_LOGW("SIMG", "[[SimGuard]] device config load fail -> skip (iccid=%s)", iccid);
        return APP_STATUS_INIT_FAILED;
    }

    hadFingerprint = App_SimGuardFingerprintValid(&config);

    if (hadFingerprint == 0u)
    {
        /* 최초 실행 / 종전 펌웨어에서 올라온 경우: 현재 유심을 기준으로 기록만 한다.
         * 여기서 초기화하면 기존 단말의 검침 이력이 펌웨어 업데이트만으로 날아간다. */
        App_SimGuardWriteFingerprint(&config, iccid);
        (void)App_DeviceConfigSave(&config);
        APP_LOGN("SIMG", "[[SimGuard]] baseline recorded (iccid=%s) -> no purge", iccid);
        return APP_STATUS_OK;
    }

    if (App_SimGuardFingerprintEquals(&config, iccid) == APP_TRUE)
    {
        return APP_STATUS_OK;   /* 동일 유심 - 조용히 통과 */
    }

    /* --- 유심 변경 확정 --- */
    {
        char oldIccid[APP_SIM_GUARD_ICCID_MAX + 1u];
        uint8_t oldLen = config.simGuard.simIccidLen;
        if (oldLen > (uint8_t)APP_SIM_GUARD_ICCID_MAX) { oldLen = (uint8_t)APP_SIM_GUARD_ICCID_MAX; }
        (void)memcpy(oldIccid, &config.simGuard.simIccid, oldLen);
        oldIccid[oldLen] = '\0';
    }
    /* 2) 검침 이력 168슬롯 */
    if (App_MeterStorageClearAll() != APP_STATUS_OK)
    {
        APP_LOGW("SIMG", "[[SimGuard]] meter storage clear FAILED");
    }
    /* 3) 디바이스 설정 - 유심 지문만 새로 기록 */
    (void)App_DeviceConfigClear();
    (void)memset(&config, 0, sizeof(config));
    App_SimGuardWriteFingerprint(&config, iccid);
    if (App_DeviceConfigSave(&config) != APP_STATUS_OK)
    {
        APP_LOGW("SIMG", "[[SimGuard]] device config re-save FAILED (fingerprint not stored)");
    }

    /* [SIM-GUARD-OPTS-SEED] 방금 비운 검침 옵션을 기본값으로 즉시 다시 채워 저장한다.
     *
     * 왜 필요한가: Clear 이후 옵션 슬롯이 무효 상태로 남으면, 다음 부팅의
     * STORAGE_INIT(App_FSM_STATE_STORAGE_INIT) 이 USIM 판독 전에 Load()->SetDefaults()
     * 결과를 저장해 "46 FF FF FF FF" 가 EEPROM 에 한 번 들어간다. 그러다 같은 부팅의
     * 뒤쪽 Load 에서 rebuild 가 이를 복구한다(실측 2026-11-24: 유심 교체 2회차 부팅에서
     * rebuild + persist 1회 발생, 3회차엔 미발생).
     * 여기서 미리 채우면 그 중간 FF 상태가 사라지고, USIM serial 이 이미 확보된
     * 상태(정지/해지 유심도 force read 로 ICCID/Serial 확보됨)라 일련번호도 정상값으로
     * 처음부터 저장된다. */
    {
        AppMeterServerFormatOptions_t seededOpt;
        AppStatus_t seedLoadStatus = App_MeterServerOptionsLoad(&seededOpt);   /* 비어 있으므로 SetDefaults 적용 */

        if (App_MeterServerOptionsSave(&seededOpt) != APP_STATUS_OK)
        {
            APP_LOGW("SIMG", "[[SimGuard]] options reseed save FAILED (load=%d) -> next boot will seed",
                     (int)seedLoadStatus);
        }
        else
        {
            APP_LOGN("SIMG", "[[SimGuard]] options reseeded with defaults (serial %.10s)",
                     (const char *)seededOpt.deviceSerial);
        }
    }

    /* [IMEI-CACHE-FIX] 위 reseed 로 options.mobileIdBcd 가 0(기본값)이 된다. identity 캐시는
     * 이번 부팅에서 이미 유효하므로, 이후 App_NBIoTReadIdentity() 가 "identity cached -> skip"
     * 으로 조기 반환해 IMEI 를 되살리지 못한다(실측 2026-11-25 15:47 부팅: purge 직후 서비스·
     * mgmt 두 패킷의 mobileId 가 모두 0). 캐시를 무효화해 다음 조회가 AT 재조회 후 options
     * 를 다시 채우게 한다. */
    App_NBIoTInvalidateIdentityCache();

    return APP_STATUS_NOT_INITIALIZED;
}

AppStatus_t App_DeviceConfigClear(void)
{
    return App_ConfigSlotClear(&g_appDeviceConfigRegion);
}

void App_DeviceConfigGetCommThresholds(AppCommSignalThreshold_t *p_out)
{
    AppDeviceConfig_t dev;

    if (p_out == NULL) { return; }

    p_out->rsrpWeakDbm        = (int8_t)APP_COMM_RSRP_WEAK_DBM;
    p_out->rssiWeakDbm        = (int8_t)APP_COMM_RSSI_WEAK_DBM;
    p_out->rsrpExtremeWeakDbm = (int8_t)APP_COMM_EXTREME_WEAK_RSRP_DBM;
    p_out->preAttachAbortRsrp = (int8_t)APP_BC95_PRE_ATTACH_ABORT_RSRP_DBM;
    p_out->preAttachAbortRssi = (int8_t)APP_BC95_PRE_ATTACH_ABORT_RSSI_DBM;
    p_out->recoverMarginDb    = (uint8_t)APP_COMM_SIGNAL_RECOVER_MARGIN_DB;
    p_out->snrExtremeWeakDb   = (int8_t)APP_COMM_EXTREME_WEAK_SNR_DB;

    (void)memset(&dev, 0, sizeof(dev));
    if ((App_DeviceConfigLoad(&dev) == APP_STATUS_OK) &&
        (dev.commTuneMarker == APP_DEVCFG_COMMTUNE_MARKER))
    {
        p_out->rsrpWeakDbm        = dev.rsrpWeakDbm;
        p_out->rssiWeakDbm        = dev.rssiWeakDbm;
        p_out->rsrpExtremeWeakDbm = dev.rsrpExtremeWeakDbm;
        p_out->preAttachAbortRsrp = dev.preAttachAbortRsrp;
        p_out->preAttachAbortRssi = dev.preAttachAbortRssi;
        p_out->recoverMarginDb    = dev.recoverMarginDb;
        p_out->snrExtremeWeakDb   = dev.snrExtremeWeakDb;
    }
}

AppStatus_t App_DeviceConfigSetCommThresholds(const AppCommSignalThreshold_t *p_in)
{
    AppDeviceConfig_t dev;
    AppStatus_t status;

    if (p_in == NULL) { return APP_STATUS_INVALID_PARAM; }

    /* dBm 실사용 범위로 제한한다(-140..-40). 범위 밖 값은 오타로 본다. */
    if ((p_in->rsrpWeakDbm > (int8_t)-40) || (p_in->rsrpWeakDbm < (int8_t)-140) ||
        (p_in->rssiWeakDbm > (int8_t)-40) || (p_in->rssiWeakDbm < (int8_t)-140) ||
        (p_in->rsrpExtremeWeakDbm > (int8_t)-60) || (p_in->rsrpExtremeWeakDbm < (int8_t)-140) ||
        (p_in->preAttachAbortRsrp > (int8_t)-40) || (p_in->preAttachAbortRsrp < (int8_t)-140) ||
        (p_in->preAttachAbortRssi > (int8_t)-40) || (p_in->preAttachAbortRssi < (int8_t)-140) ||
        (p_in->recoverMarginDb > 30u) ||
        (p_in->snrExtremeWeakDb > (int8_t)30) || (p_in->snrExtremeWeakDb < (int8_t)-30))
    {
        return APP_STATUS_INVALID_PARAM;
    }

    /* 극약전계는 약전계보다 낮아야 의미가 있다. */
    if (p_in->rsrpExtremeWeakDbm > p_in->rsrpWeakDbm)
    {
        return APP_STATUS_INVALID_PARAM;
    }

    (void)memset(&dev, 0, sizeof(dev));
    status = App_DeviceConfigLoad(&dev);
    if (status != APP_STATUS_OK)
    {
        App_DeviceConfigSetDefaults(&dev);
    }

    dev.rsrpWeakDbm        = p_in->rsrpWeakDbm;
    dev.rssiWeakDbm        = p_in->rssiWeakDbm;
    dev.rsrpExtremeWeakDbm = p_in->rsrpExtremeWeakDbm;
    dev.preAttachAbortRsrp = p_in->preAttachAbortRsrp;
    dev.preAttachAbortRssi = p_in->preAttachAbortRssi;
    dev.recoverMarginDb    = p_in->recoverMarginDb;
    dev.snrExtremeWeakDb   = p_in->snrExtremeWeakDb;
    dev.commTuneMarker     = APP_DEVCFG_COMMTUNE_MARKER;

    return App_DeviceConfigSave(&dev);
}

/* ============================================================
 *  [DEVCFG-NET 2026-12-03] 서버 도메인/포트 · 계량기 baud
 * ============================================================ */
#define APP_NET_CACHE_INVALID   (0xFFu)

static AppDevCfgNet_t s_appNetCache;
static uint8_t        s_appNetCacheValid = APP_FALSE;

static void app_net_cache_load(void)
{
    AppDeviceConfig_t dev;

    if (s_appNetCacheValid == APP_TRUE) { return; }

    /* 기본값으로 채운 뒤, 마커가 있는 기록만 덮어쓴다. */
    (void)memset(&s_appNetCache, 0, sizeof(s_appNetCache));
    (void)memcpy(s_appNetCache.serverDomain, APP_DEFAULT_SERVER_DOMAIN,
                 strlen(APP_DEFAULT_SERVER_DOMAIN));
    s_appNetCache.servicePort       = (uint16_t)APP_DEFAULT_SERVICE_PORT;
    s_appNetCache.mgmtPort          = (uint16_t)APP_DEFAULT_MGMT_PORT;
    s_appNetCache.qrepPort          = (uint16_t)APP_DEFAULT_QREP_PORT;
    s_appNetCache.meterBaudOverride = 0u;
    (void)memcpy(s_appNetCache.qrepDomain, APP_DEFAULT_QREP_DOMAIN,
                 strlen(APP_DEFAULT_QREP_DOMAIN));
    /* [PLATFORM-CFG 2026-12-04] 캐시가 없거나 슬롯이 무효여도 기본값으로 응답한다.
     * 종전에는 로드 성공 분기에서만 채워 platform_domain 이 빈 값, port 0 으로 보였다. */
    s_appNetCache.platformPort = (uint16_t)APP_DEFAULT_PLATFORM_PORT;
    (void)memcpy(s_appNetCache.platformDomain, APP_DEFAULT_PLATFORM_DOMAIN,
                 strlen(APP_DEFAULT_PLATFORM_DOMAIN));
    /* [SERVCODE-CFG] 슬롯이 비었거나 무효면 기본값을 쓴다. */
    (void)memcpy(s_appNetCache.servCode, APP_BC95_PLATFORM_LGU_SERVCODE_STRING,
                 (size_t)APP_DEVCFG_SERVCODE_LEN);
    s_appNetCache.servCode[APP_DEVCFG_SERVCODE_LEN] = '\0';

    /* [MGMT-DEFAULT 2026-12-04] 관제 서버도 로드 전에 기본값을 채운다.
     * 종전에는 로드 성공 분기에서만 채워서, 슬롯이 무효(payload 크기 변경 등)면
     * mgmtDomain 이 빈 문자열로 남아 `get mgmt_domain` / CFG DEV 가 공란으로 나왔다. */
    (void)memcpy(s_appNetCache.mgmtDomain, APP_DEFAULT_MGMT_DOMAIN,
                 strlen(APP_DEFAULT_MGMT_DOMAIN));

    (void)memset(&dev, 0, sizeof(dev));
    if ((App_DeviceConfigLoad(&dev) == APP_STATUS_OK) &&
        (dev.netMarker == APP_DEVCFG_NET_MARKER))
    {
        (void)memcpy(s_appNetCache.serverDomain, dev.serverDomain,
                     sizeof(s_appNetCache.serverDomain));
        s_appNetCache.serverDomain[APP_DEVCFG_DOMAIN_LEN - 1u] = '\0';
        s_appNetCache.servicePort = (uint16_t)((uint16_t)dev.servicePortLe[0] |
                                              ((uint16_t)dev.servicePortLe[1] << 8));
        s_appNetCache.mgmtPort    = (uint16_t)((uint16_t)dev.mgmtPortLe[0] |
                                              ((uint16_t)dev.mgmtPortLe[1] << 8));
        s_appNetCache.qrepPort    = (uint16_t)((uint16_t)dev.qrepPortLe[0] |
                                              ((uint16_t)dev.qrepPortLe[1] << 8));
        s_appNetCache.meterBaudOverride = (uint32_t)dev.meterBaudLe[0] |
                                          ((uint32_t)dev.meterBaudLe[1] << 8) |
                                          ((uint32_t)dev.meterBaudLe[2] << 16) |
                                          ((uint32_t)dev.meterBaudLe[3] << 24);

        /* 빈 항목은 기본값으로 되돌린다. */
        if (s_appNetCache.serverDomain[0] == '\0')
        {
            (void)memcpy(s_appNetCache.serverDomain, APP_DEFAULT_SERVER_DOMAIN,
                         strlen(APP_DEFAULT_SERVER_DOMAIN));
        }
        if (s_appNetCache.servicePort == 0u) { s_appNetCache.servicePort = (uint16_t)APP_DEFAULT_SERVICE_PORT; }
        if (s_appNetCache.mgmtPort    == 0u) { s_appNetCache.mgmtPort    = (uint16_t)APP_DEFAULT_MGMT_PORT; }
        if (s_appNetCache.qrepPort    == 0u) { s_appNetCache.qrepPort    = (uint16_t)APP_DEFAULT_QREP_PORT; }

        (void)memcpy(s_appNetCache.qrepDomain, dev.qrepDomain, sizeof(s_appNetCache.qrepDomain));
        /* [PLATFORM-CFG] 플랫폼 등록 서버 캐시 */
        (void)memcpy(s_appNetCache.platformDomain, dev.platformDomain, sizeof(s_appNetCache.platformDomain));
        s_appNetCache.platformDomain[APP_DEVCFG_DOMAIN_LEN - 1u] = 0;
        if (s_appNetCache.platformDomain[0] == 0)
        {
            (void)memset(s_appNetCache.platformDomain, 0, sizeof(s_appNetCache.platformDomain));
            (void)memcpy(s_appNetCache.platformDomain, APP_DEFAULT_PLATFORM_DOMAIN,
                         strlen(APP_DEFAULT_PLATFORM_DOMAIN));
        }
        s_appNetCache.platformPort = (uint16_t)((uint16_t)dev.platformPortLe[0] |
                                                (uint16_t)((uint16_t)dev.platformPortLe[1] << 8));
        if (s_appNetCache.platformPort == 0u)
        {
            s_appNetCache.platformPort = (uint16_t)APP_DEFAULT_PLATFORM_PORT;
        }

        /* [SERVCODE-CFG 2026-12-15] 서비스 코드. 4바이트 고정이라 NUL 이 없으므로
         * 지역 버퍼에 옮겨 NUL 을 붙인 뒤 검증한다. 무효(전부 0x00 포함)면 기본값 유지. */
        {
            char sc[APP_DEVCFG_SERVCODE_LEN + 1u];

            (void)memcpy(sc, dev.servCode, (size_t)APP_DEVCFG_SERVCODE_LEN);
            sc[APP_DEVCFG_SERVCODE_LEN] = '\0';
            if (App_DeviceConfigServCodeValid(sc) == APP_TRUE)
            {
                (void)memcpy(s_appNetCache.servCode, sc, sizeof(s_appNetCache.servCode));
            }
        }

        s_appNetCache.qrepDomain[APP_DEVCFG_DOMAIN_LEN - 1u] = '\0';
        if (s_appNetCache.qrepDomain[0] == '\0')
        {
            (void)memset(s_appNetCache.qrepDomain, 0, sizeof(s_appNetCache.qrepDomain));
            (void)memcpy(s_appNetCache.qrepDomain, APP_DEFAULT_QREP_DOMAIN,
                         strlen(APP_DEFAULT_QREP_DOMAIN));
        }

        /* [DEVCFG-MGMT-INDEP] 빈 값이면 서비스 도메인이 아니라 자기 기본값으로 채운다.
         * (구 슬롯/수동 조작으로 비어 있는 경우의 안전망) */
        (void)memcpy(s_appNetCache.mgmtDomain, dev.mgmtDomain, sizeof(s_appNetCache.mgmtDomain));
        s_appNetCache.mgmtDomain[APP_DEVCFG_DOMAIN_LEN - 1u] = '\0';
        if (s_appNetCache.mgmtDomain[0] == '\0')
        {
            (void)memcpy(s_appNetCache.mgmtDomain, APP_DEFAULT_MGMT_DOMAIN,
                         strlen(APP_DEFAULT_MGMT_DOMAIN));
        }
    }

    s_appNetCacheValid = APP_TRUE;
}

void App_DeviceConfigGetNet(AppDevCfgNet_t *p_out)
{
    if (p_out == NULL) { return; }
    app_net_cache_load();
    *p_out = s_appNetCache;
}

const char *App_DeviceConfigGetServerDomain(void)
{
    app_net_cache_load();
    return s_appNetCache.serverDomain;
}

uint16_t App_DeviceConfigGetServicePort(void) { app_net_cache_load(); return s_appNetCache.servicePort; }
uint16_t App_DeviceConfigGetMgmtPort(void)    { app_net_cache_load(); return s_appNetCache.mgmtPort; }
uint16_t App_DeviceConfigGetQrepPort(void)    { app_net_cache_load(); return s_appNetCache.qrepPort; }

const char *App_DeviceConfigGetQrepDomain(void)
{
    app_net_cache_load();
    return s_appNetCache.qrepDomain;
}

/* [DEVCFG-MGMT] 관제 서버 호스트 — 미설정이면 서비스 도메인 상속. */
const char *App_DeviceConfigGetMgmtDomain(void)
{
    app_net_cache_load();
    return s_appNetCache.mgmtDomain;   /* [DEVCFG-MGMT-INDEP] 상속 없음 */
}

const char *App_DeviceConfigGetPlatformDomain(void)
{
    app_net_cache_load();
    return s_appNetCache.platformDomain;
}

uint16_t App_DeviceConfigGetPlatformPort(void)
{
    app_net_cache_load();
    return s_appNetCache.platformPort;
}

/* [SERVCODE-CFG 2026-12-15] 정확히 APP_DEVCFG_SERVCODE_LEN 자, 영문 대문자/숫자만.
 * 소문자·특수문자·짧은 문자열은 모두 무효다(모뎀 AT 파라미터라 공백/쉼표가 특히 위험). */
uint8_t App_DeviceConfigServCodeValid(const char *p_code)
{
    size_t i;

    if (p_code == NULL) { return APP_FALSE; }

    for (i = 0u; i < (size_t)APP_DEVCFG_SERVCODE_LEN; i++)
    {
        char c = p_code[i];

        if (!(((c >= 'A') && (c <= 'Z')) || ((c >= '0') && (c <= '9'))))
        {
            return APP_FALSE;
        }
    }
    return (uint8_t)((p_code[APP_DEVCFG_SERVCODE_LEN] == '\0') ? APP_TRUE : APP_FALSE);
}

const char *App_DeviceConfigGetServCode(void)
{
    app_net_cache_load();
    return s_appNetCache.servCode;
}

uint32_t App_DeviceConfigGetMeterBaudOverride(void)
{
    app_net_cache_load();
    return s_appNetCache.meterBaudOverride;
}

/* [NET-AUTODETECT 2026-12-03] 서버 호스트 문자열을 판별한다.
 *   1 = IPv4 리터럴 (DNS 불필요, 그대로 NSOST 목적지로 사용)
 *   2 = 도메인 이름 (DNS 조회 필요)
 *   0 = 잘못된 값(거부)
 * "숫자와 점으로만 구성" 이면 IPv4 로 보고 옥텟 4개/0~255 를 엄격히 검사한다
 * (예: 999.1.1.1 은 IP 로도 도메인으로도 쓰지 않는다). */
static uint8_t app_net_classify_host(const char *p_host)
{
    const char *p;
    uint8_t digits;
    uint8_t dots;
    uint32_t octet;
    uint8_t numericOnly = APP_TRUE;

    if (p_host == NULL) { return 0u; }
    if (p_host[0] == '\0') { return 0u; }

    for (p = p_host; *p != '\0'; p++)
    {
        if (((*p < '0') || (*p > '9')) && (*p != '.')) { numericOnly = APP_FALSE; break; }
    }

    if (numericOnly == APP_TRUE)
    {
        digits = 0u;
        dots   = 0u;
        octet  = 0u;
        for (p = p_host; ; p++)
        {
            if ((*p >= '0') && (*p <= '9'))
            {
                octet = (octet * 10u) + (uint32_t)(*p - '0');
                if (octet > 255u) { return 0u; }
                digits++;
                if (digits > 3u) { return 0u; }
            }
            else if ((*p == '.') || (*p == '\0'))
            {
                if (digits == 0u) { return 0u; }
                dots++;
                digits = 0u;
                octet  = 0u;
                if (*p == '\0') { break; }
            }
            else
            {
                return 0u;
            }
        }
        return (dots == 4u) ? 1u : 0u;
    }

    if (strlen(p_host) >= (size_t)APP_DEVCFG_DOMAIN_LEN) { return 0u; }
    {
        const char *label = p_host;
        uint8_t labelLen = 0u;

        for (p = p_host; ; p++)
        {
            char c = *p;

            if (c == '\0')
            {
                if (labelLen == 0u) { return 0u; }
                break;
            }
            if (c == '.')
            {
                if (labelLen == 0u) { return 0u; }
                labelLen = 0u;
                label = p + 1;
                continue;
            }
            if (((c >= '0') && (c <= '9')) ||
                ((c >= 'a') && (c <= 'z')) ||
                ((c >= 'A') && (c <= 'Z')) ||
                (c == '-') || (c == '_'))
            {
                if (((p == label) && (c == '-')) || (labelLen >= 63u)) { return 0u; }
                labelLen++;
                continue;
            }
            return 0u;
        }
    }
    return 2u;
}

AppStatus_t App_DeviceConfigSetNet(const AppDevCfgNet_t *p_in)
{
    AppDeviceConfig_t dev;
    AppStatus_t status;
    size_t len;
    size_t qlen;
    size_t mlen;
    size_t plen;
    size_t i;

    if (p_in == NULL) { return APP_STATUS_INVALID_PARAM; }

    len = strnlen(p_in->serverDomain, APP_DEVCFG_DOMAIN_LEN);
    if ((len == 0u) || (len >= (size_t)APP_DEVCFG_DOMAIN_LEN)) { return APP_STATUS_INVALID_PARAM; }

    /* [NET-AUTODETECT] 도메인/IP 를 자동 판별해 형식이 틀린 값은 저장하지 않는다.
     * 저장은 문자열 한 형태로 하고, 전송 시점에 IPv4 리터럴이면 DNS 를 건너뛴다. */
    i = app_net_classify_host(p_in->serverDomain);
    if (i == 0u) { return APP_STATUS_INVALID_PARAM; }

    if ((p_in->servicePort == 0u) || (p_in->mgmtPort == 0u) || (p_in->qrepPort == 0u))
    {
        return APP_STATUS_INVALID_PARAM;
    }

    /* [DEVCFG-QREP] 품질리포트 호스트도 같은 규칙으로 검증한다.
     * 빈 문자열은 "기본값 사용" 이므로 허용한다. */
    qlen = strnlen(p_in->qrepDomain, APP_DEVCFG_DOMAIN_LEN);
    if (qlen >= (size_t)APP_DEVCFG_DOMAIN_LEN) { return APP_STATUS_INVALID_PARAM; }
    if ((qlen != 0u) && (app_net_classify_host(p_in->qrepDomain) == 0u))
    {
        return APP_STATUS_INVALID_PARAM;
    }

    /* [DEVCFG-MGMT-INDEP] 관제 호스트도 같은 규칙. 빈 문자열은 기본값으로 채운다. */
    mlen = strnlen(p_in->mgmtDomain, APP_DEVCFG_DOMAIN_LEN);
    plen = strnlen(p_in->platformDomain, APP_DEVCFG_DOMAIN_LEN);
    if (plen >= (size_t)APP_DEVCFG_DOMAIN_LEN) { return APP_STATUS_INVALID_PARAM; }
    if ((plen != 0u) && (app_net_classify_host(p_in->platformDomain) == 0u))
    {
        return APP_STATUS_INVALID_PARAM;
    }

    if (mlen >= (size_t)APP_DEVCFG_DOMAIN_LEN) { return APP_STATUS_INVALID_PARAM; }
    if ((mlen != 0u) && (app_net_classify_host(p_in->mgmtDomain) == 0u))
    {
        return APP_STATUS_INVALID_PARAM;
    }

    if ((p_in->meterBaudOverride != 0u) &&
        ((p_in->meterBaudOverride < 300u) || (p_in->meterBaudOverride > 115200u)))
    {
        return APP_STATUS_INVALID_PARAM;
    }

    /* [SERVCODE-CFG 2026-12-15] 서비스 코드 형식 검증. RAM 구조체는 NUL 포함 5바이트이므로
     * 4자 + NUL 을 요구한다(빈 값도 거부 — 기본값을 쓰려면 명시적으로 ADJ1 을 넣는다). */
    if (App_DeviceConfigServCodeValid(p_in->servCode) != APP_TRUE)
    {
        return APP_STATUS_INVALID_PARAM;
    }

    (void)memset(&dev, 0, sizeof(dev));
    status = App_DeviceConfigLoad(&dev);
    if (status != APP_STATUS_OK)
    {
        App_DeviceConfigSetDefaults(&dev);
    }

    (void)memset(dev.serverDomain, 0, sizeof(dev.serverDomain));
    (void)memcpy(dev.serverDomain, p_in->serverDomain, len);
    dev.servicePortLe[0] = (uint8_t)(p_in->servicePort & 0xFFu);
    dev.servicePortLe[1] = (uint8_t)((p_in->servicePort >> 8) & 0xFFu);
    dev.mgmtPortLe[0]    = (uint8_t)(p_in->mgmtPort & 0xFFu);
    dev.mgmtPortLe[1]    = (uint8_t)((p_in->mgmtPort >> 8) & 0xFFu);
    dev.qrepPortLe[0]    = (uint8_t)(p_in->qrepPort & 0xFFu);
    dev.qrepPortLe[1]    = (uint8_t)((p_in->qrepPort >> 8) & 0xFFu);
    dev.meterBaudLe[0]   = (uint8_t)(p_in->meterBaudOverride & 0xFFu);
    dev.meterBaudLe[1]   = (uint8_t)((p_in->meterBaudOverride >> 8) & 0xFFu);
    dev.meterBaudLe[2]   = (uint8_t)((p_in->meterBaudOverride >> 16) & 0xFFu);
    dev.meterBaudLe[3]   = (uint8_t)((p_in->meterBaudOverride >> 24) & 0xFFu);
    dev.netMarker        = APP_DEVCFG_NET_MARKER;

    (void)memset(dev.qrepDomain, 0, sizeof(dev.qrepDomain));
    if (qlen != 0u)
    {
        (void)memcpy(dev.qrepDomain, p_in->qrepDomain, qlen);
    }

    (void)memset(dev.mgmtDomain, 0, sizeof(dev.mgmtDomain));
    if (mlen != 0u)
    {
        (void)memcpy(dev.mgmtDomain, p_in->mgmtDomain, mlen);
    }

    (void)memset(dev.platformDomain, 0, sizeof(dev.platformDomain));
    if (plen != 0u)
    {
        (void)memcpy(dev.platformDomain, p_in->platformDomain, plen);
    }
    dev.platformPortLe[0] = (uint8_t)(p_in->platformPort & 0xFFu);
    dev.platformPortLe[1] = (uint8_t)((p_in->platformPort >> 8) & 0xFFu);
    /* [SERVCODE-CFG] 4바이트 고정 (NUL 없이 저장). */
    (void)memcpy(dev.servCode, p_in->servCode, (size_t)APP_DEVCFG_SERVCODE_LEN);

    status = App_DeviceConfigSave(&dev);
    if (status == APP_STATUS_OK)
    {
        s_appNetCacheValid = APP_FALSE;
        app_net_cache_load();
        APP_LOGN("CFG", "[NetCfg] svc=%s mode=%s (svc=%u mgmt=%u@%s qrep=%u@%s baud=%lu)",
                 (const char *)dev.serverDomain,
                 (app_net_classify_host((const char *)dev.serverDomain) == 1u) ? "ip" : "dns",
                 (unsigned)p_in->servicePort, (unsigned)p_in->mgmtPort,
                 (mlen != 0u) ? p_in->mgmtDomain : APP_DEFAULT_MGMT_DOMAIN,
                 (unsigned)p_in->qrepPort,
                 (qlen != 0u) ? p_in->qrepDomain : APP_DEFAULT_QREP_DOMAIN,
                 (unsigned long)p_in->meterBaudOverride);
        APP_LOGN("CFG", "[NetCfg] platform=%u@%s servcode=%s", (unsigned)p_in->platformPort,
                 (plen != 0u) ? p_in->platformDomain : APP_DEFAULT_PLATFORM_DOMAIN,
                 p_in->servCode);
    }
    return status;
}

void App_DeviceConfigInfo(void)
{
    APP_LOGI("CFG", "EEPROM device cfg: address:0x%08lx, size:%lubyte, slot(count:%u, size:%lubyte, layout v%u)",
             (uint32_t)(DATA_EEPROM_BASE + APP_STORAGE_CONFIG_EEPROM_OFFSET_BYTES),
             (uint32_t)APP_STORAGE_CONFIG_EEPROM_SIZE_BYTES,
             (unsigned)APP_STORAGE_CONFIG_SLOT_COUNT,
             (uint32_t)sizeof(AppDeviceConfig_t),
             (unsigned)APP_DEVCFG_VERSION);
    APP_LOGI("CFG", "buzzer policy: %s (ioFlags[43] bit0, 1bit)",
             (App_DeviceConfigGetBuzzerEnabled() == APP_TRUE) ? "on" : "off");
    {
        AppCommSignalThreshold_t th;
        AppDevCfgNet_t net;

        App_DeviceConfigGetCommThresholds(&th);
        APP_LOGI("CFG", "weak threshold: rsrp=%ddBm rssi=%ddBm xweak=%ddBm margin=%udB abort=%d/%d (devcfg[44..46][122..124])",
                 (int)th.rsrpWeakDbm, (int)th.rssiWeakDbm, (int)th.rsrpExtremeWeakDbm,
                 (unsigned)th.recoverMarginDb,
                 (int)th.preAttachAbortRsrp, (int)th.preAttachAbortRssi);
        APP_LOGI("CFG", "xweak snr=%ddB (devcfg[225])", (int)th.snrExtremeWeakDb);

        App_DeviceConfigGetNet(&net);
        APP_LOGI("CFG", "server: svc=%s mode=%s (svc=%u mgmt=%u@%s qrep=%u@%s) baud=%lu (devcfg[49..224])",
                 net.serverDomain,
                 (app_net_classify_host(net.serverDomain) == 1u) ? "ip" : "dns",
                 (unsigned)net.servicePort,
                 (unsigned)net.mgmtPort,
                 (net.mgmtDomain[0] != '\0') ? net.mgmtDomain : APP_DEFAULT_MGMT_DOMAIN,
                 (unsigned)net.qrepPort, net.qrepDomain,
                 (unsigned long)net.meterBaudOverride);
        APP_LOGI("CFG", "platform: %u@%s servcode=%s (devcfg[185..229])",
                 (unsigned)net.platformPort, net.platformDomain, net.servCode);
    }
}
 
/* ================================================================
 *  [DEV-SERIAL 2026-12-02] 외부 삽입 일련번호 6자리 / RSRP 캐시
 *  일련번호는 장비 생산 시 외부(현장툴·MCLI)에서 주입한다.
 * ================================================================ */
/* [SERIAL-PAD 2026-12-02] 주입값이 6자리보다 짧으면 앞자리를 '0' 으로 채운다. */
AppStatus_t App_DeviceConfigSetSerialFromAscii(const char *p_asciiDigits)
{
    AppDeviceConfig_t dev;
    uint8_t v[APP_DEVCFG_SERIAL_LEN];
    uint8_t i;
    size_t len;

    APP_RETURN_IF_FALSE(p_asciiDigits != NULL, APP_STATUS_INVALID_PARAM);

    len = strlen(p_asciiDigits);
    APP_RETURN_IF_FALSE((len >= 1u) && (len <= (size_t)APP_DEVCFG_SERIAL_LEN),
                        APP_STATUS_INVALID_PARAM);

    for (i = 0u; i < (uint8_t)len; i++)
    {
        if ((p_asciiDigits[i] < '0') || (p_asciiDigits[i] > '9'))
        {
            return APP_STATUS_INVALID_PARAM;
        }
    }

    /* [SERIAL-GATE 2026-12-02] 전부 0 인 값은 "미주입"과 구분되지 않으므로 거부한다.
     * (미주입 판정이 000000 을 미주입으로 보므로, 주입값 0 은 의미가 없다.) */
    {
        uint8_t allZero = 1u;
        for (i = 0u; i < (uint8_t)len; i++)
        {
            if (p_asciiDigits[i] != '0') { allZero = 0u; break; }
        }
        if (allZero != 0u)
        {
            APP_LOGW("STOR", "[DevSerialSN] reject all-zero input \"%s\" (use 1..%u)",
                     p_asciiDigits, (unsigned)APP_DEVCFG_SERIAL_LEN);
            return APP_STATUS_INVALID_PARAM;
        }
    }

    for (i = 0u; i < (uint8_t)APP_DEVCFG_SERIAL_LEN; i++)
    {
        v[i] = (uint8_t)'0';                       /* 좌측 0 패딩 */
    }
    (void)memcpy(&v[APP_DEVCFG_SERIAL_LEN - len], p_asciiDigits, len);

    (void)memset(&dev, 0, sizeof(dev));
    if (App_DeviceConfigLoad(&dev) != APP_STATUS_OK)
    {
        App_DeviceConfigSetDefaults(&dev);
    }

    if (memcmp(dev.app.serialNo, v, (size_t)APP_DEVCFG_SERIAL_LEN) == 0)
    {
        return APP_STATUS_OK;
    }

    (void)memcpy(dev.app.serialNo, v, (size_t)APP_DEVCFG_SERIAL_LEN);
    APP_LOGN("STOR", "[DevSerialSN] stored %.6s (input \"%s\")", (const char *)v, p_asciiDigits);
    return App_DeviceConfigSave(&dev);
}

/* [SERIAL-GATE 2026-12-02] 일련번호 주입 완료 여부.
 *
 * 판정: serialNo 6자리가 모두 '0'~'9' 이면서 전부 0 은 아닐 때 주입된 것으로 본다.
 *  - 미주입 장치는 SetDefaults 가 memset(0) 만 하므로 0x00 이 남는다(숫자 아님).
 *  - "000000" 은 SetSerialFromAscii 가 거부하므로 실제 주입값으로 나타나지 않는다.
 * 별도 마커 필드를 두지 않아 device config 48B 배치가 그대로 유지된다.
 * 이 함수는 업체 이니셜 A/F 판정에만 쓰이며 UL 여부에는 관여하지 않는다. */
uint8_t App_DeviceConfigIsSerialInjected(void)
{
    AppDeviceConfig_t dev;
    uint8_t i;
    uint8_t allZero = 1u;

    (void)memset(&dev, 0, sizeof(dev));

    if (App_DeviceConfigLoad(&dev) != APP_STATUS_OK)
    {
        return APP_FALSE;                  /* 읽기 실패 -> 미주입으로 표시(안전측) */
    }

    for (i = 0u; i < (uint8_t)APP_DEVCFG_SERIAL_LEN; i++)
    {
        if ((dev.app.serialNo[i] < '0') || (dev.app.serialNo[i] > '9'))
        {
            return APP_FALSE;              /* 미주입(0x00 / 0xFF) */
        }
        if (dev.app.serialNo[i] != '0')
        {
            allZero = 0u;
        }
    }
    return (allZero != 0u) ? APP_FALSE : APP_TRUE;
}

AppStatus_t App_DeviceConfigGetSerialAscii(char *p_out, uint16_t outSize)
{
    AppDeviceConfig_t dev;
    uint8_t i;

    APP_RETURN_IF_FALSE((p_out != NULL) && (outSize > (uint16_t)APP_DEVCFG_SERIAL_LEN),
                        APP_STATUS_INVALID_PARAM);
    p_out[0] = '\0';

    (void)memset(&dev, 0, sizeof(dev));
    if (App_DeviceConfigLoad(&dev) != APP_STATUS_OK)
    {
        return APP_STATUS_NOT_INITIALIZED;
    }

    for (i = 0u; i < (uint8_t)APP_DEVCFG_SERIAL_LEN; i++)
    {
        if ((dev.app.serialNo[i] < '0') || (dev.app.serialNo[i] > '9'))
        {
            return APP_STATUS_NOT_INITIALIZED;   /* 미주입 */
        }
        p_out[i] = (char)dev.app.serialNo[i];
    }
    p_out[APP_DEVCFG_SERIAL_LEN] = '\0';
    return APP_STATUS_OK;
}

AppStatus_t App_DeviceConfigSetCachedRsrp(int16_t rsrpDbm, uint32_t dayKey)
{
    AppDeviceConfig_t dev;
    uint8_t enc;

    if ((rsrpDbm < -160) || (rsrpDbm > 20))
    {
        return APP_STATUS_INVALID_PARAM;
    }
    enc = (uint8_t)((int16_t)rsrpDbm + 128);

    (void)memset(&dev, 0, sizeof(dev));
    if (App_DeviceConfigLoad(&dev) != APP_STATUS_OK)
    {
        App_DeviceConfigSetDefaults(&dev);
    }

    if ((dev.app.rsrpDbm == enc) &&
        (dev.app.rsrpDayKey == (uint8_t)(dayKey & 0xFFu)))
    {
        return APP_STATUS_OK;
    }

    dev.app.rsrpDbm = enc;
    dev.app.rsrpDayKey = (uint8_t)(dayKey & 0xFFu);
    APP_LOGN("STOR", "[RsrpCache] %d dBm (dayKey=0x%02X) stored",
             (int)rsrpDbm, (unsigned)(dayKey & 0xFFu));
    return App_DeviceConfigSave(&dev);
}

AppStatus_t App_DeviceConfigGetCachedRsrp(int16_t *p_rsrpDbm, uint32_t *p_dayKey)
{
    AppDeviceConfig_t dev;
    uint8_t enc;

    APP_RETURN_IF_FALSE(p_rsrpDbm != NULL, APP_STATUS_INVALID_PARAM);

    (void)memset(&dev, 0, sizeof(dev));
    if (App_DeviceConfigLoad(&dev) != APP_STATUS_OK)
    {
        return APP_STATUS_NOT_INITIALIZED;
    }

    enc = dev.app.rsrpDbm;
    if (enc == 0xFFu)
    {
        return APP_STATUS_NOT_INITIALIZED;
    }

    *p_rsrpDbm = (int16_t)((int16_t)enc - 128);
    if (p_dayKey != NULL)
    {
        *p_dayKey = (uint32_t)dev.app.rsrpDayKey;
    }
    return APP_STATUS_OK;
}

/* ============================================================
 *  [METER-KIND 2026-12-03] 지원 계량기 종류 (런타임 선택/저장)
 * ============================================================ */
#define APP_METER_KIND_CACHE_INVALID   (0xFFu)

static uint8_t s_appMeterKindCache = APP_METER_KIND_CACHE_INVALID;

const char *App_DeviceConfigMeterKindName(uint8_t kind)
{
    return (kind == (uint8_t)APP_METER_KIND_SC1XXX) ? "sc1xx" : "meter";
}

uint8_t App_DeviceConfigGetMeterKind(void)
{
    AppDeviceConfig_t dev;

    if (s_appMeterKindCache == APP_METER_KIND_CACHE_INVALID)
    {
        /* [METER-KIND-DEFAULT 2026-12-30] 폴백 기본값도 빌드 설정을 따른다.
         * 종전 하드코딩 APP_METER_KIND_NORMAL 을 APP_METER_KIND_DEFAULT 로 교체. */
        AppStatus_t loadSt;
        s_appMeterKindCache = (uint8_t)APP_METER_KIND_DEFAULT;
        (void)memset(&dev, 0, sizeof(dev));

        loadSt = App_DeviceConfigLoad(&dev);
        if (loadSt == APP_STATUS_OK)
        {
            if (((dev.ioFlags & APP_DEVCFG_IOFLAG_METER_KIND_VALID) != 0u) &&
                (dev.meterKind <= (uint8_t)APP_METER_KIND_SC1XXX))
            {
                /* [METER-KIND-VALID] 마커(bit2)가 세워진 저장값만 신뢰한다.
                 * 레이아웃/사이즈 변경 없음(ioFlags 기존 바이트의 bit2 사용). */
                s_appMeterKindCache = dev.meterKind;
            }
            else
            {
                /* [METER-KIND-MATERIALIZE 2026-12-30] 유효 슬롯인데 마커 없는 구
                 * 레코드(구 펌웨어가 만든 meterKind=0 포함): 빌드 기본값으로 결정한
                 * 값을 딱 1회 EEPROM 에 write-back 해서 표시값(PC tool)=저장값=동작값
                 * 으로 수렴시킨다. 슬롯 시퀀스 1 증가(4슬롯 로테이션). 이후 부팅부터는
                 * 마커 있는 저장값으로 읽히므로 재기록되지 않는다. 로드 실패(슬롯
                 * 없음/손상) 시에는 쓰지 않고 SimGuard/프로비저닝 흐름에 맡긴다.
                 *
                 * [THRESH-MATERIALIZE 2026-12-30] 임계값도 같은 1회 기록에 포함한다.
                 * getter(App_DeviceConfigGetCommThresholds)는 commTuneMarker!=0xD5
                 * 인 저장값을 이미 신뢰하지 않으므로 동작은 안전하지만, EEPROM 원본
                 * 바이트(구 펌웨어 잔재 0/쓰레기)와의 불일치가 남는다. 여기서 빌드
                 * 기본값+마커(0xD5)를 함께 기록해 덤프/PC tool 값도 수렴시킨다.
                 * 사용자가 MCLI/NFC로 설정한 임계값은 마커가 세워져 있으므로 이
                 * 분기에 들어오지 않는다(덮어쓰기 없음). */
                uint8_t threshMat = 0u;

                dev.meterKind = (uint8_t)APP_METER_KIND_DEFAULT;
                dev.ioFlags   = (uint8_t)(dev.ioFlags | APP_DEVCFG_IOFLAG_METER_KIND_VALID);

                if (dev.commTuneMarker != APP_DEVCFG_COMMTUNE_MARKER)
                {
                    dev.rsrpWeakDbm        = (int8_t)APP_COMM_RSRP_WEAK_DBM;
                    dev.rssiWeakDbm        = (int8_t)APP_COMM_RSSI_WEAK_DBM;
                    dev.rsrpExtremeWeakDbm = (int8_t)APP_COMM_EXTREME_WEAK_RSRP_DBM;
                    dev.preAttachAbortRsrp = (int8_t)APP_BC95_PRE_ATTACH_ABORT_RSRP_DBM;
                    dev.preAttachAbortRssi = (int8_t)APP_BC95_PRE_ATTACH_ABORT_RSSI_DBM;
                    dev.recoverMarginDb    = (uint8_t)APP_COMM_SIGNAL_RECOVER_MARGIN_DB;
                    dev.snrExtremeWeakDb   = (int8_t)APP_COMM_EXTREME_WEAK_SNR_DB;
                    dev.commTuneMarker     = APP_DEVCFG_COMMTUNE_MARKER;
                    threshMat = 1u;
                }

                if (App_DeviceConfigSave(&dev) == APP_STATUS_OK)
                {
                    APP_LOGN("MSTOR", "[MeterKind] marker absent -> default(%s) written to EEPROM%s",
                             App_DeviceConfigMeterKindName(s_appMeterKindCache),
                             (threshMat != 0u) ? " (+comm thresholds)" : "");
                }
            }
        }
    }
    return s_appMeterKindCache;
}

AppStatus_t App_DeviceConfigSetMeterKind(uint8_t kind)
{
    AppDeviceConfig_t dev;
    AppStatus_t status;

    if (kind > (uint8_t)APP_METER_KIND_SC1XXX)
    {
        return APP_STATUS_INVALID_PARAM;
    }

    (void)memset(&dev, 0, sizeof(dev));
    status = App_DeviceConfigLoad(&dev);
    if (status != APP_STATUS_OK)
    {
        /* 슬롯이 없으면 기본값으로 시작해 새로 저장한다. */
        App_DeviceConfigSetDefaults(&dev);
    }
    dev.meterKind = kind;
    /* [METER-KIND-VALID] 사용자 설정 확정 -> 마커를 세워 저장. 이후 로드에서는
     * 이 값이 빌드 기본값보다 우선한다. */
    dev.ioFlags = (uint8_t)(dev.ioFlags | APP_DEVCFG_IOFLAG_METER_KIND_VALID);
    status = App_DeviceConfigSave(&dev);
    if (status == APP_STATUS_OK)
    {
        s_appMeterKindCache = kind;
    }
    return status;
}

/* ============================================================
 *  [BUZZER-POLICY 2026-12-03] 부저 사용 on/off (EEPROM ioFlags bit0)
 * ============================================================ */
#define APP_BUZZER_EN_CACHE_INVALID   (0xFFu)

static uint8_t s_appBuzzerEnCache = APP_BUZZER_EN_CACHE_INVALID;

uint8_t App_DeviceConfigGetBuzzerEnabled(void)
{
    AppDeviceConfig_t dev;

    if (s_appBuzzerEnCache == APP_BUZZER_EN_CACHE_INVALID)
    {
        s_appBuzzerEnCache = ((APP_BUZZER_ENABLE_DEFAULT) == APP_TRUE) ? APP_TRUE : APP_FALSE;

        (void)memset(&dev, 0, sizeof(dev));
        if (App_DeviceConfigLoad(&dev) == APP_STATUS_OK)
        {
            /* VALID 마커가 있는 기록만 신뢰한다. 0x00 은 구 펌웨어의 미설정 상태다. */
            if ((dev.ioFlags & APP_DEVCFG_IOFLAG_VALID) != 0u)
            {
                s_appBuzzerEnCache = ((dev.ioFlags & APP_DEVCFG_IOFLAG_BUZZER_EN) != 0u) ? APP_TRUE : APP_FALSE;
            }
        }
    }
    return s_appBuzzerEnCache;
}

AppStatus_t App_DeviceConfigSetBuzzerEnabled(uint8_t enable)
{
    AppDeviceConfig_t dev;
    AppStatus_t status;

    if ((enable != APP_TRUE) && (enable != APP_FALSE))
    {
        return APP_STATUS_INVALID_PARAM;
    }

    (void)memset(&dev, 0, sizeof(dev));
    status = App_DeviceConfigLoad(&dev);
    if (status != APP_STATUS_OK)
    {
        /* 슬롯이 없으면 기본값으로 시작해 새로 저장한다. */
        App_DeviceConfigSetDefaults(&dev);
    }

    if (enable == APP_TRUE)
    {
        dev.ioFlags = (uint8_t)(dev.ioFlags | APP_DEVCFG_IOFLAG_VALID | APP_DEVCFG_IOFLAG_BUZZER_EN);
    }
    else
    {
        dev.ioFlags = (uint8_t)((dev.ioFlags & (uint8_t)(~APP_DEVCFG_IOFLAG_BUZZER_EN)) | APP_DEVCFG_IOFLAG_VALID);
    }

    status = App_DeviceConfigSave(&dev);
    if (status == APP_STATUS_OK)
    {
        s_appBuzzerEnCache = enable;
    }
    return status;
}

void App_DeviceConfigDump(const AppDeviceConfig_t *p_config)
{
    if (p_config == NULL)
    {
        APP_LOGW("CFG", "dump: null");
        return;
    }

    APP_LOGI("CFG", "===== Device Config =====");
    APP_LOGI("CFG", "  layout version: %u (size=%lubyte)",
             (unsigned)p_config->cfgVersion, (unsigned long)sizeof(AppDeviceConfig_t));

    /* reserved 영역 중 0이 아닌 바이트만 표시 (디버깅용) */
    #ifdef DEBUG
    {
        uint32_t i;
        for (i = 0u; i < (uint32_t)sizeof(p_config->raw); i++)
        {
            if (p_config->raw[i] != 0u)
            {
                APP_LOGD("CFG", "  devcfg[%lu]    : 0x%02X", (unsigned long)i, p_config->raw[i]);
            }
        }
    }
#endif

    APP_LOGI("CFG", "  slot(idx=%u, seq=%u)",
             (unsigned)g_appDeviceConfigRegion.latestSlotIndex,
             (unsigned)g_appDeviceConfigRegion.latestSeq);
}

/* ================================================================
 *  [WEAK-REPORT 2026-12-04] 약전계 보고 주기
 *  적응 통신 알고리즘(사다리)의 기준값. EEPROM nfc.commWeakReport 에 저장한다.
 *  commMarker(0xC7) 가 유효할 때만 읽고, 아니면 컴파일 기본값(4h)을 쓴다.
 * ================================================================ */
static uint8_t app_devcfg_is_supported_report_hours(uint8_t hours)
{
    switch (hours)
    {
        case 1u: case 2u: case 3u: case 4u:
        case 6u: case 8u: case 12u: case 24u:
            return APP_TRUE;
        default:
            return APP_FALSE;
    }
}

uint8_t App_DeviceConfigGetWeakReportHours(void)
{
    AppDeviceConfig_t dev;

    (void)memset(&dev, 0, sizeof(dev));
    if ((App_DeviceConfigLoad(&dev) == APP_STATUS_OK) &&
        (dev.nfc.commMarker == APP_DEVCFG_COMM_MARKER) &&
        (app_devcfg_is_supported_report_hours(dev.nfc.commWeakReport) == APP_TRUE))
    {
        return dev.nfc.commWeakReport;
    }
    return (uint8_t)APP_COMM_ADAPTIVE_WEAK_REPORT_HOURS;
}

AppStatus_t App_DeviceConfigSetWeakReportHours(uint8_t hours)
{
    AppDeviceConfig_t dev;
    AppStatus_t status;

    if (app_devcfg_is_supported_report_hours(hours) != APP_TRUE)
    {
        return APP_STATUS_INVALID_PARAM;
    }

    (void)memset(&dev, 0, sizeof(dev));
    status = App_DeviceConfigLoad(&dev);
    if (status != APP_STATUS_OK)
    {
        App_DeviceConfigSetDefaults(&dev);
    }

    dev.nfc.commWeakReport = hours;
    dev.nfc.commMarker     = APP_DEVCFG_COMM_MARKER;

    return App_DeviceConfigSave(&dev);
}
