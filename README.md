# Dictation Hotkey

I was impressed by the `mistralai/Voxtral-Mini-Realtime` model and wanted to use it as a dictation app for Windows, macOS and Linux.
Before downloading, you might want to try the [online demo](https://huggingface.co/spaces/mistralai/Voxtral-Mini-Realtime) provided by Mistral.

![](.github/interface.png)


## Features

- **Real-time transcription** — text appears as you speak, not after you stop
- **Multiple hotkey options** — Win+H (replaces Windows dictation), Copilot key, or a custom shortcut; macOS defaults to Control+Option+D; GNOME requests Ctrl+Alt+D
- **Recording status** — a compact, click-through badge on Windows, macOS and GNOME with the companion, or a notification on standalone GNOME
- **Escape to stop** — global on Windows, subject to permissions on macOS, and when the app has focus on GNOME
- **Batch transcription mode** — losslessly compresses audio to a bounded temporary FLAC while recording, then uploads it to Mistral after Stop
- **Native applications** — Windows executable, macOS menu-bar app and Linux GTK app; no Python, Qt, or bundled speech model required

![](.github/settings.png)

## Native Rust application

Dictation Hotkey shares a Rust session engine, bounded audio queues, temporary FLAC spool, configuration and Mistral protocol across Windows, macOS and Linux. Linux uses GTK 3, PipeWire’s PulseAudio interface, GNOME desktop portals and Rust networking. Windows uses Win32, WASAPI and WinHTTP. macOS uses a small Swift adapter for AppKit, AVAudioEngine, URLSession, global shortcuts and native text insertion. The Windows controller lives in `src/platform/windows/`; macOS adapters live in `src/platform/macos/`.

Audio capture and realtime transport remain 16 kHz mono PCM16. A small pure-Rust FLAC encoder compresses each recording incrementally in the session worker, without FFmpeg or system codec dependencies. Stop encodes only the remaining partial block and finalizes metadata; it never converts the entire recording. Batch uploads and realtime fallback use the FLAC file, which is deleted when the session ends. Compression savings depend on the microphone and background noise.

## Getting Started

Download the package for your system from the [latest release](../../releases/latest), or build from source. See [Linux (GNOME Wayland)](#linux-gnome-wayland) or [macOS](#macos) for platform-specific setup.

### Prerequisites

- Windows 10/11 x64, macOS 13+ on Apple Silicon or Intel, or Linux with GNOME Wayland (GNOME 48+ recommended)
- A [Mistral API key](https://console.mistral.ai/) with access to the transcription APIs
- An internet connection — both realtime and batch modes use Mistral's cloud APIs, not local speech recognition

### Windows usage

1. Run `DictationHotkey.exe` and enter your API key in Settings.
2. Select Win+H, the Copilot key, or a custom shortcut; macOS defaults to Control+Option+D, then save your settings.
3. Focus the window where you want text inserted and press the shortcut to start dictating.
4. Press the shortcut again, press Esc, or left-click the tray icon to stop.

A small **Recording** badge sits over the center of the taskbar on the display where you start dictation. It switches to **Processing…** when you stop. Clicks pass through to the taskbar.

Right-click the tray icon for Settings, Logs, Copy Last Text, batch mode, and Quit. Left-click the tray icon to start a clipboard-only recording instead of typing into the focused window.

Settings are stored in `%APPDATA%/dictation_hotkey/config.json`. Existing settings from the Python app remain compatible; the first pre-native configuration is backed up as `config.pre-native.json` when settings are saved.

### Linux (GNOME Wayland)

**Native:** The executable uses system GTK 3, JSON-GLib and libpulse. Use PipeWire with `pipewire-pulse` (or PulseAudio), a session bus and `xdg-desktop-portal-gnome`. For GNOME to identify the app for permissions, notifications and shortcuts, install the launcher too. With `~/.local/bin` on your desktop session’s `PATH`:

```sh
mkdir -p ~/.local
tar -xzf DictationHotkey-linux-x86_64.tar.gz -C ~/.local
~/.local/bin/DictationHotkey
```

**Optional Flatpak:** With Flathub configured, run `flatpak install --user ./DictationHotkey-linux-x86_64.flatpak`, then `flatpak run io.github.ulex.DictationHotkey`. Use either installation, not both at once.

#### GNOME Shell 48 companion (Debian 13, optional)

For direct Unicode insertion and a panel microphone without AppIndicator or a Remote Desktop session, install the companion ZIP **on the host** alongside either the native or Flatpak app. A Shell extension runs inside GNOME Shell with your desktop privileges. Only install a build you trust.

1. Quit Dictation Hotkey completely, not just its settings window. Remove any manually created `--toggle` shortcut using the same keys.
2. In the directory containing the release files, run:

   ```sh
   gnome-shell --version  # this extension targets GNOME Shell 48
   gnome-extensions install --force ./dictation-hotkey@ulex.github.io.shell-extension.zip
   ```

3. Log out of GNOME and back in, then run `gnome-extensions enable dictation-hotkey@ulex.github.io` and launch the updated app. The panel microphone appears while the app runs. Enter your API key and save. **Direct Unicode insertion via GNOME Shell** is on by default. To rebind Ctrl+Alt+D, focus the shortcut field, press a new combination with Ctrl, Alt or Super and save.
4. Focus a text field in a native Wayland application. Start with the **extension shortcut or panel menu** and stop with the same shortcut, menu or notification. Recording turns the microphone red. Successful insertion uses GNOME’s input method, not keystrokes or the clipboard. No `ydotool`, layout switching or custom paste shortcut is needed.

The GNOME companion shows a **Recording** badge at the bottom center of the monitor where you start dictation. It stays there when you switch windows or enter or leave fullscreen. The badge lets clicks through and keeps the text field focused. Use the shortcut to stop. The badge switches to **Processing…** and disappears when dictation finishes.

The app needs Wayland text-input support from the focused client. If the field is unavailable, reports sensitive content, has active preedit, or the target window changes, direct insertion stops or is skipped. The app attempts to copy the full transcript instead, **replacing the clipboard**. Check **Copy last text** if nothing appears. GNOME cannot confirm whether an application actually displayed an accepted commit. Direct mode deliberately treats `--toggle` from other sources as clipboard-only. To use portal paste instead, uncheck direct insertion, save and enable automatic paste. To return to the standalone shortcuts as well, disable the extension and restart the app.

#### Without the companion

1. Enter your Mistral API key and save. Approve the shortcut request. **Ctrl+Alt+D** is suggested; GNOME controls the actual binding. Use **Configure global shortcut** to change it. Some GNOME versions can register shortcuts but cannot open the editor through the portal. The native app then opens GNOME Settings → Apps → Dictation Hotkey; select **Global Shortcuts**. If the editor does not appear, use **Open GNOME Settings** or follow the instructions under the button. In Flatpak, open Settings manually.
2. For realtime insertion, click **Enable automatic paste** and grant keyboard and clipboard access for this run. GNOME calls this *Remote Desktop*; no screen capture, pointer or root access is requested. Paste replaces the clipboard. Use Ctrl+Shift+V for terminals if appropriate.
3. Focus an editor, press the shortcut to start, and press it again or use **Stop** in the GNOME notification to finish. Keep the intended field focused. **Batch mode** uploads after stopping. Without paste permission or on insertion failure, the app attempts to copy the transcript instead. If Wayland denies a background copy, reopen the app and click **Copy last text**. After partial realtime insertion, a batch fallback stays in Copy last text to avoid duplicates.
4. Closing the window hides it; relaunch to reopen, or choose **Quit** to exit. GNOME does not include a tray by default. For the optional native menu, enable [AppIndicator and KStatusNotifierItem Support](https://extensions.gnome.org/extension/615/appindicator-support/), install the Ayatana GTK 3 library (`libayatana-appindicator3-1` on Debian/Ubuntu), and restart the app. **Logs** reports a missing tray host, missing library or shortcut portal error. Without the companion, the Flatpak uses the launcher and notifications instead of a tray.

If the shortcut portal is unavailable, create a custom shortcut under GNOME Settings → Keyboard for `/absolute/path/to/DictationHotkey --toggle` or `flatpak run io.github.ulex.DictationHotkey --toggle`. Don’t bind the same shortcut twice. `--clipboard`, `--stop`, `--settings`, `--background` and `--quit` also control the running instance.

Native settings, including the API key, are in `$XDG_CONFIG_HOME/dictation_hotkey/config.json` (default `~/.config/dictation_hotkey/config.json`, mode 0600). Temporary audio uses `$XDG_CACHE_HOME/dictation_hotkey/spool` (default `~/.cache/dictation_hotkey/spool`). Flatpak uses its own `~/.var/app/io.github.ulex.DictationHotkey/` directories. Start at login is opt-in.

### macOS

Build from source using the instructions below, or use the matching `DictationHotkey-macos-arm64.zip` / `DictationHotkey-macos-x64.zip` release artifact. Move **Dictation Hotkey.app** to Applications and launch it. Open Settings from the microphone menu-bar icon and enter your Mistral API key.

Control+Option+D toggles recording. Configure a different shortcut using Control, Option, Command or Shift plus a letter, digit or F1–F20. Shortcuts use physical key positions; Command+V is reserved for paste output. Use the shortcut or menu Stop to finish; Escape also works when macOS allows keyboard monitoring. Record to Clipboard captures without inserting into the focused app.

Allow Microphone access when prompted. For insertion, select **Enable Text Insertion…** and grant Accessibility access in System Settings → Privacy & Security. Paste uses Command+V; Unicode keystrokes are also available. If insertion fails, the transcript remains available through Copy Last Text. After partial realtime insertion, batch fallback keeps the complete result for copying without reinserting it.

The menu shows **Text Insertion Enabled** with a checkmark only when the running app has permission to post keyboard events. Focus a text field and use the recording shortcut after approving access. Local ad-hoc builds have a different signing identity after each code change: if Accessibility already shows an enabled entry but the app reports missing permission, quit the app, remove that entry, add the current `.app` from its installed location, enable it, and reopen the app. Developer ID signing (`tools/package_macos.py --identity ...`) provides a signing identity that can remain consistent across updates.

Settings live in `~/Library/Application Support/dictation_hotkey/config.json`; temporary audio lives in `~/Library/Caches/dictation_hotkey/spool/` and is deleted when the session ends. The optional Start at Login setting uses macOS Login Items and must be enabled explicitly. Approve it in System Settings if macOS requests approval.

macOS packages are ad-hoc signed by default and are not notarized. See BUILDING.md for signing and the manual validation checklist.

### Build from source

Install Rust 1.99.0 and MSVC Build Tools with the C++ tools and Windows SDK. From the repository root:

```powershell
cargo fmt --check
cargo clippy --locked --all-targets -- -D warnings
cargo test --locked
cargo build --release --locked --target x86_64-pc-windows-msvc
```

The executable is `target/x86_64-pc-windows-msvc/release/dictation-hotkey-native.exe`; rename it to `DictationHotkey.exe` for distribution. Python and Qt are not needed to build or run the app.

For macOS, install Xcode Command Line Tools (`xcode-select --install`) and Rust 1.99.0, then run:

```sh
cargo fmt --check
cargo clippy --locked --all-targets -- -D warnings
cargo test --locked
python3 tools/package_macos.py
```

The app is created in `dist/macos-arm64/Dictation Hotkey.app` (or `macos-x64` on Intel). `cargo run --locked` is available for development; use the installed app bundle for stable permissions and Login Items.

For Linux, see [Linux build and packaging](BUILDING.md#linux-build-and-packaging) for dependencies and commands. The [GitHub workflow](./.github/workflows/build.yml) builds Windows, macOS and Linux packages with SHA-256 checksums.

### Validation

Build and smoke-test results and remaining manual checks are documented in [`benchmarks/WINDOWS_VALIDATION.md`](benchmarks/WINDOWS_VALIDATION.md). Authenticated transcription, microphone recording, and clean-machine behavior still require validation before broad publication.

**Beware:** most of the code was AI-generated. Review and smoke-test on Windows before relying on a new release.
