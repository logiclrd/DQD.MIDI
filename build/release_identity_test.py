"""Exercise the identity and package verification functions used by CI."""
import contextlib
import io
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET
import zipfile

from release_identity import select, resolve_git_tag, OWNER, RELEASE_REPO
from package import (ROOT, RIDS, check_release_linux_dependencies, digest, relative,
                     verify_embedded_documents, verify_nuspec)
from verify_published import verify

SHA = "a" * 40
TAG_SHA = "b" * 40


class IdentityTests(unittest.TestCase):
    def select(self, **override):
        args = dict(event="workflow_dispatch", repository=RELEASE_REPO, ref="refs/heads/main",
                    actor=OWNER, triggering_actor=OWNER, sha=SHA, run_id="123", attempt="1",
                    resolve_tag=lambda _: TAG_SHA)
        args.update(override)
        return select(**args)

    def test_ordinary(self):
        expected = ("0.0.0-q1.123.1.g" + SHA[:12], SHA, "123.1", "q1", "")
        self.assertEqual(self.select(), expected)
        self.assertEqual(self.select(event="pull_request", repository="fork/DQD.MIDI"), expected)
        self.assertNotEqual(self.select(attempt="2")[0], expected[0])
        self.assertEqual(self.select(ref="refs/heads/release-1.0.0"), expected)

    def test_stable(self):
        for version in ("1.0.0", "1.0.1", "2.17.103", "0.1.0"):
            tag = f"release-{version}"
            expected = (version, TAG_SHA, "123.1", tag, tag)
            with self.subTest(tag=tag):
                self.assertEqual(self.select(release_tag=tag), expected)
                self.assertEqual(self.select(ref="refs/heads/another-branch", release_tag=tag), expected)
                self.assertEqual(self.select(ref=f"refs/tags/{tag}", sha=TAG_SHA), expected)
                self.assertEqual(self.select(ref=f"refs/tags/{tag}", sha=TAG_SHA, release_tag=tag), expected)
                self.assertEqual(self.select(release_tag=tag, attempt="2")[2], "123.2")

    def test_bad_stable_requests(self):
        for bad in (dict(event="pull_request"), dict(event="push"), dict(repository="fork/DQD.MIDI"),
                    dict(actor="other"), dict(triggering_actor="other"),
                    dict(ref="refs/tags/release-2.0.0"), dict(ref="refs/tags/release-1.0.0"),
                    dict(resolve_tag=lambda _: "b"*12),
                    *[dict(release_tag=tag) for tag in ("1.0.0", "v1.0.0", "release-1.0",
                       "release-01.0.0", "release-1.0.0-rc.1", "release-1.0.0+metadata",
                       "refs/tags/release-1.0.0", "release-1.0.0\nsource=wrong")]):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                args = dict(release_tag="release-1.0.0")
                args.update(bad)
                self.select(**args)
        with self.assertRaises(ValueError):
            self.select(ref="refs/tags/v1.0.0")

    def test_bad_provenance(self):
        for bad in (dict(sha="a"*39), dict(run_id="0"), dict(attempt="1\n"), dict(event="push")):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.select(**bad)

    def test_real_tag_resolution(self):
        # Both lightweight and annotated tags must peel to the commit, not a
        # tag object, and must be distinguished from an identically named branch.
        old_cwd = Path.cwd()
        with tempfile.TemporaryDirectory() as temp:
            try:
                os.chdir(temp)
                def git(*args):
                    return subprocess.check_output(["git", *args], text=True, stderr=subprocess.STDOUT).strip()
                git("init", "-q")
                git("config", "user.name", "Tag test")
                git("config", "user.email", "tag-test@example.invalid")
                git("config", "commit.gpgsign", "false")
                git("config", "tag.gpgsign", "false")
                git("commit", "--allow-empty", "-qm", "first")
                tagged = git("rev-parse", "HEAD")
                git("tag", "release-1.0.0")
                git("tag", "-a", "release-2.0.0", "-m", "annotated")
                git("commit", "--allow-empty", "-qm", "second")
                head = git("rev-parse", "HEAD")
                git("branch", "release-1.0.0")
                git("branch", "release-3.0.0")
                self.assertNotEqual(tagged, head)
                self.assertNotEqual(git("rev-parse", "refs/tags/release-2.0.0"), tagged)
                for tag in ("release-1.0.0", "release-2.0.0"):
                    self.assertEqual(resolve_git_tag(tag), tagged)
                    self.assertEqual(self.select(sha=head, release_tag=tag, resolve_tag=resolve_git_tag)[1], tagged)
                with self.assertRaises(ValueError):
                    resolve_git_tag("release-3.0.0")
            finally:
                os.chdir(old_cwd)


class MetadataTests(unittest.TestCase):
    def metadata(self, version, source=SHA):
        return ET.fromstring(f"""<metadata><id>DQD.MIDI</id><version>{version}</version>
            <authors>logiclrd</authors><description>Revised description</description>
            <readme>README.md</readme><license type="expression">MIT</license>
            <repository type="git" url="https://github.com/logiclrd/DQD.MIDI" commit="{source}"/>
            </metadata>""")

    def test_optional_properties(self):
        # In particular PackageProjectUrl was removed from the project.
        meta = self.metadata("2.3.4")
        verify_nuspec(meta, "2.3.4", SHA)
        ET.SubElement(meta, "projectUrl").text = "https://example.invalid/project"
        ET.SubElement(meta, "title").text = "Revised title"
        verify_nuspec(meta, "2.3.4", SHA)
        with self.assertRaises(RuntimeError):
            verify_nuspec(meta, "2.3.5", SHA)
        with self.assertRaises(RuntimeError):
            verify_nuspec(meta, "2.3.4", TAG_SHA)

    def test_public_package_versions(self):
        # Minimal object headers exercise the actual architecture/hash/identity
        # verifier; these are synthetic records, not native build evidence.
        def image(rid):
            data = bytearray(128)
            arm = rid.endswith("arm64")
            if rid.startswith("win-"):
                data[:2] = b"MZ"
                struct.pack_into("<I", data, 60, 64)
                data[64:68] = b"PE\0\0"
                struct.pack_into("<H", data, 68, 0xaa64 if arm else 0x8664)
                struct.pack_into("<HH", data, 86, 0x2000, 0x20b)
            elif rid.startswith("linux-"):
                data[:6] = b"\x7fELF\x02\x01"
                struct.pack_into("<HH", data, 16, 3, 183 if arm else 62)
            else:
                data[:4] = b"\xcf\xfa\xed\xfe"
                struct.pack_into("<III", data, 4, 0x100000c if arm else 0x1000007, 0, 6)
            return bytes(data)
        natives = {rid: image(rid) for rid in RIDS}
        managed = b"synthetic managed assembly"
        with tempfile.TemporaryDirectory() as temp, contextlib.redirect_stdout(io.StringIO()):
            path = Path(temp) / "public.nupkg"
            for version in ("1.0.0", "2.3.4"):
                record = dict(package_id="DQD.MIDI", version=version, configuration="Release",
                              source=SHA, release_tag=f"release-{version}", managed_sha256=digest(managed),
                              natives={rid: {"sha256": digest(data)} for rid, data in natives.items()})
                with zipfile.ZipFile(path, "w") as z:
                    xml = ET.Element("package")
                    xml.append(self.metadata(version))
                    z.writestr("DQD.MIDI.nuspec", ET.tostring(xml))
                    z.writestr("lib/net10.0/DQD.MIDI.dll", managed)
                    for rid, data in natives.items():
                        z.writestr(relative(rid), data)
                    z.writestr(".signature.p7s", b"synthetic signature")
                verify(path, record)
                for bad in (dict(version="9.8.7", release_tag="release-9.8.7"),
                            dict(release_tag="release-9.8.7"), dict(source=TAG_SHA),
                            dict(managed_sha256="0"*64), dict(version="2.3.4-rc.1", release_tag="release-2.3.4-rc.1")):
                    with self.subTest(version=version, bad=bad), self.assertRaises(RuntimeError):
                        verify(path, dict(record, **bad))


class PackageDocumentTests(unittest.TestCase):
    def test_consumer_readme_mapping_and_bytes(self):
        project = ROOT / "src/DQD.MIDI/DQD.MIDI.csproj"
        xml = ET.parse(project)
        self.assertEqual(xml.findtext(".//PackageReadmeFile"), "README.md")
        readmes = [item for item in xml.findall(".//None") if
                   item.get("Pack") == "true" and item.get("Include", "").endswith("README.md")]
        self.assertEqual(len(readmes), 1)
        self.assertEqual(readmes[0].get("PackagePath"), "/")
        consumer = ROOT / "docs/nuget/README.md"
        self.assertEqual((project.parent / readmes[0].get("Include")).resolve(), consumer)

        with tempfile.TemporaryDirectory() as temp:
            package = Path(temp) / "documents.nupkg"
            for readme in (consumer, ROOT / "README.md"):
                with zipfile.ZipFile(package, "w") as archive:
                    archive.write(readme, "README.md")
                    archive.write(ROOT / "LICENSE.md", "LICENSE.md")
                with zipfile.ZipFile(package) as archive:
                    if readme == consumer:
                        verify_embedded_documents(archive)
                    else:
                        with self.assertRaisesRegex(RuntimeError, "Incorrect embedded README.md"):
                            verify_embedded_documents(archive)


class LinuxRequirementsTests(unittest.TestCase):
    def test_q1_and_rejection(self):
        inspection = {
            "dependencies": "\n".join(f"Shared library: [{lib}]" for lib in
                                       ("libasound.so.2", "libstdc++.so.6", "libc.so.6")),
            "symbol_versions": "Name: GLIBCXX_3.4.30 Name: GLIBC_2.17 Name: ALSA_0.9 Name: CXXABI_1.3.9",
        }
        check_release_linux_dependencies("linux-x64", inspection)
        for version in ("GLIBCXX_3.4.31", "GLIBC_2.18", "CXXABI_1.3.10", "ALSA_1.0", "OTHER_1"):
            with self.subTest(version=version), self.assertRaises(RuntimeError):
                check_release_linux_dependencies("linux-x64", dict(inspection,
                    symbol_versions=inspection["symbol_versions"] + " Name: " + version))
        with self.assertRaises(RuntimeError):
            check_release_linux_dependencies("linux-x64", dict(inspection,
                dependencies=inspection["dependencies"] + " Shared library: [libextra.so]"))


if __name__ == "__main__":
    unittest.main()
