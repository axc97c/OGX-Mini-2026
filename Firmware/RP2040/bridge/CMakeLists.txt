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

# OGX-Mini-2026 sources reused as-is (Dreamcast Maple bus).
set(OGX_SRC ${CMAKE_CURRENT_LIST_DIR}/../src)
set(MAPLE_DIR ${OGX_SRC}/USBHost/GPIOHost/dreamcast_host)

add_executable(retro_bridge
    src/main.c src/command.c src/n64_pak.c src/n64_port.c src/ps2_rumble.c src/ps2/ps2_device.c
    src/dc_port.cpp src/switch_usb.c src/ota.c ${MAPLE_DIR}/MapleBus.cpp)
pico_generate_pio_header(retro_bridge ${CMAKE_CURRENT_LIST_DIR}/src/joybus.pio)
pico_generate_pio_header(retro_bridge ${CMAKE_CURRENT_LIST_DIR}/src/ps2/psxSPI.pio)
pico_generate_pio_header(retro_bridge ${MAPLE_DIR}/maple_in.pio)
pico_generate_pio_header(retro_bridge ${MAPLE_DIR}/maple_out.pio)
target_include_directories(retro_bridge PRIVATE src ${MAPLE_DIR})
target_compile_options(retro_bridge PRIVATE -Wall -Wextra)
target_compile_definitions(retro_bridge PRIVATE
    WIFI_SSID="${WIFI_SSID}" WIFI_PASSWORD="${WIFI_PASSWORD}" CYW43_HOST_NAME="retro-bridge"
    # Wi-Fi takes PIO2 at boot (the SDK searches from the highest block down); Maple's two 29-instruction
    # programs need the other two blocks. N64/PS2 (one at a time) fit in PIO2's 26 free slots.
    MAPLE_OUT_PIO=pio0 MAPLE_IN_PIO=pio1 MAPLE_CPU_FREQ_KHZ=150000
    # Try Before You Buy: after a Wi-Fi update the bootrom goes back to the old image unless this one
    # calls ota_buy() within ~16 s (main.c does once Wi-Fi is up).
    PICO_CRT0_IMAGE_TYPE_TBYB=1
    # The SDK's flash calls (uploads, rom_explicit_buy) otherwise refuse with -4: core 1 isn't a lockout
    # victim. It is safe: core 1 is held in reset before an upload writes, and the buy runs at first
    # Wi-Fi link-up, before any command can start a port.
    PICO_FLASH_ASSUME_CORE1_SAFE=1)
target_link_libraries(retro_bridge pico_stdlib pico_multicore hardware_pio hardware_dma
    pico_cyw43_arch_lwip_poll tinyusb_device pico_sha256 boot_uf2_headers)

# Version = build time (major yyddd, minor hhmm): the bootrom boots the higher of the A/B images, so
# the newest build wins, and status shows it as fw=.
string(TIMESTAMP BUILD_DAY "%y%j")
string(TIMESTAMP BUILD_HHMM "%H%M")
math(EXPR BUILD_DAY "1${BUILD_DAY} - 100000")   # strip leading zeros (C would read them as octal)
math(EXPR BUILD_HHMM "1${BUILD_HHMM} - 10000")
pico_set_binary_version(retro_bridge MAJOR ${BUILD_DAY} MINOR ${BUILD_HHMM})
pico_hash_binary(retro_bridge)

# Debug log on UART0 (GP0/GP1); the USB port is the Switch Pro Controller.
pico_enable_stdio_uart(retro_bridge 1)
pico_enable_stdio_usb(retro_bridge 0)
pico_add_extra_outputs(retro_bridge)
