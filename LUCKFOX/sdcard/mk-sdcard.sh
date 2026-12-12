#! /bin/bash
# Build a complete SD card image for the Luckfox Pico Plus, from source, that
# boots straight into kek running pdp11_os.
#
# The Luckfox SDK (u-boot, kernel, Buildroot root FS) is built in an Ubuntu
# 22.04 container (docker or podman), so the host needs nothing but one of those.
#
#   PDP11OS_IMG=/path/rlroot.img ./mk-sdcard.sh          build out/luckfox-kek-sdcard.img
#   ./mk-sdcard.sh kernelconfig                          kernel menuconfig in the container
#   ./mk-sdcard.sh shell                                 shell in the container, in the SDK
#   ./mk-sdcard.sh clean                                 ./build.sh clean in the SDK
#
# Settings (environment):
#   PDP11OS_IMG   RL02 image to boot (required for a build)
#   VXLAN_HOST    DECnet/Ethernet VXLAN peer, e.g. 192.0.2.1 (default: none, then no DEUNA: pdp11_os has no network)
#   VXLAN_PORT    default 4789
#   VXLAN_VNI     default 1
#   NET_IF        host interface whose IP traffic the guest shares (default eth0); empty: VXLAN only
#   KEK_BIN       kek binary to install (default: build one with KEK_TURBO=1 KEK_OPT=-O3)
#   KERNEL_FRAGMENT  extra kernel config fragment, added after sdcard/kernel.config
#   SDK_DIR       Luckfox SDK checkout (default LUCKFOX/work/luckfox-pico, cloned if missing)
#   SDK_URL       default https://github.com/LuckfoxTECH/luckfox-pico.git
#   SDK_REV       SDK commit to build, full id (default: the pinned one below); empty: newest, unchecked
#   ENGINE        docker or podman (default: whichever is installed, docker first)
#   OUT           output directory (default LUCKFOX/sdcard/out)
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
LUCKFOX=$(cd "$HERE/.." && pwd)
CMD=${1:-build}

SDK_DIR=${SDK_DIR:-$LUCKFOX/work/luckfox-pico}
SDK_URL=${SDK_URL:-https://github.com/LuckfoxTECH/luckfox-pico.git}
# The SDK commit that patches/ is made against. Change it on purpose, then check the patches.
SDK_REV=${SDK_REV-824b817f889c2cbff1d48fcdb18ab494a68f69d1}
OUT=${OUT:-$HERE/out}
VXLAN_HOST=${VXLAN_HOST:-}
VXLAN_PORT=${VXLAN_PORT:-4789}
VXLAN_VNI=${VXLAN_VNI:-1}
NET_IF=${NET_IF-eth0}
IMAGE_TAG=luckfox-sdk-build:22.04

BOARD_BASE=BoardConfig-SD_CARD-Buildroot-RV1103_Luckfox_Pico_Plus-IPC.mk
BOARD_KEK=BoardConfig-SD_CARD-Buildroot-RV1103_Luckfox_Pico_Plus-KEK.mk

die() { echo "mk-sdcard: $*" >&2; exit 1; }
step() { echo; echo "=== $* ==="; }

# --- container engine ------------------------------------------------------
if [ -z "${ENGINE:-}" ]; then
	if command -v docker >/dev/null; then ENGINE=docker
	elif command -v podman >/dev/null; then ENGINE=podman
	else die "install docker (sudo apt-get install docker.io) or podman"; fi
fi
if [ "$ENGINE" = podman ]; then
	USER_ARGS=(--userns=keep-id)
else
	USER_ARGS=(--user "$(id -u):$(id -g)")
fi

in_container() {
	local tty=()
	[ -t 0 ] && tty=(-it)
	mkdir -p "$SDK_DIR/.home"
	"$ENGINE" run --rm "${tty[@]}" "${USER_ARGS[@]}" \
		-v "$SDK_DIR:$SDK_DIR" -w "$SDK_DIR" -e HOME="$SDK_DIR/.home" \
		"$IMAGE_TAG" bash -c "$1"
}

build_container() {
	step "Container image $IMAGE_TAG ($ENGINE)"
	"$ENGINE" build -t "$IMAGE_TAG" -f "$HERE/Containerfile" "$HERE"
}

get_sdk() {
	if [ ! -x "$SDK_DIR/build.sh" ]; then
		step "Cloning the Luckfox SDK into $SDK_DIR (about 5 GB)"
		if [ -n "$SDK_REV" ]; then
			# git clone can't take a commit id, so fetch just that commit
			git init -q "$SDK_DIR"
			git -C "$SDK_DIR" config remote.origin.url "$SDK_URL"
			git -C "$SDK_DIR" fetch --depth 1 origin "$SDK_REV"
			git -C "$SDK_DIR" checkout -q --detach FETCH_HEAD
		else
			git clone --depth 1 "$SDK_URL" "$SDK_DIR"
		fi
	fi
	# without its own .git, git would act on the repository around it
	[ -e "$SDK_DIR/.git" ] || die "$SDK_DIR is not a git checkout"
	local head
	head=$(git -C "$SDK_DIR" rev-parse HEAD)
	if [ -n "$SDK_REV" ] && [ "$head" != "$SDK_REV" ]; then
		die "the SDK in $SDK_DIR is at $head, not at the pinned $SDK_REV.
Use a new SDK_DIR to download the pinned one, or set SDK_REV= to build this one as it is."
	fi
}

# --- patches to the SDK's own files -----------------------------------------
# Copies of the applied patches are kept in the SDK, so that a patch that was
# changed or removed here can be taken out again before the new set goes in.
patch_sdk() {
	local applied=$SDK_DIR/.kek-patches p i
	local new=() old=()
	shopt -s nullglob
	new=("$HERE"/patches/*.patch)
	old=("$applied"/*.patch)
	shopt -u nullglob

	# leave the common leading patches alone: no needless rebuilds
	local keep=0
	while [ $keep -lt ${#new[@]} ] && [ $keep -lt ${#old[@]} ] &&
		[ "$(basename "${new[keep]}")" = "$(basename "${old[keep]}")" ] &&
		cmp -s "${new[keep]}" "${old[keep]}"; do
		keep=$((keep + 1))
	done
	if [ $keep -eq ${#new[@]} ] && [ $keep -eq ${#old[@]} ]; then
		return
	fi

	step "Patching the SDK"
	for ((i = ${#old[@]} - 1; i >= keep; i--)); do
		p=${old[i]}
		echo "removing $(basename "$p")"
		git -C "$SDK_DIR" apply -R --whitespace=nowarn "$p" ||
			die "can't remove $(basename "$p"): were the files it changes edited in $SDK_DIR?"
		rm "$p"
	done
	mkdir -p "$applied"
	for ((i = keep; i < ${#new[@]}; i++)); do
		p=${new[i]}
		echo "applying $(basename "$p")"
		git -C "$SDK_DIR" apply --whitespace=nowarn "$p" ||
			die "$(basename "$p") does not apply to the SDK in $SDK_DIR"
		cp "$p" "$applied/"
	done
}

# --- install kek, the disk image and the board config into the SDK ----------
install_kek() {
	local cfg=$SDK_DIR/project/cfg/BoardConfig_IPC
	local stage=$cfg/kek-userdata
	[ -f "$cfg/$BOARD_BASE" ] || die "$cfg/$BOARD_BASE not found: is $SDK_DIR the Luckfox SDK?"

	if [ -z "${KEK_BIN:-}" ]; then
		step "Building kek (turbo, -O3)"
		KEK_TURBO=1 KEK_OPT=-O3 "$LUCKFOX/build.sh"
		KEK_BIN=$LUCKFOX/out/kek-turbo-O3
	fi
	[ -f "$KEK_BIN" ] || die "kek binary $KEK_BIN not found"
	[ -n "${PDP11OS_IMG:-}" ] || die "set PDP11OS_IMG to the RL02 image to boot (e.g. pdp11_os/build/rlroot.img)"
	[ -f "$PDP11OS_IMG" ] || die "$PDP11OS_IMG not found"

	step "Adding kek to the SDK"
	# kernel options
	cp "$HERE/kernel.config" "$SDK_DIR/sysdrv/source/kernel/arch/arm/configs/kek.config"
	if [ -n "${KERNEL_FRAGMENT:-}" ]; then
		{ echo; cat "$KERNEL_FRAGMENT"; } >>"$SDK_DIR/sysdrv/source/kernel/arch/arm/configs/kek.config"
	fi

	# root FS overlay (the init script) and the userdata hook
	rsync -a --delete "$HERE/overlay-kek/" "$cfg/overlay/overlay-kek/"
	cp "$HERE/kek-userdata-pre.sh" "$cfg/"

	# /userdata/kek contents
	rm -rf "$stage"; mkdir -p "$stage"
	cp "$KEK_BIN" "$stage/kek"
	cp "$PDP11OS_IMG" "$stage/pdp11os.rl02"
	if [ -n "$VXLAN_HOST" ]; then
		local dev=vxlan,$VXLAN_HOST,$VXLAN_PORT,$VXLAN_VNI
		[ -n "$NET_IF" ] && dev=$dev,$NET_IF
		printf 'deuna %s\ngo\n' "$dev" >"$stage/net.cmds"
	else
		echo "VXLAN_HOST is not set: pdp11_os will have no network"
		printf 'go\n' >"$stage/net.cmds"
	fi
	cat >"$stage/kek.conf" <<-EOF
		# Settings for /etc/init.d/S99kek (restart with: /etc/init.d/S99kek restart)
		KEK_ENABLE=yes
		# -S 512: 4 MB RAM (512 pages of 8 KB); -c 2323: console on TCP port 2323; net.cmds: DEUNA (network) setup, if any
		KEK_ARGS="-S 512 -c 2323 -r pdp11os.rl02 -R rl02 -b rl02 -d -f net.cmds"
		# seconds to wait for an IP address on eth0 before starting
		KEK_WAIT_IP=30
	EOF

	# board config = stock Pico Plus SD/Buildroot + kernel fragment + overlay + hook
	{
		sed "s/^export LF_ORIGIN_BOARD_CONFIG=.*/export LF_ORIGIN_BOARD_CONFIG=$BOARD_KEK/" "$cfg/$BOARD_BASE"
		echo
		echo "# --- added by PDP11-70-emulator LUCKFOX/sdcard/mk-sdcard.sh ---"
		echo "export RK_KERNEL_DEFCONFIG_FRAGMENT=kek.config"
		echo "# memory reserved for camera/video buffers (stock: 24M of the 64 MB); kek uses neither"
		echo "export RK_BOOTARGS_CMA_SIZE=1M"
		echo "export RK_PRE_BUILD_USERDATA_SCRIPT=kek-userdata-pre.sh"
		echo "export RK_POST_OVERLAY=\"\$RK_POST_OVERLAY overlay-kek\""
	} >"$cfg/$BOARD_KEK"
	ln -rfs "$cfg/$BOARD_KEK" "$SDK_DIR/.BoardConfig.mk"
}

case "$CMD" in
build)
	get_sdk
	patch_sdk
	install_kek
	build_container
	step "Building the SDK (first run: about an hour)"
	in_container "./build.sh all"
	img=$SDK_DIR/output/image/sd_update.img
	[ -f "$img" ] || die "no $img: see the build output above"
	mkdir -p "$OUT"
	cp "$img" "$OUT/luckfox-kek-sdcard.img"
	step "Done"
	ls -l "$OUT/luckfox-kek-sdcard.img"
	cat <<-EOF

		Write it to the SD card (check the device name with lsblk first!):
		  sudo dd if=$OUT/luckfox-kek-sdcard.img of=/dev/sdX bs=4M conv=fsync status=progress
		Boot the board, then: telnet <board IP> 2323   (root password for ssh: luckfox)
	EOF
	;;
kernelconfig)
	get_sdk; build_container
	[ -e "$SDK_DIR/.BoardConfig.mk" ] || die "run a build first"
	in_container "./build.sh kernelconfig"
	;;
shell)
	get_sdk; build_container
	in_container "bash"
	;;
clean)
	[ -x "$SDK_DIR/build.sh" ] || die "no SDK in $SDK_DIR"
	build_container
	in_container "./build.sh clean"
	;;
*)
	sed -n '2,/^set /{/^#/s/^# \{0,1\}//p}' "$0"
	exit 1
	;;
esac
