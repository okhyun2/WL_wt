#include "app_nfc_seoul_format.h"

#include <string.h>
#include <stddef.h>

#include "app_build_config.h"
#include "app_fsm.h"
#include "app_util.h"
#include "app_hw.h"
#include "app_log.h"
#include "app_meter_server_format.h"
#include "app_meter_storage.h"
#include "nfc_user_command.h"

static NFC_NTP53321_Handle_t *g_appNfcSeoulTag;
static uint8_t g_appNfcSeoulAttached;
static uint8_t g_appNfcSeoulPayloadDirty;
static uint8_t g_appNfcSeoulSramSyncPending;
static uint8_t g_appNfcSeoulLiveRecordValid;
static AppMeterStorageRecord_t g_appNfcSeoulLiveRecord;
static uint8_t g_appNfcSeoulLastGoodSnapshotValid;
static AppNfcSeoulSnapshot_t g_appNfcSeoulLastGoodSnapshot;
static AppNfcSeoulDebugInfo_t g_appNfcSeoulDebugInfo;
static const AppNfcSeoulLayer1Info_t g_appNfcSeoulLayer1Info = {
    APP_NFC_SEOUL_FORMAT_VERSION,
    APP_NFC_SEOUL_LAYER1_READ_ONLY,
    APP_NFC_SEOUL_LAYER2_PATENT_SUPPORTED,
    0u
};
#if (APP_NFC_TEST_MODE_FIELD_REFRESH_ENABLE == 1u)
static uint32_t g_appNfcSeoulTestModeLastRefreshTickMs;
static uint8_t g_appNfcSeoulTestModeCounter;
#endif

static void App_NfcSeoulDebugStorePayload(uint8_t *p_dst, uint8_t *p_lengthDst, const uint8_t *p_src, uint8_t srcLength)
{
    uint8_t copyLength;

    if ((p_dst == NULL) || (p_lengthDst == NULL))
    {
        return;
    }

    copyLength = srcLength;
    if (copyLength > 64u)
    {
        copyLength = 64u;
    }

    if ((p_src != NULL) && (copyLength != 0u))
    {
        (void)memcpy(p_dst, p_src, copyLength);
    }
    if (copyLength < 64u)
    {
        (void)memset(&p_dst[copyLength], 0, (uint32_t)(64u - copyLength));
    }
    *p_lengthDst = copyLength;
}

static void App_NfcSeoulDebugRecordRequest(const uint8_t *p_payload, uint8_t payloadLength, uint8_t readSource)
{
    g_appNfcSeoulDebugInfo.initialized = APP_TRUE;
    g_appNfcSeoulDebugInfo.lastReadSource = readSource;
    g_appNfcSeoulDebugInfo.lastTickMs = HAL_GetTick();
    g_appNfcSeoulDebugInfo.requestCount++;
    g_appNfcSeoulDebugInfo.lastHandled = APP_FALSE;
    g_appNfcSeoulDebugInfo.lastCommRequested = APP_FALSE;
    g_appNfcSeoulDebugInfo.lastResponseCmd1 = 0u;
    g_appNfcSeoulDebugInfo.lastResponseCmd2 = 0u;
    g_appNfcSeoulDebugInfo.lastStatus = (uint8_t)APP_STATUS_OK;
    App_NfcSeoulDebugStorePayload(g_appNfcSeoulDebugInfo.lastRequest,
                                  &g_appNfcSeoulDebugInfo.lastRequestLength,
                                  p_payload,
                                  payloadLength);
    g_appNfcSeoulDebugInfo.lastRequestCmd1 = (payloadLength >= 1u) ? p_payload[0] : 0u;
    g_appNfcSeoulDebugInfo.lastRequestCmd2 = (payloadLength >= 2u) ? p_payload[1] : 0u;
}

static void App_NfcSeoulDebugRecordResponse(const uint8_t *p_payload, uint8_t payloadLength, uint8_t handled, uint8_t commRequested, AppStatus_t status)
{
    g_appNfcSeoulDebugInfo.initialized = APP_TRUE;
    g_appNfcSeoulDebugInfo.lastTickMs = HAL_GetTick();
    g_appNfcSeoulDebugInfo.responseCount++;
    g_appNfcSeoulDebugInfo.lastHandled = handled;
    g_appNfcSeoulDebugInfo.lastCommRequested = commRequested;
    g_appNfcSeoulDebugInfo.lastStatus = (uint8_t)status;
    App_NfcSeoulDebugStorePayload(g_appNfcSeoulDebugInfo.lastResponse,
                                  &g_appNfcSeoulDebugInfo.lastResponseLength,
                                  p_payload,
                                  payloadLength);
    g_appNfcSeoulDebugInfo.lastResponseCmd1 = (payloadLength >= 1u) ? p_payload[0] : 0u;
    g_appNfcSeoulDebugInfo.lastResponseCmd2 = (payloadLength >= 2u) ? p_payload[1] : 0u;
}

static void App_NfcSeoulFillUnknown(uint8_t *p_buf, uint8_t length)
{
    if (p_buf == NULL)
    {
        return;
    }

    (void)memset(p_buf, 0xFF, length);
}

static void App_NfcSeoulEncodeBcdBe(uint32_t value, uint8_t *p_out, uint8_t digitBytes)
{
    uint8_t i;

    for (i = 0u; i < digitBytes; i++)
    {
        uint8_t low;
        uint8_t high;

        low = (uint8_t)(value % 10u);
        value /= 10u;
        high = (uint8_t)(value % 10u);
        value /= 10u;

        p_out[(digitBytes - 1u) - i] = (uint8_t)((high << 4) | low);
    }
}

static AppStatus_t App_NfcSeoulLoadOptions(AppMeterServerFormatOptions_t *p_options)
{
    return App_UtilLoadMeterServerOptionsWithDefaults(p_options);
}

static void App_NfcSeoulLogLayer1Profile(const AppNfcSeoulSnapshot_t *p_snapshot,
                                         uint8_t responseCmd)
{
    if (p_snapshot == NULL)
    {
        return;
    }

    APP_LOGI("NFC",
             "[L1] cmd=0x%02X fmt=0x%02X ro=%u p2=%u rec=%u comm=%u bat=0x%02X",
             (unsigned int)responseCmd,
             (unsigned int)g_appNfcSeoulLayer1Info.snapshotFormatVersion,
             (unsigned int)g_appNfcSeoulLayer1Info.readOnlyLayer1,
             (unsigned int)g_appNfcSeoulLayer1Info.patentLayer2Supported,
             (unsigned int)p_snapshot->recordCount,
             (unsigned int)p_snapshot->commState,
             (unsigned int)p_snapshot->battery);
}

static void App_NfcSeoulPrintSnapshot(const AppNfcSeoulSnapshot_t *p_snapshot)
{
    uint32_t meterId;
    uint32_t reading;
    uint16_t rsrp;

    if (p_snapshot == NULL)
    {
        APP_LOGE("NFC", "snapshot print: null");
        return;
    }

    meterId = App_UtilReadU32Be(p_snapshot->meterIdBcd);
    reading = App_UtilReadU32Be(p_snapshot->reading);
    rsrp    = App_UtilReadU16Be(p_snapshot->rsrp);

    APP_LOGI("NFC", "----- Seoul Snapshot -----");
    APP_LOGI("NFC",
             "meterIdBcd=%02X%02X%02X%02X reading=%lu recordCount=%u",
             (unsigned int)p_snapshot->meterIdBcd[0],
             (unsigned int)p_snapshot->meterIdBcd[1],
             (unsigned int)p_snapshot->meterIdBcd[2],
             (unsigned int)p_snapshot->meterIdBcd[3],
             (unsigned long)reading,
             (unsigned int)p_snapshot->recordCount);

    APP_LOGI("NFC",
             "reportTime=%02u/%02u/%02u %02u:%02u:%02u",
             (unsigned int)p_snapshot->reportTime[0],
             (unsigned int)p_snapshot->reportTime[1],
             (unsigned int)p_snapshot->reportTime[2],
             (unsigned int)p_snapshot->reportTime[3],
             (unsigned int)p_snapshot->reportTime[4],
             (unsigned int)p_snapshot->reportTime[5]);

    APP_LOGI("NFC",
             "readingTime=%02u/%02u/%02u %02u:%02u:%02u",
             (unsigned int)p_snapshot->readingTime[0],
             (unsigned int)p_snapshot->readingTime[1],
             (unsigned int)p_snapshot->readingTime[2],
             (unsigned int)p_snapshot->readingTime[3],
             (unsigned int)p_snapshot->readingTime[4],
             (unsigned int)p_snapshot->readingTime[5]);

    APP_LOGI("NFC",
             "rd=%02X %02X %02X %02X id=%02X %02X %02X %02X",
             (unsigned int)p_snapshot->reading[0],
             (unsigned int)p_snapshot->reading[1],
             (unsigned int)p_snapshot->reading[2],
             (unsigned int)p_snapshot->reading[3],
             (unsigned int)p_snapshot->meterIdBcd[0],
             (unsigned int)p_snapshot->meterIdBcd[1],
             (unsigned int)p_snapshot->meterIdBcd[2],
             (unsigned int)p_snapshot->meterIdBcd[3]);

    APP_LOGI("NFC",
             "mcode=0x%02X calDec=0x%02X alarm=0x%02X",
             (unsigned int)p_snapshot->meterCode,
             (unsigned int)p_snapshot->caliberDecimal,
             (unsigned int)p_snapshot->alarmStatus);

    APP_LOGI("NFC",
             "tid=%02X%02X%02X%02X fw=%u.%u fmt=0x%02X",
             (unsigned int)p_snapshot->terminalId[0],
             (unsigned int)p_snapshot->terminalId[1],
             (unsigned int)p_snapshot->terminalId[2],
             (unsigned int)p_snapshot->terminalId[3],
             (unsigned int)p_snapshot->firmwareVersion[0],
             (unsigned int)p_snapshot->firmwareVersion[1],
             (unsigned int)p_snapshot->formatVersion);

    APP_LOGI("NFC",
             "rsrp=0x%04X ack=0x%02X car=0x%02X mdm=0x%02X bat=0x%02X comm=0x%02X",
             (unsigned int)rsrp,
             (unsigned int)p_snapshot->ackCount,
             (unsigned int)p_snapshot->carrier,
             (unsigned int)p_snapshot->modemStatus,
             (unsigned int)p_snapshot->battery,
             (unsigned int)p_snapshot->commState);

    APP_LOGI("NFC",
             "alarm bits: overflow=%u reverse=%u leak=%u",
             (unsigned int)((p_snapshot->alarmStatus & APP_METER_STORAGE_STATUS_OVERFLOW) != 0u),
             (unsigned int)((p_snapshot->alarmStatus & APP_METER_STORAGE_STATUS_REVERSE_FLOW) != 0u),
             (unsigned int)((p_snapshot->alarmStatus & APP_METER_STORAGE_STATUS_LEAK) != 0u));

    APP_LOGI("NFC",
             "commState=%s meterIdBe=0x%08lX",
             (p_snapshot->commState == APP_NFC_SEOUL_COMM_ON)    ? "ON" :
             (p_snapshot->commState == APP_NFC_SEOUL_COMM_BUSY)  ? "BUSY" :
             (p_snapshot->commState == APP_NFC_SEOUL_COMM_STALE) ? "STALE" : "OFF",
             (unsigned long)meterId);
}

static void App_NfcSeoulApplyRecordToSnapshot(AppNfcSeoulSnapshot_t *p_snapshot,
                                              const AppMeterStorageRecord_t *p_record)
{
    if ((p_snapshot == NULL) || (p_record == NULL))
    {
        return;
    }

    /* [NFC-PLACEHOLDER 2026-12-16] 검침 실패(placeholder) 레코드는 기물번호/검침값/
     * 구경소수점 필드를 채우지 않는다.
     * 배경(실기 15:38:37 가속 로그): 계량기 응답 타임아웃(status=13) 시 치환 레코드가
     * 저장되고, 그 값(meterId=0xFFFFFFFF reading=0xFFFFFFFF caldec=0xFF)이 그대로
     * 스냅샷에 실려 외부 리더가 기물번호 "94967295" / 검침값 "4294967295" 를 읽었다.
     * 종전에는 commState 만 OFF 로 바꾸고 신원/검침 필드는 덮어썼다.
     * 이제 실패 시각만 남기고 나머지는 호출자가 채운 last-good 값을 유지한다. */
    if ((p_record->flags & APP_METER_STORAGE_FLAG_READ_FAILED) != 0u)
    {
        if ((p_record->flags & APP_METER_STORAGE_FLAG_TIME_VALID) != 0u)
        {
            (void)memcpy(p_snapshot->reportTime, p_record->ts, sizeof(p_record->ts));
        }
        p_snapshot->commState = APP_NFC_SEOUL_COMM_OFF;
        return;
    }

    App_NfcSeoulEncodeBcdBe(p_record->meterId,
                            p_snapshot->meterIdBcd,
                            (uint8_t)sizeof(p_snapshot->meterIdBcd));
    App_UtilPutU32Be(p_snapshot->reading, p_record->readingScaled);
    p_snapshot->caliberDecimal = p_record->caliberDecimal;
    p_snapshot->alarmStatus = (uint8_t)(p_record->meterStatus &
                                        (APP_METER_STORAGE_STATUS_OVERFLOW |
                                         APP_METER_STORAGE_STATUS_REVERSE_FLOW |
                                         APP_METER_STORAGE_STATUS_LEAK));

    if ((p_record->flags & APP_METER_STORAGE_FLAG_TIME_VALID) != 0u)
    {
        (void)memcpy(p_snapshot->reportTime, p_record->ts, sizeof(p_record->ts));
        (void)memcpy(p_snapshot->readingTime, p_record->ts, sizeof(p_record->ts));
    }

    p_snapshot->commState = APP_NFC_SEOUL_COMM_ON;
}

static void App_NfcSeoulCopyMeterFields(AppNfcSeoulSnapshot_t *p_dst,
                                        const AppNfcSeoulSnapshot_t *p_src)
{
    if ((p_dst == NULL) || (p_src == NULL))
    {
        return;
    }

    (void)memcpy(p_dst->meterIdBcd,  p_src->meterIdBcd,  sizeof(p_dst->meterIdBcd));
    (void)memcpy(p_dst->reportTime,  p_src->reportTime,  sizeof(p_dst->reportTime));
    (void)memcpy(p_dst->readingTime, p_src->readingTime, sizeof(p_dst->readingTime));
    (void)memcpy(p_dst->reading,     p_src->reading,     sizeof(p_dst->reading));

    p_dst->caliberDecimal = p_src->caliberDecimal;
    p_dst->meterCode      = p_src->meterCode;
    p_dst->alarmStatus    = p_src->alarmStatus;
}

static void App_NfcSeoulUpdateLastGoodSnapshot(const AppNfcSeoulSnapshot_t *p_snapshot)
{
    if (p_snapshot == NULL)
    {
        return;
    }

    App_NfcSeoulCopyMeterFields(&g_appNfcSeoulLastGoodSnapshot, p_snapshot);
    g_appNfcSeoulLastGoodSnapshotValid = APP_TRUE;
}

static void App_NfcSeoulApplyLastGoodSnapshot(AppNfcSeoulSnapshot_t *p_snapshot)
{
    if ((p_snapshot == NULL) || (g_appNfcSeoulLastGoodSnapshotValid != APP_TRUE))
    {
        return;
    }

    App_NfcSeoulCopyMeterFields(p_snapshot, &g_appNfcSeoulLastGoodSnapshot);
    p_snapshot->commState = APP_NFC_SEOUL_COMM_STALE;

    APP_LOGW("NFC",
             "Seoul snapshot using last-good cache meterId=%02X%02X%02X%02X",
             (unsigned int)p_snapshot->meterIdBcd[0],
             (unsigned int)p_snapshot->meterIdBcd[1],
             (unsigned int)p_snapshot->meterIdBcd[2],
             (unsigned int)p_snapshot->meterIdBcd[3]);
}

/* [NFC-PLACEHOLDER 2026-12-16] 최신 레코드가 검침 실패일 때, 저장소를 뒤로 훑어
 * 가장 최근의 정상 레코드로 신원/검침 필드를 채운다. last-good 캐시가 비어 있는
 * 경우(부팅 직후 첫 조회)를 위한 보조 경로다.
 * 최대 APP_NFC_SEOUL_GOOD_SCAN_MAX 슬롯만 본다 - 24B 읽기 수 회로 끝난다. */
#define APP_NFC_SEOUL_GOOD_SCAN_MAX    (8u)

static void App_NfcSeoulApplyRecentGoodRecord(AppNfcSeoulSnapshot_t *p_snapshot,
                                              const AppMeterStorageInfo_t *p_info)
{
    AppMeterStorageRecord_t older;
    uint8_t reportTimeBackup[6];
    uint8_t commStateBackup;
    uint8_t step;

    if ((p_snapshot == NULL) || (p_info == NULL) || (p_info->count < 2u))
    {
        return;
    }

    (void)memcpy(reportTimeBackup, p_snapshot->reportTime, sizeof(reportTimeBackup));
    commStateBackup = p_snapshot->commState;

    for (step = 1u; (step < p_info->count) && (step <= APP_NFC_SEOUL_GOOD_SCAN_MAX); step++)
    {
        uint8_t logical = (uint8_t)(p_info->count - 1u - step);

        (void)memset(&older, 0, sizeof(older));
        if (App_MeterStorageReadAt(logical, &older) != APP_STATUS_OK)
        {
            continue;
        }
        if ((older.flags & APP_METER_STORAGE_FLAG_READ_FAILED) != 0u)
        {
            continue;
        }
        App_NfcSeoulApplyRecordToSnapshot(p_snapshot, &older);
        (void)memcpy(p_snapshot->reportTime, reportTimeBackup, sizeof(reportTimeBackup));
        p_snapshot->commState = commStateBackup;
        APP_LOGW("NFC", "Seoul snapshot meter fields from recent good record idx=%u seq=%u",
                 (unsigned int)logical, (unsigned int)older.seq);
        return;
    }
}

static void App_NfcSeoulBuildSnapshot(AppNfcSeoulSnapshot_t *p_snapshot)
{
    AppMeterServerFormatOptions_t options;
    AppMeterStorageInfo_t info;
    AppMeterStorageRecord_t record;
    AppStatus_t infoStatus = APP_STATUS_NOT_INITIALIZED;
    AppStatus_t readStatus = APP_STATUS_NOT_INITIALIZED;
    uint16_t rsrpValue;
    uint8_t hasRecord;

    if (p_snapshot == NULL)
    {
        return;
    }

    (void)memset(p_snapshot, 0, sizeof(*p_snapshot));
    App_NfcSeoulFillUnknown(p_snapshot->meterIdBcd, (uint8_t)sizeof(p_snapshot->meterIdBcd));
    App_NfcSeoulFillUnknown(p_snapshot->reportTime, (uint8_t)sizeof(p_snapshot->reportTime));
    App_NfcSeoulFillUnknown(p_snapshot->readingTime, (uint8_t)sizeof(p_snapshot->readingTime));
    App_NfcSeoulFillUnknown(p_snapshot->reading, (uint8_t)sizeof(p_snapshot->reading));
    App_NfcSeoulFillUnknown(p_snapshot->terminalId, (uint8_t)sizeof(p_snapshot->terminalId));
    App_NfcSeoulFillUnknown(p_snapshot->rsrp, (uint8_t)sizeof(p_snapshot->rsrp));

    p_snapshot->meterCode = APP_NFC_SEOUL_METER_CODE_UNKNOWN;
    p_snapshot->firmwareVersion[0] = (uint8_t)APP_FW_VERSION_MAJOR;
    p_snapshot->firmwareVersion[1] = (uint8_t)APP_FW_VERSION_MINOR;
    p_snapshot->formatVersion = APP_NFC_SEOUL_FORMAT_VERSION;
    p_snapshot->ackCount = APP_NFC_SEOUL_ACK_UNKNOWN;
    p_snapshot->carrier = APP_NFC_SEOUL_CARRIER_UNKNOWN;
    p_snapshot->modemStatus = 0x00u;
    p_snapshot->battery = 0xFFu;
    p_snapshot->commState = APP_NFC_SEOUL_COMM_ON;
    p_snapshot->caliberDecimal = 0xFFu;
    p_snapshot->recordCount = 0u;

    (void)memset(&options, 0, sizeof(options));
    if (App_NfcSeoulLoadOptions(&options) == APP_STATUS_OK)
    {
        p_snapshot->battery = options.terminalBattery.value;
        /* [DEV-SERIAL 2026-12-02] 단말기번호(10 ASCII) 끝 4자리 = 일련번호 하위 4자리 */
        memcpy(p_snapshot->terminalId, &options.deviceSerial[APP_DEVICE_SERIAL_LEN - 4u], (uint8_t)sizeof(p_snapshot->terminalId));

        if (App_UtilIsAllZero(options.wirelessQuality, (uint8_t)sizeof(options.wirelessQuality)) != APP_TRUE)
        {
            rsrpValue = App_UtilReadU16Le(&options.wirelessQuality[4]);
            App_UtilPutU16Be(p_snapshot->rsrp, rsrpValue);
        }
    }

    hasRecord = APP_FALSE;
    (void)memset(&info, 0, sizeof(info));   /* [NFC-DIAG] GetInfo 실패 시 쓰레기 로그 방지 */
    infoStatus = App_MeterStorageGetInfo(&info);
    if (infoStatus == APP_STATUS_OK)
    {
        p_snapshot->recordCount = info.count;

        if (info.count != 0u)
        {
            readStatus = App_MeterStorageReadAt((uint8_t)(info.count - 1u), &record);
            if (readStatus == APP_STATUS_OK)
            {
                hasRecord = APP_TRUE;
                App_NfcSeoulApplyRecordToSnapshot(p_snapshot, &record);
                if ((record.flags & APP_METER_STORAGE_FLAG_READ_FAILED) == 0u)
                {
                    App_NfcSeoulUpdateLastGoodSnapshot(p_snapshot);
                }
                else if (g_appNfcSeoulLastGoodSnapshotValid == APP_TRUE)
                {
                    /* [NFC-PLACEHOLDER 2026-12-16] 최신 레코드가 검침 실패다.
                     * 신원/검침 필드는 last-good 값으로 되돌리고 실패 시각만 남긴다. */
                    App_NfcSeoulCopyMeterFields(p_snapshot, &g_appNfcSeoulLastGoodSnapshot);
                    (void)memcpy(p_snapshot->reportTime, record.ts, sizeof(record.ts));
                    p_snapshot->commState = APP_NFC_SEOUL_COMM_OFF;
                }
                else
                {
                    /* last-good 캐시가 비어 있는 경우(부팅 직후 첫 조회). */
                    App_NfcSeoulApplyRecentGoodRecord(p_snapshot, &info);
                    (void)memcpy(p_snapshot->reportTime, record.ts, sizeof(record.ts));
                    p_snapshot->commState = APP_NFC_SEOUL_COMM_OFF;
                }
            }
        }
    }

    if (g_appNfcSeoulLiveRecordValid == APP_TRUE)
    {
        App_NfcSeoulApplyRecordToSnapshot(p_snapshot, &g_appNfcSeoulLiveRecord);
        if ((g_appNfcSeoulLiveRecord.flags & APP_METER_STORAGE_FLAG_READ_FAILED) == 0u)
        {
            App_NfcSeoulUpdateLastGoodSnapshot(p_snapshot);
        }
        hasRecord = APP_TRUE;
    }

    if (hasRecord != APP_TRUE)
    {
        /* [NFC-DIAG 2026-12-16] 캐시 대체 사유 1줄. 정상이면 이 경로 자체가 실행되지
         * 않는다. readSt 는 ReadAt 을 시도하지 않았으면 NOT_INITIALIZED 로 남는다. */
        APP_LOGW("NFC", "snapshot fallback: infoSt=%d count=%u readSt=%d liveValid=%u lastGood=%u",
                 (int)infoStatus, (unsigned int)info.count, (int)readStatus,
                 (unsigned int)g_appNfcSeoulLiveRecordValid,
                 (unsigned int)g_appNfcSeoulLastGoodSnapshotValid);

        if (g_appNfcSeoulLastGoodSnapshotValid == APP_TRUE)
        {
            App_NfcSeoulApplyLastGoodSnapshot(p_snapshot);
        }
        else
        {
            p_snapshot->commState = APP_NFC_SEOUL_COMM_OFF;
        }
    }
}

static void App_NfcSeoulReadTestTimestamp(uint8_t ts[6])
{
    RTC_TimeTypeDef sTime = {0};
    RTC_DateTypeDef sDate = {0};

    if ((ts == NULL) ||
        (HAL_RTC_GetTime(APP_RTC_HANDLE, &sTime, RTC_FORMAT_BIN) != HAL_OK) ||
        (HAL_RTC_GetDate(APP_RTC_HANDLE, &sDate, RTC_FORMAT_BIN) != HAL_OK))
    {
        return;
    }

    ts[0] = sDate.Year;
    ts[1] = sDate.Month;
    ts[2] = sDate.Date;
    ts[3] = sTime.Hours;
    ts[4] = sTime.Minutes;
    ts[5] = sTime.Seconds;
}

static void App_NfcSeoulApplyTestModeLiveFields(uint8_t *p_payload, uint8_t payloadLength)
{
#if (APP_NFC_TEST_MODE_FIELD_REFRESH_ENABLE == 1u)
    uint8_t ts[6] = {0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu};

    if ((p_payload == NULL) || (payloadLength <= APP_NFC_SEOUL_STOR_RES_RECORD_COUNT_OFFSET))
    {
        return;
    }

    App_NfcSeoulReadTestTimestamp(ts);
    (void)memcpy(&p_payload[APP_NFC_SEOUL_STOR_RES_REPORT_TIME_OFFSET], ts, sizeof(ts));
    (void)memcpy(&p_payload[APP_NFC_SEOUL_STOR_RES_READING_TIME_OFFSET], ts, sizeof(ts));
    p_payload[APP_NFC_SEOUL_STOR_RES_RECORD_COUNT_OFFSET] = g_appNfcSeoulTestModeCounter++;
#else
    (void)p_payload;
    (void)payloadLength;
#endif
}

/* [NFC-AWAKE-BUSY-LITE 2026-11-10] awake(RUN/SLEEP) 기원 busy 응답용 라이트 모드:
 * 1이면 스냅샷 구성(스토리지/캐시 read)과 RT_ALL 실시간 계량기 프로브를
 * 생략한다. awake 세션 진입 시 set, one-shot 종료에서 clear 한다. */
static uint8_t g_appNfcSeoulBusyLite = APP_FALSE;

void App_NfcSeoulBusyLiteSet(uint8_t enable)
{
    g_appNfcSeoulBusyLite = (enable != APP_FALSE) ? APP_TRUE : APP_FALSE;
}

static AppStatus_t App_NfcSeoulBuildResponsePayload(uint8_t cmd2, uint8_t *p_payload, uint8_t payloadCapacity, uint8_t *p_payloadLength)
{
    AppNfcSeoulSnapshot_t snapshot;
    AppMeterStorageRecord_t liveRecord;
    uint8_t cursor;
    AppStatus_t liveStatus;

    APP_LOGI("NFC", "Seoul cmd:0x%02x", cmd2);
    if ((p_payload == NULL) || (p_payloadLength == NULL))
    {
        return APP_STATUS_INVALID_PARAM;
    }

    if (g_appNfcSeoulBusyLite == APP_TRUE)
    {
        /* [NFC-AWAKE-BUSY-LITE] awake 기원 busy 응답은 최소 비용으로:
         * 스토리지/캐시 스냅샷 구성과 RT_ALL 실시간 프로브(UART)를 생략하고
         * 빈 스냅샷 + commState=BUSY 로만 응답한다(응답 NDEF 쓰기는 유지). */
        (void)memset(&snapshot, 0, sizeof(snapshot));
        snapshot.commState = APP_NFC_SEOUL_COMM_BUSY;
        APP_LOGI("NFC", "Seoul busy lite: snapshot/probe skipped (awake-origin)");
    }
    else
    {
        App_NfcSeoulBuildSnapshot(&snapshot);

        if (cmd2 == APP_NFC_SEOUL_CMD_RT_ALL_RES)
        {
            (void)memset(&liveRecord, 0, sizeof(liveRecord));
            liveStatus = App_FsmMeterProbeNoStore("[[NfcRtProbe]]", &liveRecord);
            if (liveStatus == APP_STATUS_OK)
            {
                App_NfcSeoulApplyRecordToSnapshot(&snapshot, &liveRecord);
                /* commState 는 ApplyRecordToSnapshot 이 레코드 READ_FAILED
                 * 플래그에 따라 ON/OFF 를 결정한다 (여기서 강제 ON 으로
                 * 덮어쓰지 않는다). */
                /* "PASS"는 검침값이 유효하다는 뜻으로 읽힌다. 플레이스홀더(검침 실패)
                 * 레코드도 App_FsmMeterProbeNoStore 가 OK 를 반환하므로, 레코드 플래그로
                 * 구분해 사실만 서술한다. */
                if ((liveRecord.flags & APP_METER_STORAGE_FLAG_READ_FAILED) != 0u)
                {
                    APP_LOGW("NFC", "Seoul realtime meter probe completed: meter read failed (placeholder) -> commState=%s",
                             (snapshot.commState == APP_NFC_SEOUL_COMM_OFF) ? "OFF" : "?");
                }
                else
                {
                    APP_LOGI("NFC", "Seoul realtime meter probe PASS (live reading valid)");
                }
            }
            else
            {
                /* 계량기 무응답(미연결 포함): COMM_OFF 로 응답하여 앱이
                 * "계량기 미연결" 상태를 구분해 표시할 수 있도록 한다. */
                snapshot.commState = APP_NFC_SEOUL_COMM_OFF;
                APP_LOGW("NFC", "Seoul realtime meter probe FAIL status=%d (commState=OFF)", (int)liveStatus);
            }
        }
    }

    App_NfcSeoulLogLayer1Profile(&snapshot, cmd2);
    App_NfcSeoulPrintSnapshot(&snapshot);
    App_LogHexDump(APP_LOG_LEVEL_DEBUG, "NFC", (const uint8_t *)&snapshot, sizeof(AppNfcSeoulSnapshot_t));

    cursor = 0u;
    p_payload[cursor++] = APP_NFC_SEOUL_CMD_RES_GROUP;
    p_payload[cursor++] = cmd2;

#define APP_NFC_SEOUL_APPEND(buf_, len_)                                            \
    do                                                                               \
    {                                                                                \
        uint8_t localLen_ = (uint8_t)(len_);                                         \
        if ((uint16_t)cursor + (uint16_t)localLen_ > (uint16_t)payloadCapacity)      \
        {                                                                            \
            return APP_STATUS_BUFFER_OVERFLOW;                                       \
        }                                                                            \
        (void)memcpy(&p_payload[cursor], (buf_), localLen_);                         \
        cursor = (uint8_t)(cursor + localLen_);                                      \
    } while (0)

    switch (cmd2)
    {
        case APP_NFC_SEOUL_CMD_MTR_RES:
            APP_NFC_SEOUL_APPEND(snapshot.meterIdBcd, sizeof(snapshot.meterIdBcd));
            APP_NFC_SEOUL_APPEND(snapshot.reportTime, sizeof(snapshot.reportTime));
            APP_NFC_SEOUL_APPEND(snapshot.readingTime, sizeof(snapshot.readingTime));
            APP_NFC_SEOUL_APPEND(&snapshot.recordCount, 1u);
            APP_NFC_SEOUL_APPEND(snapshot.reading, sizeof(snapshot.reading));
            APP_NFC_SEOUL_APPEND(&snapshot.caliberDecimal, 1u);
            APP_NFC_SEOUL_APPEND(&snapshot.meterCode, 1u);
            APP_NFC_SEOUL_APPEND(snapshot.terminalId, sizeof(snapshot.terminalId));
            APP_NFC_SEOUL_APPEND(snapshot.firmwareVersion, sizeof(snapshot.firmwareVersion));
            APP_NFC_SEOUL_APPEND(&snapshot.formatVersion, 1u);
            APP_NFC_SEOUL_APPEND(&snapshot.battery, 1u);
            APP_NFC_SEOUL_APPEND(&snapshot.commState, 1u);
            break;

        case APP_NFC_SEOUL_CMD_AMI_RES:
        case APP_NFC_SEOUL_CMD_STOR_RES:
            APP_NFC_SEOUL_APPEND(snapshot.meterIdBcd, sizeof(snapshot.meterIdBcd));
            APP_NFC_SEOUL_APPEND(snapshot.reportTime, sizeof(snapshot.reportTime));
            APP_NFC_SEOUL_APPEND(snapshot.readingTime, sizeof(snapshot.readingTime));
            APP_NFC_SEOUL_APPEND(&snapshot.recordCount, 1u);
            APP_NFC_SEOUL_APPEND(snapshot.reading, sizeof(snapshot.reading));
            APP_NFC_SEOUL_APPEND(&snapshot.caliberDecimal, 1u);
            APP_NFC_SEOUL_APPEND(&snapshot.alarmStatus, 1u);
            APP_NFC_SEOUL_APPEND(snapshot.rsrp, sizeof(snapshot.rsrp));
            APP_NFC_SEOUL_APPEND(&snapshot.ackCount, 1u);
            APP_NFC_SEOUL_APPEND(&snapshot.carrier, 1u);
            APP_NFC_SEOUL_APPEND(&snapshot.modemStatus, 1u);
            APP_NFC_SEOUL_APPEND(&snapshot.battery, 1u);
            APP_NFC_SEOUL_APPEND(&snapshot.commState, 1u);
            break;

        case APP_NFC_SEOUL_CMD_RSET_RES:
            APP_NFC_SEOUL_APPEND(snapshot.meterIdBcd, sizeof(snapshot.meterIdBcd));
            APP_NFC_SEOUL_APPEND(snapshot.reportTime, sizeof(snapshot.reportTime));
            APP_NFC_SEOUL_APPEND(snapshot.readingTime, sizeof(snapshot.readingTime));
            APP_NFC_SEOUL_APPEND(&snapshot.recordCount, 1u);
            APP_NFC_SEOUL_APPEND(snapshot.reading, sizeof(snapshot.reading));
            APP_NFC_SEOUL_APPEND(&snapshot.caliberDecimal, 1u);
            APP_NFC_SEOUL_APPEND(&snapshot.battery, 1u);
            APP_NFC_SEOUL_APPEND(&snapshot.commState, 1u);
            break;

        case APP_NFC_SEOUL_CMD_ALL_RES:
            APP_NFC_SEOUL_APPEND(snapshot.meterIdBcd, sizeof(snapshot.meterIdBcd));
            APP_NFC_SEOUL_APPEND(snapshot.reportTime, sizeof(snapshot.reportTime));
            APP_NFC_SEOUL_APPEND(snapshot.readingTime, sizeof(snapshot.readingTime));
            APP_NFC_SEOUL_APPEND(&snapshot.recordCount, 1u);
            APP_NFC_SEOUL_APPEND(snapshot.reading, sizeof(snapshot.reading));
            APP_NFC_SEOUL_APPEND(&snapshot.caliberDecimal, 1u);
            APP_NFC_SEOUL_APPEND(&snapshot.meterCode, 1u);
            APP_NFC_SEOUL_APPEND(snapshot.terminalId, sizeof(snapshot.terminalId));
            APP_NFC_SEOUL_APPEND(snapshot.firmwareVersion, sizeof(snapshot.firmwareVersion));
            APP_NFC_SEOUL_APPEND(&snapshot.formatVersion, 1u);
            APP_NFC_SEOUL_APPEND(&snapshot.alarmStatus, 1u);
            APP_NFC_SEOUL_APPEND(snapshot.rsrp, sizeof(snapshot.rsrp));
            APP_NFC_SEOUL_APPEND(&snapshot.ackCount, 1u);
            APP_NFC_SEOUL_APPEND(&snapshot.carrier, 1u);
            APP_NFC_SEOUL_APPEND(&snapshot.modemStatus, 1u);
            APP_NFC_SEOUL_APPEND(&snapshot.battery, 1u);
            APP_NFC_SEOUL_APPEND(&snapshot.commState, 1u);
            break;

        case APP_NFC_SEOUL_CMD_RT_ALL_RES:
            APP_NFC_SEOUL_APPEND(snapshot.meterIdBcd, sizeof(snapshot.meterIdBcd));
            APP_NFC_SEOUL_APPEND(snapshot.reportTime, sizeof(snapshot.reportTime));
            APP_NFC_SEOUL_APPEND(snapshot.readingTime, sizeof(snapshot.readingTime));
            APP_NFC_SEOUL_APPEND(&snapshot.recordCount, 1u);
            APP_NFC_SEOUL_APPEND(snapshot.reading, sizeof(snapshot.reading));
            APP_NFC_SEOUL_APPEND(&snapshot.caliberDecimal, 1u);
            APP_NFC_SEOUL_APPEND(&snapshot.meterCode, 1u);
            APP_NFC_SEOUL_APPEND(snapshot.terminalId, sizeof(snapshot.terminalId));
            APP_NFC_SEOUL_APPEND(snapshot.firmwareVersion, sizeof(snapshot.firmwareVersion));
            APP_NFC_SEOUL_APPEND(&snapshot.formatVersion, 1u);
            APP_NFC_SEOUL_APPEND(&snapshot.alarmStatus, 1u);
            APP_NFC_SEOUL_APPEND(snapshot.rsrp, sizeof(snapshot.rsrp));
            APP_NFC_SEOUL_APPEND(&snapshot.ackCount, 1u);
            APP_NFC_SEOUL_APPEND(&snapshot.carrier, 1u);
            APP_NFC_SEOUL_APPEND(&snapshot.modemStatus, 1u);
            APP_NFC_SEOUL_APPEND(&snapshot.battery, 1u);
            APP_NFC_SEOUL_APPEND(&snapshot.commState, 1u);
            break;

        default:
            return APP_STATUS_INVALID_PARAM;
    }

#undef APP_NFC_SEOUL_APPEND

    *p_payloadLength = cursor;
    return APP_STATUS_OK;
}

static uint8_t App_NfcSeoulResolveResponseCmd(uint8_t reqCmd2, uint8_t *p_rspCmd2, uint8_t *p_commRequested)
{
    if ((p_rspCmd2 == NULL) || (p_commRequested == NULL))
    {
        return APP_FALSE;
    }

    *p_commRequested = APP_FALSE;

    switch (reqCmd2)
    {
        case APP_NFC_SEOUL_CMD_STOR_REQ:
            *p_rspCmd2 = APP_NFC_SEOUL_CMD_STOR_RES;
            return APP_TRUE;

        case APP_NFC_SEOUL_CMD_MTR_REQ:
            *p_rspCmd2 = APP_NFC_SEOUL_CMD_MTR_RES;
            return APP_TRUE;

        case APP_NFC_SEOUL_CMD_AMI_REQ:
            *p_rspCmd2 = APP_NFC_SEOUL_CMD_AMI_RES;
            return APP_TRUE;

        case APP_NFC_SEOUL_CMD_RSET_REQ:
            *p_rspCmd2 = APP_NFC_SEOUL_CMD_RSET_RES;
            *p_commRequested = APP_TRUE;
            return APP_TRUE;

        case APP_NFC_SEOUL_CMD_ALL_REQ:
            *p_rspCmd2 = APP_NFC_SEOUL_CMD_ALL_RES;
            *p_commRequested = APP_TRUE;
            return APP_TRUE;

        case APP_NFC_SEOUL_CMD_RT_ALL_REQ:
            *p_rspCmd2 = APP_NFC_SEOUL_CMD_RT_ALL_RES;
            *p_commRequested = APP_TRUE;
            return APP_TRUE;

        default:
            break;
    }

    return APP_FALSE;
}

static AppStatus_t App_NfcSeoulBuildNdefMessage(const uint8_t *p_payload,
                                               uint8_t payloadLength,
                                               uint8_t *p_ndef,
                                               uint16_t ndefCapacity,
                                               uint16_t *p_numBlocks)
{
    uint16_t idx;

    if ((p_payload == NULL) || (p_ndef == NULL) || (p_numBlocks == NULL))
    {
        return APP_STATUS_INVALID_PARAM;
    }

    if ((uint16_t)payloadLength > ndefCapacity)
    {
        return APP_STATUS_BUFFER_OVERFLOW;
    }

    (void)memset(p_ndef, 0, ndefCapacity);
    idx = 0u;
    p_ndef[idx++] = APP_NFC_SEOUL_TLV_NDEF_MESSAGE;
    p_ndef[idx++] = (uint8_t)(3u + payloadLength);
    p_ndef[idx++] = APP_NFC_SEOUL_NDEF_HEADER_SHORT_UNKNOWN;
    p_ndef[idx++] = 0u;
    p_ndef[idx++] = payloadLength;
    p_ndef[idx++] = 0u; //align block 4byte
    p_ndef[idx++] = 0u; //align block 4byte
    p_ndef[idx++] = 0u; //align block 4byte
    (void)memcpy(&p_ndef[idx], p_payload, payloadLength);
    idx = (uint16_t)(idx + payloadLength);
    p_ndef[idx++] = APP_NFC_SEOUL_TLV_TERMINATOR;

    while ((idx % 4u) != 0u)
    {
        p_ndef[idx++] = 0u;
    }

    *p_numBlocks = (uint16_t)(idx / 4u);
    return APP_STATUS_OK;
}

#if 1
static uint8_t App_NfcSeoulWaitEepromAccessReady(const char *p_stage, uint16_t blockAddr)
{
    (void)p_stage;
    (void)blockAddr;

    if ((g_appNfcSeoulAttached != APP_TRUE) || (g_appNfcSeoulTag == NULL))
    {
        return APP_FALSE;
    }

    HAL_Delay(APP_NFC_SEOUL_EEPROM_BLOCK_DELAY_MS);
    return APP_TRUE;
}
#else
static uint8_t App_NfcSeoulWaitEepromAccessReady(const char *p_stage, uint16_t blockAddr)
{
    uint32_t startTick;
    uint8_t status0;
    uint8_t status1;
    uint8_t eeBusy;
    uint8_t i2cLocked;

    if ((g_appNfcSeoulAttached != APP_TRUE) || (g_appNfcSeoulTag == NULL))
    {
        return APP_FALSE;
    }

    startTick = HAL_GetTick();
    status0 = 0u;
    status1 = 0u;

    while ((HAL_GetTick() - startTick) < APP_NFC_SEOUL_EEPROM_READY_TIMEOUT_MS)
    {
        if ((NFC_NTP53321_ReadSessionReg(g_appNfcSeoulTag,
                                         NFC_SESSION_STATUS_ADDR,
                                         0u,
                                         &status0) == NFC_RESULT_OK) &&
            (NFC_NTP53321_ReadSessionReg(g_appNfcSeoulTag,
                                         NFC_SESSION_STATUS_ADDR,
                                         1u,
                                         &status1) == NFC_RESULT_OK))
        {
            eeBusy = ((status0 & NFC_STATUS0_EEPROM_WR_BUSY) != 0u) ? APP_TRUE : APP_FALSE;
            i2cLocked = ((status1 & NFC_STATUS1_I2C_IF_LOCKED) != 0u) ? APP_TRUE : APP_FALSE;
            if ((eeBusy == APP_FALSE) && (i2cLocked == APP_FALSE))
            {
                return APP_TRUE;
            }
        }
        HAL_Delay(1u);
    }

    APP_LOGW("NFC", "EE wait TO st=%s blk=0x%04X s0=0x%02X s1=0x%02X",
             (p_stage != NULL) ? p_stage : "?",
             (unsigned int)blockAddr,
             (unsigned int)status0,
             (unsigned int)status1);
    return APP_FALSE;
}
#endif

#define APP_NFC_SEOUL_SYNC_WAIT_TIMEOUT_MS    (300u)
#define APP_NFC_SEOUL_SYNC_WAIT_POLL_MS       (10u)

static uint8_t App_NfcSeoulWaitSyncWriteGate(void)
{
    uint32_t startTick = HAL_GetTick();
    uint8_t status0 = 0u;

    do
    {
        if (NFC_NTP53321_ReadSessionReg(g_appNfcSeoulTag,
                                        NFC_SESSION_STATUS_ADDR,
                                        0u,
                                        &status0) == NFC_RESULT_OK)
        {
            if ((status0 & NFC_STATUS0_SYNCH_BLOCK_WRITE) != 0u)
            {
                APP_LOGD("NFC", "sync-wr ok s0=0x%02X", (unsigned int)status0);
                return APP_TRUE;
            }
        }
        HAL_Delay(APP_NFC_SEOUL_SYNC_WAIT_POLL_MS);
    } while ((HAL_GetTick() - startTick) < APP_NFC_SEOUL_SYNC_WAIT_TIMEOUT_MS);

    APP_LOGW("NFC", "sync-wr TO s0=0x%02X", (unsigned int)status0);
    return APP_FALSE;
}

static void App_NfcSeoulWaitSyncReadAck(void)
{
    uint32_t startTick = HAL_GetTick();
    uint32_t loopCount = 0u;
    uint32_t readFailCount = 0u;
    uint8_t status0 = 0u;
    NFC_Result_t ret;

    do
    {
        loopCount++;
        ret = NFC_NTP53321_ReadSessionReg(g_appNfcSeoulTag,
                                        NFC_SESSION_STATUS_ADDR,
                                        0u,
                                        &status0);
        if (ret == NFC_RESULT_OK)
        {
            if ((status0 & NFC_STATUS0_SYNCH_BLOCK_READ) != 0u)
            {
                APP_LOGD("NFC",
                         "sync-rd ack s0=0x%02X t=%lums loop=%lu rf=%lu",
                         (unsigned int)status0,
                         (unsigned long)(HAL_GetTick() - startTick),
                         (unsigned long)loopCount,
                         (unsigned long)readFailCount);
                return;
            }
        }
        else
        {
            readFailCount++;
            APP_LOGW("NFC",
                     "sync-rd poll fail ret=%d loop=%lu t=%lums rf=%lu",
                     (int)ret,
                     (unsigned long)loopCount,
                     (unsigned long)(HAL_GetTick() - startTick),
                     (unsigned long)readFailCount);
        }

        HAL_Delay(APP_NFC_SEOUL_SYNC_WAIT_POLL_MS);
    } while ((HAL_GetTick() - startTick) < APP_NFC_SEOUL_SYNC_WAIT_TIMEOUT_MS);

    APP_LOGW("NFC",
             "sync-rd TO s0=0x%02X t=%lums loop=%lu rf=%lu",
             (unsigned int)status0,
             (unsigned long)(HAL_GetTick() - startTick),
             (unsigned long)loopCount,
             (unsigned long)readFailCount);
}

static uint8_t App_NfcSeoulIsSramModeReady(void)
{
    uint8_t status0;
    uint8_t status1;
    uint8_t cfg1;
    uint8_t arbiter;
    uint8_t sramEnabled;
    uint8_t transferDir;
    uint8_t vccOk;
    uint8_t fieldOk;
    uint8_t vccBootOk;
    uint8_t nfcBootOk;
    uint8_t i2cUnlocked;

    if ((g_appNfcSeoulAttached != APP_TRUE) || (g_appNfcSeoulTag == NULL))
    {
        return APP_FALSE;
    }

    if (NFC_NTP53321_ReadSessionReg(g_appNfcSeoulTag,
                                    NFC_SESSION_STATUS_ADDR,
                                    0u,
                                    &status0) != NFC_RESULT_OK)
    {
        APP_LOGW("NFC", "Seoul SRAM mode check status0 read failed");
        return APP_FALSE;
    }

    if (NFC_NTP53321_ReadSessionReg(g_appNfcSeoulTag,
                                    NFC_SESSION_STATUS_ADDR,
                                    1u,
                                    &status1) != NFC_RESULT_OK)
    {
        APP_LOGW("NFC", "Seoul SRAM mode check status1 read failed");
        return APP_FALSE;
    }

    if (NFC_NTP53321_ReadSessionReg(g_appNfcSeoulTag,
                                    NFC_SESSION_CONFIG_REG_ADDR,
                                    1u,
                                    &cfg1) != NFC_RESULT_OK)
    {
        APP_LOGW("NFC", "Seoul SRAM mode check cfg1 read failed");
        return APP_FALSE;
    }

    arbiter = (uint8_t)(cfg1 & NFC_CONFIG1_ARBITER_MODE_MASK);
    sramEnabled = ((cfg1 & NFC_CONFIG1_SRAM_ENABLED) != 0u) ? APP_TRUE : APP_FALSE;
    transferDir = ((cfg1 & NFC_CONFIG1_PT_TRANSFER_DIR) != 0u) ? APP_TRUE : APP_FALSE;
    vccOk = ((status0 & NFC_STATUS0_VCC_SUPPLY_OK) != 0u) ? APP_TRUE : APP_FALSE;
    fieldOk = ((status0 & NFC_STATUS0_NFC_FIELD_OK) != 0u) ? APP_TRUE : APP_FALSE;
    vccBootOk = ((status1 & NFC_STATUS1_VCC_BOOT_OK) != 0u) ? APP_TRUE : APP_FALSE;
    nfcBootOk = ((status1 & NFC_STATUS1_NFC_BOOT_OK) != 0u) ? APP_TRUE : APP_FALSE;
    i2cUnlocked = ((status1 & NFC_STATUS1_I2C_IF_LOCKED) == 0u) ? APP_TRUE : APP_FALSE;

    APP_LOGD("NFC", "SRAM s0=0x%02X s1=0x%02X c1=0x%02X arb=0x%02X v=%u f=%u vb=%u nb=%u iu=%u se=%u dir=%u",
             (unsigned int)status0,
             (unsigned int)status1,
             (unsigned int)cfg1,
             (unsigned int)arbiter,
             (unsigned int)vccOk,
             (unsigned int)fieldOk,
             (unsigned int)vccBootOk,
             (unsigned int)nfcBootOk,
             (unsigned int)i2cUnlocked,
             (unsigned int)sramEnabled,
             (unsigned int)transferDir);

    if ((fieldOk == APP_TRUE) && (sramEnabled != APP_TRUE))
    {
        APP_LOGW("NFC", "SRAM field on but cfg not ready arb=0x%02X se=%u",
                 (unsigned int)arbiter,
                 (unsigned int)sramEnabled);
    }

    if (arbiter == NFC_CONFIG1_ARBITER_NORMAL)
    {
        APP_LOGW("NFC", "Seoul SRAM write skipped, arbiter not ready");
        return APP_FALSE;
    }

    if ((vccOk != APP_TRUE) || (vccBootOk != APP_TRUE) || (nfcBootOk != APP_TRUE))
    {
        APP_LOGW("NFC", "Seoul SRAM write skipped, power/boot condition not ready");
        return APP_FALSE;
    }

    if (i2cUnlocked != APP_TRUE)
    {
        APP_LOGW("NFC", "Seoul SRAM write skipped, I2C interface locked");
        return APP_FALSE;
    }

    if (sramEnabled != APP_TRUE)
    {
        APP_LOGW("NFC", "Seoul SRAM write skipped, SRAM not enabled in cfg1");
        return APP_FALSE;
    }

    if (fieldOk != APP_TRUE)
    {
        APP_LOGW("NFC", "Seoul SRAM write skipped, NFC field not detected yet");
        return APP_FALSE;
    }

    return APP_TRUE;
}

static AppStatus_t App_NfcSeoulWriteNdefToBlock(uint16_t startBlock,
                                                const uint8_t *p_ndef,
                                                uint16_t numBlocks,
                                                const char *p_name)
{
    uint8_t verify[APP_NFC_SEOUL_NDEF_MAX_BYTES];
    uint16_t byteLength;
    uint16_t blockIndex;
    NFC_Result_t ret;
    uint8_t useSingleBlock;

    if ((g_appNfcSeoulAttached != APP_TRUE) || (g_appNfcSeoulTag == NULL) || (p_ndef == NULL) || (numBlocks == 0u) || (p_name == NULL))
    {
        return APP_STATUS_NOT_INITIALIZED;
    }

    byteLength = (uint16_t)(numBlocks * 4u);
    if (byteLength > (uint16_t)sizeof(verify))
    {
        return APP_STATUS_BUFFER_OVERFLOW;
    }

    APP_LOGD("NFC",
             "Seoul %s write start blk=0x%04X blocks=%u bytes=%u mode=%s tick=%lu",
             p_name,
             (unsigned int)startBlock,
             (unsigned int)numBlocks,
             (unsigned int)byteLength,
             (startBlock == APP_NFC_SEOUL_NDEF_EEPROM_BLOCK) ? "EEPROM" : "SRAM",
             (unsigned long)HAL_GetTick());

    useSingleBlock = (startBlock == APP_NFC_SEOUL_NDEF_EEPROM_BLOCK) ? APP_TRUE : APP_FALSE;

    if (useSingleBlock == APP_TRUE)
    {
        for (blockIndex = 0u; blockIndex < numBlocks; ++blockIndex)
        {
            if (App_NfcSeoulWaitEepromAccessReady("write", (uint16_t)(startBlock + blockIndex)) != APP_TRUE)
            {
                APP_LOGW("NFC",
                         "Seoul %s EEPROM wait fail stage=write blk=0x%04X tick=%lu",
                         p_name,
                         (unsigned int)(startBlock + blockIndex),
                         (unsigned long)HAL_GetTick());
                return APP_STATUS_INIT_FAILED;
            }

            ret = NFC_NTP53321_WriteBlock(g_appNfcSeoulTag,
                                          (uint16_t)(startBlock + blockIndex),
                                          &p_ndef[blockIndex * 4u]);
            if (ret != NFC_RESULT_OK)
            {
                APP_LOGE("NFC", "Seoul %s single-block write fail blk=0x%04X ret=%d",
                         p_name,
                         (unsigned int)(startBlock + blockIndex),
                         (int)ret);
                return APP_STATUS_INIT_FAILED;
            }
        }

        for (blockIndex = 0u; blockIndex < numBlocks; ++blockIndex)
        {
            if (App_NfcSeoulWaitEepromAccessReady("read", (uint16_t)(startBlock + blockIndex)) != APP_TRUE)
            {
                APP_LOGW("NFC",
                         "Seoul %s EEPROM wait fail stage=read blk=0x%04X tick=%lu",
                         p_name,
                         (unsigned int)(startBlock + blockIndex),
                         (unsigned long)HAL_GetTick());
                return APP_STATUS_INIT_FAILED;
            }

            ret = NFC_NTP53321_ReadBlock(g_appNfcSeoulTag,
                                         (uint16_t)(startBlock + blockIndex),
                                         &verify[blockIndex * 4u]);
            if (ret != NFC_RESULT_OK)
            {
                APP_LOGE("NFC", "Seoul %s single-block verify-read fail blk=0x%04X ret=%d",
                         p_name,
                         (unsigned int)(startBlock + blockIndex),
                         (int)ret);
                return APP_STATUS_INIT_FAILED;
            }
        }
    }
    else
    {
        ret = NFC_NTP53321_WriteMultiBlock(g_appNfcSeoulTag,
                                           startBlock,
                                           p_ndef,
                                           numBlocks);
        if (ret != NFC_RESULT_OK)
        {
            APP_LOGE("NFC", "Seoul %s write fail blk=0x%04X ret=%d",
                     p_name,
                     (unsigned int)startBlock,
                     (int)ret);
            return APP_STATUS_INIT_FAILED;
        }

        ret = NFC_NTP53321_ReadMultiBlock(g_appNfcSeoulTag,
                                          startBlock,
                                          verify,
                                          numBlocks);
        if (ret != NFC_RESULT_OK)
        {
            APP_LOGE("NFC", "Seoul %s verify-read fail blk=0x%04X ret=%d",
                     p_name,
                     (unsigned int)startBlock,
                     (int)ret);
            return APP_STATUS_INIT_FAILED;
        }
    }

    if (memcmp(verify, p_ndef, byteLength) != 0)
    {
        APP_LOGE("NFC", "Seoul %s verify mismatch blk=0x%04X",
                 p_name,
                 (unsigned int)startBlock);
        return APP_STATUS_INIT_FAILED;
    }

    APP_LOGD("NFC",
             "Seoul %s write done blk=0x%04X blocks=%u bytes=%u mode=%s tick=%lu",
             p_name,
             (unsigned int)startBlock,
             (unsigned int)numBlocks,
             (unsigned int)byteLength,
             (useSingleBlock == APP_TRUE) ? "EEPROM" : "SRAM",
             (unsigned long)HAL_GetTick());

    return APP_STATUS_OK;
}

static AppStatus_t App_NfcSeoulWriteSramPayloadOnly(const uint8_t *p_payload, uint8_t payloadLength)
{
    uint8_t ndef[APP_NFC_SEOUL_NDEF_MAX_BYTES];
    uint16_t numBlocks;
    AppStatus_t status;
    NFC_Result_t nfcRet;

    if ((g_appNfcSeoulAttached != APP_TRUE) || (g_appNfcSeoulTag == NULL) || (p_payload == NULL))
    {
        return APP_STATUS_NOT_INITIALIZED;
    }

    status = App_NfcSeoulBuildNdefMessage(p_payload,
                                          payloadLength,
                                          ndef,
                                          (uint16_t)sizeof(ndef),
                                          &numBlocks);
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    {
        uint8_t status0;

        status0 = 0u;
        if ((NFC_NTP53321_ReadSessionReg(g_appNfcSeoulTag,
                                         NFC_SESSION_STATUS_ADDR,
                                         0u,
                                         &status0) != NFC_RESULT_OK) ||
            ((status0 & NFC_STATUS0_NFC_FIELD_OK) == 0u))
        {
            g_appNfcSeoulSramSyncPending = APP_TRUE;
            return APP_STATUS_NOT_INITIALIZED;
        }
    }

    status = App_NfcSeoulWriteNdefToBlock(APP_NFC_SEOUL_NDEF_SRAM_BLOCK,
                                          ndef,
                                          numBlocks,
                                          "SRAM");
    if (status == APP_STATUS_OK)
    {
        g_appNfcSeoulSramSyncPending = APP_FALSE;
    }
    return status;
}

static AppStatus_t App_NfcSeoulWriteResponseCmd(uint8_t cmd)
{
    uint8_t kCmdBuf[4] = { NFC_METER_CMD_PREFIX, APP_NFC_SEOUL_CMD_REQ_GROUP, cmd, 0x00u };
    NFC_Result_t ret;

    if ((g_appNfcSeoulAttached != APP_TRUE) || (g_appNfcSeoulTag == NULL))
    {
        return APP_STATUS_NOT_INITIALIZED;
    }

    ret = NFC_NTP53321_WriteBlock(g_appNfcSeoulTag, NFC_SRAM_CMD_BLOCK, (uint8_t *)kCmdBuf);
    if (ret != NFC_RESULT_OK)
    {
        APP_LOGE("NFC", "Seoul rsp cmd write fail blk=0x%04X ret=%d",
                 (unsigned int)NFC_SRAM_CMD_BLOCK,
                 (int)ret);
        return APP_STATUS_INIT_FAILED;
    }

    APP_LOGD("NFC", "Seoul rsp cmd raw blk=0x%04X bytes=%02X %02X %02X %02X",
             (unsigned int)NFC_SRAM_CMD_BLOCK,
             (unsigned int)kCmdBuf[0],
             (unsigned int)kCmdBuf[1],
             (unsigned int)kCmdBuf[2],
             (unsigned int)kCmdBuf[3]);
    return APP_STATUS_OK;
}

static AppStatus_t App_NfcSeoulWriteResponseStatus(void)
{
    static const uint8_t kStatusBuf[4] = { 0x03u, 0x00u, 0x00u, 0x00u };
    NFC_Result_t ret;

    if ((g_appNfcSeoulAttached != APP_TRUE) || (g_appNfcSeoulTag == NULL))
    {
        return APP_STATUS_NOT_INITIALIZED;
    }

    ret = NFC_NTP53321_WriteBlock(g_appNfcSeoulTag, NFC_SRAM_STATUS_BLOCK, (uint8_t *)kStatusBuf);
    if (ret != NFC_RESULT_OK)
    {
        APP_LOGE("NFC", "Seoul status write fail blk=0x%04X ret=%d",
                 (unsigned int)NFC_SRAM_STATUS_BLOCK,
                 (int)ret);
        return APP_STATUS_INIT_FAILED;
    }

    APP_LOGD("NFC", "Seoul status raw blk=0x%04X bytes=%02X %02X %02X %02X",
             (unsigned int)NFC_SRAM_STATUS_BLOCK,
             (unsigned int)kStatusBuf[0],
             (unsigned int)kStatusBuf[1],
             (unsigned int)kStatusBuf[2],
             (unsigned int)kStatusBuf[3]);
    return APP_STATUS_OK;
}

#define APP_NFC_SEOUL_INDICATE_DELAY_MS_CMD1   (0u)
#define APP_NFC_SEOUL_INDICATE_DELAY_MS_OTHER  (1u)

static uint8_t App_NfcSeoulGetIndicateDelayMs(uint16_t startBlock, uint8_t blockLen)
{
    if ((startBlock == NFC_SRAM_CMD_BLOCK) && (blockLen == 1u))
    {
        return APP_NFC_SEOUL_INDICATE_DELAY_MS_CMD1;
    }

    return APP_NFC_SEOUL_INDICATE_DELAY_MS_OTHER;
}

static void App_NfcSeoulLogIndicateContext(const char *p_stage,
                                           uint16_t startBlock,
                                           uint8_t blockLen,
                                           const uint8_t indicate[4])
{
    uint8_t status0 = 0u;
    uint8_t status1 = 0u;
    NFC_Result_t ret0;
    NFC_Result_t ret1;

    ret0 = NFC_NTP53321_ReadSessionReg(g_appNfcSeoulTag,
                                       NFC_SESSION_STATUS_ADDR,
                                       0u,
                                       &status0);
    ret1 = NFC_NTP53321_ReadSessionReg(g_appNfcSeoulTag,
                                       NFC_SESSION_STATUS_ADDR,
                                       1u,
                                       &status1);

    APP_LOGD("NFC",
             "ind st=%s start=0x%04X bl=%u raw=%02X %02X %02X %02X "
             "r0=%d s0=0x%02X r1=%d s1=0x%02X sw=%u sr=%u f=%u i2c=%u tk=%lu",
             (p_stage != NULL) ? p_stage : "?",
             (unsigned int)startBlock,
             (unsigned int)blockLen,
             (unsigned int)indicate[0],
             (unsigned int)indicate[1],
             (unsigned int)indicate[2],
             (unsigned int)indicate[3],
             (int)ret0,
             (unsigned int)status0,
             (int)ret1,
             (unsigned int)status1,
             ((status0 & NFC_STATUS0_SYNCH_BLOCK_WRITE) != 0u) ? 1u : 0u,
             ((status0 & NFC_STATUS0_SYNCH_BLOCK_READ) != 0u) ? 1u : 0u,
             ((status0 & NFC_STATUS0_NFC_FIELD_OK) != 0u) ? 1u : 0u,
             ((status1 & NFC_STATUS1_I2C_IF_LOCKED) != 0u) ? 1u : 0u,
             (unsigned long)HAL_GetTick());
}

static AppStatus_t App_NfcSeoulWriteResponseIndicate(uint16_t startBlock, uint8_t blockLen)
{
    uint8_t indicate[4];
    uint8_t delayMs;
    NFC_Result_t ret;

    if ((g_appNfcSeoulAttached != APP_TRUE) || (g_appNfcSeoulTag == NULL))
    {
        return APP_STATUS_NOT_INITIALIZED;
    }

    if (blockLen == 0u)
    {
        return APP_STATUS_INVALID_PARAM;
    }

    indicate[0] = NFC_CMD_IND_I2C_TO_NFC_PREFIX;
    //indicate[1] = (uint8_t)(startBlock & 0xFFu);
    //indicate[2] = blockLen;
    indicate[1] = NFC_SRAM_CMD_BLOCK; //fix
    indicate[2] = 1; //fix
    indicate[3] = NFC_CMD_IND_I2C_TO_NFC_SUFFIX;

    delayMs = App_NfcSeoulGetIndicateDelayMs(startBlock, blockLen);

    App_NfcSeoulLogIndicateContext("before-write", startBlock, blockLen, indicate);

    if (delayMs != 0u)
    {
        HAL_Delay(delayMs);
    }

    ret = NFC_NTP53321_WriteBlock(g_appNfcSeoulTag, NFC_SRAM_UCMD_IND_BLOCK, indicate);
    if (ret != NFC_RESULT_OK)
    {
        App_NfcSeoulLogIndicateContext("write-fail", startBlock, blockLen, indicate);
        return APP_STATUS_INIT_FAILED;
    }

    App_NfcSeoulLogIndicateContext("write-ok", startBlock, blockLen, indicate);
    return APP_STATUS_OK;
}

static AppStatus_t App_NfcSeoulWritePayloadWithLocation(const uint8_t *p_payload,
                                                        uint8_t payloadLength,
                                                        uint16_t *p_responseStartBlock,
                                                        uint8_t *p_responseBlockLen)
{
    uint8_t ndef[APP_NFC_SEOUL_NDEF_MAX_BYTES];
    uint16_t numBlocks;
    AppStatus_t status;
    AppStatus_t eepromStatus;

    if ((g_appNfcSeoulAttached != APP_TRUE) || (g_appNfcSeoulTag == NULL) || (p_payload == NULL))
    {
        return APP_STATUS_NOT_INITIALIZED;
    }

    status = App_NfcSeoulBuildNdefMessage(p_payload,
                                          payloadLength,
                                          ndef,
                                          (uint16_t)sizeof(ndef),
                                          &numBlocks);
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    eepromStatus = App_NfcSeoulWriteNdefToBlock(APP_NFC_SEOUL_NDEF_EEPROM_BLOCK,
                                                ndef,
                                                numBlocks,
                                                "EEPROM");
    if (eepromStatus != APP_STATUS_OK)
    {
        APP_LOGE("NFC", "Seoul NDEF EEPROM write failed");
        return APP_STATUS_INIT_FAILED;
    }
    App_LogHexDump(APP_LOG_LEVEL_DEBUG, "Seoul NDEF", (const uint8_t *)ndef, numBlocks*NFC_EEPROM_BLOCK_SIZE);

    g_appNfcSeoulSramSyncPending = APP_FALSE;

    if (p_responseStartBlock != NULL)
    {
        *p_responseStartBlock = APP_NFC_SEOUL_NDEF_EEPROM_BLOCK;
    }
    if (p_responseBlockLen != NULL)
    {
        *p_responseBlockLen = (uint8_t)numBlocks;
    }

    APP_LOGD("NFC", "NDEF upd cmd=%02X%02X len=%u rsp=0x%04X bl=%u",
             (unsigned int)p_payload[0],
             (unsigned int)p_payload[1],
             (unsigned int)payloadLength,
             (unsigned int)APP_NFC_SEOUL_NDEF_EEPROM_BLOCK,
             (unsigned int)numBlocks);
    return APP_STATUS_OK;
}

static AppStatus_t App_NfcSeoulWritePayloadEepromOnly(const uint8_t *p_payload, uint8_t payloadLength)
{
    return App_NfcSeoulWritePayloadWithLocation(p_payload, payloadLength, NULL, NULL);
}

static AppStatus_t App_NfcSeoulWritePayload(const uint8_t *p_payload, uint8_t payloadLength)
{
    return App_NfcSeoulWritePayloadWithLocation(p_payload, payloadLength, NULL, NULL);
}

static uint8_t App_NfcSeoulTryExtractPayload(uint16_t startBlock, uint8_t *p_payload, uint8_t *p_payloadLength)
{
    uint8_t raw[APP_NFC_SEOUL_NDEF_MAX_BYTES];
    uint16_t idx;
    uint16_t payloadLength;
    uint16_t typeLength;
    uint16_t idLength;
    uint8_t recordHeader;

    if ((g_appNfcSeoulAttached != APP_TRUE) || (g_appNfcSeoulTag == NULL) || (p_payload == NULL) || (p_payloadLength == NULL))
    {
        return APP_FALSE;
    }

    if (NFC_NTP53321_ReadMultiBlock(g_appNfcSeoulTag,
                                    startBlock,
                                    raw,
                                    APP_NFC_SEOUL_NDEF_MAX_BLOCKS) != NFC_RESULT_OK)
    {
        return APP_FALSE;
    }

    APP_LOGD("NFC", "read startBlock:%04x", startBlock);
    App_LogHexDump(APP_LOG_LEVEL_DEBUG, "NFC-Debug", (const uint8_t *)raw, APP_NFC_SEOUL_NDEF_MAX_BYTES);

    if((raw[8] != APP_NFC_SEOUL_CMD_REQ_GROUP) && (raw[8] != APP_NFC_SEOUL_CMD_RES_GROUP) )
    {
        return APP_FALSE;
    }

    if(raw[8] == APP_NFC_SEOUL_CMD_REQ_GROUP)
    {
        payloadLength = 0;
    }
    else if(raw[8] == APP_NFC_SEOUL_CMD_RES_GROUP)
    {
        switch(raw[9])
        {
            case APP_NFC_SEOUL_CMD_MTR_RES:
                payloadLength = 2+32;
            break;
            case APP_NFC_SEOUL_CMD_AMI_RES:
                payloadLength = 2+30;
            break;
            case APP_NFC_SEOUL_CMD_RSET_RES:
                payloadLength = 2+24;
            break;
            case APP_NFC_SEOUL_CMD_STOR_RES:
                payloadLength = 2+30;
            break;
            case APP_NFC_SEOUL_CMD_ALL_RES:
                payloadLength = 2+38;
            break;
            case APP_NFC_SEOUL_CMD_RT_ALL_RES:
                payloadLength = 2+38;
            break;
            default:
                payloadLength = 0;
            break;
        }
    }

    idx = 8;
    if ((payloadLength == 0u) || ((uint32_t)idx + (uint32_t)payloadLength > (uint32_t)sizeof(raw)))
    {
        return APP_FALSE;
    }

    (void)memcpy(p_payload, &raw[idx], payloadLength);
    *p_payloadLength = (uint8_t)payloadLength;
    return APP_TRUE;
}

AppStatus_t App_NfcSeoulInit(NFC_NTP53321_Handle_t *p_tag)
{
    if (p_tag == NULL)
    {
        return APP_STATUS_INVALID_PARAM;
    }

    g_appNfcSeoulTag = p_tag;
    g_appNfcSeoulAttached = APP_TRUE;
    g_appNfcSeoulPayloadDirty = APP_TRUE;
    g_appNfcSeoulSramSyncPending = APP_FALSE;
    g_appNfcSeoulLastGoodSnapshotValid = APP_FALSE;
    (void)memset(&g_appNfcSeoulLastGoodSnapshot, 0, sizeof(g_appNfcSeoulLastGoodSnapshot));
    g_appNfcSeoulLiveRecordValid = APP_FALSE;
    (void)memset(&g_appNfcSeoulLiveRecord, 0, sizeof(g_appNfcSeoulLiveRecord));
#if (APP_NFC_TEST_MODE_FIELD_REFRESH_ENABLE == 1u)
    g_appNfcSeoulTestModeLastRefreshTickMs = 0u;
    g_appNfcSeoulTestModeCounter = 0u;
#endif
    (void)memset(&g_appNfcSeoulDebugInfo, 0, sizeof(g_appNfcSeoulDebugInfo));

    APP_LOGI("NFC",
             "[L1] Seoul init fmt=0x%02X ro=%u p2=%u",
             (unsigned int)g_appNfcSeoulLayer1Info.snapshotFormatVersion,
             (unsigned int)g_appNfcSeoulLayer1Info.readOnlyLayer1,
             (unsigned int)g_appNfcSeoulLayer1Info.patentLayer2Supported);

    {
        uint8_t cc[4] = {
            NFC_CC_MAGIC_BYTE, /* 0xE1 */
            NFC_CC_VERSION,    /* 0x40 (NDEF Mapping v1.0) */
            NFC_CC_SIZE,       /* 0x80 (0x40×8 = 512 bytes) */
            NFC_CC_ACCESS      /* 0x09 (Read/Write) */
        };

        if ((NFC_NTP53321_WriteBlock(g_appNfcSeoulTag, NFC_SRAM_BASE_ADDR, cc)))
        {
            APP_LOGE("NFC", "SRAM Tag write fail");
        }
    }

    return APP_STATUS_OK;
}

AppStatus_t App_NfcSeoulRetrySramMirrorOnField(void)
{
    if ((g_appNfcSeoulAttached != APP_TRUE) || (g_appNfcSeoulTag == NULL))
    {
        return APP_STATUS_NOT_INITIALIZED;
    }

    g_appNfcSeoulSramSyncPending = APP_FALSE;
    APP_LOGI("NFC", "Seoul SRAM mirror disabled: EEPROM-only mode");
    return APP_STATUS_OK;
}

AppStatus_t App_NfcSeoulServiceTestMode(void)
{
#if (APP_NFC_TEST_MODE_FIELD_REFRESH_ENABLE == 1u)
    uint8_t payload[40];
    uint8_t payloadLength;
    uint8_t status0;
    uint32_t nowTick;
    AppStatus_t status;

    if ((g_appNfcSeoulAttached != APP_TRUE) || (g_appNfcSeoulTag == NULL))
    {
        return APP_STATUS_OK;
    }

    nowTick = HAL_GetTick();
    if ((nowTick - g_appNfcSeoulTestModeLastRefreshTickMs) < APP_NFC_TEST_MODE_REFRESH_MS)
    {
        return APP_STATUS_OK;
    }

    status0 = 0u;
    if ((NFC_NTP53321_ReadSessionReg(g_appNfcSeoulTag,
                                     NFC_SESSION_STATUS_ADDR,
                                     0u,
                                     &status0) != NFC_RESULT_OK) ||
        ((status0 & NFC_STATUS0_NFC_FIELD_OK) == 0u))
    {
        return APP_STATUS_OK;
    }

    status = App_NfcSeoulBuildResponsePayload(APP_NFC_SEOUL_CMD_STOR_RES,
                                              payload,
                                              (uint8_t)sizeof(payload),
                                              &payloadLength);
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    App_NfcSeoulApplyTestModeLiveFields(payload, payloadLength);
    status = App_NfcSeoulWriteSramPayloadOnly(payload, payloadLength);
    if (status == APP_STATUS_OK)
    {
        APP_LOGI("NFC", "test refresh cnt=%u, ts=%02u%02u%02u%02u%02u%02u",
                 (unsigned int)payload[APP_NFC_SEOUL_STOR_RES_RECORD_COUNT_OFFSET],
                 (unsigned int)payload[APP_NFC_SEOUL_STOR_RES_REPORT_TIME_OFFSET + 0u],
                 (unsigned int)payload[APP_NFC_SEOUL_STOR_RES_REPORT_TIME_OFFSET + 1u],
                 (unsigned int)payload[APP_NFC_SEOUL_STOR_RES_REPORT_TIME_OFFSET + 2u],
                 (unsigned int)payload[APP_NFC_SEOUL_STOR_RES_REPORT_TIME_OFFSET + 3u],
                 (unsigned int)payload[APP_NFC_SEOUL_STOR_RES_REPORT_TIME_OFFSET + 4u],
                 (unsigned int)payload[APP_NFC_SEOUL_STOR_RES_REPORT_TIME_OFFSET + 5u]);
        g_appNfcSeoulTestModeLastRefreshTickMs = nowTick;
    }
    return status;
#else
    return APP_STATUS_OK;
#endif
}

AppStatus_t App_NfcSeoulNotifyStorageChanged(void)
{
    uint8_t payload[40];
    uint8_t payloadLength;
    AppStatus_t status;

    g_appNfcSeoulLiveRecordValid = APP_FALSE;
    (void)memset(&g_appNfcSeoulLiveRecord, 0, sizeof(g_appNfcSeoulLiveRecord));

    status = App_NfcSeoulBuildResponsePayload(APP_NFC_SEOUL_CMD_STOR_RES,
                                              payload,
                                              (uint8_t)sizeof(payload),
                                              &payloadLength);
    if (status != APP_STATUS_OK)
    {
        g_appNfcSeoulDebugInfo.lastStatus = (uint8_t)status;
        g_appNfcSeoulPayloadDirty = APP_TRUE;
        return status;
    }

    status = App_NfcSeoulWritePayloadEepromOnly(payload, payloadLength);
    if (status == APP_STATUS_OK)
    {
        g_appNfcSeoulPayloadDirty = APP_FALSE;
        g_appNfcSeoulDebugInfo.storageRefreshCount++;
        App_NfcSeoulDebugRecordResponse(payload, payloadLength, APP_FALSE, APP_FALSE, status);
    }
    else
    {
        g_appNfcSeoulPayloadDirty = APP_TRUE;
        g_appNfcSeoulDebugInfo.lastStatus = (uint8_t)status;
    }

    return status;
}

AppStatus_t App_NfcSeoulNotifyLiveMeterRecord(const AppMeterStorageRecord_t *p_record)
{
    uint8_t payload[40];
    uint8_t payloadLength;
    AppStatus_t status;

    if (p_record == NULL)
    {
        return APP_STATUS_INVALID_PARAM;
    }

    (void)memcpy(&g_appNfcSeoulLiveRecord, p_record, sizeof(g_appNfcSeoulLiveRecord));
    g_appNfcSeoulLiveRecordValid = APP_TRUE;

    status = App_NfcSeoulBuildResponsePayload(APP_NFC_SEOUL_CMD_STOR_RES,
                                              payload,
                                              (uint8_t)sizeof(payload),
                                              &payloadLength);
    if (status != APP_STATUS_OK)
    {
        g_appNfcSeoulDebugInfo.lastStatus = (uint8_t)status;
        g_appNfcSeoulPayloadDirty = APP_TRUE;
        return status;
    }

    status = App_NfcSeoulWritePayload(payload, payloadLength);
    if (status == APP_STATUS_OK)
    {
        g_appNfcSeoulPayloadDirty = APP_FALSE;
        g_appNfcSeoulDebugInfo.storageRefreshCount++;
        App_NfcSeoulDebugRecordResponse(payload, payloadLength, APP_FALSE, APP_FALSE, status);
        APP_LOGD("NFC", "Live meter snapshot reflected immediately");
    }
    else
    {
        g_appNfcSeoulPayloadDirty = APP_TRUE;
        g_appNfcSeoulDebugInfo.lastStatus = (uint8_t)status;
    }

    return status;
}

AppStatus_t App_NfcSeoulProcessCommandFrame(const uint8_t *p_frame, uint8_t frame_length, AppNfcSeoulProcessResult_t *p_result)
{
    uint8_t response[APP_NFC_SEOUL_NDEF_MAX_BYTES];
    uint8_t responseLength;
    AppStatus_t status;
    uint16_t responseStartBlock;
    uint8_t responseBlockLen;
    uint8_t cmd2;

    if (p_result == NULL)
    {
        return APP_STATUS_INVALID_PARAM;
    }

    (void)memset(p_result, 0, sizeof(*p_result));

    if ((p_frame == NULL) || (frame_length < 4u))
    {
        APP_LOGI("NFC", "Seoul frame skip: short/empty len=%u", (unsigned int)frame_length);
        return APP_STATUS_OK;
    }

    APP_LOGI("NFC", "Seoul frame raw=%02X %02X %02X %02X len=%u",
             (unsigned int)p_frame[0],
             (unsigned int)p_frame[1],
             (unsigned int)p_frame[2],
             (unsigned int)p_frame[3],
             (unsigned int)frame_length);

    if (p_frame[1] != APP_NFC_SEOUL_CMD_REQ_GROUP)
    {
        APP_LOGI("NFC", "Seoul frame skip: non-request group=0x%02X", (unsigned int)p_frame[1]);
        return APP_STATUS_OK;
    }

    p_result->requestCmd1 = p_frame[1];
    p_result->requestCmd2 = p_frame[2];

    if (App_NfcSeoulResolveResponseCmd(p_frame[2], &cmd2, &p_result->commRequested) != APP_TRUE)
    {
        APP_LOGI("NFC", "Seoul frame skip: unsupported cmd2=0x%02X", (unsigned int)p_frame[2]);
        return APP_STATUS_OK;
    }

    status = App_NfcSeoulBuildResponsePayload(cmd2,
                                              response,
                                              (uint8_t)sizeof(response),
                                              &responseLength);
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    APP_LOGD("NFC",
             "rsp build req=%02X%02X cmd2=0x%02X len=%u tk=%lu",
             (unsigned int)p_frame[0],
             (unsigned int)p_frame[1],
             (unsigned int)cmd2,
             (unsigned int)responseLength,
             (unsigned long)HAL_GetTick());

    status = App_NfcSeoulWritePayloadWithLocation(response,
                                                  responseLength,
                                                  &responseStartBlock,
                                                  &responseBlockLen);
    if (status != APP_STATUS_OK)
    {
        g_appNfcSeoulDebugInfo.lastStatus = (uint8_t)status;
        return status;
    }

    APP_LOGD("NFC",
             "rsp payload start=0x%04X bl=%u tk=%lu",
             (unsigned int)responseStartBlock,
             (unsigned int)responseBlockLen,
             (unsigned long)HAL_GetTick());

    status = App_NfcSeoulWriteResponseCmd(cmd2);
    if (status != APP_STATUS_OK)
    {
        g_appNfcSeoulDebugInfo.lastStatus = (uint8_t)status;
        return status;
    }

    status = App_NfcSeoulWriteResponseStatus();
    if (status != APP_STATUS_OK)
    {
        g_appNfcSeoulDebugInfo.lastStatus = (uint8_t)status;
        return status;
    }

    APP_LOGD("NFC",
             "rsp pub cmd2=0x%02X stb=0x%04X ib=0x%04X start=0x%04X bl=%u tk=%lu",
             (unsigned int)cmd2,
             (unsigned int)NFC_SRAM_STATUS_BLOCK,
             (unsigned int)NFC_SRAM_UCMD_IND_BLOCK,
             (unsigned int)responseStartBlock,
             (unsigned int)responseBlockLen,
             (unsigned long)HAL_GetTick());

    status = App_NfcSeoulWriteResponseIndicate(responseStartBlock, responseBlockLen);
    if (status != APP_STATUS_OK)
    {
        g_appNfcSeoulDebugInfo.lastStatus = (uint8_t)status;
        return status;
    }

    App_NfcSeoulWaitSyncReadAck();

    APP_LOGD("NFC",
             "rsp done req=%02X%02X cmd2=0x%02X tk=%lu",
             (unsigned int)p_frame[0],
             (unsigned int)p_frame[1],
             (unsigned int)cmd2,
             (unsigned long)HAL_GetTick());

    p_result->handled = APP_TRUE;
    p_result->responseCmd1 = response[0];
    p_result->responseCmd2 = response[1];
    App_NfcSeoulDebugRecordRequest(p_frame, frame_length, 3u);
    App_NfcSeoulDebugRecordResponse(response, responseLength, p_result->handled, p_result->commRequested, APP_STATUS_OK);
    APP_LOGI("NFC", "Seoul frame handled req=%02X%02X rsp=%02X%02X comm=%u",
             (unsigned int)p_result->requestCmd1,
             (unsigned int)p_result->requestCmd2,
             (unsigned int)p_result->responseCmd1,
             (unsigned int)p_result->responseCmd2,
             (unsigned int)p_result->commRequested);
    return APP_STATUS_OK;
}

AppStatus_t App_NfcSeoulProcessCommandFrameBusy(const uint8_t *p_frame, uint8_t frame_length, AppNfcSeoulProcessResult_t *p_result)
{
    uint8_t response[APP_NFC_SEOUL_NDEF_MAX_BYTES];
    uint8_t responseLength = 0u;
    uint16_t responseStartBlock = 0u;
    uint8_t responseBlockLen = 0u;
    uint8_t cmd2 = 0u;
    uint8_t commRequested = APP_FALSE;
    uint32_t commStateOffset;
    AppStatus_t status;

    if ((p_frame == NULL) || (p_result == NULL) || (frame_length < 4u))
    {
        return APP_STATUS_INVALID_PARAM;
    }

    (void)memset(p_result, 0, sizeof(*p_result));
    p_result->requestCmd1 = p_frame[1];
    p_result->requestCmd2 = p_frame[2];

    if (p_frame[1] != APP_NFC_SEOUL_CMD_REQ_GROUP)
    {
        return APP_STATUS_OK;
    }

    if (App_NfcSeoulResolveResponseCmd(p_frame[2], &cmd2, &commRequested) != APP_TRUE)
    {
        APP_LOGI("NFC", "Seoul busy skip: unsupported cmd2=0x%02X", (unsigned int)p_frame[2]);
        return APP_STATUS_OK;
    }

    status = App_NfcSeoulBuildResponsePayload(cmd2,
                                              response,
                                              (uint8_t)sizeof(response),
                                              &responseLength);
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    commStateOffset = 2u + offsetof(AppNfcSeoulSnapshot_t, commState);
    if (commStateOffset < responseLength)
    {
        response[commStateOffset] = APP_NFC_SEOUL_COMM_BUSY;
    }

    status = App_NfcSeoulWritePayloadWithLocation(response,
                                                  responseLength,
                                                  &responseStartBlock,
                                                  &responseBlockLen);
    if (status != APP_STATUS_OK)
    {
        g_appNfcSeoulDebugInfo.lastStatus = (uint8_t)status;
        return status;
    }

    status = App_NfcSeoulWriteResponseCmd(cmd2);
    if (status != APP_STATUS_OK)
    {
        g_appNfcSeoulDebugInfo.lastStatus = (uint8_t)status;
        return status;
    }

    status = App_NfcSeoulWriteResponseStatus();
    if (status != APP_STATUS_OK)
    {
        g_appNfcSeoulDebugInfo.lastStatus = (uint8_t)status;
        return status;
    }

    status = App_NfcSeoulWriteResponseIndicate(responseStartBlock, responseBlockLen);
    if (status != APP_STATUS_OK)
    {
        g_appNfcSeoulDebugInfo.lastStatus = (uint8_t)status;
        return status;
    }

    App_NfcSeoulWaitSyncReadAck();

    p_result->handled = APP_TRUE;
    p_result->commRequested = APP_FALSE;
    p_result->responseCmd1 = response[0];
    p_result->responseCmd2 = response[1];

    App_NfcSeoulDebugRecordRequest(p_frame, frame_length, 3u);
    App_NfcSeoulDebugRecordResponse(response, responseLength, p_result->handled, p_result->commRequested, APP_STATUS_BUSY);

    APP_LOGW("NFC",
             "Seoul busy response req=%02X%02X rsp=%02X%02X commState=0x%02X",
             (unsigned int)p_result->requestCmd1,
             (unsigned int)p_result->requestCmd2,
             (unsigned int)p_result->responseCmd1,
             (unsigned int)p_result->responseCmd2,
             (unsigned int)APP_NFC_SEOUL_COMM_BUSY);

    return APP_STATUS_OK;
}

AppStatus_t App_NfcSeoulProcessTag(AppNfcSeoulProcessResult_t *p_result)
{
    uint8_t payload[64];
    uint8_t response[APP_NFC_SEOUL_NDEF_MAX_BYTES];
    uint8_t payloadLength;
    uint8_t responseLength;
    AppStatus_t status;
    uint16_t responseStartBlock;
    uint8_t responseBlockLen;
    uint8_t cmd2;
    uint8_t readSource;

    if (p_result == NULL)
    {
        return APP_STATUS_INVALID_PARAM;
    }

    (void)memset(p_result, 0, sizeof(*p_result));
    readSource = 0u;

    if (App_NfcSeoulWaitSyncWriteGate() != APP_TRUE)
    {
        return APP_STATUS_OK;
    }

    if (App_NfcSeoulTryExtractPayload(APP_NFC_SEOUL_NDEF_SRAM_BLOCK, payload, &payloadLength) == APP_TRUE)
    {
        readSource = 1u;
    }
    else if (App_NfcSeoulTryExtractPayload(APP_NFC_SEOUL_NDEF_EEPROM_BLOCK, payload, &payloadLength) == APP_TRUE)
    {
        readSource = 2u;
    }
    else
    {
        if (g_appNfcSeoulPayloadDirty == APP_TRUE)
        {
            (void)App_NfcSeoulNotifyStorageChanged();
        }
        return APP_STATUS_OK;
    }

    APP_LOGD("NFC", "Seoul raw cmd=%02X%02X len=%u src=%s",
             (unsigned int)payload[0],
             (unsigned int)payload[1],
             (unsigned int)payloadLength,
             (readSource == 1u) ? "SRAM" : "EEPROM");

    if (payloadLength < 2u)
    {
        APP_LOGW("NFC", "Seoul skip: short payload len=%u src=%s",
                 (unsigned int)payloadLength,
                 (readSource == 1u) ? "SRAM" : "EEPROM");
        return APP_STATUS_OK;
    }

    if (payload[0] != APP_NFC_SEOUL_CMD_REQ_GROUP)
    {
        APP_LOGI("NFC", "Seoul skip: non-request group=0x%02X cmd2=0x%02X src=%s",
                 (unsigned int)payload[0],
                 (unsigned int)payload[1],
                 (readSource == 1u) ? "SRAM" : "EEPROM");
        return APP_STATUS_OK;
    }

    APP_LOGD("NFC", "Seoul request accepted cmd=%02X%02X len=%u src=%s",
             (unsigned int)payload[0],
             (unsigned int)payload[1],
             (unsigned int)payloadLength,
             (readSource == 1u) ? "SRAM" : "EEPROM");

    p_result->requestCmd1 = payload[0];
    p_result->requestCmd2 = payload[1];
    App_NfcSeoulDebugRecordRequest(payload, payloadLength, readSource);
    switch (payload[1])
    {
        case APP_NFC_SEOUL_CMD_MTR_REQ:
            cmd2 = APP_NFC_SEOUL_CMD_MTR_RES;
            break;

        case APP_NFC_SEOUL_CMD_AMI_REQ:
            cmd2 = APP_NFC_SEOUL_CMD_AMI_RES;
            break;

        case APP_NFC_SEOUL_CMD_RSET_REQ:
            cmd2 = APP_NFC_SEOUL_CMD_RSET_RES;
            p_result->commRequested = APP_TRUE;
            break;

        default:
            return APP_STATUS_OK;
    }

    status = App_NfcSeoulBuildResponsePayload(cmd2,
                                              response,
                                              (uint8_t)sizeof(response),
                                              &responseLength);
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    status = App_NfcSeoulWritePayloadWithLocation(response,
                                                  responseLength,
                                                  &responseStartBlock,
                                                  &responseBlockLen);
    if (status != APP_STATUS_OK)
    {
        g_appNfcSeoulDebugInfo.lastStatus = (uint8_t)status;
        return status;
    }

    status = App_NfcSeoulWriteResponseStatus();
    if (status != APP_STATUS_OK)
    {
        g_appNfcSeoulDebugInfo.lastStatus = (uint8_t)status;
        return status;
    }

    status = App_NfcSeoulWriteResponseIndicate(responseStartBlock, responseBlockLen);
    if (status != APP_STATUS_OK)
    {
        g_appNfcSeoulDebugInfo.lastStatus = (uint8_t)status;
        return status;
    }

    App_NfcSeoulWaitSyncReadAck();

    p_result->handled = APP_TRUE;
    p_result->responseCmd1 = response[0];
    p_result->responseCmd2 = response[1];
    App_NfcSeoulDebugRecordResponse(response, responseLength, p_result->handled, p_result->commRequested, APP_STATUS_OK);
    APP_LOGD("NFC", "Seoul response cmd=%02X%02X len=%u comm=%u",
             (unsigned int)response[0],
             (unsigned int)response[1],
             (unsigned int)responseLength,
             (unsigned int)p_result->commRequested);
    return APP_STATUS_OK;
}

const AppNfcSeoulDebugInfo_t *App_NfcSeoulGetDebugInfo(void)
{
    return &g_appNfcSeoulDebugInfo;
}

const AppNfcSeoulLayer1Info_t *App_NfcSeoulGetLayer1Info(void)
{
    return &g_appNfcSeoulLayer1Info;
}
