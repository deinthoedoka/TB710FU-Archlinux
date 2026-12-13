#!/bin/bash
# collect_firmware.sh SUPER_IMG OUT_DIR   - clean-provenance firmware, no device root.
#
# Pull the device-specific blobs out of the readback `super.img` backup we already have, so
# the firmware tree handed to install_payload.sh comes from YOUR device rather than from a
# redistributed archive.  Locked-bootloader ZUXOS cannot do the adb+Magisk route
# (`su -c 'tar c /vendor/firmware_mnt/image'`), so unpacking the readback is the way in -
# and it never touches the tablet.
#
# Where the blobs actually live in a TB710FU super.img (verified against a retail device's
# readback on 2026-11-14 - partition names carry the A/B slot suffix, there is no bare
# "vendor"):
#
#   vendor_a/_b  ext4 without a journal, so `file` misreports it as "ext2"; debugfs reads
#                it fine.  firmware/ contains:
#                  gen70900_zap.mbn  (device-signed zap shader; gen71100_zap.mbn also there)
#                  vpu33_4v.mbn      (Iris VPU)
#                  novatek_ts_fw.bin (touch, renamed to novatek_nt36532_fw.bin below)
#                  aw882xx_acf.bin   (Awinic amp tuning)
#                firmware_mnt/ is an EMPTY directory in the raw image - at runtime it is a
#                mount point; the pd-mapper blobs live in the modem partition, not here.
#   modem_a/_b   FAT16 with image/:  NOT a dynamic partition - it lives outside
#                super.img in its own GPT partition, so hand the readback file to this
#                script as the third argument (or MODEM_IMG env), e.g. the modem_a.img
#                from the same 9008 readback as super.img.  image/ contains:
#                  adsp.mdt + adsp.b00..bNN, adsp_dtb.*, cdsp.*, cdsp_dtb.*  (PIL split)
#                  adspr/adsps/adspua/cdspr/battmgr .jsn                     (pd-mapper)
#                  kiwi/amss.bin                                             (WCN7850 WiFi)
#   The .mbn files are assembled from the device's own mdt+bXX split images: the mdt's
#   own bytes kept verbatim, every bXX placed at its p_offset, remaining gaps zeroed.
#   Deterministic merge of your device's own bytes - no blob is invented (verified
#   bit-identical to the form tb710fu-linux ships for adsp/adsp_dtb; cdsp may differ
#   marginally when your device carries a newer cdsp build, which is the point of
#   collecting from your own device).
#
# NOT on the device at all - do not look for them in super.img:
#   Lenovo-TB710FU-tplg.bin  the mainline ALSA AudioReach topology does not exist in any
#       Android partition (HyperOS keeps its audio topology inside the ADSP firmware and
#       ACDB; vendor/odm/modem/dsp were all swept).  It comes from the tb710fu-linux
#       project; hand it to this script via TPLG_SRC=<path-or-url>.  Stock v9:
#       md5 97f9ae34182118f3d7e885a3a08510ea, 17,260 bytes.  This script then patches
#       I2S_SINK -> TDM_SINK in place (the stock id makes the ADSP reject 8-slot TDM).
#   qcom/gen70900_{sqe,aqe}.fw, qcom/gmu_gen70900.bin, ath12k/WCN7850/hw2.0/{m3,board-2}.bin,
#   qca/hmtbtfw20.tlv, qca/hmtnv20.bin - provided by the linux-firmware package in the
#       rootfs (pacman), exactly like on any PC.
#
# Run in WSL2 (install: sudo apt-get install -y android-sdk-platform-tools-common
# simg2img p7zip-full e2fsprogs file python3).
set -euo pipefail
SUPER=${1:?usage: collect_firmware.sh SUPER_IMG OUT_DIR [MODEM_IMG]}
OUT=${2:?}
MODEM_IMG=${3:-${MODEM_IMG:-}}
WORK=$(mktemp -d); trap 'rm -rf "$WORK"' EXIT
G=$OUT/qcom/sm8650/xiaoxin/gt
mkdir -p "$G" "$OUT/qcom" "$OUT/qcom/sm8650" "$OUT/novatek" "$OUT/awinic" "$OUT/qca" \
       "$OUT/ath12k/WCN7850/hw2.0" "$OUT/tplg"

echo "== super.img"
RAW=$WORK/super.raw
if file "$SUPER" | grep -q "Android sparse image"; then
  command -v simg2img >/dev/null || { echo "!! need simg2img (apt install simg2img)"; exit 1; }
  simg2img "$SUPER" "$RAW"
else
  RAW=$SUPER                     # our readback is raw, not sparse
fi
command -v lpunpack >/dev/null || { echo "!! need lpunpack (apt install simg2img)"; exit 1; }
command -v 7z >/dev/null        || { echo "!! need 7z (apt install p7zip-full)"; exit 1; }

# lpunpack builds differ: some take the output as a file, some as a directory.  Handle both.
lp_get() {  # lp_get PART BASE - extract $PART from $RAW, echo the image path
  local part=$1 base=$2
  rm -rf "$base" "$base.img"
  if lpunpack --partition="$part" "$RAW" "$base.img" >/dev/null 2>&1; then
    # some builds write a file at the target, others create a target DIRECTORY and put
    # <partition>.img inside; -f (not -s) because -s is true for directories too
    if   [ -f "$base.img" ]          ; then echo "$base.img"           ; return 0
    elif [ -f "$base.img/$part.img" ]; then echo "$base.img/$part.img"; return 0
    fi
  fi
  return 1
}

echo "== vendor partition (vendor_a, fallback vendor_b)"
VIMG=$(lp_get vendor_a "$WORK/vendor") || VIMG=$(lp_get vendor_b "$WORK/vendor") || \
  { echo "!! vendor_a/vendor_b not found in super"; exit 1; }
V=$WORK/vendor; mkdir -p "$V/firmware"
if file "$VIMG" | grep -qi "erofs"; then
  command -v fsck.erofs >/dev/null || { echo "!! need erofs-utils (fsck.erofs)"; exit 1; }
  fsck.erofs --extract="$V" "$VIMG" >/dev/null
elif file "$VIMG" | grep -qiE "ext[234]"; then
  # journal-less ext4: `file` calls it "ext2", debugfs reads it either way
  for f in $(debugfs -R "ls /firmware" "$VIMG" 2>/dev/null | tr -s ' ' '\n'); do
    case "$f" in .|..|\(*) continue ;; esac
    echo "dump /firmware/$f $V/firmware/$f" >> "$WORK/dump-fw.txt"
  done
  debugfs -f "$WORK/dump-fw.txt" "$VIMG" >/dev/null 2>&1 || true
else
  echo "!! unrecognized vendor image: $(file "$VIMG")"; exit 1
fi
[ -n "$(find "$V/firmware" -maxdepth 1 -mindepth 1 -type f 2>/dev/null)" ] || \
  { echo "!! vendor /firmware extract produced nothing"; exit 1; }

# place a blob by basename, whatever vendor subdirectory it lives in
grab() {  # grab <basename> <relative dest inside OUT>
  local name=$1 dest=$2 src
  src=$(find "$V" -type f -name "$name" | head -1)
  [ -n "$src" ] || return 1
  install -m 0644 "$src" "$OUT/$dest"
  echo "   $dest  <- ${src#$V/}"
}

echo "== device-specific blobs from vendor (must exist)"
FAIL=""
for spec in \
  "gen70900_zap.mbn  qcom/sm8650/xiaoxin/gt/gen70900_zap.mbn" \
  "vpu33_4v.mbn      qcom/sm8650/xiaoxin/gt/vpu33_4v.mbn" \
  "aw882xx_acf.bin   aw882xx_acf.bin"
do
  set -- $spec
  grab "$1" "$2" || FAIL="$FAIL $1"
done
# renamed vendor file: the touch driver wants the nt36532 name
grab novatek_ts_fw.bin novatek/novatek_nt36532_fw.bin || FAIL="$FAIL novatek_ts_fw.bin"
# amp tuning: the driver wants both paths; vendor ships one file
if [ -f "$OUT/aw882xx_acf.bin" ]; then
  install -m 0644 "$OUT/aw882xx_acf.bin" "$OUT/awinic/aw88461_tb710fu.bin"
  echo "   awinic/aw88461_tb710fu.bin  <- aw882xx_acf.bin"
fi

echo "== modem partition image (FAT16, outside super - pass modem_a.img as arg 3)"
[ -n "$MODEM_IMG" ] || {
  cat <<EOF
!! the modem partition is not inside super.img (it is not a dynamic partition).
   Hand the readback file to this script:
     $0 "$SUPER" "$OUT" /path/to/modem_a.img
   (modem_a.img comes from the same 9008 readback as super.img)
EOF
  exit 1
}
[ -f "$MODEM_IMG" ] || { echo "!! modem image not found: $MODEM_IMG"; exit 1; }
MIMG=$MODEM_IMG
M=$WORK/modem
7z x "$MIMG" -o"$M" -y image >/dev/null || { echo "!! 7z could not extract the modem FAT image"; exit 1; }
[ -f "$M/image/adsp.mdt" ] || { echo "!! modem image/ has no adsp.mdt - unexpected layout"; exit 1; }

echo "== ADSP/CDSP: assemble .mbn from the device's own mdt+bXX split images"
python3 - "$M/image" "$G" <<'PY'
import struct, sys, os
src, dst = sys.argv[1], sys.argv[2]
for base in ("adsp", "adsp_dtb", "cdsp", "cdsp_dtb"):
    mdt = open(os.path.join(src, base + ".mdt"), "rb").read()
    e_phoff, = struct.unpack_from("<I", mdt, 28)
    e_phentsize, e_phnum = struct.unpack_from("<HH", mdt, 42)
    phdrs = [struct.unpack_from("<8I", mdt, e_phoff + i * e_phentsize)
             for i in range(e_phnum)]
    out = bytearray(max(p[1] + p[4] for p in phdrs))            # gaps stay zero
    out[:len(mdt)] = mdt                                        # mdt's own bytes, verbatim
    n = 0
    for i, p in enumerate(phdrs):                               # p_offset, p_filesz
        if not p[4]:
            continue
        seg = open(os.path.join(src, "%s.b%02d" % (base, i)), "rb").read()
        if len(seg) != p[4]:
            sys.exit("!! %s.b%02d: %d bytes, phdr says %d" % (base, i, len(seg), p[4]))
        out[p[1]:p[1] + p[4]] = seg
        n += 1
    open(os.path.join(dst, base + ".mbn"), "wb").write(bytes(out))
    print("   %s.mbn  <- %s.mdt + %d segment files" % (base, base, n))
PY

echo "== pd-mapper descriptors + WiFi amss (must exist)"
FAIL2=""
mspec() {  # mspec <modem image relpath> <dest inside OUT>
  [ -f "$M/image/$1" ] || { FAIL2="$FAIL2 $1"; return 0; }
  install -m 0644 "$M/image/$1" "$OUT/$2"
  echo "   $2  <- image/$1"
}
mspec adspr.jsn    qcom/sm8650/xiaoxin/gt/adspr.jsn
mspec adsps.jsn    qcom/sm8650/xiaoxin/gt/adsps.jsn
mspec adspua.jsn   qcom/sm8650/xiaoxin/gt/adspua.jsn
mspec cdspr.jsn    qcom/sm8650/xiaoxin/gt/cdspr.jsn
mspec battmgr.jsn  qcom/sm8650/xiaoxin/gt/battmgr.jsn
mspec kiwi/amss.bin ath12k/WCN7850/hw2.0/amss.bin

echo "== ALSA topology Lenovo-TB710FU-tplg.bin (not on the device - see header)"
TPLG_SRC=${TPLG_SRC:-}
TP="$OUT/qcom/sm8650/Lenovo-TB710FU-tplg.bin"
case "$TPLG_SRC" in
  "") cat <<EOF
!! Lenovo-TB710FU-tplg.bin does not exist in any Android partition: HyperOS keeps its
   audio topology inside the ADSP firmware and ACDB.  The mainline topology comes from
   the tb710fu-linux project - stock v9 md5 97f9ae34182118f3d7e885a3a08510ea, 17,260 B.
   Re-run with:  TPLG_SRC=/path/to/Lenovo-TB710FU-tplg.bin $0 "$SUPER" "$OUT" <modem_a.img>
EOF
     exit 1 ;;
  http*) curl -fL --retry 2 -o "$TP" "$TPLG_SRC" ;;
  *) install -m 0644 "$TPLG_SRC" "$TP" ;;
esac
GOT=$(md5sum "$TP" | cut -d' ' -f1)
[ "$GOT" = "97f9ae34182118f3d7e885a3a08510ea" ] || \
  echo "   note: md5 $GOT differs from stock v9 - fine if pre-patched or a newer rev"

# the topology must be the TDM variant: the stock one carries I2S_SINK 0x0700100A, which the
# ADSP rejects for 8-slot TDM + 4 amps. Patch it in place if it is still the stock id.
python3 - "$OUT/qcom/sm8650/Lenovo-TB710FU-tplg.bin" <<'PY'
import struct, sys
p = sys.argv[1]
d = bytearray(open(p, "rb").read())
old, new = struct.pack("<I", 0x0700100A), struct.pack("<I", 0x0700100E)
if d.count(old) == 1:
    d[d.find(old):d.find(old) + 4] = new
    open(p, "wb").write(d)
    print("topology: I2S_SINK -> TDM_SINK patched (%s)" % p)
elif d.count(new) == 1:
    print("topology: already TDM_SINK (%s)" % p)
else:
    sys.exit("!! topology has neither exactly one I2S_SINK nor one TDM_SINK id: %s" % p)
PY
cp "$OUT/qcom/sm8650/Lenovo-TB710FU-tplg.bin" "$OUT/Lenovo-TB710FU-tplg.bin"
cp "$OUT/qcom/sm8650/Lenovo-TB710FU-tplg.bin" "$OUT/tplg/Lenovo-TB710FU-tplg.bin"

echo "== provided by the linux-firmware package in the rootfs (not on this device):"
echo "   qcom/gen70900_sqe.fw qcom/gen70900_aqe.fw qcom/gmu_gen70900.bin"
echo "   ath12k/WCN7850/hw2.0/{m3,board-2}.bin"
echo "   qca/hmtbtfw20.tlv qca/hmtnv20.bin"

[ -z "$FAIL" ]  || { echo "!! missing from vendor:$FAIL";  exit 1; }
[ -z "$FAIL2" ] || { echo "!! missing from modem:$FAIL2";  exit 1; }
echo "== collected md5:"
( cd "$OUT" && find . -type f -exec md5sum {} + | sort -k2 )
