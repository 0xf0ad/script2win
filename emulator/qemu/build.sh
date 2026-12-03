#!/usr/bin/env bash
# Fetch, patch and build Espressif's QEMU fork for the ESP32-C3.
#
#   emulator/qemu/build.sh        # clone (if needed), patch, configure, build
#
# Needs git, diff, a C compiler, ninja, pkg-config, Python 3.8+ (with tomli if
# older than 3.11) and the development files for glib, pixman, libgcrypt,
# libseccomp and zlib (libfdt too, or it is downloaded). docs/building.md lists the packages for common distributions;
# on NixOS, run this inside `nix-shell`. QEMU_SRC and QEMU_BUILD override
# where it works.
set -euo pipefail

QEMU_REPO=https://github.com/espressif/qemu.git
# Same release that ESP-IDF v6.1.1 pins in tools/tools.json.
QEMU_TAG=esp-develop-9.2.2-20260417
QEMU_COMMIT=40edccac415693c5130f91c01d84176ae6008566

HERE=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd -- "$HERE/../.." && pwd)
SRC=${QEMU_SRC:-$ROOT/.deps/qemu-src}
BUILD=${QEMU_BUILD:-$ROOT/.deps/qemu-build}

# Stops early, listing what is missing, before QEMU's configure gets confused.
check_deps() {
    local missing=()
    local tool lib

    for tool in git ninja pkg-config python3 diff; do
        command -v "$tool" >/dev/null || missing+=("$tool")
    done
    command -v cc >/dev/null || command -v gcc >/dev/null || missing+=("a C compiler (cc)")
    for lib in glib-2.0 pixman-1 libseccomp zlib; do
        pkg-config --exists "$lib" 2>/dev/null || missing+=("$lib development files")
    done
    if command -v python3 >/dev/null; then
        python3 -c 'import sys; sys.exit(sys.version_info < (3, 8))' ||
            missing+=("Python 3.8 or later")
        # QEMU makes a virtual environment: it needs ensurepip, or pip and setuptools.
        python3 -c 'import importlib.util as u, sys; sys.exit(not (u.find_spec("ensurepip") or
            (u.find_spec("pip") and u.find_spec("setuptools"))))' ||
            missing+=("Python's venv support (Debian/Ubuntu: python3-venv)")
        # Python before 3.11 has no built-in TOML reader; QEMU then needs tomli.
        python3 -c 'import sys; sys.exit(sys.version_info < (3, 11))' 2>/dev/null ||
            python3 -c 'import tomli' 2>/dev/null ||
            missing+=("the tomli Python module, as Python is older than 3.11 (python3-tomli)")
    fi
    if (( ${#missing[@]} )); then
        echo "error: missing build dependencies:" >&2
        printf '  - %s\n' "${missing[@]}" >&2
        echo "See docs/building.md for each distribution's packages." >&2
        exit 1
    fi
}

check_deps

if [[ ! -f $SRC/configure ]]; then
    git -c advice.detachedHead=false clone --depth 1 --branch "$QEMU_TAG" "$QEMU_REPO" "$SRC"
fi

actual=$(git -C "$SRC" rev-parse HEAD)
if [[ $actual != "$QEMU_COMMIT" ]]; then
    echo "error: $SRC is at $actual, expected $QEMU_COMMIT ($QEMU_TAG)" >&2
    exit 1
fi

# Our additions: new files are copied in, edits to existing files are patches.
if [[ -d $HERE/overlay ]]; then
    # -p keeps timestamps so unchanged files do not force a rebuild.
    cp -rp "$HERE/overlay/." "$SRC/"
fi
shopt -s nullglob
for p in "$HERE"/patches/*.patch; do
    if git -C "$SRC" apply --reverse --check "$p" 2>/dev/null; then
        continue # already applied
    fi
    if ! git -C "$SRC" apply --verbose "$p"; then
        echo "error: $(basename "$p") does not apply. If the patches changed since" >&2
        echo "$SRC was prepared, delete that directory and run this again." >&2
        exit 1
    fi
done

# Only what the ESP32-C3 machine needs. fdt=auto uses the system libfdt if
# there is one, and otherwise downloads and builds it.
mkdir -p "$BUILD"
if [[ ! -f $BUILD/build.ninja ]]; then
    (cd "$BUILD" && "$SRC/configure" \
        --target-list=riscv32-softmmu \
        --without-default-features \
        --enable-tcg \
        --enable-gcrypt \
        --enable-pixman \
        --enable-seccomp \
        --enable-plugins \
        --enable-fdt=auto \
        --disable-docs \
        --disable-werror \
        --extra-cflags=-Wno-error)
fi

ninja -C "$BUILD" qemu-system-riscv32
echo "built: $BUILD/qemu-system-riscv32"
