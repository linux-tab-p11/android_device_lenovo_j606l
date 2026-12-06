#
# U-Boot (bootable/u-boot) as the recovery image: ABL boots it from the
# recovery partition of the active slot, and its menu starts the LineageOS
# recovery, which is in the boot image (BOARD_USES_RECOVERY_AS_BOOT), Linux
# from the microSD card, and the other entries of board/qualcomm/
# lenovo-j606l.env. recovery is one of the A/B partitions, so every update
# brings the U-Boot of its build.
#
# The image is what ABL expects of a kernel: an Android boot image, header
# v1, with U-Boot compressed in place of the kernel and the device tree of
# the kernel appended to it, with the "rot" property that makes U-Boot turn
# its console a quarter of a turn. It is signed with the AVB key of recovery
# (vbmeta chains to it, see BoardConfig.mk), with a salt taken from its
# content rather than a random one: the same U-Boot gives the same image, and
# an update leaves recovery as it is.
#
ifeq ($(TARGET_DEVICE),j606l)

UBOOT_SRC := bootable/u-boot
UBOOT_OUT := $(TARGET_OUT_INTERMEDIATES)/UBOOT_OBJ
UBOOT_CONFIGS := \
    $(UBOOT_SRC)/configs/qcom_defconfig \
    $(UBOOT_SRC)/board/qualcomm/qcom-phone.config \
    $(UBOOT_SRC)/board/qualcomm/lenovo-j606l.config

# The kernel toolchain of LineageOS (BoardConfigKernel.mk): the clang and
# the LLVM tools of prebuilts, the host compiler on the glibc 2.17 sysroot.
# There is no GNU assembler: LLVM_IAS=1
UBOOT_CLANG := $(TARGET_KERNEL_CLANG_PATH)
UBOOT_HOST_FLAGS := $(KERNEL_HOST_C_LD_FLAGS_SYSROOT) -Wno-gcc-install-dir-libstdcxx
UBOOT_MAKE := \
    PATH=$(BUILD_TOP)/prebuilts/build-tools/$(HOST_PREBUILT_TAG)/bin:$(UBOOT_CLANG)/bin:$$PATH \
    BISON_PKGDATADIR=$(BUILD_TOP)/prebuilts/build-tools/common/bison \
    $(KERNEL_MAKE_CMD) -C $(UBOOT_SRC) O=$(abspath $(UBOOT_OUT)) \
    ARCH=arm CROSS_COMPILE=aarch64-linux-gnu- LLVM_IAS=1 \
    CC=clang LD=ld.lld AR=llvm-ar NM=llvm-nm STRIP=llvm-strip \
    OBJCOPY=llvm-objcopy OBJDUMP=llvm-objdump READELF=llvm-readelf \
    HOSTCC=clang HOSTCXX=clang++ \
    HOSTCFLAGS="$(UBOOT_HOST_FLAGS)" \
    HOSTLDFLAGS="$(UBOOT_HOST_FLAGS) -fuse-ld=lld --rtlib=compiler-rt" \
    LEX=flex YACC=bison

# The configuration behind a stamp, not .config: siso gives the outputs of a
# rule the time the rule ends, a .config newer than include/config/auto.conf
# makes the build of U-Boot run syncconfig, which writes .config again, and
# siso would then build U-Boot again at every build, with a new date in it
UBOOT_CONFIG := $(UBOOT_OUT)/config.stamp
$(UBOOT_CONFIG): $(UBOOT_CONFIGS)
	$(hide) mkdir -p $(UBOOT_OUT)
	$(hide) $(UBOOT_MAKE) qcom_defconfig qcom-phone.config lenovo-j606l.config
	$(hide) touch $@

UBOOT_BIN := $(UBOOT_OUT)/u-boot-nodtb.bin
$(UBOOT_BIN): $(UBOOT_CONFIG) \
        $(shell find -L $(UBOOT_SRC) -type f -not -path '*/.git/*')
	$(hide) $(UBOOT_MAKE) -j$(shell getconf _NPROCESSORS_ONLN) u-boot-nodtb.bin

UBOOT_IMAGE := $(PRODUCT_OUT)/recovery.img
UBOOT_DTB := $(PRODUCT_OUT)/dtb.img
$(UBOOT_IMAGE): $(UBOOT_BIN) $(UBOOT_DTB) $(HOST_OUT_EXECUTABLES)/fdtput \
        $(MKBOOTFS) $(MINIGZIP) $(MKBOOTIMG) $(AVBTOOL) $(BOARD_AVB_RECOVERY_KEY_PATH)
	$(hide) rm -rf $(UBOOT_OUT)/image && mkdir -p $(UBOOT_OUT)/image/ramdisk
	$(hide) cp $(UBOOT_DTB) $(UBOOT_OUT)/image/j606l.dtb
	$(hide) $(HOST_OUT_EXECUTABLES)/fdtput -t u $(UBOOT_OUT)/image/j606l.dtb \
	    /chosen/framebuffer@5c000000 rot 1
	$(hide) $(MINIGZIP) -9 -n -c $(UBOOT_BIN) > $(UBOOT_OUT)/image/u-boot.gz
	$(hide) cat $(UBOOT_OUT)/image/u-boot.gz $(UBOOT_OUT)/image/j606l.dtb \
	    > $(UBOOT_OUT)/image/u-boot.gz-dtb
	$(hide) $(MKBOOTFS) $(UBOOT_OUT)/image/ramdisk | $(MINIGZIP) \
	    > $(UBOOT_OUT)/image/ramdisk.cpio.gz
	$(hide) $(MKBOOTIMG) --header_version 1 \
	    --os_version $(PLATFORM_VERSION_LAST_STABLE) \
	    --os_patch_level $(PLATFORM_SECURITY_PATCH) \
	    --kernel $(UBOOT_OUT)/image/u-boot.gz-dtb \
	    --ramdisk $(UBOOT_OUT)/image/ramdisk.cpio.gz \
	    --pagesize 4096 --base 0 --kernel_offset 0x8000 \
	    --ramdisk_offset 0x01000000 --tags_offset 0x100 --cmdline "" \
	    --output $@
	$(hide) $(AVBTOOL) add_hash_footer --image $@ --partition_name recovery \
	    --partition_size $(BOARD_RECOVERYIMAGE_PARTITION_SIZE) \
	    --salt $$(sha256sum $(UBOOT_OUT)/image/u-boot.gz-dtb | cut -d ' ' -f 1) \
	    --algorithm $(BOARD_AVB_RECOVERY_ALGORITHM) \
	    --key $(BOARD_AVB_RECOVERY_KEY_PATH)
	$(hide) $(AVBTOOL) extract_public_key --key $(BOARD_AVB_RECOVERY_KEY_PATH) \
	    --output $(J606L_RECOVERY_AVB_PUBKEY)

# vbmeta chains to recovery with that public key (BoardConfig.mk)
$(PRODUCT_OUT)/vbmeta.img: $(UBOOT_IMAGE)

.PHONY: ubootimage
ubootimage: $(UBOOT_IMAGE)

# Into the target files (RADIO/), from which the A/B update takes recovery.
# Not through add-radio-file, which copies a prebuilt of the source tree
INSTALLED_RADIOIMAGE_TARGET += $(UBOOT_IMAGE)

endif
