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
for i in $(/vendor/bin/seq 30); do
	[ "$(/vendor/bin/getprop init.svc.set_bdaddr)" = stopped ] && break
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
