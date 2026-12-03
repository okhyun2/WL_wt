#ifndef APP_ERTC_H
#define APP_ERTC_H

#ifdef __cplusplus
extern "C" {
#endif

#include "app_error.h"
#include "app_clock.h"   /* AppDateTime_t */

/**
 * @file    app_ertc.h
 * @brief   RV-3032-C7 external RTC (eRTC) minimal driver: CLKOUT 32.768kHz verify.
 *
 *          V0.4 board routes RV-3032 CLKOUT into the STM32 LSE input
 *          (APP_CLOCK_LSE_BYPASS_ENABLE=TRUE). Per RV-3032 App-Manual Rev 1.3
 *          sec 4.4: after POR the 32.768kHz square wave is output on CLKOUT
 *          with delivery defaults (FD=00, OS=0 in EEPROM C3h, NCLKE=0 in C0h).
 *          This driver reads back those registers to confirm the default is
 *          intact; if a previous customization disabled it, NCLKE is corrected
 *          via the EEPROM update flow (PW -> EERD=1 -> RAM edit -> EECMD=11h).
 *
 *          On V0.3 boards (no RV-3032) probe NACKs and the caller silently
 *          skips, keeping the existing LSE-crystal/LSI fallback behavior.
 */

/** @brief RV-3032 7-bit I2C address (fixed, no ADDR pin on C7 package). */
#define APP_ERTC_I2C_ADDR_7BIT          (0x51u)

/** @brief RV-3032 register map (App-Manual Rev 1.3, section 3). */
#define APP_ERTC_REG_EEPROM_PMU         (0xC0u) /* NCLKE is bit7; 0 = CLKOUT enabled */
/* [MANUAL-VERIFIED 2026-12-03] 아래 주소는 RV-3032-C7 App-Manual Rev. 1.3
 * (May 2023) §3.18/§3.19/§3.20 Register Definitions 와 대조해 일치 확인.
 *   3Dh EEADDR / 3Eh EEDATA / 3Fh EECMD / C0h EEPROM PMU(NCLKE=bit7)
 *   C2h Clkout1(HFD[7:0]) / C3h Clkout2(OS=bit7, FD[1:0])
 * EECMD=11h 만 쓰는 경로에서는 EEADDR/EEDATA 가 필요 없다 — 11h 는 C0h~CAh
 * RAM 미러 전체를 EEPROM 에 기록하기 때문이다(§3.18 EECMD 설명).
 * 단, 11h/12h/21h/22h 실행 전에는 EERD=1(자동 리프레시 중지)과
 * EEbusy=0(이전 전송 완료) 이 선행되어야 한다. */
#define APP_ERTC_REG_EEPROM_CLKOUT1     (0xC2u) /* HFD[7:0], unused in XTAL mode */
#define APP_ERTC_REG_EEPROM_CLKOUT2     (0xC3u) /* OS(bit7)=0, HFD[12:8], FD[1:0]=00 -> 32.768kHz */
#define APP_ERTC_REG_EEADDR             (0x3Du) /* EEPROM address index */
#define APP_ERTC_REG_EEDATA             (0x3Eu) /* EEPROM data */
#define APP_ERTC_REG_EECMD              (0x3Fu)
#define APP_ERTC_REG_CONTROL1           (0x10u) /* EERD = bit2 (1 = auto refresh off) */
#define APP_ERTC_REG_TEMP_LSB           (0x0Eu) /* bit3 EEF, bit2 EEbusy, bit1 CLKF, bit0 BSF */

/* [[ERTC-TIME]] RV-3032-C7 clock/calendar registers (App-Manual Rev 1.3 sec 3.3/3.4):
 * 00h 100th Seconds(READ ONLY), 01h Seconds, 02h Minutes, 03h Hours,
 * 04h Weekday, 05h Date, 06h Month, 07h Year - all BCD.
 * Note: 00h은 읽기 전용(써도 무효)이고, century 비트는 없다(Year=00~99).
 * 쓰기는 Seconds(01h)부터 7바이트 - Seconds 쓰기가 내부 프리스케일러를
 * 리셋해 시간 카운터가 동기화된다(sec 4.5.1). */
#define APP_ERTC_REG_100TH_SECONDS     (0x00u) /* read only */
#define APP_ERTC_REG_TIME_SECONDS      (0x01u)
#define APP_ERTC_TIME_WRITE_REGS       (7u)    /* 01h..07h */
#define APP_ERTC_TIME_READ_REGS        (8u)    /* 00h..07h */
#define APP_ERTC_MIN_YEAR              (26u)   /* validity floor: 2000+YY >= 2026 */

/**
 * @brief Probe eRTC presence on the I2C bus (address-only access).
 *
 * @return APP_STATUS_OK when the device ACKs, non-OK otherwise (V0.3 board).
 */
AppStatus_t App_ErtcProbe(void);

/**
 * @brief Confirm CLKOUT outputs 32.768kHz (delivery default FD=00/OS=0/NCLKE=0).
 *
 *        Read-back of EEPROM PMU (C0h) and EEPROM Clkout 2 (C3h) RAM mirrors.
 *        If defaults were customized away (NCLKE=1 or FD!=00), attempts the
 *        persistent EEPROM correction flow; write-protected parts report
 *        failure and the LSE bypass will time out to the LSI fallback.
 *
 * @return APP_STATUS_OK when 32.768kHz output is confirmed.
 */
AppStatus_t App_ErtcEnsureClkout32k(void);

/**
 * @brief Read the eRTC time registers (00h..07h, BCD) into a datetime.
 * @param[out] pDateTime  Decoded calendar time (year = 2000+YY).
 * @return APP_STATUS_OK when the read and decode succeed.
 */
AppStatus_t App_ErtcReadTime(AppDateTime_t *pDateTime);

/**
 * @brief Write a datetime into the eRTC time registers (00h..07h, BCD).
 *
 *        One-shot seed from the network time sync path - the eRTC
 *        calendar then runs autonomously from its TCXO.
 *
 * @param[in] pDateTime  Calendar time to store (year%100 is stored).
 * @return APP_STATUS_OK when write + read-back verify succeed.
 */
AppStatus_t App_ErtcWriteTime(const AppDateTime_t *pDateTime);

/**
 * @brief Check whether the eRTC holds a plausible, running calendar time.
 *
 *        Reads the registers and validates ranges (month 1..12, day 1..31,
 *        hour 0..23, min/sec 0..59, year >= 2000+APP_ERTC_MIN_YEAR).
 *        A POR-fresh eRTC (2000-01-01) is rejected by the year floor.
 *
 * @return 1 when the eRTC time is usable, 0 otherwise.
 */
uint8_t App_ErtcIsTimeValid(void);

#ifdef __cplusplus
}
#endif

#endif /* APP_ERTC_H */
