#include "app_ertc.h"
#include "app_hw.h"
#include "app_build_config.h"
#include "app_log.h"
#include "app_clock.h"

/* [V0.4 eRTC] RV-3032-C7 CLKOUT verify/correct.
 * Source: RV-3032-C7 App-Manual Rev 1.3 (May 2023):
 *  - sec 4.4  : POR defaults FD=00, OS=0 (C3h), NCLKE=0 (C0h) -> 32.768kHz on CLKOUT
 *  - sec 3.20 : C0h EEPROM PMU (NCLKE=bit7), C3h EEPROM Clkout 2 (OS=bit7, FD=bits[1:0])
 *  - sec 4.6  : EEPROM edit = PW unlock -> EERD=1 -> RAM edit -> EECMD=11h -> EERD=0
 * Note: registers C0h..C3h are the RAM mirrors (active zone) and are read/written
 * directly at addresses C0h..C3h. */

#define ERTC_I2C_ADDR_8BIT              ((uint16_t)(APP_ERTC_I2C_ADDR_7BIT << 1))
#define ERTC_I2C_TIMEOUT_MS             (100u)

/* expected values for 32.768kHz XTAL output */
#define ERTC_PMU_NCLKE_MASK             (0x80u) /* bit7: 0 = normal clock output enabled */
#define ERTC_CLKOUT2_OS_MASK            (0x80u) /* bit7: 0 = XTAL mode */
#define ERTC_CLKOUT2_FD_MASK            (0x03u) /* bits[1:0]: 00 = 32.768kHz */
#define ERTC_EECMD_UPDATE               (0x11u)
#define ERTC_CTRL1_EERD_MASK            (0x04u) /* Control1(10h) bit2: 1 = auto refresh off */
#define ERTC_TEMPLSB_EEBUSY_MASK        (0x04u) /* TempLSB(0Eh) bit2: 1 = EEPROM transfer in progress */
#define ERTC_TEMPLSB_EEF_MASK           (0x08u) /* TempLSB(0Eh) bit3: 1 = EEPROM write failed */
#define ERTC_TEMPLSB_FLAGS_MASK         (0x0Fu) /* TEMP[3:0] 보존, 플래그 4bit만 clear */
#define ERTC_EEPROM_BUSY_TIMEOUT_MS     (100u)

static AppStatus_t ErtcReadReg(uint8_t reg, uint8_t *p_out)
{
    return (HAL_I2C_Mem_Read(APP_I2C_RTC_HANDLE, ERTC_I2C_ADDR_8BIT,
                             reg, I2C_MEMADD_SIZE_8BIT,
                             p_out, 1u, ERTC_I2C_TIMEOUT_MS) == HAL_OK)
           ? APP_STATUS_OK : APP_STATUS_UART_TIMEOUT;
}

static AppStatus_t ErtcWriteReg(uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = { reg, val };
    return (HAL_I2C_Master_Transmit(APP_I2C_RTC_HANDLE, ERTC_I2C_ADDR_8BIT,
                                    buf, 2u, ERTC_I2C_TIMEOUT_MS) == HAL_OK)
           ? APP_STATUS_OK : APP_STATUS_UART_TIMEOUT;
}

/* [EEPROM-FLOW 2026-12-03] App-Manual Rev.1.3 §3.18: EECMD(11h/12h/21h/22h) 실행 전
 *  EERD=1(자동 리프레시 중지) + EEbusy=0(이전 전송 완료) 이 선행되어야 한다.
 *  종전 코드는 이 두 조건 없이 11h 를 쏘았다. EERD=0 상태에서는 24시간 주기
 *  자동 리프레시가 RAM 미러를 EEPROM 값으로 되돌릴 수 있어, 보정이 유실되거나
 *  EEbusy 중 명령이 무시될 수 있다. */
static AppStatus_t ErtcEepromBusyWait(uint32_t timeoutMs)
{
    uint32_t start = HAL_GetTick();
    uint8_t  lsb   = 0u;

    do
    {
        if (ErtcReadReg(APP_ERTC_REG_TEMP_LSB, &lsb) != APP_STATUS_OK)
        {
            return APP_STATUS_UART_TIMEOUT;
        }
        if ((lsb & ERTC_TEMPLSB_EEBUSY_MASK) == 0u)
        {
            return APP_STATUS_OK;
        }
    } while ((HAL_GetTick() - start) < timeoutMs);

    APP_LOGW("ERTC", "EEPROM busy timeout (%lu ms)", (unsigned long)timeoutMs);
    return APP_STATUS_UART_TIMEOUT;
}

/* 자동 리프레시(EERD) 설정/해제. 실패해도 치명적이지 않으므로 호출부에서 로그만 남긴다. */
static AppStatus_t ErtcSetAutoRefresh(uint8_t enable)
{
    AppStatus_t status;
    uint8_t ctrl1 = 0u;

    status = ErtcReadReg(APP_ERTC_REG_CONTROL1, &ctrl1);
    if (status != APP_STATUS_OK) { return status; }

    if (enable != 0u) { ctrl1 = (uint8_t)(ctrl1 & (uint8_t)~ERTC_CTRL1_EERD_MASK); }
    else              { ctrl1 = (uint8_t)(ctrl1 | ERTC_CTRL1_EERD_MASK); }

    return ErtcWriteReg(APP_ERTC_REG_CONTROL1, ctrl1);
}

static uint8_t ErtcBcdToBin(uint8_t bcd)
{
    return (uint8_t)(((bcd & 0xF0u) >> 4) * 10u + (bcd & 0x0Fu));
}

static uint8_t ErtcBinToBcd(uint8_t bin)
{
    return (uint8_t)(((bin / 10u) << 4) | (bin % 10u));
}

/* [ERTC-MIDNIGHT 2026-12-17] 날짜 ±1일 (RV-3032 범위 2000~2099: 4의 배수 = 윤년) */
static void ErtcAddOneDay(uint16_t *p_y, uint8_t *p_m, uint8_t *p_d)
{
    static const uint8_t kDim[12] = { 31u,28u,31u,30u,31u,30u,31u,31u,30u,31u,30u,31u };
    uint8_t dim;

    if ((*p_m < 1u) || (*p_m > 12u)) { return; }
    dim = kDim[*p_m - 1u];
    if ((*p_m == 2u) && ((*p_y % 4u) == 0u)) { dim = 29u; }

    if (*p_d < dim) { (*p_d)++; return; }
    *p_d = 1u;
    if (*p_m < 12u) { (*p_m)++; }
    else            { *p_m = 1u; (*p_y)++; }
}

/* 날짜 -1일. rolled == -1 (00:00:00 기록 -> 23:59:59 되읽기) 대응.
 * 이 방향을 처리하지 않으면 같은 날 23:59:59 거짓 통과가 가능하다(1초 폭). */
static void ErtcSubOneDay(uint16_t *p_y, uint8_t *p_m, uint8_t *p_d)
{
    static const uint8_t kDim[12] = { 31u,28u,31u,30u,31u,30u,31u,31u,30u,31u,30u,31u };
    uint8_t dim;

    if ((*p_m < 1u) || (*p_m > 12u)) { return; }

    if (*p_d > 1u) { (*p_d)--; return; }
    if (*p_m > 1u) { (*p_m)--; }
    else           { *p_m = 12u; if (*p_y > 2000u) { (*p_y)--; } }

    dim = kDim[*p_m - 1u];
    if ((*p_m == 2u) && ((*p_y % 4u) == 0u)) { dim = 29u; }
    *p_d = dim;
}

/* [[ERTC-TIME]] 시간 레지스터 00h..07h 연속 읽기(00h=100th Seconds는 폐기).
 * 레지스터 블로킹(<950ms) 덕분에 읽는 동안 카운터가 멈추어 값이 일관된다(sec 4.5.2). */
AppStatus_t App_ErtcReadTime(AppDateTime_t *pDateTime)
{
    uint8_t regs[APP_ERTC_TIME_READ_REGS];

    APP_RETURN_IF_FALSE(pDateTime != NULL, APP_STATUS_INVALID_PARAM);

    if (HAL_I2C_Mem_Read(APP_I2C_RTC_HANDLE, ERTC_I2C_ADDR_8BIT,
                         APP_ERTC_REG_100TH_SECONDS, I2C_MEMADD_SIZE_8BIT,
                         regs, APP_ERTC_TIME_READ_REGS, ERTC_I2C_TIMEOUT_MS) != HAL_OK)
    {
        return APP_STATUS_UART_TIMEOUT;
    }

    pDateTime->second = ErtcBcdToBin((uint8_t)(regs[1] & 0x7Fu));
    pDateTime->minute = ErtcBcdToBin((uint8_t)(regs[2] & 0x7Fu));
    pDateTime->hour   = ErtcBcdToBin((uint8_t)(regs[3] & 0x3Fu));
    pDateTime->day    = ErtcBcdToBin((uint8_t)(regs[5] & 0x3Fu));
    pDateTime->month  = ErtcBcdToBin((uint8_t)(regs[6] & 0x1Fu));
    pDateTime->year   = (uint16_t)(2000u + ErtcBcdToBin(regs[7]));

    return APP_STATUS_OK;
}

/* [[ERTC-TIME]] 시간 레지스터 쓰기 - Seconds(01h)부터 7바이트(01h..07h).
 * 00h(100th Seconds)는 읽기 전용이므로 쓰기 대상에서 제외한다.
 * verify는 초 경과(읽기 검증 시점에 초가 흐른 것)를 ±2초 허용하고
 * 나머지 필드는 정확 일치를 요구한다. */
AppStatus_t App_ErtcWriteTime(const AppDateTime_t *pDateTime)
{
    AppDateTime_t verify;
    uint8_t regs[APP_ERTC_TIME_WRITE_REGS] = {0};
    int32_t expectSecOfDay, gotSecOfDay, diff;
    int8_t   dayShift = 0;      /* 0=그대로, +1/-1 = 자정 넘김 방향 */
    uint16_t expY;
    uint8_t  expM;
    uint8_t  expD;

    APP_RETURN_IF_FALSE(pDateTime != NULL, APP_STATUS_INVALID_PARAM);

    regs[0] = ErtcBinToBcd((uint8_t)(pDateTime->second & 0x7Fu));  /* 01h Seconds */
    regs[1] = ErtcBinToBcd((uint8_t)(pDateTime->minute & 0x7Fu));  /* 02h Minutes */
    regs[2] = ErtcBinToBcd((uint8_t)(pDateTime->hour & 0x3Fu));    /* 03h Hours */
    regs[3] = 0x00u;                                               /* 04h Weekday 미사용 */
    regs[4] = ErtcBinToBcd((uint8_t)(pDateTime->day & 0x3Fu));     /* 05h Date */
    regs[5] = ErtcBinToBcd((uint8_t)(pDateTime->month & 0x1Fu));   /* 06h Month */
    regs[6] = ErtcBinToBcd((uint8_t)(pDateTime->year % 100u));     /* 07h Year */

    if (HAL_I2C_Mem_Write(APP_I2C_RTC_HANDLE, ERTC_I2C_ADDR_8BIT,
                          APP_ERTC_REG_TIME_SECONDS, I2C_MEMADD_SIZE_8BIT,
                          regs, APP_ERTC_TIME_WRITE_REGS, ERTC_I2C_TIMEOUT_MS) != HAL_OK)
    {
        return APP_STATUS_UART_TIMEOUT;
    }

    /* read-back verify: 초 ±2초 허용(자정 캐리 포함), 나머지는 정확 일치 */
    if (App_ErtcReadTime(&verify) != APP_STATUS_OK)
    {
        return APP_STATUS_UART_TIMEOUT;
    }

    expectSecOfDay = (int32_t)pDateTime->hour * 3600 + (int32_t)pDateTime->minute * 60 + (int32_t)pDateTime->second;
    gotSecOfDay    = (int32_t)verify.hour   * 3600 + (int32_t)verify.minute   * 60 + (int32_t)verify.second;
    diff = gotSecOfDay - expectSecOfDay;

    /* [ERTC-MIDNIGHT 2026-12-17] 자정을 넘긴 방향까지 함께 기록한다.
     *  - diff < -43200 : set 23:59:5x -> read 00:00:0x  (날짜 +1)
     *  - diff >  43200 : set 00:00:0x -> read 23:59:5x  (날짜 -1)
     *  종전에는 시각만 보정하고 날짜는 정확 일치를 요구해 +1 방향이 실패했고,
     *  -1 방향은 날짜 비교가 우연히 맞아 "적용되지 않은 쓰기"가 통과했다.
     *  I2C 버스트 읽기는 레지스터 블로킹으로 시각/날짜가 같은 시점 값이므로
     *  (app_ertc.c App_ErtcReadTime 주석, RV-3032 sec 4.5.2) 방향 판정이 유효하다. */
    if (diff > 43200)  { diff -= 86400; dayShift = (int8_t)-1; }
    if (diff < -43200) { diff += 86400; dayShift = (int8_t)1;  }

    expY = pDateTime->year;
    expM = pDateTime->month;
    expD = pDateTime->day;
    if (dayShift > 0)      { ErtcAddOneDay(&expY, &expM, &expD); }
    else if (dayShift < 0) { ErtcSubOneDay(&expY, &expM, &expD); }

    if ((diff < -2) || (diff > 2) ||
        (verify.year != expY) || (verify.month != expM) ||
        (verify.day != expD))
    {
        APP_LOGW("ERTC", "time write verify mismatch: set=%04u-%02u-%02u %02u:%02u:%02u got=%04u-%02u-%02u %02u:%02u:%02u",
                 (unsigned int)pDateTime->year, (unsigned int)pDateTime->month,
                 (unsigned int)pDateTime->day, (unsigned int)pDateTime->hour,
                 (unsigned int)pDateTime->minute, (unsigned int)pDateTime->second,
                 (unsigned int)verify.year, (unsigned int)verify.month,
                 (unsigned int)verify.day, (unsigned int)verify.hour,
                 (unsigned int)verify.minute, (unsigned int)verify.second);
        return APP_STATUS_UART_TIMEOUT;
    }

    APP_LOGN("ERTC", "time set %04u-%02u-%02u %02u:%02u:%02u",
             (unsigned int)pDateTime->year, (unsigned int)pDateTime->month,
             (unsigned int)pDateTime->day, (unsigned int)pDateTime->hour,
             (unsigned int)pDateTime->minute, (unsigned int)pDateTime->second);

    /* 자정을 넘겨 검증한 경우에만 1줄. 평상시(dayShift=0) 비용 0. */
    if (dayShift != 0)
    {
        APP_LOGD("ERTC", "verify crossed midnight shift=%d expect=%04u-%02u-%02u got=%04u-%02u-%02u",
                 (int)dayShift,
                 (unsigned int)expY, (unsigned int)expM, (unsigned int)expD,
                 (unsigned int)verify.year, (unsigned int)verify.month, (unsigned int)verify.day);
    }
    return APP_STATUS_OK;
}

uint8_t App_ErtcIsTimeValid(void)
{
    AppDateTime_t dt;

    if ((App_ErtcReadTime(&dt) != APP_STATUS_OK) ||
        (dt.year < (2000u + APP_ERTC_MIN_YEAR)) || (dt.month < 1u) || (dt.month > 12u) ||
        (dt.day < 1u) || (dt.day > 31u) || (dt.hour > 23u) ||
        (dt.minute > 59u) || (dt.second > 59u))
    {
        return 0u;
    }

    return 1u;
}

AppStatus_t App_ErtcProbe(void)
{
    uint8_t reg = 0u;
    return ErtcReadReg(APP_ERTC_REG_EEPROM_CLKOUT2, &reg);
}

AppStatus_t App_ErtcEnsureClkout32k(void)
{
    AppStatus_t status;
    uint8_t pmu = 0u;
    uint8_t clkout2 = 0u;
    uint8_t eerdHeld = 0u;

    status = ErtcReadReg(APP_ERTC_REG_EEPROM_PMU, &pmu);
    if (status != APP_STATUS_OK) { return status; }
    status = ErtcReadReg(APP_ERTC_REG_EEPROM_CLKOUT2, &clkout2);
    if (status != APP_STATUS_OK) { return status; }

    if (((pmu & ERTC_PMU_NCLKE_MASK) == 0u) &&
        ((clkout2 & (ERTC_CLKOUT2_OS_MASK | ERTC_CLKOUT2_FD_MASK)) == 0u))
    {
        APP_LOGD("ERTC", "CLKOUT 32.768kHz default ok (PMU=0x%02X C3=0x%02X)", pmu, clkout2);
        return APP_STATUS_OK;
    }

    APP_LOGW("ERTC", "CLKOUT not 32.768kHz default (PMU=0x%02X C3=0x%02X) -> EEPROM correction", pmu, clkout2);

    /* 1) EEPROM 명령 준비: 자동 리프레시 중지 + 이전 전송 완료 대기 */
    status = ErtcSetAutoRefresh(0u);
    if (status == APP_STATUS_OK)
    {
        status = ErtcEepromBusyWait(ERTC_EEPROM_BUSY_TIMEOUT_MS);
    }
    if (status != APP_STATUS_OK)
    {
        APP_LOGW("ERTC", "EERD/busy prep failed (status=%d) -> RAM only, EEPROM skip", (int)status);
        eerdHeld = 0u;
    }
    else
    {
        eerdHeld = 1u;
        {
            uint8_t lsb = 0u;
            if (ErtcReadReg(APP_ERTC_REG_TEMP_LSB, &lsb) == APP_STATUS_OK)
            {
                if ((lsb & ERTC_TEMPLSB_EEF_MASK) != 0u)
                {
                    APP_LOGW("ERTC", "EEF already set (previous write failed), clearing");
                }
                (void)ErtcWriteReg(APP_ERTC_REG_TEMP_LSB, (uint8_t)(lsb & (uint8_t)~ERTC_TEMPLSB_FLAGS_MASK));
            }
        }
    }

    /* 2) RAM 미러 수정(활성 존 즉시 반영) */
    if ((clkout2 & (ERTC_CLKOUT2_OS_MASK | ERTC_CLKOUT2_FD_MASK)) != 0u)
    {
        status = ErtcWriteReg(APP_ERTC_REG_EEPROM_CLKOUT2,
                              (uint8_t)(clkout2 & ~(ERTC_CLKOUT2_OS_MASK | ERTC_CLKOUT2_FD_MASK)));
        if (status != APP_STATUS_OK) { return status; }
    }
    if ((pmu & ERTC_PMU_NCLKE_MASK) != 0u)
    {
        status = ErtcWriteReg(APP_ERTC_REG_EEPROM_PMU, (uint8_t)(pmu & (uint8_t)~ERTC_PMU_NCLKE_MASK));
        if (status != APP_STATUS_OK) { return status; }
    }

    if (eerdHeld == 0u)
    {
        APP_LOGN("ERTC", "CLKOUT fixed in RAM only (EEPROM not written)");
        return APP_STATUS_OK;
    }

    /* 3) EEPROM 커밋 후 완료 대기 + EEF 확인 */
    status = ErtcWriteReg(APP_ERTC_REG_EECMD, ERTC_EECMD_UPDATE);
    if (status != APP_STATUS_OK) { return status; }

    status = ErtcEepromBusyWait(ERTC_EEPROM_BUSY_TIMEOUT_MS);
    if (status == APP_STATUS_OK)
    {
        uint8_t lsb = 0u;
        if (ErtcReadReg(APP_ERTC_REG_TEMP_LSB, &lsb) != APP_STATUS_OK)
        {
            status = APP_STATUS_UART_TIMEOUT;
        }
        else if ((lsb & ERTC_TEMPLSB_EEF_MASK) != 0u)
        {
            APP_LOGW("ERTC", "EEF set after EECMD=11h -> EEPROM write failed");
            status = APP_STATUS_UART_TIMEOUT;
        }
        else
        {
            status = APP_STATUS_OK;
        }
    }
    (void)ErtcSetAutoRefresh(1u);

    if (status != APP_STATUS_OK) { return status; }
    APP_LOGN("ERTC", "CLKOUT corrected to 32.768kHz (EEPROM updated)");
    return APP_STATUS_OK;
}
