/**
 * @file    nfc_lowpower.c
 * @brief   NFC Low Power Manager  [v2.2.0]
 *
 * Changes from v2.1:
 *  - Debounce logic moved HERE from IRQ handler (H5 fix)
 *  - total_active_ms measured around callback only (M3 fix)
 */

#include "nfc_lowpower.h"
#include <stdio.h>
#include <string.h>
#include "app_log.h"
#include "app_clock.h"   /* [ED-DEBOUNCE-TICK] GetCorrectedTick */

/* ============================================================
 * Init
 * ============================================================ */
NFC_Result_t NFC_LP_Init(NFC_LP_Handle_t *hlp, NFC_NTP53321_Handle_t *hntag)
{
    if (hlp == NULL || hntag == NULL)
        return NFC_RESULT_ERROR_INVALID_PARAM;

    memset(hlp, 0, sizeof(NFC_LP_Handle_t));
    hlp->hntag       = hntag;
    hlp->initialized = true;

    APP_LOGI("NFC", "Low power manager initialized");
    return NFC_RESULT_OK;
}

/* ============================================================
 * Callback Registration
 * ============================================================ */
void NFC_LP_RegisterCallbacks(NFC_LP_Handle_t *hlp,
                               void (*OnWakeup)(NFC_WakeupEvent_t),
                               void (*OnPreSleep)(void))
{
    if (hlp == NULL) return;
    hlp->OnWakeup_Callback   = OnWakeup;
    hlp->OnPreSleep_Callback = OnPreSleep;
    APP_LOGI("NFC", "Callbacks registered");
}

/* ============================================================
 * Enter Stop
 * ============================================================ */
NFC_Result_t NFC_LP_EnterStop(NFC_LP_Handle_t *hlp)
{
    uint32_t     sleep_start;
    NFC_Result_t ret;

    if (hlp == NULL || !hlp->initialized)
        return NFC_RESULT_ERROR_NOT_INIT;

    if (hlp->OnPreSleep_Callback != NULL)
        hlp->OnPreSleep_Callback();

    sleep_start = HAL_GetTick();
    ret         = NFC_NTP53321_EnterStandby(hlp->hntag);

    hlp->stats.total_sleep_ms += (HAL_GetTick() - sleep_start);
    return ret;
}

/* ============================================================
 * Handle Wakeup
 *
 * [FIX v2.2 - H5] Debounce moved from IRQ to here.
 *   HAL_GetTick() is unreliable inside IRQ just after Stop wakeup
 *   because SysTick is suspended; check here instead.
 *
 * [FIX v2.2 - M3] active_ms measures only callback processing time,
 *   not LED delay time.
 * ============================================================ */
NFC_Result_t NFC_LP_HandleWakeup(NFC_LP_Handle_t *hlp)
{
    static uint32_t   last_wakeup_tick = 0U;
    static bool       last_wakeup_valid = false;
    uint32_t          now;
    uint32_t          sincePrevMs = 0U;
    uint32_t          active_start;
    uint8_t           filtered;
    NFC_WakeupEvent_t event = NFC_WAKEUP_EVENT_UNKNOWN;

    if (hlp == NULL || !hlp->initialized)
        return NFC_RESULT_ERROR_NOT_INIT;

    /* [ED-DEBOUNCE-TICK 2026-12-17] STOP 중 SysTick 이 정지하므로 HAL_GetTick() 은
     *  awake 누적 시간만 센다. 수 시간 간격 태깅도 그 사이 awake 합이 디바운스
     *  (NFC_ED_DEBOUNCE_MS=50ms) 미만이면 통째로 걸러졌다 -> 태그를 찍어도 무반응.
     *  STOP 구간을 누적한 GetCorrectedTick() 으로 실경과 기준으로 판정한다.
     *
     *  주의: GetCorrectedTick() = HAL_GetTick() + g_tick_offset 이고, g_tick_offset 은
     *  STOP 복귀마다 RTC 차분을 더해 쌓는 값이다(RTC 오독, 24h 초과 STOP 등에서 오차가
     *  누적될 수 있다). 따라서 아래처럼 '두 시점의 차분'으로만 쓸 것. 절대 시각으로
     *  쓰지 말 것(nfc_secure_auth.c 세션 타임아웃도 같은 이유로 차분만 쓴다).
     *
     *  첫 이벤트(부팅 직후)는 기준 시각이 없으므로 무조건 통과시킨다. 종전에는 초기값이
     *  0 이라 부팅 후 50ms 안의 첫 태깅이 조용히 버려졌다. */
    now = GetCorrectedTick();

    if (last_wakeup_valid)
    {
        sincePrevMs = now - last_wakeup_tick;
    }

    filtered = ((last_wakeup_valid && (sincePrevMs < NFC_ED_DEBOUNCE_MS)) ? 1u : 0u);

    /* [검증] 디바운스 판정 결과를 NOTI 1줄로 남긴다.
     *  since 가 수 시간대(예: 3600042)로 찍히면 실경과 판정이 살아 있는 것.
     *  0~49 로 찍히면서 filtered=1 이 계속 나오면 여전히 걸러지는 것 -> 즉시 조사. */
    APP_LOGN("NFC", "[[NfcEd]] since=%lu filtered=%u",
             (unsigned long)sincePrevMs,
             (unsigned int)filtered);


    /* Debounce: ignore wakeup events within NFC_ED_DEBOUNCE_MS */
    if (filtered != 0u) {
        APP_LOGD("NFC", "Debounce filtered (%lu ms elapsed)",
               (unsigned long)sincePrevMs);
        NFC_NTP53321_ClearEDFlag(hlp->hntag);
        return NFC_RESULT_OK;
    }
    last_wakeup_tick = now;
    last_wakeup_valid = true;

    hlp->stats.total_wakeups++;

    if (NFC_NTP53321_IsEDTriggered(hlp->hntag)) {
        event = NFC_WAKEUP_EVENT_ED_PIN;
        NFC_NTP53321_ClearEDFlag(hlp->hntag);
        APP_LOGD("NFC", "Wakeup: ED pin (total=%lu)",
               (unsigned long)hlp->stats.total_wakeups);
    } else {
        APP_LOGW("NFC", "Wakeup: unknown event");
    }

    /* Measure processing time (callback only, excludes LED delays) */
    active_start = HAL_GetTick();
    /* [NFC-STDBY-DUP 2026-12-15] STOP 복귀 경로는 App_SystemRecoverNfcAfterWake() 가
     * 이미 NFC_NTP53321_ExitStandby() 를 마쳤다. 여기서 또 부르면 태깅 1회에
     * ExitStandby 가 2회 실행된다(실측 12-15 15:55:57: "exit stdby ok" 2줄 연속).
     * 1회당 settle 10ms + 최대 5회 IsDeviceReady 폴링 + STATUS0/1 읽기 +
     * CONFIG_0 bit0 쓰기가 중복되므로 I2C 트랜잭션이 2배가 되고, 그만큼 순간
     * 실패 확률도 2배가 된다. 칩이 아직 standby(state==STOP) 일 때만 호출한다. */
    if (hlp->hntag->state == NFC_STATE_STOP)
    {
        NFC_NTP53321_ExitStandby(hlp->hntag);
    }
    else
    {
        APP_LOGD("NFC", "skip exit stdby (state=%u, already awake)",
                 (unsigned int)hlp->hntag->state);
    }
 
    if (hlp->OnWakeup_Callback != NULL)
        hlp->OnWakeup_Callback(event);

    hlp->stats.total_active_ms   += (HAL_GetTick() - active_start);
    hlp->stats.avg_current_x100   = NFC_LP_GetAvgCurrent_x100(hlp);
    hlp->stats.last_active_start_ms = active_start;

    return NFC_RESULT_OK;
}

/* ============================================================
 * Average Current (fixed-point, no FPU)
 * Unit: 0.01 µA  (divide result by 100 to get µA)
 * ============================================================ */
uint32_t NFC_LP_GetAvgCurrent_x100(NFC_LP_Handle_t *hlp)
{
    uint32_t total_ms;
    uint64_t numerator;

    if (hlp == NULL) return 0U;

    total_ms = hlp->stats.total_active_ms + hlp->stats.total_sleep_ms;
    if (total_ms == 0U) return 0U;

    numerator = ((uint64_t)hlp->stats.total_active_ms *
                 (uint64_t)NFC_LP_ACTIVE_CURRENT_X100) +
                ((uint64_t)hlp->stats.total_sleep_ms  *
                 (uint64_t)NFC_LP_STOP_CURRENT_X100);

    return (uint32_t)(numerator / (uint64_t)total_ms);
}

/* ============================================================
 * Statistics
 * ============================================================ */
void NFC_LP_GetStats(NFC_LP_Handle_t *hlp, NFC_LP_Stats_t *stats)
{
    if (hlp == NULL || stats == NULL) return;
    memcpy(stats, &hlp->stats, sizeof(NFC_LP_Stats_t));
}

void NFC_LP_PrintStats(NFC_LP_Handle_t *hlp)
{
    uint32_t avg_x100;
    uint32_t total_ms;
    uint32_t duty_x100;

    if (hlp == NULL) return;

    avg_x100 = NFC_LP_GetAvgCurrent_x100(hlp);
    APP_LOGI("NFC", "=== Low Power Stats ===");
    APP_LOGI("NFC", "Wakeups     : %lu",
           (unsigned long)hlp->stats.total_wakeups);
    APP_LOGI("NFC", "Active ms   : %lu",
           (unsigned long)hlp->stats.total_active_ms);
    APP_LOGI("NFC", "Sleep ms    : %lu",
           (unsigned long)hlp->stats.total_sleep_ms);
    APP_LOGI("NFC", "Avg current : %lu.%02lu uA",
           (unsigned long)(avg_x100 / 100U),
           (unsigned long)(avg_x100 % 100U));

    total_ms = hlp->stats.total_active_ms + hlp->stats.total_sleep_ms;
    if (total_ms > 0U) {
        duty_x100 = (hlp->stats.total_active_ms * 10000U) / total_ms;
        APP_LOGI("NFC", "Duty cycle  : %lu.%02lu%%",
               (unsigned long)(duty_x100 / 100U),
               (unsigned long)(duty_x100 % 100U));
    }
}

