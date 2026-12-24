/*
 * SPDX-FileCopyrightText: 2017-2017 CSSlayer <wengxt@gmail.com>
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "pinyinencoder.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <queue>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>
#include <boost/bimap.hpp>
#include <boost/container/static_vector.hpp>
#include <fcitx-utils/charutils.h>
#include <fcitx-utils/log.h>
#include <fcitx-utils/stringutils.h>
#include "libime/core/segmentgraph.h"
#include "constants.h"
#include "pinyincorrectionprofile.h"
#include "pinyindata.h"
#include "pinyindata_p.h"
#include "shuangpinprofile.h"

namespace libime {

static const std::string emptyString;

fcitx::LogMessageBuilder &operator<<(fcitx::LogMessageBuilder &log,
                                     PinyinFuzzyFlags fuzzy) {
    log << fuzzy.toInteger();
    return log;
}

fcitx::LogMessageBuilder &operator<<(fcitx::LogMessageBuilder &log,
                                     PinyinInitial initial) {
    log << PinyinEncoder::initialToString(initial);
    return log;
}

fcitx::LogMessageBuilder &operator<<(fcitx::LogMessageBuilder &log,
                                     PinyinFinal final) {
    log << PinyinEncoder::finalToString(final);
    return log;
}

fcitx::LogMessageBuilder &operator<<(fcitx::LogMessageBuilder &log,
                                     PinyinSyllable syl) {
    log << syl.toString();
    return log;
}

fcitx::LogMessageBuilder &
operator<<(fcitx::LogMessageBuilder &log, PinyinTypoCorrectionType type) {
    switch (type) {
    case PinyinTypoCorrectionType::None:
        log << "none";
        break;
    case PinyinTypoCorrectionType::RepeatDelete:
        log << "repeat-delete";
        break;
    case PinyinTypoCorrectionType::MissingInsert:
        log << "missing-insert";
        break;
    case PinyinTypoCorrectionType::AdjacentSwap:
        log << "adjacent-swap";
        break;
    case PinyinTypoCorrectionType::NeighborReplace:
        log << "neighbor-replace";
        break;
    case PinyinTypoCorrectionType::Substitute:
        log << "substitute";
        break;
    case PinyinTypoCorrectionType::DeleteLetter:
        log << "delete-letter";
        break;
    }
    return log;
}

bool isTypoCorrection(PinyinFuzzyFlags flags) {
    return flags.testAny(PinyinFuzzyFlags{
        PinyinFuzzyFlag::TypoCorrection,
        PinyinFuzzyFlag::TypoCorrectionDelete,
        PinyinFuzzyFlag::TypoCorrectionInsert,
        PinyinFuzzyFlag::TypoCorrectionSwap,
        PinyinFuzzyFlag::TypoCorrectionReplace,
        PinyinFuzzyFlag::TypoCorrectionSubstitute,
        PinyinFuzzyFlag::TypoCorrectionDeleteLetter});
}

PinyinTypoCorrectionType typoCorrectionType(PinyinFuzzyFlags flags) {
    if (flags.test(PinyinFuzzyFlag::TypoCorrectionDelete)) {
        return PinyinTypoCorrectionType::RepeatDelete;
    }
    if (flags.test(PinyinFuzzyFlag::TypoCorrectionInsert)) {
        return PinyinTypoCorrectionType::MissingInsert;
    }
    if (flags.test(PinyinFuzzyFlag::TypoCorrectionSwap)) {
        return PinyinTypoCorrectionType::AdjacentSwap;
    }
    if (flags.test(PinyinFuzzyFlag::TypoCorrectionReplace)) {
        return PinyinTypoCorrectionType::NeighborReplace;
    }
    if (flags.test(PinyinFuzzyFlag::TypoCorrectionSubstitute)) {
        return PinyinTypoCorrectionType::Substitute;
    }
    if (flags.test(PinyinFuzzyFlag::TypoCorrectionDeleteLetter)) {
        return PinyinTypoCorrectionType::DeleteLetter;
    }
    return PinyinTypoCorrectionType::None;
}

PinyinFuzzyFlags typoCorrectionFlags(PinyinTypoCorrectionType type) {
    switch (type) {
    case PinyinTypoCorrectionType::RepeatDelete:
        return PinyinFuzzyFlags{PinyinFuzzyFlag::TypoCorrection,
                                PinyinFuzzyFlag::TypoCorrectionDelete};
    case PinyinTypoCorrectionType::MissingInsert:
        return PinyinFuzzyFlags{PinyinFuzzyFlag::TypoCorrection,
                                PinyinFuzzyFlag::TypoCorrectionInsert};
    case PinyinTypoCorrectionType::AdjacentSwap:
        return PinyinFuzzyFlags{PinyinFuzzyFlag::TypoCorrection,
                                PinyinFuzzyFlag::TypoCorrectionSwap};
    case PinyinTypoCorrectionType::NeighborReplace:
        return PinyinFuzzyFlags{PinyinFuzzyFlag::TypoCorrection,
                                PinyinFuzzyFlag::TypoCorrectionReplace};
    case PinyinTypoCorrectionType::Substitute:
        return PinyinFuzzyFlags{PinyinFuzzyFlag::TypoCorrection,
                                PinyinFuzzyFlag::TypoCorrectionSubstitute};
    case PinyinTypoCorrectionType::DeleteLetter:
        return PinyinFuzzyFlags{PinyinFuzzyFlag::TypoCorrection,
                                PinyinFuzzyFlag::TypoCorrectionDeleteLetter};
    case PinyinTypoCorrectionType::None:
        break;
    }
    return PinyinFuzzyFlag::TypoCorrection;
}

int typoCorrectionCostFactor(PinyinTypoCorrectionType type) {
    switch (type) {
    case PinyinTypoCorrectionType::None:
        return 0;
    case PinyinTypoCorrectionType::Substitute:
        return PINYIN_TYPO_SUBSTITUTE_COST_FACTOR;
    default:
        return PINYIN_TYPO_CORRECTION_COST_FACTOR;
    }
}

template <typename L, typename R>
boost::bimap<L, R> makeBimap(auto &&list) {
    boost::bimap<L, R> b;
    b.left.insert(list.begin(), list.end());
    return b;
}

constexpr std::array initialMapArray =
    std::to_array<std::pair<PinyinInitial, std::string_view>>({
        {PinyinInitial::B, "b"},   {PinyinInitial::P, "p"},
        {PinyinInitial::M, "m"},   {PinyinInitial::F, "f"},
        {PinyinInitial::D, "d"},   {PinyinInitial::T, "t"},
        {PinyinInitial::N, "n"},   {PinyinInitial::L, "l"},
        {PinyinInitial::G, "g"},   {PinyinInitial::K, "k"},
        {PinyinInitial::H, "h"},   {PinyinInitial::J, "j"},
        {PinyinInitial::Q, "q"},   {PinyinInitial::X, "x"},
        {PinyinInitial::ZH, "zh"}, {PinyinInitial::CH, "ch"},
        {PinyinInitial::SH, "sh"}, {PinyinInitial::R, "r"},
        {PinyinInitial::Z, "z"},   {PinyinInitial::C, "c"},
        {PinyinInitial::S, "s"},   {PinyinInitial::Y, "y"},
        {PinyinInitial::W, "w"},   {PinyinInitial::Zero, ""},
    });

static const auto initialMap =
    makeBimap<PinyinInitial, std::string_view>(initialMapArray);

constexpr auto finalMapArray =
    std::to_array<std::pair<PinyinFinal, std::string_view>>({
        {PinyinFinal::A, "a"},        {PinyinFinal::AI, "ai"},
        {PinyinFinal::AN, "an"},      {PinyinFinal::ANG, "ang"},
        {PinyinFinal::AO, "ao"},      {PinyinFinal::E, "e"},
        {PinyinFinal::EI, "ei"},      {PinyinFinal::EN, "en"},
        {PinyinFinal::ENG, "eng"},    {PinyinFinal::ER, "er"},
        {PinyinFinal::O, "o"},        {PinyinFinal::ONG, "ong"},
        {PinyinFinal::OU, "ou"},      {PinyinFinal::I, "i"},
        {PinyinFinal::IA, "ia"},      {PinyinFinal::IE, "ie"},
        {PinyinFinal::IAO, "iao"},    {PinyinFinal::IU, "iu"},
        {PinyinFinal::IAN, "ian"},    {PinyinFinal::IN, "in"},
        {PinyinFinal::IANG, "iang"},  {PinyinFinal::ING, "ing"},
        {PinyinFinal::IONG, "iong"},  {PinyinFinal::U, "u"},
        {PinyinFinal::UA, "ua"},      {PinyinFinal::UO, "uo"},
        {PinyinFinal::UAI, "uai"},    {PinyinFinal::UI, "ui"},
        {PinyinFinal::UAN, "uan"},    {PinyinFinal::UN, "un"},
        {PinyinFinal::UANG, "uang"},  {PinyinFinal::V, "v"},
        {PinyinFinal::UE, "ue"},      {PinyinFinal::VE, "ve"},
        {PinyinFinal::NG, "ng"},      {PinyinFinal::Zero, ""},
        {PinyinFinal::Letter_A, "A"}, {PinyinFinal::Letter_B, "B"},
        {PinyinFinal::Letter_C, "C"}, {PinyinFinal::Letter_D, "D"},
        {PinyinFinal::Letter_E, "E"}, {PinyinFinal::Letter_F, "F"},
        {PinyinFinal::Letter_G, "G"}, {PinyinFinal::Letter_H, "H"},
        {PinyinFinal::Letter_I, "I"}, {PinyinFinal::Letter_J, "J"},
        {PinyinFinal::Letter_K, "K"}, {PinyinFinal::Letter_L, "L"},
        {PinyinFinal::Letter_M, "M"}, {PinyinFinal::Letter_N, "N"},
        {PinyinFinal::Letter_O, "O"}, {PinyinFinal::Letter_P, "P"},
        {PinyinFinal::Letter_Q, "Q"}, {PinyinFinal::Letter_R, "R"},
        {PinyinFinal::Letter_S, "S"}, {PinyinFinal::Letter_T, "T"},
        {PinyinFinal::Letter_U, "U"}, {PinyinFinal::Letter_V, "V"},
        {PinyinFinal::Letter_W, "W"}, {PinyinFinal::Letter_X, "X"},
        {PinyinFinal::Letter_Y, "Y"}, {PinyinFinal::Letter_Z, "Z"},
    });

static const auto finalMap =
    makeBimap<PinyinFinal, std::string_view>(finalMapArray);

static const int maxPinyinLength = 6;

struct LongestMatchResult {
    bool valid;
    std::string_view match;
    bool isCompletePinyin;
};

bool hasMatchInMap(const PinyinMap &map, std::string_view range,
                   PinyinFuzzyFlags flags) {
    auto iterPair = map.equal_range(range);
    if (iterPair.first != iterPair.second) {
        for (const auto &item :
             std::ranges::subrange(iterPair.first, iterPair.second)) {
            if (flags.test(item.flags())) {
                // do not consider m/n/r as complete pinyin
                return true;
            }
        }
    }
    return false;
}

template <typename Iter>
LongestMatchResult longestMatch(Iter iter, Iter end, PinyinFuzzyFlags flags,
                                const PinyinMap &map) {
    if ((*iter == 'i' || *iter == 'u' || *iter == 'v') &&
        !flags.testAny(PinyinFuzzyFlags{PinyinFuzzyFlag::Correction,
                                        PinyinFuzzyFlag::Letter})) {
        return {.valid = false,
                .match = std::string_view(&*iter, std::distance(iter, end)),
                .isCompletePinyin = false};
    }
    if (std::distance(iter, end) > maxPinyinLength) {
        end = iter + maxPinyinLength;
    }
    auto range = std::string_view(&*iter, std::distance(iter, end));
    for (; !range.empty(); range.remove_suffix(1)) {
        if (hasMatchInMap(map, range, flags)) {
            // do not consider m/n/r as complete pinyin
            return {.valid = true,
                    .match = range,
                    .isCompletePinyin =
                        (range != "m" && range != "n" && range != "r")};
        }
        if (range.size() <= 2) {
            auto iter = initialMap.right.find(range);
            if (iter != initialMap.right.end()) {
                return {
                    .valid = true, .match = range, .isCompletePinyin = false};
            }
        }
    }

    assert(range.empty());
    range = std::string_view(&*iter, 1);

    return {.valid = false, .match = range, .isCompletePinyin = false};
}

constexpr size_t maxTypoCorrectionRawLength = maxPinyinLength + 1;
constexpr size_t maxTypoCorrectionCandidates = 16;
constexpr size_t maxTypoCorrectionEdges = 32;
constexpr size_t maxTypoCorrectionInputLength = 64;

struct TypoCorrectionCandidate {
    std::string pinyin;
    PinyinTypoCorrectionType type;
};

const std::unordered_map<char, std::vector<char>> &qwertyNeighbors() {
    static const auto neighbors = []() {
        struct Row {
            std::string_view keys;
            int offset;
        };
        const std::array<Row, 3> rows = {
            Row{"qwertyuiop", 0}, Row{"asdfghjkl", 1}, Row{"zxcvbnm", 2}};
        std::unordered_map<char, std::vector<char>> result;
        for (size_t r = 0; r < rows.size(); ++r) {
            for (size_t i = 0; i < rows[r].keys.size(); ++i) {
                auto &items = result[rows[r].keys[i]];
                const int x = static_cast<int>(i) * 2 + rows[r].offset;
                for (size_t r2 = 0; r2 < rows.size(); ++r2) {
                    for (size_t j = 0; j < rows[r2].keys.size(); ++j) {
                        if (r2 == r) {
                            // Left and right keys in the same row.
                            if (j + 1 == i || i + 1 == j) {
                                items.push_back(rows[r2].keys[j]);
                            }
                            continue;
                        }
                        if (std::abs(static_cast<int>(r2) -
                                     static_cast<int>(r)) != 1) {
                            continue;
                        }
                        const int x2 =
                            static_cast<int>(j) * 2 + rows[r2].offset;
                        // Keys directly above/below on a QWERTY keyboard.
                        if (std::abs(x2 - x) <= 1) {
                            items.push_back(rows[r2].keys[j]);
                        }
                    }
                }
            }
        }
        return result;
    }();
    return neighbors;
}

PinyinFuzzyFlags withoutTypoCorrectionFlags(PinyinFuzzyFlags flags) {
    return flags.unset(PinyinFuzzyFlag::TypoCorrection)
        .unset(PinyinFuzzyFlag::TypoCorrectionDelete)
        .unset(PinyinFuzzyFlag::TypoCorrectionInsert)
        .unset(PinyinFuzzyFlag::TypoCorrectionSwap)
        .unset(PinyinFuzzyFlag::TypoCorrectionReplace)
        .unset(PinyinFuzzyFlag::TypoCorrectionSubstitute)
        .unset(PinyinFuzzyFlag::TypoCorrectionDeleteLetter)
        .unset(PinyinFuzzyFlag::TypoCorrectionTwoEdit);
}


bool isCompletePinyinEntry(std::string_view raw, PinyinFuzzyFlags flags,
                           const PinyinMap &map) {
    auto [begin, end] = map.equal_range(raw);
    for (const auto &item : std::ranges::subrange(begin, end)) {
        if (flags.test(item.flags())) {
            return true;
        }
    }
    return false;
}

bool isAcceptedPinyinInput(std::string_view raw, PinyinFuzzyFlags flags,
                           const PinyinMap &map) {
    if (raw.empty()) {
        return false;
    }
    auto match = longestMatch(raw.begin(), raw.end(), flags, map);
    return match.valid && match.match.size() == raw.size();
}

// Check whether the whole text can be segmented into plain (strict) pinyin
// syllables or initials. Used to avoid introducing a typo edge that leaves
// an unparseable remainder behind.
bool isExactlyParseable(std::string_view text, PinyinFuzzyFlags flags,
                        const PinyinMap &map) {
    if (text.empty()) {
        return true;
    }
    std::vector<bool> reachable(text.size() + 1, false);
    reachable[0] = true;
    for (size_t i = 0; i < text.size(); ++i) {
        if (!reachable[i]) {
            continue;
        }
        if (text[i] == '\'') {
            size_t j = i;
            while (j < text.size() && text[j] == '\'') {
                ++j;
            }
            reachable[j] = true;
            continue;
        }
        if (fcitx::charutils::isupper(text[i])) {
            reachable[i + 1] = true;
            continue;
        }
        if (!fcitx::charutils::islower(text[i])) {
            continue;
        }
        for (size_t len = 1; len <= maxPinyinLength && i + len <= text.size();
             ++len) {
            auto raw = text.substr(i, len);
            if (!fcitx::charutils::islower(raw.back())) {
                break;
            }
            if (isAcceptedPinyinInput(raw, flags, map)) {
                reachable[i + len] = true;
            }
        }
    }
    return reachable[text.size()];
}

// Check whether the text is a sequence of complete pinyin syllables, with at
// most one leading or trailing initial allowed (e.g. nhao = n + hao and
// womend = wo + men + d). Unlike isExactlyParseable this rejects arbitrary
// runs of single initials such as s+h+a+b+n+g, so an actually-missing letter
// in shabng can still be corrected by DeleteLetter.
bool isCompletePinyinSequence(std::string_view text, PinyinFuzzyFlags flags,
                              const PinyinMap &map) {
    auto completeText = [flags, &map](std::string_view part) {
        if (part.empty()) {
            return true;
        }
        std::vector<bool> reachable(part.size() + 1, false);
        reachable[0] = true;
        for (size_t i = 0; i < part.size(); ++i) {
            if (!reachable[i]) {
                continue;
            }
            if (part[i] == '\'') {
                size_t j = i;
                while (j < part.size() && part[j] == '\'') {
                    ++j;
                }
                reachable[j] = true;
                continue;
            }
            if (fcitx::charutils::isupper(part[i])) {
                reachable[i + 1] = true;
                continue;
            }
            if (!fcitx::charutils::islower(part[i])) {
                continue;
            }
            for (size_t len = 1;
                 len <= maxPinyinLength && i + len <= part.size(); ++len) {
                auto raw = part.substr(i, len);
                if (!fcitx::charutils::islower(raw.back())) {
                    break;
                }
                if (isCompletePinyinEntry(raw, flags, map)) {
                    reachable[i + len] = true;
                }
            }
        }
        return static_cast<bool>(reachable[part.size()]);
    };
    if (completeText(text)) {
        return true;
    }
    auto initialPrefixLength = [&text, flags, &map](size_t len) {
        if (len >= text.size()) {
            return false;
        }
        auto raw = text.substr(0, len);
        return std::ranges::all_of(raw, [](char c) {
                   return fcitx::charutils::islower(c);
               }) &&
               isAcceptedPinyinInput(raw, flags, map) &&
               !isCompletePinyinEntry(raw, flags, map);
    };
    for (size_t len = 1; len <= 2; ++len) {
        if (initialPrefixLength(len) &&
            completeText(text.substr(len))) {
            return true;
        }
    }
    auto initialSuffixLength = [&text, flags, &map](size_t len) {
        if (len >= text.size()) {
            return false;
        }
        auto raw = text.substr(text.size() - len, len);
        return std::ranges::all_of(raw, [](char c) {
                   return fcitx::charutils::islower(c);
               }) &&
               isAcceptedPinyinInput(raw, flags, map) &&
               !isCompletePinyinEntry(raw, flags, map);
    };
    for (size_t len = 1; len <= 2; ++len) {
        if (initialSuffixLength(len) &&
            completeText(text.substr(0, text.size() - len))) {
            return true;
        }
    }
    return false;
}

std::vector<TypoCorrectionCandidate>
generateTypoCorrections(std::string_view raw, PinyinFuzzyFlags flags,
                        const PinyinMap &map) {
    std::vector<TypoCorrectionCandidate> result;
    if (raw.size() < 2 || raw.size() > maxTypoCorrectionRawLength) {
        return result;
    }
    if (!std::ranges::all_of(raw, [](char c) {
            return fcitx::charutils::islower(c);
        })) {
        return result;
    }
    const auto baseFlags = pinyinStrictTypoBaseFlags(flags);
    if (isAcceptedPinyinInput(raw, baseFlags, map)) {
        return result;
    }

    char buf[maxPinyinLength + 1];
    auto tryFixed = [&](std::string_view fixed, PinyinTypoCorrectionType type) {
        if (result.size() >= maxTypoCorrectionCandidates) {
            return;
        }
        if (fixed.size() < 2 || fixed.size() > maxPinyinLength) {
            return;
        }
        if (!isCompletePinyinEntry(fixed, baseFlags, map)) {
            return;
        }
        if (std::ranges::any_of(result, [fixed](const auto &candidate) {
                return candidate.pinyin == fixed;
            })) {
            return;
        }
        result.push_back({std::string(fixed), type});
    };

    // Collapse an accidentally repeated letter run (e.g. nni -> ni and
    // nnni -> ni) as a single edit.
    if (raw.size() >= 3) {
        for (size_t start = 0; start < raw.size();) {
            size_t end = start + 1;
            while (end < raw.size() && raw[end] == raw[start]) {
                ++end;
            }
            if (end - start >= 2) {
                // A leading repeated letter is only treated as a typo when
                // the letter itself can be a complete pinyin syllable. This
                // avoids "correcting" sequences like "llo" in "hello".
                if (start == 0 &&
                    !isCompletePinyinEntry(raw.substr(0, 1), baseFlags, map)) {
                    start = end;
                    continue;
                }
                size_t len = 0;
                for (size_t j = 0; j < raw.size(); ++j) {
                    if (j >= start && j < end) {
                        if (j == start) {
                            buf[len++] = raw[j];
                        }
                        continue;
                    }
                    buf[len++] = raw[j];
                }
                tryFixed(std::string_view(buf, len),
                         PinyinTypoCorrectionType::RepeatDelete);
            }
            start = end;
        }
    }

    // Delete one interior letter to remove an extra/incorrect letter
    // (e.g. shabng -> shang). A fragment that is already a complete syllable
    // sequence is skipped so legitimate input such as nihao/bani stays
    // untouched, and repeated letters are left to RepeatDelete. Never delete
    // the first or last letter, because those are usually part of an
    // adjacent syllable boundary.
    if (raw.size() >= 4 && !isCompletePinyinSequence(raw, baseFlags, map)) {
        for (size_t i = 1; i + 1 < raw.size(); ++i) {
            if (raw[i] == raw[i - 1] || raw[i] == raw[i + 1]) {
                continue;
            }
            size_t len = 0;
            for (size_t j = 0; j < raw.size(); ++j) {
                if (j == i) {
                    continue;
                }
                buf[len++] = raw[j];
            }
            tryFixed(std::string_view(buf, len),
                     PinyinTypoCorrectionType::DeleteLetter);
            if (result.size() >= maxTypoCorrectionCandidates) {
                break;
            }
        }
    }

    // Swap two adjacent letters.
    if (raw.size() <= maxPinyinLength) {
        for (size_t i = 0; i + 1 < raw.size(); ++i) {
            if (raw[i] == raw[i + 1]) {
                continue;
            }
            std::copy(raw.begin(), raw.end(), buf);
            std::swap(buf[i], buf[i + 1]);
            tryFixed(std::string_view(buf, raw.size()),
                     PinyinTypoCorrectionType::AdjacentSwap);
        }
    }

    // Insert one missing letter. Two letter inputs are skipped because they
    // are usually valid pinyin initials/abbreviations or finals.
    if (raw.size() >= 3 && raw.size() < maxPinyinLength) {
        for (size_t pos = 0; pos <= raw.size(); ++pos) {
            for (char c = 'a'; c <= 'z'; ++c) {
                size_t len = 0;
                for (size_t j = 0; j < raw.size(); ++j) {
                    if (j == pos) {
                        buf[len++] = c;
                    }
                    buf[len++] = raw[j];
                }
                if (pos == raw.size()) {
                    buf[len++] = c;
                }
                tryFixed(std::string_view(buf, len),
                         PinyinTypoCorrectionType::MissingInsert);
                if (result.size() >= maxTypoCorrectionCandidates) {
                    break;
                }
            }
            if (result.size() >= maxTypoCorrectionCandidates) {
                break;
            }
        }
    }

    // Replace a letter by an adjacent key on a QWERTY keyboard. Short
    // three letter fragments are skipped because they are often valid pinyin
    // initials/abbreviations and would produce noisy candidates.
    if (raw.size() >= 4 && raw.size() <= maxPinyinLength) {
        const auto &neighbors = qwertyNeighbors();
        for (size_t i = 0; i < raw.size(); ++i) {
            auto iter = neighbors.find(raw[i]);
            if (iter == neighbors.end()) {
                continue;
            }
            for (char c : iter->second) {
                std::copy(raw.begin(), raw.end(), buf);
                buf[i] = c;
                tryFixed(std::string_view(buf, raw.size()),
                         PinyinTypoCorrectionType::NeighborReplace);
            }
        }
    }

    // Non-neighbor single letter substitution with a higher cost. Restrict
    // it to vowel-to-vowel changes to keep precision high (e.g. hoo -> hao
    // for "nihooma"), while consonant typos are covered by neighbor keys.
    if (raw.size() >= 3 && raw.size() <= maxPinyinLength) {
        auto isVowel = [](char c) {
            return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u';
        };
        for (size_t i = 0; i < raw.size(); ++i) {
            if (!isVowel(raw[i])) {
                continue;
            }
            for (char c : {'a', 'e', 'i', 'o', 'u'}) {
                if (c == raw[i]) {
                    continue;
                }
                std::copy(raw.begin(), raw.end(), buf);
                buf[i] = c;
                tryFixed(std::string_view(buf, raw.size()),
                         PinyinTypoCorrectionType::Substitute);
            }
        }
    }

    return result;
}

// Reachability check for the remainder: can the whole text be segmented into
// plain pinyin syllables or initials with at most `budget` additional
// edit-level typo corrections? It does not know how many edits were already
// used before this fragment; callers pass the remaining budget. Budget 0 is
// equivalent to the strict exact parser.
bool isBoundedParseable(std::string_view text, PinyinFuzzyFlags baseFlags,
                        PinyinFuzzyFlags typoFlags, const PinyinMap &map,
                        size_t budget) {
    if (text.empty()) {
        return true;
    }
    if (budget == 0) {
        return isExactlyParseable(text, baseFlags, map);
    }
    const size_t n = text.size();
    std::vector<std::vector<bool>> reachable(
        budget + 1, std::vector<bool>(n + 1, false));
    reachable[0][0] = true;
    const bool allowTypo =
        typoFlags.test(PinyinFuzzyFlag::TypoCorrection);
    for (size_t used = 0; used <= budget; ++used) {
        for (size_t i = 0; i < n; ++i) {
            if (!reachable[used][i]) {
                continue;
            }
            if (text[i] == '\'') {
                size_t j = i;
                while (j < n && text[j] == '\'') {
                    ++j;
                }
                reachable[used][j] = true;
                continue;
            }
            if (fcitx::charutils::isupper(text[i])) {
                reachable[used][i + 1] = true;
                continue;
            }
            if (!fcitx::charutils::islower(text[i])) {
                continue;
            }
            for (size_t len = 1;
                 len <= maxPinyinLength && i + len <= n; ++len) {
                auto raw = text.substr(i, len);
                if (!fcitx::charutils::islower(raw.back())) {
                    break;
                }
                if (isAcceptedPinyinInput(raw, baseFlags, map)) {
                    reachable[used][i + len] = true;
                }
            }
            if (!allowTypo || used >= budget) {
                continue;
            }
            for (size_t len = 2;
                 len <= maxTypoCorrectionRawLength && i + len <= n; ++len) {
                auto raw = text.substr(i, len);
                if (!std::ranges::all_of(raw, [](char c) {
                        return fcitx::charutils::islower(c);
                    })) {
                    break;
                }
                if (isAcceptedPinyinInput(raw, baseFlags, map)) {
                    continue;
                }
                if (!generateTypoCorrections(raw, typoFlags, map).empty()) {
                    reachable[used + 1][i + len] = true;
                }
            }
        }
    }
    for (size_t used = 0; used <= budget; ++used) {
        if (reachable[used][n]) {
            return true;
        }
    }
    return false;
}

std::string PinyinSyllable::toString() const {
    return PinyinEncoder::initialToString(initial_) +
           PinyinEncoder::finalToString(final_);
}
SegmentGraph PinyinEncoder::parseUserPinyin(std::string userPinyin,
                                            PinyinFuzzyFlags flags) {
    return parseUserPinyin(std::move(userPinyin), nullptr, flags);
}

SegmentGraph
PinyinEncoder::parseUserPinyin(std::string userPinyin,
                               const PinyinCorrectionProfile *profile,
                               PinyinFuzzyFlags flags) {
    SegmentGraph result{std::move(userPinyin)};
    auto pinyin = result.data();
    const auto end = pinyin.end();

    if (!profile) {
        flags = flags.unset(PinyinFuzzyFlag::Correction);
    }
    std::vector<PinyinFuzzyFlags> flagsToTry = {flags};
    if (flags.test(PinyinFuzzyFlag::Correction)) {
        flagsToTry.push_back(flags.unset(PinyinFuzzyFlag::Correction));
    }
    if (flags.test(PinyinFuzzyFlag::AdvancedTypo)) {
        flagsToTry.push_back(flags.unset(PinyinFuzzyFlag::AdvancedTypo)
                                 .unset(PinyinFuzzyFlag::Correction));
    }

    const auto &pinyinMap = profile ? profile->pinyinMap() : getPinyinMapV2();

    std::vector<bool> exactCovered(pinyin.size() + 1, false);
    const bool typoCorrectionEnabled =
        flags.test(PinyinFuzzyFlag::TypoCorrection) &&
        pinyin.size() <= maxTypoCorrectionInputLength;
    const size_t maxTypoEdits =
        flags.test(PinyinFuzzyFlag::TypoCorrectionTwoEdit) ? 2 : 1;
    // Optimistic lower bound of edits needed to reach each position. It is
    // used only to bound the remaining edit budget for new typo edges, not as
    // an exact per-path edit count; dictionary and context still enforce the
    // exact per-path budget.
    const size_t unreachableEdits = maxTypoEdits + 1;
    std::vector<size_t> editsAt(pinyin.size() + 1, unreachableEdits);
    editsAt[0] = 0;
    auto addExactNext = [&](size_t from, size_t to) {
        result.addNext(from, to);
        // In single-edit mode keep the original conservative protection.
        // With two edits enabled, only positions inside a plain (strict)
        // syllable are protected: fuzzy-only edges such as "nnih" must not
        // block a second edit that starts at an interior boundary.
        const auto segment =
            std::string_view(pinyin.data() + from, to - from);
        const auto strictFlags = pinyinStrictTypoBaseFlags(flags);
        const bool twoEdit =
            flags.test(PinyinFuzzyFlag::TypoCorrectionTwoEdit);
        if (!twoEdit ||
            isAcceptedPinyinInput(segment, strictFlags, pinyinMap)) {
            for (size_t i = from + 1; i < to; ++i) {
                exactCovered[i] = true;
            }
        }
        if (to < editsAt.size() && editsAt[from] < editsAt[to]) {
            editsAt[to] = editsAt[from];
        }
    };
    const auto typoStart = std::chrono::steady_clock::now();
    size_t typoEdgeCount = 0;
    std::array<size_t, 7> typoTypeCounts{};
    std::priority_queue<size_t, std::vector<size_t>, std::greater<>> q;
    q.push(0);
    while (!q.empty()) {
        size_t top;
        do {
            top = q.top();
            q.pop();
        } while (!q.empty() && q.top() == top);
        if (top >= pinyin.size()) {
            continue;
        }
        if (editsAt[top] > maxTypoEdits) {
            continue;
        }
        auto iter = std::next(pinyin.begin(), top);
        if (*iter == '\'') {
            while (iter != pinyin.end() && *iter == '\'') {
                iter++;
            }
            auto next = std::distance(pinyin.begin(), iter);
            addExactNext(top, next);
            if (static_cast<size_t>(next) < pinyin.size()) {
                q.push(next);
            }
            continue;
        }
        if (fcitx::charutils::isupper(*iter)) {
            addExactNext(top, top + 1);
            q.push(top + 1);
            continue;
        }
        for (const auto fuzzyFlags : flagsToTry) {
            auto [valid, str, isCompletePinyin] =
                longestMatch(iter, end, fuzzyFlags, pinyinMap);

            // it's not complete a pinyin, no need to try
            if (!valid || !isCompletePinyin) {
                addExactNext(top, top + str.size());
                q.push(top + str.size());
            } else {
                // check fuzzy seg
                // pinyin may end with aegimnoruv(h)
                // and may start with abcdefghjklmnopqrstwxyz.
                // the intersection is aegmnor(h), while for m, it only 'm',
                // so don't consider it also, make sure current pinyin does
                // not end with a separator, other wise, jin'an may be
                // parsed into ji'n because, nextMatch is starts with "'".
                std::array<size_t, 2> nextSize;
                size_t nNextSize = 0;
                // Check if we can do fuzzy segement, e.g.
                // zhuni -> zhu ni
                if (str.size() > 1 && top + str.size() < pinyin.size() &&
                    pinyin[top + str.size()] != '\'' &&
                    (str.back() == 'a' || str.back() == 'e' ||
                     str.back() == 'g' || str.back() == 'n' ||
                     str.back() == 'o' || str.back() == 'r' ||
                     str.back() == 'h' ||
                     fuzzyFlags.test(PinyinFuzzyFlag::Correction)) &&
                    hasMatchInMap(pinyinMap, str.substr(0, str.size() - 1),
                                  fuzzyFlags)) {
                    // str[0:-1] is also a full pinyin, check next pinyin
                    auto nextMatch = longestMatch(iter + str.size(), end,
                                                  fuzzyFlags, pinyinMap);
                    auto nextMatchAlt = longestMatch(iter + str.size() - 1, end,
                                                     fuzzyFlags, pinyinMap);
                    auto matchSizeAlt =
                        str.size() - 1 + nextMatchAlt.match.size();

                    // comparator is (validPinyin, whole size>= lhs pinyin,
                    // isCompletePinyin) validPinyin means it's at least
                    // some pinyin, instead of things startsWith i,u,v.
                    // Since longestMatch will now treat string startsWith
                    // iuv a whole segment, we need to compare validity
                    // before the length. If whole size is equal to lhs
                    // pinyin, then it should be handled by inner segement
                    // flag.
                    std::tuple<bool, bool, bool> compare(
                        nextMatch.valid, true, nextMatch.isCompletePinyin);
                    std::tuple<bool, bool, bool> compareAlt(
                        nextMatchAlt.valid, matchSizeAlt > str.size(),
                        nextMatchAlt.isCompletePinyin);

                    if (compare >= compareAlt) {
                        addExactNext(top, top + str.size());
                        q.push(top + str.size());
                        nextSize[nNextSize++] = str.size();
                    }
                    if (compare <= compareAlt) {
                        addExactNext(top, top + str.size() - 1);
                        q.push(top + str.size() - 1);
                        nextSize[nNextSize++] = str.size() - 1;
                    }
                } else {
                    addExactNext(top, top + str.size());
                    q.push(top + str.size());
                    nextSize[nNextSize++] = str.size();
                }

                for (size_t i = 0; i < nNextSize; i++) {
                    auto nextPinyin = str.substr(0, nextSize[i]);
                    if (nextPinyin == "din" || nextPinyin == "bon" ||
                        nextPinyin == "won") {
                        addExactNext(top, top + 2);
                        addExactNext(top + 2, top + 3);
                    } else if (nextPinyin == "bong" || nextPinyin == "wong") {
                        // Do a split like {b,w}o n g
                        addExactNext(top, top + 2);
                        addExactNext(top + 2, top + 4);
                        addExactNext(top + 2, top + 3);
                        // Skip top+3 -> top+4, in case g can have a better
                        q.push(top + 3);
                    } else if ((nextPinyin.size() >= 4 &&
                                fuzzyFlags.test(PinyinFuzzyFlag::Inner)) ||
                               (nextPinyin.size() == 3 &&
                                flags.test(PinyinFuzzyFlag::InnerShort))) {
                        const auto &innerSegments = getInnerSegmentV2();
                        auto iter = innerSegments.find(nextPinyin);
                        if (iter != innerSegments.end()) {
                            for (const auto &innerSeg : iter->second) {
                                addExactNext(top,
                                               top + innerSeg.first.size());
                                // Skip "n", in case n can have a better match.
                                if (innerSeg.second == "n") {
                                    q.push(top + innerSeg.first.size());
                                } else {
                                    addExactNext(top + innerSeg.first.size(),
                                                   top + nextSize[i]);
                                }
                            }
                        }
                    } else if (nextPinyin.size() == 2 &&
                               flags.test(PinyinFuzzyFlag::InnerShort) &&
                               nextPinyin == "ng") {
                        // Handle ng -> n'g, the condition is so simple so
                        // we don't make it go through the inner segment
                        // lookup.
                        addExactNext(top, top + 1);
                        addExactNext(top + 1, top + 2);
                    }
                }
            }
        }

        if (!typoCorrectionEnabled ||
            typoEdgeCount >= maxTypoCorrectionEdges ||
            (top < exactCovered.size() && exactCovered[top])) {
            continue;
        }
        const size_t editsAtTop = editsAt[top];
        const size_t maxLen =
            std::min(maxTypoCorrectionRawLength, pinyin.size() - top);
        for (size_t len = 2; len <= maxLen; ++len) {
            std::string_view raw(pinyin.data() + top, len);
            if (!std::ranges::all_of(raw, [](char c) {
                    return fcitx::charutils::islower(c);
                })) {
                break;
            }
            const auto baseFlags = withoutTypoCorrectionFlags(flags);
            const auto strictFlags = pinyinStrictTypoBaseFlags(flags);
            if (isAcceptedPinyinInput(raw, strictFlags, pinyinMap)) {
                // Fuzzy splitting may have dropped an otherwise valid
                // complete syllable. Keep it so typo corrections later in
                // the input can still connect to it.
                if (isCompletePinyinEntry(raw, baseFlags, pinyinMap)) {
                    result.addNext(top, top + len);
                    if (editsAt[top] < editsAt[top + len]) {
                        editsAt[top + len] = editsAt[top];
                    }
                    if (top + len < pinyin.size()) {
                        q.push(top + len);
                    }
                }
                continue;
            }
            if (editsAtTop >= maxTypoEdits) {
                // The rescue branch above does not add an edit; only a new
                // typo edge consumes the remaining edit budget.
                continue;
            }
            auto corrections =
                generateTypoCorrections(raw, flags, pinyinMap);
            if (corrections.empty()) {
                continue;
            }
            const size_t typoTo = top + len;
            if (!isBoundedParseable(
                    std::string_view(pinyin.data() + typoTo,
                                     pinyin.size() - typoTo),
                    baseFlags, flags, pinyinMap,
                    maxTypoEdits - editsAtTop - 1)) {
                continue;
            }
            // A trailing repeated letter in the middle of the input may be
            // the initial of the next syllable (e.g. "fann" in "fannao").
            // Only allow that deletion when the typo edge reaches the end.
            if (typoTo < pinyin.size() && raw.size() >= 3 &&
                raw.back() == raw[raw.size() - 2] &&
                isAcceptedPinyinInput(raw.substr(0, raw.size() - 1),
                                      baseFlags, pinyinMap) &&
                std::ranges::all_of(corrections, [](const auto &correction) {
                    return correction.type ==
                           PinyinTypoCorrectionType::RepeatDelete;
                })) {
                continue;
            }
            // Two letter swaps are too ambiguous in the middle of input
            // (e.g. "om" in "nihooma"); keep them only at the input end.
            if (typoTo < pinyin.size() && raw.size() == 2 &&
                std::ranges::all_of(corrections, [](const auto &correction) {
                    return correction.type ==
                           PinyinTypoCorrectionType::AdjacentSwap;
                })) {
                continue;
            }
            result.addNext(top, typoTo);
            if (typoTo < pinyin.size()) {
                if (editsAtTop + 1 < editsAt[typoTo]) {
                    editsAt[typoTo] = editsAtTop + 1;
                }
                q.push(typoTo);
            }
            ++typoEdgeCount;
            // Count each edge once by its primary (lowest-cost) edit type so
            // the type counters always add up to the number of edges.
            ++typoTypeCounts[static_cast<size_t>(corrections.front().type)];
            if (typoEdgeCount >= maxTypoCorrectionEdges) {
                FCITX_DEBUG()
                    << "Pinyin typo correction edge limit reached: limit="
                    << maxTypoCorrectionEdges;
                break;
            }
        }
    }

    if (flags.test(PinyinFuzzyFlag::TypoCorrection)) {
        if (pinyin.size() > maxTypoCorrectionInputLength) {
            FCITX_DEBUG() << "Pinyin typo correction skipped: inputLength="
                          << pinyin.size()
                          << " exceeds limit=" << maxTypoCorrectionInputLength;
        }
        if (typoEdgeCount > 0) {
            const auto elapsedUs =
                std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - typoStart)
                    .count();
            FCITX_INFO() << "Pinyin typo correction parsed: inputLength="
                         << pinyin.size() << " edges=" << typoEdgeCount
                         << " repeatDelete=" << typoTypeCounts[1]
                         << " missingInsert=" << typoTypeCounts[2]
                         << " adjacentSwap=" << typoTypeCounts[3]
                         << " neighborReplace=" << typoTypeCounts[4]
                         << " substitute=" << typoTypeCounts[5]
                         << " deleteLetter=" << typoTypeCounts[6]
                         << " maxEdits=" << maxTypoEdits
                         << " elapsedUs=" << elapsedUs;
        }
    }
    return result;
}

SegmentGraph PinyinEncoder::parseUserShuangpin(std::string userPinyin,
                                               const ShuangpinProfile &sp,
                                               PinyinFuzzyFlags flags) {
    flags = flags.unset(PinyinFuzzyFlag::AdvancedTypo);
    SegmentGraph result{std::move(userPinyin)};
    auto pinyin = result.data();

    // assume user always type valid shuangpin first, if not keep one.
    size_t i = 0;

    const auto &table = sp.table();
    while (i < pinyin.size()) {
        auto start = i;
        while (i < pinyin.size() && pinyin[i] == '\'') {
            i++;
        }
        if (start != i) {
            result.addNext(start, i);
            continue;
        }
        auto initial = pinyin[i];
        if (fcitx::charutils::isupper(initial)) {
            result.addNext(i, i + 1);
            i = i + 1;
            continue;
        }
        char final = '\0';
        if (i + 1 < pinyin.size() && pinyin[i + 1] != '\'') {
            final = pinyin[i + 1];
        }

        std::string match{initial};
        if (final) {
            match.push_back(final);
        }

        auto longestMatchInTable = [flags](decltype(table) t,
                                           const std::string &v) {
            auto py = v;
            while (!py.empty()) {
                auto iter = t.find(py);
                if (iter != t.end()) {
                    for (const auto &p : iter->second) {
                        if (flags.test(p.second)) {
                            return iter;
                        }
                    }
                }
                py.pop_back();
            }
            return t.end();
        };

        auto iter = longestMatchInTable(table, match);
        if (iter != table.end()) {
            result.addNext(i, i + iter->first.size());
            i = i + iter->first.size();
        } else {
            result.addNext(i, i + 1);
            i = i + 1;
        }
    }

    if (pinyin.size() >= 4 && flags.test(PinyinFuzzyFlag::PartialSp)) {
        size_t i = 0;
        while (i < pinyin.size()) {
            size_t start = i;
            while (i < pinyin.size() && pinyin[i] == '\'') {
                i++;
            }
            // This is already handled above.
            if (start != i) {
                continue;
            }
            if (!result.ensureNode(i).isChild(&result.ensureNode(i + 1))) {
                result.addNext(i, i + 1);
            }
            i = i + 1;
        }
    }

    return result;
}

std::vector<char> PinyinEncoder::encodeFullPinyin(std::string_view pinyin) {
    return encodeFullPinyinWithFlags(pinyin, PinyinFuzzyFlag::None);
}

std::vector<char>
PinyinEncoder::encodeFullPinyinWithFlags(std::string_view pinyin,
                                         PinyinFuzzyFlags flags) {
    std::vector<std::string> pinyins = fcitx::stringutils::split(pinyin, "'");
    std::vector<char> result;
    result.resize(pinyins.size() * 2);
    int idx = 0;
    for (const auto &singlePinyin : pinyins) {
        const auto &map = getPinyinMapV2();
        auto [begin, end] = map.equal_range(singlePinyin);
        if (begin == end) {
            throw std::invalid_argument("invalid full pinyin: " +
                                        std::string{pinyin});
        }

        auto pred = [&flags](const PinyinEntry &entry) {
            return flags.test(entry.flags());
        };
        begin = std::find_if(begin, end, pred);
        if (begin == end) {
            throw std::invalid_argument("invalid full pinyin: " +
                                        std::string{pinyin});
        }

        auto iter = begin;
        begin = std::next(begin);
        if (!std::none_of(begin, end, pred)) {
            throw std::invalid_argument("invalid full pinyin: " +
                                        std::string{pinyin});
        }

        result[idx++] = static_cast<char>(iter->initial());
        result[idx++] = static_cast<char>(iter->final());
    }

    return result;
}

std::vector<char> PinyinEncoder::encodeOneUserPinyin(std::string pinyin) {
    if (pinyin.empty()) {
        return {};
    }
    auto graph = parseUserPinyin(std::move(pinyin), PinyinFuzzyFlag::None);
    std::vector<char> result;
    const SegmentGraphNode *node = &graph.start();
    while (const auto *next = node->firstNext()) {
        const auto *prev = node;
        node = next;
        auto seg = graph.segment(*prev, *node);
        if (seg.empty() || seg[0] == '\'') {
            continue;
        }
        auto syls = stringToSyllables(seg, PinyinFuzzyFlag::None);
        if (syls.empty()) {
            return {};
        }
        result.push_back(static_cast<char>(syls[0].first));
        result.push_back(static_cast<char>(syls[0].second[0].first));
    }
    return result;
}

bool PinyinEncoder::isValidUserPinyin(const char *data, size_t size) {
    if (size % 2 != 0) {
        return false;
    }

    for (size_t i = 0; i < size / 2; i++) {
        if (!PinyinEncoder::isValidInitial(data[i * 2])) {
            return false;
        }
    }
    return true;
}

std::string PinyinEncoder::decodeFullPinyin(const char *data, size_t size) {
    if (size % 2 != 0) {
        throw std::invalid_argument("invalid pinyin key");
    }
    std::string result;
    for (size_t i = 0, e = size / 2; i < e; i++) {
        if (i) {
            result += '\'';
        }
        result += initialToString(static_cast<PinyinInitial>(data[i * 2]));
        result += finalToString(static_cast<PinyinFinal>(data[(i * 2) + 1]));
    }
    return result;
}

const std::string &PinyinEncoder::initialToString(PinyinInitial initial) {
    const static std::array<std::string, lastInitial - firstInitial + 1> s =
        []() {
            std::array<std::string, lastInitial - firstInitial + 1> s;
            for (const auto &initialValue : initialMapArray) {
                s[static_cast<char>(initialValue.first) - firstInitial] =
                    initialValue.second;
            }
            return s;
        }();
    auto c = static_cast<char>(initial);
    if (c >= firstInitial && c <= lastInitial) {
        return s[c - firstInitial];
    }
    return emptyString;
}

PinyinInitial PinyinEncoder::stringToInitial(const std::string &str) {
    auto iter = initialMap.right.find(str);
    if (iter != initialMap.right.end()) {
        return iter->second;
    }
    return PinyinInitial::Invalid;
}

const std::string &PinyinEncoder::finalToString(PinyinFinal final) {
    const static std::array<std::string, lastLetter - firstFinal + 1> s = []() {
        std::array<std::string, lastLetter - firstFinal + 1> s;
        for (const auto &finalValue : finalMapArray) {
            s[static_cast<char>(finalValue.first) - firstFinal] =
                finalValue.second;
        }
        return s;
    }();
    auto c = static_cast<char>(final);
    if (c >= firstFinal && c <= lastLetter) {
        return s[c - firstFinal];
    }
    return emptyString;
}

PinyinFinal PinyinEncoder::stringToFinal(const std::string &str) {
    auto iter = finalMap.right.find(str);
    if (iter != finalMap.right.end()) {
        return iter->second;
    }
    return PinyinFinal::Invalid;
}

bool PinyinEncoder::isValidInitialFinal(PinyinInitial initial,
                                        PinyinFinal final) {
    if (initial != PinyinInitial::Invalid && final != PinyinFinal::Invalid) {
        int16_t encode =
            ((static_cast<int16_t>(initial) - PinyinEncoder::firstInitial) *
             (PinyinEncoder::lastLetter - PinyinEncoder::firstFinal + 1)) +
            (static_cast<int16_t>(final) - PinyinEncoder::firstFinal);
        const auto &a = validInitialFinal;
        return encode < static_cast<int>(a.size()) && a[encode];
    }
    return false;
}

std::string PinyinEncoder::initialFinalToPinyinString(PinyinInitial initial,
                                                      PinyinFinal final) {
    std::string result = initialToString(initial);
    std::string finalString;
    switch (final) {
    case PinyinFinal::VE:
    case PinyinFinal::V:
        if (initial == PinyinInitial::N || initial == PinyinInitial::L) {
            if (final == PinyinFinal::VE) {
                finalString = "üe";
            } else {
                finalString = "ü";
            }
            break;
        }
        // FALLTHROUGH
    default:
        finalString = finalToString(final);
        break;
    }
    result.append(finalString);
    return result;
}

namespace {

template <typename FuzzyValue, typename Adjuster>
void getFuzzy(FuzzyPinyinSyllables<FuzzyValue> &syls, PinyinSyllable syl,
              PinyinFuzzyFlags flags, bool isSp, const Adjuster &adjuster) {
    // ng/gn is already handled by table
    boost::container::static_vector<std::tuple<PinyinInitial, PinyinFuzzyFlags>,
                                    2>
        initials{{syl.initial(), PinyinFuzzyFlag::None}};
    boost::container::static_vector<std::tuple<PinyinFinal, PinyinFuzzyFlags>,
                                    10>
        finals{{syl.final(), PinyinFuzzyFlag::None}};

    // for full pinyin {s,z,c} we also want them to match {sh,zh,ch}
    if (syl.final() == PinyinFinal::Invalid && !isSp) {
        if (syl.initial() == PinyinInitial::C) {
            flags |= PinyinFuzzyFlag::C_CH;
        }
        if (syl.initial() == PinyinInitial::Z) {
            flags |= PinyinFuzzyFlag::Z_ZH;
        }
        if (syl.initial() == PinyinInitial::S) {
            flags |= PinyinFuzzyFlag::S_SH;
        }
    }

    const static std::vector<
        std::tuple<PinyinInitial, PinyinInitial, PinyinFuzzyFlag>>
        initialFuzzies = {
            {PinyinInitial::C, PinyinInitial::CH, PinyinFuzzyFlag::C_CH},
            {PinyinInitial::S, PinyinInitial::SH, PinyinFuzzyFlag::S_SH},
            {PinyinInitial::Z, PinyinInitial::ZH, PinyinFuzzyFlag::Z_ZH},
            {PinyinInitial::F, PinyinInitial::H, PinyinFuzzyFlag::F_H},
            {PinyinInitial::L, PinyinInitial::N, PinyinFuzzyFlag::L_N},
            {PinyinInitial::L, PinyinInitial::R, PinyinFuzzyFlag::L_R},
    };

    for (const auto &initialFuzzy : initialFuzzies) {
        if ((syl.initial() == std::get<0>(initialFuzzy) ||
             syl.initial() == std::get<1>(initialFuzzy)) &&
            flags.test(std::get<2>(initialFuzzy))) {
            initials.emplace_back((syl.initial() == std::get<0>(initialFuzzy)
                                       ? std::get<1>(initialFuzzy)
                                       : std::get<0>(initialFuzzy)),
                                  std::get<2>(initialFuzzy));
            break;
        }
    }

    const static std::vector<
        std::tuple<PinyinFinal, PinyinFinal, PinyinFuzzyFlag>>
        finalFuzzies = {
            {PinyinFinal::V, PinyinFinal::U, PinyinFuzzyFlag::V_U},
            {PinyinFinal::AN, PinyinFinal::ANG, PinyinFuzzyFlag::AN_ANG},
            {PinyinFinal::EN, PinyinFinal::ENG, PinyinFuzzyFlag::EN_ENG},
            {PinyinFinal::IAN, PinyinFinal::IANG, PinyinFuzzyFlag::IAN_IANG},
            {PinyinFinal::IN, PinyinFinal::ING, PinyinFuzzyFlag::IN_ING},
            {PinyinFinal::U, PinyinFinal::OU, PinyinFuzzyFlag::U_OU},
            {PinyinFinal::UAN, PinyinFinal::UANG, PinyinFuzzyFlag::UAN_UANG},
            {PinyinFinal::VE, PinyinFinal::UE, PinyinFuzzyFlag::VE_UE},
    };

    for (const auto &finalFuzzy : finalFuzzies) {
        if ((syl.final() == std::get<0>(finalFuzzy) ||
             syl.final() == std::get<1>(finalFuzzy)) &&
            flags.test(std::get<2>(finalFuzzy))) {
            finals.emplace_back((syl.final() == std::get<0>(finalFuzzy)
                                     ? std::get<1>(finalFuzzy)
                                     : std::get<0>(finalFuzzy)),
                                std::get<2>(finalFuzzy));
            break;
        }
    }

    // "aeo"

    const static std::vector<std::tuple<PinyinFinal, PinyinFinal>>
        partialFinals = {
            {PinyinFinal::A, PinyinFinal::AN},
            {PinyinFinal::A, PinyinFinal::ANG},
            {PinyinFinal::A, PinyinFinal::AI},
            {PinyinFinal::A, PinyinFinal::AO},
            {PinyinFinal::E, PinyinFinal::EI},
            {PinyinFinal::E, PinyinFinal::EN},
            {PinyinFinal::E, PinyinFinal::ENG},
            {PinyinFinal::E, PinyinFinal::ER},
            {PinyinFinal::O, PinyinFinal::OU},
            {PinyinFinal::O, PinyinFinal::ONG},
    };
    if (initials.size() == 1 &&
        std::get<0>(initials[0]) == PinyinInitial::Zero &&
        flags.test(PinyinFuzzyFlag::PartialFinal)) {
        for (const auto &partialFinal : partialFinals) {
            if (syl.final() == std::get<0>(partialFinal)) {
                finals.emplace_back(std::get<1>(partialFinal),
                                    PinyinFuzzyFlag::PartialFinal);
            }
        }
    }

    for (size_t i = 0; i < initials.size(); i++) {
        for (size_t j = 0; j < finals.size(); j++) {
            auto initial = std::get<0>(initials[i]);
            auto final = std::get<0>(finals[j]);
            auto flags = std::get<1>(initials[i]) | std::get<1>(finals[j]);
            if ((i == 0 && j == 0) || final == PinyinFinal::Invalid ||
                PinyinEncoder::isValidInitialFinal(initial, final)) {
                auto iter = std::find_if(
                    syls.begin(), syls.end(),
                    [initial](const auto &p) { return p.first == initial; });
                if (iter == syls.end()) {
                    syls.emplace_back(std::piecewise_construct,
                                      std::forward_as_tuple(initial),
                                      std::forward_as_tuple());
                    iter = std::prev(syls.end());
                }
                auto &finals = iter->second;
                if (std::find_if(finals.begin(), finals.end(),
                                 [final](auto &p) {
                                     return p.first == final;
                                 }) == finals.end()) {
                    finals.emplace_back(final, adjuster(flags));
                }
            }
        }
    }
}

template <typename FuzzyValue, typename Adjuster>
FuzzyPinyinSyllables<FuzzyValue>
stringToSyllablesImpl(std::string_view pinyinView, const PinyinMap &map,
                      PinyinFuzzyFlags flags, const Adjuster &adjuster) {
    FuzzyPinyinSyllables<FuzzyValue> result;
    std::string pinyin(pinyinView);
    // we only want {M,N,R}/Invalid instead of {M,N,R}/Zero, so we could get
    // match for everything.
    if (pinyin != "m" && pinyin != "n" && pinyin != "r") {
        auto iterPair = map.equal_range(pinyin);
        for (const auto &item :
             std::ranges::subrange(iterPair.first, iterPair.second)) {
            if (flags.test(item.flags())) {
                getFuzzy(result, {item.initial(), item.final()}, flags,
                         /*isSp=*/false,
                         [&adjuster, &item](PinyinFuzzyFlags flags) {
                             return adjuster(item.flags() | flags);
                         });
            }
        }
    }

    auto iter = initialMap.right.find(pinyin);
    if (initialMap.right.end() != iter) {
        getFuzzy(result, {iter->second, PinyinFinal::Invalid}, flags,
                 /*isSp=*/false, adjuster);
    }

    if (pinyin.size() == 1 && fcitx::charutils::islower(pinyin[0]) &&
        flags.test(PinyinFuzzyFlag::Letter)) {
        getFuzzy(result,
                 {PinyinInitial::Zero, PinyinEncoder::letterToFinal(pinyin[0])},
                 flags,
                 /*isSp=*/false, [&adjuster](PinyinFuzzyFlags flags) {
                     return adjuster(flags | PinyinFuzzyFlag::Letter);
                 });
    }

    if (flags.test(PinyinFuzzyFlag::TypoCorrection) &&
        !isAcceptedPinyinInput(pinyinView, pinyinStrictTypoBaseFlags(flags), map)) {
        const auto corrections =
            generateTypoCorrections(pinyinView, flags, map);
        for (const auto &correction : corrections) {
            auto [begin, end] = map.equal_range(correction.pinyin);
            for (const auto &item :
                 std::ranges::subrange(begin, end)) {
                if (!flags.test(item.flags())) {
                    continue;
                }
                auto typoFlags = typoCorrectionFlags(correction.type);
                if (flags.test(PinyinFuzzyFlag::TypoCorrectionTwoEdit)) {
                    typoFlags |= PinyinFuzzyFlag::TypoCorrectionTwoEdit;
                }
                auto fuzzyValue = adjuster(item.flags() | typoFlags);
                auto iter = std::find_if(
                    result.begin(), result.end(),
                    [&item](const auto &p) {
                        return p.first == item.initial();
                    });
                if (iter == result.end()) {
                    result.emplace_back(
                        std::piecewise_construct,
                        std::forward_as_tuple(item.initial()),
                        std::forward_as_tuple());
                    iter = std::prev(result.end());
                }
                auto &finals = iter->second;
                if (std::find_if(finals.begin(), finals.end(),
                                 [&item](const auto &p) {
                                     return p.first == item.final();
                                 }) == finals.end()) {
                    finals.emplace_back(item.final(), fuzzyValue);
                }
            }
        }
        if (!corrections.empty()) {
            FCITX_DEBUG() << "Pinyin typo correction syllables: inputLength="
                          << pinyinView.size()
                          << " candidates=" << corrections.size();
        }
    }

    if (result.empty()) {
        result.emplace_back(
            std::piecewise_construct,
            std::forward_as_tuple(PinyinInitial::Invalid),
            std::forward_as_tuple(
                1, std::make_pair(PinyinFinal::Invalid,
                                  adjuster(PinyinFuzzyFlag::None))));
    }

#if 0
    else {
        // replace invalid
        for (auto &p : result) {
            if (p.second.size() == 1 && p.second[0] == PinyinFinal::Invalid) {
                p.second.clear();
                for (char test = PinyinEncoder::firstFinal;
                     test <= PinyinEncoder::lastFinal; test++) {
                    auto final = static_cast<PinyinFinal>(test);
                    if (PinyinEncoder::isValidInitialFinal(p.first, final)) {
                        p.second.push_back(final);
                    }
                }
            }
        }
    }
#endif

    return result;
}

} // namespace

MatchedPinyinSyllables
PinyinEncoder::stringToSyllables(std::string_view pinyinView,
                                 PinyinFuzzyFlags flags) {
    auto adjuster = [](const PinyinFuzzyFlags &flags) {
        return flags != PinyinFuzzyFlag::None;
    };
    return stringToSyllablesImpl<bool>(pinyinView, getPinyinMapV2(), flags,
                                       adjuster);
}

MatchedPinyinSyllablesWithFuzzyFlags
PinyinEncoder::stringToSyllablesWithFuzzyFlags(
    std::string_view pinyinView, const PinyinCorrectionProfile *profile,
    PinyinFuzzyFlags flags) {
    auto identity = [](const PinyinFuzzyFlags &flags) { return flags; };
    return stringToSyllablesImpl<PinyinFuzzyFlags>(
        pinyinView, profile ? profile->pinyinMap() : getPinyinMapV2(), flags,
        identity);
}

namespace {

template <typename FuzzyValue, typename Adjuster>
FuzzyPinyinSyllables<FuzzyValue>
shuangpinToSyllablesImpl(std::string_view pinyinView,
                         const ShuangpinProfile &sp, PinyinFuzzyFlags flags,
                         const Adjuster &adjuster) {
    assert(pinyinView.size() <= 2);
    std::string pinyin(pinyinView);

    const auto &table = sp.table();
    auto iter = table.find(pinyin);

    // Don't match partial final if our shuangpin is full size.
    if (pinyinView.size() > 1) {
        // This option is somewhat meaningless in full Shuangpin.
        flags = flags.unset(PinyinFuzzyFlag::PartialFinal);
    }

    FuzzyPinyinSyllables<FuzzyValue> result;
    if (iter != table.end()) {
        for (const auto &p : iter->second) {
            if (flags.test(p.second)) {
                getFuzzy(result, {p.first.initial(), p.first.final()}, flags,
                         /*isSp=*/true,
                         [base = p.second, &adjuster](PinyinFuzzyFlags flags) {
                             return adjuster(flags | base);
                         });
            }
        }
    }

    if (pinyin.length() == 1 && ((fcitx::charutils::islower(pinyin[0]) &&
                                  flags.test(PinyinFuzzyFlag::Letter)) ||
                                 fcitx::charutils::isupper(pinyin[0]))) {
        bool isLower = fcitx::charutils::islower(pinyin[0]);
        getFuzzy(result,
                 {PinyinInitial::Zero, PinyinEncoder::letterToFinal(pinyin[0])},
                 flags,
                 /*isSp=*/true, [&adjuster, isLower](PinyinFuzzyFlags flags) {
                     if (isLower) {
                         flags |= PinyinFuzzyFlag::Letter;
                     }
                     return adjuster(flags);
                 });
    }

    if (result.empty()) {
        result.emplace_back(
            std::piecewise_construct,
            std::forward_as_tuple(PinyinInitial::Invalid),
            std::forward_as_tuple(
                1, std::make_pair(PinyinFinal::Invalid,
                                  adjuster(PinyinFuzzyFlag::None))));
    }

    return result;
}

} // namespace

MatchedPinyinSyllables
PinyinEncoder::shuangpinToSyllables(std::string_view pinyinView,
                                    const ShuangpinProfile &sp,
                                    PinyinFuzzyFlags flags) {
    auto adjuster = [](const PinyinFuzzyFlags &flags) {
        return flags != PinyinFuzzyFlag::None;
    };
    return shuangpinToSyllablesImpl<bool>(pinyinView, sp, flags, adjuster);
}

MatchedPinyinSyllablesWithFuzzyFlags
PinyinEncoder::shuangpinToSyllablesWithFuzzyFlags(std::string_view pinyinView,
                                                  const ShuangpinProfile &sp,
                                                  PinyinFuzzyFlags flags) {
    auto identity = [](const PinyinFuzzyFlags &flags) { return flags; };
    return shuangpinToSyllablesImpl<PinyinFuzzyFlags>(pinyinView, sp, flags,
                                                      identity);
}

std::string
PinyinEncoder::shuangpinToPinyin(std::string_view pinyinView,
                                 const libime::ShuangpinProfile &sp) {
    assert(pinyinView.size() <= 2);
    auto syls = shuangpinToSyllables(pinyinView, sp, PinyinFuzzyFlag::None);
    if (!syls.empty() && !syls[0].second.empty() && !syls[0].second[0].second) {
        auto initial = syls[0].first;
        auto final = syls[0].second[0].first;
        return initialToString(initial) + finalToString(final);
    }
    return "";
}

bool PinyinEncoder::isFinalLetter(PinyinFinal final) {
    return final >= PinyinFinal::Letter_A && final <= PinyinFinal::Letter_Z;
}

PinyinFinal PinyinEncoder::letterToFinal(char c) {
    if (c >= 'a' && c <= 'z') {
        return static_cast<PinyinFinal>(
            static_cast<char>(PinyinFinal::Letter_A) + (c - 'a'));
    }
    if (c >= 'A' && c <= 'Z') {
        return static_cast<PinyinFinal>(
            static_cast<char>(PinyinFinal::Letter_A) + (c - 'A'));
    }
    return PinyinFinal::Invalid;
}

} // namespace libime
