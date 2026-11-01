#!/vendor/bin/sh
# Files of the ADSP sensor hub (SSC), served over FastRPC by hexagonrpcd:
# - the registry with the factory calibrations, copied once from persist
#   (read-only there, and the DSP writes to it);
# - sns_reg.conf from the stock vendor;
# - no raw configurations: the DSP would parse them again at every boot
#   (a minute awake) without being able to save the result;
# - the SoC data the stock exposes in /sys/devices/soc0: SM6115 (id 444) on
#   an "IDP" board, as the Lenovo device tree says.
# Without hexagonrpcd the SSC waits for these files forever and the ADSP
# never power collapses (no vmin).
R=/data/vendor/hexagonrpc

mkdir -p $R/sensors $R/socinfo
rm -rf $R/sensors/config
ln -sfn /vendor/etc/sensors/sns_reg_config $R/sensors/sns_reg.conf
# Also when empty: a copy attempted before persist was mounted left an empty
# directory, and without the registry the SSC exposes no sensor at all
if [ -z "$(ls -A $R/sensors/registry 2>/dev/null)" ]; then
	rm -rf $R/sensors/registry
	cp -r /mnt/vendor/persist/sensors/registry/registry $R/sensors/registry ||
		mkdir -p $R/sensors/registry
fi
echo IDP > $R/socinfo/hw_platform
echo Unknown > $R/socinfo/platform_subtype
echo 3 > $R/socinfo/platform_subtype_id
echo 65536 > $R/socinfo/platform_version
echo 444 > $R/socinfo/soc_id
echo 1.0 > $R/socinfo/revision

exec /vendor/bin/hexagonrpcd -f /dev/fastrpc-adsp -d adsp -s -R $R
