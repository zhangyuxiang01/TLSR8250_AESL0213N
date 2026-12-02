#pragma once
/* 14x14 汉字点阵，每字 14 行 x 2 字节（高位在左） */
#define CJK14_W 14
extern const unsigned short cjk14_uni[];
extern const unsigned char cjk14_bits[][28];
extern const unsigned char cjk14_count;
