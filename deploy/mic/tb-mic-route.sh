#!/bin/sh
# TB710FU internal microphone routing.
#
# Wiring (from stock HyperOS DTB + fakerUZI/tb710fu-repair-catalog):
#   built-in mic 1 -> AMIC1 -> wcd9395 ADC1 -> TX SWR_INPUT0 -> TX DEC0
#   built-in mic 2 -> AMIC3 -> wcd9395 ADC2 -> TX SWR_INPUT1 -> TX DEC1
#   both -> TX_AIF1_CAP Mixer -> TX_CODEC_DMA_TX_3 -> ADSP -> MultiMedia3 Capture
#
# The DTB capture dai-link must select SoundWire DAI 1 (`<&swr2 1>`): the
# wcd939x-sdw driver registers its first DAI as playback, capture starts at 1.
# With DAI 0 the codec powers up but the host capture side is never configured,
# so recording yields one startup transient and then pure digital silence.
set -u

# A speaker-only DTB has no capture link at all - nothing to do.
[ -d /proc/device-tree/sound/wcd-capture-dai-link ] || exit 0

card="LenovoTB710FU"
for _ in $(seq 1 90); do
    amixer -q -c "$card" sget 'ADC1 MUX' >/dev/null 2>&1 && break
    sleep 1
done
amixer -q -c "$card" sget 'ADC1 MUX' >/dev/null 2>&1 || {
    echo 'TB710FU microphone: ALSA card unavailable' >&2
    exit 1
}

set_mix() { amixer -q -c "$card" sset "$@" || true; }
cset() { amixer -q -c "$card" cset "$@" >/dev/null 2>&1 || true; }

# --- mic path 1: AMIC1 -> ADC1 -> TX SWR_INPUT0 -> TX DEC0 ---
set_mix 'ADC1 MUX' CH1_AMIC1
set_mix ADC1 12 on
set_mix ADC1_MIXER on
set_mix 'TX0 MODE' ADC_LP
set_mix 'TX DEC0 MUX' SWR_MIC
set_mix 'TX SMIC MUX0' SWR_MIC0
set_mix TX_DEC0 96
set_mix 'TX_AIF1_CAP Mixer DEC0' on

# --- mic path 2: AMIC3 -> ADC2 -> TX SWR_INPUT1 -> TX DEC1 ---
set_mix 'ADC2 MUX' CH2_AMIC3
set_mix ADC2 12 on
set_mix ADC2_MIXER on
set_mix 'TX1 MODE' ADC_LP
set_mix 'TX DEC1 MUX' SWR_MIC
set_mix 'TX SMIC MUX1' SWR_MIC1
set_mix TX_DEC1 96
set_mix 'TX_AIF1_CAP Mixer DEC1' on

# --- FE MultiMedia3 Capture -> BE TX_CODEC_DMA_TX_3 ---
set_mix 'MultiMedia3 Mixer TX_CODEC_DMA_TX_3' on

# --- headset/headphone (3.5mm-less tablet: USB-C / BT headset via WCD) ---
cset name='HPHL Switch' 1
cset name='HPHR Switch' 1

echo 'TB710FU internal microphones: AMIC1/AMIC3 -> DEC0/DEC1 ready'
