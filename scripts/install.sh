#!/usr/bin/env bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PREFIX="${PREFIX:-/usr/local}"
SYS_TYPELIB_DIR="/usr/lib/x86_64-linux-gnu/girepository-1.0"
USER_EXT_DIR="${XDG_DATA_HOME:-$HOME/.local/share}/gnome-shell/extensions/vellum@local"
USER_SYSTEMD_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/systemd/user"
USER_CONFIG_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/vellum"

SUDO=""
if [[ "${EUID:-$(id -u)}" -ne 0 ]]; then
  SUDO="sudo"
fi

echo "==> Configuring, building, and testing vellum..."
cd "$REPO_ROOT"
cmake --preset default -DCMAKE_INSTALL_PREFIX="$PREFIX"
cmake --build --preset default
ctest --preset default

echo "==> Installing binaries, libvellum-gjs, and GI typelib..."
$SUDO cmake --install build --prefix "$PREFIX"
if [[ -f build/libvellum-gjs/VellumBridge-0.1.typelib && -d "$SYS_TYPELIB_DIR" ]]; then
  $SUDO install -m 0644 build/libvellum-gjs/VellumBridge-0.1.typelib "$SYS_TYPELIB_DIR/VellumBridge-0.1.typelib"
fi
$SUDO ldconfig

echo "==> Installing GNOME Shell extension to $USER_EXT_DIR..."
mkdir -p "$USER_EXT_DIR"
cp -r "$REPO_ROOT/extension/vellum@local/." "$USER_EXT_DIR/"

echo "==> Installing systemd user unit to $USER_SYSTEMD_DIR..."
mkdir -p "$USER_SYSTEMD_DIR"
install -m 0644 build/vellumd.service "$USER_SYSTEMD_DIR/vellumd.service"
if command -v systemctl >/dev/null 2>&1; then
  systemctl --user daemon-reload || true
  echo "==> Enabling vellumd.service for automatic start on login..."
  systemctl --user enable vellumd.service || true
fi

if command -v gsettings >/dev/null 2>&1 && command -v python3 >/dev/null 2>&1; then
  echo "==> Enabling vellum@local extension for automatic start on login..."
  python3 - <<'PY' || true
import ast, subprocess

def get_list(key):
    out = subprocess.check_output(["gsettings", "get", "org.gnome.shell", key], text=True).strip()
    if out.startswith("@as "):
        out = out[4:]
    return list(ast.literal_eval(out))

enabled = get_list("enabled-extensions")
if "vellum@local" not in enabled:
    enabled.append("vellum@local")
    subprocess.check_call(["gsettings", "set", "org.gnome.shell", "enabled-extensions", str(enabled)])

disabled = get_list("disabled-extensions")
if "vellum@local" in disabled:
    disabled.remove("vellum@local")
    subprocess.check_call(["gsettings", "set", "org.gnome.shell", "disabled-extensions", str(disabled)])
PY
fi

if [[ ! -f "$USER_CONFIG_DIR/config.toml" ]]; then
  echo "==> Creating default config at $USER_CONFIG_DIR/config.toml..."
  mkdir -p "$USER_CONFIG_DIR"
  install -m 0644 "$REPO_ROOT/config/config.toml.example" "$USER_CONFIG_DIR/config.toml"
else
  echo "==> Keeping existing config at $USER_CONFIG_DIR/config.toml"
fi

echo "Install complete."
