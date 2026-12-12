# Building Cro-Mag Rally for iOS

## Prerequisites

- **Xcode 15+** with iOS SDK
- **CMake 3.28+** (`brew install cmake`) for the default ANGLE Xcode build (note: `-DCMR_USE_IOS_ANGLE=OFF` is an unsupported, un-CI'd fallback)
- **macOS** (required for iOS development)

Run every command below from the repository root (the directory containing
`build_ios.sh` and `CMakeLists.txt`), not from `iOSBuild/`.

## Quick Build (Simulator)

```bash
./build_ios.sh simulator
```

`build_ios.sh` automatically downloads and SHA-256 verifies the pinned ANGLE (Metal backend) XCFrameworks from [jm2/angle-ios](https://github.com/jm2/angle-ios) into `cache/angle-ios/` on the first run. To use a local/offline ANGLE build instead, set `ANGLE_IOS_DIR=/path/to/angle-ios`.

## Quick Build (Device)

```bash
./build_ios.sh device
```

> **Note:** Installing a directly signed device build requires an Apple Developer account
> and valid provisioning profile.

To produce an unsigned device package for later re-signing with Xcode, AltStore, or
Sideloadly, no developer certificate is required:

```bash
CODE_SIGNING_ALLOWED=NO PACKAGE=1 ./build_ios.sh device
```

This emits a clearly labeled `*-ios-unsigned.ipa`; it is not directly installable until
it has been signed for the destination device.

## Manual Build Steps

### 1. Configure CMake

```bash
# For iOS Simulator (set ANGLE_IOS_DIR to an extracted jm2/angle-ios release)
cmake -G Xcode -S . -B build-ios-simulator \
    -DCMAKE_SYSTEM_NAME=iOS \
    -DCMAKE_OSX_SYSROOT=iphonesimulator \
    -DCMAKE_OSX_ARCHITECTURES="x86_64;arm64" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0 \
    -DBUILD_SDL_FROM_SOURCE=ON \
    -DSDL_STATIC=ON \
    -DSDL_SHARED=OFF \
    -DCMR_USE_IOS_ANGLE=ON \
    -DCMR_ANGLE_IOS_DIR="$ANGLE_IOS_DIR"

# For iOS Device
cmake -G Xcode -S . -B build-ios-device \
    -DCMAKE_SYSTEM_NAME=iOS \
    -DCMAKE_OSX_SYSROOT=iphoneos \
    -DCMAKE_OSX_ARCHITECTURES=arm64 \
    -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0 \
    -DBUILD_SDL_FROM_SOURCE=ON \
    -DSDL_STATIC=ON \
    -DSDL_SHARED=OFF \
    -DCMR_USE_IOS_ANGLE=ON \
    -DCMR_ANGLE_IOS_DIR="$ANGLE_IOS_DIR"
```

### 2. Build with Xcode

```bash
cmake --build build-ios-simulator --config Release
```

Or open in Xcode:
```bash
open build-ios-simulator/CroMagRally.xcodeproj
```

### 3. Run in Simulator

```bash
xcrun simctl boot 'iPhone 15 Pro'
xcrun simctl install booted build-ios-simulator/Release-iphonesimulator/CroMagRally.app
xcrun simctl launch booted io.jor.cromagrally
```

## Asset Icons

Place the following icon files in `iOSBuild/CroMagRally/Assets.xcassets/AppIcon.appiconset/`:

| File | Size | Purpose |
|------|------|---------|
| Icon-1024.png | 1024×1024 | App Store |

The modern iOS asset catalog only requires the 1024×1024 icon; Xcode generates all other sizes automatically.

## Troubleshooting

### "No signing certificate" error
- Open Xcode, go to Signing & Capabilities
- Select your development team
- For testing, enable "Automatically manage signing"

### Build fails on M1/M2 Mac for simulator
- Ensure you're building for both architectures: `x86_64;arm64`
- Some simulators run x86_64 via Rosetta

### OpenGL ES / ANGLE (Metal) notes
- iOS runs the shader-based OpenGL ES 3.0 renderer over Chromium ANGLE's Metal backend (`libEGL.framework` and `libGLESv2.framework` embedded in `CroMagRally.app/Frameworks/`), enabling 120 Hz ProMotion via `CAMetalLayer` + `CADisplayLink`
- Apple's deprecated `OpenGLES.framework` is not linked on iOS (`SDL_OPENGLES=OFF`); AltStore/Sideloadly re-sign both embedded frameworks automatically inside the unsigned `.ipa`
- On ProMotion devices, verify 120 Hz presentation via Xcode's Metal Performance HUD or Instruments (or the in-game `F8` debug overlay with a keyboard)
- Check Xcode console output for `ANGLE:` and `OGL: Context ready:` diagnostics
