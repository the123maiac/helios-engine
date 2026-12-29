#include "core/agent_bridge.hpp"
#include "core/application.hpp"
#include "core/log.hpp"

#include <nlohmann/json.hpp>

#include <exception>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace {

bool applyGameManifest(const std::filesystem::path& manifestPath, helios::LaunchOptions& options) {
    std::ifstream ifs(manifestPath, std::ios::binary);
    if (!ifs.is_open()) return false;
    std::ostringstream ss;
    ss << ifs.rdbuf();
    nlohmann::json doc;
    try {
        doc = nlohmann::json::parse(ss.str());
    } catch (...) {
        return false;
    }
    if (!doc.is_object()) return false;

    // Distinguish manifest game.json from a raw scene JSON (which has "entities").
    if (doc.contains("entities")) {
        options.scenePath = manifestPath.string();
        return true;
    }
    if (doc.contains("voxelWorldConfig") && doc["voxelWorldConfig"].is_string()) {
        const std::filesystem::path baseDir = manifestPath.parent_path();
        const std::filesystem::path cfgRel = doc["voxelWorldConfig"].get<std::string>();
        options.startVoxel = true;
        options.worldConfigPath = baseDir.empty() ? cfgRel.string() : (baseDir / cfgRel).string();
    } else if (doc.contains("scene") && doc["scene"].is_string()) {
        const std::filesystem::path baseDir = manifestPath.parent_path();
        const std::filesystem::path sceneRel = doc["scene"].get<std::string>();
        options.scenePath = baseDir.empty() ? sceneRel.string() : (baseDir / sceneRel).string();
    }
    if (!options.exactSize) {
        if (doc.contains("width") && doc["width"].is_number_integer()) {
            options.width = std::max(64u, doc["width"].get<uint32_t>());
        }
        if (doc.contains("height") && doc["height"].is_number_integer()) {
            options.height = std::max(64u, doc["height"].get<uint32_t>());
        }
    }
    if (doc.contains("title") && doc["title"].is_string()) {
        options.exportGameTitle = doc["title"].get<std::string>();
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    try {
        helios::LaunchOptions options = helios::parseLaunchOptions(argc, argv);
        options.runtimeMode = true;
        options.showEditorUI = false;
        options.startPlay = true;

        // If no scene/demo/valley flag was explicitly given, load game.json
        // manifest beside the executable (or in cwd) for standalone exported games.
        if (options.scenePath.empty() && !options.startDemo && !options.startValley && !options.startVoxel) {
            namespace fs = std::filesystem;
            std::error_code ec;
            const fs::path exeDir = fs::path(argv[0]).parent_path();
            if (!exeDir.empty() && fs::exists(exeDir / "game.json", ec) && applyGameManifest(exeDir / "game.json", options)) {
                HELIOS_INFO("Runtime", "Loaded manifest from {}", (exeDir / "game.json").string());
            } else if (fs::exists("game.json", ec) && applyGameManifest("game.json", options)) {
                HELIOS_INFO("Runtime", "Loaded manifest from game.json");
            } else {
                // Fallback to the flagship Sunlit Valley showcase if run directly from build dir.
                options.startValley = true;
            }
        }

        helios::Application app;
        if (!app.init(options)) {
            HELIOS_ERROR("Runtime", "Helios Runtime failed to initialize");
            return 1;
        }
        return app.run();
    } catch (const std::exception& ex) {
        HELIOS_ERROR("Runtime", "Unhandled exception: {}", ex.what());
        return 1;
    } catch (...) {
        HELIOS_ERROR("Runtime", "Unhandled unknown exception");
        return 1;
    }
}
