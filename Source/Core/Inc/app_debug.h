#ifndef APP_DEBUG_H
#define APP_DEBUG_H

#ifdef __cplusplus
extern "C" {
#endif

#include "app_build_config.h"
#include "app_error.h"

/**
 * @file    app_debug.h
 * @brief   UART1-based debug console interface.
 */

/**
 * @brief Debug console runtime context.
 */
typedef struct
{
    uint8_t initialized;
    uint8_t echoEnabled;
    /* [SIZE-OPT] 미사용 필드 제거: ignoreLineFeed / rxLength / commandCount /
     *            unknownCommandCount / rxLine[APP_DEBUG_CONSOLE_RX_LINE_SIZE]
     *            (app_debug.c 내부 참조 0건 확인 후 삭제, RAM 76 B 회수) */
} AppDebugConsoleContext_t;

/**
 * @brief Initialize the debug console over USART1.
 *
 * @return APP_STATUS_OK on success, error code otherwise.
 */
AppStatus_t App_DebugConsoleInit(void);

/**
 * @brief Process pending UART RX characters and execute CLI commands.
 *
 * @return APP_STATUS_OK on success, error code otherwise.
 */
AppStatus_t App_DebugConsoleProcess(void);

/**
 * @brief Send raw bytes to debug console.
 *
 * @param p_data Byte array pointer.
 * @param length Number of bytes to transmit.
 * @return APP_STATUS_OK on success, error code otherwise.
 */
AppStatus_t App_DebugConsoleWrite(const uint8_t *p_data, uint16_t length);

/**
 * @brief Send a zero-terminated string to the debug console.
 *
 * @param p_text String pointer.
 * @return APP_STATUS_OK on success, error code otherwise.
 */
AppStatus_t App_DebugConsoleWriteString(const char *p_text);

/**
 * @brief Print the console prompt.
 *
 * @return APP_STATUS_OK on success, error code otherwise.
 */
AppStatus_t App_DebugConsolePrintPrompt(void);

/**
 * @brief Route USART1 RX complete interrupt to debug console.
 *
 * @param p_huart UART handle from HAL callback.
 */
void App_DebugConsoleOnUartRxCompleteIsr(UART_HandleTypeDef *p_huart);

/**
 * @brief Route USART1 UART error interrupt to debug console.
 *
 * @param p_huart UART handle from HAL callback.
 */
void App_DebugConsoleOnUartErrorIsr(UART_HandleTypeDef *p_huart);

/**
 * @brief Get immutable debug console context.
 *
 * @return Pointer to internal context.
 */
const AppDebugConsoleContext_t *App_DebugConsoleGetContext(void);

/**
 * @brief [LOG-TRUNC] 콘솔 송신 실패(부분 전송) 누적 횟수.
 *
 * HAL_UART_Transmit 은 타임아웃 시 이미 나간 바이트까지만 보내고 HAL_TIMEOUT 을
 * 반환하므로 로그 한 줄의 꼬리가 조용히 유실된다(실측 2026-11-24:
 * "rec seq=0 ... flags=0x1" 에서 "0 ts=26/11/24 15:14:05" 유실 -> flags 0x01 오독).
 * 이 카운터로 유실 발생 여부를 확인한다.
 *
 * @return 누적 송신 실패 횟수(부팅 이후 단조 증가).
 */
uint32_t App_DebugConsoleGetTxFailCount(void);

#ifdef __cplusplus
}
#endif

#endif /* APP_DEBUG_H */
