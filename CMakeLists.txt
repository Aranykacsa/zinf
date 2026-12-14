cmake_minimum_required(VERSION 3.16)
project(zinf LANGUAGES C)

# =========================================================================
# ZINF one-line CMake integration
#
# Application usage (with a symlink `zinf` -> checkout of this repo):
#   add_subdirectory(zinf)
#   target_link_libraries(my_app PRIVATE zinf)
#
# Optional variables the application may set before add_subdirectory(zinf):
#   ZINF_YAML           Path to project-specific zinf.yaml (triggers codegen
#                       into the build tree without modifying the zinf repo)
#   ZINF_DRIVER         One of: sd (default), stm32f4, rp2350, rpi4, linux, ram, none
# =========================================================================

set(ZINF_ROOT "${CMAKE_CURRENT_LIST_DIR}")
set(ZINF_DRIVER "sd" CACHE STRING "ZINF default driver linked into target `zinf` (sd|stm32f4|rp2350|rpi4|linux|ram|none)")
set(ZINF_YAML "" CACHE FILEPATH "Optional project-specific zinf.yaml for code generation")

# Optional schema codegen into build directory
if(ZINF_YAML AND EXISTS "${ZINF_YAML}")
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(ZINF_CFG_DIR "${CMAKE_CURRENT_BINARY_DIR}/zinf_config")
    set(ZINF_CFG_H "${ZINF_CFG_DIR}/config.h")
    set(ZINF_CFG_C "${ZINF_CFG_DIR}/config.c")
    add_custom_command(
        OUTPUT "${ZINF_CFG_H}" "${ZINF_CFG_C}"
        COMMAND "${Python3_EXECUTABLE}" "${ZINF_ROOT}/tools/zinf_gen.py" "${ZINF_YAML}" "${ZINF_CFG_DIR}"
        DEPENDS "${ZINF_YAML}" "${ZINF_ROOT}/tools/zinf_gen.py"
        COMMENT "Generating ZINF config from ${ZINF_YAML}"
        VERBATIM
    )
    add_custom_target(zinf_codegen DEPENDS "${ZINF_CFG_H}" "${ZINF_CFG_C}")
else()
    set(ZINF_CFG_DIR "${ZINF_ROOT}/src/config")
    set(ZINF_CFG_H "${ZINF_CFG_DIR}/config.h")
    set(ZINF_CFG_C "${ZINF_CFG_DIR}/config.c")
endif()

# Portable C11 core library (zero OS / zero heap dependencies)
add_library(zinf_core STATIC
    "${ZINF_CFG_C}"
    "${ZINF_ROOT}/src/core/api/api.c"
    "${ZINF_ROOT}/src/core/storage/storage.c"
    "${ZINF_ROOT}/src/core/helper/helper.c"
    "${ZINF_ROOT}/src/core/async/zinf_async.c"
)
if(TARGET zinf_codegen)
    add_dependencies(zinf_core zinf_codegen)
endif()
target_compile_features(zinf_core PUBLIC c_std_11)
target_include_directories(zinf_core PUBLIC
    "${ZINF_CFG_DIR}"
    "${ZINF_ROOT}/src/include"
    "${ZINF_ROOT}/src/core"
    "${ZINF_ROOT}/src/core/api"
    "${ZINF_ROOT}/src/core/storage"
    "${ZINF_ROOT}/src/core/helper"
    "${ZINF_ROOT}/src/core/async"
    "${ZINF_ROOT}/src/drivers"
    "${ZINF_ROOT}/src/drivers/sd"
    "${ZINF_ROOT}/src/drivers/targets"
)
add_library(zinf::core ALIAS zinf_core)

# SPI SD driver library (hardware-agnostic)
add_library(zinf_sd STATIC
    "${ZINF_ROOT}/src/drivers/sd/sd_driver.c"
)
target_link_libraries(zinf_sd PUBLIC zinf_core)
add_library(zinf::sd ALIAS zinf_sd)

# Pin-configurable STM32F4 bare-metal SPI SD driver
add_library(zinf_stm32f4 STATIC
    "${ZINF_ROOT}/src/drivers/targets/stm32f4_spi_sd.c"
)
target_link_libraries(zinf_stm32f4 PUBLIC zinf_sd)
add_library(zinf::stm32f4 ALIAS zinf_stm32f4)

# Pin-configurable RP2350 (Pico SDK) SPI SD driver
add_library(zinf_rp2350 STATIC
    "${ZINF_ROOT}/src/drivers/targets/rp2350_spi_sd.c"
)
target_link_libraries(zinf_rp2350 PUBLIC zinf_sd)
add_library(zinf::rp2350 ALIAS zinf_rp2350)

# Linux block device driver (loopback, RPi4 block devices, SATA/NVMe SSDs)
if(UNIX AND NOT CMAKE_CROSSCOMPILING)
    add_library(zinf_linux STATIC
        "${ZINF_ROOT}/src/drivers/linux/linux_driver.c"
    )
    target_include_directories(zinf_linux PUBLIC "${ZINF_ROOT}/src/drivers/linux")
    target_link_libraries(zinf_linux PUBLIC zinf_core)
    add_library(zinf::linux ALIAS zinf_linux)

    add_library(zinf_rpi4_spi STATIC
        "${ZINF_ROOT}/src/drivers/targets/rpi4_spi_sd.c"
    )
    target_link_libraries(zinf_rpi4_spi PUBLIC zinf_sd zinf_linux)
    add_library(zinf::rpi4_spi ALIAS zinf_rpi4_spi)
endif()

# RAM mock driver (host tests / fault injection)
add_library(zinf_ram STATIC
    "${ZINF_ROOT}/src/drivers/mock/ram_driver.c"
)
target_include_directories(zinf_ram PUBLIC "${ZINF_ROOT}/src/drivers/mock")
target_link_libraries(zinf_ram PUBLIC zinf_core)
add_library(zinf::ram ALIAS zinf_ram)

# Umbrella `zinf` target selecting ZINF_DRIVER
add_library(zinf INTERFACE)
if(ZINF_DRIVER STREQUAL "sd")
    target_link_libraries(zinf INTERFACE zinf_sd)
elseif(ZINF_DRIVER STREQUAL "stm32f4")
    target_link_libraries(zinf INTERFACE zinf_stm32f4)
elseif(ZINF_DRIVER STREQUAL "rp2350")
    target_link_libraries(zinf INTERFACE zinf_rp2350)
elseif(ZINF_DRIVER STREQUAL "rpi4" AND TARGET zinf_rpi4_spi)
    target_link_libraries(zinf INTERFACE zinf_rpi4_spi)
elseif(ZINF_DRIVER STREQUAL "linux" AND TARGET zinf_linux)
    target_link_libraries(zinf INTERFACE zinf_linux)
elseif(ZINF_DRIVER STREQUAL "ram")
    target_link_libraries(zinf INTERFACE zinf_ram)
else()
    target_link_libraries(zinf INTERFACE zinf_core)
endif()
add_library(zinf::zinf ALIAS zinf)
