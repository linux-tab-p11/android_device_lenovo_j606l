# Lenovo Tab P11 LTE (TB-J606L) on the mainline kernel

DEVICE_PATH := device/lenovo/j606l

# Architecture: SM6115 = 4x Cortex-A73 + 4x Cortex-A53, ARMv8.0 (no LSE
# atomics, which is why prebuilt ARMv8.2 vendors are slow here). 64-bit only.
TARGET_ARCH := arm64
TARGET_ARCH_VARIANT := armv8-a
TARGET_CPU_ABI := arm64-v8a
TARGET_CPU_VARIANT := cortex-a53
TARGET_CPU_VARIANT_RUNTIME := cortex-a53

TARGET_BOARD_PLATFORM := sm6115
TARGET_BOOTLOADER_BOARD_NAME := j606l
TARGET_NO_BOOTLOADER := true

# Kernel: the quasi-mainline tree shared with Linux (linux-tab-p11/linux-sm6115,
# branch j606l). j606l_defconfig has every driver built in and no modules;
# Debian and Nura add j606l-modules.config on top of it (see
# arch/arm64/configs/j606l-README.txt)
TARGET_KERNEL_SOURCE := kernel/lenovo/sm6115
TARGET_KERNEL_CONFIG := j606l_defconfig
# BTF: resolve_btfids builds its libbpf against libelf and with -Werror,
# and pahole generates the type information. Take libelf and pahole from
# the kernel build tools of the tree rather than from the build host, and
# keep the host clang from failing on its warning about the GCC it picks
KERNEL_BUILD_TOOLS := $(abspath prebuilts/kernel-build-tools/linux-x86)
TARGET_KERNEL_ADDITIONAL_FLAGS := \
    HOSTCFLAGS="-Wno-gcc-install-dir-libstdcxx -I$(KERNEL_BUILD_TOOLS)/include" \
    HOSTLDFLAGS="-L$(KERNEL_BUILD_TOOLS)/lib64 -Wl,-rpath,$(KERNEL_BUILD_TOOLS)/lib64" \
    PAHOLE=$(KERNEL_BUILD_TOOLS)/bin/pahole
# The "#n" in the kernel version counts the builds in the out directory of
# whoever built it: one for every build, as from a clean tree
TARGET_KERNEL_ADDITIONAL_FLAGS += KBUILD_BUILD_VERSION=1
# Since 7.4 the kernel compresses Image.gz with pigz when the PATH has it, and
# the PATH of the Android build has a pigz that refuses to run
TARGET_KERNEL_ADDITIONAL_FLAGS += KPGZIP=gzip
TARGET_KERNEL_ARCH := arm64
TARGET_KERNEL_CLANG_COMPILE := true
BOARD_KERNEL_IMAGE_NAME := Image.gz

# Boot image: header v2 with the DTB in its own section. Lenovo's ABL boots it
# as it is only when it finds no valid dtbo: the dtbo image is a page of zeros,
# so the overlays of the stock dtbo, written for the 4.19 device tree, are
# never applied
BOARD_PREBUILT_DTBOIMAGE := $(DEVICE_PATH)/dtbo-empty.img
BOARD_DTBOIMG_PARTITION_SIZE := 25165824
BOARD_BOOT_HEADER_VERSION := 2
BOARD_INCLUDE_DTB_IN_BOOTIMG := true
TARGET_KERNEL_DTB := qcom/sm6115-lenovo-j606l.dtb
BOARD_KERNEL_BASE := 0x00000000
BOARD_KERNEL_PAGESIZE := 4096
BOARD_KERNEL_OFFSET := 0x00008000
BOARD_RAMDISK_OFFSET := 0x01000000
BOARD_KERNEL_TAGS_OFFSET := 0x00000100
BOARD_DTB_OFFSET := 0x01f00000
BOARD_MKBOOTIMG_ARGS += --header_version $(BOARD_BOOT_HEADER_VERSION)
BOARD_MKBOOTIMG_ARGS += --kernel_offset $(BOARD_KERNEL_OFFSET)
BOARD_MKBOOTIMG_ARGS += --ramdisk_offset $(BOARD_RAMDISK_OFFSET)
BOARD_MKBOOTIMG_ARGS += --tags_offset $(BOARD_KERNEL_TAGS_OFFSET)
BOARD_MKBOOTIMG_ARGS += --dtb_offset $(BOARD_DTB_OFFSET)

# The kernel is shared with Debian and Nura: console=ttynull keeps its deferred
# fbcon from taking the screen, so the splash screen of the bootloader stays
# until the boot animation; fuse.android_passthrough=1 enables the FUSE
# passthrough rules of the Android kernels that MediaProvider needs; the
# security modules of the Android kernel, without Yama (debuggerd ptraces
# crashing processes from a child); GPU preemption on the A610 so the GL
# composition of SurfaceFlinger does not wait behind every app job;
# ssbd=force-on keeps the Spectre v4 mitigation always on: with the default
# policy every kernel entry and exit on the gold cores calls
# ARCH_WORKAROUND_2 in the firmware (about 13 us), and a syscall took
# about 27 us instead of 0.25.
# androidboot.force_normal_boot=1 starts Android rather than the recovery
# that shares the boot image: ABL boots the image as it is, and U-Boot turns
# the 1 into 0 for the recovery. It has to stay the first argument, where
# U-Boot looks for it (board/qualcomm/lenovo-j606l.env)
BOARD_KERNEL_CMDLINE := \
    androidboot.force_normal_boot=1 \
    console=ttynull \
    fuse.android_passthrough=1 \
    lsm=landlock,lockdown,loadpin,safesetid,selinux,bpf \
    msm.enable_preemption=1 \
    printk.devkmsg=on \
    log_buf_len=8M \
    androidboot.hardware=j606l \
    androidboot.fstab_suffix=j606l \
    androidboot.boot_devices=soc@0/4804000.ufshc \
    firmware_class.path=/vendor/firmware/ \
    ssbd=force-on
# SELinux enforcing (the policy is in sepolicy/vendor). To change it, boot
# permissive (androidboot.selinux=permissive, honoured by userdebug builds),
# collect the denials, update the policy, and only then go back to enforcing

# A/B updates: the update is written to the other slot, which becomes the
# active one. recovery holds U-Boot (uboot/Android.mk), and the update brings
# the U-Boot of its build too
AB_OTA_UPDATER := true
AB_OTA_PARTITIONS := boot dtbo vbmeta recovery system vendor
BOARD_BOOTIMAGE_PARTITION_SIZE := 100663296
BOARD_RECOVERYIMAGE_PARTITION_SIZE := 100663296

# LineageOS recovery and fastbootd, on the same kernel, in the boot image
# (started by U-Boot). Pixel format and rotation come from the minui
# properties of the off-mode charger (device.mk), which recovery reads too:
# the touch has to follow the same quarter turn
BOARD_USES_RECOVERY_AS_BOOT := true
# The ramdisk, the recovery's, in xz: 9 MB instead of the 16 of gzip
BOARD_RAMDISK_USE_XZ := true
TARGET_RECOVERY_FSTAB := $(DEVICE_PATH)/rootdir/etc/fstab.j606l
TARGET_RECOVERY_DEFAULT_TOUCH_ROTATION := ROTATION_LEFT

# Verified boot: vbmeta holds the hashes of boot and dtbo and the hashtrees of
# system and vendor (dm-verity), and chains to recovery, where U-Boot carries
# its own signature. Builds of others are signed with the AVB test key
BOARD_AVB_ENABLE := true
ifneq ($(wildcard vendor/lineage-priv/keys/avb.pem),)
BOARD_AVB_KEY_PATH := vendor/lineage-priv/keys/avb.pem
BOARD_AVB_ALGORITHM := SHA256_RSA4096
BOARD_AVB_RECOVERY_KEY_PATH := vendor/lineage-priv/keys/avb.pem
else
BOARD_AVB_RECOVERY_KEY_PATH := external/avb/test/data/testkey_rsa4096.pem
endif
BOARD_AVB_RECOVERY_ALGORITHM := SHA256_RSA4096
BOARD_AVB_RECOVERY_ROLLBACK_INDEX := 0
BOARD_AVB_RECOVERY_ROLLBACK_INDEX_LOCATION := 1
# The build chains recovery only when it builds the recovery image, and here
# that image is U-Boot, built by uboot/Android.mk with this public key next
# to it: add the chain descriptor here, for the vbmeta of the build and for
# the one that releasetools makes again from the target files. "=" so that
# the output directory, defined by the build after this file, is expanded
# in the rules
J606L_RECOVERY_AVB_PUBKEY = $(TARGET_OUT_INTERMEDIATES)/UBOOT_OBJ/recovery.avbpubkey
BOARD_AVB_MAKE_VBMETA_IMAGE_ARGS = \
    --chain_partition recovery:$(BOARD_AVB_RECOVERY_ROLLBACK_INDEX_LOCATION):$(J606L_RECOVERY_AVB_PUBKEY)
BOARD_AVB_SYSTEM_ADD_HASHTREE_FOOTER_ARGS += --hash_algorithm sha256
BOARD_AVB_VENDOR_ADD_HASHTREE_FOOTER_ARGS += --hash_algorithm sha256

BOARD_SUPER_PARTITION_SIZE := 12884901888
BOARD_SUPER_PARTITION_GROUPS := j606l_dynamic_partitions
BOARD_J606L_DYNAMIC_PARTITIONS_PARTITION_LIST := system vendor
BOARD_J606L_DYNAMIC_PARTITIONS_SIZE := 4294967296

# /metadata is mounted in the first stage: its mount point must exist in the
# system image, which becomes the root
BOARD_USES_METADATA_PARTITION := true

BOARD_SYSTEMIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_VENDORIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_USERDATAIMAGE_FILE_SYSTEM_TYPE := f2fs
TARGET_USERIMAGES_USE_EXT4 := true
# make_f2fs and fsck.f2fs, to format and check /data
TARGET_USERIMAGES_USE_F2FS := true
# product and system_ext inside system: one partition less to make room for
TARGET_COPY_OUT_PRODUCT := system/product
TARGET_COPY_OUT_SYSTEM_EXT := system/system_ext
TARGET_COPY_OUT_VENDOR := vendor
TARGET_COPY_OUT_ODM := vendor/odm

# Graphics: upstream Mesa in external/mesa (its android/Android.mk runs
# meson inside the build) with freedreno (Adreno 610) and Vulkan turnip.
# The AOSP external/mesa3d has no freedreno. The build host needs meson
# >= 1.4, ninja, bison, flex and glslangValidator >= 12.2 in /usr/bin or
# /usr/local/bin.
BOARD_MESA3D_USES_MESON_BUILD := true
BOARD_MESA3D_GALLIUM_DRIVERS := freedreno
# Build host tools newer than the distribution's (meson, glslang), from the
# environment: MESA3D_TOOLS_PATH=<dir> on the build command line
BOARD_MESA3D_TOOLS_PATH := $(MESA3D_TOOLS_PATH)
BOARD_MESA3D_VULKAN_DRIVERS := freedreno
# Build actions have no network: never let meson download optional wraps
BOARD_MESA3D_MESON_ARGS := --wrap-mode=nodownload
# HWUI on Vulkan (ro.hwui.use_vulkan): see device.mk for the 1.1 caveat
TARGET_USES_VULKAN := true
BOARD_GPU_DRIVERS := freedreno
TARGET_USES_HWC2 := true
# Lights: the backlight is /sys/class/backlight/sgm37604a, a name the
# Lineage light HAL does not list, so let it scan the class
$(call soong_config_set_bool,lineagelight,scan_for_backlight_devices,true)

# Charging control (LineageOS health HAL): the PMI632 charger stops charging
# and keeps powering the device with charge_behaviour "inhibit-charge"
$(call soong_config_set,lineage_health,charging_control_charging_path,/sys/class/power_supply/pmi632-charger/charge_behaviour)
$(call soong_config_set,lineage_health,charging_control_charging_enabled,auto)
$(call soong_config_set,lineage_health,charging_control_charging_disabled,inhibit-charge)

# minigbm with its msm backend (Adreno, display on the msm DRM device)
$(call soong_config_set,minigbm,platform,msm)

# Wi-Fi: ath10k through nl80211. No legacy HAL is linked into the AIDL Wi-Fi
# HAL (BOARD_WLAN_DEVICE unset): it loads ours, libwifi-hal-j606l (wifi/hal),
# from /vendor/etc/wifi/vendor_hals. Qualcomm's (qcwcn) needs QCA vendor
# commands that the mainline driver does not have.
# One STA plus one AP (hotspot) or one P2P group, on the same channel: the
# interface combinations of ath10k with the WCN3990 firmware (ath10k_tlv_if_comb).
WIFI_HIDL_FEATURE_DUAL_INTERFACE := true
WPA_SUPPLICANT_VERSION := VER_0_8_X
BOARD_WPA_SUPPLICANT_DRIVER := NL80211
BOARD_HOSTAPD_DRIVER := NL80211

# Properties
TARGET_VENDOR_PROP += $(DEVICE_PATH)/vendor.prop

# VINTF
DEVICE_MANIFEST_FILE := $(DEVICE_PATH)/manifest.xml

# SELinux (enforcing, see BOARD_KERNEL_CMDLINE)
BOARD_VENDOR_SEPOLICY_DIRS += $(DEVICE_PATH)/sepolicy/vendor

# Linux Container Framework (vendor/linuxcontainer)
-include vendor/linuxcontainer/BoardConfigLinuxContainer.mk

-include vendor/lenovo/j606l/BoardConfigVendor.mk
