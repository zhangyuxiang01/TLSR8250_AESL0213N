/* PC 预览器：把 face 版面的显存 dump 成 PBM，不跑主循环
 * 编译（MinGW）：
 *   gcc -o preview.exe -DFACE=7 -I tools/preview -I src/examples/09_face_big \
 *       tools/preview/preview.c src/examples/09_face_big/gfx.c \
 *       src/examples/09_face_big/lunar.c src/examples/09_face_big/u8g2_font.c \
 *       src/examples/09_face_big/font_u8g2.c src/examples/09_face_big/cjk14.c
 */
#include <stdio.h>
#include <stdint.h>

volatile uint32_t g_reg_tmr0_tick = 0;
volatile uint32_t g_dummy32 = 0;
volatile uint16_t g_dummy16 = 0;
volatile uint8_t  g_dummy8 = 0;

#define main fw_main
#include "main.c"
#undef main

void display_present(void) { }
/* 裸机刷屏接口在 PC 上不需要 */
void EPD_InitGpio(void) { }
void EPD_Reset(void) { }
void EPD_Init(void) { }
void EPD_DeInit(void) { }

/* 固定一个时间，方便对比 */
#define PREVIEW_EPOCH 1796140800u   /* 2026-12-01 21:20 左右 */

int main(int argc, char **argv) {
    const char *out = (argc > 1) ? argv[1] : "preview.pbm";

    gfx_clear(GFX_WHITE);
    g_reg_tmr0_tick = 0;

#if FACE == 7
    draw_face7();
#elif FACE == 5
    draw_face5();
#elif FACE == 6
    {
        unsigned int local = PREVIEW_EPOCH + (unsigned int)(CFG_TZ_HOURS * 3600);
        long days = (long)(local / 86400u);
        int y, m, d;
        civil_from_days(days, &y, &m, &d);
        draw_face6(y, m, d, days);
    }
#elif FACE == 4
    draw_face4();
#else
    {
        unsigned int local = PREVIEW_EPOCH + (unsigned int)(CFG_TZ_HOURS * 3600);
        long days = (long)(local / 86400u);
        int sec = (int)(local % 86400u);
        int y, m, d;
        civil_from_days(days, &y, &m, &d);
        draw_face1(y, m, d, days, sec / 3600, (sec / 60) % 60);
    }
#endif

    /* 复刻 display_present() 的送屏处理：左右镜像 -> 左移 6 -> 黑白反相 */
    /* 物理玻璃相对逻辑显存是左右镜像的，送屏时已经镜像回来；
       预览直接按逻辑坐标出图即可 */
    /* 预览不反相：这里的 1 就是黑 */

    FILE *f = fopen(out, "wb");
    if (!f) return 1;
    fprintf(f, "P4\n%d %d\n", GFX_W, GFX_H);
    /* gfx_bw 位=1 表示黑，PBM 里 1=黑，直接输出 */
    fwrite(gfx_bw, 1, GFX_PLANE_BYTES, f);
    fclose(f);
    /* 红色图层单独输出一份，便于在 PC 上还原三色效果 */
    {
        char rn[512];
        snprintf(rn, sizeof(rn), "%s.red.pbm", out);
        FILE *g = fopen(rn, "wb");
        if (g) {
            fprintf(g, "P4\n%d %d\n", GFX_W, GFX_H);
            fwrite(gfx_red, 1, GFX_PLANE_BYTES, g);
            fclose(g);
        }
    }
    printf("wrote %s\n", out);
    return 0;
}
