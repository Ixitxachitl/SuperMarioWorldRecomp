# Shared by play.sh and run-test.sh, which run it in the game's folder.

# First run: the CardputerZero key layout. The arrow keys need Fn there.
# The game writes its own keybinds.ini when there is none, so look for a mark.
if [ ! -f .keys-installed ]; then
    [ ! -f keybinds.ini ] || cp keybinds.ini keybinds.ini.old
    cp keybinds.default.ini keybinds.ini && : >.keys-installed
fi
[ -f config.ini ] || cp config.default.ini config.ini

# Draw straight to the CardputerZero's panel. Left alone, SDL prefers a desktop
# session when one is running, which is not on the panel. The panel's number
# can change, so find it by its size. An SDL_VIDEODRIVER set by hand wins.
use_panel() {
    if [ -n "${SDL_VIDEODRIVER:-}" ]; then
        echo "Screen: SDL_VIDEODRIVER is already $SDL_VIDEODRIVER"
        return
    fi
    export SDL_VIDEODRIVER=KMSDRM
    # Without this SDL keeps one finished picture in a queue, which shows every
    # button press a picture (21 ms) later.
    export SDL_VIDEO_DOUBLE_BUFFER="${SDL_VIDEO_DOUBLE_BUFFER:-1}"
    for modes in "${DRM_ROOT:-/sys/class/drm}"/card*-*/modes; do
        if grep -qs '^320x170' "$modes"; then
            connector="$(basename "$(dirname "$modes")")"
            card="${connector%%-*}"
            export SDL_KMSDRM_DEVICE_INDEX="${card#card}"
            echo "Screen: panel is $connector"
            return
        fi
    done
    echo "Screen: no 320x170 panel found; SDL picks one"
}

# configure FULLSCREEN [VIEW]: VIEW is original, filled or wide, and none leaves
# it as the player last had it. The game rewrites config.ini,
# so this runs every time. Sound asks for 1024 samples (32 ms) at a time, as
# half of that leaves gaps when the processor is busy. Rewind is off because it saves a snapshot every few
# frames.
configure() {
    awk -v full="$1" -v view="${2:-}" '
function rewind() { print "[Rewind]"; print "Enabled = 0" }
/^\[/ {
    section = $0
    if (section == "[Rewind]") { rewind(); seen = 1; next }
    print
    if (section == "[Sound]") print "AudioSamples = 1024"
    if (section == "[Graphics]") {
        print "WindowSize = 320x170"
        print "Fullscreen = " full
        print "OutputMethod = SDL-Software"
        print "Renderer = software"
        print "VSync = 0"
        if (view != "") {
            print "IgnoreAspectRatio = " (view == "filled")
            print "WideView = " (view == "wide")
        }
    }
    next
}
section == "[Graphics]" && /^(WindowSize|Fullscreen|OutputMethod|Renderer|VSync) *=/ { next }
section == "[Graphics]" && view != "" && /^(IgnoreAspectRatio|WideView) *=/ { next }
section == "[Sound]" && /^AudioSamples *=/ { next }
section == "[Rewind]" && /^Enabled *=/ { next }
{ print }
END { if (!seen) { print ""; rewind() } }' config.ini >config.new && mv config.new config.ini
}

# The V key picks the view here, so the widescreen mod stays off.
mods_off() {
    cat >mods/preloaded/state.toml <<EOF
format_version = 1

[[package]]
id = "super-mario-world.enhancement.widescreen"
version = "1.0.0"

[[feature]]
package_id = "super-mario-world.enhancement.widescreen"
id = "widescreen"
enabled = false
EOF
}
