#ifndef APP_NBIOT_H
#define APP_NBIOT_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include <stddef.h>

#include "stm32l0xx_hal.h"
#include "app_build_config.h"
#include "app_clock.h"
#include "app_error.h"
#include "app_meter_storage.h"

/* ============================================================
 *  Buffer / Timeout 기본값
 * ============================================================ */
/* [NCFG-BUF 2026-11-26] 256 -> 512 -> 1024.
 *  실측(11-26 10:13 부팅): NCONFIG? 응답이 rxLen=255(=종전 256버퍼의 size-1)에 정확히 붙어
 *  잘렸고, 그 결과 AUTOCONNECT 항목 파싱이 실패 -> set 시도 -> FATAL(32) -> NB-IoT 전원
 *  사이클 후 2차 시도(약 12초 손실). NCONFIG 전용 버퍼(1024)는 이미 있었지만, 실제 수신/클램프
 *  경로가 APP_BC95_AT_RX_BUF_SIZE 로 제한해 255에서 잘리고 있었다. 이 상수를 올려 잘림을 없앤다.
 *  ※ 이 값은 g_appBc95AtRxBuf 전역과 RX 클램프(SIZE-1)에 함께 쓰이므로, 다른 쿼리
 *    (NUESTATS 등 255 초과 응답)도 같이 회복된다. RAM +256B. */
/* [RX-CAP-1536 2026-12-22] NCONFIG? 응답이 1001B(cap 1023) 로 실측되어 여유가 22B 뿐이었다.
 *  U+ 망이 항목 1개만 추가해도 잘려 AUTOCONNECT 파싱 실패 -> set -> FATAL 이 된다(11-26 전례).
 *  스냅샷(512)과 달리 이 버퍼는 전역 1개(BSS)이므로 RAM +512B 만 늘고 스택은 그대로다. */
#define APP_BC95_AT_RX_BUF_SIZE              (1536u)
/* [NCFG-BUF2 2026-11-26] 스택 스냅샷 전용 상한.
 *  0055 로 RX 상한이 511 이 된 뒤에도 NCONFIG? 는 여전히 status=13 + rxLen=511(정확히 상한 포화)로
 *  끝을 못 봤다 - 즉 응답이 511B 를 넘는다. RX 상한을 1024 로 올려 끝(OK)까지 수신한다.
 *  다만 종전 코드는 rxSnapshot/waitLineBuf 스택 배열도 같은 매크로를 써서, 매크로만 올리면
 *  스택이 5~6곳에서 512B 씩 더 늘어난다(APP_SLOT_160K.ld _Min_Stack_Size = 0x800).
 *  그래서 스택 배열은 이 상수로 고정하고, 전역 수신 버퍼(g_appBc95AtRxBuf)만 키운다.
 *  ※ 파싱용 스냅샷은 511B 까지만 보인다. NCONFIG 토큰 스캔은 스냅샷이 아니라 호출자 버퍼
 *    (g_appBc95NcfgQueryBuf, 1024B)를 직접 보므로 영향 없다. RAM +512B(전역). */
#define APP_BC95_AT_RX_SNAPSHOT_SIZE         (512u)
#define APP_BC95_AT_TX_TIMEOUT_MS            (500u)
#define APP_BC95_AT_RX_TIMEOUT_MS            (3000u)

/* ============================================================
 *  Boot / USIM
 * ============================================================ */
#define APP_BC95_BOOT_BANNER                 "Neul"
#define APP_BC95_BOOT_BANNER_LEN             (4u)
#define APP_BC95_BOOT_WAIT_BANNER_MS         (10000u)
#define APP_BC95_ATTACH_RETRY_BANNER_WAIT_MS (2000u)
#define APP_BC95_BOOT_PING_TIMEOUT_MS        (500u)
#define APP_BC95_BOOT_PING_INTERVAL_MS       (200u)
#define APP_BC95_BOOT_PING_MAX_RETRY         (30u)
#define APP_BC95_USIM_READY_TIMEOUT_MS       (15000u)
#define APP_BC95_USIM_READY_POLL_MS          (500u)

/* ============================================================
 *  Identity 관련
 * ============================================================ */
#define APP_BC95_IMEI_DIGITS                 (15u)
#define APP_BC95_IMEI_BCD_BYTES              (8u)
#define APP_BC95_IMSI_DIGITS                 (15u)
#define APP_BC95_IMSI_BCD_BYTES              (8u)

#define APP_BC95_IMEI_FETCH_RETRY_MAX        (3u)
#define APP_BC95_IMSI_FETCH_RETRY_MAX        (5u)
#define APP_BC95_QUALITY_FETCH_RETRY_MAX     (5u)
#define APP_BC95_FETCH_RETRY_DELAY_MS        (500u)

#define APP_BC95_QUALITY_BCD_BYTES           (10u)

typedef enum
{
    APP_BC95_AT_OK              = 0,
    APP_BC95_AT_ERR_PARAM       = 1,
    APP_BC95_AT_ERR_TIMEOUT     = 2,
    APP_BC95_AT_ERR_NO_PREFIX   = 3,
    APP_BC95_AT_ERR_FORMAT      = 4,
    APP_BC95_AT_ERR_RANGE       = 5,
    APP_BC95_AT_ERR_AT_ERROR    = 6,
    APP_BC95_AT_ERR_CME_ERROR   = 7,
    APP_BC95_AT_ERR_NO_OK       = 8,
    APP_BC95_AT_ERR_NO_DATA     = 9
} AppBc95AtStatus_t;

typedef struct
{
    int16_t  rssiDbm;
    uint8_t  ber;
    uint16_t pci;
    int16_t  rsrpDbm;
    int16_t  rsrqDbm;
    int16_t  snrDb;
    uint16_t earfcn;
    uint8_t  primaryCell;
    uint8_t  valid;
} AppBc95Quality_t;

typedef struct
{
    uint8_t atReady;
    uint8_t cmeeReady;
    uint8_t usimReady;
    AppStatus_t lastStatus;
    int32_t lastCmeError;
} AppBc95ServiceReadyProbe_t;

/* ============================================================
 *  Boot / Probe
 * ============================================================ */
AppStatus_t App_Bc95AtWaitForBoot(uint32_t bannerTimeoutMs);
AppStatus_t App_Bc95AtPing(uint32_t timeoutMs);
AppStatus_t App_Bc95AtWaitUntilReady(uint32_t totalTimeoutMs);
AppStatus_t App_Bc95AtWaitForUsim(uint32_t timeoutMs);
AppStatus_t App_Bc95AtProbeServiceReady(AppBc95ServiceReadyProbe_t *p_probe);

/* ============================================================
 *  AT 일반
 * ============================================================ */
AppStatus_t        App_Bc95AtSendCommand(const char *p_cmd, uint8_t *p_rxBuf, uint16_t rxBufSize,
                                         uint32_t rxTimeoutMs, uint16_t *p_rxLengthOut);
AppBc95AtStatus_t  App_Bc95AtCheckResponse(const char *p_resp, int32_t *p_cmeErrOut);

AppBc95AtStatus_t  App_Bc95AtExtractImeiString(const char *p_resp, char *p_out, uint32_t outSize);
AppBc95AtStatus_t  App_Bc95AtImeiToBcd(const char *p_imeiStr, uint8_t *p_bcdOut, uint32_t bcdSize);
AppBc95AtStatus_t  App_Bc95AtParseImeiToBcd(const char *p_resp, uint8_t *p_bcdOut, uint32_t bcdSize);

AppBc95AtStatus_t  App_Bc95AtExtractImsiString(const char *p_resp, char *p_out, uint32_t outSize);
AppBc95AtStatus_t  App_Bc95AtImsiToBcd(const char *p_imsiStr, uint8_t *p_bcdOut, uint32_t bcdSize);
AppBc95AtStatus_t  App_Bc95AtParseImsiToBcd(const char *p_resp, uint8_t *p_bcdOut, uint32_t bcdSize);

AppStatus_t        App_Bc95AtFetchImei(uint8_t *p_imeiBcd, uint32_t bcdSize);
AppStatus_t        App_Bc95AtFetchImsi(uint8_t *p_imsiBcd, uint32_t bcdSize);
AppStatus_t        App_Bc95AtFetchImeiWithRetry(uint8_t *p_imeiBcd, uint32_t bcdSize, uint32_t maxRetry);
AppStatus_t        App_Bc95AtFetchImsiWithRetry(uint8_t *p_imsiBcd, uint32_t bcdSize, uint32_t maxRetry);
/* [IMEI-CACHE-FIX] options(패킷 소스)에 IMEI 가 반영되지 않은 채 identity 캐시만 유효하면
 * 이후 조회가 "identity cached -> skip" 으로 조기 반환되어 IMEI 0 이 계속 전송된다.
 * 유심 교체 purge 처럼 options 를 기본값(0)으로 되돌리는 경로는 반드시 이 함수로
 * 캐시를 무효화해 다음 조회가 AT 재조회 + options 재저장을 수행하게 한다. */
void               App_NBIoTInvalidateIdentityCache(void);

const uint8_t          *App_Bc95AtGetImeiBcd(void);
const uint8_t          *App_Bc95AtGetImsiBcd(void);
const AppBc95Quality_t *App_Bc95AtGetQuality(void);
/* [MAINT-CLI] 유지보수 세션 종료 후 AT 수신 버퍼/오류 플래그를 정리하고
 * 1바이트 IT 수신을 재무장한다. 반환값은 정리 직전 ISR 스냅샷이다. */
uint32_t App_Bc95AtDiscardStaleRx(void);
const uint8_t          *App_Bc95AtGetQualityBcd(void);

const char        *App_Bc95AtGetStatusString(AppBc95AtStatus_t status);

void               App_Bc95AtOnUartRxCompleteIsr(UART_HandleTypeDef *p_huart);
void               App_Bc95AtOnUartErrorIsr(UART_HandleTypeDef *p_huart);

AppBc95AtStatus_t  App_Bc95AtParseNuestatsCell(const char *p_resp, AppBc95Quality_t *p_quality);
AppStatus_t        App_Bc95AtFetchQuality(AppBc95Quality_t *p_quality, uint8_t *p_bcdBuf, uint32_t bcdBufSize);
AppStatus_t        App_Bc95AtFetchQualityWithRetry(AppBc95Quality_t *p_quality, uint8_t *p_bcdBuf,
                                                   uint32_t bcdBufSize, uint32_t maxRetry);

/* ============================================================
 *  네트워크 대기
 * ============================================================ */
#define APP_BC95_NET_POLL_INTERVAL_MS       (2000u)
#define APP_BC95_NET_DEFAULT_TIMEOUT_MS     (120000u)
#define APP_BC95_NET_CMD_RETRY_MAX          (3u)
#define APP_BC95_NET_CMD_RETRY_DELAY_MS     (300u)
#define APP_BC95_NET_DENIED_RETRY_MAX       (3u)
#define APP_BC95_NET_USIM_RETRY_MAX         (3u)
#define APP_BC95_IP_BUF_SIZE                (64u)
#define APP_BC95_AT_CFUN_RESP_TIMEOUT_MS    (90000u)

typedef enum
{
    APP_BC95_CEREG_NOT_REGISTERED   = 0,
    APP_BC95_CEREG_REGISTERED_HOME  = 1,
    APP_BC95_CEREG_SEARCHING        = 2,
    APP_BC95_CEREG_DENIED           = 3,
    APP_BC95_CEREG_UNKNOWN          = 4,
    APP_BC95_CEREG_REGISTERED_ROAM  = 5
} AppBc95CeregStat_t;

typedef enum
{
    APP_BC95_NET_PHASE_INIT            = 0,
    APP_BC95_NET_PHASE_CFUN_OFF        = 1,
    APP_BC95_NET_PHASE_USIM_ERROR      = 2,
    APP_BC95_NET_PHASE_REGISTERING     = 3,
    APP_BC95_NET_PHASE_ATTACHING       = 4,
    APP_BC95_NET_PHASE_WAITING_IP      = 5,
    APP_BC95_NET_PHASE_READY           = 6,
    APP_BC95_NET_PHASE_DENIED          = 7,
    APP_BC95_NET_PHASE_USIM_SUSPEND    = 8,
    APP_BC95_NET_PHASE_USIM_TERMINATED = 9
} AppBc95NetPhase_t;

typedef struct
{
    AppBc95NetPhase_t   phase;
    uint8_t             cfunValue;
    uint8_t             cgattState;
    AppBc95CeregStat_t  ceregStat;
    uint16_t            rejectCause;
    uint8_t             rejectCauseValid;
    uint8_t             hasIp;
    char                ipAddr[APP_BC95_IP_BUF_SIZE];
    uint8_t             ready;
    uint32_t            lastUpdateTick;
    uint32_t            pollCount;
    uint32_t            deniedCount;
} AppBc95NetStatus_t;

AppBc95AtStatus_t  App_Bc95AtParseCfun   (const char *p_resp, int32_t *p_funOut);
AppBc95AtStatus_t  App_Bc95AtParseCgatt  (const char *p_resp, int32_t *p_stateOut);
AppBc95AtStatus_t  App_Bc95AtParseCereg  (const char *p_resp, int32_t *p_nOut, int32_t *p_statOut, int32_t *p_rejectCauseOut);
AppBc95AtStatus_t  App_Bc95AtParseCgpaddr(const char *p_resp, char *p_ipOut, uint32_t ipBufSize);

AppStatus_t        App_Bc95AtSetFullFunction(void);
AppStatus_t        App_Bc95AtQueryNetStatus (AppBc95NetStatus_t *p_status);
AppStatus_t        App_Bc95AtWaitForNetwork (uint32_t totalTimeoutMs, AppBc95NetStatus_t *p_status);

const char        *App_Bc95AtGetCeregStatString (AppBc95CeregStat_t stat);
const char        *App_Bc95AtGetNetPhaseString  (AppBc95NetPhase_t phase);
const AppBc95NetStatus_t *App_Bc95AtGetLastNetStatus(void);

/* ============================================================
 *  UDP 송신
 * ============================================================ */
#define APP_BC95_DNS_TIMEOUT_MS              (30000u)
#define APP_BC95_DNS_POLL_INTERVAL_MS        (500u)
#define APP_BC95_SOCKET_TIMEOUT_MS           (5000u)
#define APP_BC95_NSOST_CONFIRM_TIMEOUT_MS    (15000u)
#define APP_BC95_UDP_LOCAL_PORT              (0u)
#define APP_BC95_UDP_SEND_RETRY_MAX          (3u)
#define APP_BC95_UDP_SEND_RETRY_DELAY_MS     (1000u)
#define APP_BC95_UDP_MAX_PAYLOAD             (512u)
#define APP_BC95_UDP_SOCKET_ID_MAX           (6)
#define APP_BC95_IP_STR_SIZE                 (64u)

typedef enum
{
    APP_BC95_UDP_STAGE_NONE       = 0,
    APP_BC95_UDP_STAGE_RESOLVE    = 1,
    APP_BC95_UDP_STAGE_CREATE     = 2,
    APP_BC95_UDP_STAGE_SEND       = 3,
    APP_BC95_UDP_STAGE_CONFIRM    = 4,
    APP_BC95_UDP_STAGE_CLOSE      = 5,
    APP_BC95_UDP_STAGE_DONE       = 6
} AppBc95UdpStage_t;

typedef struct
{
    AppBc95UdpStage_t  lastStage;
    int32_t            socketId;
    char               resolvedIp[APP_BC95_IP_STR_SIZE];
    uint16_t           sentBytes;
    uint8_t            seqNumber;
    uint8_t            sendConfirmed;
    uint32_t           dnsElapsedMs;
    uint8_t            dnsAttempts;
    uint8_t            udpSendAttempts;
    uint8_t            usedCachedIp;
} AppBc95UdpResult_t;

#define APP_BC95_DNS_CMD_TIMEOUT_MS         (3000u)
#define APP_BC95_DNS_URC_TIMEOUT_MS         (30000u)
#define APP_BC95_DNS_URC_POLL_MS            (100u)
#define APP_BC95_DNS_INTERCMD_DELAY_MS      (200u)
#define APP_BC95_DNS_FAIL_RETRY_MAX         (3u)
#define APP_BC95_DNS_FAIL_RETRY_DELAY_MS    (3000u)
#define APP_BC95_HOSTNAME_MAX_LEN           (128u)

AppStatus_t  App_Bc95AtResolveHost(const char *p_hostname, char *p_ipOut, uint32_t ipBufSize);
AppStatus_t  App_Bc95AtResolveHostRobust(const char *p_hostname, char *p_ipOut, uint32_t ipBufSize);

AppStatus_t  App_Bc95AtCreateUdpSocket(uint16_t localPort, int32_t *p_socketOut);
AppStatus_t  App_Bc95AtUdpSendAndConfirm(int32_t socketId, const char *p_ip, uint16_t port,
                                         const uint8_t *p_data, uint16_t length,
                                         uint8_t seqNum, uint32_t confirmTimeoutMs);
AppStatus_t  App_Bc95AtCloseSocket(int32_t socketId);
void         App_Bc95AtCloseAllSockets(void);

AppStatus_t  App_Bc95AtUdpSendOnce(const char *p_logTag,
                                   const char *p_host, uint16_t port,
                                   const uint8_t *p_data, uint16_t length,
                                   AppBc95UdpResult_t *p_result,
                                   uint8_t isMgmtPath);

/* ============================================================
 *  시간 정보 (네트워크 → RTC 동기화)
 * ============================================================ */
#define APP_BC95_AT_CMD_CCLK_QUERY           "AT+CCLK?\r\n"
#define APP_BC95_AT_CMD_CTZU_ENABLE          "AT+CTZU=1\r\n"
#define APP_BC95_AT_CCLK_PREFIX              "+CCLK:"
#define APP_BC95_AT_CCLK_PREFIX_LEN          (6u)

#define APP_BC95_TIME_SYNC_RETRY_MAX         (10u)
#define APP_BC95_TIME_SYNC_RETRY_DELAY_MS    (1000u)
#define APP_BC95_TIME_MIN_VALID_YEAR         (2020u)

typedef struct
{
    AppDateTime_t dateTime;
    int8_t   tzQuarterHour; /* -48 ~ +56 (15분 단위), 예: +36 = UTC+9 */
    uint8_t  valid;
} AppBc95Time_t;

/* 응답 파서 */
AppBc95AtStatus_t  App_Bc95AtParseCclk(const char *p_resp, AppBc95Time_t *p_time);

/* 시간 조회 */
AppStatus_t  App_Bc95AtFetchTime(AppBc95Time_t *p_time);
AppStatus_t  App_Bc95AtFetchTimeWithRetry(AppBc95Time_t *p_time, uint32_t maxRetry);

/* 자동 타임존 동기화 활성화 (부팅 시 1회 호출 권장) */
AppStatus_t  App_Bc95AtEnableAutoTimezone(void);

/* 통합: 모듈에서 가져와 RTC 에 바로 적용 */
AppStatus_t  App_Bc95AtSyncTimeToRtc(void);

/* 접근자 */
const AppBc95Time_t *App_Bc95AtGetLastTime(void);

/* Application level */
AppStatus_t App_NBIoTSyncTime(void);

/* 외부 RTC 함수 (다른 파일에 구현되어 있는 기존 함수) */
extern void RTC_SetTime(int year, int month, int date, int hour, int min, int sec);

/* ============================================================
 *  Application level
 * ============================================================ */
#ifndef APP_NBIOT_BRINGUP_MAX_RESET
#define APP_NBIOT_BRINGUP_MAX_RESET         (3u)
#endif

typedef enum
{
    APP_NBIOT_ATTACH_STATE_IDLE = 0,
    APP_NBIOT_ATTACH_STATE_BOOT_WAIT,
    APP_NBIOT_ATTACH_STATE_NETWORK_WAIT,
    APP_NBIOT_ATTACH_STATE_READY,
    APP_NBIOT_ATTACH_STATE_SW_RESET,
    APP_NBIOT_ATTACH_STATE_HW_RESET,
    APP_NBIOT_ATTACH_STATE_ABORT
} AppNbiotCarrierAttachState_t;

typedef enum
{
    APP_NBIOT_POWEROFF_STATE_IDLE = 0,
    APP_NBIOT_POWEROFF_STATE_DETACH_REQ,
    APP_NBIOT_POWEROFF_STATE_WAIT_CEREG0,
    APP_NBIOT_POWEROFF_STATE_FORCE_OFF,
    APP_NBIOT_POWEROFF_STATE_DONE
} AppNbiotCarrierPowerOffState_t;

/* 모듈 무응답 감지 - Fast-Bail 임계값 */
#define APP_NBIOT_POWEROFF_NORESP_BAIL_THRESHOLD   (3u)

typedef enum
{
    APP_NBIOT_CARRIER_RESET_NONE = 0,
    APP_NBIOT_CARRIER_RESET_SW,
    APP_NBIOT_CARRIER_RESET_HW
} AppNbiotCarrierResetType_t;

typedef struct
{
    AppNbiotCarrierAttachState_t attachState;
    AppNbiotCarrierPowerOffState_t powerOffState;
    AppNbiotCarrierResetType_t lastResetType;
    AppStatus_t lastStatus;
    AppStatus_t lastPowerOffCfun0Status;
    uint32_t attachStartTick;
    uint32_t attachElapsedMs;   /* [ATTACH-ONE] 마지막 attach 결과의 단일 실측 소요시간(구간 한정) */
    uint32_t lastAttemptTick;
    uint32_t lastDetachTick;
    uint32_t lastPowerOffDoneTick;
    uint8_t swResetCount;
    uint8_t hwResetCount;
    uint8_t attachAttemptCount;
    uint8_t lastPowerOffForcedByUnresponsive;   /* fast-bail 로 종료됐는지 */
    AppBc95NetStatus_t lastNetStatus;
} AppNbiotCarrierContext_t;

AppStatus_t App_NBIoTAtInit(void);
AppStatus_t App_NBIoTBringUp(void);
AppStatus_t App_NBIoTBringUpWithReset(uint8_t maxResetRetry);
AppStatus_t App_NBIoTNetworkBringUp(void);
AppStatus_t App_NBIoTCarrierAttachMandatory(void);
AppStatus_t App_NBIoTCarrierPowerOffMandatory(void);
const AppNbiotCarrierContext_t *App_NBIoTCarrierGetContext(void);
/* [SIM-GUARD] ICCID 강제 재조회 (IMEI/IMSI 의존 없음). APP_TRUE = 캐시 채워짐 */
uint8_t App_NBIoTForceReadSimIccid(void);
AppStatus_t App_NBIoTReadIdentity(uint8_t bSaveInfo);
/* [USIM-CACHE] 캐시를 건너뛰고 AT 재조회를 강제 (프로비저닝/모뎀 리셋 후 용도) */
AppStatus_t App_NBIoTReadIdentityForce(uint8_t bSaveInfo);
/* SIM info cache (RAM only, refreshed by App_NBIoTReadIdentity) */
#define APP_NBIOT_SIM_ICCID_BUF_SIZE    (23u)   /* up to 22 chars + NUL */
#define APP_NBIOT_SIM_MDN_BUF_SIZE      (12u)   /* '0' + 10 digits + NUL */
#define APP_NBIOT_SIM_SERIAL_BUF_SIZE   (9u)    /* 8 digits + NUL (printed card number) */
/* Return APP_TRUE and copy a NUL-terminated string if valid, else APP_FALSE.
 * p_out must be at least APP_NBIOT_SIM_*_BUF_SIZE bytes. */
uint8_t App_NBIoTGetSimIccid(char *p_out, size_t outSize);
uint8_t App_NBIoTGetSimMdnEst(char *p_out, size_t outSize);
uint8_t App_NBIoTGetSimSerial(char *p_out, size_t outSize);
AppStatus_t App_NBIoTReadQuality(uint8_t bSaveInfo);
AppStatus_t App_NBIoTColdBootResetTrack(void);
AppStatus_t App_NBIoTServicePlatformWakeTrack(uint8_t deleteStorage);
AppStatus_t App_NBIoTSetBootServiceLiveRecord(const AppMeterStorageRecord_t *p_record);   /* [BOOT-DUAL-TX] */
AppStatus_t App_NBIoTMgmtSocketWakeTrack(uint8_t deleteStorage);
AppStatus_t App_NBIoTTransmitServiceUdp(uint8_t deleteStorage);
AppStatus_t App_NBIoTTransmitMgmtUdp(uint8_t deleteStorage);
/* [MGMT-MULTI-PACKET 2026-11-30] 미전송(unsent) 레코드부터 이어 보내는 mgmt 전송.
 * 2번째 패킷부터 사용한다(첫 패킷은 전체 스토리지 기준). */
AppStatus_t App_NBIoTTransmitMgmtUdpUnsent(uint8_t deleteStorage);
AppStatus_t        App_NBIoTSetBootPiggybackSkip(uint8_t enable);
/* [QREP-ONLY 2026-12-07] QREP 전용 세션 표시 - 다음 service wake 에서 service 페이로드 생략 */
AppStatus_t        App_NBIoTSetQrepOnlyWake(uint8_t enable);
AppStatus_t App_NBIoTSetMgmtOnlyWake(uint8_t enable);
AppStatus_t App_NBIoTTransmitServiceLiveRecord(const AppMeterStorageRecord_t *p_record);
AppStatus_t App_NBIoTTransmitMgmtLiveRecord(const AppMeterStorageRecord_t *p_record);
AppStatus_t App_NBIoTTransmitUdp(void);

AppStatus_t App_ClockSyncFromNbiot(const AppBc95Time_t *nbTime);

/* ----------------------------------------------------------------------------
 * [DL-ACK 분류 2026-11-04] service/mgmt 공용 DL ACK 루틴
 * 프레임: [0xA3][msgLen][cmd][payload...][checksum]. mgmt 추가 ack 명령은
 * App_DlAckRegisterCmd로 등록. ack가 없는 명령은 카운트 없이 타임아웃 종료.
 * -------------------------------------------------------------------------- */
void        App_DlAckInit(void);
AppStatus_t App_DlAckRegisterCmd(uint8_t cmd, const char *p_name);
AppStatus_t App_DlAckClassifyFrame(const uint8_t *p_frame, uint16_t len, uint8_t *p_cmdOut);
void        App_DlAckCountFrame(const uint8_t *p_frame, uint16_t len, uint8_t isServicePath);
uint32_t    App_DlAckGetCount(uint8_t cmd);
const char *App_DlAckNameOf(uint8_t cmd);

/* [[CEER-CAPTURE]] 마지막 attach 거부의 EMM cause 원값 / AT+CEER 원문.
 * hold 기간은 규격(48h) 고정이지만, APN 오설정 등 다른 사유로 같은 cause 가 온 경우를
 * 사후에 구분하기 위한 진단 근거로 쓴다. */
uint16_t    App_NbiotGetLastRejectCause(void);
const char *App_NbiotGetLastCeer(void);

/* [[QREP-WINDOW-GUARD]] 오늘 QREP 윈도우를 이미 전송했으면 TRUE.
 * FSM 이 QREP 전용 wake(세션 오픈)를 열기 전에 확인한다. */
uint8_t     App_NbiotQualityReportWindowServed(void);

#ifdef __cplusplus
}
#endif

#endif /* APP_NBIOT_H */
