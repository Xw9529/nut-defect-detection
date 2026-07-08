# ============================================================
# Makefile — STM32F103C8T6 MCU 固件 (GCC ARM 工具链)
# 适配: StdPeriph Library V3.5.0 (替代 HAL)
# 用法: make          (增量编译)
#       make clean    (清理)
#       make flash    (ST-Link + OpenOCD 烧录)
# ============================================================

CROSS   = arm-none-eabi-
CC      = $(CROSS)gcc
CXX     = $(CROSS)g++
AS      = $(CROSS)gcc -x assembler-with-cpp
OBJCOPY = $(CROSS)objcopy
OBJDUMP = $(CROSS)objdump
SIZE    = $(CROSS)size

MCU     = -mcpu=cortex-m3 -mthumb
# ===== StdPeriph 全局宏 (替代 HAL 的 STM32F103xB + USE_HAL_DRIVER) =====
DEFS    = -DSTM32F10X_MD -DUSE_STDPERIPH_DRIVER

# ===== 标准外设库路径 (从 STM32F10x_StdPeriph_Lib_V3.5.0 复制后配置) =====
CMSIS         = CMSIS
STDPERIPH_INC = Libraries/STM32F10x_StdPeriph_Driver/inc
STDPERIPH_SRC = Libraries/STM32F10x_StdPeriph_Driver/src
STARTUP       = startup
INC_DIR       = Inc
SRC_DIR       = Src
LINKER        = linker

INCLUDES  = -I$(INC_DIR)
INCLUDES += -I$(CMSIS)
INCLUDES += -I$(STDPERIPH_INC)

# ===== 标准外设库源文件 (按需添加, 替代 HAL .c 文件) =====
C_SRCS  = $(wildcard $(SRC_DIR)/*.c)
C_SRCS += $(CMSIS)/system_stm32f1xx.c
# StdPeriph Driver 源文件 (仅编译实际使用的外设模块)
C_SRCS += $(STDPERIPH_SRC)/misc.c
C_SRCS += $(STDPERIPH_SRC)/stm32f10x_gpio.c
C_SRCS += $(STDPERIPH_SRC)/stm32f10x_rcc.c
C_SRCS += $(STDPERIPH_SRC)/stm32f10x_tim.c
C_SRCS += $(STDPERIPH_SRC)/stm32f10x_usart.c
C_SRCS += $(STDPERIPH_SRC)/stm32f10x_i2c.c
C_SRCS += $(STDPERIPH_SRC)/stm32f10x_iwdg.c
C_SRCS += $(STDPERIPH_SRC)/stm32f10x_dma.c
C_SRCS += $(STDPERIPH_SRC)/stm32f10x_flash.c
C_SRCS += $(STDPERIPH_SRC)/stm32f10x_pwr.c
C_SRCS += $(STDPERIPH_SRC)/stm32f10x_exti.c
# 未使用外设 (不编译, 节省 Flash):
# C_SRCS += $(STDPERIPH_SRC)/stm32f10x_adc.c
# C_SRCS += $(STDPERIPH_SRC)/stm32f10x_spi.c
# C_SRCS += $(STDPERIPH_SRC)/stm32f10x_rtc.c
# C_SRCS += $(STDPERIPH_SRC)/stm32f10x_can.c
# C_SRCS += $(STDPERIPH_SRC)/stm32f10x_bkp.c
# C_SRCS += $(STDPERIPH_SRC)/stm32f10x_cec.c
# C_SRCS += $(STDPERIPH_SRC)/stm32f10x_crc.c
# C_SRCS += $(STDPERIPH_SRC)/stm32f10x_dac.c
# C_SRCS += $(STDPERIPH_SRC)/stm32f10x_dbgmcu.c
# C_SRCS += $(STDPERIPH_SRC)/stm32f10x_fsmc.c
# C_SRCS += $(STDPERIPH_SRC)/stm32f10x_sdio.c
# C_SRCS += $(STDPERIPH_SRC)/stm32f10x_wwdg.c

# ===== 启动文件 =====
ASM_SRCS = $(STARTUP)/startup_stm32f10x_md.s

CFLAGS   = $(MCU) $(DEFS) $(INCLUDES)
CFLAGS  += -std=gnu11 -O2 -Wall -fdata-sections -ffunction-sections
CFLAGS  += -g -gdwarf-2

LDFLAGS  = $(MCU) -T $(LINKER)/stm32f103c8t6.ld
LDFLAGS += -Wl,--gc-sections -Wl,-Map=$(BUILD_DIR)/firmware.map
LDFLAGS += --specs=nosys.specs --specs=nano.specs

BUILD_DIR = build

OBJS  = $(addprefix $(BUILD_DIR)/, $(notdir $(C_SRCS:.c=.o)))
OBJS += $(addprefix $(BUILD_DIR)/, $(notdir $(ASM_SRCS:.s=.o)))
VPATH = $(dir $(C_SRCS) $(ASM_SRCS))

TARGET = $(BUILD_DIR)/firmware

all: $(TARGET).elf $(TARGET).hex $(TARGET).bin
	@$(SIZE) $(TARGET).elf

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(TARGET).elf: $(BUILD_DIR) $(OBJS)
	$(CC) $(MCU) $(OBJS) $(LDFLAGS) -o $@

$(TARGET).hex: $(TARGET).elf
	$(OBJCOPY) -O ihex $< $@

$(TARGET).bin: $(TARGET).elf
	$(OBJCOPY) -O binary $< $@

$(BUILD_DIR)/%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: %.s
	$(AS) $(CFLAGS) -c $< -o $@

clean:
	rm -rf $(BUILD_DIR)

flash: $(TARGET).bin
	openocd -f interface/stlink.cfg -f target/stm32f1x.cfg \
	        -c "program $(TARGET).bin 0x08000000 verify reset exit"

.PHONY: all clean flash
