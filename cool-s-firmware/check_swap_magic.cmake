# The shipped rev1 MCUboot takes these 16 bytes at 0x78ff0 for a requested update
math(EXPR offset "0x78ff0 - 0x32000") # slot0_partition starts at 0x32000
set(magic "77c295f360d2ef7f3552500f2cb67980")

file(READ ${IMAGE} found OFFSET ${offset} LIMIT 16 HEX)
if(found STREQUAL magic)
  message(FATAL_ERROR "MCUboot's swap magic is at 0x78ff0, change the link order or size of the application")
endif()
