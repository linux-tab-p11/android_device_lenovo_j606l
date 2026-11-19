# LineageOS 24 device tree for the Lenovo Tab P11 LTE (TB-J606L)

**Status: work in progress, never built yet. Do not use it on a tablet you care
about.** It targets the quasi-mainline kernel
[linux-sm6115](https://github.com/linux-tab-p11/linux-sm6115) (branch `j606l`),
the same tree used for Linux, not Lenovo's 4.19.

The starting point is what already runs today: the LineageOS 23 GSI booted on
the mainline kernel with a vendor adapted from Linaro's db845c (display, touch,
Wi-Fi, Bluetooth working). This tree builds the same pieces from source for
ARMv8.0, so no emulated LSE atomics.

## Layout

| Path | Content |
|---|---|
| `BoardConfig.mk` | ARMv8.0, inline kernel build with `j606l_defconfig` (no modules), boot header v2 with the DTB, partitions |
| `device.mk` | Mesa/freedreno, drm_hwcomposer, minigbm, software KeyMint/Gatekeeper, Wi-Fi, Bluetooth, tqftpserv and rmtfs |
| `rootdir/` | fstab, init scripts, ueventd, helper scripts |
| `wifi/hal/` | `libwifi-hal-j606l`: legacy Wi-Fi HAL on nl80211 for ath10k (link layer stats, RSSI monitoring, country code, hotspot alongside Wi-Fi) |
| `bdaddr/` | `j606l-bdaddr`: sets the factory Bluetooth address (from persist) through the mgmt interface |
| `sepolicy/vendor/` | Labels and domains of our services; the device runs permissive for now |
| `idc/` | Touchscreen and pen orientation |
| `setup-vendor.sh` | Builds `vendor/lenovo/j606l` from the firmware package extracted from your own tablet |

## Getting the sources

```
repo init -u https://github.com/LineageOS/android.git -b lineage-24.0 --git-lfs --depth=1
mkdir -p .repo/local_manifests
cp <local_manifests>/j606l.xml .repo/local_manifests/
repo sync -c -j8
source build/envsetup.sh
breakfast j606l
m bootimage systemimage vendorimage recoveryimage
```

## Install

The build is installed on slot B, the active one: `boot_b`, `system_b` and
`vendor_b` (logical partitions of `super`, group `qti_dynamic_partitions_b`),
with `/metadata` and `/data` on the physical `metadata` and `userdata`
(see `rootdir/etc/fstab.j606l`). `/data` is f2fs with file-based encryption:
software KeyMint, contents encrypted by the UFS inline crypto engine. The
stock `dtbo` and `vbmeta` stay as they are (the stock `vbmeta_b` must have
verification disabled). `recovery_b` holds the LineageOS recovery of this
tree, with its fastbootd, on the same kernel; keep a copy of the stock one
before replacing it.

```
fastboot flash recovery_b recovery.img
fastboot reboot fastboot
fastboot flash system system.img
fastboot flash vendor vendor.img
fastboot reboot bootloader
fastboot erase metadata      # or flash an empty ext4: the first stage cannot format it
fastboot erase userdata      # formatted at the first boot
fastboot flash boot_b boot.img
fastboot reboot
```

The bootloader resets the A/B state of slot B (retry count 7, boot not marked
successful) whenever `boot_b` is flashed, and switches to slot A when the
retries run out. Qualcomm's boot control HAL keeps that state in the GPT
attributes, where the bootloader reads it: after a flash, vold checkpoints the first boot
and marks the slot successful when it commits (j606l-boot-successful does it
too, in place of update_verifier). If the HAL fails, vold reboots ("Checkpoint
commit failed") and every reboot uses a retry: catch it in the bootloader
and bring slot B back with `fastboot set_active b`.

Never use the factory reset of another Android installed next to this one:
its recovery wipes `userdata` and `metadata`.
