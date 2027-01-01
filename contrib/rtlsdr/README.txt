rtlsdr.dll for WS-MAP's built-in RTL-SDR input (qmap/rtlinput.cpp loads it
at run time from the program folder first).

librtlsdr 2.0.2 (osmocom, https://github.com/osmocom/rtl-sdr, tag v2.0.2,
commit 619ac31), GPL-2.0-or-later, see COPYING-rtl-sdr. libusb 1.0.28
(MSYS2 mingw-w64-x86_64-libusb), LGPL-2.1-or-later, see COPYING-libusb,
is linked in statically. Built with build-rtlsdr.sh (MSYS2 GCC 16.1);
rtlsdr.def exports the rtlsdr_* API only.

Depends on KERNEL32.dll and msvcrt.dll only. The dongle needs the WinUSB
driver (Zadig), as for every RTL-SDR program on Windows.
