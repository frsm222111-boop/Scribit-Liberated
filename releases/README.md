# Pre-compiled Firmware Releases

## Downloading Firmware

Firmware binaries are attached to GitHub Releases tagged `v*.*.*`.

**Latest Release:** [github.com/frsm222111-boop/Scribit-Liberated/releases/latest](https://github.com/frsm222111-boop/Scribit-Liberated/releases/latest)

Each release includes:
- `ScribitESP.ino.bin` — ESP32 firmware (local mode, MQTT disabled, embedded web UI)
- `espota.py` — Patched OTA upload script (accepts Briki `OK <size>` reply)
- `MK4duo.ino.bin` — SAMD21 motion-control firmware (when updated; see `v1.7.4`)

## Flashing via GUI App

The Electron GUI app (`gui-app/`) is the recommended way to flash firmware. It bundles everything and handles the OTA process automatically.

## Manual Flashing

If using the GUI isn't an option, use the patched `espota.py` from the latest release (or `gui-app/resources/python/espota.py`):

```bash
# ESP32 firmware
python espota.py -i <device-ip> -p 3232 -f ScribitESP.ino.bin

# SAMD21 firmware (only if needed)
python espota.py -i <device-ip> -p 3232 -c -f MK4duo.ino.bin
```

> **WARNING:** Do **NOT** pass `-s` with `ScribitESP.ino.partitions.bin`. The `-s` flag flashes the SPIFFS data partition (not the partition table) and corrupts SPIFFS. The web UI is embedded directly inside `ScribitESP.ino.bin`.

**NOTE:** Use `MK4duo.ino.bin` (NOT the `with_bootloader` version) for OTA. The bootloader version is only for initial USB/SWD flashing.

## Building from Source

See [FIRMWARE.md](../FIRMWARE.md) for Docker-based compilation instructions.