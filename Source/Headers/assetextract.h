#pragma once

#include "CompilerSupport/filesystem.h"

#include <functional>
#include <string>

// Reads a packaged asset by its path in the package ("Data/..."), or throws.
using PackagedAssetReader = std::function<std::string(const char* relativePath)>;

// Where Android's extracted assets live: <prefPath>/ExtractedAssets, holding Data.
// Not the pref path itself. On Android, SDL opens a relative path such as "Data/..." from
// internal storage, which is the pref path, before it looks in the APK. An extracted Data
// there shadows the packaged assets: after an app update, extraction would read the old
// extracted bytes back and mark them with the new content identity.
fs::path AndroidAssetExtractionRoot(const fs::path& prefPath);

// Delete the Data, Data.new and Data.old that earlier versions extracted straight into the
// pref path, where Data shadows the APK. Nothing else lives in them: prefs and saves are in
// <prefPath>/CroMagRally. Throws if Data can't be deleted; the other two are only logged.
void RemoveLegacyAndroidAssets(const fs::path& prefPath);

// Atomically replace <destinationRoot>/Data with the packaged assets when the packaged
// content identity differs from the last successful extraction's. Packaged files are read
// with readPackaged; the installed identity marker is read from disk.
void ExtractAndroidAssets(const fs::path& destinationRoot, const PackagedAssetReader& readPackaged);

// The same, reading packaged assets through SDL: on Android, from the APK.
void ExtractAndroidAssets(const fs::path& destinationRoot);
