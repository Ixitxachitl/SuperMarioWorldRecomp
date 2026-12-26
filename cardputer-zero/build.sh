#!/usr/bin/env bash
# Cross-compile for the CardputerZero on a 64-bit Ubuntu PC.
#   build.sh bench               engine speed test, no ROM needed
#   build.sh game /path/smw.sfc  build and pack the game, from your own US ROM
#   build.sh pack /path/smw.sfc  pack an already built game again
#   build.sh hack /path/smw.sfc /path/hack.bps [NAME [RECORDED]]
#                                convert a ROM hack; HACK may be a patched .sfc,
#                                RECORDED is what "run-test.sh record" made
# Output goes to cardputer-zero/build/ (ignored by git).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(dirname "$here")"
out="$here/build"
jobs="${JOBS:-$(nproc)}"

# The engine is a submodule of another project, so changes to it live here.
# A copy of what was applied is kept, to take it back when a patch changes.
patch_engine() {
    local engine="$root/snesrecomp" patch="$here/patches/present-thread.patch"
    local applied="$out/applied.patch"
    mkdir -p "$out"
    if [ -f "$applied" ] && ! cmp -s "$applied" "$patch" &&
        git -C "$engine" apply --check --reverse "$applied" 2>/dev/null; then
        git -C "$engine" apply --reverse "$applied"
    fi
    if git -C "$engine" apply --check "$patch" 2>/dev/null; then
        git -C "$engine" apply "$patch"
    elif ! git -C "$engine" apply --check --reverse "$patch" 2>/dev/null; then
        echo "The engine in snesrecomp/ has other changes, so the patch does not fit." >&2
        echo "To drop those changes: git -C snesrecomp checkout -- runner" >&2
        exit 1
    fi
    cp "$patch" "$applied"
}

build_game() {
    patch_engine
    python3 "$root/snesrecomp/tools/build_game.py" --title "$root" --rom "$1" \
        --metadata title-cardputer-zero.json --profile release --jobs "$jobs" \
        --build-dir "$out/game" --cache "$out/cache" \
        --define=-DCMAKE_TOOLCHAIN_FILE="$here/aarch64-linux-gnu.cmake" \
        --define=-DSNESRECOMP_SDL_BACKEND=SDL2
}

# One folder to copy to the device. It holds the ROM: keep it private.
# pack_game ROM BUILT_GAME FOLDER_NAME
pack_game() {
    local pack="$out/$3" built="$2"
    rm -rf "$pack"
    mkdir -p "$pack/mods/preloaded"
    cp "$built/SuperMarioWorldCardputerZero" "$here/run-test.sh" "$here/play.sh" \
        "$here/settings.sh" "$here/keybinds.default.ini" \
        "$here/install-launcher.sh" "$here/hdmi-sound.sh" "$here/hdmi-screen.sh" "$here/icon.png" "$pack/"
    # Shows the pictures on an HDMI screen. A small program of its own.
    aarch64-linux-gnu-gcc -mcpu=cortex-a53 -O2 -Wall -Wextra -I"$root/src" \
        "$here/hdmi_view.c" "$here/hdmi_direct.c" "$here/hdmi_wayland.c" "$here"/wayland/*.c -o "$pack/smw-hdmi" \
        $(PKG_CONFIG_LIBDIR=/usr/lib/aarch64-linux-gnu/pkgconfig pkg-config --cflags --libs sdl2 wayland-client libdrm)
    aarch64-linux-gnu-strip "$pack/smw-hdmi"
    cp -r "$built/assets" "$pack/"
    [ ! -d "$built/mods" ] || cp -r "$built/mods" "$pack/"
    cp "$1" "$pack/smw.sfc"
    # The names of its functions, for run-test.sh profile.
    aarch64-linux-gnu-nm -n --defined-only "$pack/SuperMarioWorldCardputerZero" |
        awk '$2 ~ /^[tTwW]$/ && $3 !~ /^\$/ { print $1, $3 }' | gzip -9 >"$pack/functions.gz"
    aarch64-linux-gnu-strip "$pack/SuperMarioWorldCardputerZero"
    # settings.sh adjusts it. A new name, so an update keeps changed settings.
    sed 's/^IgnoreAspectRatio = .*/IgnoreAspectRatio = 1/' "$root/config.ini" >"$pack/config.default.ini"
}
archive() {
    tar -C "$out" -czf "$out/$1.tar.gz" "$1"
    echo "Built $out/$1.tar.gz"
}

# A hack is converted like the game itself, with less known about it.
build_hack() {
    local rom hack name id
    rom="$(realpath -e "$1")"
    hack="$(realpath -e "$2")"
    name="${3:-$(basename "$hack" | sed 's/\.[^.]*$//; s/[^A-Za-z0-9.]/ /g; s/  */ /g')}"
    name="$(printf %s "$name" | tr -d '"\\')"
    id="$(printf %s "$name" | tr 'A-Z' 'a-z' | sed 's/[^a-z0-9]\{1,\}/-/g; s/^-//; s/-$//')"
    [ -n "$id" ] || { echo "Give the hack a name with letters or digits." >&2; exit 1; }
    patch_engine
    local work="$out/hacks/$id" ran=()
    if [ -n "${4:-}" ]; then
        mkdir -p "$work"
        cp "$4" "$work/ran-$(sha256sum "$4" | cut -c1-12).json"
    fi
    for file in "$work"/ran-*.json; do [ ! -f "$file" ] || ran+=(--ran "$file"); done
    python3 "$here/hack/make_hack.py" "$rom" "$hack" "$name" "$work" --jobs "$jobs" ${ran[@]+"${ran[@]}"}
    pack_game "$work/smw.sfc" "$work/game" "smw-hack-$id"
    printf '%s\n%s\n' "smw-hack-$id" "$name" >"$out/smw-hack-$id/launcher-name"
    cat "$work/report.txt"
    archive "smw-hack-$id"
}

case "${1:-}" in
bench)
    cmake -S "$here/bench" -B "$out/bench" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="$here/aarch64-linux-gnu.cmake"
    cmake --build "$out/bench" --parallel "$jobs"
    echo "Built $out/bench/cz-engine-bench"
    ;;
game | pack)
    rom="$(realpath -e "${2:?give the path to your ROM}")"
    [ "$1" = pack ] || build_game "$rom"
    pack_game "$rom" "$out/game" smw-cardputer
    archive smw-cardputer
    ;;
hack)
    build_hack "${2:?give the path to your original ROM}" "${3:?give the path to the hack}" "${4:-}" "${5:-}"
    ;;
*)
    sed -n '2,10s/^# \{0,1\}//p' "$0"
    exit 2
    ;;
esac
