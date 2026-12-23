"""Independent package consumers in isolated temp projects/cache and published directories."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import xml.etree.ElementTree as ET
import zipfile
from diagnostic_peer import mac_cli
from package import ROOT, RIDS, digest, local_rid, machine, relative, require
from release_identity import is_stable_version

ENV = {k: v for k, v in os.environ.items()
       if k.upper() not in ("LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH", "DYLD_FALLBACK_LIBRARY_PATH",
                            "DOTNET_ADDITIONAL_DEPS", "DOTNET_SHARED_STORE", "DOTNET_STARTUP_HOOKS",
                            "COREHOST_TRACEFILE", "NUGET_PACKAGES", "NUGET_HTTP_CACHE_PATH")}


def execute(args, cwd, *, allow=(0,), timeout=300, stdin=None, expected=None):
    args = [str(x) for x in args]
    print("+", *args, flush=True)
    p = subprocess.run(args, cwd=cwd, env=ENV, timeout=timeout, text=True, input=stdin,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print(p.stdout, flush=True)
    require(p.returncode in allow, f"Exit code {p.returncode}; wanted {allow}")
    if expected is not None:
        require(expected in p.stdout, f"Missing expected outcome: {expected}")
    return p


def create_project(source, name, files, version, constants=""):
    source.mkdir()
    for f in files:
        shutil.copyfile(f, source / f.name)
    (source / f"{name}.csproj").write_text(f"""<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <TargetFramework>net10.0</TargetFramework>
    <OutputType>Exe</OutputType>
    <Nullable>enable</Nullable>
    <ImplicitUsings>enable</ImplicitUsings>
    <TreatWarningsAsErrors>true</TreatWarningsAsErrors>
    <DefineConstants>{constants}</DefineConstants>
  </PropertyGroup>
  <ItemGroup><PackageReference Include="DQD.MIDI" Version="[{version}]" /></ItemGroup>
</Project>
""", encoding="utf-8")
    return source / f"{name}.csproj"


def config_file(path, feed):
    root = ET.Element("configuration")
    sources = ET.SubElement(root, "packageSources")
    ET.SubElement(sources, "clear")
    ET.SubElement(sources, "add", key="candidate", value=str(feed))
    ET.SubElement(sources, "add", key="runtime", value="https://api.nuget.org/v3/index.json")
    mapping = ET.SubElement(root, "packageSourceMapping")
    ET.SubElement(ET.SubElement(mapping, "packageSource", key="candidate"), "package", pattern="DQD.MIDI")
    ET.SubElement(ET.SubElement(mapping, "packageSource", key="runtime"), "package", pattern="*")
    ET.ElementTree(root).write(path, encoding="utf-8", xml_declaration=True)


def check_resolution(project, version, cache, record):
    data = json.loads((project.parent / "obj/project.assets.json").read_text(encoding="utf-8-sig"))
    key = f"DQD.MIDI/{version}"
    entry = data["libraries"][key]
    require(entry["type"] == "package", "DQD.MIDI did not resolve as NuGet package")
    require({k for k in data["libraries"] if k.lower().startswith("dqd.midi/")} == {key}, "Wrong package resolution")
    cached = cache / entry["path"] / f"dqd.midi.{version}.nupkg"
    require(cached.is_file() and digest(cached.read_bytes()) == record["sha256"], "Restored nupkg differs from candidate")
    print(f"Restored package {cached}: SHA256={record['sha256']}")


def check_publish(output, name, rid, record):
    native = output / RIDS[rid]
    require(native.is_file(), "RID-specific native asset missing")
    data = native.read_bytes()
    require(digest(data) == record["natives"][rid]["sha256"], "Wrong published native hash")
    machine(data, rid)
    require(digest((output / "DQD.MIDI.dll").read_bytes()) == record["managed_sha256"], "Wrong managed hash")
    matches = [p for p in output.rglob("*") if p.is_file() and p.name in set(RIDS.values())]
    require(matches == [native], f"Unexpected native asset layout: {matches}")
    deps = json.loads((output / f"{name}.deps.json").read_text(encoding="utf-8-sig"))
    key = f"DQD.MIDI/{record['version']}"
    require(deps["libraries"][key]["type"] == "package" and deps["runtimeTarget"]["name"].endswith("/"+rid),
            "Incorrect deps.json package/RID")
    target = deps["targets"][deps["runtimeTarget"]["name"]][key]
    # RID publish selects native runtime file from conventional path, flattened
    # on disk; deps.json may retain original package relative path.
    native_paths = set(target.get("native", {})) | set(target.get("runtimeTargets", {}))
    require(len(native_paths) == 1 and next(iter(native_paths)) in (relative(rid), RIDS[rid]),
            f"Incorrect native runtime selection: {native_paths}")
    print(f"Publish {output}: {rid} native SHA256={digest(data)}; deps={native_paths}")


def publish(project, output, conf, cache, record, rid, self_contained):
    sc = str(self_contained).lower()
    args = ["-r", rid, f"-p:SelfContained={sc}", "-p:UseAppHost=true"]
    execute(["dotnet", "restore", project, "--configfile", conf, "--packages", cache, *args], project.parent)
    check_resolution(project, record["version"], cache, record)
    execute(["dotnet", "build", project, "--no-restore", "-c", "Release", *args], project.parent)
    execute(["dotnet", "publish", project, "--no-restore", "-c", "Release", *args, "-o", output], project.parent)
    check_publish(output, project.stem, rid, record)
    return output / (project.stem + (".exe" if rid.startswith("win") else ""))


def asset(build, rid, name):
    suffix = Path(RIDS[rid]).suffix
    files = list(build.rglob(("" if rid.startswith("win") else "lib") + name + suffix))
    require(len(files) == 1, f"Expected single fixture {name}: {files}")
    return files[0]


def compile_fixtures(work, rid, project, targets):
    options = ["-DCMAKE_BUILD_TYPE=Release"]
    if rid.startswith("win"):
        options += ["-A", "ARM64" if rid.endswith("arm64") else "x64"]
    execute(["cmake", "-S", ROOT / "native" / project, "-B", work, *options], ROOT)
    execute(["cmake", "--build", work, "--config", "Release", "--target", *targets], ROOT)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("feed", type=lambda x: Path(x).resolve())
    parser.add_argument("output", type=lambda x: Path(x).resolve())
    parser.add_argument("--expected-identity", nargs=3, metavar=("VERSION", "SOURCE", "BUILD"))
    parser.add_argument("--fixture-a")
    parser.add_argument("--fixture-b")
    args = parser.parse_args()
    rid = local_rid()
    record = json.loads((args.feed / "qualification.json").read_text())
    version = record["version"]
    if args.expected_identity is not None:
        require([record["version"], record["source"], record["build_id"]] == args.expected_identity,
                "Candidate identity differs from workflow identity")
    require(record["configuration"] == "Release" and record["package_id"] == "DQD.MIDI",
            "Not the production package")
    require(record.get("release_tag") == (f"release-{version}" if is_stable_version(version) else None),
            "Candidate release tag differs from version")
    require(record["package"] == f"DQD.MIDI.{version}.nupkg", "Unexpected candidate filename")
    package = args.feed / record["package"]
    require(package.stat().st_size == record["size_bytes"], "Candidate package size mismatch")
    require(digest(package.read_bytes()) == record["sha256"], "Candidate package hash mismatch")
    require(not args.output.exists(), "Use fresh output directory")
    args.output.mkdir(parents=True)
    require(bool(args.fixture_a) == bool(args.fixture_b), "Supply both Windows fixtures or neither")
    require(not args.fixture_a or rid.startswith("win"), "Windows fixtures only")
    require(not args.fixture_a or args.fixture_a != args.fixture_b, "Distinct Windows fixture names")
    with tempfile.TemporaryDirectory(prefix="dqd-q1-") as tmp:
        work = Path(tmp)
        require(not work.is_relative_to(ROOT), "Independent project must be outside source")
        conf, cache, cwd = work / "NuGet.Config", work / "packages", work / "launch"
        cwd.mkdir()
        config_file(conf, args.feed)
        diagnostic = ROOT / "tools/DQD.MIDI.Diagnostic"
        smoke = create_project(work/"smoke", "PackageSmoke",
                               [ROOT/"tests/package/Smoke.cs", diagnostic/"MainHost.cs", diagnostic/"StartupRetry.cs"], version)
        diag = create_project(work/"diagnostic", "DQD.MIDI.Diagnostic", list(diagnostic.glob("*.cs")), version)
        for sc in (False, True):
            label = "self-contained" if sc else "framework-dependent"
            exe = publish(smoke, args.output/label, conf, cache, record, rid, sc)
            execute([exe, version, "positive", label, record["source"]], cwd, expected="PACKAGE SMOKE positive: PASS")
        exe = publish(diag, args.output/"diagnostic", conf, cache, record, rid, True)
        execute([exe, "--help"], cwd, expected="Usage:")
        execute([exe, "send", "16", "42"], cwd, allow=(2,), expected="Invalid value")
        execute([exe, "send", "0", "128"], cwd, allow=(2,), expected="Invalid value")
        result = execute([exe, "list"], cwd, allow=(0,3))
        if result.returncode == 0:
            require("IsAuthoritative=True" in result.stdout, "CLI did not give authoritative list")
            execute([exe, "watch", "1"], cwd, expected="Watch stopped")
            execute([exe, "send", "0", "42"], cwd, stdin="999999\n", allow=(2,), expected="Invalid selection")
            execute([exe, "listen", "0", "1"], cwd, stdin="\n")
        else:
            require(rid.startswith("linux") and "domain=7" in result.stdout, "Unexpected CLI unavailability")
            print("CLI route/watch not executed: ALSA provider unavailable")
        # Copy only the independent published smoke into disposable failure
        # directories, never alter the positive outputs or candidate package.
        fixtures = work/"negative-fixtures"
        compile_fixtures(fixtures, rid, "test", ["DQD.MIDI.Native", "missing_bootstrap", "broken_dependency", "incompatible"])
        neg = {"missing": None, "shim": asset(fixtures, rid, "DQD.MIDI.Native"),
               "missing-bootstrap": asset(fixtures, rid, "missing_bootstrap"),
               "broken-dependency": asset(fixtures, rid, "broken_dependency"),
               "incompatible": asset(fixtures, rid, "incompatible")}
        opposite = rid.rsplit("-", 1)[0] + ("-arm64" if rid.endswith("x64") else "-x64")
        with zipfile.ZipFile(package) as z:
            wrong = work/"wrong-arch"
            wrong.write_bytes(z.read(relative(opposite)))
        neg["wrong-architecture"] = wrong
        for label, replacement in neg.items():
            folder = work / ("negative-" + label)
            shutil.copytree(args.output/"self-contained", folder)
            native = folder/RIDS[rid]
            native.unlink()
            if replacement is not None:
                shutil.copyfile(replacement, native)
            execute([folder/("PackageSmoke.exe" if rid.startswith("win") else "PackageSmoke"), version, label, "self-contained", record["source"]],
                    cwd, expected=f"PACKAGE SMOKE {label}: PASS")
        # Actual independent B suite, recompiled from public consumers with
        # PackageReference. No test flag/resolver (collectible mode excluded).
        os_name = rid.split("-")[0]
        directory = ROOT/"tests"/{"win":"windows","linux":"linux","osx":"macos"}[os_name]
        project = create_project(work/"peer-consumer", "PackagedPeerConsumer",
                                 list(directory.glob("*.cs")), version, "PACKAGE_CONSUMER")
        peer_exe = publish(project, args.output/"peer-consumer", conf, cache, record, rid, True)
        if os_name == "linux":
            fixtures = work/"peer-build"
            compile_fixtures(fixtures, rid, "linux", ["dqd_linux_peer"])
            peer = asset(fixtures, rid, "dqd_linux_peer")
            # Only independent ALSA oracle, not DQD.MIDI native. This is
            # qualification-only and not part of the package.
            shutil.copyfile(peer, peer_exe.parent/peer.name)
            execute([peer_exe, "--prepare-first"], cwd)
            result = execute([peer_exe], cwd, allow=(0,77))
            if result.returncode == 77:
                require("NATIVE I/O NOT EXECUTED (exit 77)" in result.stdout, "Unexplained peer exit 77")
        elif os_name == "win":
            execute([peer_exe, "--prepare-first"], cwd)
            execute([peer_exe] + ([args.fixture_a,args.fixture_b] if args.fixture_a else []), cwd)
        else:
            fixtures = work/"peer-build"
            compile_fixtures(fixtures, rid, "macos", ["macos_peer"])
            peer = fixtures/"macos_peer"
            # Keep independent executable alongside fixture output for desktop re-use.
            peer_copy = args.output/"macos_peer"
            shutil.copy2(peer, peer_copy)
            for mode in ("main", "metadata-discovery", "metadata-notice", "history", "ownership"):
                execute([peer_exe, peer_copy, mode], cwd, timeout=180)
            mac_cli(exe, peer_copy, cwd, ENV)
        check_publish(peer_exe.parent, "PackagedPeerConsumer", rid, record)
        print(f"Candidate {version}; source {record['source']}; package SHA256={record['sha256']}")
        print("Outputs:", args.output)


if __name__ == "__main__":
    main()

