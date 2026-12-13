#!/bin/sh
# TB710FU CPU scheduling package (2026-11-18) — no-reflash installer.
#
# Problem: the SoC is a cut-down Snapdragon 8 Gen 3. Firmware refuses to
# boot cpu1/2 (PSCI cpu_on -> -22, fused), leaving 1+4+1: cpu0 little
# (cap 216) + cpu3-6 mid (cap 803) + cpu7 prime (cap 1024). The scheduler
# itself is healthy (12 busy loops fill all 6 cores), but the single
# little core carries both the EAS packing workload AND the hottest
# interrupts (apps_rsc 3.3M, arm-smmu-context-fault 2.8M, ufshcd 662k
# counts on cpu0 in one boot) — the "one core struggles, the rest watch"
# feel. Interactive processes also had no uclamp/weight priority at all.
#
# Fix (userspace only, fully reversible):
#   1. tb-irq-affinity.service (boot oneshot): move the hot-but-not-
#      latency-critical IRQs (SMMU context fault, UFS, smp2p-adsp) from
#      cpu0 to the mid cluster 3-6. apps_rsc stays (rpmh voting path).
#   2. user@.service ExecStartPost -> tb-sched-cpuset: background.slice
#      cpuset 0,3-6, so file indexing / sync jobs never touch the prime
#      core. (The uclamp.min 20%/10% writes this slot used to do were
#      removed 2026-11-19: cgroup uclamp.min never took effect under
#      systemd — every ancestor sits at 0.00 and caps the child — and
#      per-task uclamp measured no benefit. See README.)
#   3. background.slice AllowedCPUs=0 3-6: file indexing / sync jobs
#      never run on the prime core; session.slice CPUWeight=300.
#   4. tb-sched-latency.service (boot oneshot): EEVDF base_slice_ns
#      2.1ms -> 0.5ms. The kernel scales the 0.7ms default by
#      (1 + ilog2(ncpus)) = 3x on this 6-core machine; under overcommit the
#      UI wakeup tail (>1ms) drops from 20% to 1-2% with zero throughput
#      loss (measured 2026-11-19, see README).
#
# Note: EAS is already the active policy here (CONFIG_ENERGY_MODEL=y,
# schedutil default, sched_energy_aware=1). Nothing in this package changes
# that; see README "EAS 现状" for the evidence.
#
# Baseline-agnostic like the other deploy/* packages: every target file
# is compared (cmp) first, only missing or differing files are replaced,
# replaced ones are backed up under /var/backups/tb710fu-sched/<stamp>/.
# Safe to re-run.
#
#   ./install.sh              install (needs root, run on the tablet)
#   DRY_RUN=1 ./install.sh    print the actions without touching anything

set -eu

PKG_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
FILES_DIR="$PKG_DIR/files"
BACKUP_ROOT=/var/backups/tb710fu-sched
STAMP=$(date +%Y%m%d-%H%M%S)
BACKUP_DIR=$BACKUP_ROOT/$STAMP
DRY=${DRY_RUN:-0}

ALARM=${SHELL_USER:-alarm}
ALARM_UID=$(id -u "$ALARM")
CG=/sys/fs/cgroup/user.slice/user-$ALARM_UID.slice/user@$ALARM_UID.service

say() { printf '%s\n' "$*"; }

run() {
    if [ "$DRY" = "1" ]; then
        say "  [dry-run] $*"
    else
        "$@"
    fi
}

place() {
    pkg=$1; target=$2; mode=$3
    if [ -e "$target" ] && cmp -s "$pkg" "$target"; then
        say "  up-to-date: $target"
        return 0
    fi
    if [ -e "$target" ]; then
        run mkdir -p "$BACKUP_DIR$(dirname "$target")"
        run cp -a "$target" "$BACKUP_DIR$target"
        say "  backup: $target"
    fi
    run install -Dm"$mode" "$pkg" "$target"
    say "  installed: $target"
}

user_systemctl() {
    cmd=$1
    run su "$ALARM" -s /bin/sh -c "XDG_RUNTIME_DIR=/run/user/$ALARM_UID eval systemctl --user $cmd"
}

[ "$(id -u)" = 0 ] || { say "请用 root 运行（ssh root@… 后执行）"; exit 1; }

say "== 1/7 校验补丁包完整性 =="
( cd "$PKG_DIR" && sha256sum -c SHA256SUMS --quiet ) && say "  SHA256SUMS 全部通过"

say "== 2/7 安装文件（仅替换有差异的） =="
place "$FILES_DIR/usr/local/sbin/tb-irq-affinity" \
      /usr/local/sbin/tb-irq-affinity 755
place "$FILES_DIR/usr/local/sbin/tb-sched-cpuset" \
      /usr/local/sbin/tb-sched-cpuset 755
place "$FILES_DIR/usr/local/sbin/tb-sched-latency" \
      /usr/local/sbin/tb-sched-latency 755

# 2026-11-19: the uclamp half of this package was a no-op under systemd.
# Remove it from devices that still carry the old script.
if [ -e /usr/local/sbin/tb-sched-ugclamp ]; then
    run mkdir -p "$BACKUP_DIR/usr/local/sbin"
    run cp -a /usr/local/sbin/tb-sched-ugclamp "$BACKUP_DIR/usr/local/sbin/"
    run rm -f /usr/local/sbin/tb-sched-ugclamp
    say "  removed legacy: /usr/local/sbin/tb-sched-ugclamp"
fi
place "$FILES_DIR/etc/systemd/system/tb-irq-affinity.service" \
      /etc/systemd/system/tb-irq-affinity.service 644
place "$FILES_DIR/etc/systemd/system/tb-sched-latency.service" \
      /etc/systemd/system/tb-sched-latency.service 644
place "$FILES_DIR/etc/systemd/system/user@.service.d/tb-sched.conf" \
      /etc/systemd/system/user@.service.d/tb-sched.conf 644
place "$FILES_DIR/etc/systemd/user/session.slice.d/tb-sched.conf" \
      /etc/systemd/user/session.slice.d/tb-sched.conf 644
place "$FILES_DIR/etc/systemd/user/background.slice.d/tb-sched.conf" \
      /etc/systemd/user/background.slice.d/tb-sched.conf 644

say "== 3/7 激活 IRQ 亲和 =="
run systemctl daemon-reload
if ! systemctl is-enabled --quiet tb-irq-affinity.service 2>/dev/null; then
    run systemctl enable tb-irq-affinity.service
fi
run systemctl restart tb-irq-affinity.service

say "== 4/7 激活 user slice 配置（不杀会话，用 set-property --runtime 立即生效） =="
user_systemctl "daemon-reload"
user_systemctl "set-property --runtime background.slice AllowedCPUs=0,3-6 CPUWeight=20"
user_systemctl "set-property --runtime session.slice CPUWeight=300"

say "== 5/7 清理旧 uclamp 残留 + 应用后台 cpuset =="
# The old package wrote session.slice 20% / app.slice 10%. Those values are
# inert (see README) but leave confusing residue behind — reset them.
for s in session app; do
    f="$CG/$s.slice/cpu.uclamp.min"
    if [ -e "$f" ] && [ "$(cat "$f")" != "0.00" ]; then
        run sh -c "printf '0.00\\n' > '$f'"
        say "  已清理 $s.slice cpu.uclamp.min"
    fi
done
run /usr/local/sbin/tb-sched-cpuset "$ALARM_UID"

say "== 6/7 应用 EEVDF 基础时间片（立即生效 + 开机自动） =="
if ! systemctl is-enabled --quiet tb-sched-latency.service 2>/dev/null; then
    run systemctl enable tb-sched-latency.service
fi
run systemctl restart tb-sched-latency.service
say "  base_slice_ns = $(cat /sys/kernel/debug/sched/base_slice_ns 2>/dev/null || echo missing)"

say "== 7/7 验证 =="
fail=0

# IRQ affinity
for pat in arm-smmu-context-fault ufshcd smp2p-adsp; do
    for irq in $(awk -v p="$pat" '$0 ~ p { sub(":.*", "", $1); print $1 }' /proc/interrupts); do
        got=$(cat /proc/irq/$irq/smp_affinity_list 2>/dev/null || echo missing)
        if [ "$got" = "3-6" ]; then
            say "  irq $irq ($pat): 3-6 ✓"
        else
            say "  警告: irq $irq ($pat) affinity=$got (managed irq 无法迁移属预期，其它为异常)"
        fi
    done
done

# uclamp residue must be gone (it never worked; leaving 20.00 behind only
# misleads the next person debugging this)
for s in session app; do
    v=$(cat "$CG/$s.slice/cpu.uclamp.min" 2>/dev/null || echo missing)
    say "  $s.slice cpu.uclamp.min = $v"
    [ "$v" = "0.00" ] || { say "  错误: 仍有 uclamp 残留（应为 0.00）"; fail=1; }
done
[ -e /usr/local/sbin/tb-sched-ugclamp ] && { say "  错误: 旧 tb-sched-ugclamp 仍存在"; fail=1; }

# background cpuset must exist and exclude the prime core
bc=$(cat "$CG/background.slice/cpuset.cpus" 2>/dev/null || echo missing)
say "  background.slice cpuset.cpus = $bc"
if [ "$bc" = "missing" ]; then
    say "  错误: cpuset.cpus 不存在（cpuset 控制器链没建成）"
    fail=1
elif [ "$bc" = "0,3-6" ]; then
    say "  （不含 cpu7 ✓）"
else
    # unusual value: only fail if it actually contains cpu7
    case ",$bc," in
        *",7,"*|*",7"|"7,"*|"7") say "  错误: background.slice 仍含 cpu7"; fail=1 ;;
        *) say "  警告: 值非预期但不含 cpu7" ;;
    esac
fi

sw=$(cat "$CG/session.slice/cpu.weight" 2>/dev/null || echo missing)
say "  session.slice cpu.weight = $sw"
[ "$sw" = "300" ] || fail=1

say "  tb-irq-affinity: $(systemctl is-active tb-irq-affinity.service) / $(systemctl is-enabled tb-irq-affinity.service)"
systemctl is-enabled --quiet tb-irq-affinity.service || fail=1

# EEVDF base slice
bs=$(cat /sys/kernel/debug/sched/base_slice_ns 2>/dev/null || echo missing)
say "  sched base_slice_ns = $bs"
if [ "$bs" = "500000" ]; then
    say "  （0.5ms，符合本包默认）"
else
    say "  警告: 期望 500000（/etc/default/tb-sched-latency 可覆盖）"
    fail=1
fi
say "  tb-sched-latency: $(systemctl is-active tb-sched-latency.service) / $(systemctl is-enabled tb-sched-latency.service)"
systemctl is-enabled --quiet tb-sched-latency.service || fail=1

if [ "$fail" = 1 ]; then
    say "存在验证失败项，请检查上方输出。"
    exit 1
fi

say ""
say "完成。行为语义："
say "  - SMMU fault / UFS / ADSP 中断走中核 3-6，小核 cpu0 只留给调度打包的任务"
say "  - 文件索引、日历同步等后台跑 0,3-6，永远不上超大核 cpu7"
say "  - 不再设 uclamp（2026-11-19 实测：cgroup uclamp.min 在 systemd 下不生效，per-task 也无收益）"
say "  - EEVDF 基础时间片 0.5ms（默认按 6 核算成 2.1ms）：超订负载下 UI 唤醒尾延迟 20% → 1-2%"
say "  - 注销重登后配置自动重挂（user@.service ExecStartPost），重启后由两个 drop-in 接管"
say "  - 回滚：/var/backups/tb710fu-sched/ 里有被替换文件的备份；"
say "    systemctl disable --now tb-irq-affinity tb-sched-latency + 删除对应 drop-in + daemon-reload 即可"
