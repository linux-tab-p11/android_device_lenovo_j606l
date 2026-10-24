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
cycles-*)
	# Suspend cycles driven from here, with a wake lock so that Android does not
	# suspend the system again before the script resumes: screen off, s2idle
	# until the RTC alarm, screen on with the power key (events written to its
	# evdev node, like a real press); logs the backlight, USB and errors
	L=/data/local/tmp/j606l-cycles.txt
	R=/sys/class/rtc/rtc0/wakealarm
	B=/sys/class/backlight/sgm37604a
	K=
	for e in /sys/class/input/event*; do
		[ "$(cat $e/device/name)" = pm8941_pwrkey ] && K=/dev/input/${e##*/}
	done
	power() {
		sendevent $K 1 116 1
		sendevent $K 0 0 0
		sleep 0.2
		sendevent $K 1 116 0
		sendevent $K 0 0 0
	}
	echo j606l_cycles > /sys/power/wake_lock
	echo "== $(date) ${1#cycles-} cycles, key $K" >> $L
	i=0
	while [ $i -lt ${1#cycles-} ]; do
		[ "$(cat $B/bl_power)" = 0 ] && power
		sleep 3
		echo 0 > $R
		echo +15 > $R
		t0=$(cat /proc/uptime)
		echo mem > /sys/power/state
		r=$?
		sleep 1
		power
		sleep 5
		echo "$(date +%T) cycle $i mem=$r since=${t0%% *} bl=$(cat $B/actual_brightness)/$(cat $B/brightness) bl_power=$(cat $B/bl_power) udc=$(cat /sys/class/udc/*/state) err=$(dmesg | grep -c 'failed to enable backlight')" >> $L
		chmod 644 $L
		i=$((i + 1))
	done
	echo j606l_cycles > /sys/power/wake_unlock
	exit ;;
rtc-test)
	# Does the RTC alarm fire? With the system awake, in 5 s
	L=/data/local/tmp/j606l-rtc-test.txt
	R=/sys/class/rtc/rtc0/wakealarm
	{
		grep pm8xxx_rtc_alarm /proc/interrupts
		echo 0 > $R
		echo +5 > $R
		echo "write: $?"
		grep -e alrm_time -e alarm_IRQ /proc/driver/rtc
		sleep 8
		grep pm8xxx_rtc_alarm /proc/interrupts
		grep -e alarm_IRQ -e alrm_pending /proc/driver/rtc
		dmesg | grep -i -e rtc -e spmi | tail -5
	} > $L 2>&1
	chmod 644 $L
	exit ;;
trace-on)
	# I2C events (core and geni) in the ftrace buffer
	T=/sys/kernel/tracing
	echo 0 > $T/tracing_on
	echo 8192 > $T/buffer_size_kb
	echo > $T/trace
	for e in i2c/i2c_write i2c/i2c_reply i2c/i2c_result qcom_geni_i2c; do
		echo 1 > $T/events/$e/enable
	done
	echo 1 > $T/tracing_on
	exit ;;
trace-dump)
	cat /sys/kernel/tracing/trace > /data/local/tmp/j606l-trace.txt
	chmod 644 /data/local/tmp/j606l-trace.txt
	exit ;;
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
	# PSCI domains: the system domain (state with the RPM notified through the
	# MPM) and the clusters, to see how deep the APSS gets in suspend
	for d in /sys/kernel/debug/pm_genpd/power-domain-*; do
		echo "== $d"
		cat $d/idle_states $d/total_idle_time $d/current_state 2>&1
	done
	grep -h . /sys/devices/system/cpu/cpu[04]/cpuidle/state*/name /sys/devices/system/cpu/cpu[04]/cpuidle/state*/usage 2>&1
	# Who leaves votes in the RPM sleep set: domain levels (vddcx, vddmx and
	# who asks for them), regulators, clocks still prepared or enabled.
	# The clocks one by one: clk_summary would turn some of them back on
	# Last votes sent to the RPM, now and in the last suspend (kernel with
	# the table in smd-rpm.c)
	echo "== qcom_smd_rpm_votes"
	cat /sys/kernel/debug/qcom_smd_rpm_votes
	echo "== pm_genpd_summary"
	cat /sys/kernel/debug/pm_genpd/pm_genpd_summary
	echo "== regulator_summary"
	cat /sys/kernel/debug/regulator/regulator_summary
	echo "== clocks on (name prepare enable)"
	for c in /sys/kernel/debug/clk/*/; do
		p=$(cat $c/clk_prepare_count 2>/dev/null)
		e=$(cat $c/clk_enable_count 2>/dev/null)
		[ "$p" != 0 -o "$e" != 0 ] && echo "$(basename $c) $p $e"
	done
	cat /sys/kernel/debug/wakeup_sources
	cat /proc/interrupts
	dmesg | grep -i -e suspend -e resume -e wake -e PM: | tail -100
} > $F.new 2>&1
mv $F.new $F
chmod 644 $F
