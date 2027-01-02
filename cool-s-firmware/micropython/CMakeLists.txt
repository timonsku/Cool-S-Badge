# The MicroPython interpreter as a library, used by src/py_anim.c

set(MICROPY_DIR ${APPLICATION_SOURCE_DIR}/modules/micropython)
if(NOT EXISTS ${MICROPY_DIR}/py/py.cmake)
  message(FATAL_ERROR "modules/micropython is missing, run git submodule update --init")
endif()
include(${MICROPY_DIR}/py/py.cmake)

set(sources
  ${MICROPY_SOURCE_PY}
  ${MICROPY_DIR}/extmod/machine_i2c.c
  ${MICROPY_DIR}/extmod/modmachine.c
  ${MICROPY_DIR}/extmod/modrandom.c
  ${MICROPY_DIR}/extmod/modtime.c
  ${CMAKE_CURRENT_SOURCE_DIR}/machine_i2c.c
  ${MICROPY_DIR}/ports/zephyr/zephyr_device.c
)
if(CONFIG_ARM)
  list(APPEND sources ${MICROPY_DIR}/shared/runtime/gchelper_native.c)
  set(asm_sources ${MICROPY_DIR}/shared/runtime/gchelper_thumb2.s)
else()
  list(APPEND sources ${MICROPY_DIR}/shared/runtime/gchelper_generic.c)
  # for its asm keyword
  set_source_files_properties(${MICROPY_DIR}/shared/runtime/gchelper_generic.c
    PROPERTIES COMPILE_OPTIONS -std=gnu17)
endif()
# These use MP_QSTR_ names
set(qstr_sources ${sources} ${APPLICATION_SOURCE_DIR}/src/py_anim.c)

set(genhdr_dir ${CMAKE_CURRENT_BINARY_DIR}/genhdr)
set(include_dirs
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_CURRENT_BINARY_DIR}
  ${MICROPY_DIR}
)

add_library(micropython STATIC ${sources} ${asm_sources})
target_include_directories(micropython PUBLIC ${include_dirs})
target_link_libraries(micropython PRIVATE zephyr_interface)
target_compile_definitions(micropython PRIVATE NDEBUG)

# In files, as they are too long for a Windows command line
zephyr_get_include_directories_for_lang(C zephyr_includes)
zephyr_get_system_include_directories_for_lang(C zephyr_system_includes)
zephyr_get_compile_definitions_for_lang(C zephyr_definitions)
zephyr_get_compile_options_for_lang(C zephyr_options)
list(TRANSFORM include_dirs PREPEND "-I" OUTPUT_VARIABLE port_includes)
set(flags ${port_includes} ${zephyr_includes} ${zephyr_system_includes} ${zephyr_definitions} ${zephyr_options})
file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/cflags.txt CONTENT "$<JOIN:${flags},\n>\n")
list(JOIN qstr_sources "\n" source_lines)
file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/sources.txt CONTENT "${source_lines}\n")

set(genhdr_stamp ${CMAKE_CURRENT_BINARY_DIR}/genhdr.stamp)
add_custom_command(
  OUTPUT ${genhdr_stamp}
  BYPRODUCTS
    ${genhdr_dir}/mpversion.h
    ${genhdr_dir}/qstrdefs.generated.h
    ${genhdr_dir}/moduledefs.h
    ${genhdr_dir}/root_pointers.h
  COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/genhdr.py
    --micropython ${MICROPY_DIR}
    --compiler ${CMAKE_C_COMPILER}
    --cflags ${CMAKE_CURRENT_BINARY_DIR}/cflags.txt
    --sources ${CMAKE_CURRENT_BINARY_DIR}/sources.txt
    --out ${genhdr_dir}
    --stamp ${genhdr_stamp}
  DEPENDS
    ${qstr_sources}
    ${CMAKE_CURRENT_SOURCE_DIR}/genhdr.py
    ${CMAKE_CURRENT_SOURCE_DIR}/modmachine.c
    ${CMAKE_CURRENT_SOURCE_DIR}/mpconfigport.h
    ${CMAKE_CURRENT_BINARY_DIR}/cflags.txt
    ${CMAKE_CURRENT_BINARY_DIR}/sources.txt
    ${AUTOCONF_H}
  COMMENT "Generating MicroPython headers"
  VERBATIM
)
add_custom_target(micropython_genhdr DEPENDS ${genhdr_stamp})
add_dependencies(micropython_genhdr zephyr_generated_headers)
add_dependencies(micropython micropython_genhdr)
add_dependencies(app micropython_genhdr)
