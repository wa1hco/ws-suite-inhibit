#!/usr/bin/env bash
# Build Hamlib into PREFIX. UCRT64 does not publish a hamlib package.
# WS Suite's changelog names 4.7.3; the newest public Hamlib tag on that
# line is 4.7.2, which is what the workflow passes.
set -euo pipefail

if [ "$#" -ne 2 ]; then
  echo "Usage: build-hamlib-windows.sh TAG PREFIX" >&2
  exit 2
fi

tag="$1"
prefix="$2"

if [ -f "$prefix/lib/pkgconfig/hamlib.pc" ]; then
  echo "Hamlib ${tag} already installed in ${prefix}"
  exit 0
fi

for tool in git gcc autoconf automake libtool make pkg-config; do
  if ! command -v "$tool" >/dev/null 2>&1; then
    echo "Missing ${tool}; install it before building Hamlib" >&2
    exit 1
  fi
done

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
git clone --depth 1 --branch "$tag" https://github.com/Hamlib/Hamlib.git "$work/src"
# Hamlib 4.7.2 calls assert() in the Windows timer setup without including
# assert.h. GCC 14 and later rejects that implicit declaration.
python3 - "$work/src/lib/precise_time.c" <<'PY'
import pathlib
import sys

path = pathlib.Path(sys.argv[1])
text = path.read_text(encoding="utf-8")
if "#include <assert.h>" not in text:
    old = "#include <windows.h>\n"
    if old not in text:
        raise SystemExit("Hamlib precise_time.c no longer has the Windows include")
    path.write_text(text.replace(old, old + "#include <assert.h>\n", 1), encoding="utf-8")
PY
(
  cd "$work/src"
  ./bootstrap
  ./configure \
    --prefix="$prefix" \
    --enable-shared \
    --disable-static \
    --without-cxx-binding \
    --without-readline \
    CFLAGS="-O2 -DNDEBUG"
  make -j"$(nproc)"
  make install
)

if [ ! -f "$prefix/lib/pkgconfig/hamlib.pc" ]; then
  echo "Hamlib pkg-config file was not installed under ${prefix}" >&2
  find "$prefix" -name 'hamlib.pc' -print >&2 || true
  exit 1
fi
echo "Hamlib ${tag} installed in ${prefix}"
