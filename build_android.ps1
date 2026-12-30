param(
    [switch]$Run,
    [string[]]$Abi
)

$ErrorActionPreference = "Stop"

# PowerShell 7.4+ defaults $PSNativeCommandUseErrorActionPreference to $true, which turns any
# non-zero exit from a native command into a terminating error under "Stop". This script polls
# native tools that are *expected* to fail transiently (e.g. `adb get-state` while an emulator
# boots) and already checks $LASTEXITCODE explicitly where a failure matters, so opt out of the
# auto-throw to keep the -Run wait loop from aborting on the first pre-boot poll.
if (Get-Variable -Name PSNativeCommandUseErrorActionPreference -Scope Global -ErrorAction SilentlyContinue) {
    $PSNativeCommandUseErrorActionPreference = $false
}

$HostIsWindows = Get-Variable -Name IsWindows -ValueOnly -ErrorAction SilentlyContinue
$HostIsLinux = Get-Variable -Name IsLinux -ValueOnly -ErrorAction SilentlyContinue
$HostIsMacOS = Get-Variable -Name IsMacOS -ValueOnly -ErrorAction SilentlyContinue

if ($null -eq $HostIsWindows) {
    $HostIsWindows = $env:OS -eq "Windows_NT"
}
if ($null -eq $HostIsLinux) {
    $HostIsLinux = $false
}
if ($null -eq $HostIsMacOS) {
    $HostIsMacOS = $false
}

$RootDir = if ([string]::IsNullOrWhiteSpace($PSScriptRoot)) {
    (Get-Location).Path
}
else {
    $PSScriptRoot
}
$RootDir = [System.IO.Path]::GetFullPath($RootDir)
Set-Location -LiteralPath $RootDir

$AndroidCompilePlatform = "android-35"
$AndroidBuildToolsVersion = "37.0.0"
$AndroidNdkVersion = "29.0.14206865"
$GradleTask = if ([string]::IsNullOrWhiteSpace($env:GRADLE_TASK)) {
    "assembleDebug"
}
else {
    $env:GRADLE_TASK
}

function Get-CanonicalProperty {
    param (
        [string]$File,
        [string]$Name
    )

    if (-not (Test-Path -LiteralPath $File -PathType Leaf)) {
        throw "Canonical metadata file is missing: $File"
    }

    $Pattern = "^{0}=(.*)$" -f [regex]::Escape($Name)
    $Value = $null
    foreach ($Line in [System.IO.File]::ReadAllLines($File)) {
        if ($Line -match $Pattern) {
            if ($null -ne $Value) {
                throw "Duplicate $Name entry in $File."
            }
            $Value = $Matches[1].Trim()
        }
    }

    if ([string]::IsNullOrWhiteSpace($Value)) {
        throw "Missing $Name entry in $File."
    }
    return $Value
}

$VersionProperties = Join-Path $RootDir "version.properties"
$GameIdentifier = Get-CanonicalProperty $VersionProperties "GAME_IDENTIFIER"

function Test-AndroidSdkPath {
    param ([string]$Path)

    if ([string]::IsNullOrWhiteSpace($Path) -or -not (Test-Path -LiteralPath $Path -PathType Container)) {
        return $false
    }

    if ($env:SKIP_GRADLE -eq "1") {
        return $true
    }

    return (Test-Path -LiteralPath (Join-Path $Path "platforms/$AndroidCompilePlatform") -PathType Container) `
        -and (Test-Path -LiteralPath (Join-Path $Path "build-tools/$AndroidBuildToolsVersion") -PathType Container)
}

function Test-AndroidNdkPath {
    param ([string]$Path)

    if ([string]::IsNullOrWhiteSpace($Path)) {
        return $false
    }

    $Toolchain = Join-Path $Path "build/cmake/android.toolchain.cmake"
    $SourceProperties = Join-Path $Path "source.properties"
    if (-not (Test-Path -LiteralPath $Toolchain -PathType Leaf) `
        -or -not (Test-Path -LiteralPath $SourceProperties -PathType Leaf)) {
        return $false
    }

    $Revision = $null
    foreach ($Line in Get-Content -LiteralPath $SourceProperties) {
        if ($Line -match '^\s*Pkg\.Revision\s*=\s*(.*?)\s*$') {
            $Revision = $Matches[1]
            break
        }
    }

    return $Revision -eq $AndroidNdkVersion
}

if (-not (Get-Command ninja -ErrorAction SilentlyContinue)) {
    throw "Ninja is not found in PATH. Install Ninja (for example, 'winget install ninja') or add it to PATH."
}

function Get-UserHome {
    if ($env:HOME) {
        return $env:HOME
    }
    if ($env:USERPROFILE) {
        return $env:USERPROFILE
    }
    return [Environment]::GetFolderPath([Environment+SpecialFolder]::UserProfile)
}

function Set-EnvFromFirstExistingPath {
    param (
        [string]$Name,
        [string[]]$Candidates
    )

    foreach ($Candidate in $Candidates) {
        if ($Candidate -and (Test-Path -LiteralPath $Candidate -PathType Container)) {
            Set-Item -Path "env:$Name" -Value $Candidate
            Write-Host "Auto-detected ${Name}: $Candidate"
            return
        }
    }
}

$HomeDir = Get-UserHome
if (-not $env:JAVA_HOME) {
    $PossibleJava = if ($HostIsMacOS) {
        @(
            "/Applications/Android Studio.app/Contents/jbr/Contents/Home",
            "/Applications/Android Studio.app/Contents/jre/Contents/Home"
        )
    }
    elseif ($HostIsLinux) {
        @(
            "/opt/android-studio/jbr",
            "$HomeDir/android-studio/jbr",
            "/snap/android-studio/current/android-studio/jbr"
        )
    }
    else {
        @(
            "$env:ProgramFiles\Android\Android Studio\jbr",
            "$env:ProgramFiles\Android\Android Studio\jre",
            "${env:ProgramFiles(x86)}\Android\Android Studio\jbr",
            "${env:ProgramFiles(x86)}\Android\Android Studio\jre"
        )
    }
    Set-EnvFromFirstExistingPath "JAVA_HOME" $PossibleJava
}

$SdkCandidates = @()
if ($env:ANDROID_HOME) {
    $SdkCandidates += $env:ANDROID_HOME
}
if ($env:ANDROID_SDK_ROOT) {
    $SdkCandidates += $env:ANDROID_SDK_ROOT
}
if ($HostIsMacOS) {
    $SdkCandidates += "$HomeDir/Library/Android/sdk"
}
elseif ($HostIsLinux) {
    $SdkCandidates += "$HomeDir/Android/Sdk"
}
else {
    $SdkCandidates += "$env:LOCALAPPDATA\Android\Sdk"
}

$DetectedAndroidHome = $null
foreach ($SdkPath in $SdkCandidates) {
    if (Test-AndroidSdkPath $SdkPath) {
        $DetectedAndroidHome = [System.IO.Path]::GetFullPath($SdkPath)
        break
    }
}

if (-not $DetectedAndroidHome) {
    throw "Neither ANDROID_HOME nor ANDROID_SDK_ROOT points to a usable Android SDK, and none was auto-detected. Packaging requires $AndroidCompilePlatform and build-tools $AndroidBuildToolsVersion."
}
$env:ANDROID_HOME = $DetectedAndroidHome
$env:ANDROID_SDK_ROOT = $DetectedAndroidHome
Write-Host "=== Using Android SDK at $DetectedAndroidHome ==="

$PinnedSdkNdk = Join-Path $DetectedAndroidHome "ndk/$AndroidNdkVersion"
$DetectedAndroidNdk = $null
$NdkCandidates = @($PinnedSdkNdk, $env:ANDROID_NDK_HOME, $env:ANDROID_NDK_ROOT)
foreach ($NdkPath in $NdkCandidates) {
    if (Test-AndroidNdkPath $NdkPath) {
        $DetectedAndroidNdk = [System.IO.Path]::GetFullPath($NdkPath)
        break
    }
}

if (-not $DetectedAndroidNdk) {
    throw "Android NDK $AndroidNdkVersion is required. Install it with: sdkmanager --install `"ndk;$AndroidNdkVersion`""
}
$env:ANDROID_NDK_HOME = $DetectedAndroidNdk
$env:ANDROID_NDK_ROOT = $DetectedAndroidNdk
Write-Host "=== Using Android NDK $AndroidNdkVersion at $DetectedAndroidNdk ==="

# Validate optional local release signing configuration up front so a typo or
# missing password fails immediately instead of after compiling native libraries.
$SignReleaseApk = $false
$PinnedCertSha256 = $null
$ZipalignBin = $null
$ApksignerBin = $null
if ($env:SKIP_GRADLE -ne "1") {
    if (-not [string]::IsNullOrEmpty($env:CMR_KEYSTORE)) {
        if ($GradleTask -ne "assembleRelease") {
            throw "CMR_KEYSTORE is only supported with GRADLE_TASK=assembleRelease (got $GradleTask)."
        }
        if (-not (Test-Path -LiteralPath $env:CMR_KEYSTORE -PathType Leaf)) {
            throw "CMR_KEYSTORE file not found: $($env:CMR_KEYSTORE)"
        }
        if ([string]::IsNullOrEmpty($env:CMR_KEYSTORE_PASS)) {
            throw "CMR_KEYSTORE requires CMR_KEYSTORE_PASS."
        }
        if (-not [string]::IsNullOrEmpty($env:CMR_CERTIFICATE_SHA256)) {
            $PinnedCertSha256 = ($env:CMR_CERTIFICATE_SHA256 -replace '[:\s]', '').ToLowerInvariant()
            if ($PinnedCertSha256 -notmatch '^[0-9a-f]{64}$') {
                throw "CMR_CERTIFICATE_SHA256 must be a 64-hex-character SHA-256 digest."
            }
        }
        $BuildToolsDir = Join-Path $DetectedAndroidHome "build-tools/$AndroidBuildToolsVersion"
        $ZipalignName = if ($HostIsWindows) { "zipalign.exe" } else { "zipalign" }
        $ApksignerName = if ($HostIsWindows) { "apksigner.bat" } else { "apksigner" }
        $ZipalignBin = Join-Path $BuildToolsDir $ZipalignName
        $ApksignerBin = Join-Path $BuildToolsDir $ApksignerName
        if (-not (Test-Path -LiteralPath $ZipalignBin -PathType Leaf) `
            -or -not (Test-Path -LiteralPath $ApksignerBin -PathType Leaf)) {
            throw "build-tools $AndroidBuildToolsVersion must provide $ZipalignName and $ApksignerName in $BuildToolsDir."
        }
        $SignReleaseApk = $true
    }
    elseif (-not [string]::IsNullOrEmpty($env:CMR_KEYSTORE_PASS) `
        -or -not [string]::IsNullOrEmpty($env:CMR_KEY_ALIAS) `
        -or -not [string]::IsNullOrEmpty($env:CMR_KEY_PASS) `
        -or -not [string]::IsNullOrEmpty($env:CMR_CERTIFICATE_SHA256)) {
        throw "CMR_KEYSTORE_PASS, CMR_KEY_ALIAS, CMR_KEY_PASS, and CMR_CERTIFICATE_SHA256 require CMR_KEYSTORE."
    }
}

$AndroidDir = Join-Path $RootDir "AndroidBuild"
$SdlDir = Join-Path $RootDir "extern/SDL3"

if (-not (Test-Path -LiteralPath (Join-Path $SdlDir "CMakeLists.txt") -PathType Leaf)) {
    throw "SDL3 submodule is missing at $SdlDir. Run: git submodule update --init --recursive"
}
Write-Host "=== Using SDL3 submodule at $SdlDir ==="

function Get-RequestedAbis {
    $Values = @()
    if ($Abi) {
        $Values += $Abi
    }
    elseif ($env:ABIS) {
        $Values += $env:ABIS
    }
    else {
        $Values += @("x86_64", "arm64-v8a")
    }

    return @($Values |
        ForEach-Object { $_ -split '[,\s]+' } |
        Where-Object { -not [string]::IsNullOrWhiteSpace($_) } |
        Select-Object -Unique)
}

function Get-BuildDirForAbi {
    param ([string]$AbiName)

    switch ($AbiName) {
        "arm64-v8a" { return (Join-Path $RootDir "build-android") }
        "x86_64" { return (Join-Path $RootDir "build-android-x86") }
        default { throw "Unsupported Android ABI '$AbiName'. Supported ABIs: arm64-v8a, x86_64." }
    }
}

function Build-Abi {
    param (
        [string]$AbiName,
        [string]$BuildDir
    )

    $JniLibsDir = Join-Path $AndroidDir "app/src/main/jniLibs/$AbiName"
    $Toolchain = Join-Path $DetectedAndroidNdk "build/cmake/android.toolchain.cmake"

    Write-Host "=== Building for $AbiName in $BuildDir ==="

    & cmake "-DBUILD_DIR=$BuildDir" "-DNDK_DIR=$DetectedAndroidNdk" `
        -DMODE=CHECK -P (Join-Path $RootDir "packaging/AndroidNDKCache.cmake")
    if ($LASTEXITCODE -ne 0) { throw "NDK cache validation failed for $AbiName." }

    $ToolchainForCMake = if ($HostIsWindows) {
        $Toolchain -replace '\\', '/'
    }
    else {
        $Toolchain
    }

    Write-Host "Configuring $BuildDir..."
    & cmake -S $RootDir -B $BuildDir -G Ninja `
        "-DCMAKE_TOOLCHAIN_FILE=$ToolchainForCMake" `
        "-DANDROID_ABI=$AbiName" `
        "-DANDROID_PLATFORM=android-24" `
        "-DBUILD_SDL_FROM_SOURCE=ON" `
        "-DSDL_SHARED=ON" `
        "-DSDL_STATIC=OFF" `
        "-DBUILD_TESTING=OFF" `
        "-DCMAKE_BUILD_TYPE=Release"
    if ($LASTEXITCODE -ne 0) {
        throw "CMake configuration failed for $AbiName."
    }

    & cmake "-DBUILD_DIR=$BuildDir" "-DNDK_DIR=$DetectedAndroidNdk" `
        -DMODE=RECORD -P (Join-Path $RootDir "packaging/AndroidNDKCache.cmake")
    if ($LASTEXITCODE -ne 0) { throw "Could not record NDK identity for $AbiName." }

    & cmake --build $BuildDir --config Release
    if ($LASTEXITCODE -ne 0) {
        throw "CMake build failed for $AbiName."
    }

    Write-Host "--- Copying libraries to $JniLibsDir ---"
    New-Item -ItemType Directory -Force -Path $JniLibsDir | Out-Null
    Copy-Item -LiteralPath (Join-Path $BuildDir "libCroMagRally.so") `
        -Destination (Join-Path $JniLibsDir "libmain.so") -Force
    Copy-Item -LiteralPath (Join-Path $BuildDir "extern/SDL3/libSDL3.so") `
        -Destination (Join-Path $JniLibsDir "libSDL3.so") -Force
}

# Build the requested ABIs. CI can override the device + emulator default with ABIS.
$RequestedAbis = @(Get-RequestedAbis)
if ($RequestedAbis.Count -eq 0) {
    throw "ABIS must contain at least one Android ABI."
}
foreach ($RequestedAbi in $RequestedAbis) {
    if ($RequestedAbi -notin @("arm64-v8a", "x86_64")) {
        throw "Unsupported Android ABI '$RequestedAbi'. Supported ABIs: arm64-v8a, x86_64."
    }
}

# Clear every previously staged ABI once so a one-ABI build cannot package stale
# libraries left by an earlier multi-ABI build.
$JniLibsRoot = Join-Path $AndroidDir "app/src/main/jniLibs"
Remove-Item -LiteralPath $JniLibsRoot -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path $JniLibsRoot | Out-Null

foreach ($RequestedAbi in $RequestedAbis) {
    Build-Abi $RequestedAbi (Get-BuildDirForAbi $RequestedAbi)
}

if ($env:SKIP_GRADLE -eq "1") {
    Write-Host "=== SKIP_GRADLE=1: native libraries built; skipping APK assembly. ==="
    exit 0
}

# Stage assets and generate Android's file manifest without modifying Data/files.txt
# in the source tree.
$AssetsDir = Join-Path $AndroidDir "app/src/main/assets"
Write-Host "=== Copying assets to $AssetsDir ==="
Remove-Item -LiteralPath $AssetsDir -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path $AssetsDir | Out-Null
Copy-Item -LiteralPath (Join-Path $RootDir "Data") -Destination $AssetsDir -Recurse -Force

& cmake "-DASSETS_DIR=$AssetsDir" -P (Join-Path $RootDir "packaging/GenerateAssetManifest.cmake")
if ($LASTEXITCODE -ne 0) { throw "Android asset manifest generation failed." }

foreach ($LicenseName in @("LICENSE.md", "THIRD-PARTY-LICENSES.md")) {
    $LicensePath = Join-Path $RootDir $LicenseName
    if (-not (Test-Path -LiteralPath $LicensePath -PathType Leaf)) {
        throw "Required license file is missing: $LicensePath"
    }
    Copy-Item -LiteralPath $LicensePath -Destination (Join-Path $AssetsDir $LicenseName) -Force
}

Write-Host "=== Running Gradle task: $GradleTask ==="
Push-Location $AndroidDir
try {
    if ($HostIsWindows) {
        & .\gradlew.bat --no-daemon $GradleTask
    }
    else {
        & ./gradlew --no-daemon $GradleTask
    }
    if ($LASTEXITCODE -ne 0) {
        throw "Gradle task $GradleTask failed."
    }
}
finally {
    Pop-Location
}
Write-Host "=== Success! Gradle task $GradleTask completed. ==="

$SignedReleaseApk = Join-Path $AndroidDir "app/build/outputs/apk/release/app-release.apk"
if ($SignReleaseApk) {
    $UnsignedReleaseApk = Join-Path $AndroidDir "app/build/outputs/apk/release/app-release-unsigned.apk"
    if (-not (Test-Path -LiteralPath $UnsignedReleaseApk -PathType Leaf)) {
        throw "Expected unsigned release APK at $UnsignedReleaseApk."
    }

    Write-Host "=== Aligning, signing, and verifying release APK ==="
    $SignTempDir = Join-Path ([System.IO.Path]::GetTempPath()) ("cmr-android-sign-" + [System.Guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory -Force -Path $SignTempDir | Out-Null
    try {
        $AlignedReleaseApk = Join-Path $SignTempDir "aligned.apk"
        $StagedSignedApk = Join-Path $SignTempDir "signed.apk"
        & $ZipalignBin -f -P 16 4 $UnsignedReleaseApk $AlignedReleaseApk
        if ($LASTEXITCODE -ne 0) {
            throw "zipalign failed for $UnsignedReleaseApk."
        }

        $ApksignerArgs = @(
            "sign",
            "--ks", $env:CMR_KEYSTORE,
            "--ks-pass", "env:CMR_KEYSTORE_PASS",
            "--v1-signing-enabled", "false",
            "--v4-signing-enabled", "false",
            "--out", $StagedSignedApk
        )
        if (-not [string]::IsNullOrEmpty($env:CMR_KEY_PASS)) {
            $ApksignerArgs += @("--key-pass", "env:CMR_KEY_PASS")
        }
        if (-not [string]::IsNullOrEmpty($env:CMR_KEY_ALIAS)) {
            $ApksignerArgs += @("--ks-key-alias", $env:CMR_KEY_ALIAS)
        }
        $ApksignerArgs += $AlignedReleaseApk

        & $ApksignerBin @ApksignerArgs
        if ($LASTEXITCODE -ne 0) {
            throw "apksigner sign failed."
        }

        & $ZipalignBin -c -P 16 4 $StagedSignedApk
        if ($LASTEXITCODE -ne 0) {
            throw "zipalign verification failed for $StagedSignedApk."
        }

        $CertLines = & $ApksignerBin verify --verbose --print-certs $StagedSignedApk
        if ($LASTEXITCODE -ne 0) {
            throw "apksigner verify failed for $StagedSignedApk."
        }
        $FoundCerts = @(
            $CertLines |
            ForEach-Object {
                if ($_ -match '^.* certificate SHA-256 digest:\s*(\S+)\s*$') {
                    $Matches[1].Trim()
                }
            } |
            Sort-Object -Unique
        )
        if ($FoundCerts.Count -ne 1 -or $FoundCerts[0] -notmatch '^[0-9a-f]{64}$') {
            $Joined = $FoundCerts -join ", "
            throw "Could not read a single certificate SHA-256 from apksigner; got: '$Joined'"
        }
        $FoundCert = $FoundCerts[0]
        if ($PinnedCertSha256 -and $FoundCert -ne $PinnedCertSha256) {
            throw "$SignedReleaseApk is signed with $FoundCert, not pinned CMR_CERTIFICATE_SHA256 ($PinnedCertSha256)."
        }

        Move-Item -LiteralPath $StagedSignedApk -Destination $SignedReleaseApk -Force
    }
    finally {
        Remove-Item -LiteralPath $SignTempDir -Recurse -Force -ErrorAction SilentlyContinue
    }
    Write-Host "=== Signed release APK: $SignedReleaseApk (SHA-256: $FoundCert) ==="
}

if ($Run) {
    $ApkPath = if (-not [string]::IsNullOrWhiteSpace($env:ANDROID_APK_PATH)) {
        [System.IO.Path]::GetFullPath($env:ANDROID_APK_PATH)
    }
    elseif ($GradleTask -eq "assembleDebug") {
        Join-Path $AndroidDir "app/build/outputs/apk/debug/app-debug.apk"
    }
    elseif ($SignReleaseApk) {
        $SignedReleaseApk
    }
    else {
        throw "ANDROID_APK_PATH is required when running Gradle task $GradleTask."
    }
    if (-not (Test-Path -LiteralPath $ApkPath -PathType Leaf)) {
        throw "Cannot install missing APK: $ApkPath. Set ANDROID_APK_PATH when using a GRADLE_TASK other than assembleDebug."
    }

    $Devices = adb devices | Select-String -Pattern '\tdevice\s*$'
    if (-not $Devices) {
        $AvdName = "TestDevice"
        $EmulatorName = if ($HostIsWindows) { "emulator.exe" } else { "emulator" }
        $EmulatorBin = Join-Path $DetectedAndroidHome "emulator/$EmulatorName"
        if (-not (Test-Path -LiteralPath $EmulatorBin -PathType Leaf)) {
            $EmulatorCommand = Get-Command emulator -ErrorAction SilentlyContinue
            if (-not $EmulatorCommand) {
                throw "Android emulator executable not found."
            }
            $EmulatorBin = $EmulatorCommand.Source
        }

        Write-Host "=== No running device found. Launching emulator: $AvdName ==="
        $EmulatorArgs = @("-avd", $AvdName, "-no-boot-anim", "-netdelay", "none", "-netspeed", "full")
        if ($HostIsWindows) {
            Start-Process -FilePath $EmulatorBin -ArgumentList $EmulatorArgs -WindowStyle Hidden
        }
        else {
            Start-Process -FilePath $EmulatorBin -ArgumentList $EmulatorArgs | Out-Null
        }

        Write-Host "Waiting for device and package manager..."
        $DeviceReady = $false
        # Windows PowerShell 5.1 turns a native command's redirected stderr into error records,
        # which "Stop" makes fatal, and adb reports errors on stderr until the emulator is up.
        # PowerShell 7 doesn't, but the wait is the same in both.
        $SavedErrorActionPreference = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        try {
            for ($Attempt = 0; $Attempt -lt 180; $Attempt++) {
                $DeviceState = (& adb get-state 2>$null)
                $BootComplete = (& adb shell getprop sys.boot_completed 2>$null)
                if ($DeviceState -eq "device" -and ([string]$BootComplete).Trim() -eq "1") {
                    & adb shell cmd package list packages *> $null
                    if ($LASTEXITCODE -eq 0) {
                        $DeviceReady = $true
                        break
                    }
                }
                Start-Sleep -Seconds 1
            }
        }
        finally {
            $ErrorActionPreference = $SavedErrorActionPreference
        }
        if (-not $DeviceReady) {
            throw "Emulator did not become ready within 180 seconds."
        }
        Write-Host "Device connected and booted!"
    }
    else {
        Write-Host "=== Device detected. Skipping emulator launch. ==="
    }

    Write-Host "=== Installing and launching on all devices ==="
    $Devices = adb devices | Select-String -Pattern '\tdevice\s*$'
    foreach ($Device in $Devices) {
        $Serial = $Device.ToString().Split("`t")[0]
        if ([string]::IsNullOrWhiteSpace($Serial)) {
            continue
        }

        Write-Host "--> Processing device: $Serial"
        & adb -s $Serial install -r $ApkPath
        if ($LASTEXITCODE -ne 0) {
            throw "APK installation failed on $Serial."
        }
        & adb -s $Serial shell am start -n "$GameIdentifier/org.libsdl.app.SDLActivity"
        if ($LASTEXITCODE -ne 0) {
            throw "Activity launch failed on $Serial."
        }
        Write-Host "--> Done with $Serial"
    }
}
