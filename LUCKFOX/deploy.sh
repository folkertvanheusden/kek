#! /bin/bash
# Copy the built kek (and optionally disk images) to a Luckfox Pico.
#   ./deploy.sh [file...]                 via adb (default)
#   LUCKFOX_HOST=172.32.0.93 ./deploy.sh  via scp (root / luckfox on the stock image)
#   KEK_BIN=out/kek-turbo-O3 ./deploy.sh  another build than out/kek; on the board it is always "kek"
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
DEST=${LUCKFOX_DEST:-/userdata/kek}
KEK_BIN=${KEK_BIN:-$HERE/out/kek}
[ -f "$KEK_BIN" ] || { echo "$KEK_BIN not found: run build.sh first"; exit 1; }
FILES=("$@")

if [ -n "${LUCKFOX_HOST:-}" ]; then
	ssh root@"$LUCKFOX_HOST" "mkdir -p $DEST"
	scp "$KEK_BIN" root@"$LUCKFOX_HOST":"$DEST/kek"
	[ ${#FILES[@]} -eq 0 ] || scp "${FILES[@]}" root@"$LUCKFOX_HOST":"$DEST/"
	ssh root@"$LUCKFOX_HOST" "chmod +x $DEST/kek && $DEST/kek -h | head -1"
else
	adb shell "mkdir -p $DEST"
	adb push "$KEK_BIN" "$DEST/kek"
	for f in "${FILES[@]}"; do adb push "$f" "$DEST/"; done
	adb shell "chmod +x $DEST/kek && $DEST/kek -h | head -1"
fi
echo "Installed in $DEST on the board."
