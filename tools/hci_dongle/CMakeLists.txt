cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(hci_dongle)

include(${ZEPHYR_BASE}/samples/subsys/usb/common/common.cmake)
target_sources(app PRIVATE ${ZEPHYR_BASE}/samples/bluetooth/hci_usb/src/main.c src/end_packet.c)
zephyr_ld_options(-Wl,--wrap=usbd_ep_enqueue)
