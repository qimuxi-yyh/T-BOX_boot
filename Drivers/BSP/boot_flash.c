#include "boot_flash.h"
#include "ota_metadata.h"
#include "stm32f1xx_hal.h"
#include <stdint.h>
#include <string.h>

#define FLASH_END_ADDR  (FLASH_BASE_ADDR + 64UL * 1024UL)


/* 安全护栏：只允许擦写 App 区与 A/B 元数据区，死守前 12KB Bootloader！ */
static bool Flash_IsWritableRange(uint32_t addr, uint32_t len)
{
    if (len == 0)
        return false;
    if (addr < APP_START_ADDR)
        return false;
    if (addr + len > FLASH_END_ADDR)
        return false;

    return true;
}

bool Boot_Flash_ErasePages(uint32_t start_addr, uint32_t num_pages)
{
    if (num_pages == 0 || (start_addr % FLASH_PAGE_SIZE_BYTES) != 0)
    {
        return false;
    }
    if (!Flash_IsWritableRange(start_addr, num_pages * FLASH_PAGE_SIZE_BYTES))
    {
        return false;
    }

    HAL_FLASH_Unlock();

    FLASH_EraseInitTypeDef erase = {0};
    uint32_t page_err = 0;
    erase.TypeErase = FLASH_TYPEERASE_PAGES;
    erase.PageAddress = start_addr;
    erase.NbPages = num_pages;

    HAL_StatusTypeDef st = HAL_FLASHEx_Erase(&erase, &page_err);
    HAL_FLASH_Lock();
    return (st == HAL_OK);
}

bool Boot_Flash_WriteHalfWords(uint32_t dest_addr,  const uint8_t *data, uint32_t len)
{
    if (data == NULL || (dest_addr & 1) != 0)
    {
        return false;
    }
    if (!Flash_IsWritableRange(dest_addr, len))
    {
        return false;
    }

    HAL_FLASH_Unlock();
    for (uint32_t i = 0; i < len; i += 2U)
    {
        uint16_t hw = data[i];
        if (i + 1U < len)
        {
            hw |= ((uint16_t)data[i + 1U] << 8);
        }
        else
        {
            hw |= 0xFF00U; // 末包奇数长度补 0xFF
        }

        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, dest_addr + i, hw) != HAL_OK)
        {
            HAL_FLASH_Lock();
            return false;
        }
    }
    HAL_FLASH_Lock();
    /* 4. 写完立刻回读一致性校验 */
    return (memcmp((const void *)dest_addr, data, len) == 0);
}

bool Boot_Flash_WriteSingleHalfWord(uint32_t dest_addr, uint16_t halfword)
{
    if ((dest_addr & 1U) != 0)
    {
        return false;
    }
    if (!Flash_IsWritableRange(dest_addr, 2U))
    {
        return false;
    }

    HAL_FLASH_Unlock();
    HAL_StatusTypeDef st = HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, dest_addr, halfword);
    HAL_FLASH_Lock();

    if (st != HAL_OK) return false;
    return (*(volatile uint16_t *)dest_addr == halfword);
}