#!/usr/bin/env python3
"""给 gnome-shell 的 libgvc.so 打「card 无 active_profile 时崩溃」的补丁。

背景
----
libgvc（GNOME 的 GVC，源自 libcvc）在 update_card() 里调
    gvc_mixer_card_set_profile (card, info->active_profile->name);
却没有检查 info->active_profile 是否为 NULL。libpulse 文档明确写了
pa_card_info.active_profile 可以是 NULL；PipeWire 的 pulse 兼容层在设备
还在初始化时就会这样上报。

本机的触发条件（100% 复现）：声卡只有 pro-audio profile 可用（平板没有
耳机孔，output:stereo-fallback 端口不可用），PipeWire 上报时
`n_sinks` 与实际 sink 数不一致，打出
    mod.protocol-pulse: card 50 port 0 profiles inconsistent (0 < 1)
同时 active_profile 为 NULL → gnome-shell 在 libgvc.so + 0xcaf8 处 SIGSEGV。

上游修复
--------
linuxmint/cinnamon-desktop#280（2026-11-02 合并）：
    -  is_default = (g_strcmp0 (pi.name, info->active_profile->name) == 0);
    +  is_default = (info->active_profile != NULL &&
    +                g_strcmp0 (pi.name, info->active_profile->name) == 0);
    -  gvc_mixer_card_set_profile (card, info->active_profile->name);
    +  if (info->active_profile != NULL)
    +          gvc_mixer_card_set_profile (card, info->active_profile->name);

Arch 的 gnome-shell 51.1-1 构建于 2026-10-15，早于该修复，所以没有带上。

二进制补丁
----------
只改 update_card 里「调 set_profile」这一小段（ARM64）：

  原：
    cae8: ldr  x1, [x27, #48]      ; x1 = info->active_profile
    caec: mov  x0, x19             ; x0 = card
    caf0: adrp x2, 0x3f000
    caf4: ldr  x2, [x2, #2328]     ; x2 = gvc_mixer_card_set_profile (GOT)
    caf8: ldr  x1, [x1]            ; x1 = active_profile->name   <-- 崩这里
    cafc: blr  x2
    cb00: cbnz w21, 0xd7c8         ; if (is_new) ...

  新：
    cae8: ldr  x1, [x27, #48]      ; 不变
    caec: cbz  x1, 0xcb04          ; ★ active_profile == NULL -> 跳过调用
    caf0: mov  x0, x19
    caf4: ldr  x1, [x1]            ; 安全：x1 已确认非空
    caf8: bl   0x91e8              ; ★ 直接 bl 本库内的 set_profile（省掉 adrp+ldr）
    cafc: nop
    cb00: cbnz w21, 0xd7c8         ; 不变

关键点：gvc_mixer_card_set_profile 是本库导出的函数（0x91e8），同一 .text 段内，
26 位相对 bl 直接可达，不需要经过 GOT —— 正好省出两条指令的空间放 cbz。
cb04 是 cbnz 两个分支的汇合点（0xd7c8 分支最后是 `b cb04`），跳过去是安全的。

用法
----
    python3 mklibgvc.py <输入的 libgvc.so> <输出路径>

幂等：如果检测到已经是补丁版，直接原样复制并提示。
"""
import hashlib
import struct
import sys

TEXT_FILE_OFF = 0x6740   # .text 段在文件中的偏移
TEXT_VADDR = 0x6740      # .text 段的虚拟地址（本库两者相同）
SET_PROFILE_SYM = 0x91e8  # gvc_mixer_card_set_profile 的地址

# (地址, 原始指令, 补丁指令)
PATCH_SITES = [0xcae8, 0xcaec, 0xcaf0, 0xcaf4, 0xcaf8, 0xcafc]

EXPECTED_ORIG = {
    0xcae8: 0xf9401b61,  # ldr x1, [x27, #48]
    0xcaec: 0xaa1303e0,  # mov x0, x19
    0xcaf0: 0xf0000182,  # adrp x2, 0x3f000
    0xcaf4: 0xf9448c42,  # ldr x2, [x2, #2328]
    0xcaf8: 0xf9400021,  # ldr x1, [x1]
    0xcafc: 0xd63f0040,  # blr x2
}

EXPECTED_PATCHED = {
    0xcae8: 0xf9401b61,
    0xcaec: 0xb40000c1,  # cbz x1, 0xcb04
    0xcaf0: 0xaa1303e0,  # mov x0, x19
    0xcaf4: 0xf9400021,  # ldr x1, [x1]
    0xcaf8: 0x97fff1bc,  # bl 0x91e8
    0xcafc: 0xd503201f,  # nop
}


def read_word(data, addr):
    off = TEXT_FILE_OFF + (addr - TEXT_VADDR)
    return struct.unpack("<I", data[off:off + 4])[0]


def write_word(data, addr, word):
    off = TEXT_FILE_OFF + (addr - TEXT_VADDR)
    data[off:off + 4] = struct.pack("<I", word)


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2

    src, dst = sys.argv[1], sys.argv[2]
    data = bytearray(open(src, "rb").read())
    # 复制一份用于「已是补丁版」的判定，避免元组化失败
    snapshot = bytes(data)

    current = {addr: read_word(snapshot, addr) for addr in PATCH_SITES}

    if current == EXPECTED_PATCHED:
        print("已是补丁版，无需重复打补丁")
        open(dst, "wb").write(snapshot)
        return 0

    if current != EXPECTED_ORIG:
        print("错误：目标位置指令与预期不符，拒绝打补丁。", file=sys.stderr)
        print("  实际：", {hex(k): hex(v) for k, v in current.items()}, file=sys.stderr)
        print("  期望：", {hex(k): hex(v) for k, v in EXPECTED_ORIG.items()}, file=sys.stderr)
        print("（gnome-shell 版本可能已变，请重新分析）", file=sys.stderr)
        return 1

    for addr, word in EXPECTED_PATCHED.items():
        write_word(data, addr, word)

    # 校验
    result = bytes(data)
    after = {addr: read_word(result, addr) for addr in PATCH_SITES}
    assert after == EXPECTED_PATCHED, "补丁写入校验失败"
    assert len(result) == len(snapshot), "文件长度改变"

    # 只应有 19 个字节变化，且都在补丁区间
    diffs = [i for i in range(len(result)) if result[i] != snapshot[i]]
    lo, hi = 0xcaec, 0xcaff
    assert all(lo <= d <= hi for d in diffs), f"意外字节改动: {[hex(d) for d in diffs]}"

    # bl 偏移自检
    w = read_word(result, 0xcaf8)
    off = w & 0x3FFFFFF
    if off & (1 << 25):
        off -= (1 << 26)
    assert 0xcaf8 + off * 4 == SET_PROFILE_SYM, "bl 目标校验失败"

    open(dst, "wb").write(result)
    print("补丁已生成：%s" % dst)
    print("  原始 sha256: %s" % hashlib.sha256(snapshot).hexdigest())
    print("  补丁 sha256: %s" % hashlib.sha256(result).hexdigest())
    print("  改动字节数: %d（全部落在 0x%x..0x%x）" % (len(diffs), lo, hi))
    return 0


if __name__ == "__main__":
    sys.exit(main())
