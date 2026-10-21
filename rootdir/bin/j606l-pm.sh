#!/vendor/bin/sh
# Debug: suspend and sleep statistics in /data/local/tmp/j606l-pm.txt
# (setprop vendor.j606l.pmdump 1), readable from the adb shell, and experiments
# on what keeps the SoC awake (setprop vendor.j606l.pmcmd adsp-stop and so on).
F=/data/local/tmp/j606l-pm.txt

rproc() {
	for r in /sys/class/remoteproc/*; do
		[ "$(cat $r/name)" = $1 ] && echo $2 > $r/state
	done
}

case "$1" in
adsp-stop) rproc adsp stop; exit ;;
adsp-start) rproc adsp start; exit ;;
cdsp-stop) rproc cdsp stop; exit ;;
cdsp-start) rproc cdsp start; exit ;;
quiet-emul-*)
	# Emulated temperature of the quiet-therm zone in m°C, 0 to clear it
	for z in /sys/class/thermal/thermal_zone*; do
		case "$(cat $z/type)" in
		quiet-therm*) echo ${1#quiet-emul-} > $z/emul_temp ;;
		esac
	done
	exit ;;
esac

{
	echo "== $(date) uptime $(cat /proc/uptime)"
	cat /sys/power/wake_lock
	for f in /sys/power/suspend_stats/*; do echo "$f: $(cat $f)"; done
	cat /sys/kernel/debug/suspend_stats
	for f in /sys/kernel/debug/qcom_stats/*; do echo "== $f"; cat $f; done
	cat /sys/kernel/debug/qcom_rpm_master_stats/*
	cat /sys/kernel/debug/wakeup_sources
	cat /proc/interrupts
	dmesg | grep -i -e suspend -e resume -e wake -e PM: | tail -100
} > $F.new 2>&1
mv $F.new $F
chmod 644 $F
