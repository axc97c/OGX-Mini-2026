#!/bin/sh
# Build and run the host unit tests. From Firmware/RP2040/bridge:
#   docker run --rm -v "$PWD:/src" retro-bridge-build sh test/run.sh
set -e
cd "$(dirname "$0")/.."
gcc -std=c11 -Wall -Wextra -Werror -Isrc test/test_bridge.c src/command.c src/n64_pak.c src/ps2_rumble.c -o /tmp/test_bridge
/tmp/test_bridge
