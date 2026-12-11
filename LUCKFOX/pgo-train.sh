#! /bin/bash
# Profile-guided optimisation for kek on the Luckfox Pico.
#
#   ./pgo-train.sh bench.rl02 [disk.rl02 ...]
#
# 1. builds an instrumented kek (KEK_PGO=gen) and copies it to the board,
# 2. runs it on the board: benchmark test 1 (no MMU) and test 2 (MMU) from bench.rl02, then boots
#    each further RL02 image for 60 s (pressing Enter so a login prompt comes up),
# 3. pulls the profile to pgo-data/ and builds the optimised kek (KEK_PGO=use) as out/kek-...-pgouse.
#
# The images are file names in $LUCKFOX_DEST (default /userdata/kek) on the board. Booted images are
# copied first, so the originals are not written to. Uses adb, or ssh when LUCKFOX_HOST is set.
# KEK_TURBO / KEK_OPT are passed on to build.sh (the numbers in README.md are KEK_TURBO=1 KEK_OPT=-O3).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
DEST=${LUCKFOX_DEST:-/userdata/kek}
PORT=2323
[ $# -ge 1 ] || { sed -n '2,13p' "$0"; exit 1; }
BENCH=$1; shift

if [ -n "${LUCKFOX_HOST:-}" ]; then
	board() { ssh root@"$LUCKFOX_HOST" "$@"; }
	push()  { scp "$1" root@"$LUCKFOX_HOST":"$2"; }
	pull()  { scp -r root@"$LUCKFOX_HOST":"$1/." "$2"; }
	CONSOLE=$LUCKFOX_HOST
else
	board() { adb shell "$@"; }
	push()  { adb push "$1" "$2" >/dev/null; }
	pull()  { adb pull "$1/." "$2" >/dev/null; }
	adb forward tcp:$PORT tcp:$PORT >/dev/null
	CONSOLE=127.0.0.1
fi

KEK_PGO=gen "$HERE/build.sh"
GEN=$(ls -t "$HERE"/out/kek*-pgogen | head -1)
push "$GEN" "$DEST/kek-pgogen"
board "chmod +x $DEST/kek-pgogen; rm -rf $DEST/pgo; mkdir -p $DEST/pgo"

# run <seconds> <console input> <kek arguments>: start kek, type at its console, write the profile
run() {
	board "pkill -9 kek; while ss -tln | grep -q :$PORT; do sleep 0.2; done; cd $DEST && \
		(KEK_PGO_CTL=$DEST/pgo.ctl setsid nohup ./kek-pgogen -c $PORT $3 >/dev/null 2>&1 </dev/null &); sleep 3"
	python3 -I - "$CONSOLE" $PORT "$1" "$2" <<-'EOF'
	import socket, sys, time
	s = socket.create_connection((sys.argv[1], int(sys.argv[2])))
	s.settimeout(0.5)
	end = time.time() + float(sys.argv[3])
	time.sleep(5)
	s.send(sys.argv[4].encode() + b"\r")
	while time.time() < end:
	    try:
	        s.recv(4096)
	    except socket.timeout:
	        pass
	EOF
	# pgo_dump.c writes the counters when the control file appears and deletes it when done
	board "touch $DEST/pgo.ctl; for i in 1 2 3 4 5 6 7 8 9 10; do [ -e $DEST/pgo.ctl ] || break; sleep 0.5; done; pkill -9 kek; true"
}

echo "training: benchmark test 1 and 2"
run 25 1 "-S 512 -r $BENCH -R rl02 -b rl02"
run 25 2 "-S 512 -r $BENCH -R rl02 -b rl02"
for img in "$@"; do
	echo "training: boot $img"
	board "cp $DEST/$img $DEST/pgo-boot.rl02"
	run 60 "" "-S 512 -r pgo-boot.rl02 -R rl02 -b rl02"
	board "rm -f $DEST/pgo-boot.rl02"
done

rm -rf "$HERE/pgo-data"; mkdir -p "$HERE/pgo-data"
pull "$DEST/pgo" "$HERE/pgo-data"
echo "profile: $(ls "$HERE/pgo-data" | wc -l) files"
KEK_PGO=use "$HERE/build.sh"
