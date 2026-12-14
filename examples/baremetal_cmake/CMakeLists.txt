cmake_minimum_required(VERSION 3.16)
project(zinf_cmake_example LANGUAGES C)

# In your application repo:
#   ln -s /path/to/zinf zinf
#   set(ZINF_DRIVER stm32f4) # or rp2350, sd, linux, ram
#   set(ZINF_YAML "${CMAKE_CURRENT_SOURCE_DIR}/zinf.yaml")
#   add_subdirectory(zinf)

set(ZINF_DRIVER "ram" CACHE STRING "ZINF driver backend")
set(ZINF_YAML "${CMAKE_CURRENT_SOURCE_DIR}/../mixed_schema.yaml" CACHE FILEPATH "Schema YAML")

# One build-file line:
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../.." "${CMAKE_CURRENT_BINARY_DIR}/zinf_build")

add_executable(example_cmake main.c)
target_link_libraries(example_cmake PRIVATE zinf)
