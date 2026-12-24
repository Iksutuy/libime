/*
 * SPDX-FileCopyrightText: 2017-2017 CSSlayer <wengxt@gmail.com>
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef _FCITX_LIBIME_PINYIN_CONSTANTS_H_
#define _FCITX_LIBIME_PINYIN_CONSTANTS_H_

namespace libime {
constexpr float PINYIN_DISTANCE_PENALTY_FACTOR = 1.8;
constexpr int PINYIN_ADVACNED_TYPO_FUZZY_FACTOR = 5;
constexpr int PINYIN_CORRECTION_FUZZY_FACTOR = 10;
// Multiplier of fuzzyCost for one edit-level typo correction.
constexpr int PINYIN_TYPO_CORRECTION_COST_FACTOR = 5;
// Non-neighbor single letter substitution is less certain, so it costs more.
constexpr int PINYIN_TYPO_SUBSTITUTE_COST_FACTOR = 8;
// Extra cost factor added for the second edit on one path.
constexpr int PINYIN_TYPO_SECOND_EDIT_EXTRA_COST_FACTOR = 2;
} // namespace libime

#endif // _FCITX_LIBIME_PINYIN_CONSTANTS_H_
