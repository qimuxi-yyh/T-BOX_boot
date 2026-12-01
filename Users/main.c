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

    printf("\r\n==============================================\r\n");
    printf("   STM32F103 T-Box Bootloader (Step 5.2)\r\n");
    printf("   Build: %s %s | Core: %u MHz\r\n",
           __DATE__, __TIME__, (unsigned)(SystemCoreClock / 1000000U));
    printf("   BOOT_REQ (PB0) = %s\r\n", Boot_IsReqPinActive() ? "ACTIVE (LOW)" : "IDLE (HIGH)");
    printf("==============================================\r\n");

    static TBox_Parser_t s_parser;
    static TBox_Frame_t  s_rx_frame;
    static uint8_t       s_tx_buf[64];
    TBox_Parser_Init(&s_parser);

    uint32_t last_led_tick = HAL_GetTick();
    uint8_t  tx_seq = 0;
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
                if (s_rx_frame.cmd == CMD_OTA_HELLO)
                {
                    Ota_AckPayload_t ack = {0};
                    ack.req_cmd        = CMD_OTA_HELLO;
                    ack.req_seq        = s_rx_frame.seq;
                    ack.status         = OTA_ACK_OK;
                    ack.session_id     = 0;
                    ack.next_offset    = 0;
                    ack.boot_proto_ver = OTA_BOOT_PROTO_VER;

                    uint16_t tx_len = TBox_Encode(CMD_OTA_ACK, tx_seq++, &ack,
                                                  sizeof(ack), s_tx_buf, sizeof(s_tx_buf));
                    Boot_Uart1_SendBuf(s_tx_buf, tx_len);
                    printf("[BOOT] RX OTA_HELLO (seq=%u) -> Replied OTA_ACK\r\n", s_rx_frame.seq);
                }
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
