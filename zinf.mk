# =========================================================================
# ZINF one-line GNU Make integration
#
# Application usage (with a symlink `zinf` -> checkout of this repo):
#   include zinf/zinf.mk
#
# Optional variables the application may define BEFORE including zinf.mk:
#   ZINF_DRIVER    = sd (default) | stm32f4 | rp2350 | rpi4 | linux | ram | none
#   ZINF_YAML      = path/to/your_zinf.yaml  (generates config into ZINF_GEN_DIR)
#   ZINF_GEN_DIR   = build/zinf_config       (output dir when ZINF_YAML is set)
#   ZINF_MANUAL    = 1                       (do not auto-append to SRCS / CFLAGS)
#
# Exported variables:
#   ZINF_DIR       Resolved path to ZINF repository root
#   ZINF_SRCS      C source files for ZINF core + selected driver
#   ZINF_INCLUDES  -I flags for ZINF headers
#   ZINF_CFLAGS    -std=c11 + $(ZINF_INCLUDES)
# =========================================================================

ZINF_DIR     := $(patsubst %/,%,$(dir $(lastword $(MAKEFILE_LIST))))
ZINF_DRIVER  ?= sd
ZINF_PYTHON  ?= python3

ifneq ($(strip $(ZINF_YAML)),)
ZINF_GEN_DIR ?= build/zinf_config
ZINF_CFG_DIR := $(ZINF_GEN_DIR)

$(ZINF_CFG_DIR)/config.h $(ZINF_CFG_DIR)/config.c: $(ZINF_YAML) $(ZINF_DIR)/tools/zinf_gen.py
	@mkdir -p $(ZINF_CFG_DIR)
	$(ZINF_PYTHON) $(ZINF_DIR)/tools/zinf_gen.py $(ZINF_YAML) $(ZINF_CFG_DIR)/

ZINF_GENERATED_DEPS := $(ZINF_CFG_DIR)/config.h $(ZINF_CFG_DIR)/config.c
else
ZINF_CFG_DIR        := $(ZINF_DIR)/src/config
ZINF_GENERATED_DEPS :=
endif

ZINF_CORE_SRCS := \
	$(ZINF_CFG_DIR)/config.c \
	$(ZINF_DIR)/src/core/api/api.c \
	$(ZINF_DIR)/src/core/storage/storage.c \
	$(ZINF_DIR)/src/core/helper/helper.c \
	$(ZINF_DIR)/src/core/async/zinf_async.c

ZINF_DRIVER_SRCS :=
ZINF_DRIVER_INCS :=

ifeq ($(ZINF_DRIVER),sd)
ZINF_DRIVER_SRCS += $(ZINF_DIR)/src/drivers/sd/sd_driver.c
ZINF_DRIVER_INCS += -I$(ZINF_DIR)/src/drivers/sd
else ifeq ($(ZINF_DRIVER),stm32f4)
ZINF_DRIVER_SRCS += $(ZINF_DIR)/src/drivers/sd/sd_driver.c \
                    $(ZINF_DIR)/src/drivers/targets/stm32f4_spi_sd.c
ZINF_DRIVER_INCS += -I$(ZINF_DIR)/src/drivers/sd -I$(ZINF_DIR)/src/drivers/targets
else ifeq ($(ZINF_DRIVER),rp2350)
ZINF_DRIVER_SRCS += $(ZINF_DIR)/src/drivers/sd/sd_driver.c \
                    $(ZINF_DIR)/src/drivers/targets/rp2350_spi_sd.c
ZINF_DRIVER_INCS += -I$(ZINF_DIR)/src/drivers/sd -I$(ZINF_DIR)/src/drivers/targets
else ifeq ($(ZINF_DRIVER),rpi4)
ZINF_DRIVER_SRCS += $(ZINF_DIR)/src/drivers/sd/sd_driver.c \
                    $(ZINF_DIR)/src/drivers/targets/rpi4_spi_sd.c \
                    $(ZINF_DIR)/src/drivers/linux/linux_driver.c
ZINF_DRIVER_INCS += -I$(ZINF_DIR)/src/drivers/sd \
                    -I$(ZINF_DIR)/src/drivers/targets \
                    -I$(ZINF_DIR)/src/drivers/linux
else ifeq ($(ZINF_DRIVER),linux)
ZINF_DRIVER_SRCS += $(ZINF_DIR)/src/drivers/linux/linux_driver.c
ZINF_DRIVER_INCS += -I$(ZINF_DIR)/src/drivers/linux
else ifeq ($(ZINF_DRIVER),ram)
ZINF_DRIVER_SRCS += $(ZINF_DIR)/src/drivers/mock/ram_driver.c
ZINF_DRIVER_INCS += -I$(ZINF_DIR)/src/drivers/mock
endif

ZINF_SRCS := $(ZINF_CORE_SRCS) $(ZINF_DRIVER_SRCS)

ZINF_INCLUDES := \
	-I$(ZINF_CFG_DIR) \
	-I$(ZINF_DIR)/src/include \
	-I$(ZINF_DIR)/src/core \
	-I$(ZINF_DIR)/src/core/api \
	-I$(ZINF_DIR)/src/core/storage \
	-I$(ZINF_DIR)/src/core/helper \
	-I$(ZINF_DIR)/src/core/async \
	-I$(ZINF_DIR)/src/drivers \
	$(ZINF_DRIVER_INCS)

ZINF_CFLAGS := -std=c11 $(ZINF_INCLUDES)

ifeq ($(strip $(ZINF_MANUAL)),)
SRCS   += $(ZINF_SRCS)
CFLAGS += $(ZINF_INCLUDES)
endif
