#include "app_fsm.h"

#include <stdio.h>
#include <string.h>

#include "app_build_config.h"
#include "app_debug.h"
#include "app_hw.h"
#include "app_gpio_lp.h"
#include "app_meter.h"
#include "app_msgq.h"
#include "app_system.h"
#include "main.h"
#include "nfc_lowpower.h"
#include "nfc_secure_auth.h"
#include "nfc_user_command.h"
#include "nfc_app_control_command.h"
#include "app_nfc_seoul_format.h"
#include "app_nbiot.h"
#include "app_meter_storage.h"
#include "app_meter_server_format.h"
#include "app_aux.h"
#include "app_clock.h"
#include "app_selftest.h"
#include "app_comm_param.h"

/* ==========================================================================
 * [가속 테스트 게이트] 주기 3종을 분 단위로 설정 (0 = 해당 항목 비활성화)
 *   - APP_TEST_METER_PERIOD_MIN      : 검침 주기      (NVM 주기 무시, 이 값 사용)
 *   - APP_TEST_SERVICE_TX_PERIOD_MIN : 주기보고(service TX)
 *   - APP_TEST_MGMT_TX_PERIOD_MIN    : MGMT 전송주기
 *   - 활성화되면 App_FsmTxScheduleBypassDebugGuards()가 참이 되어
 *     검침 근접 가드 등 스케줄 가드도 함께 우회된다 (app_fsm.c 하단).
 *   - DL 주기변경/간격분산 커맨드(6.6/6.7)는 NVM(시간 단위)에만 반영되며
 *     이 디버그 주기가 활성화된 동안에는 타이밍에 영향 없음.
 *   - 끄려면 아래 #define APP_TEST_PERIOD_ACCEL 을 주석 처리
 *     (정상: NVM 저장 주기 + 오버라이드 사용)
 * ========================================================================== */
#ifdef APP_TEST_PERIOD_ACCEL

#define APP_TEST_METER_PERIOD_MIN (2u)      /* 검침 주기(분) */
#define APP_TEST_SERVICE_TX_PERIOD_MIN (4u) /* 주기보고(분) */
#define APP_TEST_MGMT_TX_PERIOD_MIN (15u)   /* MGMT 전송주기(분) */

#if (APP_TEST_METER_PERIOD_MIN > 0u)
#define APP_DEBUG_METER_PERIOD_MS ((uint32_t)APP_TEST_METER_PERIOD_MIN * 60000u)
#endif
#if (APP_TEST_SERVICE_TX_PERIOD_MIN > 0u)
#define APP_DEBUG_TX_PERIOD_MS ((uint32_t)APP_TEST_SERVICE_TX_PERIOD_MIN * 60000u)
#endif
#if (APP_TEST_MGMT_TX_PERIOD_MIN > 0u)
#define APP_DEBUG_MGMT_TX_PERIOD_MS ((uint32_t)APP_TEST_MGMT_TX_PERIOD_MIN * 60000u)
#endif

#undef APP_RTC_ALARM_COLLISION_TX_DELAY_SEC
#define APP_RTC_ALARM_COLLISION_TX_DELAY_SEC (10u)

#endif /* APP_TEST_PERIOD_ACCEL */

///////////////////////////////////////////////////////////////////////////////////
#if (APP_EPC_TEST_MODE_ENABLE == APP_TRUE) && (APP_EPC_ACTIVE_TEST_ID == 1u)
/* [[EPC TEST1]] 검침 데이터 수집 신뢰성 시험: 검침 주기만 10초로 단축. */
#define APP_DEBUG_METER_PERIOD_MS (APP_EPC_TEST1_METERING_PERIOD_SEC * 1000u)

#elif (APP_EPC_TEST_MODE_ENABLE == APP_TRUE) && (APP_EPC_ACTIVE_TEST_ID == 2u)
/* [[EPC TEST2]] 체크섬 오류 검출 성능 시험: 검침 주기를 10초로 단축하여
   정상 500회 + 오류 500회 = 1000회를 짧은 시간에 반복 수행. */
#define APP_DEBUG_METER_PERIOD_MS (APP_EPC_TEST2_METERING_PERIOD_SEC * 1000u)

#elif (APP_EPC_TEST_MODE_ENABLE == APP_TRUE) && (APP_EPC_ACTIVE_TEST_ID == 3u)
/* [[EPC TEST3]] 검침 주기를 10초로 단축 */
#define APP_DEBUG_METER_PERIOD_MS (APP_EPC_TEST3_SELFDIAG_PERIOD_SEC * 1000u)

#elif (APP_EPC_TEST_MODE_ENABLE == APP_TRUE) && (APP_EPC_ACTIVE_TEST_ID == 7u)
#define APP_DEBUG_TX_PERIOD_MS (APP_EPC_TEST7_TX_PERIOD_MIN * 60000u)
#define APP_DEBUG_MGMT_TX_PERIOD_MS (APP_EPC_TEST7_TX_PERIOD_MIN * 60000u)

#endif
///////////////////////////////////////////////////////////////////////////////////

static uint32_t App_FsmGetRuntimeMeterPeriodMs(void)
{
#ifdef APP_DEBUG_METER_PERIOD_MS
    return APP_DEBUG_METER_PERIOD_MS;
#else
    return App_CommGetMeterPeriodOverrideMs();
#endif
}

static uint32_t App_FsmGetRuntimeServiceTxPeriodMs(void)
{
#ifdef APP_DEBUG_TX_PERIOD_MS
    return APP_DEBUG_TX_PERIOD_MS;
#else
    return App_CommGetTxPeriodOverrideMs();
#endif
}

#define APP_FSM_MGMT_TX_BUSY_DEFER_MS (30u * 1000u)

/*
 * Debug build only:
 * Disable service/mgmt schedule guards so TX timing follows the configured
 * debug period directly after bootstrap.
 */
static uint8_t App_FsmTxScheduleBypassDebugGuards(void)
{
#if defined(APP_DEBUG_TX_PERIOD_MS) || defined(APP_DEBUG_MGMT_TX_PERIOD_MS)
    return APP_TRUE;
#else
    return APP_FALSE;
#endif
}

/* [METER-KIND 2026-12-03] 저장된 계량기 종류에 따른 저장 레코드 타입. */
static uint8_t App_FsmBootMeterSrcType(void)
{
    return (App_DeviceConfigGetMeterKind() == (uint8_t)APP_METER_KIND_SC1XXX)
               ? (uint8_t)APP_METER_STORAGE_SRC_SC1XXX
               : (uint8_t)APP_METER_STORAGE_SRC_DIGITAL_UART;
}

static uint8_t App_FsmBootMeterType(void)
{
    return (App_DeviceConfigGetMeterKind() == (uint8_t)APP_METER_KIND_SC1XXX)
               ? (uint8_t)APP_METER_STORAGE_METER_TYPE_SC1XXX
               : (uint8_t)APP_METER_STORAGE_METER_TYPE_DIGITAL_UART;
}

#define APP_FSM_TX_SERVICE_SLOT_OFFSET_MS (3u * 60000u)
#define APP_FSM_TX_MGMT_SLOT_OFFSET_MS (8u * 60000u)
#define APP_FSM_TX_METER_PROXIMITY_GUARD_MS (2u * 60000u)
#define APP_FSM_TX_SERVICE_MGMT_GAP_MS (2u * 60000u)
#define APP_FSM_TX_DEVICE_SPREAD_MAX_MS (APP_POLICY_REPORT_SPREAD_FALLBACK_MS)
#define APP_FSM_TX_DAY_WINDOW_SPREAD_MAX_MS (30u * 60000u)

typedef struct
{
    uint8_t initialized;
    uint8_t enabled;
    uint8_t periodHours;
    uint8_t rtcReadyLogged;
    uint8_t holdSkipLogged; /* [[HOLD-SKIP-LOG]] 1=현재 hour 버킷 skip 로그 출력됨 */
    uint8_t holdSkipLoggedHour;
    uint32_t holdSkipLoggedDateKey;
    uint32_t nextDueDateKey;
    uint32_t nextDueMsOfDay;
    uint32_t lastDispatchedSlotKey;
} AppFsmMeterScheduleContext_t;

typedef struct
{
    uint8_t initialized;
    uint8_t enabled;
    uint8_t periodHours;
    uint8_t rtcReadyLogged;
    uint8_t offsetApplied;
    uint32_t nextDueDateKey;
    uint32_t nextDueMsOfDay;
    uint32_t lastDispatchedDateKey;
    uint32_t lastDispatchedMsOfDay;
    uint32_t baseSlotOffsetMs;
    uint32_t fixedOffsetMs;
    uint32_t configuredSpreadMaxMs;
    uint32_t currentJitterMs;
} AppFsmTxScheduleContext_t;

typedef struct
{
    uint8_t active;
    uint8_t rtcValidMode;
    uint8_t phase;
    uint8_t permanent; /* [[TERMINATED-HOLD]] 1=해지 유심: 재시도 없이 리셋까지 차단 */
    uint32_t holdUntilDateKey;
    uint32_t holdUntilMsOfDay;
} AppFsmUsimHoldContext_t;

#define APP_FSM_USIM_SUSPEND_HOLD_HOURS (48u)
#define APP_FSM_USIM_TERMINATED_HOLD_HOURS (168u)

/* [[TERMINATED-HOLD]] 해지 유심(EMM 8 / 2 / 26)은 Attach 를 재시도하지 않는다.
 * 근거: 체크리스트 해지 시나리오 - "단말은 지속적으로 망접속 이력이 없어야 함",
 *       "EMM 26 상태에서도 단말의 추가적인 Attach 는 없어야 함".
 * 종전 168h(7일) 만료 후 자동 재attach 는 7일마다 망접속 이력을 만들므로 규격 위반.
 * APP_TRUE  : 무기한 hold - 리셋(재부팅)으로만 해제된다. 자동 해제 조건 없음.
 * APP_FALSE : 아래 HOLD_HOURS 사용(종전 동작).
 * 해제(유심 재개통)는 현장 리셋 또는 서버/NFC 명령으로만 이루어진다. */
#define APP_FSM_USIM_TERMINATED_HOLD_FOREVER (APP_TRUE)

/* [[HOLD-KEEPALIVE]] 정지 hold 중 wake 주기(ms).
 * 외부 워치독 TPL5010(REXT=150k, tIP≈90분)은 MCU 가 DONE(PB5) 을 먹여야만 살아있고,
 * WAKE 핀은 미연결이라 MCU 를 깨워주지 못한다. 따라서 STOP 이 tIP 를 넘기면
 * 무조건 NRST 리셋이다. hold 만료(48h)까지 잠들어 있으면 90분마다 리셋되어
 * "48시간 후 재시도" 규격이 깨지므로, 1시간마다 깨어 게이트만 확인하고 다시 잠든다.
 * (attach/send 는 게이트가 차단하므로 망접속 이력은 0회 유지)
 * 반드시 TPL5010 tIP(90분) - 여유 보다 작아야 한다. */
#define APP_FSM_USIM_HOLD_KEEPALIVE_MS (3600000u) /* 1h */

static AppFsmContext_t g_appFsmContext;
static AppFsmMeterScheduleContext_t g_appFsmMeterSchedule;
static AppFsmTxScheduleContext_t g_appFsmTxSchedule; /* service server */
static AppFsmUsimHoldContext_t g_appFsmUsimHold;
/* [TERMINATED-HOLD] 부팅 후 첫 게이트 평가에서 hold 상태를 1회 출력하기 위한 플래그.
 * hold 컨텍스트는 RAM(.bss) 전용이므로 리셋하면 초기화된다 - 그 사실을 로그로 남긴다. */
static uint8_t s_appFsmHoldBootSnapshotLogged = APP_FALSE;
extern NFC_LP_Handle_t g_nfcLpHandle;

static void App_FsmMarkComponent(AppFsmComponentId_t id,
                                 uint8_t state,
                                 uint8_t busy,
                                 uint8_t eventPending,
                                 AppStatus_t status);
static AppStatus_t App_FsmHandleRtcWakeRouting(uint32_t rtcAlarmFlags);
static AppStatus_t App_FsmMeterProbeAndStore(void);
static uint32_t App_FsmMeterApplyPostNbiotPowerOffGuard(const char *p_logTag);
static AppStatus_t App_FsmBootMeterProbeOnce(const char *p_tag); /* [METER-PROBE-FRONT] */
static AppStatus_t App_FsmMeterScheduleConsumeDueNow(void);
static AppStatus_t App_FsmTxScheduleConsumeDueNow(uint8_t *p_consumed);
static AppStatus_t App_FsmTxScheduleCheckDue(uint8_t *p_due);
static AppStatus_t App_FsmTxScheduleLoadSpreadMaxMs(uint32_t *p_spreadMaxMs);
static uint8_t App_FsmScheduleIsEarlierOrEqual(uint32_t lhsDateKey,
                                               uint32_t lhsMsOfDay,
                                               uint32_t rhsDateKey,
                                               uint32_t rhsMsOfDay);
static AppStatus_t App_FsmTxScheduleApplyMeterProximityGuard(uint32_t *p_dueDateKey,
                                                             uint32_t *p_dueMsOfDay);
AppStatus_t App_FsmGetNextQrepDueTime(AppDateTime_t *p_dueTime); /* [QREP-SCHEDULE] 3단계 min-due 합류용 */
static void App_FsmUsimHoldClear(void);
static AppStatus_t App_FsmUsimHoldActivate(uint8_t phase);
static AppStatus_t App_FsmUsimHoldGateNbiotWake(uint8_t *p_blocked);
static const char *App_FsmNfcGetWakeEventName(NFC_WakeupEvent_t event);
static AppStatus_t App_FsmNfcWaitPtReadAck(uint8_t *p_status0, uint8_t *p_status1);
static uint8_t App_FsmIsNbiotBusyWindowActive(void);
static const char *App_FsmNfcGetAuthStateName(NFC_AUTH_State_t state);
static uint8_t App_FsmNfcIsNonFatalCmdResult(NFC_CMD_Result_t cmdStatus);

NFC_NTP53321_Handle_t g_nfcTagHandle;
NFC_AUTH_Handle_t g_nfcAuthHandle;
NFC_CMD_Handle_t g_nfcCmdHandle;
NFC_LP_Handle_t g_nfcLpHandle;
static volatile uint8_t g_nfcIrqPending;
static volatile uint8_t g_appFsmNfcStopOriginPending;
static volatile uint8_t g_appFsmNfcDropAwakeTagPending;
static volatile NFC_WakeupEvent_t g_nfcWakeEvent = NFC_WAKEUP_EVENT_UNKNOWN;
static volatile uint8_t g_appFsmNfcBusyReplyPending = APP_FALSE;
/* [NFC-AWAKE-BUSY] awake-origin 세션 1프레임 제한 표지:
 * 세션을 1프레임만 진행해 busy 응답 1건으로 종료하기 위한 플래그. */
static volatile uint8_t g_appFsmNfcAwakeBusyOneShot = APP_FALSE;
static volatile uint8_t g_appFsmNbiotBusyWindow = APP_FALSE;
static uint8_t g_nfcReady = APP_FALSE;
static uint8_t g_appFsmInitialBootRoutineQueued = APP_FALSE;
static uint8_t g_appFsmWakeCollectionPending = APP_FALSE;
static uint8_t g_appFsmFirstAttachCycleDone = APP_FALSE;
/* [METER-PROBE-FRONT] 부팅 1차 계량기 실측 결과 캐시.
 * 실측을 NBIOT 트랙(attach 15.7s) 앞으로 옮기면서, 뒤쪽 [[BootLiveTx]] 가 같은
 * 결과를 재사용하도록 보관한다. 재실측하지 않으므로 부팅 시간 변화는 0 이다. */
static AppMeterStorageRecord_t s_appFsmBootLiveRecord;
static uint8_t s_appFsmBootLiveProbeDone = APP_FALSE;
static uint8_t g_appFsmRtcMeterWakePending = APP_FALSE;
static uint8_t g_appFsmRtcTxWakePending = APP_FALSE;
static uint8_t g_appFsmRtcServiceTxWakePending = APP_FALSE;
static uint8_t g_appFsmRtcMgmtTxWakePending = APP_FALSE;
static uint8_t g_appFsmMgmtTxCarryPendingAfterAbort = APP_FALSE;
/* [MGMT-CONSUME-ON-SUCCESS 2026-11-27] mgmt 도 QREP 과 같은 규칙으로 소비한다.
 * QREP 은 "세션 열기(FSM 창 판정)"와 "보내기(MaybeSend)"가 분리돼 있고 1일 1회 권한은
 * 전송 성공 시에만 소비된다. mgmt 는 창 판정 즉시 MarkFired 로 소비해, 전송이 실패해도
 * 그날 mgmt 보고가 통째로 사라졌다(실측 11-27 11:08 겹침 wake - service 가 저장 레코드를
 * 선소비 -> [Stor] cnt=0(skip) -> mgmt 0발, 그날 복구 불가).
 * 이 플래그는 "창 판정으로 발화했으나 아직 소비하지 않음"을 뜻한다. */
static uint8_t g_appFsmMgmtTxFirePending = APP_FALSE;
/* [TX-AFTER-METER 2026-11-26] 충돌 wake 에서 검침 완료 후 전송 판정을 이어가기 위한 예약.
 * g_appFsmWakeCollectionPending 과 분리한다(그 플래그는 부팅/NFC/hold 등 다수 경로가 공유). */
static uint8_t g_appFsmTxAfterMeterPending = APP_FALSE;
/* [MGMT-WINDOW-DUE 2026-11-26] mgmt 하루 1회 발화 dedupe(날짜키). RAM 전용(리셋 시 초기화). */
static uint32_t g_appFsmMgmtTxLastFiredDateKey = 0u;
static AppStatus_t App_FsmRunTxWakeTracks(uint8_t deleteOnServiceTx);
#if (APP_FSM_MGMT_WINDOW_DUE_ENABLE == APP_TRUE)
static void App_FsmMgmtTxScheduleMarkFired(void);
#endif

static const uint8_t g_nfcMasterKey[NFC_AUTH_KEY_SIZE] = APP_NFC_MASTER_KEY_BYTES;

static void App_FsmNfcWakeupCallback(NFC_WakeupEvent_t event)
{
    g_nfcWakeEvent = event;
    APP_LOGD("FSM", "trace nfc wake cb event=%s", App_FsmNfcGetWakeEventName(event));
}

/* [METER-KIND 2026-12-03] 저장된 계량기 종류에 맞춰 UART baud 를 적용한다.
 *  NORMAL(기본)이면 현재 baud 와 같으므로 아무 것도 하지 않는다(기존 동작 불변). */
static AppStatus_t App_FsmMeterApplyKindBaud(void)
{
    uint32_t want = (uint32_t)APP_METER_BAUDRATE_FOR_KIND(App_DeviceConfigGetMeterKind());
    uint32_t ovr = App_DeviceConfigGetMeterBaudOverride();

    /* [DEVCFG-NET] baud 강제값(devcfg[118..121])이 있으면 종류 기반 값보다 우선한다. */
    if (ovr != 0u)
    {
        want = ovr;
    }

    if ((uint32_t)APP_UART_METER_HANDLE->Init.BaudRate == want)
    {
        return APP_STATUS_OK;
    }

    APP_UART_METER_HANDLE->Init.BaudRate = want;
    if (HAL_UART_Init(APP_UART_METER_HANDLE) != HAL_OK)
    {
        APP_LOGW("FSM", "[MeterKind] meter uart baud %lu init failed", (unsigned long)want);
        return APP_STATUS_UART_TIMEOUT;
    }
    APP_LOGN("FSM", "[MeterKind] meter uart baud -> %lu (%s)", (unsigned long)want,
             App_DeviceConfigMeterKindName(App_DeviceConfigGetMeterKind()));
    return APP_STATUS_OK;
}

static AppStatus_t App_FsmMeterReinitUart(uint32_t settleDelayMs)
{
    APP_RETURN_IF_FALSE(APP_UART_METER_HANDLE->Instance == USART2, APP_STATUS_HW_HANDLE_INVALID);
    (void)App_FsmMeterApplyKindBaud();

    App_GpioLpRestoreMeterUartPins();

    (void)HAL_UART_AbortReceive_IT(APP_UART_METER_HANDLE);
    __HAL_UART_CLEAR_FLAG(APP_UART_METER_HANDLE,
                          UART_CLEAR_OREF | UART_CLEAR_FEF | UART_CLEAR_NEF | UART_CLEAR_PEF);
    __HAL_UART_SEND_REQ(APP_UART_METER_HANDLE, UART_RXDATA_FLUSH_REQUEST);

    HAL_Delay(APP_SELFTEST_UART_METER_REINIT_PREP_DELAY_MS);

    __HAL_UART_CLEAR_FLAG(APP_UART_METER_HANDLE,
                          UART_CLEAR_OREF | UART_CLEAR_FEF | UART_CLEAR_NEF | UART_CLEAR_PEF);
    __HAL_UART_SEND_REQ(APP_UART_METER_HANDLE, UART_RXDATA_FLUSH_REQUEST);

    HAL_Delay(settleDelayMs);
    return APP_STATUS_OK;
}

static AppStatus_t App_FsmMeterReceiveBlocking(uint8_t *p_buffer,
                                               uint16_t length,
                                               uint32_t timeoutMs)
{
    HAL_StatusTypeDef halStatus;

    APP_RETURN_IF_FALSE(p_buffer != NULL, APP_STATUS_INVALID_PARAM);
    APP_RETURN_IF_FALSE(length > 0u, APP_STATUS_INVALID_PARAM);

    __HAL_UART_CLEAR_FLAG(APP_UART_METER_HANDLE,
                          UART_CLEAR_OREF | UART_CLEAR_FEF | UART_CLEAR_NEF | UART_CLEAR_PEF);
    __HAL_UART_SEND_REQ(APP_UART_METER_HANDLE, UART_RXDATA_FLUSH_REQUEST);

    halStatus = HAL_UART_Receive(APP_UART_METER_HANDLE,
                                 p_buffer,
                                 length,
                                 timeoutMs);
    if (halStatus == HAL_TIMEOUT)
    {
        (void)HAL_UART_AbortReceive(APP_UART_METER_HANDLE);
        __HAL_UART_CLEAR_FLAG(APP_UART_METER_HANDLE,
                              UART_CLEAR_OREF | UART_CLEAR_FEF | UART_CLEAR_NEF | UART_CLEAR_PEF);
        __HAL_UART_SEND_REQ(APP_UART_METER_HANDLE, UART_RXDATA_FLUSH_REQUEST);
        return APP_STATUS_UART_TIMEOUT;
    }
    APP_RETURN_IF_FALSE(halStatus == HAL_OK, APP_STATUS_UART_RX_FAILED);
    return APP_STATUS_OK;
}

static uint32_t App_FsmMeterApplyPostNbiotPowerOffGuard(const char *p_logTag)
{
    uint32_t elapsedSincePowerOffDoneMs = 0u;
    /* [METER-GUARD] 자가진단용 SETTLE_DELAY 대신 검침 wake 전용 가드를 쓴다.
     * 300 ms 에서 시작한 회차가 실패하고 555 ms 이상에서 성공한 실측에 근거. */
    uint32_t minGuardMs = APP_FSM_METER_WAKE_POST_NBIOT_GUARD_MS;
    const AppNbiotCarrierContext_t *pCarrierContext = App_NBIoTCarrierGetContext();

    if (pCarrierContext != NULL)
    {
        if (pCarrierContext->lastPowerOffCfun0Status != APP_STATUS_OK)
        {
            minGuardMs = APP_SELFTEST_UART_METER_POST_CFUN_FAIL_SETTLE_DELAY_MS;
        }

        if (pCarrierContext->lastPowerOffDoneTick != 0u)
        {
            elapsedSincePowerOffDoneMs = HAL_GetTick() - pCarrierContext->lastPowerOffDoneTick;
            if (elapsedSincePowerOffDoneMs < minGuardMs)
            {
                uint32_t waitMs = minGuardMs - elapsedSincePowerOffDoneMs;
                APP_LOGN("FSM", "%s apply post-NBIOT power-off guard wait=%lu ms (elapsed=%lu ms, min=%lu ms, cfun0Status=%ld)",
                         (p_logTag != NULL) ? p_logTag : "[MeterWake]",
                         (unsigned long)waitMs,
                         (unsigned long)elapsedSincePowerOffDoneMs,
                         (unsigned long)minGuardMs,
                         (long)pCarrierContext->lastPowerOffCfun0Status);
                HAL_Delay(waitMs);
                elapsedSincePowerOffDoneMs = HAL_GetTick() - pCarrierContext->lastPowerOffDoneTick;
            }
        }
    }

    return elapsedSincePowerOffDoneMs;
}

static AppStatus_t App_FsmMeterProbeAndStore(void)
{
    /* [METER-KIND] 런타임 분기: 저장값이 SC1XXX 이면 아래 블록 수행 */
    if (App_DeviceConfigGetMeterKind() == (uint8_t)APP_METER_KIND_SC1XXX)
    {
        uint8_t meterReply[APP_SELFTEST_UART_RX_BUFFER_SIZE] = {0};
        uint8_t storageEnabledPrev;
        uint8_t attempt;
        AppStatus_t status;
        uint32_t elapsedSincePowerOffDoneMs = App_FsmMeterApplyPostNbiotPowerOffGuard("[MeterWake]");

        APP_LOGN("FSM", "[MeterWake] scheduled SC1xxx meter probe start (since NBIOT power-off done=%lu ms)",
                 (unsigned long)elapsedSincePowerOffDoneMs);

        /* [METER-WAKE-RETRY 2026-12-16] 1차 무응답이면 펄스부터 다시 한다. */
        for (attempt = 1u; attempt <= APP_FSM_METER_WAKE_ATTEMPTS; attempt++)
        {
            (void)memset(meterReply, 0, sizeof(meterReply));
            App_GpioLpConfigOutput(Meter_TX_GPIO_Port, Meter_TX_Pin, GPIO_PIN_RESET);
            App_DelaySleep(125u);
            HAL_GPIO_WritePin(Meter_TX_GPIO_Port, Meter_TX_Pin, GPIO_PIN_SET);
            App_DelaySleep(125u);
            HAL_GPIO_WritePin(Meter_TX_GPIO_Port, Meter_TX_Pin, GPIO_PIN_RESET);
            App_DelaySleep(125u);
            HAL_GPIO_WritePin(Meter_TX_GPIO_Port, Meter_TX_Pin, GPIO_PIN_SET);
            App_DelaySleep(125u);
            HAL_GPIO_WritePin(Meter_TX_GPIO_Port, Meter_TX_Pin, GPIO_PIN_RESET);
            App_DelaySleep(300u);

            status = App_FsmMeterReinitUart(APP_SELFTEST_UART_METER_REINIT_SETTLE_DELAY_MS);
            if (status == APP_STATUS_OK)
            {
                status = App_FsmMeterReceiveBlocking(meterReply,
                                                     APP_SELFTEST_UART_METER_SC1xxx_EXPECTED_RX_MIN_LEN,
                                                     APP_SELFTEST_UART_REPLY_METER_SC1xxx_TIMEOUT_MS);
            }

            HAL_Delay(100u);
            App_GpioLpConfigOutput(Meter_TX_GPIO_Port, Meter_TX_Pin, GPIO_PIN_RESET);

            if (status == APP_STATUS_OK)
            {
                break;
            }
            APP_LOGW("FSM", "[MeterWake] probe attempt %u/%u failed status=%ld",
                     (unsigned int)attempt, (unsigned int)APP_FSM_METER_WAKE_ATTEMPTS, (long)status);
            if (attempt < APP_FSM_METER_WAKE_ATTEMPTS)
            {
                HAL_Delay(APP_FSM_METER_WAKE_RETRY_DELAY_MS);
            }
        }

        if (status != APP_STATUS_OK)
        {
            APP_LOGW("FSM", "[MeterWake] uart rx failed/timeout status=%ld -> store placeholder record",
                     (long)status);
            /* [DIAG-BITS] TX0_MON 판독: 단선(HIGH 정적)=bit12, 불량(ACTIVE)=bit13 */
            if (App_SelfTestProbeTx0MonActivityPublic() == APP_FALSE)
            {
                App_SelfTestSetDiagBit(APP_DIAG_BIT_METER_OPEN); /* 단선(HIGH 정적)만 보고 */
            }
            (void)App_MeterStorePlaceholderRecord(App_FsmBootMeterSrcType(), App_FsmBootMeterType());
            return status;
        }

        App_LogHexDump(APP_LOG_LEVEL_DEBUG,
                       "FSM",
                       (const uint8_t *)meterReply,
                       APP_SELFTEST_UART_METER_SC1xxx_EXPECTED_RX_MIN_LEN);

        storageEnabledPrev = App_MeterIsStorageEnabled();
        App_MeterSetStorageEnabled(APP_TRUE);
        status = App_MeterSC1xxxProcessReceivedData((const uint8_t *)meterReply,
                                                    APP_SELFTEST_UART_METER_SC1xxx_EXPECTED_RX_MIN_LEN);
        App_MeterSetStorageEnabled(storageEnabledPrev);
        if (status != APP_STATUS_OK)
        {
            APP_LOGW("FSM", "[MeterWake] process received data reported status=%ld", (long)status);
            return status;
        }

        APP_LOGN("FSM", "[MeterWake] scheduled SC1xxx meter record stored");
        return APP_STATUS_OK;
    }
    static const uint8_t meterWakeFrame[] = {0x10, 0x5B, 0x01, 0x5C, 0x16};
    uint8_t meterReply[APP_SELFTEST_UART_RX_BUFFER_SIZE] = {0};
    uint8_t storageEnabledPrev;
    uint8_t attempt;
    AppStatus_t status;
    uint32_t elapsedSincePowerOffDoneMs = App_FsmMeterApplyPostNbiotPowerOffGuard("[MeterWake]");

    APP_LOGN("FSM", "[MeterWake] scheduled meter probe start (since NBIOT power-off done=%lu ms)",
             (unsigned long)elapsedSincePowerOffDoneMs);

    /* [METER-WAKE-RETRY 2026-12-16] 전원차단 직후 1차 시도가 무응답으로 끝나는
     * 회차가 있다(실기 620 ms 시작 5회 전부 실패). 가드를 1500 ms 로 올린 뒤에도
     * 실패하면 wake 프레임을 1회 더 보낸다. placeholder 저장은 두 번 다 실패한
     * 경우에만 일어난다 - 종전에는 1차 실패 즉시 placeholder 였다. */
    for (attempt = 1u; attempt <= APP_FSM_METER_WAKE_ATTEMPTS; attempt++)
    {
        (void)memset(meterReply, 0, sizeof(meterReply));
        App_GpioLpConfigOutput(Meter_TX_GPIO_Port, Meter_TX_Pin, GPIO_PIN_SET);
        HAL_Delay(100u);

        status = App_FsmMeterReinitUart(APP_SELFTEST_UART_METER_REINIT_SETTLE_DELAY_MS);
        if (status == APP_STATUS_OK)
        {
            if (HAL_UART_Transmit(APP_UART_METER_HANDLE,
                                  (uint8_t *)meterWakeFrame,
                                  (uint16_t)sizeof(meterWakeFrame),
                                  APP_SELFTEST_UART_TIMEOUT_MS) != HAL_OK)
            {
                status = APP_STATUS_UART_TX_FAILED;
            }
            else
            {
                status = App_FsmMeterReceiveBlocking(meterReply,
                                                     APP_SELFTEST_UART_METER_NORMAL_EXPECTED_RX_MIN_LEN,
                                                     APP_SELFTEST_UART_REPLY_METER_NORMAL_TIMEOUT_MS);
            }
        }

        HAL_Delay(100u);
        App_GpioLpConfigOutput(Meter_TX_GPIO_Port, Meter_TX_Pin, GPIO_PIN_RESET);

        if (status == APP_STATUS_OK)
        {
            break;
        }
        APP_LOGW("FSM", "[MeterWake] probe attempt %u/%u failed status=%ld",
                 (unsigned int)attempt, (unsigned int)APP_FSM_METER_WAKE_ATTEMPTS, (long)status);
        if (attempt < APP_FSM_METER_WAKE_ATTEMPTS)
        {
            HAL_Delay(APP_FSM_METER_WAKE_RETRY_DELAY_MS);
        }
    }

    if (status != APP_STATUS_OK)
    {
        APP_LOGW("FSM", "[MeterWake] uart rx failed/timeout status=%ld -> store placeholder record",
                 (long)status);
        /* [DIAG-BITS] TX0_MON 판독: 단선(HIGH 정적)=bit12, 불량(ACTIVE)=bit13 */
        if (App_SelfTestProbeTx0MonActivityPublic() == APP_FALSE)
        {
            App_SelfTestSetDiagBit(APP_DIAG_BIT_METER_OPEN); /* 단선(HIGH 정적)만 보고 */
        }
        (void)App_MeterStorePlaceholderRecord(App_FsmBootMeterSrcType(), App_FsmBootMeterType());
        return status;
    }
    APP_LOGN("FSM", "[MeterWake] meter probe ok attempt=%u", (unsigned int)attempt);

    App_LogHexDump(APP_LOG_LEVEL_DEBUG,
                   "FSM",
                   (const uint8_t *)meterReply,
                   APP_SELFTEST_UART_METER_NORMAL_EXPECTED_RX_MIN_LEN);
    /* [DIAG-BITS] 계량기 통신 성공 - 단선 비트 해제 */
    App_SelfTestClearDiagBit(APP_DIAG_BIT_METER_OPEN);

    storageEnabledPrev = App_MeterIsStorageEnabled();
    App_MeterSetStorageEnabled(APP_TRUE);
    status = App_MeterProcessReceivedData((const uint8_t *)meterReply,
                                          APP_SELFTEST_UART_METER_NORMAL_EXPECTED_RX_MIN_LEN);
    App_MeterSetStorageEnabled(storageEnabledPrev);
    if (status != APP_STATUS_OK)
    {
        /* App_MeterProcessReceivedData 내부에서 파싱 실패 시 이미 치환 레코드를
         * 저장하므로 여기서는 로그만 남기고 정상 흐름으로 리턴한다. */
        APP_LOGW("FSM", "[MeterWake] process received data reported status=%ld", (long)status);
        return status;
    }

    APP_LOGN("FSM", "[MeterWake] scheduled meter record stored");
    return APP_STATUS_OK;
}

/* [[PROBE-TAG]] 로그 태그를 호출자가 지정한다.
 * 종전에는 부팅 1차 프로브 태그("[[BootLiveTx]]")가 하드코딩되어, NFC 태깅으로
 * 실시간 검침을 해도 부팅 로그처럼 보여 원인 추적이 어려웠다.
 *   부팅 1차 프로브 : "[[BootLiveTx]]"
 *   NFC 실시간 검침 : "[[NfcRtProbe]]"
 * p_logTag == NULL 이면 종전과 동일하게 "[[BootLiveTx]]" 로 폴백한다.
 * 동작(검침/저장/응답)은 변경하지 않는다 - 로그 구분자만 달라진다. */
AppStatus_t App_FsmMeterProbeNoStore(const char *p_logTag,
                                     AppMeterStorageRecord_t *p_liveRecord)
{
    /* [METER-KIND] 런타임 분기: 저장값이 SC1XXX 이면 아래 블록 수행 */
    if (App_DeviceConfigGetMeterKind() == (uint8_t)APP_METER_KIND_SC1XXX)
    {
        uint8_t meterReply[APP_SELFTEST_UART_RX_BUFFER_SIZE] = {0};
        AppStatus_t status;
        uint8_t attempt;
        uint32_t elapsedSincePowerOffDoneMs;

        const char *p_tag;
        APP_RETURN_IF_FALSE(p_liveRecord != NULL, APP_STATUS_INVALID_PARAM);
        p_tag = (p_logTag != NULL) ? p_logTag : "[[BootLiveTx]]";
        elapsedSincePowerOffDoneMs = App_FsmMeterApplyPostNbiotPowerOffGuard(p_tag);
        APP_LOGN("FSM", "%s first SC1xxx meter probe start (no storage, since NBIOT power-off done=%lu ms)", p_tag,
                 (unsigned long)elapsedSincePowerOffDoneMs);

        /* [BOOT-RETRY 2026-12-17] 종전에는 1차 무응답이 곧바로 placeholder 레코드였다.
         *  실기(12-17 10:57) 부팅 1회차가 status=13 으로 끝나 무시각 placeholder 1건이
         *  생성됐다. placeholder 는 서버로 전송되는 레코드이므로 재시도로 회복한다.
         *  SC1xxx 는 송신 프레임 없이 TX 토글 파형이 wake 신호이므로 회차마다 파형부터
         *  다시 만든다. placeholder 는 모든 회차가 실패한 경우에만 생성한다. */
        status = APP_STATUS_UART_TIMEOUT;
        for (attempt = 1u; attempt <= APP_FSM_METER_WAKE_ATTEMPTS; attempt++)
        {
        (void)memset(meterReply, 0, sizeof(meterReply));

        App_GpioLpConfigOutput(Meter_TX_GPIO_Port, Meter_TX_Pin, GPIO_PIN_RESET);
        App_DelaySleep(125u);
        HAL_GPIO_WritePin(Meter_TX_GPIO_Port, Meter_TX_Pin, GPIO_PIN_SET);
        App_DelaySleep(125u);
        HAL_GPIO_WritePin(Meter_TX_GPIO_Port, Meter_TX_Pin, GPIO_PIN_RESET);
        App_DelaySleep(125u);
        HAL_GPIO_WritePin(Meter_TX_GPIO_Port, Meter_TX_Pin, GPIO_PIN_SET);
        App_DelaySleep(125u);
        HAL_GPIO_WritePin(Meter_TX_GPIO_Port, Meter_TX_Pin, GPIO_PIN_RESET);
        App_DelaySleep(300u);

        status = App_FsmMeterReinitUart(APP_SELFTEST_UART_METER_REINIT_SETTLE_DELAY_MS);
        if (status != APP_STATUS_OK)
        {
            APP_LOGW("FSM", "%s uart reinit failed status=%ld (attempt %u/%u)", p_tag,
                     (long)status, (unsigned int)attempt, (unsigned int)APP_FSM_METER_WAKE_ATTEMPTS);
            break;   /* UART 재초기화 실패는 재시도로 회복되지 않는다 */
        }

        status = App_FsmMeterReceiveBlocking(meterReply,
                                             APP_SELFTEST_UART_METER_SC1xxx_EXPECTED_RX_MIN_LEN,
                                             APP_SELFTEST_UART_REPLY_METER_SC1xxx_TIMEOUT_MS);

        HAL_Delay(100u);
        App_GpioLpConfigOutput(Meter_TX_GPIO_Port, Meter_TX_Pin, GPIO_PIN_RESET);

        if (status == APP_STATUS_OK)
        {
            break;
        }
        APP_LOGW("FSM", "%s first SC1xxx meter probe attempt %u/%u failed status=%ld", p_tag,
                 (unsigned int)attempt, (unsigned int)APP_FSM_METER_WAKE_ATTEMPTS, (long)status);
        if (attempt < APP_FSM_METER_WAKE_ATTEMPTS)
        {
            HAL_Delay(APP_FSM_METER_WAKE_RETRY_DELAY_MS);
        }
        }

        if (status != APP_STATUS_OK)
        {
            APP_LOGW("FSM", "%s uart rx failed/timeout status=%ld -> build placeholder live record", p_tag,
                     (long)status);
            /* [DIAG-BITS] TX0_MON 판독 결과 저장 */
            if (App_SelfTestProbeTx0MonActivityPublic() == APP_FALSE)
            {
                App_SelfTestSetDiagBit(APP_DIAG_BIT_METER_OPEN); /* 단선(HIGH 정적)만 보고 */
            }
            return App_MeterBuildPlaceholderRecord(p_liveRecord, App_FsmBootMeterSrcType(), App_FsmBootMeterType());
        }

        if (attempt > 1u)
        {
            APP_LOGN("FSM", "%s first SC1xxx meter probe recovered on attempt %u", p_tag,
                     (unsigned int)attempt);
        }

        App_LogHexDump(APP_LOG_LEVEL_DEBUG,
                       "FSM",
                       (const uint8_t *)meterReply,
                       APP_SELFTEST_UART_METER_SC1xxx_EXPECTED_RX_MIN_LEN);

        status = App_MeterSC1xxxBuildLiveRecordFromReceivedData((const uint8_t *)meterReply,
                                                                APP_SELFTEST_UART_METER_SC1xxx_EXPECTED_RX_MIN_LEN,
                                                                p_liveRecord);
        if (status != APP_STATUS_OK)
        {
            APP_LOGW("FSM", "%s build live record failed status=%ld -> build placeholder live record", p_tag,
                     (long)status);
            return App_MeterBuildPlaceholderRecord(p_liveRecord, App_FsmBootMeterSrcType(), App_FsmBootMeterType());
        }
        APP_LOGN("FSM", "%s first SC1xxx meter record prepared for service+mgmt send (not stored)", p_tag);
        return APP_STATUS_OK;
    }
    static const uint8_t meterWakeFrame[] = {0x10, 0x5B, 0x01, 0x5C, 0x16};
    uint8_t meterReply[APP_SELFTEST_UART_RX_BUFFER_SIZE] = {0};
    uint8_t attempt;
    AppStatus_t status;
    uint32_t elapsedSincePowerOffDoneMs;

    const char *p_tag;
    APP_RETURN_IF_FALSE(p_liveRecord != NULL, APP_STATUS_INVALID_PARAM);
    p_tag = (p_logTag != NULL) ? p_logTag : "[[BootLiveTx]]";

    elapsedSincePowerOffDoneMs = App_FsmMeterApplyPostNbiotPowerOffGuard(p_tag);
    APP_LOGN("FSM", "%s first meter probe start (no storage, since NBIOT power-off done=%lu ms)", p_tag,
             (unsigned long)elapsedSincePowerOffDoneMs);

    /* [BOOT-RETRY 2026-12-17] 종전에는 1차 무응답이 곧바로 placeholder 레코드였다.
     *  실기(12-17 10:57) 부팅 1회차가 status=13 으로 끝나 무시각 placeholder 1건이
     *  생성됐다. placeholder 도 서버로 전송되는 레코드이므로 wake 프레임을 다시 보내
     *  회복을 시도하고, placeholder 는 모든 회차가 실패한 경우에만 만든다. */
    status = APP_STATUS_UART_TIMEOUT;
    for (attempt = 1u; attempt <= APP_FSM_METER_WAKE_ATTEMPTS; attempt++)
    {
    (void)memset(meterReply, 0, sizeof(meterReply));

    App_GpioLpConfigOutput(Meter_TX_GPIO_Port, Meter_TX_Pin, GPIO_PIN_SET);
    HAL_Delay(100u);

    status = App_FsmMeterReinitUart(APP_SELFTEST_UART_METER_REINIT_SETTLE_DELAY_MS);
    if (status != APP_STATUS_OK)
    {
        App_GpioLpConfigOutput(Meter_TX_GPIO_Port, Meter_TX_Pin, GPIO_PIN_RESET);
        APP_LOGW("FSM", "%s uart reinit failed status=%ld (attempt %u/%u)", p_tag,
                 (long)status, (unsigned int)attempt, (unsigned int)APP_FSM_METER_WAKE_ATTEMPTS);
        break;   /* UART 재초기화 실패는 재시도로 회복되지 않는다 */
    }

    if (HAL_UART_Transmit(APP_UART_METER_HANDLE,
                          (uint8_t *)meterWakeFrame,
                          (uint16_t)sizeof(meterWakeFrame),
                          APP_SELFTEST_UART_TIMEOUT_MS) != HAL_OK)
    {
        status = APP_STATUS_UART_TX_FAILED;
    }
    else
    {
        status = App_FsmMeterReceiveBlocking(meterReply,
                                            APP_SELFTEST_UART_METER_NORMAL_EXPECTED_RX_MIN_LEN,
                                            APP_SELFTEST_UART_REPLY_METER_NORMAL_TIMEOUT_MS);
    }

    HAL_Delay(100u);
    App_GpioLpConfigOutput(Meter_TX_GPIO_Port, Meter_TX_Pin, GPIO_PIN_RESET);

    if (status == APP_STATUS_OK)
    {
        break;
    }
    APP_LOGW("FSM", "%s first meter probe attempt %u/%u failed status=%ld", p_tag,
             (unsigned int)attempt, (unsigned int)APP_FSM_METER_WAKE_ATTEMPTS, (long)status);
    if (attempt < APP_FSM_METER_WAKE_ATTEMPTS)
    {
        HAL_Delay(APP_FSM_METER_WAKE_RETRY_DELAY_MS);
    }
    }

    if (status != APP_STATUS_OK)
    {
        APP_LOGW("FSM", "%s uart rx failed/timeout status=%ld -> build placeholder live record", p_tag,
                 (long)status);
        /* [DIAG-BITS] TX0_MON 판독 결과 저장 */
        if (App_SelfTestProbeTx0MonActivityPublic() == APP_FALSE)
        {
            App_SelfTestSetDiagBit(APP_DIAG_BIT_METER_OPEN); /* 단선(HIGH 정적)만 보고 */
        }
        return App_MeterBuildPlaceholderRecord(p_liveRecord, App_FsmBootMeterSrcType(), App_FsmBootMeterType());
    }

    if (attempt > 1u)
    {
        APP_LOGN("FSM", "%s first meter probe recovered on attempt %u", p_tag,
                 (unsigned int)attempt);
    }

    App_LogHexDump(APP_LOG_LEVEL_DEBUG,
                   "FSM",
                   (const uint8_t *)meterReply,
                   APP_SELFTEST_UART_METER_NORMAL_EXPECTED_RX_MIN_LEN);

    status = App_MeterBuildLiveRecordFromReceivedData((const uint8_t *)meterReply,
                                                      APP_SELFTEST_UART_METER_NORMAL_EXPECTED_RX_MIN_LEN,
                                                      p_liveRecord);
    if (status != APP_STATUS_OK)
    {
        APP_LOGW("FSM", "%s build live record failed status=%ld -> build placeholder live record", p_tag,
                 (long)status);
        return App_MeterBuildPlaceholderRecord(p_liveRecord, App_FsmBootMeterSrcType(), App_FsmBootMeterType());
    }
    APP_LOGN("FSM", "%s first meter record prepared for service+mgmt send (not stored)", p_tag);
    return APP_STATUS_OK;
}

static AppStatus_t App_FsmRunTxWakeTracks(uint8_t deleteOnServiceTx)
{
    if ((g_appFsmRtcServiceTxWakePending == APP_TRUE) &&
        (g_appFsmRtcMgmtTxWakePending == APP_TRUE))
    {
        APP_LOGW("FSM", "[WakeTrack] service+mgmt due together -> run service first");
    }

    if (g_appFsmRtcServiceTxWakePending == APP_TRUE)
    {
        (void)App_NBIoTServicePlatformWakeTrack(deleteOnServiceTx);

#if (APP_COMM_PARAM_AUTOTUNE_ENABLE == APP_TRUE)
        if ((g_appFsmRtcMgmtTxWakePending == APP_TRUE) &&
            (App_CommShouldAbortRemainingServerTx() == APP_TRUE))
        {
            APP_LOGW("FSM", "[WakeTrack] policy updated -> stop remaining server tx in this wake, keep mgmt for next wake");
            g_appFsmMgmtTxCarryPendingAfterAbort = APP_TRUE;
            return APP_STATUS_OK;
        }
#endif
    }

    if (g_appFsmRtcMgmtTxWakePending == APP_TRUE)
    {
        AppStatus_t mgmtWakeStatus = APP_STATUS_OK;
        /* [MGMT-STORAGE-ONLY 2026-11-27] mgmt 는 저장 경로만 쓴다.
         * 종전 [MGMT-LIVE-BENCH](0074) 는 service 가 저장 레코드를 선소비하던 시절
         * "보낼 레코드가 없다"를 우회하려고 계량기를 1회 직접 읽어 live 전송했다.
         * 74a00b0 에서 service 가 삭제하지 않게 되면서(service = 신규분만 전송+표시,
         * mgmt = 적재분 전체 전송 후 삭제) 저장 경로가 항상 채워지므로 live probe 는
         * 불필요하다. 실측 11-27 16:53 겹침 wake: service 가 unsent 2건 남기고 전송 ->
         * mgmt 가 [Stor] saved cnt=2 로 정상 전송(port=6001 seq=6 ACK).
         * 부작용 제거: 이 probe 는 모뎀 RF 가 살아있는 구간(전원차단 후 0 ms)에서
         * 계량기를 읽어 status=13(meter rx line IDLE)으로 실패 -> placeholder 생성 ->
         * 진단비트 METER_OPEN(0x1000) 이 mgmt selftest 트레일러에 실려 서버로
         * "계량기 단선"이 오보고됐다(같은 로그 st=4096, 계량기는 정상).
         * wake 1회 약 2초(probe 타임아웃)도 함께 줄어든다. */
        mgmtWakeStatus = App_NBIoTMgmtSocketWakeTrack(APP_TRUE);

#if (APP_FSM_MGMT_WINDOW_DUE_ENABLE == APP_TRUE)
        /* [MGMT-CONSUME-ON-SUCCESS 2026-11-27] QREP 과 동일: 전송 성공 시에만 그날 1회를
         * 소비한다. 실패하면 창(2~4h) 안의 다음 AlarmB 에서 다시 pending 이 되고, 창을
         * 벗어나면 carry 로 다음 wake 1회까지 연장한다. AlarmB 무장 시각은
         * App_FsmCalcNextDayWindowDue 가 항상 미래값만 주므로 추가 wake 는 생기지 않는다. */
        if (mgmtWakeStatus == APP_STATUS_OK)
        {
            if (g_appFsmMgmtTxFirePending == APP_TRUE)
            {
                g_appFsmMgmtTxFirePending = APP_FALSE;
                App_FsmMgmtTxScheduleMarkFired();
                APP_LOGN("FSM", "[MgmtTx] tx OK -> mgmt window consumed for today");
            }
        }
        else
        {
            APP_LOGW("FSM", "[MgmtTx] tx failed status=%d -> keep window unconsumed (retry next wake)",
                     (int)mgmtWakeStatus);
            g_appFsmMgmtTxFirePending = APP_TRUE;
            g_appFsmMgmtTxCarryPendingAfterAbort = APP_TRUE;
        }
#endif
    }

    /* NFC 요청 등으로 service/mgmt 어느 쪽도 pending 이 아닌 wake: service 1회 전송 */
    if ((g_appFsmRtcServiceTxWakePending != APP_TRUE) &&
        (g_appFsmRtcMgmtTxWakePending != APP_TRUE))
    {
        (void)App_NBIoTServicePlatformWakeTrack(deleteOnServiceTx);
    }

    return APP_STATUS_OK;
}

AppStatus_t App_MeterInit(void)
{
    // Meter spec. keep low
    App_GpioLpConfigOutput(Meter_TX_GPIO_Port, Meter_TX_Pin, GPIO_PIN_RESET);

    return APP_STATUS_OK;
}

AppStatus_t App_NfcInit(void)
{
    if (g_nfcReady == APP_TRUE)
    {
        return APP_STATUS_OK;
    }

    if (NFC_NTP53321_Init(&g_nfcTagHandle, APP_I2C_NFC_HANDLE) != NFC_RESULT_OK)
    {
        return APP_STATUS_INIT_FAILED;
    }

    if (NFC_AUTH_Init(&g_nfcAuthHandle,
                      &g_nfcTagHandle,
                      g_nfcMasterKey) != NFC_AUTH_RESULT_OK)
    {
        return APP_STATUS_INIT_FAILED;
    }

    if (NFC_CMD_Init(&g_nfcCmdHandle,
                     &g_nfcTagHandle,
                     &g_nfcAuthHandle) != NFC_CMD_RESULT_OK)
    {
        return APP_STATUS_INIT_FAILED;
    }

    if (NFC_LP_Init(&g_nfcLpHandle, &g_nfcTagHandle) != NFC_RESULT_OK)
    {
        return APP_STATUS_INIT_FAILED;
    }

    NFC_LP_RegisterCallbacks(&g_nfcLpHandle, App_FsmNfcWakeupCallback, NULL);

    if (App_NfcSeoulInit(&g_nfcTagHandle) != APP_STATUS_OK)
    {
        return APP_STATUS_INIT_FAILED;
    }

    g_nfcIrqPending = APP_FALSE;
    g_nfcWakeEvent = NFC_WAKEUP_EVENT_UNKNOWN;
    g_appFsmNfcStopOriginPending = APP_FALSE;
    g_appFsmNfcDropAwakeTagPending = APP_FALSE;
    g_appFsmNfcAwakeBusyOneShot = APP_FALSE;
    g_nfcReady = APP_TRUE;
    APP_LOGD("FSM", "trace nfc module init done ready=%u", (unsigned int)g_nfcReady);
    return APP_STATUS_OK;
}

#define APP_FSM_NFC_PT_WAIT_TIMEOUT_MS 300U
#define APP_FSM_NFC_PT_WAIT_POLL_MS 10U
#define APP_FSM_NFC_PT_READ_TIMEOUT_MS 300U
#define APP_FSM_NFC_PT_READ_POLL_MS 10U

/* [NFC-PT-RETRY 2026-12-15 / P7b] 태깅 1회가 ED wake 2회로 쪼개지는 것을 막는다.
 *
 * 관측(실측 12-15 16:09 / 16:21, 같은 보드, 0179+0180 적용):
 *   wake#1 (tick 86289) -> 300ms 창 실패 -> "field gone attempt=1/3" -> STOP
 *   wake#2 (tick 87472) -> 1,183ms 뒤, 이때 프레임(01 D4 0E 00) 도착 -> 정상 응답
 *   즉 폰은 RF 필드를 두 번 올리고, 그 사이(약 1.18초) FLD 는 0 이다.
 *
 * P7(0180)이 실패한 이유: IsFieldPresent()==false 를 "폰을 뗐다" 로 보고 즉시
 *   포기했는데, 실제로는 필드가 꺼진 구간이라도 곧 두 번째 펄스와 함께 프레임이
 *   온다. 게다가 그 false 는 I2C 읽기 실패와 구분되지 않았다.
 *
 * P7b: 필드 상태와 무관하게 고정 예산(1600ms) 동안 재시도한다.
 *   · 예산 1900ms = 관측 1,183ms + 여유.
 *   · FLD=0(ABSENT) 이면 간격을 100->200->400ms 로 늘려 I2C 폴링을 줄인다(backoff).
 *   · READ_FAIL 은 판정 불가이므로 최소 간격으로 계속 시도한다.
 *   · 예산 초과 또는 시도 상한 도달 시 종전과 동일한 실패 경로로 복귀한다. */
#define APP_FSM_NFC_PT_RETRY_BUDGET_MS      1600U
#define APP_FSM_NFC_PT_RETRY_GAP_MIN_MS     100U
#define APP_FSM_NFC_PT_RETRY_GAP_MAX_MS     400U
#define APP_FSM_NFC_PT_RETRY_ATTEMPT_MAX    8U
 
static AppStatus_t App_FsmNfcWaitPtRxReady(uint8_t *p_status0,
                                           uint8_t *p_status1)
{
    uint32_t startTick = HAL_GetTick();
    uint32_t loopCount = 0U;
    uint32_t status0FailCount = 0U;
    uint32_t status1FailCount = 0U;
    uint8_t status0 = 0U;
    uint8_t status1 = 0U;
    NFC_Result_t ret;

    do
    {
        loopCount++;

        ret = NFC_NTP53321_ReadSessionReg(&g_nfcTagHandle,
                                          NFC_SESSION_STATUS_ADDR,
                                          0U,
                                          &status0);
        if (ret != NFC_RESULT_OK)
        {
            status0FailCount++;
            APP_LOGD("FSM", "trace nfc pt wait: status0 read fail ret=%d loop=%lu elapsed=%lums fail0=%lu fail1=%lu",
                     (int)ret,
                     (unsigned long)loopCount,
                     (unsigned long)(HAL_GetTick() - startTick),
                     (unsigned long)status0FailCount,
                     (unsigned long)status1FailCount);
            HAL_Delay(APP_FSM_NFC_PT_WAIT_POLL_MS);
            continue;
        }

        ret = NFC_NTP53321_ReadSessionReg(&g_nfcTagHandle,
                                          NFC_SESSION_STATUS_ADDR,
                                          1U,
                                          &status1);
        if (ret != NFC_RESULT_OK)
        {
            status1FailCount++;
            APP_LOGD("FSM", "trace nfc pt wait: status1 read fail ret=%d loop=%lu elapsed=%lums fail0=%lu fail1=%lu status0=0x%02X",
                     (int)ret,
                     (unsigned long)loopCount,
                     (unsigned long)(HAL_GetTick() - startTick),
                     (unsigned long)status0FailCount,
                     (unsigned long)status1FailCount,
                     (unsigned int)status0);
            HAL_Delay(APP_FSM_NFC_PT_WAIT_POLL_MS);
            continue;
        }

        APP_LOGD("FSM", "trace nfc pt wait: status0=0x%02X status1=0x%02X loop=%lu elapsed=%lums",
                 (unsigned int)status0,
                 (unsigned int)status1,
                 (unsigned long)loopCount,
                 (unsigned long)(HAL_GetTick() - startTick));

        if ((status0 & NFC_STATUS0_SYNCH_BLOCK_WRITE) != 0U)
        {
            if (p_status0 != NULL)
            {
                *p_status0 = status0;
            }
            if (p_status1 != NULL)
            {
                *p_status1 = status1;
            }

            APP_LOGD("FSM", "trace nfc pt ready: sync-write observed status0=0x%02X status1=0x%02X elapsed=%lums loops=%lu fail0=%lu fail1=%lu field=%u vcc=%u i2c_locked=%u",
                     (unsigned int)status0,
                     (unsigned int)status1,
                     (unsigned long)(HAL_GetTick() - startTick),
                     (unsigned long)loopCount,
                     (unsigned long)status0FailCount,
                     (unsigned long)status1FailCount,
                     (unsigned int)(((status0 & NFC_STATUS0_NFC_FIELD_OK) != 0U) ? 1U : 0U),
                     (unsigned int)(((status0 & NFC_STATUS0_VCC_SUPPLY_OK) != 0U) ? 1U : 0U),
                     (unsigned int)(((status1 & NFC_STATUS1_I2C_IF_LOCKED) != 0U) ? 1U : 0U));

            /* clear */
            NFC_NTP53321_WriteSessionReg(&g_nfcTagHandle,
                                         NFC_SESSION_STATUS_ADDR,
                                         0U,
                                         0x18,
                                         0x00);
            return APP_STATUS_OK;
        }

        HAL_Delay(APP_FSM_NFC_PT_WAIT_POLL_MS);
    } while ((HAL_GetTick() - startTick) < APP_FSM_NFC_PT_WAIT_TIMEOUT_MS);

    if (p_status0 != NULL)
    {
        *p_status0 = status0;
    }
    if (p_status1 != NULL)
    {
        *p_status1 = status1;
    }

    APP_LOGD("FSM", "trace nfc pt wait timeout: status0=0x%02X status1=0x%02X elapsed=%lums loops=%lu fail0=%lu fail1=%lu field=%u vcc=%u sync_wr=%u sync_rd=%u vcc_boot=%u nfc_boot=%u i2c_locked=%u",
             (unsigned int)status0,
             (unsigned int)status1,
             (unsigned long)(HAL_GetTick() - startTick),
             (unsigned long)loopCount,
             (unsigned long)status0FailCount,
             (unsigned long)status1FailCount,
             (unsigned int)(((status0 & NFC_STATUS0_NFC_FIELD_OK) != 0U) ? 1U : 0U),
             (unsigned int)(((status0 & NFC_STATUS0_VCC_SUPPLY_OK) != 0U) ? 1U : 0U),
             (unsigned int)(((status0 & NFC_STATUS0_SYNCH_BLOCK_WRITE) != 0U) ? 1U : 0U),
             (unsigned int)(((status0 & NFC_STATUS0_SYNCH_BLOCK_READ) != 0U) ? 1U : 0U),
             (unsigned int)(((status1 & NFC_STATUS1_VCC_BOOT_OK) != 0U) ? 1U : 0U),
             (unsigned int)(((status1 & NFC_STATUS1_NFC_BOOT_OK) != 0U) ? 1U : 0U),
             (unsigned int)(((status1 & NFC_STATUS1_I2C_IF_LOCKED) != 0U) ? 1U : 0U));

    return APP_STATUS_FATAL;
}
static AppStatus_t App_FsmNfcWriteIndicateResponse(uint8_t prefix, uint8_t addr, uint8_t blockLen, uint8_t suffix)
{
    uint8_t indBuf[4];
    NFC_Result_t ret;

    indBuf[0] = prefix;
    indBuf[1] = addr;
    indBuf[2] = blockLen;
    indBuf[3] = suffix;

    HAL_Delay(5U);
    ret = NFC_NTP53321_WriteBlock(&g_nfcTagHandle, NFC_SRAM_UCMD_IND_BLOCK, indBuf);
    if (ret != NFC_RESULT_OK)
    {
        APP_LOGD("FSM", "trace nfc indicate rsp write fail blk=0x%04X ret=%d",
                 (unsigned int)NFC_SRAM_UCMD_IND_BLOCK,
                 (int)ret);
        return APP_STATUS_INIT_FAILED;
    }

    APP_LOGD("FSM", "trace nfc indicate raw %02X %02X %02X %02X",
             (unsigned int)indBuf[0],
             (unsigned int)indBuf[1],
             (unsigned int)indBuf[2],
             (unsigned int)indBuf[3]);

    return APP_STATUS_OK;
}

static AppStatus_t App_FsmNfcHandlePingRequest(uint16_t startBlock, uint8_t blockLen)
{
    static const uint8_t kPingResponse[4] = {NFC_PING_RESP_PREFIX, 0x00u, 0x00u, 0x00u};
    const uint8_t responseBlockLen = 1u;
    AppStatus_t ackStatus;
    NFC_Result_t ret;

    if (blockLen != responseBlockLen)
    {
        APP_LOGD("FSM", "trace nfc ping req len=%u -> rsp len force=%u",
                 (unsigned int)blockLen,
                 (unsigned int)responseBlockLen);
    }

    ret = NFC_NTP53321_WriteBlock(&g_nfcTagHandle, startBlock, kPingResponse);
    if (ret != NFC_RESULT_OK)
    {
        APP_LOGD("FSM", "trace nfc ping rsp write fail blk=0x%04X ret=%d",
                 (unsigned int)startBlock,
                 (int)ret);
        return APP_STATUS_INIT_FAILED;
    }

    if (App_FsmNfcWriteIndicateResponse(NFC_CMD_IND_I2C_TO_NFC_PREFIX,
                                        (uint8_t)(startBlock & 0xFFu),
                                        responseBlockLen,
                                        NFC_CMD_IND_I2C_TO_NFC_SUFFIX) != APP_STATUS_OK)
    {
        return APP_STATUS_INIT_FAILED;
    }

    APP_LOGD("FSM", "trace nfc ping rsp written blk=0x%04X len=%u bytes=%02X %02X %02X %02X",
             (unsigned int)startBlock,
             (unsigned int)responseBlockLen,
             (unsigned int)kPingResponse[0],
             (unsigned int)kPingResponse[1],
             (unsigned int)kPingResponse[2],
             (unsigned int)kPingResponse[3]);

    ackStatus = App_FsmNfcWaitPtReadAck(NULL, NULL);
    if (ackStatus != APP_STATUS_OK)
    {
        APP_LOGD("FSM", "trace nfc ping rsp ack timeout blk=0x%04X", (unsigned int)startBlock);
        return ackStatus;
    }

    APP_LOGD("FSM", "trace nfc ping rsp ack ok blk=0x%04X", (unsigned int)startBlock);
    return APP_STATUS_OK;
}

static AppStatus_t App_FsmNfcHandleIndicatedCommand(AppNfcSeoulProcessResult_t *p_seoulResult)
{
    NFC_CMD_Indicate_t ind = {0};
    uint8_t raw[64] = {0};
    uint16_t startBlock;
    uint8_t byteCount;
    NFC_Result_t ret;

    if (p_seoulResult == NULL)
    {
        return APP_STATUS_INVALID_PARAM;
    }

    ret = NFC_NTP53321_ReadBlock(&g_nfcTagHandle,
                                 NFC_SRAM_UCMD_IND_BLOCK,
                                 (uint8_t *)&ind);
    if (ret != NFC_RESULT_OK)
    {
        APP_LOGD("FSM", "trace nfc indicate read fail blk=0x%04X ret=%d",
                 (unsigned int)NFC_SRAM_UCMD_IND_BLOCK,
                 (int)ret);
        return APP_STATUS_OK;
    }

    APP_LOGD("FSM", "trace nfc indicate raw %02X %02X %02X %02X",
             (unsigned int)ind.prefix,
             (unsigned int)ind.addr,
             (unsigned int)ind.block_len,
             (unsigned int)ind.suffix);

    if ((ind.prefix != NFC_CMD_IND_NFC_TO_I2C_PREFIX) ||
        (ind.suffix != NFC_CMD_IND_NFC_TO_I2C_SUFFIX) ||
        (ind.block_len == 0u))
    {
        APP_LOGD("FSM", "trace nfc indicate invalid -> stop path");
        return APP_STATUS_OK;
    }

    if (ind.block_len > (uint8_t)(sizeof(raw) / 4u))
    {
        APP_LOGD("FSM", "trace nfc indicate oversize len=%u -> stop path", (unsigned int)ind.block_len);
        return APP_STATUS_OK;
    }

    startBlock = (uint16_t)ind.addr;
    byteCount = (uint8_t)(ind.block_len * 4u);

    APP_LOGI("FSM", "trace nfc cmd fetch AA=0x%02X BL=%u bytes=%u",
             (unsigned int)ind.addr,
             (unsigned int)ind.block_len,
             (unsigned int)byteCount);

    ret = NFC_NTP53321_ReadMultiBlock(&g_nfcTagHandle, startBlock, raw, ind.block_len);
    if (ret != NFC_RESULT_OK)
    {
        APP_LOGW("FSM", "trace nfc cmd read fail blk=0x%04X len=%u ret=%d",
                 (unsigned int)startBlock,
                 (unsigned int)ind.block_len,
                 (int)ret);
        return APP_STATUS_OK;
    }

    APP_LOGI("FSM", "trace nfc cmd raw blk=0x%04X len=%u bytes=%02X %02X %02X %02X",
             (unsigned int)startBlock,
             (unsigned int)ind.block_len,
             (unsigned int)raw[0],
             (unsigned int)raw[1],
             (unsigned int)raw[2],
             (unsigned int)raw[3]);

    if (byteCount >= 4u)
    {
        /* CMD: PING */
        if ((raw[0] == NFC_PING_CMD_PREFIX) &&
            (raw[1] == 0x00u) &&
            (raw[2] == 0x00u) &&
            (raw[3] == 0x00u))
        {
            APP_LOGI("FSM", "trace nfc cmd branch=PING blk=0x%04X", (unsigned int)startBlock);
            return App_FsmNfcHandlePingRequest(startBlock, ind.block_len);
        }

        /* CMD: METER */
        if (((raw[0] == NFC_METER_CMD_PREFIX) &&
             (raw[1] == APP_NFC_SEOUL_CMD_REQ_GROUP)) &&
            ((raw[2] == APP_NFC_SEOUL_CMD_STOR_REQ) ||
             (raw[2] == APP_NFC_SEOUL_CMD_MTR_REQ) ||
             (raw[2] == APP_NFC_SEOUL_CMD_AMI_REQ) ||
             (raw[2] == APP_NFC_SEOUL_CMD_RSET_REQ) ||
             (raw[2] == APP_NFC_SEOUL_CMD_ALL_REQ) ||
             (raw[2] == APP_NFC_SEOUL_CMD_RT_ALL_REQ)))
        {
            if (g_appFsmNfcBusyReplyPending == APP_TRUE)
            {
                g_appFsmNfcBusyReplyPending = APP_FALSE;
                APP_LOGW("FSM", "trace nfc busy reply seoul cmd2=0x%02X",
                         (unsigned int)raw[2]);
                return App_NfcSeoulProcessCommandFrameBusy(raw, byteCount, p_seoulResult);
            }

            APP_LOGI("FSM", "trace nfc cmd branch=SEOUL frame cmd2=0x%02X", (unsigned int)raw[2]);
            return App_NfcSeoulProcessCommandFrame(raw, byteCount, p_seoulResult);
        }

        /* CMD: AUTH */
        if ((raw[0] == NFC_AUTH_CMD_PREFIX) &&
            ((raw[1] == NFC_AUTH_CMD_CONNECT) ||
             (raw[1] == NFC_AUTH_CMD_CHALLENGE_READY) ||
             (raw[1] == NFC_AUTH_CMD_RESPONSE) ||
             (raw[1] == NFC_AUTH_CMD_CONFIRM)))
        {
            NFC_AUTH_Result_t authStatus;
            APP_LOGI("FSM", "trace nfc cmd branch=AUTH subcmd=0x%02X start=0x%04X len=%u",
                     (unsigned int)raw[1],
                     (unsigned int)startBlock,
                     (unsigned int)ind.block_len);
            APP_LOGD("FSM", "trace nfc auth ctx before state=%s txn=%u sess=%u fail=%u",
                     App_FsmNfcGetAuthStateName(g_nfcAuthHandle.state),
                     (unsigned int)(g_nfcAuthHandle.txn_active ? 1u : 0u),
                     (unsigned int)(g_nfcAuthHandle.session.active ? 1u : 0u),
                     (unsigned int)g_nfcAuthHandle.fail_count);
            authStatus = NFC_AUTH_ProcessCommandFrame(&g_nfcAuthHandle,
                                                      raw,
                                                      byteCount,
                                                      startBlock,
                                                      ind.block_len);
            APP_LOGI("FSM", "trace nfc auth ctx after subcmd=0x%02X status=%d state=%s txn=%u sess=%u fail=%u",
                     (unsigned int)raw[1],
                     (int)authStatus,
                     App_FsmNfcGetAuthStateName(g_nfcAuthHandle.state),
                     (unsigned int)(g_nfcAuthHandle.txn_active ? 1u : 0u),
                     (unsigned int)(g_nfcAuthHandle.session.active ? 1u : 0u),
                     (unsigned int)g_nfcAuthHandle.fail_count);
            if ((raw[1] == NFC_AUTH_CMD_CONNECT) &&
                (authStatus == NFC_AUTH_RESULT_OK) &&
                (g_nfcAuthHandle.state == NFC_AUTH_STATE_CHALLENGING) &&
                (g_nfcAuthHandle.txn_active == true))
            {
                APP_LOGI("FSM", "trace nfc auth awaiting RESPONSE(0x03) next wake challenge=%02X %02X %02X %02X",
                         (unsigned int)g_nfcAuthHandle.session.challenge[0],
                         (unsigned int)g_nfcAuthHandle.session.challenge[1],
                         (unsigned int)g_nfcAuthHandle.session.challenge[2],
                         (unsigned int)g_nfcAuthHandle.session.challenge[3]);
            }
            else if (raw[1] == NFC_AUTH_CMD_RESPONSE)
            {
                APP_LOGI("FSM", "trace nfc auth RESPONSE processed status=%d state=%s txn=%u sess=%u",
                         (int)authStatus,
                         App_FsmNfcGetAuthStateName(g_nfcAuthHandle.state),
                         (unsigned int)(g_nfcAuthHandle.txn_active ? 1u : 0u),
                         (unsigned int)(g_nfcAuthHandle.session.active ? 1u : 0u));
            }
            if ((authStatus != NFC_AUTH_RESULT_OK) &&
                (authStatus != NFC_AUTH_RESULT_FAIL) &&
                (authStatus != NFC_AUTH_RESULT_INVALID_STATE))
            {
                return APP_STATUS_FATAL;
            }
            return APP_STATUS_OK;
        }

        /* CMD: UCMD */
        if ((raw[0] == NFC_APP_CTRL_CMD_CLASS) &&
            ((raw[1] == NFC_APP_CTRL_GROUP_NB_CONTROL) ||
             (raw[1] == NFC_APP_CTRL_GROUP_DIAGNOSIS) ||
             (raw[1] == NFC_APP_CTRL_GROUP_PARAMETER)))
        {
            NFC_CMD_Result_t cmdStatus;

            if (g_appFsmNfcBusyReplyPending == APP_TRUE)
            {
                g_appFsmNfcBusyReplyPending = APP_FALSE;
                APP_LOGW("FSM", "trace nfc busy reply ucmd group=0x%02X item=0x%02X",
                         (unsigned int)raw[1],
                         (unsigned int)raw[2]);
                cmdStatus = NFC_CMD_PublishBusyResponse(&g_nfcCmdHandle);
                return (cmdStatus == NFC_CMD_RESULT_OK) ? APP_STATUS_OK : APP_STATUS_FATAL;
            }

            APP_LOGI("FSM", "trace nfc cmd branch=UCMD start=0x%04X len=%u",
                     (unsigned int)startBlock,
                     (unsigned int)ind.block_len);
            cmdStatus = NFC_CMD_Process(&g_nfcCmdHandle);
            APP_LOGD("FSM", "trace nfc ucmd done ret=%d auth=%s sess=%u",
                     (int)cmdStatus,
                     App_FsmNfcGetAuthStateName(g_nfcAuthHandle.state),
                     (unsigned int)(g_nfcAuthHandle.session.active ? 1u : 0u));
            if (App_FsmNfcIsNonFatalCmdResult(cmdStatus) != APP_TRUE)
            {
                APP_LOGW("FSM", "trace nfc ucmd fatal ret=%d", (int)cmdStatus);
                return APP_STATUS_FATAL;
            }
            return APP_STATUS_OK;
        }
    }

    APP_LOGI("FSM", "trace nfc cmd absent/unsupported -> stop path");
    return APP_STATUS_OK;
}

static uint8_t App_FsmNfcIsNonFatalCmdResult(NFC_CMD_Result_t cmdStatus)
{
    switch (cmdStatus)
    {
    case NFC_CMD_RESULT_OK:
    case NFC_CMD_RESULT_FAIL:
    case NFC_CMD_RESULT_NOT_AUTH:
    case NFC_CMD_RESULT_INVALID_CMD:
    case NFC_CMD_RESULT_INVALID_LEN:
    case NFC_CMD_RESULT_INVALID_MAGIC:
    case NFC_CMD_RESULT_NO_PERM:
    case NFC_CMD_RESULT_INVALID_PARAM:
        return APP_TRUE;
    default:
        return APP_FALSE;
    }
}

static AppStatus_t App_FsmNfcWaitPtReadAck(uint8_t *p_status0,
                                           uint8_t *p_status1)
{
    uint32_t startTick = HAL_GetTick();
    uint8_t status0 = 0U;
    uint8_t status1 = 0U;
    NFC_Result_t ret;

    do
    {
        ret = NFC_NTP53321_ReadSessionReg(&g_nfcTagHandle,
                                          NFC_SESSION_STATUS_ADDR,
                                          0U,
                                          &status0);
        if (ret != NFC_RESULT_OK)
        {
            APP_LOGW("FSM", "trace nfc pt wait: status0 read fail ret=%d", (int)ret);
            HAL_Delay(APP_FSM_NFC_PT_READ_POLL_MS);
            continue;
        }

        ret = NFC_NTP53321_ReadSessionReg(&g_nfcTagHandle,
                                          NFC_SESSION_STATUS_ADDR,
                                          1U,
                                          &status1);
        if (ret != NFC_RESULT_OK)
        {
            APP_LOGW("FSM", "trace nfc pt wait: status1 read fail ret=%d", (int)ret);
            HAL_Delay(APP_FSM_NFC_PT_READ_POLL_MS);
            continue;
        }

        APP_LOGD("FSM", "trace nfc pt wait: status0=0x%02X status1=0x%02X",
                 (unsigned int)status0,
                 (unsigned int)status1);

        if ((status0 & NFC_STATUS0_SYNCH_BLOCK_READ) != 0U)
        {
            if (p_status0 != NULL)
            {
                *p_status0 = status0;
            }
            if (p_status1 != NULL)
            {
                *p_status1 = status1;
            }
            APP_LOGD("FSM", "trace nfc pt ack: sync-read observed status0=0x%02X",
                     (unsigned int)status0);

            /* clear */
            NFC_NTP53321_WriteSessionReg(&g_nfcTagHandle,
                                         NFC_SESSION_STATUS_ADDR,
                                         0U,
                                         0x18,
                                         0x00);
            return APP_STATUS_OK;
        }

        HAL_Delay(APP_FSM_NFC_PT_READ_POLL_MS);
    } while ((HAL_GetTick() - startTick) < APP_FSM_NFC_PT_READ_TIMEOUT_MS);

    if (p_status0 != NULL)
    {
        *p_status0 = status0;
    }
    if (p_status1 != NULL)
    {
        *p_status1 = status1;
    }

    APP_LOGW("FSM", "trace nfc pt ack timeout: status0=0x%02X status1=0x%02X",
             (unsigned int)status0,
             (unsigned int)status1);

    return APP_STATUS_INIT_FAILED;
}

/* [NFC-PT-RETRY 2026-12-15] PT RX 준비를 여러 번 시도한다.
 *
 * 배경: App_FsmNfcWaitPtRxReady() 의 대기창은 300ms 인데, 폰이 필드를 올린 뒤
 *   커맨드 프레임을 SRAM 에 쓰기까지 실측 약 1.2초가 걸린다. 그래서 첫 세션이
 *   빈손(no sync-write)으로 끝나 STOP 으로 돌아가고, 두 번째 ED 에지에 의존한다.
 *   두 번째 에지가 오지 않으면 태깅은 실패한다 — "아주 가끔 태깅이 안 먹는" 경로.
 *
 * 동작:
 *   · 각 재시도 전에 간격을 두고, 그 사이 도착한 ED 에지는 이번 세션이 소비한다.
 *     (그대로 두면 FSM 이 같은 태깅을 awake-origin 세션으로 다시 잡아 busy-lite
 *      응답을 중복 송신한다. 그래서 래치를 여기서 명시적으로 clear 한다.)
 *   · 필드가 사라졌으면(폰을 뗐다) 더 기다리지 않고 즉시 포기한다.
 *   · 첫 시도에서 성공하면 종전과 완전히 동일하게 동작한다(로그도 없다).
 *
 * 주의: 로그 레벨 설정에 따라 APP_LOGI 가 빈 매크로로 컴파일될 수 있으므로
 *   로그에서만 쓰이는 상태 변수를 두지 않는다(미사용 경고 방지).
 */
static AppStatus_t App_FsmNfcWaitPtRxReadyRetry(void)
{
    uint32_t startTick = HAL_GetTick();
    uint32_t gapMs     = APP_FSM_NFC_PT_RETRY_GAP_MIN_MS;
    uint8_t  attempt   = 0U;
    uint8_t  fieldState;

    for (;;)
    {
        attempt++;

        if (App_FsmNfcWaitPtRxReady(NULL, NULL) == APP_STATUS_OK)
        {
            if (attempt > 1U)
            {
                APP_LOGI("FSM", "[Nfc] pt rx ready on retry %u after %lums",
                         (unsigned int)attempt,
                         (unsigned long)(HAL_GetTick() - startTick));
            }
            return APP_STATUS_OK;
        }

        if ((HAL_GetTick() - startTick) >= APP_FSM_NFC_PT_RETRY_BUDGET_MS)
        {
            break;
        }
        if (attempt >= APP_FSM_NFC_PT_RETRY_ATTEMPT_MAX)
        {
            break;
        }

        fieldState = (uint8_t)NFC_NTP53321_GetFieldState(&g_nfcTagHandle);

        APP_LOGD("FSM", "[Nfc] pt retry attempt=%u field=%u gap=%lums elapsed=%lums",
                 (unsigned int)attempt,
                 (unsigned int)fieldState,
                 (unsigned long)gapMs,
                 (unsigned long)(HAL_GetTick() - startTick));

        HAL_Delay(gapMs);

        /* 간격 사이에 도착한 ED 에지는 이번 세션이 흡수한다.
         * 그대로 두면 FSM 이 같은 태깅을 awake-origin 세션으로 다시 잡아
         * busy-lite 응답을 중복 송신한다. */
        if (g_nfcIrqPending == APP_TRUE)
        {
            g_nfcIrqPending = APP_FALSE;
            g_nfcWakeEvent = NFC_WAKEUP_EVENT_UNKNOWN;
            g_appFsmNfcDropAwakeTagPending = APP_FALSE;
            APP_LOGN("FSM", "[Nfc]] pt retry absorbed ED edge attempt=%u",
                     (unsigned int)attempt);
        }

        /* 필드가 없으면 폴링 간격을 늘린다(backoff). 판정 불가(READ_FAIL)면
         * 최소 간격을 유지해 일시적 버스 오류를 놓치지 않는다. */
        if ((NFC_FieldState_t)fieldState == NFC_FIELD_STATE_ABSENT)
        {
            if (gapMs < APP_FSM_NFC_PT_RETRY_GAP_MAX_MS)
            {
                gapMs *= 2U;
                if (gapMs > APP_FSM_NFC_PT_RETRY_GAP_MAX_MS)
                {
                    gapMs = APP_FSM_NFC_PT_RETRY_GAP_MAX_MS;
                }
            }
        }
        else
        {
            gapMs = APP_FSM_NFC_PT_RETRY_GAP_MIN_MS;
        }
    }

    APP_LOGI("FSM", "[Nfc] pt wait budget exhausted attempts=%u elapsed=%lums",
             (unsigned int)attempt,
             (unsigned long)(HAL_GetTick() - startTick));

    return APP_STATUS_BUSY;
}

static AppStatus_t App_FsmNfcProcessWakeEvent(void)
{
    AppNfcSeoulProcessResult_t seoulResult;
    uint8_t authSameWakeWait = 0u;
    uint8_t startedFromStop;

    APP_LOGD("FSM", "trace nfc process enter irq=%u wake=%s",
             (unsigned int)g_nfcIrqPending,
             App_FsmNfcGetWakeEventName(g_nfcWakeEvent));

    if (g_nfcReady != APP_TRUE)
    {
        return APP_STATUS_NOT_INITIALIZED;
    }

    if ((g_nfcIrqPending != APP_TRUE) &&
        (g_nfcWakeEvent == NFC_WAKEUP_EVENT_ED_PIN))
    {
        APP_LOGD("FSM", "trace nfc process deferred: wake=ED_PIN but irq pending=0");
        return APP_STATUS_OK;
    }

    if ((g_nfcIrqPending == APP_TRUE) &&
        (g_nfcWakeEvent == NFC_WAKEUP_EVENT_UNKNOWN))
    {
        APP_LOGD("FSM", "trace nfc wake fallback: irq pending with unknown wake -> ED_PIN");
        g_nfcWakeEvent = NFC_WAKEUP_EVENT_ED_PIN;
    }

    startedFromStop = g_appFsmNfcStopOriginPending;

    if (g_nfcIrqPending == APP_TRUE)
    {
        g_nfcIrqPending = APP_FALSE;
        NFC_NTP53321_NotifyDeferredEdEvent(&g_nfcTagHandle);
        if (NFC_LP_HandleWakeup(&g_nfcLpHandle) != NFC_RESULT_OK)
        {
            return APP_STATUS_FATAL;
        }

        APP_LOGI("FSM", "trace nfc session origin=%s dropAwake=%u",
                 (startedFromStop == APP_TRUE) ? "STOP" : "AWAKE",
                 (unsigned int)g_appFsmNfcDropAwakeTagPending);
    }

    if (g_nfcWakeEvent != NFC_WAKEUP_EVENT_ED_PIN)
    {
        APP_LOGI("FSM", "trace nfc process skip irq=%u wake=%s",
                 (unsigned int)g_nfcIrqPending,
                 App_FsmNfcGetWakeEventName(g_nfcWakeEvent));
        return APP_STATUS_OK;
    }

    g_nfcWakeEvent = NFC_WAKEUP_EVENT_UNKNOWN;
    g_appFsmNfcStopOriginPending = APP_FALSE;

#if (APP_STORAGE_MODE_ENABLE == APP_TRUE)
    /* [STORAGE-MODE 0164] STOP-origin(=창고 모드 포함) 태깅이면 DORMANT 를 해제한다(경로 ⑤).
     * 명령 해석 이전에 수행해, 같은 세션의 파라미터 명령이 창고 모드 게이트에 막히지 않게 한다. */
    App_FsmStorageModeNotifyNfcTag();
#endif

    /* 정책:
     * STOP에서 시작된 NFC 세션만 허용한다.
     * 이미 awake(RUN/SLEEP) 상태에서 들어온 ED 태그는
     * PING / AUTH / SEOUL / UCMD 모두 처리하지 않고 완전히 drop 한다.
     * 응답도 쓰지 않는다.
     *
     * 중요:
     * awake-origin hard-block 시 이전/동시 이벤트에서 남아 있을 수 있는
     * g_appFsmNfcBusyReplyPending 도 함께 clear 하여,
     * 다음 STOP-origin 세션에서 stale busy reply 가 소비되지 않도록 한다.
     */
    /* [NFC-AWAKE-BUSY] awake(RUN/SLEEP) 중 태깅 정책 v3.5(2026-11-10):
     * v2: 세션을 1프레임만 진행해 SEOUL/UCMD 프레임에 busy 응답 1건을
     *     내린 뒤 종료("지금 통신 중, 잠시 후 재태깅" 피드백).
     * v3.5 변경: busy 응답을 라이트 모드로 — 스토리지/캐시 스냅샷 구성과
     *     RT_ALL 실시간 계량기 프로브(UART, 실측 ~1.8s)를 생략하고
     *     commState=BUSY 응답만 기록한다. 실측(11-10): detach 후 awake
     *     세션에서 프로브+EEPROM 기록이 수행되던 것을 응답 1프레임 수준으로
     *     제한. 통신 중 태깅 데이터는 sleep 복귀 후 재태깅으로 처리.
     * 주기능 영향 없음: NBIoT 개입 0(commRequested 큐잉 안 함), I2C 응답 1회.
     * 안전장치: busy pending은 프레임 소비 시 즉시 clear 되고, 미소비
     *          프레임(PING/AUTH)이면 아래 one-shot 종료에서 강제 clear 하므로
     *          stale busy 가 다음 STOP 세션에 넘어가지 않는다. */
    if (g_appFsmNfcDropAwakeTagPending == APP_TRUE)
    {
        g_appFsmNfcBusyReplyPending = APP_TRUE;
        g_appFsmNfcAwakeBusyOneShot = APP_TRUE;
        App_NfcSeoulBusyLiteSet(APP_TRUE); /* 응답은 하되 스냅샷/프로브 생략 */
        APP_LOGI("FSM", "trace nfc awake-origin tag -> busy lite reply session (1 frame, no NBIoT)");
    }

    for (;;)
    {
        (void)memset(&seoulResult, 0, sizeof(seoulResult));

        /* [NFC-PT-RETRY 2026-12-15] auth 트랜잭션 진행 중이면 종전과 동일하게
         * 단일 300ms 창만 본다(인증 타이밍을 늘리면 프로토콜이 흔들린다).
         * 일반 태깅 경로만 재시도를 쓴다. */
        {
            uint8_t ptReady;

            if (authSameWakeWait != 0u)
            {
                ptReady = (App_FsmNfcWaitPtRxReady(NULL, NULL) == APP_STATUS_OK)
                          ? APP_TRUE : APP_FALSE;
            }
            else
            {
                ptReady = (App_FsmNfcWaitPtRxReadyRetry() == APP_STATUS_OK)
                          ? APP_TRUE : APP_FALSE;
            }

            if (ptReady != APP_TRUE)
            {
                if (authSameWakeWait != 0u)
                {
                    APP_LOGI("FSM", "trace nfc auth same-wake RESPONSE(0x03) wait timeout state=%s txn=%u",
                             App_FsmNfcGetAuthStateName(g_nfcAuthHandle.state),
                             (unsigned int)(g_nfcAuthHandle.txn_active ? 1u : 0u));
                }
                else
                {
                    APP_LOGI("FSM", "trace nfc no sync-write -> release to idle");
                }
                return APP_STATUS_OK;
            }
        }

        if (App_FsmNfcHandleIndicatedCommand(&seoulResult) != APP_STATUS_OK)
        {
            return APP_STATUS_FATAL;
        }

        /* [NFC-AWAKE-BUSY] awake-origin 세션은 1프레임(busy 응답)으로 종료:
         * commRequested 큐잉(NBIoT wake)과 auth same-wake 대기를 하지 않는다. */
        if (g_appFsmNfcAwakeBusyOneShot == APP_TRUE)
        {
            g_appFsmNfcAwakeBusyOneShot = APP_FALSE;
            App_NfcSeoulBusyLiteSet(APP_FALSE);
            g_appFsmNfcDropAwakeTagPending = APP_FALSE;
            g_appFsmNfcBusyReplyPending = APP_FALSE;
            APP_LOGI("FSM", "trace nfc awake busy session done cmd=%02X%02X -> release to stop",
                     (unsigned int)seoulResult.requestCmd1,
                     (unsigned int)seoulResult.requestCmd2);
            return APP_STATUS_OK;
        }

        if (seoulResult.handled == APP_TRUE)
        {
            APP_LOGD("FSM", "trace nfc handled req=%02X%02X rsp=%02X%02X comm=%u",
                     (unsigned int)seoulResult.requestCmd1,
                     (unsigned int)seoulResult.requestCmd2,
                     (unsigned int)seoulResult.responseCmd1,
                     (unsigned int)seoulResult.responseCmd2,
                     (unsigned int)seoulResult.commRequested);

            if (seoulResult.commRequested == APP_TRUE)
            {
                if (App_FsmQueueStateBack(APP_FSM_STATE_NBIOT_DECIDE_WAKE, APP_TRUE, 0u) == APP_STATUS_OK)
                {
                    App_FsmMarkComponent(APP_FSM_COMPONENT_NBIOT,
                                         APP_FSM_STATE_NBIOT_DECIDE_WAKE,
                                         APP_TRUE,
                                         APP_FALSE,
                                         APP_STATUS_OK);
                    APP_LOGD("FSM", "trace nbiot queued by nfc rset");
                }
            }
        }

        if ((authSameWakeWait == 0u) &&
            (g_nfcAuthHandle.state == NFC_AUTH_STATE_CHALLENGING) &&
            (g_nfcAuthHandle.txn_active == true))
        {
            authSameWakeWait = 1u;
            APP_LOGI("FSM", "trace nfc auth same-wake wait RESPONSE(0x03) state=%s txn=%u challenge=%02X %02X %02X %02X",
                     App_FsmNfcGetAuthStateName(g_nfcAuthHandle.state),
                     (unsigned int)(g_nfcAuthHandle.txn_active ? 1u : 0u),
                     (unsigned int)g_nfcAuthHandle.session.challenge[0],
                     (unsigned int)g_nfcAuthHandle.session.challenge[1],
                     (unsigned int)g_nfcAuthHandle.session.challenge[2],
                     (unsigned int)g_nfcAuthHandle.session.challenge[3]);
            continue;
        }

        break;
    }

    if ((g_nfcAuthHandle.state == NFC_AUTH_STATE_CHALLENGING) &&
        (g_nfcAuthHandle.txn_active == true))
    {
        APP_LOGI("FSM", "trace nfc auth pending RESPONSE(0x03) release-to-stop state=%s txn=%u challenge=%02X %02X %02X %02X",
                 App_FsmNfcGetAuthStateName(g_nfcAuthHandle.state),
                 (unsigned int)(g_nfcAuthHandle.txn_active ? 1u : 0u),
                 (unsigned int)g_nfcAuthHandle.session.challenge[0],
                 (unsigned int)g_nfcAuthHandle.session.challenge[1],
                 (unsigned int)g_nfcAuthHandle.session.challenge[2],
                 (unsigned int)g_nfcAuthHandle.session.challenge[3]);
    }
    else
    {
        APP_LOGI("FSM", "trace nfc exchange complete -> release to stop");
    }

    /* [AUTH-FIELD-LOSS 2026-12-17] 필드가 사라졌으면(폰 이탈) 인증 세션을 즉시 폐기한다.
     *  세션 종료마다 무조건 폐기하면 안 된다: FSM 은 1프레임 처리 후 루프를 빠져나오므로
     *  인증 후 UCMD 는 다음 ED 세션에 도착한다. 필드 유지 중에는 5분 만료(0010)가 상한.
     *  ED 레벨 LOW = 필드 있음 (App_FsmNfcEdLevelResample 과 동일 판정).
     *  auth CHALLENGING 대기(멀티 wake 인증) 중에는 건드리지 않는다. */
    if ((g_nfcAuthHandle.state == NFC_AUTH_STATE_AUTHENTICATED) &&
        (g_nfcAuthHandle.session.active == true) &&
        (App_HwReadNfcEvent() != GPIO_PIN_RESET))
    {
        (void)NFC_AUTH_InvalidateSession(&g_nfcAuthHandle);
        APP_LOGI("FSM", "trace nfc field lost -> auth session invalidated");
    }

    return APP_STATUS_OK;
}

void App_FsmNfcEdIrqHandler(void)
{
    const AppSystemContext_t *p_sys;
    uint8_t startedFromStop = APP_FALSE;

    p_sys = App_SystemGetContext();
    if ((p_sys != NULL) &&
        (p_sys->lastLowPowerMode == APP_SYSTEM_LP_MODE_STOP))
    {
        startedFromStop = APP_TRUE;
    }

    g_nfcIrqPending = APP_TRUE;
    g_nfcWakeEvent = NFC_WAKEUP_EVENT_ED_PIN; /* backup latch */
    g_appFsmNfcStopOriginPending = startedFromStop;
    g_appFsmNfcDropAwakeTagPending = (startedFromStop == APP_TRUE) ? APP_FALSE : APP_TRUE;

    /* busy reply 정책:
     * STOP에서 시작된 NFC 세션에 대해서만 NBIoT busy-window 를 busy-reply 로 매핑한다.
     * awake-origin 세션은 hard-block/drop 정책이 우선이며,
     * 이 경로에서 busy pending 을 세팅하면 stale busy 가 다음 세션까지 남을 수 있다.
     */
    g_appFsmNfcBusyReplyPending = APP_FALSE;
    if ((startedFromStop == APP_TRUE) &&
        (App_FsmIsNbiotBusyWindowActive() == APP_TRUE))
    {
        g_appFsmNfcBusyReplyPending = APP_TRUE;
    }
    APP_LOGD("FSM", "trace nfc ed irq pending=1 wake=%s origin=%s dropAwake=%u busyReply=%u",
             App_FsmNfcGetWakeEventName(g_nfcWakeEvent),
             (startedFromStop == APP_TRUE) ? "STOP" : "AWAKE",
             (unsigned int)g_appFsmNfcDropAwakeTagPending,
             (unsigned int)g_appFsmNfcBusyReplyPending);
}

/* [NFC-ED-RESAMPLE 2026-12-15]
 *
 * 문제: NTP53321 의 ED 는 "필드 있음" 을 나타내는 레벨(active-low) 신호인데,
 *   펌웨어는 EXTI falling edge IRQ 만 신뢰한다. 에지를 한 번 놓치면
 *   (IRQ 마스킹 구간, STOP 진입 직전 짧은 창, 칩이 레벨을 유지한 채 재접촉 등)
 *   그 태깅은 영구 소실되고 소프트웨어는 레벨을 다시 보지 않는다.
 *   실측 증상: 폰을 대고 있는데도 ED 핀이 HIGH 고정, NRST 로만 복구.
 *
 * 해법: STOP 복귀 직후 = 칩이 standby 에서 막 깨어나 I2C 가 살아난 시점에
 *   ED 레벨을 한 번 직접 읽는다. LOW(=필드 감지) 인데 래치된 IRQ 가 없으면
 *   놓친 에지로 간주하고 IRQ 핸들러와 동일한 상태로 승격한다.
 *   IRQ 가 이미 있으면 즉시 반환하므로 정상 태깅 경로에는 영향이 없다.
 *
 * 주의: 태그를 리더에 붙여둔 채로 두면 STOP wake 마다 세션이 한 번씩 돌아
 *   소비전류가 늘어난다. 다만 필드가 있는 동안 칩은 이미 활성이고, 실제
 *   태깅을 처리하는 것이 정상 동작이므로 그대로 둔다(태그 제거 시 소멸).
 */
void App_FsmNfcEdLevelResample(void)
{
    if (g_nfcReady != APP_TRUE)
    {
        return;
    }

    /* 이미 에지로 잡혀 있으면 중복 처리하지 않는다. */
    if (g_nfcIrqPending == APP_TRUE)
    {
        return;
    }

    if (App_HwReadNfcEvent() != GPIO_PIN_RESET)
    {
        return;   /* HIGH = 필드 없음 = 놓친 에지 아님 */
    }

    g_nfcIrqPending = APP_TRUE;
    g_nfcWakeEvent = NFC_WAKEUP_EVENT_ED_PIN;
    g_appFsmNfcStopOriginPending = APP_TRUE;      /* 호출자는 STOP 복귀 직후 */
    g_appFsmNfcDropAwakeTagPending = APP_FALSE;
    g_appFsmNfcBusyReplyPending = APP_FALSE;

    if (App_FsmIsNbiotBusyWindowActive() == APP_TRUE)
    {
        g_appFsmNfcBusyReplyPending = APP_TRUE;
    }

    APP_LOGN("FSM", "[Nfc] ED level resample -> irq latched (edge missed) busyReply=%u",
             (unsigned int)g_appFsmNfcBusyReplyPending);
}

static uint8_t App_FsmIsNbiotBusyWindowActive(void)
{
    const AppFsmComponentContext_t *p_nbiot = App_FsmGetComponent(APP_FSM_COMPONENT_NBIOT);

    if (g_appFsmNbiotBusyWindow != APP_TRUE)
    {
        return APP_FALSE;
    }

    if (p_nbiot == NULL)
    {
        return APP_FALSE;
    }

    if ((p_nbiot->busy == APP_TRUE) &&
        (p_nbiot->state == APP_FSM_STATE_NBIOT_EXCHANGE_AT))
    {
        return APP_TRUE;
    }

    return APP_FALSE;
}

static const char *App_FsmGetDecisionNameInternal(AppFsmDecision_t decision)
{
    switch (decision)
    {
    case APP_FSM_DECISION_BOOT:
        return "BOOT";
    case APP_FSM_DECISION_RUN_ACTIVE:
        return "RUN_ACTIVE";
    case APP_FSM_DECISION_ALLOW_IDLE:
        return "ALLOW_IDLE";
    case APP_FSM_DECISION_REQUIRE_SAFE:
        return "REQUIRE_SAFE";
    default:
        return "UNKNOWN";
    }
}

static const char *App_FsmNfcGetWakeEventName(NFC_WakeupEvent_t event)
{
    switch (event)
    {
    case NFC_WAKEUP_EVENT_ED_PIN:
        return "ED_PIN";
    case NFC_WAKEUP_EVENT_RTC:
        return "RTC";
    case NFC_WAKEUP_EVENT_UNKNOWN:
        return "UNKNOWN";
    default:
        return "UNSPEC";
    }
}

static const char *App_FsmNfcGetDriverStateName(NFC_DriverState_t state)
{
    switch (state)
    {
    case NFC_STATE_UNINITIALIZED:
        return "UNINITIALIZED";
    case NFC_STATE_IDLE:
        return "IDLE";
    case NFC_STATE_ACTIVE:
        return "ACTIVE";
    case NFC_STATE_STOP:
        return "STOP";
    case NFC_STATE_ERROR:
        return "ERROR";
    default:
        return "UNKNOWN";
    }
}

static const char *App_FsmNfcGetAuthStateName(NFC_AUTH_State_t state)
{
    switch (state)
    {
    case NFC_AUTH_STATE_IDLE:
        return "IDLE";
    case NFC_AUTH_STATE_CONNECTING:
        return "CONNECTING";
    case NFC_AUTH_STATE_CHALLENGING:
        return "CHALLENGING";
    case NFC_AUTH_STATE_VERIFYING:
        return "VERIFYING";
    case NFC_AUTH_STATE_AUTHENTICATED:
        return "AUTHENTICATED";
    case NFC_AUTH_STATE_FAILED:
        return "FAILED";
    default:
        return "UNKNOWN";
    }
}

static uint8_t App_FsmIsValidState(uint8_t state)
{
    switch (state)
    {
    case APP_FSM_STATE_INIT:
    case APP_FSM_STATE_BOOT:
    case APP_FSM_STATE_IDLE:
    case APP_FSM_STATE_DEBUG_POLL:
    case APP_FSM_STATE_HOUSEKEEPING_INIT:
    case APP_FSM_STATE_HOUSEKEEPING_SNAPSHOT:
    case APP_FSM_STATE_HOUSEKEEPING_ROTATE:
    case APP_FSM_STATE_POWER_INIT:
    case APP_FSM_STATE_POWER_WAIT_REQUEST:
    case APP_FSM_STATE_METER_INIT:
    case APP_FSM_STATE_METER_WAIT_TRIGGER:
    case APP_FSM_STATE_METER_SEND_REQUEST:
    case APP_FSM_STATE_METER_PARSE_REPLY:
    case APP_FSM_STATE_NFC_INIT:
    case APP_FSM_STATE_NFC_WAIT_EVENT:
    case APP_FSM_STATE_NFC_EXCHANGE:
    case APP_FSM_STATE_NFC_RELEASE:
    case APP_FSM_STATE_AUX_INIT:
    case APP_FSM_STATE_AUX_TRIGGER_MEASURE:
    case APP_FSM_STATE_AUX_READ_RESULT:
    case APP_FSM_STATE_NBIOT_INIT:
    case APP_FSM_STATE_NBIOT_DECIDE_WAKE:
    case APP_FSM_STATE_NBIOT_POWER_ON:
    case APP_FSM_STATE_NBIOT_EXCHANGE_AT:
    case APP_FSM_STATE_SERVER_INIT:
    case APP_FSM_STATE_SERVER_PREPARE_PACKET:
    case APP_FSM_STATE_SERVER_REQUEST_SEND:
    case APP_FSM_STATE_RTC_INIT:
    case APP_FSM_STATE_RTC_WAKE_SERVICE:
    case APP_FSM_STATE_RTC_APPLY_SYNC:
    case APP_FSM_STATE_RTC_READY:
    case APP_FSM_STATE_LPTIM_INIT:
    case APP_FSM_STATE_LPTIM_WAKE_SERVICE:
    case APP_FSM_STATE_LPTIM_APPLY_SYNC:
    case APP_FSM_STATE_LPTIM_READY:
    case APP_FSM_STATE_WATCHDOG_INIT:
    case APP_FSM_STATE_WATCHDOG_FEED:
    case APP_FSM_STATE_STORAGE_INIT:
    case APP_FSM_STATE_STORAGE_SERVICE:
    case APP_FSM_STATE_STORAGE_RELEASE:
    case APP_FSM_STATE_FAULT:
        return APP_TRUE;

    default:
        return APP_FALSE;
    }
}

static const char *App_FsmGetComponentNameInternal(AppFsmComponentId_t id)
{
    switch (id)
    {
    case APP_FSM_COMPONENT_DEBUG:
        return "debug";
    case APP_FSM_COMPONENT_HOUSEKEEPING:
        return "housekeeping";
    case APP_FSM_COMPONENT_POWER:
        return "power";
    case APP_FSM_COMPONENT_METER:
        return "meter";
    case APP_FSM_COMPONENT_NFC:
        return "nfc";
    case APP_FSM_COMPONENT_AUX:
        return "aux";
    case APP_FSM_COMPONENT_NBIOT:
        return "nbiot";
    case APP_FSM_COMPONENT_SERVER:
        return "server";
    case APP_FSM_COMPONENT_RTC:
        return "rtc";
    case APP_FSM_COMPONENT_LPTIM:
        return "lptim";
    case APP_FSM_COMPONENT_WATCHDOG:
        return "watchdog";
    case APP_FSM_COMPONENT_STORAGE:
        return "storage";
    default:
        return "unknown";
    }
}

static uint32_t App_FsmGetComponentInterval(AppFsmComponentId_t id)
{
    switch (id)
    {
    case APP_FSM_COMPONENT_DEBUG:
        return APP_FSM_DEBUG_POLL_PERIOD_MS;
    case APP_FSM_COMPONENT_HOUSEKEEPING:
        return APP_FSM_HOUSEKEEPING_PERIOD_MS;
    case APP_FSM_COMPONENT_POWER:
        return 0u;
    case APP_FSM_COMPONENT_METER:
        return APP_FSM_METER_PERIOD_MS;
    case APP_FSM_COMPONENT_NFC:
        return APP_FSM_NFC_PERIOD_MS;
    case APP_FSM_COMPONENT_AUX:
        return APP_FSM_AUX_PERIOD_MS;
    case APP_FSM_COMPONENT_NBIOT:
        return APP_FSM_NBIOT_PERIOD_MS;
    case APP_FSM_COMPONENT_SERVER:
        return APP_FSM_SERVER_PERIOD_MS;
    case APP_FSM_COMPONENT_RTC:
        return APP_FSM_RTC_PERIOD_MS;
    case APP_FSM_COMPONENT_LPTIM:
        return APP_FSM_LPTIM_PERIOD_MS;
    case APP_FSM_COMPONENT_WATCHDOG:
        return APP_FSM_WATCHDOG_PERIOD_MS;
    case APP_FSM_COMPONENT_STORAGE:
        return APP_FSM_STORAGE_PERIOD_MS;
    default:
        return 0u;
    }
}

static AppFsmComponentContext_t *App_FsmGetComponentMutable(AppFsmComponentId_t id)
{
    if ((uint32_t)id >= (uint32_t)APP_FSM_COMPONENT_COUNT)
    {
        return NULL;
    }

    return &g_appFsmContext.components[id];
}

static void App_FsmSetDecision(AppFsmDecision_t decision)
{
    g_appFsmContext.summary.decision = decision;
}

static void App_FsmCompleteComponentRun(AppFsmComponentContext_t *p_component, AppStatus_t status)
{
    uint32_t nowTick;

    if (p_component == NULL)
    {
        return;
    }

    nowTick = HAL_GetTick();
    p_component->initialized = APP_TRUE;
    p_component->lastStatus = status;
    p_component->lastRunTickMs = nowTick;
    p_component->lastActionTickMs = nowTick;
    p_component->runCount++;
}

static uint8_t App_FsmTraceCompEnabled(AppFsmComponentId_t id)
{
#if (APP_FSM_TRACE_PERIODIC_COMP == 1u)
    (void)id;
    return 1u;
#else
    switch (id)
    {
    case APP_FSM_COMPONENT_NFC:
    case APP_FSM_COMPONENT_NBIOT:
        return 1u;
    default:
        return 0u;
    }
#endif
}

static void App_FsmMarkComponent(AppFsmComponentId_t id,
                                 uint8_t state,
                                 uint8_t busy,
                                 uint8_t eventPending,
                                 AppStatus_t status)
{
    AppFsmComponentContext_t *p_component;
    uint8_t oldState;
    uint8_t oldBusy;
    uint8_t oldEventPending;

    p_component = App_FsmGetComponentMutable(id);
    if (p_component == NULL)
    {
        return;
    }

    oldState = p_component->state;
    oldBusy = p_component->busy;
    oldEventPending = p_component->eventPending;

    p_component->state = state;
    p_component->busy = busy;
    p_component->eventPending = eventPending;
    App_FsmCompleteComponentRun(p_component, status);

    if (((oldState != state) || (oldBusy != busy) || (oldEventPending != eventPending)) && (App_FsmTraceCompEnabled(id) == 1u))
    {
        APP_LOGD("FSM", "trace comp=%s %s->%s busy:%u->%u evt:%u->%u status=%lu",
                 App_FsmGetComponentNameInternal(id),
                 App_FsmGetStateName(oldState),
                 App_FsmGetStateName(state),
                 (unsigned int)oldBusy,
                 (unsigned int)busy,
                 (unsigned int)oldEventPending,
                 (unsigned int)eventPending,
                 (unsigned long)status);
    }
}

static void App_FsmSignalEventForState(uint8_t nextState)
{
    AppFsmComponentContext_t *p_component;
    AppFsmComponentId_t componentId;

    componentId = APP_FSM_COMPONENT_COUNT;
    switch (nextState)
    {
    case APP_FSM_STATE_HOUSEKEEPING_SNAPSHOT:
    case APP_FSM_STATE_HOUSEKEEPING_ROTATE:
        componentId = APP_FSM_COMPONENT_HOUSEKEEPING;
        break;

    case APP_FSM_STATE_POWER_WAIT_REQUEST:
        componentId = APP_FSM_COMPONENT_POWER;
        break;

    case APP_FSM_STATE_METER_WAIT_TRIGGER:
    case APP_FSM_STATE_METER_SEND_REQUEST:
    case APP_FSM_STATE_METER_PARSE_REPLY:
        componentId = APP_FSM_COMPONENT_METER;
        break;

    case APP_FSM_STATE_NFC_WAIT_EVENT:
    case APP_FSM_STATE_NFC_EXCHANGE:
    case APP_FSM_STATE_NFC_RELEASE:
        componentId = APP_FSM_COMPONENT_NFC;
        break;

    case APP_FSM_STATE_AUX_TRIGGER_MEASURE:
    case APP_FSM_STATE_AUX_READ_RESULT:
        componentId = APP_FSM_COMPONENT_AUX;
        break;

    case APP_FSM_STATE_NBIOT_DECIDE_WAKE:
    case APP_FSM_STATE_NBIOT_POWER_ON:
    case APP_FSM_STATE_NBIOT_EXCHANGE_AT:
        componentId = APP_FSM_COMPONENT_NBIOT;
        break;

    case APP_FSM_STATE_SERVER_PREPARE_PACKET:
    case APP_FSM_STATE_SERVER_REQUEST_SEND:
        componentId = APP_FSM_COMPONENT_SERVER;
        break;

    case APP_FSM_STATE_RTC_WAKE_SERVICE:
    case APP_FSM_STATE_RTC_APPLY_SYNC:
    case APP_FSM_STATE_RTC_READY:
        componentId = APP_FSM_COMPONENT_RTC;
        break;

    case APP_FSM_STATE_WATCHDOG_INIT:
    case APP_FSM_STATE_WATCHDOG_FEED:
        componentId = APP_FSM_COMPONENT_WATCHDOG;
        break;

    case APP_FSM_STATE_STORAGE_INIT:
        componentId = APP_FSM_COMPONENT_STORAGE;
        break;

    default:
        break;
    }

    if ((uint32_t)componentId >= (uint32_t)APP_FSM_COMPONENT_COUNT)
    {
        return;
    }

    p_component = App_FsmGetComponentMutable(componentId);
    if (p_component == NULL)
    {
        return;
    }

    p_component->eventPending = APP_TRUE;
    p_component->lastActionTickMs = HAL_GetTick();
}

static uint8_t App_FsmIsSignalEventPending(void)
{
    AppFsmComponentContext_t *p_component;
    AppFsmComponentId_t componentId;

    for (componentId = APP_FSM_COMPONENT_DEBUG; componentId < APP_FSM_COMPONENT_COUNT; componentId++)
    {
        p_component = App_FsmGetComponentMutable(componentId);
        if (p_component->eventPending != 0)
        {
            APP_LOGD("FSM", "%s is eventpending", App_FsmGetComponentNameInternal(componentId));
            return APP_TRUE;
        }
    }
    return APP_FALSE;
}

static AppStatus_t App_FsmPublishStateCommand(uint8_t nextState, uint8_t pushFront, uint32_t eventParam, uint32_t param0)
{
    AppMsgqMessage_t message;

    APP_RETURN_IF_FALSE(App_FsmIsValidState(nextState) == APP_TRUE, APP_STATUS_INVALID_PARAM);

    (void)memset(&message, 0, sizeof(message));
    message.type = APP_MSGQ_TYPE_STATE_COMMAND;
    message.nextState = nextState;
    message.pushFront = pushFront;
    message.tickMs = HAL_GetTick();
    message.eventParam = eventParam;
    message.param0 = param0;

    return (pushFront == APP_TRUE) ? App_MsgqPushFront(&message) : App_MsgqPushBack(&message);
}

static uint8_t App_FsmIsPeriodicDue(AppFsmComponentId_t id)
{
    const AppFsmComponentContext_t *p_component;
    uint32_t nowTick;

    p_component = App_FsmGetComponent(id);
    if ((p_component == NULL) || (p_component->intervalMs == 0u))
    {
        return APP_FALSE;
    }

    nowTick = HAL_GetTick();
    if (p_component->lastRunTickMs == 0u)
    {
        return APP_TRUE;
    }

    return ((nowTick - p_component->lastRunTickMs) >= p_component->intervalMs) ? APP_TRUE : APP_FALSE;
}

static uint8_t App_FsmMapComponentToState(AppFsmComponentId_t id)
{
    const AppFsmComponentContext_t *p_component;

    p_component = App_FsmGetComponent(id);
    if (p_component == NULL)
    {
        return APP_FSM_STATE_FAULT;
    }

    switch (id)
    {
    case APP_FSM_COMPONENT_HOUSEKEEPING:
        switch (p_component->state)
        {
        case APP_FSM_STATE_HOUSEKEEPING_INIT:
            return APP_FSM_STATE_HOUSEKEEPING_INIT;
        case APP_FSM_STATE_HOUSEKEEPING_ROTATE:
            return APP_FSM_STATE_HOUSEKEEPING_ROTATE;
        case APP_FSM_STATE_HOUSEKEEPING_SNAPSHOT:
        default:
            return APP_FSM_STATE_HOUSEKEEPING_SNAPSHOT;
        }

    case APP_FSM_COMPONENT_POWER:
        return (p_component->state == APP_FSM_STATE_POWER_INIT) ? APP_FSM_STATE_POWER_INIT : APP_FSM_STATE_POWER_WAIT_REQUEST;

    case APP_FSM_COMPONENT_METER:
        switch (p_component->state)
        {
        case APP_FSM_STATE_METER_INIT:
            return APP_FSM_STATE_METER_INIT;
        case APP_FSM_STATE_METER_SEND_REQUEST:
            return APP_FSM_STATE_METER_SEND_REQUEST;
        case APP_FSM_STATE_METER_PARSE_REPLY:
            return APP_FSM_STATE_METER_PARSE_REPLY;
        case APP_FSM_STATE_METER_WAIT_TRIGGER:
        default:
            return APP_FSM_STATE_METER_WAIT_TRIGGER;
        }

    case APP_FSM_COMPONENT_NFC:
        switch (p_component->state)
        {
        case APP_FSM_STATE_NFC_INIT:
            return APP_FSM_STATE_NFC_INIT;
        case APP_FSM_STATE_NFC_EXCHANGE:
            return APP_FSM_STATE_NFC_EXCHANGE;
        case APP_FSM_STATE_NFC_WAIT_EVENT:
            return APP_FSM_STATE_NFC_WAIT_EVENT;
        case APP_FSM_STATE_NFC_RELEASE:
        default:
            return APP_FSM_STATE_NFC_RELEASE;
        }

    case APP_FSM_COMPONENT_AUX:
        switch (p_component->state)
        {
        case APP_FSM_STATE_AUX_INIT:
            return APP_FSM_STATE_AUX_INIT;
        case APP_FSM_STATE_AUX_READ_RESULT:
            return APP_FSM_STATE_AUX_READ_RESULT;
        case APP_FSM_STATE_AUX_TRIGGER_MEASURE:
        default:
            return APP_FSM_STATE_AUX_TRIGGER_MEASURE;
        }

    case APP_FSM_COMPONENT_NBIOT:
        switch (p_component->state)
        {
        case APP_FSM_STATE_NBIOT_INIT:
            return APP_FSM_STATE_NBIOT_INIT;
        case APP_FSM_STATE_NBIOT_POWER_ON:
            return APP_FSM_STATE_NBIOT_POWER_ON;
        case APP_FSM_STATE_NBIOT_EXCHANGE_AT:
            return APP_FSM_STATE_NBIOT_EXCHANGE_AT;
        case APP_FSM_STATE_NBIOT_DECIDE_WAKE:
        default:
            return APP_FSM_STATE_NBIOT_DECIDE_WAKE;
        }

    case APP_FSM_COMPONENT_SERVER:
        switch (p_component->state)
        {
        case APP_FSM_STATE_SERVER_INIT:
            return APP_FSM_STATE_SERVER_INIT;
        case APP_FSM_STATE_SERVER_REQUEST_SEND:
            return APP_FSM_STATE_SERVER_REQUEST_SEND;
        case APP_FSM_STATE_SERVER_PREPARE_PACKET:
        default:
            return APP_FSM_STATE_SERVER_PREPARE_PACKET;
        }

    case APP_FSM_COMPONENT_RTC:
        switch (p_component->state)
        {
        case APP_FSM_STATE_RTC_INIT:
            return APP_FSM_STATE_RTC_INIT;
        case APP_FSM_STATE_RTC_WAKE_SERVICE:
            return APP_FSM_STATE_RTC_WAKE_SERVICE;
        case APP_FSM_STATE_RTC_APPLY_SYNC:
            return APP_FSM_STATE_RTC_APPLY_SYNC;
        case APP_FSM_STATE_RTC_READY:
        default:
            return APP_FSM_STATE_RTC_READY;
        }

    case APP_FSM_COMPONENT_LPTIM:
        switch (p_component->state)
        {
        case APP_FSM_STATE_LPTIM_INIT:
            return APP_FSM_STATE_LPTIM_INIT;
        case APP_FSM_STATE_LPTIM_APPLY_SYNC:
            return APP_FSM_STATE_LPTIM_APPLY_SYNC;
        case APP_FSM_STATE_LPTIM_READY:
            return APP_FSM_STATE_LPTIM_READY;
        case APP_FSM_STATE_LPTIM_WAKE_SERVICE:
        default:
            return APP_FSM_STATE_LPTIM_WAKE_SERVICE;
        }

    case APP_FSM_COMPONENT_WATCHDOG:
        switch (p_component->state)
        {
        case APP_FSM_STATE_WATCHDOG_INIT:
            return APP_FSM_STATE_WATCHDOG_INIT;
        case APP_FSM_STATE_WATCHDOG_FEED:
            return APP_FSM_STATE_WATCHDOG_FEED;
        default:
            return APP_FSM_STATE_WATCHDOG_FEED;
        }

    case APP_FSM_COMPONENT_STORAGE:
        switch (p_component->state)
        {
        case APP_FSM_STATE_STORAGE_INIT:
            return APP_FSM_STATE_STORAGE_INIT;
        case APP_FSM_STATE_STORAGE_SERVICE:
            return APP_FSM_STATE_STORAGE_SERVICE;
        case APP_FSM_STATE_STORAGE_RELEASE:
        default:
            return APP_FSM_STATE_STORAGE_RELEASE;
        }

    default:
        return APP_FSM_STATE_FAULT;
    }
}

static AppStatus_t App_FsmFindDuePeriodicState(uint8_t *p_state)
{
    static const AppFsmComponentId_t periodicOrder[] =
        {
            // APP_FSM_COMPONENT_POWER,
            APP_FSM_COMPONENT_HOUSEKEEPING,
            // APP_FSM_COMPONENT_METER,
            APP_FSM_COMPONENT_NFC,
            // APP_FSM_COMPONENT_AUX,
            // APP_FSM_COMPONENT_NBIOT,
            // APP_FSM_COMPONENT_SERVER,
            // APP_FSM_COMPONENT_RTC
            // APP_FSM_COMPONENT_LPTIM
            APP_FSM_COMPONENT_WATCHDOG
            // APP_FSM_COMPONENT_STORAGE
    };
    uint32_t index;

    APP_RETURN_IF_FALSE((p_state != NULL), APP_STATUS_INVALID_PARAM);

    for (index = 0u; index < (sizeof(periodicOrder) / sizeof(periodicOrder[0])); index++)
    {
        if (App_FsmIsPeriodicDue(periodicOrder[index]) == APP_TRUE)
        {
            *p_state = App_FsmMapComponentToState(periodicOrder[index]);
            return APP_STATUS_OK;
        }
    }

    return APP_STATUS_MSGQ_EMPTY;
}

static uint8_t App_FsmMeterScheduleDaysInMonth(uint16_t year, uint8_t month)
{
    switch (month)
    {
    case 1u:
    case 3u:
    case 5u:
    case 7u:
    case 8u:
    case 10u:
    case 12u:
        return 31u;
    case 4u:
    case 6u:
    case 9u:
    case 11u:
        return 30u;
    case 2u:
        return (((year % 4u) == 0u) && (((year % 100u) != 0u) || ((year % 400u) == 0u))) ? 29u : 28u;
    default:
        return 31u;
    }
}

static uint32_t App_FsmMeterScheduleDateKey(const AppDateTime_t *p_now)
{
    APP_RETURN_IF_FALSE(p_now != NULL, 0u);
    return ((uint32_t)p_now->year * 10000u) + ((uint32_t)p_now->month * 100u) + (uint32_t)p_now->day;
}

static uint32_t App_FsmMeterScheduleMsOfDay(const AppDateTime_t *p_now)
{
    APP_RETURN_IF_FALSE(p_now != NULL, 0u);
    return ((uint32_t)p_now->hour * 3600000u) +
           ((uint32_t)p_now->minute * 60000u) +
           ((uint32_t)p_now->second * 1000u);
}

static void App_FsmMeterScheduleAddOneDay(AppDateTime_t *p_time)
{
    uint8_t daysInMonth;

    if (p_time == NULL)
    {
        return;
    }

    daysInMonth = App_FsmMeterScheduleDaysInMonth(p_time->year, p_time->month);
    p_time->day++;
    if (p_time->day <= daysInMonth)
    {
        return;
    }

    p_time->day = 1u;
    p_time->month++;
    if (p_time->month <= 12u)
    {
        return;
    }

    p_time->month = 1u;
    p_time->year++;
}

static AppStatus_t App_FsmMeterScheduleLoadPeriod(uint8_t *p_periodHours)
{
    AppMeterServerFormatOptions_t options;
    AppStatus_t status;

    APP_RETURN_IF_FALSE(p_periodHours != NULL, APP_STATUS_INVALID_PARAM);

    status = App_MeterServerOptionsLoad(&options);
    if ((status != APP_STATUS_OK) && (status != APP_STATUS_NOT_INITIALIZED))
    {
        return status;
    }

    *p_periodHours = App_MeterServerOptionsNormalizePeriod(options.meteringPeriodHours);
    return APP_STATUS_OK;
}

static AppStatus_t App_FsmScheduleComposeDateTime(uint32_t dueDateKey,
                                                  uint32_t dueMsOfDay,
                                                  AppDateTime_t *p_dueTime)
{
    APP_RETURN_IF_FALSE(p_dueTime != NULL, APP_STATUS_INVALID_PARAM);
    APP_RETURN_IF_FALSE(dueMsOfDay < (24u * 3600000u), APP_STATUS_INVALID_PARAM);

    (void)memset(p_dueTime, 0, sizeof(*p_dueTime));
    p_dueTime->year = (uint16_t)(dueDateKey / 10000u);
    p_dueTime->month = (uint8_t)((dueDateKey / 100u) % 100u);
    p_dueTime->day = (uint8_t)(dueDateKey % 100u);
    p_dueTime->hour = (uint8_t)(dueMsOfDay / 3600000u);
    p_dueTime->minute = (uint8_t)((dueMsOfDay % 3600000u) / 60000u);
    p_dueTime->second = (uint8_t)((dueMsOfDay % 60000u) / 1000u);
    return APP_STATUS_OK;
}

static AppStatus_t App_FsmSchedulePlanNextAbsolute(const AppDateTime_t *p_now,
                                                   uint8_t periodHours,
                                                   uint32_t offsetMs,
                                                   uint32_t *p_dueDateKey,
                                                   uint32_t *p_dueMsOfDay)
{
    AppDateTime_t dueTime;
    uint32_t nowMsOfDay;
    uint32_t periodMs;
    uint32_t nextMs;

    APP_RETURN_IF_FALSE((p_now != NULL) && (p_dueDateKey != NULL) && (p_dueMsOfDay != NULL), APP_STATUS_INVALID_PARAM);
    APP_RETURN_IF_FALSE(App_MeterServerOptionsIsPeriodSupported(periodHours) == APP_TRUE, APP_STATUS_INVALID_PARAM);

    dueTime = *p_now;
#ifdef APP_DEBUG_METER_PERIOD_MS
    periodMs = APP_DEBUG_METER_PERIOD_MS;
#else
    periodMs = App_FsmGetRuntimeMeterPeriodMs();
    if (periodMs == 0u)
    {
        periodMs = (uint32_t)periodHours * 3600000u;
    }
#endif // APP_DEBUG_METER_PERIOD_MS
    nowMsOfDay = App_FsmMeterScheduleMsOfDay(p_now);
    nextMs = ((nowMsOfDay / periodMs) + 1u) * periodMs;

    if (nextMs >= (24u * 3600000u))
    {
        nextMs = 0u;
        App_FsmMeterScheduleAddOneDay(&dueTime);
    }

    nextMs += offsetMs;
    while (nextMs >= (24u * 3600000u))
    {
        nextMs -= (24u * 3600000u);
        App_FsmMeterScheduleAddOneDay(&dueTime);
    }

    *p_dueDateKey = App_FsmMeterScheduleDateKey(&dueTime);
    *p_dueMsOfDay = nextMs;
    return APP_STATUS_OK;
}

static AppStatus_t App_FsmScheduleAddMs(uint32_t baseDateKey,
                                        uint32_t baseMsOfDay,
                                        uint32_t addMs,
                                        uint32_t *p_dueDateKey,
                                        uint32_t *p_dueMsOfDay)
{
    AppDateTime_t dueTime;
    uint32_t nextMs;
    AppStatus_t status;

    APP_RETURN_IF_FALSE((p_dueDateKey != NULL) && (p_dueMsOfDay != NULL), APP_STATUS_INVALID_PARAM);

    status = App_FsmScheduleComposeDateTime(baseDateKey, baseMsOfDay, &dueTime);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    nextMs = baseMsOfDay + addMs;
    while (nextMs >= (24u * 3600000u))
    {
        nextMs -= (24u * 3600000u);
        App_FsmMeterScheduleAddOneDay(&dueTime);
    }

    *p_dueDateKey = App_FsmMeterScheduleDateKey(&dueTime);
    *p_dueMsOfDay = nextMs;
    return APP_STATUS_OK;
}

static AppStatus_t App_FsmTxScheduleCalcPeriodMs(uint8_t periodHours,
                                                 uint32_t debugPeriodMs,
                                                 uint32_t *p_periodMs)
{
    APP_RETURN_IF_FALSE(p_periodMs != NULL, APP_STATUS_INVALID_PARAM);
    APP_RETURN_IF_FALSE(periodHours > 0u, APP_STATUS_INVALID_PARAM);

    if (debugPeriodMs != 0u)
    {
        *p_periodMs = debugPeriodMs;
    }
    else
    {
        *p_periodMs = (uint32_t)periodHours * 3600000u;
    }
    return APP_STATUS_OK;
}

static uint32_t App_FsmTxScheduleCalcJitterMs(uint32_t dueDateKey,
                                              uint32_t slotBaseMsOfDay,
                                              uint8_t periodHours)
{
#if (APP_NBIOT_XMIT_JITTER_MAX_SEC == 0u)
    (void)dueDateKey;
    (void)slotBaseMsOfDay;
    (void)periodHours;
    return 0u;
#else
    uint32_t periodMs;
    uint32_t slotIndex;
    uint32_t seed;

    periodMs = (uint32_t)periodHours * 3600000u;
    slotIndex = (periodMs != 0u) ? (slotBaseMsOfDay / periodMs) : 0u;
    seed = App_ClockGetDeviceUidHash() ^ dueDateKey ^ (slotIndex * 2654435761u) ^ ((uint32_t)periodHours << 24);
    return (seed % (APP_NBIOT_XMIT_JITTER_MAX_SEC + 1u)) * 1000u;
#endif
}

static AppStatus_t App_FsmTxScheduleApplyMeterProximityGuard(uint32_t *p_dueDateKey,
                                                             uint32_t *p_dueMsOfDay)
{
    AppStatus_t status;
    uint8_t meterPeriodHours;
    uint32_t meterPeriodMs;
    uint32_t guardMs;
    uint32_t offsetWithinMeterMs;
    uint32_t shiftMs;

    APP_RETURN_IF_FALSE((p_dueDateKey != NULL) && (p_dueMsOfDay != NULL), APP_STATUS_INVALID_PARAM);

    if (App_FsmTxScheduleBypassDebugGuards() == APP_TRUE)
    {
        return APP_STATUS_OK;
    }

    status = App_FsmMeterScheduleLoadPeriod(&meterPeriodHours);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

#ifdef APP_DEBUG_METER_PERIOD_MS
    meterPeriodMs = APP_DEBUG_METER_PERIOD_MS;
#else
    meterPeriodMs = App_FsmGetRuntimeMeterPeriodMs();
    if (meterPeriodMs == 0u)
    {
        meterPeriodMs = (uint32_t)meterPeriodHours * 3600000u;
    }
#endif
    if (meterPeriodMs == 0u)
    {
        return APP_STATUS_OK;
    }

    guardMs = APP_FSM_TX_METER_PROXIMITY_GUARD_MS;
    if (guardMs >= meterPeriodMs)
    {
        guardMs = meterPeriodMs / 2u;
    }
    if (guardMs == 0u)
    {
        return APP_STATUS_OK;
    }

    offsetWithinMeterMs = (*p_dueMsOfDay % meterPeriodMs);
    if (offsetWithinMeterMs < guardMs)
    {
        shiftMs = guardMs - offsetWithinMeterMs;
        status = App_FsmScheduleAddMs(*p_dueDateKey, *p_dueMsOfDay, shiftMs, p_dueDateKey, p_dueMsOfDay);
        APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
        return APP_STATUS_OK;
    }

    shiftMs = meterPeriodMs - offsetWithinMeterMs;
    if (shiftMs < guardMs)
    {
        status = App_FsmScheduleAddMs(*p_dueDateKey, *p_dueMsOfDay, shiftMs + guardMs, p_dueDateKey, p_dueMsOfDay);
        APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
    }

    return APP_STATUS_OK;
}

static AppStatus_t App_FsmTxSchedulePlanBootstrap(const AppDateTime_t *p_now,
                                                  const AppFsmTxScheduleContext_t *p_schedule,
                                                  uint32_t debugPeriodMs,
                                                  uint32_t *p_dueDateKey,
                                                  uint32_t *p_dueMsOfDay,
                                                  uint32_t *p_jitterMs)
{
    AppStatus_t status;
    uint32_t periodMs;
    uint32_t baseDateKey;
    uint32_t baseMsOfDay;
    uint32_t jitterMs;
    uint32_t totalOffsetMs;

    APP_RETURN_IF_FALSE((p_now != NULL) && (p_schedule != NULL) && (p_dueDateKey != NULL) && (p_dueMsOfDay != NULL), APP_STATUS_INVALID_PARAM);

    status = App_FsmTxScheduleCalcPeriodMs(p_schedule->periodHours, debugPeriodMs, &periodMs);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    status = App_FsmScheduleAddMs(App_FsmMeterScheduleDateKey(p_now),
                                  App_FsmMeterScheduleMsOfDay(p_now),
                                  periodMs,
                                  &baseDateKey,
                                  &baseMsOfDay);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    jitterMs = App_FsmTxScheduleCalcJitterMs(baseDateKey, baseMsOfDay, p_schedule->periodHours);
    totalOffsetMs = p_schedule->baseSlotOffsetMs + p_schedule->fixedOffsetMs + jitterMs;

    status = App_FsmScheduleAddMs(baseDateKey,
                                  baseMsOfDay,
                                  totalOffsetMs,
                                  p_dueDateKey,
                                  p_dueMsOfDay);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    status = App_FsmTxScheduleApplyMeterProximityGuard(p_dueDateKey, p_dueMsOfDay);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    if (p_jitterMs != NULL)
    {
        *p_jitterMs = jitterMs;
    }
    return APP_STATUS_OK;
}

static AppStatus_t App_FsmTxScheduleAdvanceFromDue(AppFsmTxScheduleContext_t *p_schedule,
                                                   uint32_t baseDateKey,
                                                   uint32_t baseMsOfDay,
                                                   uint32_t debugPeriodMs,
                                                   uint32_t *p_dueDateKey,
                                                   uint32_t *p_dueMsOfDay,
                                                   uint32_t *p_jitterMs)
{
    AppStatus_t status;
    uint32_t periodMs;

    APP_RETURN_IF_FALSE((p_schedule != NULL) && (p_dueDateKey != NULL) && (p_dueMsOfDay != NULL), APP_STATUS_INVALID_PARAM);

    status = App_FsmTxScheduleCalcPeriodMs(p_schedule->periodHours, debugPeriodMs, &periodMs);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    status = App_FsmScheduleAddMs(baseDateKey,
                                  baseMsOfDay,
                                  periodMs,
                                  p_dueDateKey,
                                  p_dueMsOfDay);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    status = App_FsmTxScheduleApplyMeterProximityGuard(p_dueDateKey, p_dueMsOfDay);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    if (p_jitterMs != NULL)
    {
        *p_jitterMs = 0u;
    }
    return APP_STATUS_OK;
}

static AppStatus_t App_FsmMeterSchedulePlanNext(const AppDateTime_t *p_now,
                                                uint8_t periodHours,
                                                uint32_t *p_dueDateKey,
                                                uint32_t *p_dueMsOfDay)
{
    return App_FsmSchedulePlanNextAbsolute(p_now,
                                           periodHours,
                                           0u,
                                           p_dueDateKey,
                                           p_dueMsOfDay);
}

static AppStatus_t App_FsmMeterScheduleEnsureInitialized(void)
{
    AppDateTime_t now;
    AppStatus_t status;
    uint8_t periodHours;

    if (IsUpdatedRTC() != APP_TRUE)
    {
        if (g_appFsmMeterSchedule.rtcReadyLogged != APP_FALSE)
        {
            APP_LOGW("FSM", "[MeterSchedule] RTC invalid -> metering schedule disabled");
        }
        g_appFsmMeterSchedule.initialized = APP_FALSE;
        g_appFsmMeterSchedule.enabled = APP_FALSE;
        g_appFsmMeterSchedule.rtcReadyLogged = APP_FALSE;
        g_appFsmMeterSchedule.holdSkipLogged = APP_FALSE;
        return APP_STATUS_NOT_INITIALIZED;
    }

    status = RTC_GetTime(&now);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    status = App_FsmMeterScheduleLoadPeriod(&periodHours);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    if ((g_appFsmMeterSchedule.initialized == APP_TRUE) &&
        (g_appFsmMeterSchedule.enabled == APP_TRUE) &&
        (g_appFsmMeterSchedule.periodHours == periodHours) &&
        (g_appFsmMeterSchedule.rtcReadyLogged == APP_TRUE))
    {
        return APP_STATUS_OK;
    }

    g_appFsmMeterSchedule.periodHours = periodHours;
    status = App_FsmMeterSchedulePlanNext(&now,
                                          g_appFsmMeterSchedule.periodHours,
                                          &g_appFsmMeterSchedule.nextDueDateKey,
                                          &g_appFsmMeterSchedule.nextDueMsOfDay);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    g_appFsmMeterSchedule.initialized = APP_TRUE;
    g_appFsmMeterSchedule.enabled = APP_TRUE;
    g_appFsmMeterSchedule.rtcReadyLogged = APP_TRUE;

    APP_LOGN("FSM", "[MeterSchedule] enabled period=%uh next=%lu %02lu:%02lu:%02lu",
             (unsigned)g_appFsmMeterSchedule.periodHours,
             (unsigned long)g_appFsmMeterSchedule.nextDueDateKey,
             (unsigned long)(g_appFsmMeterSchedule.nextDueMsOfDay / 3600000u),
             (unsigned long)((g_appFsmMeterSchedule.nextDueMsOfDay % 3600000u) / 60000u),
             (unsigned long)((g_appFsmMeterSchedule.nextDueMsOfDay % 60000u) / 1000u));
    return APP_STATUS_OK;
}

static AppStatus_t App_FsmCheckMeterScheduledState(uint8_t *p_state)
{
    AppDateTime_t now;
    AppStatus_t status;
    uint32_t nowDateKey;
    uint32_t nowMsOfDay;
    uint32_t dueSlotKey;

    APP_RETURN_IF_FALSE(p_state != NULL, APP_STATUS_INVALID_PARAM);

    status = App_FsmMeterScheduleEnsureInitialized();
    if (status == APP_STATUS_NOT_INITIALIZED)
    {
        return APP_STATUS_MSGQ_EMPTY;
    }
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    status = RTC_GetTime(&now);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    nowDateKey = App_FsmMeterScheduleDateKey(&now);
    nowMsOfDay = App_FsmMeterScheduleMsOfDay(&now);

    if ((nowDateKey < g_appFsmMeterSchedule.nextDueDateKey) ||
        ((nowDateKey == g_appFsmMeterSchedule.nextDueDateKey) &&
         (nowMsOfDay < g_appFsmMeterSchedule.nextDueMsOfDay)))
    {
        return APP_STATUS_MSGQ_EMPTY;
    }

#ifdef APP_DEBUG_METER_PERIOD_MS
    dueSlotKey = (g_appFsmMeterSchedule.nextDueDateKey * 1000u) +
                 (g_appFsmMeterSchedule.nextDueMsOfDay / APP_DEBUG_METER_PERIOD_MS);

#else
    dueSlotKey = (g_appFsmMeterSchedule.nextDueDateKey * 100u) +
                 (g_appFsmMeterSchedule.nextDueMsOfDay / ((uint32_t)g_appFsmMeterSchedule.periodHours * 3600000u));
#endif // APP_DEBUG_METER_PERIOD_MS
    /* [HOLD-METER-GATE] 정지/해지 유심 hold 중에는 주기 검침 due 를 소비하지 않는다.
     * AlarmA 는 해제되지만 keepalive WUT wake 가 검침 스케줄(1h)과 겹치면
     * WakeRoutine 이 이 경로를 그대로 태워 미연결 계량기 placeholder 레코드를
     * EEPROM 에 1건씩 적재한다(실측 2026-11-24: hold 1시간째 wake 에서 1/72).
     * due 를 소비하지 않으므로 hold 해제 후 정상 재개된다. */
    if (App_FsmUsimHoldIsActive() != 0u)
    {
        /* [HOLD-SKIP-LOG] hold 중에는 due 를 소비하지 않으므로 WakeRoutine 이 한 wake
         * 안에서 이 함수를 2~4회 호출하면 동일 문장이 그대로 반복된다(실측 2026-11-25:
         * 13 wake / 40줄). skip 사유는 같은 hour 버킷 안에서 동일하므로 버킷 당 1회만
         * 남긴다. hold 해제 시 플래그를 내려 다음 hold 는 첫 wake 부터 다시 기록된다. */
        if ((g_appFsmMeterSchedule.holdSkipLogged == APP_FALSE) ||
            (g_appFsmMeterSchedule.holdSkipLoggedDateKey != nowDateKey) ||
            (g_appFsmMeterSchedule.holdSkipLoggedHour != now.hour))
        {
            g_appFsmMeterSchedule.holdSkipLogged = APP_TRUE;
            g_appFsmMeterSchedule.holdSkipLoggedDateKey = nowDateKey;
            g_appFsmMeterSchedule.holdSkipLoggedHour = now.hour;
            APP_LOGN("FSM", "[MeterSchedule] hold active -> skip meter due (no probe, no record)");
        }
        return APP_STATUS_MSGQ_EMPTY;
    }

    g_appFsmMeterSchedule.holdSkipLogged = APP_FALSE;

    if (dueSlotKey == g_appFsmMeterSchedule.lastDispatchedSlotKey)
    {
        return APP_STATUS_MSGQ_EMPTY;
    }

    g_appFsmMeterSchedule.lastDispatchedSlotKey = dueSlotKey;
    status = App_FsmMeterSchedulePlanNext(&now,
                                          g_appFsmMeterSchedule.periodHours,
                                          &g_appFsmMeterSchedule.nextDueDateKey,
                                          &g_appFsmMeterSchedule.nextDueMsOfDay);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    App_FsmSignalEventForState(APP_FSM_STATE_METER_WAIT_TRIGGER);
    APP_LOGN("FSM", "[MeterSchedule] due slot=%lu -> queue meter read, next=%lu %02lu:%02lu:%02lu",
             (unsigned long)dueSlotKey,
             (unsigned long)g_appFsmMeterSchedule.nextDueDateKey,
             (unsigned long)(g_appFsmMeterSchedule.nextDueMsOfDay / 3600000u),
             (unsigned long)((g_appFsmMeterSchedule.nextDueMsOfDay % 3600000u) / 60000u),
             (unsigned long)((g_appFsmMeterSchedule.nextDueMsOfDay % 60000u) / 1000u));

    *p_state = APP_FSM_STATE_METER_WAIT_TRIGGER;
    return APP_STATUS_OK;
}

static AppStatus_t App_FsmMeterScheduleConsumeDueNow(void)
{
    AppDateTime_t now;
    AppStatus_t status;
    uint32_t nowDateKey;
    uint32_t nowMsOfDay;
    uint32_t dueSlotKey;

    status = App_FsmMeterScheduleEnsureInitialized();
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    status = RTC_GetTime(&now);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    nowDateKey = App_FsmMeterScheduleDateKey(&now);
    nowMsOfDay = App_FsmMeterScheduleMsOfDay(&now);

    if ((nowDateKey < g_appFsmMeterSchedule.nextDueDateKey) ||
        ((nowDateKey == g_appFsmMeterSchedule.nextDueDateKey) &&
         (nowMsOfDay < g_appFsmMeterSchedule.nextDueMsOfDay)))
    {
        return APP_STATUS_MSGQ_EMPTY;
    }

#ifdef APP_DEBUG_METER_PERIOD_MS
    dueSlotKey = (g_appFsmMeterSchedule.nextDueDateKey * 1000u) +
                 (g_appFsmMeterSchedule.nextDueMsOfDay / APP_DEBUG_METER_PERIOD_MS);
#else
    dueSlotKey = (g_appFsmMeterSchedule.nextDueDateKey * 100u) +
                 (g_appFsmMeterSchedule.nextDueMsOfDay / ((uint32_t)g_appFsmMeterSchedule.periodHours * 3600000u));
#endif // APP_DEBUG_METER_PERIOD_MS
    if (dueSlotKey == g_appFsmMeterSchedule.lastDispatchedSlotKey)
    {
        return APP_STATUS_OK;
    }

    g_appFsmMeterSchedule.lastDispatchedSlotKey = dueSlotKey;
    status = App_FsmMeterSchedulePlanNext(&now,
                                          g_appFsmMeterSchedule.periodHours,
                                          &g_appFsmMeterSchedule.nextDueDateKey,
                                          &g_appFsmMeterSchedule.nextDueMsOfDay);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    APP_LOGN("FSM", "[MeterSchedule] alarm consume slot=%lu -> next=%lu %02lu:%02lu:%02lu",
             (unsigned long)dueSlotKey,
             (unsigned long)g_appFsmMeterSchedule.nextDueDateKey,
             (unsigned long)(g_appFsmMeterSchedule.nextDueMsOfDay / 3600000u),
             (unsigned long)((g_appFsmMeterSchedule.nextDueMsOfDay % 3600000u) / 60000u),
             (unsigned long)((g_appFsmMeterSchedule.nextDueMsOfDay % 60000u) / 1000u));
    return APP_STATUS_OK;
}

static AppStatus_t App_FsmTxScheduleLoadPeriod(uint8_t *p_periodHours)
{
    AppMeterServerFormatOptions_t options;
    AppStatus_t status;

    APP_RETURN_IF_FALSE(p_periodHours != NULL, APP_STATUS_INVALID_PARAM);

    status = App_MeterServerOptionsLoad(&options);
    if ((status != APP_STATUS_OK) && (status != APP_STATUS_NOT_INITIALIZED))
    {
        return status;
    }

    *p_periodHours = App_MeterServerOptionsNormalizePeriod(options.reportingPeriodHours);
    return APP_STATUS_OK;
}

static AppStatus_t App_FsmTxScheduleLoadSpreadMaxMs(uint32_t *p_spreadMaxMs)
{
    AppMeterServerFormatOptions_t options;
    AppStatus_t status;

    APP_RETURN_IF_FALSE(p_spreadMaxMs != NULL, APP_STATUS_INVALID_PARAM);

    status = App_MeterServerOptionsLoad(&options);
    if ((status != APP_STATUS_OK) && (status != APP_STATUS_NOT_INITIALIZED))
    {
        return status;
    }

    *p_spreadMaxMs = App_MeterServerOptionsGetReportingSpreadMs(&options);
    return APP_STATUS_OK;
}

/* [MGMT-SCHEDULE] dateKey(YYYYMMDD)에 하루를 더한다(월/연도 경계 처리). */
/* [MGMT-WINDOW] 마지막 전송(due 소비)일 기록 - QREP lastDays와 동일 역할. */

static uint32_t App_FsmMgmtTxScheduleAddOneDay(uint32_t dateKey)
{
    static const uint8_t monthDays[12] = {31u, 28u, 31u, 30u, 31u, 30u,
                                          31u, 31u, 30u, 31u, 30u, 31u};
    uint32_t year = dateKey / 10000u;
    uint32_t month = (dateKey / 100u) % 100u;
    uint32_t day = dateKey % 100u;
    uint32_t monthLen;
    uint8_t leap;

    leap = ((((year % 4u) == 0u) && ((year % 100u) != 0u)) ||
            ((year % 400u) == 0u))
               ? 1u
               : 0u;
    monthLen = monthDays[(month - 1u) % 12u];
    if ((month == 2u) && (leap == 1u))
    {
        monthLen = 29u;
    }

    day++;
    if (day > monthLen)
    {
        day = 1u;
        month++;
        if (month > 12u)
        {
            month = 1u;
            year++;
        }
    }

    return (year * 10000u) + (month * 100u) + day;
}

static uint8_t App_FsmScheduleIsEarlierOrEqual(uint32_t lhsDateKey,
                                               uint32_t lhsMsOfDay,
                                               uint32_t rhsDateKey,
                                               uint32_t rhsMsOfDay)
{
    if (lhsDateKey < rhsDateKey)
    {
        return APP_TRUE;
    }
    if (lhsDateKey > rhsDateKey)
    {
        return APP_FALSE;
    }
    return (lhsMsOfDay <= rhsMsOfDay) ? APP_TRUE : APP_FALSE;
}

static uint8_t App_FsmScheduleIsDueOrPast(uint32_t dueDateKey,
                                          uint32_t dueMsOfDay,
                                          uint32_t nowDateKey,
                                          uint32_t nowMsOfDay)
{
    if (dueDateKey < nowDateKey)
    {
        return APP_TRUE;
    }
    if (dueDateKey > nowDateKey)
    {
        return APP_FALSE;
    }
    return (dueMsOfDay <= nowMsOfDay) ? APP_TRUE : APP_FALSE;
}

static void App_FsmTxScheduleDisableContext(AppFsmTxScheduleContext_t *p_schedule)
{
    if (p_schedule == NULL)
    {
        return;
    }

    p_schedule->initialized = APP_FALSE;
    p_schedule->enabled = APP_FALSE;
    p_schedule->rtcReadyLogged = APP_FALSE;
    p_schedule->nextDueDateKey = 0u;
    p_schedule->nextDueMsOfDay = 0u;
    p_schedule->lastDispatchedDateKey = 0u;
    p_schedule->lastDispatchedMsOfDay = 0u;
    p_schedule->baseSlotOffsetMs = 0u;
    p_schedule->fixedOffsetMs = 0u;
    p_schedule->configuredSpreadMaxMs = 0u;
    p_schedule->offsetApplied = APP_FALSE;
    p_schedule->currentJitterMs = 0u;
}

/* ============================================================
 * [QREP-UNIFY] 지정일 윈도우 시작 due 공용 산출 (QREP/mgmt 동일 알고리즘)
 *  - due = 다음 지정일(INTERVAL_DAYS/DAY_PARITY)의 윈도우 시작 시각
 *  - 무상태: 캐시 없이 RTC 기준 매번 계산 (QREP 방식)
 *  - 오늘부터 최대 3일 탐색 - 2일 주기의 홀/짝 커버
 * ============================================================ */
static AppStatus_t App_FsmCalcNextDayWindowDue(AppDateTime_t *p_dueTime,
                                               uint8_t intervalDays,
                                               uint8_t dayParity,
                                               uint8_t windowStartHour,
                                               uint32_t spreadSalt,
                                               uint32_t spreadMaxMs)
{
    AppDateTime_t dueTime;
    uint32_t day;
    uint32_t spreadMs;
    uint8_t checked;
    uint8_t isDueDay;

    APP_RETURN_IF_FALSE(p_dueTime != NULL, APP_STATUS_INVALID_PARAM);

    if (RTC_GetTime(&dueTime) != APP_STATUS_OK)
    {
        return APP_STATUS_NOT_INITIALIZED;
    }

    /* [DEV-SPREAD] 기기별 Uid 해시 스프레드 - 윈도우 시작에 기기 고정 오프셋을
     * 더해 다수 단말의 동시 wake/동시 접속을 분산한다. salt가 스케줄마다 다르면
     * mgmt/QREP 발화도 서로 어긋난다. 매일 동일 값(멱등)이라 상태 불필요. */
    spreadMs = ((App_ClockGetDeviceUidHash() ^ spreadSalt) %
                ((spreadMaxMs / 1000u) + 1u)) *
               1000u;

    for (checked = 0u; checked < 3u; checked++)
    {
        isDueDay = APP_TRUE;

        if (intervalDays >= 2u)
        {
            isDueDay = (((uint32_t)dueTime.day % 2u) ==
                        (uint32_t)dayParity)
                           ? APP_TRUE
                           : APP_FALSE;
        }

        if (isDueDay == APP_TRUE)
        {
            /* [WINDOW-BOUNDARY-FIX] 오늘(checked==0) 판정을 시(hour) 비교에서
             * "완성된 due(윈도우 시작+기기 스프레드)" 비교로 교체.
             * 기존: hour < windowStartHour 비교라 스프레드로 윈도우 시작 이후에
             *       예약된 due(예: 02:00 윈도우 + 11분 = 02:11:02)가, 윈도우 시작
             *       정각 이후에 열리는 세션(예: 02:00 미터 wake)에서 시 단위
             *       비교에 걸려 오늘 due가 통째로 소멸 -> 실측(11-20 로그):
             *       02:11:02 무장 알람이 02:00:04 재무장 시 사라져 mgmt 정기
             *       전송이 매일 0회. 스프레드는 uidHash^salt의 멱등 함수라
             *       판정용 사전 계산과 아래 반환용 계산이 항상 같은 값을 낸다.
             * 이후 날짜(checked>0)는 항상 윈도우 시작 시각이 due(기존 동작).
             * now >= 오늘 due이면 내일로 넘어감 - catch-up 억제는 유지. */
            if (checked > 0u)
            {
                dueTime.hour = windowStartHour;
                dueTime.minute = 0u;
                dueTime.second = 0u;
            }
            else
            {
                AppDateTime_t todayWin;
                uint32_t todaySpreadMs;
                uint32_t todayDay;
                AppDateTime_t todayNow;

                (void)memcpy(&todayWin, &dueTime, sizeof(AppDateTime_t));
                todayWin.hour = windowStartHour;
                todayWin.minute = 0u;
                todayWin.second = 0u;
                /* 판정용 오늘 due 사전 계산 (윈도우 시작 + 기기 고정 스프레드) */
                App_FsmScheduleAddMs(todayWin.year * 10000u + todayWin.month * 100u + todayWin.day,
                                     todayWin.hour * 3600000u,
                                     spreadMs,
                                     &todayDay, &todaySpreadMs);
                todayWin.year = (uint16_t)(todayDay / 10000u);
                todayWin.month = (uint8_t)((todayDay / 100u) % 100u);
                todayWin.day = (uint8_t)(todayDay % 100u);
                todayWin.hour = (uint8_t)((todaySpreadMs / 3600000u) % 24u);
                todayWin.minute = (uint8_t)((todaySpreadMs % 3600000u) / 60000u);
                todayWin.second = (uint8_t)((todaySpreadMs % 60000u) / 1000u);

                if (RTC_GetTime(&todayNow) != APP_STATUS_OK)
                {
                    return APP_STATUS_NOT_INITIALIZED;
                }
                /* now < 오늘 due: 아직 오늘 발화 전 -> 오늘 due 유효 (아래 반환 경로 사용)
                 * now >= 오늘 due: 오늘 기회 소진 -> 내일로 진행 (catch-up 억제 유지) */
                if (App_FsmScheduleIsDueOrPast(App_FsmMeterScheduleDateKey(&todayWin),
                                               App_FsmMeterScheduleMsOfDay(&todayWin),
                                               App_FsmMeterScheduleDateKey(&todayNow),
                                               App_FsmMeterScheduleMsOfDay(&todayNow)) == APP_TRUE)
                {
                    /* 오늘 due 지남 - 내일(다음 due날)로 이동 */
                    day = ((uint32_t)dueTime.year * 10000u) + ((uint32_t)dueTime.month * 100u) +
                          (uint32_t)dueTime.day;
                    day = App_FsmMgmtTxScheduleAddOneDay(day);
                    dueTime.year = (uint16_t)(day / 10000u);
                    dueTime.month = (uint8_t)((day / 100u) % 100u);
                    dueTime.day = (uint8_t)(day % 100u);
                    dueTime.hour = 0u;
                    dueTime.minute = 0u;
                    dueTime.second = 0u;
                    /* 아래 공통 다음-날 이동 대신 바로 다음 루프 체크로 넘어가지 않고
                     * 일관성을 위해 due 날짜만 갱신한 뒤 루프 재검사에 맡긴다 */
                    continue;
                }

                dueTime.hour = windowStartHour;
                dueTime.minute = 0u;
                dueTime.second = 0u;
            }
            /* [DEV-SPREAD] 기기 고정 오프셋 가산 (윈도우 내 분산) - 멱등이라
             * 위 판정용 사전 계산과 동일한 due가 완성된다 */
            App_FsmScheduleAddMs(dueTime.year * 10000u + dueTime.month * 100u + dueTime.day,
                                 dueTime.hour * 3600000u,
                                 spreadMs,
                                 &day, &spreadMs);
            dueTime.year = (uint16_t)(day / 10000u);
            dueTime.month = (uint8_t)((day / 100u) % 100u);
            dueTime.day = (uint8_t)(day % 100u);
            dueTime.hour = (uint8_t)((spreadMs / 3600000u) % 24u);
            dueTime.minute = (uint8_t)((spreadMs % 3600000u) / 60000u);
            dueTime.second = (uint8_t)((spreadMs % 60000u) / 1000u);
            *p_dueTime = dueTime;
            return APP_STATUS_OK;
        }

        /* 다음 날 00:00으로 이동 (월말/윤년 경계는 dateKey 산술로 처리) */
        day = ((uint32_t)dueTime.year * 10000u) + ((uint32_t)dueTime.month * 100u) +
              (uint32_t)dueTime.day;
        day = App_FsmMgmtTxScheduleAddOneDay(day);
        dueTime.year = (uint16_t)(day / 10000u);
        dueTime.month = (uint8_t)((day / 100u) % 100u);
        dueTime.day = (uint8_t)(day % 100u);
        dueTime.hour = 0u;
        dueTime.minute = 0u;
        dueTime.second = 0u;
    }

    return APP_STATUS_NOT_INITIALIZED;
}

/* 다음 QREP due - 공용 helper에 QREP 빌드 설정을 적용한 wrapper. */
AppStatus_t App_FsmGetNextQrepDueTime(AppDateTime_t *p_dueTime)
{
    return App_FsmCalcNextDayWindowDue(p_dueTime,
                                       (uint8_t)APP_QUALITY_REPORT_INTERVAL_DAYS,
                                       (uint8_t)APP_QUALITY_REPORT_DAY_PARITY,
                                       (uint8_t)APP_QUALITY_REPORT_WINDOW_START_HOUR,
                                       0x51524550u, /* "QREP" */
                                       APP_FSM_TX_DAY_WINDOW_SPREAD_MAX_MS);
}

/* [QREP-UNIFY] mgmt due도 QREP과 동일 알고리즘 - 무상태 즉석 계산.
 * 상태 캐시/스프레드/지터/재앵커 억제는 mgmt 스케줄에서 제거된다. */
AppStatus_t App_FsmGetNextMgmtDueTime(AppDateTime_t *p_dueTime)
{
    /* [MGMT-FIXED] mgmt도 QREP과 동일 무상태 계산 - 캐시/지터/재앵커 억제 없음 */
    return App_FsmCalcNextDayWindowDue(p_dueTime,
                                       (uint8_t)APP_MGMT_TX_INTERVAL_DAYS,
                                       (uint8_t)APP_MGMT_TX_DAY_PARITY,
                                       (uint8_t)APP_MGMT_TX_WINDOW_START_HOUR,
                                       0x4D475454u, /* "MGTT" */
                                       APP_FSM_TX_DAY_WINDOW_SPREAD_MAX_MS);
}

#if (APP_FSM_MGMT_WINDOW_DUE_ENABLE == APP_TRUE)
/* [MGMT-WINDOW-DUE 2026-11-26] "지금 mgmt 를 보내야 하는가" 를 창으로 판정한다(부작용 없음).
 *  App_FsmGetNextMgmtDueTime 은 항상 미래 시각만 돌려주므로(지난 회차 -> 내일) 그 값과
 *  now 를 비교하면 영원히 FALSE 다. 대신 아래 세 조건으로 판정한다.
 *   1) 지금이 윈도우(시작~종료 시) 안인가
 *   2) 오늘 날짜의 "윈도우 시작 + 기기 스프레드" 를 이미 지났는가
 *   3) 오늘 아직 발화하지 않았는가(dedupe)
 *  스프레드는 next-due 계산과 동일한 salt("MGTT")/식이므로 같은 시각이 나온다.
 *  소비(dedupe 갱신)는 실제로 스케줄에 반영하는 호출부에서 App_FsmMgmtTxScheduleMarkFired()
 *  로 수행한다 - 판정만 하고 버리는 경로에서 하루치를 태우지 않기 위함. */
static uint8_t App_FsmMgmtTxScheduleWindowDue(void)
{
    AppDateTime_t now;
    uint32_t nowDateKey;
    uint32_t winDueDateKey = 0u;
    uint32_t winDueMsOfDay = 0u;
    uint32_t spreadMaxSeconds;
    uint32_t spreadMs;

    if (RTC_GetTime(&now) != APP_STATUS_OK)
    {
        return APP_FALSE;
    }
    if (((uint32_t)now.hour < (uint32_t)APP_MGMT_TX_WINDOW_START_HOUR) ||
        ((uint32_t)now.hour >= (uint32_t)APP_MGMT_TX_WINDOW_END_HOUR))
    {
        return APP_FALSE;
    }
#if (APP_MGMT_TX_INTERVAL_DAYS >= 2u)
    if ((((uint32_t)now.day % 2u) != (uint32_t)APP_MGMT_TX_DAY_PARITY))
    {
        return APP_FALSE;
    }
#endif

    nowDateKey = App_FsmMeterScheduleDateKey(&now);
    if (g_appFsmMgmtTxLastFiredDateKey == nowDateKey)
    {
        return APP_FALSE; /* 오늘 이미 발화 */
    }

    spreadMaxSeconds = (uint32_t)(APP_FSM_TX_DAY_WINDOW_SPREAD_MAX_MS / 1000u);
    spreadMs = ((App_ClockGetDeviceUidHash() ^ 0x4D475454u) % (spreadMaxSeconds + 1u)) * 1000u;

    if (App_FsmScheduleAddMs(nowDateKey,
                             (uint32_t)APP_MGMT_TX_WINDOW_START_HOUR * 3600000u,
                             spreadMs,
                             &winDueDateKey,
                             &winDueMsOfDay) != APP_STATUS_OK)
    {
        return APP_FALSE;
    }

    /* 창에 진입했지만 아직 기기 스프레드 시각 전이면 아직 아니다 */
    return App_FsmScheduleIsDueOrPast(winDueDateKey, winDueMsOfDay,
                                      nowDateKey,
                                      App_FsmMeterScheduleMsOfDay(&now));
}

static void App_FsmMgmtTxScheduleMarkFired(void)
{
    AppDateTime_t now;

    if (RTC_GetTime(&now) == APP_STATUS_OK)
    {
        g_appFsmMgmtTxLastFiredDateKey = App_FsmMeterScheduleDateKey(&now);
    }
}
#endif /* (APP_FSM_MGMT_WINDOW_DUE_ENABLE == APP_TRUE) */

#if defined(APP_DEBUG_METER_PERIOD_MS) && \
    defined(APP_DEBUG_TX_PERIOD_MS) &&    \
    defined(APP_DEBUG_MGMT_TX_PERIOD_MS)
static AppStatus_t App_FsmTxScheduleAnchorFromNowCommon(AppFsmTxScheduleContext_t *p_schedule,
                                                        uint8_t periodHours,
                                                        uint32_t delayMs,
                                                        const char *p_tag)
{
    AppDateTime_t now;
    AppStatus_t status;
    uint32_t nowDateKey;
    uint32_t nowMsOfDay;

    APP_RETURN_IF_FALSE((p_schedule != NULL) && (p_tag != NULL), APP_STATUS_INVALID_PARAM);

    if (delayMs == 0u)
    {
        App_FsmTxScheduleDisableContext(p_schedule);
        return APP_STATUS_NOT_INITIALIZED;
    }

    status = RTC_GetTime(&now);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    nowDateKey = App_FsmMeterScheduleDateKey(&now);
    nowMsOfDay = App_FsmMeterScheduleMsOfDay(&now);

    p_schedule->initialized = APP_TRUE;
    p_schedule->enabled = APP_TRUE;
    p_schedule->periodHours = periodHours;
    p_schedule->rtcReadyLogged = APP_TRUE;
    p_schedule->offsetApplied = APP_TRUE;
    p_schedule->baseSlotOffsetMs = 0u;
    p_schedule->fixedOffsetMs = 0u;
    p_schedule->configuredSpreadMaxMs = 0u;
    p_schedule->currentJitterMs = 0u;
    p_schedule->lastDispatchedDateKey = 0u;
    p_schedule->lastDispatchedMsOfDay = 0u;

    status = App_FsmScheduleAddMs(nowDateKey,
                                  nowMsOfDay,
                                  delayMs,
                                  &p_schedule->nextDueDateKey,
                                  &p_schedule->nextDueMsOfDay);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    APP_LOGD("FSM", "%s debug boot-live re-anchor now=%lu %02lu:%02lu:%02lu -> next=%lu %02lu:%02lu:%02lu delayMs=%lu",
             p_tag,
             (unsigned long)nowDateKey,
             (unsigned long)now.hour,
             (unsigned long)now.minute,
             (unsigned long)now.second,
             (unsigned long)p_schedule->nextDueDateKey,
             (unsigned long)(p_schedule->nextDueMsOfDay / 3600000u),
             (unsigned long)((p_schedule->nextDueMsOfDay % 3600000u) / 60000u),
             (unsigned long)((p_schedule->nextDueMsOfDay % 60000u) / 1000u),
             (unsigned long)delayMs);

    return APP_STATUS_OK;
}

static AppStatus_t App_FsmAnchorRegularTxSchedulesFromBootLiveTx(void)
{
    AppStatus_t status;
    uint8_t servicePeriodHours;

    status = App_FsmTxScheduleLoadPeriod(&servicePeriodHours);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    status = App_FsmTxScheduleAnchorFromNowCommon(&g_appFsmTxSchedule,
                                                  servicePeriodHours,
                                                  APP_DEBUG_TX_PERIOD_MS,
                                                  "[ServiceTxSchedule]");
    APP_RETURN_IF_FALSE((status == APP_STATUS_OK) || (status == APP_STATUS_NOT_INITIALIZED), status);

    return APP_STATUS_OK;
}
#endif

static AppStatus_t App_FsmTxScheduleEnsureInitializedCommon(AppFsmTxScheduleContext_t *p_schedule,
                                                            uint8_t periodHours,
                                                            uint32_t spreadMaxMs,
                                                            uint32_t hashSalt,
                                                            uint32_t baseSlotOffsetMs,
                                                            const char *p_tag,
                                                            const char *p_disableReason,
                                                            uint32_t debugPeriodMs)
{
    AppDateTime_t now;
    AppStatus_t status;

    APP_RETURN_IF_FALSE((p_schedule != NULL) && (p_tag != NULL), APP_STATUS_INVALID_PARAM);

    if (IsUpdatedRTC() != APP_TRUE)
    {
        if (p_schedule->rtcReadyLogged != APP_FALSE)
        {
            APP_LOGW("FSM", "%s RTC invalid -> %s", p_tag, (p_disableReason != NULL) ? p_disableReason : "tx schedule disabled");
        }
        App_FsmTxScheduleDisableContext(p_schedule);
        return APP_STATUS_NOT_INITIALIZED;
    }

    if (periodHours == 0u)
    {
        if (p_schedule->enabled == APP_TRUE)
        {
            APP_LOGI("FSM", "%s disabled (period=0)", p_tag);
        }
        App_FsmTxScheduleDisableContext(p_schedule);
        return APP_STATUS_NOT_INITIALIZED;
    }

    status = RTC_GetTime(&now);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    APP_RETURN_IF_FALSE(periodHours > 0u, APP_STATUS_INVALID_PARAM);

    p_schedule->baseSlotOffsetMs = baseSlotOffsetMs;

    if ((p_schedule->offsetApplied != APP_TRUE) ||
        (p_schedule->configuredSpreadMaxMs != spreadMaxMs))
    {
        uint32_t spreadMaxSeconds = spreadMaxMs / 1000u;
        p_schedule->fixedOffsetMs =
            ((App_ClockGetDeviceUidHash() ^ hashSalt) % (spreadMaxSeconds + 1u)) * 1000u;
        p_schedule->configuredSpreadMaxMs = spreadMaxMs;
        p_schedule->offsetApplied = APP_TRUE;
    }

    if ((p_schedule->initialized == APP_TRUE) &&
        (p_schedule->enabled == APP_TRUE) &&
        (p_schedule->periodHours == periodHours) &&
        (p_schedule->configuredSpreadMaxMs == spreadMaxMs) &&
        (p_schedule->rtcReadyLogged == APP_TRUE))
    {
        return APP_STATUS_OK;
    }

    p_schedule->periodHours = periodHours;
    status = App_FsmTxSchedulePlanBootstrap(&now,
                                            p_schedule,
                                            debugPeriodMs,
                                            &p_schedule->nextDueDateKey,
                                            &p_schedule->nextDueMsOfDay,
                                            &p_schedule->currentJitterMs);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    p_schedule->initialized = APP_TRUE;
    p_schedule->enabled = APP_TRUE;

    /* [RTC-LOG 2026-12-07] 부팅 극초기(RTC 미확보)에는 now 가 기본시각(2026-01-01)이라
     * next due 가 의미 없는 값이다. 실측 12-04 18:46:55: RTC 확보 전 "period=1h
     * next=20260101 01:05:04" 가 NOTICE 로 찍혀 실제 스케줄(4h/22:53)과 달라 보였다.
     * RTC 가 확보된 뒤에만 1회 남기고, 그 전에는 DEBUG 로만 흘린다.
     * rtcReadyLogged 를 FALSE 로 두어 RTC 확보 후 재계획·재로그가 이루어진다(기본시각
     * 기준으로 잡힌 next due 를 실제 시각 기준으로 다시 계산하는 효과도 있다). */
    if (IsUpdatedRTC() == APP_TRUE)
    {
        p_schedule->rtcReadyLogged = APP_TRUE;
        APP_LOGI("FSM", "%s enabled period=%uh mode=period-offset next=%lu %02lu:%02lu:%02lu base_offset=%lu spread=%lu jitter=%lu",
                 p_tag,
                 (unsigned)p_schedule->periodHours,
                 (unsigned long)p_schedule->nextDueDateKey,
                 (unsigned long)(p_schedule->nextDueMsOfDay / 3600000u),
                 (unsigned long)((p_schedule->nextDueMsOfDay % 3600000u) / 60000u),
                 (unsigned long)((p_schedule->nextDueMsOfDay % 60000u) / 1000u),
                 (unsigned long)p_schedule->baseSlotOffsetMs,
                 (unsigned long)p_schedule->fixedOffsetMs,
                 (unsigned long)p_schedule->currentJitterMs);
    }
    else
    {
        p_schedule->rtcReadyLogged = APP_FALSE;
        APP_LOGD("FSM", "%s planned before RTC ready (next=%lu %02lu:%02lu:%02lu) - log suppressed",
                 p_tag,
                 (unsigned long)p_schedule->nextDueDateKey,
                 (unsigned long)(p_schedule->nextDueMsOfDay / 3600000u),
                 (unsigned long)((p_schedule->nextDueMsOfDay % 3600000u) / 60000u),
                 (unsigned long)((p_schedule->nextDueMsOfDay % 60000u) / 1000u));
    }

    return APP_STATUS_OK;
}

static AppStatus_t App_FsmTxScheduleEnsureInitialized(void)
{
    AppStatus_t status;
    uint8_t periodHours;

    status = App_FsmTxScheduleLoadPeriod(&periodHours);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
    /* [SPREAD-DL 2026-12-01] 서버 하향 0x52(6.7 분산 간격)로 설정된 값을 실제 스케줄에 반영한다.
     * 종전에는 옵션에서 이 값을 읽는 로더(App_FsmTxScheduleLoadSpreadMaxMs)가 어디서도
     * 호출되지 않아, 0x52 로 저장해도 전송 시각이 상수 600s 로 고정돼 있었다.
     * 옵션값 0(legacy)이면 App_MeterServerOptionsGetReportingSpreadMs 가 600s 폴백을
     * 돌려주므로 기본 동작은 종전과 동일하다. */
    {
        uint32_t spreadMaxMs = APP_FSM_TX_DEVICE_SPREAD_MAX_MS;

        if (App_FsmTxScheduleLoadSpreadMaxMs(&spreadMaxMs) != APP_STATUS_OK)
        {
            spreadMaxMs = APP_FSM_TX_DEVICE_SPREAD_MAX_MS;
        }

        status = App_FsmTxScheduleEnsureInitializedCommon(&g_appFsmTxSchedule,
                                                          periodHours,
                                                          spreadMaxMs,
                                                          0x53525643u,
                                                          APP_FSM_TX_SERVICE_SLOT_OFFSET_MS,
                                                          "[ServiceTxSchedule]",
                                                          "service tx schedule disabled",
#ifdef APP_DEBUG_TX_PERIOD_MS
                                                          APP_DEBUG_TX_PERIOD_MS
#else
                                                          App_FsmGetRuntimeServiceTxPeriodMs()
#endif
        );
    }
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    return APP_STATUS_OK;
}

static AppStatus_t App_FsmTxScheduleCheckDueCommon(AppFsmTxScheduleContext_t *p_schedule,
                                                   uint8_t *p_due,
                                                   const char *p_tag,
                                                   uint32_t debugPeriodMs)
{
    AppDateTime_t now;
    AppStatus_t status;
    uint32_t nowDateKey;
    uint32_t nowMsOfDay;

    APP_RETURN_IF_FALSE((p_schedule != NULL) && (p_due != NULL), APP_STATUS_INVALID_PARAM);
    *p_due = APP_FALSE;

    status = RTC_GetTime(&now);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    nowDateKey = App_FsmMeterScheduleDateKey(&now);
    nowMsOfDay = App_FsmMeterScheduleMsOfDay(&now);

    if ((nowDateKey < p_schedule->nextDueDateKey) ||
        ((nowDateKey == p_schedule->nextDueDateKey) &&
         (nowMsOfDay < p_schedule->nextDueMsOfDay)))
    {
        return APP_STATUS_OK;
    }

    if ((p_schedule->lastDispatchedDateKey == p_schedule->nextDueDateKey) &&
        (p_schedule->lastDispatchedMsOfDay == p_schedule->nextDueMsOfDay))
    {
        return APP_STATUS_OK;
    }

    *p_due = APP_TRUE;
    p_schedule->lastDispatchedDateKey = p_schedule->nextDueDateKey;
    p_schedule->lastDispatchedMsOfDay = p_schedule->nextDueMsOfDay;

    status = App_FsmTxScheduleAdvanceFromDue(p_schedule,
                                             p_schedule->lastDispatchedDateKey,
                                             p_schedule->lastDispatchedMsOfDay,
                                             debugPeriodMs,
                                             &p_schedule->nextDueDateKey,
                                             &p_schedule->nextDueMsOfDay,
                                             &p_schedule->currentJitterMs);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    APP_LOGD("FSM", "%s due %lu %02lu:%02lu:%02lu -> next=%lu %02lu:%02lu:%02lu period=%uh mode=period-offset",
             p_tag,
             (unsigned long)p_schedule->lastDispatchedDateKey,
             (unsigned long)(p_schedule->lastDispatchedMsOfDay / 3600000u),
             (unsigned long)((p_schedule->lastDispatchedMsOfDay % 3600000u) / 60000u),
             (unsigned long)((p_schedule->lastDispatchedMsOfDay % 60000u) / 1000u),
             (unsigned long)p_schedule->nextDueDateKey,
             (unsigned long)(p_schedule->nextDueMsOfDay / 3600000u),
             (unsigned long)((p_schedule->nextDueMsOfDay % 3600000u) / 60000u),
             (unsigned long)((p_schedule->nextDueMsOfDay % 60000u) / 1000u),
             (unsigned)p_schedule->periodHours);
    return APP_STATUS_OK;
}

#if (APP_COMM_PARAM_AUTOTUNE_ENABLE == APP_TRUE)
/* [OFFPEAK-ESCAPE 2026-12-04] 모드를 사용자가 on 으로 강제할 수 있게 되면서, 창을
 * 잘못 잡으면 송신이 무기한 밀릴 수 있다. 마지막 통과 시각을 기억해 24시간을 넘기면
 * 1회 강제 송신한다. */
static uint32_t s_offPeakPassDoy;
static uint32_t s_offPeakPassSec;

static uint32_t App_FsmOffPeakDayOfYear(const AppDateTime_t *p_now)
{
    static const uint16_t kMonthStart[12] = {0u, 31u, 59u, 90u, 120u, 151u, 181u, 212u, 243u, 273u, 304u, 334u};
    uint32_t m = ((p_now->month >= 1u) && (p_now->month <= 12u)) ? (uint32_t)p_now->month : 1u;
    uint32_t doy = (uint32_t)kMonthStart[m - 1u] + (uint32_t)p_now->day;

    if ((m > 2u) && ((p_now->year % 4u) == 0u) &&
        (((p_now->year % 100u) != 0u) || ((p_now->year % 400u) == 0u)))
    {
        doy += 1u;
    }
    return doy;
}

static void App_FsmOffPeakMarkPass(const AppDateTime_t *p_now)
{
    s_offPeakPassDoy = App_FsmOffPeakDayOfYear(p_now);
    s_offPeakPassSec = ((uint32_t)p_now->hour * 3600u) + ((uint32_t)p_now->minute * 60u) +
                       (uint32_t)p_now->second;
}

static uint8_t App_FsmOffPeakBlockedTooLong(const AppDateTime_t *p_now)
{
    uint32_t doy = App_FsmOffPeakDayOfYear(p_now);
    uint32_t sec = ((uint32_t)p_now->hour * 3600u) + ((uint32_t)p_now->minute * 60u) +
                   (uint32_t)p_now->second;
    uint32_t elapsed;

    if (s_offPeakPassDoy == 0u)
    {
        return APP_FALSE;
    }
    if (doy >= s_offPeakPassDoy)
    {
        elapsed = ((doy - s_offPeakPassDoy) * 86400u) + sec - s_offPeakPassSec;
    }
    else
    {
        elapsed = 0u; /* 연도 넘김 - 보수적으로 막지 않는다 */
    }
    return (elapsed >= (24u * 3600u)) ? APP_TRUE : APP_FALSE;
}

static uint8_t App_FsmTxScheduleApplyOffPeakOnlyGate(const char *p_tag)
{
    AppMeterServerFormatOptions_t opt;
    AppDateTime_t now;
    uint8_t wantOffPeak = APP_FALSE;

    if (App_CommShouldBypassOffPeakOnlyGate() == APP_TRUE)
    {
        APP_LOGN("FSM", "%s night-only gate bypassed (adaptive policy)",
                 (p_tag != NULL) ? p_tag : "[TxSchedule]");
        return APP_TRUE;
    }

    if (App_MeterServerOptionsLoad(&opt) == APP_STATUS_INVALID_PARAM)
    {
        return APP_TRUE;
    }
    if (RTC_GetTime(&now) != APP_STATUS_OK)
    {
        return APP_TRUE;
    }
    /* [OFFPEAK-AUTO 2026-12-04] auto 모드에서 EEPROM 실효값(offPeakOnly)은 마지막 세션의
     * 결과라 부팅 직후에는 낡았다. auto 면 알고리즘에 매번 직접 물어, stale TRUE 때문에
     * 창 밖 송신이 몇 시간씩 밀리는 일을 막는다. */
    wantOffPeak = (opt.offPeakMode == APP_OFFPEAK_MODE_AUTO)
                      ? App_CommWantsOffPeakOnly()
                      : opt.offPeakOnly;

    if (wantOffPeak != APP_TRUE)
    {
        App_FsmOffPeakMarkPass(&now);
        return APP_TRUE;
    }

    if ((now.hour >= opt.offPeakStartHour) && (now.hour < opt.offPeakEndHour))
    {
        App_FsmOffPeakMarkPass(&now);
        return APP_TRUE;
    }

    /* 창 밖에서 24시간 넘게 막혔으면 1회 강제 송신 */
    if (App_FsmOffPeakBlockedTooLong(&now) == APP_TRUE)
    {
        APP_LOGW("FSM", "%s night-only gate blocked >=24h -> force send once",
                 (p_tag != NULL) ? p_tag : "[TxSchedule]");
        App_FsmOffPeakMarkPass(&now);
        return APP_TRUE;
    }

    APP_LOGN("FSM", "%s night-only gate: hour=%u out of [%u,%u) -> pull-in next due",
             (p_tag != NULL) ? p_tag : "[TxSchedule]",
             (unsigned)now.hour, (unsigned)opt.offPeakStartHour, (unsigned)opt.offPeakEndHour);
    return APP_FALSE;
}

static AppStatus_t App_FsmTxScheduleRecomputeNextNightStart(uint32_t *p_dateKey, uint32_t *p_msOfDay)
{
    AppMeterServerFormatOptions_t opt;
    AppDateTime_t now;
    AppStatus_t status;
    uint32_t startSec;
    uint32_t endSec;
    uint32_t windowSec;
    uint32_t offsetSec;
    uint32_t targetSec;

    APP_RETURN_IF_FALSE((p_dateKey != NULL) && (p_msOfDay != NULL), APP_STATUS_INVALID_PARAM);

    status = App_MeterServerOptionsLoad(&opt);
    APP_RETURN_IF_FALSE(status != APP_STATUS_INVALID_PARAM, APP_STATUS_FATAL);

    if (opt.offPeakOnly != APP_TRUE)
    {
        return APP_STATUS_INVALID_PARAM; /* 비혼잡전용 꺼짐 -> 창 없음 */
    }

    startSec = (uint32_t)opt.offPeakStartHour * 3600u;
    endSec = (uint32_t)opt.offPeakEndHour * 3600u;
    if (endSec <= startSec)
    {
        endSec += 86400u; /* 자정 넘김 창(예: 23~02) */
    }
    windowSec = endSec - startSec;
    if (windowSec == 0u)
    {
        return APP_STATUS_INVALID_PARAM; /* 폭 0 창 -> 나눗셈 방지 */
    }

    status = RTC_GetTime(&now);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    /* 오늘의 야간 윈도우가 이미 끝났다면 다음날로 롤오버 */
    if ((uint32_t)now.hour >= opt.offPeakEndHour)
    {
        App_FsmMeterScheduleAddOneDay(&now);
    }

    /* [NIGHT-SPREAD] 창 시작 정각 고정 -> 창 내부 결정적 분산.
     * 같은 단말/같은 날짜는 항상 같은 시각, 단말끼리는 UID 해시로 갈린다. */
    offsetSec = (App_ClockGetDeviceUidHash() ^
                 (App_FsmMeterScheduleDateKey(&now) * 2654435761u)) %
                windowSec;
    targetSec = startSec + offsetSec;
    if (targetSec >= 86400u)
    {
        targetSec -= 86400u;
        App_FsmMeterScheduleAddOneDay(&now);
    }

    now.hour = (uint8_t)(targetSec / 3600u);
    now.minute = (uint8_t)((targetSec % 3600u) / 60u);
    now.second = (uint8_t)((targetSec % 3600u) % 60u);

    *p_dateKey = App_FsmMeterScheduleDateKey(&now);
    *p_msOfDay = App_FsmMeterScheduleMsOfDay(&now);

    return APP_STATUS_OK;
}
#endif

static AppStatus_t App_FsmTxScheduleCheckDue(uint8_t *p_due)
{
    AppStatus_t status;

    APP_RETURN_IF_FALSE(p_due != NULL, APP_STATUS_INVALID_PARAM);
    *p_due = APP_FALSE;

    status = App_FsmTxScheduleEnsureInitialized();
    if (status == APP_STATUS_NOT_INITIALIZED)
    {
        return APP_STATUS_OK;
    }
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    status = App_FsmTxScheduleCheckDueCommon(&g_appFsmTxSchedule,
                                             p_due,
                                             "[ServiceTxSchedule]",
#ifdef APP_DEBUG_TX_PERIOD_MS
                                             APP_DEBUG_TX_PERIOD_MS
#else
                                             App_FsmGetRuntimeServiceTxPeriodMs()
#endif
    );
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

#if (APP_COMM_PARAM_AUTOTUNE_ENABLE == APP_TRUE)
    if (*p_due == APP_TRUE)
    {
        *p_due = App_FsmTxScheduleApplyOffPeakOnlyGate("[ServiceTxSchedule]");

        if (*p_due == APP_FALSE)
        {
            uint32_t nightDateKey;
            uint32_t nightMsOfDay;

            if (App_FsmTxScheduleRecomputeNextNightStart(&nightDateKey, &nightMsOfDay) == APP_STATUS_OK)
            {
                APP_LOGN("FSM",
                         "[ServiceTxSchedule] night-only gate: pull-in next due %lu %02lu:%02lu -> %lu %02lu:%02lu",
                         (unsigned long)g_appFsmTxSchedule.nextDueDateKey,
                         (unsigned long)(g_appFsmTxSchedule.nextDueMsOfDay / 3600000u),
                         (unsigned long)((g_appFsmTxSchedule.nextDueMsOfDay % 3600000u) / 60000u),
                         (unsigned long)nightDateKey,
                         (unsigned long)(nightMsOfDay / 3600000u),
                         (unsigned long)((nightMsOfDay % 3600000u) / 60000u));

                g_appFsmTxSchedule.nextDueDateKey = nightDateKey;
                g_appFsmTxSchedule.nextDueMsOfDay = nightMsOfDay;
            }
        }
    }
#endif

    return APP_STATUS_OK;
}

static AppStatus_t App_FsmTxScheduleConsumeDueNowCommon(AppFsmTxScheduleContext_t *p_schedule,
                                                        uint8_t *p_consumed,
                                                        const char *p_tag,
                                                        uint32_t debugPeriodMs)
{
    AppDateTime_t now;
    AppStatus_t status;
    uint32_t nowDateKey;
    uint32_t nowMsOfDay;

    /* 1. Parameter Validation */
    APP_RETURN_IF_FALSE((p_schedule != NULL) && (p_consumed != NULL), APP_STATUS_INVALID_PARAM);
    *p_consumed = APP_FALSE;

    /* 2. Get Current Time */
    status = RTC_GetTime(&now);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    nowDateKey = App_FsmMeterScheduleDateKey(&now);
    nowMsOfDay = App_FsmMeterScheduleMsOfDay(&now);

    /* 3. Check if the current time has reached the scheduled due time */
    if ((nowDateKey < p_schedule->nextDueDateKey) ||
        ((nowDateKey == p_schedule->nextDueDateKey) &&
         (nowMsOfDay < p_schedule->nextDueMsOfDay)))
    {
        return APP_STATUS_MSGQ_EMPTY;
    }

    /* 4. Prevent duplicate dispatch for the same due time */
    if ((p_schedule->lastDispatchedDateKey == p_schedule->nextDueDateKey) &&
        (p_schedule->lastDispatchedMsOfDay == p_schedule->nextDueMsOfDay))
    {
        return APP_STATUS_OK;
    }

    /* 5. Mark as consumed and update dispatch history */
    *p_consumed = APP_TRUE;
    p_schedule->lastDispatchedDateKey = p_schedule->nextDueDateKey;
    p_schedule->lastDispatchedMsOfDay = p_schedule->nextDueMsOfDay;

    /* 6. Advance the schedule to the next period */
    status = App_FsmTxScheduleAdvanceFromDue(p_schedule,
                                             p_schedule->lastDispatchedDateKey,
                                             p_schedule->lastDispatchedMsOfDay,
                                             debugPeriodMs,
                                             &p_schedule->nextDueDateKey,
                                             &p_schedule->nextDueMsOfDay,
                                             &p_schedule->currentJitterMs);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    /* [신규] 6.5. night-only 게이트: 방금 계산된 next 시각이 야간 윈도우 밖이면
     * 01:00(offPeakStartHour) 시각으로 당겨온다.
     * App_FsmTxScheduleCheckDue()에서만 쓰이던 게이트를,
     * 실제 RTC-알람 소비 경로(ConsumeDueNow)에도 동일하게 적용한다. */
#if (APP_COMM_PARAM_AUTOTUNE_ENABLE == APP_TRUE)
    if (App_FsmTxScheduleApplyOffPeakOnlyGate(p_tag) == APP_FALSE)
    {
        uint32_t nightDateKey;
        uint32_t nightMsOfDay;

        if (App_FsmTxScheduleRecomputeNextNightStart(&nightDateKey, &nightMsOfDay) == APP_STATUS_OK)
        {
            APP_LOGD("FSM", "%s night-only gate: pull-in next due %lu %02lu:%02lu -> %lu %02lu:%02lu",
                     p_tag,
                     (unsigned long)p_schedule->nextDueDateKey,
                     (unsigned long)(p_schedule->nextDueMsOfDay / 3600000u),
                     (unsigned long)((p_schedule->nextDueMsOfDay % 3600000u) / 60000u),
                     (unsigned long)nightDateKey,
                     (unsigned long)(nightMsOfDay / 3600000u),
                     (unsigned long)((nightMsOfDay % 3600000u) / 60000u));

            p_schedule->nextDueDateKey = nightDateKey;
            p_schedule->nextDueMsOfDay = nightMsOfDay;
        }
    }
#endif

    /* 7. Log the consumption and the next scheduled time */
    APP_LOGD("FSM", "%s alarm consume %lu %02lu:%02lu:%02lu -> next=%lu %02lu:%02lu:%02lu period=%uh mode=period-offset",
             p_tag,
             (unsigned long)p_schedule->lastDispatchedDateKey,
             (unsigned long)(p_schedule->lastDispatchedMsOfDay / 3600000u),
             (unsigned long)((p_schedule->lastDispatchedMsOfDay % 3600000u) / 60000u),
             (unsigned long)((p_schedule->lastDispatchedMsOfDay % 60000u) / 1000u),
             (unsigned long)p_schedule->nextDueDateKey,
             (unsigned long)(p_schedule->nextDueMsOfDay / 3600000u),
             (unsigned long)((p_schedule->nextDueMsOfDay % 3600000u) / 60000u),
             (unsigned long)((p_schedule->nextDueMsOfDay % 60000u) / 1000u),
             (unsigned)p_schedule->periodHours);

    return APP_STATUS_OK;
}

static AppStatus_t App_FsmTxScheduleConsumeDueNow(uint8_t *p_consumed)
{
    AppStatus_t status;

    APP_RETURN_IF_FALSE(p_consumed != NULL, APP_STATUS_INVALID_PARAM);
    *p_consumed = APP_FALSE;

    status = App_FsmTxScheduleEnsureInitialized();
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    return App_FsmTxScheduleConsumeDueNowCommon(&g_appFsmTxSchedule,
                                                p_consumed,
                                                "[ServiceTxSchedule]",
#ifdef APP_DEBUG_TX_PERIOD_MS
                                                APP_DEBUG_TX_PERIOD_MS
#else
                                                App_FsmGetRuntimeServiceTxPeriodMs()
#endif
    );
}

static AppStatus_t App_FsmTxScheduleDelayHoursFromNowCommon(AppFsmTxScheduleContext_t *p_schedule,
                                                            uint32_t delayHours,
                                                            const char *p_tag)
{
    AppDateTime_t now;
    AppStatus_t status;
    uint32_t nowDateKey;
    uint32_t nowMsOfDay;
    uint32_t delayMs;

    APP_RETURN_IF_FALSE((p_schedule != NULL) && (delayHours > 0u), APP_STATUS_INVALID_PARAM);

    status = RTC_GetTime(&now);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    nowDateKey = App_FsmMeterScheduleDateKey(&now);
    nowMsOfDay = App_FsmMeterScheduleMsOfDay(&now);
    delayMs = delayHours * 3600000u;

    status = App_FsmScheduleAddMs(nowDateKey,
                                  nowMsOfDay,
                                  delayMs,
                                  &p_schedule->nextDueDateKey,
                                  &p_schedule->nextDueMsOfDay);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    p_schedule->currentJitterMs = 0u;
    p_schedule->lastDispatchedDateKey = 0u;
    p_schedule->lastDispatchedMsOfDay = 0u;

    APP_LOGD("FSM", "%s hold applied -> next tx delayed %luh to %lu %02lu:%02lu:%02lu",
             p_tag,
             (unsigned long)delayHours,
             (unsigned long)p_schedule->nextDueDateKey,
             (unsigned long)(p_schedule->nextDueMsOfDay / 3600000u),
             (unsigned long)((p_schedule->nextDueMsOfDay % 3600000u) / 60000u),
             (unsigned long)((p_schedule->nextDueMsOfDay % 60000u) / 1000u));

    return APP_STATUS_OK;
}

/* [FLEET-JITTER] 재시도 소진(네트워크 혼잡) 후 다음 due에 기기별 지터를
 * 더한다 - 고정 간격이면 혼잡 시 단말들이 동기화돼 같이 재시도한다(눈사태).
 * Uid 해시 기반 고정 지터(0~APP_POLICY_REPORT_SPREAD_MAX_SEC, 기본 600초)로 분산한다.
 * [SPREAD-600S] 서비스 최적화 가이드 §2 의 mod 600 예시에 맞춰 300 -> 600 확대. */
static void App_FsmTxScheduleApplyRetryJitter(void)
{
    uint32_t jitterMs;

    if ((g_appFsmTxSchedule.initialized != APP_TRUE) ||
        (g_appFsmTxSchedule.enabled != APP_TRUE))
    {
        return;
    }

    jitterMs = ((App_ClockGetDeviceUidHash() ^ 0x52545259u) %
                (uint32_t)APP_POLICY_REPORT_SPREAD_MAX_SEC) *
               1000u;
    if (jitterMs == 0u)
    {
        return;
    }

    (void)App_FsmScheduleAddMs(g_appFsmTxSchedule.nextDueDateKey,
                               g_appFsmTxSchedule.nextDueMsOfDay,
                               jitterMs,
                               &g_appFsmTxSchedule.nextDueDateKey,
                               &g_appFsmTxSchedule.nextDueMsOfDay);
    APP_LOGD("FSM", "[ServiceTxSchedule] retry jitter +%lu.%03lus -> due=%lu",
             (unsigned long)(jitterMs / 1000u), (unsigned long)(jitterMs % 1000u),
             (unsigned long)g_appFsmTxSchedule.nextDueDateKey);
}

static AppStatus_t App_FsmTxScheduleDelayHoursFromNow(uint32_t delayHours)
{
    AppStatus_t status;

    APP_RETURN_IF_FALSE(delayHours > 0u, APP_STATUS_INVALID_PARAM);
    status = App_FsmTxScheduleEnsureInitialized();
    if (status == APP_STATUS_NOT_INITIALIZED)
    {
        return APP_STATUS_OK;
    }
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    status = App_FsmTxScheduleDelayHoursFromNowCommon(&g_appFsmTxSchedule,
                                                      delayHours,
                                                      "[ServiceTxSchedule]");
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    /* [FLEET-JITTER] 재시도로 밀린 due에 기기별 지터 가산 (눈사태 분산) */
    App_FsmTxScheduleApplyRetryJitter();
    return APP_STATUS_OK;
}

static void App_FsmUsimHoldClear(void)
{
    (void)memset(&g_appFsmUsimHold, 0, sizeof(g_appFsmUsimHold));
}

/* [SUSPEND-HOLD] UsimHold 활성 여부 공개 조회 - 주기 검침 스킵 게이트용.
 * app_system.c 슬립 직전 AlarmA 재무장 차단과 app_fsm 미터 wake 경로에서 사용. */
uint8_t App_FsmUsimHoldIsActive(void)
{
    return (g_appFsmUsimHold.active == APP_TRUE) ? 1u : 0u;
}

/* [[TERMINATED-HOLD]] 해지 유심 무기한 hold 여부 공개 조회.
 * 슬립 경로가 AlarmB(전송 wake)를 아예 무장하지 않도록 하는 판단 근거. */
uint8_t App_FsmUsimHoldIsPermanent(void)
{
    return ((g_appFsmUsimHold.active == APP_TRUE) &&
            (g_appFsmUsimHold.permanent == APP_TRUE))
               ? 1u
               : 0u;
}

/* [[SUSPEND-HOLD]] hold 만료 시각 공개 조회 - 슬립 경로의 hold-aware AlarmB 무장용.
 * rtcValidMode 가 아닌 hold(RTC 무효)는 절대 시각이 없으므로 NOT_INITIALIZED 를
 * 반환하고, 호출자는 기존 무장 경로를 그대로 쓴다(동작 회귀 없음). */
AppStatus_t App_FsmUsimHoldGetDeadline(AppDateTime_t *p_dueTime)
{
    APP_RETURN_IF_FALSE(p_dueTime != NULL, APP_STATUS_INVALID_PARAM);

    if ((g_appFsmUsimHold.active != APP_TRUE) || (g_appFsmUsimHold.rtcValidMode != APP_TRUE))
    {
        return APP_STATUS_NOT_INITIALIZED;
    }

    return App_FsmScheduleComposeDateTime(g_appFsmUsimHold.holdUntilDateKey,
                                          g_appFsmUsimHold.holdUntilMsOfDay,
                                          p_dueTime);
}

/* [[HOLD-KEEPALIVE]] hold 중 다음 wake 시각 = min(now + keepalive, hold 만료).
 * 목적 2가지:
 *   ① 외부 워치독(TPL5010) DONE 피드 유지 - tIP(90분) 를 넘기지 않게 1시간마다 wake
 *   ② 마지막 hop 은 정확히 hold 만료에 맞춰 "48시간 후 재시도" 시점을 지킨다
 * 무기한(해지) hold 는 만료가 없으므로 NOT_INITIALIZED 를 반환하고, 호출자는
 * 주기 WUT 폴백 경로를 그대로 쓴다(그 wake 가 같은 목적으로 EWDT 를 먹인다). */
AppStatus_t App_FsmUsimHoldGetNextWake(AppDateTime_t *p_dueTime)
{
    AppDateTime_t now;
    uint32_t nowDateKey;
    uint32_t nowMsOfDay;
    uint32_t keepDateKey;
    uint32_t keepMsOfDay;

    APP_RETURN_IF_FALSE(p_dueTime != NULL, APP_STATUS_INVALID_PARAM);

    if ((g_appFsmUsimHold.active != APP_TRUE) || (g_appFsmUsimHold.rtcValidMode != APP_TRUE))
    {
        return APP_STATUS_NOT_INITIALIZED;
    }
    if (g_appFsmUsimHold.permanent == APP_TRUE)
    {
        return APP_STATUS_NOT_INITIALIZED;
    }

    if (RTC_GetTime(&now) != APP_STATUS_OK)
    {
        return APP_STATUS_NOT_INITIALIZED;
    }

    nowDateKey = App_FsmMeterScheduleDateKey(&now);
    nowMsOfDay = App_FsmMeterScheduleMsOfDay(&now);
    keepDateKey = nowDateKey;
    keepMsOfDay = nowMsOfDay;

    if (App_FsmScheduleAddMs(nowDateKey, nowMsOfDay,
                             (uint32_t)APP_FSM_USIM_HOLD_KEEPALIVE_MS,
                             &keepDateKey, &keepMsOfDay) != APP_STATUS_OK)
    {
        return APP_STATUS_NOT_INITIALIZED;
    }

    /* 만료가 keepalive 보다 이르거나 같으면 만료에 건다(마지막 hop). */
    if ((g_appFsmUsimHold.holdUntilDateKey < keepDateKey) ||
        ((g_appFsmUsimHold.holdUntilDateKey == keepDateKey) &&
         (g_appFsmUsimHold.holdUntilMsOfDay <= keepMsOfDay)))
    {
        return App_FsmScheduleComposeDateTime(g_appFsmUsimHold.holdUntilDateKey,
                                              g_appFsmUsimHold.holdUntilMsOfDay,
                                              p_dueTime);
    }

    return App_FsmScheduleComposeDateTime(keepDateKey, keepMsOfDay, p_dueTime);
}

/* [[TERMINATED-HOLD]] hold 상태 스냅샷(진단 전용, 동작 변경 없음).
 * notice 레벨이므로 제품 빌드(APP_LOG_STRIP_VERBOSE=TRUE)에서도 출력된다.
 *   boot             : 리셋 직후 상태(RAM 전용이므로 항상 inactive)
 *   hold-enter       : 정지(48h) hold 진입, deadline=set retry=scheduled
 *   terminated-enter : 해지 무기한 hold 진입, deadline=none retry=never
 *   expired          : 정지 hold 만료 -> 해제
 *   terminated-gate  : attach/send 차단 1회마다 */
static void App_FsmUsimHoldLogState(const char *p_tag)
{
    AppDateTime_t deadline;
    uint8_t hasDeadline = APP_FALSE;

    if (App_FsmUsimHoldGetDeadline(&deadline) == APP_STATUS_OK)
    {
        hasDeadline = APP_TRUE;
    }

    APP_LOGN("FSM",
             "[[UsimHold]] state tag=%s active=%u phase=%s permanent=%u rtcValid=%u deadline=%s retry=%s",
             (p_tag != NULL) ? p_tag : "-",
             (unsigned)g_appFsmUsimHold.active,
             (g_appFsmUsimHold.active == APP_TRUE)
                 ? App_Bc95AtGetNetPhaseString((AppBc95NetPhase_t)g_appFsmUsimHold.phase)
                 : "none",
             (unsigned)g_appFsmUsimHold.permanent,
             (unsigned)g_appFsmUsimHold.rtcValidMode,
             (hasDeadline == APP_TRUE) ? "set" : "none",
             (g_appFsmUsimHold.permanent == APP_TRUE)
                 ? "never"
                 : ((g_appFsmUsimHold.active == APP_TRUE) ? "scheduled" : "n/a"));
}

static AppStatus_t App_FsmUsimHoldActivate(uint8_t phase)
{
    AppStatus_t status;
    uint32_t holdHours;
    uint8_t hasHoldDeadline = APP_FALSE;

    if (phase == (uint8_t)APP_BC95_NET_PHASE_USIM_SUSPEND)
    {
        holdHours = APP_FSM_USIM_SUSPEND_HOLD_HOURS;
    }
    else if (phase == (uint8_t)APP_BC95_NET_PHASE_USIM_TERMINATED)
    {
        holdHours = APP_FSM_USIM_TERMINATED_HOLD_HOURS;
    }
    else
    {
        App_FsmUsimHoldClear();
        return APP_STATUS_OK;
    }

    App_FsmUsimHoldClear();
    g_appFsmUsimHold.active = APP_TRUE;
    g_appFsmUsimHold.phase = phase;

    /* [[TERMINATED-HOLD]] 해지 유심은 만료 시각을 만들지 않는다.
     * rtcValidMode 를 세우지 않으므로 App_FsmUsimHoldGetDeadline() 은
     * NOT_INITIALIZED 를 반환하고, 슬립 경로는 hold-expiry 무장도 하지 않는다.
     * 즉 "깨어나서 만료를 확인하는 wake" 자체를 만들지 않고 영구 차단한다. */
    if ((phase == (uint8_t)APP_BC95_NET_PHASE_USIM_TERMINATED) &&
        (APP_FSM_USIM_TERMINATED_HOLD_FOREVER == APP_TRUE))
    {
        g_appFsmUsimHold.permanent = APP_TRUE;
        g_appFsmUsimHold.rtcValidMode = APP_FALSE;

        {
            AppStatus_t disarmStatus = App_SystemRtcAlarmDisarm(RTC_ALARM_A, "[AlarmA(meter)]");
            if (disarmStatus != APP_STATUS_OK)
            {
                APP_LOGW("FSM", "[[UsimHold]] AlarmA disarm failed st=%ld -> keep armed (skip gate protects)", (long)disarmStatus);
            }
        }

        APP_LOGN("FSM", "[[UsimHold]] phase=%s timebase=%s emm=%u ceer=%s -> TERMINATED: hold indefinite (no retry until reset)",
                 App_Bc95AtGetNetPhaseString((AppBc95NetPhase_t)phase),
                 App_ClockTimeSrcToString((AppTimeSrc_t)g_timeSrc),
                 (unsigned)App_NbiotGetLastRejectCause(),
                 App_NbiotGetLastCeer());
        App_FsmUsimHoldLogState("terminated-enter");
        APP_LOGN("FSM", "[[UsimHold]] terminated-alarm A=disarm B=disarm-on-sleep (no expiry wake)");
        return APP_STATUS_OK;
    }

    /* [[TIMEBASE]] hold deadline은 "기준시각 유효"에서만 계산한다.
     * IsUpdatedRTC()는 RTC_ISR_INITS(달력 초기화 여부)일 뿐이라 default base에서도 참이다. */
    if (App_ClockIsTimeBaseSet() == APP_TRUE)
    {
        /* [TIMEBASE-TRACE] hold deadline 산출 직전 시각·출처 계측.
         * holdUntilMsOfDay 는 48h(정확히 2일) 가산 후 남는 msOfDay 이므로
         * 수학적으로 이 시점 RTC 의 msOfDay 와 같다(AddMs 가 2회 감산, 나머지 0).
         * 여기 값과 슬립 경로의 [SleepSchedule] now=... 가 어긋나면 시각 소스가
         * 둘이라는 뜻이다. 동작 변경 없음 - 진단 전용. */
        {
            AppDateTime_t holdNow;
            if (RTC_GetTime(&holdNow) == APP_STATUS_OK)
            {
                APP_LOGW("FSM", "[TIMEBASE] hold-calc now=%04u%02u-%02u %02u:%02u:%02u src=%s baseSet=%u osc=%s",
                         (unsigned int)holdNow.year, (unsigned int)holdNow.month, (unsigned int)holdNow.day,
                         (unsigned int)holdNow.hour, (unsigned int)holdNow.minute, (unsigned int)holdNow.second,
                         App_ClockTimeSrcToString((AppTimeSrc_t)g_timeSrc),
                         (unsigned int)g_timeBaseSet,
                         App_ClockRtcSourceToString(App_ClockGetActiveRtcSource()));
            }
        }

        status = App_FsmTxScheduleDelayHoursFromNow(holdHours);
        APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

        g_appFsmUsimHold.rtcValidMode = APP_TRUE;

        if (g_appFsmTxSchedule.enabled == APP_TRUE)
        {
            g_appFsmUsimHold.holdUntilDateKey = g_appFsmTxSchedule.nextDueDateKey;
            g_appFsmUsimHold.holdUntilMsOfDay = g_appFsmTxSchedule.nextDueMsOfDay;
            hasHoldDeadline = APP_TRUE;
        }

        if (hasHoldDeadline != APP_TRUE)
        {
            App_FsmUsimHoldClear();
            return APP_STATUS_OK;
        }

        /* [SUSPEND-HOLD] hold 기간 중 주기 미터 검침 wake(AlarmA)도 해제한다 -
         * 검침값이 전송 불가한 상태에서 매시 wake+계량기 통신은 전류 낭비.
         * hold 만료 후 스케줄 재계산 경로에서 AlarmA가 자동 재무장된다.
         * 해제 실패 시에도 hold 자체는 진행한다(알람은 남지만 스킵 게이트가 보호). */
        {
            AppStatus_t disarmStatus = App_SystemRtcAlarmDisarm(RTC_ALARM_A, "[AlarmA(meter)]");
            if (disarmStatus != APP_STATUS_OK)
            {
                APP_LOGW("FSM", "[[UsimHold]] AlarmA disarm failed st=%ld -> keep armed (skip gate protects)", (long)disarmStatus);
            }
        }

        /* [CEER-CAPTURE] hold 기간은 규격 고정값(정지 48h / 해지 168h)이다.
         * cause/ceer 는 APN 오설정 등 다른 사유로 같은 cause 가 온 경우를
         * 사후에 구분하기 위한 진단 필드일 뿐, 기간 산정에 쓰지 않는다. */
        APP_LOGW("FSM", "[[UsimHold]] phase=%s timebase=%s emm=%u ceer=%s -> disarm AlarmA, hold AlarmB(service/mgmt) %luh until %lu %02lu:%02lu:%02lu",
                 App_Bc95AtGetNetPhaseString((AppBc95NetPhase_t)phase),
                 App_ClockTimeSrcToString((AppTimeSrc_t)g_timeSrc),
                 (unsigned)App_NbiotGetLastRejectCause(),
                 App_NbiotGetLastCeer(),
                 (unsigned long)holdHours,
                 (unsigned long)g_appFsmUsimHold.holdUntilDateKey,
                 (unsigned long)(g_appFsmUsimHold.holdUntilMsOfDay / 3600000u),
                 (unsigned long)((g_appFsmUsimHold.holdUntilMsOfDay % 3600000u) / 60000u),
                 (unsigned long)((g_appFsmUsimHold.holdUntilMsOfDay % 60000u) / 1000u));
        App_FsmUsimHoldLogState("hold-enter");
        return APP_STATUS_OK;
    }

    /* [SUSPEND-HOLD] RTC 무효 시에도 기본 시각 세팅 경로가 항상 선행되므로
     * (부팅 시 App_SystemInit 직후 eRTC 복원 또는 APP_DEFAULT_RTC_* 세팅),
     * 구식 WUT 청크 재시도 스케줄링(요청 횟수로 hold 예산이 소진되는 이중
     * 소진 결함 원인)은 제거한다. RTC 무효 도달은 하드웨어 이상 케이스뿐 -
     * 이 경우 hold blocked만 유지하고, 주기 wake는 슬립 경로의 기존 WUT
     * 폴백(1h)이 담당한다. 재wake 주기 정밀도는 포기(정지 유심 실용 영향 없음). */
    APP_LOGW("FSM", "[[UsimHold]] phase=%s RTC invalid -> block meter/service/mgmt tx %luh (chunk retry removed, WUT fallback keeps periodic wake)",
             App_Bc95AtGetNetPhaseString((AppBc95NetPhase_t)phase),
             (unsigned long)holdHours);
    return APP_STATUS_OK;
}

static AppStatus_t App_FsmUsimHoldGateNbiotWake(uint8_t *p_blocked)
{
    AppStatus_t status;
    AppDateTime_t now;
    uint32_t nowDateKey;
    uint32_t nowMsOfDay;

    APP_RETURN_IF_FALSE(p_blocked != NULL, APP_STATUS_INVALID_PARAM);
    *p_blocked = APP_FALSE;

    /* [TERMINATED-HOLD] 부팅 후 첫 평가 1회: hold 컨텍스트가 RAM 전용임을 로그로 남긴다.
     * 리셋 후 이 줄이 active=0 permanent=0 이면 "리셋이 해지 hold 를 지웠다"는 증거다. */
    if (s_appFsmHoldBootSnapshotLogged != APP_TRUE)
    {
        s_appFsmHoldBootSnapshotLogged = APP_TRUE;
        App_FsmUsimHoldLogState("boot");
    }

    if (g_appFsmUsimHold.active != APP_TRUE)
    {
        return APP_STATUS_OK;
    }

    /* [TERMINATED-HOLD] 무기한 hold 는 만료 판정 없이 항상 차단한다.
     * 아래 RTC 무효 경로로 흘리면 "RTC invalid" 로그가 남아 원인을 오독하게 된다. */
    if (g_appFsmUsimHold.permanent == APP_TRUE)
    {
        *p_blocked = APP_TRUE;
        APP_LOGN("FSM", "[[UsimHold]] phase=%s permanent=%u -> block attach/send until reset (no retry)",
                 App_Bc95AtGetNetPhaseString((AppBc95NetPhase_t)g_appFsmUsimHold.phase),
                 (unsigned)g_appFsmUsimHold.permanent);
        App_FsmUsimHoldLogState("terminated-gate");
        return APP_STATUS_OK;
    }

    if (g_appFsmUsimHold.rtcValidMode == APP_TRUE)
    {
        if (App_ClockIsTimeBaseSet() != APP_TRUE)
        {
            *p_blocked = APP_TRUE;
            APP_LOGW("FSM", "[[UsimHold]] phase=%s hold active but RTC lost -> keep meter/tx blocked",
                     App_Bc95AtGetNetPhaseString((AppBc95NetPhase_t)g_appFsmUsimHold.phase));
            return APP_STATUS_OK;
        }

        status = RTC_GetTime(&now);
        APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

        nowDateKey = App_FsmMeterScheduleDateKey(&now);
        nowMsOfDay = App_FsmMeterScheduleMsOfDay(&now);
        if ((nowDateKey < g_appFsmUsimHold.holdUntilDateKey) ||
            ((nowDateKey == g_appFsmUsimHold.holdUntilDateKey) &&
             (nowMsOfDay < g_appFsmUsimHold.holdUntilMsOfDay)))
        {
            *p_blocked = APP_TRUE;
            APP_LOGN("FSM", "[[UsimHold]] phase=%s timebase=%s hold active -> skip attach/send until %lu %02lu:%02lu:%02lu",
                     App_Bc95AtGetNetPhaseString((AppBc95NetPhase_t)g_appFsmUsimHold.phase),
                     App_ClockTimeSrcToString((AppTimeSrc_t)g_timeSrc),
                     (unsigned long)g_appFsmUsimHold.holdUntilDateKey,
                     (unsigned long)(g_appFsmUsimHold.holdUntilMsOfDay / 3600000u),
                     (unsigned long)((g_appFsmUsimHold.holdUntilMsOfDay % 3600000u) / 60000u),
                     (unsigned long)((g_appFsmUsimHold.holdUntilMsOfDay % 60000u) / 1000u));
            return APP_STATUS_OK;
        }

        APP_LOGN("FSM", "[[UsimHold]] phase=%s hold expired -> allow retry",
                 App_Bc95AtGetNetPhaseString((AppBc95NetPhase_t)g_appFsmUsimHold.phase));
        App_FsmUsimHoldClear();
        App_FsmUsimHoldLogState("expired");
        return APP_STATUS_OK;
    }

    /* [SUSPEND-HOLD] 청크 재시도 경로 제거에 따라 RTC 무효 hold는 계속 blocked
     * 상태를 유지한다(기존 "RTC lost -> keep blocked"와 동일 처리). 주기 wake는
     * 슬립 경로의 WUT 폴백이 담당하며, 만료 판정은 다음 RTC 유효 부팅에서 수행. */
    APP_LOGN("FSM", "[[UsimHold]] phase=%s RTC invalid -> keep meter/tx blocked (no chunk retry)",
             App_Bc95AtGetNetPhaseString((AppBc95NetPhase_t)g_appFsmUsimHold.phase));
    *p_blocked = APP_TRUE;
    return APP_STATUS_OK;
}

static AppStatus_t App_FsmServiceDebugConsole(void)
{
    AppStatus_t status;

    App_FsmMarkComponent(APP_FSM_COMPONENT_DEBUG, APP_FSM_STATE_DEBUG_POLL, APP_FALSE, APP_FALSE, APP_STATUS_OK);
    status = App_DebugConsoleProcess();
    App_FsmMarkComponent(APP_FSM_COMPONENT_DEBUG, APP_FSM_STATE_DEBUG_POLL, APP_FALSE, APP_FALSE, status);
    return status;
}

static void App_FsmExecuteResetBoot(void)
{
    APP_LOGD("FSM", "executing reset boot-hold=%lu ms", (unsigned long)APP_FSM_BOOT_RESET_HOLD_MS);
    App_HwSetChargeBoot0(GPIO_PIN_SET);
    HAL_Delay(APP_FSM_BOOT_RESET_HOLD_MS);
    __disable_irq();
    NVIC_SystemReset();
    while (1)
    {
    }
}

#if 0 // optimize for del
static AppStatus_t App_FsmHandleFatalLowPower(const char *p_reason, AppStatus_t fatalStatus)
{
    AppStatus_t powerOffStatus;

    APP_LOGW("FSM", "[FatalLP] %s status=%d -> power off NB-IoT and request no-wake STOP",
             (p_reason != NULL) ? p_reason : "fatal",
             (int)fatalStatus);

    powerOffStatus = App_NBIoTCarrierPowerOffMandatory();
    if (powerOffStatus != APP_STATUS_OK)
    {
        APP_LOGW("FSM", "[FatalLP] mandatory power off failed status=%d -> direct power cut",
                 (int)powerOffStatus);
        (void)App_SystemSetNbiotPowered(APP_FALSE);
    }

    g_appFsmWakeCollectionPending = APP_FALSE;
    App_FsmMarkComponent(APP_FSM_COMPONENT_NBIOT,
                         APP_FSM_STATE_NBIOT_INIT,
                         APP_FALSE,
                         APP_FALSE,
                         fatalStatus);
    g_appFsmContext.summary.lowPowerRequested = APP_TRUE;
    App_FsmSetDecision(APP_FSM_DECISION_ALLOW_IDLE);

    APP_RETURN_IF_FALSE(App_SystemRequestLowPowerNoWake(APP_TRUE) == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    return APP_STATUS_OK;
}
#endif

static AppStatus_t App_FsmHandleWakeupLowPower(const char *p_reason, AppStatus_t fatalStatus)
{
    AppStatus_t powerOffStatus;
    AppStatus_t holdStatus;
    uint8_t stopNoWake = APP_FALSE;
    const AppNbiotCarrierContext_t *pCarrierContext = App_NBIoTCarrierGetContext();

    APP_LOGW("FSM", "[WakeupLP] %s status=%d -> power off NB-IoT and request wakeup STOP",
             (p_reason != NULL) ? p_reason : "fatal",
             (int)fatalStatus);

    powerOffStatus = App_NBIoTCarrierPowerOffMandatory();
    if (powerOffStatus != APP_STATUS_OK)
    {
        APP_LOGW("FSM", "[WakeupLP] mandatory power off failed status=%d -> direct power cut",
                 (int)powerOffStatus);
        (void)App_SystemSetNbiotPowered(APP_FALSE);
    }

    if (pCarrierContext != NULL)
    {
        holdStatus = App_FsmUsimHoldActivate((uint8_t)pCarrierContext->lastNetStatus.phase);
        APP_RETURN_IF_FALSE(holdStatus == APP_STATUS_OK, holdStatus);
    }

    g_appFsmWakeCollectionPending = APP_FALSE;
    App_FsmMarkComponent(APP_FSM_COMPONENT_NBIOT,
                         APP_FSM_STATE_NBIOT_INIT,
                         APP_FALSE,
                         APP_FALSE,
                         fatalStatus);
    g_appFsmContext.summary.lowPowerRequested = APP_TRUE;
    App_FsmSetDecision(APP_FSM_DECISION_ALLOW_IDLE);

    APP_RETURN_IF_FALSE(App_SystemRequestLowPowerNoWake(stopNoWake) == APP_STATUS_OK, APP_STATUS_INIT_FAILED);
    return APP_STATUS_OK;
}

static AppStatus_t App_FsmExecuteState(uint8_t currentState, uint32_t commandParam0)
{
    AppFsmComponentContext_t *p_component;

    APP_RETURN_IF_FALSE(App_FsmIsValidState(currentState) == APP_TRUE, APP_STATUS_INVALID_PARAM);

    APP_LOGD("FSM", "executing state:%s, commandParam:%d", App_FsmGetStateName(currentState), commandParam0);

    g_appFsmContext.summary.currentState = currentState;
    g_appFsmContext.summary.lastStateTickMs = HAL_GetTick();
    g_appFsmContext.summary.lastLoopDispatchCount = 1u;
    g_appFsmContext.summary.lowPowerRequested = APP_FALSE;
    APP_RETURN_IF_FALSE(App_SystemRequestLowPower(APP_FALSE) == APP_STATUS_OK, APP_STATUS_INIT_FAILED);

    switch (currentState)
    {
    case APP_FSM_STATE_BOOT:
        App_FsmMarkComponent(APP_FSM_COMPONENT_DEBUG, APP_FSM_STATE_DEBUG_POLL, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmMarkComponent(APP_FSM_COMPONENT_HOUSEKEEPING, APP_FSM_STATE_HOUSEKEEPING_INIT, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmMarkComponent(APP_FSM_COMPONENT_POWER, APP_FSM_STATE_POWER_INIT, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmMarkComponent(APP_FSM_COMPONENT_METER, APP_FSM_STATE_METER_INIT, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmMarkComponent(APP_FSM_COMPONENT_NFC, APP_FSM_STATE_NFC_INIT, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmMarkComponent(APP_FSM_COMPONENT_AUX, APP_FSM_STATE_AUX_INIT, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmMarkComponent(APP_FSM_COMPONENT_NBIOT, APP_FSM_STATE_NBIOT_INIT, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmMarkComponent(APP_FSM_COMPONENT_SERVER, APP_FSM_STATE_SERVER_INIT, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmMarkComponent(APP_FSM_COMPONENT_RTC, APP_FSM_STATE_RTC_INIT, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmMarkComponent(APP_FSM_COMPONENT_LPTIM, APP_FSM_STATE_LPTIM_INIT, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmMarkComponent(APP_FSM_COMPONENT_WATCHDOG, APP_FSM_STATE_WATCHDOG_INIT, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmMarkComponent(APP_FSM_COMPONENT_STORAGE, APP_FSM_STATE_STORAGE_INIT, APP_FALSE, APP_FALSE, APP_STATUS_OK);

        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_DEBUG_POLL, APP_FALSE, APP_FALSE) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_HOUSEKEEPING_INIT, APP_FALSE, APP_FALSE) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_POWER_INIT, APP_FALSE, APP_FALSE) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_METER_INIT, APP_FALSE, APP_FALSE) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_NFC_INIT, APP_FALSE, APP_FALSE) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_AUX_INIT, APP_FALSE, APP_FALSE) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_NBIOT_INIT, APP_FALSE, APP_FALSE) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_SERVER_INIT, APP_FALSE, APP_FALSE) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_RTC_INIT, APP_FALSE, APP_FALSE) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_LPTIM_INIT, APP_FALSE, APP_FALSE) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_WATCHDOG_INIT, APP_TRUE, APP_FALSE) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_STORAGE_INIT, APP_FALSE, APP_FALSE) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);

        App_FsmSetDecision(APP_FSM_DECISION_BOOT);
        break;

    case APP_FSM_STATE_DEBUG_POLL:
        APP_RETURN_IF_FALSE(App_FsmServiceDebugConsole() == APP_STATUS_OK, APP_STATUS_UART_RX_FAILED);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_HOUSEKEEPING_INIT:
        App_FsmMarkComponent(APP_FSM_COMPONENT_HOUSEKEEPING, APP_FSM_STATE_HOUSEKEEPING_SNAPSHOT, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_HOUSEKEEPING_SNAPSHOT:
        /* pseudo code*/
        /*
            do something;
            APP_RETURN_IF_FALSE(App_HouseKeepingSnapshot() == APP_STATUS_OK, APP_STATUS_FATAL);
        */
        App_FsmMarkComponent(APP_FSM_COMPONENT_HOUSEKEEPING, APP_FSM_STATE_HOUSEKEEPING_ROTATE, APP_TRUE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_HOUSEKEEPING_ROTATE:
        // Clear eventPending
        App_FsmMarkComponent(APP_FSM_COMPONENT_HOUSEKEEPING, APP_FSM_STATE_HOUSEKEEPING_SNAPSHOT, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_POWER_INIT:
        /* pseudo code*/
        /*
            do something;
            APP_RETURN_IF_FALSE(App_PowerInit() == APP_STATUS_OK, APP_STATUS_FATAL);
        */
        App_FsmMarkComponent(APP_FSM_COMPONENT_POWER, APP_FSM_STATE_POWER_WAIT_REQUEST, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_POWER_WAIT_REQUEST:
        if (commandParam0 == (uint32_t)APP_FSM_CONTROL_RESET_BOOT)
        {
            App_FsmExecuteResetBoot();
        }
        App_FsmMarkComponent(APP_FSM_COMPONENT_POWER, APP_FSM_STATE_POWER_WAIT_REQUEST, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_METER_INIT:
        App_MeterInit();

        App_FsmMarkComponent(APP_FSM_COMPONENT_METER, APP_FSM_STATE_METER_WAIT_TRIGGER, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_METER_WAIT_TRIGGER:
        p_component = App_FsmGetComponentMutable(APP_FSM_COMPONENT_METER);
        if ((p_component != NULL) && (p_component->eventPending == APP_TRUE))
        {
            APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_METER_SEND_REQUEST, APP_TRUE, 0u) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
            App_FsmMarkComponent(APP_FSM_COMPONENT_METER, APP_FSM_STATE_METER_SEND_REQUEST, APP_TRUE, APP_FALSE, APP_STATUS_OK);
        }
        else
        {
            App_FsmMarkComponent(APP_FSM_COMPONENT_METER, APP_FSM_STATE_METER_SEND_REQUEST, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        }
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_METER_SEND_REQUEST:
        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_METER_PARSE_REPLY, APP_TRUE, 0u) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
        App_FsmMarkComponent(APP_FSM_COMPONENT_METER, APP_FSM_STATE_METER_PARSE_REPLY, APP_TRUE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_METER_PARSE_REPLY:
    {
        AppStatus_t meterStatus;
        AppStatus_t periodicSelfTestStatus = APP_STATUS_OK;
#if (APP_SELFDIAG_PERIODIC_ON_METER_WAKE_ENABLE == APP_TRUE)
        static uint32_t s_selfDiagLastRunDateKey = 0u;
        AppDateTime_t selfDiagNow;
        uint32_t selfDiagCurrentDateKey;
        uint8_t selfDiagForceEveryWake;
#endif

        meterStatus = App_FsmMeterProbeAndStore();
        if (meterStatus != APP_STATUS_OK)
        {
            APP_LOGW("FSM", "[MeterWake] scheduled meter probe failed status=%ld", (long)meterStatus);
        }

#if (APP_SELFDIAG_PERIODIC_ON_METER_WAKE_ENABLE == APP_TRUE)
        /* [EPC TEST3] 자가진단 고장 재현 시험 중에는 하루 1회 제한을 우회하여
           매 웨이크업마다 즉시 결과를 확인할 수 있도록 한다. */
#if (APP_EPC_TEST_MODE_ENABLE == APP_TRUE) && (APP_EPC_ACTIVE_TEST_ID == 3u)
        selfDiagForceEveryWake = APP_TRUE;
#else
        selfDiagForceEveryWake = APP_FALSE;
#endif

        if ((selfDiagForceEveryWake == APP_TRUE) || (RTC_GetTime(&selfDiagNow) != APP_STATUS_OK))
        {
            if (selfDiagForceEveryWake == APP_TRUE)
            {
                APP_LOGN("FSM", "[MeterWake] periodic self-test forced every wake (TEST3 mode)");
            }
            else
            {
                APP_LOGW("FSM", "[MeterWake] RTC_GetTime failed, forcing periodic self-test as fallback");
            }

            periodicSelfTestStatus = App_SelfTestRunPeriodicMeterWakeSequence(meterStatus);
            if (periodicSelfTestStatus != APP_STATUS_OK)
            {
                APP_LOGW("FSM", "[MeterWake] periodic self-test reported fault(s) status=%ld",
                         (long)periodicSelfTestStatus);
            }
        }
        else
        {
            selfDiagCurrentDateKey = ((uint32_t)selfDiagNow.year * 10000u) + ((uint32_t)selfDiagNow.month * 100u) + (uint32_t)selfDiagNow.day;

            if (selfDiagCurrentDateKey != s_selfDiagLastRunDateKey)
            {
                s_selfDiagLastRunDateKey = selfDiagCurrentDateKey;

                periodicSelfTestStatus = App_SelfTestRunPeriodicMeterWakeSequence(meterStatus);
                if (periodicSelfTestStatus != APP_STATUS_OK)
                {
                    APP_LOGW("FSM", "[MeterWake] periodic self-test reported fault(s) status=%ld",
                             (long)periodicSelfTestStatus);
                }
            }
            else
            {
                APP_LOGN("FSM", "[MeterWake] periodic self-test skipped (already run today, dateKey=%lu)",
                         (unsigned long)selfDiagCurrentDateKey);
            }
        }
#else
        (void)periodicSelfTestStatus; /* self-diag 상시 모니터링 비활성화 빌드에서 미사용 경고 방지 */
#endif

        g_appFsmRtcMeterWakePending = APP_FALSE;
        App_FsmMarkComponent(APP_FSM_COMPONENT_METER,
                             APP_FSM_STATE_METER_INIT,
                             APP_FALSE,
                             APP_FALSE,
                             meterStatus);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
#if (APP_FSM_TX_AFTER_METER_ENABLE == APP_TRUE)
        /* [TX-AFTER-METER 2026-11-26] 충돌 wake 예약: 검침 결과(성공/실패)와 무관하게
         * 전송 경로로 이어간다. 검침 실패가 통신까지 막지 않게 하기 위함이며, 실패 시에도
         * 저장된 이전 레코드로 전송을 계속하는 기존 정책을 그대로 쓴다. */
        if (g_appFsmTxAfterMeterPending == APP_TRUE)
        {
            g_appFsmTxAfterMeterPending = APP_FALSE;
            APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_NBIOT_DECIDE_WAKE, APP_TRUE, 0u) == APP_STATUS_OK,
                                APP_STATUS_MSGQ_FULL);
            App_FsmMarkComponent(APP_FSM_COMPONENT_NBIOT, APP_FSM_STATE_NBIOT_DECIDE_WAKE, APP_TRUE, APP_FALSE, APP_STATUS_OK);
            APP_LOGN("FSM", "[AlarmCollision] meter done (st=%ld) -> continue tx path in same wake",
                     (long)meterStatus);
        }
#endif
        break;
    }

    case APP_FSM_STATE_NFC_INIT:
        App_SystemPrepareNfcStandbyForStop();

        App_FsmMarkComponent(APP_FSM_COMPONENT_NFC, APP_FSM_STATE_NFC_WAIT_EVENT, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_NFC_WAIT_EVENT:
        p_component = App_FsmGetComponentMutable(APP_FSM_COMPONENT_NFC);

        APP_LOGN("FSM", "[Nfc] wait irq=%u wake=%s comp_evt=%u",
                 (unsigned int)g_nfcIrqPending,
                 App_FsmNfcGetWakeEventName(g_nfcWakeEvent),
                 (unsigned int)((p_component != NULL) ? p_component->eventPending : 0u));

        if (g_nfcIrqPending == APP_TRUE)
        {
            APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_NFC_EXCHANGE, APP_TRUE, 0u) == APP_STATUS_OK,
                                APP_STATUS_MSGQ_FULL);
            App_FsmMarkComponent(APP_FSM_COMPONENT_NFC,
                                 APP_FSM_STATE_NFC_EXCHANGE,
                                 APP_TRUE,
                                 APP_FALSE,
                                 APP_STATUS_OK);

            APP_LOGD("FSM", "trace nfc exchange queued irq=%u wake=%s",
                     (unsigned int)g_nfcIrqPending,
                     App_FsmNfcGetWakeEventName(g_nfcWakeEvent));
        }
        else
        {
            if ((p_component != NULL) && (p_component->eventPending == APP_TRUE))
            {
                APP_LOGD("FSM", "trace nfc defer exchange: component evt only irq=%u wake=%s",
                         (unsigned int)g_nfcIrqPending,
                         App_FsmNfcGetWakeEventName(g_nfcWakeEvent));
            }

            (void)App_NfcSeoulServiceTestMode();
            App_FsmMarkComponent(APP_FSM_COMPONENT_NFC,
                                 APP_FSM_STATE_NFC_WAIT_EVENT,
                                 APP_FALSE,
                                 APP_FALSE,
                                 APP_STATUS_OK);
        }

        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_NFC_EXCHANGE:
        APP_RETURN_IF_FALSE(App_FsmNfcProcessWakeEvent() == APP_STATUS_OK, APP_STATUS_FATAL);
        // Clear eventPending
        App_FsmMarkComponent(APP_FSM_COMPONENT_NFC, APP_FSM_STATE_NFC_WAIT_EVENT, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_NFC_RELEASE:
        App_FsmMarkComponent(APP_FSM_COMPONENT_NFC, APP_FSM_STATE_NFC_RELEASE, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);

    case APP_FSM_STATE_AUX_INIT:
        if (SHT40_Init(APP_I2C_AUX_HANDLE) != HAL_OK)
        {
            APP_LOGD("AUX", "SHT3 fail!");
        }
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_AUX_TRIGGER_MEASURE:
        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_AUX_READ_RESULT, 0u, 0u) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_AUX_READ_RESULT:
        /* pseudo code*/
        /*
            do something;
            APP_RETURN_IF_FALSE(App_AuxReadResult() == APP_STATUS_OK, APP_STATUS_FAIL);
        */
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_NBIOT_INIT:
        /* pseudo code*/
        /*
            do something;
            APP_RETURN_IF_FALSE(App_NbiotInit() == APP_STATUS_OK, APP_STATUS_FATAL);
        */
        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_NBIOT_DECIDE_WAKE, APP_TRUE, 0u) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
        App_FsmMarkComponent(APP_FSM_COMPONENT_NBIOT, APP_FSM_STATE_NBIOT_DECIDE_WAKE, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_NBIOT_DECIDE_WAKE:
    {
        uint8_t serviceDue = APP_FALSE;
        uint8_t mgmtDue = APP_FALSE;
        uint8_t holdBlocked = APP_FALSE;

        APP_RETURN_IF_FALSE(App_FsmUsimHoldGateNbiotWake(&holdBlocked) == APP_STATUS_OK, APP_STATUS_FATAL);
        if (holdBlocked == APP_TRUE)
        {
            g_appFsmWakeCollectionPending = APP_FALSE;
            g_appFsmTxAfterMeterPending = APP_FALSE;
            g_appFsmRtcTxWakePending = APP_FALSE;
            g_appFsmRtcServiceTxWakePending = APP_FALSE;
            g_appFsmRtcMgmtTxWakePending = APP_FALSE;
            App_FsmMarkComponent(APP_FSM_COMPONENT_NBIOT, APP_FSM_STATE_NBIOT_INIT, APP_FALSE, APP_FALSE, APP_STATUS_OK);
            App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
            break;
        }

#if (APP_STORAGE_MODE_ENABLE == APP_TRUE)
        /* [STORAGE-MODE 0164] 창고(출하 대기) 모드면 라디오 세션 전체를 억제한다. */
        if (App_FsmStorageModeGateNbiotWake() == APP_TRUE)
        {
            g_appFsmWakeCollectionPending = APP_FALSE;
            g_appFsmTxAfterMeterPending = APP_FALSE;
            g_appFsmRtcTxWakePending = APP_FALSE;
            g_appFsmRtcServiceTxWakePending = APP_FALSE;
            g_appFsmRtcMgmtTxWakePending = APP_FALSE;
            App_FsmMarkComponent(APP_FSM_COMPONENT_NBIOT, APP_FSM_STATE_NBIOT_INIT, APP_FALSE, APP_FALSE, APP_STATUS_OK);
            App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
            break;
        }
#endif /* APP_STORAGE_MODE_ENABLE */

        /* [METER-PROBE-FRONT] 부팅 1차 계량기 실측을 라디오 세션 앞에서 수행한다.
         * 이 지점은 EEPROM/RTC 초기화가 끝나고 모듈 전원이 아직 들어가지 않은 상태다.
         * 결과는 s_appFsmBootLiveRecord 에 캐시되어 뒤쪽 [BootLiveTx] 가 재사용한다.
         * USIM hold 로 이번 wake 가 막힌 경우(위 분기)에는 실측하지 않는다. */
        if (g_appFsmFirstAttachCycleDone != APP_TRUE)
        {
            APP_LOGN("FSM", "[MeterProbeFront] boot meter probe before NBIOT attach");
            (void)App_FsmBootMeterProbeOnce("[MeterProbeFront]");
        }

        /* [ALARM-PRIORITY 2026-11-10] NFC 태깅 연속 웨이크 중에도 만료된
         * service/mgmt 스케줄을 즉시 발화한다(알람 우선).
         * 실측(11-09 17:04~20:03): NFC_ED 14초 루프 ~100분 동안 AlarmB(tx) 발화가
         * 무효화되어 due(18:11:47)가 1h53m 지연되었다(데이터 배출은 mgmt 정기 due가 담당).
         * 기존은 g_appFsmFirstAttachCycleDone == APP_TRUE 일 때만 CheckDue를
         * 호출했으므로 첫 사이클 미완료 구간에서 만료가 봉인됐다.
         * CheckDue는 항상 수행하고, due가 없을 때만 first-attach 게이트를
         * 적용한다(스킵 로그에 사유를 남겨 재발 시 즉시 식별). */
        if (g_appFsmRtcTxWakePending != APP_TRUE)
        {
            APP_RETURN_IF_FALSE(App_FsmTxScheduleCheckDue(&serviceDue) == APP_STATUS_OK, APP_STATUS_FATAL);
            {
                /* [MGMT-FIXED] 무상태 mgmt due 판정 - 캐시 CheckDue 대체 */
                AppDateTime_t mgmtDueTime;
                AppDateTime_t mgmtNow;
                AppStatus_t mgmtSt = App_FsmGetNextMgmtDueTime(&mgmtDueTime);
                APP_RETURN_IF_FALSE((mgmtSt == APP_STATUS_OK) || (mgmtSt == APP_STATUS_NOT_INITIALIZED), mgmtSt);
                if ((mgmtSt == APP_STATUS_OK) && (RTC_GetTime(&mgmtNow) == APP_STATUS_OK))
                {
                    if (App_FsmScheduleIsDueOrPast(App_FsmMeterScheduleDateKey(&mgmtDueTime),
                                                   App_FsmMeterScheduleMsOfDay(&mgmtDueTime),
                                                   App_FsmMeterScheduleDateKey(&mgmtNow),
                                                   App_FsmMeterScheduleMsOfDay(&mgmtNow)) == APP_TRUE)
                    {
                        mgmtDue = APP_TRUE;
                    }
                }
            }

#if (APP_FSM_MGMT_WINDOW_DUE_ENABLE == APP_TRUE)
            /* [MGMT-WINDOW-DUE 2026-11-26] AlarmB 를 거치지 않는 wake(NFC 등)도 창 안이면
             * mgmt 를 태운다. 라우팅에서 이미 소비된 날은 dedupe 로 여기서 걸러진다. */
            if ((mgmtDue != APP_TRUE) && (App_FsmMgmtTxScheduleWindowDue() == APP_TRUE))
            {
                mgmtDue = APP_TRUE;
                /* [MGMT-CONSUME-ON-SUCCESS] 소비는 전송 성공 후로 미룬다. */
                g_appFsmMgmtTxFirePending = APP_TRUE;
                APP_LOGN("FSM", "[MgmtTxSchedule] due by window (%u~%u h, once per day) -> consume deferred until tx OK",
                         (unsigned)APP_MGMT_TX_WINDOW_START_HOUR,
                         (unsigned)APP_MGMT_TX_WINDOW_END_HOUR);
            }
#endif

            if (g_appFsmMgmtTxCarryPendingAfterAbort == APP_TRUE)
            {
                mgmtDue = APP_TRUE;
                g_appFsmMgmtTxCarryPendingAfterAbort = APP_FALSE;
                g_appFsmMgmtTxFirePending = APP_TRUE; /* [MGMT-CONSUME-ON-SUCCESS] */
                APP_LOGW("FSM", "[MgmtTxSchedule] revive skipped mgmt once on next wake after high-cost abort");
            }

            if ((serviceDue != APP_TRUE) && (mgmtDue != APP_TRUE))
            {
                /* [ALARM-PRIORITY v2 2026-11-10] 부팅 첫 사이클(first-attach)이
                 * 끝나기 전에는 due가 없어도 NBIOT_POWER_ON으로 진행해야 한다.
                 * v1의 무조건 break가 부팅 attach 사이클을 씹는 회귀(실측 11-10
                 * 부팅 로그: BootRoutine 큐잉 후 skip -> STOP, attach 0회).
                 * first-attach 미완료 시에는 원래 동작대로 fall-through 한다. */
                if (g_appFsmFirstAttachCycleDone == APP_TRUE)
                {
                    g_appFsmWakeCollectionPending = APP_FALSE;
                    App_FsmMarkComponent(APP_FSM_COMPONENT_NBIOT, APP_FSM_STATE_NBIOT_INIT, APP_FALSE, APP_FALSE, APP_STATUS_OK);
                    App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
                    {
                        AppDateTime_t svcDue;
                        AppDateTime_t txDue;
                        uint8_t svcOk = (App_FsmGetNextTxDueTime(&svcDue) == APP_STATUS_OK) ? APP_TRUE : APP_FALSE;
                        uint8_t txOk = (App_FsmGetNextMgmtDueTime(&txDue) == APP_STATUS_OK) ? APP_TRUE : APP_FALSE;
                        APP_LOGN("FSM",
                                 "[TxSchedule] skip attach/send before due | service next=%s %04lu%02lu%02lu %02lu:%02lu:%02lu | mgmt next=%s %04lu%02lu%02lu %02lu:%02lu:%02lu",
                                 (svcOk == APP_TRUE) ? "ok" : "n/a",
                                 (unsigned long)svcDue.year, (unsigned long)svcDue.month, (unsigned long)svcDue.day,
                                 (unsigned long)svcDue.hour, (unsigned long)svcDue.minute, (unsigned long)svcDue.second,
                                 (txOk == APP_TRUE) ? "ok" : "n/a",
                                 (unsigned long)txDue.year, (unsigned long)txDue.month, (unsigned long)txDue.day,
                                 (unsigned long)txDue.hour, (unsigned long)txDue.minute, (unsigned long)txDue.second);
                    }
                    break;
                }
                /* else: first-attach cycle pending -> fall through to boot cycle */
            }
            else
            {
                /* due가 있으면 first-attach 여부 무관 pendings 세팅(기존 로직) */
            }

            g_appFsmRtcServiceTxWakePending = serviceDue;
            g_appFsmRtcMgmtTxWakePending = mgmtDue;
            g_appFsmRtcTxWakePending = ((serviceDue == APP_TRUE) || (mgmtDue == APP_TRUE)) ? APP_TRUE : APP_FALSE;
        }

        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_NBIOT_POWER_ON, APP_TRUE, 0u) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
        App_FsmMarkComponent(APP_FSM_COMPONENT_NBIOT, APP_FSM_STATE_NBIOT_POWER_ON, APP_TRUE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;
    }

    case APP_FSM_STATE_NBIOT_POWER_ON:
        (void)App_SystemSetNbiotPowered(APP_TRUE);
        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_NBIOT_EXCHANGE_AT, APP_TRUE, 0u) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
        App_FsmMarkComponent(APP_FSM_COMPONENT_NBIOT, APP_FSM_STATE_NBIOT_EXCHANGE_AT, APP_TRUE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_NBIOT_EXCHANGE_AT:
    {
        uint8_t isBootResetTrack = (g_appFsmFirstAttachCycleDone != APP_TRUE) ? APP_TRUE : APP_FALSE;
        /* [SERVICE-UNSENT-ONLY 2026-11-27] service 는 저장소를 삭제하지 않는다.
         * service = 직전 전송 이후 새 레코드(unsent)만 전송 + 전송 표시,
         * mgmt   = 적재분 전체 전송 + 삭제.  (사용자 정의 역할 분담)
         * 종전 service 는 전량 전송 + DeleteOldest 였고, 겹침 wake 에서 service 가
         * 먼저 전량을 지워 mgmt 가 보낼 레코드를 없앴다(실측 11-27 14:21:20:
         * cnt=4 -> service 전송 -> mgmt cnt=0(skip) -> mgmt 0발). */
        uint8_t deleteOnServiceTx = APP_FALSE;
        /* [BOOTTRACK-DEGRADED 2026-12-22] provisioning 실패해도 attach 는 살아 있다. */
        uint8_t bootTrackDegraded = APP_FALSE;
        AppStatus_t trackStatus;

#if (APP_WAKE_DATA_COLLECTION_ALWAYS_ENABLE == APP_TRUE)
        if ((isBootResetTrack != APP_TRUE) && (g_appFsmWakeCollectionPending == APP_TRUE))
        {
            APP_LOGN("FSM", "[WakeRoutine] collect device data before attach");
            APP_RETURN_IF_FALSE(App_SystemRunWakeDataCollection() == APP_STATUS_OK, APP_STATUS_FATAL);
            g_appFsmWakeCollectionPending = APP_FALSE;
        }
#endif /* APP_WAKE_DATA_COLLECTION_ALWAYS_ENABLE */

#ifdef SUPPORT_SELFTEST
        if (isBootResetTrack == APP_TRUE)
        {
            APP_LOGN("FSM", "[[BootTrack]] board boot -> run cold-boot reset/provision track before selftest");
        }
#else
        if (isBootResetTrack == APP_TRUE)
        {
            APP_LOGN("FSM", "[[BootTrack]] board boot -> run cold-boot reset/provision track");
        }
#endif

        if (isBootResetTrack == APP_TRUE)
        {
            // start cold-boot reset/provision flow
            trackStatus = App_NBIoTColdBootResetTrack();

            /* [SIM-GUARD] 유심 교체 감지 -> EEPROM 초기화.
             * 호출 위치를 selftest ifdef 밖 / attach 성패 판정 앞에 둔다:
             *   ① 비-selftest 빌드에서도 반드시 수행
             *   ② 정지/해지 유심은 attach 가 실패해 trackStatus != OK 로 조기 반환되므로,
             *      그 앞에서 호출해야 교체가 감지된다.
             * ICCID 는 App_NbiotSyncPlatformParams() 가 attach 이전에 AT+NCCID? 로
             * 이미 확보한다(로컬 SIM 파일 판독이므로 네트워크 등록과 무관).
             * 확보 실패(유심 없음/모뎀 무응답)면 INIT_FAILED 로 아무것도 지우지 않는다. */
            (void)App_SimIdentityGuardCheck();

            if (trackStatus != APP_STATUS_OK)
            {
                /* [BOOTTRACK-DEGRADED 2026-12-22] provisioning 실패는 여전히 이상 상태다.
                 *  하지만 실측(12-22 09:36:49 attach OK -> 09:36:52 provisioning FAIL)에서
                 *  LTE 등록/CGATT=1 은 이미 끝난 뒤 프로비저닝만 실패했다. 여기서 바로
                 *  return 하면 전원이 꺼지고, g_appFsmFirstAttachCycleDone 이 TRUE 가 되지
                 *  못해(STOP 은 SRAM 유지) 다음 wake 마다 같은 부트트랙을 반복하며 전송은
                 *  영구히 0건이 된다. 그래서 실패해도 아래 BootLiveTx(mgmt) 1회를 수행한다. */
                APP_LOGW("FSM", "[BootTrack] provisioning fail status=%d -> degraded mgmt send then low power",
                         (int)trackStatus);
                bootTrackDegraded = APP_TRUE;
            }

            if (bootTrackDegraded != APP_TRUE)
            {
#ifdef SUPPORT_SELFTEST
            APP_LOGN("FSM", "[BootTrack] reset/provision success -> run full selftest");
            APP_RETURN_IF_FALSE(App_SystemRunBootSelfTest() == APP_STATUS_OK, APP_STATUS_FATAL);
#else
#if (APP_WAKE_DATA_COLLECTION_ALWAYS_ENABLE == APP_TRUE)
            APP_LOGN("FSM", "[BootTrack] reset/provision success -> collect device data");
            /* [MCLI-WAKE-SPLIT 2026-12-17] 부팅은 전용 래퍼를 쓴다(창은 여기서만 열린다). */
            APP_RETURN_IF_FALSE(App_SystemRunBootDataCollection() == APP_STATUS_OK, APP_STATUS_FATAL);
#endif /* APP_WAKE_DATA_COLLECTION_ALWAYS_ENABLE */
#endif /* SUPPORT_SELFTEST */
            }   /* bootTrackDegraded != APP_TRUE */

            /* [BootLiveTx] 첫 부팅 강제 1회 전송 (mgmt 서버 전용).
             * App_NBIoTColdBootResetTrack() 안에서 이미 attach가 완료된 상태이므로
             * 별도 attach 호출 없이 바로 전송한다.
             * App_NBIoTTransmitMgmtLiveRecord()는 storage를 건드리지 않고
             * 정기 관제 전송(App_NBIoTTransmitMgmtUdp)과 동일한 서버/포트로 보낸다.
             * 계량기 프로브나 전송이 실패해도 부팅 시퀀스는 계속 진행한다(FATAL 아님).
             */
            {
                AppMeterStorageRecord_t bootLiveRecord;
                AppStatus_t liveProbeStatus;
                AppStatus_t mgmtTxStatus;

                // Update DUT battery
                {
                    uint32_t adc_vref = 0, adc_vbat = 0, vbat_mv = 0, vdda_mv = 0;
                    HAL_StatusTypeDef adcHalStatus;

                    APP_RETURN_IF_FALSE(APP_ADC_BATTERY_HANDLE->Instance == ADC1, APP_STATUS_HW_HANDLE_INVALID);
                    /* [BATT-CACHE] 직전 자가진단(수 초 전)이 실측했으면 그 값을 재사용한다.
                     * 이 지점의 측정은 옵션 갱신/로그 목적이라 새 변환이 필요 없다. */
                    adcHalStatus = Battery_ReadVoltageCached_mV(APP_BATTERY_CACHE_MAX_AGE_MS,
                                                                &adc_vref, &adc_vbat, &vdda_mv, &vbat_mv);
                    if (adcHalStatus == HAL_OK)
                    {
                        APP_LOGD("FSM", "ADC(vref:%lu, vbat:%lu) Volt(vdda:%lumV, vbat:%lumV)",
                                 (unsigned long)adc_vref,
                                 (unsigned long)adc_vbat,
                                 (unsigned long)vdda_mv,
                                 (unsigned long)vbat_mv);

                        {
                            uint8_t voltX10 = (uint8_t)((vbat_mv + 50u) / 100u);
                            App_UpdateBatteryToOptions(voltX10, 0u);
                        }
                    }
                    else
                    {
                        APP_LOGW("FSM", "[BootLiveTx] ADC read failed before mgmt send -> keep previous battery option");
                    }
                }

                (void)memset(&bootLiveRecord, 0, sizeof(bootLiveRecord));
                /* [METER-PROBE-FRONT] 실측은 NBIOT_DECIDE_WAKE 에서 이미 끝났다.
                 * 여기서는 그 결과를 복사만 한다(이중 실측 방지).
                 * 캐시가 비어 있는 경로(예: 부팅 사이클을 거치지 않은 예외)만 실측한다. */
                if (s_appFsmBootLiveProbeDone == APP_TRUE)
                {
                    bootLiveRecord = s_appFsmBootLiveRecord;
                    liveProbeStatus = APP_STATUS_OK;

                    /* [METER-RESTAMP 0165] 실측은 attach/TimeSync 앞에서 수행됐다. 그 시점의
                     * ts 는 eRTC DEFAULT(2026-01-01) 이므로, 전송 직전에 동기된 RTC 로 다시
                     * 찍는다. 측정값은 그대로 두고 시각만 갱신한다. */
                    (void)App_MeterRestampRecord(&bootLiveRecord);

                    APP_LOGN("FSM", "[BootLiveTx] reuse boot probe record (probed before NBIOT attach)");
                }
                else
                {
                    APP_LOGW("FSM", "[BootLiveTx] boot probe cache empty -> probe here");
                    liveProbeStatus = App_FsmMeterProbeNoStore("[BootLiveTx]", &bootLiveRecord);
                }

                if (liveProbeStatus != APP_STATUS_OK)
                {
                    APP_LOGW("FSM", "[BootLiveTx] live meter probe failed status=%d, fallback to placeholder to force first send",
                             (int)liveProbeStatus);
                    (void)App_MeterBuildPlaceholderRecord(&bootLiveRecord,
                                                          App_FsmBootMeterSrcType(),
                                                          App_FsmBootMeterType());
                }

                /* 부팅 전송도 플랫폼 등록 + service 플랫폼 TX를 함께 수행:
                 * - 첫 부팅에 LwM2M 등록/전송을 검증해두면 이후 service 주기 실패 원인을
                 *   부팅 1회에서 조기 확정할 수 있다.
                 * - 등록 실패(CME 4 등)여도 service wake track이 mgmt piggyback을
                 *   보장하므로(Combined diff) 데이터는 반드시 흐른다.
                 * - mgmt 전송은 기존과 동일하게 항상 수행된다.
                 */
                APP_LOGN("FSM", "[BootLiveTx] force first boot send (platform+mgmt)");

                g_appFsmNbiotBusyWindow = APP_TRUE;
                {
                    AppStatus_t platformStatus;

                    /* 부팅 wake에서만 piggyback 생략: 직후 자체 mgmt 전송이 담당.
                     * 정기 service wake에는 영향 없도록 호출 후 즉시 해제. */
                    (void)App_NBIoTSetBootPiggybackSkip(APP_TRUE);
                    /* [BOOT-DUAL-TX] live(placeholder 포함) 레코드를 service
                     * 플랫폼 TX에도 사용 -> 첫 부팅이 서비스/관제 양쪽 전송.
                     * 레코드는 WakeTrack 내에서 1회 소비된다. */
                    (void)App_NBIoTSetBootServiceLiveRecord(&bootLiveRecord);
                    platformStatus = App_NBIoTServicePlatformWakeTrack(APP_FALSE);
                    (void)App_NBIoTSetBootPiggybackSkip(APP_FALSE);

                    if (platformStatus != APP_STATUS_OK)
                    {
                        APP_LOGW("FSM", "[BootLiveTx] platform track failed status=%d -> mgmt UDP still follows", (int)platformStatus);
                    }
                }

                mgmtTxStatus = App_NBIoTTransmitMgmtLiveRecord(&bootLiveRecord);
                g_appFsmNbiotBusyWindow = APP_FALSE;

                if (mgmtTxStatus != APP_STATUS_OK)
                {
                    APP_LOGW("FSM", "[BootLiveTx] mgmt send failed status=%d",
                             (int)mgmtTxStatus);
                }
#if defined(APP_DEBUG_METER_PERIOD_MS) && \
    defined(APP_DEBUG_TX_PERIOD_MS) &&    \
    defined(APP_DEBUG_MGMT_TX_PERIOD_MS)
                else
                {
                    AppStatus_t anchorStatus;
                    anchorStatus = App_FsmAnchorRegularTxSchedulesFromBootLiveTx();
                    if (anchorStatus != APP_STATUS_OK)
                    {
                        APP_LOGW("FSM", "[BootLiveTx] debug re-anchor failed status=%d",
                                 (int)anchorStatus);
                    }
                }
#endif
            }
        }
        else
        {
            /*
             * wakeup 경로도 부팅 시와 완전히 동일한 NB-IoT 절차를 타도록 한다.
             * 기존 wake 전용 attach/fast-path 경로(App_NBIoTCarrierAttachMandatory +
             * App_FsmRunTxWakeTracks 진입 전 attach)를 사용하지 않고,
             * boot와 동일하게 cold-boot reset/provision track를 그대로 수행한다.
             */
            APP_LOGN("FSM", "[BootTrack] wakeup -> run same cold-boot reset/provision track as board boot");

            /* [mgmt-only wake] service 웨이크 보류 플래그가 모두 없으면 mgmt 전용
             * 웨이크로 보고 ColdBootResetTrack 내 provisioning/finalize
             * (bootstrap 등록 + EVTIND 대기)를 생략시킨다.
             * service/부팅/동시 due 웨이크는 플래그가 내려가 기존 풀 코스를 유지한다.
             * 플래그는 트랙 실행 후 즉시 해제해 다음 세션에 영향을 주지 않는다. */
            (void)App_NBIoTSetMgmtOnlyWake(
                ((g_appFsmRtcServiceTxWakePending != APP_TRUE) &&
                 (g_appFsmRtcTxWakePending != APP_TRUE))
                    ? APP_TRUE
                    : APP_FALSE);
            trackStatus = App_NBIoTColdBootResetTrack();
            if (trackStatus != APP_STATUS_OK)
            {
                return App_FsmHandleWakeupLowPower("wake boot-aligned track fail", trackStatus);
            }

            g_appFsmNbiotBusyWindow = APP_TRUE;
            (void)App_FsmRunTxWakeTracks(deleteOnServiceTx);
            g_appFsmNbiotBusyWindow = APP_FALSE;
            (void)App_NBIoTSetMgmtOnlyWake(APP_FALSE);
        }

        APP_RETURN_IF_FALSE(App_NBIoTCarrierPowerOffMandatory() == APP_STATUS_OK, APP_STATUS_FATAL);
        App_FsmUsimHoldClear();
        g_appFsmFirstAttachCycleDone = APP_TRUE;
        g_appFsmRtcTxWakePending = APP_FALSE;
        g_appFsmRtcServiceTxWakePending = APP_FALSE;
        g_appFsmRtcMgmtTxWakePending = APP_FALSE;
        g_appFsmTxAfterMeterPending = APP_FALSE;

        App_FsmMarkComponent(APP_FSM_COMPONENT_NBIOT, APP_FSM_STATE_NBIOT_INIT, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;
    }

    case APP_FSM_STATE_SERVER_INIT:
        /* pseudo code*/
        /*
            do something;
            APP_RETURN_IF_FALSE(App_ServerInit() == APP_STATUS_OK, APP_STATUS_FATAL);
        */
        App_FsmMarkComponent(APP_FSM_COMPONENT_SERVER, APP_FSM_STATE_SERVER_PREPARE_PACKET, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_SERVER_PREPARE_PACKET:
        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_SERVER_REQUEST_SEND, APP_TRUE, 0u) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
        App_FsmMarkComponent(APP_FSM_COMPONENT_SERVER, APP_FSM_STATE_SERVER_REQUEST_SEND, APP_TRUE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_SERVER_REQUEST_SEND:
        /* pseudo code*/
        /*
            do something;
            APP_RETURN_IF_FALSE(App_ServerRequestSend() == APP_STATUS_OK, APP_STATUS_FATAL);
        */
        // Clear eventPending
        App_FsmMarkComponent(APP_FSM_COMPONENT_SERVER, APP_FSM_STATE_SERVER_INIT, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_RTC_INIT:
        /* pseudo code*/
        /*
            do something;
            APP_RETURN_IF_FALSE(App_RtcInit() == APP_STATUS_OK, APP_STATUS_FATAL);
        */
        App_FsmMarkComponent(APP_FSM_COMPONENT_RTC, APP_FSM_STATE_RTC_WAKE_SERVICE, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_RTC_WAKE_SERVICE:
        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_RTC_APPLY_SYNC, 0u, 0u) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
        App_FsmMarkComponent(APP_FSM_COMPONENT_RTC, APP_FSM_STATE_RTC_APPLY_SYNC, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_RTC_APPLY_SYNC:
    {
        uint32_t rtcAlarmFlags;

        /* pseudo code*/
        /*
            do something;
            APP_RETURN_IF_FALSE(App_RtcApplySync() == APP_STATUS_OK, APP_STATUS_FATAL);
        */
        rtcAlarmFlags = App_SystemConsumeRtcAlarmFlags();
        if ((rtcAlarmFlags & WAKEUP_MASK_RTC_ALARM) != 0u)
        {
            APP_RETURN_IF_FALSE(App_FsmHandleRtcWakeRouting(rtcAlarmFlags) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
        }
        else if (g_appFsmRtcTxWakePending == APP_TRUE)
        {
            APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_NBIOT_DECIDE_WAKE, APP_TRUE, 0u) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
            App_FsmMarkComponent(APP_FSM_COMPONENT_NBIOT, APP_FSM_STATE_NBIOT_DECIDE_WAKE, APP_TRUE, APP_FALSE, APP_STATUS_OK);
            APP_LOGN("FSM", "[AlarmCollision] short deferred wake -> queue service/mgmt transmit path");
        }
        else if (g_appFsmWakeCollectionPending != APP_TRUE)
        {
#if (APP_EPC_TEST_MODE_ENABLE == APP_TRUE) && (APP_EPC_ACTIVE_TEST_ID == 3u)
            /*
             * [EPC TEST3] NB-IoT가 의도적으로 오동작하는 시나리오에서도
             * 매 웨이크업마다 자가진단 결과가 필요하다. RTC가 무효해 Alarm A/B가
             * 걸리지 않는 순수 WUT 웨이크업이라도, Alarm A(검침)와 동일하게
             * METER_WAIT_TRIGGER를 큐에 넣어 METER_PARSE_REPLY 안의 강제
             * 자가진단(App_SelfTestRunPeriodicMeterWakeSequence)이 반드시
             * 실행되도록 라우팅을 추가한다.
             *
             * 주의: App_FsmMeterScheduleConsumeDueNow()는 호출하지 않는다.
             * 이 함수는 App_FsmMeterScheduleEnsureInitialized() 내부에서
             * IsUpdatedRTC()가 FALSE면 즉시 APP_STATUS_NOT_INITIALIZED를 반환하고
             * 아무 것도 갱신하지 않으므로(스케줄 오염 없음) 굳이 호출할 필요가 없고,
             * 여기서는 오직 METER 상태 큐잉만으로 자가진단 트리거 역할을 한다.
             */
            g_appFsmRtcMeterWakePending = APP_TRUE;
            APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_METER_WAIT_TRIGGER, APP_TRUE, 0u) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
            App_FsmMarkComponent(APP_FSM_COMPONENT_METER, APP_FSM_STATE_METER_WAIT_TRIGGER, APP_TRUE, APP_FALSE, APP_STATUS_OK);
            APP_LOGN("FSM", "[EPC TEST3] WUT-only wake -> force METER_WAIT_TRIGGER for periodic self-test");
#endif
            g_appFsmWakeCollectionPending = APP_TRUE;
            APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_NBIOT_DECIDE_WAKE, APP_TRUE, 0u) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
            App_FsmMarkComponent(APP_FSM_COMPONENT_NBIOT, APP_FSM_STATE_NBIOT_DECIDE_WAKE, APP_TRUE, APP_FALSE, APP_STATUS_OK);
            APP_LOGN("FSM", "[WakeRoutine] RTC/WUT wake -> queue collect/attach/send/poweroff");
        }
        // Clear eventPending
        App_FsmMarkComponent(APP_FSM_COMPONENT_RTC, APP_FSM_STATE_RTC_READY, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;
    }

    case APP_FSM_STATE_RTC_READY:
        App_FsmMarkComponent(APP_FSM_COMPONENT_RTC, APP_FSM_STATE_RTC_READY, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_LPTIM_INIT:
        /* pseudo code*/
        /*
            do something;
            APP_RETURN_IF_FALSE(App_RtcInit() == APP_STATUS_OK, APP_STATUS_FATAL);
        */
        App_FsmMarkComponent(APP_FSM_COMPONENT_LPTIM, APP_FSM_STATE_LPTIM_WAKE_SERVICE, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_LPTIM_WAKE_SERVICE:
        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_LPTIM_APPLY_SYNC, APP_TRUE, 0u) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
        App_FsmMarkComponent(APP_FSM_COMPONENT_LPTIM, APP_FSM_STATE_LPTIM_APPLY_SYNC, APP_TRUE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_LPTIM_APPLY_SYNC:
        /* pseudo code*/
        /*
            do something;
            APP_RETURN_IF_FALSE(App_RtcApplySync() == APP_STATUS_OK, APP_STATUS_FATAL);
        */
        if (g_appFsmWakeCollectionPending != APP_TRUE)
        {
            g_appFsmWakeCollectionPending = APP_TRUE;
            APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_NBIOT_DECIDE_WAKE, APP_TRUE, 0u) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
            App_FsmMarkComponent(APP_FSM_COMPONENT_NBIOT, APP_FSM_STATE_NBIOT_DECIDE_WAKE, APP_TRUE, APP_FALSE, APP_STATUS_OK);
            APP_LOGN("FSM", "[WakeRoutine] LPTIM wake -> queue collect/attach/send/poweroff");
        }
        // Clear eventPending
        App_FsmMarkComponent(APP_FSM_COMPONENT_LPTIM, APP_FSM_STATE_LPTIM_READY, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;
    case APP_FSM_STATE_LPTIM_READY:
        App_FsmMarkComponent(APP_FSM_COMPONENT_LPTIM, APP_FSM_STATE_LPTIM_READY, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_WATCHDOG_INIT:
        APP_LOGD("FSM", "state:%s", App_FsmGetStateName(currentState));
        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_WATCHDOG_FEED, APP_TRUE, APP_FALSE) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL); // eventPending
        App_FsmMarkComponent(APP_FSM_COMPONENT_WATCHDOG, APP_FSM_STATE_WATCHDOG_FEED, APP_TRUE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_WATCHDOG_FEED:
        APP_LOGD("FSM", "state:%s", App_FsmGetStateName(currentState));
        App_HwFeedEWD();
        // Clear eventPending
        App_FsmMarkComponent(APP_FSM_COMPONENT_WATCHDOG, APP_FSM_STATE_WATCHDOG_FEED, APP_FALSE, APP_FALSE, APP_STATUS_OK); // release eventPending. can entry stop mode
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_STORAGE_INIT:
        AppDeviceConfig_t cfg;
        AppMeterServerFormatOptions_t opt;

        if (App_DeviceConfigLoad(&cfg) == APP_STATUS_NOT_INITIALIZED)
        {
            App_DeviceConfigSave(&cfg); /* [PROD-SLIM] 최초 1회만 기록(부팅 카운터 삭제) */
        }
        App_DeviceConfigDump(&cfg);

        if (App_MeterServerOptionsLoad(&opt) == APP_STATUS_NOT_INITIALIZED)
        {
            App_MeterServerOptionsSave(&opt);
        }
        App_MeterServerOptionsDump(&opt);

        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_STORAGE_SERVICE, APP_TRUE, APP_FALSE) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL); // eventPending
        App_FsmMarkComponent(APP_FSM_COMPONENT_STORAGE, APP_FSM_STATE_STORAGE_SERVICE, APP_TRUE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_STORAGE_SERVICE:
        /* pseudo code*/
        /*
            do something;
            APP_RETURN_IF_FALSE(App_RtcApplySync() == APP_STATUS_OK, APP_STATUS_FATAL);
        */
        APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_STORAGE_RELEASE, APP_TRUE, APP_FALSE) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL); // eventPending
        App_FsmMarkComponent(APP_FSM_COMPONENT_STORAGE, APP_FSM_STATE_STORAGE_RELEASE, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_STORAGE_RELEASE:
        if (g_appFsmInitialBootRoutineQueued != APP_TRUE)
        {
            g_appFsmInitialBootRoutineQueued = APP_TRUE;
            APP_RETURN_IF_FALSE(App_FsmQueueStateBack(APP_FSM_STATE_NBIOT_DECIDE_WAKE, APP_TRUE, 0u) == APP_STATUS_OK, APP_STATUS_MSGQ_FULL);
            App_FsmMarkComponent(APP_FSM_COMPONENT_NBIOT, APP_FSM_STATE_NBIOT_DECIDE_WAKE, APP_TRUE, APP_FALSE, APP_STATUS_OK);
            APP_LOGN("FSM", "[BootRoutine] queue first attach/selftest/send/poweroff cycle");
        }
        App_FsmMarkComponent(APP_FSM_COMPONENT_STORAGE, APP_FSM_STATE_STORAGE_RELEASE, APP_FALSE, APP_FALSE, APP_STATUS_OK);
        App_FsmSetDecision(APP_FSM_DECISION_RUN_ACTIVE);
        break;

    case APP_FSM_STATE_FAULT:
        App_FsmSetDecision(APP_FSM_DECISION_REQUIRE_SAFE);
        break;

    case APP_FSM_STATE_IDLE:
    case APP_FSM_STATE_INIT:
    default:
        App_FsmSetDecision(APP_FSM_DECISION_ALLOW_IDLE);
        break;
    }

    return APP_STATUS_OK;
}

/* [METER-PROBE-FRONT] 부팅 1차 계량기 실측 1회 수행 + 캐시.
 *
 * 종전에는 이 실측이 NBIOT_EXCHANGE_AT 의 [BootLiveTx] 안에서, 즉 attach(15.7s)와
 * 셀프테스트가 끝난 뒤에 수행됐다. 계량기 미연결(창고) 판정을 라디오 세션 이전에
 * 내리려면 실측이 앞에 있어야 하므로 NBIOT_DECIDE_WAKE 진입부로 옮긴다.
 * 결과는 s_appFsmBootLiveRecord 에 보관해 [BootLiveTx] 가 그대로 재사용한다
 * (이중 실측 없음 - 부팅 소요 시간은 종전과 동일).
 * 실측 자체는 종전과 같은 App_FsmMeterProbeNoStore() 를 쓴다(동작 변경 없음). */
static AppStatus_t App_FsmBootMeterProbeOnce(const char *p_tag)
{
    const char *tag = (p_tag != NULL) ? p_tag : "[MeterProbeFront]";

    if (s_appFsmBootLiveProbeDone == APP_TRUE)
    {
        return APP_STATUS_OK;
    }

    (void)memset(&s_appFsmBootLiveRecord, 0, sizeof(s_appFsmBootLiveRecord));
    (void)App_FsmMeterProbeNoStore(tag, &s_appFsmBootLiveRecord);
    s_appFsmBootLiveProbeDone = APP_TRUE;
    return APP_STATUS_OK;
}

#if (APP_STORAGE_MODE_ENABLE == APP_TRUE)
/* [STORAGE-MODE 0164] 창고(출하 대기) 모드 - RAM 전용 상태기.
 *
 * 왜 필요한가: 창고에서 출하 대기 중인 계량기는 계량기 라인이 미연결이므로
 * 부팅마다 attach(15.7s) + 셀프테스트 + 강제 전송(3종)을 수행해도 얻는 것이 없다.
 * 0163 에서 부팅 1차 실측을 NBIOT 앞으로 옮겨 두었으므로, 그 결과로 모드를 정해
 * 미연결이면 라디오 세션 전체를 억제해 배터리와 시간을 아낀다.
 *
 * 리셋 원인별 정책(사용자 확정):
 *  - POR / NRST : 현장 설치 시 강제 리셋 -> 첫 부팅의 계량기 상태가 기준. 실측으로 판정.
 *  - IWDG/WWDG  : 워치독 리셋은 POR/NRST 와 달리 "정상 동작" 이다. 창고 판정을 타지 않는다.
 *
 * DORMANT 는 "자동/주기" 전송만 억제한다. 매 wake 재확인은 하지 않는다(사용자 확정).
 * 해제 경로는 POR/NRST, 워치독, NFC 태깅, 그 외 리셋 초기화 4가지다. */
static AppFsmStorageMode_t s_appFsmStorageMode = APP_FSM_STORAGE_MODE_BOOT_PROBE;
static uint8_t s_appFsmStorageModeDecided = APP_FALSE;

static const char *App_FsmStorageModeName(AppFsmStorageMode_t mode)
{
    switch (mode)
    {
    case APP_FSM_STORAGE_MODE_NORMAL:
        return "NORMAL";
    case APP_FSM_STORAGE_MODE_DORMANT:
        return "DORMANT";
    case APP_FSM_STORAGE_MODE_BOOT_PROBE:
    default:
        return "BOOT_PROBE";
    }
}

AppFsmStorageMode_t App_FsmStorageModeGet(void)
{
    return s_appFsmStorageMode;
}

uint8_t App_FsmStorageModeIsDormant(void)
{
    return (s_appFsmStorageMode == APP_FSM_STORAGE_MODE_DORMANT) ? APP_TRUE : APP_FALSE;
}

/* 0163 이 캐시해 둔 부팅 1차 실측 결과로 판정한다.
 * [주의] App_FsmMeterProbeNoStore() 의 상태 코드로는 판정할 수 없다 - 실측 실패 시에도
 * App_MeterBuildPlaceholderRecord() 가 APP_STATUS_OK 를 반환한다. "응답 실패" 는
 * 레코드 플래그 APP_METER_STORAGE_FLAG_READ_FAILED 로 식별한다(placeholder 전용 비트). */
static uint8_t App_FsmStorageModeProbeResult(void)
{
    if (s_appFsmBootLiveProbeDone != APP_TRUE)
    {
        APP_LOGW("STORAGE", "[StorageMode] boot probe missing -> keep NORMAL (fail-safe)");
        return APP_TRUE;
    }

    if ((s_appFsmBootLiveRecord.flags & APP_METER_STORAGE_FLAG_READ_FAILED) != 0u)
    {
        APP_LOGW("STORAGE", "[StorageMode] boot probe read-failed flags=0x%04X -> treat as no meter",
                 (unsigned int)s_appFsmBootLiveRecord.flags);
        return APP_FALSE;
    }

    APP_LOGN("STORAGE", "[StorageMode] boot probe OK meterId=%lu reading=%lu -> meter present",
             (unsigned long)s_appFsmBootLiveRecord.meterId,
             (unsigned long)s_appFsmBootLiveRecord.readingScaled);
    return APP_TRUE;
}

static void App_FsmStorageModeEnter(AppFsmStorageMode_t mode, const char *p_reason)
{
    s_appFsmStorageMode = mode;

    APP_LOGN("STORAGE", "[StorageMode] -> %s (%s)",
             App_FsmStorageModeName(mode), (p_reason != NULL) ? p_reason : "n/a");

    if (mode == APP_FSM_STORAGE_MODE_DORMANT)
    {
        (void)App_SystemRtcAlarmDisarm(RTC_ALARM_A, "[StorageMode] AlarmA(meter)");
        (void)App_SystemRtcAlarmDisarm(RTC_ALARM_B, "[StorageMode] AlarmB(tx)");
        APP_LOGN("STORAGE", "[StorageMode] dormant: radio off, AlarmA/B disarmed, wake=WUT(1h)+NFC");
    }
}

/* 부팅 1회 판정. 리셋 원인은 Get_BootInfo() 가 클리어 전에 캐시한 값을 쓴다. */
static void App_FsmStorageModeDecideOnBoot(void)
{
    uint32_t resetFlags = App_SystemGetBootResetFlags();

    s_appFsmStorageModeDecided = APP_TRUE;

    APP_LOGN("STORAGE", "[StorageMode] reset_flags=0x%08lX -> decide", (unsigned long)resetFlags);

    if ((resetFlags & (RCC_CSR_IWDGRSTF | RCC_CSR_WWDGRSTF)) != 0u)
    {
        App_FsmStorageModeEnter(APP_FSM_STORAGE_MODE_NORMAL, "watchdog reset -> normal operation");
        return;
    }

    if ((resetFlags & (RCC_CSR_PORRSTF | RCC_CSR_PINRSTF)) == 0u)
    {
        App_FsmStorageModeEnter(APP_FSM_STORAGE_MODE_NORMAL, "software/other reset -> normal operation");
        return;
    }

    if (App_FsmStorageModeProbeResult() == APP_TRUE)
    {
        App_FsmStorageModeEnter(APP_FSM_STORAGE_MODE_NORMAL, "POR/NRST + meter present");
        return;
    }

    App_FsmStorageModeEnter(APP_FSM_STORAGE_MODE_DORMANT, "POR/NRST + no meter (warehouse)");
}

/* NBIOT 웨이크 게이트. TRUE = 이번 사이클 라디오 세션 억제(DORMANT). */
uint8_t App_FsmStorageModeGateNbiotWake(void)
{
    if (s_appFsmStorageModeDecided != APP_TRUE)
    {
        App_FsmStorageModeDecideOnBoot();
    }

    if (s_appFsmStorageMode == APP_FSM_STORAGE_MODE_NORMAL)
    {
        return APP_FALSE;
    }

    APP_LOGD("STORAGE", "[StorageMode] dormant: skip radio session (auto/boot tx suppressed)");
    return APP_TRUE;
}

/* [STORAGE-MODE 0164] NFC 태깅 = DORMANT 해제 경로 ⑤.
 * 창고 모드에서도 NFC EXTI4 wake 는 살아 있으므로, 태그 한 번이면 즉시 NORMAL 로
 * 복귀한다. AlarmA/B 재무장은 다음 슬립 진입 경로(App_SystemRtcConfigureAlarmInternal)가
 * 담당한다 - 여기서 직접 무장하면 스케줄 캐시와 어긋날 수 있다. */
void App_FsmStorageModeNotifyNfcTag(void)
{
    if (s_appFsmStorageModeDecided != APP_TRUE)
    {
        App_FsmStorageModeDecideOnBoot();
    }

    if (s_appFsmStorageMode == APP_FSM_STORAGE_MODE_DORMANT)
    {
        App_FsmStorageModeEnter(APP_FSM_STORAGE_MODE_NORMAL, "nfc tagging -> leave dormant");
    }
}
#endif /* APP_STORAGE_MODE_ENABLE */

AppStatus_t App_FsmInit(void)
{
    uint32_t index;

    (void)memset(&g_appFsmContext, 0, sizeof(g_appFsmContext));

    for (index = 0u; index < (uint32_t)APP_FSM_COMPONENT_COUNT; index++)
    {
        g_appFsmContext.components[index].id = (AppFsmComponentId_t)index;
        g_appFsmContext.components[index].p_name = App_FsmGetComponentNameInternal((AppFsmComponentId_t)index);
        g_appFsmContext.components[index].intervalMs = App_FsmGetComponentInterval((AppFsmComponentId_t)index);
        g_appFsmContext.components[index].state = APP_FSM_STATE_INIT;
        g_appFsmContext.components[index].lastStatus = APP_STATUS_NOT_INITIALIZED;
    }

    g_appFsmContext.summary.decision = APP_FSM_DECISION_BOOT;
    g_appFsmContext.summary.currentState = APP_FSM_STATE_INIT;
    g_appFsmContext.initialized = APP_TRUE;
    g_appFsmInitialBootRoutineQueued = APP_FALSE;
    g_appFsmWakeCollectionPending = APP_FALSE;
    g_appFsmFirstAttachCycleDone = APP_FALSE;
    (void)memset(&s_appFsmBootLiveRecord, 0, sizeof(s_appFsmBootLiveRecord));
    s_appFsmBootLiveProbeDone = APP_FALSE;
#if (APP_STORAGE_MODE_ENABLE == APP_TRUE)
    /* [STORAGE-MODE 0164] RAM 전용 상태기 - 부팅마다 리셋하고 리셋 원인으로 재판정한다. */
    s_appFsmStorageMode = APP_FSM_STORAGE_MODE_BOOT_PROBE;
    s_appFsmStorageModeDecided = APP_FALSE;
#endif
    g_appFsmRtcMeterWakePending = APP_FALSE;
    g_appFsmRtcTxWakePending = APP_FALSE;
    g_appFsmRtcServiceTxWakePending = APP_FALSE;
    g_appFsmRtcMgmtTxWakePending = APP_FALSE;
    g_appFsmTxAfterMeterPending = APP_FALSE;
    g_appFsmMgmtTxLastFiredDateKey = 0u;
    (void)memset(&g_appFsmMeterSchedule, 0, sizeof(g_appFsmMeterSchedule));
    (void)memset(&g_appFsmTxSchedule, 0, sizeof(g_appFsmTxSchedule));
    App_FsmUsimHoldClear();

    return App_FsmQueueStateBack(APP_FSM_STATE_BOOT, 0u, 0u);
}

AppStatus_t App_FsmGetNextMeterDueTime(AppDateTime_t *p_dueTime)
{
    AppStatus_t status;

    APP_RETURN_IF_FALSE(p_dueTime != NULL, APP_STATUS_INVALID_PARAM);

    status = App_FsmMeterScheduleEnsureInitialized();
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    return App_FsmScheduleComposeDateTime(g_appFsmMeterSchedule.nextDueDateKey,
                                          g_appFsmMeterSchedule.nextDueMsOfDay,
                                          p_dueTime);
}

AppStatus_t App_FsmGetNextTxDueTimeEx(AppDateTime_t *p_dueTime, AppFsmTxDueBy_t *p_dueBy)
{
    AppStatus_t serviceStatus;
    AppStatus_t mgmtDueStatus;
    AppStatus_t status;
    AppStatus_t qrepStatus;
    AppDateTime_t now;
    AppDateTime_t mgmtDueTime;
    AppDateTime_t qrepDueTime;
    uint32_t mgmtDateKey;
    uint32_t mgmtMsOfDay;
    uint32_t qrepDateKey;
    uint32_t qrepMsOfDay;
    uint32_t nowDateKey;
    uint32_t nowMsOfDay;
    uint32_t staleDateKey;
    uint32_t staleMsOfDay;
    uint32_t staleJitterMs;
    uint32_t normalizeCount;

    APP_RETURN_IF_FALSE(p_dueTime != NULL, APP_STATUS_INVALID_PARAM);

    if (p_dueBy != NULL)
    {
        *p_dueBy = APP_FSM_TX_DUE_BY_NONE;
    }

    serviceStatus = App_FsmTxScheduleEnsureInitialized();
    APP_RETURN_IF_FALSE((serviceStatus == APP_STATUS_OK) || (serviceStatus == APP_STATUS_NOT_INITIALIZED), serviceStatus);

    status = RTC_GetTime(&now);
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
    nowDateKey = App_FsmMeterScheduleDateKey(&now);
    nowMsOfDay = App_FsmMeterScheduleMsOfDay(&now);

    /* [QREP-SCHEDULE] 3단계: QREP 독립 due를 min-due 후보에 합류.
     * QREP due는 상태 캐시 없이 매번 계산한다(만료/catch-up 판정은
     * app_nbiot.c App_NbiotQualityReportMaybeSend가 담당). */
    qrepStatus = App_FsmGetNextQrepDueTime(&qrepDueTime);
    APP_RETURN_IF_FALSE((qrepStatus == APP_STATUS_OK) ||
                            (qrepStatus == APP_STATUS_NOT_INITIALIZED),
                        qrepStatus);

    /* [QREP-UNIFY] mgmt due도 QREP과 동일 - 무상태 즉석 계산 */
    mgmtDueStatus = App_FsmGetNextMgmtDueTime(&mgmtDueTime);
    APP_RETURN_IF_FALSE((mgmtDueStatus == APP_STATUS_OK) ||
                            (mgmtDueStatus == APP_STATUS_NOT_INITIALIZED),
                        mgmtDueStatus);

    if ((serviceStatus != APP_STATUS_OK) && (mgmtDueStatus != APP_STATUS_OK) &&

        (qrepStatus != APP_STATUS_OK))
    {
        return APP_STATUS_NOT_INITIALIZED;
    }

    if (serviceStatus == APP_STATUS_OK)
    {
        normalizeCount = 0u;
        while (App_FsmScheduleIsDueOrPast(g_appFsmTxSchedule.nextDueDateKey,
                                          g_appFsmTxSchedule.nextDueMsOfDay,
                                          nowDateKey,
                                          nowMsOfDay) == APP_TRUE)
        {
            staleDateKey = g_appFsmTxSchedule.nextDueDateKey;
            staleMsOfDay = g_appFsmTxSchedule.nextDueMsOfDay;
            staleJitterMs = g_appFsmTxSchedule.currentJitterMs;
            status = App_FsmTxScheduleAdvanceFromDue(&g_appFsmTxSchedule,
                                                     staleDateKey,
                                                     staleMsOfDay,
#ifdef APP_DEBUG_TX_PERIOD_MS
                                                     APP_DEBUG_TX_PERIOD_MS,
#else
                                                     App_FsmGetRuntimeServiceTxPeriodMs(),
#endif
                                                     &g_appFsmTxSchedule.nextDueDateKey,
                                                     &g_appFsmTxSchedule.nextDueMsOfDay,
                                                     &g_appFsmTxSchedule.currentJitterMs);
            APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
            normalizeCount++;
            APP_LOGW("FSM", "[ServiceTxSchedule] stale next due %lu %02lu:%02lu:%02lu skipped while busy -> normalize to %lu %02lu:%02lu:%02lu (jitter=%lu, count=%lu)",
                     (unsigned long)staleDateKey,
                     (unsigned long)(staleMsOfDay / 3600000u),
                     (unsigned long)((staleMsOfDay % 3600000u) / 60000u),
                     (unsigned long)((staleMsOfDay % 60000u) / 1000u),
                     (unsigned long)g_appFsmTxSchedule.nextDueDateKey,
                     (unsigned long)(g_appFsmTxSchedule.nextDueMsOfDay / 3600000u),
                     (unsigned long)((g_appFsmTxSchedule.nextDueMsOfDay % 3600000u) / 60000u),
                     (unsigned long)((g_appFsmTxSchedule.nextDueMsOfDay % 60000u) / 1000u),
                     (unsigned long)staleJitterMs,
                     (unsigned long)normalizeCount);
            APP_RETURN_IF_FALSE(normalizeCount < 1024u, APP_STATUS_FATAL);
        }
    }

    /* [QREP-UNIFY] 3-way min: service(캐시) vs mgmt(무상태) vs QREP(무상태) */
    {
        uint8_t haveWinner = APP_FALSE;
        uint32_t winDateKey = 0u;
        uint32_t winMsOfDay = 0u;
        AppFsmTxDueBy_t winBy = APP_FSM_TX_DUE_BY_NONE;

        if (serviceStatus == APP_STATUS_OK)
        {
            winDateKey = g_appFsmTxSchedule.nextDueDateKey;
            winMsOfDay = g_appFsmTxSchedule.nextDueMsOfDay;
            winBy = APP_FSM_TX_DUE_BY_SERVICE;
            haveWinner = APP_TRUE;
        }
        if (mgmtDueStatus == APP_STATUS_OK)
        {
            mgmtDateKey = App_FsmMeterScheduleDateKey(&mgmtDueTime);
            mgmtMsOfDay = App_FsmMeterScheduleMsOfDay(&mgmtDueTime);
            if ((haveWinner == APP_FALSE) ||
                (App_FsmScheduleIsEarlierOrEqual(mgmtDateKey, mgmtMsOfDay,
                                                 winDateKey, winMsOfDay) == APP_TRUE))
            {
                winDateKey = mgmtDateKey;
                winMsOfDay = mgmtMsOfDay;
                winBy = APP_FSM_TX_DUE_BY_MGMT;
                haveWinner = APP_TRUE;
            }
        }

        if (qrepStatus == APP_STATUS_OK)
        {
            qrepDateKey = App_FsmMeterScheduleDateKey(&qrepDueTime);
            qrepMsOfDay = App_FsmMeterScheduleMsOfDay(&qrepDueTime);
            if ((haveWinner == APP_FALSE) ||
                (App_FsmScheduleIsEarlierOrEqual(qrepDateKey, qrepMsOfDay,
                                                 winDateKey, winMsOfDay) == APP_TRUE))
            {
                winDateKey = qrepDateKey;
                winMsOfDay = qrepMsOfDay;
                winBy = APP_FSM_TX_DUE_BY_QREP;
                haveWinner = APP_TRUE;
            }
        }

        if (haveWinner == APP_FALSE)
        {
            return APP_STATUS_NOT_INITIALIZED;
        }
        if (p_dueBy != NULL)
        {
            *p_dueBy = winBy;
        }
        return App_FsmScheduleComposeDateTime(winDateKey, winMsOfDay, p_dueTime);
    }
}

/* [TX-BY] 종전 호출부 호환용 래퍼(승자 불필요). */
AppStatus_t App_FsmGetNextTxDueTime(AppDateTime_t *p_dueTime)
{
    return App_FsmGetNextTxDueTimeEx(p_dueTime, NULL);
}

/* [TX-BY] service(캐시) 후보만 조회한다. App_FsmGetNextTxDueTimeEx 가 stale
 * due 정규화를 마친 뒤에 호출해야 최신 값이다. 부작용 없음. */
AppStatus_t App_FsmGetNextServiceDueTime(AppDateTime_t *p_dueTime)
{
    APP_RETURN_IF_FALSE(p_dueTime != NULL, APP_STATUS_INVALID_PARAM);

    if (g_appFsmTxSchedule.nextDueDateKey == 0u)
    {
        return APP_STATUS_NOT_INITIALIZED;
    }
    return App_FsmScheduleComposeDateTime(g_appFsmTxSchedule.nextDueDateKey,
                                          g_appFsmTxSchedule.nextDueMsOfDay,
                                          p_dueTime);
}

void App_FsmInvalidateRtcSchedules(void)
{
    g_appFsmMeterSchedule.initialized = APP_FALSE;
    g_appFsmMeterSchedule.enabled = APP_FALSE;
    g_appFsmMeterSchedule.rtcReadyLogged = APP_FALSE;
    g_appFsmMeterSchedule.nextDueDateKey = 0u;
    g_appFsmMeterSchedule.nextDueMsOfDay = 0u;

    g_appFsmTxSchedule.initialized = APP_FALSE;
    g_appFsmTxSchedule.enabled = APP_FALSE;
    g_appFsmTxSchedule.rtcReadyLogged = APP_FALSE;
    g_appFsmTxSchedule.nextDueDateKey = 0u;
    g_appFsmTxSchedule.nextDueMsOfDay = 0u;

    APP_LOGN("FSM", "[RtcSync] invalidate meter/service due cache -> alarms will be recalculated on next STOP entry");
}

static AppStatus_t App_FsmHandleRtcWakeRouting(uint32_t rtcAlarmFlags)
{
    AppStatus_t status;
    uint8_t hasAlarmA;
    uint8_t hasAlarmB;
    uint8_t serviceConsumed = APP_FALSE;
    uint8_t mgmtConsumed = APP_FALSE;

    hasAlarmA = ((rtcAlarmFlags & WAKEUP_FLAG_RTC_ALARM_A) != 0u) ? APP_TRUE : APP_FALSE;
    hasAlarmB = ((rtcAlarmFlags & WAKEUP_FLAG_RTC_ALARM_B) != 0u) ? APP_TRUE : APP_FALSE;

    if (hasAlarmA == APP_TRUE)
    {
        status = App_FsmMeterScheduleConsumeDueNow();
        APP_RETURN_IF_FALSE((status == APP_STATUS_OK) ||
                                (status == APP_STATUS_MSGQ_EMPTY) ||
                                (status == APP_STATUS_NOT_INITIALIZED),
                            status);
    }

    if (hasAlarmB == APP_TRUE)
    {
        status = App_FsmTxScheduleConsumeDueNow(&serviceConsumed);
        APP_RETURN_IF_FALSE((status == APP_STATUS_OK) ||
                                (status == APP_STATUS_MSGQ_EMPTY) ||
                                (status == APP_STATUS_NOT_INITIALIZED),
                            status);

        /* [QREP-ONLY-WAKE] service/mgmt 어느 쪽 due도 아닌 AlarmB 발화는
         * QREP 지정일 윈도우 시작 발화이다 - QREP 전송을 위해 세션을 연다
         * (mgmt wake 트리거를 빌려 세션 오픈; mgmt 전송 판정은 스스로 스킵). */
        if (serviceConsumed != APP_TRUE)
        {
            AppDateTime_t qrepNow;
            uint8_t qrepParityDay = APP_TRUE;

            if (RTC_GetTime(&qrepNow) == APP_STATUS_OK)
            {
#if (APP_QUALITY_REPORT_INTERVAL_DAYS >= 2u)
                qrepParityDay = (((uint32_t)qrepNow.day % 2u) ==
                                 (uint32_t)APP_QUALITY_REPORT_DAY_PARITY)
                                    ? APP_TRUE
                                    : APP_FALSE;
#endif
                if ((qrepParityDay == APP_TRUE) &&
                    ((uint32_t)qrepNow.hour >= (uint32_t)APP_QUALITY_REPORT_WINDOW_START_HOUR) &&
                    ((uint32_t)qrepNow.hour < (uint32_t)APP_QUALITY_REPORT_WINDOW_END_HOUR))
                {
                    /* [QREP-WINDOW-GUARD 2026-11-27] 오늘 윈도우에서 이미 QREP 를 보냈으면
                     * 세션을 열지 않는다. 실측 11-27 04:23 - 전송 직후 QREP due(04:24:49)로
                     * AlarmB 가 재무장되어 91초 뒤 attach 13.5s 짜리 빈 세션이 한 번 더 열렸다. */
                    if (App_NbiotQualityReportWindowServed() != APP_TRUE)
                    {
                        mgmtConsumed = APP_TRUE;
                        /* [QREP-ONLY 2026-12-07] 세션만 열고 service 페이로드는 보내지 않는다. */
                        (void)App_NBIoTSetQrepOnlyWake(APP_TRUE);
                        APP_LOGN("FSM", "[QrepOnlyWake] AlarmB at qrep window (%u~%u h) -> open session for QREP",
                                 (unsigned)APP_QUALITY_REPORT_WINDOW_START_HOUR,
                                 (unsigned)APP_QUALITY_REPORT_WINDOW_END_HOUR);
                    }
                    else
                    {
                        APP_LOGN("FSM", "[QrepOnlyWake] skip: QREP already delivered today (window %u~%u h, no session)",
                                 (unsigned)APP_QUALITY_REPORT_WINDOW_START_HOUR,
                                 (unsigned)APP_QUALITY_REPORT_WINDOW_END_HOUR);
                    }
                }
            }
        }

#if (APP_FSM_MGMT_WINDOW_DUE_ENABLE == APP_TRUE)
        /* [MGMT-WINDOW-DUE 2026-11-26] 종전에는 이 자리에서 mgmt pending 을 무조건 FALSE 로
         * 덮어써, AlarmB 발화만으로는 mgmt 가 pending 이 될 수 없었다(decide-wake 가
         * TxWakePending 스킵에 걸리면 영구 미발화). 창 판정 결과를 그대로 반영한다. */
        {
            uint8_t mgmtWindowDue = App_FsmMgmtTxScheduleWindowDue();

            if (mgmtWindowDue == APP_TRUE)
            {
                /* [[MGMT-CONSUME-ON-SUCCESS]] 소비는 전송 성공 후(App_FsmRunTxWakeTracks)로 미룬다. */
                g_appFsmMgmtTxFirePending = APP_TRUE;
                APP_LOGN("FSM", "[MgmtTxSchedule] due by window (%u~%u h, once per day) -> consume deferred until tx OK",
                         (unsigned)APP_MGMT_TX_WINDOW_START_HOUR,
                         (unsigned)APP_MGMT_TX_WINDOW_END_HOUR);
            }

            /* QREP 전용 wake 는 "service/mgmt 어느 쪽도 pending 아님" 폴백으로 세션을 연다.
             * mgmt 가 pending 이 되면 그 폴백이 꺼져 QREP 이 사라지므로, QREP 발화도
             * service pending 으로 승격해 같은 세션에서 처리되게 한다(전송 순서 service->mgmt 유지). */
            g_appFsmRtcServiceTxWakePending = ((serviceConsumed == APP_TRUE) || (mgmtConsumed == APP_TRUE)) ? APP_TRUE : APP_FALSE;
            g_appFsmRtcMgmtTxWakePending = mgmtWindowDue;
            g_appFsmRtcTxWakePending = ((g_appFsmRtcServiceTxWakePending == APP_TRUE) ||
                                        (mgmtWindowDue == APP_TRUE))
                                           ? APP_TRUE
                                           : APP_FALSE;
        }
#else
        g_appFsmRtcServiceTxWakePending = serviceConsumed;
        g_appFsmRtcMgmtTxWakePending = APP_FALSE;
        g_appFsmRtcTxWakePending = ((serviceConsumed == APP_TRUE) || (mgmtConsumed == APP_TRUE)) ? APP_TRUE : APP_FALSE;
#endif
    }

    if ((hasAlarmA == APP_TRUE) && (hasAlarmB == APP_TRUE))
    {
        g_appFsmRtcMeterWakePending = APP_TRUE;
        g_appFsmWakeCollectionPending = APP_FALSE;

#if (APP_FSM_TX_AFTER_METER_ENABLE == APP_TRUE)
        /* [TX-AFTER-METER 2026-11-26] 검침 완료 직후 같은 wake 에서 전송 판정을 이어간다.
         * 60초 WUT 로 미루면 그 사이 무상태 due 재계산이 "지난 회차" 로 판정해 당일 전송이
         * 소실된다(실측 11-26 02:11 충돌 -> mgmt 당일 0회 / 04:24 충돌 -> qrep 창 판정으로 생존). */
        g_appFsmTxAfterMeterPending = APP_TRUE;
        APP_LOGN("FSM", "[AlarmCollision] AlarmA+AlarmB -> meter first, then tx in same wake (no short defer)");
#else
        status = App_SystemRequestShortRtcWakeup(APP_RTC_ALARM_COLLISION_TX_DELAY_SEC);
        if (status != APP_STATUS_OK)
        {
            APP_LOGW("FSM", "[AlarmCollision] deferred service/mgmt tx short wake request failed (status=%ld)", (long)status);
        }
        APP_LOGN("FSM", "[AlarmCollision] AlarmA+AlarmB -> meter first, defer service/mgmt tx to short next cycle");
#endif

        status = App_FsmQueueStateBack(APP_FSM_STATE_METER_WAIT_TRIGGER, APP_TRUE, 0u);
        APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
        App_FsmMarkComponent(APP_FSM_COMPONENT_METER, APP_FSM_STATE_METER_WAIT_TRIGGER, APP_TRUE, APP_FALSE, APP_STATUS_OK);
        APP_LOGN("FSM", "[AlarmCollision] AlarmA+AlarmB -> meter first, defer service/mgmt tx to short next cycle");
        return APP_STATUS_OK;
    }

    if (hasAlarmA == APP_TRUE)
    {
        g_appFsmRtcMeterWakePending = APP_TRUE;
        status = App_FsmQueueStateBack(APP_FSM_STATE_METER_WAIT_TRIGGER, APP_TRUE, 0u);
        APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
        App_FsmMarkComponent(APP_FSM_COMPONENT_METER, APP_FSM_STATE_METER_WAIT_TRIGGER, APP_TRUE, APP_FALSE, APP_STATUS_OK);
        APP_LOGN("FSM", "[AlarmA(meter)] RTC wake -> queue meter read only (same-slot duplicate suppressed)");
    }

    if ((hasAlarmB == APP_TRUE) && (g_appFsmRtcTxWakePending == APP_TRUE))
    {
        g_appFsmWakeCollectionPending = APP_FALSE;
        status = App_FsmQueueStateBack(APP_FSM_STATE_NBIOT_DECIDE_WAKE, APP_TRUE, 0u);
        APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);
        App_FsmMarkComponent(APP_FSM_COMPONENT_NBIOT, APP_FSM_STATE_NBIOT_DECIDE_WAKE, APP_TRUE, APP_FALSE, APP_STATUS_OK);
        APP_LOGN("FSM", "[AlarmB(tx)] RTC wake -> queue service/mgmt transmit path (next due advanced)");
    }

    return APP_STATUS_OK;
}

AppStatus_t App_FsmRun(void)
{
    AppStatus_t status;
    AppMsgqMessage_t message;
    uint8_t nextState;

    APP_RETURN_IF_FALSE(g_appFsmContext.initialized == APP_TRUE, APP_STATUS_NOT_INITIALIZED);

    g_appFsmContext.summary.loopCount++;
    g_appFsmContext.summary.lastLoopDispatchCount = 0u;

    status = App_FsmServiceDebugConsole();
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    status = App_MsgqTakeFirstByType(APP_MSGQ_TYPE_STATE_COMMAND, &message);
    if (status == APP_STATUS_OK)
    {
        nextState = message.nextState;
        APP_LOGD("FSM", "GetMsgq state:%s", App_FsmGetStateName(nextState));

        if (App_FsmIsValidState(nextState) != APP_TRUE)
        {
            nextState = APP_FSM_STATE_FAULT;
        }

        if (message.eventParam != 0u)
        {
            App_FsmSignalEventForState(nextState);
        }

        g_appFsmContext.summary.lastQueuedState = nextState;
        g_appFsmContext.summary.lastDequeFromFront = message.pushFront;
        g_appFsmContext.summary.lastCommandTickMs = message.tickMs;
        g_appFsmContext.summary.lastCommandEventParam = message.eventParam;
        g_appFsmContext.summary.lastCommandParam0 = message.param0;
        g_appFsmContext.summary.processedMessageCount++;
        g_appFsmContext.summary.transitionCount++;
        return App_FsmExecuteState(nextState, message.param0);
    }
    APP_RETURN_IF_FALSE(status == APP_STATUS_MSGQ_EMPTY, status);

    status = App_FsmCheckMeterScheduledState(&nextState);
    if (status == APP_STATUS_OK)
    {
        APP_LOGD("FSM", "Scheduled meter state:%s", App_FsmGetStateName(nextState));
        g_appFsmContext.summary.lastQueuedState = nextState;
        g_appFsmContext.summary.lastDequeFromFront = APP_FALSE;
        g_appFsmContext.summary.lastCommandTickMs = HAL_GetTick();
        g_appFsmContext.summary.lastCommandEventParam = APP_TRUE;
        g_appFsmContext.summary.lastCommandParam0 = 0u;
        g_appFsmContext.summary.transitionCount++;
        return App_FsmExecuteState(nextState, 0u);
    }
    APP_RETURN_IF_FALSE(status == APP_STATUS_MSGQ_EMPTY, status);

    status = App_FsmFindDuePeriodicState(&nextState);
    if (status == APP_STATUS_OK)
    {
        APP_LOGD("FSM", "Periodic state:%s", App_FsmGetStateName(nextState));
        g_appFsmContext.summary.lastQueuedState = nextState;
        g_appFsmContext.summary.lastDequeFromFront = APP_FALSE;
        g_appFsmContext.summary.lastCommandTickMs = HAL_GetTick();
        g_appFsmContext.summary.lastCommandEventParam = 0u;
        g_appFsmContext.summary.lastCommandParam0 = 0u;
        g_appFsmContext.summary.transitionCount++;
        return App_FsmExecuteState(nextState, 0u);
    }
    APP_RETURN_IF_FALSE(status == APP_STATUS_MSGQ_EMPTY, status);

    if (App_FsmIsSignalEventPending())
    {
        APP_LOGD("FSM", "EventPending. don't stop allow");
        return App_SystemRequestLowPower(APP_FALSE);
    }
    else
    {
        APP_LOGD("FSM", "No EventPending. stop allow");
    }

    g_appFsmContext.summary.currentState = APP_FSM_STATE_IDLE;
    g_appFsmContext.summary.lastStateTickMs = HAL_GetTick();
    g_appFsmContext.summary.queueEmptyStopCount++;
    g_appFsmContext.summary.lowPowerRequested = APP_TRUE;

    App_FsmSetDecision(APP_FSM_DECISION_ALLOW_IDLE);
    return App_SystemRequestLowPower(APP_TRUE);
}

AppStatus_t App_FsmQueueStateFront(uint8_t nextState, uint32_t eventParam, uint32_t param0)
{
    return App_FsmPublishStateCommand(nextState, APP_TRUE, eventParam, param0);
}

AppStatus_t App_FsmQueueStateBack(uint8_t nextState, uint32_t eventParam, uint32_t param0)
{
    return App_FsmPublishStateCommand(nextState, APP_FALSE, eventParam, param0);
}

AppStatus_t App_FsmRequestResetBoot(void)
{
    return App_FsmQueueStateBack(APP_FSM_STATE_POWER_WAIT_REQUEST,
                                 0u,
                                 (uint32_t)APP_FSM_CONTROL_RESET_BOOT);
}

const AppFsmContext_t *App_FsmGetContext(void)
{
    return &g_appFsmContext;
}

const AppFsmSummary_t *App_FsmGetSummary(void)
{
    return &g_appFsmContext.summary;
}

const AppFsmComponentContext_t *App_FsmGetComponent(AppFsmComponentId_t id)
{
    if ((uint32_t)id >= (uint32_t)APP_FSM_COMPONENT_COUNT)
    {
        return NULL;
    }

    return &g_appFsmContext.components[id];
}

const char *App_FsmGetComponentName(AppFsmComponentId_t id)
{
    return App_FsmGetComponentNameInternal(id);
}

const char *App_FsmGetStateName(uint8_t state)
{
    switch (state)
    {
    case APP_FSM_STATE_INIT:
        return "INIT";
    case APP_FSM_STATE_BOOT:
        return "BOOT";
    case APP_FSM_STATE_IDLE:
        return "IDLE";
    case APP_FSM_STATE_DEBUG_POLL:
        return "DEBUG_POLL";
    case APP_FSM_STATE_HOUSEKEEPING_INIT:
        return "HOUSEKEEPING_INIT";
    case APP_FSM_STATE_HOUSEKEEPING_SNAPSHOT:
        return "HOUSEKEEPING_SNAPSHOT";
    case APP_FSM_STATE_HOUSEKEEPING_ROTATE:
        return "HOUSEKEEPING_ROTATE";
    case APP_FSM_STATE_POWER_INIT:
        return "POWER_INIT";
    case APP_FSM_STATE_POWER_WAIT_REQUEST:
        return "POWER_WAIT_REQUEST";
    case APP_FSM_STATE_METER_INIT:
        return "METER_INIT";
    case APP_FSM_STATE_METER_WAIT_TRIGGER:
        return "METER_WAIT_TRIGGER";
    case APP_FSM_STATE_METER_SEND_REQUEST:
        return "METER_SEND_REQUEST";
    case APP_FSM_STATE_METER_PARSE_REPLY:
        return "METER_PARSE_REPLY";
    case APP_FSM_STATE_NFC_INIT:
        return "NFC_INIT";
    case APP_FSM_STATE_NFC_WAIT_EVENT:
        return "NFC_WAIT_EVENT";
    case APP_FSM_STATE_NFC_EXCHANGE:
        return "NFC_EXCHANGE";
    case APP_FSM_STATE_NFC_RELEASE:
        return "NFC_RELEASE";
    case APP_FSM_STATE_AUX_INIT:
        return "AUX_INIT";
    case APP_FSM_STATE_AUX_TRIGGER_MEASURE:
        return "AUX_TRIGGER_MEASURE";
    case APP_FSM_STATE_AUX_READ_RESULT:
        return "AUX_READ_RESULT";
    case APP_FSM_STATE_NBIOT_INIT:
        return "NBIOT_INIT";
    case APP_FSM_STATE_NBIOT_DECIDE_WAKE:
        return "NBIOT_DECIDE_WAKE";
    case APP_FSM_STATE_NBIOT_POWER_ON:
        return "NBIOT_POWER_ON";
    case APP_FSM_STATE_NBIOT_EXCHANGE_AT:
        return "NBIOT_EXCHANGE_AT";
    case APP_FSM_STATE_SERVER_INIT:
        return "SERVER_INIT";
    case APP_FSM_STATE_SERVER_PREPARE_PACKET:
        return "SERVER_PREPARE_PACKET";
    case APP_FSM_STATE_SERVER_REQUEST_SEND:
        return "SERVER_REQUEST_SEND";
    case APP_FSM_STATE_RTC_INIT:
        return "RTC_INIT";
    case APP_FSM_STATE_RTC_WAKE_SERVICE:
        return "RTC_WAKE_SERVICE";
    case APP_FSM_STATE_RTC_APPLY_SYNC:
        return "RTC_APPLY_SYNC";
    case APP_FSM_STATE_RTC_READY:
        return "RTC_READY";
    case APP_FSM_STATE_LPTIM_INIT:
        return "LPTIM_INIT";
    case APP_FSM_STATE_LPTIM_WAKE_SERVICE:
        return "LPTIM_WAKE_SERVICE";
    case APP_FSM_STATE_LPTIM_APPLY_SYNC:
        return "LPTIM_APPLY_SYNC";
    case APP_FSM_STATE_LPTIM_READY:
        return "LPTIM_READY";
    case APP_FSM_STATE_WATCHDOG_INIT:
        return "WATCHDOG_INIT";
    case APP_FSM_STATE_WATCHDOG_FEED:
        return "WATCHDOG_FEED";
    case APP_FSM_STATE_STORAGE_INIT:
        return "STORAGE_INIT";
    case APP_FSM_STATE_STORAGE_SERVICE:
        return "STORAGE_SERVICE";
    case APP_FSM_STATE_STORAGE_RELEASE:
        return "STORAGE_RELEASE";
    case APP_FSM_STATE_FAULT:
        return "FAULT";
    default:
        return "UNKNOWN";
    }
}

const char *App_FsmGetCurrentStateString(void)
{
    return App_FsmGetStateName(g_appFsmContext.summary.currentState);
}

AppFsmDecision_t App_FsmGetDecision(void)
{
    return g_appFsmContext.summary.decision;
}

const char *App_FsmGetDecisionString(void)
{
    return App_FsmGetDecisionNameInternal(g_appFsmContext.summary.decision);
}

AppStatus_t App_FsmNfcCliExecute(const char *p_subcommand,
                                 char *p_response,
                                 uint16_t response_length)
{
    const char *subcommand;
    int32_t written;

    APP_RETURN_IF_FALSE((p_response != NULL), APP_STATUS_INVALID_PARAM);
    APP_RETURN_IF_FALSE((response_length > 0u), APP_STATUS_INVALID_PARAM);

    p_response[0] = '\0';
    subcommand = (p_subcommand != NULL) ? p_subcommand : "";
    while (*subcommand == ' ')
    {
        subcommand++;
    }

    if ((subcommand[0] == '\0') || (strcmp(subcommand, "help") == 0))
    {
        written = snprintf(p_response, response_length,
                           "nfc: help|status|init|uid|driver|auth|cmd|lp|wake|exchange|logout");
        APP_RETURN_IF_FALSE((written >= 0), APP_STATUS_INIT_FAILED);
        return APP_STATUS_OK;
    }

    if (strcmp(subcommand, "wake") == 0)
    {
        AppStatus_t queueStatus;

        queueStatus = App_FsmQueueStateBack(APP_FSM_STATE_NFC_WAIT_EVENT, APP_TRUE, 0u);
        written = snprintf(p_response, response_length,
                           (queueStatus == APP_STATUS_OK) ? "nfc wait-event queued" : "nfc wait-event queue failed status=%lu",
                           (queueStatus == APP_STATUS_OK) ? 0ul : (unsigned long)queueStatus);
        APP_RETURN_IF_FALSE((written >= 0), APP_STATUS_INIT_FAILED);
        return queueStatus;
    }

    if (strcmp(subcommand, "exchange") == 0)
    {
        AppStatus_t queueStatus;

        queueStatus = App_FsmQueueStateBack(APP_FSM_STATE_NFC_EXCHANGE, APP_TRUE, 0u);
        written = snprintf(p_response, response_length,
                           (queueStatus == APP_STATUS_OK) ? "nfc exchange queued" : "nfc exchange queue failed status=%lu",
                           (queueStatus == APP_STATUS_OK) ? 0ul : (unsigned long)queueStatus);
        APP_RETURN_IF_FALSE((written >= 0), APP_STATUS_INIT_FAILED);
        return queueStatus;
    }

    if (strcmp(subcommand, "status") == 0)
    {
        written = snprintf(p_response, response_length,
                           "nfc ready=%u irq=%u wake=%s driver=%s auth=%s session=%u ed=%u",
                           (unsigned int)g_nfcReady,
                           (unsigned int)g_nfcIrqPending,
                           App_FsmNfcGetWakeEventName(g_nfcWakeEvent),
                           App_FsmNfcGetDriverStateName(g_nfcTagHandle.state),
                           App_FsmNfcGetAuthStateName(g_nfcAuthHandle.state),
                           (unsigned int)NFC_AUTH_IsSessionValid(&g_nfcAuthHandle),
                           (unsigned int)NFC_NTP53321_IsEDTriggered(&g_nfcTagHandle));
        APP_RETURN_IF_FALSE((written >= 0), APP_STATUS_INIT_FAILED);
        return APP_STATUS_OK;
    }

    if (g_nfcReady != APP_TRUE)
    {
        written = snprintf(p_response, response_length, "nfc not ready; run 'nfc init'");
        APP_RETURN_IF_FALSE((written >= 0), APP_STATUS_INIT_FAILED);
        return APP_STATUS_NOT_INITIALIZED;
    }

    if (strcmp(subcommand, "uid") == 0)
    {
        uint8_t uid[7] = {0};
        NFC_Result_t uidStatus;

        uidStatus = NFC_NTP53321_GetUID(&g_nfcTagHandle, uid);
        if (uidStatus != NFC_RESULT_OK)
        {
            written = snprintf(p_response, response_length, "nfc uid read failed status=%u", (unsigned int)uidStatus);
            APP_RETURN_IF_FALSE((written >= 0), APP_STATUS_INIT_FAILED);
            return APP_STATUS_FATAL;
        }

        written = snprintf(p_response, response_length,
                           "nfc uid=%02X%02X%02X%02X%02X%02X%02X",
                           uid[0], uid[1], uid[2], uid[3], uid[4], uid[5], uid[6]);
        APP_RETURN_IF_FALSE((written >= 0), APP_STATUS_INIT_FAILED);
        return APP_STATUS_OK;
    }

    if (strcmp(subcommand, "driver") == 0)
    {
        NFC_NTP53321_Stats_t stats;

        memset(&stats, 0, sizeof(stats));
        NFC_NTP53321_GetStats(&g_nfcTagHandle, &stats);
        written = snprintf(p_response, response_length,
                           "nfc drv=%s mode=%u wake=%lu i2c_err=%lu last=%lu",
                           App_FsmNfcGetDriverStateName(g_nfcTagHandle.state),
                           (unsigned int)g_nfcTagHandle.ed_mode,
                           (unsigned long)stats.wakeup_count,
                           (unsigned long)stats.i2c_error_count,
                           (unsigned long)stats.last_wakeup_tick);
        APP_RETURN_IF_FALSE((written >= 0), APP_STATUS_INIT_FAILED);
        return APP_STATUS_OK;
    }

    if (strcmp(subcommand, "auth") == 0)
    {
        NFC_AUTH_Stats_t stats;

        memset(&stats, 0, sizeof(stats));
        NFC_AUTH_GetStats(&g_nfcAuthHandle, &stats);
        written = snprintf(p_response, response_length,
                           "nfc auth=%s session=%u fail_now=%u att=%lu ok=%lu fail=%lu lock=%lu",
                           App_FsmNfcGetAuthStateName(g_nfcAuthHandle.state),
                           (unsigned int)NFC_AUTH_IsSessionValid(&g_nfcAuthHandle),
                           (unsigned int)g_nfcAuthHandle.fail_count,
                           (unsigned long)stats.total_attempts,
                           (unsigned long)stats.success_count,
                           (unsigned long)stats.fail_count,
                           (unsigned long)stats.lock_count);
        APP_RETURN_IF_FALSE((written >= 0), APP_STATUS_INIT_FAILED);
        return APP_STATUS_OK;
    }

    if (strcmp(subcommand, "cmd") == 0)
    {
        written = snprintf(p_response, response_length,
                           "nfc cmd ok=%lu fail=%lu noauth=%lu interval=%us thr=%d.%dC",
                           (unsigned long)g_nfcCmdHandle.cmd_success_count,
                           (unsigned long)g_nfcCmdHandle.cmd_fail_count,
                           (unsigned long)g_nfcCmdHandle.cmd_no_auth_count,
                           (unsigned int)g_nfcCmdHandle.config.report_interval_sec,
                           (int)(g_nfcCmdHandle.config.temp_threshold_x10 / 10),
                           (int)(g_nfcCmdHandle.config.temp_threshold_x10 % 10));
        APP_RETURN_IF_FALSE((written >= 0), APP_STATUS_INIT_FAILED);
        return APP_STATUS_OK;
    }

    if (strcmp(subcommand, "lp") == 0)
    {
        NFC_LP_Stats_t stats;

        memset(&stats, 0, sizeof(stats));
        NFC_LP_GetStats(&g_nfcLpHandle, &stats);
        written = snprintf(p_response, response_length,
                           "nfc lp wake=%lu active=%lu sleep=%lu avg=%lu.%02luuA",
                           (unsigned long)stats.total_wakeups,
                           (unsigned long)stats.total_active_ms,
                           (unsigned long)stats.total_sleep_ms,
                           (unsigned long)(stats.avg_current_x100 / 100u),
                           (unsigned long)(stats.avg_current_x100 % 100u));
        APP_RETURN_IF_FALSE((written >= 0), APP_STATUS_INIT_FAILED);
        return APP_STATUS_OK;
    }

    if (strcmp(subcommand, "logout") == 0)
    {
        NFC_AUTH_Result_t authStatus;

        authStatus = NFC_AUTH_InvalidateSession(&g_nfcAuthHandle);
        written = snprintf(p_response, response_length,
                           (authStatus == NFC_AUTH_RESULT_OK) ? "nfc session cleared" : "nfc logout failed status=%u",
                           (unsigned int)authStatus);
        APP_RETURN_IF_FALSE((written >= 0), APP_STATUS_INIT_FAILED);
        return (authStatus == NFC_AUTH_RESULT_OK) ? APP_STATUS_OK : APP_STATUS_FATAL;
    }

    written = snprintf(p_response, response_length,
                       "unknown nfc command; use: status|init|uid|driver|auth|cmd|lp|wake|exchange|logout");
    APP_RETURN_IF_FALSE((written >= 0), APP_STATUS_INIT_FAILED);
    return APP_STATUS_INVALID_PARAM;
}
