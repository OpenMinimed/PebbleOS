#!/bin/bash
# SPDX-FileCopyrightText: 2026 Pal Marci
# SPDX-License-Identifier: Apache-2.0
#
# Build the MiniMed flag combinations and print the size of each, so that a combination nobody
# builds by hand cannot break unnoticed. Runs in the Docker image of minimed-build.sh.
#
#   tools/minimed/flag_matrix.sh [-b BOARD] [-k] [combination ...]
#
# BOARD is a `pbl configure --board` name, obelix@pvt by default. -k keeps going after a failed
# build. Without a combination, all of them run. The build directory is build-matrix-<board>.
# Each configuration is a full build, so a whole run takes a while.

set -u
cd "$(dirname "$0")/../.."

IMAGE=pebbleos-minimed:v13
BOARD=obelix@pvt
KEEP_GOING=0

while [ $# -gt 0 ]; do
  case "$1" in
    -b) BOARD=$2; shift 2 ;;
    -k) KEEP_GOING=1; shift ;;
    -h|--help) sed -n '2,13p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) break ;;
  esac
done

case "$BOARD" in
  obelix*|getafix*) EXTRA="-DCONFIG_RELEASE=y -DCONFIG_FIRMWARE_SLOT=0" ;;
  *) EXTRA="" ;;
esac
SAKE="-DCONFIG_MINIMED_SAKE=y"

declare -A CONFIGS=(
  [stock]=""
  [defaults]="$SAKE"
  [link-only]="$SAKE -DCONFIG_MINIMED_PREDICTOR=n -DCONFIG_MINIMED_EXPORT=n -DCONFIG_MINIMED_INVENTORY=n -DCONFIG_MINIMED_SMILEY=n"
  [no-predictor]="$SAKE -DCONFIG_MINIMED_PREDICTOR=n"
  [no-hypo]="$SAKE -DCONFIG_MINIMED_HYPO=n"
  [no-export]="$SAKE -DCONFIG_MINIMED_EXPORT=n"
  [no-inventory]="$SAKE -DCONFIG_MINIMED_INVENTORY=n"
  [no-smiley]="$SAKE -DCONFIG_MINIMED_SMILEY=n"
  [predictor-only]="$SAKE -DCONFIG_MINIMED_HYPO=n -DCONFIG_MINIMED_EXPORT=n -DCONFIG_MINIMED_INVENTORY=n"
)
ORDER=(stock defaults link-only no-predictor no-hypo no-export no-inventory no-smiley predictor-only)

if [ $# -gt 0 ]; then
  ORDER=("$@")
fi

if ! docker image inspect "$IMAGE" >/dev/null 2>&1; then
  echo ">> building $IMAGE (once)..." >&2
  docker build -t "$IMAGE" -f tools/minimed/Dockerfile .
fi

DIR="build-matrix-${BOARD%@*}"
failed=0
printf '%-16s %-6s %10s %10s %10s\n' combination result flash ram bss

for name in "${ORDER[@]}"; do
  if [ -z "${CONFIGS[$name]+x}" ]; then
    echo "unknown combination: $name" >&2
    exit 2
  fi
  cfg="$EXTRA ${CONFIGS[$name]}"
  out=$(docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp/home \
    -v "$PWD":/pebbleos -w /pebbleos "$IMAGE" bash -lc "
      mkdir -p \$HOME
      git config --global --add safe.directory /pebbleos
      export PATH=/opt/pebbleos-sdk/arm-none-eabi/bin:\$PATH
      pbl configure -b $DIR --board $BOARD '-UCONFIG_*' $cfg >/dev/null 2>&1 &&
        pbl build -b $DIR >$DIR/build.log 2>&1 &&
        arm-none-eabi-size $DIR/pebbleos.elf | tail -1") && rc=0 || rc=1
  if [ "$rc" = 0 ] && [ -n "$out" ]; then
    read -r text data bss _ <<<"$out"
    printf '%-16s %-6s %10s %10s %10s\n' "$name" ok "$((text + data))" "$((data + bss))" "$bss"
  else
    printf '%-16s %-6s\n' "$name" FAILED
    failed=1
    [ -f "$DIR/build.log" ] && tail -5 "$DIR/build.log" >&2
    [ "$KEEP_GOING" = 1 ] || exit 1
  fi
done

exit $failed
