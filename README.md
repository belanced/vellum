# vellum

**vellum** is a low-resource, GPU-accelerated live video wallpaper system for **GNOME Shell on Wayland**.

Instead of decoding video inside the GNOME Shell process or running a heavy browser/WebView behind your desktop, `vellum` separates media decoding and policy management into a lightweight native C++20 daemon (`vellumd`) and renders frames into GNOME Shell's desktop background layer through a thin GObject Introspection bridge (`libvellum-gjs`) and GNOME Shell extension (`vellum@local`). If the daemon ever crashes or restarts, GNOME Shell stays intact and cleanly falls back to your static wallpaper until `vellumd` reconnects.

## Features

- **Crash-isolated architecture:** Media decoding runs out-of-process in `vellumd`, communicating with `vellum@local` over a private `AF_UNIX` `SOCK_SEQPACKET` socket (`$XDG_RUNTIME_DIR/vellum.sock`).
- **Low-overhead GPU rendering:** Hardware-accelerated FFmpeg decoding (`nvdec`, `vaapi`, `vulkan`, with bounded software fallback), DMA-BUF zero-copy texture import into Mutter/Cogl, and automatic `memfd` SHM fallback.
- **Smart power & performance policies:** Automatically pauses decoding when a window is fullscreen, the screen is locked, monitors enter DPMS power-save mode, or the system suspends (`logind` `PrepareForSleep`).
- **Flexible multi-monitor support:** Play a single video across all monitors (decoded once), assign separate videos per monitor, or span a single panoramic video across displays.
- **Seamless looping & zero audio:** Non-video/audio tracks are discarded at demux time; playback loops cleanly with monotonic timestamps.
- **Automatic startup on login:** Installs and enables `vellumd.service` (systemd user unit) and `vellum@local` so your live wallpaper starts automatically every time you log in.

## Components

| Component | Path / Binary | Role |
| --- | --- | --- |
| Daemon | `vellumd` | Video demux/decode, frame ring pools, power/pause policies, IPC server |
| CLI | `vellumctl` | Runtime status and control (`status`, `pause`, `resume`, `reload`) |
| GI Bridge | `libvellum-gjs` (`VellumBridge-0.1`) | Native `SCM_RIGHTS` IPC, EGL/Cogl DMA-BUF & SHM texture import |
| Extension | `vellum@local` | GNOME Shell 50 background actors, monitor/fullscreen/DPMS tracking |
| Downloader | `tool/download-yt.sh` | Video-only YouTube wallpaper downloader (`yt-dlp`) |

## Requirements

- Linux with **GNOME Shell 50** (`mutter-18`) on Wayland
- C++20 compiler (`g++`), CMake, Ninja, FFmpeg dev libraries, Mutter/Cogl dev headers, GObject Introspection, and `libsystemd`

## Installation

### 1. Install build & runtime dependencies

```bash
./scripts/install-deps.sh
```

### 2. Build, test, and install vellum

```bash
./scripts/install.sh
```

`install.sh` builds and runs the test suite, installs `vellumd`, `vellumctl`, `libvellum-gjs`, and `VellumBridge-0.1.typelib`, copies the GNOME Shell extension to `~/.local/share/gnome-shell/extensions/vellum@local`, creates `~/.config/vellum/config.toml` if one does not exist, and enables `vellumd.service` and `vellum@local` for automatic startup on login. It does **not** start the daemon immediately.

## Downloading Wallpapers

By default, `vellum` resolves relative video filenames from:

```text
~/.local/share/vellum/wallpapers/
```

You can drop any local `.mp4` / `.mkv` / `.webm` file there, or download a video-only stream from YouTube with `tool/download-yt.sh` (automatically installs the latest `yt-dlp` and a JS runtime if missing):

```bash
# Download at maximum available resolution (default)
./tool/download-yt.sh "https://youtu.be/<VIDEO_ID>"

# Download at a specific resolution cap (e.g. 1080p, 1440p, 2160p)
./tool/download-yt.sh -r 2160 "https://youtu.be/<VIDEO_ID>"
```

## Configuration

Edit `~/.config/vellum/config.toml` (or `$XDG_CONFIG_HOME/vellum/config.toml`):

```toml
[general]
# Single video source applied to all monitors
# Relative filenames resolve under ~/.local/share/vellum/wallpapers/
# Absolute paths and ~/... paths are also supported
media = "wallpaper.mp4"

decoder = "auto"          # auto | nvdec | vaapi | vulkan | software
software_threads = 2      # thread cap for software fallback
fps_cap = 60              # 0 = media native FPS
scaling = "cover"         # cover | contain | stretch | panoramic
loop_mode = "keyframe"    # keyframe | crossfade
fallback_threshold = 3    # consecutive DMA-BUF failures before SHM fallback
fence_timeout_ms = 500    # release fence watchdog timeout
```

### Per-Monitor or Panoramic Mode (Optional)

- **Different video per monitor:** Remove `media` from `[general]` and add `[outputs."<CONNECTOR>"]` sections:
  ```toml
  [outputs."DP-1"]
  media = "wallpaper-dp1.mp4"

  [outputs."DP-2"]
  media = "wallpaper-dp2.mp4"
  ```
- **Panoramic span across monitors:** Set `scaling = "panoramic"` in `[general]`, remove `[general].media`, and add:
  ```toml
  [panoramic]
  media = "wallpaper-span.mp4"
  ```

After editing `~/.config/vellum/config.toml`, apply changes live without restarting the daemon:

```bash
vellumctl reload
```

## Running & Controlling vellum

Start the daemon immediately (on future logins it starts automatically):

```bash
systemctl --user start vellumd.service
```

> **First-time install on Wayland:** GNOME Shell only discovers newly installed extensions at session startup. Log out and log back in once after your first `./scripts/install.sh` — `vellum@local` and `vellumd.service` are already enabled and will start automatically.

### CLI Commands

```bash
vellumctl status              # Show daemon state, FPS, CPU %, transport, RSS, and open FDs
vellumctl debug               # Live resource & performance monitor (1000 ms refresh, Ctrl-C to exit)
vellumctl debug --once        # Print a single debug telemetry snapshot
vellumctl debug -i 500        # Live debug monitor with custom refresh interval (ms)
vellumctl pause               # Pause playback across all monitors
vellumctl resume              # Resume playback
vellumctl reload              # Reload ~/.config/vellum/config.toml live
```

You can also run the daemon with periodic 5-second telemetry logs via `vellumd --debug` (or `VELLUM_DEBUG=1`).

### Managing the Service & Extension

```bash
# Check daemon service status / logs
systemctl --user status vellumd.service
journalctl --user -u vellumd.service -n 50 --no-pager

# Enable / disable the GNOME Shell extension
gnome-extensions enable vellum@local
gnome-extensions disable vellum@local
gnome-extensions info vellum@local
```

## Troubleshooting

- **Extension not found (`Extension "vellum@local" does not exist`):** On Wayland, GNOME Shell scans `~/.local/share/gnome-shell/extensions/` only at login. Log out and log back in once after running `./scripts/install.sh`.
- **Top bar or dock still shows the static desktop wallpaper (`blur-my-shell` users):** `blur-my-shell` defaults to `static-blur = true`, which renders a blurred copy of GNOME's static wallpaper behind the panel and dock. Switch them to dynamic blur so `vellum` renders behind the top bar and dock:
  ```bash
  dconf write /org/gnome/shell/extensions/blur-my-shell/panel/static-blur false
  dconf write /org/gnome/shell/extensions/blur-my-shell/dash-to-dock/static-blur false
  ```
- **Inspecting GNOME Shell extension logs:**
  ```bash
  journalctl --user _COMM=gnome-shell -n 50 --no-pager | grep -i vellum
  ```

## License

`vellum` is licensed under the **GNU General Public License v3.0 or later** (`GPL-3.0-or-later`). See [LICENSE](LICENSE) for details.
