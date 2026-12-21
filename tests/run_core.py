"""Build a neutral test consumer; run separate native loader failure processes."""
import pathlib
import shutil
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parent.parent
build = pathlib.Path(sys.argv[1]).resolve()
def run(*args, **kwargs):
    subprocess.run([str(a) for a in args], check=True, timeout=180, **kwargs)

suffix = ".dll" if sys.platform == "win32" else ".dylib" if sys.platform == "darwin" else ".so"
prefix = "" if sys.platform == "win32" else "lib"
def asset(name):
    files = list(build.rglob(prefix + name + suffix))
    if len(files) != 1:
        raise RuntimeError(f"Expected exactly one asset for {name}, got {files}")
    return files[0]

with tempfile.TemporaryDirectory() as directory:
    output = pathlib.Path(directory)
    run("dotnet", "build", root / "tests/DQD.MIDI.Tests/DQD.MIDI.Tests.csproj", "-c", "Release", "-o", output)
    consumer = output / "DQD.MIDI.Tests.dll"
    target = output / (prefix + "DQD.MIDI.Native" + suffix)
    run("dotnet", consumer, "--unavailable")
    for candidate in ["missing_bootstrap", "broken_dependency"]:
        shutil.copyfile(asset(candidate), target)
        run("dotnet", consumer, "--unavailable")
    shutil.copyfile(asset("DQD.MIDI.Native"), target)
    run("dotnet", consumer)
