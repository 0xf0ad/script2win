#!/usr/bin/env bash
# Phase 0 Webots spike for script2win: builds the supervisor and runs Webots
# R2027a from the tarball in .deps/, inside a Nix FHS shell on NixOS.
#
#   webots/spike/spike.sh build    build the FHS shell (NixOS) and the supervisor
#   webots/spike/spike.sh gui      open the maze in Webots; the robot loops
#   webots/spike/spike.sh batch    run once, fast, no rendering; record HTML5; check the end
#   webots/spike/spike.sh record   run once on this display; record MP4, HTML5 and PNG
#   webots/spike/spike.sh xvfb     the same as record, on a virtual display
#
# WEBOTS_HOME defaults to .deps/webots-R2027a/webots. Results go to
# webots/spike/out/. Webots keeps its settings in .deps/webots-state/, with
# telemetry and the update check off, so nothing is written to ~/.config.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../.." && pwd)"
WEBOTS_HOME="${WEBOTS_HOME:-$root/.deps/webots-R2027a/webots}"
state="$root/.deps/webots-state"
world="$here/worlds/spike.wbt"
controller="$here/controllers/spike_director"
prefix=()

# Prints the command that enters the FHS shell on NixOS, building it once;
# prints nothing elsewhere.
fhs() {
    [ -e /etc/NIXOS ] || return 0
    if [ ! -x "$root/.deps/webots-fhs/bin/webots-fhs" ]; then
        nix-build "$here/../fhs.nix" -o "$root/.deps/webots-fhs" >&2
    fi
    echo "$root/.deps/webots-fhs/bin/webots-fhs"
}

# Prints the xvfb-run to use: the system's, or on NixOS one built once.
xvfb() {
    if command -v xvfb-run > /dev/null; then
        command -v xvfb-run
    elif [ -e /etc/NIXOS ]; then
        [ -x "$root/.deps/xvfb-run/bin/xvfb-run" ] ||
            nix-build '<nixpkgs>' -A xvfb-run -o "$root/.deps/xvfb-run" >&2
        echo "$root/.deps/xvfb-run/bin/xvfb-run"
    else
        echo "spike: install xvfb-run (Ubuntu: apt install xvfb)" >&2
        exit 2
    fi
}

# Writes Webots' settings once: no telemetry, no update check, no first-launch
# dialogs. Qt reads a section called [General] as keys outside any section, so
# Webots' "General" group is spelt [%General].
settings() {
    local conf="$state/config/Cyberbotics/Webots-R2027a.conf"

    [ -e "$conf" ] && return 0
    mkdir -p "$(dirname "$conf")" "$state/cache"
    printf '%s\n' '[%General]' 'checkWebotsUpdateOnStartup=false' 'telemetry=false' \
        'theme=webots_night.qss' '' '[Internal]' 'firstLaunch=false' > "$conf"
}

# Writes a fontconfig file listing Webots' own fonts. The fontconfig Webots
# bundles cannot read NixOS's newer /etc/fonts, and NixOS keeps its fonts
# outside /usr/share/fonts, so on NixOS Webots uses only the fonts it ships.
fonts() {
    mkdir -p "$state/cache"
    cat > "$state/fonts.conf" << EOF
<?xml version="1.0"?>
<!DOCTYPE fontconfig SYSTEM "urn:fontconfig:fonts.dtd">
<fontconfig>
  <dir>$WEBOTS_HOME/resources/fonts</dir>
  <cachedir>$state/cache/fontconfig</cachedir>
</fontconfig>
EOF
    echo "$state/fonts.conf"
}

# Builds the supervisor under the project's C++ rules: C++11, no exceptions, no RTTI.
build() {
    fhs > /dev/null
    "${CXX:-g++}" -std=c++11 -O2 -Wall -Wextra -fno-exceptions -fno-rtti \
        -I"$WEBOTS_HOME/include/controller/c" "$controller/spike_director.cpp" \
        -L"$WEBOTS_HOME/lib/controller" -lController \
        -Wl,-rpath,"$WEBOTS_HOME/lib/controller" -o "$controller/spike_director"
}

# Runs Webots with the environment its launcher sets, but not the launcher
# itself, which writes a desktop file into ~/.local/share/applications.
run_webots() {
    local shell cmd

    shell="$(fhs)"
    settings
    cmd=(env "LD_LIBRARY_PATH=$WEBOTS_HOME/lib/webots" "WEBOTS_ORIGINAL_LD_LIBRARY_PATH="
        "QT_QPA_PLATFORM=xcb" "QT_ENABLE_HIGHDPI_SCALING=1"
        "XDG_CONFIG_HOME=$state/config" "XDG_CACHE_HOME=$state/cache"
        "WEBOTS_TMPDIR=${TMPDIR:-/tmp}" "$WEBOTS_HOME/bin/webots-bin" "$@")
    if [ -n "$shell" ]; then
        cmd=("$shell" -c 'exec "$@"' webots env "FONTCONFIG_FILE=$(fonts)" "${cmd[@]}")
    fi
    "${prefix[@]}" "${cmd[@]}"
}

case "${1:-}" in
build)
    build
    ;;
gui)
    build
    run_webots --mode=realtime "$world"
    ;;
batch)
    build
    mkdir -p "$here/out/batch"
    export S2W_SPIKE_QUIT=1 S2W_SPIKE_ANIMATION="$here/out/batch/spike.html"
    run_webots --batch --mode=fast --no-rendering --minimize --stdout --stderr "$world"
    ;;
record | xvfb)
    build
    mkdir -p "$here/out/$1"
    export S2W_SPIKE_QUIT=1 S2W_SPIKE_MOVIE="$here/out/$1/spike.mp4"
    export S2W_SPIKE_ANIMATION="$here/out/$1/spike.html" S2W_SPIKE_SHOT="$here/out/$1/final.png"
    if [ "$1" = xvfb ]; then
        prefix=("$(xvfb)" -a -s "-screen 0 1920x1080x24")
    fi
    run_webots --batch --mode=fast --minimize --stdout --stderr "$world"
    ;;
*)
    sed -n '2,13s/^# \{0,1\}//p' "$0" >&2
    exit 2
    ;;
esac
