#!/vendor/bin/sh
# Fixed audio routing, in place of the Linux UCM profile
# (ucm2 Lenovo/TB-J606L/HiFi.conf): the tinyalsa HAL only opens the PCMs,
# the mixer controls stay as set here.
#   PCM 0 (MultiMedia1) -> primary TDM -> four aw88258 (speakers)
#   PCM 2 (MultiMedia3) <- WCD9370 AMIC1/AMIC3 (microphones)
#   PCM 1 (MultiMedia2) <- DBMD8 on the secondary MI2S (microphones with AEC)

# The card shows up once the ADSP has started (j606l-hw.sh)
i=0
while [ ! -e /dev/snd/controlC0 ] && [ $i -lt 60 ]; do
	sleep 1
	i=$((i + 1))
done

m() { /vendor/bin/tinymix -D 0 "$@" || echo "tinymix $*: failed"; }

# Verbo HiFi
m "PRIMARY_TDM_RX_0 Audio Mixer MultiMedia1" 1
m "MultiMedia3 Mixer TX_CODEC_DMA_TX_3" 1
m "MultiMedia2 Mixer SEC_MI2S_TX" 1

# Speakers: Android does the volume, the amplifiers stay at 0 dB.
# The ACF gives the top speakers slots 2-3, empty with a stereo stream:
# all four on slots 0-1. The audio HAL picks the channel of each one
# by the rotation (ro.hardware.audio.tinyalsa.rotation_controls)
for n in 0 1 2 3; do
	m "Speaker $n Playback Volume" 191
	m "Speaker $n RX Slots" 3
done

# Microphones (Mic device and BootSequence of the profile)
m "ADC2 MUX" INP3
m "ADC1 Volume" 12
m "ADC2 Volume" 12
m "TX DEC0 MUX" SWR_MIC
m "TX SMIC MUX0" SWR_MIC0
m "TX DEC1 MUX" SWR_MIC
m "TX SMIC MUX1" SWR_MIC4
m "TX_AIF1_CAP Mixer DEC0" 1
m "TX_AIF1_CAP Mixer DEC1" 1
m "ADC1_MIXER Switch" 1
m "ADC2_MIXER Switch" 1
m "ADC1 Switch" 1
m "ADC2 Switch" 1
m "TX_DEC0 Volume" 102
m "TX_DEC1 Volume" 102

# Final state, for debugging
/vendor/bin/tinymix -D 0 > /data/vendor/j606l-audio/mixer.txt 2>&1
chmod 0644 /data/vendor/j606l-audio/mixer.txt
