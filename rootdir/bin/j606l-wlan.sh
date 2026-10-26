#!/vendor/bin/sh
# TB-J606L: start order of Wi-Fi and Bluetooth on the WCN3990.
# If the Bluetooth side of the chip powers on or off while the modem
# initialises the Wi-Fi, the modem hangs and wlan0 never shows up. The kernel
# powers Bluetooth on at probe time, set_bdaddr reconfigures it (another setup
# and an automatic power off after 2 s) and the Bluetooth HAL powers it on
# again. So:
# 1. wait for set_bdaddr to finish, plus the time of the power off;
# 2. start tqftpserv and rmtfs, that is the modem;
# 3. wait for wlan0 (60 s at most), then start the Bluetooth HAL.
# Before the modem, give ath10k the factory Wi-Fi MAC (Intf0MacAddress= in
# wlan_mac.bin of the persist partition): the driver reads it when the Wi-Fi
# firmware of the modem is ready, and without it picks a random address.
P=/sys/module/ath10k_core/parameters/mac_address
# (tr before grep: the NUL bytes at the end of the file make grep treat it as binary)
M=$(/vendor/bin/tr -d '\r\0' < /mnt/vendor/persist/wlan_mac.bin 2>/dev/null |
	/vendor/bin/grep -m1 '^Intf0MacAddress=' | /vendor/bin/cut -d= -f2)
if [ -w $P ] && echo "$M" | /vendor/bin/grep -qE '^[0-9A-Fa-f]{12}$'; then
	echo "$M" | /vendor/bin/sed 's/../&:/g; s/:$//' > $P
fi
for i in $(/vendor/bin/seq 30); do
	[ "$(/vendor/bin/getprop vendor.j606l.bdaddr)" = done ] && break
	/vendor/bin/sleep 1
done
/vendor/bin/sleep 5
/vendor/bin/setprop vendor.j606l.modem start
for i in $(/vendor/bin/seq 60); do
	[ -e /sys/class/net/wlan0 ] && break
	/vendor/bin/sleep 1
done
/vendor/bin/sleep 2
/vendor/bin/setprop vendor.j606l.bt start
