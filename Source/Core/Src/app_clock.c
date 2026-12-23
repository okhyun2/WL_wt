#include "app_clock.h"
#include "app_hw.h"

#include <string.h>
#include <stdio.h>

#include "app_build_config.h"
#include "app_log.h"
#include "app_nbiot.h"

/**
 * @file    app_clock.c
 * @brief   Boot-time clock validation and runtime clock context.
 */

static AppClockContext_t g_appClockContext;

static uint32_t g_lseBgAttemptStartMs = 0u;
static AppRtcClockSource_t g_bootRtcSourceCaptured = APP_RTC_CLOCK_SOURCE_UNKNOWN;

const char *App_ClockRtcSourceToString(AppRtcClockSource_t source)
{
    switch (source)
    {
        case APP_RTC_CLOCK_SOURCE_LSI: return "LSI";
        case APP_RTC_CLOCK_SOURCE_LSE: return "LSE";
        default:                       return "UNKNOWN";
    }
}

AppRtcClockSource_t App_ClockGetActiveRtcSource(void)
{
    uint32_t sel = RCC->CSR & RCC_CSR_RTCSEL;

    if (sel == RCC_CSR_RTCSEL_LSE) return APP_RTC_CLOCK_SOURCE_LSE;
    if (sel == RCC_CSR_RTCSEL_LSI) return APP_RTC_CLOCK_SOURCE_LSI;
    return APP_RTC_CLOCK_SOURCE_UNKNOWN;
}

AppStatus_t App_ClockBootStartLsiFirst(void)
{
    RCC_OscInitTypeDef oscConfig = {0};
    RCC_PeriphCLKInitTypeDef periphClk = {0};

    /* LSI는 기동이 사실상 즉시(수 us) 끝나므로 대기가 필요 없음 */
    oscConfig.OscillatorType = RCC_OSCILLATORTYPE_LSI | RCC_OSCILLATORTYPE_MSI;
    oscConfig.LSIState = RCC_LSI_ON;
    oscConfig.MSIState = RCC_MSI_ON;
    oscConfig.MSICalibrationValue = RCC_MSICALIBRATION_DEFAULT;
    oscConfig.MSIClockRange = APP_CLOCK_MSI_RANGE_BOOT;
    oscConfig.PLL.PLLState = RCC_PLL_NONE;
    APP_RETURN_IF_HAL_ERROR(HAL_RCC_OscConfig(&oscConfig), APP_STATUS_CLOCK_VERIFY_FAILED);

    /* RTC 소스를 LSI로 고정. HAL이 필요 시 백업도메인 리셋을 자동 수행함 */
    periphClk.PeriphClockSelection = RCC_PERIPHCLK_RTC;
    periphClk.RTCClockSelection = RCC_RTCCLKSOURCE_LSI;
    APP_RETURN_IF_HAL_ERROR(HAL_RCCEx_PeriphCLKConfig(&periphClk), APP_STATUS_CLOCK_VERIFY_FAILED);

    /* LSE는 켜기만 하고 대기하지 않음: 준비 여부는 이후 백그라운드 폴링이 확인 */
#if (APP_CLOCK_LSE_BYPASS_ENABLE == APP_TRUE)
    /* RV3032 CLKOUT(32.768kHz)을 외부 클럭으로 받는 bypass 모드.
       LSEBYP는 LSE가 꺼진 상태(LSEON=0)에서만 쓸 수 있고, 직전 RTC 소스를
       LSI로 확정하는 과정에서 백업도메인이 리셋되어 LSEON=0이 보장됨.
       bypass는 발진 기동이 필요 없어 LSERDY가 즉시 세트됨 */
    __HAL_RCC_LSE_CONFIG(RCC_LSE_BYPASS);
#else
    /* 내부 크리스털 발진: drive 설정 후 켜기만 함.
       크리스털로 되돌릴 때 백업도메인에 남아있는 LSEBYP를 먼저 해제(LSEON=0에서만 쓰기 가능) */
    CLEAR_BIT(RCC->CSR, RCC_CSR_LSEBYP);
    __HAL_RCC_LSEDRIVE_CONFIG(APP_CLOCK_LSE_DRIVE);
    SET_BIT(RCC->CSR, RCC_CSR_LSEON);
#endif

    g_lseBgAttemptStartMs = HAL_GetTick();
    g_bootRtcSourceCaptured = App_ClockGetActiveRtcSource();   /* 이 시점 값을 보존 */

    return APP_STATUS_OK;
}

static AppStatus_t App_ClockSwitchRtcSourceKeepingTime(uint32_t targetRtcClockSel,
                                                        uint32_t asyncPrediv,
                                                        uint32_t syncPrediv)
{
    AppDateTime_t saved;
    RCC_PeriphCLKInitTypeDef periphClk = {0};

    (void)RTC_GetTime(&saved);

    periphClk.PeriphClockSelection = RCC_PERIPHCLK_RTC;
    periphClk.RTCClockSelection = targetRtcClockSel;
    /* 소스가 바뀌면 HAL이 백업도메인을 리셋하므로 RTC/PRER/시각이 초기화됨 */
    APP_RETURN_IF_HAL_ERROR(HAL_RCCEx_PeriphCLKConfig(&periphClk), APP_STATUS_CLOCK_VERIFY_FAILED);

    hrtc.Instance = RTC;
    hrtc.Init.HourFormat = RTC_HOURFORMAT_24;
    hrtc.Init.AsynchPrediv = asyncPrediv;
    hrtc.Init.SynchPrediv = syncPrediv;
    hrtc.Init.OutPut = RTC_OUTPUT_DISABLE;
    hrtc.Init.OutPutRemap = RTC_OUTPUT_REMAP_NONE;
    hrtc.Init.OutPutPolarity = RTC_OUTPUT_POLARITY_HIGH;
    hrtc.Init.OutPutType = RTC_OUTPUT_TYPE_OPENDRAIN;
    APP_RETURN_IF_HAL_ERROR(HAL_RTC_Init(&hrtc), APP_STATUS_CLOCK_VERIFY_FAILED);

    RTC_SetTime(saved.year, saved.month, saved.day, saved.hour, saved.minute, saved.second);

    return APP_STATUS_OK;
}

/* [LSE-STUCK] 부팅 시점 포그라운드 확정 실패 표식 (세션 내 RAM 전용 - 저장소 불필요).
 * 크리스털이 진짜 죽었으면 다음 부팅에서도 다시 실패해 플래그가 자연 재생성되고,
 * 일시적 원인이면 다음 부팅 확정 성공 시 소멸한다(거짓 양성 자가 소멸). */
static uint8_t g_lseStuckFlagged = APP_FALSE;

uint8_t App_ClockIsLseStuckFlagged(void)
{
    return g_lseStuckFlagged;
}

/* [LSE-STUCK] 포그라운드 LSE 확정 - LSERDY를 동기 대기하고
 * 정착->전환->CSS 무장까지 완료한다. 실패 시 0 반환 - 호출자는 기존대로 WUT 폴백한다(회귀 없음). */
uint8_t App_ClockWaitLseForeground(uint32_t timeoutMs)
{
    uint32_t start = HAL_GetTick();

    if (App_ClockGetActiveRtcSource() == APP_RTC_CLOCK_SOURCE_LSE)
    {
        return APP_TRUE;   /* 이미 확정 - 백업도메인 유지 중 */
    }

    if (__HAL_RCC_GET_FLAG(RCC_FLAG_LSERDY) == RESET)
    {
        SET_BIT(RCC->CSR, RCC_CSR_LSEON);   /* 발진 기동 보장 */
        while ((HAL_GetTick() - start) < timeoutMs)
        {
            HAL_Delay(10u);
            if (__HAL_RCC_GET_FLAG(RCC_FLAG_LSERDY) == SET)
            {
                break;
            }
        }
        if (__HAL_RCC_GET_FLAG(RCC_FLAG_LSERDY) == RESET)
        {
            APP_LOGW("CLK", "[FG-LSE] not ready in %lu ms -> WUT fallback", (unsigned long)timeoutMs);
            return APP_FALSE;
        }
    }

    HAL_Delay(APP_CLOCK_LSE_POST_READY_SETTLE_MS);
    if (App_ClockPollLseAndSwitchIfReady() == APP_STATUS_OK) /* 정착->전환->CSS 무장 시퀀스 실행 */
    {
        if (App_ClockGetActiveRtcSource() == APP_RTC_CLOCK_SOURCE_LSE)
        {
            /* [[TIMEBASE]] LSE 확정은 "발진 유효"일 뿐 "기준시각 유효"가 아니다.
             * 종전 문구 "-> RTC valid"가 두 계층을 뒤섞어 time_valid 오독을 유발했다. */
            APP_LOGN("CLK", "[FG-LSE] confirmed -> RTC osc valid, timebase=%s",
                     App_ClockTimeSrcToString((AppTimeSrc_t)g_timeSrc));
            return APP_TRUE;
        }
    }
    APP_LOGW("CLK", "[FG-LSE] switch failed -> WUT fallback");
    return APP_FALSE;
}

/* [LSE-STUCK] 부팅 시점 포그라운드 확정 - READY 대기(8s x3 retry)+정착+전환+CSS 무장까지
 * 동기 완료. 3회 소진 실패 시 stuck 플래그 세트 - mgmt 페이로드에 LSE_FAIL flag가 실린다.
 * MX_WWDG_Init 이전 호출 전제라 동기 대기 중 WWDG 피드 부담 없음. */
void App_ClockConfirmLseAtBoot(void)
{
    uint32_t attempt;

    g_lseStuckFlagged = APP_FALSE;   /* 세션 신규 판정 - 매 부팅 리셋 */

    for (attempt = 0u; attempt < 3u; attempt++)
    {
        if (App_ClockWaitLseForeground(APP_CLOCK_LSE_READY_TIMEOUT_MS) == APP_TRUE)
        {
            return;   /* 확정 성공 - 백업도메인이 이후 유지 */
        }
        CLEAR_BIT(RCC->CSR, RCC_CSR_LSEON);
        HAL_Delay(50u);
        /* 재시도: LSEON 재설정은 WaitLseForeground 내부에서 수행 */
    }

    g_lseStuckFlagged = APP_TRUE;
    APP_LOGW("CLK", "[BOOT-LSE] 3 attempts exhausted -> LSE stuck flagged (mgmt LSE_FAIL flag armed)");
}

AppStatus_t App_ClockPollLseAndSwitchIfReady(void)
{
    if (__HAL_RCC_GET_FLAG(RCC_FLAG_LSERDY) == RESET)
    {
        if ((HAL_GetTick() - g_lseBgAttemptStartMs) > APP_CLOCK_LSE_BG_TOTAL_TIMEOUT_MS)
        {
            APP_LOGW("CLK", "LSE not ready in %lu ms, current source=%s (keep running)",
                     (unsigned long)APP_CLOCK_LSE_BG_TOTAL_TIMEOUT_MS,
                     App_ClockRtcSourceToString(App_ClockGetActiveRtcSource()));
        }
        return APP_STATUS_FATAL;
    }

    HAL_Delay(APP_CLOCK_LSE_POST_READY_SETTLE_MS);

    AppRtcClockSource_t before = App_ClockGetActiveRtcSource();

    if (App_ClockSwitchRtcSourceKeepingTime(RCC_RTCCLKSOURCE_LSE,
                                            APP_RTC_LSE_ASYNC_PREDIV,
                                            APP_RTC_LSE_SYNC_PREDIV) == APP_STATUS_OK)
    {
        AppRtcClockSource_t after = App_ClockGetActiveRtcSource();
        uint32_t armWaitStart = HAL_GetTick();
        uint8_t lseStableForArm = APP_TRUE;

        APP_LOGN("CLK", "RTC clock source switched: %s -> %s (RCC->CSR=0x%08lX), arming CSS in %lu ms",
                 App_ClockRtcSourceToString(before),
                 App_ClockRtcSourceToString(after),
                 (unsigned long)RCC->CSR,
                 (unsigned long)APP_CLOCK_LSE_CSS_ARM_DELAY_MS);

        /* 백업도메인 리셋으로 인한 발진 재기동 직후이므로,
           일정 시간 LSERDY가 끊기지 않고 유지되는지 확인한 뒤에만 CSS를 무장(arm)함 */
        while ((HAL_GetTick() - armWaitStart) < APP_CLOCK_LSE_CSS_ARM_DELAY_MS)
        {
            HAL_Delay(APP_CLOCK_LSE_CSS_ARM_RECHECK_MS);
            if (__HAL_RCC_GET_FLAG(RCC_FLAG_LSERDY) == RESET)
            {
                lseStableForArm = APP_FALSE;
                break;
            }
        }

        if (lseStableForArm == APP_TRUE)
        {
            HAL_RCCEx_EnableLSECSS_IT();
            APP_LOGI("CLK", "LSE CSS armed after %lu ms stable window",
                     (unsigned long)APP_CLOCK_LSE_CSS_ARM_DELAY_MS);
        }
        else
        {
            /* 안정화 실패: LSI로 되돌리고 다음 웨이크업에서 재시도 */
            (void)App_ClockSwitchRtcSourceKeepingTime(RCC_RTCCLKSOURCE_LSI,
                                                      APP_RTC_LSI_ASYNC_PREDIV,
                                                      APP_RTC_LSI_SYNC_PREDIV);
            APP_LOGW("CLK", "LSE unstable during arm window, reverted to LSI");
        }
    }

    return APP_STATUS_OK;
}

/* HAL 약한 콜백 오버라이드: LSE 장애 시 자동으로 LSI로 폴백 */
void HAL_RCCEx_LSECSS_Callback(void)
{
    AppRtcClockSource_t before = App_ClockGetActiveRtcSource();

    (void)App_ClockSwitchRtcSourceKeepingTime(RCC_RTCCLKSOURCE_LSI,
                                               APP_RTC_LSI_ASYNC_PREDIV,
                                               APP_RTC_LSI_SYNC_PREDIV);
    {
        AppRtcClockSource_t after = App_ClockGetActiveRtcSource();

        CLEAR_BIT(RCC->CSR, RCC_CSR_LSEON);
        APP_LOGE("CLK", "LSE CSS fault detected: RTC clock source switched %s -> %s (RCC->CSR=0x%08lX)",
                 App_ClockRtcSourceToString(before),
                 App_ClockRtcSourceToString(after),
                 (unsigned long)RCC->CSR);
    }
}

static AppClockSource_t App_ClockDecodeSystemSource(uint32_t halSource)
{
    switch (halSource)
    {
        case RCC_SYSCLKSOURCE_STATUS_MSI:
            return APP_CLOCK_SOURCE_MSI;

        case RCC_SYSCLKSOURCE_STATUS_HSI:
            return APP_CLOCK_SOURCE_HSI16;

        case RCC_SYSCLKSOURCE_STATUS_HSE:
            return APP_CLOCK_SOURCE_HSE;

        case RCC_SYSCLKSOURCE_STATUS_PLLCLK:
            return APP_CLOCK_SOURCE_PLL;

        default:
            return APP_CLOCK_SOURCE_UNKNOWN;
    }
}

static AppStatus_t App_ClockCaptureContext(void)
{
    RCC_OscInitTypeDef oscConfig;
    uint32_t halSysClkSource;

    (void)memset(&g_appClockContext, 0, sizeof(g_appClockContext));
    (void)memset(&oscConfig, 0, sizeof(oscConfig));

    halSysClkSource = __HAL_RCC_GET_SYSCLK_SOURCE();
    g_appClockContext.sysclkSource = App_ClockDecodeSystemSource(halSysClkSource);
    /* lseReady field is reused as selected low-speed clock ready flag (LSE or LSI). */
    g_appClockContext.lseReady = (__HAL_RCC_GET_FLAG(RCC_FLAG_LSERDY) != RESET) ? APP_TRUE : APP_FALSE;
    g_appClockContext.flashLatency = __HAL_FLASH_GET_LATENCY();

    HAL_RCC_GetOscConfig(&oscConfig);
    SystemCoreClockUpdate();

    g_appClockContext.msiRange = oscConfig.MSIClockRange;
    g_appClockContext.sysclkHz = HAL_RCC_GetSysClockFreq();
    g_appClockContext.hclkHz = HAL_RCC_GetHCLKFreq();
    g_appClockContext.pclk1Hz = HAL_RCC_GetPCLK1Freq();
    g_appClockContext.pclk2Hz = HAL_RCC_GetPCLK2Freq();

    APP_RETURN_IF_FALSE(g_appClockContext.sysclkSource == APP_CLOCK_SOURCE_MSI, APP_STATUS_CLOCK_SOURCE_INVALID);
    APP_RETURN_IF_FALSE((__HAL_RCC_GET_FLAG(RCC_FLAG_MSIRDY) != RESET), APP_STATUS_CLOCK_VERIFY_FAILED);

    g_appClockContext.rtcSourceAtBoot  = g_bootRtcSourceCaptured;
    g_appClockContext.rtcSourceCurrent = App_ClockGetActiveRtcSource();
    APP_RETURN_IF_FALSE(App_ClockGetActiveRtcSource() != APP_RTC_CLOCK_SOURCE_UNKNOWN, APP_STATUS_CLOCK_VERIFY_FAILED);
    APP_RETURN_IF_FALSE(oscConfig.MSIState == RCC_MSI_ON, APP_STATUS_CLOCK_VERIFY_FAILED);
    APP_RETURN_IF_FALSE(oscConfig.MSIClockRange == APP_CLOCK_MSI_RANGE_BOOT, APP_STATUS_CLOCK_VERIFY_FAILED);

    g_appClockContext.initialized = APP_TRUE;
    return APP_STATUS_OK;
}

AppStatus_t App_ClockInit(void)
{
    (void)memset(&g_appClockContext, 0, sizeof(g_appClockContext));
    return App_ClockCaptureContext();
}

AppStatus_t App_ClockRecoverAfterStop(void)
{
    RCC_OscInitTypeDef oscConfig;
    RCC_ClkInitTypeDef clkConfig;

    (void)memset(&oscConfig, 0, sizeof(oscConfig));
    (void)memset(&clkConfig, 0, sizeof(clkConfig));

    oscConfig.OscillatorType = RCC_OSCILLATORTYPE_MSI;
    oscConfig.MSIState = RCC_MSI_ON;
    oscConfig.MSICalibrationValue = RCC_MSICALIBRATION_DEFAULT;
    oscConfig.MSIClockRange = APP_CLOCK_MSI_RANGE_BOOT;
    oscConfig.PLL.PLLState = RCC_PLL_NONE;
    APP_RETURN_IF_HAL_ERROR(HAL_RCC_OscConfig(&oscConfig), APP_STATUS_CLOCK_VERIFY_FAILED);

    clkConfig.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK|RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
    clkConfig.SYSCLKSource = RCC_SYSCLKSOURCE_MSI;
    clkConfig.AHBCLKDivider = RCC_SYSCLK_DIV1;
    clkConfig.APB1CLKDivider = RCC_HCLK_DIV1;
    clkConfig.APB2CLKDivider = RCC_HCLK_DIV1;
    APP_RETURN_IF_HAL_ERROR(HAL_RCC_ClockConfig(&clkConfig, APP_CLOCK_FLASH_LATENCY_BOOT), APP_STATUS_CLOCK_VERIFY_FAILED);

    return APP_STATUS_OK;
}

uint8_t App_ClockIsInitialized(void)
{
    return g_appClockContext.initialized;
}

const AppClockContext_t *App_ClockGetContext(void)
{
    return &g_appClockContext;
}

uint32_t CalcElapsedMs(uint64_t before_ms, uint64_t after_ms)
{
    int64_t elapsed = (int64_t)after_ms - (int64_t)before_ms;

    // 자정을 넘긴 경우 보정 (24시간 = 86,400,000ms)
    if (elapsed < 0) {
        elapsed += 24ULL * 3600ULL * 1000ULL;
    }

    return (uint32_t)elapsed;
}

// 전역 보정값 (ms 단위)
uint32_t g_tick_offset = 0;

// 보정된 Tick 반환 함수
uint32_t GetCorrectedTick(void)
{
    return HAL_GetTick() + g_tick_offset;
}

/* ---- 로그용 상대시간(부팅=0, RTC 기반) ----
 * 누적 없이 절대값 계산: elapsed = (RTC 현재 - RTC_SetTime 기준) mod 24h.
 * RTC 읽기 스파이크(RF 버스트 중 오독)는 누적되지 않고 다음 읽기에서 자동 소멸.
 * 첫 타임싱크(RTC_SetTime) 이후 유효하며, 그 전에는 RTC 값(0 근처)을 그대로 표시. */
static uint32_t s_logRefTodMs = 0;   /* [SIZE-OPT] ms-of-day < 86,400,000 -> 32bit 충분 */
static uint8_t  s_logRefValid = 0;

uint64_t App_ClockGetLogElapsedMs(void)
{
    /* [SIZE-OPT] RTC_GetTimeMs() 는 0 ~ 86,399,999 (하루 이내) 이므로 32bit 로 안전.
     *   종전 64bit % 연산이 __aeabi_uldivmod / _udivmoddi4 를 링크시켰다. */
    uint32_t now = (uint32_t)RTC_GetTimeMs() % 86400000u;

    if (s_logRefValid == 0u)
    {
        return (uint64_t)now;       /* 첫 타임싱크 전: RTC 값 그대로(부정확 허용) */
    }
    return (uint64_t)((now + 86400000u - s_logRefTodMs) % 86400000u);
}

/* ── [[TIMEBASE]] 기준시각(base) 상태 ────────────────────────────────
 *  계층 분리:
 *    ① 발진 유효     : App_ClockGetActiveRtcSource()==LSE / IsUpdatedRTC()
 *    ② 기준시각 유효 : g_timeBaseSet (DEFAULT / LAST_KNOWN / NETWORK 아무거나)
 *    ③ 절대시각 유효 : g_timeSrc == APP_TIME_SRC_NETWORK
 *  ②가 0인 창(부팅 ~ LSE 확정 + base 세팅)에서 시각을 조회하면 실패해야 한다.
 *  과거에는 base 없이 2026-01-01 00:00:00을 조용히 반환해 0-시각 deadline이
 *  alarm/schedule에 arm되는 경로가 있었다. */
volatile uint8_t      g_timeBaseSet = 0u;
volatile AppTimeSrc_t g_timeSrc     = APP_TIME_SRC_UNKNOWN;

const char *App_ClockTimeSrcToString(AppTimeSrc_t src)
{
    switch (src)
    {
        case APP_TIME_SRC_DEFAULT:    return "DEFAULT";
        case APP_TIME_SRC_LAST_KNOWN: return "LAST_KNOWN";
        case APP_TIME_SRC_NETWORK:    return "NETWORK";
        case APP_TIME_SRC_UNKNOWN:
        default:                      return "UNKNOWN";
    }
}

uint8_t App_ClockIsTimeBaseSet(void)
{
    return g_timeBaseSet;
}

uint8_t App_ClockIsTimeSynced(void)
{
    return ((g_timeBaseSet != 0u) && (g_timeSrc == APP_TIME_SRC_NETWORK)) ? APP_TRUE : APP_FALSE;
}

void App_ClockMarkTimeSynced(void)
{
    /* [TIMEBASE-NET] 승격 시 1회만 기록. 네트웍 동기 경로는 세션 중 여러 번 불리므로
     * (start / soft) 매번 찍으면 로그가 반복된다. 전이 시점만 남긴다. */
    if (g_timeSrc != APP_TIME_SRC_NETWORK)
    {
        APP_LOGN("CLK", "[Timebase] absolute time valid -> NETWORK (prev %s, base=%u)",
                 App_ClockTimeSrcToString(g_timeSrc), (unsigned)g_timeBaseSet);
    }

    g_timeBaseSet = 1u;
    g_timeSrc     = APP_TIME_SRC_NETWORK;
}

AppStatus_t App_ClockNowUtc(AppDateTime_t *pDateTime)
{
    APP_RETURN_IF_FALSE((pDateTime != NULL), APP_STATUS_INVALID_PARAM);

    if (g_timeBaseSet == 0u)
    {
        return APP_STATUS_NOT_INITIALIZED;   /* base 없는 창 - 호출자가 실패 처리 의무 */
    }
    return RTC_GetTime(pDateTime);
}

void RTC_SetTime(int year, int month, int date, int hour, int min, int sec)
{
  RTC_TimeTypeDef sTime = {0};
  RTC_DateTypeDef sDate = {0};

  sTime.Hours = hour;
  sTime.Minutes = min;
  sTime.Seconds = sec;
  sDate.Date = date;
  sDate.Month = month;
  sDate.Year = year%100;

  HAL_RTC_SetTime(APP_RTC_HANDLE, &sTime, RTC_FORMAT_BIN);
  HAL_RTC_SetDate(APP_RTC_HANDLE, &sDate, RTC_FORMAT_BIN);
      
  /* 로그 상대시간 기준점 = 가장 최근 RTC 세팅 시각 */
  s_logRefTodMs = ((uint32_t)hour * 3600000u) +
                  ((uint32_t)min * 60000u) +
                  ((uint32_t)sec * 1000u);
  s_logRefValid = 1u;
}

AppStatus_t RTC_GetTime(AppDateTime_t *pDateTime)
{
    RTC_TimeTypeDef sTime;
    RTC_DateTypeDef sDate;
    HAL_StatusTypeDef halStatus;

    APP_RETURN_IF_FALSE((pDateTime != NULL), APP_STATUS_INVALID_PARAM);
    (void)memset(pDateTime, 0, sizeof(*pDateTime));

    (void)memset(&sTime, 0, sizeof(sTime));
    (void)memset(&sDate, 0, sizeof(sDate));

    /* 반드시 Time -> Date 순서로 호출 (shadow register unlock) */
    halStatus = HAL_RTC_GetTime(APP_RTC_HANDLE, &sTime, RTC_FORMAT_BIN);
    if (halStatus != HAL_OK)
    {
        APP_LOGE("RTC", "GetTime failed (hal=%d)", (int)halStatus);
        return APP_STATUS_FATAL;
    }

    halStatus = HAL_RTC_GetDate(APP_RTC_HANDLE, &sDate, RTC_FORMAT_BIN);
    if (halStatus != HAL_OK)
    {
        APP_LOGE("RTC", "GetDate failed (hal=%d)", (int)halStatus);
        return APP_STATUS_FATAL;
    }

    pDateTime->year   = (uint16_t)(2000u + (uint16_t)sDate.Year);
    pDateTime->month  = sDate.Month;
    pDateTime->day    = sDate.Date;
    pDateTime->hour   = sTime.Hours;
    pDateTime->minute = sTime.Minutes;
    pDateTime->second = sTime.Seconds;

    return APP_STATUS_OK;
}

AppStatus_t RTC_PrintTime(void)
{
    AppStatus_t status;
    AppDateTime_t timeInfo;
    int written;
    char timeStr[APP_RTC_TIME_STR_LEN];

    timeStr[0] = '\0';

    status = RTC_GetTime(&timeInfo);
    if (status != APP_STATUS_OK) return status;

    written = snprintf(timeStr, APP_RTC_TIME_STR_LEN,
                       "%04u-%02u-%02u %02u:%02u:%02u",
                       (unsigned)timeInfo.year,
                       (unsigned)timeInfo.month,
                       (unsigned)timeInfo.day,
                       (unsigned)timeInfo.hour,
                       (unsigned)timeInfo.minute,
                       (unsigned)timeInfo.second);

    if ((written <= 0) || ((uint32_t)written >= APP_RTC_TIME_STR_LEN))
    {
        APP_LOGE("RTC", "time string format fail");
        timeStr[0] = '\0';
        return APP_STATUS_FATAL;
    }
    APP_LOGI("RTC", "Current time:%s", timeStr);
    return APP_STATUS_OK;
}

uint64_t RTC_GetTimeMs(void)
{
    RTC_TimeTypeDef sTime;
    RTC_DateTypeDef sDate;

    HAL_RTC_GetTime(APP_RTC_HANDLE, &sTime, RTC_FORMAT_BIN);
    HAL_RTC_GetDate(APP_RTC_HANDLE, &sDate, RTC_FORMAT_BIN);   // Time 읽은 후 Date도 반드시 읽어야 함

    // 시/분/초를 밀리초로 변환  [SIZE-OPT] 하루 이내 값이므로 32bit 연산으로 충분
    uint32_t ms = 0u;
    ms += (uint32_t)sTime.Hours   * 3600000u;
    ms += (uint32_t)sTime.Minutes * 60000u;
    ms += (uint32_t)sTime.Seconds * 1000u;

    // SubSeconds를 이용한 밀리초 정밀도 향상
    if (hrtc.Init.SynchPrediv > 0u) {
        uint32_t sub = (uint32_t)(hrtc.Init.SynchPrediv - sTime.SubSeconds);
        ms += (sub * 1000u) / ((uint32_t)hrtc.Init.SynchPrediv + 1u);
    }

    return (uint64_t)ms;
}

extern CRC_HandleTypeDef hcrc;

#define APP_CLOCK_UID_BASE_ADDR   (0x1FF80050UL)

/**
 * @brief 32비트 정수에 대한 비선형 애벌런치 믹서 (Murmur3 finalizer 변형).
 *        입력값의 구조화된 패턴(웨이퍼 좌표 등)을 무작위에 가깝게 확산시킨다.
 */
static uint32_t App_ClockAvalancheMix32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x85EBCA6Bu;
    x ^= x >> 13;
    x *= 0xC2B2AE35u;
    x ^= x >> 16;
    return x;
}

/**
 * @brief STM32 96비트 UID를 읽어 비선형 믹싱으로 워드 간 상관관계를 제거한
 *        중간값 3개를 만든 뒤, 하드웨어 CRC로 최종 확산하여 반환한다.
 *
 * @note  동일 생산 로트/웨이퍼에서 나온 장치들은 UID 워드가 부분적으로
 *        동일하거나 유사한 값을 가질 수 있으므로, CRC(선형 연산)만 단독으로
 *        사용할 경우 해시값이 편향될 위험이 있다. 이를 막기 위해 CRC 이전에
 *        각 워드를 독립적으로 애벌런치 믹싱하고, 워드 간에도 서로 다른
 *        상수를 섞어 넣어 입력 구조를 완전히 흐트러뜨린다.
 */
uint32_t App_ClockGetDeviceUidHash(void)
{
    uint32_t rawWords[3];
    uint32_t mixedWords[3];
    uint32_t combined;

    rawWords[0] = *(uint32_t *)(APP_CLOCK_UID_BASE_ADDR + 0x00);
    rawWords[1] = *(uint32_t *)(APP_CLOCK_UID_BASE_ADDR + 0x04);
    rawWords[2] = *(uint32_t *)(APP_CLOCK_UID_BASE_ADDR + 0x14);

    /* 1단계: 각 워드를 독립적으로 애벌런치 믹싱 (워드별로 다른 상수 가산) */
    mixedWords[0] = App_ClockAvalancheMix32(rawWords[0] ^ 0x9E3779B9u);
    mixedWords[1] = App_ClockAvalancheMix32(rawWords[1] + 0x9E3779B9u);
    mixedWords[2] = App_ClockAvalancheMix32(rawWords[2] + 0x9E3779B9u * 2u);

    /* 2단계: 세 워드를 서로 결합하여 워드 간 상관관계까지 제거 */
    combined = mixedWords[0];
    combined = App_ClockAvalancheMix32(combined ^ mixedWords[1]);
    combined = App_ClockAvalancheMix32(combined ^ mixedWords[2]);
    mixedWords[0] = combined;
    mixedWords[1] = App_ClockAvalancheMix32(combined + rawWords[0]);
    mixedWords[2] = App_ClockAvalancheMix32(combined + rawWords[1] + rawWords[2]);

    /* 3단계: 이미 초기화되어 있는 하드웨어 CRC로 최종 확산 (기존 구조 재사용) */
    return HAL_CRC_Calculate(&hcrc, mixedWords, 3u);
}
