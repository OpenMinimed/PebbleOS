# History export

The history export hands the pump's event log to a history server through the watchface. The pump
is the buffer, so the watch stores nothing.

- Build flag: `CONFIG_MINIMED_EXPORT` (default on, off in the Pebble 2 Duo build)
- Depends on: `CONFIG_MINIMED_SAKE`, and a watchface that announces `CAP_HISTORY_EXPORT`
- Cost: about 1 KB of flash and 0.3 KB of RAM

## How it works

The server knows the newest sequence number it stored. The watch reads the pump's event log after
that number, 12 sequence numbers at a time, and gives each window to the watchface as one batch.
The watchface forwards the batch to the server. The server answers with its new newest number,
and only then does the watch read the next window.

After a restart, a lost link or an absent server, the server's cursor is the whole state. A lower
number than before (the server lost data) makes the watch read the pump again from there.

### State on the watchface

| State | Meaning |
|---|---|
| Synced | The server has every record of the pump |
| Syncing | Records are on their way |
| Error | The server lacks records and took none for 30 minutes |

A short delay of 20 seconds keeps the icon from blinking when a record goes through at once.

## Limits

- The pump log keeps a limited history. A server that is away for long loses the oldest records.
- A record can be at most 64 bytes, and a batch carries at most 192 bytes of records.

## Code

| Path | Role |
|---|---|
| `pebble/services/minimed/core/minimed_export.c` | Windows, batches, cursor, state |
| `pebble/services/minimed/minimed_session.c` | Reads the windows from the pump |
