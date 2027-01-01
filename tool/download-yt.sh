#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat <<EOF
Usage: $(basename "$0") [-r|--resolution <height>] [-o|--output-dir <dir>] <URL>

Downloads a video-only wallpaper asset for vellum via yt-dlp.
Automatically installs latest upstream yt-dlp and a JS runtime (deno) if missing.

Options:
  -r, --resolution <height>  Max video height in pixels (e.g. 1080, 1440, 2160, 2160p).
                             Default: maximum available resolution.
  -o, --output-dir <dir>     Destination directory.
                             Default: \${XDG_DATA_HOME:-\$HOME/.local/share}/vellum/wallpapers
  -h, --help                 Show this help message.
EOF
}

export PATH="$HOME/.local/bin:$HOME/.deno/bin:$PATH"

YT_DLP_BIN=""
JS_RUNTIME=""

ensure_yt_dlp() {
  local local_bin="$HOME/.local/bin/yt-dlp"
  if [[ -x "$local_bin" ]]; then
    YT_DLP_BIN="$local_bin"
    return 0
  fi

  if command -v curl >/dev/null 2>&1; then
    echo "Installing latest upstream yt-dlp to $local_bin..."
    mkdir -p "$HOME/.local/bin"
    curl -fsSL "https://github.com/yt-dlp/yt-dlp/releases/latest/download/yt-dlp" -o "$local_bin"
    chmod +x "$local_bin"
    YT_DLP_BIN="$local_bin"
    return 0
  fi

  if command -v yt-dlp >/dev/null 2>&1; then
    YT_DLP_BIN="$(command -v yt-dlp)"
    return 0
  fi

  echo "Error: neither curl nor yt-dlp found." >&2
  exit 1
}

ensure_js_runtime() {
  if command -v deno >/dev/null 2>&1; then
    JS_RUNTIME="deno:$(command -v deno)"
    return 0
  fi
  if command -v node >/dev/null 2>&1; then
    JS_RUNTIME="node:$(command -v node)"
    return 0
  fi
  if command -v nodejs >/dev/null 2>&1; then
    JS_RUNTIME="node:$(command -v nodejs)"
    return 0
  fi
  if command -v qjs >/dev/null 2>&1; then
    JS_RUNTIME="quickjs:$(command -v qjs)"
    return 0
  fi

  echo "No JS runtime found (required by yt-dlp for YouTube). Installing deno..."
  if command -v curl >/dev/null 2>&1; then
    curl -fsSL https://deno.land/install.sh | DENO_INSTALL="$HOME/.deno" sh -s -- -y >/dev/null
    export PATH="$HOME/.deno/bin:$PATH"
    if command -v deno >/dev/null 2>&1; then
      JS_RUNTIME="deno:$(command -v deno)"
      return 0
    fi
  fi

  echo "Warning: could not install a JS runtime automatically; YouTube downloads may fail with HTTP 403." >&2
}

RESOLUTION=""
OUT_DIR="${XDG_DATA_HOME:-$HOME/.local/share}/vellum/wallpapers"
URL=""

while [[ $# -gt 0 ]]; do
  case "$1" in
    -r|--resolution)
      if [[ $# -lt 2 ]]; then
        echo "Error: $1 requires a value." >&2
        exit 2
      fi
      RESOLUTION="${2%p}"
      shift 2
      ;;
    --resolution=*)
      RESOLUTION="${1#*=}"
      RESOLUTION="${RESOLUTION%p}"
      shift
      ;;
    -o|--output-dir)
      if [[ $# -lt 2 ]]; then
        echo "Error: $1 requires a value." >&2
        exit 2
      fi
      OUT_DIR="$2"
      shift 2
      ;;
    --output-dir=*)
      OUT_DIR="${1#*=}"
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    -*)
      echo "Error: unknown option '$1'" >&2
      usage >&2
      exit 2
      ;;
    *)
      if [[ -n "$URL" ]]; then
        echo "Error: multiple URLs provided ('$URL' and '$1')." >&2
        exit 2
      fi
      URL="$1"
      shift
      ;;
  esac
done

if [[ -z "$URL" ]]; then
  usage >&2
  exit 2
fi

if [[ -n "$RESOLUTION" && ! "$RESOLUTION" =~ ^[0-9]+$ ]]; then
  echo "Error: invalid resolution '$RESOLUTION' (expected e.g. 1080 or 2160p)." >&2
  exit 2
fi

ensure_yt_dlp
ensure_js_runtime
mkdir -p "$OUT_DIR"

# Video-only stream selection (vellum ignores audio tracks).
if [[ -n "$RESOLUTION" ]]; then
  FORMAT="bv*[height<=${RESOLUTION}][ext=mp4]/bv*[height<=${RESOLUTION}]/bv*"
else
  FORMAT="bv*[ext=mp4]/bv*"
fi

EXTRA_ARGS=()
if [[ -n "$JS_RUNTIME" ]]; then
  EXTRA_ARGS+=(--js-runtimes "$JS_RUNTIME")
fi

exec "$YT_DLP_BIN" \
  --no-playlist \
  --restrict-filenames \
  --continue \
  --retries 10 \
  --fragment-retries 10 \
  "${EXTRA_ARGS[@]}" \
  -f "$FORMAT" \
  -o "${OUT_DIR}/%(title)s-%(id)s-%(height)sp.%(ext)s" \
  "$URL"
