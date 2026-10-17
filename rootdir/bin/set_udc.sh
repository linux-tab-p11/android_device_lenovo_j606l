#! /vendor/bin/sh
# USB controller of the TB-J606L (DWC3 of the SM6115)
setprop vendor.usb.controller $(/vendor/bin/ls /sys/class/udc/ | /vendor/bin/grep 4e00000)
