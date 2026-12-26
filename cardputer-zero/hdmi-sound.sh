#!/bin/sh
# Moves the game's sound to the HDMI screen, or back: hdmi-sound.sh on|off [PID]
# smw-hdmi runs it. The rest of the system keeps the output it had.
cd "$(dirname "$0")" || exit 1
export LC_ALL=C
mkdir -p logs
kept=logs/hdmi-sound
say() { echo "HDMI sound: $*"; }
command -v pactl >/dev/null || { say "pactl is not installed"; exit 1; }

hdmi_sink() { pactl list sinks short | awk 'tolower($2) ~ /hdmi/ { print $2; exit }'; }
move() { # SINK PID
    pactl list sink-inputs | awk -v pid="$2" '
        /^Sink Input #/ { id = substr($3, 2) }
        $1 == "application.process.id" { gsub(/"/, "", $3); if ($3 == pid) print id }' |
        while read -r stream; do pactl move-sink-input "$stream" "$1"; done
}

if [ "$1" = on ]; then
    usual="$(pactl get-default-sink)"
    sink="$(hdmi_sink)"
    card=
    if [ -z "$sink" ]; then
        # The card is there but switched off. Only use it if the screen says it
        # can play sound, as the game would be silent otherwise.
        found="$(pactl list cards | awk '
            /^Card #/ { name = ""; hdmi = 0; best = "" }
            $1 == "Name:" { name = $2; hdmi = tolower(name) ~ /hdmi/ }
            hdmi && $1 ~ /^output:.*stereo/ && best == "" {
                best = $1; sub(/:$/, "", best); print name, best, (/available: no/ ? "no" : "yes") }' | head -n 1)"
        [ -n "$found" ] || { say "no HDMI sound output on this system"; exit 1; }
        read -r card profile works <<EOF
$found
EOF
        [ "$works" = yes ] || { say "the screen says it cannot play sound"; exit 1; }
        pactl set-card-profile "$card" "$profile" || exit 1
        for _ in 1 2 3 4 5 6 7 8 9 10; do
            sink="$(hdmi_sink)"
            [ -z "$sink" ] || break
            sleep 0.2
        done
        [ -n "$sink" ] || { say "$profile gave no output"; pactl set-card-profile "$card" off; exit 1; }
        # A new output may have become the usual one.
        [ "$(pactl get-default-sink)" = "$usual" ] || pactl set-default-sink "$usual"
    fi
    # One that is still there is from a helper that could not switch back.
    [ -f "$kept" ] || echo "$usual $card" >"$kept"
    move "$sink" "$2"
    say "on, $sink"
else
    [ -f "$kept" ] || exit 0
    read -r usual card <"$kept"
    rm -f "$kept"
    [ -z "${2:-}" ] || move "$usual" "$2"
    [ -z "$card" ] || pactl set-card-profile "$card" off
    say "off"
fi
