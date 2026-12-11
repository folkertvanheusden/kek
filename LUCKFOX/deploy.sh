#! /bin/bash
# Copy the built kek (and optionally disk images) to a Luckfox Pico.
#   ./deploy.sh [file...]                 via adb (default)
#   LUCKFOX_HOST=172.32.0.93 ./deploy.sh  via scp (root / luckfox on the stock image)
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
DEST=${LUCKFOX_DEST:-/userdata/kek}
FILES=("$HERE/out/kek" "$@")

if [ -n "${LUCKFOX_HOST:-}" ]; then
	ssh root@"$LUCKFOX_HOST" "mkdir -p $DEST"
	scp "${FILES[@]}" root@"$LUCKFOX_HOST":"$DEST/"
	ssh root@"$LUCKFOX_HOST" "chmod +x $DEST/kek && $DEST/kek -h | head -1"
else
	adb shell "mkdir -p $DEST"
	for f in "${FILES[@]}"; do adb push "$f" "$DEST/"; done
	adb shell "chmod +x $DEST/kek && $DEST/kek -h | head -1"
fi
echo "Installed in $DEST on the board."
