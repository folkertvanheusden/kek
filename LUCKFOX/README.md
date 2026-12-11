Luckfox Pico
============

Runs the Linux build of kek on a Luckfox Pico (Plus, Mini, Pro, Max: Rockchip RV1103/RV1106, Cortex-A7).
The binary is cross-compiled fully static against musl, so it runs on both the stock Buildroot image (uClibc)
and the Ubuntu image, with nothing to install on the board.

Build (on an x86-64 Linux PC, needs curl, make, cmake, pkg-config):

    cd LUCKFOX
    ./build.sh

The first run downloads a Bootlin armv7 musl toolchain and builds static ncurses (wide) and jansson in
`LUCKFOX/work/`. The result is `LUCKFOX/out/kek`.

Copy it to the board (to `/userdata/kek`), over adb or over the network:

    ./deploy.sh
    LUCKFOX_HOST=<board ip> ./deploy.sh

adb needs a udev rule for the Rockchip USB id on the PC once:

    echo 'SUBSYSTEM=="usb", ATTR{idVendor}=="2207", MODE="0666", GROUP="plugdev"' | sudo tee /etc/udev/rules.d/51-rockchip.rules
    sudo udevadm control --reload && sudo udevadm trigger

Extra files given on the command line (e.g. a disk image) are copied along.

Always give `-S 512` (4 MB): the Linux build defaults to 248 KB, and pdp11_os then hangs right after
mounting root.

Run on the board, e.g. an RL02 image:

    cd /userdata/kek
    ./kek -S 512 -r disk.rl02 -R rl02 -b rl02

or a disk served over NBD from a PC (`nbdkit -f -o -p 10809 file disk.img`), if the board can reach it:

    ./kek -S 512 -N 192.168.10.151:10809 -R rp06 -b rp06

The easiest console when the board only hangs on USB: put the console on a TCP port and forward it over adb.
On the board (e.g. via `adb shell`):

    cd /userdata/kek && setsid nohup ./kek -S 512 -c 2323 -r disk.rl02 -R rl02 -b rl02 > kek.out 2>&1 < /dev/null &

and on the PC:

    adb forward tcp:2323 tcp:2323
    telnet localhost 2323

Running kek directly in an interactive `adb shell` showed no output in testing; use the above or ssh.

The DZ-11 terminals are on TCP ports 1100 and up (`telnet <board> 1100`). The Pico Plus has 64 MB RAM,
plenty for a 4 MB PDP-11/70.

Files:
* `toolchain-luckfox.cmake`: CMake toolchain file (Cortex-A7, NEON/VFPv4, hard float, static).
* `build.sh`: fetches the toolchain, builds the libraries and kek.
* `deploy.sh`: copies kek to the board.

Speed
-----

`build.sh` takes optional switches; each variant builds in its own directory and ends up as `out/kek<suffix>`:

    KEK_TURBO=1 KEK_OPT=-O3 ./build.sh     # out/kek-turbo-O3, fastest
    KEK_PROF=1 ./build.sh                  # adds the sampling profiler

`KEK_TURBO=1` compiles out all logging (`-l`/`-L` then do nothing).

Benchmark (iterations in 10 s, see https://vanheusden.com/emulation/PDP-11/benchmark/), Luckfox Pico Plus at 1.1 GHz:

| build                         | without MMU      | with MMU         |
|-------------------------------|------------------|------------------|
| plain (-O2)                   | 0x11dd8 (151 %)  | 0x08299 (139 %)  |
| TURBO, -O3                    | 0x13829 (165 %)  | 0x093c8 (157 %)  |
| TURBO, -O3, with this branch  | 0x1b80a (232 %)  | 0x0bf65 (203 %)  |

Percentages are relative to the PDP-11/70 on that page.

Profiling: the board's kernel has no perf, so `prof/sampler.c` interrupts the busiest thread (the emulated CPU)
every 500 us and records the PC. Run the `KEK_PROF=1` build, `echo reset > $KEK_PROF_OUT.ctl` to start and
`echo dump > $KEK_PROF_OUT.ctl` to write `$KEK_PROF_OUT` (default `/tmp/kek-prof.bin`), then on the PC:

    python3 prof/report.py build-turbo-O3-prof/kek kek-prof.bin work/<toolchain>/bin
