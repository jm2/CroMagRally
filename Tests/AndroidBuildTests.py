"""Exercise production asset extraction, manifest generation, and both build wrappers."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(sys.argv[1]).resolve()
EXTRACT_TEST = Path(sys.argv[2]).resolve()
CMAKE = str(Path(sys.argv[3]).resolve())


def run(args, **kwargs):
    result = subprocess.run([str(a) for a in args], text=True, capture_output=True, **kwargs)
    if result.returncode:
        raise RuntimeError(f"{args}:\n{result.stdout}\n{result.stderr}")


def write(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)


def manifest_test(scratch):
    assets = scratch / "assets"
    write(assets / "Data/z file.bin", "before")
    write(assets / "Data/a.bin", "first")
    command = [CMAKE, f"-DASSETS_DIR={assets}", "-P", ROOT / "packaging/GenerateAssetManifest.cmake"]
    run(command)
    marker = assets / "Data/content.sha256"
    before = marker.read_bytes()
    assert (assets / "Data/files.txt").read_text() == "Data/a.bin\nData/z file.bin\n"
    run(command)
    assert marker.read_bytes() == before, "manifest is not deterministic"
    write(assets / "Data/z file.bin", "after")
    run(command)
    assert marker.read_bytes() != before, "same-version content change did not change identity"
    before = marker.read_bytes()
    (assets / "Data/a.bin").rename(assets / "Data/renamed.bin")
    run(command)
    assert marker.read_bytes() != before, "asset rename did not change identity"
    before = marker.read_bytes()
    for name in ("semi;colon.bin", "nested;dir/asset.bin"):
        invalid = assets / "Data" / name
        write(invalid, "unsupported")
        result = subprocess.run([str(a) for a in command], text=True, capture_output=True)
        assert result.returncode != 0 and "cannot contain semicolons" in result.stderr
        assert marker.read_bytes() == before, "invalid filename changed the current manifest identity"
        invalid.unlink()
        if invalid.parent != assets / "Data":
            invalid.parent.rmdir()
    if os.name != "nt":  # Windows symlink creation requires an optional OS privilege.
        outside = scratch / "outside"
        write(outside / "semi;colon.bin", "outside the staged tree")
        link = assets / "Data/linked"
        link.symlink_to(outside, target_is_directory=True)
        result = subprocess.run([str(a) for a in command], text=True, capture_output=True)
        assert result.returncode != 0 and "directories cannot be symlinks" in result.stderr
        assert marker.read_bytes() == before
        link.unlink()
        (assets / "Data").rename(assets / "RealData")
        (assets / "Data").symlink_to(assets / "RealData", target_is_directory=True)
        result = subprocess.run([str(a) for a in command], text=True, capture_output=True)
        assert result.returncode != 0 and "directories cannot be symlinks" in result.stderr
        assert marker.read_bytes() == before
        (assets / "Data").unlink()
        (assets / "RealData").rename(assets / "Data")


def ignored_assets_test(scratch):
    """The manifest omits what Android's default ignoreAssetsPattern leaves out of the APK."""
    assets = scratch / "ignored-assets"
    command = [CMAKE, f"-DASSETS_DIR={assets}", "-P", ROOT / "packaging/GenerateAssetManifest.cmake"]
    write(assets / "Data/System/gamecontrollerdb.txt", "controllers")
    write(assets / "Data/_file.bin", "files starting with an underscore are packaged")
    run(command)
    marker = assets / "Data/content.sha256"
    before = marker.read_bytes()
    expected = "Data/System/gamecontrollerdb.txt\nData/_file.bin\n"
    assert (assets / "Data/files.txt").read_text() == expected
    ignored = (".DS_Store", ".hidden/asset.bin", "_dir/asset.bin", "System/CVS/Entries",
               "Thumbs.db", "System/PICASA.INI", "notes.scc", "Sub.SCC/asset.bin", "backup.bin~",
               ".git/config", ".svn/entries")
    for name in ignored:
        write(assets / "Data" / name, "not packaged")
    run(command)
    assert (assets / "Data/files.txt").read_text() == expected, "manifest lists files the APK omits"
    assert marker.read_bytes() == before, "files the APK omits changed the content identity"


def wrapper_test(scratch, shell, script):
    repo = scratch / script
    repo.mkdir()
    for wrapper in ("build_android.sh", "build_android.ps1"):
        shutil.copy2(ROOT / wrapper, repo / wrapper)
    shutil.copy2(ROOT / "version.properties", repo / "version.properties")
    shutil.copytree(ROOT / "packaging", repo / "packaging")
    write(repo / "extern/SDL3/CMakeLists.txt", "# fixture")
    sdk = repo / "sdk"
    ndk = sdk / "ndk/29.0.14206865"
    write(ndk / "build/cmake/android.toolchain.cmake", "# fixture")
    write(ndk / "source.properties", "Pkg.Revision = 29.0.14206865\n")

    # Only compilation is stubbed. Both wrappers execute their real configure/cache
    # control flow and invoke the actual CMake interpreter for shared helper scripts.
    stub = repo / "bin/cmake"
    write(stub, """#!/usr/bin/env python3
import os, pathlib, subprocess, sys
args = sys.argv[1:]
if '-P' in args:
    sys.exit(subprocess.call([os.environ['CMR_TEST_CMAKE'], *args]))
if '-B' in args:
    build = pathlib.Path(args[args.index('-B') + 1])
    build.mkdir(parents=True, exist_ok=True)
    generator = args[args.index('-G') + 1] if '-G' in args else 'Unix Makefiles'
    cache = build / 'CMakeCache.txt'
    if cache.exists() and ('CMAKE_GENERATOR:INTERNAL=' + generator + '\\n') not in cache.read_text():
        sys.exit('Generator does not match the previous configuration')
    # Real Android toolchains need not set CMAKE_ANDROID_NDK.
    cache.write_text('CMAKE_BUILD_TYPE:STRING=Release\\nCMAKE_GENERATOR:INTERNAL=' + generator + '\\n')
elif '--build' in args:
    build = pathlib.Path(args[args.index('--build') + 1])
    (build / 'extern/SDL3').mkdir(parents=True, exist_ok=True)
    (build / 'libCroMagRally.so').write_text('game')
    (build / 'extern/SDL3/libSDL3.so').write_text('SDL')
else:
    sys.exit('Unexpected CMake invocation: ' + repr(args))
""")
    stub.chmod(0o755)
    env = dict(os.environ, PATH=str(stub.parent) + os.pathsep + os.environ["PATH"],
               ANDROID_HOME=str(sdk), ANDROID_SDK_ROOT=str(sdk), ABIS="arm64-v8a",
               SKIP_GRADLE="1", CMR_TEST_CMAKE=CMAKE)
    command = [*shell, repo / script]
    run(command, env=env)
    build = repo / "build-android"
    sentinel = build / "incremental-object"
    write(sentinel, "keep")
    run(command, env=env)
    assert sentinel.exists(), f"{script} discarded a matching build tree on its second run"
    if shutil.which("pwsh"):
        alternate = (["pwsh", "-NoProfile", "-File", repo / "build_android.ps1"]
                     if script.endswith(".sh") else ["bash", repo / "build_android.sh"])
        run(alternate, env=env)
        assert sentinel.exists(), "switching wrappers discarded the compatible incremental tree"
    # A different toolchain path, even at the same revision, must force a clean tree.
    moved = sdk / "alternate-ndk"
    ndk.rename(moved)
    env.update(ANDROID_NDK_HOME=str(moved), ANDROID_NDK_ROOT=str(moved))
    run(command, env=env)
    assert not sentinel.exists(), f"{script} retained a different NDK's build tree"
    write(sentinel, "legacy cache")
    (build / "cmr-ndk.stamp").unlink()
    run(command, env=env)
    assert not sentinel.exists(), f"{script} retained an unrecognized legacy build tree"
    print(f"PASS: {script} incremental reuse, changed NDK, legacy cache")


def signing_wrapper_test(scratch, shell, script):
    repo = scratch / f"sign-{script}"
    repo.mkdir()
    for wrapper in ("build_android.sh", "build_android.ps1"):
        shutil.copy2(ROOT / wrapper, repo / wrapper)
    shutil.copy2(ROOT / "version.properties", repo / "version.properties")
    shutil.copytree(ROOT / "packaging", repo / "packaging")
    write(repo / "extern/SDL3/CMakeLists.txt", "# fixture")
    write(repo / "Data/System/gamecontrollerdb.txt", "# fixture")
    write(repo / "LICENSE.md", "license")
    write(repo / "THIRD-PARTY-LICENSES.md", "third-party")

    sdk = repo / "sdk"
    ndk = sdk / "ndk/29.0.14206865"
    write(ndk / "build/cmake/android.toolchain.cmake", "# fixture")
    write(ndk / "source.properties", "Pkg.Revision = 29.0.14206865\n")
    (sdk / "platforms/android-35").mkdir(parents=True)
    build_tools = sdk / "build-tools/37.0.0"
    build_tools.mkdir(parents=True)

    keystore = repo / "release.p12"
    keystore.write_bytes(b"fixture-keystore")
    ours = "ab" * 32
    other = "cd" * 32
    cert_file = repo / "certs.txt"
    cert_file.write_text(
        "Verifies\n"
        f"V3.0 Signer: certificate SHA-256 digest: {ours}\n",
        encoding="utf-8",
    )

    stub_bin = repo / "bin"
    stub_cmake = stub_bin / "cmake"
    write(stub_cmake, """#!/usr/bin/env python3
import os, pathlib, subprocess, sys
args = sys.argv[1:]
if '-P' in args:
    sys.exit(subprocess.call([os.environ['CMR_TEST_CMAKE'], *args]))
if '-B' in args:
    build = pathlib.Path(args[args.index('-B') + 1])
    build.mkdir(parents=True, exist_ok=True)
    generator = args[args.index('-G') + 1] if '-G' in args else 'Unix Makefiles'
    (build / 'CMakeCache.txt').write_text(
        'CMAKE_BUILD_TYPE:STRING=Release\\nCMAKE_GENERATOR:INTERNAL=' + generator + '\\n'
    )
elif '--build' in args:
    build = pathlib.Path(args[args.index('--build') + 1])
    (build / 'extern/SDL3').mkdir(parents=True, exist_ok=True)
    (build / 'libCroMagRally.so').write_text('game')
    (build / 'extern/SDL3/libSDL3.so').write_text('SDL')
else:
    sys.exit('Unexpected CMake invocation: ' + repr(args))
""")
    stub_cmake.chmod(0o755)
    stub_ninja = stub_bin / "ninja"
    write(stub_ninja, "#!/usr/bin/env bash\nexit 0\n")
    stub_ninja.chmod(0o755)

    gradlew = repo / "AndroidBuild/gradlew"
    write(gradlew, """#!/usr/bin/env bash
set -euo pipefail
mkdir -p app/build/outputs/apk/release
printf 'unsigned-release-apk' > app/build/outputs/apk/release/app-release-unsigned.apk
""")
    gradlew.chmod(0o755)

    zipalign = build_tools / "zipalign"
    write(zipalign, """#!/usr/bin/env bash
set -euo pipefail
printf '%s\\n' "$*" >> "$CMR_TEST_LOG_DIR/zipalign.log"
if [ "$1" = "-c" ]; then
    exit 0
fi
cp "${@: -2:1}" "${@: -1}"
""")
    zipalign.chmod(0o755)

    apksigner = build_tools / "apksigner"
    write(apksigner, """#!/usr/bin/env bash
set -euo pipefail
printf '%s\\n' "$*" >> "$CMR_TEST_LOG_DIR/apksigner.log"
if [ "$1" = "sign" ]; then
    out=""
    args=("$@")
    for ((i=0; i<${#args[@]}; i++)); do
        if [ "${args[$i]}" = "--out" ]; then
            out="${args[$((i+1))]}"
        fi
    done
    cp "${@: -1}" "$out"
    exit 0
fi
cat "$CMR_TEST_CERTS"
""")
    apksigner.chmod(0o755)

    base_env = {
        k: v for k, v in os.environ.items()
        if not k.startswith("CMR_") and k not in ("GRADLE_TASK", "SKIP_GRADLE", "ABIS")
    }
    base_env.update(
        PATH=str(stub_bin) + os.pathsep + os.environ["PATH"],
        ANDROID_HOME=str(sdk),
        ANDROID_SDK_ROOT=str(sdk),
        ABIS="arm64-v8a",
        CMR_TEST_CMAKE=CMAKE,
        CMR_TEST_LOG_DIR=str(repo),
        CMR_TEST_CERTS=str(cert_file),
    )
    command = [*shell, repo / script]
    signed_apk = repo / "AndroidBuild/app/build/outputs/apk/release/app-release.apk"

    # Invalid signing combinations must fail fast before Gradle/CMake run.
    for extra in (
        {"GRADLE_TASK": "assembleDebug", "CMR_KEYSTORE": str(keystore), "CMR_KEYSTORE_PASS": "pw"},
        {"GRADLE_TASK": "assembleRelease", "CMR_KEYSTORE": str(repo / "missing.p12"), "CMR_KEYSTORE_PASS": "pw"},
        {"GRADLE_TASK": "assembleRelease", "CMR_KEYSTORE": str(keystore)},
        {"GRADLE_TASK": "assembleRelease", "CMR_KEYSTORE_PASS": "orphan-pw"},
        {"GRADLE_TASK": "assembleRelease", "CMR_KEYSTORE": str(keystore), "CMR_KEYSTORE_PASS": "pw", "CMR_CERTIFICATE_SHA256": "bad"},
    ):
        result = subprocess.run([str(a) for a in command], env={**base_env, **extra}, text=True, capture_output=True)
        assert result.returncode != 0, f"{script} accepted invalid signing env {extra}"
        assert not (repo / "build-android").exists(), f"{script} did not fail fast for {extra}"

    # Valid release signing with colon-separated uppercase pin, alias, and key pass.
    valid_env = {
        **base_env,
        "GRADLE_TASK": "assembleRelease",
        "CMR_KEYSTORE": str(keystore),
        "CMR_KEYSTORE_PASS": "super-secret-store-pass",
        "CMR_KEY_ALIAS": "cmr",
        "CMR_KEY_PASS": "super-secret-key-pass",
        "CMR_CERTIFICATE_SHA256": ":".join(["AB"] * 32),
    }
    run(command, env=valid_env)
    assert signed_apk.is_file(), f"{script} did not produce {signed_apk}"
    apksigner_log = (repo / "apksigner.log").read_text(encoding="utf-8")
    assert "--ks-pass env:CMR_KEYSTORE_PASS" in apksigner_log
    assert "--key-pass env:CMR_KEY_PASS" in apksigner_log
    assert "--ks-key-alias cmr" in apksigner_log
    assert "--v1-signing-enabled false" in apksigner_log
    assert "--v4-signing-enabled false" in apksigner_log
    assert "super-secret-store-pass" not in apksigner_log
    assert "super-secret-key-pass" not in apksigner_log
    zipalign_log = (repo / "zipalign.log").read_text(encoding="utf-8")
    assert "-f -P 16 4" in zipalign_log
    assert "-c -P 16 4" in zipalign_log

    # Mismatched certificate pin must fail and must not overwrite/create the output APK.
    signed_apk.unlink()
    mismatch_env = {**valid_env, "CMR_CERTIFICATE_SHA256": other}
    result = subprocess.run([str(a) for a in command], env=mismatch_env, text=True, capture_output=True)
    assert result.returncode != 0, f"{script} accepted mismatched CMR_CERTIFICATE_SHA256"
    assert not signed_apk.exists(), f"{script} left a mismatched signed APK behind"
    print(f"PASS: {script} local release signing and pin verification")


with tempfile.TemporaryDirectory(prefix="cmr-android-tests-", dir=os.environ.get("TMPDIR") or (tempfile.gettempdir() if os.name == "nt" else "/var/tmp")) as folder:
    scratch = Path(folder)
    run([EXTRACT_TEST, scratch])
    manifest_test(scratch)
    ignored_assets_test(scratch)
    if os.name != "nt":
        wrapper_test(scratch, ["bash"], "build_android.sh")
        signing_wrapper_test(scratch, ["bash"], "build_android.sh")
        pwsh = shutil.which("pwsh")
        if pwsh:
            wrapper_test(scratch, [pwsh, "-NoProfile", "-File"], "build_android.ps1")
            signing_wrapper_test(scratch, [pwsh, "-NoProfile", "-File"], "build_android.ps1")
        else:
            print("PowerShell wrapper test skipped: pwsh is not installed")
    print("PASS: extraction recovery and same-version content updates")
