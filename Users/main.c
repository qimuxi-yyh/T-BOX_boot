#include "stm32f1xx_hal.h"
#include "usart2.h"
#include "bsp_led.h"
#include "boot_uart.h"
#include "tbox_protocol.h"
#include "ota_metadata.h"
#include <stdio.h>
#include <string.h>

static void SystemClock_Config(void);
static void Boot_ReqPin_Init(void);
static bool Boot_IsReqPinActive(void);

int main(void)
{
    HAL_Init();
    SystemClock_Config();

    USART2_Init(115200);
    BSP_LED_Init();
    Boot_ReqPin_Init();
    Boot_Uart1_Init(115200);

    bool force_boot = Boot_IsReqPinActive();

    printf("\r\n==============================================\r\n");
    printf("   STM32F103 T-Box Bootloader (Step 5.2)\r\n");
    printf("   Build: %s %s | Core: %u MHz\r\n",
           __DATE__, __TIME__, (unsigned)(SystemCoreClock / 1000000U));
    printf("   BOOT_REQ (PB0) = %s\r\n", Boot_IsReqPinActive() ? "ACTIVE (LOW)" : "IDLE (HIGH)");
    printf("==============================================\r\n");

    /* 1. 尝试校验并跳转 App（若满足条件，此函数不会返回） */
    Boot_Jump_TryApp(force_boot);

    /* 2. 未跳转则留在 IAP 升级/恢复模式 */

    static TBox_Parser_t s_parser;
    static TBox_Frame_t  s_rx_frame;
    TBox_Parser_Init(&s_parser);

    uint32_t last_led_tick = HAL_GetTick();
    uint8_t  rx_byte = 0;

    printf("[BOOT] Waiting for IAP commands on USART1...\r\n");

    while(1)
    {
        /* 1. 200ms 快闪 PC13，直观表明处于 Bootloader 模式 */
        if (HAL_GetTick() - last_led_tick >= 200U)
        {
            last_led_tick = HAL_GetTick();
            BSP_LED_Toggle();
        }

        /* 2. 轮询 USART1 喂入 FSM 协议状态机 */
        if (Boot_Uart1_ReadByte(&rx_byte))
        {
            if (TBox_Parser_Feed(&s_parser, rx_byte, &s_rx_frame))
            {
                Boot_IAP_HandleFrame(&s_rx_frame);
            }
        }
    }
}

/* PB0 配置为上拉输入：拉低（接地）时强制停留在 Bootloader */
static void Boot_ReqPin_Init(void)
{
    __HAL_RCC_GPIOB_CLK_ENABLE();

    GPIO_InitTypeDef gpio = {0};
    gpio.Pin  = GPIO_PIN_0;
    gpio.Mode = GPIO_MODE_INPUT;
    gpio.Pull = GPIO_PULLUP;
    HAL_GPIO_Init(GPIOB, &gpio);
}

static bool Boot_IsReqPinActive(void)
{
    return (HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_0) == GPIO_PIN_RESET);
}

static void SystemClock_Config(void)
{
    RCC_OscInitTypeDef RCC_Osc = {0};
    RCC_ClkInitTypeDef RCC_Clk = {0};

    RCC_Osc.OscillatorType = RCC_OSCILLATORTYPE_HSE;
    RCC_Osc.HSEState       = RCC_HSE_ON;
    RCC_Osc.HSEPredivValue = RCC_HSE_PREDIV_DIV1;
    RCC_Osc.HSIState       = RCC_HSI_ON;
    RCC_Osc.PLL.PLLState   = RCC_PLL_ON;
    RCC_Osc.PLL.PLLSource  = RCC_PLLSOURCE_HSE;
    RCC_Osc.PLL.PLLMUL     = RCC_PLL_MUL9;
    if (HAL_RCC_OscConfig(&RCC_Osc) != HAL_OK) { while (1) {} }

    RCC_Clk.ClockType      = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK |
                             RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    RCC_Clk.SYSCLKSource   = RCC_SYSCLKSOURCE_PLLCLK;
    RCC_Clk.AHBCLKDivider  = RCC_SYSCLK_DIV1;
    RCC_Clk.APB1CLKDivider = RCC_HCLK_DIV2;
    RCC_Clk.APB2CLKDivider = RCC_HCLK_DIV1;
    if (HAL_RCC_ClockConfig(&RCC_Clk, FLASH_LATENCY_2) != HAL_OK) { while (1) {} }
}
