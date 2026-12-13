#!/usr/bin/env python3
"""TB710FU 手电筒 D-Bus 守护进程（支持亮度分级）

接口 org.tb710fu.Torch1 / 路径 /org/tb710fu/Torch1：
  SetEnabled(b)                 -> 开关（沿用上次亮度）
  GetState()                    -> (b enabled, u brightness)
  SetBrightness(u 0..255)       -> 设亮度；>0 时自动点亮，=0 时熄灭
  GetBrightnesses()             -> u[] 可选档位
  signal Changed(b, u)

设计要点：
- 亮度上限来自 LED 的 max_brightness（实测 255 = 200mA 总 torch 电流，即 led-max-microamp）。
  档位按 12.5mA/通道 × 2 通道的硬件步进给出，避免无效值。
- 60 秒自动熄灭（与上游行为一致）：防止忘记关灯耗电/烫手。重复开启不续期。
- flash_fault 非空时拒绝点亮，避免在硬件故障态上继续加电。
- 退出时无条件关灯（systemd ExecStopPost 也会兜一层）。
"""
import os
import signal
import sys
import time
from gi.repository import Gio, GLib

LED = "/sys/class/leds/tb710fu:flash:rear"
IFACE = "org.tb710fu.Torch1"
PATH = "/org/tb710fu/Torch1"
INTROSPECTION = """
<node>
  <interface name="org.tb710fu.Torch1">
    <method name="SetEnabled">
      <arg type="b" direction="in"/>
    </method>
    <method name="GetState">
      <arg type="b" direction="out"/>
      <arg type="u" direction="out"/>
    </method>
    <method name="SetBrightness">
      <arg type="u" direction="in"/>
    </method>
    <method name="GetBrightness">
      <arg type="u" direction="out"/>
    </method>
    <method name="GetBrightnesses">
      <arg type="au" direction="out"/>
    </method>
    <signal name="Changed">
      <arg type="b"/>
      <arg type="u"/>
    </signal>
  </interface>
</node>
"""

AUTO_OFF_SEC = 60


def read_attr(name, default=""):
    try:
        with open(os.path.join(LED, name)) as f:
            return f.read().strip()
    except OSError:
        return default


class Torch:
    def __init__(self):
        self.max_br = int(read_attr("max_brightness", "255") or 255)
        # 默认亮度：上限的 1/2（约 100mA），够亮又不刺眼
        self.brightness = max(1, self.max_br // 2)
        self.enabled = False
        self.deadline = None
        self.fault = ""
        # 硬性关闭一次，清理上次异常退出留下的状态
        self._write(0)

    # ---- 硬件 ----
    def _write(self, value):
        try:
            with open(os.path.join(LED, "brightness"), "w") as f:
                f.write(str(int(value)))
            return True
        except OSError as e:
            self.fault = f"write failed: {e}"
            return False

    def _hw_fault(self):
        return read_attr("flash_fault")

    def brightnesses(self):
        """按硬件 12.5mA/通道 × 2 通道（25mA）的步进给出档位。"""
        step = max(1, self.max_br // 8)
        vals = [step * i for i in range(1, 9)]
        return [v for v in vals if v <= self.max_br]

    # ---- 状态 ----
    def state(self):
        self._expire()
        return self.enabled, (self.brightness if self.enabled else 0)

    def _expire(self):
        if self.enabled and self.deadline is not None and time.monotonic() >= self.deadline:
            self.off()

    def on(self):
        fault = self._hw_fault()
        if fault:
            raise RuntimeError(f"flash_fault: {fault}")
        if not self._write(self.brightness):
            raise RuntimeError(self.fault)
        self.enabled = True
        self.deadline = time.monotonic() + AUTO_OFF_SEC

    def off(self):
        self._write(0)
        self.enabled = False
        self.deadline = None

    def set_enabled(self, enabled):
        if enabled:
            self.on()
        else:
            self.off()

    def set_brightness(self, value):
        value = max(1, min(int(value), self.max_br))
        self.brightness = value
        if self.enabled:
            self.on()          # 重写硬件值并重置 60s 计时
        else:
            self.on()          # 用户拖滑块即视为要亮


class TorchDaemon:
    """用 Gio.bus_own_name 直接占名，不走 Gio.Application。

    Gio.Application 的 do_dbus_register 在 PyGObject 里签名对不上
    （Gio.Application.dbus_register() takes exactly 3 arguments），
    因此不继承它，直接自己管连接和主循环。
    """

    def __init__(self):
        self.torch = Torch()
        self.loop = GLib.MainLoop()
        self.conn = None
        self.owner_id = 0
        self.reg_id = 0
        self.tick_id = 0

    # ---- 信号 ----
    def _emit(self):
        enabled, br = self.torch.state()
        if self.conn is not None:
            self.conn.emit_signal(
                None, PATH, IFACE, "Changed", GLib.Variant("(bu)", (enabled, br)))
        return enabled, br

    # ---- D-Bus 方法 ----
    def _on_call(self, conn, sender, path, iface, method, params, invocation):
        try:
            if method == "SetEnabled":
                self.torch.set_enabled(bool(params.unpack()[0]))
                self._emit()
                invocation.return_value(None)
            elif method == "GetState":
                enabled, br = self._emit()
                invocation.return_value(GLib.Variant("(bu)", (enabled, br)))
            elif method == "SetBrightness":
                self.torch.set_brightness(int(params.unpack()[0]))
                self._emit()
                invocation.return_value(None)
            elif method == "GetBrightness":
                invocation.return_value(GLib.Variant("(u)", (self.torch.brightness,)))
            elif method == "GetBrightnesses":
                invocation.return_value(
                    GLib.Variant("(au)", (self.torch.brightnesses(),)))
            else:
                invocation.return_dbus_error(
                    "org.freedesktop.DBus.Error.UnknownMethod",
                    f"unknown method {method}")
        except Exception as e:                      # noqa: BLE001
            invocation.return_dbus_error("org.tb710fu.Torch1.Error", str(e))

    # ---- 生命周期 ----
    def _on_bus_acquired(self, conn, _name):
        self.conn = conn
        node = Gio.DBusNodeInfo.new_for_xml(INTROSPECTION)
        self.reg_id = conn.register_object(
            PATH, node.interfaces[0], self._on_call, None, None)

    def _on_name_lost(self, _conn, _name):
        # 名字被抢或连接断了：退出，交给 systemd 的 Restart 处理
        self.loop.quit()

    def _tick(self):
        before = self.torch.enabled
        self.torch._expire()
        if before and not self.torch.enabled:
            self._emit()
        return True

    def run(self):
        self.tick_id = GLib.timeout_add_seconds(1, self._tick)
        self.owner_id = Gio.bus_own_name(
            Gio.BusType.SYSTEM, IFACE,
            Gio.BusNameOwnerFlags.NONE,
            self._on_bus_acquired, None, self._on_name_lost)
        try:
            self.loop.run()
        finally:
            self.shutdown()
        return 0

    def shutdown(self):
        if self.tick_id:
            GLib.source_remove(self.tick_id)
            self.tick_id = 0
        if self.reg_id and self.conn is not None:
            try:
                self.conn.unregister_object(self.reg_id)
            except Exception:
                pass
            self.reg_id = 0
        if self.owner_id:
            Gio.bus_unown_name(self.owner_id)
            self.owner_id = 0
        try:
            self.torch.off()
        except Exception:
            pass


def main():
    daemon = TorchDaemon()
    loop = daemon.loop

    def _quit():
        loop.quit()
        return GLib.SOURCE_REMOVE

    try:
        from gi.repository import GLibUnix
        for sig in (signal.SIGTERM, signal.SIGINT):
            GLibUnix.signal_add(GLib.PRIORITY_HIGH, sig, _quit)
    except ImportError:
        import warnings
        with warnings.catch_warnings():
            warnings.simplefilter("ignore")
            for sig in (signal.SIGTERM, signal.SIGINT):
                GLib.unix_signal_add(GLib.PRIORITY_HIGH, sig, _quit)

    return daemon.run()


if __name__ == "__main__":
    sys.exit(main())
