#!/usr/bin/env bash
# Runs Webots R2027a or later on a world, as s2w's tests and docs do.
#
#   webots/run-webots.sh [WEBOTS-OPTION...] WORLD   run Webots on WORLD
#   webots/run-webots.sh --setup    on NixOS, build the FHS shell and xvfb-run
#   webots/run-webots.sh --check    say whether Webots can run here; exit 1 if not
#
# Webots is $WEBOTS_HOME, else .deps/webots-R2027a/webots, else
# /usr/local/webots. On NixOS it runs inside the FHS shell built from
# webots/fhs.nix into .deps/webots-fhs (the first run builds it). Without a
# display ($DISPLAY unset) it runs on a virtual one, through xvfb-run.
#
# Webots keeps its settings in .deps/webots-state/, with telemetry and the
# update check off, so nothing is written to ~/.config. Webots' own launcher
# is not used: it writes a desktop file into ~/.local/share/applications.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/.." && pwd)"
state="$root/.deps/webots-state"
if [ -z "${WEBOTS_HOME:-}" ]; then
    WEBOTS_HOME="$root/.deps/webots-R2027a/webots"
    [ -x "$WEBOTS_HOME/bin/webots-bin" ] || WEBOTS_HOME=/usr/local/webots
fi
fhs_shell="$root/.deps/webots-fhs/bin/webots-fhs"
nixos=false
[ -e /etc/NIXOS ] && nixos=true

# Builds the FHS shell on NixOS, once.
build_fhs() {
    $nixos || return 0
    [ -x "$fhs_shell" ] || nix-build "$here/fhs.nix" -o "$root/.deps/webots-fhs" >&2
}

# Prints the xvfb-run to use: the system's, or on NixOS one built once.
xvfb() {
    if command -v xvfb-run > /dev/null; then
        command -v xvfb-run
    elif $nixos; then
        [ -x "$root/.deps/xvfb-run/bin/xvfb-run" ] ||
            nix-build '<nixpkgs>' -A xvfb-run -o "$root/.deps/xvfb-run" >&2
        echo "$root/.deps/xvfb-run/bin/xvfb-run"
    else
        echo "run-webots: no display and no xvfb-run (Ubuntu: apt install xvfb)" >&2
        exit 1
    fi
}

# Says what stops Webots from running here, without building anything.
check() {
    if [ ! -x "$WEBOTS_HOME/bin/webots-bin" ]; then
        echo "no Webots at $WEBOTS_HOME (set WEBOTS_HOME)"
        return 1
    fi
    if $nixos && [ ! -x "$fhs_shell" ]; then
        echo "the FHS shell is not built: run webots/run-webots.sh --setup"
        return 1
    fi
    if [ -z "${DISPLAY:-}" ] && ! command -v xvfb-run > /dev/null &&
        [ ! -x "$root/.deps/xvfb-run/bin/xvfb-run" ]; then
        echo "no display and no xvfb-run: run webots/run-webots.sh --setup, or install xvfb"
        return 1
    fi
    return 0
}

# Writes Webots' settings once: no telemetry, no update check, no first-launch
# dialogs. Qt reads a section called [General] as keys outside any section, so
# Webots' "General" group is spelt [%General].
settings() {
    local conf="$state/config/Cyberbotics/Webots-R2027a.conf"

    mkdir -p "$(dirname "$conf")" "$state/cache"
    [ -e "$conf" ] && return 0
    printf '%s\n' '[%General]' 'checkWebotsUpdateOnStartup=false' 'telemetry=false' \
        '' '[Internal]' 'firstLaunch=false' > "$conf"
}

# Writes a fontconfig file listing Webots' own fonts, for NixOS: the
# fontconfig Webots bundles cannot read NixOS's newer /etc/fonts.
fonts() {
    cat > "$state/fonts.conf" << EOF
<?xml version="1.0"?>
<!DOCTYPE fontconfig SYSTEM "urn:fontconfig:fonts.dtd">
<fontconfig>
  <dir>$WEBOTS_HOME/resources/fonts</dir>
  <cachedir>$state/cache/fontconfig</cachedir>
</fontconfig>
EOF
}

case "${1:-}" in
--setup)
    build_fhs
    [ -n "${DISPLAY:-}" ] || xvfb > /dev/null
    check
    exit
    ;;
--check)
    check
    exit
    ;;
"" | -h | --help)
    sed -n '2,15s/^# \{0,1\}//p' "$0"
    exit 2
    ;;
esac

if ! why="$(check)"; then
    case "$why" in
    "the FHS shell"* | "no display"*) build_fhs ;;
    *) echo "run-webots: $why" >&2; exit 1 ;;
    esac
fi
settings
cmd=(env "LD_LIBRARY_PATH=$WEBOTS_HOME/lib/webots" "WEBOTS_ORIGINAL_LD_LIBRARY_PATH="
    "QT_QPA_PLATFORM=xcb" "XDG_CONFIG_HOME=$state/config" "XDG_CACHE_HOME=$state/cache"
    "WEBOTS_TMPDIR=${TMPDIR:-/tmp}" "$WEBOTS_HOME/bin/webots-bin" "$@")
if $nixos; then
    fonts
    cmd=("$fhs_shell" -c 'exec "$@"' webots env "FONTCONFIG_FILE=$state/fonts.conf" "${cmd[@]}")
fi
if [ -z "${DISPLAY:-}" ]; then
    cmd=("$(xvfb)" -a -s "-screen 0 1920x1080x24" "${cmd[@]}")
fi
exec "${cmd[@]}"
