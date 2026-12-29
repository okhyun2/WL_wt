#include "app_system.h"
#include "app_maint_cli.h"
#include "main.h"

#include <string.h>
#include <stdio.h>

#include "app_build_config.h"
#include "app_clock.h"
#include "app_debug.h"
#include "app_gpio_lp.h"
#include "app_hw.h"
#include "app_log.h"
#include "app_fsm.h"
#include "app_msgq.h"
#include "app_selftest.h"
#include "nfc_ntag5_ntp53321.h"
#include "app_meter_storage.h"
#include "app_meter_server_format.h"
#include "app_nbiot.h"

wakeup_context_t g_wakeup_ctx = {0};
extern NFC_NTP53321_Handle_t g_nfcTagHandle;
extern RTC_HandleTypeDef hrtc;
AppBootInfo_t g_boot_info;

static AppSystemContext_t g_appSystemContext;
static AppGpioLpConfig_t g_appGpioLpConfig;
static char g_appSystemWakeString[64];

static void Print_BootInfo(AppBootInfo_t *pBootInfo);
static void App_SystemForceAdcFullOffBeforeStop(void);
static AppStatus_t App_SystemRestoreAdcAfterWakeFromStop(void);
static void App_SystemRollbackNfcStandbyIfNeeded(uint8_t standbyPrepareState);
static void App_SystemRecoverNfcAfterWake(uint8_t standbyPrepareState);
static AppStatus_t App_SystemRtcConfigureAlarmAForMetering(uint8_t *p_configured, AppDateTime_t *p_armedDue);
static AppStatus_t App_SystemRtcConfigureAlarmBForReporting(uint8_t *p_configured, AppDateTime_t *p_armedDue);

static uint8_t g_appSystemRtcBackupRecoveryApplied = APP_FALSE;

static void App_SystemRtcResetBackupDomain(void)
{
    SET_BIT(RCC->CSR, RCC_CSR_RTCRST);
    CLEAR_BIT(RCC->CSR, RCC_CSR_RTCRST);
}

static AppStatus_t App_SystemRtcWaitLseReady(uint32_t timeoutMs)
{
    uint32_t tickstart = HAL_GetTick();

    while (__HAL_RCC_GET_FLAG(RCC_FLAG_LSERDY) == RESET)
    {
        if ((HAL_GetTick() - tickstart) > timeoutMs)
        {
            return APP_STATUS_INIT_FAILED;
        }
    }

    return APP_STATUS_OK;
}

static void App_SystemRtcRecoverBackupDomainOnce(uint8_t forceReset)
{
    uint8_t resetNeeded = APP_FALSE;

    if (g_appSystemRtcBackupRecoveryApplied == APP_TRUE)
    {
        return;
    }

    if (forceReset == APP_TRUE)
    {
        resetNeeded = APP_TRUE;
    }
    else if (((RCC->CSR & RCC_CSR_RTCSEL) != RCC_CSR_RTCSEL_LSE) ||
             ((RCC->CSR & RCC_CSR_RTCEN) == 0u))
    {
        resetNeeded = APP_TRUE;
    }
    else
    {
        resetNeeded = APP_FALSE;
    }

    if (resetNeeded == APP_TRUE)
    {
        App_SystemRtcResetBackupDomain();
        g_appSystemRtcBackupRecoveryApplied = APP_TRUE;
    }
}

static const char *App_SystemBuildWakeupFlagString(uint32_t wakeFlags)
{
    static char wakeFlagString[96];
    uint8_t first;

    if (wakeFlags == WAKEUP_FLAG_NONE)
    {
        return "NONE";
    }

    wakeFlagString[0] = '\0';
    first = APP_TRUE;

#define APP_SYSTEM_APPEND_WAKE_FLAG(name_literal)                \
    do                                                           \
    {                                                            \
        if (first == APP_FALSE)                                  \
        {                                                        \
            (void)strncat(wakeFlagString, "|", sizeof(wakeFlagString) - strlen(wakeFlagString) - 1u); \
        }                                                        \
        (void)strncat(wakeFlagString, (name_literal), sizeof(wakeFlagString) - strlen(wakeFlagString) - 1u); \
        first = APP_FALSE;                                       \
    } while (0)

    #if 0 //TODO delete
    if ((wakeFlags & WAKEUP_FLAG_LPTIM1_ARR) != 0u)  { APP_SYSTEM_APPEND_WAKE_FLAG("LPTIM1_ARR"); }
    if ((wakeFlags & WAKEUP_FLAG_LPTIM1_CMP) != 0u)  { APP_SYSTEM_APPEND_WAKE_FLAG("LPTIM1_CMP"); }
    #endif
    if ((wakeFlags & WAKEUP_FLAG_RTC_ALARM_A) != 0u) { APP_SYSTEM_APPEND_WAKE_FLAG("RTC_ALARM_A"); }
    if ((wakeFlags & WAKEUP_FLAG_RTC_ALARM_B) != 0u) { APP_SYSTEM_APPEND_WAKE_FLAG("RTC_ALARM_B"); }
    if ((wakeFlags & WAKEUP_FLAG_RTC_WUT) != 0u)     { APP_SYSTEM_APPEND_WAKE_FLAG("RTC_WUT"); }
    if ((wakeFlags & WAKEUP_FLAG_EXTI_PIN0) != 0u)   { APP_SYSTEM_APPEND_WAKE_FLAG("EXTI0"); }
    if ((wakeFlags & WAKEUP_FLAG_EXTI_PIN1) != 0u)   { APP_SYSTEM_APPEND_WAKE_FLAG("EXTI1"); }
    if ((wakeFlags & WAKEUP_FLAG_EXTI_PIN2) != 0u)   { APP_SYSTEM_APPEND_WAKE_FLAG("EXTI2"); }
    if ((wakeFlags & WAKEUP_FLAG_EXTI_PIN3) != 0u)   { APP_SYSTEM_APPEND_WAKE_FLAG("EXTI3"); }
    if ((wakeFlags & WAKEUP_FLAG_EXTI_PIN4) != 0u)   { APP_SYSTEM_APPEND_WAKE_FLAG("EXTI4"); }
    if ((wakeFlags & WAKEUP_FLAG_EXTI_PIN5) != 0u)   { APP_SYSTEM_APPEND_WAKE_FLAG("EXTI5"); }
    if ((wakeFlags & WAKEUP_FLAG_EXTI_PIN6) != 0u)   { APP_SYSTEM_APPEND_WAKE_FLAG("EXTI6"); }
    if ((wakeFlags & WAKEUP_FLAG_EXTI_PIN7) != 0u)   { APP_SYSTEM_APPEND_WAKE_FLAG("EXTI7"); }
    if ((wakeFlags & WAKEUP_FLAG_EXTI_PIN8) != 0u)   { APP_SYSTEM_APPEND_WAKE_FLAG("EXTI8"); }
    if ((wakeFlags & WAKEUP_FLAG_EXTI_PIN9) != 0u)   { APP_SYSTEM_APPEND_WAKE_FLAG("EXTI9"); }
    if ((wakeFlags & WAKEUP_FLAG_EXTI_PIN10) != 0u)  { APP_SYSTEM_APPEND_WAKE_FLAG("EXTI10"); }
    if ((wakeFlags & WAKEUP_FLAG_EXTI_PIN11) != 0u)  { APP_SYSTEM_APPEND_WAKE_FLAG("EXTI11"); }
    if ((wakeFlags & WAKEUP_FLAG_EXTI_PIN12) != 0u)  { APP_SYSTEM_APPEND_WAKE_FLAG("EXTI12"); }
    if ((wakeFlags & WAKEUP_FLAG_EXTI_PIN13) != 0u)  { APP_SYSTEM_APPEND_WAKE_FLAG("EXTI13"); }
    if ((wakeFlags & WAKEUP_FLAG_EXTI_PIN14) != 0u)  { APP_SYSTEM_APPEND_WAKE_FLAG("EXTI14"); }
    if ((wakeFlags & WAKEUP_FLAG_EXTI_PIN15) != 0u)  { APP_SYSTEM_APPEND_WAKE_FLAG("EXTI15"); }

#undef APP_SYSTEM_APPEND_WAKE_FLAG

    return wakeFlagString;
}


    #if 0 //TODO delete
static void handle_lptim1_wakeup(uint32_t flags)
{
    if (flags & WAKEUP_FLAG_LPTIM1_ARR) {
        /* Auto-Reload Match: 주기적 타이머 처리 */
        App_SystemHandleLptim1AutoReloadMatchCallback();
    }
    
    if (flags & WAKEUP_FLAG_LPTIM1_CMP) {
        /* Compare Match: 스케줄된 이벤트 처리 */
        // 예: scheduled_event_execute();
    }
}
    #endif

static void handle_rtc_alarm_wakeup(uint32_t flags)
{
    uint32_t rtcAlarmFlags;
    uint8_t handled = APP_FALSE;

    rtcAlarmFlags = flags & WAKEUP_MASK_RTC_ALARM;
    if (rtcAlarmFlags == 0u)
    {
        return;
    }

    g_appSystemContext.pendingRtcAlarmFlags |= rtcAlarmFlags;
    g_appSystemContext.lastRtcAlarmFlags = rtcAlarmFlags;

    if ((rtcAlarmFlags & WAKEUP_FLAG_RTC_ALARM_A) != 0u)
    {
        g_appSystemContext.rtcAlarmAWakeEventCount++;
        handled = APP_TRUE;
        APP_LOGN("LP",
                 "[Wake] AlarmA count=%lu",
                 (unsigned long)g_appSystemContext.rtcAlarmAWakeEventCount);
    }

    if ((rtcAlarmFlags & WAKEUP_FLAG_RTC_ALARM_B) != 0u)
    {
        g_appSystemContext.rtcAlarmBWakeEventCount++;
        handled = APP_TRUE;
        APP_LOGN("LP",
                 "[Wake] AlarmB count=%lu",
                 (unsigned long)g_appSystemContext.rtcAlarmBWakeEventCount);
    }

    if (handled == APP_TRUE)
    {
        App_SystemHandleRtcCallBack();
    }
}

static void handle_rtc_wut_wakeup(void)
{
    g_appSystemContext.lastRtcAlarmFlags = WAKEUP_FLAG_RTC_WUT;
    APP_LOGN("CLK", "[Wake] WUT rtc source=%s",
             App_ClockRtcSourceToString(App_ClockGetActiveRtcSource()));

    App_SystemHandleRtcCallBack();
}

static void handle_exti_wakeup(uint32_t flags)
{
    /* 각 핀을 개별적으로 처리 */
    for (uint8_t pin = 0; pin <= 15; pin++) {
        uint32_t pin_flag = (WAKEUP_FLAG_EXTI_PIN0 << pin);
        if (flags & pin_flag) {
            /* 해당 핀 인터럽트 처리 */
            App_SystemHandleExtiCallBack(1u<<pin);
        }
    }
}

void debug_print_wakeup_info(void)
{
    APP_LOGD("SYS", "source cnt: %d", g_wakeup_ctx.source_count);
    if (g_wakeup_ctx.source_count > 0)
    {
        APP_LOGD("SYS", "  Multiple wakeup sources detected: %d", g_wakeup_ctx.source_count);
        APP_LOGD("SYS", "  Processed flags: 0x%08lX", g_wakeup_ctx.processed_flags);
    #if 0 //TODO delete
        APP_LOGD("SYS", "  Raw registers - LPTIM: 0x%08lX, RTC: 0x%08lX, EXTI: 0x%08lX",
                 g_wakeup_ctx.raw_lptim_isr, g_wakeup_ctx.raw_rtc_isr, g_wakeup_ctx.raw_exti_pr);
    #endif
        APP_LOGD("SYS", "  Raw registers - RTC: 0x%08lX, EXTI: 0x%08lX",
                 g_wakeup_ctx.raw_rtc_isr, g_wakeup_ctx.raw_exti_pr);
    }
}

void wakeup_process_all_pending(void)
{
    __DSB();    // Data Synchronization Barrier
    __ISB();    // Instruction Synchronization Barrier

    /* Race Condition 방지: 플래그를 로컬 변수로 안전하게 복사 */
    __disable_irq();
    uint32_t pending_flags = g_wakeup_ctx.pending_flags;
    g_wakeup_ctx.pending_flags = WAKEUP_FLAG_NONE;
    __enable_irq();

    /* 처리할 플래그가 없으면 즉시 반환 */
    if (pending_flags == WAKEUP_FLAG_NONE) {
        return;
    }

    g_wakeup_ctx.processed_flags = WAKEUP_FLAG_NONE;

    APP_LOGN("LP",
             "[Wake] flags=0x%08lX(%s) rtc=0x%08lX exti=0x%08lX",
             (unsigned long)pending_flags,
             App_SystemBuildWakeupFlagString(pending_flags),
             (unsigned long)g_wakeup_ctx.raw_rtc_isr,
             (unsigned long)g_wakeup_ctx.raw_exti_pr);

    /* 소스 개수 계산 */
    uint32_t temp = pending_flags;
    g_wakeup_ctx.source_count = 0;
    while (temp) {
        g_wakeup_ctx.source_count += (temp & 1U);
        temp >>= 1;
    }

    /* 모든 소스를 순회하며 처리 (중간에 return 없이 전체 검사) */

    #if 0 //TODO delete
    /* LPTIM1 처리 */
    if (pending_flags & WAKEUP_MASK_LPTIM1) {
        handle_lptim1_wakeup(pending_flags & WAKEUP_MASK_LPTIM1);
        g_wakeup_ctx.processed_flags |= (pending_flags & WAKEUP_MASK_LPTIM1);
    }
    #endif

    /* RTC Alarm 처리 */
    if (pending_flags & WAKEUP_MASK_RTC_ALARM) {
        handle_rtc_alarm_wakeup(pending_flags & WAKEUP_MASK_RTC_ALARM);
        g_wakeup_ctx.processed_flags |= (pending_flags & WAKEUP_MASK_RTC_ALARM);
    }

    /* RTC Wakeup Timer 처리 */
    if (pending_flags & WAKEUP_FLAG_RTC_WUT) {
        handle_rtc_wut_wakeup();
        g_wakeup_ctx.processed_flags |= WAKEUP_FLAG_RTC_WUT;
    }

    /* 모든 EXTI 핀 처리 */
    uint32_t exti_flags = pending_flags & (WAKEUP_MASK_EXTI0_1 | WAKEUP_MASK_EXTI2_3 | WAKEUP_MASK_EXTI4_15);
    if (exti_flags) {
        handle_exti_wakeup(exti_flags);
        g_wakeup_ctx.processed_flags |= exti_flags;
    }

    APP_LOGD("LP",
             "Wake processed flags=0x%08lX(%s) source_count=%u",
             (unsigned long)g_wakeup_ctx.processed_flags,
             App_SystemBuildWakeupFlagString(g_wakeup_ctx.processed_flags),
             (unsigned int)g_wakeup_ctx.source_count);

    /* 미처리 플래그 확인 */
    uint32_t unhandled = pending_flags & ~g_wakeup_ctx.processed_flags;
    if (unhandled)
    {
        APP_LOGD("LP", "Wake unhandled flags=0x%08lX(%s)",
                 (unsigned long)unhandled,
                 App_SystemBuildWakeupFlagString(unhandled));
        /* 예상치 못한 wakeup 소스 처리 또는 오류 처리 */
        Error_Handler();
    }
}

///////////////////////////////////////////////////////

static const char *App_SystemBuildWakeSourceString(uint32_t wakeMask)
{
    uint8_t first;

    if (wakeMask == APP_SYSTEM_WAKE_SRC_NONE)
    {
        return "NONE";
    }

    g_appSystemWakeString[0] = '\0';
    first = APP_TRUE;

#define APP_SYSTEM_APPEND_WAKE(name_literal)                     \
    do                                                           \
    {                                                            \
        if (first == APP_FALSE)                                  \
        {                                                        \
            (void)strncat(g_appSystemWakeString, "|", sizeof(g_appSystemWakeString) - strlen(g_appSystemWakeString) - 1u); \
        }                                                        \
        (void)strncat(g_appSystemWakeString, (name_literal), sizeof(g_appSystemWakeString) - strlen(g_appSystemWakeString) - 1u); \
        first = APP_FALSE;                                       \
    } while (0)

    if ((wakeMask & APP_SYSTEM_WAKE_SRC_NBIOT_RI) != 0u)
    {
        APP_SYSTEM_APPEND_WAKE("NBIOT_RI");
    }

    if ((wakeMask & APP_SYSTEM_WAKE_SRC_NFC_ED) != 0u)
    {
        APP_SYSTEM_APPEND_WAKE("NFC_ED");
    }

    if ((wakeMask & APP_SYSTEM_WAKE_SRC_REED) != 0u)
    {
        APP_SYSTEM_APPEND_WAKE("REED");
    }

    if ((wakeMask & APP_SYSTEM_WAKE_SRC_RTC) != 0u)
    {
        APP_SYSTEM_APPEND_WAKE("RTC");
    }

    #if 0 //TODO delete
    if ((wakeMask & APP_SYSTEM_WAKE_SRC_LPTIM) != 0u)
    {
        APP_SYSTEM_APPEND_WAKE("LPTIM");
    }
    #endif

    if ((wakeMask & APP_SYSTEM_WAKE_SRC_DEBUG_DRYRUN) != 0u)
    {
        APP_SYSTEM_APPEND_WAKE("DEBUG_DRYRUN");
    }

    if ((wakeMask & APP_SYSTEM_WAKE_SRC_UNKNOWN) != 0u)
    {
        APP_SYSTEM_APPEND_WAKE("UNKNOWN");
    }

#undef APP_SYSTEM_APPEND_WAKE

    return g_appSystemWakeString;
}

static void App_SystemResetStopQualification(void)
{
    g_appSystemContext.stopQualificationCount = 0u;
}

static AppStatus_t App_SystemRtcOpenBackupDomain(void)
{
    uint32_t timeoutLoops;

    __HAL_RCC_PWR_CLK_ENABLE();
    SET_BIT(PWR->CR, PWR_CR_DBP);

    timeoutLoops = APP_SYSTEM_RTC_TIMEOUT_LOOPS;
    while (((PWR->CR & PWR_CR_DBP) == 0u) && (timeoutLoops > 0u))
    {
        timeoutLoops--;
    }

    APP_RETURN_IF_FALSE((PWR->CR & PWR_CR_DBP) != 0u, APP_STATUS_INIT_FAILED);
    return APP_STATUS_OK;
}

static void App_SystemRtcWriteProtectionDisable(void)
{
    RTC->WPR = APP_SYSTEM_RTC_WPR_KEY1;
    RTC->WPR = APP_SYSTEM_RTC_WPR_KEY2;
}

static void App_SystemRtcWriteProtectionEnable(void)
{
    RTC->WPR = 0xFFu;
}

static AppStatus_t App_SystemRtcWaitFlagSet(uint32_t flagMask)
{
    uint32_t timeoutLoops;

    timeoutLoops = APP_SYSTEM_RTC_TIMEOUT_LOOPS;
    while (((RTC->ISR & flagMask) == 0u) && (timeoutLoops > 0u))
    {
        timeoutLoops--;
    }

    APP_RETURN_IF_FALSE((RTC->ISR & flagMask) != 0u, APP_STATUS_INIT_FAILED);
    return APP_STATUS_OK;
}

static AppStatus_t App_SystemRtcInitBase(void)
{
    AppStatus_t status;
    uint32_t asyncPrediv, syncPrediv;

    status = App_SystemRtcOpenBackupDomain();
    if (status != APP_STATUS_OK) return status;

    /* LSE 강제 전환/블로킹 대기 로직 제거: 현재 클럭 소스를 그대로 신뢰함.
       소스 전환은 App_ClockBootStartLsiFirst/PollLseAndSwitchIfReady가 전담 */
    if (App_ClockGetActiveRtcSource() == APP_RTC_CLOCK_SOURCE_LSE)
    {
        asyncPrediv = APP_RTC_LSE_ASYNC_PREDIV;
        syncPrediv  = APP_RTC_LSE_SYNC_PREDIV;
    }
    else
    {
        asyncPrediv = APP_RTC_LSI_ASYNC_PREDIV;
        syncPrediv  = APP_RTC_LSI_SYNC_PREDIV;
    }

    if ((RTC->ISR & RTC_ISR_INITS) == 0u)
    {
        App_SystemRtcWriteProtectionDisable();
        SET_BIT(RTC->ISR, RTC_ISR_INIT);
        status = App_SystemRtcWaitFlagSet(RTC_ISR_INITF);
        if (status != APP_STATUS_OK)
        {
            App_SystemRtcWriteProtectionEnable();
            return status;
        }

        CLEAR_BIT(RTC->CR, RTC_CR_FMT | RTC_CR_WUTE | RTC_CR_WUTIE);
        RTC->PRER = ((asyncPrediv << RTC_PRER_PREDIV_A_Pos) & RTC_PRER_PREDIV_A) |
                    ((syncPrediv  << RTC_PRER_PREDIV_S_Pos) & RTC_PRER_PREDIV_S);
        RTC->TR = 0u;
        RTC->DR = (1u << RTC_DR_WDU_Pos) | (1u << RTC_DR_MU_Pos) | (1u << RTC_DR_DU_Pos);
        CLEAR_BIT(RTC->ISR, RTC_ISR_INIT);
        App_SystemRtcWriteProtectionEnable();
    }

    return APP_STATUS_OK;
}

static AppStatus_t App_SystemRtcConfigureWakeupTimerSeconds(uint32_t wakeupSeconds,
                                                            uint32_t *pWakeupSeconds)
{
    AppStatus_t status;

    APP_RETURN_IF_FALSE(wakeupSeconds != 0u, APP_STATUS_INVALID_PARAM);
    APP_RETURN_IF_FALSE(wakeupSeconds <= 0x10000u, APP_STATUS_INVALID_PARAM);

    status = App_SystemRtcInitBase();
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    App_SystemRtcWriteProtectionDisable();
    CLEAR_BIT(RTC->CR, RTC_CR_WUTE | RTC_CR_WUTIE);
    status = App_SystemRtcWaitFlagSet(RTC_ISR_WUTWF);
    if (status != APP_STATUS_OK)
    {
        App_SystemRtcWriteProtectionEnable();
        return status;
    }

    CLEAR_BIT(RTC->ISR, RTC_ISR_WUTF);
    EXTI->PR = EXTI_PR_PIF20;
    RTC->WUTR = (wakeupSeconds - 1u) & RTC_WUTR_WUT;
    MODIFY_REG(RTC->CR, RTC_CR_WUCKSEL, RTC_CR_WUCKSEL_2);
    SET_BIT(RTC->CR, RTC_CR_WUTIE | RTC_CR_WUTE);
    App_SystemRtcWriteProtectionEnable();

    if (pWakeupSeconds != NULL)
    {
        *pWakeupSeconds = wakeupSeconds;
    }
    return APP_STATUS_OK;
}

static uint8_t s_deviceOffsetApplied = APP_FALSE;

/* [WUT-EWDT 2026-12-11] 외부 워치독(TPL5010, REXT=150k) tIP≈5400s.
 * MCU 가 DONE(PB5) 을 먹여야 카운트가 리셋되고 WAKE 핀은 미연결이므로,
 * STOP 이 tIP 를 넘기면 무조건 NRST 리셋이다. 종전에는 알람(A/B)이 하나라도
 * 무장되면 주기 WUT 를 껐기 때문에, 검침/보고 주기를 2h 이상으로 설정하면
 * 90분마다 리셋이 발생했다. 이제 알람 간격이 길면 주기 WUT 를 함께 무장한다.
 *  - APP_WUT_EWDT_TIP_SEC   : TPL5010 tIP (하드웨어 고정, REXT 150k -> ~5400s)
 *  - APP_WUT_EWDT_MARGIN_SEC: tIP 대비 소프트웨어 안전 여유
 *  - APP_WUT_EWDT_WUT_SEC   : 실제 무장하는 주기 WUT 초 (= tIP - 여유)
 *  - APP_WUT_EWDT_GUARD_SEC : 다음 알람이 이보다 늦으면 WUT 무장. WUT_SEC 와 같은
 *      값이므로 "WUT 가 알람보다 먼저 깨어나는 경우에만" 무장된다(불필요 무장 제거).
 *  - APP_WUT_EWDT_ALWAYS_ARM: APP_TRUE 면 알람 유무와 무관하게 항상 무장 */
#define APP_WUT_EWDT_TIP_SEC        (5400u)
#define APP_WUT_EWDT_MARGIN_SEC     (900u)
#define APP_WUT_EWDT_WUT_SEC        (APP_WUT_EWDT_TIP_SEC - APP_WUT_EWDT_MARGIN_SEC)
#define APP_WUT_EWDT_GUARD_SEC      (APP_WUT_EWDT_WUT_SEC)
#define APP_WUT_EWDT_ALWAYS_ARM     (APP_FALSE)

/* [WUT-EWDT 2026-12-14] 컴파일 타임 안전 검사.
 * WUT 1회 + 지터 + 장치 고정 오프셋이 tIP 에 닿으면 매 슬립 NRST 리셋이다.
 * TPL5010(SNAS651A) tIP 오차: 설정 정확도 ±0.6%(REXT 정밀도 제외) + 오실레이터
 * ±0.5%, REXT 1% 사용 시 구간 오차 약 -2.2%%/+2.2%% (데이터시트 8.5.5 예시).
 * -> 최악 tIP ~= 5400 * 0.973 ~= 5254s. WUT_MAX 4570s 는 여유 684s(13%%) 이다. */
#define APP_WUT_EWDT_WUT_MAX_SEC    (APP_WUT_EWDT_WUT_SEC + \
                                     APP_NBIOT_XMIT_JITTER_MAX_SEC + \
                                     APP_NBIOT_XMIT_OFFSET_MAX_SEC)
#if (APP_WUT_EWDT_WUT_SEC == 0u)
#error "APP_WUT_EWDT_WUT_SEC must be greater than zero"
#endif
#if (APP_WUT_EWDT_WUT_MAX_SEC >= APP_WUT_EWDT_TIP_SEC)
#error "WUT + jitter + offset >= TPL5010 tIP : EWDT reset risk"
#endif

/* [WUT-EWDT] StopEnter 에서 계산한 계획. 로그와 실제 무장이 같은 값을 쓰도록 보관한다. */
static uint8_t  s_appWutPlanValid   = APP_FALSE;
static uint8_t  s_appWutPlanOffset  = APP_FALSE;
static uint32_t s_appWutPlanSeconds = 0u;
/* [WUT-EWDT 2026-12-14] 계획 초가 tIP 안전 상한으로 잘렸는지(로그/진단용). */
static uint8_t  s_appWutPlanCapped  = APP_FALSE;
/* [TX-BY] StopEnter 에서 산출한 전송 주체/첫 wake 주체(아래 SleepSchedule 줄이 재사용). */
static const char *s_appTxByName  = "n/a";
static const char *s_appFirstWake = "n/a";

/* [WUT-EWDT] 주기 WUT 초를 "계산만" 한다(무장 없음).
 * App_SystemRtcConfigureWakeupTimer 와 동일한 식을 쓴다(장치 고정 오프셋 최초 1회 +
 * 이후 매번 지터). 슬립 경로는 로그를 무장보다 먼저 찍으므로 분리가 필요하다. */
static uint32_t App_SystemRtcWakeupTimerPlanSeconds(uint8_t *p_offsetConsumed)
{
    uint32_t wakeupSeconds;
    uint32_t deviceHash;
    uint32_t jitterSeconds;

    s_appWutPlanCapped = APP_FALSE;

    if (p_offsetConsumed != NULL)
    {
        *p_offsetConsumed = APP_FALSE;
    }

#if (APP_EPC_TEST_MODE_ENABLE == APP_TRUE) && (APP_EPC_ACTIVE_TEST_ID == 3u)
    wakeupSeconds = (APP_EPC_TEST3_SELFDIAG_PERIOD_SEC * 1000u + 999u) / 1000u;
    if (wakeupSeconds == 0u)
    {
        wakeupSeconds = 1u;
    }
#else
    wakeupSeconds = (APP_RTC_WAKEUP_PERIOD_MS + 999u) / 1000u;
    if (wakeupSeconds == 0u)
    {
        wakeupSeconds = 1u;
    }

    deviceHash = App_ClockGetDeviceUidHash();
    jitterSeconds = (deviceHash ^ HAL_GetTick() ^ (RTC->SSR)) %
                    (APP_NBIOT_XMIT_JITTER_MAX_SEC + 1u);
    wakeupSeconds += jitterSeconds;

    if (s_deviceOffsetApplied == APP_FALSE)
    {
        wakeupSeconds += deviceHash % (APP_NBIOT_XMIT_OFFSET_MAX_SEC + 1u);
        if (p_offsetConsumed != NULL)
        {
            *p_offsetConsumed = APP_TRUE;
        }
    }
#endif

    /* [WUT-EWDT 2026-12-14] tIP 안전 상한 클램프.
     * APP_RTC_WAKEUP_PERIOD_MS 를 APP_WUT_EWDT_WUT_SEC 보다 크게 잡은 설정(주기
     * fallback 경로 포함)이 그대로 무장되면 매 슬립이 EWDT 리셋이 된다. 계산 경로와
     * 무관하게 여기서 한 번 더 자른다. */
    if (wakeupSeconds > APP_WUT_EWDT_WUT_SEC)
    {
        wakeupSeconds = APP_WUT_EWDT_WUT_SEC;
        s_appWutPlanCapped = APP_TRUE;
    }
    return wakeupSeconds;
}

/* [WUT-EWDT] 계획한 초로 그대로 무장하고, 1회성 장치 오프셋 소모를 확정한다. */
static AppStatus_t App_SystemRtcArmWakeupTimerPlanned(uint32_t plannedSeconds,
                                                     uint8_t offsetConsumed,
                                                     uint32_t *pWakeupSeconds)
{
    if (offsetConsumed == APP_TRUE)
    {
        s_deviceOffsetApplied = APP_TRUE;
    }
    return App_SystemRtcConfigureWakeupTimerSeconds(plannedSeconds, pWakeupSeconds);
}

/* [TX-BY] due 시각을 "YYYY-MM-DD HH:MM:SS" 로 포맷한다. 미확정이면 "n/a". */
static const char *App_SystemFormatDueStr(const AppDateTime_t *p_due,
                                         uint8_t ok,
                                         char *p_buf,
                                         uint32_t bufLen)
{
    if ((p_due == NULL) || (p_buf == NULL) || (bufLen == 0u) || (ok != APP_TRUE))
    {
        return "n/a";
    }
    (void)snprintf(p_buf, (size_t)bufLen, "%02lu/%02lu %02lu:%02lu:%02lu",
                   (unsigned long)p_due->month, (unsigned long)p_due->day,
                   (unsigned long)p_due->hour, (unsigned long)p_due->minute,
                   (unsigned long)p_due->second);
    return p_buf;
}

static AppStatus_t App_SystemRtcConfigureWakeupTimer(uint32_t *pWakeupSeconds)
{
    uint32_t wakeupSeconds;
    uint32_t deviceHash;
    uint32_t jitterSeed;
    uint32_t jitterSeconds;

#if (APP_EPC_TEST_MODE_ENABLE == APP_TRUE) && (APP_EPC_ACTIVE_TEST_ID == 3u)
    /* [[EPC TEST3]] RTC 시각이 무효(NB-IoT 미동작으로 네트워크 시각 동기화 실패)해도
     * 고정 10초 폴백 주기를 강제 적용한다. 이렇게 해야 NB-IoT가 붙지 않는 상황에서도
     * WUT 단독 웨이크가 매 10초마다 발생하여 자기진단(self-diag)이 매 웨이크마다
     * 수행된다는 TEST3 요건을 만족시킬 수 있다.
     * 시험 재현성을 위해 device offset/jitter는 적용하지 않는다. */
    wakeupSeconds = (APP_EPC_TEST3_SELFDIAG_PERIOD_SEC * 1000u + 999u) / 1000u;
    if (wakeupSeconds == 0u)
    {
        wakeupSeconds = 1u;
    }

    APP_LOGD("RTC", "[TEST3] force WUT=%lus (no uid/jitter)",
             (unsigned long)wakeupSeconds);

    return App_SystemRtcConfigureWakeupTimerSeconds(wakeupSeconds, pWakeupSeconds);
#else
    wakeupSeconds = (APP_RTC_WAKEUP_PERIOD_MS + 999u) / 1000u;
    if (wakeupSeconds == 0u)
    {
        wakeupSeconds = 1u;
    }

    deviceHash = App_ClockGetDeviceUidHash();

    jitterSeed = deviceHash ^ HAL_GetTick() ^ (RTC->SSR);
    jitterSeconds = jitterSeed % (APP_NBIOT_XMIT_JITTER_MAX_SEC + 1u);

    if (s_deviceOffsetApplied == APP_FALSE)
    {
        uint32_t fixedOffset = deviceHash % (APP_NBIOT_XMIT_OFFSET_MAX_SEC + 1u);
        wakeupSeconds += fixedOffset;
        s_deviceOffsetApplied = APP_TRUE;

        APP_LOGD("LP", "RTC WUT initial device offset applied: %lu sec (uidHash=0x%08lX)",
                 (unsigned long)fixedOffset, (unsigned long)deviceHash);
    }

    wakeupSeconds += jitterSeconds;

    return App_SystemRtcConfigureWakeupTimerSeconds(wakeupSeconds, pWakeupSeconds);
#endif
}

/* [[SUSPEND-HOLD]] RTC 알람 해제 - 정지/해지 유심 hold 기간 중 불필요한
 * 알람(주기 미터 검침 AlarmA 등)을 해제해 wake 자체를 막는다. 재무장은
 * hold 해제 후 기존 스케줄 경로(슬립 진입 직전 Configure)에서 자동 수행된다. */
AppStatus_t App_SystemRtcAlarmDisarm(uint32_t alarmId, const char *p_label)
{
    APP_RETURN_IF_FALSE((alarmId == RTC_ALARM_A) || (alarmId == RTC_ALARM_B), APP_STATUS_INVALID_PARAM);
    APP_RETURN_IF_FALSE(p_label != NULL, APP_STATUS_INVALID_PARAM);

    if (App_SystemRtcInitBase() != APP_STATUS_OK)
    {
        return APP_STATUS_INIT_FAILED;
    }

    if (HAL_RTC_DeactivateAlarm(&hrtc, alarmId) != HAL_OK)
    {
        APP_LOGW("RTC", "[AlarmDisarm] %s deactivate failed", p_label);
        return APP_STATUS_INIT_FAILED;
    }

    if (alarmId == RTC_ALARM_A)
    {
        __HAL_RTC_ALARM_EXTI_CLEAR_FLAG();
        __HAL_RTC_ALARM_CLEAR_FLAG(&hrtc, RTC_FLAG_ALRAF);
    }
    else
    {
        __HAL_RTC_ALARM_EXTI_CLEAR_FLAG();
        __HAL_RTC_ALARM_CLEAR_FLAG(&hrtc, RTC_FLAG_ALRBF);
    }

    APP_LOGN("RTC", "[AlarmDisarm] %s disarmed (hold active)", p_label);
    return APP_STATUS_OK;
}

static AppStatus_t App_SystemRtcConfigureAlarmInternal(const AppDateTime_t *p_dueTime,
                                                       uint32_t alarmId,
                                                       const char *p_label)
{
    RTC_AlarmTypeDef alarm;
    AppDateTime_t dueTimeLocal;

    APP_RETURN_IF_FALSE((p_dueTime != NULL) && (p_label != NULL), APP_STATUS_INVALID_PARAM);

    /* [ALARM-PRIORITY 2026-11-10] 과거 시각 무장 금지.
     * 실측(11-09): NFC 루프 중 재무장이 과거 nextDue(18:07:05/18:11:47)를 그대로
     * 무장해 알람이 "죽은" 상태로 남아 1h53m 지연을 유발. 과거 시각이 들어오면
     * 단안 퓨즈(현재+60s)로 무장해 즉시 웨이크시키고, 발화 시 consume/checkdue
     * 경로에서 스케줄이 정상 전진된다. */
    {
        AppDateTime_t now;
        uint32_t dueSec;
        uint32_t nowSec;

        if ((RTC_GetTime(&now) == APP_STATUS_OK) &&
            (p_dueTime->day == now.day))
        {
            dueSec = ((uint32_t)p_dueTime->hour * 3600u) +
                     ((uint32_t)p_dueTime->minute * 60u) +
                     (uint32_t)p_dueTime->second;
            nowSec = ((uint32_t)now.hour * 3600u) +
                     ((uint32_t)now.minute * 60u) +
                     (uint32_t)now.second;
            if (dueSec <= (nowSec + 2u))
            {
                dueTimeLocal = now;
                dueTimeLocal.minute = 0u;
                dueTimeLocal.second = 0u;
                dueTimeLocal.hour = now.hour;
                if ((now.minute + 1u) >= 60u)
                {
                    dueTimeLocal.minute = 0u;
                    dueTimeLocal.hour = (now.hour + 1u) % 24u;
                }
                else
                {
                    dueTimeLocal.minute = now.minute + 1u;
                }
                APP_LOGW("RTC", "[AlarmGuard] %s past-due re-arm %02lu:%02lu:%02lu -> fuse +%umin (%02lu:%02lu:%02lu)",
                         p_label,
                         (unsigned long)p_dueTime->hour, (unsigned long)p_dueTime->minute,
                         (unsigned long)p_dueTime->second,
                         (unsigned int)(dueTimeLocal.hour * 60u + dueTimeLocal.minute - now.hour * 60u - now.minute),
                         (unsigned long)dueTimeLocal.hour,
                         (unsigned long)dueTimeLocal.minute,
                         (unsigned long)dueTimeLocal.second);
                p_dueTime = &dueTimeLocal;
            }
        }
    }

    if (App_SystemRtcInitBase() != APP_STATUS_OK)
    {
        return APP_STATUS_INIT_FAILED;
    }

    (void)memset(&alarm, 0, sizeof(alarm));
    alarm.AlarmTime.Hours = p_dueTime->hour;
    alarm.AlarmTime.Minutes = p_dueTime->minute;
    alarm.AlarmTime.Seconds = p_dueTime->second;
    alarm.AlarmTime.TimeFormat = RTC_HOURFORMAT12_AM;
    alarm.AlarmTime.SubSeconds = 0u;
    alarm.AlarmTime.SecondFraction = 0u;
    alarm.AlarmTime.DayLightSaving = RTC_DAYLIGHTSAVING_NONE;
    alarm.AlarmTime.StoreOperation = RTC_STOREOPERATION_RESET;
    alarm.AlarmMask = RTC_ALARMMASK_NONE;
    alarm.AlarmSubSecondMask = RTC_ALARMSUBSECONDMASK_ALL;
    alarm.AlarmDateWeekDaySel = RTC_ALARMDATEWEEKDAYSEL_DATE;
    alarm.AlarmDateWeekDay = p_dueTime->day;
    alarm.Alarm = alarmId;

    if (HAL_RTC_DeactivateAlarm(&hrtc, alarmId) != HAL_OK)
    {
        return APP_STATUS_INIT_FAILED;
    }

    __HAL_RTC_ALARM_EXTI_CLEAR_FLAG();
    if (alarmId == RTC_ALARM_A)
    {
        __HAL_RTC_ALARM_CLEAR_FLAG(&hrtc, RTC_FLAG_ALRAF);
    }
    else
    {
        __HAL_RTC_ALARM_CLEAR_FLAG(&hrtc, RTC_FLAG_ALRBF);
    }

    APP_RETURN_IF_FALSE(HAL_RTC_SetAlarm_IT(&hrtc, &alarm, RTC_FORMAT_BIN) == HAL_OK,
                        APP_STATUS_INIT_FAILED);

    APP_LOGD("RTC", "%s set %02u/%02u %02u:%02u:%02u",
             p_label,
             (unsigned int)p_dueTime->month,
             (unsigned int)p_dueTime->day,
             (unsigned int)p_dueTime->hour,
             (unsigned int)p_dueTime->minute,
             (unsigned int)p_dueTime->second);
    return APP_STATUS_OK;
}

static AppStatus_t App_SystemRtcConfigureAlarmAForMetering(uint8_t *p_configured, AppDateTime_t *p_armedDue)
{
    AppDateTime_t dueTime;
    AppStatus_t status;

    APP_RETURN_IF_FALSE(p_configured != NULL, APP_STATUS_INVALID_PARAM);
    *p_configured = APP_FALSE;

    status = App_FsmGetNextMeterDueTime(&dueTime);
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    status = App_SystemRtcConfigureAlarmInternal(&dueTime, RTC_ALARM_A, "[AlarmA(meter)]");
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    if (p_armedDue != NULL)
    {
        *p_armedDue = dueTime;  /* 퓨즈 보정 반영된 실무장 시각 */
    }
    *p_configured = APP_TRUE;
    return APP_STATUS_OK;
}

static AppStatus_t App_SystemRtcConfigureAlarmBForReporting(uint8_t *p_configured, AppDateTime_t *p_armedDue)
{
    AppDateTime_t dueTime;
    AppStatus_t status;

    APP_RETURN_IF_FALSE(p_configured != NULL, APP_STATUS_INVALID_PARAM);
    *p_configured = APP_FALSE;

    status = App_FsmGetNextTxDueTime(&dueTime);
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    status = App_SystemRtcConfigureAlarmInternal(&dueTime, RTC_ALARM_B, "[AlarmB(tx)]");
    APP_RETURN_IF_FALSE(status == APP_STATUS_OK, status);

    if (p_armedDue != NULL)
    {
        *p_armedDue = dueTime;  /* 퓨즈 보정 반영된 실무장 시각 */
    }
    *p_configured = APP_TRUE;
    return APP_STATUS_OK;
}


static void App_SystemRtcDisableWakeupTimer(void)
{
    App_SystemRtcWriteProtectionDisable();
    CLEAR_BIT(RTC->CR, RTC_CR_WUTE | RTC_CR_WUTIE);
    (void)App_SystemRtcWaitFlagSet(RTC_ISR_WUTWF);
    CLEAR_BIT(RTC->ISR, RTC_ISR_WUTF);
    EXTI->PR = EXTI_PR_PIF20;
    App_SystemRtcWriteProtectionEnable();
}

static AppStatus_t App_SystemInitRtcWakeup(void)
{
    AppStatus_t status;

    status = App_SystemRtcInitBase();
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    EXTI->IMR |= EXTI_IMR_IM20;
    EXTI->RTSR |= EXTI_RTSR_RT20;
    EXTI->FTSR &= ~EXTI_FTSR_FT20;
    EXTI->PR = EXTI_PR_PIF20;

    HAL_NVIC_SetPriority(RTC_IRQn, 1u, 0u);
    HAL_NVIC_EnableIRQ(RTC_IRQn);

    return APP_STATUS_OK;
}

const char *App_SystemGetLowPowerModeString(void)
{
    switch (g_appSystemContext.lastLowPowerMode)
    {
        case APP_SYSTEM_LP_MODE_SLEEP: return "SLEEP";
        case APP_SYSTEM_LP_MODE_STOP:  return "STOP";
        case APP_SYSTEM_LP_MODE_RUN:
        default:                       return "RUN";
    }
}

const char *App_SystemGetWakeSourceString(void)
{
    return App_SystemBuildWakeSourceString(g_appSystemContext.wakeSourceMask);
}

uint32_t App_SystemGetWakeSourceMask(void)
{
    return g_appSystemContext.wakeSourceMask;
}

uint32_t App_SystemGetPendingRtcAlarmFlags(void)
{
    return g_appSystemContext.pendingRtcAlarmFlags;
}

uint32_t App_SystemConsumeRtcAlarmFlags(void)
{
    uint32_t flags;

    flags = g_appSystemContext.pendingRtcAlarmFlags;
    g_appSystemContext.pendingRtcAlarmFlags = 0u;
    return flags;
}

AppStatus_t App_SystemRequestShortRtcWakeup(uint32_t wakeupSeconds)
{
    APP_RETURN_IF_FALSE((wakeupSeconds > 0u) && (wakeupSeconds <= 0x10000u), APP_STATUS_INVALID_PARAM);

    g_appSystemContext.forcedRtcWakeupSeconds = wakeupSeconds;
    APP_LOGN("RTC", "[CollisionPolicy] request deferred tx short wake=%lus", (unsigned long)wakeupSeconds);
    return APP_STATUS_OK;
}

void App_SystemNotifyWakeSource(uint32_t sourceMask)
{
    if (sourceMask == 0u)
    {
        return;
    }

    g_appSystemContext.wakeSourceMask |= sourceMask;
    g_appSystemContext.lastWakeTickMs = HAL_GetTick();
    g_appSystemContext.stopRequested = APP_FALSE;
    App_SystemResetStopQualification();
    APP_LOGD("WAKE",
             "source=%s mask=0x%08lX tick=%lu",
             App_SystemBuildWakeSourceString(g_appSystemContext.wakeSourceMask),
             (unsigned long)g_appSystemContext.wakeSourceMask,
             (unsigned long)g_appSystemContext.lastWakeTickMs);
}

static void App_SystemQueueStateCommand(uint8_t nextState)
{
    (void)App_FsmQueueStateFront(nextState, 1u, 0u);
}

static void App_SystemConfigureWakeupInterrupts(void)
{
    __HAL_RCC_SYSCFG_CLK_ENABLE();
    #if 0 //TODO delete
    __HAL_RCC_LPTIM1_CLK_ENABLE();
    #endif

    #if 0 //TODO delete
    HAL_NVIC_SetPriority(LPTIM1_IRQn, 1u, 0);
    HAL_NVIC_EnableIRQ(LPTIM1_IRQn);
    #endif
    HAL_NVIC_SetPriority(RTC_IRQn, 1u, 0u);
    HAL_NVIC_EnableIRQ(RTC_IRQn);
    HAL_NVIC_SetPriority(EXTI0_1_IRQn, 2u, 0u);
    HAL_NVIC_SetPriority(EXTI0_1_IRQn, 3u, 0u); /* NFC_ED(EXTI4_15)보다 낮게 */
    HAL_NVIC_EnableIRQ(EXTI0_1_IRQn);
    HAL_NVIC_SetPriority(EXTI2_3_IRQn, 2u, 0u);
    HAL_NVIC_EnableIRQ(EXTI2_3_IRQn);
    HAL_NVIC_SetPriority(EXTI4_15_IRQn, 2u, 0u);
    HAL_NVIC_EnableIRQ(EXTI4_15_IRQn);
}

static AppStatus_t App_SystemValidateHandles(void)
{
    APP_RETURN_IF_FALSE(APP_UART_DEBUG_HANDLE->Instance == USART1, APP_STATUS_HW_HANDLE_INVALID);
    APP_RETURN_IF_FALSE(APP_UART_METER_HANDLE->Instance == USART2, APP_STATUS_HW_HANDLE_INVALID);
    APP_RETURN_IF_FALSE(APP_UART_NBIOT_HANDLE->Instance == LPUART1, APP_STATUS_HW_HANDLE_INVALID);
    APP_RETURN_IF_FALSE(APP_I2C_NFC_HANDLE->Instance == I2C2, APP_STATUS_HW_HANDLE_INVALID);
    APP_RETURN_IF_FALSE(APP_I2C_AUX_HANDLE->Instance == I2C3, APP_STATUS_HW_HANDLE_INVALID);
    APP_RETURN_IF_FALSE(APP_ADC_BATTERY_HANDLE->Instance == ADC1, APP_STATUS_HW_HANDLE_INVALID);
    APP_RETURN_IF_FALSE(APP_CRC_HANDLE->Instance == CRC, APP_STATUS_HW_HANDLE_INVALID);
    return APP_STATUS_OK;
}

static void App_SystemApplySafeOutputs(void)
{
    App_HwSetNbiotEnable(GPIO_PIN_RESET);
    App_HwSetNbiotReset(GPIO_PIN_SET);
    App_HwSetChargeBoot0(GPIO_PIN_RESET);
}

static AppStatus_t App_SystemInitLowPowerGpio(void)
{
    AppStatus_t status;

    App_GpioLpGetDefaultConfig(&g_appGpioLpConfig);

    if(APP_BUILD_IS_PRODUCTION == APP_TRUE)
    {
        g_appGpioLpConfig.swdPolicy = APP_GPIO_LP_SWD_DISABLE_IN_PRODUCTION;
    }
    else
    {
        g_appGpioLpConfig.swdPolicy = APP_GPIO_LP_SWD_KEEP;
    }

    g_appGpioLpConfig.stopClockDisableMask =
        APP_GPIO_LP_CLK_ADC1 |
        APP_GPIO_LP_CLK_CRC |
        APP_GPIO_LP_CLK_USART1 |
        APP_GPIO_LP_CLK_USART2 |
        APP_GPIO_LP_CLK_LPUART1 |
        APP_GPIO_LP_CLK_I2C1 |
        APP_GPIO_LP_CLK_I2C2 |
        APP_GPIO_LP_CLK_I2C3 |
    #if 0 //TODO delete
        APP_GPIO_LP_CLK_LPTIM1 |
    #endif
        APP_GPIO_LP_CLK_SYSCFG;

    status = App_GpioLpInit(&g_appGpioLpConfig);
    if (status != APP_STATUS_OK)
    {
        return APP_STATUS_GPIO_LP_INIT_FAILED;
    }

    status = App_GpioLpSetNbiotPowered(APP_FALSE);
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    status = App_GpioLpApplyRunBaseState();
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    return APP_STATUS_OK;
}

static AppStatus_t App_SystemPrintBootLogs(void)
{
    const AppClockContext_t *p_clockContext;

    p_clockContext = App_ClockGetContext();

    APP_RETURN_IF_FALSE(App_LogInit() == APP_STATUS_OK, APP_STATUS_LOG_INIT_FAILED);

    g_appSystemContext.logReady = APP_TRUE;
    g_appSystemContext.bootStage = APP_BOOT_STAGE_LOG_READY;

    APP_LOGN("SYS", "[Boot] %s %s", APP_NAME_STRING, App_SystemGetVersionString());
    APP_LOGD("CLK", "[Clock] SYS=%lu HCLK=%lu PCLK1=%lu PCLK2=%lu MSI=%lu",
             (unsigned long)p_clockContext->sysclkHz,
             (unsigned long)p_clockContext->hclkHz,
             (unsigned long)p_clockContext->pclk1Hz,
             (unsigned long)p_clockContext->pclk2Hz,
             (unsigned long)p_clockContext->msiRange);

    APP_LOGN("CLK", "[Clock] RTC src boot=%s now=%s LSERDY=%u CSR=0x%08lX",
             App_ClockRtcSourceToString(p_clockContext->rtcSourceAtBoot),
             App_ClockRtcSourceToString(App_ClockGetActiveRtcSource()),
             (unsigned int)p_clockContext->lseReady,
             (unsigned long)RCC->CSR);
    APP_LOGN("SYS", "[Boot] Device UID hash=0x%08lX", (unsigned long)App_ClockGetDeviceUidHash());
    APP_LOGD("GPIO", "LP policy ready: SWD=%lu",
                                 (unsigned long)g_appGpioLpConfig.swdPolicy);
    APP_LOGN("RTC", "[Boot] STOP wake period=%lu ms (%s)",
                                 (unsigned long)APP_RTC_WAKEUP_PERIOD_MS,
                                 (APP_RTC_WAKEUP_PERIOD_MS == 0) ? "Don't work stop" : "LSE" " rtc wakeup");
    APP_LOGD("DBG", "USART1 dbg %lu baud",
                                 (unsigned long)APP_UART_DEBUG_HANDLE->Init.BaudRate);
    APP_LOGD("METER", "USART2 meter %lu baud",
                                 (unsigned long)APP_UART_METER_HANDLE->Init.BaudRate);
    APP_LOGD("NBIoT", "LPUART1 nbiot %lu baud",
                                 (unsigned long)APP_UART_NBIOT_HANDLE->Init.BaudRate);
    APP_LOGD("NFC", "I2C2 nfc %sKHz",
                                 (((unsigned long)APP_I2C_NFC_HANDLE->Init.Timing == 0x00000708)?"100":"unknown"));

    return APP_STATUS_OK;
}

/* ============================================================
 *  [BUZZER-POLICY 2026-12-03] 부저 출력 정책
 *  울리는 시점: ① 부팅 1회 ② NB-IoT 서버 전송(service/mgmt/qrep) 성공 1회
 *  그 외(CLI 진입음, 셀프테스트 확인음, 오류 경고음)는 제거했다.
 *  on/off: EEPROM device config ioFlags bit0 (App_DeviceConfigGetBuzzerEnabled).
 * ============================================================ */
uint8_t App_BuzzerIsEnabled(void)
{
    return App_DeviceConfigGetBuzzerEnabled();
}

void App_BuzzerBeep(uint8_t count, uint32_t onMs, uint32_t offMs)
{
    uint8_t index;

    if (App_BuzzerIsEnabled() != APP_TRUE)
    {
        APP_LOGD("BUZ", "skip (buzzer off) count=%u", (unsigned)count);
        return;
    }

    for (index = 0u; index < count; index++)
    {
        HAL_GPIO_WritePin(Piezo_PWM_GPIO_Port, Piezo_PWM_Pin, GPIO_PIN_SET);
        HAL_Delay(onMs);
        HAL_GPIO_WritePin(Piezo_PWM_GPIO_Port, Piezo_PWM_Pin, GPIO_PIN_RESET);
        HAL_Delay(offMs);
    }
}

void App_BuzzerBootNotify(void)
{
    APP_LOGD("BUZ", "boot beep count=%u en=%u",
             (unsigned)APP_BUZZER_BOOT_BEEP_COUNT,
             (unsigned)App_BuzzerIsEnabled());
    App_BuzzerBeep(APP_BUZZER_BOOT_BEEP_COUNT,
                   APP_BUZZER_BEEP_ON_MS,
                   APP_BUZZER_BEEP_OFF_MS);
}

uint8_t App_SystemSerialProvisioned(void)
{
    uint8_t serial20[APP_DEVICE_SERIAL_LEN];

    /* [DEV-SERIAL20 2026-12-29] 주입 판정을 device config serialNo[6] 에서 단말기번호
     * 뒤 10자리(우편 000 / 통신사 0)로 옮긴다. 옵션 슬롯을 직접 읽고(부작용 없음)
     * 미주입·부분 주입·무효는 모두 미주입으로 본다. */
    App_MeterServerBuildDeviceSerial(serial20);
    return (App_MeterServerSerialProvisionState(serial20) == APP_DEVICE_SERIAL_STATE_PROVISIONED)
               ? APP_TRUE : APP_FALSE;
}

void App_BuzzerProvisionWarnNotify(void)
{
    APP_LOGW("BUZ", "provision warn beep (serial_no unprovisioned, en=%u)",
             (unsigned)App_BuzzerIsEnabled());
    App_BuzzerBeep(1u, APP_BUZZER_PROVISION_WARN_ON_MS, APP_BUZZER_PROVISION_WARN_OFF_MS);
}

void App_BuzzerServerTxNotify(void)
{
    APP_LOGD("BUZ", "server tx beep en=%u", (unsigned)App_BuzzerIsEnabled());
    App_BuzzerBeep(APP_BUZZER_SERVER_TX_BEEP_COUNT,
                   APP_BUZZER_BEEP_ON_MS,
                   APP_BUZZER_BEEP_OFF_MS);
}

#ifdef SUPPORT_SELFTEST
AppStatus_t App_SystemRunBootSelfTest(void)
{
    AppStatus_t status;

    APP_LOGN("SELF", "[SelfTest] boot selftest start");

    status = App_SelfTestInit();
    if (status != APP_STATUS_OK)
    {
        return APP_STATUS_SELFTEST_INIT_FAILED;
    }

    /* [MCLI-BOOT-PATH 2026-11-30] 부팅(자석 리셋) 경로에도 유지보수 CLI 창을 연다.
     * 종전 창은 주기 wake 수집 경로(App_SystemRunWakeDataCollection)에만 있어
     * 현장에서 실제로 쓰는 자석 리셋 부팅에서는 창이 아예 열리지 않았다(실측:
     * early listen 이 매직을 잡아도 이를 소비할 창이 실행되지 않아 세션 미개방).
     * 셀프테스트 "시퀀스" 이전이고 계량기 UART 를 아직 점유하지 않는 지점이다.
     * App_MaintCliServiceWindow 는 APP_SUPPORT_MAINT_CLI == 0 빌드에서 no-op 매크로다. */
    App_MaintCliServiceWindow();

    App_SelfTestSetNbiotExecutedHint(APP_TRUE);
    status = App_SelfTestRunBootSequence();
    g_appSystemContext.selfTestCompleted = APP_TRUE;
    g_appSystemContext.selfTestStatus = status;
    g_appSystemContext.selfTestFailed = (status == APP_STATUS_OK) ? APP_FALSE : APP_TRUE;
    g_appSystemContext.bootStage = APP_BOOT_STAGE_SELFTEST_DONE;

    if (status == APP_STATUS_OK)
    {
        APP_LOGN("SELF", "[SelfTest] boot selftest PASS");
        return APP_STATUS_OK;
    }

    APP_LOGN("SELF", "[SelfTest] boot selftest FAIL");

    if (APP_SELFTEST_FAIL_STOPS_BOOT == APP_TRUE)
    {
        return status;
    }

    return APP_STATUS_OK;
}
#endif // SUPPORT_SELFTEST

/* [MCLI-WAKE-SPLIT 2026-12-17] 부팅 1회 데이터 수집 경로.
 *
 * 양산 빌드는 SUPPORT_SELFTEST 미정의라 부팅 트랙이 RunBootSelfTest() 대신
 * 수집 함수를 직접 부른다. 창을 수집 함수에서 떼어낸 뒤에도 부팅에서는 창이
 * 열리도록, 부팅 호출부만 이 래퍼를 쓴다.
 * (SUPPORT_SELFTEST 정의 빌드는 RunBootSelfTest() 가 자체적으로 창을 연다.) */
AppStatus_t App_SystemRunBootDataCollection(void)
{
    App_MaintCliServiceWindow();
    return App_SystemRunWakeDataCollection();
}

AppStatus_t App_SystemRunWakeDataCollection(void)
{
#if (APP_WAKE_DATA_COLLECTION_ALWAYS_ENABLE == APP_TRUE)
    AppStatus_t status;

    APP_LOGN("SELF", "[SelfTest] wake collection start");

    status = App_SelfTestInit();
    if (status != APP_STATUS_OK)
    {
        return APP_STATUS_SELFTEST_INIT_FAILED;
    }

    App_SelfTestSetNbiotExecutedHint(APP_FALSE);
    status = App_SelfTestRunDataCollectionSequence();

    if (status == APP_STATUS_OK)
    {
        APP_LOGN("SELF", "[SelfTest] wake collection PASS");

        return APP_STATUS_OK;
    }

    APP_LOGN("SELF", "[SelfTest] wake collection FAIL");

    if (APP_SELFTEST_FAIL_STOPS_BOOT == APP_TRUE)
    {
        return status;
    }
#endif

    return APP_STATUS_OK;
}

static AppStatus_t App_SystemInitFsm(void)
{
    AppStatus_t status;

    status = App_MsgqInit();
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    status = App_FsmInit();
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    g_appSystemContext.fsmReady = APP_TRUE;
    g_appSystemContext.fsmStatus = APP_STATUS_OK;
    g_appSystemContext.bootStage = APP_BOOT_STAGE_FSM_READY;

    APP_LOGD("FSM", "FSM q=%u st=%s",
             (unsigned int)APP_MSGQ_CAPACITY,
             App_FsmGetCurrentStateString());

    return APP_STATUS_OK;
}

static uint64_t rtc_time_before_stop = 0;

static void App_SystemForceAdcFullOffBeforeStop(void)
{
#if (APP_LP_TEST_FORCE_ADC_FULL_OFF_BEFORE_STOP == APP_TRUE)
    ADC_ChannelConfTypeDef sConfig = {0};

    __HAL_RCC_ADC1_CLK_ENABLE();

    sConfig.Rank = ADC_RANK_NONE;
    sConfig.Channel = ADC_CHANNEL_1;
    (void)HAL_ADC_ConfigChannel(APP_ADC_BATTERY_HANDLE, &sConfig);
    sConfig.Channel = ADC_CHANNEL_VREFINT;
    (void)HAL_ADC_ConfigChannel(APP_ADC_BATTERY_HANDLE, &sConfig);
    sConfig.Channel = ADC_CHANNEL_TEMPSENSOR;
    (void)HAL_ADC_ConfigChannel(APP_ADC_BATTERY_HANDLE, &sConfig);

    (void)HAL_ADC_Stop(APP_ADC_BATTERY_HANDLE);
    (void)HAL_ADC_DeInit(APP_ADC_BATTERY_HANDLE);

    CLEAR_BIT(ADC->CCR, ADC_CCR_VREFEN | ADC_CCR_TSEN);

    if ((ADC1->CR & ADC_CR_ADEN) != 0u)
    {
        SET_BIT(ADC1->CR, ADC_CR_ADDIS);
        for (volatile uint32_t wait = 0u; wait < 10000u; wait++)
        {
            if ((ADC1->CR & ADC_CR_ADEN) == 0u)
            {
                break;
            }
        }
    }

    CLEAR_BIT(ADC1->CR, ADC_CR_ADVREGEN);
    __HAL_RCC_ADC1_FORCE_RESET();
    __HAL_RCC_ADC1_RELEASE_RESET();
    __HAL_RCC_ADC1_CLK_DISABLE();
#endif
}

static AppStatus_t App_SystemRestoreAdcAfterWakeFromStop(void)
{
#if (APP_LP_TEST_FORCE_ADC_FULL_OFF_BEFORE_STOP == APP_TRUE)
    ADC_ChannelConfTypeDef sConfig = {0};

    __HAL_RCC_ADC1_CLK_ENABLE();

    APP_ADC_BATTERY_HANDLE->Instance = ADC1;
    APP_ADC_BATTERY_HANDLE->Init.OversamplingMode = DISABLE;
    APP_ADC_BATTERY_HANDLE->Init.ClockPrescaler = ADC_CLOCK_SYNC_PCLK_DIV1;
    APP_ADC_BATTERY_HANDLE->Init.Resolution = ADC_RESOLUTION_12B;
    APP_ADC_BATTERY_HANDLE->Init.SamplingTime = ADC_SAMPLETIME_160CYCLES_5;
    APP_ADC_BATTERY_HANDLE->Init.ScanConvMode = ADC_SCAN_DIRECTION_FORWARD;
    APP_ADC_BATTERY_HANDLE->Init.DataAlign = ADC_DATAALIGN_RIGHT;
    APP_ADC_BATTERY_HANDLE->Init.ContinuousConvMode = DISABLE;
    APP_ADC_BATTERY_HANDLE->Init.DiscontinuousConvMode = DISABLE;
    APP_ADC_BATTERY_HANDLE->Init.ExternalTrigConvEdge = ADC_EXTERNALTRIGCONVEDGE_NONE;
    APP_ADC_BATTERY_HANDLE->Init.ExternalTrigConv = ADC_SOFTWARE_START;
    APP_ADC_BATTERY_HANDLE->Init.DMAContinuousRequests = DISABLE;
    APP_ADC_BATTERY_HANDLE->Init.EOCSelection = ADC_EOC_SINGLE_CONV;
    APP_ADC_BATTERY_HANDLE->Init.Overrun = ADC_OVR_DATA_PRESERVED;
    APP_ADC_BATTERY_HANDLE->Init.LowPowerAutoWait = DISABLE;
    APP_ADC_BATTERY_HANDLE->Init.LowPowerFrequencyMode = ENABLE;
    APP_ADC_BATTERY_HANDLE->Init.LowPowerAutoPowerOff = DISABLE;

    if (HAL_ADC_Init(APP_ADC_BATTERY_HANDLE) != HAL_OK)
    {
        return APP_STATUS_INIT_FAILED;
    }

    sConfig.Channel = ADC_CHANNEL_1;
    sConfig.Rank = ADC_RANK_CHANNEL_NUMBER;
    if (HAL_ADC_ConfigChannel(APP_ADC_BATTERY_HANDLE, &sConfig) != HAL_OK)
    {
        return APP_STATUS_INIT_FAILED;
    }
#endif
    return APP_STATUS_OK;
}

#define APP_SYSTEM_NFC_STANDBY_PREP_NONE      (0u)
#define APP_SYSTEM_NFC_STANDBY_PREP_ALREADY   (1u)
#define APP_SYSTEM_NFC_STANDBY_PREP_ENTERED   (2u)

uint8_t App_SystemPrepareNfcStandbyForStop(void)
{
#if (APP_NFC_ENTER_STANDBY_BEFORE_MCU_STOP == APP_TRUE)
    NFC_Result_t nfcRet;

    if (g_nfcTagHandle.state == NFC_STATE_UNINITIALIZED ||
        g_nfcTagHandle.state == NFC_STATE_ERROR)
    {
        APP_LOGD("NFC", "Skip standby prepare: state=%u", (unsigned int)g_nfcTagHandle.state);
        return APP_SYSTEM_NFC_STANDBY_PREP_NONE;
    }

    nfcRet = NFC_NTP53321_EnterStandby(&g_nfcTagHandle);
    if (nfcRet == NFC_RESULT_OK)
    {
        APP_LOGD("NFC", "NTP53321 standby entered before MCU STOP");
        return APP_SYSTEM_NFC_STANDBY_PREP_ENTERED;
    }

    /* [NFC-STDBY-LOG 2026-12-15] 종전에는 EnterStandby 실패 경로에서도 성공 문구
     * "[[Nfc]] standby entered before MCU STOP" 를 찍어, STOP 마다 로그를 보면 항상
     * 성공으로 읽혔다(오진 유발). 실제 결과를 남긴다. */
    APP_LOGE("NFC", "[Nfc] standby FAILED before MCU STOP ret=%d state=%u",
             (int)nfcRet, (unsigned int)g_nfcTagHandle.state);
#endif
    return APP_SYSTEM_NFC_STANDBY_PREP_NONE;
}

static void App_SystemRollbackNfcStandbyIfNeeded(uint8_t standbyPrepareState)
{
#if (APP_NFC_ENTER_STANDBY_BEFORE_MCU_STOP == APP_TRUE)
    if (standbyPrepareState == APP_SYSTEM_NFC_STANDBY_PREP_ENTERED)
    {
        (void)NFC_NTP53321_ExitStandby(&g_nfcTagHandle);
    }
#else
    (void)standbyPrepareState;
#endif
}

static void App_SystemRecoverNfcAfterWake(uint8_t standbyPrepareState)
{
#if (APP_NFC_ENTER_STANDBY_BEFORE_MCU_STOP == APP_TRUE)
    if ((standbyPrepareState == APP_SYSTEM_NFC_STANDBY_PREP_ALREADY) ||
        (standbyPrepareState == APP_SYSTEM_NFC_STANDBY_PREP_ENTERED) ||
        (g_nfcTagHandle.state == NFC_STATE_STOP))
    {
        NFC_Result_t nfcRet = NFC_NTP53321_ExitStandby(&g_nfcTagHandle);
        if (nfcRet != NFC_RESULT_OK)
        {
            APP_LOGW("NFC", "ExitStandby after wake failed ret=%d", (int)nfcRet);
        }
        else
        {
            APP_LOGN("NFC", "[Nfc] exited standby after wake");
        }
        return;
    }
#endif

    g_nfcTagHandle.stats.total_sleep_ticks += (HAL_GetTick() - g_nfcTagHandle.sleep_enter_tick);
    g_nfcTagHandle.state = NFC_STATE_ACTIVE;
    (void)standbyPrepareState;
}

/* [[SLEEP-SCHEDULE]] 날짜 넘김을 포함한 시각 차분용 스칼라(2000-01-01 기준 초).
 * 종전 [[SleepSchedule]] 로그는 시/분/초만 써서 '일' 을 무시했다 - hold 로
 * 48시간 뒤로 밀린 AlarmB 가 "+276s" 로 찍히는 오독의 원인이다.
 * 윤년 규칙은 %4 로 근사한다(2000~2099 구간에서 정확). */
static uint8_t App_SystemDateTimeToScalar(const AppDateTime_t *p_time, uint32_t *p_scalar)
{
    static const uint8_t kDaysInMonth[12] = { 31u, 28u, 31u, 30u, 31u, 30u, 31u, 31u, 30u, 31u, 30u, 31u };
    uint32_t days = 0u;
    uint16_t year;
    uint8_t  month;
    uint8_t  leap;
    uint8_t  maxDay;

    APP_RETURN_IF_FALSE((p_time != NULL) && (p_scalar != NULL), APP_FALSE);

    /* 미무장 알람은 AppDateTime_t 가 전부 0 이다. 검증 없이 day-1 을 계산하면
     * uint8_t 0 - 1u 가 래핑되어 +3,474,340,069s 같은 허수가 찍힌다(실측). */
    if ((p_time->year < 2000u) || (p_time->month < 1u) || (p_time->month > 12u) ||
        (p_time->day < 1u) || (p_time->hour > 23u) || (p_time->minute > 59u) || (p_time->second > 59u))
    {
        return APP_FALSE;
    }
 
    leap = ((p_time->year % 4u) == 0u) ? 1u : 0u;
    maxDay = kDaysInMonth[p_time->month - 1u];
    if ((p_time->month == 2u) && (leap != 0u))
    {
        maxDay = 29u;
    }
    if (p_time->day > maxDay)
    {
        return APP_FALSE;
    }
 
    for (year = 2000u; year < p_time->year; year++)
    {
        days += (((year % 4u) == 0u) ? 366u : 365u);
    }

    for (month = 1u; month < p_time->month; month++)
    {
        days += kDaysInMonth[month - 1u];
        if ((month == 2u) && (leap != 0u))
        {
            days += 1u;
        }
    }

    days += (uint32_t)(p_time->day - 1u);

    *p_scalar = (days * 86400u) +
                ((uint32_t)p_time->hour * 3600u) +
                ((uint32_t)p_time->minute * 60u) +
                (uint32_t)p_time->second;
    return APP_TRUE;
}

/* [[SLEEP-SCHEDULE]] 잔여시간 표기 - 유효하지 않거나 이미 지난 값은 "n/a".
 * 정적 버퍼를 쓰지 않고 호출측 로그에서 두 번 연속 쓰이므로 별도 슬롯 2개를 순환한다. */
static const char *App_SystemFormatWakeDelta(uint8_t valid, uint32_t dueScalar, uint32_t nowScalar)
{
    static char s_buf[2][16];
    static uint8_t s_slot = 0u;
    char *p_out = s_buf[s_slot];

    s_slot ^= 1u;

    if (valid != APP_TRUE)
    {
        (void)snprintf(p_out, sizeof(s_buf[0]), "n/a");
        return p_out;
    }

    if (dueScalar <= nowScalar)
    {
        (void)snprintf(p_out, sizeof(s_buf[0]), "n/a");
        return p_out;
    }

    (void)snprintf(p_out, sizeof(s_buf[0]), "%lus", (unsigned long)(dueScalar - nowScalar));
    return p_out;
}

#if (APP_DEBUG_NO_STOP == APP_TRUE)
/**
 * @brief [DBG-NO-STOP] STOP 대신 쓰는 active wait.
 *
 * 알람 무장은 호출 전에 이미 끝난 상태이므로, RTC 하드웨어 플래그(ALRAF/ALRBF/WUTF)
 * 또는 웨이크 컨텍스트 pending_flags 가 뜰 때까지 대기한다. 대기 중에도 WWDG 를
 * 계속 먹여야 하며(슬립이 없으므로 리셋 방지), 이 함수가 반환하면 이후 복구 경로는
 * 실 STOP 과 동일하게 진행된다.
 */
static void App_SystemDebugNoStopWait(void)
{
    static uint8_t s_loggedOnce;
    uint32_t waitedMs = 0u;
    uint32_t rtcIsrFlags;

    if (s_loggedOnce == APP_FALSE)
    {
        s_loggedOnce = APP_TRUE;
        APP_LOGN("LP", "[Dbg] STOP disabled -> active wait (bench build, MCU stays awake)");
    }

    for (;;)
    {
        rtcIsrFlags = RTC->ISR;
        if ((g_wakeup_ctx.pending_flags != WAKEUP_FLAG_NONE) ||
            ((rtcIsrFlags & (RTC_ISR_ALRAF | RTC_ISR_ALRBF | RTC_ISR_WUTF)) != 0u))
        {
            break;
        }
        if (waitedMs >= APP_DEBUG_NO_STOP_WAIT_MAX_MS)
        {
            APP_LOGW("LP", "[Dbg] active wait ceiling %lums -> force wake",
                     (unsigned long)waitedMs);
            break;
        }

        APP_WWDGFeed();
        HAL_Delay(APP_DEBUG_NO_STOP_WAIT_SLICE_MS);
        waitedMs += APP_DEBUG_NO_STOP_WAIT_SLICE_MS;
    }

    APP_LOGN("LP", "[Dbg] active wait done %lums rtc_isr=0x%08lX pending=0x%08lX",
             (unsigned long)waitedMs,
             (unsigned long)RTC->ISR,
             (unsigned long)g_wakeup_ctx.pending_flags);
}
#endif /* APP_DEBUG_NO_STOP */

static AppStatus_t App_SystemEnterStopMode(void)
{
    AppStatus_t status;
    uint8_t standbyPrepareState = APP_SYSTEM_NFC_STANDBY_PREP_NONE;
    AppStatus_t adcRestoreStatus;
	
    APP_LOGN("LP", "[StopEnter] STOP mode%s rtc=%s (CSR=0x%08lX)",
             (g_appSystemContext.stopNoWakeRequested == APP_TRUE) ? " (fatal/no-wake)" : "",
             App_ClockRtcSourceToString(App_ClockGetActiveRtcSource()),
             (unsigned long)RCC->CSR);

    /* [SLEEP-SCHEDULE] 슬립 진입 시 다음 웨이크 시각 요약(검침A/전송B) */
    {
        AppDateTime_t meterDue;
        AppDateTime_t txDue;
        AppDateTime_t svcDue;
        AppDateTime_t mgmtDue;
        AppDateTime_t qrepDue;
        AppFsmTxDueBy_t txBy = APP_FSM_TX_DUE_BY_NONE;
        uint8_t svcOk;
        uint8_t mgmtOk;
        uint8_t qrepOk;
        uint8_t meterOk = (App_FsmGetNextMeterDueTime(&meterDue) == APP_STATUS_OK) ? APP_TRUE : APP_FALSE;
        /* [TX-BY] 다음 전송 due + 주체. 이 함수는 stale due 정규화로 상태를
         * 바꾸므로 슬립 1회당 반드시 1번만 호출한다. */
        uint8_t txOk = (App_FsmGetNextTxDueTimeEx(&txDue, &txBy) == APP_STATUS_OK) ? APP_TRUE : APP_FALSE;
        const char *meterState;
        const char *txState;

        /* [[SLEEP-SCHEDULE]] 이 줄은 "스케줄 due" 만 본다 - 실제 무장 여부는 무장 후에
         * 찍히는 아래 [[SleepSchedule]] 줄이 담당한다. hold 중에는 AlarmA 가 해제되므로
         * due 가 있어도 "ok" 로 적으면 무장된 것으로 오독된다. */
        if (App_FsmUsimHoldIsActive() != 0u)
        {
            meterState = (meterOk == APP_TRUE) ? "hold-skip" : "not-armed";
        }
        else
        {
            meterState = (meterOk == APP_TRUE) ? "sched" : "not-armed";
        }
        txState = (txOk == APP_TRUE) ? "sched" : "not-armed";

        /* hold 중에는 아래 무장 단계가 AlarmB 를 tx due 대신 hold 만료에 건다.
         * 요약 줄이 실제 무장 시각과 어긋나지 않도록 여기서 같은 값을 쓴다. */
        {
            AppDateTime_t holdDue;
            if (App_FsmUsimHoldIsPermanent() != 0u)
            {
                /* [[TERMINATED-HOLD]] 무기한 hold - 만료 wake 는 없지만 주기 WUT(1h)으로
                 * 깨어나 게이트만 확인하고 다시 잠든다(외부 워치독 DONE 피드 겸용).
                 * 실제 무장 초는 슬립 직전 [[WUT]] keepalive armed 줄에서 확인한다.
                 * 종전 "hold-forever" 표기는 "영원히 안 깨어난다"로 오독되므로 정정. */
                txState = "wut-keepalive";
                txOk    = APP_FALSE;
            }
            else if ((App_FsmUsimHoldIsActive() != 0u) &&
                     (App_FsmUsimHoldGetNextWake(&holdDue) == APP_STATUS_OK))
            {
                AppDateTime_t holdDeadline;
                uint32_t dueSec = 0u;
                uint32_t deadlineSec = 0u;

                txDue = holdDue;
                txOk  = APP_TRUE;
                /* [[HOLD-KEEPALIVE]] 다음 wake 가 만료인지 1시간 keepalive 인지 구분해 표기. */
                txState = "hold-keepalive";
                if ((App_FsmUsimHoldGetDeadline(&holdDeadline) == APP_STATUS_OK) &&
                    (App_SystemDateTimeToScalar(&holdDeadline, &deadlineSec) == APP_TRUE) &&
                    (App_SystemDateTimeToScalar(&holdDue, &dueSec) == APP_TRUE) &&
                    (dueSec == deadlineSec))
                {
                    txState = "hold-expiry";
                }
            }
        }

        /* [TX-BY] 승자 라벨과 후보 3종을 함께 남긴다. 정규화는 위 Ex 호출이 이미
         * 수행했으므로 아래 개별 조회는 순수 조회다(부작용 없음). */
        switch (txBy)
        {
        case APP_FSM_TX_DUE_BY_SERVICE: s_appTxByName = "svc";  break;
        case APP_FSM_TX_DUE_BY_MGMT:    s_appTxByName = "mgmt"; break;
        case APP_FSM_TX_DUE_BY_QREP:    s_appTxByName = "qrep"; break;
        default:                        s_appTxByName = "n/a";  break;
        }
        svcOk  = (App_FsmGetNextServiceDueTime(&svcDue) == APP_STATUS_OK) ? APP_TRUE : APP_FALSE;
        mgmtOk = (App_FsmGetNextMgmtDueTime(&mgmtDue) == APP_STATUS_OK) ? APP_TRUE : APP_FALSE;
        qrepOk = (App_FsmGetNextQrepDueTime(&qrepDue) == APP_STATUS_OK) ? APP_TRUE : APP_FALSE;

        /* [WUT-EWDT] 주기 WUT 필요 여부와 첫 wake 주체를 계산한다.
         * 알람이 tIP 여유(GUARD) 안에서 커버하면 WUT 생략, 아니면 무장한다.
         * 계획값은 아래 SleepSchedule 줄과 [[WUT]] keepalive armed 줄에서 대조된다. */
        {
            AppDateTime_t nowX;
            uint32_t nowXSec = 0u;
            uint32_t aSecX = 0u;
            uint32_t bSecX = 0u;
            uint32_t nextRel = 0xFFFFFFFFu;
            uint32_t minRel = 0xFFFFFFFFu;
            uint8_t aCand = APP_FALSE;
            uint8_t bCand = APP_FALSE;
            uint8_t nowOk = APP_FALSE;

            if ((RTC_GetTime(&nowX) == APP_STATUS_OK) &&
                (App_SystemDateTimeToScalar(&nowX, &nowXSec) == APP_TRUE))
            {
                nowOk = APP_TRUE;
            }

            if ((nowOk == APP_TRUE) && (meterState[0] == 's') &&
                (App_SystemDateTimeToScalar(&meterDue, &aSecX) == APP_TRUE) && (aSecX > nowXSec))
            {
                aCand = APP_TRUE;
                nextRel = aSecX - nowXSec;
            }
            if ((nowOk == APP_TRUE) &&
                ((txState[0] == 's') || (txState[0] == 'h')) &&
                (App_SystemDateTimeToScalar(&txDue, &bSecX) == APP_TRUE) && (bSecX > nowXSec))
            {
                bCand = APP_TRUE;
                if ((bSecX - nowXSec) < nextRel)
                {
                    nextRel = bSecX - nowXSec;
                }
            }

            if ((nowOk != APP_TRUE) || (nextRel == 0xFFFFFFFFu) ||
                (nextRel > APP_WUT_EWDT_GUARD_SEC) || (APP_WUT_EWDT_ALWAYS_ARM == APP_TRUE))
            {
                s_appWutPlanSeconds = App_SystemRtcWakeupTimerPlanSeconds(&s_appWutPlanOffset);
                s_appWutPlanValid   = APP_TRUE;
            }
            else
            {
                s_appWutPlanSeconds = 0u;
                s_appWutPlanValid   = APP_FALSE;
            }

            s_appFirstWake = "n/a";
            if (aCand == APP_TRUE)
            {
                minRel = aSecX - nowXSec;
                s_appFirstWake = "A";
            }
            if ((bCand == APP_TRUE) && ((bSecX - nowXSec) < minRel))
            {
                minRel = bSecX - nowXSec;
                s_appFirstWake = "B";
            }
            if ((s_appWutPlanValid == APP_TRUE) && (s_appWutPlanSeconds < minRel))
            {
                s_appFirstWake = "wut";
            }
        }

        {
            /* [TX-BY] 실패/미확정 시에도 쓰레기가 찍히지 않도록 초기화한다.
             * (초기화 없이 %s 로 넘기면 스택 잔여 바이트가 그대로 로그로 나간다) */
            char svcBuf[24]  = "n/a";
            char mgmtBuf[24] = "n/a";
            char qrepBuf[24] = "n/a";
            char wutBuf[24]  = "off";

            (void)snprintf(wutBuf, sizeof(wutBuf), "+%lus",
                           (unsigned long)s_appWutPlanSeconds);

            APP_LOGN("LP",
                     "[StopEnter] next wake: meter(A)=%s %02lu/%02lu %02lu:%02lu:%02lu | tx(B)=%s %02lu/%02lu %02lu:%02lu:%02lu",
                     meterState,
                     (unsigned long)meterDue.month, (unsigned long)meterDue.day,
                     (unsigned long)meterDue.hour, (unsigned long)meterDue.minute, (unsigned long)meterDue.second,
                     txState,
                     (unsigned long)txDue.month, (unsigned long)txDue.day,
                     (unsigned long)txDue.hour, (unsigned long)txDue.minute, (unsigned long)txDue.second);

            /* [TX-BY] 위 줄은 APP_LOG_BUFFER_SIZE(192B)를 넘겨 잘리므로 주체/후보/
             * EWDT 계획을 별도 줄로 남긴다. txby=위 tx(B) 시각을 고른 주체,
             * first=실제로 가장 먼저 깨는 주체(A/B/wut), wut=EWDT 피드 주기 WUT
             * 계획 초(off 면 알람이 tIP 안에서 커버). 실무장 초는 아래
             * [[WUT]] keepalive armed 줄이 권위값이다. */
            APP_LOGN("LP", "[TxBy] txby=%s first=%s | svc=%s mgmt=%s qrep=%s | wut=%s",
                     s_appTxByName, s_appFirstWake,
                      App_SystemFormatDueStr(&svcDue, svcOk, svcBuf, (uint32_t)sizeof(svcBuf)),
                      App_SystemFormatDueStr(&mgmtDue, mgmtOk, mgmtBuf, (uint32_t)sizeof(mgmtBuf)),
                      App_SystemFormatDueStr(&qrepDue, qrepOk, qrepBuf, (uint32_t)sizeof(qrepBuf)),
                     (s_appWutPlanValid == APP_TRUE) ? wutBuf : "off");
        }
    }

    g_appSystemContext.stopCandidateCount++;

    if (g_appSystemContext.stopNoWakeRequested == APP_TRUE)
    {
        App_SystemRtcDisableWakeupTimer();
    #if 0 //TODO delete
        g_appSystemContext.oldWakeSourceMask &= ~(APP_SYSTEM_WAKE_SRC_RTC | APP_SYSTEM_WAKE_SRC_LPTIM);
        APP_LOGD("LP", "fatal no-wake STOP: periodic RTC/LPTIM wake disabled");
    #endif
        g_appSystemContext.oldWakeSourceMask &= ~(APP_SYSTEM_WAKE_SRC_RTC);
        APP_LOGD("RTC", "fatal no-wake STOP: periodic RTC wake disabled");
    }
    else if( (g_appSystemContext.oldWakeSourceMask == APP_SYSTEM_WAKE_SRC_NONE) ||
             (g_appSystemContext.oldWakeSourceMask & APP_SYSTEM_WAKE_SRC_RTC) )
    {
        uint8_t alarmAConfigured = APP_FALSE;
        uint8_t alarmBConfigured = APP_FALSE;
        AppDateTime_t alarmADue = {0};
        AppDateTime_t alarmBDue = {0};
        uint8_t forcedShortConfigured = APP_FALSE;
        uint8_t allowPeriodicFallback = APP_FALSE;
        uint32_t wakeupSeconds = 0;
        uint32_t forcedWakeupSeconds = g_appSystemContext.forcedRtcWakeupSeconds;
        AppStatus_t alarmAStatus;
        AppStatus_t alarmBStatus;

        g_appSystemContext.oldWakeSourceMask &= ~APP_SYSTEM_WAKE_SRC_RTC;

        if (App_FsmUsimHoldIsActive() != 0u)
        {
            /* [[SUSPEND-HOLD]] 정지/해지 유심 hold 중에는 AlarmA(주기 미터 검침
             * wake)를 무장하지 않고 해제 상태를 유지한다 - UsimHoldActivate에서
             * 해제한 알람이 이 경로(슬립 직전 무장)에서 되살아나는 것을 막는다.
             * 검침값이 전송 불가한 상태에서 매시 wake+계량기 통신은 전류 낭비.
             * hold 만료 후 이 경로가 다시 정상 무장한다. */
            if (App_SystemRtcAlarmDisarm(RTC_ALARM_A, "[AlarmA(meter)]") != APP_STATUS_OK)
            {
                APP_LOGW("LP", "AlarmA disarm on hold failed -> leave state");
            }
            alarmAConfigured = APP_FALSE;
            APP_LOGN("LP", "[AlarmA(meter)] skip arm: usim hold active permanent=%u",
                     (unsigned)App_FsmUsimHoldIsPermanent());
        }
        else
        {
            alarmAStatus = App_SystemRtcConfigureAlarmAForMetering(&alarmAConfigured, &alarmADue);
            if ((alarmAStatus != APP_STATUS_OK) && (alarmAStatus != APP_STATUS_NOT_INITIALIZED))
            {
                APP_LOGD("LP", "AlarmA cfg fail st=%ld", (long)alarmAStatus);
                alarmAConfigured = APP_FALSE;
            }
        }

        /* [[SUSPEND-HOLD]] hold 중에는 attach/send 자체가 게이트로 막힌다.
         * AlarmB 를 다음 tx due(≈2h)에 무장하면 48h 동안 약 22회 깨어나 hold 확인 후
         * 다시 STOP 으로 들어가는 무효 wake 가 된다(전류 낭비). hold 만료 시각에만
         * 1회 무장해 "48h sleep 후 attach 재시도" 스펙을 그대로 만족시킨다.
         * RTC 무효 hold(절대 시각 없음)면 기존 경로를 그대로 쓴다(회귀 없음). */
        {
            AppDateTime_t holdDue;

            if (App_FsmUsimHoldIsPermanent() != 0u)
            {
                /* [[TERMINATED-HOLD]] 해지 유심은 재시도 시점이 없다 - AlarmB(전송)
                 * 를 무장하지 않고 해제 상태로 둔다. 깨어날 이유가 없는데 주기
                 * wake 를 걸면 게이트에서 막히는 무효 wake 만 반복된다.
                 * 해제는 리셋 또는 NFC/서버 명령 경로로만 이루어진다. */
                alarmBStatus = App_SystemRtcAlarmDisarm(RTC_ALARM_B, "[AlarmB(tx)]");
                if (alarmBStatus != APP_STATUS_OK)
                {
                    APP_LOGW("LP", "AlarmB disarm on terminated hold failed st=%ld -> leave state", (long)alarmBStatus);
                }
                alarmBConfigured = APP_FALSE;
                APP_LOGN("LP", "[AlarmB(tx)] terminated hold -> not armed (no retry until reset, WUT 1h keeps EWDT fed)");
            }
            else if ((App_FsmUsimHoldIsActive() != 0u) &&
                     (App_FsmUsimHoldGetNextWake(&holdDue) == APP_STATUS_OK))
            {
                alarmBStatus = App_SystemRtcConfigureAlarmInternal(&holdDue, RTC_ALARM_B, "[AlarmB(tx)]");
                if (alarmBStatus == APP_STATUS_OK)
                {
                    AppDateTime_t holdDeadline;
                    uint32_t dueSec = 0u;
                    uint32_t deadlineSec = 0u;
                    uint8_t isExpiry = APP_FALSE;

                    /* [[HOLD-KEEPALIVE]] 만료 시점이면 마지막 hop, 아니면 1시간 keepalive.
                     * 두 경우 모두 AlarmB 하나만 사용한다(알람 소스 단일 유지). */
                    if ((App_FsmUsimHoldGetDeadline(&holdDeadline) == APP_STATUS_OK) &&
                        (App_SystemDateTimeToScalar(&holdDeadline, &deadlineSec) == APP_TRUE) &&
                        (App_SystemDateTimeToScalar(&holdDue, &dueSec) == APP_TRUE) &&
                        (dueSec == deadlineSec))
                    {
                        isExpiry = APP_TRUE;
                    }

                    alarmBDue = holdDue;   /* 퓨즈 보정 반영된 실무장 시각 */
                    alarmBConfigured = APP_TRUE;
                    APP_LOGN("LP",
                             "[AlarmB(tx)] hold arm -> %02u/%02u %02u:%02u:%02u (%s)",
                             (unsigned int)holdDue.month, (unsigned int)holdDue.day,
                             (unsigned int)holdDue.hour, (unsigned int)holdDue.minute, (unsigned int)holdDue.second,
                             (isExpiry == APP_TRUE) ? "hold expiry -> retry attach" : "hold keepalive (EWDT feed, no attach)");
                }
                else
                {
                    APP_LOGW("LP", "AlarmB hold-aware arm fail st=%ld -> fall back to tx due", (long)alarmBStatus);
                    alarmBStatus = App_SystemRtcConfigureAlarmBForReporting(&alarmBConfigured, &alarmBDue);
                }
            }
            else
            {
                alarmBStatus = App_SystemRtcConfigureAlarmBForReporting(&alarmBConfigured, &alarmBDue);
            }
        }

        if ((alarmBStatus != APP_STATUS_OK) && (alarmBStatus != APP_STATUS_NOT_INITIALIZED))
        {
            APP_LOGD("LP", "AlarmB cfg fail st=%ld", (long)alarmBStatus);
            alarmBConfigured = APP_FALSE;
        }

        /* [SLEEP-SCHEDULE 2026-11-10] 슬립 진입 직전 실무장 알람 요약(진단용):
         * AlarmA/AlarmB 에 실제로 무장된 다음 웨이크 시각(AlarmGuard 퓨즈 보정
         * 포함)과 남은 시간을 출력해, 슬립 중 기대 웨이크를 로그에서 즉시 대조한다. */
        {
            AppDateTime_t now;
            uint32_t nowSec;
            uint32_t aSec;
            uint32_t bSec;

            if (RTC_GetTime(&now) == APP_STATUS_OK)
            {
                /* 날짜까지 반영한 차분. 시/분/초만 쓰면 일(day)이 무시되어
                 * 48시간 뒤 알람이 "+276s" 처럼 하루 이내로 오독된다.
                 * 무장되지 않은 알람은 due 구조체가 0 이므로 delta 대신 "n/a" 를 쓴다. */
                uint8_t aValid = APP_FALSE;
                uint8_t bValid = APP_FALSE;

                aValid = App_SystemDateTimeToScalar(&alarmADue, &aSec);
                bValid = App_SystemDateTimeToScalar(&alarmBDue, &bSec);
                (void)App_SystemDateTimeToScalar(&now, &nowSec);

                /* [WUT-EWDT] 실제 무장될 주기 WUT 도 함께 남긴다. 계획값과 동일한
                 * 초를 아래 [[WUT]] keepalive armed 줄에서 그대로 무장한다. */
                char wutSleepBuf[24];

                (void)snprintf(wutSleepBuf, sizeof(wutSleepBuf), "+%lus",
                               (unsigned long)s_appWutPlanSeconds);

                APP_LOGN("RTC", "[SleepSchedule] now=%02u/%02u %02u:%02u:%02u | next wake AlarmA(meter)=%02u/%02u %02u:%02u:%02u (+%s, %s) | AlarmB(tx)=%02u/%02u %02u:%02u:%02u (+%s, %s) | WUT(ewdt)=%s",
                         (unsigned)now.month, (unsigned)now.day,
                         (unsigned)now.hour, (unsigned)now.minute, (unsigned)now.second,
                         (unsigned)alarmADue.month, (unsigned)alarmADue.day,
                         (unsigned)alarmADue.hour, (unsigned)alarmADue.minute, (unsigned)alarmADue.second,
                         App_SystemFormatWakeDelta(aValid, aSec, nowSec),
                         (alarmAConfigured == APP_TRUE) ? "armed" : "not-armed",
                         (unsigned)alarmBDue.month, (unsigned)alarmBDue.day,
                         (unsigned)alarmBDue.hour, (unsigned)alarmBDue.minute, (unsigned)alarmBDue.second,
                         App_SystemFormatWakeDelta(bValid, bSec, nowSec),
                         (alarmBConfigured == APP_TRUE) ? "armed" : "not-armed",
                         (s_appWutPlanValid == APP_TRUE) ? wutSleepBuf : "off");
            }
        }

        /* [[TERMINATED-KEEPALIVE]] 위 [[SleepSchedule]] 줄은 알람만 본다. 해지 무기한
         * hold 는 알람이 둘 다 해제되므로 (+n/a, not-armed) 로만 보여 "영원히 안 깨어난다"로
         * 오독된다. 실제로는 주기 WUT 으로 깨어나므로 그 사실을 notice 로 남긴다. */
        if (App_FsmUsimHoldIsPermanent() != 0u)
        {
            APP_LOGN("RTC", "[SleepSchedule] terminated hold: alarms off, next wake via WUT keepalive (~%lus, EWDT feed)",
                     (unsigned long)((APP_RTC_WAKEUP_PERIOD_MS + 999u) / 1000u));
        }

        if (forcedWakeupSeconds > 0u)
        {
            status = App_SystemRtcConfigureWakeupTimerSeconds(forcedWakeupSeconds, &wakeupSeconds);
            if (status == APP_STATUS_OK)
            {
                forcedShortConfigured = APP_TRUE;
                g_appSystemContext.forcedRtcWakeupSeconds = 0u;
                APP_LOGD("RTC", "STOP short WUT=%lus A=%u B=%u",
                         (unsigned long)wakeupSeconds,
                         (unsigned int)alarmAConfigured,
                         (unsigned int)alarmBConfigured);
            }
            else
            {
                APP_LOGD("RTC", "short WUT cfg fail st=%ld", (long)status);
                allowPeriodicFallback = APP_TRUE;
            }
        }

#if (APP_RTC_WAKEUP_PERIOD_TEST_FALLBACK_ONLY == APP_TRUE)
        if ((IsUpdatedRTC() != APP_TRUE) ||
            ((alarmAConfigured != APP_TRUE) && (alarmBConfigured != APP_TRUE)) ||
            ((alarmAStatus != APP_STATUS_OK) && (alarmAStatus != APP_STATUS_NOT_INITIALIZED)) ||
            ((alarmBStatus != APP_STATUS_OK) && (alarmBStatus != APP_STATUS_NOT_INITIALIZED)))
        {
            allowPeriodicFallback = APP_TRUE;
        }
#else
        allowPeriodicFallback = APP_TRUE;
#endif
        /* [[TERMINATED-KEEPALIVE]] 해지 무기한 hold 는 AlarmA/AlarmB 가 모두 해제된다.
         * 이때 주기 WUT(1h) 는 "불필요한 wake" 가 아니라 외부 워치독(TPL5010) DONE 을
         * 먹이는 유일한 수단이다(tIP≈90분, WAKE 핀 미연결). 따라서 반드시 유지한다.
         * attach/send 는 게이트가 차단하므로 망접속 이력은 0회다. */
        if (App_FsmUsimHoldIsPermanent() != 0u)
        {
            /* 실제 무장 초는 아래 fallback 분기에서 성공 후 notice 로 남긴다. */
            allowPeriodicFallback = APP_TRUE;
        }

        if ((forcedShortConfigured != APP_TRUE) && (s_appWutPlanValid == APP_TRUE))
        {
            /* [WUT-EWDT 2026-12-11] StopEnter 계획대로 주기 WUT 를 무장한다.
             * 알람이 함께 무장돼 있어도 유지한다 - 외부 워치독(TPL5010) DONE 피드용이며,
             * WUT wake 는 알람을 소비하지 않으므로(hasAlarmA/B 만 검사) 전송 due 는 불변이다. */
            status = App_SystemRtcArmWakeupTimerPlanned(s_appWutPlanSeconds,
                                                       s_appWutPlanOffset,
                                                       &wakeupSeconds);
            s_appWutPlanValid = APP_FALSE;
            if (status == APP_STATUS_OK)
            {
                long marginSec = (long)APP_WUT_EWDT_TIP_SEC - (long)wakeupSeconds;

                /* [WUT-EWDT 2026-12-14] cfg = 설정 상한, tIP = 하드웨어 한계,
                 * capped = 계산값이 상한을 넘어 잘렸다는 뜻(주기 설정이 tIP 근접). */
                APP_LOGN("RTC", "[WUT] keepalive armed -> %lus (cfg %lus, tIP~%us, margin %lds, A=%u B=%u)%s%s",
                         (unsigned long)wakeupSeconds,
                         (unsigned long)APP_WUT_EWDT_WUT_SEC,
                         (unsigned)APP_WUT_EWDT_TIP_SEC,
                         marginSec,
                         (unsigned int)alarmAConfigured,
                         (unsigned int)alarmBConfigured,
                         (s_appWutPlanCapped == APP_TRUE) ? " ** capped **" : "",
                         (marginSec <= 0L) ? " ** DANGER: tIP exceeded **" : "");
            }
            else
            {
                APP_LOGW("RTC", "[WUT] keepalive arm fail st=%ld -> alarms only", (long)status);
            }
        }
        else if (((alarmAConfigured == APP_TRUE) || (alarmBConfigured == APP_TRUE)) &&
            (forcedShortConfigured != APP_TRUE))
        {
            App_SystemRtcDisableWakeupTimer();
            APP_LOGD("RTC", "STOP alarms A=%u B=%u WUT=off",
                     (unsigned int)alarmAConfigured,
                     (unsigned int)alarmBConfigured);
        }
        else if ((alarmAConfigured == APP_TRUE) || (alarmBConfigured == APP_TRUE))
        {
            APP_LOGD("RTC", "STOP alarms A=%u B=%u shortWUT=%lus",
                     (unsigned int)alarmAConfigured,
                     (unsigned int)alarmBConfigured,
                     (unsigned long)wakeupSeconds);
        }
        else if (forcedShortConfigured == APP_TRUE)
        {
            APP_LOGD("RTC", "STOP shortWUT only=%lus", (unsigned long)wakeupSeconds);
        }
        else if (allowPeriodicFallback == APP_TRUE)
        {
            APP_LOGD("LP", "RTCConfigureWakeupTimer fallback (test/debug/recovery only)");
            /* [WUT-EWDT 2026-12-14] fallback 은 App_SystemRtcConfigureWakeupTimer 가 자체
             * 식으로 초를 계산해 plan 클램프를 거치지 않는다. 여기서 한 번 더 자른다. */
            if (wakeupSeconds > APP_WUT_EWDT_WUT_SEC)
            {
                wakeupSeconds = APP_WUT_EWDT_WUT_SEC;
                s_appWutPlanCapped = APP_TRUE;
            }
            status = App_SystemRtcConfigureWakeupTimer(&wakeupSeconds);
            if (status != APP_STATUS_OK)
            {
                APP_LOGD("LP", "RtcConfigureWakeupTimer");
                return status;
            }

            APP_LOGD("RTC", "STOP periodic fallback:%ds", wakeupSeconds);

            /* [[TERMINATED-KEEPALIVE]] 실무장 초를 notice 로 남긴다.
             * 외부 워치독 TPL5010 은 REXT=150k 로 tIP≈5400s(90분) 이고 WAKE 핀이
             * 미연결이라, 이 WUT 이 DONE(PB5) 을 먹이는 유일한 수단이다.
             * 여기 찍히는 초가 5400 에 근접하거나 넘으면 EWDT 리셋 위험이다. */
            if (App_FsmUsimHoldIsPermanent() != 0u)
            {
                long marginSec = 5400L - (long)wakeupSeconds;
                APP_LOGN("RTC", "[WUT] keepalive armed -> %lus (TPL5010 tIP~5400s, margin %lds)%s",
                         (unsigned long)wakeupSeconds, marginSec,
                         (marginSec <= 0L) ? " ** DANGER: tIP exceeded **" : "");
            }
        }
        else
        {
            App_SystemRtcDisableWakeupTimer();
            APP_LOGD("RTC", "No AlarmA/B configured and periodic fallback suppressed");
        }
    }
    #if 0 //TODO delete
    else if(g_appSystemContext.oldWakeSourceMask & APP_SYSTEM_WAKE_SRC_LPTIM)
    {
        float fTemp = 0.0;
        uint32_t wakeupSeconds = 0;
        uint32_t lptim1_prescaler = (APP_SYSTEM_LPTIM1_PRESCALER == LPTIM_PRESCALER_DIV32) ? 32:
                                    ((APP_SYSTEM_LPTIM1_PRESCALER == LPTIM_PRESCALER_DIV64) ? 64: 128);
        fTemp = (((APP_SYSTEM_LPTIM1_ARR+1) * lptim1_prescaler)/32768) + 0.5;
        wakeupSeconds = (uint32_t)fTemp;
        g_appSystemContext.oldWakeSourceMask &= ~APP_SYSTEM_WAKE_SRC_LPTIM;
        APP_LOGD("LPTIM", "STOP periodic:%ds", wakeupSeconds);
    }
    #endif

    standbyPrepareState = App_SystemPrepareNfcStandbyForStop();

    status = App_SystemPrepareForStop();
    if (status != APP_STATUS_OK)
    {
        App_SystemRollbackNfcStandbyIfNeeded(standbyPrepareState);
        APP_LOGD("LP", "systemPrepareForStop");
        return status;
    }

    App_SystemForceAdcFullOffBeforeStop();

    g_appSystemContext.lastLowPowerMode = APP_SYSTEM_LP_MODE_STOP;
    g_appSystemContext.lastStopEntryTickMs = HAL_GetTick();
    g_appSystemContext.wakeSourceMask = APP_SYSTEM_WAKE_SRC_NONE;

    // this don't print because stopped external interface.
    APP_LOGD("LP", "STOP candidate=%lu qual=%u idle=%lu sleep=%lu stop=%lu dryrun=%u",
             (unsigned long)g_appSystemContext.stopCandidateCount,
             (unsigned int)g_appSystemContext.stopQualificationCount,
             (unsigned long)g_appSystemContext.idleCounter,
             (unsigned long)g_appSystemContext.sleepEntryCount,
             (unsigned long)g_appSystemContext.stopEntryCount,
             (unsigned int)APP_LP_STOP_DEBUG_DRY_RUN);

#if (APP_LP_STOP_DEBUG_DRY_RUN == APP_TRUE)
    g_appSystemContext.stopDryRunCount++;
    App_SystemNotifyWakeSource(APP_SYSTEM_WAKE_SRC_DEBUG_DRYRUN);
    status = App_SystemRecoverFromStop();
    if (status != APP_STATUS_OK)
    {
        App_SystemRollbackNfcStandbyIfNeeded(standbyPrepareState);
        return status;
    }
    App_SystemRecoverNfcAfterWake(standbyPrepareState);
	
	adcRestoreStatus = App_SystemRestoreAdcAfterWakeFromStop();
    if (adcRestoreStatus != APP_STATUS_OK)
    {
        APP_LOGD("LP", "ADC restore after STOP dry-run failed: status=%lu", (unsigned long)adcRestoreStatus);
        return adcRestoreStatus;
    }
    // this don't print because stopped external interface.
    APP_LOGD("LP", "STOP dry-run only: candidate=%lu dryrun=%lu wake=%s",
             (unsigned long)g_appSystemContext.stopCandidateCount,
             (unsigned long)g_appSystemContext.stopDryRunCount,
             App_SystemGetWakeSourceString());
    return APP_STATUS_OK;
#else

    /* Stop 진입 직전 WWDG 최대 충전 */
    HAL_WWDG_Refresh(APP_WWDG_HANDLE);

    // nfc prepare
    g_nfcTagHandle.sleep_enter_tick = HAL_GetTick();
#if (APP_NFC_ENTER_STANDBY_BEFORE_MCU_STOP != APP_TRUE)
    g_nfcTagHandle.state            = NFC_STATE_STOP;
#endif

    // Stop 진입 전 RTC 시간 저장
    rtc_time_before_stop = RTC_GetTimeMs();

    __HAL_RTC_WAKEUPTIMER_CLEAR_FLAG(&hrtc, RTC_FLAG_WUTF);
    __HAL_PWR_CLEAR_FLAG(PWR_FLAG_WU);

    APP_LOGD("LP",
             "STOP enter prep: rtc_before=%llu old_wake_mask=0x%08lX pending_flags=0x%08lX",
             (unsigned long long)rtc_time_before_stop,
             (unsigned long)g_appSystemContext.oldWakeSourceMask,
             (unsigned long)g_wakeup_ctx.pending_flags);

#if (APP_DEBUG_NO_STOP == APP_TRUE)
    /* [DBG-NO-STOP] 실제 딥슬립 대신 active wait. ULP/플래시 파워다운은 적용하지 않는다. */
    App_SystemDebugNoStopWait();
#else
    HAL_PWREx_EnableUltraLowPower();   /* VREFINT off in Stop */
    HAL_PWREx_EnableFastWakeUp();      /* VREFINT 안정 대기 skip */
    __HAL_FLASH_SLEEP_POWERDOWN_ENABLE();

    HAL_SuspendTick();
    HAL_PWR_EnterSTOPMode(PWR_LOWPOWERREGULATOR_ON, PWR_STOPENTRY_WFI);
#endif

    /*
    * ---- Entry STOP mode
    */

    status = App_ClockRecoverAfterStop();
#if (APP_DEBUG_NO_STOP != APP_TRUE)
    HAL_ResumeTick();
#endif
    if (status != APP_STATUS_OK)
    {
        return status;
    }
    status = App_SystemRecoverFromStop();
    if (status != APP_STATUS_OK)
    {
        App_SystemRollbackNfcStandbyIfNeeded(standbyPrepareState);
        return status;
    }

    App_SystemRecoverNfcAfterWake(standbyPrepareState);

    /* [NFC-ED-RESAMPLE 2026-12-15] STOP 에서 막 깨어난 시점은 칩이 standby 복귀를
     * 마쳐 I2C 로 ED 레벨을 읽을 수 있는 유일한 창이다. 여기서 한 번 샘플링해
     * 에지 IRQ 를 놓친 태깅을 되살린다(이미 래치돼 있으면 즉시 반환).
     * dry-run 경로가 아닌 실제 STOP wake 경로에만 둔다. */
    App_FsmNfcEdLevelResample();

    adcRestoreStatus = App_SystemRestoreAdcAfterWakeFromStop();
    if (adcRestoreStatus != APP_STATUS_OK)
    {
        APP_LOGD("LP", "ADC restore after STOP wake failed: status=%lu", (unsigned long)adcRestoreStatus);
        return adcRestoreStatus;
    }

    if (g_appSystemContext.stopNoWakeRequested == APP_TRUE)
    {
        APP_LOGD("LP", "fatal no-wake STOP woke unexpectedly -> re-enter STOP");
        g_appSystemContext.stopRequested = APP_TRUE;
        g_appSystemContext.stopQualificationCount = APP_LP_STOP_MIN_IDLE_QUALIFY_COUNT;
        return APP_STATUS_OK;
    }

    // Wake-up 후 경과 시간 계산 및 보정
    uint64_t rtc_time_after = RTC_GetTimeMs() + 100; //100msec tunnning
    uint32_t elapsed_ms = CalcElapsedMs(rtc_time_before_stop, rtc_time_after);
    
    // 전역 offset에 누락된 시간 누적
    g_tick_offset += elapsed_ms;

    wakeup_process_all_pending();

    /* Wakeup 직후 WWDG 즉시 Refresh (안전 마진 확보) */
    HAL_WWDG_Refresh(APP_WWDG_HANDLE);

    debug_print_wakeup_info();

    g_appSystemContext.oldWakeSourceMask |= g_appSystemContext.wakeSourceMask;

    if (g_appSystemContext.wakeSourceMask == APP_SYSTEM_WAKE_SRC_NONE)
    {
        App_SystemNotifyWakeSource(APP_SYSTEM_WAKE_SRC_UNKNOWN);
    }

    g_appSystemContext.stopEntryCount++;

    APP_LOGN("LP", "[StopExit] wake=%s mask=0x%x count=%lu tick=%lu",
             App_SystemGetWakeSourceString(),
             g_appSystemContext.wakeSourceMask,
             (unsigned long)g_appSystemContext.stopEntryCount,
             (unsigned long)g_appSystemContext.lastWakeTickMs);

    return APP_STATUS_OK;
#endif
}

static void App_SystemHandleIdle(void)
{
    AppStatus_t status;
    const AppFsmSummary_t *p_fsmSummary;

    p_fsmSummary = App_FsmGetSummary();
    g_appSystemContext.idleCounter++;

    if (g_appSystemContext.stopRequested == APP_TRUE)
    {
        if (g_appSystemContext.stopQualificationCount < 0xFFu)
        {
            if (APP_RTC_WAKEUP_PERIOD_MS > 0)
            {
                g_appSystemContext.stopQualificationCount++;
            }
        }

        APP_LOGD("LP",
                 "STOP qualify: step=%u/%u decision=%s idle=%lu dispatch=%lu",
                 (unsigned int)g_appSystemContext.stopQualificationCount,
                 (unsigned int)APP_LP_STOP_MIN_IDLE_QUALIFY_COUNT,
                 App_FsmGetDecisionString(),
                 (unsigned long)g_appSystemContext.idleCounter,
                 (unsigned long)((p_fsmSummary != NULL) ? p_fsmSummary->lastLoopDispatchCount : 0u));

        if (g_appSystemContext.stopQualificationCount >= APP_LP_STOP_MIN_IDLE_QUALIFY_COUNT)
        {
            APP_LOGD("LP", "STOP go stop=%u nw=%u q=%u dec=%s idle=%lu disp=%lu",
                     (unsigned int)g_appSystemContext.stopRequested,
                     (unsigned int)g_appSystemContext.stopNoWakeRequested,
                     (unsigned int)g_appSystemContext.stopQualificationCount,
                     App_FsmGetDecisionString(),
                     (unsigned long)g_appSystemContext.idleCounter,
                     (unsigned long)((p_fsmSummary != NULL) ? p_fsmSummary->lastLoopDispatchCount : 0u));

            g_appSystemContext.stopRequested = APP_FALSE;

            App_SystemResetStopQualification();
            status = App_SystemEnterStopMode();
            if (status != APP_STATUS_OK)
            {
                g_appSystemContext.fsmStatus = status;
                App_ErrorRecord(status, __FILE__, __LINE__);
                APP_LOGD("LP", "STOP entry/exit failed: status=%lu", (unsigned long)status);
            }
            return;
        }
    }
    else
    {
        App_SystemResetStopQualification();
    }

    APP_LOGD("SYS",
             "idle mode=%s stop=%u idle=%lu disp=%lu",
             (APP_FSM_USE_WFI_IDLE == APP_TRUE) ? "WFI" : "delay",
             (unsigned int)g_appSystemContext.stopRequested,
             (unsigned long)g_appSystemContext.idleCounter,
             (unsigned long)((p_fsmSummary != NULL) ? p_fsmSummary->lastLoopDispatchCount : 0u));

    if (APP_FSM_USE_WFI_IDLE == APP_TRUE)
    {
        g_appSystemContext.lastLowPowerMode = APP_SYSTEM_LP_MODE_SLEEP;
        g_appSystemContext.lastSleepEntryTickMs = HAL_GetTick();
        g_appSystemContext.sleepEntryCount++;
        __WFI();
    }
    else
    {
        g_appSystemContext.lastLowPowerMode = APP_SYSTEM_LP_MODE_RUN;
        HAL_Delay(APP_FSM_IDLE_DELAY_MS);
    }
}

    #if 0 //TODO delete
void App_SystemHandleLptim1AutoReloadMatchCallback(void)
{
    if (g_appSystemContext.stopNoWakeRequested == APP_TRUE)
    {
        APP_LOGD("LP", "Ignore LPTIM wake in fatal no-wake STOP");
        return;
    }

    g_appSystemContext.lptimWakeEventCount++;
    App_SystemNotifyWakeSource(APP_SYSTEM_WAKE_SRC_LPTIM);
    App_SystemQueueStateCommand(APP_FSM_STATE_LPTIM_WAKE_SERVICE);

    APP_LOGD("LP",
             "Wake source callback: LPTIM count=%lu raw_isr=0x%08lX pending=0x%08lX",
             (unsigned long)g_appSystemContext.lptimWakeEventCount,
             (unsigned long)g_wakeup_ctx.raw_lptim_isr,
             (unsigned long)g_wakeup_ctx.pending_flags);
}
    #endif

void App_SystemHandleRtcCallBack(void)
{
    if (g_appSystemContext.stopNoWakeRequested == APP_TRUE)
    {
        APP_LOGD("LP", "Ignore RTC wake in fatal no-wake STOP");
        return;
    }

    g_appSystemContext.rtcWakeEventCount++;
    App_SystemNotifyWakeSource(APP_SYSTEM_WAKE_SRC_RTC);
    App_SystemQueueStateCommand(APP_FSM_STATE_RTC_WAKE_SERVICE);
    App_SystemQueueStateCommand(APP_FSM_STATE_WATCHDOG_FEED);

    APP_LOGD("LP",
             "RTC wake cnt=%lu rtc=0x%08lX pend=0x%08lX af=0x%08lX",
             (unsigned long)g_appSystemContext.rtcWakeEventCount,
             (unsigned long)g_wakeup_ctx.raw_rtc_isr,
             (unsigned long)g_wakeup_ctx.pending_flags,
             (unsigned long)g_appSystemContext.pendingRtcAlarmFlags);
}

void App_SystemHandleExtiCallBack(uint16_t GPIO_Pin)
{
    if (g_appSystemContext.stopNoWakeRequested == APP_TRUE)
    {
        APP_LOGD("LP", "Ignore EXTI wake pinmask=0x%04X in fatal no-wake STOP", (unsigned int)GPIO_Pin);
        return;
    }

    APP_LOGD("LP",
             "EXTI wake pin=0x%04X exti=0x%08lX pend=0x%08lX",
             (unsigned int)GPIO_Pin,
             (unsigned long)g_wakeup_ctx.raw_exti_pr,
             (unsigned long)g_wakeup_ctx.pending_flags);

    switch (GPIO_Pin)
    {
        case NFC_ED_Pin:
            App_SystemNotifyWakeSource(APP_SYSTEM_WAKE_SRC_NFC_ED);
            App_SystemQueueStateCommand(APP_FSM_STATE_NFC_WAIT_EVENT);
            break;

        default:
            APP_LOGD("LP", "Unhandled EXTI wake pinmask=0x%04X", (unsigned int)GPIO_Pin);
            break;
    }
}

AppStatus_t App_SystemInit(void)
{
    AppStatus_t status;
    const AppClockContext_t *clockContext;

    (void)memset(&g_appSystemContext, 0, sizeof(g_appSystemContext));
    App_ErrorInit();

    g_appSystemContext.bootStage = APP_BOOT_STAGE_HAL_READY;
    g_appSystemContext.selfTestStatus = APP_STATUS_NOT_INITIALIZED;
    g_appSystemContext.fsmStatus = APP_STATUS_NOT_INITIALIZED;
    g_appSystemContext.lastLowPowerMode = APP_SYSTEM_LP_MODE_RUN;

    APP_RETURN_IF_FALSE(App_ClockIsInitialized() == APP_TRUE, APP_STATUS_CLOCK_NOT_INITIALIZED);

    clockContext = App_ClockGetContext();
    APP_RETURN_IF_FALSE(clockContext->initialized == APP_TRUE, APP_STATUS_CLOCK_NOT_INITIALIZED);

    g_appSystemContext.bootSysClockHz = clockContext->sysclkHz;
    g_appSystemContext.bootStage = APP_BOOT_STAGE_CLOCK_READY;

    status = App_SystemValidateHandles();
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    g_appSystemContext.bootStage = APP_BOOT_STAGE_PERIPH_READY;
    App_SystemApplySafeOutputs();
    App_SystemConfigureWakeupInterrupts();

    status = App_SystemInitRtcWakeup();
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    status = App_SystemInitLowPowerGpio();
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    status = App_MeterStorageInit();
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    status = App_DeviceConfigInit();
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    /* [BUZZER-POLICY 2026-12-03] 부팅 부저 — device config 로드 뒤라야 on/off 를
     * 지킬 수 있다. main.c 의 MX_GPIO_Init_2 부저는 여기로 옮겼다. */
    App_BuzzerBootNotify();

    /* [DEV-SERIAL20 2026-12-29] 'F' 표기 폐지. 미주입(우편 000 + 통신사 0)과 부분 주입
     * (한쪽만 0)을 구분해 WARN 만 남긴다 — 전송은 정상 수행(정책: WARN only).
     * (부저 정책상 일반 부팅음 뒤 한 번 더 — 동작에는 영향 없음) */
    {
        uint8_t serial20[APP_DEVICE_SERIAL_LEN];
        uint8_t provState;

        App_MeterServerBuildDeviceSerial(serial20);
        provState = App_MeterServerSerialProvisionState(serial20);
        if (provState != APP_DEVICE_SERIAL_STATE_PROVISIONED)
        {
            APP_LOGW("SYS", "[ProvWarn] dev_serial %s (%.20s) -> set serial_no <10 digits> "
                            "(tx unaffected)",
                     App_MeterServerSerialProvisionName(provState), (const char *)serial20);
            App_BuzzerProvisionWarnNotify();
        }
    }

    status = App_MeterServerOptionsInit();
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    g_appSystemContext.bootStage = APP_BOOT_STAGE_GPIO_LP_READY;

    status = App_DebugConsoleInit();
    if (status != APP_STATUS_OK)
    {
        APP_LOGD("SYS", "debug console init skipped status=%d", (int)status);
    }
    else
    {
        g_appSystemContext.debugReady = APP_TRUE;
        g_appSystemContext.bootStage = APP_BOOT_STAGE_DEBUG_READY;
    }

    status = App_SystemPrintBootLogs();
    if (status != APP_STATUS_OK)
    {
        return status;
    }

    // booting info
    Print_BootInfo(&g_boot_info);

    App_DeviceConfigInfo();
    App_MeterServerOptionsInfo();
    App_ReservedEepromInfo();
    App_MeterStorageInfo();

    App_NBIoTAtInit();
    App_MeterInit();
    App_NfcInit();

#if defined(SUPPORT_SELFTEST) || (APP_WAKE_DATA_COLLECTION_ALWAYS_ENABLE == APP_TRUE)
    /* Early self-test context init:
     * 기존에는 App_SelfTestInit()이 App_SystemRunBootSelfTest()/
     * App_SystemRunWakeDataCollection() 내부에서만 호출되었고, 이 경로는
     * FSM이 APP_FSM_STATE_NBIOT_EXCHANGE_AT까지 도달해야만 진입 가능했다.
     * 따라서 NB-IoT boot banner/AT 응답 실패처럼 부트 초기에 탈락하는 경우
     * g_appSelfTestContext.initialized == FALSE 상태가 남아
     * NFC RUN_SUMMARY_GET / 주기 self-test가 APP_STATUS_NOT_INITIALIZED로
     * 조기 반환될 수 있다.
     * NB-IoT 성공 여부와 무관하게 부팅 시점에 선행 초기화한다. */
    status = App_SelfTestInit();
    if (status != APP_STATUS_OK)
    {
        APP_LOGD("SELF", "boot pre-init fail st=%lu", (unsigned long)status);
        /* self-test 초기화 실패는 부팅 중단 사유로 보지 않고 계속 진행 */
    }
    else
    {
        APP_LOGD("SELF", "self ctx pre-init @boot");
    }
#endif

    status = App_SystemInitFsm();
    if (status != APP_STATUS_OK)
    {
        g_appSystemContext.fsmStatus = status;
        return status;
    }

    g_appSystemContext.initialized = APP_TRUE;
    g_appSystemContext.bootStage = APP_BOOT_STAGE_APP_READY;

    APP_LOGD("SYS", "init attach/selftest/report -> FSM");

    APP_LOGD("SYS", "Application ready: boot=%lu/%lu stop_req=%u",
                                 (unsigned long)g_appSystemContext.bootStage,
                                 (unsigned long)APP_BOOT_STAGE_APP_READY,
                                 (unsigned int)g_appSystemContext.stopRequested);


    return APP_STATUS_OK;
}

/* [BOOT-RESET-FLAGS 2026-12-17] 부팅 리셋 원인 조회.
 *  app_system.h:211 에 선언만 있고 정의가 없어, APP_BUILD_IS_PRODUCTION == APP_TRUE
 *  (APP_STORAGE_MODE_ENABLE == APP_TRUE) 빌드가 링크 단계에서
 *  "undefined reference to App_SystemGetBootResetFlags" 로 실패했다. (app_fsm.c:5334 호출)
 *  Get_BootInfo() 가 RCC->CSR 을 __HAL_RCC_CLEAR_RESET_FLAGS() 직전에 g_boot_info.reset_flags
 *  로 캐시하므로 그 값을 그대로 쓴다(선언 주석의 '클리어 전' 의미). 이 캐시는 main.c:514 의
 *  부팅 초반 1회 호출에서 채워진다.
 *  아직 채워지지 않은 경우(0)에만 하드웨어 레지스터를 직접 읽는다 - 그 시점은 아직 클리어 전이다.
 *  반환값은 리셋 플래그 비트만 추린다(RCC->CSR 의 LSEON/RTCSEL/RTCCLK 등 설정 비트 제외). */
#define APP_SYSTEM_RESET_FLAG_MASK  (RCC_CSR_LPWRRSTF | RCC_CSR_WWDGRSTF | \
                                     RCC_CSR_IWDGRSTF  | RCC_CSR_SFTRSTF  | \
                                     RCC_CSR_PORRSTF   | RCC_CSR_PINRSTF  | \
                                     RCC_CSR_OBLRSTF   | RCC_CSR_FWRSTF)

uint32_t App_SystemGetBootResetFlags(void)
{
    uint32_t flags = g_boot_info.reset_flags;

    if (flags == 0u)
    {
        flags = RCC->CSR;
    }

    return (flags & APP_SYSTEM_RESET_FLAG_MASK);
}

AppBootResetCause_t App_SystemGetBootResetCause(void)
{
    return g_appSystemContext.bootResetCause;
}

void App_SystemProcess(void)
{
    AppStatus_t status;
    const AppFsmSummary_t *p_fsmSummary;

    if (g_appSystemContext.initialized != APP_TRUE)
    {
        App_ErrorRecord(APP_STATUS_NOT_INITIALIZED, __FILE__, __LINE__);
        App_ErrorTrap();
    }

    status = App_FsmRun();
    g_appSystemContext.fsmStatus = status;
    if (status != APP_STATUS_OK)
    {
        App_ErrorRecord(status, __FILE__, __LINE__);
        APP_LOGD("SYS", "FSM run failed: status=%lu", (unsigned long)status);
    }

    p_fsmSummary = App_FsmGetSummary();
    if (((p_fsmSummary != NULL) && (p_fsmSummary->lastLoopDispatchCount == 0u)) ||
        (g_appSystemContext.stopRequested == APP_TRUE))
    {
        if ((p_fsmSummary != NULL) &&
            (p_fsmSummary->lastLoopDispatchCount != 0u) &&
            (g_appSystemContext.stopRequested == APP_TRUE))
        {
            APP_LOGD("LP",
                     "idle gate forced: dispatch=%lu decision=%s stop_req=%u",
                     (unsigned long)p_fsmSummary->lastLoopDispatchCount,
                     App_FsmGetDecisionString(),
                     (unsigned int)g_appSystemContext.stopRequested);
        }
        App_SystemHandleIdle();
    }
    else
    {
        g_appSystemContext.lastLowPowerMode = APP_SYSTEM_LP_MODE_RUN;
        App_SystemResetStopQualification();
    }

    g_appSystemContext.loopCounter++;
}

/* ============================================================================
 * [DELAY-WFI 2026-12-17] 선택형 절전 대기
 *
 * HAL_Delay() 는 busy-wait 이라 대기 내내 RUN 전류를 소모한다.
 * 이 헬퍼는 SysTick(1ms) 인터럽트로 WFI 를 깨워 같은 시간을 Sleep 으로 보낸다.
 *
 *  - 전역 HAL_Delay 오버라이드가 아니라, 이득이 큰 호출부만 골라 쓰는 헬퍼다.
 *  - 대기 중 코어 클록이 멈추므로 SysTick 은 동작하지 않는다 -> WFI 가 대기를 깨운다.
 *  - 대기 길이는 종전과 동일(1 tick 가산 규칙도 HAL 원본과 같다). WFI 는 SysTick 이
 *    곧 깨우므로 호출당 오버슈트는 1ms 미만이다.
 *  - PRIMASK=1(인터럽트 차단) 이면 SysTick 이 못 들어와 tick 이 흐르지 않는다.
 *    종전 HAL_Delay 는 이때 영구 정지(WWDG 리셋)했으나, 여기서는 WFI 반복 상한에서
 *    빠져나와 카운터에 기록만 남긴다(상한 도달 = tick 정지 상태라는 진단 신호).
 *  - SLEEPDEEP 은 여기서 건드리지 않는다. HAL_PWR_EnterSTOPMode() 가 탈출 시
 *    스스로 해제하며(stm32l0xx_hal_pwr.c), STOP 구간(tick 정지)에서는 이 헬퍼를
 *    호출하지 않는다. 호출 순서는 app_system.c STOP 경로 주석 참조.
 * ========================================================================== */
static volatile uint32_t g_appSystemDelayWfiCount;   /* WFI 진입 누적(진단) */
static volatile uint32_t g_appSystemDelayGuardHit;   /* tick 정지로 상한 탈출한 횟수 */

uint32_t App_DelaySleepGetWfiCount(void)
{
    return g_appSystemDelayWfiCount;
}

uint32_t App_DelaySleepGetGuardHitCount(void)
{
    return g_appSystemDelayGuardHit;
}

void App_DelaySleep(uint32_t delayMs)
{
#if (APP_DELAY_WFI_ENABLE == APP_TRUE)
    uint32_t tickstart = HAL_GetTick();
    uint32_t wait = delayMs;
    uint32_t guardMax;
    uint32_t guard = 0u;

    if (delayMs == 0u)
    {
        return;
    }

    /* HAL 원본과 동일: 최소 대기 보장을 위해 1 tick 가산 */
    if (wait < HAL_MAX_DELAY)
    {
        wait += (uint32_t)uwTickFreq;
    }

    /* 정상 동작은 대기 1ms 당 WFI 1회 수준이므로 이 상한에 닿지 않는다. */
    guardMax = (wait > (0xFFFFFFFFu / 64u)) ? 0xFFFFFFFFu : ((wait * 64u) + 1024u);

    while ((HAL_GetTick() - tickstart) < wait)
    {
        if (guard >= guardMax)
        {
            g_appSystemDelayGuardHit++;
            break;
        }
        guard++;
        g_appSystemDelayWfiCount++;
        __WFI();
    }
#else
    HAL_Delay(delayMs);
#endif
}

AppStatus_t App_SystemOnBeforeStopEnter(void)
{
    AppStatus_t status;

    APP_RETURN_IF_FALSE((g_appSystemContext.bootStage >= APP_BOOT_STAGE_GPIO_LP_READY), APP_STATUS_NOT_INITIALIZED);
    status = App_GpioLpOnBeforeStopEnter();
    APP_LOGD("LP", "before STOP status=%lu", (unsigned long)status);
    return status;
}

AppStatus_t App_SystemOnAfterStopExit(void)
{
    AppStatus_t status;

    APP_RETURN_IF_FALSE((g_appSystemContext.bootStage >= APP_BOOT_STAGE_GPIO_LP_READY), APP_STATUS_NOT_INITIALIZED);
    status = App_GpioLpOnAfterStopExit();
    APP_LOGD("LP", "after STOP status=%lu wake=%s", (unsigned long)status, App_SystemGetWakeSourceString());
    return status;
}

AppStatus_t App_SystemPrepareForStop(void)
{
    return App_SystemOnBeforeStopEnter();
}

AppStatus_t App_SystemRecoverFromStop(void)
{
    return App_SystemOnAfterStopExit();
}

AppStatus_t App_SystemSetNbiotPowered(uint8_t powered)
{
    APP_RETURN_IF_FALSE((g_appSystemContext.bootStage >= APP_BOOT_STAGE_GPIO_LP_READY), APP_STATUS_NOT_INITIALIZED);
    return App_GpioLpSetNbiotPowered(powered);
}

AppStatus_t App_SystemRequestLowPower(uint8_t allowStop)
{
    uint8_t previousRequest;
    const AppFsmSummary_t *p_fsmSummary;

    APP_RETURN_IF_FALSE((allowStop == APP_FALSE) || (allowStop == APP_TRUE), APP_STATUS_INVALID_PARAM);

    previousRequest = g_appSystemContext.stopRequested;
    g_appSystemContext.stopRequested = allowStop;

    APP_LOGD("LP",
             "STOP req prev=%u new=%u nw=%u tick=%lu",
             (unsigned int)previousRequest,
             (unsigned int)allowStop,
             (unsigned int)g_appSystemContext.stopNoWakeRequested,
             (unsigned long)HAL_GetTick());

    if (allowStop == APP_TRUE)
    {
        g_appSystemContext.lastStopRequestTickMs = HAL_GetTick();
    }
    else
    {
        /* 중요:
         * 일반 STOP 취소는 stopRequested만 해제한다.
         * stopNoWakeRequested는 여기서 건드리지 않는다.
         * no-wake 정책은 App_SystemRequestLowPowerNoWake()만 관리한다.
         */
        App_SystemResetStopQualification();
    }

    p_fsmSummary = App_FsmGetSummary();
    if ((previousRequest != allowStop) )
    {
        APP_LOGD("LP",
                 "stop=%u dec=%s disp=%lu q=%u nw=%u",
                 (unsigned int)allowStop,
                 App_FsmGetDecisionString(),
                 (unsigned long)((p_fsmSummary != NULL) ? p_fsmSummary->lastLoopDispatchCount : 0u),
                 (unsigned int)g_appSystemContext.stopQualificationCount,
                 (unsigned int)g_appSystemContext.stopNoWakeRequested);
    }
    return APP_STATUS_OK;
}

AppStatus_t App_SystemRequestLowPowerNoWake(uint8_t allowStopNoWake)
{
    APP_RETURN_IF_FALSE((allowStopNoWake == APP_FALSE) || (allowStopNoWake == APP_TRUE), APP_STATUS_INVALID_PARAM);

    APP_LOGD("LP", "STOP no-wake new=%u before=%u",
             (unsigned int)allowStopNoWake,
             (unsigned int)g_appSystemContext.stopRequested);

    if (allowStopNoWake == APP_TRUE)
    {
        g_appSystemContext.stopNoWakeRequested = APP_TRUE;
        return App_SystemRequestLowPower(APP_TRUE);
    }

    /* no-wake 해제는 전용 경로에서만 명시적으로 수행 */
    g_appSystemContext.stopNoWakeRequested = APP_FALSE;
    return App_SystemRequestLowPower(APP_FALSE);
}

const AppSystemContext_t *App_SystemGetContext(void)
{
    return &g_appSystemContext;
}

const char *App_SystemGetVersionString(void)
{
    return APP_FW_VERSION_STRING;
}

void Get_BootInfo(AppBootInfo_t *pBootInfo)
{
    /* 리셋 플래그 저장 (클리어 전에) */
    pBootInfo->reset_flags = RCC->CSR;

    /* 백업 레지스터 읽기 */
    pBootInfo->bkp0 = RTC->BKP0R;
    pBootInfo->bkp1 = RTC->BKP1R;
    pBootInfo->bkp2 = RTC->BKP2R;
    pBootInfo->bkp3 = RTC->BKP3R;
    pBootInfo->bkp4 = RTC->BKP4R;

    /* === 3) 리셋 플래그 클리어 === */
    __HAL_RCC_CLEAR_RESET_FLAGS();

    /* === 4) BKP 레지스터를 정상 부팅 상태로 마킹 === */
    RTC->BKP0R = NORMAL_BOOT_MAGIC;
    RTC->BKP1R = 0x00000000;
    RTC->BKP2R = 0x00000000;
    RTC->BKP3R = 0x00000000;
    RTC->BKP4R = 0x00000000;
}

static void Print_BootInfo(AppBootInfo_t *pBootInfo)
{
    APP_LOGI("BOOT", "=== Boot info ===");

    /* --- 리셋 원인 표시 --- */
    APP_LOGI("BOOT", "reset_flags=0x%08lX",
           (unsigned long)pBootInfo->reset_flags);

    if (pBootInfo->reset_flags & RCC_CSR_LPWRRSTF)
        APP_LOGI("BOOT", " LPWR");
    if (pBootInfo->reset_flags & RCC_CSR_WWDGRSTF)
        APP_LOGI("BOOT", " WWDG");
    if (pBootInfo->reset_flags & RCC_CSR_IWDGRSTF)
        APP_LOGI("BOOT", " IWDG");
    if (pBootInfo->reset_flags & RCC_CSR_SFTRSTF)
        APP_LOGI("BOOT", " SFT");
    if (pBootInfo->reset_flags & RCC_CSR_PORRSTF)
        APP_LOGI("BOOT", " POR/PDR");
    if (pBootInfo->reset_flags & RCC_CSR_PINRSTF)
        APP_LOGI("BOOT", " NRST");
    if (pBootInfo->reset_flags & RCC_CSR_OBLRSTF)
        APP_LOGI("BOOT", " OBL");

    /* --- 백업 레지스터 내용 표시 --- */
    APP_LOGI("BOOT", "backup");
    APP_LOGI("BOOT", "  BKP0R = 0x%08lX", (unsigned long)pBootInfo->bkp0);
    APP_LOGI("BOOT", "  BKP1R = 0x%08lX", (unsigned long)pBootInfo->bkp1);
    APP_LOGI("BOOT", "  BKP2R = 0x%08lX", (unsigned long)pBootInfo->bkp2);
    APP_LOGI("BOOT", "  BKP3R = 0x%08lX", (unsigned long)pBootInfo->bkp3);
    APP_LOGI("BOOT", "  BKP4R = 0x%08lX", (unsigned long)pBootInfo->bkp4);

    /* BKP0R 의미 해석 */
    if(pBootInfo->bkp0 == WWDG_RESET_MAGIC)
    {
        APP_LOGI("BOOT", "  -> WWDG abnormal");
    }
    else if(pBootInfo->bkp0 == NORMAL_BOOT_MAGIC)
    {
        APP_LOGI("BOOT", "  -> prev normal");
    }
    else if(pBootInfo->bkp0 == 0)
    {
        if((pBootInfo->bkp1 == 0) && (pBootInfo->bkp2 != EXT_WATCHDOG_TEST_ARM_MAGIC))
        {
            APP_LOGI("BOOT", "  -> BKP clr");
        }
    }
    else
    {
        APP_LOGI("BOOT", "  -> unknown");
    }

    APP_LOGI("BOOT", "  BKP1R = 0x%08lX  emergency",
           (unsigned long)pBootInfo->bkp1);

    /* 외부 워치독(EWDT) 리셋 판별.
       내부 워치독(WWDG/IWDG), 파워온(POR), 소프트웨어 리셋(SFT) 플래그가
       전혀 없이 NRST 핀 리셋만 단독으로 세팅되어 있고, 동시에 BKP2R에
       테스트 전용 마커가 남아있다면 "의도적 무피드로 인한 외부
       워치독 리셋"으로 확정한다. */
    if (((pBootInfo->reset_flags & (RCC_CSR_PORRSTF | RCC_CSR_WWDGRSTF |
                                     RCC_CSR_IWDGRSTF | RCC_CSR_SFTRSTF)) == 0u) &&
        ((pBootInfo->reset_flags & RCC_CSR_PINRSTF) != 0u) &&
        (pBootInfo->bkp2 == EXT_WATCHDOG_TEST_ARM_MAGIC))
    {
        APP_LOGI("BOOT", "EWDT reset confirmed");
        g_appSystemContext.bootResetCause = APP_BOOT_RESET_EXT_WATCHDOG_CONFIRMED;
    }
    else if (((pBootInfo->reset_flags & RCC_CSR_PORRSTF) == 0u) &&
             ((pBootInfo->reset_flags & RCC_CSR_PINRSTF) != 0u))
    {
        APP_LOGI("BOOT", "NRST-only reset");
        g_appSystemContext.bootResetCause = APP_BOOT_RESET_NRST_UNKNOWN;
    }
    else if ((pBootInfo->reset_flags & RCC_CSR_PORRSTF) != 0u)
    {
        g_appSystemContext.bootResetCause = APP_BOOT_RESET_POWER_ON;
    }
    else
    {
        g_appSystemContext.bootResetCause = APP_BOOT_RESET_OTHER;
    }

    /* --- Additional WWDG diagnosis --- */
    if ((pBootInfo->reset_flags & RCC_CSR_WWDGRSTF) &&
        (pBootInfo->bkp0 == WWDG_RESET_MAGIC))
    {
        APP_LOGI("BOOT", "[WWDG Diagnosis]");
        APP_LOGI("BOOT", "  EWI emergency handler executed successfully.");
        APP_LOGI("BOOT", "  Last status code: 0x%08lX",
               (unsigned long)pBootInfo->bkp1);
    }
    else if (pBootInfo->reset_flags & RCC_CSR_WWDGRSTF)
    {
        APP_LOGI("BOOT", "[WWDG Diagnosis]");
        APP_LOGI("BOOT", "  WWDG reset occurred, but no EWI handler trace found.");
        APP_LOGI("BOOT", "  --> EWI was disabled or reset occurred before callback.");
    }

    /* [MAINT-CLI] 현장 유지보수 CLI 포함 여부를 부팅 배너에 1줄로 남긴다.
     * - ON  : 계량기 UART 로 115200 8N1 CLI 진입 가능 (알림음 직후 window_ms 동안)
     * - OFF : 해당 빌드에는 CLI 코드가 링크되지 않음
     * notice 레벨이므로 production 로그 설정에서도 확인 가능하다. */
#if (APP_SUPPORT_MAINT_CLI == 1)
    APP_LOGN("BOOT", "[BootInfo] MAINT-CLI : ON baud=%lu window=%lums idle=%lums",
             (unsigned long)APP_MAINT_CLI_BAUD,
             (unsigned long)APP_MAINT_CLI_WINDOW_MS,
             (unsigned long)APP_MAINT_CLI_IDLE_TIMEOUT_MS);
#else
    APP_LOGN("BOOT", "[BootInfo] MAINT-CLI : OFF (not built in)");
#endif

    APP_LOGI("BOOT", "========================================");

    #if (APP_EPC_TEST_MODE_ENABLE == APP_TRUE) && \
        (APP_EPC_ACTIVE_TEST_ID == 3u) && (APP_EPC_TEST3_WATCHDOG_DISABLE_EXTERNAL_FEED == APP_TRUE)
        SELFDIAG_LOGI("test=%s,seq=%lu,dut=%s,resetCause=%s,fault=%s,judge=%s",
         APP_EPC_TEST_ID_STRING, 1,
         APP_EPC_TEST3_DUT_LABEL,
         App_SelfTestResetCauseToString(),
         (g_appSystemContext.bootResetCause == APP_BOOT_RESET_POWER_ON) ? "NONE":"EWDT",
         (g_appSystemContext.bootResetCause == APP_BOOT_RESET_POWER_ON) ? "NORMAL":"TERMINAL_FAULT");
    #endif

}

