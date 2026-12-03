#!/bin/sh
# Builds and runs every native unit test; stops at the first failure.
# With SANITIZE=1 every test is also built with AddressSanitizer and UndefinedBehaviorSanitizer,
# and any report ends the run with a failure.
set -e
root=$(cd "$(dirname "$0")/../../.." && pwd)
cd "$root"
out=${TMPDIR:-/tmp}
extra=""
if [ "${SANITIZE:-}" = 1 ]; then
  extra="-fsanitize=address,undefined -fno-omit-frame-pointer -g"
  export UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1"
  export ASAN_OPTIONS="halt_on_error=1"
fi
for test in firmware/light_controller/tests/*_test.cpp; do
  name=$(basename "$test" .cpp)
  # shellcheck disable=SC2086
  c++ -std=c++11 -Wall -Wextra -Werror=switch $extra -Isrc src/radar.cpp "$test" -o "$out/$name"
  "$out/$name"
done
echo "all native tests ok"
