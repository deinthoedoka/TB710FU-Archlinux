#!/usr/bin/env bash
# Install the nine-key (T9) OSK prototype on the tb710fu tablet.
# Idempotent; nothing here touches boot partitions or the running shell.
set -euo pipefail

TABLET=${TABLET:-${1:?usage: $0 root@<tablet-ip>}}
SSH_OPTS=(-i "${TB_SSH_KEY:-$HOME/.ssh/id_ed25519}" -T -o RequestTTY=no
    -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null)
HERE=$(cd "$(dirname "$0")" && pwd)

echo "== 1/5 pushing OSK layout overlay"
ssh "${SSH_OPTS[@]}" "$TABLET" 'mkdir -p /home/alarm/.local/share/osk-layouts-9key'
scp -q -i "${TB_SSH_KEY:-$HOME/.ssh/id_ed25519}" -o StrictHostKeyChecking=no \
    -o UserKnownHostsFile=/dev/null \
    "$HERE/osk-overlay/zh-9key.json" \
    "$TABLET:/home/alarm/.local/share/osk-layouts-9key/"

echo "== 2/5 pushing environment.d overlay mapping"
ssh "${SSH_OPTS[@]}" "$TABLET" 'mkdir -p /home/alarm/.config/environment.d'
scp -q -i "${TB_SSH_KEY:-$HOME/.ssh/id_ed25519}" -o StrictHostKeyChecking=no \
    -o UserKnownHostsFile=/dev/null \
    "$HERE/env.d/osk-9key.conf" "$TABLET:/home/alarm/.config/environment.d/"

echo "== 3/5 checking tablet rime schemas"
# The tablet already ships Dvel's 「中文九键」 t9 schema (rime_ice based, same
# dictionary as 雾凇). We prefer it over bundling another dictionary set.
ssh "${SSH_OPTS[@]}" "$TABLET" '
    R=/home/alarm/.config/ibus/rime
    if [ -f "$R/t9.schema.yaml" ] && [ -f "$R/build/t9.prism.bin" ]; then
        echo "    found t9 schema + compiled prism, using it"
    else
        echo "    !! t9 schema or prism missing; install optional-clover manually"
        echo "    (see README-ninekey.md → 可选：四叶草九宫格)"
        exit 3
    fi
    grep -q "schema: t9" "$R/default.yaml" && echo "    t9 is in the schema list" \
        || echo "    warning: add \"- schema: t9\" to default.yaml schema_list"'

echo "== 3b/5 patching t9 schema (readable Pinyin under ibus-rime)"
# t9.schema.yaml lists t9_processor, a processor only Hamster/元书 ship.
# librime silently drops unknown processors, so without this Lua filter the
# preedit would show raw digits. Keep a backup, drop the patch in place.
ssh "${SSH_OPTS[@]}" "$TABLET" '
    R=/home/alarm/.config/ibus/rime
    [ -f "$R/t9.schema.yaml.bak-20261129" ] || cp "$R/t9.schema.yaml" "$R/t9.schema.yaml.bak-20261129"
'
scp -q -i "${TB_SSH_KEY:-$HOME/.ssh/id_ed25519}" -o StrictHostKeyChecking=no \
    -o UserKnownHostsFile=/dev/null \
    "$HERE/rime-patch/t9.custom.yaml" "$TABLET:/home/alarm/.config/ibus/rime/"
ssh "${SSH_OPTS[@]}" "$TABLET" 'chown alarm:alarm /home/alarm/.config/ibus/rime/t9.custom.yaml'

echo "== 3c/5 optional: four-leaf clover schema (skipped, t9 is preferred)"
if [ "${WITH_CLOVER:-0}" = "1" ]; then
    tar -C "$HERE/optional-clover" -cf - . | ssh "${SSH_OPTS[@]}" "$TABLET" \
        'tar -C /home/alarm/.config/ibus/rime -xf - && chown alarm:alarm /home/alarm/.config/ibus/rime/clover* /home/alarm/.config/ibus/rime/huayu.dict.yaml'
fi

echo "== 4/5 pushing the forked extension"
tar -C "$HERE/extension" -cf - . | ssh "${SSH_OPTS[@]}" "$TABLET" \
    'EXT=/home/alarm/.local/share/gnome-shell/extensions/tb-osk-ninekey@tb710fu; mkdir -p "$EXT" && tar -C "$EXT" -xf -'

echo "== 5/5 fixing ownership"
ssh "${SSH_OPTS[@]}" "$TABLET" '
    chown -R alarm:alarm /home/alarm/.local/share/osk-layouts-9key \
        /home/alarm/.config/environment.d \
        /home/alarm/.local/share/gnome-shell/extensions/tb-osk-ninekey@tb710fu
    ls -la /home/alarm/.local/share/osk-layouts-9key /home/alarm/.config/environment.d
'

cat <<'EOM'

Done. Next steps on the tablet:
  1. Log out and back in — Wayland must re-read environment.d so that
     G_RESOURCE_OVERLAYS reaches gnome-shell.
       echo $G_RESOURCE_OVERLAYS     # must show the /home/alarm path
  2. Enable this fork and DISABLE the plain v9.1 extension
     (both rewrite the candidate bar; never run them together):
       gnome-extensions disable ibus-osk-optimization@gnome.mmoe.work
       gnome-extensions enable  tb-osk-ninekey@tb710fu
  3. Switch the rime schema to 「中文九键」 (t9); the keyboard turns into 3x4
     digits automatically. For other rime schemas use the 「九」 button.
Rollback: see README-ninekey.md.
EOM
