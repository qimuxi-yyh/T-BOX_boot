#include "boot_iap.h"
#include "boot_flash.h"
#include "boot_meta.h"
#include "boot_jump.h"
#include "boot_uart.h"
#include "ota_metadata.h"
#include "stm32f1xx_hal.h"
#include <string.h>
#include <stdio.h>

typedef struct 
{
    bool active;  //前是否正处于有效的升级会话中
    uint32_t session_id;//升级包id
    uint32_t fw_version;//版本号
    uint32_t image_size;//bin文件的总大小
    uint32_t image_crc32;
    uint32_t next_offset;

}Boot_IapSession_t;

static Boot_IapSession_t s_session = {0};
static uint8_t s_tx_buf[64];
static uint8_t s_tx_seq = 0;

static void Send_Ack(uint8_t req_cmd, uint8_t req_seq, uint8_t status, uint32_t session_id, uint32_t next_offset)
{
    Ota_AckPayload_t ack = {0};
    ack.req_cmd = req_cmd;
    ack.req_seq = req_seq;
    ack.status = status;
    ack.session_id = session_id;
    ack.next_offset = next_offset;
    ack.boot_proto_ver = OTA_BOOT_PROTO_VER;

    uint16_t tx_len = TBox_Encode(CMD_OTA_ACK, s_tx_seq++, &ack, sizeof(ack), s_tx_buf, sizeof(s_tx_buf));

    Boot_Uart1_SendBuf(s_tx_buf, tx_len);
}


void Boot_IAP_HandleFrame(const TBox_Frame_t *frame)
{
    switch(frame->cmd)
    {
        case CMD_OTA_HELLO:
        {
            Send_Ack(CMD_OTA_HELLO, frame->seq, OTA_ACK_OK, s_session.active ? s_session.session_id : 0, s_session.active ? s_session.next_offset : 0);
            printf("[IAP]HELLO(seq=%u)\r\n", frame->seq);
            break;  
        }
        case CMD_OTA_BEGIN:
        {
            if (frame->len != sizeof(Ota_BeginPayload_t))
            {
                Send_Ack(CMD_OTA_BEGIN, frame->seq, OTA_ACK_ERR_PARAM, 0, 0);
                break;

            }
            const Ota_BeginPayload_t *req = (const Ota_BeginPayload_t *)frame->payload;

            if(req->board_id != TBOX_BOARD_ID || req->image_size == 0 || req->image_size > APP_MAX_SIZE)
            {
                printf("[IAP]BEGIN reject: board=0x%4x, size = %u\r\n", req->board_id, (unsigned)req->image_size);
                Send_Ack(CMD_OTA_BEGIN, frame->seq, OTA_ACK_ERR_PARAM, req->session_id, 0);
                break;
            }

            /* 幂等保护：同一会话重复 BEGIN 不重擦 */
            if (s_session.active && s_session.session_id == req->session_id)
            {
                Send_Ack(CMD_OTA_BEGIN, frame->seq, OTA_ACK_OK, s_session.session_id, s_session.next_offset);
                break;
            }
            printf("[IAP]BEGIN: sid=%u, ver=0x%08X, size=%u, crc=0x%08X\r\n", (unsigned)req->session_id, (unsigned)req->fw_version, (unsigned)req->image_size, (unsigned)req->image_crc32);

            /* 先落盘 WRITING，再擦除 App 区 */
            if (!Boot_Meta_SaveState(OTA_STATE_WRITING, req->session_id, req->fw_version, req->image_size, req->image_crc32))
            {
                Send_Ack(CMD_OTA_BEGIN, frame->seq, OTA_ACK_ERR_FLASH, req->session_id, 0);
                break;
            }

            uint32_t pages = (req->image_size + FLASH_PAGE_SIZE_BYTES - 1) / FLASH_PAGE_SIZE_BYTES;
            if (!Boot_Flash_ErasePages(APP_START_ADDR, pages))
            {
                Send_Ack(CMD_OTA_BEGIN, frame->seq, OTA_ACK_ERR_FLASH, req->session_id, 0);
                break;
            }

            s_session.active = true;
            s_session.session_id = req->session_id;
            s_session.fw_version = req->fw_version;
            s_session.image_size = req->image_size;
            s_session.image_crc32 = req->image_crc32;
            s_session.next_offset = 0;

            Send_Ack(CMD_OTA_BEGIN, frame->seq, OTA_ACK_OK, s_session.session_id, 0);
            printf("[IAP] Erase OK (%u pages), ready for DATA.\r\n", (unsigned)pages);
            break;
        }
        case CMD_OTA_DATA:
        {
            if (frame->len <= sizeof(Ota_DataHeader_t))
            {
                Send_Ack(CMD_OTA_DATA, frame->seq, OTA_ACK_ERR_PARAM,0 , 0);
                break;
            }
            const Ota_DataHeader_t *hdr = (const Ota_DataHeader_t *)frame->payload;
            const uint8_t *data_ptr = frame->payload + sizeof(Ota_DataHeader_t);
            uint16_t data_len = frame->len - (uint16_t)sizeof(Ota_DataHeader_t);
            if (!s_session.active || hdr->session_id != s_session.session_id)
            {
                Send_Ack(CMD_OTA_DATA, frame->seq, OTA_ACK_ERR_STATE,
                         s_session.session_id, s_session.next_offset);
                break;
            }

            if (data_len == 0 || data_len > 128U || (hdr->offset + data_len) > s_session.image_size)
            {
                Send_Ack(CMD_OTA_DATA, frame->seq, OTA_ACK_ERR_OFFSET,
                         s_session.session_id, s_session.next_offset);
                break;
            }

            /* 重传包兼容：若已写过且内容完全一致，直接 ACK 放行 */
            if (hdr->offset + data_len <= s_session.next_offset)
            {
                uint8_t st = (memcmp((const void *)(APP_START_ADDR + hdr->offset), data_ptr, data_len) == 0)
                             ? OTA_ACK_OK : OTA_ACK_ERR_OFFSET;
                Send_Ack(CMD_OTA_DATA, frame->seq, st, s_session.session_id, s_session.next_offset);
                break;
            }

            /* 严禁跳偏移写入 */
            if (hdr->offset != s_session.next_offset)
            {
                Send_Ack(CMD_OTA_DATA, frame->seq, OTA_ACK_ERR_OFFSET,
                         s_session.session_id, s_session.next_offset);
                break;
            }

            if (!Boot_Flash_WriteHalfWords(APP_START_ADDR + hdr->offset, data_ptr, data_len))
            {
                Send_Ack(CMD_OTA_DATA, frame->seq, OTA_ACK_ERR_FLASH, s_session.session_id, s_session.next_offset);
                break;
            }

            s_session.next_offset += data_len;
            Send_Ack(CMD_OTA_DATA, frame->seq, OTA_ACK_OK, s_session.session_id, s_session.next_offset);
            break;
        }
        case CMD_OTA_END:
        {
            if (frame->len != sizeof(Ota_EndPayload_t))
            {
                Send_Ack(CMD_OTA_END, frame->seq, OTA_ACK_ERR_PARAM, 0, 0);
                break;
            }
            const Ota_EndPayload_t *req = (const Ota_EndPayload_t *)frame->payload;

            if (!s_session.active || req->session_id != s_session.session_id)
            {
                Send_Ack(CMD_OTA_END, frame->seq, OTA_ACK_ERR_STATE,
                         s_session.session_id, s_session.next_offset);
                break;
            }

            if (s_session.next_offset != s_session.image_size ||
                !Boot_Jump_VerifyImage(s_session.image_size, s_session.image_crc32))
            {
                Send_Ack(CMD_OTA_END, frame->seq, OTA_ACK_ERR_VERIFY,
                         s_session.session_id, s_session.next_offset);
                break;
            }

            /* 全部校验通过 -> 提交 PENDING */
            if (!Boot_Meta_SaveState(OTA_STATE_PENDING, s_session.session_id,
                                     s_session.fw_version, s_session.image_size, s_session.image_crc32))
            {
                Send_Ack(CMD_OTA_END, frame->seq, OTA_ACK_ERR_FLASH,
                         s_session.session_id, s_session.next_offset);
                break;
            }

            Send_Ack(CMD_OTA_END, frame->seq, OTA_ACK_OK,
                     s_session.session_id, s_session.next_offset);

            printf("[IAP] END OK! Image verified & PENDING committed. Rebooting...\r\n");
            HAL_Delay(50);
            NVIC_SystemReset();
            break;
            
        }
        default:
            break;
    }
}