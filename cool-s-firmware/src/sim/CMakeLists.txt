# The simulator, see docs/SIMULATOR.md
target_sources(app PRIVATE sim.c bootloader_sim.c led_strip_display.c battery_sim.c gif_files.c)
target_include_directories(app PRIVATE ..)
set_source_files_properties(${APPLICATION_SOURCE_DIR}/src/gifdec.c TARGET_DIRECTORY app
  PROPERTIES COMPILE_DEFINITIONS "open=sim_open;read=sim_read;lseek=sim_lseek;close=sim_close"
  # its inline functions call the real ones
  COMPILE_OPTIONS -U_FORTIFY_SOURCE)
target_sources(native_simulator INTERFACE
  ${CMAKE_CURRENT_SOURCE_DIR}/sim_host.c
  ${CMAKE_CURRENT_SOURCE_DIR}/sim_host_sdl.c
)

# Otherwise functions of libgcc in here are also used for the host's part, which cannot see them
zephyr_ld_options(-Wl,--force-group-allocation)

if(CONFIG_SOC_SERIES_BSIM_NRFXX)
  # Zephyr only adds SDL to native_sim
  set(ZEPHYR_SDL ${ZEPHYR_BASE}/boards/native/common/sdl)
  find_package(PkgConfig REQUIRED)
  pkg_search_module(SDL2 REQUIRED sdl2)
  target_sources(app PRIVATE ${ZEPHYR_SDL}/sdl_events.c)
  target_link_options(native_simulator INTERFACE -lSDL2)

  # These boards are compiled with -fshort-enums, SDL has to be without
  get_target_property(sources native_simulator INTERFACE_SOURCES)
  set(sdl_sources ${sources})
  list(FILTER sdl_sources INCLUDE REGEX "sdl[^/]*$")
  list(FILTER sources EXCLUDE REGEX "sdl[^/]*$")
  set_target_properties(native_simulator PROPERTIES INTERFACE_SOURCES "${sources}")

  add_library(sim_sdl STATIC ${sdl_sources} ${ZEPHYR_SDL}/sdl_events_bottom.c)
  target_include_directories(sim_sdl PRIVATE ${NSI_DIR}/common/src/include ${SDL2_INCLUDE_DIRS})
  target_compile_options(sim_sdl PRIVATE
    $<TARGET_PROPERTY:native_simulator,INTERFACE_COMPILE_OPTIONS> -fno-short-enums)
  set_property(TARGET native_simulator APPEND PROPERTY RUNNER_LINK_LIBRARIES
    ${CMAKE_CURRENT_BINARY_DIR}/libsim_sdl.a)
  add_dependencies(native_runner_executable sim_sdl)
endif()
