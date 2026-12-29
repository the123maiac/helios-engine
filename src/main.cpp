#include "core/agent_bridge.hpp"
#include "core/application.hpp"
#include "core/log.hpp"

#include <exception>

int main(int argc, char** argv) {
    try {
        const helios::LaunchOptions options = helios::parseLaunchOptions(argc, argv);

        // Headless asset/scene utility flags exit cleanly without creating a Vulkan window.
        // Route diagnostic logs to stderr so stdout carries pure JSON.
        if (options.hasListAssets) {
            helios::Log::setConsoleToStderr(true);
            return helios::runListAssetsHeadless(options.listAssetsPath) ? 0 : 1;
        }
        if (!options.exportBlankPath.empty()) {
            helios::Log::setConsoleToStderr(true);
            return helios::runExportSceneHeadless(options.exportBlankPath, 0, options.jsonReportPath) ? 0 : 1;
        }
        if (!options.exportDemoPath.empty()) {
            helios::Log::setConsoleToStderr(true);
            return helios::runExportSceneHeadless(options.exportDemoPath, 1, options.jsonReportPath) ? 0 : 1;
        }
        if (!options.exportValleyPath.empty()) {
            helios::Log::setConsoleToStderr(true);
            return helios::runExportSceneHeadless(options.exportValleyPath, 2, options.jsonReportPath) ? 0 : 1;
        }
        if (!options.validateScenePath.empty()) {
            helios::Log::setConsoleToStderr(true);
            return helios::runValidateSceneHeadless(options.validateScenePath, options.jsonReportPath);
        }

        helios::Application app;
        if (!app.init(options)) {
            HELIOS_ERROR("Main", "Helios Engine failed to initialize");
            return 1;
        }
        return app.run();
    } catch (const std::exception& ex) {
        HELIOS_ERROR("Main", "Unhandled exception: {}", ex.what());
        return 1;
    } catch (...) {
        HELIOS_ERROR("Main", "Unhandled unknown exception");
        return 1;
    }
}
