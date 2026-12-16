#include "app_log.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "app_build_config.h"
#include "app_debug.h"
#include "app_clock.h"

/**
 * @file    app_log.c
 * @brief   UART1-based logging implementation.
 */

/** @brief Logging runtime context. */
static AppLogContext_t g_appLogContext;

/**
 * @brief Convert log level to short text.
 *
 * @param level Log severity.
 * @return Constant level string.
 */
static const char *App_LogLevelToString(AppLogLevel_t level)
{
    switch (level)
    {
        case APP_LOG_LEVEL_TRACE:
            return "TRACE";

        case APP_LOG_LEVEL_DEBUG:
            return "DEBUG";

        case APP_LOG_LEVEL_INFO:
            return "INFO";

        case APP_LOG_LEVEL_NOTICE:
            return "NOTI";

        case APP_LOG_LEVEL_WARN:
            return "WARN";

        case APP_LOG_LEVEL_ERROR:
            return "ERROR";

        default:
            return "NONE";
    }
}

static const char* get_local_time_str(void)
{
    static char buf[16];  // "hhmmss.mmm\0" = 13 bytes, 여유있게 16

    /* RTC 증분 기반 상대시간(부팅=0): STOP 보정/SysTick 드리프트와 무관하게
     * 실제 경과시간을 유지한다. 서브초는 표기하지 않는다. */
    /* [LOG-TIME-32BIT] App_ClockGetLogElapsedMs() 는 86,400,000(24h) 모듈러스 값이라
     * 반환 범위가 0 ~ 86,399,999 ms 로 고정된다(app_clock.c:395, 경계 검증 완료).
     * 따라서 uint32 로 충분하다 - 최대 hour=23, min=59, sec=59.
     * 종전 uint64 나눗셈/모듈러스는 Cortex-M0+ 에 64bit 연산이 없어 매 로그 줄마다
     * libgcc __aeabi_uldivmod 를 5회 호출했다(나눗셈 3 + 모듈러스 2). */
    uint32_t total_ms  = (uint32_t)App_ClockGetLogElapsedMs();
    uint32_t total_sec = total_ms / 1000u;
    uint32_t sec       = total_sec % 60u;
    uint32_t total_min = total_sec / 60u;
    uint32_t min       = total_min % 60u;
    uint32_t hour      = total_min / 60u;

    #if 0
    uint32_t tick = HAL_GetTick();

    uint32_t msec   =  tick % 1000;
    uint32_t sec  = (tick / 1000)    % 60;
    uint32_t min  = (tick / 60000)   % 60;
    uint32_t hour = (tick / 3600000) % 24;
    snprintf(buf, sizeof(buf), "%02lu%02lu%02lu.%03lu", hour, min, sec, msec);
    #endif

    snprintf(buf, sizeof(buf), "%02lu%02lu%02lu", hour, min, sec);

    return buf;
}

AppStatus_t App_LogInit(void)
{
    (void)memset(&g_appLogContext, 0, sizeof(g_appLogContext));

    APP_RETURN_IF_FALSE(App_DebugConsoleGetContext()->initialized == APP_TRUE, APP_STATUS_LOG_INIT_FAILED);

    g_appLogContext.minimumLevel = APP_LOG_LEVEL;
    g_appLogContext.initialized = APP_TRUE;

    return APP_STATUS_OK;
}

AppStatus_t App_LogSetLevel(AppLogLevel_t level)
{
    APP_RETURN_IF_FALSE(g_appLogContext.initialized == APP_TRUE, APP_STATUS_NOT_INITIALIZED);
    APP_RETURN_IF_FALSE(level <= APP_LOG_LEVEL_NONE, APP_STATUS_INVALID_PARAM);

    g_appLogContext.minimumLevel = level;

    return APP_STATUS_OK;
}

const AppLogContext_t *App_LogGetContext(void)
{
    return &g_appLogContext;
}

AppStatus_t App_LogWrite(AppLogLevel_t level, const char *p_module, const char *p_message)
{
    char txBuffer[APP_LOG_BUFFER_SIZE];
    int32_t formattedLength;
    const char *p_safeModule;
    const char *p_safeMessage;

    APP_RETURN_IF_FALSE(g_appLogContext.initialized == APP_TRUE, APP_STATUS_NOT_INITIALIZED);
    APP_RETURN_IF_FALSE(level <= APP_LOG_LEVEL_NONE, APP_STATUS_INVALID_PARAM);

    if ((level < g_appLogContext.minimumLevel) || (level == APP_LOG_LEVEL_NONE))
    {
        return APP_STATUS_OK;
    }

    p_safeModule = (p_module != NULL) ? p_module : "APP";
    p_safeMessage = (p_message != NULL) ? p_message : "";

#if (APP_BUILD_DEBUG_ENABLED == APP_TRUE)
    {
        const char *p_levelString;
        p_levelString = App_LogLevelToString(level);

        formattedLength = snprintf(txBuffer,
                                   sizeof(txBuffer),
                                   "[%s][%s][%s] %s%s",
                                   get_local_time_str(),
                                   p_levelString,
                                   p_safeModule,
                                   p_safeMessage,
                                   APP_DEBUG_CONSOLE_EOL);
    }
#else
    formattedLength = snprintf(txBuffer,
                               sizeof(txBuffer),
                               "[%s] %s%s",
                               p_safeModule,
                               p_safeMessage,
                               APP_DEBUG_CONSOLE_EOL);
#endif
    APP_RETURN_IF_FALSE((formattedLength >= 0), APP_STATUS_INIT_FAILED);

    if ((uint32_t)formattedLength >= (uint32_t)sizeof(txBuffer))
    {
        txBuffer[sizeof(txBuffer) - 3u] = '.';
        txBuffer[sizeof(txBuffer) - 2u] = '\r';
        txBuffer[sizeof(txBuffer) - 1u] = '\n';
        return App_DebugConsoleWrite((const uint8_t *)txBuffer, (uint16_t)sizeof(txBuffer));
    }

    return App_DebugConsoleWrite((const uint8_t *)txBuffer, (uint16_t)formattedLength);
}

AppStatus_t App_LogPrintf(AppLogLevel_t level, const char *p_module, const char *p_format, ...)
{
    char messageBuffer[APP_LOG_BUFFER_SIZE];
    int32_t formattedLength;
    va_list args;

    APP_RETURN_IF_FALSE((p_format != NULL), APP_STATUS_INVALID_PARAM);

    /* [LOG-GATE-EARLY] 억제될 레벨은 포맷 전에 버린다.
     * 종전에는 vsnprintf() 로 192B 버퍼를 채운 뒤 App_LogWrite() 에서 레벨을 보고
     * 폐기했다 - 현 빌드(APP_LOG_LEVEL=E_INFO, APP_LOG_STRIP_VERBOSE=FALSE)에서
     * APP_LOGD 353곳이 전부 "포맷 후 폐기" 였다.
     * 아래 3개 판정은 App_LogWrite() 의 순서(initialized -> 레벨 유효성 -> 최소레벨)와
     * 반환값을 그대로 맞춘 것이라, 호출부가 보는 결과는 종전과 동일하다. */
    if (g_appLogContext.initialized != APP_TRUE)
    {
        return APP_STATUS_NOT_INITIALIZED;
    }
    if ((int)level > (int)APP_LOG_LEVEL_NONE)
    {
        return APP_STATUS_INVALID_PARAM;
    }
    if ((level < g_appLogContext.minimumLevel) || (level == APP_LOG_LEVEL_NONE))
    {
        return APP_STATUS_OK;
    }

    va_start(args, p_format);
    formattedLength = vsnprintf(messageBuffer, sizeof(messageBuffer), p_format, args);
    va_end(args);

    APP_RETURN_IF_FALSE((formattedLength >= 0), APP_STATUS_INIT_FAILED);

    return App_LogWrite(level, p_module, messageBuffer);
}

AppStatus_t App_LogHexDump(AppLogLevel_t level, const char *p_module, const uint8_t *p_data, uint16_t length)
{
    uint16_t offset;

    APP_RETURN_IF_FALSE((p_data != NULL), APP_STATUS_INVALID_PARAM);

    /* [LOG-GATE-EARLY] 억제 레벨이면 줄 단위 snprintf 루프를 아예 돌지 않는다.
     * 호출부 13곳이 모두 APP_LOG_LEVEL_DEBUG 다. 반환값(OK)은 종전과 동일하다 -
     * 종전에도 App_LogWrite() 가 전 줄에서 OK 를 돌려줘 루프만 헛돌았다. */
    if (g_appLogContext.initialized != APP_TRUE)
    {
        return APP_STATUS_NOT_INITIALIZED;
    }
    if ((int)level > (int)APP_LOG_LEVEL_NONE)
    {
        return APP_STATUS_INVALID_PARAM;
    }
    if ((level < g_appLogContext.minimumLevel) || (level == APP_LOG_LEVEL_NONE))
    {
        return APP_STATUS_OK;
    }

    for (offset = 0u; offset < length; offset = (uint16_t)(offset + APP_LOG_HEXDUMP_BYTES_PER_LINE))
    {
        char lineBuffer[APP_LOG_BUFFER_SIZE];
        uint16_t lineIndex;
        uint16_t remaining;
        int32_t formattedLength;

        remaining = (uint16_t)(length - offset);
        if (remaining > APP_LOG_HEXDUMP_BYTES_PER_LINE)
        {
            remaining = APP_LOG_HEXDUMP_BYTES_PER_LINE;
        }

        formattedLength = snprintf(lineBuffer, sizeof(lineBuffer), "%04X :", (unsigned int)offset);
        APP_RETURN_IF_FALSE((formattedLength >= 0), APP_STATUS_INIT_FAILED);

        for (lineIndex = 0u; lineIndex < remaining; lineIndex++)
        {
            int32_t nextLength;

            nextLength = snprintf(&lineBuffer[strlen(lineBuffer)],
                                  sizeof(lineBuffer) - strlen(lineBuffer),
                                  " %02X",
                                  p_data[offset + lineIndex]);
            APP_RETURN_IF_FALSE((nextLength >= 0), APP_STATUS_INIT_FAILED);
        }

        APP_RETURN_IF_FALSE(App_LogWrite(level, p_module, lineBuffer) == APP_STATUS_OK, APP_STATUS_UART_TX_FAILED);
    }

    return APP_STATUS_OK;
}
