#ifndef __BOOT_META_H
#define __BOOT_META_H

#include <stdint.h>
#include <stdbool.h>
#include "ota_metadata.h"

/* 读取 A/B 两页中 generation 最大的合法记录；返回所在页地址，无有效记录返回 0 */
uint32_t Boot_Meta_ReadLatest(Ota_Record_t *out_rec);

/* 向备用页原子写入一条新状态记录（两阶段提交：先写主体，最后写 0x5AA5） */
bool Boot_Meta_SaveState(uint16_t new_state, uint32_t session_id,
                         uint32_t fw_ver, uint32_t img_size, uint32_t img_crc);


#endif /* __BOOT_META_H */