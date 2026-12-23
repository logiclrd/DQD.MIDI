"""Pure identity gate tests; exercise the very function used by the workflow."""
import unittest
from release_identity import select, OWNER, RELEASE_REF, RELEASE_REPO
from package import check_release_linux_dependencies

SHA = "a" * 40


class IdentityTests(unittest.TestCase):
    def select(self, **override):
        args = dict(event="workflow_dispatch", repository=RELEASE_REPO, ref=RELEASE_REF,
                    actor=OWNER, triggering_actor=OWNER, sha=SHA, run_id="123", attempt="1")
        args.update(override)
        return select(**args)

    def test_ordinary(self):
        expected = ("0.0.0-q1.123.1.g" + SHA[:12], SHA, "123.1", "q1")
        self.assertEqual(self.select(), expected)
        self.assertEqual(self.select(event="pull_request", repository="fork/DQD.MIDI"), expected)
        self.assertNotEqual(self.select(attempt="2")[0], expected[0])

    def test_stable(self):
        self.assertEqual(self.select(release_version="1.0.0", expected_source=SHA),
                         ("1.0.0", SHA, "123.1", "r1-stable"))
        self.assertEqual(self.select(release_version="1.0.0", expected_source=SHA,
                                     attempt="2")[2], "123.2")

    def test_bad_stable_requests(self):
        for bad in (dict(event="pull_request"), dict(event="push"), dict(repository="fork/DQD.MIDI"),
                    dict(ref="refs/heads/main"), dict(ref="refs/tags/v1.0.0"),
                    dict(actor="other"), dict(triggering_actor="other"),
                    dict(release_version="1.0"), dict(release_version="1.0.1"),
                    dict(release_version=""), dict(expected_source=""), dict(expected_source="b"*40),
                    dict(expected_source=SHA[:12]), dict(release_version="1.0.0\nsource=wrong")):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                args = dict(release_version="1.0.0", expected_source=SHA)
                args.update(bad)
                self.select(**args)

    def test_bad_provenance(self):
        for bad in (dict(sha="a"*39), dict(run_id="0"), dict(attempt="1\n"), dict(event="push")):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                self.select(**bad)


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
