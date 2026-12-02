#include "gfx.h"
#include "epd_bare.h"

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
