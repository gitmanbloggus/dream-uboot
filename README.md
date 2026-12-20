# U-Boot for the HTC Dream (MSM7201A)

Board support, drivers and tooling for the HTC Dream / T-Mobile G1 ("trout",
Qualcomm MSM7201A) on upstream
[U-Boot](https://source.denx.de/u-boot/u-boot) at commit
`6487c50b8a40f2668ab98a892b9300ad5c181f38`.

U-Boot is chainloaded by HBOOT as the "kernel" of an Android boot image:
HBOOT has already brought up SDRAM, clocks, the MDDI link/panel and UART3,
then jumps to U-Boot at `0x10008000` with its ATAGs at `0x10000100` (r2).
U-Boot runs with the MMU off, keeps HBOOT's panel state and passes the
original ATAGs on to the next kernel.

## What is here

* `board/htc/dream/` — board code, `proc_comm` mailbox, keys, boot selector
  and `bootxnu`.
  * `dream.c` — SDRAM from DT, microSD (SDC2) slot power/clock through
    `proc_comm`, HBOOT ATAG preservation, console wiring, `reboot
    [bootloader|recovery]` and `poweroff` via modem reset reasons.
  * `proc_comm.c/.h` — SMEM mailbox to the modem for clocks, regulators,
    TLMM pins, reset and power-down.
  * `keys.c` — polled "dreamkeys" input for bootmenu/shell: volume up/down
    and trackball up/down navigate, trackball press/Enter/Power accept, Back
    leaves the menu. Keyboard and trackball LEDs are enabled through the CPLD.
  * `bootsel.c` — `bootsel` command and boot menu. It scans the first
    partition of the microSD card (`/` and `/boot`) for Android boot images
    and adds entries that `fatload` + `bootm` them. It also adds an
    iPhoneOS/XNU entry when `/xnu/kernel.mo`, `/xnu/devtree.img2` and
    `/xnu/xmon.bin` are present (plus `/xnu/restore.hfs` ramdisk when
    available), then Standard boot (extlinux), HBOOT fastboot, Recovery,
    U-Boot shell and Power off. The last menu choice is remembered in
    `bootmenu_default` (saved to `uboot-dream.env` on FAT `mmc 0:1`).
  * `bootxnu.c` — `bootxnu <macho addr> <devicetree addr> [xmon addr
    [ramdisk addr size]]`. Boots a decrypted iPhoneOS 1.x XNU kernelcache
    Mach-O with an Apple DeviceTree (raw or IMG2-wrapped), optionally through
    the S5L8900→MSM7201A translation monitor (`xmon`) and with a raw HFS+
    ramdisk. It does iBoot's job: copies the Mach-O segments, fills in the
    device tree (`/memory`, `/chosen/memory-map`, CPU frequencies,
    `debug-enabled`), disables S5L nodes the Dream does not have, builds
    `boot_args` (Revision 1, Version 4) and enters the kernel with MMU and
    caches off. Command line comes from `${xnu_bootargs}`.
* `arch/arm/dts/msm7201a-htc-dream.dts` — U-Boot device tree for the board.
* `configs/htc_dream_defconfig` — `htc_dream` configuration.
* `include/configs/htc_dream.h` — board configuration, environment and
  default boot command (`bootsel`).
* `drivers/serial/serial_msm_uart.c` — UART3 console (`ttyMSM2` in Linux).
* `drivers/timer/msm7201a_timer.c` — GPT/DGT timer.
* `drivers/mmc/msm7x01_sdcc.c` — MSM7x01 SDCC host, PIO only.
* `drivers/video/msm7201a_mdp.c` — framebuffer pushed to the MDDI panel by
  MDP DMA2 (320x480 RGB565), giving U-Boot a `vidconsole`.
* `tools/mkbootimg-uboot.py` — wraps `u-boot.bin` as the kernel of an
  Android v0 boot image for HBOOT.
* `tools/uboot-emu.py` — boots HBOOT → U-Boot in `dreamyemu-qemu` and drives
  U-Boot commands on UART3 (expects a sibling `dreamyemu-qemu` checkout and
  `out/dream_nand_uboot.img`; `QEMU` / `QEMU_EXTRA` override the emulator).
* `uboot-dream.patch` — complete diff against upstream commit
  `6487c50b8a40f2668ab98a892b9300ad5c181f38`, including the uncommitted
  `bootxnu`/bootmenu/panel work.
* `prebuilt/u-boot.bin` — built U-Boot binary.
* `prebuilt/uboot-dream-boot.img` — same binary wrapped as an HBOOT boot image.
* `build-uboot.sh` — applies the patch to an upstream U-Boot tree, builds
  and wraps the result.

## Build

```bash
CROSS_COMPILE=/path/to/arm-linux-musleabi- \
  ./build-uboot.sh /path/to/upstream-u-boot out
```

The tree in `/path/to/upstream-u-boot` must be upstream at the base commit
(clean); the script applies `uboot-dream.patch` if the board is not already
present. It was built with `arm-linux-musleabi-gcc` 13.3.0; set
`CROSS_COMPILE` to another bare-metal ARM toolchain if needed. Outputs are
`out/u-boot.bin` and `out/uboot-dream-boot.img`.

U-Boot's host tools at this base commit call the legacy OpenSSL `ENGINE`
API. Hosts whose default OpenSSL is 4.x no longer ship those symbols; point
`pkg-config` at OpenSSL 3 libraries (e.g. a custom `PKG_CONFIG_LIBDIR` whose
`.pc` files link `libcrypto.so.3`/`libssl.so.3`) or disable
`CONFIG_TOOLS_LIBCRYPTO` for a binary-only build.

The prebuilt binaries were built from the same working tree:

* `prebuilt/u-boot.bin` — SHA-256
  `f10bfc4d11f55469497e54a1df6d9f528f6b2a50f94285cd28955e0fb10572ff`
* `prebuilt/uboot-dream-boot.img` — SHA-256
  `f6abcb17064f469f20111297efbf91a581cbc106fb2483babbb8f26e6ce7722e`

## Boot / test

From HBOOT fastboot, load U-Boot into RAM without writing NAND:

```bash
fastboot boot prebuilt/uboot-dream-boot.img
```

The boot image header puts the kernel at `0x10008000`, tags at
`0x10000100`, page size 2048 and board name `u-boot`.

In the emulator (from the workspace that has this repo's tools next to
`dreamyemu-qemu`):

```bash
dreamyemu-qemu/tools/dream_flash.py out/dream_nand_xnu.img boot out/uboot-boot.img
tools/uboot-emu.py --sd sd.img --nand out/dream_nand_xnu.img 'bootsel'
```

`uboot-emu.py` writes `out/uart1.log`, `out/uart3.log` and `out/mon.sock`.
`QEMU=/path/to/qemu-system-arm` and `QEMU_EXTRA="-gdb tcp::1250"` select a
different emulator build.

## Notes and status

* The serial console is UART3 at 115200; stdout goes to both UART3 and the
  panel console. Serial **input** is only enabled when HBOOT's command line
  contains `board_trout.disable_uart3=0`, or with `serial_input=1`, because
  UART3 RX floats with no cable and noise would drive the boot menu.
* U-Boot has no network support; microSD is PIO-only. The microSD slot is
  powered and clocked through the modem (`proc_comm`), so the modem must be
  running.
* `bootxnu` reserves `0x10000000-0x16300000` for XNU and
  `0x16300000-0x16400000` for its framebuffer, matching the `ios-port` tools.
  In the emulator it reaches the XNU banner, VM bootstrap and scheduler, then
  idles waiting for a timer interrupt.
* This is bring-up code developed against the mainline Linux port and
  `dreamyemu-qemu` in the `htcdreamfulldriverdecomp` workspace; it is not
  merged upstream and has not been tested on every hardware revision.
