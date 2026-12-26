#!/bin/sh
set -eu

[ "$#" -eq 1 ] || { echo "usage: $0 <image-root>" >&2; exit 2; }
root=$1
desktop=${IMAGE_DESKTOP:-kde}
case $desktop in
kde|native) ;;
*) echo "IMAGE_DESKTOP must be kde or native" >&2; exit 2 ;;
esac
mkdir -p "$root/config/desktop" "$root/bin" "$root/usr/bin" "$root/etc/xdg"
# Konsole and several other Linux desktop helpers use /bin/bash as their
# default shell.  The staged root keeps the real binary under /usr/bin, so
# provide the conventional compatibility path as a relative symlink.
ln -sfn ../usr/bin/bash "$root/bin/bash"
# Restaging an existing root preserves its administrator's desktop selection.
if [ ! -e "$root/config/desktop/session" ]; then
    printf '%s\n' "$desktop" > "$root/config/desktop/session"
fi
cp resources/desktop/xj380-plasma-session "$root/usr/bin/xj380-plasma-session"
chmod 755 "$root/usr/bin/xj380-plasma-session"
if [ ! -e "$root/etc/xdg/startkderc" ]; then
    printf '[General]\nsystemdBoot=false\n' > "$root/etc/xdg/startkderc"
fi

# The fixed input device is registered only for direct KDE. eudev/libinput
# need coldplug identity without an in-guest udev daemon. The kernel owns /dev.
if [ "$desktop" = kde ]; then
    input=/sys/devices/virtual/input/input1
    event=$input/event1
    mkdir -p "$root$event" "$root$input/capabilities" "$root$input/id" \
        "$root/sys/class/input" "$root/sys/dev/char" "$root/run/udev/data"
    # eudev resolves sysfs links relative to their containing directory.
    ln -sfn ../../devices/virtual/input/input1 "$root/sys/class/input/input1"
    ln -sfn ../../devices/virtual/input/input1/event1 "$root/sys/class/input/event1"
    ln -sfn ../../devices/virtual/input/input1/event1 "$root/sys/dev/char/13:65"
    ln -sfn .. "$root$event/device"
    ln -sfn ../../../../class/input "$root$input/subsystem"
    ln -sfn ../../../../../class/input "$root$event/subsystem"
    printf '13:65\n' > "$root$event/dev"
    printf 'MAJOR=13\nMINOR=65\nDEVNAME=input/event1\n' > "$root$event/uevent"
    printf 'PRODUCT=6/1/2/1\nNAME="XJ380 relative mouse"\nPHYS="xj380/input1"\nPROP=1\nEV=7\nKEY=70000 0 0 0 0\nREL=103\n' > "$root$input/uevent"
    printf 'XJ380 relative mouse\n' > "$root$input/name"
    printf 'xj380/input1\n' > "$root$input/phys"
    printf '1\n' > "$root$input/properties"
    printf '7\n' > "$root$input/capabilities/ev"
    printf '70000 0 0 0 0\n' > "$root$input/capabilities/key"
    printf '103\n' > "$root$input/capabilities/rel"
    printf '0006\n' > "$root$input/id/bustype"
    printf '0001\n' > "$root$input/id/vendor"
    printf '0002\n' > "$root$input/id/product"
    printf '0001\n' > "$root$input/id/version"
    printf 'I:1\nE:ID_INPUT=1\nE:ID_INPUT_MOUSE=1\nE:ID_SEAT=seat0\nG:seat\nQ:seat\n' > "$root/run/udev/data/c13:65"
fi
