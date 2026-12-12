#!/bin/sh
set -eu

[ "$#" -eq 1 ] || { echo "usage: $0 <image-root>" >&2; exit 2; }
root=$1
desktop=${IMAGE_DESKTOP:-kde}
case $desktop in
kde|native) ;;
*) echo "IMAGE_DESKTOP must be kde or native" >&2; exit 2 ;;
esac
mkdir -p "$root/config/desktop" "$root/usr/bin" "$root/etc/xdg"
# Restaging an existing root preserves its administrator's desktop selection.
if [ ! -e "$root/config/desktop/session" ]; then
    printf '%s\n' "$desktop" > "$root/config/desktop/session"
fi
cp resources/desktop/xj380-plasma-session "$root/usr/bin/xj380-plasma-session"
chmod 755 "$root/usr/bin/xj380-plasma-session"
if [ ! -e "$root/etc/xdg/startkderc" ]; then
    printf '[General]\nsystemdBoot=false\n' > "$root/etc/xdg/startkderc"
fi
