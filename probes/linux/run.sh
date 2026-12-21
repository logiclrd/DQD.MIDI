#!/usr/bin/env bash
# Run from anywhere; generated files are in ignored probes/linux/artifacts.
set -euo pipefail
cd "$(dirname "$0")"
mode=${1:-suite}
case "$mode" in selftest|smoke|suite) ;; *) echo "usage: $0 [selftest|smoke|suite]" >&2; exit 2;; esac
mkdir -p artifacts
{
  uname -a
  cat /etc/os-release
  "${CXX:-c++}" --version
  pkg-config --modversion alsa
  if [[ -e /dev/snd/seq ]]; then ls -l /dev/snd/seq; else echo '/dev/snd/seq absent'; fi
} | tee artifacts/host.log
# Split pkg-config output into compiler/linker arguments.
read -r -a cflags <<< "$(pkg-config --cflags alsa)"
read -r -a libs <<< "$(pkg-config --libs alsa)"
"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror -O2 -pthread "${cflags[@]}" probe.cpp "${libs[@]}" -o artifacts/probe
set +e
timeout --kill-after=5s 90s stdbuf -oL -eL artifacts/probe "$mode" 2>&1 | tee "artifacts/$mode.log"
status=${PIPESTATUS[0]}
set -e
printf 'RUN mode=%s status=%s\n' "$mode" "$status" | tee -a "artifacts/$mode.log"
exit "$status"
