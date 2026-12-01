#include "boot_meta.h"
#include "boot_flash.h"
#include "crc32.h"
#include <string.h>
#include <stddef.h>

static bool Meta_IsValid(const Ota_Record_t *rec)
{
    if (rec->magic != OTA_META_MAGIC) return false;
    if (rec->format_ver != OTA_META_FORMAT_VER) return false;
    if (rec->commit_flag != OTA_META_COMMIT_FLAG) return false;

    uint32_t calc = CRC32_Calculate((const uint8_t *)rec, offsetof(Ota_Record_t, record_crc32));
    return (calc == rec->record_crc32);
}

uint32_t Boot_Meta_ReadLatest(Ota_Record_t *out_rec)
{
    const Ota_Record_t *rec_a = (const Ota_Record_t *)OTA_META_PAGE_A_ADDR;
    const Ota_Record_t *rec_b = (const Ota_Record_t *)OTA_META_PAGE_B_ADDR;

    bool valid_a = Meta_IsValid(rec_a);
    bool valid_b = Meta_IsValid(rec_b);

    if (valid_a && valid_b)
    {
        if (rec_a->generation >= rec_b->generation)
        {
            *out_rec = *rec_a;
            return OTA_META_PAGE_A_ADDR;
        }
        else
        {
            *out_rec = *rec_b;
            return OTA_META_PAGE_B_ADDR;
        }
    }
    else if (valid_a)
    {
        *out_rec = *rec_a;
        return OTA_META_PAGE_A_ADDR;
    }
    else if (valid_b)
    {
        *out_rec = *rec_b;
        return OTA_META_PAGE_B_ADDR;
    }
    return 0;
}

bool Boot_Meta_SaveState(uint16_t new_state, uint32_t session_id,
                         uint32_t fw_ver, uint32_t img_size, uint32_t img_crc)
{
    Ota_Record_t old_rec;
    uint32_t cur_addr    = Boot_Meta_ReadLatest(&old_rec);
    uint32_t target_addr = (cur_addr == OTA_META_PAGE_A_ADDR) ? OTA_META_PAGE_B_ADDR : OTA_META_PAGE_A_ADDR;

    Ota_Record_t rec = {0};
    rec.magic        = OTA_META_MAGIC;
    rec.format_ver   = OTA_META_FORMAT_VER;
    rec.state        = new_state;
    rec.generation   = (cur_addr != 0) ? (old_rec.generation + 1U) : 1U;
    rec.session_id   = session_id;
    rec.fw_version   = fw_ver;
    rec.image_size   = img_size;
    rec.image_crc32  = img_crc;
    rec.record_crc32 = CRC32_Calculate((const uint8_t *)&rec, offsetof(Ota_Record_t, record_crc32));
    rec.commit_flag  = OTA_META_COMMIT_FLAG;

    /* 1. 擦除备用页 */
    if (!Boot_Flash_ErasePages(target_addr, 1U)) return false;

    /* 2. 先写入除 commit_flag 之外的前部主体数据 */
    uint32_t body_len = offsetof(Ota_Record_t, commit_flag);
    if (!Boot_Flash_WriteHalfWords(target_addr, (const uint8_t *)&rec, body_len)) return false;

    /* 3. 最后原子写入尾标 0x5AA5 */
    if (!Boot_Flash_WriteSingleHalfWord(target_addr + body_len, rec.commit_flag)) return false;

    return (memcmp((const void *)target_addr, &rec, sizeof(Ota_Record_t)) == 0);
}