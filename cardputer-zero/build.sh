#!/usr/bin/env bash
# Cross-compile for the CardputerZero on a 64-bit Ubuntu PC.
#   build.sh bench               engine speed test, no ROM needed
#   build.sh game /path/smw.sfc  build and pack the game, from your own US ROM
#   build.sh pack /path/smw.sfc  pack an already built game again
# Output goes to cardputer-zero/build/ (ignored by git).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(dirname "$here")"
out="$here/build"
jobs="${JOBS:-$(nproc)}"

# The engine is a submodule of another project, so changes to it live here.
patch_engine() {
    local patch
    for patch in "$here"/patches/*.patch; do
        if git -C "$root/snesrecomp" apply --check "$patch" 2>/dev/null; then
            git -C "$root/snesrecomp" apply "$patch"
        elif ! git -C "$root/snesrecomp" apply --check --reverse "$patch"; then
            echo "$(basename "$patch") does not fit the engine in snesrecomp/." >&2
            exit 1
        fi
    done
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
pack_game() {
    local pack="$out/smw-cardputer"
    rm -rf "$pack"
    mkdir -p "$pack"
    cp "$out/game/SuperMarioWorldCardputerZero" "$here/run-test.sh" "$pack/"
    cp -r "$out/game/assets" "$out/game/mods" "$pack/"
    cp "$1" "$pack/smw.sfc"
    aarch64-linux-gnu-strip "$pack/SuperMarioWorldCardputerZero"
    # Up to [Sound] only: [KeyMap] has a Fullscreen hotkey of its own.
    sed -e '1,/^\[Sound\]/{' \
        -e 's/^WindowSize = .*/WindowSize = 320x170/' \
        -e 's/^Fullscreen = .*/Fullscreen = 1/' \
        -e 's/^SkipLauncher = .*/SkipLauncher = 1/' \
        -e 's/^OutputMethod = .*/OutputMethod = SDL-Software/' \
        -e '}' "$root/config.ini" >"$pack/config.ini"
    tar -C "$out" -czf "$out/smw-cardputer.tar.gz" smw-cardputer
    echo "Built $out/smw-cardputer.tar.gz"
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
    pack_game "$rom"
    ;;
*)
    sed -n '2,6s/^# \{0,1\}//p' "$0"
    exit 2
    ;;
esac
