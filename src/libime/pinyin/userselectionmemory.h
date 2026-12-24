/*
 * SPDX-FileCopyrightText: 2026 fcitx5-android-bibi-keyboard contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef _FCITX_LIBIME_PINYIN_USERSELECTIONMEMORY_H_
#define _FCITX_LIBIME_PINYIN_USERSELECTIONMEMORY_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <istream>
#include <ostream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <libime/pinyin/libimepinyin_export.h>

namespace libime {

/**
 * \brief Remember selected candidate text + full pinyin pairs.
 *
 * The memory is a local, user-clearable learning aid. Each entry stores the
 * selected candidate text, its full pinyin (apostrophe separated, as returned
 * by PinyinContext::selectedFullPinyin / candidateFullPinyin), the selection
 * count and the last selection time. Entries only boost candidates once they
 * have been selected at least MinBoostCount times, and the boost is capped.
 *
 * File format is a versioned UTF-8 TSV with one record per line:
 *
 *     # libime-pinyin-selection-memory v1
 *     # text<TAB>pinyin<TAB>count<TAB>last_seen
 *     <text>\t<pinyin>\t<count>\t<last_seen>
 *
 * Fields escape backslash, tab, newline and carriage return with a backslash
 * sequence. Duplicate keys use the last record. Expired entries (older than
 * kTtlSeconds) are ignored and removed on load; capacity is enforced by
 * evicting the least recently seen entries.
 *
 * \since 1.1.19
 */
class LIBIMEPINYIN_EXPORT UserSelectionMemory {
public:
    using Clock = std::chrono::system_clock;
    using TimePoint = Clock::time_point;

    static constexpr size_t DefaultCapacity = 4096;
    static constexpr int64_t DefaultTtlSeconds = 180LL * 24 * 60 * 60;
    static constexpr uint32_t MinBoostCount = 2;
    static constexpr float MaxBoost = 1.5F;

    struct Entry {
        std::string text;
        std::string pinyin;
        uint32_t count = 0;
        int64_t lastSeen = 0;
    };

    UserSelectionMemory();
    ~UserSelectionMemory();

    /// Whether PinyinContext should record and apply this memory.
    bool enabled() const { return enabled_; }
    void setEnabled(bool enabled) { enabled_ = enabled; }

    size_t size() const { return entries_.size(); }
    bool empty() const { return entries_.empty(); }

    /// Remove every entry, keeping the enabled state.
    void clear();

    /**
     * Record one selection. Existing non-expired entries increment count and
     * refresh lastSeen; expired entries restart from count 1.
     */
    void record(std::string_view text, std::string_view pinyin,
                TimePoint now = Clock::now());

    /**
     * Return the score boost for this key, or 0 when absent, expired or below
     * the count threshold.
     */
    float boost(std::string_view text, std::string_view pinyin,
                TimePoint now = Clock::now()) const;

    /// Remove one key. Returns true when an entry was removed.
    bool remove(std::string_view text, std::string_view pinyin);

    /// Remove expired entries and return how many were removed.
    size_t prune(TimePoint now = Clock::now());

    /// Look up a non-expired entry, or nullptr.
    const Entry *find(std::string_view text, std::string_view pinyin,
                      TimePoint now = Clock::now()) const;

    /**
     * Load memory from a versioned TSV stream.
     *
     * The stream is parsed into a temporary map and committed only on success,
     * so malformed input throws std::runtime_error and leaves existing entries
     * untouched.
     */
    void load(std::istream &in, TimePoint now = Clock::now());

    /// Write a versioned TSV snapshot, skipping expired entries.
    void save(std::ostream &out, TimePoint now = Clock::now()) const;

private:
    struct Key {
        std::string text;
        std::string pinyin;

        bool operator==(const Key &other) const {
            return text == other.text && pinyin == other.pinyin;
        }
    };

    struct KeyHash {
        size_t operator()(const Key &key) const noexcept;
    };

    std::unordered_map<Key, Entry, KeyHash> entries_;
    bool enabled_ = false;
};

} // namespace libime

#endif // _FCITX_LIBIME_PINYIN_USERSELECTIONMEMORY_H_
