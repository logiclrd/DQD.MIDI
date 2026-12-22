#!/bin/bash
# Usage: bash probes/macos/run.sh [all|build|suite|smoke|lifecycle]
set -euo pipefail
cd "$(dirname "$0")"
mode=${1:-all}
mkdir -p bin
if [[ $(uname -s) != Darwin ]]; then
    echo "UNAVAILABLE: native CoreMIDI SDK/runtime requires macOS" >&2
    exit 77
fi
{
    sw_vers
    uname -a
    uname -m
    xcodebuild -version || true
    xcrun --sdk macosx --show-sdk-version
    xcrun --sdk macosx --show-sdk-path
    xcrun --sdk macosx clang++ --version
    git rev-parse HEAD || true
    echo "Probe deployment target: 11.0 (experiment only)"
    sdk=$(xcrun --sdk macosx --show-sdk-path)
    hdr="$sdk/System/Library/Frameworks/CoreMIDI.framework/Headers/MIDIServices.h"
    if [[ -f "$hdr" ]]; then
        grep -n -A8 -E '^[[:space:]]*(MIDI(ClientCreateWithBlock|InputPortCreateWithProtocol|SourceCreateWithProtocol|DestinationCreateWithProtocol|SendEventList|ReceivedEventList|ClientDispose))\(' "$hdr" || true
    fi
} | tee bin/host.log
xcrun --sdk macosx clang++ -std=c++17 -Wall -Wextra -Werror -O2 selftest.cpp -o bin/selftest
xcrun --sdk macosx clang++ -std=c++17 -Wall -Wextra -Werror -O2 -fblocks \
    -mmacosx-version-min=11.0 probe.mm -framework CoreMIDI -framework CoreFoundation -o bin/probe
file bin/probe | tee -a bin/host.log
bin/selftest | tee bin/selftest.log
if [[ "$mode" == build ]]; then exit 0; fi
python3 run.py "$mode"
