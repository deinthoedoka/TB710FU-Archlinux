#!/bin/bash
# Build the tb_pd_restart out-of-tree probe module against the TB710FU kernel tree.
set -euo pipefail
D="$(cd "$(dirname "$0")" && pwd)"
K="${K:-/path/to/linux-7.2.6}"
B="/tmp/tb-pd-build"
export PATH="$HOME/tb710fu-build-tools:$PATH"
rm -rf "$B"; mkdir -p "$B"
# Kbuild requires underscores in the object/source name.
cp "$D/tb-pd-restart.c" "$B/tb_pd_restart.c"
cat > "$B/Makefile" <<'EOF'
obj-m += tb_pd_restart.o
EOF
make -C "$K" M="$B" ARCH=arm64 LLVM=1 CROSS_COMPILE=aarch64-linux-gnu- \
     KBUILD_MODPOST_WARN=1 modules
echo "== built =="
ls -la "$B"/tb_pd_restart.ko
modinfo "$B"/tb_pd_restart.ko | grep -E "^name|^vermagic|^depends"
