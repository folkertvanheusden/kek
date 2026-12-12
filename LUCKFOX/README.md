Luckfox Pico
============

![Luckfox Pico Plus](images/luckfox-pico-plus.png)

Runs the Linux build of kek on a Luckfox Pico (Plus, Mini, Pro, Max: Rockchip RV1103/RV1106, Cortex-A7).
The binary is cross-compiled fully static against musl, so it runs on both the stock Buildroot image (uClibc)
and the Ubuntu image, with nothing to install on the board.

Build (on an x86-64 Linux PC, needs curl, make, cmake, pkg-config):

    cd LUCKFOX
    KEK_TURBO=1 KEK_OPT=-O3 ./build.sh

The first run downloads a Bootlin armv7 musl toolchain and builds static ncurses (wide) and jansson in
`LUCKFOX/work/`. The result is `LUCKFOX/out/kek-turbo-O3`, the fastest build (without the switches: `out/kek`, see
Build variants).

Copy it to the board (to `/userdata/kek`, as `kek`), over adb or over the network:

    KEK_BIN=out/kek-turbo-O3 ./deploy.sh
    KEK_BIN=out/kek-turbo-O3 LUCKFOX_HOST=<board ip> ./deploy.sh

adb needs a udev rule for the Rockchip USB id on the PC once:

    echo 'SUBSYSTEM=="usb", ATTR{idVendor}=="2207", MODE="0666", GROUP="plugdev"' | sudo tee /etc/udev/rules.d/51-rockchip.rules
    sudo udevadm control --reload && sudo udevadm trigger

Extra files given on the command line (e.g. a disk image) are copied along.

To make a complete SD card image from source instead (Luckfox SDK kernel + Buildroot, built in a container,
kek starting at boot with pdp11_os), see [sdcard/README.md](sdcard/README.md).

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

With the board on Ethernet (it gets its address by DHCP; ssh root@<board>), the console port and the DZ-11 ports can be
reached directly: `telnet <board> 2323`, and disks can come from an NBD server on the LAN (`-N host:port`).

The DZ-11 terminals are on TCP ports 1100 and up (`telnet <board> 1100`). The Pico Plus has 64 MB RAM,
plenty for a 4 MB PDP-11/70.

Files:
* `toolchain-luckfox.cmake`: CMake toolchain file (Cortex-A7, NEON/VFPv4, hard float, static).
* `build.sh`: fetches the toolchain, builds the libraries and kek.
* `deploy.sh`: copies kek to the board (`KEK_BIN` picks the build).
* `pgo-train.sh`: profile-guided build (trains on the board, see Build variants).

Network
-------

The PDP-11 gets a DEUNA whose DEC traffic (DECnet, MOP, LAT) is tunneled over VXLAN to a cppdecnet node or a Linux
bridge, while everything else (IP, ARP) goes straight onto the board's wired network with the PDP-11's own MAC
address, the same split as on the ESP32 (which uses its Wi-Fi for IP). The DEUNA is set up with a debugger
command, so kek starts with `-d` and a command file, `/userdata/kek/net.cmds`:

    deuna vxlan,<VXLAN server>,4789,1,eth0
    go

and

    cd /userdata/kek
    setsid nohup ./kek -S 512 -c 2323 -r pdp11os.rl02 -R rl02 -b rl02 -d -f net.cmds > kek.out 2>&1 < /dev/null &

The fields are the VXLAN server, its UDP port, the VNI (the same on both sides) and the interface for the non-DEC
traffic; without the last one everything goes into the tunnel. The board's address must be in the VXLAN server's
`--allow` list (cppdecnet: `circuit ... Ethernet vxlan:4789:1 --allow ...`). Running under the debugger costs
nothing: `go` runs at full speed (see Performance), and Ctrl+E on the console gives the debugger prompt (`go`
continues).

In pdp11_os (as root): `modload /lib/xu.mod && dnetd && netd`, then `ifconfig eth0 dhcp`, and `telnetd`/`httpd` as
wanted. With `AUTO` in `/etc/decnet`, dnetd gets its DECnet address from the cppdecnet node (MOP AUTOCONFIG); with a
fixed address it only uses routers in its own area. The PDP-11 is then reachable over IP from the LAN and from the
board itself, and over DECnet through the tunnel.

This uses a raw packet socket on eth0 in promiscuous mode, because the board's kernel has no TUN/TAP (for `-I linux`),
veth, bridge or macvlan; kek runs as root on the board. The board itself reaches the PDP-11 too, which a packet socket
alone does not give (frames sent on it never reach the host's own IP stack, and the switch does not send them back):

* board -> PDP-11: the board's own frames leave through eth0, where the socket sees them as outgoing; those addressed
  to the PDP-11 are passed on. Their TCP/UDP checksums are computed first: with checksum offload the NIC fills them in
  later, and the copy on the socket still has only the pseudo-header sum (ping worked, TCP did not).
* PDP-11 -> board: IPv4 frames for the board's MAC address are sent on the loopback interface, which the kernel
  receives as incoming traffic (the destination MAC is set to loopback's 00:00:00:00:00:00, else it is taken for
  another host's frame). The reverse-path filter must not be strict: the Ubuntu default (2, loose) is fine.
* ARP: loopback does not do ARP. kek answers the PDP-11's ARP requests for the board's address itself and puts the
  PDP-11's IP and MAC address in the board's neighbour table over netlink (as `ip neigh replace` would). The entry
  ages out normally; the board's next ARP request reaches the PDP-11 and the entry is set again.

Build variants
--------------

`build.sh` takes optional switches; each variant builds in its own directory and ends up as `out/kek<suffix>`:

    KEK_TURBO=1 KEK_OPT=-O3 ./build.sh     # out/kek-turbo-O3, fastest
    KEK_PROF=1 ./build.sh                  # adds the sampling profiler
    KEK_TURBO=1 KEK_OPT=-O3 ./pgo-train.sh bench-50hz.rl02 pdp11os.rl02
                                           # profile-guided: out/kek-turbo-O3-pgouse

`KEK_TURBO=1` compiles out all logging (`-l`/`-L` then do nothing).

Profile-guided build: `pgo-train.sh` builds an instrumented kek (`KEK_PGO=gen`), runs it on the board (adb, or ssh
with `LUCKFOX_HOST`) for benchmark test 1 and 2 from the first image and a 60 s boot of every further image (booted
from a copy), pulls the counters to `pgo-data/` and builds with them (`KEK_PGO=use`). The image names are files in
`/userdata/kek` on the board. With an existing `pgo-data/`, `KEK_PGO=use ./build.sh` rebuilds without training; after
source changes, train again: functions whose code changed lose their profile (`-Wno-coverage-mismatch` makes GCC
optimise them without it instead of failing). Since the register, branch and RAM-limit changes below, PGO no
longer pays (+1 % without MMU, -4 % with MMU), so the plain TURBO -O3 build is the one to use; the PGO tooling stays
for later experiments.

Profiling: the board's kernel has no perf, so `prof/sampler.c` interrupts the busiest thread (the emulated CPU)
every 500 us and records the PC. Run the `KEK_PROF=1` build, `echo reset > $KEK_PROF_OUT.ctl` to start and
`echo dump > $KEK_PROF_OUT.ctl` to write `$KEK_PROF_OUT` (default `/tmp/kek-prof.bin`), then on the PC:

    python3 prof/report.py build-turbo-O3-prof/kek kek-prof.bin work/<toolchain>/bin


Changes and why
===============

The port
--------

* **Fully static binary against musl** (Bootlin armv7-eabihf musl toolchain). Luckfox ships two images: Buildroot with
  uClibc and Ubuntu 22.04 with glibc, and neither has a package manager set up for ncurses/jansson development. A static
  musl binary runs on both and needs nothing on the board. The toolchain is a download, so building needs no root.
* **ncurses built with `-std=gnu17`.** GCC 15 compiles C as C23 by default, where `bool` is a keyword. The configure
  script of ncurses 6.5 then concludes that C has its own `bool` and writes a `curses.h` that defines `bool` as
  `unsigned char` for C++ as well, which breaks every C++20 header. With gnu17 configure takes the normal path.
* **Wide-character ncurses, with `ncurses.pc`/`panel.pc` aliases.** The sources include `<ncursesw/ncurses.h>`, but
  CMakeLists.txt asks pkg-config for `ncurses` and `panel`.
* **`-L<sysroot>/lib` in the linker flags.** CMakeLists.txt links `${PANEL_LIBRARIES}` etc., which are bare library
  names without a path.
* **`-Wno-psabi`.** Only silences GCC's notes about an ABI change in GCC 7.1, which do not matter for a static binary.
* **`-S 512` in all examples.** The Linux build defaults to 248 KB of PDP-11 memory; pdp11_os then hangs right after
  "root:" (36 KB free). The ESP32 builds use 4 MB.
* **Console over `-c <port>` and `adb forward`.** When the board is only connected by USB (eth0 unplugged, no WiFi
  on the Pico Plus). kek run in an interactive `adb shell` showed no output, and the RNDIS address did not answer on the
  test PC, so the TCP console tunnelled through adb is the dependable way in.
* **Stop kek with `kill -9` before starting a new one.** A SIGTERM'd kek sometimes stays alive and keeps the console
  port, and a new kek then cannot listen on it.

The profiler (prof/)
--------------------

* **Own sampler instead of perf**: the Luckfox kernel is built without perf events.
* **It interrupts only the busiest thread (tgkill), from a helper thread.** A process-wide timer signal (setitimer,
  timer_create) lands on any thread, including the console and TCP threads, interrupts their poll()/accept() and the
  console stopped working. The emulated CPU thread makes no blocking calls, so signalling only it is harmless.
* **Controlled with a file (`$KEK_PROF_OUT.ctl`), not with a signal**, for the same reason; sampling only starts at
  "reset", as during start-up the main thread is busiest and does blocking calls.
* **A 2 kHz hrtimer (clock_nanosleep) instead of ITIMER_PROF**: the latter ticks at the kernel HZ (100 Hz), too few
  samples for a 10 s benchmark.
* **build.sh relinks every `KEK_PROF=1` build**: the sampler object is passed as a linker flag, which CMake does not see
  as a dependency, so a changed sampler was otherwise not linked in.

Performance
-----------

Measured with the benchmark from https://vanheusden.com/emulation/PDP-11/benchmark/ (loop count in 10 seconds,
higher is better; % is relative to the real PDP-11/70 listed there), on a Luckfox Pico Plus (one Cortex-A7 at
1.1 GHz). Test 1 is "without MMU", test 2 "with MMU", both run directly (`-b rl02`, no `-d`). Each row includes the
ones above it, except that the rows after the PGO one are built without PGO (it stopped paying, see Build variants).

| step                                                     | without MMU     | with MMU        |
|----------------------------------------------------------|-----------------|-----------------|
| upstream build flags (-O2, logging in)                   | 0x11dd8 (151 %) | 0x08299 (139 %) |
| TURBO (logging compiled out), -O3                        | 0x13829 (165 %) | 0x093c8 (157 %) |
| relaxed load of the stop event                           | 0x143bb (171 %) | 0x098e8 (162 %) |
| inline MMU-off translation                               | 0x161d7 (187 %) | 0x09ec2 (169 %) |
| inline read_word/write_word, MMR3 only for D-space       | 0x16b80 (192 %) | 0x0a226 (172 %) |
| console terminal first in read_IO, inline RAM read/write | 0x186b0 (206 %) | 0x0acff (184 %) |
| cpu::run_until() instead of step() per instruction       | 0x1b80a (232 %) | 0x0bf65 (203 %) |
| register-mode operands inline in getGAM()/putGAM()       | 0x1b9ff (233 %) | 0x0c1d3 (206 %) |
| MOV decoded directly in the run loop                     | 0x233b5 (298 %) | 0x0ed3a (252 %) |
| Thumb-2 instruction set (-mthumb)                        | 0x25411 (315 %) | 0x0ff99 (271 %) |
| profile-guided optimisation (pgo-train.sh)               | 0x2a887 (359 %) | 0x10fd3 (289 %) |
| register pointer table (no PGO from here on)             | 0x280d0 (338 %) | 0x11089 (289 %) |
| branches by table, group 0 straight to its decoder       | 0x2b29c (365 %) | 0x12131 (307 %) |
| mmu::add_to_MMR1() inline                                | 0x2cab8 (377 %) | 0x12923 (316 %) |
| one precomputed RAM limit in the bus fast path           | 0x2f788 (401 %) | 0x138a4 (332 %) |

Started with `-d` (debugger, `go`), the same build ran at 0x257f6 / 0x0fc34 (317 % / 268 %) until `go` also used
run_until(); now it matches the direct run.

How: the profiler above, run on the board during both tests (~64000 samples each), then the hottest functions and
source lines examined and, where needed, the disassembly. Each change was measured on its own; run-to-run noise was
about 0.5 %. The source changes are generic C++ and apply to every target (the ESP32 compiles the same cpu.cpp,
bus.h and mmu.h), but the numbers are from the Luckfox only; on the ESP32 they are not measured yet. There, note
that run_until() adds a second copy of the instruction loop (next to step()'s) to the limited IRAM.

What was changed, and why, in order of effect (the register, branch, MMR1 and RAM-limit changes are measured
against the Thumb-2 build without PGO, 0x2573a / 0x100d4 in the same session):

* **The debugger's `go` uses run_until() too (+26 % / +24 % when started with `-d`).** *Why:* run_until() was only
  used by main.cpp's direct run; with `-d` (as in the network setup, `-d -f net.cmds`) emulation_do() still called
  step() per instruction, 153600 / 64600 against 194400 / 80000 direct. The ESP32 always runs through the debugger,
  so there it never had run_until() at all. *What:* emulation_do()'s plain loop (no breakpoints, tracing, single step
  or PC monitor; or turbo) calls c->run_until(stop_event); the slow loop with those checks is unchanged. Ctrl+E,
  debugger commands and `go` work as before; `-d` runs are now as fast as direct ones.
* **Branches by table, group 0 straight to its decoder (+7.8 % / +6.1 %).** *Why:* the benchmark's inner loop is
  MOV, DEC, BNE, sixteen times per pass. MOV was already decoded in the run loop, but BNE went through
  double_operand_instructions() and then single_operand_instructions() (which both reject it, after paying for their
  big prologues) before conditional_branch_instructions() took it; DEC went through double_operand_instructions()
  only to be passed on. *What:* step_instruction() recognises the conditional branches (000400-003777,
  100000-103777) and decides them with a table: 16 entries, one per branch, each a 16-bit mask over the N Z V C bits,
  so taking a branch is one load, a shift and a test, and the run loop hardly grows (inlining whole decoders made it
  slower, see below). Group 0 (single-operand and the misc/condition-code instructions) goes straight to
  single_operand_instructions(). The table is built at start-up from the same conditions as
  conditional_branch_instructions_evaluate(), which the debugger and disassembler keep using.
* **Register pointer table (+6.4 % / +6.3 %).** *Why:* every register access (get_register(), set_register(),
  add_register(), all over the decoders and getGAM()) branched on the register number and then read the PSW: bit 11
  for the register set of R0-R5, bits 14-15 for which stack pointer is R6. *What:* `reg_ptr[8]` points at the current
  R0-R7 and the accessors are one load. update_reg_ptrs() runs on every change of those PSW bits: reset, setPSW(),
  setBitPSW() for bits 11-15, the trap entry (which clears the mode bits directly), lowlevel_psw_set() and
  deserialisation; nothing else writes the PSW.
* **One precomputed RAM limit (+6.3 % / +5.2 %).** *Why:* the inline RAM test in bus::read()/write() compared the
  physical address against the I/O base (from the MMU) and against the memory size (from the memory object): two
  pointer chains and two compares on every access. *What:* mmu::update_io_base(), which already runs whenever the I/O
  base can change (MMR0/MMR3 writes, reset, a new memory object via mmu::begin()), also stores
  min(io_base, memory size); the fast path compares against that alone. The gain is larger than one compare: the
  smaller fast path also changed what GCC inlines around it.
* **mmu::add_to_MMR1() inline (+3.5 % / +2.7 %).** It records every auto-increment/decrement for MMR1 and was a call
  for each (Rn)+, -(Rn), @(Rn)+ and @-(Rn) operand; it is now inline in mmu.h.
* **Profile-guided optimisation (+14 % / +6 % over the Thumb-2 build at the time; no longer pays since the register,
  branch and RAM-limit changes, see Build variants).** *Why:* the profile shows the time spread
  over a few large functions (the run loop, getGAM_memory(), the operand decoders) full of branches whose likely
  direction GCC cannot know: which addressing mode, which opcode group, RAM or I/O page. Hand-tuning that (inlining
  more) made things slower (see "Tried and dropped"). With a profile, GCC lays out the common path as straight-line
  code, moves rare paths out of the way, and inlines and unrolls only where the counts say it pays. *What:* no source
  changes. `KEK_PGO=gen` builds with `-fprofile-generate`, plus prof/pgo_dump.c: kek is normally killed rather than
  exiting, so a helper thread writes the counters (`__gcov_dump()`) when a control file appears. `KEK_PGO=use`
  builds with `-fprofile-use -fprofile-partial-training` (code that never ran in training is still optimised
  normally, not for size). `-fprofile-prefix-path` takes the build directory out of the profile file names, so the
  gen and use builds can live in different directories. pgo-train.sh does the whole round trip. Trained on the
  benchmark and a pdp11_os boot, it also helps what it was not trained on: the UNIX V7 session below takes 11.4 s
  instead of 12.7 s.
* **Thumb-2 (+6 % / +8 %).** *Why:* the Cortex-A7 has a 32 KB instruction cache and a weak front end; the hot code
  (run loop, decoders, memory paths) is large after all the inlining. Thumb-2 encodes most instructions in 16 bits:
  the binary shrinks by 12 % (1.76 MB against 2.00 MB) and more of the hot path stays in cache, with the same
  instructions available. *What:* `-mthumb` in the toolchain file's CPU flags, so all kek objects are Thumb-2 (the
  libraries stay ARM; calls between the two are handled by the linker).
* **MOV decoded directly in the run loop (+28 % / +23 %).** *Why:* after run_until(), the largest single cost was
  the entry of double_operand_instructions() (6 % on its first line): a big function with a big switch, so every call
  saves many registers and sets up a large frame, and every two-operand instruction pays that. MOV is the most
  frequent PDP-11 instruction (and frequent in the benchmark loop). *What:* the MOV/MOVB case moved into instr_mov()
  (always_inline); step_instruction() calls it straight away for opcodes x1xxxx, double_operand_instructions() calls
  it for the same case, so there is one copy of the semantics. With it, double_operand_instructions() went from 17.5 %
  to 10.7 % of the time. Measured in alternating runs (spread < 0.5 %); the UNIX V7 session output is identical and
  pdp11_os boots.
* **cpu::run_until() (+13 % / +11 %).** *Why:* the emulation thread called cpu::step() once per instruction, and
  step() contains a try block, so every call pushed and popped all callee-saved registers and set up a frame: the
  profile showed ~8 % of all time on step()'s first and last line, more than most instructions take. *What:* step() is
  split into step_interrupts() and step_instruction() (both always_inline); run_until() runs them in a loop inside one
  try. A trap leaves the try, is handled exactly as in step(), and the loop goes back in. step() itself is unchanged and
  still used for single-stepping, the debugger's slow loop (breakpoints, tracing) and the tests; the debugger's
  plain `go` uses run_until() as well (see above). One difference: an exception from the interrupt check is caught instead of
  ending the emulation thread.
* **Inline MMU-off translation (+9 % / +4 %).** *Why:* mmu::calculate_physical_address() was an out-of-line call for
  every memory access, even with relocation off, where the answer is simply the virtual address: ~10 % of the time in
  test 1. *What:* the off case (physical = virtual, page index = a >> 13) is inline in mmu.h; the translation moved to
  calculate_physical_address_mapped().
* **Inline RAM fast path in bus::read()/bus::write() (+6 %, together with the next item).** *Why:* both were out of
  line, and their entry and exit alone (bus.cpp lines 591 and 624 in the profile) took ~14 % of the time. *What:* the
  common case, an aligned access to RAM, is inline in bus.h; I/O page, beyond-RAM and odd addresses go to
  read_slow()/write_slow(), which get the already translated address, so the MMU checks (which can trap) run only once.
  read_word()/write_word() are inline too, and MMR3 is read only when D-space is asked for.
* **Console terminal first in bus::read_IO().** *Why:* a temporary counter showed that all I/O-page reads in the
  benchmark are to 0177560, the console receiver status: the program polls for a key on every loop pass, and that read
  walked ~30 address comparisons before reaching the terminal. *What:* the terminal is checked right after the
  odd-address trap; nothing else in read_IO() covers 0177560-0177567.
* **Relaxed load of the stop event (+3.6 %).** *Why:* `while(event == EVENT_NONE) c->step();` reads a std::atomic with
  the default seq_cst order, which GCC emits as `dmb ish; ldr; dmb ish` on ARMv7: two full memory barriers per emulated
  instruction (seen in the disassembly). *What:* a relaxed load (load_relaxed_p()); the loop only has to notice a stop
  request eventually. It now lives in run_until().
* **TURBO and -O3 (+9 % / +13 %).** *Why:* every DOLOG() call still tests the log mask at run time, and -O2 is the
  RelWithDebInfo default. *What:* build switches only (`KEK_TURBO=1 KEK_OPT=-O3`); TURBO means no -l/-L logging.
* **Register-mode operands inline (+1 %).** getGAM()/putGAM() handle mode 0 (Rn) inline and call
  getGAM_memory()/putGAM_memory() for the memory modes. Small on its own, but it is what keeps the inlined MOV path
  free of calls for register operands.
* **Lock-free my_threadsafe_queue::is_empty().** *Why:* the profile showed poll_char() taking the queue mutex on every
  read of the console receiver status. *What:* an atomic copy of the queue size, written under the lock. No measurable
  effect in the benchmark (that polling turned out to be cheap); kept because it costs nothing.

Tried and dropped:

* **Polling the DZ11/DC11 lines every 100 ms instead of 10 ms when none is connected.** It was consistently ~4 %
  *slower* in alternating runs, presumably the cpufreq governor (`ondemand`) or the scheduler reacting to fewer
  wake-ups; not investigated further.
* **CMP and ADD/SUB decoded directly as well**, like MOV: 0x1ea94 / 0x0cfee, i.e. 13 % *slower* than MOV alone.
  Each one made the run loop body bigger; on this core the extra code (most likely register spills in the loop and
  instruction cache pressure) costs more than the saved function entries. Only MOV pays off.
* **The whole of double_operand_instructions() always_inline in the run loop**: 0x217af / 0x0e320, 5 % slower than
  MOV alone, for the same reason.
* **Branches decoded directly, first attempt** (before MOV was decoded in the run loop, with a switch): no
  measurable effect then. The table version above, once MOV and the register table had removed other costs, gave
  +7.8 %.
* **bus::read()/write() forced inline (always_inline)**: 8 % slower; GCC had left them out of line in getGAM_memory()
  for good reason (code size).
* **PDR accessed/written bits only stored when not yet set** (a load and test instead of a read-modify-write per
  access): 5 % slower, presumably the extra branch on every access.
* **NEON.** The emulator executes one dependent PDP-11 instruction at a time; there is no data parallelism to use.
  The compiler is already allowed to use NEON where it can (`-mfpu=neon-vfpv4`).

Checked: pdp11_os boots to login; a UNIX V7 session from work/werkend-mu (boot, `ls -l /bin | wc`, `tr`, compiling
and running a small C program, `sum /unix`) gives the same output with and without the run_until()/inline changes,
and with the Thumb-2 and profile-guided builds. After the register/branch/RAM-limit changes: the same V7 output
(10.6 s), and the newest pdp11_os image boots, logs in and runs its own test programs `stress` ("all passed") and
`cctest` (143 lines, identical to the previous build's), 7 % faster.

Where the time goes now (test 1, before the last two changes): the run loop with the inlined MOV, branches and
memory paths ~55 %, getGAM_memory() (memory addressing modes) ~17 %, bus::read() ~10 %,
single_operand_instructions() ~6 %, double_operand_instructions() ~3 %; with the MMU on, the translation
(calculate_physical_address_mapped()) adds ~12 %. What is left is spread thinly over many lines. As the CMP/ADD and
forced-inline experiments show, inlining more is not the way on a Cortex-A7; the wins came from removing work
(branches, PSW tests, pointer chains) from paths that run on every instruction or every access.
