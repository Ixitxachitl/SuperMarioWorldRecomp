#!/usr/bin/env bash
# Cross-compile for the CardputerZero on a 64-bit Debian/Ubuntu PC.
#   build.sh bench              engine speed test, no ROM needed
#   build.sh game /path/smw.sfc the game, from your own US ROM
# Output goes to cardputer-zero/build/ (ignored by git).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(dirname "$here")"
out="$here/build"
jobs="${JOBS:-$(nproc)}"

case "${1:-}" in
bench)
    cmake -S "$here/bench" -B "$out/bench" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="$here/aarch64-linux-gnu.cmake"
    cmake --build "$out/bench" --parallel "$jobs"
    echo "Built $out/bench/cz-engine-bench"
    ;;
game)
    rom="$(realpath "${2:?usage: build.sh game /path/to/smw.sfc}")"
    python3 "$root/snesrecomp/tools/build_game.py" --title "$root" --rom "$rom" \
        --metadata title-cardputer-zero.json --profile release --jobs "$jobs" \
        --build-dir "$out/game" --cache "$out/cache" \
        --define=-DCMAKE_TOOLCHAIN_FILE="$here/aarch64-linux-gnu.cmake" \
        --define=-DSNESRECOMP_SDL_GLES2_ONLY=ON
    echo "Built $out/game/SuperMarioWorldCardputerZero"
    ;;
*)
    sed -n '2,5s/^# \{0,1\}//p' "$0"
    exit 2
    ;;
esac
