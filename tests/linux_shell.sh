#!/bin/sh
# Private D-Bus only; no Shell, keyboard, clipboard, audio or credentials.
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cc -Isrc/platform/linux tests/linux_shell.c src/platform/linux/shell.c \
    $(pkg-config --cflags --libs gtk+-3.0) -o "$tmp/check"
timeout 12 dbus-run-session -- sh -ec '
    gjs -m tests/linux_shell.js &
    peer=$!
    trap "kill $peer 2>/dev/null || true" EXIT
    "$1"
    wait "$peer"
' sh "$tmp/check"
