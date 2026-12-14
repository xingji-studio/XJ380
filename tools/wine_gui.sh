#!/usr/bin/bash
# SPDX-License-Identifier: Apache-2.0
# linux-gui has already selected the user, working directory and X11 session.
if [[ -z ${DISPLAY-} || -z ${XAUTHORITY-} || ${HOME-} != /* ]]; then
    printf 'Wine requires an XJ380 desktop session.\n' >&2
    exit 1
fi
if [[ ${1-} != /* || ! -f $1 || ! -r $1 ]]; then
    printf 'Wine could not read the selected Windows program.\n' >&2
    exit 1
fi
. /apps/wine-tests/console.sh --x11 || exit 1
wine_prepare || exit 1
if [[ ! -s "$WINEPREFIX/system.reg" || ! -s "$WINEPREFIX/user.reg" ||
      ! -s "$WINEPREFIX/drive_c/windows/system32/zlib1.dll" ||
      ! -s "$WINEPREFIX/drive_c/windows/system32/kernel32.dll" ||
      ! -L "$WINEPREFIX/dosdevices/c:" || ! -e "$WINEPREFIX/.update-timestamp" ]]; then
    wine_init || exit $?
fi
# Keep the complete argv vector. A filename must never become shell syntax.
exec "$WINELOADER" "$@"
