#!/bin/sh
# Stage the locked native build. No sandbox escapes, device access or host
# filesystem overrides are needed by the optional GNOME runtime bundle.
set -eu
cd "$(dirname "$0")/.."
case "${1:-}" in ''|--flatpak) ;; *) echo 'Usage: package_linux.sh [--flatpak]' >&2; exit 1 ;; esac
arch=$(uname -m)
case "$arch" in x86_64|aarch64) ;; *) echo 'Unsupported architecture' >&2; exit 1 ;; esac
target=$arch-unknown-linux-gnu
id=io.github.ulex.DictationHotkey
name=DictationHotkey-linux-$arch
extension=dictation-hotkey@ulex.github.io.shell-extension.zip
cargo build --release --locked --target "$target"
mkdir -p dist
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
app=$stage/app
install -Dm755 "target/$target/release/DictationHotkey" "$app/files/bin/DictationHotkey"
install -Dm644 "resources/linux/$id.desktop" "$app/files/share/applications/$id.desktop"
install -Dm644 "resources/linux/$id.svg" "$app/files/share/icons/hicolor/scalable/apps/$id.svg"
tar -C "$app/files" -czf "dist/$name.tar.gz" bin share
zip -qj "$stage/$extension" resources/linux/gnome/metadata.json resources/linux/gnome/*.js
mv "$stage/$extension" dist/
if [ "${1:-}" = --flatpak ]; then
    # The binary is already compiled against the host ABI. Supply build-finish
    # the runtime metadata directly; we don't need a compiler SDK in the sandbox.
    printf '[Application]\nname=%s\nruntime=org.gnome.Platform/%s/50\nsdk=org.gnome.Sdk/%s/50\n' \
        "$id" "$arch" "$arch" > "$app/metadata"
    flatpak build-finish --command=DictationHotkey --share=network \
        --socket=wayland --socket=pulseaudio \
        --talk-name=org.gnome.Shell.Extensions.DictationHotkey "$app"
    flatpak build-export "$stage/repo" "$app" stable
    flatpak build-bundle --runtime-repo=https://flathub.org/repo/flathub.flatpakrepo \
        "$stage/repo" "dist/$name.flatpak" "$id" stable
fi
cd dist
if [ "${1:-}" = --flatpak ]; then
    set -- "$name.tar.gz" "$name.flatpak"
else
    set -- "$name.tar.gz"
fi
sha256sum "$@" "$extension" > "SHA256SUMS-linux-$arch.txt"
