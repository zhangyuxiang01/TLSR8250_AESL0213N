INCLUDE_PATHS += -I$(PROJECT_PATH)/src
OUT_DIR += /src

# 走时校准：make DRIFT_PPM=2564（正数=设备偏慢、把时间补快）
GCC_FLAGS += -DTIME_DRIFT_PPM=$(or $(DRIFT_PPM),0)

OBJS += \
$(OUT_PATH)/src/app.o \
$(OUT_PATH)/src/main.o \
$(OUT_PATH)/src/epd.o \
$(OUT_PATH)/src/cjk14.o \
$(OUT_PATH)/src/vbat.o

$(OUT_PATH)/src/%.o: ./src/%.c
	@echo 'Building file: $<'
	@tc32-elf-gcc $(GCC_FLAGS) $(INCLUDE_PATHS) -c -o"$@" "$<"
