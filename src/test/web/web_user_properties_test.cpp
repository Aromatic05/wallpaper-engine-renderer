#include "backend/web/internal/cef/PropertyBridge.hpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

int main() {
    const std::string bootstrap = wallpaper::BuildPropertyListenerBootstrapSnippet();
    assert(! bootstrap.empty());
    assert(bootstrap.find("__weweb_applyUserProperties") != std::string::npos);
    assert(bootstrap.find("__weweb_applyGeneralProperties") != std::string::npos);
    assert(bootstrap.find("__weweb_setPaused") != std::string::npos);
    assert(bootstrap.find("wallpaperPropertyListener") != std::string::npos);
    assert(bootstrap.find("setInterval") != std::string::npos);

    const std::string initial =
        wallpaper::BuildPropertyListenerApplySnippet("{\"color\":{\"type\":\"combo\",\"value\":\"red\"}}");
    assert(! initial.empty());
    assert(initial.find("__weweb_applyUserProperties") != std::string::npos);
    assert(initial.find("\"color\"") != std::string::npos);
    assert(initial.find("\"red\"") != std::string::npos);

    const std::string patch =
        wallpaper::BuildApplyUserPropertySnippet("audio", "{\"value\":0.7000}");
    assert(! patch.empty());
    assert(patch.find("__weweb_applyUserProperties") != std::string::npos);
    assert(patch.find("\"audio\"") != std::string::npos);
    assert(patch.find("0.7000") != std::string::npos);

    const std::string empty = wallpaper::BuildPropertyListenerApplySnippet({});
    assert(empty.empty());

    const std::string general = wallpaper::BuildApplyGeneralPropertiesSnippet(60);
    assert(! general.empty());
    assert(general.find("__weweb_applyGeneralProperties") != std::string::npos);
    assert(general.find("\"fps\":60") != std::string::npos);
    assert(wallpaper::BuildApplyGeneralPropertiesSnippet(0).empty());

    const std::string paused = wallpaper::BuildSetPausedSnippet(true);
    assert(paused.find("__weweb_setPaused") != std::string::npos);
    assert(paused.find("true") != std::string::npos);
    const std::string resumed = wallpaper::BuildSetPausedSnippet(false);
    assert(resumed.find("false") != std::string::npos);

    assert(bootstrap.find("__weweb_userDirectoryFilesAddedOrChanged") != std::string::npos);
    assert(bootstrap.find("__weweb_userDirectoryFilesRemoved") != std::string::npos);

    const std::string added = wallpaper::BuildUserDirectoryFilesAddedSnippet(
        "slideshow_dir", { "/tmp/a.png", "/tmp/b.jpg" });
    assert(added.find("__weweb_userDirectoryFilesAddedOrChanged") != std::string::npos);
    assert(added.find("\"slideshow_dir\"") != std::string::npos);
    assert(added.find("\"/tmp/a.png\"") != std::string::npos);

    const std::string removed = wallpaper::BuildUserDirectoryFilesRemovedSnippet(
        "slideshow_dir", { "/tmp/a.png" });
    assert(removed.find("__weweb_userDirectoryFilesRemoved") != std::string::npos);
    assert(removed.find("\"slideshow_dir\"") != std::string::npos);

    // Scan a real temporary directory for type=="directory" user properties.
    const auto temp_dir = std::filesystem::temp_directory_path() / "we_prop_bridge_dir_test";
    std::filesystem::remove_all(temp_dir);
    std::filesystem::create_directories(temp_dir);
    { std::ofstream f(temp_dir / "img1.png"); f << "x"; }
    { std::ofstream f(temp_dir / "img2.jpg"); f << "y"; }
    const std::string dir_props = std::string("{\"gallery\":{\"type\":\"directory\",\"value\":\"") +
                                  temp_dir.string() + "\"}}";
    const auto scans = wallpaper::BuildUserDirectoryScanSnippets(dir_props);
    assert(scans.size() == 1);
    assert(scans[0].find("img1.png") != std::string::npos);
    assert(scans[0].find("img2.jpg") != std::string::npos);
    std::filesystem::remove_all(temp_dir);

    return 0;
}
