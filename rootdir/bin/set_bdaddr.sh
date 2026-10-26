#! /vendor/bin/sh
# TB-J606L: factory Bluetooth address (ASCII xx:xx:xx:xx:xx:xx in bt_mac.bin
# of the persist partition). Without an address the WCN3990 stays
# "unconfigured" and the Bluetooth HAL waits forever for hci0.
F=/mnt/vendor/persist/bt_mac.bin
# Whatever happens, j606l-wlan.sh waits for this property to start the modem
trap '/vendor/bin/setprop vendor.j606l.bdaddr done' EXIT
M=$(/vendor/bin/tr -d '\0\r\n' < $F 2>/dev/null)
echo "$M" | /vendor/bin/grep -qE '^([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}$' || exit 0
i=0
while [ ! -e /sys/class/bluetooth/hci0 ] && [ $i -lt 100 ]; do
	/vendor/bin/sleep 0.1
	i=$((i + 1))
done
/vendor/bin/j606l-bdaddr "$M"
