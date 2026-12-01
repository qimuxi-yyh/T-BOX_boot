#ifndef __BOOT_FLASH_H
#define __BOOT_FLASH_H

#include <stdint.h>
#include <stdbool.h>

/* 擦除指定地址起的连续 num_pages 页（受安全边界保护，禁止擦除 Bootloader 区） */
bool Boot_Flash_ErasePages(uint32_t start_addr, uint32_t num_pages);


/* 按半字写入数据并立即回读校验（末字节若为奇数长度自动补 0xFF） */
bool Boot_Flash_WriteHalfWords(uint32_t dest_addr, const uint8_t *data, uint32_t len);

/* 单笔写入 1 个半字（用于元数据两阶段原子提交尾标 0x5AA5） */
bool Boot_Flash_WriteSingleHalfWord(uint32_t dest_addr, uint16_t halfword);


#endif /* __BOOT_FLASH_H */