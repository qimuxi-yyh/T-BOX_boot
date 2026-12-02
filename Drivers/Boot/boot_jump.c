#include "boot_jump.h"
#include "boot_meta.h"
#include "boot_uart.h"
#include "ota_metadata.h"
#include "crc32.h"
#include "stm32f1xx_hal.h"
#include <stdio.h>


typedef void (*pAppEntry_t)(void);

bool Boot_Jump_VerifyImage(uint32_t image_size, uint32_t expected_crc32)
{
    if (image_size < 16U || image_size > APP_MAX_SIZE)
    {
        printf("[BOOT] Verify FAIL: invalid size (%u)\r\n", (unsigned)image_size);
        return false;
    }

    uint32_t app_msp = *(volatile uint32_t *)(APP_START_ADDR);
    uint32_t app_reset = *(volatile uint32_t *)(APP_START_ADDR + 4);

    /* 1. 栈顶必须落在 20KB SRAM 合法区间且 4 字节对齐 */
    if (app_msp < 0x20000000UL || app_msp > 0x20005000UL || (app_msp & 3U) != 0) /*(app_msp & 3U)用来判断是否4字节对齐*/
    {
        printf("[BOOT] Verify FAIL: bad MSP=0x%08X\r\n", (unsigned)app_msp);
        return false;
    }

    /* 2. 复位向量必须带 Thumb 位 (bit0 == 1) 且落在 App 区内 */
    if ((app_reset & 1U) == 0 ||
        (app_reset & ~1UL) < APP_START_ADDR ||
        (app_reset & ~1UL) >= (APP_START_ADDR + APP_MAX_SIZE))
    {
        printf("[BOOT] Verify FAIL: bad ResetVec=0x%08X\r\n", (unsigned)app_reset);
        return false;
    }

    /* 3. 整包 CRC32 校验 */
    uint32_t calc_crc = CRC32_Calculate((const uint8_t *)APP_START_ADDR, image_size);
    if (calc_crc != expected_crc32)
    {
        printf("[BOOT] Verify FAIL: CRC32 mismatch (calc=0x%08X, exp=0x%08X)\r\n",
               (unsigned)calc_crc, (unsigned)expected_crc32);
        return false;
    }

    return true;

}

static void Execute_Jump(void)
{
    uint32_t app_msp = *(volatile uint32_t *)(APP_START_ADDR);
    uint32_t app_reset = *(volatile uint32_t *)(APP_START_ADDR + 4);

    pAppEntry_t app_entry = (pAppEntry_t)app_reset;
    printf("[BOOT] Jumping to App @ 0x%08X (MSP=0x%08X)...\r\n\r\n",
           (unsigned)APP_START_ADDR, (unsigned)app_msp);
    HAL_Delay(20);

    /*关总中断，清理Systick与全部的NVIC中断*/
    __disable_irq();
    SysTick->CTRL = 0;
    SysTick->LOAD = 0;
    SysTick->VAL = 0;
    for(uint32_t i = 0; i < 8; i++)
    {
        NVIC->ICER[i] = 0xFFFFFFFFUL;
        NVIC->ICPR[i] = 0xFFFFFFFFUL;
    }

    /*卸载bootloader外设*/
    Boot_Uart1_DeInit();
    HAL_DeInit();

    /*重定位向量表并恢复中断使能态*/
    SCB->VTOR = APP_START_ADDR;
    __DSB();
    __ISB();
    __enable_irq();

    /*切换主栈指针并跳入app*/
    __set_MSP(app_msp);
    app_entry();

    while (1) {}
}

void Boot_Jump_TryApp(bool force_stay_boot)
{
    if (force_stay_boot)
    {
        printf("[BOOT] BOOT_REQ active -> Stay in Bootloader.\r\n");
        return;
    }

    Ota_Record_t rec;
    uint32_t addr = Boot_Meta_ReadLatest(&rec);
    if(addr == 0)
    {
        printf("[BOOT] No valid OTA record -> Stay in Bootloader.\r\n");
        return;
    }
    printf("[BOOT] Record @ 0x%08X: gen=%u, state=%u, ver=0x%08X, size=%u\r\n",
           (unsigned)addr, (unsigned)rec.generation, (unsigned)rec.state,
           (unsigned)rec.fw_version, (unsigned)rec.image_size);
    
    if (rec.state == OTA_STATE_WRITING)
    {
        printf("[BOOT] Last upgrade interrupted (WRITING) -> Recovery mode.\r\n");
        return;
    }

    if (rec.state == OTA_STATE_TRIAL)
    {
        printf("[BOOT] Last trial firmware did NOT confirm -> Recovery mode.\r\n");
        return;
    }

    if (rec.state == OTA_STATE_PENDING || rec.state == OTA_STATE_CONFIRMED)
    {
        if (!Boot_Jump_VerifyImage(rec.image_size, rec.image_crc32))
        {
            printf("[BOOT] App integrity check failed -> Recovery mode.\r\n");
            return;
        }

        if (rec.state == OTA_STATE_PENDING)
        {
            printf("[BOOT] First boot of new firmware -> Marking TRIAL...\r\n");
            if (!Boot_Meta_SaveState(OTA_STATE_TRIAL, rec.session_id, rec.fw_version,
                                     rec.image_size, rec.image_crc32))
            {
                printf("[BOOT] Failed to commit TRIAL state!\r\n");
                return;
            }
        }

        Execute_Jump();
    }
}