#!/bin/bash
# Userdata hook for the kek board config: run the stock Luckfox hook, then
# add kek, its disk image and settings (staged by mk-sdcard.sh) to /userdata/kek.
HERE=$(dirname "$(realpath "$0")")
[ -f "$HERE/luckfox-userdata-pre.sh" ] && bash "$HERE/luckfox-userdata-pre.sh"
mkdir -p "$RK_PROJECT_PACKAGE_USERDATA_DIR/kek"
cp -a "$HERE/kek-userdata/." "$RK_PROJECT_PACKAGE_USERDATA_DIR/kek/"
chmod +x "$RK_PROJECT_PACKAGE_USERDATA_DIR/kek/kek"
