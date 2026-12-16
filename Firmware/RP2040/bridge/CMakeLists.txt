# RetroAutomation controller bridge (Pico 2 W). Standalone project; see README.md for the build command.
cmake_minimum_required(VERSION 3.13)

set(PICO_BOARD pico2_w CACHE STRING "Board")
include($ENV{PICO_SDK_PATH}/pico_sdk_init.cmake)
project(retro_bridge C CXX ASM)
pico_sdk_init()

set(WIFI_SSID "" CACHE STRING "Wi-Fi network name")
set(WIFI_PASSWORD "" CACHE STRING "Wi-Fi password")
if(NOT WIFI_SSID)
    message(WARNING "WIFI_SSID not set: the bridge will build but not join a network")
endif()

add_executable(retro_bridge src/main.c src/command.c src/n64_pak.c src/n64_port.c)
pico_generate_pio_header(retro_bridge ${CMAKE_CURRENT_LIST_DIR}/src/joybus.pio)
target_include_directories(retro_bridge PRIVATE src)
target_compile_options(retro_bridge PRIVATE -Wall -Wextra)
target_compile_definitions(retro_bridge PRIVATE
    WIFI_SSID="${WIFI_SSID}" WIFI_PASSWORD="${WIFI_PASSWORD}" CYW43_HOST_NAME="retro-bridge")
target_link_libraries(retro_bridge pico_stdlib pico_multicore hardware_pio pico_cyw43_arch_lwip_poll)

# Debug log on UART0 (GP0/GP1); the USB port is kept free for the Switch controller later.
pico_enable_stdio_uart(retro_bridge 1)
pico_enable_stdio_usb(retro_bridge 0)
pico_add_extra_outputs(retro_bridge)
