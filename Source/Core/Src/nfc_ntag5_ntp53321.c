/**
 * @file    nfc_ntag5_ntp53321.c
 * @brief   NTP53321 Driver  [v3.0.0]
 *
 * Changes from v2.2:
 *  - [FIX] Session register 주소 전면 수정
 *    * 0x10A0 = STATUS_REG  (이전 코드에서 CONFIG로 잘못 사용됨)
 *    * 0x10A1 = CONFIG_REG  (CONFIG_0/1/2_REG 포함)
 *    * ED_CONF / WDT / I2C_SLAVE_CONFIG → 구성 메모리 0x103D/0x103C/0x103E
 *  - [NEW] NFC_NTP53321_WriteSessionReg / ReadSessionReg 구현
 *    * I2C WRITE REGISTER 패킷: [BL_AD1][BL_AD0][REGA][MASK][REGDAT]
 *    * HAL_I2C_Master_Transmit 직접 사용 (Mem_Write 사용 불가)
 *  - [FIX] SetEDMode: STATUS_REG → 구성 메모리(0x103D) + CONFIG_REG(0x10A1)
 *  - [FIX] EnableSRAMMirror: 구성 메모리(0x1037) CONFIG_REG(0x10A1) 분리
 *  - [FIX] NFC_CC_VERSION 0x40 → 0x10 (NDEF Mapping v1.0)
 */

#include "nfc_ntag5_ntp53321.h"
#include <stdio.h>
#include "app_log.h"
#include "app_build_config.h"

/* ============================================================
 * Private prototypes
 * ============================================================ */
static NFC_Result_t nfc_i2c_mem_write(NFC_NTP53321_Handle_t *h,
                                       uint16_t block_addr,
                                       const uint8_t *data, uint16_t len);
static NFC_Result_t nfc_i2c_mem_read(NFC_NTP53321_Handle_t *h,
                                      uint16_t block_addr,
                                      uint8_t *data, uint16_t len);
static NFC_Result_t nfc_i2c_reg_write(NFC_NTP53321_Handle_t *h,
                                       uint16_t block_addr,
                                       uint8_t  reg_offset,
                                       uint8_t  mask,
                                       uint8_t  value);
static NFC_Result_t nfc_i2c_reg_read(NFC_NTP53321_Handle_t *h,
                                      uint16_t block_addr,
                                      uint8_t  reg_offset,
                                      uint8_t  *out_value);

/* ============================================================
 * Init / DeInit / Reset
 * ============================================================ */
NFC_Result_t NFC_NTP53321_Init(NFC_NTP53321_Handle_t *hntag, I2C_HandleTypeDef *hi2c)
{
    NFC_Result_t ret;
    uint8_t      reg_block[4] = {0};

    if (hntag == NULL || hi2c == NULL)
        return NFC_RESULT_ERROR_INVALID_PARAM;

    memset(hntag, 0, sizeof(NFC_NTP53321_Handle_t));
    hntag->hi2c  = hi2c;
    hntag->state = NFC_STATE_UNINITIALIZED;

    /* CC Block 읽기로 I2C 링크 확인 */
#if 0 // debug TODO delete
    NFC_NTP53321_ConfigureCC(hntag);
#endif
    ret = nfc_i2c_mem_read(hntag,
                           NFC_BLOCK_TO_I2C_ADDR(NFC_CC_BLOCK_ADDR),
                           reg_block, 4U);
    if (ret != NFC_RESULT_OK)
    {
        APP_LOGE("NFC", "init i2c rd fail ret=%d", ret);
        hntag->state = NFC_STATE_ERROR;
        return ret;
    }

    APP_LOGI("NFC", "CC %02X %02X %02X %02X",
             reg_block[0], reg_block[1], reg_block[2], reg_block[3]);

    if (reg_block[0] != NFC_CC_MAGIC_BYTE) {
        APP_LOGE("NFC", "CC magic fail 0x%02X exp=0x%02X",
                 reg_block[0], NFC_CC_MAGIC_BYTE);
        hntag->state = NFC_STATE_ERROR;
        return NFC_RESULT_ERROR;
    }

    reg_block[0] = (uint8_t)NFC_SRAM_UCMD_IND_BLOCK&0xFF;
    reg_block[1] = 0;
    reg_block[2] = 0;
    reg_block[3] = 0;
    ret = nfc_i2c_mem_write(hntag,
                            NFC_BLOCK_TO_I2C_ADDR(NFC_CFG_SYNC_DATA_BLOCK_ADDR),
                            reg_block, 4U);
    if (ret == NFC_RESULT_OK)
    {
        APP_LOGI("NFC", "cfg sync-data blk");
    }

    ret = nfc_i2c_mem_read(hntag,
                           NFC_BLOCK_TO_I2C_ADDR(NFC_CFG_SYNC_DATA_BLOCK_ADDR),
                           reg_block, 4U);
    if (ret != NFC_RESULT_OK)
    {
        APP_LOGE("NFC", "Init: I2C read FAILED (ret=%d)", ret);
        hntag->state = NFC_STATE_ERROR;
        return ret;
    }

    APP_LOGI("NFC", "sync blk %02X %02X %02X %02X",
             reg_block[0], reg_block[1], reg_block[2], reg_block[3]);

    /* STATUS 레지스터 읽기 (0x10A0) — VCC/NFC 부트 확인 */
    {
        uint8_t status0 = 0U;
        uint8_t status1 = 0U;

        ret = nfc_i2c_reg_read(hntag, NFC_SESSION_STATUS_ADDR, 0U, &status0);
        if (ret == NFC_RESULT_OK) {
            nfc_i2c_reg_read(hntag, NFC_SESSION_STATUS_ADDR, 1U, &status1);
            APP_LOGI("NFC", "S0=0x%02X S1=0x%02X", status0, status1);
            APP_LOGI("NFC", " VCC=%d FLD=%d VB=%d NB=%d",
                     (status0 & NFC_STATUS0_VCC_SUPPLY_OK) ? 1 : 0,
                     (status0 & NFC_STATUS0_NFC_FIELD_OK)  ? 1 : 0,
                     (status1 & NFC_STATUS1_VCC_BOOT_OK)   ? 1 : 0,
                     (status1 & NFC_STATUS1_NFC_BOOT_OK)   ? 1 : 0);
        }
    }

    /* Enable SRAM */
    ret = nfc_i2c_mem_read(hntag,
                           NFC_BLOCK_TO_I2C_ADDR(NFC_CFG_CONFIG_ADDR),
                           reg_block, 4U);
    if (ret != NFC_RESULT_OK)
    {
        APP_LOGE("NFC", "Init: I2C read FAILED (ret=%d)", ret);
        hntag->state = NFC_STATE_ERROR;
        return ret;
    }
    else
    {
        APP_LOGI("NFC", "Get Config Block: %02X %02X %02X %02X",
                 reg_block[0], reg_block[1], reg_block[2], reg_block[3]);

        /* [CFG-SRAM-IDEM 2026-12-15] 0x1037 도 구성 EEPROM 이다. SRAM_EN 비트가 이미
         * 서 있으면(정상 보드 실측: "Get Config Block: 08 02 FF 00" -> cfg1 bit1 = 1)
         * 다시 쓰지 않는다. ED_CONF(0x103D) 와 같은 이유다 — 불필요한 EEPROM 쓰기가
         * 그 자체로 쓰기 실패 확률을 만든다. 0178 의 SetEDMode 쓰기 생략과 짝을 이뤄
         * 부팅당 구성 EEPROM 쓰기를 2회(0x1037 + 0x103D) -> 0회로 줄인다.
         * 비트가 서 있지 않은 보드(신품/소거 후)에서는 종전과 동일하게 기록한다. */
        if ((reg_block[1] & NFC_CONFIG1_SRAM_ENABLED) != 0u)
        {
            APP_LOGI("NFC", "SRAM already on (cfg1=0x%02X) -> skip write",
                     (unsigned int)reg_block[1]);
        }
        else
        {
            reg_block[1] |= NFC_CONFIG1_SRAM_ENABLED;
            ret = nfc_i2c_mem_write(hntag,
                                    NFC_BLOCK_TO_I2C_ADDR(NFC_CFG_CONFIG_ADDR),
                                    reg_block, 4U);
            if (ret == NFC_RESULT_OK)
            {
                APP_LOGI("NFC", "SRAM on");
            }
        }
    }

    /* ED 모드 설정 (구성 메모리 0x103D의 ED_CONF 바이트 사용) */
    ret = NFC_NTP53321_SetEDMode(hntag, NFC_ED_MODE_FIELD_DETECT);
    if (ret != NFC_RESULT_OK)
    {
        APP_LOGE("NFC", "SetEDMode fail ret=%d", ret);
        hntag->state = NFC_STATE_ERROR;
        return ret;
    }

    hntag->state = NFC_STATE_IDLE;
    APP_LOGI("NFC", "NTP53321 init ok");
    return NFC_RESULT_OK;
}

NFC_Result_t NFC_NTP53321_DeInit(NFC_NTP53321_Handle_t *hntag)
{
    if (hntag == NULL) return NFC_RESULT_ERROR_INVALID_PARAM;
    HAL_GPIO_DeInit(NFC_ED_GPIO_Port, NFC_ED_Pin);
    EXTI->PR = NFC_ED_Pin;   /* 잔여 pending 제거 (write-1-to-clear) */
    hntag->state = NFC_STATE_UNINITIALIZED;
    APP_LOGI("NFC", "deinit");
    return NFC_RESULT_OK;
}

NFC_Result_t NFC_NTP53321_Reset(NFC_NTP53321_Handle_t *hntag)
{
    if (hntag == NULL) return NFC_RESULT_ERROR_INVALID_PARAM;
    NFC_NTP53321_DeInit(hntag);
    HAL_Delay(10U);
    return NFC_NTP53321_Init(hntag, hntag->hi2c);
}

/* ============================================================
 * Configuration
 * ============================================================ */

/**
 * @brief ED 모드 설정
 *
 * ED_CONF는 구성 메모리 0x103D(NFC_CFG_EH_ED_CONFIG_ADDR)의 Byte2에 위치합니다.
 * → WRITE MEMORY (nfc_i2c_mem_write) 사용: 4바이트 블록 전체를 읽은 후 Byte2만 수정.
 *
 * CONFIG_REG(0x10A1)는 세션 레지스터이며 POR 시 CONFIG(0x1037)에서 복사됩니다.
 * ED 기능 활성화는 ED_CONF 필드(0x103D Byte2)로 제어합니다.
 */
/* [ED-CONF-VERIFY 2026-12-15] 로그용 이름. 종전에는 SetEDMode 안의 삼항 연산자로만
 * 존재했는데, 아래 검증 경로(이미 설정됨/검증 성공)에서도 같은 이름이 필요해 분리했다. */
static const char *nfc_ed_mode_name(NFC_EDMode_t mode)
{
    switch (mode)
    {
        case NFC_ED_MODE_DISABLED:     return "Disabled";
        case NFC_ED_MODE_FIELD_DETECT: return "Field Detect";
        case NFC_ED_MODE_DATA_READY:   return "NFC->I2C PT";
        case NFC_ED_MODE_INTERRUPT:    return "SW Interrupt";
        default:                       return "Unknown";
    }
}

NFC_Result_t NFC_NTP53321_SetEDMode(NFC_NTP53321_Handle_t *hntag, NFC_EDMode_t mode)
{
    uint8_t      blk[4] = {0};
    uint8_t      want;
    uint8_t      attempt;
    NFC_Result_t ret;

    if (hntag == NULL) return NFC_RESULT_ERROR_INVALID_PARAM;

    want = (uint8_t)((uint8_t)mode & 0x0FU);

    /* [ED-CONF-VERIFY 2026-12-15] ED_CONF 는 구성 EEPROM 이라 런타임에 깨지면 스스로
     * 복구되지 않고, 이 함수는 부팅 시 Init() 에서 한 번만 불린다. 종전 코드는
     *   (a) 이미 목표값이어도 매 부팅 4바이트를 무조건 read-modify-write 로 재기록했고
     *       (Byte0 EH_CONF 까지 함께 되쓴다)
     *   (b) 쓰기 후 되읽지 않아 EEPROM 반영이 실패해도 "ED=0x01 (Field Detect)" 를
     *       정상처럼 찍었다.
     * 그 결과 칩이 field detect 를 하지 않는 상태(ED 핀 HIGH 고정, 폰을 대도 무반응)로
     * 업타임 내내 살아남고, 다음 NRST 의 재기록으로만 복구되는 증상이 있었다
     * (실측 2026-12-15: NRST 로는 칩 전원이 끊기지 않으므로 복구 원인은 이 I2C 재기록).
     * 아래는 ① 일치 시 쓰기 생략 ② 쓰기 후 readback 검증 ③ 불일치 시 1회 재시도. */
    for (attempt = 0U; attempt < 2U; attempt++)
    {
        /* 0x103D 블록 읽기 (Byte0=EH_CONF, Byte1=RFU, Byte2=ED_CONF, Byte3=RFU) */
        ret = nfc_i2c_mem_read(hntag,
                               NFC_BLOCK_TO_I2C_ADDR(NFC_CFG_EH_ED_CONFIG_ADDR),
                               blk, 4U);
        if (ret != NFC_RESULT_OK) return ret;

        /* 이미 목표값이면 EEPROM 을 건드리지 않는다(불필요한 쓰기가 실패 확률을 만든다). */
        if ((blk[2] & 0x0FU) == want)
        {
            hntag->ed_mode = mode;
            APP_LOGI("NFC", "ED=0x%02X (%s) already set EH=0x%02X",
                     (unsigned int)want, nfc_ed_mode_name(mode), (unsigned int)blk[0]);
            return NFC_RESULT_OK;
        }

        /* Byte2 = ED_CONF 필드 수정 (하위 4비트만 사용, 상위 4비트는 RFU=0) */
        blk[2] = (uint8_t)((blk[2] & 0xF0U) | want);

        ret = nfc_i2c_mem_write(hntag,
                                NFC_BLOCK_TO_I2C_ADDR(NFC_CFG_EH_ED_CONFIG_ADDR),
                                blk, 4U);
        if (ret != NFC_RESULT_OK)
        {
            APP_LOGE("NFC", "ED_CONF write fail ret=%d try=%u",
                     (int)ret, (unsigned int)(attempt + 1U));
            return ret;
        }

        /* 되읽기 검증: HAL OK 는 버스 전송 성공일 뿐 EEPROM 반영 보장이 아니다. */
        {
            uint8_t chk[4] = {0};

            ret = nfc_i2c_mem_read(hntag,
                                   NFC_BLOCK_TO_I2C_ADDR(NFC_CFG_EH_ED_CONFIG_ADDR),
                                   chk, 4U);
            if (ret != NFC_RESULT_OK)
            {
                APP_LOGE("NFC", "ED_CONF verify read fail ret=%d", (int)ret);
                return ret;
            }

            if ((chk[2] & 0x0FU) == want)
            {
                hntag->ed_mode = mode;
                APP_LOGI("NFC", "ED=0x%02X (%s) verified EH=0x%02X",
                         (unsigned int)want, nfc_ed_mode_name(mode), (unsigned int)chk[0]);
                return NFC_RESULT_OK;
            }

            APP_LOGE("NFC", "ED_CONF mismatch rd=0x%02X want=0x%02X try=%u",
                     (unsigned int)(chk[2] & 0x0FU), (unsigned int)want,
                     (unsigned int)(attempt + 1U));
        }
    }

    /* 여기까지 왔다면 EEPROM 이 요청값을 받아들이지 않는다는 뜻이다.
     * 조용히 성공으로 넘기면 field detect 없는 칩이 정상으로 보이므로 ERROR 로 남긴다. */
    hntag->state = NFC_STATE_ERROR;
    return NFC_RESULT_ERROR;
}

/**
 * @brief CC Block 초기화 (User EEPROM block 0)
 *
 * CC Block은 User EEPROM(0x0000)에 위치하며 WRITE MEMORY로 접근합니다.
 */
NFC_Result_t NFC_NTP53321_ConfigureCC(NFC_NTP53321_Handle_t *hntag)
{
    uint8_t cc[4] = {
        NFC_CC_MAGIC_BYTE,   /* 0xE1 */
        NFC_CC_VERSION,      /* 0x40 (NDEF Mapping v1.0) */
        NFC_CC_SIZE,         /* 0x80 (0x40×8 = 512 bytes) */
        NFC_CC_ACCESS        /* 0x09 (Read/Write) */
    };
    NFC_Result_t ret;

    if (hntag == NULL) return NFC_RESULT_ERROR_INVALID_PARAM;

    ret = nfc_i2c_mem_write(hntag,
                            NFC_BLOCK_TO_I2C_ADDR(NFC_CC_BLOCK_ADDR),
                            cc, 4U);
    if (ret == NFC_RESULT_OK)
        APP_LOGI("NFC", "set CC %02X %02X %02X %02X",
                 cc[0], cc[1], cc[2], cc[3]);
    return ret;
}

/**
 * @brief SRAM Mirror 활성화/비활성화
 *
 * ARBITER_MODE는 CONFIG_REG(세션, 0x10A1 Byte1)의 bit[3:2]로 즉시 제어합니다.
 * → WRITE REGISTER 사용 (nfc_i2c_reg_write)
 *   block=0x10A1, reg_offset=1(Byte1=CONFIG_1_REG),
 *   mask=0x0C(bit3:2), value=0x04(mirror) 또는 0x00(normal)
 */
NFC_Result_t NFC_NTP53321_EnableSRAMMirror(NFC_NTP53321_Handle_t *hntag, bool enable)
{
    NFC_Result_t ret;
    uint8_t      value;
    uint8_t      status0 = 0U;
    uint8_t      status1 = 0U;
    uint8_t      cfg1 = 0U;
    uint8_t      arbiter = 0U;

    if ((hntag == NULL) || (hntag->hi2c == NULL))
    {
        return NFC_RESULT_ERROR_INVALID_PARAM;
    }

    value = enable ? NFC_CONFIG1_ARBITER_SRAM_MIRROR : NFC_CONFIG1_ARBITER_NORMAL;

    if (enable)
    {
        ret = NFC_NTP53321_ReadSessionReg(hntag, NFC_SESSION_STATUS_ADDR, 0U, &status0);
        if (ret != NFC_RESULT_OK)
        {
            return ret;
        }

        ret = NFC_NTP53321_ReadSessionReg(hntag, NFC_SESSION_STATUS_ADDR, 1U, &status1);
        if (ret != NFC_RESULT_OK)
        {
            return ret;
        }

        if ((status1 & NFC_STATUS1_I2C_IF_LOCKED) != 0u)
        {
            APP_LOGD("NFC", "I2C_IF_LOCKED");
            return NFC_RESULT_ERROR_BUSY;
        }

        if (((status0 & NFC_STATUS0_VCC_SUPPLY_OK) == 0u) ||
            ((status0 & NFC_STATUS0_NFC_FIELD_OK) == 0u) ||
            ((status1 & NFC_STATUS1_VCC_BOOT_OK) == 0u) ||
            ((status1 & NFC_STATUS1_NFC_BOOT_OK) == 0u))
        {
            return NFC_RESULT_ERROR_BUSY;
        }
    }

    ret = nfc_i2c_reg_write(hntag,
                            NFC_SESSION_CONFIG_REG_ADDR,
                            1U,
                            NFC_CONFIG1_ARBITER_MODE_MASK,
                            value);
    if (ret != NFC_RESULT_OK)
    {
        return ret;
    }

    ret = NFC_NTP53321_ReadSessionReg(hntag,
                                      NFC_SESSION_CONFIG_REG_ADDR,
                                      1U,
                                      &cfg1);
    if (ret != NFC_RESULT_OK)
    {
        return ret;
    }

    arbiter = (uint8_t)(cfg1 & NFC_CONFIG1_ARBITER_MODE_MASK);
    if ((arbiter != (value & NFC_CONFIG1_ARBITER_MODE_MASK)) || (enable && ((cfg1 & NFC_CONFIG1_SRAM_ENABLED) == 0u)))
    {
        APP_LOGE("NFC", "SRAM_EN");
        return NFC_RESULT_ERROR_BUSY;
    }

    APP_LOGI("NFC", "SRAM %s cfg1=0x%02X", enable ? "ON" : "OFF", (unsigned int)cfg1);
    return NFC_RESULT_OK;
}

/* ============================================================
 * Memory Access  (WRITE MEMORY / READ MEMORY)
 * ============================================================ */
#define NFC_SRAM_READY_POLL_MAX      10U
#define NFC_SRAM_READY_POLL_DELAY_MS 30U

/**
 * @brief SRAM READ 직전 SRAM_DATA_READY(STATUS0_REG bit5) 확인
 *
 * 리더(NFC)가 SRAM에 데이터를 실제로 썼는지 확인 후 READ를 진행하기 위함.
 * ARBITER_MODE = SRAM_MIRROR 상태에서만 유효하게 동작.
 */
#if 0 //optimize for del
static bool nfc_wait_sram_data_ready(NFC_NTP53321_Handle_t *h)
{
    NFC_Result_t ret;
    uint8_t      status0 = 0U;

    for (uint8_t i = 0U; i < NFC_SRAM_READY_POLL_MAX; i++) {
        ret = nfc_i2c_reg_read(h, NFC_SESSION_STATUS_ADDR, 0U, &status0);
        if (ret != NFC_RESULT_OK) {
            APP_LOGW("NFC", "SRAM ready rd fail ret=%d", ret);
            return false;
        }
        if ((status0 & NFC_STATUS0_SRAM_DATA_READY) != 0U) {
            return true;
        }
        HAL_Delay(NFC_SRAM_READY_POLL_DELAY_MS);
    }
    APP_LOGW("NFC", "SRAM ready TO s0=0x%02X", status0);
    return false;
}
#endif

NFC_Result_t NFC_NTP53321_ReadBlock(NFC_NTP53321_Handle_t *hntag,
                                     uint16_t block_addr, uint8_t *data)
{
    if (hntag == NULL || data == NULL)
        return NFC_RESULT_ERROR_INVALID_PARAM;

    return nfc_i2c_mem_read(hntag,
                            NFC_BLOCK_TO_I2C_ADDR(block_addr),
                            data, NFC_EEPROM_BLOCK_SIZE);
}

NFC_Result_t NFC_NTP53321_WriteBlock(NFC_NTP53321_Handle_t *hntag,
                                      uint16_t block_addr, const uint8_t *data)
{
    if (hntag == NULL || data == NULL)
        return NFC_RESULT_ERROR_INVALID_PARAM;
    return nfc_i2c_mem_write(hntag,
                             NFC_BLOCK_TO_I2C_ADDR(block_addr),
                             data, NFC_EEPROM_BLOCK_SIZE);
}

NFC_Result_t NFC_NTP53321_ReadMultiBlock(NFC_NTP53321_Handle_t *hntag,
                                          uint16_t block_addr,
                                          uint8_t *data, uint16_t num_blocks)
{
    NFC_Result_t ret;
    uint16_t     last_block;
    uint16_t     i;
    bool         is_eeprom;
    bool         is_sram;

    if (hntag == NULL || data == NULL || num_blocks == 0U)
        return NFC_RESULT_ERROR_INVALID_PARAM;

    last_block = (uint16_t)(block_addr + num_blocks - 1U);
    is_eeprom = ((block_addr >= NFC_EEPROM_BASE_ADDR) && (last_block <= NFC_EEPROM_END_ADDR));
    is_sram = ((block_addr >= NFC_SRAM_BASE_ADDR) && (last_block <= NFC_SRAM_END_ADDR));
    if ((!is_eeprom) && (!is_sram))
    {
        APP_LOGE("NFC", "RMB bad range blk=0x%04X n=%u",
                 (unsigned int)block_addr,
                 (unsigned int)num_blocks);
        return NFC_RESULT_ERROR_INVALID_PARAM;
    }

    /* Multi -> Single */
    for (i = 0U; i < num_blocks; i++)
    {
        ret = NFC_NTP53321_ReadBlock(hntag,
                                      (uint16_t)(block_addr + i),
                                      &data[i * NFC_EEPROM_BLOCK_SIZE]);
        if (ret != NFC_RESULT_OK)
        {
            APP_LOGE("NFC", "RMB fb fail blk=0x%04X idx=%u ret=%d",
                     (unsigned int)(block_addr + i),
                     (unsigned int)i,
                     (int)ret);
            return ret;
        }

        if (is_eeprom)
            HAL_Delay(2U);
    }

    return NFC_RESULT_OK;

}

NFC_Result_t NFC_NTP53321_WriteMultiBlock(NFC_NTP53321_Handle_t *hntag,
                                           uint16_t block_addr,
                                           const uint8_t *data, uint16_t num_blocks)
{
    NFC_Result_t ret;
    uint16_t     last_block;
    uint16_t     i;
    bool         is_eeprom;
    bool         is_sram;

    if (hntag == NULL || data == NULL || num_blocks == 0U)
        return NFC_RESULT_ERROR_INVALID_PARAM;

    last_block = (uint16_t)(block_addr + num_blocks - 1U);
    is_eeprom = ((block_addr >= NFC_EEPROM_BASE_ADDR) && (last_block <= NFC_EEPROM_END_ADDR));
    is_sram = ((block_addr >= NFC_SRAM_BASE_ADDR) && (last_block <= NFC_SRAM_END_ADDR));
    if ((!is_eeprom) && (!is_sram))
    {
        APP_LOGE("NFC", "WMB bad range blk=0x%04X n=%u",
                 (unsigned int)block_addr,
                 (unsigned int)num_blocks);
        return NFC_RESULT_ERROR_INVALID_PARAM;
    }

    /* Multi -> Single */
    for (i = 0U; i < num_blocks; i++)
    {
        ret = NFC_NTP53321_WriteBlock(hntag,
                                      (uint16_t)(block_addr + i),
                                      &data[i * NFC_EEPROM_BLOCK_SIZE]);
        if (ret != NFC_RESULT_OK)
        {
            APP_LOGE("NFC", "WMB fb fail blk=0x%04X idx=%u ret=%d",
                     (unsigned int)(block_addr + i),
                     (unsigned int)i,
                     (int)ret);
            return ret;
        }

        if (is_eeprom)
            HAL_Delay(2U);
    }

    return NFC_RESULT_OK;
}

/* ============================================================
 * Session Register Access  (WRITE REGISTER / READ REGISTER)
 *
 * NXP 공식 패킷 구조 (데이터시트 Figure 11):
 *   WRITE: [START][SL_AD+W][BL_AD1][BL_AD0][REGA][MASK][REGDAT][STOP]
 *   READ:  [START][SL_AD+W][BL_AD1][BL_AD0][REGA][rSTART][SL_AD+R][REGDAT][STOP]
 *
 * HAL_I2C_Mem_Write 는 내부적으로 [SL_AD+W][MemAddr MSB][MemAddr LSB][Data...]
 * 형태이므로, WRITE REGISTER의 [REGA][MASK][REGDAT] 3바이트를 Data 부분에
 * 넣으면 패킷이 올바르게 생성됩니다.
 * ============================================================ */
NFC_Result_t NFC_NTP53321_WriteSessionReg(NFC_NTP53321_Handle_t *hntag,
                                           uint16_t block_addr,
                                           uint8_t  reg_offset,
                                           uint8_t  mask,
                                           uint8_t  value)
{
    if (hntag == NULL) return NFC_RESULT_ERROR_INVALID_PARAM;
    return nfc_i2c_reg_write(hntag, block_addr, reg_offset, mask, value);
}

NFC_Result_t NFC_NTP53321_ReadSessionReg(NFC_NTP53321_Handle_t *hntag,
                                          uint16_t block_addr,
                                          uint8_t  reg_offset,
                                          uint8_t  *out_value)
{
    if (hntag == NULL || out_value == NULL)
        return NFC_RESULT_ERROR_INVALID_PARAM;
    return nfc_i2c_reg_read(hntag, block_addr, reg_offset, out_value);
}

/* ============================================================
 * NDEF Write / Read
 * ============================================================ */
NFC_Result_t NFC_NTP53321_WriteNDEFText(NFC_NTP53321_Handle_t *hntag, const char *text)
{
    uint8_t      buf[64] = {0};
    uint16_t     idx     = 0U;
    uint16_t     text_len;
    uint16_t     payload_len;
    uint16_t     num_blocks;
    NFC_Result_t ret;

    if (hntag == NULL || text == NULL)
        return NFC_RESULT_ERROR_INVALID_PARAM;

    text_len    = (uint16_t)strlen(text);
    payload_len = 3U + text_len;  /* status(1) + 'e'(1) + 'n'(1) + text */

    /* NDEF TLV */
    buf[idx++] = 0x03U;                              /* T: NDEF Message */
    buf[idx++] = (uint8_t)(1U + 1U + 1U + payload_len); /* L: Record len */

    /* NDEF Record Header: MB=1 ME=1 SR=1 TNF=001 (Well-Known) */
    buf[idx++] = 0xD1U;
    buf[idx++] = 0x01U;                  /* Type Length = 1 */
    buf[idx++] = (uint8_t)payload_len;   /* Payload Length */
    buf[idx++] = 'T';                    /* Type = Text */

    /* Text Record Payload */
    buf[idx++] = 0x02U;   /* Status: UTF-8, language code length = 2 */
    buf[idx++] = 'e';
    buf[idx++] = 'n';
    memcpy(&buf[idx], text, text_len);
    idx += text_len;

    /* Terminator TLV */
    buf[idx++] = 0xFEU;

    /* 4바이트 경계로 패딩 */
    while ((idx % 4U) != 0U)
        buf[idx++] = 0x00U;

    num_blocks = idx / 4U;
    ret = NFC_NTP53321_WriteMultiBlock(hntag, NFC_NDEF_START_BLOCK,
                                       buf, num_blocks);
    if (ret == NFC_RESULT_OK)
        APP_LOGI("NFC", "NDEF written: \"%s\" (%u blocks)",
                 text, (unsigned int)num_blocks);
    return ret;
}

NFC_Result_t NFC_NTP53321_ReadNDEFText(NFC_NTP53321_Handle_t *hntag,
                                        char *text, uint16_t max_len)
{
    uint8_t        buf[64]     = {0};
    uint16_t       copy_len;
    /* text_start: TLV(2) + RecHeader(3) + Type(1) + status(1) + lang(2) = 9
     * buf[0]=0x03, buf[1]=L, buf[2]=0xD1, buf[3]=0x01, buf[4]=PayLen,
     * buf[5]='T',  buf[6]=0x02, buf[7]='e', buf[8]='n', buf[9~]=text */
    const uint16_t text_start  = 9U;
    NFC_Result_t   ret;

    if (hntag == NULL || text == NULL || max_len == 0U)
        return NFC_RESULT_ERROR_INVALID_PARAM;

    ret = NFC_NTP53321_ReadMultiBlock(hntag, NFC_NDEF_START_BLOCK, buf, 16U);
    if (ret != NFC_RESULT_OK) return ret;

    if (buf[0] != 0x03U) return NFC_RESULT_ERROR;

    /* buf[4] = Payload Length, 텍스트 실제 길이 = PayloadLen - 3 (status+lang) */
    copy_len = (buf[4] > 3U) ? (uint16_t)(buf[4] - 3U) : 0U;
    if (copy_len >= max_len) copy_len = max_len - 1U;

    memcpy(text, &buf[text_start], copy_len);
    text[copy_len] = '\0';

    APP_LOGI("NFC", "NDEF read: \"%s\"", text);
    return NFC_RESULT_OK;
}

/* ============================================================
 * UID
 * ============================================================ */
NFC_Result_t NFC_NTP53321_GetUID(NFC_NTP53321_Handle_t *hntag, uint8_t *uid)
{
    uint8_t      buf[8] = {0};
    NFC_Result_t ret;

    if (hntag == NULL || uid == NULL)
        return NFC_RESULT_ERROR_INVALID_PARAM;

    ret = NFC_NTP53321_ReadMultiBlock(hntag, NFC_EEPROM_BASE_ADDR + 1U, buf, 2U);
    if (ret != NFC_RESULT_OK) return ret;

    memcpy(uid, buf, 7U);
    if (!hntag->uid_valid) {
        memcpy(hntag->uid, uid, 7U);
        hntag->uid_valid = true;
    }
    APP_LOGD("NFC", "Pseudo UID: %02X %02X %02X %02X %02X %02X %02X",
             uid[0], uid[1], uid[2], uid[3], uid[4], uid[5], uid[6]);
    return NFC_RESULT_OK;
}


/**
 * @brief NTP53321 Standby 모드 진입
 *
 * 레지스터: CONFIG_0_REG (세션, 0x10A1 Byte0)
 * bit0 = AUTO_STANDBY_MODE_EN = 1
 * MASK = 0x01 (bit0만 변경)
 *
 * 주의: Standby 진입 후 I2C 통신 불가.
 *       NFC 필드 감지 또는 HPD 펄스로만 복귀.
 */
NFC_Result_t NFC_NTP53321_EnterStandby(NFC_NTP53321_Handle_t *hntag)
{
    NFC_Result_t ret;

    if (hntag == NULL) return NFC_RESULT_ERROR_INVALID_PARAM;
    if (hntag->state == NFC_STATE_UNINITIALIZED)
        return NFC_RESULT_ERROR_NOT_INIT;

    /* CONFIG_0_REG (0x10A1 Byte0) bit0 = 1 */
    ret = NFC_NTP53321_WriteSessionReg(hntag,
                                       NFC_SESSION_CONFIG_REG_ADDR, /* 0x10A1 */
                                       0U,    /* Byte0 = CONFIG_0_REG */
                                       0x01U, /* MASK: bit0만 변경 */
                                       0x01U);/* VALUE: bit0 = 1 */
    if (ret == NFC_RESULT_OK) {
        hntag->state = NFC_STATE_STOP;
        hntag->sleep_enter_tick = HAL_GetTick();
        APP_LOGD("NFC", "enter standby ok");
    } else {
        APP_LOGE("NFC", "enter standby fail ret=%d", ret);
    }
    return ret;
}

/**
 * @brief NTP53321 Standby 복귀 확인
 *
 * Standby에서 NFC 필드로 자동 복귀 후, STATUS_REG(0x10A0 Byte0)의
 * VCC_SUPPLY_OK(bit1) 와 NFC_BOOT_OK(STATUS1 bit6) 확인.
 * I2C 통신이 다시 가능한지 검증.
 */
#define NFC_EXIT_STANDBY_SETTLE_DELAY_MS        10U
#define NFC_EXIT_STANDBY_READY_POLL_MAX         5U
#define NFC_EXIT_STANDBY_READY_POLL_DELAY_MS    2U

static NFC_Result_t nfc_wait_i2c_ready_after_standby(NFC_NTP53321_Handle_t *hntag)
{
    HAL_StatusTypeDef hal_ret;
    uint32_t hal_err;
    uint32_t hal_state;
    uint8_t attempt;

    if ((hntag == NULL) || (hntag->hi2c == NULL))
    {
        return NFC_RESULT_ERROR_INVALID_PARAM;
    }

    HAL_Delay(NFC_EXIT_STANDBY_SETTLE_DELAY_MS);

    for (attempt = 0U; attempt < NFC_EXIT_STANDBY_READY_POLL_MAX; attempt++)
    {
        hal_ret = HAL_I2C_IsDeviceReady(hntag->hi2c,
                                        NFC_NTP53321_I2C_ADDR,
                                        1U,
                                        NFC_NTP53321_I2C_TIMEOUT);
        if (hal_ret == HAL_OK)
        {
            return NFC_RESULT_OK;
        }

        hal_err = HAL_I2C_GetError(hntag->hi2c);
        hal_state = HAL_I2C_GetState(hntag->hi2c);
        hntag->stats.i2c_error_count++;

        if (attempt + 1U < NFC_EXIT_STANDBY_READY_POLL_MAX)
        {
            APP_LOGW("NFC",
                     "ExitStandby ready wait: not ready attempt=%u/%u hal=%d err=0x%08lX state=%lu",
                     (unsigned int)(attempt + 1U),
                     (unsigned int)NFC_EXIT_STANDBY_READY_POLL_MAX,
                     (int)hal_ret,
                     (unsigned long)hal_err,
                     (unsigned long)hal_state);
            HAL_Delay(NFC_EXIT_STANDBY_READY_POLL_DELAY_MS);
        }
        else
        {
            APP_LOGE("NFC",
                     "ExitStandby ready wait failed attempt=%u/%u hal=%d err=0x%08lX state=%lu",
                     (unsigned int)(attempt + 1U),
                     (unsigned int)NFC_EXIT_STANDBY_READY_POLL_MAX,
                     (int)hal_ret,
                     (unsigned long)hal_err,
                     (unsigned long)hal_state);
        }
    }

    return NFC_RESULT_ERROR_BUSY;
}

/* [STANDBY-EXIT 2026-12-15] CONFIG_0_REG bit0(AUTO_STANDBY_EN) 클리어를 보장한다.
 * 종전 ExitStandby 는 STATUS 읽기 실패 등으로 조기 반환할 때 bit0 을 1 로 남긴 채
 * 끝났고, 호출측(app_system.c)은 WARN 한 줄만 남기고 재시도하지 않았다.
 * 칩이 auto-standby 로 되돌아가면 I2C 가 죽어 ED 상태를 확인할 수도 없다.
 * 여기서는 best-effort 이며, 실패해도 상위 흐름을 막지 않는다. */
static void nfc_standby_release_bit0_besteffort(NFC_NTP53321_Handle_t *hntag)
{
    NFC_Result_t ret;

    ret = NFC_NTP53321_WriteSessionReg(hntag,
                                       NFC_SESSION_CONFIG_REG_ADDR, /* 0x10A1 */
                                       0U,    /* Byte0 */
                                       0x01U, /* MASK: bit0 */
                                       0x00U);/* bit0 = 0 */
    if (ret != NFC_RESULT_OK)
    {
        APP_LOGW("NFC", "stdby bit0 clear failed ret=%d", (int)ret);
    }
}

NFC_Result_t NFC_NTP53321_ExitStandby(NFC_NTP53321_Handle_t *hntag)
{
    NFC_Result_t ret;
    uint8_t      status0 = 0U;
    uint8_t      status1 = 0U;

    if (hntag == NULL) return NFC_RESULT_ERROR_INVALID_PARAM;

    ret = nfc_wait_i2c_ready_after_standby(hntag);
    if (ret != NFC_RESULT_OK)
    {
        /* I2C 가 살아나지 않았다. 여기서 레지스터를 쓰면 100ms x 3 재시도만 소모하므로
         * 시도하지 않는다. 대신 state 를 STOP 으로 남겨, App_SystemRecoverNfcAfterWake 가
         * 다음 wake 에서 ExitStandby 를 다시 시도하게 한다(조기 반환 경로 문서화). */
        APP_LOGE("NFC", "exit stdby poll fail ret=%d state=STOP(retry next wake)", ret);
        return NFC_RESULT_ERROR_BUSY;
    }

    /* STATUS0 읽기 시도 — 성공하면 Standby에서 복귀된 것 */
    ret = NFC_NTP53321_ReadSessionReg(hntag,
                                      NFC_SESSION_STATUS_ADDR, /* 0x10A0 */
                                      0U,                       /* Byte0 = STATUS0 */
                                      &status0);
    if (ret != NFC_RESULT_OK) {
        APP_LOGE("NFC", "exit stdby i2c off ret=%d", ret);
        /* [STANDBY-EXIT] 조기 반환 전에 bit0 을 0 으로 되돌린다(가능한 경우). */
        nfc_standby_release_bit0_besteffort(hntag);
        return NFC_RESULT_ERROR_BUSY;
    }

    NFC_NTP53321_ReadSessionReg(hntag, NFC_SESSION_STATUS_ADDR, 1U, &status1);

    APP_LOGD("NFC", "exit stdby S0=0x%02X S1=0x%02X", status0, status1);
    APP_LOGI("NFC", " VCC=%d FLD=%d VB=%d NB=%d",
             (status0 & NFC_STATUS0_VCC_SUPPLY_OK) ? 1 : 0,
             (status0 & NFC_STATUS0_NFC_FIELD_OK)  ? 1 : 0,
             (status1 & NFC_STATUS1_VCC_BOOT_OK)   ? 1 : 0,
             (status1 & NFC_STATUS1_NFC_BOOT_OK)   ? 1 : 0);

    /* CONFIG_0_REG bit0 다시 0으로 클리어 (정상 모드 복귀) */
    NFC_NTP53321_WriteSessionReg(hntag,
                                 NFC_SESSION_CONFIG_REG_ADDR,
                                 0U,    /* Byte0 */
                                 0x01U, /* MASK */
                                 0x00U);/* bit0 = 0 */

    hntag->state = NFC_STATE_IDLE;
    hntag->stats.total_sleep_ticks +=
        (HAL_GetTick() - hntag->sleep_enter_tick);
    APP_LOGI("NFC", "exit stdby ok");
    return NFC_RESULT_OK;
}

/* ============================================================
 * ED / Event Handling
 * ============================================================ */
bool NFC_NTP53321_IsEDTriggered(NFC_NTP53321_Handle_t *hntag)
{
    if (hntag == NULL) return false;
    return hntag->ed_flag;
}

void NFC_NTP53321_ClearEDFlag(NFC_NTP53321_Handle_t *hntag)
{
    if (hntag == NULL) return;
    hntag->ed_flag = false;
}

void NFC_NTP53321_NotifyDeferredEdEvent(NFC_NTP53321_Handle_t *hntag)
{
    if (hntag == NULL) return;
    hntag->ed_flag = true;
    hntag->stats.wakeup_count++;
    hntag->stats.last_wakeup_tick = HAL_GetTick();
}

void NFC_NTP53321_ED_EXTI_IRQHandler(NFC_NTP53321_Handle_t *hntag)
{
    NFC_NTP53321_NotifyDeferredEdEvent(hntag);
}

/* ============================================================
 * RF 필드 감지 확인
 * STATUS0_REG(0x10A0 Byte0) bit0 = NFC_FIELD_OK
 *   (헤더 정의 확인: NFC_STATUS0_NFC_FIELD_OK = (1U << 0),
 *    NFC_STATUS0_VCC_SUPPLY_OK = (1U << 1). 종전 주석의 "bit1" 은 오기였다.)
 * 트랜잭션 진행 중 태그가 리더에서 떨어졌는지 판단하는 용도.
 * ============================================================ */
NFC_FieldState_t NFC_NTP53321_GetFieldState(NFC_NTP53321_Handle_t *hntag)
{
    NFC_Result_t ret;
    uint8_t      status0 = 0U;

    if (hntag == NULL) return NFC_FIELD_STATE_READ_FAIL;

    ret = NFC_NTP53321_ReadSessionReg(hntag, NFC_SESSION_STATUS_ADDR, 0U, &status0);
    if (ret != NFC_RESULT_OK)
    {
        /* I2C/레지스터 읽기 실패 = 판정 불가. "필드 없음" 과 구분해 돌려준다. */
        return NFC_FIELD_STATE_READ_FAIL;
    }

    return ((status0 & NFC_STATUS0_NFC_FIELD_OK) != 0U)
           ? NFC_FIELD_STATE_PRESENT
           : NFC_FIELD_STATE_ABSENT;
}

bool NFC_NTP53321_IsFieldPresent(NFC_NTP53321_Handle_t *hntag)
{
    /* 종전 호출부 호환용. 읽기 실패는 보수적으로 "없음" 으로 본다. */
    return (NFC_NTP53321_GetFieldState(hntag) == NFC_FIELD_STATE_PRESENT);
}

bool NFC_NTP53321_IsSRAMDataReady(NFC_NTP53321_Handle_t *hntag)
{
    NFC_Result_t ret;
    uint8_t status0 = 0U;

    if (hntag == NULL) return false;

    /* STATUS0_REG = 0x10A0 Byte0 */
    ret = NFC_NTP53321_ReadSessionReg(hntag, NFC_SESSION_STATUS_ADDR, 0U, &status0);
    if (ret != NFC_RESULT_OK) {
        APP_LOGE("NFC", "IsSRAMDataReady: status read failed (ret=%d)", ret);
        return false;
    }

    return ((status0 & NFC_STATUS0_SRAM_DATA_READY) != 0U);
}

/* ============================================================
 * Statistics
 * ============================================================ */
void NFC_NTP53321_GetStats(NFC_NTP53321_Handle_t *hntag, NFC_NTP53321_Stats_t *stats)
{
    if (hntag == NULL || stats == NULL) return;
    memcpy(stats, &hntag->stats, sizeof(NFC_NTP53321_Stats_t));
}

void NFC_NTP53321_PrintStats(NFC_NTP53321_Handle_t *hntag)
{
    if (hntag == NULL) return;
    APP_LOGI("NFC", "=== Ntag stats ===");
    APP_LOGI("NFC", "wake=%lu", (unsigned long)hntag->stats.wakeup_count);
    APP_LOGI("NFC", "i2c_err=%lu", (unsigned long)hntag->stats.i2c_error_count);
    APP_LOGI("NFC", "act_ms=%lu", (unsigned long)hntag->stats.total_active_ticks);
    APP_LOGI("NFC", "slp_ms=%lu", (unsigned long)hntag->stats.total_sleep_ticks);
}

/* ============================================================
 * Private: WRITE MEMORY / READ MEMORY
 * HAL_I2C_Mem_Write/Read → [SL_AD][BL_AD1][BL_AD0][D0..DN]
 * User EEPROM, SRAM, Config Memory 접근에 사용
 * ============================================================ */
static void nfc_i2c_log_mem_io(const char *p_io,
                               uint16_t block_addr,
                               uint16_t len,
                               uint8_t retry,
                               HAL_StatusTypeDef hal_ret,
                               uint32_t hal_err,
                               uint32_t hal_state,
                               uint8_t finalFail)
{
    if (finalFail == APP_TRUE)
    {
        APP_LOGE("NFC",
                 "%s err addr=0x%04X len=%u retry=%u hal=%d err=0x%08lX state=%lu tick=%lu",
                 p_io,
                 (unsigned int)block_addr,
                 (unsigned int)len,
                 (unsigned int)retry,
                 (int)hal_ret,
                 (unsigned long)hal_err,
                 (unsigned long)hal_state,
                 (unsigned long)HAL_GetTick());
    }
    else
    {
        APP_LOGW("NFC",
                 "%s retry addr=0x%04X len=%u retry=%u hal=%d err=0x%08lX state=%lu tick=%lu",
                 p_io,
                 (unsigned int)block_addr,
                 (unsigned int)len,
                 (unsigned int)retry,
                 (int)hal_ret,
                 (unsigned long)hal_err,
                 (unsigned long)hal_state,
                 (unsigned long)HAL_GetTick());
    }
}

static NFC_Result_t nfc_i2c_mem_write(NFC_NTP53321_Handle_t *h,
                                       uint16_t block_addr,
                                       const uint8_t *data, uint16_t len)
{
    HAL_StatusTypeDef hal_ret;
    uint32_t          hal_err;
    uint8_t           retry = 0U;

    if ((h == NULL) || (h->hi2c == NULL) || (data == NULL) || (len == 0U))
        return NFC_RESULT_ERROR_INVALID_PARAM;

    do {
        hal_ret = HAL_I2C_Mem_Write(h->hi2c,
                                    NFC_NTP53321_I2C_ADDR,
                                    block_addr,
                                    I2C_MEMADD_SIZE_16BIT,
                                    (uint8_t *)data, len,
                                    NFC_NTP53321_I2C_TIMEOUT);
        if (hal_ret == HAL_OK)
        {
            /* 재시도 후 성공: 직전 실패 로그만 남으면 "쓰기 실패"로 오독된다. 복구를 명시한다. */
            if (retry != 0U)
            {
                APP_LOGW("NFC", "Mem_Write recovered addr=0x%04X len=%u after %u retry(s) tick=%lu",
                         (unsigned int)block_addr,
                         (unsigned int)len,
                         (unsigned int)retry,
                         (unsigned long)HAL_GetTick());
            }
            return NFC_RESULT_OK;
        }

        hal_err = HAL_I2C_GetError(h->hi2c);
        h->stats.i2c_error_count++;
        if (retry == NFC_NTP53321_I2C_RETRY_MAX - 1U)
        {
            /* [MEM-IO-LOG] 마지막 시도 = 재시도 소진 최종 실패 -> ERROR("err").
             * 종전에는 여기서 finalFail=APP_FALSE 를 넘겨 WARN("retry") 로 찍혀,
             * 쟁짜로 실패한 경우에도 로그에 ERROR 가 한 줄도 남지 않았다. */
            nfc_i2c_log_mem_io("Mem_Write",
                               block_addr,
                               len,
                               retry,
                               hal_ret,
                               hal_err,
                               (uint32_t)HAL_I2C_GetState(h->hi2c),
                               APP_TRUE);
            return NFC_RESULT_ERROR_I2C_RETRY;
        }

        /* [MEM-IO-LOG] 재시도 가능한 중간 실패 -> WARN("retry").
         * 종전에는 여기서 finalFail=APP_TRUE 를 넘겨 첫 시도 실패가 ERROR("err") 로 찍혀,
         * 재시도로 복구되는 정상 동작이 "쓰기 오류"로 오독되었다.
         * 실측 2026-11-24: "retry=0 ERROR err" 직후 "recovered after 1 retry" 가 매 부팅 반복.
         * APP_FALSE -> nfc_i2c_log_mem_io() 가 WARN("%s retry ...") 로 출력한다.
         * Mem_Read() 는 이 두 자리가 이미 올바르게 들어가 있으므로 손대지 않는다. */
        nfc_i2c_log_mem_io("Mem_Write",
                           block_addr,
                           len,
                           retry,
                           hal_ret,
                           hal_err,
                           (uint32_t)HAL_I2C_GetState(h->hi2c),
                           APP_FALSE);

        HAL_Delay(5U);
        retry++;
    } while (retry < NFC_NTP53321_I2C_RETRY_MAX);

    return NFC_RESULT_ERROR_I2C;
}

static NFC_Result_t nfc_i2c_mem_read(NFC_NTP53321_Handle_t *h,
                                      uint16_t block_addr,
                                      uint8_t *data, uint16_t len)
{
    HAL_StatusTypeDef hal_ret;
    uint32_t          hal_err;
    uint32_t          hal_state;
    uint8_t           retry = 0U;

    do {
        hal_ret = HAL_I2C_Mem_Read(h->hi2c,
                                   NFC_NTP53321_I2C_ADDR,
                                   block_addr,
                                   I2C_MEMADD_SIZE_16BIT,
                                   data, len,
                                   NFC_NTP53321_I2C_TIMEOUT);
        if (hal_ret == HAL_OK) return NFC_RESULT_OK;

        hal_err = HAL_I2C_GetError(h->hi2c);
        hal_state = (uint32_t)HAL_I2C_GetState(h->hi2c);
        h->stats.i2c_error_count++;
        if (retry == NFC_NTP53321_I2C_RETRY_MAX - 1U)
        {
            nfc_i2c_log_mem_io("Mem_Read",
                               block_addr,
                               len,
                               retry,
                               hal_ret,
                               hal_err,
                               hal_state,
                               APP_TRUE);
            return NFC_RESULT_ERROR_I2C_RETRY;
        }

        nfc_i2c_log_mem_io("Mem_Read",
                           block_addr,
                           len,
                           retry,
                           hal_ret,
                           hal_err,
                           hal_state,
                           APP_FALSE);

        HAL_Delay(5U);
        retry++;
    } while (retry < NFC_NTP53321_I2C_RETRY_MAX);

    return NFC_RESULT_ERROR_I2C;
}

/* ============================================================
 * Private: WRITE REGISTER / READ REGISTER
 *
 * NXP 데이터시트 패킷 구조 (CMD 바이트 없음):
 *   WRITE: [START][SL_AD+W][BL_AD1][BL_AD0][REGA][MASK][REGDAT][STOP]
 *   READ:  [START][SL_AD+W][BL_AD1][BL_AD0][REGA][rSTART][SL_AD+R][REGDAT][STOP]
 *
 * WRITE REGISTER 패킷은 [BL_AD1][BL_AD0][REGA][MASK][REGDAT] 전체를
 * 그대로 보내야 하므로 HAL_I2C_Master_Transmit() 으로 raw 전송합니다.
 *
 * READ REGISTER 패킷은 [BL_AD1][BL_AD0][REGA] 전송 후,
 * repeated start 로 1바이트를 읽어야 하므로
 * Master_Transmit(3byte) + Master_Receive(1byte) 로 분리 구현합니다.
 * ============================================================ */
static NFC_Result_t nfc_i2c_reg_write(NFC_NTP53321_Handle_t *h,
                                       uint16_t block_addr,
                                       uint8_t  reg_offset,
                                       uint8_t  mask,
                                       uint8_t  value)
{
    HAL_StatusTypeDef hal_ret;
    uint32_t          hal_err;
    uint8_t           pkt[5];
    uint8_t           retry = 0U;

    if ((h == NULL) || (h->hi2c == NULL))
        return NFC_RESULT_ERROR_INVALID_PARAM;

    pkt[0] = (uint8_t)(block_addr >> 8U);
    pkt[1] = (uint8_t)(block_addr & 0xFFU);
    pkt[2] = reg_offset;
    pkt[3] = mask;
    pkt[4] = value;

    do {
        hal_ret = HAL_I2C_Master_Transmit(h->hi2c,
                                          NFC_NTP53321_I2C_ADDR,
                                          pkt, 5U,
                                          NFC_NTP53321_I2C_TIMEOUT);
        if (hal_ret == HAL_OK)
            return NFC_RESULT_OK;

        hal_err = HAL_I2C_GetError(h->hi2c);
        h->stats.i2c_error_count++;
        if (retry == NFC_NTP53321_I2C_RETRY_MAX - 1U)
        {
            APP_LOGE("NFC", "RW err b=0x%04X r=0x%02X m=0x%02X v=0x%02X try=%u hal=%d e=0x%08lX st=%lu",
                     (unsigned int)block_addr,
                     (unsigned int)reg_offset,
                     (unsigned int)mask,
                     (unsigned int)value,
                     (unsigned int)retry,
                     (int)hal_ret,
                     (unsigned long)hal_err,
                     (unsigned long)HAL_I2C_GetState(h->hi2c));
            return NFC_RESULT_ERROR_I2C_RETRY;
        }

        APP_LOGW("NFC", "RW retry b=0x%04X r=0x%02X m=0x%02X v=0x%02X try=%u hal=%d e=0x%08lX st=%lu",
                 (unsigned int)block_addr,
                 (unsigned int)reg_offset,
                 (unsigned int)mask,
                 (unsigned int)value,
                 (unsigned int)retry,
                 (int)hal_ret,
                 (unsigned long)hal_err,
                 (unsigned long)HAL_I2C_GetState(h->hi2c));

        HAL_Delay(5U);
        retry++;
    } while (retry < NFC_NTP53321_I2C_RETRY_MAX);

    return NFC_RESULT_ERROR_I2C;
}

static NFC_Result_t nfc_i2c_reg_read(NFC_NTP53321_Handle_t *h,
                                      uint16_t block_addr,
                                      uint8_t  reg_offset,
                                      uint8_t  *out_value)
{
    HAL_StatusTypeDef hal_ret;
    uint32_t          hal_err;
    uint32_t          hal_state;
    uint8_t           cmd[3];
    uint8_t           retry = 0U;

    /*
     * READ REGISTER 패킷:
     * Phase1 (Transmit): [SL_AD+W][BL_AD1][BL_AD0][REGA]
     * Phase2 (Receive):  [rSTART][SL_AD+R][REGDAT]
     *
     * HAL_I2C_Mem_Read 는 MemAddr를 2바이트로 처리하므로
     * [BL_AD1][BL_AD0] 다음에 [REGA]를 따로 전송할 수 없습니다.
     * → Master_Transmit(3byte) + Master_Receive(1byte) 로 분리 구현.
     */
    cmd[0] = (uint8_t)(block_addr >> 8U);    /* BL_AD1 */
    cmd[1] = (uint8_t)(block_addr & 0xFFU);  /* BL_AD0 */
    cmd[2] = reg_offset;                      /* REGA   */

    do {
        hal_ret = HAL_I2C_Master_Transmit(h->hi2c,
                                          NFC_NTP53321_I2C_ADDR,
                                          cmd, 3U,
                                          NFC_NTP53321_I2C_TIMEOUT);
        if (hal_ret != HAL_OK) {
            hal_err = HAL_I2C_GetError(h->hi2c);
            hal_state = HAL_I2C_GetState(h->hi2c);
            h->stats.i2c_error_count++;
            if (retry == NFC_NTP53321_I2C_RETRY_MAX - 1U)
            {
                APP_LOGE("NFC", "RR TX err b=0x%04X r=0x%02X try=%u hal=%d e=0x%08lX st=%lu",
                         (unsigned int)block_addr,
                         (unsigned int)reg_offset,
                         (unsigned int)retry,
                         (int)hal_ret,
                         (unsigned long)hal_err,
                         (unsigned long)hal_state);
            }
            else
            {
                APP_LOGW("NFC", "RR TX retry b=0x%04X r=0x%02X try=%u hal=%d e=0x%08lX st=%lu",
                         (unsigned int)block_addr,
                         (unsigned int)reg_offset,
                         (unsigned int)retry,
                         (int)hal_ret,
                         (unsigned long)hal_err,
                         (unsigned long)hal_state);
            }
            goto retry_label;
        }

        hal_ret = HAL_I2C_Master_Receive(h->hi2c,
                                         NFC_NTP53321_I2C_ADDR,
                                         out_value, 1U,
                                         NFC_NTP53321_I2C_TIMEOUT);
        if (hal_ret == HAL_OK) {
            /*
            APP_LOGD("NFC", "Reg_Read stage=RX ok blk=0x%04X rega=0x%02X retry=%u val=0x%02X",
                     (unsigned int)block_addr,
                     (unsigned int)reg_offset,
                     (unsigned int)retry,
                     (unsigned int)(*out_value));
            */
            return NFC_RESULT_OK;
        }

        hal_err = HAL_I2C_GetError(h->hi2c);
        hal_state = HAL_I2C_GetState(h->hi2c);
        h->stats.i2c_error_count++;
        if (retry == NFC_NTP53321_I2C_RETRY_MAX - 1U)
        {
            APP_LOGE("NFC", "RR RX err b=0x%04X r=0x%02X try=%u hal=%d e=0x%08lX st=%lu",
                     (unsigned int)block_addr,
                     (unsigned int)reg_offset,
                     (unsigned int)retry,
                     (int)hal_ret,
                     (unsigned long)hal_err,
                     (unsigned long)hal_state);
        }
        else
        {
            APP_LOGW("NFC", "RR RX retry b=0x%04X r=0x%02X try=%u hal=%d e=0x%08lX st=%lu",
                     (unsigned int)block_addr,
                     (unsigned int)reg_offset,
                     (unsigned int)retry,
                     (int)hal_ret,
                     (unsigned long)hal_err,
                     (unsigned long)hal_state);
        }

retry_label:
        if (retry == NFC_NTP53321_I2C_RETRY_MAX - 1U)
            return NFC_RESULT_ERROR_I2C_RETRY;

        HAL_Delay(5U);
        retry++;
    } while (retry < NFC_NTP53321_I2C_RETRY_MAX);

    return NFC_RESULT_ERROR_I2C;
}

