#!/bin/sh
# Starts the game on the CardputerZero. The launcher entry runs this.
cd "$(dirname "$0")" || exit 1

# The launcher may run as a system service, whose programs are not told where
# the user's sound server is.
if [ -z "${XDG_RUNTIME_DIR:-}" ] && [ -d "/run/user/$(id -u)" ]; then
    export XDG_RUNTIME_DIR="/run/user/$(id -u)"
fi
{
    echo "user $(id -un), groups $(id -Gn)"
    echo "XDG_RUNTIME_DIR=${XDG_RUNTIME_DIR:-} SDL_VIDEODRIVER=${SDL_VIDEODRIVER:-}" \
        "DISPLAY=${DISPLAY:-} WAYLAND_DISPLAY=${WAYLAND_DISPLAY:-}"
} >run.log 2>&1

# The buttons by their place, so that they are the same in every mode of a pad.
export SDL_GAMECONTROLLER_USE_BUTTON_LABELS=0
. ./settings.sh 2>>run.log
use_panel >>run.log 2>&1
configure 1 2>>run.log
mods_off 2>>run.log
sh ./hdmi-sound.sh prepare >>run.log 2>&1
usual="$(sh ./hdmi-sound.sh usual 2>/dev/null)"
[ -z "$usual" ] || export PULSE_SINK="$usual"
# The game keeps a log of every run; keep the last few.
ls -t logs/session-*.log 2>/dev/null | tail -n +6 | while read -r old; do rm -f "$old"; done

./SuperMarioWorldCardputerZero --no-launcher --rom smw.sfc >>run.log 2>&1
code=$?
# The game stops when it cannot open sound. Play without it instead.
if [ "$code" -ne 0 ] && grep -q 'audio device open FAILED' run.log; then
    echo "Starting again without sound" >>run.log
    SDL_AUDIODRIVER=dummy ./SuperMarioWorldCardputerZero --no-launcher --rom smw.sfc >>run.log 2>&1
    code=$?
fi
# In case the game did not get to it.
sh ./hdmi-screen.sh give >>run.log 2>&1
sh ./hdmi-sound.sh off >>run.log 2>&1
echo "stopped with code $code" >>run.log
exit "$code"
