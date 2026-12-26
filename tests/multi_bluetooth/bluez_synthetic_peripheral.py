# Synthetic BlueZ GATT peripheral for validating the host-side BLE test harness.
#
# Registers a GATT application and LE advertisement on the local adapter via
# D-Bus, exposing a service/characteristic that mirrors the MicroPython BLE
# tests (service A5A5A5A5-..., characteristic 00000000-1111-..., CCCD 0x2902).
# A bleak-based host central (or a device central) can then connect, discover,
# read, write, subscribe, and be notified, without any embedded hardware.
#
# Structure follows BlueZ's own test/example-gatt-server: the Application
# object implements GetManagedObjects() returning every service, characteristic
# and descriptor's properties, which is how bluetoothd's GDBusClient discovers
# them.
#
# Usage: python3 bluez_synthetic_peripheral.py
# Prints ADAPTER_ADDRESS <addr> once advertising is up. Runs until Ctrl-C.

import argparse
import sys

import dbus
import dbus.exceptions
import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

BLUEZ = "org.bluez"
DBUS_OM_IFACE = "org.freedesktop.DBus.ObjectManager"
DBUS_PROP_IFACE = "org.freedesktop.DBus.Properties"
GATT_MANAGER_IFACE = "org.bluez.GattManager1"
GATT_SERVICE_IFACE = "org.bluez.GattService1"
GATT_CHRC_IFACE = "org.bluez.GattCharacteristic1"
GATT_DESC_IFACE = "org.bluez.GattDescriptor1"
LE_ADV_MANAGER_IFACE = "org.bluez.LEAdvertisingManager1"
LE_ADV_IFACE = "org.bluez.LEAdvertising1"

SERVICE_UUID = "A5A5A5A5-FFFF-9999-1111-5A5A5A5A5A5A"
CHAR_UUID = "00000000-1111-2222-3333-444444444444"
CCCD_UUID = "00002902-0000-1000-8000-00805f9b34fb"

APP_PATH = "/"
SVC_PATH_BASE = "/org/micropython/testperipheral/service"

mainloop = None


class InvalidArgsException(dbus.exceptions.DBusException):
    _dbus_error_name = "org.freedesktop.DBus.Error.InvalidArgs"


def _ba(data):
    return dbus.Array([dbus.Byte(b) for b in data], signature="y")


class Descriptor(dbus.service.Object):
    def __init__(self, bus, index, characteristic):
        self.path = characteristic.path + "/desc" + str(index)
        super().__init__(bus, self.path)
        self.characteristic = characteristic
        self.value = _ba(b"\x00\x00")

    def get_path(self):
        return dbus.ObjectPath(self.path)

    def get_properties(self):
        return {
            GATT_DESC_IFACE: {
                "Characteristic": self.characteristic.get_path(),
                "UUID": dbus.String(CCCD_UUID),
                "Flags": dbus.Array(["read", "write"], signature="s"),
            }
        }

    @dbus.service.method(DBUS_PROP_IFACE, in_signature="s", out_signature="a{sv}")
    def GetAll(self, interface):
        if interface != GATT_DESC_IFACE:
            raise InvalidArgsException()
        return self.get_properties()[GATT_DESC_IFACE]

    @dbus.service.method(GATT_DESC_IFACE, in_signature="a{sv}", out_signature="ay")
    def ReadValue(self, options):
        return self.value

    @dbus.service.method(GATT_DESC_IFACE, in_signature="aya{sv}", out_signature="")
    def WriteValue(self, value, options):
        self.value = _ba(value)
        print("peripheral: CCCD write", bytes(self.value), flush=True)


class Characteristic(dbus.service.Object):
    def __init__(self, bus, index, service):
        self.path = service.path + "/char" + str(index)
        super().__init__(bus, self.path)
        self.service = service
        self.value = _ba(b"init")
        self.notifying = False
        self.descriptors = []
        self.add_descriptor(Descriptor(bus, 0, self))

    def get_path(self):
        return dbus.ObjectPath(self.path)

    def add_descriptor(self, descriptor):
        self.descriptors.append(descriptor)

    def get_descriptor_paths(self):
        return [d.get_path() for d in self.descriptors]

    def get_properties(self):
        return {
            GATT_CHRC_IFACE: {
                "Service": self.service.get_path(),
                "UUID": dbus.String(CHAR_UUID),
                "Flags": dbus.Array(
                    ["read", "write", "write-without-response", "notify", "indicate"],
                    signature="s",
                ),
                "Descriptors": dbus.Array(self.get_descriptor_paths(), signature="o"),
            }
        }

    @dbus.service.method(DBUS_PROP_IFACE, in_signature="s", out_signature="a{sv}")
    def GetAll(self, interface):
        if interface != GATT_CHRC_IFACE:
            raise InvalidArgsException()
        return self.get_properties()[GATT_CHRC_IFACE]

    @dbus.service.method(GATT_CHRC_IFACE, in_signature="a{sv}", out_signature="ay")
    def ReadValue(self, options):
        return self.value

    @dbus.service.method(GATT_CHRC_IFACE, in_signature="aya{sv}", out_signature="")
    def WriteValue(self, value, options):
        self.value = _ba(value)
        print("peripheral: write", bytes(self.value), flush=True)

    @dbus.service.method(GATT_CHRC_IFACE, in_signature="", out_signature="")
    def StartNotify(self):
        self.notifying = True

    @dbus.service.method(GATT_CHRC_IFACE, in_signature="", out_signature="")
    def StopNotify(self):
        self.notifying = False

    @dbus.service.signal(DBUS_PROP_IFACE, signature="sa{sv}as")
    def PropertiesChanged(self, interface, changed, invalidated):
        pass

    def notify(self, data):
        # Emit a value-changed notification to subscribed clients.
        self.PropertiesChanged(GATT_CHRC_IFACE, {"Value": _ba(data)}, [])


class Service(dbus.service.Object):
    def __init__(self, bus, index):
        self.path = SVC_PATH_BASE + str(index)
        super().__init__(bus, self.path)
        self.characteristics = []
        self.add_characteristic(Characteristic(bus, 0, self))

    def get_path(self):
        return dbus.ObjectPath(self.path)

    def add_characteristic(self, characteristic):
        self.characteristics.append(characteristic)

    def get_characteristic_paths(self):
        return [c.get_path() for c in self.characteristics]

    def get_characteristics(self):
        return self.characteristics

    def get_properties(self):
        return {
            GATT_SERVICE_IFACE: {
                "UUID": dbus.String(SERVICE_UUID),
                "Primary": dbus.Boolean(True),
                "Characteristics": dbus.Array(self.get_characteristic_paths(), signature="o"),
            }
        }

    @dbus.service.method(DBUS_PROP_IFACE, in_signature="s", out_signature="a{sv}")
    def GetAll(self, interface):
        if interface != GATT_SERVICE_IFACE:
            raise InvalidArgsException()
        return self.get_properties()[GATT_SERVICE_IFACE]


class Application(dbus.service.Object):
    def __init__(self, bus):
        self.path = APP_PATH
        super().__init__(bus, self.path)
        self.services = []
        self.add_service(Service(bus, 0))

    def get_path(self):
        return dbus.ObjectPath(self.path)

    def add_service(self, service):
        self.services.append(service)

    @dbus.service.method(DBUS_OM_IFACE, out_signature="a{oa{sa{sv}}}")
    def GetManagedObjects(self):
        response = {}
        for service in self.services:
            response[service.get_path()] = service.get_properties()
            for chrc in service.get_characteristics():
                response[chrc.get_path()] = chrc.get_properties()
                for desc in chrc.descriptors:
                    response[desc.get_path()] = desc.get_properties()
        return response


class Advertisement(dbus.service.Object):
    def __init__(self, bus, service_uuid, local_name):
        self.path = "/org/micropython/testperipheral/adv"
        super().__init__(bus, self.path)
        self.service_uuid = service_uuid
        self.local_name = local_name

    def get_path(self):
        return dbus.ObjectPath(self.path)

    def get_properties(self):
        return {
            LE_ADV_IFACE: {
                "Type": dbus.String("peripheral"),
                "LocalName": dbus.String(self.local_name),
                "ServiceUUIDs": dbus.Array([dbus.String(self.service_uuid)], signature="s"),
            }
        }

    @dbus.service.method(DBUS_PROP_IFACE, in_signature="s", out_signature="a{sv}")
    def GetAll(self, interface):
        if interface != LE_ADV_IFACE:
            raise InvalidArgsException()
        return self.get_properties()[LE_ADV_IFACE]


def find_adapter(bus):
    remote_om = dbus.Interface(bus.get_object(BLUEZ, "/"), DBUS_OM_IFACE)
    objects = remote_om.GetManagedObjects()
    for o, props in objects.items():
        if GATT_MANAGER_IFACE in props.keys():
            return o
    return None


def register_app_cb():
    print("GATT application registered", flush=True)


def register_app_error_cb(error):
    print("Failed to register application:", error, file=sys.stderr, flush=True)
    mainloop.quit()


def register_adv_cb():
    print("LE advertisement registered", flush=True)


def register_adv_error_cb(error):
    print("Failed to register advertisement:", error, file=sys.stderr, flush=True)
    mainloop.quit()


def main():
    global mainloop
    parser = argparse.ArgumentParser()
    parser.add_argument("--adv-uuid", default=SERVICE_UUID)
    parser.add_argument("--local-name", default="MPYTest")
    args = parser.parse_args()

    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    bus = dbus.SystemBus()

    adapter = find_adapter(bus)
    if not adapter:
        print("GattManager1 interface not found", file=sys.stderr)
        sys.exit(1)

    mainloop = GLib.MainLoop()

    app = Application(bus)
    gm = dbus.Interface(bus.get_object(BLUEZ, adapter), GATT_MANAGER_IFACE)
    gm.RegisterApplication(
        app.get_path(),
        {},
        reply_handler=register_app_cb,
        error_handler=register_app_error_cb,
    )

    advertisement = Advertisement(bus, args.adv_uuid, args.local_name)
    try:
        am = dbus.Interface(bus.get_object(BLUEZ, adapter), LE_ADV_MANAGER_IFACE)
        am.RegisterAdvertisement(
            advertisement.get_path(),
            dbus.Dictionary({}, signature="sv"),
            reply_handler=register_adv_cb,
            error_handler=register_adv_error_cb,
        )
    except dbus.exceptions.DBusException as e:
        print("AdvertisementManager1 not available:", e.get_dbus_name(), flush=True)

    props = dbus.Interface(bus.get_object(BLUEZ, adapter), DBUS_PROP_IFACE)
    addr = props.Get("org.bluez.Adapter1", "Address")
    print("ADAPTER_ADDRESS", addr, flush=True)

    mainloop.run()


if __name__ == "__main__":
    main()
