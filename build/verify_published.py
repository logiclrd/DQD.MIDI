"""Compare a public NuGet package to an already qualified stable manifest.

Repository signing may change ZIP bytes; compare exact binary entries and
identity instead. This tool neither downloads nor publishes packages.
"""
import argparse
import json
from pathlib import Path
import re
import xml.etree.ElementTree as ET
import zipfile

from package import RIDS, digest, machine, relative, require
from release_identity import is_stable_version


def verify(public_package, record):
    require(record["package_id"] == "DQD.MIDI" and is_stable_version(record["version"])
            and record["configuration"] == "Release"
            and record.get("release_tag") == f"release-{record['version']}"
            and re.fullmatch(r"[a-f0-9]{40}", record["source"]),
            "Expected qualified stable release-tag manifest")
    require(set(record["natives"]) == set(RIDS), "Wrong native manifest set")
    with zipfile.ZipFile(public_package) as z:
        names = z.namelist()
        require(len(names) == len(set(names)), "Duplicate ZIP members")
        meta = ET.fromstring(z.read("DQD.MIDI.nuspec")).find("{*}metadata")
        require(meta.findtext("{*}id") == record["package_id"] and
                meta.findtext("{*}version") == record["version"], "Public package identity mismatch")
        repo = meta.find("{*}repository")
        require(repo is not None and repo.get("commit") == record["source"]
                and repo.get("url") == "https://github.com/logiclrd/DQD.MIDI"
                and repo.get("type") == "git", "Public source mismatch")
        managed = "lib/net10.0/DQD.MIDI.dll"
        expected = {managed: record["managed_sha256"]}
        for rid in RIDS:
            data = z.read(relative(rid))
            machine(data, rid)
            expected[relative(rid)] = record["natives"][rid]["sha256"]
        for path, sha in expected.items():
            require(digest(z.read(path)) == sha, f"Public entry mismatch: {path}")
            print(path, sha)
        binaries = {n for n in names if n.lower().endswith((".dll", ".so", ".dylib"))}
        require(binaries == set(expected), "Unexpected binary payload")
    print("Public package identity, repository commit and seven binary hashes match.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", type=Path)
    parser.add_argument("manifest", type=Path)
    args = parser.parse_args()
    verify(args.package, json.loads(args.manifest.read_text(encoding="utf-8")))
