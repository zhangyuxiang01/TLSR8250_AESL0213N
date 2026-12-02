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
/* 局部刷新：窗口按控制器坐标给出（x 0..127 字节对齐，y 0..249），
 * 只搬窗口内的数据，LUT 用 OTP 里的 partial（0x22 0xFF），
 * 不改动窗口外的显存内容，所以调用前控制器不能复位、不能掉电。 */
void EPD_DisplayPartial(int x0, int x1, int y0, int y1,
                        const uint8_t *bw, const uint8_t *red);
void EPD_DeInit(void);

#endif
