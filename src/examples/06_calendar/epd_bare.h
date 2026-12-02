#ifndef __EPD_BARE_H__
#define __EPD_BARE_H__

#include <stdint.h>

#define EPD_BUSY_TIMEOUT_MS 30000

int  EPD_ReadBusyRaw(void);
int  EPD_GetBusyTicks(void);
void EPD_InitGpio(void);
void EPD_Reset(void);
void EPD_Init(void);
void EPD_Display(const uint8_t *bw, const uint8_t *red);
void EPD_DeInit(void);

#endif
