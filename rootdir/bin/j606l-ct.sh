#!/vendor/bin/sh
# Linux (Alpine) container on Android: its own mount/uts/ipc/pid namespaces,
# network shared with Android, OpenRC as init. Start and stop from the adb shell:
#   setprop vendor.j606l.ct start    /    setprop vendor.j606l.ct stop
# The first start extracts /data/local/tmp/ct-alpine.tar.gz (adb push) to /data/ct/alpine.
CT=/data/ct/alpine
TAR=/data/local/tmp/ct-alpine.tar.gz
LOG=/data/local/tmp/j606l-ct.log

mkdir -p /data/ct
exec >> $LOG 2>&1
chmod 644 $LOG
echo "=== $(date) start"

# A new archive in /data/local/tmp replaces the rootfs (adb push to update)
if [ -f $TAR ] || [ ! -f $CT/bin/busybox ]; then
	[ -f $TAR ] || { echo "missing $TAR"; exit 1; }
	rm -rf $CT
	mkdir -p $CT
	tar -xzpf $TAR -C $CT || exit 1
	chown -R 1000:100 $CT/home/user
	rm -f $TAR
	echo "rootfs extracted"
fi

# Second stage, in the new namespaces: mount what is needed and hand over to
# OpenRC. The mounts use the busybox of the container (through the musl loader
# of the rootfs): toybox mount cannot change the propagation without /etc/fstab.
exec unshare -m -u -i -p -f /vendor/bin/sh -c '
	CT='$CT'
	M="$CT/lib/ld-musl-aarch64.so.1 $CT/bin/busybox mount"
	set -ex
	$M --make-rprivate /
	$M --bind $CT $CT
	# /data is nosuid: the container needs setuid (sudo), on this bind only
	$M -o remount,bind,suid $CT
	$M -t proc proc $CT/proc
	$M -t sysfs -o ro sysfs $CT/sys
	$M -t cgroup2 cgroup2 $CT/sys/fs/cgroup || true
	$M -t tmpfs -o mode=755,nosuid tmpfs $CT/dev
	for n in null zero full random urandom tty; do
		touch $CT/dev/$n
		$M --bind /dev/$n $CT/dev/$n
	done
	mkdir -p $CT/dev/pts $CT/dev/shm
	$M -t devpts -o newinstance,ptmxmode=0666,mode=620,gid=5 devpts $CT/dev/pts
	ln -s pts/ptmx $CT/dev/ptmx
	ln -s /proc/self/fd $CT/dev/fd
	$M -t tmpfs -o mode=1777,nosuid,nodev tmpfs $CT/dev/shm
	$M -t tmpfs -o mode=755,nosuid,nodev tmpfs $CT/run
	$M -t tmpfs -o mode=1777,nosuid,nodev tmpfs $CT/tmp
	hostname j606l-ct
	# pivot_root, not chroot: the rootfs must be the root of the mount
	# namespace, or setns() (lxc-attach, nsenter) goes back to the one of Android
	B="$CT/lib/ld-musl-aarch64.so.1 $CT/bin/busybox"
	mkdir -p $CT/.oldroot
	cd $CT
	$B pivot_root . .oldroot
	exec /lib/ld-musl-aarch64.so.1 /bin/busybox sh -c "/bin/busybox umount -l /.oldroot && exec /sbin/init"
'
