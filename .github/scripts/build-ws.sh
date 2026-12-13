#!/usr/bin/env bash
# Configure, build, and test WS Suite.
#
# WS_PACKAGE=1 also builds the platform package. WS_RELEASE_LABEL is the
# tag without the leading v (for example 3.2.1-261010-inhibit). Linux
# writes ws-<label>-linux-amd64.deb. Windows writes WS-<label>-win64.exe.
set -euo pipefail

source_dir=""
build_dir=""
while [ "$#" -gt 0 ]; do
  case "$1" in
    --source) source_dir="$2"; shift 2 ;;
    --build) build_dir="$2"; shift 2 ;;
    *) echo "Unknown argument: $1" >&2; exit 2 ;;
  esac
done

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd "$script_dir/../.." && pwd)"
source_dir="${source_dir:-$repo_root}"
source_dir="$(cd "$source_dir" && pwd)"
build_dir="${build_dir:-$source_dir/build}"
package="${WS_PACKAGE:-0}"
label="${WS_RELEASE_LABEL:-}"
jobs="${CMAKE_BUILD_PARALLEL_LEVEL:-$(nproc)}"
identity="$script_dir/ws-release-identity.py"

case "$(uname -s)" in
  Linux) host=linux ;;
  Darwin) host=macos ;;
  MINGW*|MSYS*|CYGWIN*) host=windows ;;
  *) host=other ;;
esac

# CMake's default C++ compiler is /usr/bin/c++. On Linux that alternative can
# point at clang while g++ is the toolchain this tree is built with.
if [ "$host" != macos ]; then
  export CC="${CC:-gcc}"
  export CXX="${CXX:-g++}"
fi

if [ "$package" = 1 ]; then
  if [ -z "$label" ]; then
    echo "WS_RELEASE_LABEL is required when WS_PACKAGE=1" >&2
    exit 2
  fi
  python3 "$identity" --label "$label" >/dev/null
  if [ "$host" != linux ] && [ "$host" != windows ]; then
    echo "Packaging is implemented for Linux (.deb) and Windows (.exe)" >&2
    exit 2
  fi
fi

# Ubuntu and MSYS2 ship the module as libusb-1.0. FindUsb asks pkg-config
# for usb-1.0, which is the name this tree has always used.
if ! pkg-config --exists usb-1.0; then
  if ! pkg-config --exists libusb-1.0; then
    echo "libusb is not installed (need libusb-1.0.pc)" >&2
    exit 1
  fi
  usb_pc_dir="$build_dir/pkgconfig"
  mkdir -p "$usb_pc_dir"
  cat > "$usb_pc_dir/usb-1.0.pc" <<EOF
Name: usb-1.0
Description: Compatibility name for libusb-1.0
Version: $(pkg-config --modversion libusb-1.0)
Requires: libusb-1.0
EOF
  export PKG_CONFIG_PATH="${usb_pc_dir}${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
fi

launchers=()
if command -v ccache >/dev/null 2>&1; then
  launchers+=(
    -DCMAKE_C_COMPILER_LAUNCHER=ccache
    -DCMAKE_CXX_COMPILER_LAUNCHER=ccache
    -DCMAKE_Fortran_COMPILER_LAUNCHER=ccache
  )
  ccache --zero-stats || true
fi

cmake_args=(
  -S "$source_dir"
  -B "$build_dir"
  -G Ninja
  -DCMAKE_BUILD_TYPE=Release
  -DWSJT_SKIP_MANPAGES=ON
  -DWSJT_GENERATE_DOCS=OFF
  -DWSJT_BUILD_UTILS=ON
  -DCMAKE_Fortran_FLAGS="-fallow-argument-mismatch -std=legacy"
  -Wno-dev
)
if [ "${#launchers[@]}" -gt 0 ]; then
  cmake_args+=("${launchers[@]}")
fi
if [ -n "${OMNIRIG_TYPE_LIB:-}" ]; then
  cmake_args+=(-DOMNIRIG_TYPE_LIB="${OMNIRIG_TYPE_LIB}")
fi

echo "Configuring ${host} build in ${build_dir}"
cmake "${cmake_args[@]}"
cmake --build "$build_dir" --parallel "$jobs"

require_binary() {
  local name="$1" path
  while IFS= read -r path; do
    case "$path" in
      */CMakeFiles/*) continue ;;
    esac
    echo "$path"
    return 0
  done < <(find "$build_dir" -type f \( -name "$name" -o -name "${name}.exe" \))
  echo "Required binary was not built: ${name}" >&2
  return 1
}

# OUTPUT_NAME values from CMakeLists.txt, map65/CMakeLists.txt, and qmap/CMakeLists.txt.
ws_bin="$(require_binary ws)"
eme65_bin="$(require_binary eme65)"
wsmap_bin="$(require_binary wsmap)"
version_bin="$(require_binary ws_app_version)"
inhibit_bin="$(require_binary inhibit-test)"
echo "Built ${ws_bin}"
echo "Built ${eme65_bin}"
echo "Built ${wsmap_bin}"
echo "Built ${version_bin}"
echo "Built ${inhibit_bin}"

version_line="$("$version_bin" -v | tr -d '\r')"
echo "ws_app_version -v: ${version_line}"
case "$version_line" in
  "WS "[0-9]*) ;;
  *)
    echo "ws_app_version -v printed '${version_line}', expected 'WS <version>'" >&2
    exit 1
    ;;
esac
if [ "$package" = 1 ]; then
  numeric="$(python3 "$identity" --label "$label" --field numeric)"
  case "$version_line" in
    "WS ${numeric}") ;;
    *)
      echo "ws_app_version -v printed '${version_line}', expected 'WS ${numeric}' for ${label}" >&2
      exit 1
      ;;
  esac
fi

export QT_QPA_PLATFORM="${QT_QPA_PLATFORM:-offscreen}"
required_tests=(
  test_qt_helpers
  test_pin_combiner
  test_tx_inhibit_thread_priority
  test_inhibit_status_datagram
  test_tx_inhibit_logic
  test_tx_inhibit_gate
)
for name in "${required_tests[@]}"; do
  if ! ctest --test-dir "$build_dir" -N -R "^${name}$" | tr -d '\r' | grep -E -q "Total Tests: 1$"; then
    echo "Required test was not registered: ${name}" >&2
    ctest --test-dir "$build_dir" -N >&2 || true
    exit 1
  fi
done
ctest --test-dir "$build_dir" --output-on-failure --timeout 180

if [ "$package" != 1 ]; then
  if command -v ccache >/dev/null 2>&1; then
    ccache --show-stats || true
  fi
  echo "Build and tests passed"
  exit 0
fi

deb_name="$(python3 "$identity" --label "$label" --field deb)"
exe_name="$(python3 "$identity" --label "$label" --field exe)"

if [ "$host" = linux ]; then
  (
    cd "$build_dir"
    cpack -G DEB \
      -D "CPACK_PACKAGE_VERSION=${label}" \
      -D "CPACK_DEBIAN_FILE_NAME=${deb_name}"
  )
  deb_path="${build_dir}/${deb_name}"
  if [ ! -f "$deb_path" ]; then
    echo "cpack did not write ${deb_path}" >&2
    find "$build_dir" -maxdepth 2 -name '*.deb' -print >&2 || true
    exit 1
  fi
  payload="$(mktemp -d)"
  dpkg-deb -x "$deb_path" "$payload"
  for binary in ws eme65 wsmap ws_app_version; do
    installed="${payload}/usr/bin/${binary}"
    if [ ! -f "$installed" ]; then
      echo "Debian package is missing /usr/bin/${binary}" >&2
      find "$payload" -type f -name "${binary}*" -print >&2 || true
      exit 1
    fi
    if ldd "$installed" | grep -q 'not found'; then
      echo "${binary} is missing a shared library:" >&2
      ldd "$installed" >&2
      exit 1
    fi
  done
  rm -rf "$payload"
  echo "Linux package: ${deb_path}"
fi

if [ "$host" = windows ]; then
  if ! command -v makensis >/dev/null 2>&1; then
    for candidate in "/c/Program Files (x86)/NSIS" "/c/Program Files/NSIS"; do
      if [ -x "${candidate}/makensis.exe" ]; then
        export PATH="${candidate}:${PATH}"
      fi
    done
  fi
  if ! command -v makensis >/dev/null 2>&1; then
    echo "makensis was not found; install NSIS before packaging" >&2
    exit 1
  fi
  (
    cd "$build_dir"
    cpack -G NSIS \
      -D "CPACK_PACKAGE_VERSION=${label}" \
      -D "CPACK_PACKAGE_FILE_NAME=WS-${label}-win64" \
      -D "CPACK_NSIS_EXTRA_DEFINES=Target amd64-unicode"
  )
  exe_path="${build_dir}/${exe_name}"
  if [ ! -f "$exe_path" ]; then
    echo "cpack did not write ${exe_path}" >&2
    find "$build_dir" -maxdepth 2 -name '*.exe' -print >&2 || true
    exit 1
  fi
  echo "Windows package: ${exe_path}"
fi

if command -v ccache >/dev/null 2>&1; then
  ccache --show-stats || true
fi
