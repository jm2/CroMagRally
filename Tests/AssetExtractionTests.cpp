#include "assetextract.h"

#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

static void Check(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

static void Write(const fs::path& path, const std::string& bytes)
{
    fs::create_directories(path.parent_path());
    std::ofstream file(path.c_str(), std::ios::binary);
    file << bytes;
    Check(file.good(), "fixture write failed");
}

static std::string Read(const fs::path& path)
{
    std::ifstream file(path.c_str(), std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

// SDL's Android lookup: a relative path opens from internal storage (the pref path) when a
// file is there, and from the APK's assets only when it isn't.
static PackagedAssetReader AndroidLookup(const fs::path& internal, const fs::path& apk)
{
    return [internal, apk](const char* path) {
        for (const fs::path& root : {internal, apk})
            if (fs::is_regular_file(root / path))
                return Read(root / path);
        throw std::runtime_error(std::string("missing asset: ") + path);
    };
}

// As the build packages it, files.txt and content.sha256 are not in their own manifest, so
// they are never extracted and always come from the APK.
static void Package(const fs::path& apk, const std::string& bytes, char contentId)
{
    Write(apk / "Data/System/gamecontrollerdb.txt", "controllers");
    Write(apk / "Data/asset.bin", bytes);
    Write(apk / "Data/files.txt", "Data/System/gamecontrollerdb.txt\nData/asset.bin\n");
    Write(apk / "Data/content.sha256", std::string(64, contentId));
}

static void TestAppUpdateReadsThePackage(const fs::path& scratch)
{
    // Control: extracting into internal storage itself, as earlier versions did, makes an
    // app update read the old extracted bytes back and mark them current.
    {
        const fs::path internal = scratch / "legacy/internal", apk = scratch / "legacy/apk";
        const auto read = AndroidLookup(internal, apk);
        Package(apk, "v1 bytes", 'a');
        ExtractAndroidAssets(internal, read);
        Package(apk, "v2 bytes", 'b');
        ExtractAndroidAssets(internal, read);
        Check(Read(internal / "Data/asset.bin") == "v1 bytes", "control no longer reproduces the shadowed update");
        Check(Read(internal / "Data/.asset-content") == std::string(64, 'b'), "control did not mark stale bytes current");
    }

    const fs::path internal = scratch / "fixed/internal", apk = scratch / "fixed/apk";
    const fs::path root = AndroidAssetExtractionRoot(internal);
    const auto read = AndroidLookup(internal, apk);

    // An install that an earlier version extracted into internal storage, interrupted once.
    Package(apk, "v1 bytes", 'a');
    ExtractAndroidAssets(internal, read);
    Write(internal / "Data.new/asset.bin", "abandoned staging");
    Write(internal / "Data.old/asset.bin", "stale backup");
    Write(internal / "CroMagRally/Prefs", "prefs");

    Package(apk, "v2 bytes", 'b');
    RemoveLegacyAndroidAssets(internal);
    for (const char* name : {"Data", "Data.new", "Data.old"})
        Check(!fs::exists(internal / name), "legacy extraction survived");
    Check(Read(internal / "CroMagRally/Prefs") == "prefs", "legacy cleanup touched prefs");
    ExtractAndroidAssets(root, read);
    Check(Read(root / "Data/asset.bin") == "v2 bytes", "update after legacy cleanup left stale bytes");
    Check(!fs::exists(internal / "Data"), "extraction recreated a shadowing Data");

    // Every later update reads the APK, and a launch without one extracts nothing.
    Package(apk, "v3 bytes", 'c');
    RemoveLegacyAndroidAssets(internal);
    ExtractAndroidAssets(root, read);
    Check(Read(root / "Data/asset.bin") == "v3 bytes", "second update left stale bytes");
    Write(root / "Data/retained", "same content ID");
    RemoveLegacyAndroidAssets(internal);
    ExtractAndroidAssets(root, read);
    Check(fs::exists(root / "Data/retained"), "same-content launch unnecessarily extracted");
}

int main(int argc, char** argv)
{
    try
    {
        Check(argc == 2, "scratch directory required");
        fs::current_path(argv[1]);
        const auto destination = fs::current_path() / "installed";
        Write("Data/System/gamecontrollerdb.txt", "controllers");
        Write("Data/asset.bin", "old bytes");
        Write("Data/files.txt", "Data/System/gamecontrollerdb.txt\nData/asset.bin\n");
        Write("Data/content.sha256", std::string(64, 'a'));
        ExtractAndroidAssets(destination);
        Check(Read(destination / "Data/asset.bin") == "old bytes", "initial extraction failed");
        Write(destination / "Data/retained", "same content ID");
        ExtractAndroidAssets(destination);
        Check(fs::exists(destination / "Data/retained"), "same-content launch unnecessarily extracted");

        // A damaged installed marker must be repaired even without an APK update.
        fs::remove(destination / "Data/.asset-content");
        fs::create_directory(destination / "Data/.asset-content");
        Write(destination / "Data/asset.bin", "damaged bytes");
        ExtractAndroidAssets(destination);
        Check(Read(destination / "Data/asset.bin") == "old bytes", "unreadable marker prevented repair");
        Check(Read(destination / "Data/.asset-content") == std::string(64, 'a'), "marker was not repaired");

        // Marketing version never changes: only the packaged bytes/content ID do.
        Write("Data/asset.bin", "new bytes");
        Write("Data/content.sha256", std::string(64, 'b'));
        fs::remove("Data/System/gamecontrollerdb.txt");
        bool failed = false;
        try { ExtractAndroidAssets(destination); } catch (const std::exception&) { failed = true; }
        Check(failed, "incomplete extraction unexpectedly succeeded");
        Check(Read(destination / "Data/asset.bin") == "old bytes", "failure lost old installation");
        Check(Read(destination / "Data/.asset-content") == std::string(64, 'a'), "failure marked new assets current");
        Write("Data/System/gamecontrollerdb.txt", "controllers");
        ExtractAndroidAssets(destination);
        Check(Read(destination / "Data/asset.bin") == "new bytes", "same-version update left stale bytes");
        Check(!fs::exists(destination / "Data/retained"), "update retained deleted assets");

        fs::rename(destination / "Data", destination / "Data.old");
        ExtractAndroidAssets(destination);
        Check(Read(destination / "Data/asset.bin") == "new bytes", "interrupted swap not recovered");

        Write(destination / "Data.old/asset.bin", "stale backup");
        Write(destination / "Data.new/asset.bin", "abandoned staging");
        ExtractAndroidAssets(destination);
        Check(!fs::exists(destination / "Data.old"), "completed swap retained old backup");
        Check(!fs::exists(destination / "Data.new"), "current assets retained abandoned staging");

        Write("Data/content.sha256", std::string(64, 'c'));
        Write("Data/files.txt", "Data/../../outside\n");
        failed = false;
        try { ExtractAndroidAssets(destination); } catch (const std::exception&) { failed = true; }
        Check(failed, "unsafe manifest accepted");
        Check(Read(destination / "Data/asset.bin") == "new bytes", "unsafe manifest lost installed data");

        TestAppUpdateReadsThePackage(fs::current_path() / "lookup");
        std::cout << "Asset extraction tests passed.\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
