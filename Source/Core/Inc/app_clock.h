#ifndef APP_CLOCK_H
#define APP_CLOCK_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include "app_error.h"

/**
 * @file    app_clock.h
 * @brief   Boot-time clock validation and runtime clock context.
 */

/**
 * @brief Supported system clock source type.
 */
typedef enum
{
    APP_CLOCK_SOURCE_UNKNOWN = 0,
    APP_CLOCK_SOURCE_MSI,
    APP_CLOCK_SOURCE_HSI16,
    APP_CLOCK_SOURCE_HSE,
    APP_CLOCK_SOURCE_PLL
} AppClockSource_t;

/**
 * @brief Captured clock tree information.
 */
typedef struct
{
    uint8_t initialized;
    uint8_t lseReady;
    uint32_t msiRange;
    uint32_t flashLatency;
    uint32_t sysclkHz;
    uint32_t hclkHz;
    uint32_t pclk1Hz;
    uint32_t pclk2Hz;
    AppClockSource_t sysclkSource;
    AppClockSource_t rtcSourceAtBoot;   /* SystemClock_Config() 직후 확정된 소스 */
    AppClockSource_t rtcSourceCurrent;  /* App_ClockInit() 호출 시점의 소스 */
} AppClockContext_t;

#define APP_RTC_TIME_STR_LEN     (20u)   /* "yyyy-mm-dd hh:mm:ss" + NUL = 20 */

typedef struct
{
    uint16_t year;          /* 2000~2099 */
    uint8_t  month;         /* 1~12 */
    uint8_t  day;           /* 1~31 */
    uint8_t  hour;          /* 0~23 */
    uint8_t  minute;        /* 0~59 */
    uint8_t  second;        /* 0~59 */
} AppDateTime_t;

/* [[TIMEBASE]] 기준시각(base) 출처. LSE 확정(발진 유효)과는 별개 계층이다.
 *   DEFAULT     : eRTC 무효 -> APP_DEFAULT_RTC_* 고정값. 실 날짜 아님.
 *   LAST_KNOWN  : eRTC 백업 시각 복원. 실 날짜에 가깝지만 네트웍 동기는 아님.
 *   NETWORK     : 모듈 시각 동기 완료. 이 상태에서만 time_valid = 1. */
typedef enum
{
    APP_TIME_SRC_UNKNOWN = 0,
    APP_TIME_SRC_DEFAULT,
    APP_TIME_SRC_LAST_KNOWN,
    APP_TIME_SRC_NETWORK
} AppTimeSrc_t;

typedef enum
{
    APP_RTC_CLOCK_SOURCE_UNKNOWN = 0,
    APP_RTC_CLOCK_SOURCE_LSI,
    APP_RTC_CLOCK_SOURCE_LSE
} AppRtcClockSource_t;

const char *App_ClockRtcSourceToString(AppRtcClockSource_t source);

/* 부팅 시 LSI로 즉시 RTC 클럭을 확정하고 LSE는 백그라운드로 기동 시작 */
AppStatus_t App_ClockBootStartLsiFirst(void);

/* main loop/FSM housekeeping에서 주기적으로 호출: LSE 준비되면 시각 보존 후 전환 */
AppStatus_t App_ClockPollLseAndSwitchIfReady(void);
uint8_t App_ClockWaitLseForeground(uint32_t timeoutMs);          /* [LSE-STUCK] 포그라운드 확정 */
void App_ClockConfirmLseAtBoot(void);                                 /* [LSE-STUCK] 부팅 시 확정 (동기) */
uint8_t App_ClockIsLseStuckFlagged(void);                             /* [LSE-STUCK] 부팅 확정 실패 플래그 */

/* RCC->CSR 기반으로 현재 RTC가 어떤 소스로 구동 중인지 조회 (별도 상태 저장 불필요) */
AppRtcClockSource_t App_ClockGetActiveRtcSource(void);

/**
 * @brief Validate SystemClock_Config() result and capture clock context.
 *
 * @return APP_STATUS_OK on success, error code otherwise.
 */
AppStatus_t App_ClockInit(void);

/**
 * @brief Restore boot clock tree after STOP wake-up and refresh clock context.
 *
 * @return APP_STATUS_OK on success, error code otherwise.
 */
AppStatus_t App_ClockRecoverAfterStop(void);

/**
 * @brief Check whether clock context was initialized.
 *
 * @return APP_TRUE when initialized, otherwise APP_FALSE.
 */
uint8_t App_ClockIsInitialized(void);

/**
 * @brief Get immutable clock context.
 *
 * @return Pointer to internal clock context.
 */
const AppClockContext_t *App_ClockGetContext(void);

// 전역 보정값 (ms 단위)
extern uint32_t g_tick_offset;
uint32_t CalcElapsedMs(uint64_t before_ms, uint64_t after_ms);
uint32_t GetCorrectedTick(void);
uint64_t App_ClockGetLogElapsedMs(void);
void RTC_SetTime(int year, int month, int date, int hour, int min, int sec);
AppStatus_t RTC_GetTime(AppDateTime_t *pDateTime);
AppStatus_t RTC_PrintTime(void);
uint64_t RTC_GetTimeMs(void);
static inline uint8_t IsUpdatedRTC(void)
{
    return (RTC->ISR & RTC_ISR_INITS) != 0u;
}

/* [[TIMEBASE]] 기준시각 상태 - 발진 유효(IsUpdatedRTC)와 구분해서 사용한다.
 * g_timeBaseSet == 0 인 창(부팅 ~ LSE 확정)에서는 시각 조회가 실패해야 한다. */
extern volatile uint8_t      g_timeBaseSet;
extern volatile AppTimeSrc_t g_timeSrc;

const char *App_ClockTimeSrcToString(AppTimeSrc_t src);
uint8_t     App_ClockIsTimeBaseSet(void);
uint8_t     App_ClockIsTimeSynced(void);   /* NETWORK 동기 완료 여부 = time_valid */
void        App_ClockMarkTimeSynced(void); /* 네트웍 시각 적용 경로에서 호출 */
AppStatus_t App_ClockNowUtc(AppDateTime_t *pDateTime); /* base 미설정 시 NOT_INITIALIZED */
uint32_t App_ClockGetDeviceUidHash(void);

#ifdef __cplusplus
}
#endif

#endif /* APP_CLOCK_H */
