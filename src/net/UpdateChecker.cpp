#include "net/UpdateChecker.h"
#include "common/SonilinkIds.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <sstream>
#include <thread>
#include <vector>

#pragma comment(lib, "winhttp.lib")

namespace Sonilink {

namespace {

std::string jsonGetStringSimple(const std::string& json, const std::string& key) {
    std::string pattern = "\"" + key + "\"";
    size_t pos = json.find(pattern);
    if (pos == std::string::npos) return "";
    pos = json.find(':', pos + pattern.size());
    if (pos == std::string::npos) return "";
    pos = json.find_first_not_of(" \t\r\n", pos + 1);
    if (pos == std::string::npos || json[pos] != '\"') return "";
    ++pos;
    std::string out;
    while (pos < json.size() && json[pos] != '\"') {
        if (json[pos] == '\\' && pos + 1 < json.size()) {
            ++pos;
            out.push_back(json[pos]);
        } else {
            out.push_back(json[pos]);
        }
        ++pos;
    }
    return out;
}

std::string findWindowsInstallerUrl(const std::string& json) {
    const std::string marker = "\"browser_download_url\"";
    size_t pos = 0;
    while ((pos = json.find(marker, pos)) != std::string::npos) {
        size_t colon = json.find(':', pos + marker.size());
        if (colon == std::string::npos) break;
        size_t q1 = json.find('\"', colon + 1);
        if (q1 == std::string::npos) break;
        size_t q2 = json.find('\"', q1 + 1);
        if (q2 == std::string::npos) break;
        std::string url = json.substr(q1 + 1, q2 - q1 - 1);
        std::string lower = url;
        std::transform(lower.begin(), lower.end(), lower.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower.find(".exe") != std::string::npos && lower.find("sonilink") != std::string::npos) {
            return url;
        }
        pos = q2 + 1;
    }
    return "";
}

std::vector<int> parseVersionParts(const std::string& ver) {
    std::vector<int> parts;
    std::string norm = UpdateChecker::normalizeVersion(ver);
    int cur = 0;
    bool hasDigit = false;
    for (char c : norm) {
        if (c >= '0' && c <= '9') {
            cur = cur * 10 + (c - '0');
            hasDigit = true;
        } else if (c == '.') {
            parts.push_back(hasDigit ? cur : 0);
            cur = 0;
            hasDigit = false;
        } else {
            break; // Stop at prerelease suffix
        }
    }
    if (hasDigit || !parts.empty()) {
        parts.push_back(cur);
    }
    while (parts.size() < 3) parts.push_back(0);
    return parts;
}

} // namespace

std::string UpdateChecker::normalizeVersion(const std::string& ver) {
    size_t start = 0;
    while (start < ver.size() && (std::isspace(static_cast<unsigned char>(ver[start])) ||
                                   ver[start] == 'v' || ver[start] == 'V')) {
        ++start;
    }
    size_t end = ver.size();
    while (end > start && std::isspace(static_cast<unsigned char>(ver[end - 1]))) {
        --end;
    }
    return ver.substr(start, end - start);
}

bool UpdateChecker::isNewerVersion(const std::string& candidate, const std::string& current) {
    auto a = parseVersionParts(candidate);
    auto b = parseVersionParts(current);
    size_t n = std::max(a.size(), b.size());
    a.resize(n, 0);
    b.resize(n, 0);
    for (size_t i = 0; i < n; ++i) {
        if (a[i] != b[i]) return a[i] > b[i];
    }
    return false;
}

UpdateCheckResult UpdateChecker::checkSync(const std::string& currentVersion) {
    UpdateCheckResult res;
    res.currentVersion = normalizeVersion(currentVersion);
    res.releaseUrl = kReleasesPageUrl;

    HINTERNET hSession = WinHttpOpen(
        L"Sonilink-Updater/1.1.0",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0);

    if (!hSession) {
        res.errorMessage = "Could not initialize update checker.";
        return res;
    }

    WinHttpSetTimeouts(hSession, 5000, 5000, 5000, 8000);

    HINTERNET hConnect = WinHttpConnect(
        hSession,
        L"api.github.com",
        INTERNET_DEFAULT_HTTPS_PORT,
        0);

    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        res.errorMessage = "Could not reach GitHub Releases.";
        return res;
    }

    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect,
        L"GET",
        L"/repos/Troy-music/sonilink/releases/latest",
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        WINHTTP_FLAG_SECURE);

    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        res.errorMessage = "Could not create update request.";
        return res;
    }

    const wchar_t* headers = L"Accept: application/vnd.github+json\r\n";
    BOOL ok = WinHttpSendRequest(
        hRequest,
        headers,
        static_cast<DWORD>(-1L),
        WINHTTP_NO_REQUEST_DATA,
        0,
        0,
        0);

    if (!ok || !WinHttpReceiveResponse(hRequest, nullptr)) {
        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        res.errorMessage = "Could not check for updates. Make sure you are connected to the internet.";
        return res;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(
        hRequest,
        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX,
        &statusCode,
        &statusSize,
        WINHTTP_NO_HEADER_INDEX);

    if (statusCode != 200) {
        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        res.errorMessage = "Update check returned HTTP " + std::to_string(statusCode) + ".";
        return res;
    }

    std::string body;
    DWORD bytesAvail = 0;
    do {
        bytesAvail = 0;
        if (!WinHttpQueryDataAvailable(hRequest, &bytesAvail) || bytesAvail == 0) break;
        std::vector<char> chunk(bytesAvail);
        DWORD bytesRead = 0;
        if (WinHttpReadData(hRequest, chunk.data(), bytesAvail, &bytesRead) && bytesRead > 0) {
            body.append(chunk.data(), bytesRead);
        }
        if (body.size() > 262144) break; // safety cap
    } while (bytesAvail > 0);

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);

    std::string tag = jsonGetStringSimple(body, "tag_name");
    std::string htmlUrl = jsonGetStringSimple(body, "html_url");
    if (tag.empty()) {
        res.errorMessage = "Could not read latest version info from GitHub.";
        return res;
    }

    res.success = true;
    res.latestVersion = normalizeVersion(tag);
    if (!htmlUrl.empty()) res.releaseUrl = htmlUrl;
    res.installerUrl = findWindowsInstallerUrl(body);
    res.updateAvailable = isNewerVersion(res.latestVersion, res.currentVersion);
    return res;
}

void UpdateChecker::checkAsync(
    const std::string& currentVersion,
    std::function<void(const UpdateCheckResult&)> callback) {
    std::thread([currentVersion, cb = std::move(callback)]() {
        UpdateCheckResult r = checkSync(currentVersion);
        if (cb) cb(r);
    }).detach();
}

} // namespace Sonilink
