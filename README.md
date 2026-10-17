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
| `BoardConfig.mk` | ARMv8.0, inline kernel build with the `j606l*.config` fragments, boot header v2 with the DTB, partitions |
| `device.mk` | Mesa/freedreno, drm_hwcomposer, minigbm, software KeyMint/Gatekeeper, Wi-Fi, Bluetooth, tqftpserv and rmtfs |
| `rootdir/` | fstab, init scripts, ueventd, helper scripts |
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
m bootimage systemimage vendorimage
```

## Development install (never touches the stock Android)

The tablet keeps the stock Android in slot B. This build lives in four logical
partitions of its own in `super` (`los_system`, `los_vendor`, `los_meta`,
`los_data`, see `rootdir/etc/fstab.j606l`) and is started with
`fastboot boot`, so the bootloader, slot B, `userdata` and `metadata` stay as
they are. `super` has little free space: creating these partitions needs room
first (for example moving the Linux partition to the microSD).

The stock `dtbo` must be replaced by the empty 2-byte image, as for Linux; put
the stock one back to boot the stock Android again.
