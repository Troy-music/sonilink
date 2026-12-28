#pragma once

#include <functional>
#include <string>

namespace Sonilink {

struct UpdateCheckResult {
    bool        success = false;
    bool        updateAvailable = false;
    std::string currentVersion;
    std::string latestVersion;
    std::string releaseUrl;
    std::string installerUrl;
    std::string errorMessage;
};

class UpdateChecker {
public:
    // Checks public GitHub Releases API asynchronously for a newer version.
    // Contains zero private server or VPS details.
    static void checkAsync(
        const std::string& currentVersion,
        std::function<void(const UpdateCheckResult&)> callback);

    // Synchronous check (useful for testing or background threads).
    static UpdateCheckResult checkSync(const std::string& currentVersion);

    // Semantic version comparison: returns true if candidate > current.
    static bool isNewerVersion(const std::string& candidate, const std::string& current);

    // Strips leading 'v' or 'V' and whitespace.
    static std::string normalizeVersion(const std::string& ver);
};

} // namespace Sonilink
