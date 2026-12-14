# Bare-metal STM32F4 firmware built using ZINF's one-line GNU Make integration!
ZINF_DRIVER  = stm32f4
ZINF_YAML    = ../../../examples/mixed_schema.yaml
ZINF_GEN_DIR = build/zinf_config

CC     = arm-none-eabi-gcc
CFLAGS = -mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=hard \
         -Os -g -ffreestanding -fno-builtin -Wall -Wextra -Wpedantic
LDFLAGS = -T stm32f4.ld -nostartfiles -Wl,--gc-sections --specs=nano.specs --specs=nosys.specs

SRCS = startup_stm32f4.c main.c

# One build-file line pulls in ZINF core + schema codegen + sd_driver + stm32f4_spi_sd!
include ../../../zinf.mk

all: build/zinf_baremetal.elf

build/zinf_baremetal.elf: $(ZINF_GENERATED_DEPS) $(SRCS) stm32f4.ld
	@mkdir -p build
	$(CC) $(CFLAGS) -std=c11 $(SRCS) $(LDFLAGS) -o $@

clean:
	rm -rf build
