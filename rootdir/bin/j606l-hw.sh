#!/vendor/bin/sh
# Start ADSP and CDSP and rebind the video codec and the IPA: with the mainline
# kernel the firmware is requested at probe time, before /vendor is mounted.
for r in /sys/class/remoteproc/*; do
	case "$(cat $r/name)" in
	adsp|cdsp)
		[ "$(cat $r/state)" = running ] || echo start > $r/state ;;
	esac
done
# The V4L2 codec2 looks for codecs only among /dev/video0 to video9, which
# CAMSS (12 nodes) has already taken: unbind it while Venus binds, so that
# Venus gets video0 and video1
V=/sys/bus/platform/drivers/qcom-venus
C=/sys/bus/platform/drivers/qcom-camss
if [ -d $V ] && [ ! -e $V/5a00000.video-codec ]; then
	[ -e $C/5c11000.camss ] && echo 5c11000.camss > $C/unbind 2>/dev/null
	echo 5a00000.video-codec > $V/bind 2>/dev/null
	[ -d $C ] && echo 5c11000.camss > $C/bind 2>/dev/null
fi
I=/sys/bus/platform/drivers/ipa
[ -d $I ] && [ ! -e $I/5840000.ipa ] &&
	echo 5840000.ipa > $I/bind 2>/dev/null
# Touch: the controller has no flash and the driver requests the firmware only
# at probe time, before /vendor was mounted: rebind it in any case
H=/sys/bus/spi/drivers/himax-hx83102e
if [ -d $H ]; then
	[ -e $H/spi0.0 ] && echo spi0.0 > $H/unbind 2>/dev/null
	echo spi0.0 > $H/bind 2>/dev/null
fi
# Bluetooth: the WCN3990 initialises at probe time and without firmware hci0
# stays broken; rebind it now that /vendor/firmware/qca is readable
B=/sys/bus/serial/drivers/hci_uart_qca
if [ -d $B ] && [ -e $B/serial0-0 ]; then
	echo serial0-0 > $B/unbind 2>/dev/null
	echo serial0-0 > $B/bind 2>/dev/null
fi
# The GPU loads its firmware at the first open
for d in /dev/dri/renderD*; do
	[ -e $d ] && true < $d
done
# Android does not use the framebuffer console: unbind it from the display.
# DEBUG: kept for now, to read the kernel and init messages on the screen
[ "$(getprop vendor.j606l.keep_console)" = 0 ] &&
for v in /sys/class/vtconsole/vtcon*; do
	grep -q "frame buffer" $v/name 2>/dev/null && echo 0 > $v/bind
done
exit 0
