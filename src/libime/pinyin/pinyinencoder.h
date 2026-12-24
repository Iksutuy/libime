/*
 * SPDX-FileCopyrightText: 2017-2017 CSSlayer <wengxt@gmail.com>
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef _FCITX_LIBIME_PINYIN_PINYINENCODER_H_
#define _FCITX_LIBIME_PINYIN_PINYINENCODER_H_

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <fcitx-utils/flags.h>
#include <fcitx-utils/log.h>
#include <fcitx-utils/macros.h>
#include <libime/core/segmentgraph.h>
#include <libime/pinyin/libimepinyin_export.h>

namespace libime {

class ShuangpinProfile;
class PinyinCorrectionProfile;

enum class PinyinFuzzyFlag {
    None = 0,
    CommonTypo = 1 << 0,
    NG_GN [[deprecated]] = CommonTypo,
    V_U = 1 << 1,
    AN_ANG = 1 << 2,   // 0
    EN_ENG = 1 << 3,   // 1
    IAN_IANG = 1 << 4, // 2
    IN_ING = 1 << 5,   // 3
    U_OU = 1 << 6,     // 4
    UAN_UANG = 1 << 7, // 5
    C_CH = 1 << 8,     // 0
    F_H = 1 << 9,      // 1
    L_N = 1 << 10,     // 2
    S_SH = 1 << 11,    // 3
    Z_ZH = 1 << 12,    // 4
    VE_UE = 1 << 13,
    Inner = 1 << 14,
    InnerShort = 1 << 15,
    PartialFinal = 1 << 16,
    /**
     * Enable matching partial shuangpin
     *
     * @since 1.0.11
     */
    PartialSp = 1 << 17,
    /**
     * Enable typo that may cause ambiguity.
     *
     * @since 1.1.3
     */
    AdvancedTypo = 1 << 18,
    /**
     * Enable correction based on layout profile.
     *
     * @since 1.1.7
     */
    Correction = 1 << 19,
    /**
     * @since 1.1.11
     */
    L_R = 1 << 20,
    /**
     * Enable matching for lower case single pinyin as English letter.
     */
    Letter = 1 << 21,
    /**
     * Enable edit-level typo correction for otherwise invalid pinyin
     * syllables: deleting a repeated letter, inserting a missing letter,
     * swapping two adjacent letters or replacing a letter with a neighbor
     * key on a QWERTY keyboard.
     *
     * By default at most one such edit is applied per input path.
     * TypoCorrectionTwoEdit raises the per-path limit to two.
     */
    TypoCorrection = 1 << 22,
    /**
     * Internal markers that record which edit produced a corrected syllable.
     * They are set together with TypoCorrection; users only need to toggle
     * TypoCorrection.
     */
    TypoCorrectionDelete = 1 << 23,
    TypoCorrectionInsert = 1 << 24,
    TypoCorrectionSwap = 1 << 25,
    TypoCorrectionReplace = 1 << 26,
    TypoCorrectionSubstitute = 1 << 27,
    /**
     * Marker for a single edit that deletes one interior letter of an
     * otherwise invalid fragment (e.g. shabng -> shang). Enabled together
     * with TypoCorrection; users only need to toggle TypoCorrection.
     */
    TypoCorrectionDeleteLetter = 1 << 28,
    /**
     * Option bit allowing up to two edit-level corrections on one path.
     * It is not a typo marker and is not reported by isTypoCorrection().
     * Defaults to off.
     */
    TypoCorrectionTwoEdit = 1 << 29,
};

using PinyinFuzzyFlags = fcitx::Flags<PinyinFuzzyFlag>;

/**
 * The edit type of an edit-level typo correction.
 */
enum class PinyinTypoCorrectionType {
    None,
    RepeatDelete,
    MissingInsert,
    AdjacentSwap,
    NeighborReplace,
    Substitute,
    DeleteLetter,
};

LIBIMEPINYIN_EXPORT fcitx::LogMessageBuilder &
operator<<(fcitx::LogMessageBuilder &log, PinyinFuzzyFlags fuzzy);

LIBIMEPINYIN_EXPORT fcitx::LogMessageBuilder &
operator<<(fcitx::LogMessageBuilder &log, PinyinTypoCorrectionType type);

/**
 * Return true if any typo correction marker is set.
 */
LIBIMEPINYIN_EXPORT bool isTypoCorrection(PinyinFuzzyFlags flags);

/**
 * Return the edit type recorded in the flags.
 */
LIBIMEPINYIN_EXPORT PinyinTypoCorrectionType
typoCorrectionType(PinyinFuzzyFlags flags);

/**
 * Return the flags that mark a typo correction of the given edit type.
 */
LIBIMEPINYIN_EXPORT PinyinFuzzyFlags
typoCorrectionFlags(PinyinTypoCorrectionType type);

/**
 * Return the fuzzyCost multiplier for the given edit type.
 */
LIBIMEPINYIN_EXPORT int
typoCorrectionCostFactor(PinyinTypoCorrectionType type);

/**
 * Return flags that only accept plain pinyin, without typo/ambiguity-prone
 * correction bits. Used to decide whether a syllable is already valid.
 */
inline PinyinFuzzyFlags pinyinStrictTypoBaseFlags(PinyinFuzzyFlags flags) {
    return flags.unset(PinyinFuzzyFlag::TypoCorrection)
        .unset(PinyinFuzzyFlag::TypoCorrectionDelete)
        .unset(PinyinFuzzyFlag::TypoCorrectionInsert)
        .unset(PinyinFuzzyFlag::TypoCorrectionSwap)
        .unset(PinyinFuzzyFlag::TypoCorrectionReplace)
        .unset(PinyinFuzzyFlag::TypoCorrectionSubstitute)
        .unset(PinyinFuzzyFlag::TypoCorrectionDeleteLetter)
        .unset(PinyinFuzzyFlag::TypoCorrectionTwoEdit)
        .unset(PinyinFuzzyFlag::AdvancedTypo)
        .unset(PinyinFuzzyFlag::Correction)
        .unset(PinyinFuzzyFlag::CommonTypo)
        .unset(PinyinFuzzyFlag::PartialFinal);
}

enum class PinyinInitial : char {
    Invalid = 0,
    B = 'A',
    P,
    M,
    F,
    D,
    T,
    N,
    L,
    G,
    K,
    H,
    J,
    Q,
    X,
    ZH,
    CH,
    SH,
    R,
    Z,
    C,
    S,
    Y,
    W,
    Zero
};

inline bool operator<(PinyinInitial l, PinyinInitial r) {
    return static_cast<char>(l) < static_cast<char>(r);
}

inline bool operator<=(PinyinInitial l, PinyinInitial r) {
    return l < r || l == r;
}

inline bool operator>(PinyinInitial l, PinyinInitial r) { return !(l <= r); }

inline bool operator>=(PinyinInitial l, PinyinInitial r) { return !(l < r); }

LIBIMEPINYIN_EXPORT fcitx::LogMessageBuilder &
operator<<(fcitx::LogMessageBuilder &log, PinyinInitial initial);

enum class PinyinFinal : char {
    Invalid = 0,
    A = 'A',
    AI,
    AN,
    ANG,
    AO,
    E,
    EI,
    EN,
    ENG,
    ER,
    O,
    ONG,
    OU,
    I,
    IA,
    IE,
    IAO,
    IU,
    IAN,
    IN,
    IANG,
    ING,
    IONG,
    U,
    UA,
    UO,
    UAI,
    UI,
    UAN,
    UN,
    UANG,
    V,
    VE,
    UE,
    NG,
    Zero,
    Letter_A,
    Letter_B,
    Letter_C,
    Letter_D,
    Letter_E,
    Letter_F,
    Letter_G,
    Letter_H,
    Letter_I,
    Letter_J,
    Letter_K,
    Letter_L,
    Letter_M,
    Letter_N,
    Letter_O,
    Letter_P,
    Letter_Q,
    Letter_R,
    Letter_S,
    Letter_T,
    Letter_U,
    Letter_V,
    Letter_W,
    Letter_X,
    Letter_Y,
    Letter_Z,
};

inline bool operator<(PinyinFinal l, PinyinFinal r) {
    return static_cast<char>(l) < static_cast<char>(r);
}

inline bool operator<=(PinyinFinal l, PinyinFinal r) { return l < r || l == r; }

inline bool operator>(PinyinFinal l, PinyinFinal r) { return !(l <= r); }

inline bool operator>=(PinyinFinal l, PinyinFinal r) { return !(l < r); }

LIBIMEPINYIN_EXPORT fcitx::LogMessageBuilder &
operator<<(fcitx::LogMessageBuilder &log, PinyinFinal final);

struct LIBIMEPINYIN_EXPORT PinyinSyllable {
public:
    PinyinSyllable(PinyinInitial initial, PinyinFinal final)
        : initial_(initial), final_(final) {}
    FCITX_INLINE_DEFINE_DEFAULT_DTOR_AND_COPY(PinyinSyllable)

    PinyinInitial initial() const { return initial_; }
    PinyinFinal final() const { return final_; }

    std::string toString() const;

    bool operator==(const PinyinSyllable &other) const {
        return initial_ == other.initial_ && final_ == other.final_;
    }

    bool operator!=(const PinyinSyllable &other) const {
        return !(*this == other);
    }
    bool operator<(const PinyinSyllable &other) const {
        return std::make_pair(initial_, final_) <
               std::make_pair(other.initial_, other.final_);
    }
    bool operator<=(const PinyinSyllable &other) const {
        return *this < other || *this == other;
    }
    bool operator>(const PinyinSyllable &other) const {
        return !(*this <= other);
    }
    bool operator>=(const PinyinSyllable &other) const {
        return !(*this < other);
    }

private:
    PinyinInitial initial_;
    PinyinFinal final_;
};

LIBIMEPINYIN_EXPORT fcitx::LogMessageBuilder &
operator<<(fcitx::LogMessageBuilder &log, PinyinSyllable syl);

template <typename FuzzyValue>
using FuzzyPinyinSyllables = std::vector<
    std::pair<PinyinInitial, std::vector<std::pair<PinyinFinal, FuzzyValue>>>>;

using MatchedPinyinSyllables = FuzzyPinyinSyllables<bool>;

using MatchedPinyinSyllablesWithFuzzyFlags =
    FuzzyPinyinSyllables<PinyinFuzzyFlags>;

class LIBIMEPINYIN_EXPORT PinyinEncoder {
public:
    static SegmentGraph parseUserPinyin(std::string pinyin,
                                        PinyinFuzzyFlags flags);
    static SegmentGraph parseUserPinyin(std::string pinyin,
                                        const PinyinCorrectionProfile *profile,
                                        PinyinFuzzyFlags flags);

    static SegmentGraph parseUserShuangpin(std::string pinyin,
                                           const ShuangpinProfile &sp,
                                           PinyinFuzzyFlags flags);

    /**
     * @brief Encode a quote separated pinyin string.
     *
     * @param pinyin pinyin string, like ni'hao
     * @return encoded pinyin.
     */
    static std::vector<char> encodeFullPinyin(std::string_view pinyin);
    /**
     * @brief Encode a quote separated pinyin string.
     *
     * @param pinyin pinyin string, like ni'hao
     * @param flags fuzzy flags that is acceptable
     * @return encoded pinyin.
     *
     * @since 1.0.17
     */
    static std::vector<char> encodeFullPinyinWithFlags(std::string_view pinyin,
                                                       PinyinFuzzyFlags flags);
    static std::vector<char> encodeOneUserPinyin(std::string pinyin);

    static std::string shuangpinToPinyin(std::string_view pinyin,
                                         const ShuangpinProfile &sp);

    static bool isValidUserPinyin(const char *data, size_t size);

    static bool isValidUserPinyin(const std::vector<char> &v) {
        return isValidUserPinyin(v.data(), v.size());
    }

    static std::string decodeFullPinyin(const std::vector<char> &v) {
        return decodeFullPinyin(v.data(), v.size());
    }
    static std::string decodeFullPinyin(std::string_view s) {
        return decodeFullPinyin(s.data(), s.size());
    }
    static std::string decodeFullPinyin(const char *data, size_t size);

    static const std::string &initialToString(PinyinInitial initial);
    static PinyinInitial stringToInitial(const std::string &str);
    static bool isValidInitial(char c) {
        return c >= firstInitial && c <= lastInitial;
    }

    static const std::string &finalToString(PinyinFinal final);
    static PinyinFinal stringToFinal(const std::string &str);
    static bool isValidFinal(char c) {
        return c >= firstFinal && c <= lastFinal;
    }

    static bool isValidInitialFinal(PinyinInitial initial, PinyinFinal final);

    /**
     * Check if the final is a letter.
     * @since 1.1.14
     */
    static bool isFinalLetter(PinyinFinal final);

    static PinyinFinal letterToFinal(char c);

    // This will use "ü" when possible.
    static std::string initialFinalToPinyinString(PinyinInitial initial,
                                                  PinyinFinal final);

    static MatchedPinyinSyllables stringToSyllables(std::string_view pinyin,
                                                    PinyinFuzzyFlags flags);

    static MatchedPinyinSyllablesWithFuzzyFlags
    stringToSyllablesWithFuzzyFlags(std::string_view pinyin,
                                    const PinyinCorrectionProfile *profile,
                                    PinyinFuzzyFlags flags);

    static MatchedPinyinSyllables
    shuangpinToSyllables(std::string_view pinyin, const ShuangpinProfile &sp,
                         PinyinFuzzyFlags flags);
    static MatchedPinyinSyllablesWithFuzzyFlags
    shuangpinToSyllablesWithFuzzyFlags(std::string_view pinyin,
                                       const ShuangpinProfile &sp,
                                       PinyinFuzzyFlags flags);

    static constexpr char firstInitial = static_cast<char>(PinyinInitial::B);
    static constexpr char lastInitial = static_cast<char>(PinyinInitial::Zero);
    static constexpr char firstFinal = static_cast<char>(PinyinFinal::A);
    static constexpr char lastFinal = static_cast<char>(PinyinFinal::Zero);
    static constexpr char firstLetter =
        static_cast<char>(PinyinFinal::Letter_A);
    static constexpr char lastLetter = static_cast<char>(PinyinFinal::Letter_Z);
};
} // namespace libime

#endif // _FCITX_LIBIME_PINYIN_PINYINENCODER_H_
