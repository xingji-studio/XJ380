#!/bin/sh
# Diagnostic fixture only. Each probe has its own process and startup phase.
export QT_DEBUG_PLUGINS=1
export QT_LOGGING_RULES='qt.qpa.plugin=true;qt.qpa.theme=true;qt.qpa.wayland=true'

signal_probe=/usr/libexec/xj380/linux-signal-wait-probe
if [ -x "$signal_probe" ]; then
    echo '[xj380-qt-probe] phase=signal-wait begin'
    "$signal_probe"
    echo "[xj380-qt-probe] phase=signal-wait exit=$?"
fi

probe=/usr/libexec/xj380/linux-qt-probe
run_probe()
{
    phase=$1
    shift
    echo "[xj380-qt-probe] phase=$phase begin"
    /usr/bin/timeout -k 2s 20s "$@"
    result=$?
    echo "[xj380-qt-probe] phase=$phase exit=$result"
}

run_probe core "$probe" --load
run_probe offscreen /usr/bin/env QT_QPA_PLATFORM=offscreen "$probe" --gui
run_probe wayland /usr/bin/env QT_QPA_PLATFORM=wayland "$probe" --gui
echo '[xj380-qt-probe] phase=plasma begin'
exec /usr/libexec/xj380/plasma-session
