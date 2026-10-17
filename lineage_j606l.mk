# LineageOS for the Lenovo Tab P11 LTE (TB-J606L) on a mainline kernel

$(call inherit-product, $(SRC_TARGET_DIR)/product/core_64_bit_only.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/full_base.mk)

# Wi-Fi only for now: the modem (data, SMS, calls) comes later
$(call inherit-product, vendor/lineage/config/common_full_tablet_wifionly.mk)

$(call inherit-product, device/lenovo/j606l/device.mk)

PRODUCT_NAME := lineage_j606l
PRODUCT_DEVICE := j606l
PRODUCT_BRAND := Lenovo
PRODUCT_MODEL := TB-J606L
PRODUCT_MANUFACTURER := LENOVO
PRODUCT_CHARACTERISTICS := tablet
