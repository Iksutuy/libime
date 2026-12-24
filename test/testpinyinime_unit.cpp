/*
 * SPDX-FileCopyrightText: 2017-2017 CSSlayer <wengxt@gmail.com>
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include <algorithm>
#include <cstddef>
#include <iostream>
#include <iterator>
#include <memory>
#include <sstream>
#include <string>
#include <fcitx-utils/log.h>
#include "libime/core/historybigram.h"
#include "libime/core/lattice.h"
#include "libime/core/userlanguagemodel.h"
#include "libime/pinyin/pinyincontext.h"
#include "libime/pinyin/pinyincorrectionprofile.h"
#include "libime/pinyin/pinyindictionary.h"
#include "libime/pinyin/pinyinencoder.h"
#include "libime/pinyin/pinyinime.h"
#include "libime/pinyin/shuangpinprofile.h"
#include "testdir.h"

using namespace libime;

namespace {

size_t candidateIndex(PinyinContext &c, const std::string &candidate) {
    auto iter =
        std::ranges::find(c.candidates(), candidate, &SentenceResult::toString);
    FCITX_ASSERT(iter != c.candidates().end());
    return std::distance(c.candidates().begin(), iter);
}

void selectCandidate(PinyinContext &c, const std::string &candidate) {
    c.select(candidateIndex(c, candidate));
}

void testPinyin(PinyinIME &ime) {
    PinyinContext c(&ime);

    c.type("nihaozhongguo");
    FCITX_ASSERT(c.candidates().size() == c.candidateSet().size());
    FCITX_ASSERT(c.candidateSet().count("你好中国"));
    c.setCursor(5);
    FCITX_ASSERT(c.candidates().size() == c.candidateSet().size());
    FCITX_ASSERT(c.candidatesToCursor().size() ==
                 c.candidatesToCursorSet().size());
    FCITX_ASSERT(c.candidates().size() != c.candidatesToCursor().size())
        << c.candidatesToCursorSet();
    FCITX_ASSERT(!c.candidatesToCursorSet().count("你好中国"));
    FCITX_ASSERT(c.candidatesToCursorSet().count("你好"));
    c.setCursor(0);
    auto iter = std::ranges::find(c.candidates(), "你好中国",
                                  &SentenceResult::toString);
    FCITX_ASSERT(iter != c.candidates().end());
    FCITX_ASSERT(!ime.dict()->lookupWord(PinyinDictionary::UserDict,
                                         "ni'hao'zhong'guo", "你好中国"));
    c.select(std::distance(c.candidates().begin(), iter));
    c.learn();
    FCITX_ASSERT(ime.model()->history().containsBigram("你", "好"));
    FCITX_ASSERT(ime.model()->history().containsBigram("好", "中国"));
}

void testShuangpin(PinyinIME &ime) {
    PinyinContext c(&ime);

    c.setUseShuangpin(true);

    c.type("bkqilb");
    FCITX_ASSERT(c.candidates().size() == c.candidateSet().size());
    FCITX_ASSERT(c.candidateSet().count("冰淇淋"));
    c.clear();

    c.type("bkqiln");
    FCITX_ASSERT(c.candidates().size() == c.candidateSet().size());
    FCITX_ASSERT(!c.candidateSet().contains("冰淇淋"));
    c.clear();

    ime.setCorrectionProfile(std::make_shared<PinyinCorrectionProfile>(
        BuiltinPinyinCorrectionProfile::Qwerty));
    ime.setShuangpinProfile(std::make_shared<libime::ShuangpinProfile>(
        ShuangpinBuiltinProfile::Xiaohe, ime.correctionProfile().get()));
    ime.setFuzzyFlags({PinyinFuzzyFlag::Inner, PinyinFuzzyFlag::Correction});

    c.type("bkqiln");
    FCITX_ASSERT(c.candidates().size() == c.candidateSet().size());
    FCITX_ASSERT(c.candidateSet().contains("冰淇淋"));
    c.clear();
}

void testHistory(PinyinIME &ime) {
    PinyinContext c(&ime);
    c.type("kuai");
    FCITX_ASSERT(c.candidateSet().contains("会"));
    auto kuaiIndex = candidateIndex(c, "会");
    c.clear();
    c.type("hui");
    FCITX_ASSERT(c.candidateSet().contains("会"));
    selectCandidate(c, "会");
    FCITX_ASSERT(c.selected());
    c.learn();
    c.clear();
    c.type("kuai");
    auto kuaiIndexNew = candidateIndex(c, "会");
    FCITX_ASSERT(kuaiIndexNew == kuaiIndex);
}

void testTypoFlagSanitization(PinyinIME &ime) {
    using F = PinyinFuzzyFlag;
    const PinyinFuzzyFlags typoMarkers{
        F::TypoCorrectionDelete, F::TypoCorrectionInsert,
        F::TypoCorrectionSwap, F::TypoCorrectionReplace,
        F::TypoCorrectionSubstitute, F::TypoCorrectionDeleteLetter};

    // TwoEdit stays as an option while TypoCorrection is enabled.
    ime.setFuzzyFlags(PinyinFuzzyFlags{F::TypoCorrection,
                                       F::TypoCorrectionTwoEdit});
    FCITX_ASSERT(ime.fuzzyFlags().test(F::TypoCorrection));
    FCITX_ASSERT(ime.fuzzyFlags().test(F::TypoCorrectionTwoEdit));

    // Disabling TypoCorrection must clear every marker and TwoEdit.
    std::ostringstream logBuffer;
    fcitx::Log::setLogStream(logBuffer);
    ime.setFuzzyFlags(PinyinFuzzyFlags{
        F::TypoCorrectionTwoEdit, F::TypoCorrectionDelete,
        F::TypoCorrectionInsert, F::TypoCorrectionSwap,
        F::TypoCorrectionReplace, F::TypoCorrectionSubstitute,
        F::TypoCorrectionDeleteLetter});
    fcitx::Log::setLogStream(std::cerr);
    FCITX_ASSERT(!ime.fuzzyFlags().test(F::TypoCorrection));
    FCITX_ASSERT(!ime.fuzzyFlags().test(F::TypoCorrectionTwoEdit));
    FCITX_ASSERT(!ime.fuzzyFlags().testAny(typoMarkers));
    FCITX_ASSERT(logBuffer.str().find("Pinyin typo correction disabled") !=
                 std::string::npos)
        << logBuffer.str();
    FCITX_ASSERT(logBuffer.str().find("twoEdit=disabled") !=
                 std::string::npos)
        << logBuffer.str();

    // Enabling TypoCorrection with TwoEdit is logged as such.
    std::ostringstream enabledLog;
    fcitx::Log::setLogStream(enabledLog);
    ime.setFuzzyFlags(PinyinFuzzyFlags{F::TypoCorrection,
                                       F::TypoCorrectionTwoEdit});
    fcitx::Log::setLogStream(std::cerr);
    FCITX_ASSERT(ime.fuzzyFlags().test(F::TypoCorrection));
    FCITX_ASSERT(ime.fuzzyFlags().test(F::TypoCorrectionTwoEdit));
    FCITX_ASSERT(enabledLog.str().find("twoEdit=enabled") !=
                 std::string::npos)
        << enabledLog.str();
}

} // namespace

int main() {
    fcitx::Log::setLogRule("libime=5");
    libime::PinyinIME ime(
        std::make_unique<PinyinDictionary>(),
        std::make_unique<UserLanguageModel>(LIBIME_BINARY_DIR "/data/sc.lm"));
    ime.setNBest(2);
    ime.dict()->load(PinyinDictionary::SystemDict,
                     LIBIME_BINARY_DIR "/data/sc.dict",
                     PinyinDictFormat::Binary);
    PinyinFuzzyFlags flags = PinyinFuzzyFlag::Inner;
    ime.setFuzzyFlags(flags);
    ime.setScoreFilter(1.0F);
    ime.setShuangpinProfile(
        std::make_shared<ShuangpinProfile>(ShuangpinBuiltinProfile::Xiaohe));

    testPinyin(ime);
    testShuangpin(ime);
    testHistory(ime);
    testTypoFlagSanitization(ime);

    return 0;
}
