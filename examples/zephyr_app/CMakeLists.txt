cmake_minimum_required(VERSION 3.20.0)

# One build-file line integrating a symlinked ZINF checkout into Zephyr:
list(APPEND ZEPHYR_EXTRA_MODULES "${CMAKE_CURRENT_SOURCE_DIR}/../..")

# Optional schema override for this Zephyr application:
set(ZINF_YAML "${CMAKE_CURRENT_SOURCE_DIR}/../mixed_schema.yaml" CACHE FILEPATH "ZINF schema")

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(zinf_zephyr_app)

target_sources(app PRIVATE src/main.c)
