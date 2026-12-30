#ifndef APP_METER_STORAGE_H
#define APP_METER_STORAGE_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include "app_error.h"

#define APP_METER_STORAGE_MAGIC                 (0x4D535447u)
#define APP_METER_STORAGE_VERSION               (0x01u)
/* [EEPROM-LAYOUT-168 2026-12-16] 24건/일 x 7일 = 168. meta 는 16슬롯 회전
 * (Push/삭제 시에만 기록 -> 슬롯당 약 570회/년, 100k 내구 대비 충분).
 * 상한: head/count 가 uint8_t 이므로 201개 이상은 uint16 승격이 필요하다. */
#define APP_METER_STORAGE_MAX_RECORDS           (168u)
#define APP_METER_STORAGE_META_SLOT_COUNT       (16u)
#define APP_METER_STORAGE_FLAG_VALID            (1u << 0)
#define APP_METER_STORAGE_FLAG_SENT             (1u << 1)
#define APP_METER_STORAGE_FLAG_TIME_VALID       (1u << 2)
#define APP_METER_STORAGE_FLAG_READING_VALID    (1u << 3)
/* [[PlaceholderRecord]] 검침 실패(무응답/파싱오류) 시 치환 레코드임을 표시하는 플래그.
 * 이 플래그가 세팅된 레코드는 meterId/readingScaled/meterBattery 가 sentinel 값이다. */
#define APP_METER_STORAGE_FLAG_READ_FAILED      (1u << 4)

/* [MSTOR-TIMEVALID 2026-12-14] 시각 미확정(TIME_VALID 없음) 레코드 저장 정책.
 * 1 = 저장하지 않음(기본). 부팅 직후 eRTC 가 DEFAULT(2026-01-01) 인 구간에서
 *     실측 레코드가 2026-01-01 타임스탬프로 EEPROM 에 쌓이는 것을 막는다.
 *     해당 레코드는 저장소에만 안 들어가고, 부팅 1회성 전송 경로([[BootLiveTx]])는
 *     App_MeterRestampRecord() 로 시각을 재기록한 뒤 그대로 전송한다.
 * 0 = 종전 동작(시각 미확정 레코드도 저장).
 * APP_METER_STORAGE_TIMEVALID_EXEMPT_READ_FAILED 가 1 이면 검침 실패(READ_FAILED)
 * 치환 레코드는 시각이 없어도 저장한다(실패 이력 보존). */
#define APP_METER_STORAGE_REQUIRE_TIME_VALID             (1)
#define APP_METER_STORAGE_TIMEVALID_EXEMPT_READ_FAILED   (0)

#define APP_METER_STORAGE_STATUS_OVERFLOW       (1u << 7)
#define APP_METER_STORAGE_STATUS_REVERSE_FLOW   (1u << 6)
#define APP_METER_STORAGE_STATUS_LEAK           (1u << 5)
#define APP_METER_STORAGE_STATUS_LOW_BATTERY    (1u << 4)

#define APP_METER_STORAGE_METER_TYPE_DIGITAL_UART   (0x01u)
#define APP_METER_STORAGE_METER_TYPE_SC1XXX         (0x02u)
#define APP_METER_STORAGE_CALIBER_UNKNOWN           (0x0Fu)

/* [[PlaceholderRecord]] 검침 실패 시 채우는 sentinel 값.
 * 서버/관제 프로토콜에서 "측정 불가"를 나타내는 값으로 합의되면 이 값들만 교체하면 된다. */
#define APP_METER_STORAGE_METERID_INVALID       (0xFFFFFFFFu)
#define APP_METER_STORAGE_READING_INVALID       (0xFFFFFFFFu)
#define APP_METER_STORAGE_BATTERY_INVALID        (0xFFu)

#if defined(__GNUC__)
#define APP_METER_STORAGE_PACKED __attribute__((packed))
#else
#define APP_METER_STORAGE_PACKED
#endif

typedef enum
{
    APP_METER_STORAGE_SRC_DIGITAL_UART = 0u,
    APP_METER_STORAGE_SRC_SC1XXX = 1u,
} AppMeterStorageSource_t;

/* [METER-KIND 2026-12-03] 지원 계량기 종류 — 런타임 선택/저장(EEPROM device config).
 *  종전에는 app_build_config.h 의 SUPPORT_METER_NORMAL / SUPPORT_METER_SC1xxx 로
 *  컴파일 시점에 하나만 골랐다. 이제 두 종류를 모두 빌드에 포함하고, 기기별로
 *  선택값을 저장해 부팅 때 읽는다. 기본값은 NORMAL(디지털 UART, 1200bps). */
typedef enum
{
    APP_METER_KIND_NORMAL = 0u,   /* 0x01 DIGITAL_UART (기본) */
    APP_METER_KIND_SC1XXX = 1u    /* 0x02 SC1000/1200 */
} AppMeterKind_t;

/* [DEV-SERIAL 2026-12-02] 외부에서 삽입하는 일련번호 6자리(ASCII 숫자).
 * 짧게 주입하면 앞자리를 '0' 으로 채운다(예: "1" -> 000001).
 * app.app.serialNo[] 배열 크기와 일치해야 한다. */
#define APP_DEVCFG_SERIAL_LEN          (6u)

/* [RESTORE 2026-12-01] upstream cd59baf 에서 유실된 레코드/정보 구조체와 API 선언 복구.
 * app_nbiot.h / app_fsm.h / app_meter.h 등이 이 타입을 참조하므로 없으면 빌드 불가. */

typedef struct APP_METER_STORAGE_PACKED
{
    uint16_t seq;               // 저장 순번
    uint8_t srcType;            // 0:digital_uart, 1:SC1000/1200
    uint8_t flags;              // bit0:valid, bit1:sent, bit2:time_valid, bit3:reading_valid
    uint8_t ts[6];              // YY/MM/DD/hh/mm/ss
    uint32_t meterId;           // 정규화된 기물번호
    uint32_t readingScaled;     // 공통 스케일 정수값(예: 0.001 단위)
    uint8_t meterStatus;        // 정규화된 공통 상태비트
    uint8_t meterBattery;       // 계량기 배터리 상태/정규화값
    uint8_t meterType;          // 서버 5.4용
    uint8_t caliberDecimal;     // 서버 5.4용 (구경/소수점)
    uint8_t crc8;
    uint8_t reserved;
} AppMeterStorageRecord_t;

typedef struct
{
    uint8_t initialized;
    uint8_t head;
    uint8_t count;
    uint16_t nextSeq;
} AppMeterStorageInfo_t;

AppStatus_t App_StorageDataEepromRead(uint32_t offset, void *p_data, uint32_t sizeBytes);
AppStatus_t App_StorageDataEepromWrite(uint32_t offset, const void *p_data, uint32_t sizeBytes);
void App_MeterStorageInfo(void);
AppStatus_t App_MeterStorageInit(void);

/* [EEPROM-WORD 2026-12-17] EEPROM program 누적 계측 (진단용). */
uint32_t App_StorageEepromGetWordOps(void);
uint32_t App_StorageEepromGetByteOps(void);
uint32_t App_StorageEepromGetSkipOps(void);
uint8_t App_MeterStorageIsInitialized(void);
AppStatus_t App_MeterStoragePush(const AppMeterStorageRecord_t *p_record);
AppStatus_t App_MeterStoragePeekOldest(AppMeterStorageRecord_t *p_record);
AppStatus_t App_MeterStorageReadAt(uint8_t logicalIndex, AppMeterStorageRecord_t *p_record);
AppStatus_t App_MeterStorageDeleteOldest(uint8_t deleteCount);
AppStatus_t App_MeterStorageMarkOldestSent(uint8_t sentCount);
AppStatus_t App_MeterStorageMarkOldestUnsentSent(uint8_t sentCount);
AppStatus_t App_MeterStorageDeleteOldestSent(uint8_t *p_deletedCount);
/* [MGMT-DELETE-SENT-ONLY 2026-11-27] SENT(전송 완료) 플래그가 붙은 선두 레코드만, 최대
 * maxCount 개까지 삭제한다. service 가 아직 전송하지 않은(unsent) 레코드는 남겨 두어
 * 다음 service wake 가 이어서 보낼 수 있게 한다. 한 패킷에 실린 개수(recordCount)로
 * 상한을 걸어, 스토리지가 패킷 용량보다 많을 때 보내지 않은 레코드까지 지우는 것을 막는다. */
AppStatus_t App_MeterStorageDeleteOldestSentMax(uint8_t maxCount, uint8_t *p_deletedCount);
uint8_t App_MeterStorageCount(void);
AppStatus_t App_MeterStorageClearAll(void);
AppStatus_t App_MeterStorageGetInfo(AppMeterStorageInfo_t *p_info);
void App_MeterStoragePrintRecord(const AppMeterStorageRecord_t *p_record);

/* [PROD-SPLIT 2026-12-01] 종전 39B union 은 app / simGuard / nfc 세 뷰가 같은 바이트를
 * 겹쳐 써서 서로를 덮어썼다. 실측(12-01 15:51 로그): [[SimGuard]] baseline 이 ICCID ASCII
 * 를 offset 1.. 에 기록하는 순간 0.4초 전에 저장한 dev_serial20(BCD)이 소실되어
 * "13383938323036383038" 으로 읽혔다. 또한 simMarker(0xA5)가 app.resetEnable 자리에
 * 겹쳐 원격 리셋이 항상 허용으로 보이는 상태였다.
 *
 * 세 그룹을 서로 다른 오프셋에 배치해 겹침을 없앤다. 그룹 내부만 이름 있는 필드로 두고
 * raw[] 는 덤프/와이어 호환용으로 유지한다.
 *   app      :  0..12  (13B)
 *   simGuard : 13..34  (22B)
 *   nfc      : 35..46  (12B)
 *   reserved : 47      ( 1B)  -> 총 48B
 * 양산 전이므로 payloadSize 변경(39->48)은 허용. 기존 슬롯은 크기 불일치로 무효 처리되고
 * App_DeviceConfigSetDefaults() 로 재시작한다. */
/* [BUZZER-POLICY 2026-12-03] ioFlags 비트 정의 (1 byte).
 *  실제 설정값은 bit0 한 비트이고, bit1 은 "이 바이트를 한 번이라도 기록했는가" 마커다.
 *  마커가 없으면(구 펌웨어가 남긴 0x00) 기본값(=부저 사용)으로 해석한다. */
#define APP_DEVCFG_IOFLAG_BUZZER_EN       (0x01u)   /* bit0: 1=부저 사용, 0=부저 정지 */
#define APP_DEVCFG_IOFLAG_VALID           (0x02u)   /* bit1: ioFlags 기록됨(설정 유효) */
/* [METER-KIND-VALID 2026-12-30] bit2: meterKind 기록됨(사용자/시드 설정 유효).
 * 구 펌웨어의 미설정 레코드(ioFlags bit2=0, meterKind=0)는 "NORMAL로 명시 설정됨"이
 * 아니라 "기록된 적 없음"으로 보고 빌드 기본값(APP_METER_KIND_DEFAULT)을 따른다. */
#define APP_DEVCFG_IOFLAG_METER_KIND_VALID (0x04u)  /* bit2: meterKind 기록됨(설정 유효) */

/* [COMM-THRESH 2026-12-03] 약전계 판정 신호세기 마커. device config [47] 에 기록되며,
 *  이 값이 아니면 미설정으로 보고 build_config 의 기본값을 사용한다. */
#define APP_DEVCFG_COMMTUNE_MARKER        (0xD5u)

/* [DEVCFG-NET 2026-12-03] device config 레이아웃 버전. [48] 에 기록된다.
 *  3 : 128B 레이아웃 (현재). 서버 주소/포트·baud·통신 임계값 포함.
 * 양산 전이므로 구 슬롯과의 호환(마이그레이션)은 두지 않는다. payloadSize 가 바뀌면
 * 종전 슬롯은 크기 불일치로 무효 처리되고 기본값으로 재시작한다. */
#define APP_DEVCFG_VERSION                (8u)

/* [DEVCFG-NET] 서버 도메인 최대 길이(바이트, NUL 제외). */
#define APP_DEVCFG_DOMAIN_LEN             (40u)
/* [SERVCODE-CFG 2026-12-15] LG U+ 플랫폼 서비스 코드 길이(NUL 제외, 고정 4자).
 * EEPROM 에는 NUL 없이 4바이트만 저장하고, RAM 구조체에서는 +1 로 NUL 을 붙인다. */
#define APP_DEVCFG_SERVCODE_LEN           (4u)
#define APP_DEVCFG_DOMAIN_MAX_STRLEN      (APP_DEVCFG_DOMAIN_LEN - 1u)
/* [DEVCFG-NET] 서버 설정 기록 마커. 이 값이 아니면 미설정 -> build_config 기본값 사용. */
#define APP_DEVCFG_NET_MARKER             (0x6Eu)
/* [WEAK-REPORT 2026-12-04] 적응 통신 정책(nfc.comm*) 캐시 유효 마커. */
#define APP_DEVCFG_COMM_MARKER            (0xC7u)
 
/* [COMM-THRESH 2026-12-03] 약전계/극약전계 판정 임계값 (dBm, 음수).
 *  판정 규칙:
 *    weak    : rssiDbm <= rssiWeakDbm  ||  rsrpDbm <= rsrpWeakDbm
 *    recover : rssiDbm >  rssiWeakDbm+MARGIN && rsrpDbm > rsrpWeakDbm+MARGIN
 *    xweak   : rsrpDbm <= rsrpExtremeWeakDbm || snrDb <= APP_COMM_EXTREME_WEAK_SNR_DB */
typedef struct
{
    int8_t  rsrpWeakDbm;        /* 기본 APP_COMM_RSRP_WEAK_DBM      (-110) */
    int8_t  rssiWeakDbm;        /* 기본 APP_COMM_RSSI_WEAK_DBM      (-100) */
    int8_t  rsrpExtremeWeakDbm; /* 기본 APP_COMM_EXTREME_WEAK_RSRP_DBM (-120) */
    int8_t  preAttachAbortRsrp; /* 기본 APP_BC95_PRE_ATTACH_ABORT_RSRP_DBM (-118) */
    int8_t  preAttachAbortRssi; /* 기본 APP_BC95_PRE_ATTACH_ABORT_RSSI_DBM (-108) */
    uint8_t recoverMarginDb;    /* 기본 APP_COMM_SIGNAL_RECOVER_MARGIN_DB (5) */
    /* [SNR-XWEAK 2026-12-04] 극약전계 SNR 임계값(dB). snrDb <= 이 값이면 극약전계.
     * RSRP 기준과 OR 판정. 기본 APP_COMM_EXTREME_WEAK_SNR_DB (0). */
    int8_t  snrExtremeWeakDb;
} AppCommSignalThreshold_t;

/* [DEVCFG-NET 2026-12-03] 서버 접속/계량기 baud 장치 설정 (device config 64..127).
 *  빈 문자열/0 은 "미설정"이며 build_config 기본값을 뜻한다.
 *  포트 0, baud 0 도 미설정으로 해석한다. */
typedef struct
{
    char     serverDomain[APP_DEVCFG_DOMAIN_LEN];  /* NUL 종료 보장 */
    char     qrepDomain[APP_DEVCFG_DOMAIN_LEN];      /* 품질리포트 전용 호스트 */
    char     mgmtDomain[APP_DEVCFG_DOMAIN_LEN];    /* 관제 전용 호스트. 빈 값 = 서비스 도메인 상속 */
    char     platformDomain[APP_DEVCFG_DOMAIN_LEN];  /* [PLATFORM-CFG] 플랫폼 등록 서버 */
    uint16_t servicePort;                          /* 0 = 기본 */
    uint16_t mgmtPort;                             /* 0 = 기본 */
    uint16_t qrepPort;                             /* 0 = 기본 */
    uint16_t platformPort;                            /* [PLATFORM-CFG] 0 = 기본 */
    uint32_t meterBaudOverride;                    /* 0 = kind 기반 자동 */
    /* [SERVCODE-CFG] 플랫폼 서비스 코드 4자 + NUL. 미설정/무효면 기본값(ADJ1). */
    char     servCode[APP_DEVCFG_SERVCODE_LEN + 1u];
} AppDevCfgNet_t;

typedef union
{
    /* [DEVCFG-V64 2026-12-03] 48B -> 64B 확장.
     * 0..47 은 종전 48B 레이아웃과 **바이트 단위로 동일**하게 유지한다. 그래야 구 펌웨어가
     * 남긴 48B 슬롯을 그대로 읽어 새 구조체 앞부분에 복사하는 것만으로 마이그레이션이 된다.
     * 48..63 이 신규 영역이다. */
    /* [DEVCFG-NET 2026-12-03] 64B -> 128B. 앞 64B 는 종전 레이아웃 그대로 두고
     * 64..127 에 서버 주소/포트·계량기 baud·통신 임계값을 배치한다.
     * 슬롯 stride 는 1024/4 = 256B 이므로 128B payload 는 여유 있게 들어간다. */
    uint8_t raw[230];

    struct
    {
        struct
        {
            uint8_t  serialNo[6];      /* [0..5] 외부 삽입 일련번호 6자리(ASCII '0'~'9') */
            uint8_t  rsrpDbm;          /* [6]  QREP 시점 RSRP+128 (0xFF=없음) */
            uint8_t  rsrpDayKey;       /* [7]  저장 날짜 코드 하위 8bit */
        } app;                         /* 8B */

        struct
        {
            uint8_t  simMarker;        /* [8]  APP_SIM_GUARD_MARKER */
            uint8_t  simIccidLen;      /* [9]  ICCID 길이 */
            uint8_t  simIccid[20];     /* [10..29] ICCID ASCII */
        } simGuard;                    /* 22B */

        struct
        {
            uint8_t  resetEnable;      /* [30] NFC 원격 리셋 허용 — 단일 소스 */
            uint8_t  diagProfile;      /* [31] */
            uint8_t  resetTrackValid;  /* [32] */
            uint8_t  resetTrackReason; /* [33] */
            uint8_t  commMarker;       /* [34] 적응 통신 정책 캐시 유효 마커 */
            uint8_t  commStrongReport; /* [35] */
            uint8_t  commWeakReport;   /* [36] */
            uint8_t  commStrongTxMin;  /* [37] */
            uint8_t  commWeakTxMin;    /* [38] */
            uint8_t  commStrongMMin;   /* [39] */
            uint8_t  commWeakMMin;     /* [40] */
            uint8_t  commFlags;        /* [41] */
        } nfc;                         /* 12B */

        uint8_t meterKind;             /* [42] AppMeterKind_t (0=NORMAL, 1=SC1XXX),
                                        *      유효성은 ioFlags bit2(METER_KIND_VALID)로 판정 */
        uint8_t ioFlags;               /* [43] 사용자 IO 정책 비트필드 (APP_DEVCFG_IOFLAG_*) */
        int8_t  rsrpWeakDbm;           /* [44] 약전계 RSRP 임계값 (dBm, 기본 -110) */
        int8_t  rssiWeakDbm;           /* [45] 약전계 RSSI 임계값 (dBm, 기본 -100) */
        int8_t  rsrpExtremeWeakDbm;    /* [46] 극약전계 RSRP 임계값 (dBm, 기본 -120) */
        uint8_t commTuneMarker;        /* [47] APP_DEVCFG_COMMTUNE_MARKER */
        uint8_t cfgVersion;            /* [48] APP_DEVCFG_VERSION */
        /* [PLATFORM-CFG 2026-12-04] v6: 도메인 48->40 축약 + reserved 제거로
         * 플랫폼 등록 서버 자리를 확보했다(최장 기본 도메인 26자). */

        /* ===== [DEVCFG-NET 2026-12-03] 64..127 : 통신/서버 장치 설정 ===== */
        uint8_t serverDomain[APP_DEVCFG_DOMAIN_LEN];  /* [49..88]  서버 도메인 ASCII, 0x00 패딩 */
        uint8_t servicePortLe[2];      /* [89..90]  service UDP 포트 (LE) */
        uint8_t mgmtPortLe[2];         /* [91..92]  mgmt UDP 포트 (LE) */
        uint8_t qrepPortLe[2];         /* [93..94]  품질리포트 UDP 포트 (LE) */
        uint8_t platformPortLe[2];     /* [95..96]  플랫폼 등록 포트 (LE) */
        uint8_t meterBaudLe[4];        /* [97..100] 계량기 baud 강제값 (LE, 0=자동) */
        uint8_t recoverMarginDb;       /* [101] 약전계 복귀 여유 (dB) */
        int8_t  preAttachAbortRsrp;    /* [102] pre-attach 중단 RSRP (dBm) */
        int8_t  preAttachAbortRssi;    /* [103] pre-attach 중단 RSSI (dBm) */
        uint8_t netMarker;             /* [104] APP_DEVCFG_NET_MARKER */
 
        /* ===== [DEVCFG-QREP 2026-12-03] 128..175 : 품질리포트 전용 호스트 ===== */
        uint8_t qrepDomain[APP_DEVCFG_DOMAIN_LEN];      /* [105..144] */

        /* ===== [DEVCFG-MGMT 2026-12-03] 176..223 : 관제(mgmt) 전용 호스트 =====
         * 빈 문자열이면 서비스 도메인을 상속한다(관제/서비스가 같은 서버인 기본 구성).
         * 두 서버를 분리 운영할 때만 값을 채운다. -> 총 224B */
        uint8_t mgmtDomain[APP_DEVCFG_DOMAIN_LEN];    /* [145..184] */

        /* ===== [PLATFORM-CFG 2026-12-04] 185..224 : 플랫폼(LGU) 등록 서버 =====
         * AT+QLWSERVERIP=BS|LWM2M,<domain>,<port> 에 쓰는 값. -> 총 225B */
        uint8_t platformDomain[APP_DEVCFG_DOMAIN_LEN];  /* [185..224] */

        /* ===== [SNR-XWEAK 2026-12-04] 225 : 극약전계 SNR 임계값 =====
         * 기존 225B 레이아웃을 한 바이트도 건드리지 않고 뒤에 덧붙인다. -> 여기까지 226B */
        int8_t  snrExtremeWeakDb;      /* [225] SNR(dB) 이 값 이하면 극약전계 (기본 0) */

        /* ===== [SERVCODE-CFG 2026-12-15] 226..229 : LG U+ 플랫폼 서비스 코드 =====
         * AT+QLWEPNS=0,<code> 및 QLWMBSPS 첫 필드에 쓰는 4자. NUL 패딩 없이 4바이트 고정.
         * 영문 대문자/숫자만 허용(특수문자 불가). 4바이트가 모두 0x00 이면 미설정 ->
         * APP_BC95_PLATFORM_LGU_SERVCODE_STRING(ADJ1) 기본값을 쓴다. -> 총 230B */
        uint8_t servCode[APP_DEVCFG_SERVCODE_LEN];  /* [226..229] 서비스 코드 ASCII */
    };
} AppDeviceConfig_t;

/* 모든 멤버가 바이트 폭 정수이므로 패딩 없이 176B 여야 한다. */
typedef char AppDeviceConfig_t_size_check[(sizeof(AppDeviceConfig_t) == 230u) ? 1 : -1];

/* Bank1 low-level EEPROM I/O */
AppStatus_t App_StorageConfigEepromRead (uint32_t offset, void *p_data, uint32_t sizeBytes);
AppStatus_t App_StorageConfigEepromWrite(uint32_t offset, const void *p_data, uint32_t sizeBytes);

/* 공용 슬롯 헬퍼 (Options 모듈에서도 사용) */
typedef struct
{
    uint32_t regionOffset;
    uint32_t regionSize;
    uint8_t  slotCount;
    uint8_t  payloadSize;
    uint8_t  latestSlotIndex;
    uint16_t latestSeq;
    uint8_t  initialized;
    /* [CFG-MIGRATE 2026-12-16] 저장된 payloadSize 가 현재보다 작을 때(구 펌웨어가
     * 기록한 슬롯) 신규 꼬리 필드를 기본값으로 채우는 콜백. NULL 이면 0 으로 채운다.
     * 이 콜백이 없으면 신규 필드가 0 이 되어 임계값 0dBm 같은 위험한 값이 된다. */
    void   (*fillDefaults)(void *p_payload);
} AppConfigSlotRegion_t;

AppStatus_t App_ConfigSlotInit (AppConfigSlotRegion_t *p_region);
AppStatus_t App_ConfigSlotLoad (AppConfigSlotRegion_t *p_region, void *p_payload, uint8_t *p_found);
AppStatus_t App_ConfigSlotSave (AppConfigSlotRegion_t *p_region, const void *p_payload);
AppStatus_t App_ConfigSlotClear(AppConfigSlotRegion_t *p_region);

/* Device Config API */
void        App_DeviceConfigSetDefaults(AppDeviceConfig_t *p_config);
AppStatus_t App_DeviceConfigInit (void);
AppStatus_t App_DeviceConfigLoad (AppDeviceConfig_t *p_config);
AppStatus_t App_DeviceConfigSave (const AppDeviceConfig_t *p_config);
AppStatus_t App_DeviceConfigClear(void);

/* [METER-KIND 2026-12-03] 지원 계량기 종류 조회/저장.
 *   - 조회는 부팅 후 첫 호출에서 1회만 EEPROM 을 읽고 RAM 캐시를 재사용한다.
 *   - 미설정(0xFF/범위 밖)이나 읽기 실패는 기본값(NORMAL)으로 폴백한다. */
uint8_t     App_DeviceConfigGetMeterKind(void);
AppStatus_t App_DeviceConfigSetMeterKind(uint8_t kind);
const char *App_DeviceConfigMeterKindName(uint8_t kind);

/* [BUZZER-POLICY 2026-12-03] 부저 사용 on/off — EEPROM device config ioFlags bit0.
 *  조회는 첫 호출에서 1회만 EEPROM 을 읽고 RAM 캐시를 재사용한다.
 *  미설정/읽기 실패는 기본값(APP_BUZZER_ENABLE_DEFAULT)으로 폴백한다. */
uint8_t     App_DeviceConfigGetBuzzerEnabled(void);
AppStatus_t App_DeviceConfigSetBuzzerEnabled(uint8_t enable);

/* [DEVCFG-NET 2026-12-03] 서버 도메인/포트·계량기 baud 조회/저장.
 *  - 조회: 미설정이면 build_config 기본값을 채운다(항상 성공). RAM 캐시 사용.
 *  - 저장: 도메인은 1..47자 출력가능 ASCII, 포트 1..65535, baud 0 또는 300..115200. */
void        App_DeviceConfigGetNet(AppDevCfgNet_t *p_out);
AppStatus_t App_DeviceConfigSetNet(const AppDevCfgNet_t *p_in);
/* [SERVCODE-CFG 2026-12-15] 플랫폼 서비스 코드.
 *  - Valid(): 정확히 4자, 영문 대문자/숫자만. NULL/짧음/특수문자/소문자 = 무효.
 *  - GetServCode(): 항상 유효한 4자+NUL 을 돌려준다(미설정이면 기본값). */
uint8_t     App_DeviceConfigServCodeValid(const char *p_code);
const char *App_DeviceConfigGetServCode(void);
/* 개별 조회 편의 (내부에서 위 캐시를 재사용). */
const char *App_DeviceConfigGetServerDomain(void);
uint16_t    App_DeviceConfigGetServicePort(void);
uint16_t    App_DeviceConfigGetMgmtPort(void);
uint16_t    App_DeviceConfigGetQrepPort(void);
const char *App_DeviceConfigGetQrepDomain(void);

/* [DEVCFG-MGMT-INDEP 2026-12-03] 관제(mgmt) 서버 호스트 — 서비스 도메인과 **독립**.
 *  서비스 도메인을 바꿔도 관제 주소는 변하지 않는다. 기본값은 APP_DEFAULT_MGMT_DOMAIN. */
const char *App_DeviceConfigGetMgmtDomain(void);
/* [PLATFORM-CFG 2026-12-04] 플랫폼(LGU) 등록 서버/포트 — AT+QLWSERVERIP 에 쓰는 값. */
const char *App_DeviceConfigGetPlatformDomain(void);
uint16_t    App_DeviceConfigGetPlatformPort(void);
uint32_t    App_DeviceConfigGetMeterBaudOverride(void);

/* [COMM-THRESH 2026-12-03] 약전계 판정 임계값 조회/저장 (device config [44..46]).
 *  - 조회: 설정이 없거나 손상됐으면 build_config 기본값을 채워 돌려준다(항상 성공).
 *  - 저장: rsrpExtremeWeakDbm <= rsrpWeakDbm 을 강제한다(극약전계가 약전계보다 약해야 함).
 *  - 변경 후 App_CommSignalThresholdsReload() 를 호출해야 comm 모듈 캐시가 갱신된다. */
void        App_DeviceConfigGetCommThresholds(AppCommSignalThreshold_t *p_out);
/* [WEAK-REPORT 2026-12-04] 약전계 보고 주기(시간). 적응 알고리즘의 사다리 기준값.
 * 허용: 1/2/3/4/6/8/12/24. 미설정 시 APP_COMM_ADAPTIVE_WEAK_REPORT_HOURS(4). */
uint8_t     App_DeviceConfigGetWeakReportHours(void);
AppStatus_t App_DeviceConfigSetWeakReportHours(uint8_t hours);
AppStatus_t App_DeviceConfigSetCommThresholds(const AppCommSignalThreshold_t *p_in);

/* [SIM-GUARD] 유심(USIM/ICCID) 변경 감지 시 EEPROM 전체 초기화.
 * 부팅 시 ICCID 확보 직후 1회 호출. 반환값:
 *   APP_STATUS_OK               : 변화 없음(또는 최초 기준 기록만 수행)
 *   APP_STATUS_INIT_FAILED      : ICCID 미확보 - 아직 판단 불가(다음 부팅 재시도)
 *   APP_STATUS_NOT_INITIALIZED  : 유심이 바뀌어 EEPROM 을 초기화했다 */
AppStatus_t App_SimIdentityGuardCheck(void);
void        App_DeviceConfigInfo (void);
void App_DeviceConfigDump(const AppDeviceConfig_t *p_config);

/* [DEVCFG-DEVSERIAL20 2026-11-30] 단말 식별자 20자리 BCD 캐시.
 * ICCID(19~20자리) 같은 ASCII 숫자열을 20자리 BCD 10B 로 예약 저장한다.
 * 20자리 미만은 나머지 니블을 0xF 로 채운다. 변경이 없으면 EEPROM write 를 생략한다.
 * options.deviceSerialBcd(5B)는 서버 패킷 규격값(장치코드+USIM serial)이므로 별개다. */
AppStatus_t App_DeviceConfigSetSerialFromAscii(const char *p_asciiDigits);
AppStatus_t App_DeviceConfigGetSerialAscii(char *p_out, uint16_t outSize);
/* [SERIAL-GATE 2026-12-02] 일련번호 주입 완료 여부. 업체 이니셜 A/F 판정에 쓰인다. */
uint8_t App_DeviceConfigIsSerialInjected(void);

/* [DEVCFG-RSRP 2026-11-30] QREP 전송 시점의 RSRP 캐시(1일 1회 갱신).
 * 부팅 초반 MCLI 조회에서 모뎀 없이 "마지막 전송 시점의 무선품질"을 보여주기 위함. */
AppStatus_t App_DeviceConfigSetCachedRsrp(int16_t rsrpDbm, uint32_t dayKey);
AppStatus_t App_DeviceConfigGetCachedRsrp(int16_t *p_rsrpDbm, uint32_t *p_dayKey);

#ifdef __cplusplus
}
#endif

#endif /* APP_METER_STORAGE_H */
