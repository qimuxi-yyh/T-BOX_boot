#ifndef __BOOT_IAP_H
#define __BOOT_IAP_H

#include "tbox_protocol.h"

/* 处理一帧完整的 IAP 命令报文 (0x30 ~ 0x33) */
void Boot_IAP_HandleFrame(const TBox_Frame_t *frame);

#endif /* __BOOT_IAP_H */