/*
 * SPDX-FileCopyrightText: 2026 fcitx5-android-bibi-keyboard contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "usertypoaliasmemory.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>
#include "usermemory_p.h"

namespace libime {

namespace {

constexpr const char *kHeader = "# libime-pinyin-typo-alias-memory v1";

template <typename MapType>
void evictToCapacity(MapType &entries, size_t capacity) {
    while (entries.size() > capacity) {
        auto victim = entries.begin();
        for (auto it = std::next(entries.begin()); it != entries.end(); ++it) {
            const auto &entry = it->second;
            const auto &victimEntry = victim->second;
            if (std::tie(entry.lastSeen, entry.raw, entry.word, entry.pinyin) <
                std::tie(victimEntry.lastSeen, victimEntry.raw,
                         victimEntry.word, victimEntry.pinyin)) {
                victim = it;
            }
        }
        entries.erase(victim);
    }
}

} // namespace

UserTypoAliasMemory::UserTypoAliasMemory() = default;
UserTypoAliasMemory::~UserTypoAliasMemory() = default;

void UserTypoAliasMemory::clear() { entries_.clear(); }

void UserTypoAliasMemory::record(std::string_view raw, std::string_view word,
                                 std::string_view pinyin, TimePoint now) {
    if (raw.empty() || word.empty() || pinyin.empty()) {
        return;
    }
    const int64_t nowSec = usermemory::toEpochSeconds(now);
    const std::string key(raw);
    auto iter = entries_.find(key);
    if (iter != entries_.end()) {
        if (usermemory::isExpired(iter->second.lastSeen, nowSec)) {
            entries_.erase(iter);
            iter = entries_.end();
        }
    }
    if (iter != entries_.end()) {
        if (iter->second.count < std::numeric_limits<uint32_t>::max()) {
            ++iter->second.count;
        }
        iter->second.word = std::string(word);
        iter->second.pinyin = std::string(pinyin);
        iter->second.lastSeen = nowSec;
    } else {
        Entry entry;
        entry.raw = key;
        entry.word = std::string(word);
        entry.pinyin = std::string(pinyin);
        entry.count = 1;
        entry.lastSeen = nowSec;
        entries_.emplace(key, std::move(entry));
    }
    evictToCapacity(entries_, DefaultCapacity);
}

float UserTypoAliasMemory::boost(std::string_view raw,
                                 std::string_view word,
                                 std::string_view pinyin,
                                 TimePoint now) const {
    const auto *entry = find(raw, now);
    if (!entry || entry->count < MinBoostCount || entry->word != word ||
        entry->pinyin != pinyin) {
        return 0.0F;
    }
    return std::min(
        MaxBoost,
        0.5F * std::log2(static_cast<float>(entry->count)));
}

bool UserTypoAliasMemory::remove(std::string_view raw) {
    return entries_.erase(std::string(raw)) > 0;
}

size_t UserTypoAliasMemory::removeTarget(std::string_view word,
                                         std::string_view pinyin) {
    size_t removed = 0;
    for (auto it = entries_.begin(); it != entries_.end();) {
        if (it->second.word == word && it->second.pinyin == pinyin) {
            it = entries_.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    return removed;
}

size_t UserTypoAliasMemory::prune(TimePoint now) {
    const int64_t nowSec = usermemory::toEpochSeconds(now);
    size_t removed = 0;
    for (auto it = entries_.begin(); it != entries_.end();) {
        if (usermemory::isExpired(it->second.lastSeen, nowSec)) {
            it = entries_.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    return removed;
}

const UserTypoAliasMemory::Entry *
UserTypoAliasMemory::find(std::string_view raw, TimePoint now) const {
    const auto iter = entries_.find(std::string(raw));
    if (iter == entries_.end()) {
        return nullptr;
    }
    if (usermemory::isExpired(iter->second.lastSeen,
                              usermemory::toEpochSeconds(now))) {
        return nullptr;
    }
    return &iter->second;
}

void UserTypoAliasMemory::load(std::istream &in, TimePoint now) {
    const int64_t nowSec = usermemory::toEpochSeconds(now);
    std::unordered_map<std::string, Entry> loaded;
    std::string line;
    bool sawHeader = false;
    std::vector<std::string_view> fields;
    while (std::getline(in, line)) {
        usermemory::stripCR(line);
        if (line.empty()) {
            continue;
        }
        if (!sawHeader) {
            if (line != kHeader) {
                throw std::runtime_error(
                    "invalid user typo alias memory header");
            }
            sawHeader = true;
            continue;
        }
        if (line[0] == '#') {
            continue;
        }
        usermemory::splitTabs(line, fields);
        if (fields.size() != 5) {
            throw std::runtime_error("invalid user typo alias memory record");
        }
        Entry entry;
        uint32_t count = 0;
        int64_t lastSeen = 0;
        if (!usermemory::unescapeField(fields[0], entry.raw) ||
            !usermemory::unescapeField(fields[1], entry.word) ||
            !usermemory::unescapeField(fields[2], entry.pinyin) ||
            !usermemory::parseUint32(fields[3], count) ||
            !usermemory::parseTimestamp(fields[4], lastSeen) ||
            entry.raw.empty() || entry.word.empty() || entry.pinyin.empty()) {
            throw std::runtime_error("invalid user typo alias memory record");
        }
        entry.count = count;
        entry.lastSeen = lastSeen;
        // Duplicate raw records are last-wins.
        const std::string key = entry.raw;
        loaded.insert_or_assign(key, std::move(entry));
    }
    if (!sawHeader) {
        throw std::runtime_error("missing user typo alias memory header");
    }
    for (auto it = loaded.begin(); it != loaded.end();) {
        if (usermemory::isExpired(it->second.lastSeen, nowSec)) {
            it = loaded.erase(it);
        } else {
            ++it;
        }
    }
    evictToCapacity(loaded, DefaultCapacity);
    entries_ = std::move(loaded);
}

void UserTypoAliasMemory::save(std::ostream &out, TimePoint now) const {
    const int64_t nowSec = usermemory::toEpochSeconds(now);
    out << kHeader << '\n';
    out << "# raw\tword\tpinyin\tcount\tlast_seen\n";
    std::vector<const Entry *> entries;
    entries.reserve(entries_.size());
    for (const auto &[raw, entry] : entries_) {
        (void)raw;
        if (!usermemory::isExpired(entry.lastSeen, nowSec)) {
            entries.push_back(&entry);
        }
    }
    std::sort(entries.begin(), entries.end(),
              [](const Entry *lhs, const Entry *rhs) {
                  return std::tie(lhs->raw, lhs->word, lhs->pinyin) <
                         std::tie(rhs->raw, rhs->word, rhs->pinyin);
              });
    for (const auto *entry : entries) {
        out << usermemory::escapeField(entry->raw) << '\t'
            << usermemory::escapeField(entry->word) << '\t'
            << usermemory::escapeField(entry->pinyin) << '\t' << entry->count
            << '\t' << entry->lastSeen << '\n';
    }
}

} // namespace libime
