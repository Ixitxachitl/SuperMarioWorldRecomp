#!/bin/sh
# Adds the game to the CardputerZero launcher. "remove" takes it out again.
# The game, its saves and settings stay in this folder.
set -eu
here="$(cd "$(dirname "$0")" && pwd)"
base=/usr/share/APPLaunch
id=smw-recomp name=SMW
[ ! -f "$here/launcher-name" ] || { id="$(sed -n 1p "$here/launcher-name")"; name="$(sed -n 2p "$here/launcher-name")"; }
if [ "${1:-}" = remove ]; then
    sudo rm -f "$base/applications/$id.desktop" "$base/bin/$id" "$base/share/images/$id.png"
    echo "Removed from the launcher. The game is still in $here"
    exit
fi
[ -d "$base/applications" ] || { echo "$base/applications is missing: is this the stock launcher?" >&2; exit 1; }
entry="$(mktemp)"
start="$(mktemp)"
trap 'rm -f "$entry" "$start"' EXIT
# The launcher takes quotes in Exec as part of the file name and then hides the
# entry, so Exec names a script without spaces, which starts the game.
cat >"$start" <<EOF
#!/bin/sh
exec "$here/play.sh"
EOF
cat >"$entry" <<EOF
[Desktop Entry]
Name=$name
Exec=$base/bin/$id
Terminal=false
Icon=share/images/$id.png
Type=Application
Categories=Game;
EOF
sudo install -D -m 0644 "$here/icon.png" "$base/share/images/$id.png"
sudo install -D -m 0755 "$start" "$base/bin/$id"
sudo install -m 0644 "$entry" "$base/applications/$id.desktop"
echo "Added $name to the launcher."
