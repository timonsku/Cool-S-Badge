# The badge's Bluetooth firmware loader, based on NCS's samples/dfu/fw_loader/ble_mcumgr
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(fw_loader)

target_sources(app PRIVATE src/main.c)

# Needed by img_mgmt_callbacks.h
target_link_libraries(app PRIVATE MCUBOOT_BOOTUTIL)

if(CONFIG_BOARD_COOL_S_NRF52840_LOADER)
  target_sources(app PRIVATE src/field_boot.c)
  target_link_libraries(app PRIVATE nrfxlib_crypto)
endif()
