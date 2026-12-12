# LineageOS 24 for the Lenovo Tab P11 LTE (TB-J606L)

Device tree for LineageOS 24 on the quasi-mainline kernel
[linux-sm6115](https://github.com/linux-tab-p11/linux-sm6115) (branch `j606l`),
the same kernel the tablet runs under Linux, instead of Lenovo's 4.19. Every
HAL is built from source; the only proprietary pieces are the firmware files
of the DSPs, the GPU, Wi-Fi/Bluetooth and the cameras, redistributed unmodified
in `vendor/lenovo/j606l`.

## Status

Works:

| Area | Notes |
|---|---|
| Display, touch, pen | Himax HX83102E panel and touch, pen buttons |
| Keyboard cover | keys, touchpad, cover state at boot and across suspend |
| Graphics | Mesa freedreno (OpenGL ES 3.2) and turnip (Vulkan), GPU preemption |
| Video | hardware decoding and encoding (Venus, Codec2 V4L2) |
| Cameras | rear and front, through libcamera with the hardware ISP (OPE), autofocus with PDAF |
| Audio | four speakers that follow the rotation, microphones, hardware echo cancellation for calls over IP |
| Wi-Fi, Bluetooth | WCN3990, hotspot, factory MAC and Bluetooth addresses |
| Mobile data, SMS | LTE through the modem's QMI services (radio HAL in `radio/`) |
| GNSS | modem location engine, assisted with downloaded orbits |
| Sensors | accelerometer, gyroscope, light, proximity and the others of the ADSP sensor hub |
| USB | device and host, Type-C roles, USB tethering |
| Battery | charging, charge limit (LineageOS charging control) |
| Storage | `/data` with file-based encryption, in the inline crypto engine of the UFS |
| Recovery | LineageOS recovery with fastbootd, on the same kernel, started from a U-Boot menu |
| Updates | A/B updates, with U-Boot, from the Updater app or through `adb sideload` |
| Linux containers | the [Linux Container Framework](https://github.com/linuxcontainer-android/android_vendor_linuxcontainer) |

Does not work, or is not there:

- Voice calls: the modem firmware of the tablet has voice turned off.
- KeyMint and Gatekeeper are software implementations: the mainline kernel does
  not talk to the keymaster TA of the TrustZone.
- No metadata encryption (`dm-default-key` is not in the mainline kernel).
- Now and then the tablet freezes when the USB cable is plugged or unplugged
  while it sleeps, and restarts after a while or with a long press of power.
- The POGO dock has not been tested.

## Layout

| Path | Content |
|---|---|
| `BoardConfig.mk` | ARMv8.0, inline kernel build with `j606l_defconfig` (no modules), boot header v2 with the DTB, A/B partitions, verified boot |
| `device.mk` | packages, HALs, permissions, properties |
| `rootdir/` | fstab, init scripts, ueventd |
| `sepolicy/vendor/` | labels and domains of the services of this tree (SELinux enforcing) |
| `overlay/` | resource overlays of the framework, SystemUI, Launcher3 and Wi-Fi |
| `camera/` | camera provider on libcamera |
| `gnss/` | GNSS HAL on the QMI LOC service |
| `radio/` | radio HAL (data, SMS, SIM, network) on libminradio and QMI, and `qmi-probe` |
| `qmi/` | QMI client and TLV codec over QRTR, shared by GNSS and radio |
| `sensors/` | sensors HAL on the Qualcomm sensor hub (SSC) |
| `hexagonrpc/` | `hexagonrpcd`, the FastRPC daemon of the sensor hub |
| `wifi/hal/` | legacy Wi-Fi HAL on nl80211 for ath10k |
| `usb/` | USB HAL (Type-C roles) |
| `bdaddr/` | sets the factory Bluetooth address from `persist` |
| `lid/` | the lid (hall) sensor and the cover state |
| `dumpstate/`, `powerstats/`, `vibrator/` | the HALs of the same name |
| `idc/`, `configs/` | input, audio, media, display, Wi-Fi and sensor configuration |
| `uboot/` | builds U-Boot (`bootable/u-boot`) into `recovery.img` |
| `setup-vendor.sh` | fills `vendor/lenovo/j606l` from the firmware of the tablet |

## Building

```
repo init -u https://github.com/LineageOS/android.git -b lineage-24.0 --git-lfs
mkdir -p .repo/local_manifests
curl -o .repo/local_manifests/j606l.xml \
    https://raw.githubusercontent.com/linux-tab-p11/local_manifests/lineage-24.0/j606l.xml
repo sync -c -j8
source build/envsetup.sh
breakfast j606l
MESA3D_TOOLS_PATH=<dir> m bacon
```

`m bacon` makes the images in `out/target/product/j606l/` and the update
package `lineage-24.0-<date>-UNOFFICIAL-j606l.zip` next to them.

Mesa is built with meson inside the Android build: the build host needs
meson >= 1.4, ninja, bison, flex and glslangValidator >= 12.2, either
installed or in the directory given as `MESA3D_TOOLS_PATH`.

`repo sync` takes `vendor/lenovo/j606l`, the unmodified firmware of the
tablet, from
[android_vendor_lenovo_j606l](https://github.com/linux-tab-p11/android_vendor_lenovo_j606l).
`setup-vendor.sh` makes it again:

```
device/lenovo/j606l/setup-vendor.sh NONFREE LINUXFW
```

- `NONFREE`: the `lenovo_p11_nonfree` package extracted from your own tablet
  (the firmware of the DSPs, the GPU and the cameras);
- `LINUXFW`: a linux-firmware tree, for the Wi-Fi and Bluetooth firmware.

Sign your builds with your own keys, as described in the LineageOS
documentation ("Signing builds"): the APEX and the Terminal app of the Linux
Container Framework take theirs from `vendor/lineage-priv/keys` too.

## Installing

Installing replaces Lenovo's Android, as any LineageOS installation does.
`/data` is formatted: back up what you want to keep first.

LineageOS goes into the A/B slot that is **not** active, so the stock system
stays on the other slot until the installation is complete. What you need:

- an unlocked bootloader (`fastboot flashing unlock`, which wipes the tablet);
- `boot.img`, `recovery.img`, `dtbo.img`, `vbmeta.img`, `system.img` and
  `vendor.img`, from the
  [latest release](https://github.com/linux-tab-p11/local_manifests/releases/latest)
  or from `out/target/product/j606l/` of your own build.

`boot.img` holds the kernel and the LineageOS recovery: ABL boots it as
Android. `recovery.img` is U-Boot, which ABL starts for the recovery (see
[U-Boot](#u-boot)).

### Verified boot and the dtbo

The build signs its images with Android Verified Boot: `vbmeta.img` holds the
hashes of `boot` and `dtbo` and the hashtrees of `system` and `vendor`, which
dm-verity checks as they are read, and chains to `recovery`, where U-Boot carries
its own signature. With the bootloader unlocked, ABL accepts any key and shows
the orange warning at boot.

The bootloader (ABL) applies the overlays of the `dtbo` partition to the
device tree of the boot image. Lenovo's overlays are written for the device
tree of the 4.19 kernel and do not apply to the mainline one: the tablet would
stop at the logo. Our `dtbo.img` has no valid header, only zeros and its
signature, so ABL boots the device tree of `boot.img` as it is.

### Steps

Boot into the bootloader (power and volume down) and find the active slot:

```
fastboot getvar current-slot
```

In the commands below, `T` is the **other** slot: `b` if the answer is `a`,
`a` if it is `b`.

```
fastboot flash dtbo_T dtbo.img
fastboot flash vbmeta_T vbmeta.img
fastboot flash boot_T boot.img
fastboot flash recovery_T recovery.img
fastboot set_active T
fastboot reboot fastboot
```

`set_active` also makes the XBL of slot `T` the one the tablet boots. The
tablet starts U-Boot, and U-Boot the LineageOS recovery in fastbootd. `system` and `vendor`
are logical partitions in `super`: fastbootd writes those of the active slot,
which is now `T`.

```
fastboot flash system system.img
fastboot flash vendor vendor.img
fastboot reboot bootloader
fastboot erase metadata
fastboot erase userdata
fastboot reboot
```

If fastbootd reports that `super` has no room, delete the other logical
partitions of slot `T` that the stock firmware left (`fastboot getvar all`
lists them, for example `product_T`) and flash again.

The firmware partitions of Lenovo (XBL, ABL, TrustZone, the modem and the
others) stay as they are in both slots: neither the installation nor the
updates write them. To update them, flash Lenovo's factory firmware before
installing.

`metadata` and `userdata` are formatted at the first boot, which takes a little
longer than the next ones.

### Slots and retries

The bootloader resets the A/B state of a slot (seven retries, not marked
successful) whenever its `boot` partition is flashed, and switches to the
other slot when the retries run out. The boot control HAL keeps that state in
the GPT attributes, as the stock one does, and moves the boot LUN of the UFS
to the XBL of the slot it activates. update_verifier and the checkpoint of
vold mark the slot successful once it has booted. If the tablet ever falls
back to the other slot, catch it in the bootloader and run
`fastboot set_active T`.

Never use the factory reset of another Android installed on the other slot:
it would format `userdata` and `metadata`.

## Updates

Updates are A/B: the update package is written to the slot that is not
active, which becomes the active one at the next boot; the running slot
stays as it was until then. The package holds every image of the build,
U-Boot too, and leaves the Lenovo firmware partitions alone.

The Updater app (Settings, System, Updater) finds the builds published as
[releases of local_manifests](https://github.com/linux-tab-p11/local_manifests/releases),
the repository that pins the sources of each build, and installs them while
Android runs. A build of your own, or one downloaded by hand, goes through
the recovery:

```
adb reboot sideload
adb sideload lineage-24.0-<date>-UNOFFICIAL-j606l.zip
```

The recovery reports "Install completed with status 0"; then reboot. If the
new slot does not boot, the bootloader goes back to the other one when its
retries run out.

The update makes the logical partitions of its slot in `super` again, in the
group of the build. If it fails at once with an error on `super`, the slot
still has partitions that fastbootd made outside that group: delete them in
fastbootd (`fastboot delete-logical-partition system_T`, `vendor_T`) and
sideload again.

## U-Boot

ABL starts U-Boot from the `recovery` partition of the active slot when the
tablet reboots into the recovery (`adb reboot recovery`, the recovery entry
of the restart menu). A request of Android to the recovery (an update by
sideload, fastbootd, a factory reset) goes straight to the LineageOS
recovery; otherwise U-Boot clears the request, so that the next boot is
Android again, and shows a menu: volume keys or arrow keys move, power or
Enter select.

- LineageOS recovery (the default, after 5 seconds)
- reboot to Android, or to the bootloader (fastboot)
- the microSD card as USB mass storage
- a serial console over USB
- power off

Settings go in `/metadata/u-boot/env.txt`, lines `name=value` that U-Boot
imports at start. The file is outside verified boot, so changing it never
breaks a signature. It can add menu entries from `bootmenu_6` on, for
example Debian on the microSD card (the first bootable system U-Boot finds
there), as the default entry after 3 seconds:

```
bootmenu_6=Debian (microSD)=bootflow scan -b mmc; pause
bootmenu_default=6
menu_timeout=3
```

With the bootloader locked only `menu_timeout` (seconds before the default
entry) and `bootmenu_default` (the entry, from 0) count. The file can be
written from a root shell (`adb root`, then `adb push env.txt
/metadata/u-boot/env.txt`).
