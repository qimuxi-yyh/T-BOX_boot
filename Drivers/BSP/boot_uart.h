#ifndef __BOOT_UART_H
#define __BOOT_UART_H

#include <stdint.h>
#include <stdbool.h>

void Boot_Uart1_Init(uint32_t baudrate);
void Boot_Uart1_DeInit(void);
bool Boot_Uart1_ReadByte(uint8_t *out_byte);
void Boot_Uart1_SendBuf(const uint8_t *buf, uint16_t len);

#endif /* __BOOT_UART_H */
