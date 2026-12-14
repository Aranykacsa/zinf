# One-line GNU Make integration example (bare-metal / host-runnable with ZINF_DRIVER=ram)
#
# In your own project:
#   ln -s /path/to/zinf zinf
#   include zinf/zinf.mk

ZINF_DRIVER  ?= ram
ZINF_YAML    ?= ../mixed_schema.yaml
ZINF_GEN_DIR  = build/zinf_config

CC     ?= gcc
CFLAGS += -Wall -Wextra -Wpedantic -O2
SRCS    = main.c

# One build-file line pulls in ZINF core, config codegen, include paths, and selected driver:
include ../../zinf.mk

all: build/example_make

build/example_make: $(ZINF_GENERATED_DEPS) $(SRCS)
	@mkdir -p build
	$(CC) $(CFLAGS) -std=c11 $(SRCS) -o $@

clean:
	rm -rf build
