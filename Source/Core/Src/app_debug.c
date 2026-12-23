#include "app_debug.h"

#include <stdio.h>
#include <string.h>

#include "app_build_config.h"
#include "app_hw.h"

static AppDebugConsoleContext_t g_appDebugConsoleContext;

/* [LOG-TRUNC] 콘솔 송신 실패(부분 전송 후 타임아웃) 누적 횟수.
 * HAL_UART_Transmit 은 실패 시 어디까지 나갔는지 알려주지 않으므로 유실된 꼬리를
 * 복원할 수 없다. 대신 유실 사실을 자체 마커로 남기고 다음 줄이 붙지 않게 개행을
 * 보정한다. 마커는 App_LogWrite 를 경유하지 않고 UART 로 직접 송신한다(재귀 방지). */
static volatile uint32_t s_appDebugTxFailCount = 0u;

static void App_DebugConsoleEmitTruncMark(uint16_t length)
{
#if (APP_LOG_LEVEL < APP_LOG_LEVEL_E_NONE)
    char marker[64];
    int32_t printed;

    printed = snprintf(marker, sizeof(marker),
                       "[LOG][TRUNC] tx fail len=%u fail=%lu -> tail lost\r\n",
                       (unsigned)length, (unsigned long)s_appDebugTxFailCount);
    if (printed <= 0)
    {
        return;
    }
    if ((uint32_t)printed >= (uint32_t)sizeof(marker))
    {
        printed = (int32_t)(sizeof(marker) - 1u);
    }
    (void)HAL_UART_Transmit(APP_UART_DEBUG_HANDLE,
                            (uint8_t *)marker,
                            (uint16_t)printed,
                            APP_DEBUG_UART_TIMEOUT_MS);
#else
    /* 로그 전면 제거 구성(APP_BUILD_IS_PRODUCTION=TRUE): 마커 문자열/snprintf 미링크 */
    (void)length;
#endif
}

AppStatus_t App_DebugConsoleInit(void)
{
    (void)memset(&g_appDebugConsoleContext, 0, sizeof(g_appDebugConsoleContext));
    APP_RETURN_IF_FALSE(APP_UART_DEBUG_HANDLE->Instance == USART1, APP_STATUS_HW_HANDLE_INVALID);
    g_appDebugConsoleContext.echoEnabled = APP_FALSE;
    g_appDebugConsoleContext.initialized = APP_TRUE;
    return APP_STATUS_OK;
}

AppStatus_t App_DebugConsoleProcess(void)
{
    return APP_STATUS_OK;
}

AppStatus_t App_DebugConsoleWrite(const uint8_t *p_data, uint16_t length)
{
    HAL_StatusTypeDef halStatus;

    APP_RETURN_IF_FALSE(g_appDebugConsoleContext.initialized == APP_TRUE, APP_STATUS_NOT_INITIALIZED);
    APP_RETURN_IF_FALSE(((p_data != NULL) || (length == 0u)), APP_STATUS_INVALID_PARAM);

    if (length == 0u)
    {
        return APP_STATUS_OK;
    }

    halStatus = HAL_UART_Transmit(APP_UART_DEBUG_HANDLE,
                                  (uint8_t *)p_data,
                                  length,
                                  APP_DEBUG_UART_TIMEOUT_MS);
    if (halStatus != HAL_OK)
    {
        static const uint8_t crlf[2] = { (uint8_t)'\r', (uint8_t)'\n' };

        s_appDebugTxFailCount++;
        /* 이미 일부가 나간 줄은 재송신하면 머리 부분이 중복되므로 재시도하지 않는다.
         * 대신 ① 개행으로 줄을 끊고 ② 유실 사실을 마커로 남긴다.
         * (종전에는 조용히 유실되어 "flags=0x10 ts=..." 가 "flags=0x1" 로 잘린
         *  로그를 정상값으로 오독했다 - 실측 2026-11-24) */
        (void)HAL_UART_Transmit(APP_UART_DEBUG_HANDLE,
                                (uint8_t *)crlf,
                                2u,
                                APP_DEBUG_UART_TIMEOUT_MS);
        App_DebugConsoleEmitTruncMark(length);
        return APP_STATUS_UART_TX_FAILED;
    }

    return APP_STATUS_OK;
}

uint32_t App_DebugConsoleGetTxFailCount(void)
{
    return s_appDebugTxFailCount;
}

AppStatus_t App_DebugConsoleWriteString(const char *p_text)
{
    APP_RETURN_IF_FALSE((p_text != NULL), APP_STATUS_INVALID_PARAM);
    return App_DebugConsoleWrite((const uint8_t *)p_text, (uint16_t)strlen(p_text));
}

AppStatus_t App_DebugConsolePrintPrompt(void)
{
    return APP_STATUS_OK;
}


void App_DebugConsoleOnUartRxCompleteIsr(UART_HandleTypeDef *p_huart)
{
    (void)p_huart;
}

void App_DebugConsoleOnUartErrorIsr(UART_HandleTypeDef *p_huart)
{
    (void)p_huart;
}

const AppDebugConsoleContext_t *App_DebugConsoleGetContext(void)
{
    return &g_appDebugConsoleContext;
}
