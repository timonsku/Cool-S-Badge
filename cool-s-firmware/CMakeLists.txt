#
# Copyright (c) 2018 Nordic Semiconductor
#
# SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
#
cmake_minimum_required(VERSION 3.20.0)

# Lua, a git submodule (git submodule update --init --recursive)
list(APPEND ZEPHYR_EXTRA_MODULES ${CMAKE_CURRENT_SOURCE_DIR}/modules/lua_zephyr)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(NONE)


# NORDIC SDK APP START
target_sources(app PRIVATE
  src/main.c
  src/lodepng.c
  src/gifdec.c
  src/media_mgmt.c
  src/media_files.c
  src/preview.c
  src/update_approval.c
  src/update_trial.c
  src/script.c
  src/lua_anim.c
  src/badge_settings.c
  src/nus_console.c
  src/accel.c
)

# Beat detection
if(CONFIG_BADGE_ACCEL)
  target_sources(app PRIVATE src/beat.c)
endif()

# Battery estimate
if(CONFIG_BADGE_FUEL_GAUGE)
  target_sources(app PRIVATE src/battery_npm1300.c)
elseif(NOT CONFIG_BADGE_SIMULATOR)
  target_sources(app PRIVATE src/battery.c)
endif()

# USB recovery through the MCUboot of shipped badges (rev1)
if(CONFIG_SOC_NRF52840)
  target_sources(app PRIVATE src/usb_recovery.c)
endif()

# USB serial port that follows the USB voltage (rev2)
if(CONFIG_CDC_ACM_SERIAL_INITIALIZE_AT_BOOT AND NOT CONFIG_CDC_ACM_SERIAL_ENABLE_AT_BOOT)
  target_sources(app PRIVATE src/usb_serial.c)
endif()

# Python scripts
if(CONFIG_BADGE_PYTHON)
  add_subdirectory(micropython)
  target_sources(app PRIVATE src/py_anim.c)
  target_link_libraries(app PRIVATE micropython)
endif()

# Broadcasts between badges
if(CONFIG_BADGE_CHAOS_COMM)
  target_sources(app PRIVATE src/chaos_comm.c src/chaos_link.c src/script_share.c
    src/deflate.c)
  # The script new badges start with
  generate_inc_file_for_target(app
    ${CMAKE_CURRENT_SOURCE_DIR}/../web/examples/cool_chaos.py
    ${ZEPHYR_BINARY_DIR}/include/generated/cool_chaos.py.inc
  )
endif()

# Leave out unused lodepng features to save flash
target_compile_definitions(app PRIVATE
  LODEPNG_NO_COMPILE_ENCODER
  LODEPNG_NO_COMPILE_DISK
  LODEPNG_NO_COMPILE_ANCILLARY_CHUNKS
  LODEPNG_NO_COMPILE_CPP
  LODEPNG_NO_COMPILE_CRC
)

# Limits Lua's C recursion to fit the stack in script.c
zephyr_compile_definitions(LUAI_MAXCCALLS=32)

# Lets update_approval.c intercept boot_set_next()
zephyr_ld_options(-Wl,--wrap=boot_set_next)
target_link_libraries(app PRIVATE MCUBOOT_BOOTUTIL)

if(CONFIG_BADGE_SIMULATOR)
  add_subdirectory(src/sim)
endif()

if(CONFIG_BOARD_COOL_S_NRF52840_LOADER)
  add_custom_target(check_swap_magic ALL
    COMMAND ${CMAKE_COMMAND} -DIMAGE=${CMAKE_BINARY_DIR}/zephyr/${KERNEL_BIN_NAME}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/check_swap_magic.cmake
  )
  add_dependencies(check_swap_magic zephyr_final)
endif()

# NORDIC SDK APP END
