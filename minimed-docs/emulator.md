# Emulator support

The QEMU emulator has no Bluetooth radio. NimBLE runs against a fake controller that never forms a
link. The MiniMed code can still run in the emulator, against a stand-in pump.

- Build flag: none of its own. It is selected by `CONFIG_BT_HCI_FAKE` together with
  `CONFIG_MINIMED_SAKE`

## What it does

`subsys/bluetooth/minimed_fake_pump.c` replaces the Bluetooth transport and the cipher. It feeds
the pump session with stand-in traffic, so the session, its timers, the watchface sender and the
popups start and run. It proves that the MiniMed task boots and survives. It cannot prove anything about
the real pump link.

## Smoke test

`tools/minimed/qemu_smoke_test.sh [seconds]` builds the `qemu_emery` board with MiniMed on, boots it
without a display and lets the stand-in link come up. It fails on any assert, fault, watchdog or
reboot in the serial logs. Run it before a flash with a change in the MiniMed task, the session or
the transport.
