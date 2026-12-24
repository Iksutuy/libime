/*
 * SPDX-FileCopyrightText: 2026 fcitx5-android-bibi-keyboard contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef _FCITX_LIBIME_PINYIN_USERMEMORY_P_H_
#define _FCITX_LIBIME_PINYIN_USERMEMORY_P_H_

#include <chrono>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace libime::usermemory {

constexpr int64_t kTtlSeconds = 180LL * 24 * 60 * 60;

inline int64_t toEpochSeconds(std::chrono::system_clock::time_point time) {
    return std::chrono::duration_cast<std::chrono::seconds>(
               time.time_since_epoch())
        .count();
}

inline bool isExpired(int64_t lastSeen, int64_t now) {
    return now - lastSeen > kTtlSeconds;
}

inline std::string escapeField(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (char c : input) {
        switch (c) {
        case '\\':
            out += "\\\\";
            break;
        case '\t':
            out += "\\t";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        default:
            out.push_back(c);
            break;
        }
    }
    return out;
}

inline bool unescapeField(std::string_view input, std::string &out) {
    out.clear();
    out.reserve(input.size());
    for (size_t i = 0; i < input.size(); ++i) {
        const char c = input[i];
        if (c != '\\') {
            out.push_back(c);
            continue;
        }
        if (++i >= input.size()) {
            return false;
        }
        switch (input[i]) {
        case '\\':
            out.push_back('\\');
            break;
        case 't':
            out.push_back('\t');
            break;
        case 'n':
            out.push_back('\n');
            break;
        case 'r':
            out.push_back('\r');
            break;
        default:
            return false;
        }
    }
    return true;
}

inline bool parseUint32(std::string_view field, uint32_t &value) {
    if (field.empty() || field.size() > 10) {
        return false;
    }
    uint64_t result = 0;
    for (char c : field) {
        if (c < '0' || c > '9') {
            return false;
        }
        result = result * 10 + static_cast<uint64_t>(c - '0');
        if (result > std::numeric_limits<uint32_t>::max()) {
            return false;
        }
    }
    value = static_cast<uint32_t>(result);
    return true;
}

inline bool parseTimestamp(std::string_view field, int64_t &value) {
    if (field.empty() || field.size() > 18) {
        return false;
    }
    int64_t result = 0;
    for (char c : field) {
        if (c < '0' || c > '9') {
            return false;
        }
        result = result * 10 + (c - '0');
    }
    value = result;
    return true;
}

inline void splitTabs(std::string_view line,
                      std::vector<std::string_view> &fields) {
    fields.clear();
    size_t start = 0;
    while (true) {
        const size_t tab = line.find('\t', start);
        if (tab == std::string_view::npos) {
            fields.push_back(line.substr(start));
            break;
        }
        fields.push_back(line.substr(start, tab - start));
        start = tab + 1;
    }
}

inline void stripCR(std::string &line) {
    if (!line.empty() && line.back() == '\r') {
        line.pop_back();
    }
}

} // namespace libime::usermemory

#endif // _FCITX_LIBIME_PINYIN_USERMEMORY_P_H_
