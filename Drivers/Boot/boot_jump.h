#ifndef __BOOT_JUMP_H
#define __BOOT_JUMP_H

#include <stdint.h>
#include <stdbool.h>


/* 校验 App 镜像：栈顶 MSP + Thumb 复位向量 + 整包 CRC32 */
bool Boot_Jump_VerifyImage(uint32_t image_size, uint32_t expected_crc32);

/* 按 A/B 状态决策是否跳转 App；若满足条件则永不返回，否则返回停留在 Bootloader */
void Boot_Jump_TryApp(bool force_stay_boot);








#endif /* __BOOT_JUMP_H */