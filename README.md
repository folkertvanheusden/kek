KEK
---

Kek is a DEC PDP-11 (11/70) emulator capable of running e.g. UNIX-v7, BSD 2.11 and now RSX-11M-PLUS.

You need to retrieve the git repository with the --recursive switch for the git command:

    git clone --recursive https://github.com/folkertvanheusden/kek

To build for e.g. linux:

    mkdir build
    cd build
    cmake ..
    make

    Required:
    * libncursesw5-dev, cmake, build-essential, pkg-config, libjansson-dev
    Optional:
    * libsdl3-dev, libsdl3-ttf-dev

To build for e.g. windows, use msys2 with only "ucrt" packages:

    mkdir build-win32
    cd build-win32
    cmake -DCMAKE_TOOLCHAIN_FILE=../msys2.cmake ..
    ninja kek-win32

Windows users are advised to run only the imgui output version (-u imgui) as the command.com-terminal versions (-u ncurses for example) is unbearable slow.

To run an RK05 disk image:

    ./kek -r filename.rk -R rk05 -b rk05

Replace rk05 by rl02 or rp06 for variations.

To run a tape image:

    ./kek -T filename.bin -b tm11


When you run UNIX 7, you can (if your system has enough RAM - use a micrcontroller with 2 MB PSRAM or more) run multi-user via the DZ-11 emulation.
Note that UNIX 7 starts in single user mode first; press ctrl+d to switch to multi user (recognizable by the login-prompt).
Also make sure to configure networking ('startnet') to be able to connect (using telnet) to the DC-11 ports (TCP port 1101 upto and including 1104).

If using windows, run Kek with -c x where x is some portnumber. You can then telnet to that port to control the emulator/emulated system.


Teensy4.1
---------

    cd TEENSY4_1
    pio run -t upload

That's it!


ESP32
-----
Preferably an ESP32-S3.
The ESP32 version needs platformio to be build.

    cd ESP32
    pio run -t upload
    pio run -t uploadfs

That should build & upload it to a connected ESP32.

Wiring of SDCARD (or use disk-images exported via NBD over wifi using nbdkit (because of older NBD protocol implementation)):
* MISO: 19
* MOSI: 23
* SCK : 18
* SS  : 5
* and of course connect VCC/GND of the SD-card

Heart beat LED:
* pin 25

Wiring of the MAX232 connection:
* TX  : 17
* RX  : 16
Note that you need to use different pins for the MAX232 connection when you want to use the PSRAM of the ESP32.

If possible, use a waveshare-esp32-s3-eth: that device can do Ethernet for the emulated system over its Ethernet port.


Booting on the ESP32
--------------------

Open the serial console at 115200 baud:

    minicom -D /dev/ttyACM0 -b 115200

Set up WiFi once. At `Enter SSID[|PSK]:` type e.g. `mynetwork|mypassword`:

    cfgnet

After a reset the settings are remembered, so only this is needed:

    startnet

Serve the disk image from a PC with nbdkit (`-o` is needed). Use a copy, the emulator writes to it:

    nbdkit -f -o -p 10809 file disk.img

The NBD server can also run on another machine, for example as a systemd service; give `cfgdisk` the address
of that machine. Stop the server before replacing the image.

Then at the emulator prompt type `cfgdisk` and answer:

1. disk type: `1` RK05, `2` RL02 or `3` RP06
2. `1` to add a cartridge
3. `2` for a network disk, then the IP address of the NBD server and port `10809`
   (or `1` for an image on the SD card, then its filename)
4. `2` to load the bootloader
5. `9` to exit the menu

Start the PDP-11 with:

    go

Ctrl+E stops the emulation and returns to the prompt. Shut down the PDP-11 OS (or at least `sync`) before resetting the board.

The disk setup is saved when the menu is left with `9`. At the next power-up the board starts WiFi, opens the disks, loads
the bootloader and, after a countdown that any key stops, boots by itself. `autoboot 10` changes the countdown,
`autoboot off` leaves it at the prompt. Use `loaddisk` to try again (e.g. when the NBD server was not running) and
`forgetdisk` to remove the disks, both the loaded ones and the saved setup.

### Ethernet (XU)

The PDP-11 gets a DEUNA/DELUA, with its frames tunneled over VXLAN to a Linux box. On that box, with `br0` being a bridge
that contains the wired network interface:

    sudo ip link add vxlan0 type vxlan id 1 remote <ip of the ESP32> dstport 4789
    sudo ip link set vxlan0 master br0 up

At the emulator prompt, before `go`:

    deuna vxlan,<ip of the Linux box>,4789,1

The last number is the VXLAN id, it must be the same on both sides.

This is saved as well and restored at power-up. `loadeth` does that by hand, `deuna off` removes the card and forgets it.

### Ethernet with DECnet over Multinet

No extra Linux box is needed for IP in this mode:

    deuna multinet,<ip of a DECnet router with a Multinet server>,<port>

IP and ARP go straight onto the WiFi of the board; the PDP-11 shares the MAC address of the board but has its own IP
address (DHCP works). DECnet goes over a Multinet (TCP) connection to the router, e.g. a cppdecnet with
`circuit mul Multinet :7200:server`. The PDP-11 must be a DECnet endnode. The board itself and the PDP-11 cannot reach
each other.


Raspberry PI PICO2W
-------------------
Wiring of SDCARD:
* MISO: 16
* MOSI: 19
* SCK : 18
* SS  : 17
* and of course connect VCC/GND of the SD-card

The PICO2W version needs platformio to be build.

    cd PICO2W
    pio run

Then copy PICO2W/.pio/build/BUILD\_FOR\_PICO2W/firmware.uf2 to the PICO.


Luckfox Pico
------------
Runs the Linux build on a Luckfox Pico (Plus, Mini, Pro, Max; Rockchip RV1103/RV1106, Cortex-A7), cross-compiled as a
static binary from an x86-64 PC:

    cd LUCKFOX
    KEK_TURBO=1 KEK_OPT=-O3 ./build.sh
    KEK_BIN=out/kek-turbo-O3 ./deploy.sh

See LUCKFOX/README.md for running it, networking (DECnet over VXLAN, IP on the board's Ethernet) and the profiler.


Changelog
---------

Changes in this fork, on top of upstream commit 11aa556.

2026-12-12

* Performance: the result of the MMU translation and its checks is remembered per 8 kB page, for instruction
  fetches, data reads and data writes, until something changes the mapping. ESP32-S3 (240 MHz), benchmark /
  benchmark -m: 105 % / 102 % of a real PDP-11/70. The PlatformIO environment esp32s3_devkit_n16r8 now has logging
  and tracing compiled out (TURBO); use esp32s3_devkit_n16r8_logging to have them (92 % / 90 %).
* The debugger's `benchmark` command runs the same loop as `go` (cpu::run_until()), so it shows the real speed.
  ESP32-S3 (240 MHz), benchmark / benchmark -m: 44 % / 42 % of a real PDP-11/70 before the performance work,
  74 % / 62 % now.
* Luckfox SD card image: LUCKFOX/sdcard/mk-sdcard.sh builds a complete Pico Plus image from source (Luckfox SDK:
  u-boot, kernel with TUN/TAP, veth, bridge, VXLAN and perf added, Buildroot) in a docker/podman container; the board
  boots straight into kek running pdp11_os with the console on TCP 2323 and, with VXLAN_HOST set, the DEUNA on VXLAN + eth0.

2026-12-11

* New target: Luckfox Pico (LUCKFOX/), static musl cross build, deploy script, sampling profiler, optional
  profile-guided build.
* Performance: 2.7 / 2.4 times as fast on the Luckfox benchmark (401 % / 332 % of a real PDP-11/70 without/with MMU),
  see Performance below; the debugger's `go` now runs as fast as a direct run.
* Linux networking: `deuna vxlan,host,port,id,eth0` (also `-I vxlan,...,eth0`) sends DEC traffic through the VXLAN
  tunnel and IP/ARP straight onto a wired interface, as the ESP32 does with Wi-Fi; the host itself can reach the
  emulated machine too, without TUN/TAP.
* TCP console/DZ-11 server: a new client taking over no longer risks dropping itself (the old session's failed
  read could close the new socket), poll() errors no longer end the session, and a client that disappears cannot
  raise SIGPIPE (MSG_NOSIGNAL; SIGPIPE ignored on POSIX).
* Telnet console/DZ-11 sessions: the client's option negotiation is no longer passed to the PDP-11 as input (it
  showed up as "}|-" and "not found" errors in the shell), Enter's CR NUL / CR LF becomes one CR, and the wrong
  IAC IP sent on connect (displayed as "%") is now IAC DONT.

2026-12-10

* ESP32: new target `esp32s3_devkit_n16r8` for a plain ESP32-S3 DevKitC N16R8 (16 MB flash, 8 MB PSRAM, RGB LED on GPIO 48).
  Build and upload with `cd ESP32 && pio run -e esp32s3_devkit_n16r8 -t upload`.
  SD card: CS 10, MOSI 11, SCK 12, MISO 13. Serial port on the DZ-11: TX 17, RX 18.
* 11/70 Unibus map implemented for RL02 and RK05.
* Console: setting the transmit interrupt enable now interrupts at once, and no parity bit is added to input.
* DZ-11: master clear no longer interrupts, so vector autodetection finds the right vector.
* RP06/RH70: added the drive type and CS3 registers, look ahead is read only, attention summary is write 1 to clear,
  CS1 keeps the function code, bus and disk address advance after a transfer, missing drives are reported as such.
* MMU: MMR3 bit 3 reads as zero, as on a real 11/70.
* New DEUNA/DELUA (XU) Ethernet emulation, `deuna` command. It behaves as a DELUA and uses the same transports as `deqna`.
* `cfgdisk` saves the disk setup, which is restored at power-up on the ESP32. New commands `loaddisk` and `forgetdisk`, the latter also unloads the disks.
* The `deuna`/`deqna` setting is saved and restored the same way, see `loadeth` and `deuna off`.
* NBD: no more crash (double free) when the server cannot be reached.
* NBD: 1 MB read-ahead cache per disk on ESP32 boards with PSRAM. Writes go straight to the server. The image must not be
  changed by something else while it is in use; after a restart of the server the cache is empty.
* KW11-L: clock ticks are no longer lost while the CPU is busy (e.g. a disk transfer over NBD), they are handed over
  afterwards, up to 2 seconds worth. The OS clock, and timers like the DECnet hello, no longer run slow.
* VXLAN: full size Ethernet frames are no longer cut off.
* Faster emulation, on the ESP32-S3 about twice the speed under pdp11_os: the MMU access table is no longer copied for
  every memory access, the interrupt check is cheaper, `go` uses the plain run loop unless tracing or breakpoints are
  wanted, and the hot code runs from internal RAM.
* A further third faster on the ESP32-S3 DevKitC: switch statements may use jump tables again, no stack protector and
  assertions, and cheaper MMU checks.
* Logging is a build switch: the target `esp32s3_devkit_n16r8_nolog` leaves it all out, for about 14% more speed but no
  `log` or trace output. Build with `cd ESP32 && pio run -e esp32s3_devkit_n16r8_nolog -t upload`.
* FP11 floating point unit of the 11/70, on all targets. It is done in software (`fp11.cpp`, following SimH). Random
  instructions give the same results as SimH, and pdp11_os BASIC runs with it in the Linux build and on the ESP32-S3.
* New `multinet` network mode: IP straight over the WiFi of the board, DECnet over a Multinet link to a router.
* ESP32: boots the saved setup after a countdown, see `autoboot`.
* ESP32: WiFi power saving is off. Ping to the board went from about 130 ms to 4 ms; boot and disk speed did not change.
* ESP32-S3 DevKitC: the on-board RGB LED shows disk activity, dim for reads and bright for writes. The colour tells the
  drive: RL0 green, RL1 blue, RL2 yellow, RL3 magenta, RK0 cyan, RK1 orange, RK2 purple, RK3 white, RP0 red.

Tested: pdp11_os (RL02 and RP06) and RSX-11M-PLUS V4.6 (RP06) boot in the Linux build. pdp11_os from RL02 over NBD has also booted on the ESP32-S3.
The DEUNA works with ping from pdp11_os, both in the Linux build and on the ESP32-S3; RSX brings its DECnet line up in the
Linux build. RSX also boots from RP06 over NBD on the ESP32-S3 and takes commands; its network has not been tried there.

The `multinet` mode has been tested on the ESP32-S3 with pdp11_os against cppdecnet: DHCP, ping (full size frames too),
telnet, DECnet loop and an X program over DECnet.

Known limitation: on the ESP32 over VXLAN, received frames larger than 1464 bytes are lost. They arrive as IP fragments
and the prebuilt Arduino network stack does not reassemble those (CONFIG_LWIP_IP4_REASSEMBLY is off).


Performance
-----------

Profiled on a Luckfox Pico Plus (Cortex-A7). Against the upstream build flags, the benchmark went from 151 % to
401 % of a real PDP-11/70 without MMU and from 139 % to 332 % with MMU (2.7 / 2.4 times as fast), with the source
changes below, TURBO -O3 and the Luckfox build's Thumb-2. The source changes are generic and apply to all targets:

* cpu::run_until(): the run loop no longer calls step() (with its try block) for every instruction, both in the
  direct run and in the debugger's `go` (which is how the ESP32 always runs).
* MOV, the most frequent instruction, is decoded directly in the run loop instead of in double_operand_instructions().
* Conditional branches are decided in the run loop with a table (a mask over N Z V C per branch); single-operand
  instructions go straight to their decoder.
* Registers are accessed through a table of pointers to the current R0-R7, updated when the PSW changes mode or
  register set, instead of testing the PSW on every access.
* The inline RAM test compares against one precomputed limit (lower of I/O base and memory size); MMR1 bookkeeping
  for auto-increment/decrement is inline.
* The MMU-off address translation and aligned RAM reads/writes are inline; the rare cases stay out of line.
* bus::read_IO() checks the console terminal first, as software polls its status register constantly.
* The stop event is read with a relaxed load: the default one put two memory barriers around every instruction on ARM.
* The console input queue answers is_empty() without taking its mutex.

What was changed, why, the measurements per step and what was tried and dropped: see LUCKFOX/README.md.


more info
---------

For more info: https://vanheusden.com/emulation/PDP-11/kek/


thanks
------

Thanks a lot to Neil Webber for his help and for his python PDP emulator (which allowed me to compare disassembly of runs).
Neil's emulator can be found at https://github.com/outofmbufs/python-pdp11-emulator


## Star History

[![Star History Chart](https://api.star-history.com/chart?repos=folkertvanheusden/kek&type=date&legend=top-left)](https://www.star-history.com/?repos=folkertvanheusden%2Fkek&type=date&legend=top-left)


Kek is released under MIT license.

Folkert van Heusden
