#include "boot_uart.h"
#include "stm32f1xx_hal.h"

static UART_HandleTypeDef s_boot_huart1;

void Boot_Uart1_Init(uint32_t baudrate)
{
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_USART1_CLK_ENABLE();

    GPIO_InitTypeDef gpio = {0};
    gpio.Pin = GPIO_PIN_9; // TX
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(GPIOA, &gpio);

    /* PA10 -> RX (上拉输入，防止悬空引入干扰) */
    gpio.Pin = GPIO_PIN_10; // RX
    gpio.Mode = GPIO_MODE_INPUT;
    gpio.Pull = GPIO_PULLUP;
    HAL_GPIO_Init(GPIOA, &gpio);

    s_boot_huart1.Instance = USART1;
    s_boot_huart1.Init.BaudRate = baudrate;
    s_boot_huart1.Init.WordLength = UART_WORDLENGTH_8B;
    s_boot_huart1.Init.StopBits = UART_STOPBITS_1;
    s_boot_huart1.Init.Parity = UART_PARITY_NONE;
    s_boot_huart1.Init.Mode = UART_MODE_TX_RX;
    s_boot_huart1.Init.HwFlowCtl = UART_HWCONTROL_NONE;
    s_boot_huart1.Init.OverSampling = UART_OVERSAMPLING_16;
    HAL_UART_Init(&s_boot_huart1);
}

void Boot_Uart1_DeInit(void)
{
    HAL_UART_DeInit(&s_boot_huart1);
    __HAL_RCC_USART1_CLK_DISABLE();
}


/* 非阻塞读取 1 字节，并自动清除可能的溢出错误 ORE */
bool Boot_Uart1_ReadByte(uint8_t *out_byte)
{
    uint32_t sr = USART1->SR;
    if(sr & (USART_SR_ORE | USART_SR_FE | USART_SR_NE))
    {
        volatile uint32_t dummy = USART1->DR;
        (void)dummy;
        return false;
    }

    if (sr & USART_SR_RXNE)
    {
        *out_byte = (uint8_t)(USART1->DR & 0xFFU);
        return true;
    }
    return false;
}

void Boot_Uart1_SendBuf(const uint8_t *buf, uint16_t len)
{
    if (buf == NULL || len == 0) return;

    HAL_UART_Transmit(&s_boot_huart1, (uint8_t *)buf, len, 200);

    /* 等待最后一个停止位完全发出，防止后续复位截断 ACK */
    while (__HAL_UART_GET_FLAG(&s_boot_huart1, UART_FLAG_TC) == RESET) {}
}
