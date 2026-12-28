# Lenovo Tab P11 LTE (TB-J606L), Snapdragon 662 (SM6115), mainline kernel.
# Same family as Linaro's db845c in AOSP (device/linaro/dragonboard): Adreno
# with Mesa freedreno, display through drm_hwcomposer, buffers from minigbm,
# Wi-Fi/Bluetooth WCN3990 with the upstream drivers, DSPs via qrtr/rmtfs.

DEVICE_PATH := device/lenovo/j606l

PRODUCT_SOONG_NAMESPACES += $(DEVICE_PATH)

# Not the tablet's real launch level (29): with 28-30 libprocessgroup loads
# cgroups with schedtune, which mainline kernels do not have
PRODUCT_SHIPPING_API_LEVEL := 34

# Dalvik heap for 4 GB of RAM: without it the default 16 MB limit makes
# system_server die of OutOfMemoryError during boot
$(call inherit-product, frameworks/native/build/phone-xhdpi-4096-dalvik-heap.mk)
PRODUCT_AAPT_CONFIG := normal large xlarge
PRODUCT_AAPT_PREF_CONFIG := xhdpi

# The mainline kernel is newer than any GKI branch the compatibility matrices list
PRODUCT_OTA_ENFORCE_VINTF_KERNEL_REQUIREMENTS := false

# SoC for Build.SOC_MANUFACTURER and Build.SOC_MODEL, which apps read
PRODUCT_VENDOR_PROPERTIES += \
    ro.soc.manufacturer=QTI \
    ro.soc.model=SM6115

# Dynamic partitions (our own logical partitions, see fstab.j606l)
PRODUCT_USE_DYNAMIC_PARTITIONS := true

# Graphics: Mesa freedreno (GLES) and turnip (Vulkan) on the Adreno 610,
# display through drm_hwcomposer, buffers from minigbm. Mesa is upstream Mesa
# built with its Android meson integration (see BoardConfig.mk).
PRODUCT_PACKAGES += \
    libEGL_mesa \
    libGLESv1_CM_mesa \
    libGLESv2_mesa \
    libgallium_dri \
    vulkan.freedreno \
    android.hardware.composer.hwc3-service.drm \
    android.hardware.graphics.allocator-service.minigbm \
    android.hardware.light-service.lineage \
    android.hardware.vibrator-service.j606l \
    mapper.minigbm

# minigbm allocates GPU buffers compressed (UBWC): SurfaceFlinger's
# composition costs 3.7 ms of GPU instead of 6.3. drm_hwcomposer leaves the
# scaled UBWC layers to the GPU, which the DPU shows corrupted.
# vendor.minigbm.debug=nocompression turns compression off.
PRODUCT_VENDOR_PROPERTIES += \
    ro.hardware.egl=mesa \
    ro.hardware.vulkan=freedreno \
    ro.hardware.gralloc=minigbm \
    ro.opengles.version=196610 \
    vendor.hwc.drm.device=/dev/dri/card1 \
    ro.sf.lcd_density=240 \
    debug.sf.ignore_hwc_physical_display_orientation=true \
    ro.surface_flinger.primary_display_orientation=ORIENTATION_270

# Composition: the DPU has only two pipes (one layer on a plane plus the
# client target), so SurfaceFlinger composes nearly everything on the GPU.
# Layer caching reuses the static layers (wallpaper, bars, taskbar): scrolling
# Settings in a desktop window goes from 37% to 10% late frames (median 46 ms
# to 21 ms), full screen from 5% to 3%.
#
# turnip renders the passes in sysmem unless it measures GMEM to be faster
# (autotune prefer_sysmem; tune_small includes the passes with few draws).
# The A610's GMEM is tiny (bins of 416x80 at 1200x2000, 75 of them) and
# every full-screen draw is replayed in each bin: a full-screen pass of
# SystemUI costs 8.6-11.3 ms of GPU in GMEM and 3.6 ms in sysmem (UBWC
# buffers), but the default bandwidth-based autotuner nearly always picks
# GMEM. Late frames go from 12-13% to about 2% in a desktop window, from
# 11-12% to 7% in the app drawer and from 10-12% to 9% in recents.
#
# RenderEngine stays on GL (freedreno), whose GMEM path is efficient: 3.5 ms
# per composition against 5.0 in sysmem. Skia/Vulkan in RenderEngine with
# GMEM passes (autotune tune_small) made the SoC crash (Qualcomm CrashDump)
# when plugging the cable in woke the tablet from suspend.
# Turnip without "Adreno (TM) NNN" in its name: Flutter's Impeller blocklists
# Adreno 6xx (for the proprietary driver) and otherwise falls back to GLES,
# where freedreno renders its MSAA passes in hundreds of GMEM bins (~450 ms
# per frame while drawing with the pen).
PRODUCT_VENDOR_PROPERTIES += \
    debug.sf.enable_layer_caching=true \
    debug.mesa.tu.device.name=Turnip-Adreno-610 \
    debug.mesa.tu.autotune.algo=prefer_sysmem \
    debug.mesa.tu.autotune.flags=tune_small \
    debug.renderengine.backend=skiaglthreaded

# Vulkan for the UI (HWUI on Skia/Vulkan, TARGET_USES_VULKAN in
# BoardConfig): with the GPU composing every frame it is steadier than GL
# (Settings scroll: 3% late frames against 10%). The A610 has no hardware
# multiview, which Vulkan 1.1 requires: turnip emulates it by replaying draws
# per view (our Mesa fork, backport of Mesa MR !43117, in 26.3).
# turnip reports 1.3 with every level 1 feature. dEQP on Android's baseline
# list (388619 tests): no failures apart from tessellation.invariance, which
# Mesa's CI lists as flaky on a618/a660 too (2-8 of 192 fail per run, a
# different set each time, the test alone passes).
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.vulkan.level-1.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.vulkan.level.xml \
    frameworks/native/data/etc/android.hardware.vulkan.version-1_3.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.vulkan.version.xml \
    frameworks/native/data/etc/android.hardware.vulkan.compute-0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.vulkan.compute.xml

# Software security HALs (no TEE access from the mainline kernel yet).
# KeyMint wants the boot patch level, as on Cuttlefish.
PRODUCT_VENDOR_PROPERTIES += \
    ro.vendor.boot_security_patch=$(PLATFORM_SECURITY_PATCH)

PRODUCT_PACKAGES += \
    android.hardware.security.keymint-service.nonsecure \
    com.android.hardware.gatekeeper.nonsecure

# Power stats HAL: idle state residency of each CPU (no energy meters)
PRODUCT_PACKAGES += \
    android.hardware.power.stats-service.j606l

# GNSS: the modem's location engine through QMI LOC
PRODUCT_PACKAGES += \
    android.hardware.gnss-service.j606l \
    loc-probe

# Radio: mobile data and SMS through the modem's QMI services (no calls: the
# modem firmware of the tablet has voice turned off)
PRODUCT_PACKAGES += \
    android.hardware.radio-service.j606l \
    qmi-probe

PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.telephony.data.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.telephony.data.xml \
    frameworks/native/data/etc/android.hardware.telephony.messaging.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.telephony.messaging.xml

# LTE, WCDMA and GSM (NETWORK_MODE_LTE_GSM_WCDMA); the tablet starts without a SIM too
PRODUCT_VENDOR_PROPERTIES += \
    ro.telephony.default_network=9
PRODUCT_PRODUCT_PROPERTIES += \
    keyguard.no_require_sim=true

PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.location.gps.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.location.gps.xml \
    $(DEVICE_PATH)/configs/gnss/gps_debug.conf:$(TARGET_COPY_OUT_VENDOR)/etc/gps_debug.conf

# Keyboard of the keyboard pack: the square key is overview, not the app drawer
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/configs/keylayout/Vendor_17ef_Product_6103.kl:$(TARGET_COPY_OUT_VENDOR)/usr/keylayout/Vendor_17ef_Product_6103.kl

# Keyboard and touchpad of the cover off while it is closed over the screen
PRODUCT_PACKAGES += \
    j606l-lid

# Cameras (rear OV13B10, front OV8856 on camss): libcamera with the camss
# pipeline, the OPE and the camss IPA, its camera3 HAL and our AIDL provider
# for it
PRODUCT_PACKAGES += \
    android.hardware.camera.provider-service.j606l

PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/configs/camera/camera_hal.yaml:$(TARGET_COPY_OUT_VENDOR)/etc/libcamera/camera_hal.yaml \
    $(DEVICE_PATH)/configs/camera/ipa/camss/ov13b10.yaml:$(TARGET_COPY_OUT_VENDOR)/etc/libcamera/ipa/camss/ov13b10.yaml \
    $(DEVICE_PATH)/configs/camera/ipa/camss/ov8856.yaml:$(TARGET_COPY_OUT_VENDOR)/etc/libcamera/ipa/camss/ov8856.yaml \
    $(DEVICE_PATH)/configs/camera/ipa/softisp/uncalibrated.yaml:$(TARGET_COPY_OUT_VENDOR)/etc/libcamera/ipa/softisp/uncalibrated.yaml \
    frameworks/native/data/etc/android.hardware.camera.flash-autofocus.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.flash-autofocus.xml \
    frameworks/native/data/etc/android.hardware.camera.front.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.front.xml

# Dumpstate HAL: the board's part of bug reports (sysfs state of the hardware)
PRODUCT_PACKAGES += \
    android.hardware.dumpstate-service.j606l

# DRM: ClearKey (AOSP, started on demand), for the apps that play protected
# media through MediaDrm with clear keys
PRODUCT_PACKAGES += \
    android.hardware.drm-service-lazy.clearkey

# USB HAL (usb/, AOSP's example with real USB data on/off and port reset):
# Type-C port status and role switching from the typec class (tcpm).
# USB gadget HAL (Qualcomm's, vendor/qcom/opensource/usb/hal): it links the
# configfs functions and binds the UDC (vendor.usb.controller) for the
# framework, and reports the link speed. Tethering functions: rndis.rndis and
# ncm.gs6 (init.j606l.usb.rc, usb_compositions.conf)
PRODUCT_PACKAGES += \
    android.hardware.usb-service.j606l \
    android.hardware.usb.gadget-service.qti
PRODUCT_VENDOR_PROPERTIES += \
    vendor.usb.rndis.func.name=rndis

# Thermal HAL (Pixel's, configured with JSON): temperatures and the thermal
# status for the framework; the kernel does the throttling itself
PRODUCT_SOONG_NAMESPACES += \
    hardware/google/pixel/pixelstats \
    hardware/google/pixel/thermal

PRODUCT_PACKAGES += \
    android.hardware.thermal-service.pixel

PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/configs/thermal/thermal_info_config.json:$(TARGET_COPY_OUT_VENDOR)/etc/thermal_info_config.json

# Health (battery from /sys/class/power_supply), and LineageOS' charging
# control (charge limit) on the charger's charge_behaviour
PRODUCT_PACKAGES += \
    android.hardware.health-service.example \
    vendor.lineage.health-service.default

# Off-mode charging: the health HAL draws the battery with minui. Without a
# pixel format minui allocates an RGB565 framebuffer, which gr_clear() fills
# with 32-bit pixels: the charger crashed on its first frame, over and over.
# The panel is portrait: rotate the drawing a quarter turn counterclockwise to
# match the landscape UI. Recovery uses the same properties.
PRODUCT_VENDOR_PROPERTIES += \
    ro.minui.pixel_format=RGBX_8888 \
    ro.minui.default_rotation=ROTATION_LEFT

# Power HAL: Lineage's libperfmgr (the Pixel one) with a powerhint.json for
# the SM6115: CPU/GPU minimum frequencies and the top-app uclamp floor are
# raised on touch (INTERACTION), app launch and expensive rendering, and left
# low otherwise. There is no display idle node for its interaction handler.
PRODUCT_PACKAGES += \
    android.hardware.power-service.lineage-libperfmgr \
    libperfmgr

PRODUCT_SOONG_NAMESPACES += \
    hardware/google/interfaces \
    hardware/google/pixel \
    hardware/google/pixel/power-libperfmgr \
    hardware/lineage/interfaces/power-libperfmgr

PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/configs/powerhint.json:$(TARGET_COPY_OUT_VENDOR)/etc/powerhint.json

# GPU at 950 MHz while touching (INTERACTION): simple_ondemand ramps up too
# slowly at the start of a scroll. Late frames: desktop window 8-9% -> 4-5%,
# full screen 0.4-2% -> 0.2%. The property switches it off for comparisons.
PRODUCT_VENDOR_PROPERTIES += \
    vendor.powerhal.disp.idle_support=false \
    debug.j606l.boost.gpu950=true

# Audio: the AIDL reference HAL plays and records on the ALSA PCMs; the mixer
# routes of the UCM profile are set once at boot by j606l-audio.sh (tinymix)
PRODUCT_PACKAGES += \
    com.android.hardware.audio \
    tinycap.vendor \
    tinymix.vendor \
    tinypcminfo.vendor \
    tinyplay.vendor

# The ALSA buffer defaults to the HAL's own size, which leaves the DSP 35 ms
# of margin over a 4096 frame write: under CPU load (software video decode)
# the stream underruns and never catches up. Make the periods twice as long.
PRODUCT_VENDOR_PROPERTIES += \
    ro.hardware.audio.tinyalsa.period_size_multiplier=2

# q6asm wants periods of a multiple of 480 frames, and capture periods of at
# most 4096 bytes (1024 stereo frames): the microphones' 85 ms buffer gave
# EINVAL from hw_params. ModulePrimary rounds the buffers up to the step and
# gives inputs a 20 ms latency, so 960 frame periods (our hardware/interfaces fork)
PRODUCT_VENDOR_PROPERTIES += \
    ro.hardware.audio.tinyalsa.period_size_step=480 \
    ro.hardware.audio.tinyalsa.input_latency_ms=20

# Outputs: the HAL's 85 ms gave 100 ms mixer bursts and a position advancing in
# 50 ms steps, and audio that stutters in apps that pace on it (PPSSPP). 20 ms
# gives 40 ms writes, 20 ms periods and an 80 ms ALSA buffer: 40 ms of margin,
# about the one that underran under CPU load before the multiplier above. If the
# speakers crackle under load, raise this first.
PRODUCT_VENDOR_PROPERTIES += \
    ro.hardware.audio.tinyalsa.output_latency_ms=20

# Speakers follow the display rotation: see vendor.prop
PRODUCT_VENDOR_PROPERTIES += \
    ro.audio.monitorRotation=true

# The reference HAL creates its modules from the audio policy configuration
# and the effects HAL aborts without its own: without them audioserver waits
# forever and system_server is killed by its watchdog in AudioService.
# Configuration taken from Cuttlefish (same HAL).
# TODO: our own HAL on top of the ALSA UCM profile used on Linux.
$(call inherit-product, frameworks/av/services/audiopolicy/audio_policy_config_vendor_1.mk)
PRODUCT_COPY_FILES += \
    hardware/interfaces/audio/aidl/default/audio_effects_config.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_effects_config.xml \
    $(DEVICE_PATH)/configs/audio/audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_policy_configuration.xml \
    $(DEVICE_PATH)/configs/audio/primary_audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/primary_audio_policy_configuration.xml \
    frameworks/av/services/audiopolicy/config/bluetooth_with_le_audio_policy_configuration_7_0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/bluetooth_with_le_audio_policy_configuration_7_0.xml

# Media: Venus through v4l2_codec2 (H.264/HEVC/VP9 decoding, H.264 encoding)
PRODUCT_SOONG_NAMESPACES += external/v4l2_codec2
PRODUCT_PACKAGES += \
    android.hardware.media.c2-service-v4l2 \
    libc2plugin_store
# The decoder of the AR50 Lite takes at most 8160 macroblocks per frame
# (1920x1088), whatever the side: larger streams go to a software decoder
PRODUCT_VENDOR_PROPERTIES += \
    ro.vendor.v4l2_codec2.decode_concurrent_instances=4 \
    ro.vendor.v4l2_codec2.decode_max_macroblocks=8160 \
    ro.vendor.v4l2_codec2.encode_concurrent_instances=4 \
    ro.vendor.v4l2_codec2.decoder.supported.h264=true \
    ro.vendor.v4l2_codec2.decoder.supported.hevc=true \
    ro.vendor.v4l2_codec2.decoder.supported.vp9=true \
    ro.vendor.v4l2_codec2.encoder.supported.h264=true

# Input surfaces for encoders (screenrecord, camera recording): no Codec2 HAL
# here provides one and there is no OMX service to fall back to, so CCodec
# crashed on a null surface. -1 makes it create the surface in process.
PRODUCT_VENDOR_PROPERTIES += \
    debug.stagefright.c2inputsurface=-1

# The software codecs. Their store is an AIDL
# service, which Codec2 only looks for with the AIDL HAL selected: otherwise it
# asks hwservicemanager, absent here, and apps only get the in-process AAC.
PRODUCT_VENDOR_PROPERTIES += media.c2.hal.selection?=aidl

PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/configs/media/media_codecs.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs.xml \
    $(DEVICE_PATH)/configs/media/media_codecs_v4l2.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs_v4l2.xml \
    $(DEVICE_PATH)/configs/seccomp/android.hardware.media.c2-extended-seccomp_policy:$(TARGET_COPY_OUT_VENDOR)/etc/seccomp_policy/android.hardware.media.c2-extended-seccomp_policy \
    frameworks/av/media/libstagefright/data/media_codecs_google_c2_audio.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs_google_c2_audio.xml \
    frameworks/av/media/libstagefright/data/media_codecs_google_c2_video.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs_google_c2_video.xml

# Resource overlays of the framework, SystemUI, Launcher3 and the Wi-Fi module
PRODUCT_PACKAGES += \
    FrameworksResJ606l \
    Launcher3ResJ606l \
    SystemUIResJ606l \
    WifiResJ606l

# Display: brightness map of the built-in panel (port 0) and its minimum
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/configs/display/display_port_0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/displayconfig/display_port_0.xml

# Wi-Fi (ath10k, nl80211). hostapd is also the hostapd AIDL HAL (hotspot);
# the Wi-Fi HAL alternates STA and AP mode on wlan0
PRODUCT_PACKAGES += \
    android.hardware.wifi-service \
    libwifi-hal-j606l \
    hostapd \
    wpa_supplicant \
    wpa_supplicant.conf

PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/configs/wifi/wpa_supplicant_overlay.conf:$(TARGET_COPY_OUT_VENDOR)/etc/wifi/wpa_supplicant_overlay.conf \
    $(DEVICE_PATH)/configs/wifi/p2p_supplicant_overlay.conf:$(TARGET_COPY_OUT_VENDOR)/etc/wifi/p2p_supplicant_overlay.conf \
    frameworks/native/data/etc/android.hardware.wifi.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.wifi.xml

PRODUCT_VENDOR_PROPERTIES += \
    wifi.interface=wlan0

# Wireless regulatory database (wireless-regdb 2026.09.03, signed with the key
# the kernel trusts), which cfg80211 loads the first time it needs the rules
# of a country; without it the radio stays in the "world" domain
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/configs/wifi/regulatory.db:$(TARGET_COPY_OUT_VENDOR)/firmware/regulatory.db \
    $(DEVICE_PATH)/configs/wifi/regulatory.db.p7s:$(TARGET_COPY_OUT_VENDOR)/firmware/regulatory.db.p7s

# Boot control: Qualcomm's HAL (A/B attributes in the GPT)
PRODUCT_SOONG_NAMESPACES += \
    hardware/qcom-caf/bootctrl

PRODUCT_PACKAGES += \
    android.hardware.boot-service.qti \
    android.hardware.boot-service.qti.recovery

# A/B updates: update_engine writes the other slot (from Android, or from
# the recovery for adb sideload), update_verifier marks the slot successful
# after the first boot, and the dex files are compiled for the new system
# before the reboot
PRODUCT_PACKAGES += \
    checkpoint_gc \
    otapreopt_script \
    update_engine \
    update_engine_sideload \
    update_verifier

PRODUCT_PACKAGES_DEBUG += \
    update_engine_client

# The Updater app looks for builds in a JSON of local_manifests, the
# repository that pins the sources of each build and holds its release. Not
# a file of the release: GitHub serves those through a redirect, which the
# app does not follow for the JSON. One JSON per published build, named after
# its ro.build.version.incremental ({incr}): it offers the incremental
# package from that build when there is one, the full package otherwise
PRODUCT_SYSTEM_EXT_PROPERTIES += \
    lineage.updater.uri=https://raw.githubusercontent.com/linux-tab-p11/local_manifests/lineage-24.0/updater/{incr}.json

AB_OTA_POSTINSTALL_CONFIG += \
    RUN_POSTINSTALL_system=true \
    POSTINSTALL_PATH_system=system/bin/otapreopt_script \
    FILESYSTEM_TYPE_system=ext4 \
    POSTINSTALL_OPTIONAL_system=true

# Recovery: health HAL (battery for fastbootd) and fastboot HAL
PRODUCT_PACKAGES += \
    android.hardware.fastboot-service.example_recovery \
    android.hardware.health-service.example_recovery

# Recovery: USB gadget for adb and fastbootd, and the touch firmware, which
# ueventd looks for in /vendor/firmware (the vendor partition is not mounted)
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/rootdir/etc/init.recovery.j606l.rc:$(TARGET_COPY_OUT_RECOVERY)/root/init.recovery.j606l.rc \
    vendor/lenovo/j606l/proprietary/vendor/firmware/Himax_firmware.bin:$(TARGET_COPY_OUT_RECOVERY)/root/vendor/firmware/Himax_firmware.bin

# Bluetooth (hci_qca, HCI user channel)
PRODUCT_PACKAGES += \
    android.hardware.bluetooth-service.default \
    j606l-bdaddr

PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.bluetooth.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.bluetooth.xml \
    frameworks/native/data/etc/android.hardware.bluetooth_le.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.bluetooth_le.xml

# Profiles the Bluetooth stack starts: without them only GATT runs, and
# headphones pair but never connect ("No profiles")
PRODUCT_VENDOR_PROPERTIES += \
    bluetooth.profile.a2dp.source.enabled=true \
    bluetooth.profile.avrcp.target.enabled=true \
    bluetooth.profile.bas.client.enabled=true \
    bluetooth.profile.gatt.enabled=true \
    bluetooth.profile.hfp.ag.enabled=true \
    bluetooth.profile.hid.device.enabled=true \
    bluetooth.profile.hid.host.enabled=true \
    bluetooth.profile.map.server.enabled=true \
    bluetooth.profile.opp.enabled=true \
    bluetooth.profile.pan.nap.enabled=true \
    bluetooth.profile.pan.panu.enabled=true \
    bluetooth.profile.pbap.server.enabled=true

# Qualcomm userspace (linux-msm projects, see the local manifest). The
# protection domain mapper and the QRTR name service are in the kernel.
PRODUCT_PACKAGES += \
    tqftpserv \
    rmtfs

# Touchscreen, pen, USB host, tablet features
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/idc/himax-touchscreen.idc:$(TARGET_COPY_OUT_VENDOR)/usr/idc/himax-touchscreen.idc \
    $(DEVICE_PATH)/idc/himax-pen.idc:$(TARGET_COPY_OUT_VENDOR)/usr/idc/himax-pen.idc \
    frameworks/native/data/etc/android.hardware.touchscreen.multitouch.jazzhand.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.touchscreen.multitouch.jazzhand.xml \
    frameworks/native/data/etc/android.hardware.usb.host.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.usb.host.xml \
    frameworks/native/data/etc/android.hardware.usb.accessory.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.usb.accessory.xml \
    frameworks/native/data/etc/tablet_core_hardware.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/tablet_core_hardware.xml

# product and system_ext live inside system: keep init from looking for them as
# separate logical partitions (MountMissingSystemPartitions), as GSIs do
PRODUCT_PACKAGES += \
    gsi_skip_mount.cfg

# Init: the boot image holds the recovery, and for Android first stage init
# moves into first_stage_ramdisk, where it reads the fstab; the rest on vendor
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/rootdir/etc/fstab.j606l:$(TARGET_COPY_OUT_RECOVERY)/root/first_stage_ramdisk/fstab.j606l \
    $(DEVICE_PATH)/rootdir/etc/fstab.j606l:$(TARGET_COPY_OUT_VENDOR)/etc/fstab.j606l \
    $(DEVICE_PATH)/rootdir/etc/init.j606l.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/hw/init.j606l.rc \
    $(DEVICE_PATH)/rootdir/etc/init.j606l.usb.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/hw/init.j606l.usb.rc \
    $(DEVICE_PATH)/configs/usb/usb_compositions.conf:$(TARGET_COPY_OUT_ODM)/etc/usb_compositions.conf \
    $(DEVICE_PATH)/configs/usb/android.hardware.usb.gadget-service.qti-j606l.rc:$(TARGET_COPY_OUT_ODM)/etc/init/android.hardware.usb.gadget-service.qti-j606l.rc \
    $(DEVICE_PATH)/rootdir/etc/ueventd.j606l.rc:$(TARGET_COPY_OUT_VENDOR)/etc/ueventd.rc \
    $(DEVICE_PATH)/rootdir/bin/j606l-audio.sh:$(TARGET_COPY_OUT_VENDOR)/bin/j606l-audio.sh \
    $(DEVICE_PATH)/rootdir/bin/j606l-hw.sh:$(TARGET_COPY_OUT_VENDOR)/bin/j606l-hw.sh \
    $(DEVICE_PATH)/rootdir/bin/j606l-pm.sh:$(TARGET_COPY_OUT_VENDOR)/bin/j606l-pm.sh \
    $(DEVICE_PATH)/rootdir/bin/set_udc.sh:$(TARGET_COPY_OUT_VENDOR)/bin/set_udc.sh \
    $(DEVICE_PATH)/rootdir/bin/set_bdaddr.sh:$(TARGET_COPY_OUT_VENDOR)/bin/set_bdaddr.sh \
    $(DEVICE_PATH)/rootdir/bin/j606l-wlan.sh:$(TARGET_COPY_OUT_VENDOR)/bin/j606l-wlan.sh \
    $(DEVICE_PATH)/rootdir/bin/j606l-log.sh:$(TARGET_COPY_OUT_VENDOR)/bin/j606l-log.sh \
    $(DEVICE_PATH)/rootdir/bin/j606l-ct.sh:$(TARGET_COPY_OUT_VENDOR)/bin/j606l-ct.sh \
    $(DEVICE_PATH)/rootdir/bin/j606l-sensors.sh:$(TARGET_COPY_OUT_VENDOR)/bin/j606l-sensors.sh \
    $(DEVICE_PATH)/configs/sensors/sns_reg_config:$(TARGET_COPY_OUT_VENDOR)/etc/sensors/sns_reg_config

# Server of the files of the ADSP sensor hub (hexagonrpc/)
PRODUCT_PACKAGES += \
    hexagonrpcd

# Sensors HAL on the ADSP sensor hub (sensors/): BMI220 accelerometer and
# gyroscope, LTR578 light, TMF8801 proximity, and the hub's virtual sensors
PRODUCT_PACKAGES += \
    android.hardware.sensors-service.j606l \
    ssc-probe
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.sensor.accelerometer.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.accelerometer.xml \
    frameworks/native/data/etc/android.hardware.sensor.gyroscope.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.gyroscope.xml \
    frameworks/native/data/etc/android.hardware.sensor.light.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.light.xml \
    frameworks/native/data/etc/android.hardware.sensor.proximity.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.proximity.xml

# Memory: zram, no ashmem device on mainline (memfd). A system property:
# vendor_init may not set it
PRODUCT_SYSTEM_PROPERTIES += \
    sys.use_memfd=true

# FUSE passthrough: MediaProvider hands reads and writes of /storage/emulated
# to the kernel, which reaches the files on /data directly instead of going
# through its daemon. Needs CONFIG_FUSE_PASSTHROUGH_NOCAP (backing files
# without CAP_SYS_ADMIN, /sys/fs/fuse/features/fuse_passthrough). A system
# property as well
PRODUCT_SYSTEM_PROPERTIES += \
    persist.sys.fuse.passthrough.enable=true

# adb on by default: AdbService reads persist.sys.usb.config at boot (the
# gadget itself is set up by the gadget HAL, see init.j606l.usb.rc). adb asks
# for authorization (ro.adb.secure=1) unless WITH_ADB_INSECURE=true is in the
# build environment (vendor/lineage/config/common.mk). Debug mode: see
# init.j606l.rc (androidboot.j606l.debug, persist.vendor.j606l.debug)
PRODUCT_SYSTEM_DEFAULT_PROPERTIES += \
    persist.sys.usb.config=adb

# Proprietary firmware (private repository vendor/lenovo/j606l)
$(call inherit-product-if-exists, vendor/lenovo/j606l/j606l-vendor.mk)

# Linux Container Framework (vendor/linuxcontainer): Linux environments in
# containers for the apps
$(call inherit-product-if-exists, vendor/linuxcontainer/linuxcontainer.mk)
# The keyboard cover has no Meta key: the globe key (layout switch) is Meta
# for the Linux programs
PRODUCT_SYSTEM_EXT_PROPERTIES += \
    ro.linuxcontainer.meta_key=LANGUAGE_SWITCH
