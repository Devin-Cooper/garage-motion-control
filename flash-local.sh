#!/bin/sh
set -eu

cd "$(dirname "$0")"
if [ $# -lt 1 ]; then
  echo "usage: flash-local.sh <serial port>   (find it with: pio device list)" >&2
  exit 2
fi
port=$1
pio_core=${PLATFORMIO_CORE_DIR:-"$HOME/.platformio"}
build=.pio/build/ttgo-t-display
boot_app="$pio_core/packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin"

for image in "$build/bootloader.bin" "$build/partitions.bin" "$boot_app" "$build/firmware.bin"; do
  if [ ! -r "$image" ]; then
    printf 'Missing flash image: %s\n' "$image" >&2
    exit 1
  fi
done

exec "$pio_core/penv/bin/python" "$pio_core/packages/tool-esptoolpy/esptool.py" \
  --chip esp32 --port "$port" --baud 115200 \
  write_flash --flash_mode dio --flash_freq 40m --flash_size 4MB \
  0x1000 "$build/bootloader.bin" \
  0x8000 "$build/partitions.bin" \
  0xe000 "$boot_app" \
  0x10000 "$build/firmware.bin"
