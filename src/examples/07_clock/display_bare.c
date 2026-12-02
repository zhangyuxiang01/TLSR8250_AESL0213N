#include "gfx.h"
#include "epd_bare.h"

#define PART_MAX_ROWS 80

/* 屏上第 p 列对应显存里的第 121-p 列（flip_x 后左移 6 的结果），
 * 显存 c > 121 的内容在玻璃外，丢弃。 */
static unsigned char pbw[PART_MAX_ROWS * (GFX_W / 8)];
static unsigned char pred[PART_MAX_ROWS * (GFX_W / 8)];

void display_present_partial(int y0, int y1) {
    int rows = y1 - y0 + 1;
    if (rows <= 0 || rows > PART_MAX_ROWS) return;

    for (int r = 0; r < rows; r++) {
        int y = y0 + r;
        unsigned char *ob = pbw + r * (GFX_W / 8);
        unsigned char *orr = pred + r * (GFX_W / 8);
        for (int b = 0; b < GFX_W / 8; b++) { ob[b] = 0xFF; orr[b] = 0x00; }

        for (int p = 0; p < GFX_W; p++) {
            int c = 121 - p;
            if (c < 0 || c >= GFX_W) continue;
            int idx = y * (GFX_W / 8) + (c >> 3);
            unsigned char m = (unsigned char)(0x80 >> (c & 7));
            int bit = (gfx_bw[idx] & m) ? 1 : 0;
            int rbit = (gfx_red[idx] & m) ? 1 : 0;
            if (rbit) bit = 0;
            if (bit) ob[p >> 3] &= (unsigned char)~m;   /* 面板 RAM 0 = 黑 */
            if (rbit) orr[p >> 3] |= m;
        }
    }

    EPD_DisplayPartial(0, 127, y0, y1, pbw, pred);
}

/* 与参考工程 display.c 相同的送屏处理：
 * 左右镜像 -> 左移 6 像素（玻璃在控制器 X 上偏移 6 列）-> BW 反相 -> 红层优先 */
void display_present(void) {
    gfx_flip_x();
    gfx_shift_left_bits(6);

    for (int i = 0; i < GFX_PLANE_BYTES; i++) {
        gfx_bw[i] = (unsigned char)~gfx_bw[i];
    }
    for (int i = 0; i < GFX_PLANE_BYTES; i++) {
        gfx_bw[i] &= (unsigned char)~gfx_red[i];
    }

    EPD_Display(gfx_bw, gfx_red);
}
