#!/usr/bin/env bash
# Build firmware projects with ESP-IDF 6.x:
#
#   scripts/build-firmware.sh                  every project below
#   scripts/build-firmware.sh explorer         just one (a name or a path)
#
# Finds ESP-IDF in this order: an environment that is already set up (after
# sourcing export.sh), $IDF_ACTIVATE (an EIM activation script),
# $IDF_PATH/export.sh, an EIM install in ~/.espressif, then ~/esp/esp-idf
# (where Espressif's guide puts it).
set -euo pipefail

ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)

# Loads what an EIM activation script prints in "-e" mode; those scripts
# refuse to be sourced from another script.
load_eim() {
    while IFS='=' read -r key value; do
        case $key in
            PATH) export PATH="$value:$PATH" ;;
            SYSTEM_PATH|"") ;;
            *) export "$key=$value" ;;
        esac
    done < <(sh "$1" -e)
}

# Sources ESP-IDF's own export.sh, which does not expect -e or -u.
load_export() {
    set +eu
    # shellcheck disable=SC1090
    . "$1" >/dev/null
    set -eu
}

if command -v idf.py >/dev/null && [[ -n ${IDF_PATH:-} ]]; then
    : # already set up
elif [[ -n ${IDF_ACTIVATE:-} ]]; then
    load_eim "$IDF_ACTIVATE"
elif [[ -n ${IDF_PATH:-} && -f $IDF_PATH/export.sh ]]; then
    load_export "$IDF_PATH/export.sh"
else
    shopt -s nullglob
    eim=("$HOME"/.espressif/tools/activate_idf_v6*.sh)
    if (( ${#eim[@]} )); then
        load_eim "${eim[${#eim[@]}-1]}" # the last, i.e. newest, by name
    elif [[ -f $HOME/esp/esp-idf/export.sh ]]; then
        load_export "$HOME/esp/esp-idf/export.sh"
    else
        echo "error: ESP-IDF 6.x not found. Install it (see docs/building.md), then" >&2
        echo "source its export.sh, or set IDF_PATH or IDF_ACTIVATE." >&2
        exit 1
    fi
fi

if [[ -n ${IDF_PYTHON_ENV_PATH:-} ]]; then
    python=$IDF_PYTHON_ENV_PATH/bin/python
else
    python=python3
fi
version=$("$python" "$IDF_PATH/tools/idf.py" --version 2>/dev/null || true)
case $version in
    *"ESP-IDF v6."*) ;;
    *) echo "warning: this was written for ESP-IDF 6.x; found: ${version:-unknown}" >&2 ;;
esac
# The probe also supplies the platform bootloader and partition table.
projects=(
    "$ROOT/firmware/examples/m1_probe"
    "$ROOT/firmware/examples/wall_follower"
    "$ROOT/firmware/examples/explorer"
    "$ROOT/firmware/examples/saboteur"
    "$ROOT/firmware/tests/sdk_check"
    "$ROOT/firmware/tests/ability_check"
    "$ROOT/firmware/tests/hog"
)
if (( $# )); then
    projects=()
    for name in "$@"; do
        if [[ -d $name ]]; then
            projects+=("$(cd -- "$name" && pwd)")
        elif [[ -d $ROOT/firmware/examples/$name ]]; then
            projects+=("$ROOT/firmware/examples/$name")
        elif [[ -d $ROOT/firmware/tests/$name ]]; then
            projects+=("$ROOT/firmware/tests/$name")
        else
            echo "error: no firmware project called $name" >&2
            exit 1
        fi
    done
fi
for project in "${projects[@]}"; do
    echo "== building $project"
    "$python" "$IDF_PATH/tools/idf.py" -C "$project" build
done
