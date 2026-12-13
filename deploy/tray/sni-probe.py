#!/usr/bin/env python3
"""Minimal StatusNotifierItem client: registers one fake tray icon with the host.

Used to prove that the GNOME appindicator host actually accepts and renders
items (RegisteredStatusNotifierItems goes non-empty).  Exits on SIGTERM.
"""

import os
import sys

from gi.repository import Gio, GLib

XML = """<node>
  <interface name="org.kde.StatusNotifierItem">
    <property name="Category" type="s" access="read"/>
    <property name="Id" type="s" access="read"/>
    <property name="Title" type="s" access="read"/>
    <property name="Status" type="s" access="read"/>
    <property name="IconName" type="s" access="read"/>
    <property name="IconThemePath" type="s" access="read"/>
    <property name="Menu" type="o" access="read"/>
    <property name="ItemIsMenu" type="b" access="read"/>
    <signal name="NewIcon"/>
    <signal name="NewStatus"><arg type="s"/></signal>
    <signal name="NewTitle"/>
    <method name="Activate"><arg name="x" type="i"/><arg name="y" type="i"/></method>
  </interface>
  <interface name="org.freedesktop.DBus.Properties">
    <method name="Get">
      <arg name="interface" type="s" direction="in"/>
      <arg name="name" type="s" direction="in"/>
      <arg name="value" type="v" direction="out"/>
    </method>
    <method name="GetAll">
      <arg name="interface" type="s" direction="in"/>
      <arg name="props" type="a{sv}" direction="out"/>
    </method>
  </interface>
</node>"""

PROPS = {
    "Category": GLib.Variant("s", "ApplicationStatus"),
    "Id": GLib.Variant("s", "tb-sni-probe"),
    "Title": GLib.Variant("s", "Tray probe"),
    "Status": GLib.Variant("s", "Active"),
    "IconName": GLib.Variant("s", "applications-system"),
    "IconThemePath": GLib.Variant("s", ""),
    "Menu": GLib.Variant("o", "/NO_DBUSMENU"),
    "ItemIsMenu": GLib.Variant("b", False),
}

OBJ_PATH = "/StatusNotifierItem"


def on_call(conn, sender, path, iface, method, params, inv):
    if iface == "org.freedesktop.DBus.Properties":
        if method == "Get":
            _, name = params.unpack()
            if name in PROPS:
                inv.return_value(GLib.Variant("v", PROPS[name]))
            else:
                inv.return_dbus_error(
                    "org.freedesktop.DBus.Error.InvalidArgs", "no such property"
                )
        elif method == "GetAll":
            inv.return_value(GLib.Variant("(a{sv})", (PROPS,)))
        else:
            inv.return_dbus_error("org.freedesktop.DBus.Error.UnknownMethod", method)
    elif method == "Activate":
        print("Activate called", flush=True)
        inv.return_value(None)
    else:
        inv.return_value(None)


def main():
    bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
    name = "org.kde.StatusNotifierItem-%d-0" % os.getpid()

    info = Gio.DBusNodeInfo.new_for_xml(XML)
    bus.register_object(OBJ_PATH, info.interfaces[0], on_call, None, None)

    Gio.bus_own_name_on_connection(bus, name, Gio.BusNameOwnerFlags.NONE, None, None)

    res = bus.call_sync(
        "org.kde.StatusNotifierWatcher",
        "/StatusNotifierWatcher",
        "org.kde.StatusNotifierWatcher",
        "RegisterStatusNotifierItem",
        GLib.Variant("(s)", (name,)),
        None,
        Gio.DBusCallFlags.NONE,
        5000,
        None,
    )
    print("registered as", name, flush=True)

    GLib.MainLoop().run()


if __name__ == "__main__":
    sys.exit(main())
