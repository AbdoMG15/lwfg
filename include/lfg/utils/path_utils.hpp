#pragma once

#include <unistd.h>

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <string>

namespace lfg::utils {

inline std::string trimWhitespace(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

inline std::string sanitizePathInput(std::string s) {
    auto nl = s.find_first_of("\r\n");
    if (nl != std::string::npos) s.resize(nl);
    s = trimWhitespace(s);
    if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') ||
                          (s.front() == '\'' && s.back() == '\''))) {
        s = trimWhitespace(s.substr(1, s.size() - 2));
    }
    if (s.rfind("file://", 0) == 0) {
        s = s.substr(7);
        std::string decoded;
        decoded.reserve(s.size());
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '%' && i + 2 < s.size() &&
                std::isxdigit(static_cast<unsigned char>(s[i + 1])) &&
                std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
                char hex[3] = {s[i + 1], s[i + 2], '\0'};
                decoded.push_back(static_cast<char>(std::strtol(hex, nullptr, 16)));
                i += 2;
            } else {
                decoded.push_back(s[i]);
            }
        }
        s = trimWhitespace(decoded);
    }
    if (!s.empty() && s[0] == '~') {
        if (const char* home = std::getenv("HOME"); home && *home) {
            if (s.size() == 1) s = home;
            else if (s[1] == '/') s = std::string(home) + s.substr(1);
        }
    }
    return s;
}

inline std::string escapeJsString(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '\'': out += "\\'"; break;
            case '"':  out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            default:   out.push_back(c); break;
        }
    }
    return out;
}

inline std::filesystem::path runtimeDirPath() {
    std::filesystem::path dir;
    if (const char* xdg = std::getenv("XDG_RUNTIME_DIR"); xdg && xdg[0] != '\0') {
        dir = std::filesystem::path(xdg) / "lfg-linux";
    } else {
        dir = std::filesystem::path("/tmp") / ("lfg-linux-" + std::to_string(static_cast<unsigned long>(::getuid())));
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    std::filesystem::permissions(dir, std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::replace, ec);
    return dir;
}

inline std::filesystem::path pidFilePath() {
    return runtimeDirPath() / "lfg.pid";
}

inline std::filesystem::path lockFilePath() {
    return runtimeDirPath() / "lfg.lock";
}

}  // namespace lfg::utils
