# C1 synthetic test backend

No native MIDI service or hardware is accessed. The fixture must never be
included in a production package. The normal public factory rejects its ABI
test flag. The friend test assembly uses the same core/ordinary name
resolution with explicit permission to exercise the fixture.

Run from repository root on a 64-bit host with CMake, C/C++17 compiler,
.NET 10 SDK and Python 3:

    cmake -S native/test -B build-core -DCMAKE_BUILD_TYPE=Release
    cmake --build build-core --config Release
    ctest --test-dir build-core -C Release --output-on-failure
    python tests/run_core.py build-core

The last command builds a separate neutral net10.0 consumer in a temporary
directory, runs three fresh loader failure processes (no native asset, wrong
entry point, missing dependent library), then loads the fixture by normal
runtime probing. It exercises C1-T1 through T9, logs assertion counts and
runtime/architecture/frequency. CI uses Windows, Linux and macOS/Intel and
arm64 runners where available. There are no test packages or external
dependencies beyond build tools.

The fixture models physical endpoint keys separately from observed native
presence/selection epochs, explicit loss/readdition, group ambiguity, bounded
native history and capture queue, native reservation/publish, cancellation
with late completion, shutdown/wake, per-route terminal and injected native
failures. Fixture controls are deliberately outside the production API.
Open completion can be held until released by test; send can be held before
acceptance, while a native removal fences independently of managed drain.
One test injects the first frame during publish. Explicit activity barriers
and bounded timeouts replace sleep-based race checks. The shim's context
storage dies on destroy; retained-infrastructure mode retains only a synthetic
process flag, not actual OS infrastructure. Native pending completion is a
controlled record, not a claim about OS callback or worker teardown.

The native standalone executable also checks the C ABI and real shared
library linkage without requiring .NET. It includes 200 full data queue /
terminal / release / reopen cycles and idle wake/shutdown. For executors
without CMake on Linux, equivalent direct native build:

    g++ -std=c++17 -Wall -Wextra -Werror -pthread -fPIC -shared \
        -I native/include native/test/shim.cpp -o /tmp/libDQD.MIDI.Native.so
    g++ -std=c++17 -Wall -Wextra -Werror -pthread -I native/include \
        native/test/shim_tests.cpp -L/tmp -lDQD.MIDI.Native \
        -Wl,-rpath,/tmp -o /tmp/dm-shim-tests
    /tmp/dm-shim-tests

Actual OS native integration, callback lifetime, latency, physical fidelity,
clock at production ingress, dependency/OS floors, module residency and
six-RID NuGet validation remain subsequent step qualification.
