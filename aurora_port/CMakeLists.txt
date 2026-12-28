cmake_minimum_required(VERSION 3.25)
project(RadiantDawn LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(POR "${CMAKE_CURRENT_SOURCE_DIR}/..")

set(AURORA_ENABLE_DVD OFF CACHE BOOL "")
set(AURORA_ENABLE_CARD OFF CACHE BOOL "")
set(AURORA_ENABLE_THP OFF CACHE BOOL "")
set(AURORA_ENABLE_TESTS OFF CACHE BOOL "")
add_subdirectory(${POR}/aurora.A1tW aurora EXCLUDE_FROM_ALL)

include(FetchContent)
FetchContent_Declare(tomlplusplus GIT_REPOSITORY https://github.com/marzer/tomlplusplus.git GIT_TAG v3.4.0)
FetchContent_MakeAvailable(tomlplusplus)

set(RT ${POR}/export-aurora/nWiiRuntime)
file(GLOB GAME ${POR}/export-aurora/output_*.cpp ${POR}/export-aurora/main_output.cpp)
add_library(porrt STATIC
    ${RT}/src/core/loader.cpp
    ${RT}/src/core/config.cpp
    ${RT}/src/core/os_hle_stubs.cpp
    ${RT}/src/core/event_scheduler.cpp
    ${RT}/src/input/input_manager.cpp
    ${RT}/src/hle/memory.cpp
    ${RT}/src/hle/pad.cpp
    ${RT}/src/hle/card.cpp
    ${RT}/src/hle/dvd.cpp
    ${RT}/src/hle/ax.cpp
    ${RT}/src/hle/ios.cpp
    ${RT}/src/hle/ios_kernel.cpp
    ${RT}/src/hle/virtual_disc.cpp
    ${RT}/src/hw/mmio_dispatcher.cpp
    ${RT}/src/platform/platform.cpp
    ${RT}/src/platform/wii_platform.cpp
    ${RT}/src/platform/gc_platform.cpp
    ${RT}/src/hw/hw_pi.cpp
    ${RT}/src/hw/hw_pe.cpp
    ${RT}/src/hw/hw_vi.cpp
    ${RT}/src/hw/hw_dsp.cpp
    ${RT}/src/hw/hw_ai.cpp
    ${RT}/src/hw/hw_di.cpp
    ${RT}/src/hw/hw_ipc.cpp
    ${RT}/src/hw/hw_all.cpp
    ${RT}/src/hw/hw_cp.cpp
    ${RT}/src/hle/devices/di_device.cpp
    ${RT}/src/hle/devices/fs_device.cpp
    ${RT}/src/hle/devices/stm_device.cpp
    ${RT}/src/hle/devices/usb_device.cpp
    ${RT}/src/hle/devices/es_device.cpp
    ${RT}/src/hle/interpreter.cpp
)
add_executable(RadiantDawn ${GAME}
    main_aurora.cpp gx_aurora.cpp translator.cpp menu.cpp log.cpp)
foreach(t porrt RadiantDawn)
  target_include_directories(${t} PRIVATE ${RT}/include ${RT}/src ${CMAKE_CURRENT_SOURCE_DIR}
      ${POR}/aurora.A1tW/lib ${POR}/aurora.A1tW/include)
endforeach()
target_link_libraries(porrt PUBLIC tomlplusplus::tomlplusplus)
target_link_libraries(RadiantDawn PRIVATE porrt aurora::core aurora::gx aurora::vi tomlplusplus::tomlplusplus)
# The game has its own copies of these SDK names; keep them apart from Aurora's.
foreach(t porrt RadiantDawn)
  foreach(sym GXInit GXSetGPFifo GXSetMisc VIConfigure VIConfigurePan VIGetTvFormat VIInit __GXFlushTextureState)
    target_compile_definitions(${t} PRIVATE ${sym}=por_${sym})
  endforeach()
endforeach()

if(MSVC)
  target_compile_options(porrt PRIVATE /bigobj /utf-8 /Ob3 /GS-)
  target_compile_options(RadiantDawn PRIVATE /bigobj /utf-8 /Ob3 /GS-)
  # Recompiled functions nest deeply; Windows threads default to 1 MB.
  target_link_options(RadiantDawn PRIVATE /STACK:67108864 /MAP)
  target_compile_definitions(porrt PRIVATE NOMINMAX)
  target_compile_definitions(RadiantDawn PRIVATE NOMINMAX SDL_MAIN_HANDLED)
endif()
