"""Failure-inject the real release publisher without making network requests."""
import copy
import importlib.util
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile
import textwrap
import unittest

sys.dont_write_bytecode = True
ROOT = Path(sys.argv[1]).resolve()
sys.argv = sys.argv[:1]
spec = importlib.util.spec_from_file_location("release", ROOT / "packaging/Release.py")
release = importlib.util.module_from_spec(spec)
spec.loader.exec_module(release)


class FakeGitHub:
    def __init__(self, failure=None, existing=False):
        self.failure = failure
        self.calls = []
        self.draft = existing
        self.public = False
        self.uploaded = []
        self.assets = []
        self.body = "Existing notes"

    def call(self, *args, optional=False):
        self.calls.append(args)
        command = args[1]
        if command == "view":
            return json.dumps({"isDraft": True, "body": self.body, "assets": self.assets}) if self.draft else None
        if "--notes-file" in args:
            self.body = Path(args[args.index("--notes-file") + 1]).read_text()
        if command == "create":
            assert "--draft" in args and "--verify-tag" in args
            self.draft = True
        if command == "upload":
            assert self.draft and not self.public
            if self.failure == "upload":
                raise RuntimeError("Injected partial upload failure")
            self.uploaded = [Path(a) for a in args[3:] if a != "--clobber"]
        if command == "download":
            if self.failure == "download":
                raise RuntimeError("Injected verification download failure")
            directory = Path(args[args.index("--dir") + 1])
            directory.mkdir()
            for file in self.uploaded:
                shutil.copyfile(file, directory / file.name)
            if self.failure == "corrupt":
                (directory / self.uploaded[0].name).write_text("corrupted")
            if self.failure == "missing":
                (directory / self.uploaded[0].name).unlink()
        if command == "edit" and "--draft=false" in args:
            assert self.draft and self.uploaded
            self.public = True
            self.draft = False
        return ""


class ReleaseTests(unittest.TestCase):
    def setUp(self):
        scratch_parent = os.environ.get("TMPDIR") or (tempfile.gettempdir() if os.name == "nt" else "/var/tmp")
        self.temp = tempfile.TemporaryDirectory(prefix="cmr-release-test-", dir=scratch_parent)
        self.addCleanup(self.temp.cleanup)
        # Production runs on Linux; make its nested verification scratch portable in tests.
        self.old_tmpdir = os.environ.get("TMPDIR")
        os.environ["TMPDIR"] = self.temp.name
        self.addCleanup(self.restore_tmpdir)
        self.root = Path(self.temp.name)
        self.artifacts = self.root / "artifacts"
        self.artifacts.mkdir()
        for name in release.expected_assets("3.1.1", False, True):
            (self.artifacts / name).write_text(name)
        self.upload = self.root / "upload"
        release.prepare(self.artifacts, self.upload, "3.1.1", False, True)
        self.needs = {job: {"result": "success", "outputs": {}}
                      for job in (*release.BUILD_JOBS, "release_metadata", "checksums")}
        self.needs["release_metadata"]["outputs"]["game_version"] = "3.1.1"
        self.needs["build-macos"]["outputs"]["signed"] = "false"

    def restore_tmpdir(self):
        if self.old_tmpdir is None:
            os.environ.pop("TMPDIR", None)
        else:
            os.environ["TMPDIR"] = self.old_tmpdir

    def test_failed_matrix_or_checksum_never_contacts_github(self):
        for job in self.needs:
            for result in ("failure", "cancelled", "skipped"):
                with self.subTest(job=job, result=result):
                    needs = copy.deepcopy(self.needs)
                    needs[job]["result"] = result
                    github = FakeGitHub()
                    with self.assertRaises(RuntimeError):
                        release.publish(self.upload, "v3.1.1", needs, github)
                    self.assertEqual(github.calls, [])
                    self.assertFalse(github.public)

    def test_upload_and_verification_failures_remain_private(self):
        for failure in ("upload", "download", "corrupt", "missing"):
            with self.subTest(failure=failure):
                github = FakeGitHub(failure)
                with self.assertRaises(RuntimeError):
                    release.publish(self.upload, "v3.1.1", self.needs, github)
                self.assertTrue(github.draft)
                self.assertFalse(github.public)

    def test_complete_release_publishes_last_and_can_resume_draft(self):
        for existing in (False, True):
            github = FakeGitHub(existing=existing)
            release.publish(self.upload, "v3.1.1", self.needs, github)
            self.assertTrue(github.public)
            self.assertEqual(github.calls[-1], ("release", "edit", "v3.1.1", "--draft=false", "--verify-tag"))

    def test_missing_artifact_and_invalid_checksum(self):
        next(self.artifacts.iterdir()).unlink()
        with self.assertRaises(RuntimeError):
            release.prepare(self.artifacts, self.root / "incomplete", "3.1.1", False, True)
        (self.upload / "SHA256SUMS.txt").write_text("wrong")
        github = FakeGitHub()
        with self.assertRaises(RuntimeError):
            release.publish(self.upload, "v3.1.1", self.needs, github)
        self.assertEqual(github.calls, [])

    def test_obsolete_draft_asset_rejected_before_mutation_and_retryable(self):
        github = FakeGitHub(existing=True)
        valid_asset = next(self.upload.iterdir()).name
        github.assets = [{"name": valid_asset}, {"name": "obsolete-build.zip"}]
        with self.assertRaisesRegex(RuntimeError, "Remove these assets from the draft and retry"):
            release.publish(self.upload, "v3.1.1", self.needs, github)
        self.assertEqual([call[1] for call in github.calls], ["view"])
        self.assertTrue(github.draft)
        self.assertFalse(github.public)
        github.assets.pop()
        release.publish(self.upload, "v3.1.1", self.needs, github)
        self.assertTrue(github.public)

    def test_workflow_gate_covers_every_build(self):
        workflow = (ROOT / ".github/workflows/ReleaseBuilds.yml").read_text()
        self.assertNotIn("types: [published]", workflow)
        publication = workflow.split("  publish-release:\n", 1)[1]
        needs = publication.split("    needs:\n", 1)[1].split("    if:", 1)[0]
        self.assertEqual({line.strip()[2:] for line in needs.splitlines()}, set(self.needs))
        self.assertIn("success() && github.event_name == 'push' && github.ref_type == 'tag'", publication)
        self.assertIn("RELEASE_NEEDS: ${{ toJSON(needs) }}", publication)
        self.assertIn("run: python3 packaging/Release.py publish", publication)
        self.assertNotIn("contents: write", workflow.split("  publish-release:", 1)[0])

    def test_android_release_apk_verifies_dual_abi(self):
        self.assertIn("CroMagRally-3.1.1-android.apk", release.expected_assets("3.1.1", False, True))
        self.assertIn("CroMagRally-3.1.1-android-throwaway.apk", release.expected_assets("3.1.1", False, False))

        workflow = (ROOT / ".github/workflows/ReleaseBuilds.yml").read_text()
        android_section = workflow.split("  build-android:\n", 1)[1].split("  android-sign:\n", 1)[0]
        self.assertIn("ABIS: arm64-v8a x86_64", android_section)
        self.assertIn('"lib/arm64-v8a/libmain.so"', android_section)
        self.assertIn('"lib/x86_64/libmain.so"', android_section)
        self.assertIn("name: unsigned-android", android_section)
        # Build job must never see signing secrets or the android-release environment.
        android_code = "\n".join(
            line for line in android_section.splitlines() if not line.lstrip().startswith("#")
        )
        for forbidden in ("ANDROID_KEYSTORE", "ANDROID_KEYSTORE_PASSWORD", "ANDROID_SIGNING_KEY", "android-release", "environment:"):
            self.assertNotIn(forbidden, android_code)

    def test_android_signing_job_is_isolated_and_environment_gated(self):
        workflow = (ROOT / ".github/workflows/ReleaseBuilds.yml").read_text()
        sign_section = workflow.split("  android-sign:\n", 1)[1].split("  build-ios:\n", 1)[0]
        self.assertNotIn("actions/checkout", sign_section)
        self.assertIn("environment: ${{ github.event_name == 'push' && 'android-release' || '' }}", sign_section)
        self.assertIn("name: unsigned-android", sign_section)
        self.assertIn("vars.ANDROID_CERTIFICATE_SHA256", sign_section)
        self.assertIn("--v1-signing-enabled false", sign_section)
        self.assertIn("--v4-signing-enabled false", sign_section)

        checksums_section = workflow.split("  checksums:\n", 1)[1].split("  publish-release:\n", 1)[0]
        self.assertIn("android-sign", checksums_section)
        self.assertIn("pattern: CroMagRally-*", checksums_section)

    def test_apple_mobile_release_uploads_dsym_archives(self):
        expected = release.expected_assets("3.1.1", False, True)
        self.assertIn("CroMagRally-3.1.1-ios-dSYM.zip", expected)
        self.assertIn("CroMagRally-3.1.1-tvos-dSYM.zip", expected)

        workflow = (ROOT / ".github/workflows/ReleaseBuilds.yml").read_text()
        ios_section = workflow.split("  build-ios:\n", 1)[1].split("  build-tvos:\n", 1)[0]
        tvos_section = workflow.split("  build-tvos:\n", 1)[1].split("  build-linux-deb:\n", 1)[0]
        self.assertIn("CroMagRally-${{ env.GAME_VERSION }}-ios-dSYM.zip", ios_section)
        self.assertIn("CroMagRally-${{ env.GAME_VERSION }}-tvos-dSYM.zip", tvos_section)

    def test_signing_disclosure_changes_on_draft_retry(self):
        uploads = {}
        for signed in (False, True):
            artifacts = self.root / f"signing-artifacts-{signed}"
            artifacts.mkdir()
            for name in release.expected_assets("3.1.1", signed, True):
                (artifacts / name).write_text(name)
            uploads[signed] = self.root / f"signing-upload-{signed}"
            release.prepare(artifacts, uploads[signed], "3.1.1", signed, True)
        for previous, current in ((False, True), (True, False)):
            github = FakeGitHub(failure="upload", existing=True)
            needs = copy.deepcopy(self.needs)
            needs["build-macos"]["outputs"]["signed"] = str(previous).lower()
            with self.assertRaises(RuntimeError):
                release.publish(uploads[previous], "v3.1.1", needs, github)
            github.failure = None
            needs["build-macos"]["outputs"]["signed"] = str(current).lower()
            release.publish(uploads[current], "v3.1.1", needs, github)
            self.assertEqual(github.body, release.signing_notice(current) + "Existing notes")
            self.assertTrue(github.public)


def extract_step_script(workflow_text, step_name):
    """Return the dedented bash script for the named workflow step."""
    lines = workflow_text.splitlines()
    start = next(i for i, line in enumerate(lines) if line.strip() == f"- name: {step_name}")
    run_line = next(i for i in range(start, len(lines)) if lines[i].strip() == "run: |")
    indent = len(lines[run_line]) - len(lines[run_line].lstrip())
    body = []
    for line in lines[run_line + 1:]:
        if line.strip() and len(line) - len(line.lstrip()) <= indent:
            break
        body.append(line)
    return textwrap.dedent("\n".join(body))


@unittest.skipIf(os.name == "nt", "ReleaseBuilds.yml android-sign step runs on Linux runners")
class AndroidSigningStepTests(unittest.TestCase):
    """Execute ReleaseBuilds.yml's 'Align, sign, and verify APK' step offline."""

    OURS = "4f" * 32
    OTHER = "c6" * 32
    # Output of `apksigner verify --verbose --print-certs` on build-tools 36 and 37+.
    OLD = (
        "Verifies\n"
        "Verified using v1 scheme (JAR signing): false\n"
        "Verified using v2 scheme (APK Signature Scheme v2): true\n"
        "Verified using v3 scheme (APK Signature Scheme v3): true\n"
        "Signer #1 certificate DN: CN=Cro-Mag Rally Sideload Release, O=jm2\n"
        "Signer #1 certificate SHA-256 digest: {}\n"
        "Signer #1 certificate SHA-1 digest: 00\n"
        "Signer #1 public key SHA-256 digest: " + "aa" * 32 + "\n"
    )
    NEW = (
        "Verifies\n"
        "Verified using v1 scheme (JAR signing): false\n"
        "Verified using v2 scheme (APK Signature Scheme v2): true\n"
        "Verified using v3 scheme (APK Signature Scheme v3): true\n"
        "V3.0 Signer: certificate DN: CN=Cro-Mag Rally Sideload Release, O=jm2\n"
        "V3.0 Signer: certificate SHA-256 digest: {}\n"
        "V3.0 Signer: certificate SHA-1 digest: 00\n"
        "V3.0 Signer: public key SHA-256 digest: " + "bb" * 32 + "\n"
    )

    def run_step(self, certs, *, production=True, pin=OURS, keystore="a2V5",
                 keystore_password="secret-password", verifies=True,
                 zipalign_check_ok=True):
        scratch_parent = os.environ.get("TMPDIR") or "/var/tmp"
        with tempfile.TemporaryDirectory(prefix="cmr-android-sign-test-", dir=scratch_parent) as scratch:
            tmp = Path(scratch)
            tools = tmp / "sdk/build-tools/37.0.0"
            tools.mkdir(parents=True)
            fake_bin = tmp / "bin"
            fake_bin.mkdir()
            (tmp / "unsigned").mkdir()
            (tmp / "unsigned/app-release-unsigned.apk").write_bytes(b"unsigned-apk")
            (tmp / "certs").write_text(certs, encoding="utf-8")

            # Stand-in zipalign validates -P 16 4 and copies/checks the APK.
            zipalign = tools / "zipalign"
            zipalign.write_text(
                "#!/usr/bin/env bash\n"
                "set -euo pipefail\n"
                'printf "%s\\n" "$*" >> "$RUNNER_TEMP/zipalign.log"\n'
                'if [ "$1" = "-c" ]; then\n'
                f'  exit {0 if zipalign_check_ok else 1}\n'
                "fi\n"
                'cp "${@: -2:1}" "${@: -1}"\n',
                encoding="utf-8",
            )
            zipalign.chmod(0o755)

            # Stand-in apksigner records argv, checks keystore mode 0600, verifies
            # passwords come only from env, and emits fixture cert output.
            apksigner = tools / "apksigner"
            apksigner.write_text(
                "#!/usr/bin/env bash\n"
                "set -euo pipefail\n"
                'printf "%s\\n" "$*" >> "$RUNNER_TEMP/apksigner.log"\n'
                'if [ "$1" = "sign" ]; then\n'
                '  ks=""; out=""\n'
                '  args=("$@")\n'
                '  for ((i=0; i<${#args[@]}; i++)); do\n'
                '    case "${args[$i]}" in\n'
                '      --ks) ks="${args[$((i+1))]}" ;;\n'
                '      --out) out="${args[$((i+1))]}" ;;\n'
                '    esac\n'
                '  done\n'
                '  python3 - "$ks" "$RUNNER_TEMP/ks_mode" << \'PY\'\n'
                "import os, stat, sys\n"
                "mode = stat.S_IMODE(os.stat(sys.argv[1]).st_mode)\n"
                "open(sys.argv[2], 'w').write(oct(mode))\n"
                "PY\n"
                '  cp "${@: -1}" "$out"\n'
                '  exit 0\n'
                "fi\n"
                f'cat "$RUNNER_TEMP/certs"; exit {0 if verifies else 1}\n',
                encoding="utf-8",
            )
            apksigner.chmod(0o755)

            # Stand-in keytool so smoke tests run offline even without a JDK.
            keytool = fake_bin / "keytool"
            keytool.write_text(
                "#!/usr/bin/env bash\n"
                "set -euo pipefail\n"
                'args=("$@")\n'
                'for ((i=0; i<${#args[@]}; i++)); do\n'
                '  if [ "${args[$i]}" = "-keystore" ]; then\n'
                '    printf "throwaway-p12" > "${args[$((i+1))]}"\n'
                '  fi\n'
                'done\n',
                encoding="utf-8",
            )
            keytool.chmod(0o755)

            summary = tmp / "summary"
            github_env = tmp / "github_env"
            summary.write_text("", encoding="utf-8")
            github_env.write_text("", encoding="utf-8")

            env = {
                "PATH": f"{fake_bin}:{os.environ['PATH']}",
                "ANDROID_HOME": str(tmp / "sdk"),
                "RUNNER_TEMP": str(tmp),
                "GITHUB_STEP_SUMMARY": str(summary),
                "GITHUB_ENV": str(github_env),
                "GAME_VERSION": "3.2.1",
                "PRODUCTION": "true" if production else "false",
                "KEYSTORE": keystore if production else "",
                "KEYSTORE_PASSWORD": keystore_password if production else "",
                "CERTIFICATE": pin,
                "BUILD_TOOLS_VERSION": "37.0.0",
            }
            workflow = (ROOT / ".github/workflows/ReleaseBuilds.yml").read_text(encoding="utf-8")
            script = extract_step_script(workflow, "Align, sign, and verify APK")
            result = subprocess.run(
                ["bash", "-c", script],
                cwd=tmp,
                env=env,
                capture_output=True,
                text=True,
                check=False,
            )

            # Temporary keystore and staging files must ALWAYS be removed (success or failure).
            self.assertFalse((tmp / "android.keystore").exists(), "keystore was left behind")
            self.assertFalse((tmp / "CroMagRally-aligned.apk").exists(), "aligned APK was left behind")
            self.assertFalse((tmp / "CroMagRally-signed.apk").exists(), "staged APK was left behind")

            apksigner_log = (tmp / "apksigner.log").read_text(encoding="utf-8") if (tmp / "apksigner.log").exists() else ""
            if keystore_password:
                self.assertNotIn(keystore_password, apksigner_log, "password leaked onto apksigner argv")

            ks_mode = (tmp / "ks_mode").read_text(encoding="utf-8") if (tmp / "ks_mode").exists() else None
            outputs = sorted(p.name for p in tmp.glob("CroMagRally-*.apk"))
            return result, outputs, github_env.read_text(encoding="utf-8"), summary.read_text(encoding="utf-8"), ks_mode, apksigner_log

    def test_production_requires_pinned_certificate_and_supports_old_and_new_apksigner(self):
        colons = ":".join(["4F"] * 32)  # format printed by keytool
        for form in (self.OLD, self.NEW):
            for pin in (self.OURS, colons):
                result, outputs, gh_env, summary, ks_mode, log = self.run_step(form.format(self.OURS), pin=pin)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(outputs, ["CroMagRally-3.2.1-android.apk"])
                self.assertIn("ANDROID_ARTIFACT=CroMagRally-3.2.1-android.apk", gh_env)
                self.assertIn("ANDROID_ARTIFACT_NAME=CroMagRally-3.2.1-android", gh_env)
                self.assertIn("### CroMagRally-3.2.1-android.apk", summary)
                self.assertEqual(ks_mode, oct(0o600))
                self.assertIn("--ks-pass env:KEYSTORE_PASSWORD", log)
                self.assertIn("--v1-signing-enabled false", log)
                self.assertIn("--v4-signing-enabled false", log)

            result, outputs, _, _, _, _ = self.run_step(form.format(self.OTHER))
            self.assertEqual(result.returncode, 1)
            self.assertEqual(outputs, [], "mismatched APK must not be promoted to output")
            self.assertIn("ANDROID_CERTIFICATE_SHA256", result.stderr)

    def test_production_rejects_missing_config_multiple_signers_and_verification_errors(self):
        for kwargs in (
            {"keystore": ""},
            {"keystore_password": ""},
            {"pin": ""},
            {"pin": "not-a-sha256"},
        ):
            result, outputs, _, _, _, _ = self.run_step(self.NEW.format(self.OURS), **kwargs)
            self.assertEqual(result.returncode, 1, kwargs)
            self.assertEqual(outputs, [])

        for bad_certs in (
            self.NEW.format(self.OURS) + self.OLD.format(self.OTHER),
            self.NEW.format(self.OURS) + f"Extra signer certificate SHA-256 digest: {self.OTHER}\n",
            "unreadable output\n",
            "",
        ):
            result, outputs, _, _, _, _ = self.run_step(bad_certs)
            self.assertEqual(result.returncode, 1, bad_certs)
            self.assertEqual(outputs, [])

        result, outputs, _, _, _, _ = self.run_step(self.NEW.format(self.OURS), verifies=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(outputs, [])

        result, outputs, _, _, _, _ = self.run_step(self.NEW.format(self.OURS), zipalign_check_ok=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(outputs, [])

    def test_smoke_run_uses_throwaway_key_and_still_parses_certificate(self):
        for form in (self.OLD, self.NEW):
            result, outputs, gh_env, summary, ks_mode, _ = self.run_step(
                form.format(self.OTHER), production=False, pin=""
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(outputs, ["CroMagRally-3.2.1-android-throwaway.apk"])
            self.assertIn("ANDROID_ARTIFACT=CroMagRally-3.2.1-android-throwaway.apk", gh_env)
            self.assertIn("ANDROID_ARTIFACT_NAME=CroMagRally-3.2.1-android-throwaway", gh_env)
            self.assertIn("### CroMagRally-3.2.1-android-throwaway.apk", summary)
            self.assertEqual(ks_mode, oct(0o600))

        result, outputs, _, _, _, _ = self.run_step(
            "Signer renamed: SHA-256: " + self.OTHER, production=False, pin=""
        )
        self.assertEqual(result.returncode, 1)
        self.assertEqual(outputs, [])
        self.assertIn("Could not read a single certificate SHA-256", result.stderr)


unittest.main()
