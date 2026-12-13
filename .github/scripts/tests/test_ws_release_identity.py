#!/usr/bin/env python3
"""Release-label and workflow-contract tests for the WS Suite inhibit fork."""

from __future__ import annotations

import importlib.util
import json
import subprocess
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[3]
SCRIPT = ROOT / ".github" / "scripts" / "ws-release-identity.py"
WORKFLOWS = ROOT / ".github" / "workflows"
BUILD = ROOT / ".github" / "scripts" / "build-ws.sh"

REQUIRED_TESTS = (
    "test_qt_helpers",
    "test_pin_combiner",
    "test_tx_inhibit_thread_priority",
    "test_inhibit_status_datagram",
    "test_tx_inhibit_logic",
    "test_tx_inhibit_gate",
)
REQUIRED_BINARIES = ("ws", "eme65", "wsmap", "ws_app_version")


def load_identity():
    spec = importlib.util.spec_from_file_location("ws_release_identity", SCRIPT)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Cannot load {SCRIPT}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class ReleaseIdentityTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.identity = load_identity()

    def test_dated_sourceforge_snapshot(self):
        info = self.identity.parse_label("v3.2.1-261010-inhibit")
        self.assertEqual(info["label"], "3.2.1-261010-inhibit")
        self.assertEqual(info["tag"], "v3.2.1-261010-inhibit")
        self.assertEqual(info["numeric"], "3.2.1")
        self.assertEqual(info["channel"], "DATED")
        self.assertEqual(info["deb"], "ws-3.2.1-261010-inhibit-linux-amd64.deb")
        self.assertEqual(info["exe"], "WS-3.2.1-261010-inhibit-win64.exe")
        self.assertEqual(info["deb_artifact"], "ws-3.2.1-261010-inhibit-linux-amd64-deb")
        self.assertEqual(info["exe_artifact"], "WS-3.2.1-261010-inhibit-win64-installer")

    def test_beta_and_rc(self):
        beta = self.identity.parse_label("3.3.0-beta13-inhibit")
        self.assertEqual(beta["channel"], "BETA")
        self.assertEqual(beta["tag"], "v3.3.0-beta13-inhibit")
        rc = self.identity.parse_label("v3.3.0-rc1-inhibit")
        self.assertEqual(rc["channel"], "RC")
        self.assertEqual(rc["stamp"], "rc1")

    def test_rejects_unsafe_labels(self):
        for label in (
            "3.2.1-inhibit",
            "3.2.1-261099-inhibit",
            "3.2.1-269901-inhibit",
            "3.3.0-beta-inhibit",
            "3.3.0-beta0-inhibit",
            "3.2.1-261010-inhibit-extra",
            "v3.2-261010-inhibit",
            "../3.2.1-261010-inhibit",
        ):
            with self.subTest(label=label):
                with self.assertRaises(ValueError):
                    self.identity.parse_label(label)

    def test_order_and_publish_plan(self):
        self.assertLess(
            self.identity.version_key("3.2.1-261010-inhibit"),
            self.identity.version_key("3.3.0-beta1-inhibit"),
        )
        self.assertLess(
            self.identity.version_key("3.3.0-beta1-inhibit"),
            self.identity.version_key("3.3.0-beta2-inhibit"),
        )
        self.assertLess(
            self.identity.version_key("3.3.0-beta2-inhibit"),
            self.identity.version_key("3.3.0-rc1-inhibit"),
        )
        self.assertLess(
            self.identity.version_key("3.3.0-rc1-inhibit"),
            self.identity.version_key("3.3.0-261201-inhibit"),
        )
        existing = [
            "v3.2.1-261010-inhibit",
            "v3.3.0-beta1-inhibit",
            "v3.0.2-rc5",
            "build/v3.0.2",
        ]
        plan = self.identity.plan_release("3.3.0-beta2-inhibit", existing)
        self.assertEqual(plan["tag"], "v3.3.0-beta2-inhibit")
        self.assertTrue(plan["make_latest"])
        self.assertFalse(plan["prerelease"])
        self.assertEqual(
            plan["demote"],
            ["v3.2.1-261010-inhibit", "v3.3.0-beta1-inhibit"],
        )
        older = self.identity.plan_release("3.2.1-261010-inhibit", ["v3.3.0-beta2-inhibit"])
        self.assertFalse(older["make_latest"])
        self.assertTrue(older["prerelease"])
        self.assertEqual(older["demote"], [])

    def test_notes_name_the_suite_binaries(self):
        info = self.identity.parse_label("3.2.1-261010-inhibit")
        notes = self.identity.release_notes(info, "a" * 40)
        for name in REQUIRED_BINARIES:
            self.assertIn(f"`{name}`", notes)
        self.assertIn("https://github.com/wa1hco/wsjtx-inhibit", notes)
        self.assertIn("https://sourceforge.net/projects/wsjt-x-improved/", notes)
        self.assertIn("ws-3.2.1-261010-inhibit-linux-amd64.deb", notes)
        self.assertIn("WS-3.2.1-261010-inhibit-win64.exe", notes)
        with self.assertRaises(ValueError):
            self.identity.release_notes(info, "abc")

    def test_cli_github_output(self):
        result = subprocess.run(
            ["python3", str(SCRIPT), "--github-output", "--label", "v3.3.0-beta1-inhibit"],
            check=True,
            capture_output=True,
            text=True,
        )
        fields = dict(line.split("=", 1) for line in result.stdout.splitlines())
        self.assertEqual(fields["label"], "3.3.0-beta1-inhibit")
        self.assertEqual(fields["deb"], "ws-3.3.0-beta1-inhibit-linux-amd64.deb")
        plan = subprocess.run(
            ["python3", str(SCRIPT), "--label", "3.3.0-beta1-inhibit", "--plan-release"],
            check=True,
            capture_output=True,
            text=True,
            input=json.dumps(["v3.2.1-260926-inhibit"]),
        )
        self.assertEqual(json.loads(plan.stdout)["demote"], ["v3.2.1-260926-inhibit"])


class WorkflowContractTest(unittest.TestCase):
    def test_build_script_requires_suite_tests_and_binaries(self):
        text = BUILD.read_text(encoding="utf-8")
        for name in REQUIRED_TESTS:
            self.assertIn(name, text)
        for name in REQUIRED_BINARIES:
            self.assertIn(name, text)
        self.assertIn("inhibit-test", text)
        self.assertNotIn("continue-on-error", text)

    def test_ci_builds_linux_and_windows_without_masking_failures(self):
        text = "\n".join(path.read_text(encoding="utf-8") for path in WORKFLOWS.glob("*.yml"))
        self.assertNotIn("continue-on-error", text)
        ci = (WORKFLOWS / "ci.yml").read_text(encoding="utf-8")
        self.assertIn("build-linux.yml", ci)
        self.assertIn("build-windows.yml", ci)
        self.assertIn("build-macos.yml", ci)
        self.assertIn("package: false", ci)
        for name in ("build-linux.yml", "build-windows.yml", "build-macos.yml"):
            self.assertIn("build-ws.sh", (WORKFLOWS / name).read_text(encoding="utf-8"))

    def test_release_workflows_use_inhibit_tags_and_package_names(self):
        release = (WORKFLOWS / "release.yml").read_text(encoding="utf-8")
        public = (WORKFLOWS / "public-release.yml").read_text(encoding="utf-8")
        promote = (WORKFLOWS / "promote-release.yml").read_text(encoding="utf-8")
        linux = (WORKFLOWS / "build-linux.yml").read_text(encoding="utf-8")
        windows = (WORKFLOWS / "build-windows.yml").read_text(encoding="utf-8")
        self.assertIn('"v*-inhibit"', release)
        self.assertIn("ws-release-identity.py", release)
        self.assertIn("package: true", release)
        self.assertIn("ws-${{ inputs.label }}-linux-amd64-deb", linux)
        self.assertIn("build/ws-${{ inputs.label }}-linux-amd64.deb", linux)
        self.assertIn("WS-${{ inputs.label }}-win64-installer", windows)
        self.assertIn("build/WS-${{ inputs.label }}-win64.exe", windows)
        self.assertIn("build-hamlib-windows.sh 4.7.2", windows)
        self.assertNotIn("mingw-w64-ucrt-x86_64-hamlib", windows)
        self.assertIn("https://www.dxatlas.com/OmniRig/Files/OmniRig.zip", windows)
        self.assertIn("OMNIRIG_TYPE_LIB", windows)
        self.assertIn("OMNIRIG_TYPE_LIB", BUILD.read_text(encoding="utf-8"))
        cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn("dumpcpp-qt5", cmake)
        hamlib = (ROOT / ".github/scripts/build-hamlib-windows.sh").read_text(encoding="utf-8")
        self.assertIn("#include <assert.h>", hamlib)
        self.assertIn("publish-ws-release.sh", public)
        self.assertIn("fetch-release-assets.sh", public)
        self.assertIn("fetch-release-assets.sh", promote)
        self.assertIn("publish-ws-release.sh", promote)
        readme = (ROOT / "README.md").read_text(encoding="utf-8")
        self.assertIn("https://github.com/wa1hco/wsjtx-inhibit", readme)
        self.assertIn("https://sourceforge.net/projects/wsjt-x-improved/", readme)
        self.assertIn("v3.2.1-261010-inhibit", readme)
        self.assertIn("v3.3.0-beta1-inhibit", readme)


if __name__ == "__main__":
    unittest.main()
