/*
 * SPDX-FileCopyrightText: 2026 fcitx5-android-bibi-keyboard contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef _FCITX_LIBIME_PINYIN_USERTYPOALIASMEMORY_H_
#define _FCITX_LIBIME_PINYIN_USERTYPOALIASMEMORY_H_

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
 * \brief Remember illegal raw input that was corrected to a selected word.
 *
 * Only raw input that is not a complete pinyin syllable sequence is stored
 * (normalized to lower case). The alias maps the raw input to the selected
 * word and its full pinyin. It only boosts the matching existing candidate
 * after it has been selected at least MinBoostCount times and never creates a
 * candidate on its own.
 *
 * File format is a versioned UTF-8 TSV with one record per line:
 *
 *     # libime-pinyin-typo-alias-memory v1
 *     # raw<TAB>word<TAB>pinyin<TAB>count<TAB>last_seen
 *     <raw>\t<word>\t<pinyin>\t<count>\t<last_seen>
 *
 * Fields escape backslash, tab, newline and carriage return with a backslash
 * sequence. Duplicate raw keys use the last record. Expired entries (older
 * than kTtlSeconds) are ignored and removed on load; capacity is enforced by
 * evicting the least recently seen entries.
 *
 * \since 1.1.19
 */
class LIBIMEPINYIN_EXPORT UserTypoAliasMemory {
public:
    using Clock = std::chrono::system_clock;
    using TimePoint = Clock::time_point;

    static constexpr size_t DefaultCapacity = 2048;
    static constexpr int64_t DefaultTtlSeconds = 180LL * 24 * 60 * 60;
    static constexpr uint32_t MinBoostCount = 2;
    static constexpr float MaxBoost = 1.5F;

    struct Entry {
        std::string raw;
        std::string word;
        std::string pinyin;
        uint32_t count = 0;
        int64_t lastSeen = 0;
    };

    UserTypoAliasMemory();
    ~UserTypoAliasMemory();

    /// Whether PinyinContext should record and apply this memory.
    bool enabled() const { return enabled_; }
    void setEnabled(bool enabled) { enabled_ = enabled; }

    size_t size() const { return entries_.size(); }
    bool empty() const { return entries_.empty(); }

    /// Remove every entry, keeping the enabled state.
    void clear();

    /**
     * Record one corrected selection for a raw input. Existing non-expired
     * entries increment count, refresh lastSeen and keep the latest target;
     * expired entries restart from count 1.
     */
    void record(std::string_view raw, std::string_view word,
                std::string_view pinyin, TimePoint now = Clock::now());

    /**
     * Return the score boost when raw maps to this exact word + pinyin, or 0
     * when absent, expired, targeting another candidate or below threshold.
     */
    float boost(std::string_view raw, std::string_view word,
                std::string_view pinyin, TimePoint now = Clock::now()) const;

    /// Remove the alias for one raw input. Returns true when removed.
    bool remove(std::string_view raw);

    /// Remove every alias that targets this word + pinyin.
    size_t removeTarget(std::string_view word, std::string_view pinyin);

    /// Remove expired entries and return how many were removed.
    size_t prune(TimePoint now = Clock::now());

    /// Look up a non-expired entry by raw input, or nullptr.
    const Entry *find(std::string_view raw,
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
    std::unordered_map<std::string, Entry> entries_;
    bool enabled_ = false;
};

} // namespace libime

#endif // _FCITX_LIBIME_PINYIN_USERTYPOALIASMEMORY_H_
