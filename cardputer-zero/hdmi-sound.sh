#!/bin/sh
# Moves the game's sound to the HDMI screen, or back: hdmi-sound.sh on|off [PID]
# smw-hdmi runs it. The rest of the system keeps the output it had.
# play.sh runs "hdmi-sound.sh prepare" before the game.
cd "$(dirname "$0")" || exit 1
export LC_ALL=C
mkdir -p logs
kept=logs/hdmi-sound
say() { echo "HDMI sound: $*"; }
command -v pactl >/dev/null || { say "pactl is not installed"; exit 1; }

hdmi_sink() { pactl list sinks short | awk 'tolower($2) ~ /hdmi/ { print $2; exit }'; }
usual_sink() { # the one that is not HDMI, even if HDMI became the default
    sink="$(pactl get-default-sink)"
    case "$sink" in
    *hdmi*) other="$(pactl list sinks short | awk 'tolower($2) !~ /hdmi/ { print $2; exit }')"
        sink="${other:-$sink}" ;;
    esac
    echo "$sink"
}
# "CARD PROFILE yes|no" for HDMI; no profile when the sound system found none.
hdmi_card() {
    pactl list cards | awk '
        function say() { if (hdmi && !done) { print name, best, works; done = 1 } }
        /^Card #/ { say(); hdmi = 0; best = works = "" }
        $1 == "Name:" { name = $2; hdmi = tolower(name) ~ /hdmi/ }
        hdmi && $1 ~ /^output:.*stereo/ && best == "" {
            best = $1; sub(/:$/, "", best); works = (/available: no/ ? "no" : "yes") }
        END { say() }'
}
# Whether a connected HDMI screen says it takes sound: a flag in its EDID.
screen_has_sound() {
    for connector in "${DRM_ROOT:-/sys/class/drm}"/card*-HDMI*; do
        grep -qs '^connected' "$connector/status" || continue
        od -An -v -tu1 "$connector/edid" 2>/dev/null | awk '
            { for (i = 1; i <= NF; i++) byte[n++] = $i }
            END { for (i = 128; i + 3 < n; i += 128)
                      if (byte[i] == 2 && int(byte[i + 3] / 64) % 2) exit 0
                  exit 1 }' && return 0
    done
    return 1
}
move() { # SINK PID
    pactl list sink-inputs | awk -v pid="$2" '
        /^Sink Input #/ { id = substr($3, 2) }
        $1 == "application.process.id" { gsub(/"/, "", $3); if ($3 == pid) print id }' |
        while read -r stream; do pactl move-sink-input "$stream" "$1"; done
}

if [ "$1" = prepare ]; then
    # The sound system looks at HDMI once, when it starts. If the screen was not
    # on yet, it finds no output there until it looks again. Once per boot.
    boot="$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)"
    tried=logs/hdmi-sound-tried
    [ "$(cat "$tried" 2>/dev/null)" != "$boot" ] || exit 0
    [ -z "$(hdmi_sink)" ] && screen_has_sound || exit 0
    read -r card profile works <<EOF
$(hdmi_card)
EOF
    [ -n "$card" ] && [ -z "$profile" ] || exit 0
    echo "$boot" >"$tried"
    usual="$(usual_sink)"
    say "looking for the screen again"
    systemctl --user restart wireplumber || exit 1
    # The game needs its usual output back before it starts.
    for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
        sleep 0.25
        pactl list sinks short | grep -qF "$usual" && [ -n "$(hdmi_sink)" ] && break
    done
    [ "$(pactl get-default-sink)" = "$usual" ] || pactl set-default-sink "$usual"
    say "found: $(hdmi_sink)"
elif [ "$1" = usual ]; then
    # Only when HDMI is the default: where the game should start instead.
    case "$(pactl get-default-sink)" in *hdmi*) usual_sink ;; esac
elif [ "$1" = on ]; then
    usual="$(usual_sink)"
    sink="$(hdmi_sink)"
    card=
    if [ -z "$sink" ]; then
        # The card is there but switched off. Only use it if the screen says it
        # can play sound, as the game would be silent otherwise.
        read -r card profile works <<EOF
$(hdmi_card)
EOF
        [ -n "$profile" ] || { say "no HDMI sound output yet; start the game with the screen on"; exit 1; }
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
