#ifndef APP_METER_SERVER_FORMAT_H
#define APP_METER_SERVER_FORMAT_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

#include "app_error.h"
#include "app_meter_storage.h"
#include "app_build_config.h"   /* [SERIAL-BOUND] APP_DEVICE_SERIAL_LEN */

#define APP_METER_SERVER_FORMAT_HEADER_LORA              (0xA1u)
#define APP_METER_SERVER_FORMAT_HEADER_NBIOT             (0xA3u)
#define APP_METER_SERVER_FORMAT_COMMAND_PERIOD_REPORT    (0x70u)
#define APP_METER_SERVER_FORMAT_MAX_PACKET_SIZE          (128u)
#define APP_METER_SERVER_FORMAT_MAX_RECORDS_NBIOT        (24u)
#define APP_METER_SERVER_FORMAT_MAX_RECORDS_LORA         (12u)

typedef union
{
    uint8_t value;
    struct {
        uint8_t volt:6;
        uint8_t reserved:1;
        uint8_t alarm:1;
    }b;
}_unBattery;

//If APP_STORAGE_OPTION_SLOT_COUNT:4 -> Max 1KByte/4 = 256Byte
typedef struct
{
    uint8_t linkHeader;
    uint8_t command;
    uint8_t wirelessQuality[10];/* 무선품질 정보 (LoRa 2B / NB-IoT 10B) */
    uint8_t mobileIdBcd[16];    /* 이동통신 ID (NB-IoT만, 16B = IMEI 8(BCD) + IMSI 8(BCD)) */
    uint8_t deviceSerial[20];   /* 단말기번호 20자리 ASCII (예 26AW1000420621000123, 패딩 없음) */
    _unBattery terminalBattery; /*                  + 배터리(1(bit)) */
    uint8_t meteringPeriodHours;
    uint8_t reportingPeriodHours;
    uint8_t reportingSpreadHours;           /* 0: legacy/default spread, otherwise <= reportingPeriodHours */
    uint8_t offPeakMode;        /* [OFFPEAK-MODE 2026-12-04] 사용자 의도 (APP_OFFPEAK_MODE_*) */
    uint8_t offPeakOnly;        /* 실효값 — auto 면 알고리즘이, on/off 면 모드가 결정 */
    uint8_t offPeakStartHour;   /* 0~23 */
    uint8_t offPeakEndHour;     /* 0~23, exclusive */
} AppMeterServerFormatOptions_t;

/* [OFFPEAK-MODE 2026-12-04] offpeak_only 3택.
 *  AUTO : 적응 통신 알고리즘(App_CommParamRecompose)이 실효값을 정한다. 기본값.
 *  ON   : 사용자가 강제로 켠다. 비혼잡 창 밖이면 송신을 창 시작까지 미룬다.
 *  OFF  : 사용자가 강제로 끈다. 창과 무관하게 항상 송신한다. */
#define APP_OFFPEAK_MODE_AUTO   (0u)
#define APP_OFFPEAK_MODE_ON     (1u)
#define APP_OFFPEAK_MODE_OFF    (2u)

typedef struct
{
    uint16_t packetLength;
    uint8_t payloadLength;
    uint8_t recordCount;
    uint8_t checksum;
    uint8_t cleared;
} AppMeterServerFormatResult_t;

/* [[DEV-SERIAL20 2026-12-29]] 단말기번호 20자리 ASCII, 좌측 0 패딩 없음.
 *   앞 10자리 = 년도2 + 제조사1 + 모델1 + HW리비전1 + LOT5   (제조·이력, 서버 미전송)
 *   뒤 10자리 = 우편3 + 망·통신사1 + 일련번호6               (장치 식별, 서버 전송 5B BCD)
 *   예: 26AW1000420621000123
 * [SERIAL-BOUND 2026-12-03] 호출부는 APP_DEVICE_SERIAL_LEN(20) 바이트를 넘긴다. */
void App_MeterServerBuildDeviceSerial(uint8_t serialAscii[APP_DEVICE_SERIAL_LEN]);
/* [DEV-SERIAL20] 미주입 기본값 = 26AW000000 + 0000 + MCU UID 유도 6자리 */
void App_MeterServerSerialBuildDefault(uint8_t serialAscii[APP_DEVICE_SERIAL_LEN]);

/* [DEV-SERIAL20] 단말기번호 주입 상태 (뒤 10자리 기준) */
#define APP_DEVICE_SERIAL_STATE_PROVISIONED    (0u)  /* 우편 != 000, 통신사 1~7 */
#define APP_DEVICE_SERIAL_STATE_UNPROVISIONED  (1u)  /* 우편 000 그리고 통신사 0 */
#define APP_DEVICE_SERIAL_STATE_PARTIAL        (2u)  /* 우편/통신사 중 한쪽만 0 (부분 주입) */
#define APP_DEVICE_SERIAL_STATE_INVALID        (3u)  /* 형식 무효 또는 예약 코드(8·9) */
uint8_t     App_MeterServerSerialFormatValid(const uint8_t serialAscii[APP_DEVICE_SERIAL_LEN]);
uint8_t     App_MeterServerSerialProvisionState(const uint8_t serialAscii[APP_DEVICE_SERIAL_LEN]);
const char *App_MeterServerSerialProvisionName(uint8_t state);
/* 뒤 10자리(ASCII 숫자 10개) -> BCD 5바이트. 성공 APP_TRUE. */
uint8_t     App_MeterServerFormatEncodeSerialTailBcd(const uint8_t serialAscii[APP_DEVICE_SERIAL_LEN],
                                                      uint8_t p_bcd5[5]);
/* MCLI 주입/수정 — 옵션 슬롯에 1회 기록. 입력 검증 실패 시 APP_STATUS_INVALID_PARAM.
 *   SET dev_serial <20자리> : 20자리 전체 기록 (양산 주입)
 *   SET serial_no  <10자리> : 뒤 10자리만 교체 (앞 10자리 유지) */
AppStatus_t App_MeterServerOptionsSetDeviceSerial(const char *p_serial20);
AppStatus_t App_MeterServerOptionsSetSerialNo(const char *p_tail10);
 
void App_MeterServerOptionsSetDefaults(AppMeterServerFormatOptions_t *p_options);
/* [OFFPEAK-MODE] 모드 → "auto"/"on"/"off" */
const char *App_MeterServerOffPeakModeName(uint8_t mode);
uint8_t App_MeterServerOptionsIsPeriodSupported(uint8_t hours);
uint8_t App_MeterServerOptionsNormalizePeriod(uint8_t hours);
AppStatus_t App_MeterServerOptionsValidate(AppMeterServerFormatOptions_t *p_options);
AppStatus_t App_MeterServerFormatBuildFromStorage(const AppMeterServerFormatOptions_t *p_options,
                                                  uint8_t *p_packet,
                                                  uint16_t packetCapacity,
                                                  AppMeterServerFormatResult_t *p_result);
AppStatus_t App_MeterServerFormatBuildFromUnsentStorage(const AppMeterServerFormatOptions_t *p_options,
                                                        uint8_t *p_packet,
                                                        uint16_t packetCapacity,
                                                        AppMeterServerFormatResult_t *p_result);
AppStatus_t App_MeterServerFormatBuildFromRecord(const AppMeterServerFormatOptions_t *p_options,
                                                 const AppMeterStorageRecord_t *p_record,
                                                 uint8_t *p_packet,
                                                 uint16_t packetCapacity,
                                                 AppMeterServerFormatResult_t *p_result);
AppStatus_t App_MeterServerFormatBuildFromStorageAndClear(const AppMeterServerFormatOptions_t *p_options,
                                                          uint8_t *p_packet,
                                                          uint16_t packetCapacity,
                                                          AppMeterServerFormatResult_t *p_result);

/* ================================================================
 *  Options 영구 저장 (Bank1)
 * ================================================================ */
void        App_MeterServerOptionsInfo (void);
AppStatus_t App_MeterServerOptionsInit (void);
AppStatus_t App_MeterServerOptionsLoad (AppMeterServerFormatOptions_t *p_options);
AppStatus_t App_MeterServerOptionsSave (const AppMeterServerFormatOptions_t *p_options);
AppStatus_t App_MeterServerOptionsClear(void);
void App_MeterServerOptionsDump(const AppMeterServerFormatOptions_t *p_options);

/* ================================================================
 *  Options 필드 빌더 (RAM 상의 options 구조체를 항목별로 채움)
 * ================================================================ */
void App_MeterServerOptionsSetLink     (AppMeterServerFormatOptions_t *p_options,
                                        uint8_t linkHeader,
                                        uint8_t command);

void App_MeterServerOptionsSetWirelessQuality(AppMeterServerFormatOptions_t *p_options,
                                              const uint8_t *p_quality,
                                              uint8_t length);

void App_MeterServerOptionsSetMobileId (AppMeterServerFormatOptions_t *p_options,
                                        const uint8_t *p_imeiBcd8,
                                        const uint8_t *p_imsiBcd8);

void App_MeterServerOptionsSetDeviceInfo(AppMeterServerFormatOptions_t *p_options,
                                         const uint8_t *p_serialBcd5,
                                         uint8_t fwMajor,
                                         uint8_t fwMinor);

void App_MeterServerOptionsSetBattery  (AppMeterServerFormatOptions_t *p_options,
                                        uint8_t voltX10,
                                        uint8_t alarm);

void App_MeterServerOptionsSetPeriod   (AppMeterServerFormatOptions_t *p_options,
                                        uint8_t meteringHours,
                                        uint8_t reportingHours);
void App_MeterServerOptionsSetTxPeriods(AppMeterServerFormatOptions_t *p_options,
                                        uint8_t meteringHours,
                                        uint8_t reportingHours);   /* [MGMT-FIXED] mgmt 파라미터 제거 */
void App_MeterServerOptionsSetSpread(AppMeterServerFormatOptions_t *p_options,
                                     uint8_t spreadHours);
void App_MeterServerOptionsSetOffPeakOnly(AppMeterServerFormatOptions_t *p_options,
                                        uint8_t offPeakOnly,
                                        uint8_t offPeakStartHour,
                                        uint8_t offPeakEndHour);
uint32_t App_MeterServerOptionsGetReportingSpreadMs(const AppMeterServerFormatOptions_t *p_options);
uint32_t App_MeterServerOptionsGetAckTimeoutMs(const AppMeterServerFormatOptions_t *p_options);
uint32_t App_MeterServerOptionsGetAckPollMs(const AppMeterServerFormatOptions_t *p_options);

/* 채워진 options를 EEPROM에 저장 (변경된 경우에만 실제 write) */
AppStatus_t App_MeterServerOptionsUpdate(const AppMeterServerFormatOptions_t *p_options);

void App_ReservedEepromInfo(void);

#ifdef __cplusplus
}
#endif

#endif /* APP_METER_SERVER_FORMAT_H */
