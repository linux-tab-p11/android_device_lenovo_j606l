#!/vendor/bin/sh
# Debug: save logs and state to /metadata/j606l-log (mounted by the first stage) every 5 s for 10 minutes,
# to read them later from Linux (metadata partition) when adb does not work: Linux cannot read the encrypted /data.
# /metadata is small (16 MiB) and also used by vold and aconfig: about 3.5 MB of logs at most.
D=${1:-/metadata/j606l-log}
mkdir -p $D
i=0
while [ $i -lt 120 ]; do
	cat /sys/fs/selinux/enforce > $D/enforce 2>&1
	dmesg 2>&1 | tail -c 1500000 > $D/dmesg.txt
	/system/bin/logcat -d -b all 2>&1 | tail -c 1500000 > $D/logcat.txt
	getprop > $D/props.txt 2>&1
	ps -A -o PID,USER,LABEL,STAT,NAME > $D/ps.txt 2>&1
	ls -l /sys/class/udc /config/usb_gadget/g1/configs/b.1 > $D/usb.txt 2>&1
	cat /sys/kernel/debug/dri/1/state > $D/drm-state.txt 2>&1
	cat /sys/class/vtconsole/vtcon*/bind > $D/vtcon.txt 2>&1
	P=$(pidof android.hardware.bluetooth-service.default)
	if [ -n "$P" ]; then
		/system/bin/debuggerd -b $P > $D/bt-hal-stack.txt 2>&1
		for t in /proc/$P/task/*; do
			echo "== $t $(cat $t/comm) $(cat $t/wchan)"; cat $t/stack
		done > $D/bt-hal-kstack.txt 2>&1
	fi
	ls /sys/kernel/debug/bluetooth/hci0 > $D/bt-hci0.txt 2>&1
	# Stacks of the processes that hold up the start of the framework (every 30 s)
	if [ $((i % 6)) = 3 ]; then
		for n in audioserver system_server; do
			for p in $(pidof $n); do
				echo "######## $n $p"
				/system/bin/debuggerd -b $p
			done
		done > $D/stacks.txt 2>&1
		for s in vendor.audio-hal-aidl vendor.audio-effect-hal-aidl; do
			p=$(getprop init.svc_debug_pid.$s)
			[ -n "$p" ] && { echo "######## $s $p"; /system/bin/debuggerd -b $p; }
		done >> $D/stacks.txt 2>&1
	fi
	# Service crashes: the two latest tombstones, if /data is mounted
	rm -rf $D/tombstones
	mkdir -p $D/tombstones
	for t in $(ls -t /data/tombstones/tombstone_* /data/vendor/tombstones/*/* 2>/dev/null | head -2); do
		head -c 200000 $t > $D/tombstones/${t##*/}
	done
	ls -la /data /data/system /data/tombstones > $D/data-ls.txt 2>&1
	echo $i > $D/count
	# Survives a forced power off too
	sync
	# copy readable from adb (adb pull /data/local/tmp/j606l-log)
	if [ -d /data/local/tmp ]; then
		mkdir -p /data/local/tmp/j606l-log
		cp $D/* /data/local/tmp/j606l-log/ 2>/dev/null
		chmod -R a+rX /data/local/tmp/j606l-log
	fi
	sync
	# SELinux denials: logd-auditctl limits audit messages to 5 per second once
	# the boot completes, and the rest are lost; lift the limit while the
	# policy is being written (every time: logd-auditctl may come after us)
	[ "$(getprop sys.boot_completed)" = 1 ] && /system/bin/auditctl -r 0
	sleep 5
	i=$((i + 1))
done
