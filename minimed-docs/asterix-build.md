# Pebble 2 Duo (asterix) build

The Pebble 2 Duo has a flash region of 992 KB. A stock PebbleOS build almost fills it. The MiniMed
code does not fit next to the stock features, so the asterix build trades features for flash.

- Build flags: `CONFIG_MINIMED_STUB_VOICE`, and the settings listed below

## What the asterix build changes

`./minimed-build.sh -t asterix` passes:

| Setting | Value | Reason |
|---|---|---|
| `CONFIG_SERVICE_VOICE_ENDPOINT` | `n` | Removes voice dictation and its speex codec. About 44 KiB of flash. |
| `CONFIG_MINIMED_PREDICTOR` | `n` | The [forecast](forecast.md) needs about 5.9 KiB of flash and 3.7 KB of kernel heap, which eats most of the margin over the heap floor. The [hypo model](hypo-model.md) goes with it. |
| `CONFIG_MINIMED_EXPORT` | `n` | The [history export](history-export.md) saves about 2.1 KiB of flash and 0.7 KiB of RAM. |
| `CONFIG_MINIMED_INVENTORY` | `n` | The [supply inventory](inventory.md) does not fit in the flash that is left. |
| `CONFIG_MINIMED_DEBUG` | `n` | The [sensor debug view](sensor-debug.md) keeps about 0.9 KB of state in RAM, which comes out of the kernel heap. |
| `CONFIG_CONSOLE` | `n` | The build is not a release build, so the UART console (shell and log backend, 1 Mbaud, receiver on) would stay powered and drain the battery. Flash logs and coredumps come over the phone link, so nothing needs it. Pass `-DCONFIG_CONSOLE=y` to get it back. |

`CONFIG_MINIMED_STUB_VOICE` turns on by itself when a MiniMed build removes voice. Upstream code
calls the voice service without a check (the dictation window, the process manager, the service
init and the protocol endpoint table). The stand-ins in `pebble/services/minimed/stubs/` let such a
build link. Dictation then fails like it does on a watch without a microphone.

## Memory budget

The kernel heap on asterix is the RAM left after all static data and fixed stacks. An incoming
call needs about 17 KB of heap on top of the 15 KB of idle use. The build fails when the heap is
below 35 000 bytes, and it prints the heap size on every build. Treat each new static buffer, table
or stack as a cost taken from this heap.

## Free flash

With the settings above, the asterix build on 4.48 uses 924 947 B of the 992 KiB region and leaves
about 88.7 KiB free. The kernel heap is 40 064 B, which is 5 064 B above the floor. A new feature
must fit in that space, or make room by switching off another one.

## Measured sizes

See the [cost table](README.md#flash-and-ram-cost).
