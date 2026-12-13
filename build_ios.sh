#!/bin/bash
set -e

# iOS Build Script for Cro-Mag Rally
# Usage: ./build_ios.sh [device|simulator]
#
# Env knobs (sensible defaults for local dev; the CI release job sets these):
#   CODE_SIGNING_ALLOWED   set to NO for an unsigned build   (default: YES)
#   PACKAGE                set to 1 to emit a sideloadable    (default: 0)
#                          unsigned .ipa (device target only)
#   ANGLE_IOS_DIR          optional local path to extracted   (default: auto-download)
#                          angle-ios release directory
#   IOS_DEPLOYMENT_TARGET  override minimum iOS version       (default: 13.0)
#   IOS_SIM_ARCHS          override simulator architectures   (default: host arch)

ANGLE_IOS_REPO="jm2/angle-ios"
ANGLE_IOS_TAG="angle-2026-12-11-f324db16"
ANGLE_IOS_SHA256="9710d2edac10cc6a0accc29ea66c18239f2db72c77e1aae7daff21f0af226e30"
IOS_DEPLOYMENT_TARGET="${IOS_DEPLOYMENT_TARGET:-13.0}"

if [ "$#" -gt 1 ]; then
    echo "Usage: $0 [device|simulator]" >&2
    exit 2
fi
TARGET=${1-simulator}
case "$TARGET" in
    device|simulator) ;;
    *) echo "Usage: $0 [device|simulator]" >&2; exit 2 ;;
esac

echo "=== Building Cro-Mag Rally for iOS ($TARGET) ==="

# Configuration
if [ "$TARGET" == "device" ]; then
    BUILD_DIR="build-ios-device"
    SDK="iphoneos"
    ARCHS="arm64"
    OUT_SUBDIR="Release-iphoneos"
else
    BUILD_DIR="build-ios-simulator"
    SDK="iphonesimulator"
    # Default to the host architecture for faster local/CI simulator builds;
    # set IOS_SIM_ARCHS="x86_64;arm64" to build a universal simulator bundle.
    ARCHS="${IOS_SIM_ARCHS:-$(uname -m)}"
    OUT_SUBDIR="Release-iphonesimulator"
fi

# Step 0: Use the same SDL source submodule as every other platform.
if [ ! -f "extern/SDL3/CMakeLists.txt" ]; then
    echo "Error: SDL3 submodule is missing."
    echo "Run: git submodule update --init --recursive"
    exit 1
fi

# Step 0b: Resolve ANGLE (Metal backend) XCFrameworks for iOS.
if [ -n "${ANGLE_IOS_DIR:-}" ]; then
    RESOLVED_ANGLE_DIR="$(cd "$ANGLE_IOS_DIR" && pwd)"
    echo "=== Using local ANGLE_IOS_DIR: $RESOLVED_ANGLE_DIR ==="
else
    ANGLE_CACHE_BASE="cache/angle-ios/${ANGLE_IOS_TAG}"
    RESOLVED_ANGLE_DIR="$(pwd)/${ANGLE_CACHE_BASE}/angle-ios"
    ANGLE_MARKER="${ANGLE_CACHE_BASE}/.sha256"

    if [ ! -f "$RESOLVED_ANGLE_DIR/include/EGL/egl.h" ] \
        || [ ! -d "$RESOLVED_ANGLE_DIR/libEGL.xcframework" ] \
        || [ ! -d "$RESOLVED_ANGLE_DIR/libGLESv2.xcframework" ] \
        || [ ! -f "$ANGLE_MARKER" ] \
        || [ "$(cat "$ANGLE_MARKER")" != "$ANGLE_IOS_SHA256" ]; then
        ARCHIVE_NAME="angle-ios-${ANGLE_IOS_TAG}.tar.gz"
        DOWNLOAD_URL="https://github.com/${ANGLE_IOS_REPO}/releases/download/${ANGLE_IOS_TAG}/${ARCHIVE_NAME}"
        echo "=== Downloading ANGLE for iOS (${ANGLE_IOS_TAG}) ==="
        rm -rf "$ANGLE_CACHE_BASE"
        mkdir -p "$ANGLE_CACHE_BASE"
        TMP_ARCHIVE="${ANGLE_CACHE_BASE}/${ARCHIVE_NAME}.tmp"
        curl -fsSL --retry 3 --retry-delay 2 "$DOWNLOAD_URL" -o "$TMP_ARCHIVE"

        ACTUAL_SHA256="$(shasum -a 256 "$TMP_ARCHIVE" | awk '{print $1}')"
        if [ "$ACTUAL_SHA256" != "$ANGLE_IOS_SHA256" ]; then
            echo "Error: SHA-256 mismatch for ${ARCHIVE_NAME}!" >&2
            echo "  Expected: ${ANGLE_IOS_SHA256}" >&2
            echo "  Actual:   ${ACTUAL_SHA256}" >&2
            rm -f "$TMP_ARCHIVE"
            exit 1
        fi

        tar -xzf "$TMP_ARCHIVE" -C "$ANGLE_CACHE_BASE"
        rm -f "$TMP_ARCHIVE"
        printf '%s\n' "$ANGLE_IOS_SHA256" > "$ANGLE_MARKER"
    else
        echo "=== Using cached ANGLE for iOS (${ANGLE_IOS_TAG}) ==="
    fi
fi

if [ ! -f "$RESOLVED_ANGLE_DIR/include/EGL/egl.h" ] \
    || [ ! -d "$RESOLVED_ANGLE_DIR/libEGL.xcframework" ] \
    || [ ! -d "$RESOLVED_ANGLE_DIR/libGLESv2.xcframework" ]; then
    echo "Error: ANGLE directory is incomplete: $RESOLVED_ANGLE_DIR" >&2
    exit 1
fi

# Step 1: Configure with CMake
echo "=== Configuring CMake for iOS ($SDK, deployment target $IOS_DEPLOYMENT_TARGET) ==="
cmake -G Xcode \
    -S . \
    -B "$BUILD_DIR" \
    -DCMAKE_SYSTEM_NAME=iOS \
    -DCMAKE_OSX_SYSROOT="$SDK" \
    -DCMAKE_OSX_ARCHITECTURES="$ARCHS" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$IOS_DEPLOYMENT_TARGET" \
    -DBUILD_SDL_FROM_SOURCE=ON \
    -DSDL_STATIC=ON \
    -DSDL_SHARED=OFF \
    -DSDL_OPENGLES=OFF \
    -DCMR_USE_IOS_ANGLE=ON \
    -DCMR_ANGLE_IOS_DIR="$RESOLVED_ANGLE_DIR" \
    -DBUILD_TESTING=OFF \
    -DCMAKE_BUILD_TYPE=Release

# Step 2: Build. CI sets CODE_SIGNING_ALLOWED=NO so a hosted runner with no Apple certs
# can still produce an (unsigned) device build.
echo "=== Building with Xcode ==="
BUILD_EXTRA=()
if [ "${CODE_SIGNING_ALLOWED:-YES}" == "NO" ]; then
    BUILD_EXTRA=(-- CODE_SIGNING_ALLOWED=NO CODE_SIGNING_REQUIRED=NO CODE_SIGN_IDENTITY="" CODE_SIGN_ENTITLEMENTS="")
fi
cmake --build "$BUILD_DIR" --config Release "${BUILD_EXTRA[@]}"

echo "=== Build complete! ==="
APP_BUNDLE="$BUILD_DIR/$OUT_SUBDIR/CroMagRally.app"

# Verify ANGLE frameworks are embedded and Apple OpenGLES.framework is NOT linked.
for fw in libEGL libGLESv2; do
    if [ ! -f "$APP_BUNDLE/Frameworks/${fw}.framework/${fw}" ]; then
        echo "Error: Missing embedded framework $APP_BUNDLE/Frameworks/${fw}.framework/${fw}" >&2
        exit 1
    fi
done

OTOOL_DEPS="$(otool -L "$APP_BUNDLE/CroMagRally")"
if ! printf '%s\n' "$OTOOL_DEPS" | grep -q '@rpath/libEGL.framework/libEGL'; then
    echo "Error: CroMagRally binary is not linked against @rpath/libEGL.framework/libEGL" >&2
    printf '%s\n' "$OTOOL_DEPS" >&2
    exit 1
fi
if ! printf '%s\n' "$OTOOL_DEPS" | grep -q '@rpath/libGLESv2.framework/libGLESv2'; then
    echo "Error: CroMagRally binary is not linked against @rpath/libGLESv2.framework/libGLESv2" >&2
    printf '%s\n' "$OTOOL_DEPS" >&2
    exit 1
fi
if printf '%s\n' "$OTOOL_DEPS" | grep -q 'OpenGLES.framework'; then
    echo "Error: CroMagRally binary unexpectedly links Apple OpenGLES.framework alongside ANGLE!" >&2
    printf '%s\n' "$OTOOL_DEPS" >&2
    exit 1
fi
if [ -e "$APP_BUNDLE/CroMagRally.icns" ]; then
    echo "Error: Desktop macOS CroMagRally.icns should not be bundled in iOS app!" >&2
    exit 1
fi
DSYM_BUNDLE="$BUILD_DIR/$OUT_SUBDIR/CroMagRally.app.dSYM"
if [ ! -s "$DSYM_BUNDLE/Contents/Resources/DWARF/CroMagRally" ]; then
    echo "Error: Expected non-empty dSYM bundle at $DSYM_BUNDLE" >&2
    exit 1
fi
echo "Verified ANGLE Metal linkage (libEGL + libGLESv2 embedded, OpenGLES.framework absent, dSYM generated)."

# Step 3 (optional): wrap the .app in the conventional Payload/ layout as an UNSIGNED .ipa
# for sideload/re-sign tools (AltStore / Sideloadly), and archive the sibling .dSYM for
# crash symbolication. Device target only.
if [ "${PACKAGE:-0}" == "1" ] && [ "$TARGET" == "device" ]; then
    GAME_VERSION=$(sed -n 's/^GAME_VERSION=//p' version.properties)
    if [ -z "$GAME_VERSION" ]; then
        echo "Error: GAME_VERSION is missing from version.properties"
        exit 1
    fi
    IPA="CroMagRally-${GAME_VERSION}-ios-unsigned.ipa"
    DSYM_ZIP_ABS="$PWD/CroMagRally-${GAME_VERSION}-ios-dSYM.zip"
    echo "=== Packaging $IPA (UNSIGNED; re-sign with AltStore/Sideloadly to install) ==="
    rm -rf Payload "$IPA" "$DSYM_ZIP_ABS"
    mkdir -p Payload
    cp -R "$APP_BUNDLE" Payload/
    zip -qry "$IPA" Payload
    rm -rf Payload
    ( cd "$BUILD_DIR/$OUT_SUBDIR" && zip -qry "$DSYM_ZIP_ABS" CroMagRally.app.dSYM )
    echo "Unsigned IPA: $IPA"
    echo "iOS dSYM archive: $(basename "$DSYM_ZIP_ABS")"
elif [ "$TARGET" == "simulator" ]; then
    echo "App bundle: $APP_BUNDLE"
    echo ""
    echo "To run in simulator:"
    echo "  xcrun simctl boot 'iPhone 15 Pro'"
    echo "  xcrun simctl install booted $APP_BUNDLE"
    echo "  xcrun simctl launch booted io.jor.cromagrally"
else
    echo "App bundle: $APP_BUNDLE"
    echo ""
    echo "To install on device, open in Xcode:"
    echo "  open $BUILD_DIR/CroMagRally.xcodeproj"
fi
