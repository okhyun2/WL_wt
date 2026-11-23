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

static uint8_t ErtcBcdToBin(uint8_t bcd)
{
    return (uint8_t)(((bcd & 0xF0u) >> 4) * 10u + (bcd & 0x0Fu));
}

static uint8_t ErtcBinToBcd(uint8_t bin)
{
    return (uint8_t)(((bin / 10u) << 4) | (bin % 10u));
}

/* [[ERTC-TIME]] 시간 레지스터 00h..07h 연속 읽기. 03h(Functions)는 status/
 * period 비트를 포함 - 읽은 값은 폐기, 쓸 때는 0으로 기록. CBIT(03h bit7)=1이면
 * 1900년대로 판정해 미설정/POR 상태로 반환한다. */
AppStatus_t App_ErtcReadTime(AppDateTime_t *pDateTime)
{
    uint8_t regs[APP_ERTC_TIME_REGS];

    APP_RETURN_IF_FALSE(pDateTime != NULL, APP_STATUS_INVALID_PARAM);

    if (HAL_I2C_Mem_Read(APP_I2C_RTC_HANDLE, ERTC_I2C_ADDR_8BIT,
                         APP_ERTC_REG_TIME_SECONDS, I2C_MEMADD_SIZE_8BIT,
                         regs, APP_ERTC_TIME_REGS, ERTC_I2C_TIMEOUT_MS) != HAL_OK)
    {
        return APP_STATUS_UART_TIMEOUT;
    }

    if ((regs[3] & 0x80u) != 0u)
    {
        return APP_STATUS_NOT_INITIALIZED;         /* 1900s = 미설정 상태 */
    }

    pDateTime->second = ErtcBcdToBin((uint8_t)(regs[0] & 0x7Fu));
    pDateTime->minute = ErtcBcdToBin((uint8_t)(regs[1] & 0x7Fu));
    pDateTime->hour   = ErtcBcdToBin((uint8_t)(regs[2] & 0x3Fu));
    pDateTime->day    = ErtcBcdToBin((uint8_t)(regs[5] & 0x3Fu));
    pDateTime->month  = ErtcBcdToBin((uint8_t)(regs[6] & 0x1Fu));
    pDateTime->year   = (uint16_t)(2000u + ErtcBcdToBin(regs[7]));

    return APP_STATUS_OK;
}

AppStatus_t App_ErtcWriteTime(const AppDateTime_t *pDateTime)
{
    AppDateTime_t verify;
    uint8_t regs[APP_ERTC_TIME_REGS] = {0};

    APP_RETURN_IF_FALSE(pDateTime != NULL, APP_STATUS_INVALID_PARAM);

    regs[0] = ErtcBinToBcd((uint8_t)(pDateTime->second & 0x3Fu));
    regs[1] = ErtcBinToBcd((uint8_t)(pDateTime->minute & 0x3Fu));
    regs[2] = ErtcBinToBcd((uint8_t)(pDateTime->hour & 0x1Fu));
    regs[3] = 0x00u;                              /* Functions: status 비트 클리어 */
    regs[4] = 0x00u;                              /* 요일: 미사용 */
    regs[5] = ErtcBinToBcd((uint8_t)(pDateTime->day & 0x1Fu));
    regs[6] = ErtcBinToBcd((uint8_t)(pDateTime->month & 0x0Fu));
    regs[7] = ErtcBinToBcd((uint8_t)((pDateTime->year % 100u) & 0x7Fu));

    if (HAL_I2C_Mem_Write(APP_I2C_RTC_HANDLE, ERTC_I2C_ADDR_8BIT,
                          APP_ERTC_REG_TIME_SECONDS, I2C_MEMADD_SIZE_8BIT,
                          regs, APP_ERTC_TIME_REGS, ERTC_I2C_TIMEOUT_MS) != HAL_OK)
    {
        return APP_STATUS_UART_TIMEOUT;
    }

    /* read-back verify */
    if ((App_ErtcReadTime(&verify) != APP_STATUS_OK) ||
        (verify.year != pDateTime->year) || (verify.month != pDateTime->month) ||
        (verify.day != pDateTime->day)   || (verify.hour != pDateTime->hour) ||
        (verify.minute != pDateTime->minute) || (verify.second != pDateTime->second))
    {
        APP_LOGW("ERTC", "time write verify mismatch");
        return APP_STATUS_UART_TIMEOUT;
    }

    APP_LOGN("ERTC", "time set %04u-%02u-%02u %02u:%02u:%02u",
             (unsigned int)pDateTime->year, (unsigned int)pDateTime->month,
             (unsigned int)pDateTime->day, (unsigned int)pDateTime->hour,
             (unsigned int)pDateTime->minute, (unsigned int)pDateTime->second);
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

    /* EEPROM correction flow (sec 4.6.10): RAM edit already affects the active
     * zone; persist via EECMD=11h (password-protected parts will NACK the
     * command effect - reported as failure, LSE falls back to LSI). */
    if ((clkout2 & (ERTC_CLKOUT2_OS_MASK | ERTC_CLKOUT2_FD_MASK)) != 0u)
    {
        status = ErtcWriteReg(APP_ERTC_REG_EEPROM_CLKOUT2,
                              (uint8_t)(clkout2 & ~(ERTC_CLKOUT2_OS_MASK | ERTC_CLKOUT2_FD_MASK)));
        if (status != APP_STATUS_OK) { return status; }
    }
    if ((pmu & ERTC_PMU_NCLKE_MASK) != 0u)
    {
        status = ErtcWriteReg(APP_ERTC_REG_EEPROM_PMU,
                              (uint8_t)(pmu & (uint8_t)~ERTC_PMU_NCLKE_MASK));
        if (status != APP_STATUS_OK) { return status; }
    }
    status = ErtcWriteReg(APP_ERTC_REG_EECMD, ERTC_EECMD_UPDATE);
    if (status != APP_STATUS_OK) { return status; }

    APP_LOGN("ERTC", "CLKOUT corrected to 32.768kHz (EEPROM updated)");
    return APP_STATUS_OK;
}
