#!/bin/sh
# Run on the CardputerZero: lets a game controller work the launcher, and its
# Home button close a game. "remove" takes it out again. Needs no password.
set -eu
cd "$(dirname "$0")"
program="$HOME/.local/bin/pad-keys" units="$HOME/.config/systemd/user"
if [ "${1:-}" = remove ]; then
    systemctl --user disable --now pad-keys.service || true
    rm -f "$program" "$units/pad-keys.service"
    systemctl --user daemon-reload
    echo "Removed."
    exit
fi
mkdir -p "$(dirname "$program")" "$units"
gcc -std=gnu11 -O2 -Wall -Wextra pad_keys.c -o "$program.new"
mv "$program.new" "$program"
cp pad-keys.service "$units/"
systemctl --user daemon-reload
systemctl --user enable pad-keys.service
systemctl --user restart pad-keys.service
echo "Controllers now work in the launcher."
