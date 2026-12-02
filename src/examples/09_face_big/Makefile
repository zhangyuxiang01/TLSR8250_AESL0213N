TARGET = face_big

SRCS = main.c gfx.c lunar.c u8g2_font.c font_u8g2.c epd_bare.c display_bare.c

CFLAGS += -DBUILD_EPOCH=$(shell expr `date +%s` + $(or $(EPOCH_ADJ),0)) -DFACE=1 \
          -DCLOCK_TICK_HZ=$(or $(TICK_HZ),2000000)

include ../common/baremetal.mk
