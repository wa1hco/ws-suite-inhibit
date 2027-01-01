#!/bin/sh
# Rebuilds contrib/rtlsdr/rtlsdr.dll (MSYS2 mingw64 shell, needs
# mingw-w64-x86_64-libusb for the static libusb-1.0.a).
#   git clone --depth 1 --branch v2.0.2 https://github.com/osmocom/rtl-sdr.git
#   sh build-rtlsdr.sh path/to/rtl-sdr
# libusb, libgcc and winpthread are linked in, so the DLL needs only
# KERNEL32.dll and msvcrt.dll and works next to any MinGW runtime
# (JTSDK's MinGW 8.1 too). Check: objdump -p rtlsdr.dll | grep "DLL Name"
set -e
SRC=${1:?usage: build-rtlsdr.sh path/to/rtl-sdr}
HERE=$(cd "$(dirname "$0")" && pwd)
gcc -O2 -s -shared -o "$HERE/rtlsdr.dll" "$HERE/rtlsdr.def" \
  -I"$SRC/include" -I/mingw64/include/libusb-1.0 \
  "$SRC/src/librtlsdr.c" "$SRC/src/tuner_e4k.c" "$SRC/src/tuner_fc0012.c" \
  "$SRC/src/tuner_fc0013.c" "$SRC/src/tuner_fc2580.c" "$SRC/src/tuner_r82xx.c" \
  -static-libgcc -Wl,-Bstatic -lusb-1.0 -lwinpthread -Wl,-Bdynamic
