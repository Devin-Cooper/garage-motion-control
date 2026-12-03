#!/bin/sh
set -eu
case "${1:-}" in
  primary) flag=GARAGE_ROLE_PRIMARY ;;
  secondary) flag=GARAGE_ROLE_SECONDARY ;;
  *)
    echo "usage: build.sh primary|secondary [arduino-cli options]" >&2
    exit 2
    ;;
esac
role=$1
shift
dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
out=$(CDPATH= cd -- "$dir/../.." && pwd)/build/$role
rm -f "$out/garage-$role.zip" "$out/garage-$role.hex" "$out/garage-$role.uf2"
arduino-cli compile --fqbn adafruit:nrf52:feather52840 \
  --build-property "build.variant.path=$dir/variant" \
  --build-property "compiler.cpp.extra_flags=-I$dir/../../src -D$flag=1" \
  --build-path "$out" "$@" "$dir"
# Name the images after the role, so the primary's image (which transmits to the lights at power-up)
# cannot be mistaken for the secondary's.
for ext in zip hex uf2; do
  if [ -f "$out/light_controller.ino.$ext" ]; then
    cp "$out/light_controller.ino.$ext" "$out/garage-$role.$ext"
    echo "package: build/$role/garage-$role.$ext"
  fi
done
if [ ! -f "$out/garage-$role.zip" ]; then
  echo "build.sh: no DFU package light_controller.ino.zip in build/$role" >&2
  exit 1
fi
