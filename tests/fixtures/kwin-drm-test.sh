#!/bin/sh
# Private image only. No native Wayland/Xwayland server or system seat daemon.
set -eu
umask 077

runtime=$(/usr/bin/mktemp -d /tmp/xj380-kwin-drm.XXXXXXXX)
kwin_log=$(/usr/bin/mktemp /var/log/xj380/kwin-drm.XXXXXXXX)
export XDG_RUNTIME_DIR="$runtime"
export XDG_CONFIG_HOME="$runtime/config" XDG_CACHE_HOME="$runtime/cache"
mkdir -p "$XDG_CONFIG_HOME" "$XDG_CACHE_HOME"
unset DISPLAY WAYLAND_DISPLAY WAYLAND_SOCKET XAUTHORITY QT_QPA_PLATFORM QT_PLUGIN_PATH
unset DBUS_SESSION_BUS_ADDRESS DBUS_SESSION_BUS_PID DBUS_SYSTEM_BUS_ADDRESS XDG_SESSION_ID KWIN_COMPOSE
export XDG_SESSION_TYPE=wayland XDG_CURRENT_DESKTOP=KDE
export KWIN_DRM_DEVICES=/dev/dri/card0 KWIN_DRM_NO_AMS=1 KWIN_FORCE_SW_CURSOR=1
export LIBGL_ALWAYS_SOFTWARE=1
export QT_LOGGING_RULES='kwin*.debug=true'

# Deliberately do not use startplasma-wayland yet. Time-bound the compositor
# even if it acquires the display but cannot initialize an output.
printf '[xj380-kwin-drm] begin runtime=%s log=%s\n' "$runtime" "$kwin_log"
result=0
/usr/libexec/xj380/drm-identity-probe || result=$?
printf '[xj380-kwin-drm] libdrm preflight exit=%s\n' "$result"
[ "$result" -eq 0 ] || exit "$result"
/usr/bin/dbus-run-session -- /usr/bin/timeout -k 4s 45s /usr/bin/kwin_wayland \
    --no-lockscreen --socket wayland-0 >"$kwin_log" 2>&1 &
kwin_runner=$!
attempt=0
while [ ! -S "$runtime/wayland-0" ] && [ "$attempt" -lt 20 ]; do
    kill -0 "$kwin_runner" 2>/dev/null || break
    /usr/bin/sleep 1
    attempt=$((attempt + 1))
done
if [ -S "$runtime/wayland-0" ]; then
    printf '[xj380-kwin-drm] compositor socket ready\n'
    frame_result=0
    WAYLAND_DISPLAY=wayland-0 /usr/bin/timeout -k 2s 14s /usr/libexec/xj380/wayland-frame-probe ||
        frame_result=$?
    printf '[xj380-kwin-drm] frame probe exit=%s\n' "$frame_result"
else
    printf '[xj380-kwin-drm] compositor socket unavailable\n'
fi
result=0
wait "$kwin_runner" || result=$?
printf '[xj380-kwin-drm] exit=%s log=%s\n' "$result" "$kwin_log"
# Keep the full log on the system disk, and print only relevant lines serially.
grep -Ei 'drm:|scene_opengl: (OpenGL|Egl|Failed)|swapchain|modeset|framebuffer|render device|present|gbm|test buffer' "$kwin_log" |
    /usr/bin/tail -n 48
exit "$result"
