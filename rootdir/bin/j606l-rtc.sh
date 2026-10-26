#!/vendor/bin/sh
# The PM6125 RTC is read-only for Linux (the firmware owns it): the real time
# is the RTC plus an offset saved in /data.
#   restore: at boot, set the system time from RTC + offset
#   save:    save the offset (at shutdown)
#   watch:   save the offset every minute if the system time has changed
F=/data/vendor/rtc/offset
# Readable by the restore at boot too (root, group system)
umask 007
R=/sys/class/rtc/rtc0/since_epoch

offset() {
	echo $(($(date +%s) - $(cat $R)))
}

save() {
	o=$(offset)
	old=$(cat $F 2>/dev/null)
	d=$((o - ${old:-0}))
	# Only real changes of the time, not the one second drift between readings
	if [ -z "$old" ] || [ $d -gt 2 ] || [ $d -lt -2 ]; then
		echo $o > $F.new && mv $F.new $F
	fi
}

case "$1" in
restore)
	o=$(cat $F 2>/dev/null)
	if [ -n "$o" ]; then
		date -u -s @$(($(cat $R) + o)) > /dev/null
	fi
	;;
save)
	save
	;;
watch)
	chmod 0660 $F 2>/dev/null
	while :; do
		save
		sleep 60
	done
	;;
esac
