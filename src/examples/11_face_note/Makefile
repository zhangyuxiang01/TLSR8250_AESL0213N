TARGET = face_note

SRCS = main.c gfx.c lunar.c u8g2_font.c font_u8g2.c epd_bare.c display_bare.c cjk14.c

CFLAGS += -DBUILD_EPOCH=$(shell date +%s) -DFACE=3

include ../common/baremetal.mk
