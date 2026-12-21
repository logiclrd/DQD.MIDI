#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
echo "commit=$(git -C "$root" rev-parse HEAD)"
uname -a
cat /etc/os-release
g++ --version | head -1
dotnet --info
ls -l /dev/snd/seq || true
cmake -S "$root/native/linux" -B "$build/native" -DCMAKE_BUILD_TYPE=Release
cmake --build "$build/native" --parallel
ctest --test-dir "$build/native" --output-on-failure
file "$build/native/libDQD.MIDI.Native.so"
ldd "$build/native/libDQD.MIDI.Native.so"
nm -D --defined-only "$build/native/libDQD.MIDI.Native.so"
test "$(nm -D --defined-only "$build/native/libDQD.MIDI.Native.so" | awk '{print $3}')" = dqd_midi_get_api
dotnet build "$root/tests/linux/LinuxConsumer.csproj" -c Release -o "$build/consumer"
cp "$build/native/libDQD.MIDI.Native.so" "$build/native/libdqd_linux_peer.so" "$build/consumer/"
# ordinary runtime resolution, no LD_LIBRARY_PATH or resolver required
timeout 240s dotnet "$build/consumer/LinuxConsumer.dll"
