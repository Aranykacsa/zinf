if(CONFIG_ZINF)

set(ZINF_ROOT "${CMAKE_CURRENT_LIST_DIR}/..")

# Optional per-project zinf.yaml code generation into the Zephyr build directory
set(ZINF_RESOLVED_YAML "")
if(ZINF_YAML AND EXISTS "${ZINF_YAML}")
    set(ZINF_RESOLVED_YAML "${ZINF_YAML}")
elseif(NOT "${CONFIG_ZINF_YAML_PATH}" STREQUAL "")
    if(IS_ABSOLUTE "${CONFIG_ZINF_YAML_PATH}")
        set(ZINF_RESOLVED_YAML "${CONFIG_ZINF_YAML_PATH}")
    else()
        set(ZINF_RESOLVED_YAML "${APPLICATION_SOURCE_DIR}/${CONFIG_ZINF_YAML_PATH}")
    endif()
endif()

if(ZINF_RESOLVED_YAML AND EXISTS "${ZINF_RESOLVED_YAML}")
    set(ZINF_CFG_DIR "${CMAKE_CURRENT_BINARY_DIR}/zinf_config")
    set(ZINF_CFG_H "${ZINF_CFG_DIR}/config.h")
    set(ZINF_CFG_C "${ZINF_CFG_DIR}/config.c")
    execute_process(
        COMMAND ${PYTHON_EXECUTABLE} "${ZINF_ROOT}/tools/zinf_gen.py" "${ZINF_RESOLVED_YAML}" "${ZINF_CFG_DIR}"
        RESULT_VARIABLE _zinf_gen_rc
    )
    if(NOT _zinf_gen_rc EQUAL 0)
        message(FATAL_ERROR "zinf_gen.py failed for ${ZINF_RESOLVED_YAML} (rc=${_zinf_gen_rc})")
    endif()
    add_custom_command(
        OUTPUT "${ZINF_CFG_H}" "${ZINF_CFG_C}"
        COMMAND ${PYTHON_EXECUTABLE} "${ZINF_ROOT}/tools/zinf_gen.py" "${ZINF_RESOLVED_YAML}" "${ZINF_CFG_DIR}"
        DEPENDS "${ZINF_RESOLVED_YAML}" "${ZINF_ROOT}/tools/zinf_gen.py"
        COMMENT "Regenerating ZINF config from ${ZINF_RESOLVED_YAML}"
        VERBATIM
    )
else()
    set(ZINF_CFG_DIR "${ZINF_ROOT}/src/config")
    set(ZINF_CFG_C "${ZINF_CFG_DIR}/config.c")
endif()

zephyr_library_named(zinf)

zephyr_include_directories(
    "${ZINF_CFG_DIR}"
    "${ZINF_ROOT}/src/include"
    "${ZINF_ROOT}/src/core"
    "${ZINF_ROOT}/src/core/api"
    "${ZINF_ROOT}/src/core/storage"
    "${ZINF_ROOT}/src/core/helper"
    "${ZINF_ROOT}/src/core/async"
    "${ZINF_ROOT}/src/drivers"
    "${ZINF_ROOT}/src/drivers/sd"
    "${CMAKE_CURRENT_LIST_DIR}"
)

zephyr_library_sources(
    "${ZINF_CFG_C}"
    "${ZINF_ROOT}/src/core/api/api.c"
    "${ZINF_ROOT}/src/core/storage/storage.c"
    "${ZINF_ROOT}/src/core/helper/helper.c"
    "${ZINF_ROOT}/src/core/async/zinf_async.c"
)

zephyr_library_sources_ifdef(CONFIG_ZINF_SD_SPI
    "${ZINF_ROOT}/src/drivers/sd/sd_driver.c"
)

zephyr_library_sources(
    "${CMAKE_CURRENT_LIST_DIR}/zinf_zephyr.c"
)

endif()
