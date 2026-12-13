#!/bin/bash
# TB710FU: i2c-qcom-cci races the camera-clock controller at boot.
#
# The DT has a genuine dependency cycle (cci@ac15/a16 <-> isp@acb6000).  CCI ends up
# going through the deferred-probe timeout path, and cci_reset() then waits on an IRQ
# that never comes because CAMCC is still settling -> "probe with driver i2c-qcom-cci
# failed with error -110".  With no CCI there is no I2C bus for the camera sensors, so
# libcamera finds zero cameras and every camera app says "未找到摄像头".
#
# Rebinding the CCI platform devices after CAMCC is up makes probe succeed; this was
# verified by hand (gc13a2 / ov13b10 / gc02m1 all identify afterwards).
set -u

DRV=/sys/bus/platform/drivers/i2c-qcom-cci
LOG_TAG=tb-cam-cci
log() { logger -t "$LOG_TAG" "$*"; echo "$*"; }

[ -d "$DRV" ] || { log "no $DRV (cci driver not loaded), nothing to do"; exit 0; }

# CAMCC must be bound first; wait for it rather than racing it again.
for i in $(seq 1 40); do
    [ -e /sys/bus/platform/drivers/camcc-sm8650/ade0000.clock-controller ] && break
    sleep 0.5
done

# Retry a few times: probe can still lose the race on a loaded boot.
ok=0
for attempt in $(seq 1 6); do
    for c in ac15000.cci ac16000.cci; do
        [ -e "$DRV/$c" ] && continue          # already bound
        echo "$c" > "$DRV/bind" 2>/dev/null
    done

    # Success criterion: both CCI controllers bound AND the sensor I2C clients present.
    n=0
    for c in ac15000.cci ac16000.cci; do [ -e "$DRV/$c" ] && n=$((n+1)); done
    sensors=$(ls /sys/bus/i2c/devices/ 2>/dev/null | grep -cE '^[0-9]+-00(39|36|37)$')
    if [ "$n" -eq 2 ] && [ "$sensors" -ge 3 ]; then ok=1; break; fi
    sleep 1
done

if [ "$ok" -eq 1 ]; then
    log "cci rebound ok (2/2 controllers, $sensors sensor clients)"
    exit 0
fi
log "cci rebind FAILED (controllers=$n sensors=$sensors)"
exit 1
