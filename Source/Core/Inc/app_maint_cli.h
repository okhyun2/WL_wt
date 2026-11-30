/* app_maint_cli.h
 *
 * 계량기 UART(USART2) 기반 현장 유지보수 CLI.
 *
 *  - 진입: 부팅 완료 알림음(Piezo) 시점부터 APP_MAINT_CLI_WINDOW_MS 동안
 *          USART2 를 115200 8N1 로 열고 매직("WLWT") 을 기다린다.
 *  - 이 창은 App_SystemInit() 안에서 동기적으로 동작한다(FSM/계량기 수신 이전).
 *  - 창이 지나면 UART 를 계량기 규격(1200 8N1)으로 되돌리고 부팅을 계속한다.
 *  - 프로토콜: 라인 기반 ASCII. 자세한 규격은 README.md 참조.
 *
 * 스택이 1KB 뿐이므로 CLI 버퍼는 전부 static(.bss) 이다.
 */
#ifndef APP_MAINT_CLI_H
#define APP_MAINT_CLI_H

#include <stdint.h>
#include "app_build_config.h"

#if (APP_SUPPORT_MAINT_CLI == 1)

/**@brief CLI 모듈 상태 초기화(부팅 1회). */
void App_MaintCliInit(void);

/**@brief 진입 창이 열려 있는지 여부. (0:닫힘 1:열림) */
uint8_t App_MaintCliIsWindowOpen(void);

/**
 * @brief 부팅 알림음 직후 호출. 최대 APP_MAINT_CLI_WINDOW_MS 동안 USART2 로
 *        매직 프레임을 기다린다. 매직을 받으면 세션을 수행하고 복귀한다.
 * @note  블로킹. WWDG 초기화 이전 구간에서만 호출할 것.
 */
void App_MaintCliServiceWindow(void);

/* [MCLI-EARLY-LATCH] 부팅 초반 listenMs 동안 매직을 포착한다. 포착하면 세션 예약.
 * 반환: 1=포착, 0=없음. 부팅 시간에 listenMs 만큼 더해진다. */
uint8_t App_MaintCliEarlyListen(uint32_t listenMs);

/**
 * @brief 메인 루프 훅. 창이 닫혀 있으면 즉시 반환한다(비용 0).
 *        세션 중에는 세션 진행을 돕는다.
 */
void App_MaintCliPoll(void);

#else  /* APP_SUPPORT_MAINT_CLI == 0 */

#define App_MaintCliInit()               ((void)0)
#define App_MaintCliIsWindowOpen()       (0u)
#define App_MaintCliServiceWindow()      ((void)0)
#define App_MaintCliEarlyListen(ms)      ((void)(ms), 0u)
#define App_MaintCliPoll()               ((void)0)

#endif /* APP_SUPPORT_MAINT_CLI */

#endif /* APP_MAINT_CLI_H */
