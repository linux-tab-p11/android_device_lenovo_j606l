# LineageOS for the Lenovo Tab P11 LTE (TB-J606L) on a mainline kernel

$(call inherit-product, $(SRC_TARGET_DIR)/product/core_64_bit_only.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/full_base.mk)

# Telephony, without rild: the radio HAL is ours (device.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/telephony_system.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/telephony_system_ext.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/telephony_product.mk)
$(call inherit-product, vendor/lineage/config/common_full_tablet.mk)

$(call inherit-product, device/lenovo/j606l/device.mk)

PRODUCT_NAME := lineage_j606l
PRODUCT_DEVICE := j606l
PRODUCT_BRAND := Lenovo
PRODUCT_MODEL := TB-J606L
PRODUCT_MANUFACTURER := LENOVO
PRODUCT_CHARACTERISTICS := tablet
