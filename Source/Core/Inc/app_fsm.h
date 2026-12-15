#ifndef APP_FSM_H
#define APP_FSM_H

#ifdef __cplusplus
extern "C" {
#endif

#include "app_error.h"
#include "app_log.h"
#include "app_fsm_state_defs.h"
#include "app_clock.h"
#include "app_meter_storage.h"

typedef enum
{
    APP_FSM_COMPONENT_DEBUG = 0,
    APP_FSM_COMPONENT_HOUSEKEEPING,
    APP_FSM_COMPONENT_POWER,
    APP_FSM_COMPONENT_METER,
    APP_FSM_COMPONENT_NFC,
    APP_FSM_COMPONENT_AUX,
    APP_FSM_COMPONENT_NBIOT,
    APP_FSM_COMPONENT_SERVER,
    APP_FSM_COMPONENT_RTC,
    APP_FSM_COMPONENT_LPTIM,
    APP_FSM_COMPONENT_WATCHDOG,
    APP_FSM_COMPONENT_STORAGE,
    APP_FSM_COMPONENT_COUNT
} AppFsmComponentId_t;

typedef enum
{
    APP_FSM_DECISION_BOOT = 0,
    APP_FSM_DECISION_RUN_ACTIVE,
    APP_FSM_DECISION_ALLOW_IDLE,
    APP_FSM_DECISION_REQUIRE_SAFE
} AppFsmDecision_t;

typedef enum
{
    APP_FSM_CONTROL_RESET_BOOT = 1u
} AppFsmControlOp_t;

typedef struct
{
    AppFsmComponentId_t id;
    uint8_t initialized;
    uint8_t state;
    uint8_t busy;
    uint8_t eventPending;
    const char *p_name;
    uint32_t intervalMs;
    uint32_t runCount;
    uint32_t lastRunTickMs;
    uint32_t lastActionTickMs;
    AppStatus_t lastStatus;
} AppFsmComponentContext_t;

typedef struct
{
    AppFsmDecision_t decision;
    uint8_t currentState;
    uint8_t lastQueuedState;
    uint8_t lastDequeFromFront;
    uint8_t lowPowerRequested;
    uint32_t transitionCount;
    uint32_t processedMessageCount;
    uint32_t queueEmptyStopCount;
    uint32_t lastCommandTickMs;
    uint32_t lastStateTickMs;
    uint32_t lastCommandEventParam;
    uint32_t lastCommandParam0;
    uint32_t lastLoopDispatchCount;
    uint32_t loopCount;
} AppFsmSummary_t;

typedef struct
{
    uint8_t initialized;
    AppFsmComponentContext_t components[APP_FSM_COMPONENT_COUNT];
    AppFsmSummary_t summary;
} AppFsmContext_t;

AppStatus_t App_FsmInit(void);
AppStatus_t App_FsmRun(void);
AppStatus_t App_FsmQueueStateFront(uint8_t nextState, uint32_t eventParam, uint32_t param0);
AppStatus_t App_FsmQueueStateBack(uint8_t nextState, uint32_t eventParam, uint32_t param0);
AppStatus_t App_FsmRequestResetBoot(void);
AppStatus_t App_FsmGetNextMeterDueTime(AppDateTime_t *p_dueTime);
AppStatus_t App_FsmGetNextTxDueTime(AppDateTime_t *p_dueTime);

/* [TX-BY 2026-12-11] App_FsmGetNextTxDueTime 은 service/mgmt/qrep 3후보의
 * 최소값만 돌려주고 "누가 이겼는지" 를 버린다. 슬립 로그에서 tx(B) 시각의
 * 주체를 남기려면 승자까지 받는 Ex 판을 쓴다. 동률(같은 초)일 때는 비교가
 * <= 이므로 qrep > mgmt > service 순으로 이긴다. */
typedef enum
{
    APP_FSM_TX_DUE_BY_NONE = 0,
    APP_FSM_TX_DUE_BY_SERVICE,
    APP_FSM_TX_DUE_BY_MGMT,
    APP_FSM_TX_DUE_BY_QREP
} AppFsmTxDueBy_t;

AppStatus_t App_FsmGetNextTxDueTimeEx(AppDateTime_t *p_dueTime, AppFsmTxDueBy_t *p_dueBy);
/* [TX-BY] 진단용 개별 조회. 셋 다 부작용 없는 조회 전용이며, 정규화는
 * App_FsmGetNextTxDueTimeEx 가 담당한다(먼저 호출할 것). */
AppStatus_t App_FsmGetNextServiceDueTime(AppDateTime_t *p_dueTime);
AppStatus_t App_FsmGetNextMgmtDueTime(AppDateTime_t *p_dueTime);
AppStatus_t App_FsmGetNextQrepDueTime(AppDateTime_t *p_dueTime);

void App_FsmInvalidateRtcSchedules(void);
const AppFsmContext_t *App_FsmGetContext(void);
const AppFsmSummary_t *App_FsmGetSummary(void);
const AppFsmComponentContext_t *App_FsmGetComponent(AppFsmComponentId_t id);
const char *App_FsmGetComponentName(AppFsmComponentId_t id);
const char *App_FsmGetStateName(uint8_t state);
const char *App_FsmGetCurrentStateString(void);
AppFsmDecision_t App_FsmGetDecision(void);
const char *App_FsmGetDecisionString(void);
AppStatus_t App_FsmNfcCliExecute(const char *p_subcommand,
                                 char *p_response,
                                 uint16_t response_length);

AppStatus_t App_MeterInit(void);
AppStatus_t App_NfcInit(void);
/* [[PROBE-TAG]] p_logTag: 로그 구분자. 부팅="[[BootLiveTx]]", NFC 실시간="[[NfcRtProbe]]".
 * NULL 이면 "[[BootLiveTx]]" 로 폴백한다. */
#if (APP_STORAGE_MODE_ENABLE == APP_TRUE)
/* [STORAGE-MODE 0164] 출하 대기(창고) 모드 상태기. RAM 전용이다.
 * EEPROM/device config/cfgVersion 을 건드리지 않는다.
 *  - BOOT_PROBE : 부팅 직후, 리셋 원인으로 NORMAL/DORMANT 를 아직 정하지 않은 상태
 *  - NORMAL     : 기존과 완전히 동일한 동작
 *  - DORMANT    : 계량기 미연결(창고). 자동/주기 전송과 AlarmA/B 를 억제하고
 *                 wake 는 주기 WUT(1h) + NFC EXTI4 만 남긴다. */
typedef enum
{
    APP_FSM_STORAGE_MODE_BOOT_PROBE = 0,
    APP_FSM_STORAGE_MODE_NORMAL,
    APP_FSM_STORAGE_MODE_DORMANT
} AppFsmStorageMode_t;

AppFsmStorageMode_t App_FsmStorageModeGet(void);
uint8_t App_FsmStorageModeIsDormant(void);
uint8_t App_FsmStorageModeGateNbiotWake(void); /* TRUE = 이번 사이클 라디오 억제(DORMANT) */
void App_FsmStorageModeNotifyNfcTag(void);     /* NFC 태깅 = DORMANT 해제 경로 ⑤ */
#endif /* APP_STORAGE_MODE_ENABLE */

/* [NFC-ED-RESAMPLE 2026-12-15] ED 는 펄스가 아니라 레벨(active-low) 신호다.
 * STOP 복귀 직후 ED 레벨을 한 번 샘플링해, 에지 IRQ 를 놓친 태깅을 되살린다.
 * 이미 IRQ 가 래치돼 있으면(g_nfcIrqPending) 아무 것도 하지 않는다. 부작용 없음. */
void App_FsmNfcEdLevelResample(void);

AppStatus_t App_FsmMeterProbeNoStore(const char *p_logTag,
                                     AppMeterStorageRecord_t *p_liveRecord);
uint8_t App_FsmUsimHoldIsActive(void);
/* [[TERMINATED-HOLD]] 해지 유심 무기한 hold 여부(슬립 경로 AlarmB 무장 차단용) */
uint8_t App_FsmUsimHoldIsPermanent(void);
/* [[SUSPEND-HOLD]] hold 만료 시각(절대). 슬립 경로가 AlarmB 를 hold 만료에만
 * 무장할 때 사용한다. hold 비활성 또는 RTC 무효 hold 면 NOT_INITIALIZED. */
AppStatus_t App_FsmUsimHoldGetDeadline(AppDateTime_t *p_dueTime);
/* [[HOLD-KEEPALIVE]] hold 중 다음 wake = min(now+1h, 만료). 무기한 hold 는 NOT_INITIALIZED. */
AppStatus_t App_FsmUsimHoldGetNextWake(AppDateTime_t *p_dueTime);

#ifdef DEBUG
#define APP_FSM_DEBUG_PRINT(module, fmt, ...)                         \
    do                                                                 \
    {                                                                  \
        APP_LOGD((module), (fmt), ##__VA_ARGS__);                \
    } while (0)
#else
#define APP_FSM_DEBUG_PRINT(module, fmt, ...)                         \
    do                                                                 \
    {                                                                  \
    } while (0)
#endif

#ifdef __cplusplus
}
#endif

#endif /* APP_FSM_H */
