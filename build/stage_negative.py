"""Assert actual MSBuild pack gate refuses absent and inconsistent staging."""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from package import ROOT, require, relative

stage, version, sha, build_id = Path(sys.argv[1]).resolve(), *sys.argv[2:]
project = ROOT / "src/DQD.MIDI/DQD.MIDI.csproj"
with tempfile.TemporaryDirectory(prefix="dqd-pack-rejection-") as temp:
    work = Path(temp)
    def refuse(label, candidate, message):
        out = work / (label + "-output")
        options = [] if candidate is None else [
            f"-p:DqdAssetRoot={candidate}", f"-p:DqdPackageVersion={version}",
            f"-p:DqdSourceCommit={sha}", f"-p:DqdBuildId={build_id}", f"-p:DqdPython={sys.executable}"]
        result = subprocess.run(["dotnet", "pack", str(project), "-c", "Release", "-o", str(out),
                                 *options], cwd=ROOT, text=True, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=180)
        print(result.stdout)
        require(result.returncode != 0 and message in result.stdout and not list(out.rglob("*.nupkg")),
                f"Pack failed for wrong reason or emitted package ({label})")
        print("PACK REJECTION PASS:", label)
    refuse("no-input", None, "DQD.MIDI pack requires complete validated production staging")
    copy = work / "stage"
    shutil.copytree(stage, copy)
    binary = copy / relative("linux-arm64")
    binary.unlink()
    refuse("missing-native", copy, "Stage contents mismatch")
    shutil.copyfile(stage / relative("linux-x64"), binary)
    refuse("wrong-native", copy, "hash mismatch")
    shutil.copyfile(stage / relative("linux-arm64"), binary)
    manifest = copy/"manifests/linux-arm64.json"
    manifest.write_text(manifest.read_text().replace(sha, "0"*40))
    refuse("stale-source", copy, "mismatched provenance")
