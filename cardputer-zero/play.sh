#!/bin/sh
# Starts the game on the CardputerZero. The launcher entry runs this.
cd "$(dirname "$0")" || exit 1
. ./settings.sh
configure 1
widescreen false
# The game keeps a log of every run; keep the last few.
ls -t logs/session-*.log 2>/dev/null | tail -n +6 | while read -r old; do rm -f "$old"; done
exec ./SuperMarioWorldCardputerZero --no-launcher --rom smw.sfc >run.log 2>&1
