"""Stage and validate the six production RID binaries. Never publish a package."""
import argparse
import ctypes
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import struct
import subprocess
import sys
import xml.etree.ElementTree as ET
import zipfile

from release_identity import STABLE_VERSION_PATTERN, is_stable_version

ROOT = Path(__file__).resolve().parents[1]
RIDS = {f"{os_name}-{arch}": filename for os_name, filename in (
    ("win", "DQD.MIDI.Native.dll"), ("linux", "libDQD.MIDI.Native.so"),
    ("osx", "libDQD.MIDI.Native.dylib")) for arch in ("x64", "arm64")}
SYMBOL = "dqd_midi_get_api"
PACKAGE_DOCUMENTS = {
    "README.md": ROOT / "docs/nuget/README.md",
    "LICENSE.md": ROOT / "LICENSE.md",
}


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def run(*args, cwd=ROOT, capture=False):
    args = [str(a) for a in args]
    print("+", *args, flush=True)
    return subprocess.run(args, cwd=cwd, text=True, check=True, timeout=300,
                          stdout=subprocess.PIPE if capture else None,
                          stderr=subprocess.STDOUT if capture else None).stdout


def digest(data):
    return hashlib.sha256(data).hexdigest()


def relative(rid):
    return f"runtimes/{rid}/native/{RIDS[rid]}"


def machine(data, rid):
    """Read independent object headers, including dynamic-library file type."""
    os_name, arch = rid.split("-")
    expected = {"win": (0x8664, 0xaa64), "linux": (62, 183),
                "osx": (0x1000007, 0x100000c)}[os_name][arch == "arm64"]
    require(len(data) >= 64, f"{rid}: binary too short")
    if os_name == "win":
        require(data[:2] == b"MZ", f"{rid}: not PE")
        pe = struct.unpack_from("<I", data, 60)[0]
        require(data[pe:pe+4] == b"PE\0\0" and pe + 26 <= len(data), "invalid PE header")
        actual = struct.unpack_from("<H", data, pe+4)[0]
        require(struct.unpack_from("<H", data, pe+22)[0] & 0x2000, "PE is not DLL")
        require(struct.unpack_from("<H", data, pe+24)[0] == 0x20b, "not PE32+")
    elif os_name == "linux":
        require(data[:6] == b"\x7fELF\x02\x01", f"{rid}: not little-endian ELF64")
        kind, actual = struct.unpack_from("<HH", data, 16)
        require(kind == 3, "ELF is not ET_DYN")
    else:
        require(data[:4] == b"\xcf\xfa\xed\xfe", f"{rid}: not thin Mach-O 64")
        actual, _, kind = struct.unpack_from("<III", data, 4)
        require(kind == 6, "Mach-O is not MH_DYLIB")
    require(actual == expected, f"{rid}: incorrect machine 0x{actual:x}")
    return f"0x{actual:x}"


def local_rid():
    system = {"Windows": "win", "Linux": "linux", "Darwin": "osx"}[platform.system()]
    arch = {"amd64": "x64", "x86_64": "x64", "arm64": "arm64", "aarch64": "arm64"}[platform.machine().lower()]
    return f"{system}-{arch}"


def inspect(path, rid, build):
    data = path.read_bytes()
    result = {"machine": machine(data, rid)}
    os_name = rid.split("-")[0]
    if os_name == "linux":
        exports = run("nm", "-D", "--defined-only", path, capture=True)
        require([line.split()[-1] for line in exports.splitlines() if line.strip()] == [SYMBOL],
                f"Unexpected ELF exports: {exports}")
        deps = run("readelf", "-dW", path, capture=True)
        require("RPATH" not in deps and "RUNPATH" not in deps, "ELF contains runtime search path")
        require("libasound.so.2" in deps, "Not linked to ALSA")
        versions = run("readelf", "-VW", path, capture=True)
        result.update(exports=exports, dependencies=deps, symbol_versions=versions,
                      loader=run("ldd", path, capture=True))
        require("not found" not in result["loader"], "Unresolved Linux dependencies")
    elif os_name == "osx":
        exports = run("nm", "-gjU", path, capture=True)
        require(exports.strip() == "_" + SYMBOL, f"Unexpected Mach-O exports: {exports}")
        deps = run("otool", "-L", path, capture=True)
        require("@rpath/libDQD.MIDI.Native.dylib" in deps and "CoreMIDI.framework" in deps,
                "Unexpected Mach-O install name or framework dependency")
        for line in deps.splitlines()[1:]:
            name = line.strip().split(" (", 1)[0]
            require(name == "@rpath/libDQD.MIDI.Native.dylib" or
                    name.startswith(("/System/Library/", "/usr/lib/")), f"Non-system dependency: {name}")
        loads = run("otool", "-l", path, capture=True)
        require("LC_RPATH" not in loads, "Mach-O has runtime search path")
        result.update(exports=exports, dependencies=deps, load_commands=loads,
                      undefined_symbols=run("nm", "-m", "-u", path, capture=True),
                      sdk=run("xcrun", "--sdk", "macosx", "--show-sdk-version", capture=True))
    else:
        # Use the actual compiler's directory (CMake records it for VS too).
        candidates = []
        for f in build.glob("CMakeFiles/*/CMakeCXXCompiler.cmake"):
            m = re.search(r'set\(CMAKE_CXX_COMPILER "([^"]+)"\)', f.read_text())
            if m:
                candidates.append(Path(m[1]).with_name("dumpbin.exe"))
        vswhere = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
        vs = run(vswhere, "-latest", "-products", "*", "-property", "installationPath", capture=True).strip()
        candidates += list((Path(vs) / "VC/Tools/MSVC").glob("*/bin/Host*/**/dumpbin.exe"))
        dump = next((p for p in candidates if p.is_file()), None)
        require(dump is not None, "dumpbin not found")
        exports = run(dump, "/EXPORTS", path, capture=True)
        names = re.findall(r"^\s*\d+\s+[0-9A-Fa-f]+\s+[0-9A-Fa-f]+\s+(\S+)", exports, re.M)
        require(names == [SYMBOL], f"Unexpected PE exports: {names}")
        deps = run(dump, "/DEPENDENTS", path, capture=True)
        require(not re.search(r"\b(?:MSVCP|VCRUNTIME|CONCRT)\w*\.dll", deps, re.I),
                "Unexpected dynamic VC runtime")
        result.update(exports=exports, dependencies=deps)
    # This is build-only verification, not a consumer resolver or port open.
    # Bootstrap has no provider/anchor activation; all 20 v3 pointers must be present.
    library = ctypes.CDLL(str(path))
    boot = library.dqd_midi_get_api
    boot.argtypes = (ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p)
    boot.restype = ctypes.c_int32
    table = (ctypes.c_uint64 * 22)()
    require(boot(3, ctypes.sizeof(table), table) == 0, "ABI v3 bootstrap rejected")
    require(struct.unpack_from("<IIII", bytes(table)) == (3, ctypes.sizeof(table), 0, 0)
            and all(table[2:]), "Not a complete production ABI v3 table (flag must be 0)")
    result["bootstrap"] = {"version": 3, "size": ctypes.sizeof(table), "flags": 0, "export": SYMBOL}
    return result


def check_release_linux_dependencies(rid, inspection):
    """Stable releases must not silently raise the observed Q1 runtime requirements."""
    deps = set(re.findall(r"Shared library: \[([^\]]+)\]", inspection["dependencies"]))
    allowed = {"libasound.so.2", "libstdc++.so.6", "libc.so.6"}
    if rid == "linux-arm64":
        allowed.add("ld-linux-aarch64.so.1")
    require(deps == allowed, f"{rid}: direct dependencies differ from Q1: {deps}")
    ceilings = {"GLIBC": (2, 17), "GLIBCXX": (3, 4, 30), "CXXABI": (1, 3, 9), "ALSA": (0, 9)}
    versions = re.findall(r"Name: (\S+)", inspection["symbol_versions"])
    require(bool(versions), f"{rid}: missing ELF version requirements")
    for version in versions:
        m = re.fullmatch(r"(GLIBCXX|GLIBC|CXXABI|ALSA)_(\d+(?:\.\d+)*)", version)
        require(m is not None, f"{rid}: unexpected version requirement {version}")
        family, number = m.groups()
        parts = tuple(map(int, number.split(".")))
        require(parts <= ceilings[family], f"{rid}: {version} exceeds Q1 direct symbol requirements")
    print(f"{rid}: direct ELF dependencies and version requirements within Q1 baseline: {sorted(set(versions))}")


def provenance(version, sha, build_id):
    require(re.fullmatch(STABLE_VERSION_PATTERN + r"(?:-[0-9A-Za-z.-]+)?", version), "Invalid explicit version")
    require(re.fullmatch(r"[a-f0-9]{40}", sha), "Invalid source SHA")
    require(bool(build_id.strip()), "Missing build ID")
    actual = run("git", "rev-parse", "HEAD", capture=True).strip()
    require(actual == sha, f"Source mismatch: HEAD={actual} expected={sha}")
    require(not run("git", "status", "--porcelain", "--untracked-files=no", capture=True).strip(),
            "Tracked source is modified; use clean exact checkout")
    return dict(version=version, source=sha, build_id=build_id, configuration="Release",
                release_tag=f"release-{version}" if is_stable_version(version) else None)


def build_native(stage, version, sha, build_id, rid, work):
    common = provenance(version, sha, build_id)
    require(rid == local_rid(), f"Build on matching native host ({local_rid()})")
    require(not stage.exists() and not work.exists(), "Use fresh native stage and build directories")
    project = {"win": "windows", "linux": "linux", "osx": "macos"}[rid.split("-")[0]]
    options = ["-DCMAKE_BUILD_TYPE=Release"]
    if project == "windows":
        options += ["-A", "ARM64" if rid.endswith("arm64") else "x64"]
    run("cmake", "-S", ROOT / "native" / project, "-B", work, *options)
    run("cmake", "--build", work, "--config", "Release", "--target", "DQD.MIDI.Native")
    files = list(work.rglob(RIDS[rid]))
    require(len(files) == 1, f"Unexpected native build outputs: {files}")
    path = files[0].resolve()
    evidence = inspect(path, rid, work)
    if is_stable_version(version) and rid.startswith("linux-"):
        check_release_linux_dependencies(rid, evidence)
    # Windows library can be mapped until this invocation exits; copying is safe.
    target = stage / relative(rid)
    target.parent.mkdir(parents=True)
    shutil.copyfile(path, target)
    manifest = dict(common, rid=rid, path=relative(rid), sha256=digest(target.read_bytes()),
                    host=platform.platform(), architecture=platform.machine(),
                    execution_attempt=os.environ.get("GITHUB_RUN_ATTEMPT", ""),
                    runner=os.environ.get("ImageOS", ""), runner_image=os.environ.get("ImageVersion", ""),
                    cmake=run("cmake", "--version", capture=True),
                    compiler_config="\n".join(p.read_text() for p in
                        sorted((work / "CMakeFiles").glob("*/CMake*Compiler.cmake"))),
                    cmake_target="\n".join(line for line in (work / "CMakeCache.txt").read_text().splitlines()
                        if re.match(r"CMAKE_(OSX_DEPLOYMENT_TARGET|VS_WINDOWS_TARGET_PLATFORM_VERSION|GENERATOR_PLATFORM|BUILD_TYPE|SYSTEM_VERSION):", line)),
                    inspection=evidence)
    (stage / "manifests").mkdir()
    (stage / "manifests" / f"{rid}.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(json.dumps(manifest, indent=2))


def validate(stage, version, sha, build_id):
    common = provenance(version, sha, build_id)
    expected = {relative(rid) for rid in RIDS} | {f"manifests/{rid}.json" for rid in RIDS}
    actual = {p.relative_to(stage).as_posix() for p in stage.rglob("*") if p.is_file()}
    require(expected == actual, f"Stage contents mismatch: missing={expected-actual}, extra={actual-expected}")
    manifests = {}
    for rid in RIDS:
        p = stage / relative(rid)
        m = json.loads((stage / "manifests" / f"{rid}.json").read_text(encoding="utf-8"))
        require(all(m.get(k) == v for k, v in common.items()), f"{rid}: mismatched provenance")
        require(m["rid"] == rid and m["path"] == relative(rid), f"{rid}: manifest path mismatch")
        data = p.read_bytes()
        require(not p.is_symlink() and digest(data) == m["sha256"], f"{rid}: hash mismatch")
        require(machine(data, rid) == m["inspection"]["machine"], f"{rid}: machine mismatch")
        require(m["inspection"]["bootstrap"] == {"version": 3, "size": 176, "flags": 0, "export": SYMBOL},
                f"{rid}: non-production bootstrap")
        require(m["inspection"]["exports"] and m["inspection"]["dependencies"] and m["compiler_config"],
                f"{rid}: missing native inspections")
        if is_stable_version(version) and rid.startswith("linux-"):
            check_release_linux_dependencies(rid, m["inspection"])
        manifests[rid] = m
    return manifests


def verify_nuspec(meta, version, sha):
    # Validate package contract and provenance, not optional presentation metadata.
    for key, value in {"id":"DQD.MIDI", "version":version, "readme":"README.md", "license":"MIT"}.items():
        require(meta.findtext("{*}" + key) == value, f"Incorrect nuspec {key}")
    repo = meta.find("{*}repository")
    require(repo is not None and repo.get("commit") == sha and repo.get("type") == "git"
            and repo.get("url") == "https://github.com/logiclrd/DQD.MIDI", "Incorrect repository metadata")
    require(meta.find("{*}license").get("type") == "expression", "Incorrect license metadata")
    require(all(meta.findtext("{*}" + key) for key in ("authors", "description")),
            "Incomplete package metadata")
    require(not meta.findall(".//{*}dependency"), "Unexpected managed dependencies")


def verify_embedded_documents(archive):
    for name, source in PACKAGE_DOCUMENTS.items():
        require(archive.read(name) == source.read_bytes(), f"Incorrect embedded {name} (expected {source.relative_to(ROOT)})")


def verify_package(package, stage, version, sha, build_id):
    manifests = validate(stage, version, sha, build_id)
    require(package.name == f"DQD.MIDI.{version}.nupkg", "Incorrect package filename")
    with zipfile.ZipFile(package) as z:
        names = z.namelist()
        require(len(names) == len(set(names)), "Duplicate ZIP members")
        payload = set(names)
        # NuGet-generated metadata only, plus the explicit payload.
        expected = {relative(rid) for rid in RIDS} | set(PACKAGE_DOCUMENTS) | {
                    "lib/net10.0/DQD.MIDI.dll", "DQD.MIDI.nuspec", "_rels/.rels", "[Content_Types].xml"}
        extra = {n for n in payload if re.fullmatch(r"package/services/metadata/core-properties/[^/]+\.psmdcp", n)}
        require(len(extra) == 1 and payload == expected | extra,
                f"Package contents mismatch: missing={sorted(expected - payload)}, "
                f"unexpected={sorted(payload - (expected | extra))}, "
                f"core-properties entries={sorted(extra)} (expected exactly one)")
        for rid in RIDS:
            data = z.read(relative(rid))
            require(digest(data) == manifests[rid]["sha256"], f"{rid}: packaged hash mismatch")
            machine(data, rid)
        xml = ET.fromstring(z.read("DQD.MIDI.nuspec"))
        meta = xml.find("{*}metadata")
        verify_nuspec(meta, version, sha)
        verify_embedded_documents(z)
        managed = digest(z.read("lib/net10.0/DQD.MIDI.dll"))
    record = dict(provenance(version, sha, build_id), package=package.name, package_id="DQD.MIDI", size_bytes=package.stat().st_size,
                  sha256=digest(package.read_bytes()), managed_sha256=managed, natives=manifests)
    print(f"{package.name} SHA256={record['sha256']}")
    return record


def pack(stage, version, sha, build_id, output):
    validate(stage, version, sha, build_id)
    require(not output.exists(), "Use fresh package output")
    output.mkdir(parents=True)
    run("dotnet", "pack", ROOT / "src/DQD.MIDI/DQD.MIDI.csproj", "-c", "Release", "-o", output,
        f"-p:DqdAssetRoot={stage}", f"-p:DqdPackageVersion={version}", f"-p:DqdSourceCommit={sha}",
        f"-p:DqdBuildId={build_id}", f"-p:DqdPython={sys.executable}", "-p:ContinuousIntegrationBuild=true")
    packages = list(output.glob("*.nupkg"))
    require(len(packages) == 1, "Expected one actual nupkg")
    record = verify_package(packages[0], stage, version, sha, build_id)
    record["managed_toolchain"] = run("dotnet", "--info", capture=True)
    (output / "qualification.json").write_text(json.dumps(record, indent=2), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=("native", "validate", "pack", "verify"))
    parser.add_argument("stage", type=lambda x: Path(x).resolve())
    parser.add_argument("version")
    parser.add_argument("sha")
    parser.add_argument("build_id")
    parser.add_argument("--rid", choices=RIDS)
    parser.add_argument("--work", type=lambda x: Path(x).resolve())
    parser.add_argument("--output", type=lambda x: Path(x).resolve())
    args = parser.parse_args()
    common = args.stage, args.version, args.sha, args.build_id
    if args.command == "native":
        build_native(*common, args.rid, args.work)
    elif args.command == "validate":
        validate(*common)
    elif args.command == "pack":
        pack(*common, args.output)
    else:
        verify_package(args.output, *common)


if __name__ == "__main__":
    main()

