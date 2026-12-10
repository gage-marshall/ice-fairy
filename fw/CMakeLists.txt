# PSX-PIO board firmware. Two targets on the same Pico-pinout footprint:
#   PSX_CHIP=rp2350 (default)  RP2350A: Waveshare RP2350-Plus, Pico 2 (W)     -> build/fw/psx_pio.uf2
#   PSX_CHIP=rp2040            RP2040:  Pico (W), RP2040-Plus; smaller buffers -> build/fw/psx_pio_rp2040.uf2
#   fw/build.sh [rp2350|rp2040|all]
cmake_minimum_required(VERSION 3.13)
set(PSX_CHIP rp2350 CACHE STRING "rp2350 or rp2040")
if(PSX_CHIP STREQUAL "rp2040")
    set(PICO_BOARD pico)
    set(PICO_PLATFORM rp2040)
elseif(PSX_CHIP STREQUAL "rp2350")
    set(PICO_BOARD pico2)
    set(PICO_PLATFORM rp2350-arm-s)
else()
    message(FATAL_ERROR "PSX_CHIP must be rp2350 or rp2040")
endif()
include(pico_sdk_import.cmake)
project(psx_pio C CXX ASM)
set(CMAKE_C_STANDARD 11)
pico_sdk_init()

add_executable(psx_pio src/main.c src/bus.c src/window.c src/link.c src/capture.c src/usb_descriptors.c)
target_include_directories(psx_pio PRIVATE src)
target_compile_options(psx_pio PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(psx_pio pico_stdlib pico_multicore pico_unique_id pico_bootrom
    hardware_pio hardware_dma hardware_vreg hardware_clocks tinyusb_device tinyusb_board)
pico_enable_stdio_usb(psx_pio 0)
pico_enable_stdio_uart(psx_pio 0)
pico_set_binary_type(psx_pio copy_to_ram)   # run from SRAM: no flash (XIP) stalls in the bus loop
pico_add_extra_outputs(psx_pio)
