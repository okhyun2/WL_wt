/**
 * @file    nfc_user_command.c
 * @brief   NFC UCMD transport layer for direct APP_CONTROL commands.
 */

#include "nfc_user_command.h"
#include "nfc_app_control_command.h"

#include <string.h>

#include "app_log.h"

#define NFC_CMD_SYNC_WAIT_TIMEOUT_MS    300U
#define NFC_CMD_SYNC_WAIT_POLL_MS       10U
#define NFC_CMD_MIN_RESPONSE_BLOCKS     1U
#define NFC_CMD_FIXED_PAYLOAD_BLOCKS \
    (NFC_SRAM_UCMD_PAYLOAD_BLOCK_END - NFC_SRAM_UCMD_PAYLOAD_BLOCK_START + 1U)

static NFC_CMD_Result_t nfc_cmd_write_indicate(NFC_CMD_Handle_t *hcmd,
                                               uint8_t prefix,
                                               uint8_t addr,
                                               uint8_t block_len,
                                               uint8_t suffix);
static NFC_CMD_Result_t nfc_cmd_write_status(NFC_CMD_Handle_t *hcmd,
                                             uint8_t status0,
                                             uint8_t status1,
                                             uint8_t status2,
                                             uint8_t status3);
static NFC_CMD_Result_t nfc_cmd_read_packet_fixed(NFC_CMD_Handle_t *hcmd,
                                                  NFC_CMD_Packet_t *pkt);
static NFC_CMD_Result_t nfc_cmd_write_response_payload(NFC_CMD_Handle_t *hcmd,
                                                       const uint8_t *p_payload,
                                                       uint8_t payloadLen,
                                                       uint8_t *p_writtenBlocks);
static NFC_CMD_Result_t nfc_cmd_publish_response_indicate(NFC_CMD_Handle_t *hcmd,
                                                          uint8_t payloadBlocks);
static uint8_t nfc_cmd_calc_payload_blocks(uint8_t payloadLen);
static void nfc_cmd_wait_sync_read(NFC_CMD_Handle_t *hcmd);

static uint8_t nfc_cmd_calc_payload_blocks(uint8_t payloadLen)
{
    uint8_t blocks;

    if (payloadLen == 0U)
    {
        return NFC_CMD_MIN_RESPONSE_BLOCKS;
    }

    blocks = (uint8_t)((payloadLen + 3U) / 4U);
    if (blocks > NFC_CMD_IND_RSP_BLOCK_LEN_MAX)
    {
        blocks = NFC_CMD_IND_RSP_BLOCK_LEN_MAX;
    }
    return blocks;
}

static void nfc_cmd_wait_sync_read(NFC_CMD_Handle_t *hcmd)
{
    uint32_t startTick = HAL_GetTick();
    uint8_t status0 = 0U;

    do
    {
        if (NFC_NTP53321_ReadSessionReg(hcmd->hntag,
                                        NFC_SESSION_STATUS_ADDR,
                                        0U,
                                        &status0) == NFC_RESULT_OK)
        {
            if ((status0 & NFC_STATUS0_SYNCH_BLOCK_READ) != 0U)
            {
                APP_LOGI("NFC", "UCMD sync-read ack status0=0x%02X", (unsigned int)status0);
                return;
            }
        }
        HAL_Delay(NFC_CMD_SYNC_WAIT_POLL_MS);
    } while ((HAL_GetTick() - startTick) < NFC_CMD_SYNC_WAIT_TIMEOUT_MS);

    APP_LOGW("NFC", "UCMD sync-read ack timeout status0=0x%02X", (unsigned int)status0);
}

static NFC_CMD_Result_t nfc_cmd_write_indicate(NFC_CMD_Handle_t *hcmd,
                                               uint8_t prefix,
                                               uint8_t addr,
                                               uint8_t block_len,
                                               uint8_t suffix)
{
    NFC_CMD_Indicate_t ind;
    NFC_Result_t ret;

    if (hcmd == NULL)
    {
        return NFC_CMD_RESULT_INVALID_PARAM;
    }

    ind.prefix = prefix;
    ind.addr = addr;
    ind.block_len = block_len;
    ind.suffix = suffix;

    ret = NFC_NTP53321_WriteBlock(hcmd->hntag,
                                  NFC_SRAM_UCMD_IND_BLOCK,
                                  (const uint8_t *)&ind);
    return (ret == NFC_RESULT_OK) ? NFC_CMD_RESULT_OK : NFC_CMD_RESULT_I2C_ERROR;
}

static NFC_CMD_Result_t nfc_cmd_write_status(NFC_CMD_Handle_t *hcmd,
                                             uint8_t status0,
                                             uint8_t status1,
                                             uint8_t status2,
                                             uint8_t status3)
{
    NFC_CMD_StatusPacket_t packet;
    NFC_Result_t ret;

    if (hcmd == NULL)
    {
        return NFC_CMD_RESULT_INVALID_PARAM;
    }

    packet.status0 = status0;
    packet.status1 = status1;
    packet.status2 = status2;
    packet.status3 = status3;

    APP_LOGI("FSM",
             "trace nfc cmd status raw blk=0x%04X bytes=%02X %02X %02X %02X",
             (unsigned int)NFC_SRAM_UCMD_STATUS_BLOCK,
             (unsigned int)packet.status0,
             (unsigned int)packet.status1,
             (unsigned int)packet.status2,
             (unsigned int)packet.status3);
 
    ret = NFC_NTP53321_WriteBlock(hcmd->hntag,
                                  NFC_SRAM_UCMD_STATUS_BLOCK,
                                  (const uint8_t *)&packet);
    return (ret == NFC_RESULT_OK) ? NFC_CMD_RESULT_OK : NFC_CMD_RESULT_I2C_ERROR;
}

static NFC_CMD_Result_t nfc_cmd_read_packet_fixed(NFC_CMD_Handle_t *hcmd,
                                                  NFC_CMD_Packet_t *pkt)
{
    NFC_Result_t ret;

    if ((hcmd == NULL) || (pkt == NULL))
    {
        return NFC_CMD_RESULT_INVALID_PARAM;
    }

    (void)memset(pkt, 0, sizeof(*pkt));

    ret = NFC_NTP53321_ReadBlock(hcmd->hntag,
                                 NFC_SRAM_UCMD_CMD_BLOCK,
                                 pkt->cmd);
    if (ret != NFC_RESULT_OK)
    {
        APP_LOGE("NFC", "UCMD read cmd failed blk=0x%04X ret=%d",
                 (unsigned int)NFC_SRAM_UCMD_CMD_BLOCK,
                 (int)ret);
        return NFC_CMD_RESULT_I2C_ERROR;
    }

    ret = NFC_NTP53321_ReadMultiBlock(hcmd->hntag,
                                      NFC_SRAM_UCMD_PAYLOAD_BLOCK_START,
                                      pkt->payload,
                                      NFC_CMD_FIXED_PAYLOAD_BLOCKS);
    if (ret != NFC_RESULT_OK)
    {
        APP_LOGE("NFC", "UCMD read payload failed blk=0x%04X ret=%d",
                 (unsigned int)NFC_SRAM_UCMD_PAYLOAD_BLOCK_START,
                 (int)ret);
        return NFC_CMD_RESULT_I2C_ERROR;
    }

    pkt->payload_len = NFC_CMD_MAX_PAYLOAD;

    APP_LOGI("NFC", "UCMD cmd=%02X %02X %02X %02X payload0=%02X %02X %02X %02X",
             (unsigned int)pkt->cmd[0],
             (unsigned int)pkt->cmd[1],
             (unsigned int)pkt->cmd[2],
             (unsigned int)pkt->cmd[3],
             (unsigned int)pkt->payload[0],
             (unsigned int)pkt->payload[1],
             (unsigned int)pkt->payload[2],
             (unsigned int)pkt->payload[3]);
    return NFC_CMD_RESULT_OK;
}

static NFC_CMD_Result_t nfc_cmd_write_response_payload(NFC_CMD_Handle_t *hcmd,
                                                       const uint8_t *p_payload,
                                                       uint8_t payloadLen,
                                                       uint8_t *p_writtenBlocks)
{
    uint8_t blockCount;
    uint8_t raw[NFC_CMD_MAX_RESULT];
    NFC_Result_t ret;

    if ((hcmd == NULL) || (p_writtenBlocks == NULL))
    {
        return NFC_CMD_RESULT_INVALID_PARAM;
    }
    if (payloadLen > NFC_CMD_MAX_RESULT)
    {
        return NFC_CMD_RESULT_INVALID_LEN;
    }

    (void)memset(raw, 0, sizeof(raw));
    if ((p_payload != NULL) && (payloadLen != 0U))
    {
        (void)memcpy(raw, p_payload, payloadLen);
    }

    APP_LOGI("FSM",
             "trace nfc respayload raw blk=0x%04X len=%u bytes=%02X %02X %02X %02X",
             (unsigned int)NFC_SRAM_UCMD_PAYLOAD_BLOCK_START,
             (unsigned int)payloadLen,
             (unsigned int)raw[0],
             (unsigned int)raw[1],
             (unsigned int)raw[2],
             (unsigned int)raw[3]);

    /* [UCMD-COMPACT-DEL 2026-12-17] 22B 길이 기반 압축 해킹 삭제. runtime-info 응답은 현재 27B 고정이고
     *  22B 응답 경로가 없어(p_rsp_len 대입값 0/2/4/5/6/8/9/11/27/37) 실행되지 않는 코드였다.
     *  길이만으로 포맷을 추정하면 향후 다른 22B 응답이 깨진다.
     *  또 이 블록은 App_LogHexDump() 뒤에 있어, 발동했다면 로그에 찍힌 바이트와 SRAM 에 실제로
     *  써진 바이트가 달라진다(로그/실동작 불일치). 포맷 변경은 응답 생성부
     *  (nfc_app_control_command.c)에서 할 것. */

    App_LogHexDump(APP_LOG_LEVEL_DEBUG,
                   "FSM",
                   (const uint8_t *)raw,
                   payloadLen);

    blockCount = nfc_cmd_calc_payload_blocks(payloadLen);
    ret = NFC_NTP53321_WriteMultiBlock(hcmd->hntag,
                                       NFC_SRAM_UCMD_PAYLOAD_BLOCK_START,
                                       raw,
                                       blockCount);
    if (ret != NFC_RESULT_OK)
    {
        APP_LOGE("NFC", "UCMD write payload failed blk=0x%04X ret=%d blocks=%u",
                 (unsigned int)NFC_SRAM_UCMD_PAYLOAD_BLOCK_START,
                 (int)ret,
                 (unsigned int)blockCount);
        return NFC_CMD_RESULT_I2C_ERROR;
    }

    *p_writtenBlocks = blockCount;
    return NFC_CMD_RESULT_OK;
}

static NFC_CMD_Result_t nfc_cmd_publish_response_indicate(NFC_CMD_Handle_t *hcmd,
                                                          uint8_t payloadBlocks)
{
    if (payloadBlocks == 0U)
    {
        payloadBlocks = NFC_CMD_MIN_RESPONSE_BLOCKS;
    }

    return nfc_cmd_write_indicate(hcmd,
                                  NFC_CMD_IND_I2C_TO_NFC_PREFIX,
                                  NFC_CMD_IND_RSP_ADDR,
                                  payloadBlocks,
                                  NFC_CMD_IND_I2C_TO_NFC_SUFFIX);
}

NFC_CMD_Result_t NFC_CMD_Init(NFC_CMD_Handle_t *hcmd,
                              NFC_NTP53321_Handle_t *hntag,
                              NFC_AUTH_Handle_t *hauth)
{
    if ((hcmd == NULL) || (hntag == NULL) || (hauth == NULL))
    {
        return NFC_CMD_RESULT_INVALID_PARAM;
    }

    (void)memset(hcmd, 0, sizeof(*hcmd));
    hcmd->hntag = hntag;
    hcmd->hauth = hauth;
    hcmd->initialized = true;

    (void)nfc_cmd_write_status(hcmd, NFC_CMD_STATUS_IDLE, 0U, 0U, 0U);
    return NFC_CMD_RESULT_OK;
}

NFC_CMD_Result_t NFC_CMD_Process(NFC_CMD_Handle_t *hcmd)
{
    NFC_CMD_Packet_t pkt;
    NfcAppCtrlCmd_t cmd;
    uint8_t rspPayload[NFC_CMD_MAX_RESULT];
    uint8_t rspPayloadLen = 0U;
    uint8_t opStatus = (uint8_t)NFC_APP_CTRL_OP_FAIL;
    uint8_t writtenBlocks = NFC_CMD_MIN_RESPONSE_BLOCKS;
    NFC_CMD_Result_t status;
    uint32_t resetDelayMs;

    if ((hcmd == NULL) || (hcmd->initialized != true) || (hcmd->hntag == NULL) || (hcmd->hauth == NULL))
    {
        return NFC_CMD_RESULT_INVALID_PARAM;
    }

    if ((hcmd->hauth->state != NFC_AUTH_STATE_AUTHENTICATED) ||
        (hcmd->hauth->session.active != true))
    {
        APP_LOGW("NFC", "No authentication state=%lu active=%u",
             (unsigned long)hcmd->hauth->state,
             (unsigned int)(hcmd->hauth->session.active ? 1u : 0u));

        hcmd->cmd_no_auth_count++;

        (void)nfc_cmd_write_response_payload(hcmd, NULL, 0U, &writtenBlocks);
        (void)nfc_cmd_write_status(hcmd, NFC_APP_CTRL_OP_FAIL, 0U, 0U, 0U);
        (void)nfc_cmd_publish_response_indicate(hcmd, writtenBlocks);
        nfc_cmd_wait_sync_read(hcmd);
        return NFC_CMD_RESULT_NOT_AUTH;
    }

    status = nfc_cmd_write_status(hcmd, (uint8_t)NFC_APP_CTRL_OP_BUSY, 0U, 0U, 0U);
    if (status != NFC_CMD_RESULT_OK)
    {
        return status;
    }

    status = nfc_cmd_read_packet_fixed(hcmd, &pkt);
    if (status != NFC_CMD_RESULT_OK)
    {
        (void)nfc_cmd_write_status(hcmd, (uint8_t)NFC_APP_CTRL_OP_STORAGE_FAIL, 0U, 0U, 0U);
        return status;
    }

    (void)memcpy(&cmd, pkt.cmd, sizeof(cmd));
    status = (NFC_CMD_Result_t)NfcAppCtrl_Execute(&cmd,
                                                  pkt.payload,
                                                  rspPayload,
                                                  &rspPayloadLen,
                                                  &opStatus);

    if (status == NFC_CMD_RESULT_OK)
    {
        hcmd->cmd_success_count++;
    }
    else
    {
        hcmd->cmd_fail_count++;
    }

    if (nfc_cmd_write_response_payload(hcmd,
                                       rspPayload,
                                       rspPayloadLen,
                                       &writtenBlocks) != NFC_CMD_RESULT_OK)
    {
        return NFC_CMD_RESULT_I2C_ERROR;
    }

    if (nfc_cmd_write_status(hcmd,
                             opStatus,
                             0U, 0U, 0U) != NFC_CMD_RESULT_OK)
    {
        return NFC_CMD_RESULT_I2C_ERROR;
    }

    if (nfc_cmd_publish_response_indicate(hcmd, writtenBlocks) != NFC_CMD_RESULT_OK)
    {
        return NFC_CMD_RESULT_I2C_ERROR;
    }

    nfc_cmd_wait_sync_read(hcmd);

    if ((status == NFC_CMD_RESULT_OK) && (NfcAppCtrl_ConsumePendingReset() == true))
    {
        resetDelayMs = NfcAppCtrl_GetPendingResetDelayMs();
        if (resetDelayMs != 0U)
        {
            HAL_Delay(resetDelayMs);
        }
        NVIC_SystemReset();
    }

    return status;
}

NFC_CMD_Result_t NFC_CMD_PublishBusyResponse(NFC_CMD_Handle_t *hcmd)
{
    uint8_t writtenBlocks = NFC_CMD_MIN_RESPONSE_BLOCKS;

    if ((hcmd == NULL) || (hcmd->initialized != true) || (hcmd->hntag == NULL))
    {
        return NFC_CMD_RESULT_INVALID_PARAM;
    }

    if (nfc_cmd_write_response_payload(hcmd, NULL, 0U, &writtenBlocks) != NFC_CMD_RESULT_OK)
    {
        return NFC_CMD_RESULT_I2C_ERROR;
    }

    if (nfc_cmd_write_status(hcmd, (uint8_t)NFC_APP_CTRL_OP_BUSY, 0U, 0U, 0U) != NFC_CMD_RESULT_OK)
    {
        return NFC_CMD_RESULT_I2C_ERROR;
    }

    if (nfc_cmd_publish_response_indicate(hcmd, writtenBlocks) != NFC_CMD_RESULT_OK)
    {
        return NFC_CMD_RESULT_I2C_ERROR;
    }

    nfc_cmd_wait_sync_read(hcmd);
    return NFC_CMD_RESULT_OK;
}

void NFC_CMD_PrintStats(NFC_CMD_Handle_t *hcmd)
{
    if (hcmd == NULL)
    {
        return;
    }

    APP_LOGI("NFC", "UCMD stats ok=%lu fail=%lu noauth=%lu init=%u",
             (unsigned long)hcmd->cmd_success_count,
             (unsigned long)hcmd->cmd_fail_count,
             (unsigned long)hcmd->cmd_no_auth_count,
             (unsigned int)(hcmd->initialized ? 1u : 0u));
}
