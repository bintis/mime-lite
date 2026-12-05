#!/bin/bash
set -euo pipefail
box=$1
shift
e=/home/wwt/Documents/Codex/2026-12-04/batch-8/work/batch9-evidence/go-headless
d=$(mktemp -d "$XDG_RUNTIME_DIR/mime-9e.XXXXXX")
mkdir -p "$box/compositor"/{state,data,config,cache}
env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET -u SWAYSOCK LD_LIBRARY_PATH="$e/root/usr/lib" XDG_RUNTIME_DIR="$d" XDG_STATE_HOME="$box/compositor/state" XDG_DATA_HOME="$box/compositor/data" XDG_CONFIG_HOME="$box/compositor/config" XDG_CACHE_HOME="$box/compositor/cache" WLR_BACKENDS=headless WLR_RENDERER=gles2 WLR_RENDERER_ALLOW_SOFTWARE=1 "$e/root/usr/bin/sway" -c "$e/sway.conf" > "$box/compositor.log" 2>&1 &
pid=$!
cleanup(){ kill "$pid" 2>/dev/null || true; wait "$pid" 2>/dev/null || true; rmdir "$d" 2>/dev/null || true; }
trap cleanup EXIT
for i in {1..60}; do
 for sock in "$d"/wayland-*; do [[ -S "$sock" ]] && export WAYLAND_DISPLAY="$sock"; done
 for sock in "$d"/sway-ipc.*; do [[ -S "$sock" ]] && export SWAYSOCK="$sock"; done
 [[ -n ${WAYLAND_DISPLAY:-} && "$WAYLAND_DISPLAY" == "$d/"* && -n ${SWAYSOCK:-} ]] && break
 kill -0 "$pid"
 sleep .1
done
unset DISPLAY WAYLAND_SOCKET
export LD_LIBRARY_PATH="$e/root/usr/lib"
"$@"
