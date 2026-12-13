#!/usr/bin/env bash
# Packages for an Ubuntu 24.04 build of WS Suite (Qt 5, not the Qt 6
# images used by wa1hco/wsjtx-inhibit).
set -euo pipefail

export DEBIAN_FRONTEND=noninteractive
sudo apt-get update
sudo apt-get install -y --no-install-recommends \
  build-essential cmake ninja-build ccache pkg-config \
  gfortran \
  libfftw3-dev \
  qtbase5-dev qttools5-dev qttools5-dev-tools \
  qtmultimedia5-dev libqt5serialport5-dev libqt5websockets5-dev \
  libqt5sql5-sqlite \
  libusb-1.0-0-dev libudev-dev \
  libboost-dev libboost-log-dev \
  libhamlib-dev libhamlib-utils \
  portaudio19-dev \
  python3 \
  file dpkg-dev
