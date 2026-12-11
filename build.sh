#!/bin/bash
# Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
#
# build.sh - Development build for FRANK OS
#
# Builds firmware WITHOUT USB HID (USB CDC stdio for debug output).
# For release builds with USB HID enabled, use release.sh instead.
#
# Usage: ./build.sh
#   Builds for the ClockworkPi PicoCalc (Raspberry Pi Pico 2 W).
#

set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

echo "FRANK OS Development Build — ClockworkPi PicoCalc (Pico 2 W)"
echo "USB HID: OFF (stdio on USB CDC and UART0)"
echo ""

rm -rf build
mkdir build
cd build

cmake ..
make -j$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)
