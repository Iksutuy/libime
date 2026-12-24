/*
 * SPDX-FileCopyrightText: 2026 fcitx5-android-bibi-keyboard contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "userselectionmemory.h"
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

constexpr const char *kHeader = "# libime-pinyin-selection-memory v1";

template <typename MapType>
void evictToCapacity(MapType &entries, size_t capacity) {
    while (entries.size() > capacity) {
        auto victim = entries.begin();
        for (auto it = std::next(entries.begin()); it != entries.end(); ++it) {
            const auto &entry = it->second;
            const auto &victimEntry = victim->second;
            if (std::tie(entry.lastSeen, entry.text, entry.pinyin) <
                std::tie(victimEntry.lastSeen, victimEntry.text,
                         victimEntry.pinyin)) {
                victim = it;
            }
        }
        entries.erase(victim);
    }
}

} // namespace

size_t UserSelectionMemory::KeyHash::operator()(const Key &key) const noexcept {
    size_t seed = std::hash<std::string>()(key.text);
    seed ^= std::hash<std::string>()(key.pinyin) + 0x9e3779b9U +
            (seed << 6) + (seed >> 2);
    return seed;
}

UserSelectionMemory::UserSelectionMemory() = default;
UserSelectionMemory::~UserSelectionMemory() = default;

void UserSelectionMemory::clear() { entries_.clear(); }

void UserSelectionMemory::record(std::string_view text, std::string_view pinyin,
                                 TimePoint now) {
    if (text.empty() || pinyin.empty()) {
        return;
    }
    const int64_t nowSec = usermemory::toEpochSeconds(now);
    Key key{std::string(text), std::string(pinyin)};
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
        iter->second.lastSeen = nowSec;
    } else {
        Entry entry;
        entry.text = std::string(text);
        entry.pinyin = std::string(pinyin);
        entry.count = 1;
        entry.lastSeen = nowSec;
        Key storedKey{entry.text, entry.pinyin};
        entries_.emplace(std::move(storedKey), std::move(entry));
    }
    evictToCapacity(entries_, DefaultCapacity);
}

float UserSelectionMemory::boost(std::string_view text,
                                 std::string_view pinyin,
                                 TimePoint now) const {
    const auto *entry = find(text, pinyin, now);
    if (!entry || entry->count < MinBoostCount) {
        return 0.0F;
    }
    return std::min(
        MaxBoost,
        0.5F * std::log2(static_cast<float>(entry->count)));
}

bool UserSelectionMemory::remove(std::string_view text,
                                 std::string_view pinyin) {
    return entries_.erase(Key{std::string(text), std::string(pinyin)}) > 0;
}

size_t UserSelectionMemory::prune(TimePoint now) {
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

const UserSelectionMemory::Entry *
UserSelectionMemory::find(std::string_view text, std::string_view pinyin,
                          TimePoint now) const {
    const auto iter =
        entries_.find(Key{std::string(text), std::string(pinyin)});
    if (iter == entries_.end()) {
        return nullptr;
    }
    if (usermemory::isExpired(iter->second.lastSeen,
                              usermemory::toEpochSeconds(now))) {
        return nullptr;
    }
    return &iter->second;
}

void UserSelectionMemory::load(std::istream &in, TimePoint now) {
    const int64_t nowSec = usermemory::toEpochSeconds(now);
    std::unordered_map<Key, Entry, KeyHash> loaded;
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
                    "invalid user selection memory header");
            }
            sawHeader = true;
            continue;
        }
        if (line[0] == '#') {
            continue;
        }
        usermemory::splitTabs(line, fields);
        if (fields.size() != 4) {
            throw std::runtime_error(
                "invalid user selection memory record");
        }
        Entry entry;
        uint32_t count = 0;
        int64_t lastSeen = 0;
        if (!usermemory::unescapeField(fields[0], entry.text) ||
            !usermemory::unescapeField(fields[1], entry.pinyin) ||
            !usermemory::parseUint32(fields[2], count) ||
            !usermemory::parseTimestamp(fields[3], lastSeen) ||
            entry.text.empty() || entry.pinyin.empty()) {
            throw std::runtime_error(
                "invalid user selection memory record");
        }
        entry.count = count;
        entry.lastSeen = lastSeen;
        // Duplicate records are last-wins.
        Key key{entry.text, entry.pinyin};
        loaded.insert_or_assign(std::move(key), std::move(entry));
    }
    if (!sawHeader) {
        throw std::runtime_error("missing user selection memory header");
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

void UserSelectionMemory::save(std::ostream &out, TimePoint now) const {
    const int64_t nowSec = usermemory::toEpochSeconds(now);
    out << kHeader << '\n';
    out << "# text\tpinyin\tcount\tlast_seen\n";
    std::vector<const Entry *> entries;
    entries.reserve(entries_.size());
    for (const auto &[key, entry] : entries_) {
        (void)key;
        if (!usermemory::isExpired(entry.lastSeen, nowSec)) {
            entries.push_back(&entry);
        }
    }
    std::sort(entries.begin(), entries.end(),
              [](const Entry *lhs, const Entry *rhs) {
                  return std::tie(lhs->text, lhs->pinyin) <
                         std::tie(rhs->text, rhs->pinyin);
              });
    for (const auto *entry : entries) {
        out << usermemory::escapeField(entry->text) << '\t'
            << usermemory::escapeField(entry->pinyin) << '\t' << entry->count
            << '\t' << entry->lastSeen << '\n';
    }
}

} // namespace libime
