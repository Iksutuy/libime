/*
 * SPDX-FileCopyrightText: 2017-2017 CSSlayer <wengxt@gmail.com>
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef _FCITX_LIBIME_PINYIN_PINYINDECODER_P_H_
#define _FCITX_LIBIME_PINYIN_PINYINDECODER_P_H_

#include <cstddef>
#include <string>
#include <string_view>
#include <libime/core/historybigram.h>
#include <libime/core/languagemodel.h>
#include <libime/core/lattice.h>
#include <libime/pinyin/pinyinencoder.h>

namespace libime {

class PinyinLatticeNodePrivate : public LatticeNodeData {
public:
    PinyinLatticeNodePrivate(
        std::string_view encodedPinyin, bool isCorrection,
        PinyinTypoCorrectionType typoType = PinyinTypoCorrectionType::None,
        size_t typoCount = 0, size_t typoCostFactor = 0,
        PinyinTypoCorrectionType typoSecondType =
            PinyinTypoCorrectionType::None)
        : encodedPinyin_(encodedPinyin), isCorrection_(isCorrection),
          typoType_(typoType),
          typoCount_(typoCount == 0 && typoType != PinyinTypoCorrectionType::None
                         ? 1
                         : typoCount),
          typoCostFactor_(
              typoCostFactor == 0 &&
                      typoType != PinyinTypoCorrectionType::None
                  ? static_cast<size_t>(typoCorrectionCostFactor(typoType))
                  : typoCostFactor),
          typoSecondType_(typoSecondType) {}

    std::string encodedPinyin_;
    bool isCorrection_ = false;
    PinyinTypoCorrectionType typoType_ = PinyinTypoCorrectionType::None;
    size_t typoCount_ = 0;
    size_t typoCostFactor_ = 0;
    PinyinTypoCorrectionType typoSecondType_ =
        PinyinTypoCorrectionType::None;
};

class PinyinWordNode : public WordNode {
public:
    PinyinWordNode(const HistoryBigram::WordWithCodeView &word, WordIndex idx)
        : WordNode(word.first, idx), encodedPinyin_(word.second) {}
    const std::string &encodedPinyin() const { return encodedPinyin_; }

private:
    std::string encodedPinyin_;
};

} // namespace libime

#endif // _FCITX_LIBIME_PINYIN_PINYINDECODER_P_H_
