# Adds MCUboot's per-board settings from sysbuild/mcuboot_boards/

# Both revisions need the MCUboot fork in mcuboot/
get_filename_component(own_mcuboot "${APP_DIR}/../mcuboot" REALPATH)
get_filename_component(used_mcuboot "${ZEPHYR_MCUBOOT_MODULE_DIR}" REALPATH)
if(NOT used_mcuboot STREQUAL own_mcuboot)
  message(FATAL_ERROR
    "MCUboot comes from ${used_mcuboot} instead of the repository's fork. "
    "Build with -DEXTRA_ZEPHYR_MODULES=${own_mcuboot}, after "
    "'git submodule update --init mcuboot'.")
endif()

string(REPLACE "/" "_" board_file "${BOARD}/${BOARD_QUALIFIERS}")
set(board_file ${APP_DIR}/sysbuild/mcuboot_boards/${board_file})
foreach(kind CONF_FILE:conf DTC_OVERLAY_FILE:overlay)
  string(REPLACE ":" ";" kind ${kind})
  list(GET kind 0 var)
  list(GET kind 1 ext)
  if(EXISTS ${board_file}.${ext})
    set(files ${mcuboot_EXTRA_${var}} ${board_file}.${ext})
    list(REMOVE_DUPLICATES files)
    set(mcuboot_EXTRA_${var} ${files} CACHE INTERNAL "MCUboot extra ${ext} files" FORCE)
  endif()
endforeach()

# Flashing would replace the shipped MCUboot and its USB recovery
if(SB_CONFIG_BOARD_COOL_S_NRF52840_LOADER)
  set_target_properties(mcuboot PROPERTIES BUILD_ONLY TRUE)
endif()
