# Building and validating Dictation Hotkey

Windows 10/11 x64, macOS 13+ and Linux (GNOME Wayland) native implementation of Dictation Hotkey. This is the only application implementation in the repository; the legacy Python/Qt app and build pipeline have been removed. All platforms use the shared Rust session workers, config, protocol and bounded temporary FLAC spool. Windows keeps the existing `%APPDATA%/dictation_hotkey/config.json` settings format and uses Win32 UI, WASAPI capture, WinHTTP networking and clipboard/SendInput output. macOS supplies AppKit, AVAudioEngine, URLSession and CGEvent adapters.

## What is implemented

- Single-instance hidden Win32 controller and tray menu.
- Win+H/Copilot low-level hotkey suppression plus custom `RegisterHotKey` shortcuts.
- Click-through recording badge, Settings dialog, Logs dialog, Copy Last Text, batch-mode toggle, startup shortcut management.
- Event-driven WASAPI capture to 16 kHz mono PCM16 through the Windows audio engine.
- Incremental lossless FLAC spool with a one-hour PCM quota, a separate encoded-file size cap and drop-time deletion; no full-session audio buffer in RAM. The pure-Rust encoder runs on the session worker in 4096-sample (256 ms) blocks during recording. Stop encodes at most one final partial block, updates 34 bytes of metadata and syncs/closes the file; it never rereads or converts the full recording. Realtime audio and silence warmup are unchanged, and warmup never enters the FLAC.
- Mistral realtime WebSocket adapter over WinHTTP with SDK-equivalent warmup, audio append, flush/end, bounded receive parsing, and graceful finalization.
- Mistral batch upload over WinHTTP using streamed multipart FLAC upload (`recording.flac`, `audio/flac`). Linux and macOS use the same framing. Encoding is lossless and uses fast fixed predictors, with no FFmpeg or installed codec requirement.
- Safe fallback policy: before any inserted realtime text, batch fallback can insert/copy the complete result; after partial insertion, the complete batch result is retained for Copy Last Text, without automatically inserting it or replacing the clipboard.
- Clipboard paste and Unicode keystroke output with tagged injected events and bounded pacing. Paste snapshots the original clipboard formats and restores them on a UI timer after 300 ms. Ownership and Unicode-data identity prevent Windows' synthesized ANSI/OEM formats from being mistaken for a new copy; genuine newer copies are not overwritten. Logs report restoration or a newer-copy skip, without recording clipboard content. Copy Last Text, Copy Logs, and tray-left-click clipboard-only recording intentionally replace the clipboard; use a recording hotkey for automatic paste. Clipboard preservation is capped at 256 formats / 64 MiB; unsupported private formats fail without replacing the clipboard (use keystroke output instead). Very slow or remote targets may consume paste after the restoration delay and need keystroke output.

## Build/test

On Windows, install MSVC Build Tools with the C++ tools and Windows SDK, then Rust 1.99.0 (including Clippy and rustfmt):

```powershell
winget install --id Microsoft.VisualStudio.2022.BuildTools --exact --source winget --accept-source-agreements --accept-package-agreements --silent --override '--wait --quiet --norestart --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended'
winget install --id Rustlang.Rustup --exact --source winget
# Open a new terminal so Cargo is on PATH.
rustup toolchain install 1.99.0 --profile minimal --component rustfmt --component clippy
```

Build and run the non-interactive tests from the repository root:

```powershell
cargo fmt --check
cargo clippy --locked --all-targets -- -D warnings
cargo test --locked
cargo build --release --locked --target x86_64-pc-windows-msvc
```

From Linux, with the [Linux development packages](#linux-build-and-packaging) installed, tests and target checks can run, and an MSVC-linked release can be produced with `cargo-xwin`:

```bash
cargo fmt --check
cargo clippy --locked --all-targets -- -D warnings
cargo test --locked
cargo check --locked --target x86_64-pc-windows-msvc
cargo xwin build --release --locked --target x86_64-pc-windows-msvc
```

The release executable is:

```text
target/x86_64-pc-windows-msvc/release/DictationHotkey.exe
```

Package it as `DictationHotkey.exe` for distribution. Python and Qt are not required to build or run it.

`tools/verify_sdk_protocol.py` is an optional development-only check against the pinned Mistral Python SDK. It verifies the sanitized fixtures used by the Rust protocol tests without making network requests; it is not part of the app or CI build.

## Windows local and RDP shortcut recovery

A dedicated message thread owns the Win+H/Copilot hook so slow UI operations cannot block its input callbacks. Windows can silently remove a timed-out low-level hook, so this thread reinstalls it once per second even on the local desktop. When Microsoft's Remote Desktop client (`mstsc.exe` or `msrdc.exe`) takes focus the controller also requests an immediate refresh. Neither RDP settings nor custom `RegisterHotKey` shortcuts are changed.

Refreshing moves the hook ahead of hooks already installed by RDP. It preserves pressed-key and suppressed-release tracking, and installs the replacement before removing the old hook so installation failure leaves the old hook intact. This is best-effort priority, not an exclusive Windows reservation: if RDP installs another hook, it may win until the next refresh. Other RDP clients are not currently detected.

Manual validation on an unlocked Windows desktop (do not run unattended):

- Without opening RDP, try Win+H in a local editor after idle, lock/unlock, and opening and closing Settings. Confirm the app toggles exactly once and Windows voice typing stays closed.
- Start Dictation Hotkey **before** RDP, enter full-screen RDP, and verify Win+H/Copilot starts and stops local dictation without triggering the remote shortcut.
- Switch between local apps and RDP, switch full-screen/windowed modes, and reconnect. Verify interception recovers within about one second.
- Hold a shortcut across a refresh tick, exercise key repeat and both Windows-key release orders, and verify no duplicate toggles, stuck modifiers, or unwanted Start activation. Bare Windows-key behavior is unchanged.
- Verify custom shortcuts, Escape-to-stop, tray-left-click stopping, clipboard restoration, and quitting still work. Test remote text insertion separately from shortcut interception.
- Check that the badge stays centered over the bottom taskbar on the starting display, passes clicks through and never takes focus. Test mixed DPI, auto-hide and switching displays between “Recording” and “Processing…”.

## Linux build and packaging

Install Rust 1.99.0 with rustfmt and Clippy. Linux uses the shared Unix controller in `src/platform/unix/`, GTK 3 and GIO desktop integration, a libpulse capture loop for PipeWire-Pulse, and rustls-based WebSocket and streamed HTTPS clients in `src/platform/linux/`. Install a C compiler and development headers:

```sh
# Debian / Ubuntu
sudo apt install build-essential pkg-config libgtk-3-dev libpulse-dev libjson-glib-dev zip
# Fedora alternative
sudo dnf install gcc pkgconf-pkg-config gtk3-devel pulseaudio-libs-devel json-glib-devel zip
```

```sh
cargo fmt --check
cargo clippy --locked --all-targets -- -D warnings
cargo test --locked
cargo build --release --locked --target x86_64-unknown-linux-gnu
target/x86_64-unknown-linux-gnu/release/DictationHotkey --help
sh tools/package_linux.sh
```

The tarball in `dist/` contains the single native executable, desktop entry and icon. The script supports native x86_64 and aarch64 GNU/Linux hosts. Use `sh tools/package_linux.sh --flatpak` with the `flatpak` CLI and GdkPixbuf SVG loader installed (`librsvg2-common` on Debian/Ubuntu) to also wrap that binary in a GNOME 50 runtime bundle. Build on a system with a compatible or older glibc (CI uses Ubuntu 24.04). The sandbox requests Wayland, network and PulseAudio sockets plus the companion’s D-Bus name. In standalone mode shortcuts, keyboard/clipboard access and autostart use portals. Native autostart uses the per-user XDG autostart directory. See [Linux setup](README.md#linux-gnome-wayland) for installation and desktop requirements.

`/usr/bin/python3 tests/linux_portal.py` additionally checks the real GIO adapter against a **private mock D-Bus session**, including shortcut activation, permission gating, paste ordering, Unicode transfer by file descriptor and revocation. This development-only check requires Python GObject bindings (`python3-gi` on Debian) and `dbus-run-session`. It never uses the desktop clipboard or sends real input. Rust tests use synthetic audio with a loopback WebSocket server; no API key or microphone is required.

The Linux packager also creates `dist/dictation-hotkey@ulex.github.io.shell-extension.zip` from `resources/linux/gnome/`. Installation and enablement are explicit and separate from the app. The GNOME 48 companion watches the GtkApplication name, controls its exported actions, and serves the `org.gnome.Shell.Extensions.DictationHotkey` interface. The GTK adapter in `src/platform/linux/shell.c` pins a unique peer per recording and only the active application peer may call the extension. The extension requires a recent local toggle gesture for direct insertion, tracks the target window and input focus, and rejects stale session IDs. The Rust controller paces direct text in UTF-8 chunks of at most 3500 bytes. A successful D-Bus reply means the input method queued the text, not that the target accepted it. Do not retry ambiguous commits as paste.

Run `sh tests/linux_shell.sh` with `gjs`, `dbus-run-session` and the Linux development headers. It runs the real C and GJS bridge on a private session bus with a fake panel and text field, testing gesture and sender checks, Unicode, focus changes and clipboard fallback. No live GNOME session is used.

Before release, manually test both installations in GNOME Wayland:

- Confirm shortcut approval, rebinding, `--toggle` fallback, one running instance, notification Stop, reopening the hidden window and optional native tray without the companion.
- On GNOME 48, enable the companion before launching the app. Verify one panel icon and shortcut, recording/processing states, rebinding and conflict handling. Test mixed scripts and emoji in Firefox and Kitty on native Wayland with a known clipboard value. Check focus changes, lock/unlock, unsupported fields, extension disable/re-enable, and switching back to portal paste.
- With the GNOME companion, start dictation in both windowed and fullscreen apps. Check that the badge stays at the bottom center of the starting monitor across focus and fullscreen changes, passes clicks through and leaves typing focus intact. Verify Recording → Processing → hidden, including cleanup on quit or extension disable.
- Approve and deny keyboard/clipboard access, revoke during recording, and try Unicode paste in a disposable editor. Test Copy last text with the app focused. Clipboard managers can request a transfer without the intended app accepting the paste; the transfer is not proof of insertion.
- Test real microphone input, disconnects, realtime and batch transcription, interrupted connections after partial insertion, no duplicates, temporary file deletion and quitting during upload.
- Explicitly enable and disable login startup and check after logging out and back in. Never automate these live desktop checks.

## macOS build and packaging

Install Xcode Command Line Tools and Rust 1.99.0. Swift is supplied by the Apple tools; no additional Rust dependencies are needed for macOS. Build.rs compiles the native Swift framework adapter only for macOS targets.

```sh
xcode-select --install
rustup toolchain install 1.99.0 --profile minimal --component rustfmt --component clippy
cargo fmt --check
cargo clippy --locked --all-targets -- -D warnings
cargo test --locked
python3 tools/package_macos.py
```

The packager builds for the host architecture, assembles a `.app` with the Rust executable and Swift dylib, removes the development library search path, signs and verifies the bundle, and creates an architecture-specific ZIP and checksum. The app requires macOS 13+ (Login Items uses ServiceManagement). Python is only used for packaging, never at runtime.

The bundle includes the colorful icon in `resources/macos/DictationHotkey.icns` and a compact `resources/macos/menu-icon.png` for the menu bar. The full source artwork (`app-icon.png`) is not packaged. After replacing the artwork, run `python3 tools/generate_macos_icon.py` on macOS with ImageMagick installed to regenerate the palette-compressed ICNS resolutions and menu icon before packaging. ImageMagick is only needed to regenerate artwork, not to build or run the app.

Use `--target aarch64-apple-darwin` or `--target x86_64-apple-darwin` to select an architecture; install that Rust target first. Cross-building the macOS adapter requires an Apple SDK and Swift toolchain on macOS. Existing output bundles are not overwritten; move them aside before packaging again.

Default signing is ad-hoc, suitable for local builds. Pass `--identity 'Developer ID Application: …'` for distribution signing. Public distribution additionally requires Apple's notarization and stapling workflow; CI artifacts are not notarized. The bundle declares [microphone usage](https://developer.apple.com/documentation/avfaudio/avaudioapplication/requestrecordpermission%28completionhandler%3A%29) and the hardened-runtime audio-input entitlement. Microphone and Accessibility approvals are interactive and are not exercised by CI.

For development, `cargo run --locked` locates the Swift dylib in Cargo's build output and embeds the microphone privacy declaration. For normal use, install the bundle in Applications so its identity, permissions and login item remain stable.

macOS adapters retain the shared 16 kHz mono PCM16 format, bounded queues, session tickets, fallback policy and recording limits. Multipart upload is staged into a private temporary file and streamed by URLSession, with a maximum disk cost of roughly two bounded FLAC files, rather than loading audio into memory. The staged file is a copy of already-compressed audio, not a post-Stop conversion. Responses and WebSocket messages are bounded, redirects are disabled, and cancellation closes native network tasks. Unknown config fields and the first pre-native backup remain preserved. Mac shortcut and login fields are separate from Windows settings.

## macOS manual validation

Non-interactive tests do not record audio, upload to Mistral, modify the clipboard, inject text or register a login item. Before release, verify on both Apple Silicon and Intel:

- First-run Settings and menu/overlay behavior; one running instance; unavailable shortcut and settings rollback.
- Recording overlay: compact, dark rounded pill with a red dot and “Recording”, switching to “Processing…” after Stop and disappearing on completion/error. No title bar or Stop button; stop through the shortcut, Escape or menu. Verify it never takes keyboard focus, clicks pass through to the underlying app, it remains visible over fullscreen apps, and it stays centered on the session's display above the Dock (including multiple displays and Retina scaling).
- Microphone approval/denial and missing/disconnected input devices; 16 kHz mono PCM16 conversion.
- Accessibility approval/denial; paste and Unicode insertion (including emoji) into a controlled editor; clipboard-only recording and Copy Last Text.
- Authenticated realtime and batch sessions; custom endpoint; disconnect before/after partial insertion, ensuring no duplicate fallback insertion.
- Shortcut repeats, Escape permission behavior, stopping during startup, quit during recording/upload, and deleted temporary files.
- Explicit Login Item enable/disable, approval, failure rollback, relaunch, and running the package on a clean machine without developer tools.

## Icon assets

`resources/tray-*.ico` keep the original status-ball design: green is idle, red is recording, and amber is processing, without a center symbol or exclamation mark. Each compact PNG-based ICO contains antialiased 16, 20, 24, 32, 40, 48, and 64 pixel frames. Large 128/256 pixel frames are deliberately omitted to keep the executable small; resource tests enforce a per-icon size budget. The tray loads the DPI-appropriate small-icon size.

Regenerate the assets on Windows (no additional packages required):

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/generate-icons.ps1
```

## Native UI styling

The macOS recording indicator matches the Linux GNOME badge: a content-sized, dark translucent pill with 16-point horizontal padding, an 8-point icon/text gap, bold white text and a red recording dot. It sits 24 points above the visible screen's bottom edge and remains on the same display during processing. The borderless panel cannot become key or main and ignores mouse input; detailed status stays in the menu, tooltip and Logs. Stop is available through the shortcut, Escape or menu rather than an overlay button.

Settings and Logs use Windows common-controls v6 visual styles, DPI-scaled Segoe UI typography, system-color surfaces, consistent spacing, and native keyboard navigation. Settings separates General and Transcription options with a native tab control; validation uses a native task dialog. Logs use a padded, read-only Consolas text area. Fonts are owned per window and released after child controls are destroyed.

The Windows recording badge is a content-sized, 32-DIP-high pill with a red dot and “Recording”, switching to “Processing…” after Stop. It uses the full monitor bounds to overlay the bottom taskbar, with a small bottom inset when there is no bottom taskbar. Stop via the shortcut, Escape or tray icon. Notices expire automatically; detailed messages remain in the tray and Logs.

Windows 11 rounded window frames are requested on a best-effort basis; Windows 10 keeps its standard frame. No web view, WinUI, custom control framework, or runtime asset package is required. System high-contrast colors remain supported. Manual visual checks at different DPI levels, tab/keyboard navigation, and high-contrast checks are still required; interactive tests must be run explicitly on an unlocked desktop.

## Validation status

The portable core has automated tests for config migration, hotkey parsing, bounded queues, session state, protocol parsing/framing, incremental FLAC spooling (independent lossless decoding, tiny/final frames, online checksum, quotas, failure handling and cleanup), multipart sizing, and output edge cases. Encoder performance, executable-size measurements and remaining API checks are recorded in [`benchmarks/FLAC_VALIDATION.md`](benchmarks/FLAC_VALIDATION.md). Windows build and smoke-test results are recorded in [`benchmarks/WINDOWS_VALIDATION.md`](benchmarks/WINDOWS_VALIDATION.md), with raw idle measurements under `benchmarks/windows/`.

Opt-in tests (run from the repository root):

```powershell
# Close the app first. Use an unlocked desktop and a foreground terminal.
# This launches windows, changes the clipboard, and injects text into a test EDIT.
cargo test --locked --test windows -- --ignored --test-threads=1

# Optional: exercise the packaged release instead of the debug app shell.
$env:DICTATION_TEST_EXE = (Resolve-Path dist/DictationHotkey.exe).Path
cargo test --locked --test windows app_shell -- --ignored --test-threads=1
Remove-Item Env:DICTATION_TEST_EXE

# Shell-level Win+H regression: requires an English unlocked foreground desktop,
# Win+H enabled, empty API key, and no running app. Opens Start as a control,
# then checks both Win keys/release orders trigger Settings without opening Start.
cargo test --locked --test windows_hotkey -- --ignored --test-threads=1

# Simulated one-hour FLAC spool (115.2 MB of PCM, compressed file deleted after test).
cargo test --release --locked --lib long_recording -- --ignored --nocapture

# Synthetic compression/encoding benchmark; no microphone, credentials or desktop.
# Reports encode time, longest append, finalization time and compressed bytes.
cargo test --release --locked --test flac_spool synthetic_compression -- --ignored --nocapture

# Opens the default microphone for two seconds; counts/discards audio, no upload.
cargo test --locked --test windows_io wasapi -- --ignored --nocapture

# Contacts Mistral with an invalid key and synthetic silence; no real audio/key needed.
cargo test --locked --test windows_io winhttp -- --ignored --nocapture

# Launch release, dismiss first-run Settings without saving, sample idle, quit.
powershell -NoProfile -ExecutionPolicy Bypass -File tools/measure-native-idle.ps1
```

Desktop input tests assert that the controlled window is foreground before injecting text. A background agent shell, locked desktop, or elevated foreground application can prevent activation; run them from a foreground PowerShell window rather than bypassing Windows input security.

The Win+H shell-level regression now passes against the patched release (the original build reproduces unwanted Start activation). Successful microphone capture, authenticated realtime/batch transcription, physical-key recording toggles (Win+H/Copilot/custom), Escape/tray stopping, fallback after partial insertion, target-app/RDP behavior, active-session resource budgets, and clean-machine runtime behavior still need validation before broad publication. The Windows session used for the recorded run had no default microphone capture endpoint and no Mistral API key.
