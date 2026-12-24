/*
 * SPDX-FileCopyrightText: 2017-2017 CSSlayer <wengxt@gmail.com>
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <iostream>
#include <memory>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>
#include <fcitx-utils/log.h>
#include "libime/core/historybigram.h"
#include "libime/core/lattice.h"
#include "libime/core/userlanguagemodel.h"
#include "libime/pinyin/constants.h"
#include "libime/pinyin/pinyincontext.h"
#include "libime/pinyin/pinyindecoder.h"
#include "libime/pinyin/pinyindictionary.h"
#include "libime/pinyin/pinyinencoder.h"
#include "libime/pinyin/pinyinime.h"
#include "testdir.h"

using namespace libime;

namespace {

void checkCandidateSet(const PinyinContext &context) {
    std::unordered_set<std::string> candidates;
    for (const auto &candidate : context.candidates()) {
        candidates.insert(candidate.toString());
    }

    FCITX_ASSERT(candidates == context.candidateSet());
}

void checkCandidatesToCursorSet(const PinyinContext &context) {
    std::unordered_set<std::string> candidates;
    for (const auto &candidate : context.candidatesToCursor()) {
        candidates.insert(candidate.toString());
    }

    FCITX_ASSERT(candidates == context.candidatesToCursorSet());
}


bool hasTypoCorrection(const SentenceResult &candidate) {
    return std::ranges::any_of(
        candidate.sentence(), [](const LatticeNode *node) {
            return node->as<PinyinLatticeNode>().typoCorrectionType() !=
                   PinyinTypoCorrectionType::None;
        });
}

bool hasTypoCorrectionType(const SentenceResult &candidate,
                           PinyinTypoCorrectionType type) {
    return std::ranges::any_of(
        candidate.sentence(), [type](const LatticeNode *node) {
            const auto &pinyinNode = node->as<PinyinLatticeNode>();
            return pinyinNode.typoCorrectionType() == type ||
                   pinyinNode.typoCorrectionSecondType() == type;
        });
}

size_t typoCorrectionNodeCount(const SentenceResult &candidate) {
    return static_cast<size_t>(std::ranges::count_if(
        candidate.sentence(), [](const LatticeNode *node) {
            return node->as<PinyinLatticeNode>().typoCorrectionType() !=
                   PinyinTypoCorrectionType::None;
        }));
}

size_t typoCorrectionEditCount(const SentenceResult &candidate) {
    size_t count = 0;
    for (const auto *node : candidate.sentence()) {
        count += node->as<PinyinLatticeNode>().typoCorrectionCount();
    }
    return count;
}

std::vector<std::pair<std::string, float>>
snapshotCandidates(PinyinContext &context) {
    std::vector<std::pair<std::string, float>> result;
    for (const auto &candidate : context.candidatesToCursor()) {
        result.emplace_back(candidate.toString(), candidate.score());
    }
    return result;
}

// Candidate order past the head can depend on tie-breaking between equal
// scores, so compare the head exactly and the rest as a multiset.
void assertSameCandidates(
    const std::vector<std::pair<std::string, float>> &lhs,
    const std::vector<std::pair<std::string, float>> &rhs) {
    FCITX_ASSERT(lhs.size() == rhs.size()) << lhs.size() << " vs " << rhs.size();
    const size_t head = std::min<size_t>(10, lhs.size());
    for (size_t i = 0; i < head; ++i) {
        FCITX_ASSERT(lhs[i].first == rhs[i].first) << "index " << i;
        FCITX_ASSERT(lhs[i].second == rhs[i].second) << "index " << i;
    }
    auto sortedLhs = lhs;
    auto sortedRhs = rhs;
    const auto cmp = [](const auto &a, const auto &b) {
        return a.first != b.first ? a.first < b.first : a.second < b.second;
    };
    std::sort(sortedLhs.begin(), sortedLhs.end(), cmp);
    std::sort(sortedRhs.begin(), sortedRhs.end(), cmp);
    for (size_t i = 0; i < sortedLhs.size(); ++i) {
        FCITX_ASSERT(sortedLhs[i].first == sortedRhs[i].first) << i;
        FCITX_ASSERT(sortedLhs[i].second == sortedRhs[i].second) << i;
    }
}

size_t candidateIndexToCursor(PinyinContext &context, std::string_view text) {
    const auto &candidates = context.candidatesToCursor();
    for (size_t i = 0; i < candidates.size(); ++i) {
        if (candidates[i].toString() == text) {
            return i;
        }
    }
    FCITX_ASSERT(false) << "missing candidate " << text;
    return 0;
}

std::pair<size_t, float>
findSnapshot(const std::vector<std::pair<std::string, float>> &snapshot,
             std::string_view text) {
    for (size_t i = 0; i < snapshot.size(); ++i) {
        if (snapshot[i].first == text) {
            return {i, snapshot[i].second};
        }
    }
    FCITX_ASSERT(false) << "missing snapshot candidate " << text;
    return {0, 0.0F};
}

void selectAndLearn(PinyinIME *ime, const std::string &input,
                    const std::string &word) {
    PinyinContext context(ime);
    context.type(input);
    const auto index = candidateIndexToCursor(context, word);
    context.selectCandidatesToCursor(index);
    FCITX_ASSERT(context.selected()) << input << " " << word;
    context.learn();
}

void testPinyinMemory() {
    PinyinFuzzyFlags baseFlags{
        PinyinFuzzyFlag::CommonTypo, PinyinFuzzyFlag::AdvancedTypo,
        PinyinFuzzyFlag::Letter,    PinyinFuzzyFlag::Inner,
        PinyinFuzzyFlag::InnerShort, PinyinFuzzyFlag::PartialFinal,
        PinyinFuzzyFlag::VE_UE,     PinyinFuzzyFlag::TypoCorrection,
        PinyinFuzzyFlag::Correction};

    auto makeIme = [&]() {
        auto ime = std::make_unique<PinyinIME>(
            std::make_unique<PinyinDictionary>(),
            std::make_unique<UserLanguageModel>(LIBIME_BINARY_DIR
                                                "/data/sc.lm"));
        ime->dict()->load(PinyinDictionary::SystemDict,
                          LIBIME_BINARY_DIR "/data/sc.dict",
                          PinyinDictFormat::Binary);
        ime->setFuzzyFlags(baseFlags);
        ime->setCorrectionProfile(std::make_shared<PinyinCorrectionProfile>(
            BuiltinPinyinCorrectionProfile::Qwerty));
        ime->setNBest(2);
        ime->setWordCandidateLimit(15);
        ime->setPartialLongWordLimit(4);
        ime->setScoreFilter(1.0F);
        return ime;
    };

    // Both memories default to disabled.
    auto disabled = makeIme();
    FCITX_ASSERT(!disabled->selectionMemory().enabled());
    FCITX_ASSERT(!disabled->typoAliasMemory().enabled());

    // Default disabled: even populated memory must neither record from learn()
    // nor boost existing candidates.
    disabled->selectionMemory().record("开法", "kai'fa");
    disabled->selectionMemory().record("开法", "kai'fa");
    disabled->typoAliasMemory().record("aishangnni", "爱上你", "ai'shang'ni");
    disabled->typoAliasMemory().record("aishangnni", "爱上你", "ai'shang'ni");
    {
        auto baseline = makeIme();
        PinyinContext baseCtx(baseline.get());
        baseCtx.type("kaifa");
        const auto baseKaifa = snapshotCandidates(baseCtx);
        PinyinContext disabledCtx(disabled.get());
        disabledCtx.type("kaifa");
        const auto disabledKaifa = snapshotCandidates(disabledCtx);
        FCITX_ASSERT(disabledKaifa.size() == baseKaifa.size());
        assertSameCandidates(disabledKaifa, baseKaifa);
        PinyinContext baseAliasCtx(baseline.get());
        baseAliasCtx.type("aishangnni");
        const auto baseAlias = snapshotCandidates(baseAliasCtx);
        PinyinContext disabledAliasCtx(disabled.get());
        disabledAliasCtx.type("aishangnni");
        const auto disabledAlias = snapshotCandidates(disabledAliasCtx);
        FCITX_ASSERT(disabledAlias.size() == baseAlias.size());
        assertSameCandidates(disabledAlias, baseAlias);
    }
    {
        auto fresh = makeIme();
        selectAndLearn(fresh.get(), "kaifa", "开法");
        selectAndLearn(fresh.get(), "kaifa", "开法");
        selectAndLearn(fresh.get(), "aishangnni", "爱上你");
        selectAndLearn(fresh.get(), "aishangnni", "爱上你");
        FCITX_ASSERT(fresh->selectionMemory().empty());
        FCITX_ASSERT(fresh->typoAliasMemory().empty());
    }

    // Selection memory: direct count threshold, rank boost inside the word
    // tier, no candidate added/removed, and sentence/Top-1 stay consistent.
    {
        auto direct = makeIme();
        direct->selectionMemory().setEnabled(true);
        PinyinContext baseCtx(direct.get());
        baseCtx.type("kaifa");
        const auto baseline = snapshotCandidates(baseCtx);
        const auto baseEntry = findSnapshot(baseline, "开法");
        FCITX_ASSERT(baseEntry.first == 2) << baseEntry.first;

        direct->selectionMemory().record("开法", "kai'fa");
        {
            PinyinContext ctx(direct.get());
            ctx.type("kaifa");
            const auto once = snapshotCandidates(ctx);
            const auto entry = findSnapshot(once, "开法");
            FCITX_ASSERT(entry.first == baseEntry.first) << entry.first;
            FCITX_ASSERT(std::fabs(entry.second - baseEntry.second) < 1e-4F)
                << entry.second;
        }
        direct->selectionMemory().record("开法", "kai'fa");
        const auto *entry = direct->selectionMemory().find("开法", "kai'fa");
        FCITX_ASSERT(entry);
        FCITX_ASSERT(entry->count == 2) << entry->count;
        {
            PinyinContext ctx(direct.get());
            ctx.type("kaifa");
            const auto boosted = snapshotCandidates(ctx);
            std::unordered_set<std::string> before, after;
            for (const auto &[name, score] : baseline) {
                (void)score;
                before.insert(name);
            }
            for (const auto &[name, score] : boosted) {
                (void)score;
                after.insert(name);
            }
            FCITX_ASSERT(before == after);
            const auto boostedEntry = findSnapshot(boosted, "开法");
            FCITX_ASSERT(boostedEntry.first == baseEntry.first - 1)
                << boostedEntry.first;
            FCITX_ASSERT(std::fabs(boostedEntry.second -
                                   (baseEntry.second + 0.5F)) < 1e-3F)
                << boostedEntry.second;
            FCITX_ASSERT(ctx.sentence() ==
                         ctx.candidatesToCursor().front().toString());
        }
    }

    // Selection memory can move a boosted n-best sentence to Top-1 and keeps
    // sentence()/candidatesToCursor() Top-1 in sync.
    {
        auto direct = makeIme();
        direct->selectionMemory().setEnabled(true);
        PinyinContext baseCtx(direct.get());
        baseCtx.type("aishangnni");
        const auto baseline = snapshotCandidates(baseCtx);
        FCITX_ASSERT(baseline[0].first == "爱上你");
        FCITX_ASSERT(baseline[1].first == "爱上你你");
        for (int i = 0; i < 4; ++i) {
            direct->selectionMemory().record("爱上你你", "ai'shang'ni'ni");
        }
        PinyinContext ctx(direct.get());
        ctx.type("aishangnni");
        const auto boosted = snapshotCandidates(ctx);
        std::unordered_set<std::string> before, after;
        for (const auto &[name, score] : baseline) {
            (void)score;
            before.insert(name);
        }
        for (const auto &[name, score] : boosted) {
            (void)score;
            after.insert(name);
        }
        FCITX_ASSERT(before == after);
        FCITX_ASSERT(boosted[0].first == "爱上你你") << boosted[0].first;
        FCITX_ASSERT(std::fabs(boosted[0].second -
                               (baseline[1].second + 1.0F)) < 1e-3F)
            << boosted[0].second;
        FCITX_ASSERT(ctx.sentence() == "爱上你你");
        FCITX_ASSERT(ctx.candidatesToCursor().front().toString() == "爱上你你");
    }

    // Mid-cursor candidates get the same score boost, but must keep the
    // original insertion order: a boosted word must not jump over a complete
    // sentence/tier, and sentence()/candidatesToCursor()/selection must agree.
    {
        auto direct = makeIme();
        direct->selectionMemory().setEnabled(true);
        PinyinContext baseCtx(direct.get());
        baseCtx.type("kaifa");
        baseCtx.setCursor(2);
        const auto baseline = snapshotCandidates(baseCtx);
        const auto baseEntry = findSnapshot(baseline, "咖");
        auto fullCtx = PinyinContext(direct.get());
        fullCtx.type("kaifa");
        const auto fullSentence = fullCtx.sentence();
        direct->selectionMemory().record("咖", "ka");
        direct->selectionMemory().record("咖", "ka");
        PinyinContext ctx(direct.get());
        ctx.type("kaifa");
        ctx.setCursor(2);
        const auto boosted = snapshotCandidates(ctx);
        FCITX_ASSERT(boosted.size() == baseline.size());
        std::unordered_set<std::string> baseNames, boostedNames;
        for (const auto &[name, score] : baseline) {
            (void)score;
            baseNames.insert(name);
        }
        for (const auto &[name, score] : boosted) {
            (void)score;
            boostedNames.insert(name);
        }
        FCITX_ASSERT(baseNames == boostedNames);
        FCITX_ASSERT(boosted.front().first == baseline.front().first);
        FCITX_ASSERT(boosted.front().second == baseline.front().second);
        const auto boostedEntry = findSnapshot(boosted, "咖");
        FCITX_ASSERT(boostedEntry.first <= baseEntry.first) << boostedEntry.first;
        FCITX_ASSERT(std::fabs(boostedEntry.second -
                               (baseEntry.second + 0.5F)) < 1e-3F)
            << boostedEntry.second;
        FCITX_ASSERT(ctx.sentence() == fullSentence);
        const auto prefix = ctx.candidatesToCursor().front().toString();
        FCITX_ASSERT(prefix == baseline.front().first);
        ctx.selectCandidatesToCursor(0);
        FCITX_ASSERT(!ctx.selected());
        FCITX_ASSERT(ctx.selectedSentence() == prefix);
        FCITX_ASSERT(ctx.sentence().starts_with(prefix));
    }

    // A real mid-cursor case where a later word has a higher score than the
    // best-to-cursor sentence. Memory boost must not reorder across tiers and
    // selecting the top prefix must commit that exact prefix.
    {
        auto direct = makeIme();
        direct->selectionMemory().setEnabled(true);
        PinyinContext fullCtx(direct.get());
        fullCtx.type("zuozuoye");
        const auto fullSentence = fullCtx.sentence();
        PinyinContext baseCtx(direct.get());
        baseCtx.type("zuozuoye");
        baseCtx.setCursor(4);
        const auto baseline = snapshotCandidates(baseCtx);
        FCITX_ASSERT(baseline.front().first == "做足") << baseline.front().first;
        const auto baseZuo = findSnapshot(baseline, "做");
        FCITX_ASSERT(baseZuo.first > 0);
        FCITX_ASSERT(baseZuo.second > baseline.front().second);
        FCITX_ASSERT(baseCtx.sentence() == fullSentence);
        direct->selectionMemory().record("做", "zuo");
        direct->selectionMemory().record("做", "zuo");
        PinyinContext ctx(direct.get());
        ctx.type("zuozuoye");
        ctx.setCursor(4);
        const auto boosted = snapshotCandidates(ctx);
        FCITX_ASSERT(boosted.size() == baseline.size());
        std::unordered_set<std::string> baseNames, boostedNames;
        for (const auto &[name, score] : baseline) {
            (void)score;
            baseNames.insert(name);
        }
        for (const auto &[name, score] : boosted) {
            (void)score;
            boostedNames.insert(name);
        }
        FCITX_ASSERT(baseNames == boostedNames);
        FCITX_ASSERT(boosted.front().first == "做足") << boosted.front().first;
        FCITX_ASSERT(boosted.front().second == baseline.front().second);
        const auto boostedZuo = findSnapshot(boosted, "做");
        FCITX_ASSERT(boostedZuo.first >= 1);
        FCITX_ASSERT(boostedZuo.first <= baseZuo.first);
        FCITX_ASSERT(std::fabs(boostedZuo.second -
                               (baseZuo.second + 0.5F)) < 1e-3F)
            << boostedZuo.second;
        // A single-layer sort would have promoted 做 above 做足 here.
        FCITX_ASSERT(boostedZuo.second > boosted.front().second);
        FCITX_ASSERT(ctx.sentence() == fullSentence);
        const auto prefix = ctx.candidatesToCursor().front().toString();
        FCITX_ASSERT(prefix == "做足") << prefix;
        ctx.selectCandidatesToCursor(0);
        FCITX_ASSERT(!ctx.selected());
        FCITX_ASSERT(ctx.selectedSentence() == prefix);
        FCITX_ASSERT(ctx.sentence().starts_with(prefix));
        ctx.select(0);
        FCITX_ASSERT(ctx.selected());
        FCITX_ASSERT(ctx.sentence() == ctx.selectedSentence());
        FCITX_ASSERT(ctx.sentence().starts_with(prefix));
    }

    // Hot-disabling memory after update() must keep the cursor path consistent
    // with candidates_: single-word candidates already boosted in update()
    // retain that score instead of being stripped.
    {
        auto ime = makeIme();
        ime->selectionMemory().setEnabled(true);
        ime->selectionMemory().record("咖", "ka");
        ime->selectionMemory().record("咖", "ka");
        PinyinContext ctx(ime.get());
        ctx.type("kaifa");
        ctx.setCursor(2);
        const auto enabledSnap = snapshotCandidates(ctx);
        const auto enabledEntry = findSnapshot(enabledSnap, "咖");
        float fullKaScore = 0.0F;
        bool foundFullKa = false;
        for (size_t i = 0; i < ctx.candidates().size(); ++i) {
            if (ctx.candidates()[i].toString() == "咖" &&
                ctx.candidateFullPinyin(i) == "ka") {
                fullKaScore = ctx.candidates()[i].score();
                foundFullKa = true;
                break;
            }
        }
        FCITX_ASSERT(foundFullKa);
        FCITX_ASSERT(std::fabs(enabledEntry.second - fullKaScore) < 1e-4F)
            << enabledEntry.second << " vs " << fullKaScore;

        ime->selectionMemory().setEnabled(false);
        ctx.setCursor(1);
        ctx.setCursor(2);
        const auto disabledSnap = snapshotCandidates(ctx);
        const auto disabledEntry = findSnapshot(disabledSnap, "咖");
        FCITX_ASSERT(std::fabs(disabledEntry.second - fullKaScore) < 1e-4F)
            << disabledEntry.second << " vs " << fullKaScore;
    }

    // learnMemory() records memory without touching history/UserDict; learn()
    // still learns history.
    {
        auto ime = makeIme();
        ime->selectionMemory().setEnabled(true);
        ime->typoAliasMemory().setEnabled(true);
        FCITX_ASSERT(ime->model()->history().isUnknown("开法"));
        PinyinContext ctx(ime.get());
        ctx.type("kaifa");
        const auto index = candidateIndexToCursor(ctx, "开法");
        ctx.selectCandidatesToCursor(index);
        FCITX_ASSERT(ctx.selected());
        ctx.learnMemory();
        FCITX_ASSERT(ime->model()->history().isUnknown("开法"));
        const auto *entry = ime->selectionMemory().find("开法", "kai'fa");
        FCITX_ASSERT(entry);
        FCITX_ASSERT(entry->count == 1) << entry->count;
        ctx.learn();
        FCITX_ASSERT(!ime->model()->history().isUnknown("开法"));
        entry = ime->selectionMemory().find("开法", "kai'fa");
        FCITX_ASSERT(entry);
        FCITX_ASSERT(entry->count == 2) << entry->count;
    }

    // completePinyin must validate the encoded syllables, not only even length.
    {
        auto ime = makeIme();
        ime->selectionMemory().setEnabled(true);
        {
            PinyinContext bad(ime.get());
            bad.type("kaifa");
            bad.selectCustom(2, "开", std::string_view("\x01\x02", 2));
            bad.select(0);
            FCITX_ASSERT(bad.selected());
            bad.learnMemory();
            FCITX_ASSERT(ime->selectionMemory().empty());
        }
        {
            const auto kai = PinyinEncoder::encodeFullPinyin("kai");
            PinyinContext good(ime.get());
            good.type("kaifa");
            good.selectCustom(3, "开",
                              std::string_view(kai.data(), kai.size()));
            good.select(0);
            FCITX_ASSERT(good.selected());
            good.learnMemory();
            FCITX_ASSERT(!ime->selectionMemory().empty());
        }
    }

    // wordCandidateLimit and dedup must still hold when memory boosts a word.
    {
        auto ime = makeIme();
        ime->setWordCandidateLimit(2);
        ime->selectionMemory().setEnabled(true);
        PinyinContext baseCtx(ime.get());
        baseCtx.type("kaifa");
        const auto baseline = snapshotCandidates(baseCtx);
        ime->selectionMemory().record("开法", "kai'fa");
        ime->selectionMemory().record("开法", "kai'fa");
        PinyinContext ctx(ime.get());
        ctx.type("kaifa");
        const auto boosted = snapshotCandidates(ctx);
        FCITX_ASSERT(boosted.size() == baseline.size());
        std::unordered_set<std::string> baseNames, boostedNames;
        for (const auto &[name, score] : baseline) {
            (void)score;
            baseNames.insert(name);
        }
        for (const auto &[name, score] : boosted) {
            (void)score;
            boostedNames.insert(name);
        }
        FCITX_ASSERT(baseNames == boostedNames);
        std::vector<std::string> baseSorted, boostedSorted;
        for (const auto &[name, score] : baseline) {
            (void)score;
            baseSorted.push_back(name);
        }
        for (const auto &[name, score] : boosted) {
            (void)score;
            boostedSorted.push_back(name);
        }
        std::sort(baseSorted.begin(), baseSorted.end());
        std::sort(boostedSorted.begin(), boostedSorted.end());
        FCITX_ASSERT(baseSorted == boostedSorted);
        std::unordered_set<std::string> dedupKeys;
        for (size_t i = 0; i < ctx.candidates().size(); ++i) {
            const auto key = ctx.candidates()[i].toString() + "\t" +
                             ctx.candidateFullPinyin(i);
            FCITX_ASSERT(dedupKeys.insert(key).second) << key;
        }
        const auto baseEntry = findSnapshot(baseline, "开法");
        const auto boostedEntry = findSnapshot(boosted, "开法");
        FCITX_ASSERT(std::fabs(boostedEntry.second -
                               (baseEntry.second + 0.5F)) < 1e-3F)
            << boostedEntry.second;
    }

    // learn() records selection memory for complete-pinyin selections.
    {
        auto control = makeIme();
        auto learned = makeIme();
        learned->selectionMemory().setEnabled(true);
        for (int i = 0; i < 2; ++i) {
            selectAndLearn(control.get(), "kaifa", "开法");
            selectAndLearn(learned.get(), "kaifa", "开法");
        }
        FCITX_ASSERT(learned->selectionMemory().size() == 1);
        const auto *entry =
            learned->selectionMemory().find("开法", "kai'fa");
        FCITX_ASSERT(entry);
        FCITX_ASSERT(entry->count == 2) << entry->count;
        FCITX_ASSERT(learned->typoAliasMemory().empty());

        PinyinContext controlCtx(control.get());
        controlCtx.type("kaifa");
        const auto controlSnapshot = snapshotCandidates(controlCtx);
        PinyinContext learnedCtx(learned.get());
        learnedCtx.type("kaifa");
        const auto learnedSnapshot = snapshotCandidates(learnedCtx);
        FCITX_ASSERT(controlSnapshot.size() == learnedSnapshot.size());
        const auto controlEntry = findSnapshot(controlSnapshot, "开法");
        const auto learnedEntry = findSnapshot(learnedSnapshot, "开法");
        FCITX_ASSERT(learnedEntry.first <= controlEntry.first);
        FCITX_ASSERT(std::fabs(learnedEntry.second -
                               (controlEntry.second + 0.5F)) < 1e-3F)
            << learnedEntry.second << " vs " << controlEntry.second;
    }

    // Typo alias memory: direct threshold/target match and no add/remove.
    {
        auto direct = makeIme();
        direct->typoAliasMemory().setEnabled(true);
        PinyinContext baseCtx(direct.get());
        baseCtx.type("aishangnni");
        const auto baseline = snapshotCandidates(baseCtx);
        const auto baseEntry = findSnapshot(baseline, "爱上你");
        FCITX_ASSERT(hasTypoCorrection(baseCtx.candidates()[baseEntry.first]));

        direct->typoAliasMemory().record("aishangnni", "爱上你", "ai'shang'ni");
        {
            PinyinContext ctx(direct.get());
            ctx.type("aishangnni");
            const auto once = snapshotCandidates(ctx);
            const auto entry = findSnapshot(once, "爱上你");
            FCITX_ASSERT(entry.first == baseEntry.first) << entry.first;
            FCITX_ASSERT(std::fabs(entry.second - baseEntry.second) < 1e-4F)
                << entry.second;
        }
        direct->typoAliasMemory().record("aishangnni", "爱上你", "ai'shang'ni");
        const auto *entry = direct->typoAliasMemory().find("aishangnni");
        FCITX_ASSERT(entry);
        FCITX_ASSERT(entry->count == 2) << entry->count;
        {
            PinyinContext ctx(direct.get());
            ctx.type("aishangnni");
            const auto boosted = snapshotCandidates(ctx);
            std::unordered_set<std::string> before, after;
            for (const auto &[name, score] : baseline) {
                (void)score;
                before.insert(name);
            }
            for (const auto &[name, score] : boosted) {
                (void)score;
                after.insert(name);
            }
            FCITX_ASSERT(before == after);
            const auto boostedEntry = findSnapshot(boosted, "爱上你");
            FCITX_ASSERT(std::fabs(boostedEntry.second -
                                   (baseEntry.second + 0.5F)) < 1e-3F)
                << boostedEntry.second;
            const auto otherEntry = findSnapshot(boosted, "爱上你你");
            const auto baseOther = findSnapshot(baseline, "爱上你你");
            FCITX_ASSERT(std::fabs(otherEntry.second - baseOther.second) < 1e-4F)
                << otherEntry.second;
            FCITX_ASSERT(ctx.sentence() ==
                         ctx.candidatesToCursor().front().toString());
        }
    }

    // learn() records typo alias only for illegal raw input with a typo
    // candidate; legal inputs stay out of the alias file.
    {
        auto control = makeIme();
        auto learned = makeIme();
        learned->typoAliasMemory().setEnabled(true);
        for (int i = 0; i < 2; ++i) {
            selectAndLearn(control.get(), "aishangnni", "爱上你");
            selectAndLearn(learned.get(), "aishangnni", "爱上你");
        }
        FCITX_ASSERT(learned->typoAliasMemory().size() == 1);
        const auto *entry = learned->typoAliasMemory().find("aishangnni");
        FCITX_ASSERT(entry);
        FCITX_ASSERT(entry->word == "爱上你") << entry->word;
        FCITX_ASSERT(entry->pinyin == "ai'shang'ni") << entry->pinyin;
        FCITX_ASSERT(entry->count == 2) << entry->count;
        FCITX_ASSERT(learned->selectionMemory().empty());

        {
            PinyinContext controlCtx(control.get());
            controlCtx.type("aishangnni");
            const auto controlSnapshot = snapshotCandidates(controlCtx);
            PinyinContext learnedCtx(learned.get());
            learnedCtx.type("aishangnni");
            const auto learnedSnapshot = snapshotCandidates(learnedCtx);
            FCITX_ASSERT(controlSnapshot.size() == learnedSnapshot.size());
            const auto controlEntry = findSnapshot(controlSnapshot, "爱上你");
            const auto learnedEntry = findSnapshot(learnedSnapshot, "爱上你");
            FCITX_ASSERT(learnedEntry.first <= controlEntry.first);
            FCITX_ASSERT(std::fabs(learnedEntry.second -
                                   (controlEntry.second + 0.5F)) < 1e-3F)
                << learnedEntry.second << " vs " << controlEntry.second;
        }

        selectAndLearn(learned.get(), "beijin", "北进");
        selectAndLearn(learned.get(), "xian", "先");
        selectAndLearn(learned.get(), "xi'an", "西安");
        FCITX_ASSERT(learned->typoAliasMemory().size() == 1);
    }

    // Clearing memory restores the original ranking.
    {
        auto direct = makeIme();
        direct->selectionMemory().setEnabled(true);
        direct->typoAliasMemory().setEnabled(true);
        PinyinContext baseCtx(direct.get());
        baseCtx.type("aishangnni");
        const auto baseline = snapshotCandidates(baseCtx);
        for (int i = 0; i < 4; ++i) {
            direct->selectionMemory().record("爱上你你", "ai'shang'ni'ni");
            direct->typoAliasMemory().record("aishangnni", "爱上你",
                                             "ai'shang'ni");
        }
        {
            PinyinContext ctx(direct.get());
            ctx.type("aishangnni");
            const auto boosted = snapshotCandidates(ctx);
            const auto baseSelection = findSnapshot(baseline, "爱上你你");
            const auto boostedSelection = findSnapshot(boosted, "爱上你你");
            FCITX_ASSERT(std::fabs(boostedSelection.second -
                                   (baseSelection.second + 1.0F)) < 1e-3F)
                << boostedSelection.second;
            const auto baseAlias = findSnapshot(baseline, "爱上你");
            const auto boostedAlias = findSnapshot(boosted, "爱上你");
            FCITX_ASSERT(std::fabs(boostedAlias.second -
                                   (baseAlias.second + 1.0F)) < 1e-3F)
                << boostedAlias.second;
        }
        direct->selectionMemory().clear();
        direct->typoAliasMemory().clear();
        {
            PinyinContext ctx(direct.get());
            ctx.type("aishangnni");
            const auto restored = snapshotCandidates(ctx);
            assertSameCandidates(restored, baseline);
        }
    }
}

} // namespace

int main() {
    PinyinIME ime(
        std::make_unique<PinyinDictionary>(),
        std::make_unique<UserLanguageModel>(LIBIME_BINARY_DIR "/data/sc.lm"));
    ime.model()->history().add({"字迹", "格子"});
    // add a manual dict
    std::stringstream ss;
    ss << "献世 xian'shi 0.0\n";
    ime.dict()->load(PinyinDictionary::SystemDict,
                     LIBIME_BINARY_DIR "/data/sc.dict",
                     PinyinDictFormat::Binary);
    ime.dict()->load(PinyinDictionary::UserDict, ss, PinyinDictFormat::Text);
    ime.dict()->addWord(1, "zi'ji'ge'zi", "自机各自");
    ime.setFuzzyFlags(PinyinFuzzyFlag::Inner);
    PinyinContext c(&ime);

    {
        c.type("xian");
        std::unordered_set<size_t> xiEndIndexes;
        for (const auto &candidate : c.candidates()) {
            if (candidate.toString() == "洗") {
                xiEndIndexes.insert(candidate.sentence().back()->to()->index());
            }
        }
        FCITX_ASSERT(xiEndIndexes.size() == 2) << xiEndIndexes.size();
        FCITX_ASSERT(c.candidateSet().count("洗") == 1);
        c.clear();
    }

    c.type("xianshi");

    std::cout << c.sentence() << std::endl;
    std::cout << c.preedit() << std::endl;
    for (const auto &candidate : c.candidates()) {
        std::cout << candidate.toString() << std::endl;
    }
    std::cout << "--------------------------------" << std::endl;
    c.select(40);
    std::cout << c.sentence() << std::endl;
    std::cout << c.preedit() << std::endl;
    for (const auto &candidate : c.candidates()) {
        std::cout << candidate.toString() << std::endl;
    }
    std::cout << "--------------------------------" << std::endl;
    c.cancel();
    std::cout << c.sentence() << std::endl;
    std::cout << c.preedit() << std::endl;
    for (const auto &candidate : c.candidates()) {
        std::cout << candidate.toString() << std::endl;
    }
    std::cout << "--------------------------------" << std::endl;
    c.type("shi'");
    std::cout << c.sentence() << std::endl;
    std::cout << c.preedit() << std::endl;
    for (const auto &candidate : c.candidates()) {
        std::cout << candidate.toString() << std::endl;
    }
    std::cout << "--------------------------------" << std::endl;
    int i = 0;
    for (const auto &candidate : c.candidates()) {
        if (candidate.toString() == "西安市") {
            break;
        }
        i++;
    }
    c.select(i);
    FCITX_ASSERT(!c.selected());
    std::cout << c.sentence() << std::endl;
    std::cout << c.preedit() << std::endl;
    for (const auto &candidate : c.candidates()) {
        std::cout << candidate.toString() << std::endl;
    }
    std::cout << "--------------------------------" << std::endl;
    c.select(0);
    FCITX_ASSERT(c.selected()) << c.sentence() << " " << c.preedit();
    std::cout << c.sentence() << std::endl;
    std::cout << c.preedit() << std::endl;
    for (const auto &candidate : c.candidates()) {
        std::cout << candidate.toString() << std::endl;
    }
    std::cout << "--------------------------------" << std::endl;
    c.clear();
    FCITX_ASSERT(!c.selected());
    std::cout << c.sentence() << std::endl;
    std::cout << c.preedit() << std::endl;
    for (const auto &candidate : c.candidates()) {
        std::cout << candidate.toString() << std::endl;
    }
    std::cout << "--------------------------------" << std::endl;
    c.type("zi'ji'ge'zi'");
    FCITX_ASSERT(!c.selected());
    std::cout << c.sentence() << std::endl;
    std::cout << c.preedit() << std::endl;
    for (const auto &candidate : c.candidates()) {
        std::cout << candidate.toString() << std::endl;
    }
    std::cout << "--------------------------------" << std::endl;
    i = 0;
    for (const auto &candidate : c.candidates()) {
        if (candidate.toString() == "子集") {
            break;
        }
        i++;
    }
    c.select(i);
    FCITX_ASSERT(!c.selected());
    std::cout << c.sentence() << std::endl;
    std::cout << c.preedit() << std::endl;
    for (const auto &candidate : c.candidates()) {
        std::cout << candidate.toString() << std::endl;
    }

    std::cout << "--------------------------------" << std::endl;
    c.select(0);
    FCITX_ASSERT(c.selected()) << c.sentence() << " " << c.preedit();
    std::cout << c.sentence() << std::endl;
    std::cout << c.preedit() << std::endl;
    c.clear();
    c.type("n");
    for (const auto &candidate : c.candidates()) {
        for (const auto *node : candidate.sentence()) {
            const auto &pinyin = node->as<PinyinLatticeNode>().encodedPinyin();
            std::cout << node->word();
            if (!pinyin.empty()) {
                std::cout << " " << PinyinEncoder::decodeFullPinyin(pinyin);
            }
        }
        std::cout << std::endl;
    }

    std::cout << "--------------------------------" << std::endl;
    {
        c.clear();
        c.type("nvedai");
        std::array<size_t, 7> expectedCursor = {0, 1, 3, 4, 6, 7, 8};
        for (size_t i = 0; i <= c.size(); i++) {
            c.setCursor(i);
            size_t actualCursor =
                c.preeditWithCursor(PinyinPreeditMode::Pinyin).second;
            FCITX_ASSERT(actualCursor == expectedCursor[i])
                << "Raw Cursor: " << i << " Cursor: " << actualCursor
                << " Expected: " << expectedCursor[i];
        }
        FCITX_ASSERT(c.preedit(PinyinPreeditMode::Pinyin) == "nüe dai");
    }

    {
        c.clear();
        c.type("xi'an");
        std::array<size_t, 6> expectedCursor = {0, 1, 2, 4, 6, 7};
        for (size_t i = 0; i <= c.size(); i++) {
            c.setCursor(i);
            size_t actualCursor =
                c.preeditWithCursor(PinyinPreeditMode::RawText).second;
            FCITX_ASSERT(actualCursor == expectedCursor[i])
                << "Raw Cursor: " << i << " Cursor: " << actualCursor
                << " Expected: " << expectedCursor[i];
        }
        FCITX_ASSERT(c.preedit(PinyinPreeditMode::RawText) == "xi ' an");
    }

    {
        c.clear();
        c.type("nianglanghang");
        checkCandidatesToCursorSet(c);
        size_t i = 0;
        for (const auto &candidate : c.candidatesToCursor()) {
            if (candidate.toString() == "娘") {
                break;
            }
            i++;
        }
        FCITX_ASSERT(i < c.candidatesToCursor().size());
        c.selectCandidatesToCursor(i);
        i = c.size();
        while (i > 0) {
            --i;
            c.setCursor(i);
            checkCandidatesToCursorSet(c);
        }
    }

    {
        c.clear();
        c.type("hellonihao");
        c.selectCustom(5, "Hello");
        size_t i = 0;
        for (const auto &candidate : c.candidatesToCursor()) {
            if (candidate.toString() == "你") {
                break;
            }
            i++;
        }
        FCITX_ASSERT(i < c.candidatesToCursor().size());
        c.selectCandidatesToCursor(i);

        FCITX_ASSERT(!c.selected());
        c.selectCustom(3, "What");

        FCITX_ASSERT(c.selected());
        FCITX_ASSERT(c.selectedSentence() == "Hello你What");
    }

    {
        c.clear();
        c.type("shounihao");
        auto shouPinyin = PinyinEncoder::encodeFullPinyin("shou");
        c.selectCustom(4, "✋",
                       std::string_view(shouPinyin.data(), shouPinyin.size()));
        size_t i = 0;
        for (const auto &candidate : c.candidatesToCursor()) {
            if (candidate.toString() == "你好") {
                break;
            }
            i++;
        }
        FCITX_ASSERT(i < c.candidatesToCursor().size());
        c.selectCandidatesToCursor(i);

        FCITX_ASSERT(c.selected());
        c.learn();

        c.clear();
        c.type("shounihao");
        FCITX_ASSERT(c.candidatesToCursorSet().count("✋你好") > 0);
    }
    {
        c.clear();
        c.type("er");
        c.selectCustom(2, "");
        FCITX_ASSERT(c.selected());
        FCITX_ASSERT(c.selectedSentence() == "");
        FCITX_ASSERT(c.selectedWords().size() == 1);
        FCITX_ASSERT(c.selectedWords().front().empty());
        FCITX_ASSERT(c.selectedWordsWithPinyin().size() == 1);
    }

    // Check that context words can change prediction.
    {
        {
            c.clear();
            c.type("ta");
            size_t i = 0;
            for (const auto &candidate : c.candidatesToCursor()) {
                if (candidate.toString() == "她") {
                    break;
                }
                i++;
            }
            FCITX_ASSERT(i > 0) << i;
        }
        {
            c.clear();
            c.setContextWords({"我", "不", "知道"});
            FCITX_ASSERT(c.contextWords() ==
                         std::vector<std::string>{"不", "知道"});
            c.setContextWords({"谁", "他"});
            FCITX_ASSERT(c.contextWords() ==
                         std::vector<std::string>{"谁", "他"});
            c.appendContextWords({"爱"});
            FCITX_ASSERT(c.contextWords() ==
                         std::vector<std::string>{"他", "爱"});
            c.type("ta");
            size_t i = 0;
            for (const auto &candidate : c.candidatesToCursor()) {
                if (candidate.toString() == "她") {
                    break;
                }
                i++;
            }
            FCITX_ASSERT(i == 0) << i;
        }
    }

    {
        c.clear();
        c.clearContextWords();
        auto wordCandidateLimit = ime.wordCandidateLimit();
        ime.setWordCandidateLimit(1);
        c.type("ziran");
        checkCandidateSet(c);
        ime.setWordCandidateLimit(wordCandidateLimit);
    }

    {
        c.clear();
        c.clearContextWords();
        c.type("ziran");
        checkCandidateSet(c);
        c.clear();
        FCITX_ASSERT(!ime.model()->history().containsBigram("他", "爱"));
        c.type("taai");
        checkCandidateSet(c);
        checkCandidatesToCursorSet(c);
        size_t i = 0;
        for (const auto &candidate : c.candidatesToCursor()) {
            if (candidate.toString() == "他爱") {
                break;
            }
            i++;
        }
        FCITX_ASSERT(i < c.candidatesToCursor().size());
        c.selectCandidatesToCursor(i);

        FCITX_ASSERT(c.selected());
        FCITX_ASSERT(c.selectedSentence() == "他爱");
        c.learn();
        c.clear();
        FCITX_ASSERT(ime.model()->history().containsBigram("他", "爱"));
    }

    {
        c.clear();
        c.clearContextWords();
        auto checkPartialScores = [&ime](const PinyinContext &context) {
            const auto penalty =
                ime.model()->unknownPenalty() / PINYIN_DISTANCE_PENALTY_FACTOR;
            size_t checkedPartial = 0;
            for (const auto &candidate : context.candidates()) {
                if (candidate.sentence().empty()) {
                    continue;
                }
                const auto *endpoint = candidate.sentence().back()->to();
                if (endpoint->index() == context.size()) {
                    continue;
                }
                size_t distance = 0;
                while (!endpoint->nexts().empty()) {
                    endpoint = &endpoint->nexts().front();
                    ++distance;
                }
                const auto expected = candidate.sentence().back()->score() +
                                      static_cast<float>(distance) * penalty;
                FCITX_ASSERT(std::abs(candidate.score() - expected) < 0.0001F);
                ++checkedPartial;
            }
            FCITX_ASSERT(checkedPartial > 0);
        };

        c.type("xianshi");
        checkPartialScores(c);
        c.type("hao");
        checkPartialScores(c);
        for (int i = 0; i < 6; ++i) {
            c.backspace();
        }
        checkPartialScores(c);
    }

    {
        c.clear();
        c.clearContextWords();
        c.type("xianshihao");
        // Move cursor to the end of "xianshi" (index 7), truncating multi-word
        // candidates that span past the cursor.
        c.setCursor(7);
        checkCandidatesToCursorSet(c);
        for (const auto &candidate : c.candidatesToCursor()) {
            FCITX_ASSERT(!candidate.sentence().empty());
            FCITX_ASSERT(candidate.sentence().back()->to()->index() <= 7);
        }
        bool checkedTruncatedPrefix = false;
        for (const auto &candidate : c.candidates()) {
            const auto &sentence = candidate.sentence();
            if (sentence.size() <= 1 || sentence.back()->to()->index() <= 7) {
                continue;
            }
            auto prefix = sentence;
            while (!prefix.empty() && prefix.back()->to()->index() > 7) {
                prefix.pop_back();
            }
            if (!prefix.empty()) {
                std::string text;
                for (const auto *node : prefix) {
                    text += node->word();
                }
                FCITX_ASSERT(c.candidatesToCursorSet().count(text) > 0) << text;
                checkedTruncatedPrefix = true;
            }
        }
        FCITX_ASSERT(checkedTruncatedPrefix);
    }

    {
        // Edit-level typo correction must be opt-in and must keep exact
        // matches first for legitimate input.
        auto baseFlags = PinyinFuzzyFlags{
            PinyinFuzzyFlag::CommonTypo, PinyinFuzzyFlag::AdvancedTypo,
            PinyinFuzzyFlag::Letter,    PinyinFuzzyFlag::Inner,
            PinyinFuzzyFlag::InnerShort, PinyinFuzzyFlag::PartialFinal,
            PinyinFuzzyFlag::VE_UE};

        ime.setFuzzyFlags(baseFlags);
        PinyinContext exactCtx(&ime);
        exactCtx.type("aishangnni");
        FCITX_ASSERT(!exactCtx.candidates().empty());
        FCITX_ASSERT(exactCtx.candidates().front().toString() == "爱上你你");
        FCITX_ASSERT(!hasTypoCorrection(exactCtx.candidates().front()));

        ime.setFuzzyFlags(baseFlags | PinyinFuzzyFlag::TypoCorrection);
        PinyinContext typoCtx(&ime);

        typoCtx.type("aishangnni");
        FCITX_ASSERT(!typoCtx.candidates().empty());
        FCITX_ASSERT(typoCtx.candidates().front().toString() == "爱上你")
            << typoCtx.candidates().front().toString();
        FCITX_ASSERT(hasTypoCorrection(typoCtx.candidates().front()));
        checkCandidateSet(typoCtx);
        FCITX_ASSERT(typoCtx.candidatesToCursor().size() > 0);

        typoCtx.clear();
        typoCtx.type("aishangni");
        FCITX_ASSERT(!typoCtx.candidates().empty());
        FCITX_ASSERT(typoCtx.candidates().front().toString() == "爱上你");
        const float exactScore = typoCtx.candidates().front().score();
        typoCtx.clear();
        typoCtx.type("aishangnni");
        FCITX_ASSERT(!typoCtx.candidates().empty());
        const float typoScore = typoCtx.candidates().front().score();
        // One edit-level correction applies the configured penalty (factor 5
        // times log10(0.5)) and lets the LM rerank the corrected sentence.
        const float expectedCost =
            PINYIN_TYPO_CORRECTION_COST_FACTOR * std::log10(0.5F);
        FCITX_ASSERT(
            std::abs((exactScore - typoScore) - (-expectedCost)) < 0.01F)
            << exactScore << " " << typoScore;

        typoCtx.clear();
        typoCtx.type("woainni");
        FCITX_ASSERT(!typoCtx.candidates().empty());
        FCITX_ASSERT(typoCtx.candidates().front().toString() == "我爱你")
            << typoCtx.candidates().front().toString();
        FCITX_ASSERT(hasTypoCorrection(typoCtx.candidates().front()));

        // Repeated runs of the same letter collapse to one edit.
        typoCtx.clear();
        typoCtx.type("aishangni");
        FCITX_ASSERT(!typoCtx.candidates().empty());
        const float aishangniScore = typoCtx.candidates().front().score();
        typoCtx.clear();
        typoCtx.type("aishangnnni");
        FCITX_ASSERT(!typoCtx.candidates().empty());
        FCITX_ASSERT(typoCtx.candidates().front().toString() == "爱上你")
            << typoCtx.candidates().front().toString();
        FCITX_ASSERT(hasTypoCorrectionType(
            typoCtx.candidates().front(),
            PinyinTypoCorrectionType::RepeatDelete));
        FCITX_ASSERT(std::abs((aishangniScore -
                               typoCtx.candidates().front().score()) -
                              (-expectedCost)) < 0.01F);

        // Non-neighbor vowel substitution has a higher cost.
        typoCtx.clear();
        typoCtx.type("nihaoma");
        FCITX_ASSERT(!typoCtx.candidates().empty());
        const float nihaomaScore = typoCtx.candidates().front().score();
        typoCtx.clear();
        typoCtx.type("nihooma");
        FCITX_ASSERT(!typoCtx.candidates().empty());
        FCITX_ASSERT(typoCtx.candidates().front().toString() == "你好吗")
            << typoCtx.candidates().front().toString();
        FCITX_ASSERT(hasTypoCorrectionType(typoCtx.candidates().front(),
                                           PinyinTypoCorrectionType::Substitute));
        const float expectedSubstituteCost =
            PINYIN_TYPO_SUBSTITUTE_COST_FACTOR * std::log10(0.5F);
        FCITX_ASSERT(std::abs((nihaomaScore -
                               typoCtx.candidates().front().score()) -
                              (-expectedSubstituteCost)) < 0.01F)
            << nihaomaScore << " " << typoCtx.candidates().front().score();

        // At most one edit per path even when multiple typo segments exist.
        typoCtx.clear();
        typoCtx.type("nnihaonni");
        FCITX_ASSERT(!typoCtx.candidates().empty());
        for (const auto &candidate : typoCtx.candidates()) {
            FCITX_ASSERT(typoCorrectionNodeCount(candidate) <= 1)
                << candidate.toString();
        }

        // INFO logs are observable and report the correct edit types.
        {
            std::ostringstream logBuffer;
            fcitx::Log::setLogStream(logBuffer);
            typoCtx.clear();
            typoCtx.type("aishangnni");
            fcitx::Log::setLogStream(std::cerr);
            const auto logs = logBuffer.str();
            FCITX_ASSERT(logs.find("Pinyin typo correction parsed") !=
                         std::string::npos)
                << logs;
            FCITX_ASSERT(logs.find("repeatDelete=1") != std::string::npos)
                << logs;
            FCITX_ASSERT(logs.find("adjacentSwap=0") != std::string::npos)
                << logs;
            FCITX_ASSERT(logs.find("substitute=0") != std::string::npos)
                << logs;
            FCITX_ASSERT(logs.find("Pinyin typo correction candidates=1/") !=
                         std::string::npos)
                << logs;
        }
        {
            std::ostringstream logBuffer;
            fcitx::Log::setLogStream(logBuffer);
            typoCtx.clear();
            typoCtx.type("nihooma");
            fcitx::Log::setLogStream(std::cerr);
            const auto logs = logBuffer.str();
            FCITX_ASSERT(logs.find("Pinyin typo correction parsed") !=
                         std::string::npos)
                << logs;
            FCITX_ASSERT(logs.find("substitute=1") != std::string::npos)
                << logs;
            FCITX_ASSERT(logs.find("substituteCost=") != std::string::npos)
                << logs;
            FCITX_ASSERT(logs.find("Pinyin typo correction candidates=") !=
                         std::string::npos)
                << logs;
        }

        const std::vector<std::pair<std::string, std::string>> exactFirst = {
            {"jinni", "金妮"}, {"fannao", "烦恼"}, {"nhao", "你好"},
            {"womend", "我们的"}, {"xian", "先"}, {"xi'an", "西安"},
            {"shabi", "傻逼"}, {"hello", "和来咯"}};
        for (const auto &[input, expected] : exactFirst) {
            typoCtx.clear();
            typoCtx.type(input);
            FCITX_ASSERT(!typoCtx.candidates().empty()) << input;
            FCITX_ASSERT(typoCtx.candidates().front().toString() == expected)
                << input << " got " << typoCtx.candidates().front().toString();
            for (const auto &candidate : typoCtx.candidates()) {
                FCITX_ASSERT(!hasTypoCorrection(candidate))
                    << input << " must not be typo-corrected: "
                    << candidate.toString();
            }
        }

        // M2.2: DeleteLetter is a single edit enabled with TypoCorrection.
        typoCtx.clear();
        typoCtx.type("shang");
        FCITX_ASSERT(!typoCtx.candidates().empty());
        const float shangScore = typoCtx.candidates().front().score();
        const std::string shangText = typoCtx.candidates().front().toString();
        typoCtx.clear();
        typoCtx.type("shabng");
        FCITX_ASSERT(!typoCtx.candidates().empty());
        FCITX_ASSERT(typoCtx.candidates().front().toString() == shangText)
            << typoCtx.candidates().front().toString();
        FCITX_ASSERT(hasTypoCorrectionType(
            typoCtx.candidates().front(),
            PinyinTypoCorrectionType::DeleteLetter));
        FCITX_ASSERT(typoCorrectionEditCount(typoCtx.candidates().front()) == 1);
        const float expectedDeleteCost =
            PINYIN_TYPO_CORRECTION_COST_FACTOR * std::log10(0.5F);
        FCITX_ASSERT(std::abs((shangScore -
                               typoCtx.candidates().front().score()) -
                              (-expectedDeleteCost)) < 0.01F)
            << shangScore << " " << typoCtx.candidates().front().score();

        // TwoEdit is off by default: nnihooma keeps at most one edit and must
        // not reach the two-edit target.
        typoCtx.clear();
        typoCtx.type("nnihooma");
        FCITX_ASSERT(!typoCtx.candidates().empty());
        FCITX_ASSERT(!typoCtx.candidateSet().count("你好吗"));
        for (const auto &candidate : typoCtx.candidates()) {
            FCITX_ASSERT(typoCorrectionEditCount(candidate) <= 1)
                << candidate.toString();
        }

        // Enable two-edit and verify the acceptance targets, costs and types.
        ime.setFuzzyFlags(baseFlags | PinyinFuzzyFlag::TypoCorrection |
                          PinyinFuzzyFlag::TypoCorrectionTwoEdit);
        PinyinContext twoEditCtx(&ime);

        twoEditCtx.type("nnihooma");
        FCITX_ASSERT(!twoEditCtx.candidates().empty());
        FCITX_ASSERT(twoEditCtx.candidates().front().toString() == "你好吗")
            << twoEditCtx.candidates().front().toString();
        FCITX_ASSERT(typoCorrectionEditCount(twoEditCtx.candidates().front()) ==
                     2);
        FCITX_ASSERT(hasTypoCorrectionType(
            twoEditCtx.candidates().front(),
            PinyinTypoCorrectionType::RepeatDelete));
        FCITX_ASSERT(hasTypoCorrectionType(
            twoEditCtx.candidates().front(),
            PinyinTypoCorrectionType::Substitute));
        checkCandidateSet(twoEditCtx);

        twoEditCtx.clear();
        twoEditCtx.type("nihaoma");
        FCITX_ASSERT(!twoEditCtx.candidates().empty());
        const float nihaomaTwoScore = twoEditCtx.candidates().front().score();
        twoEditCtx.clear();
        twoEditCtx.type("nnihooma");
        FCITX_ASSERT(!twoEditCtx.candidates().empty());
        const float twoEditScore = twoEditCtx.candidates().front().score();
        const float expectedTwoEditCost =
            (PINYIN_TYPO_CORRECTION_COST_FACTOR +
             PINYIN_TYPO_SUBSTITUTE_COST_FACTOR + 2) *
            std::log10(0.5F);
        FCITX_ASSERT(std::abs((nihaomaTwoScore - twoEditScore) -
                              (-expectedTwoEditCost)) < 0.01F)
            << nihaomaTwoScore << " " << twoEditScore;

        twoEditCtx.clear();
        twoEditCtx.type("shhangnni");
        FCITX_ASSERT(!twoEditCtx.candidates().empty());
        FCITX_ASSERT(twoEditCtx.candidates().front().toString() == "上你")
            << twoEditCtx.candidates().front().toString();
        FCITX_ASSERT(typoCorrectionEditCount(twoEditCtx.candidates().front()) ==
                     2);
        FCITX_ASSERT(hasTypoCorrectionType(
            twoEditCtx.candidates().front(),
            PinyinTypoCorrectionType::RepeatDelete));
        checkCandidateSet(twoEditCtx);

        twoEditCtx.clear();
        twoEditCtx.type("shabng");
        FCITX_ASSERT(!twoEditCtx.candidates().empty());
        FCITX_ASSERT(twoEditCtx.candidates().front().toString() == shangText)
            << twoEditCtx.candidates().front().toString();
        FCITX_ASSERT(typoCorrectionEditCount(twoEditCtx.candidates().front()) ==
                     1);
        FCITX_ASSERT(hasTypoCorrectionType(
            twoEditCtx.candidates().front(),
            PinyinTypoCorrectionType::DeleteLetter));

        twoEditCtx.clear();
        twoEditCtx.type("beijin");
        FCITX_ASSERT(!twoEditCtx.candidates().empty());
        FCITX_ASSERT(twoEditCtx.candidates().front().toString() == "北进")
            << twoEditCtx.candidates().front().toString();
        for (const auto &candidate : twoEditCtx.candidates()) {
            FCITX_ASSERT(!hasTypoCorrection(candidate))
                << candidate.toString();
        }

        // Never allow a third edit on one path.
        twoEditCtx.clear();
        twoEditCtx.type("nnihoonnima");
        FCITX_ASSERT(!twoEditCtx.candidates().empty());
        for (const auto &candidate : twoEditCtx.candidates()) {
            FCITX_ASSERT(typoCorrectionEditCount(candidate) <= 2)
                << candidate.toString();
        }

        // Two-edit INFO logs report both edit types plus edit/max counts.
        {
            std::ostringstream logBuffer;
            fcitx::Log::setLogStream(logBuffer);
            twoEditCtx.clear();
            twoEditCtx.type("nnihooma");
            fcitx::Log::setLogStream(std::cerr);
            const auto logs = logBuffer.str();
            FCITX_ASSERT(logs.find("Pinyin typo correction parsed") !=
                         std::string::npos)
                << logs;
            FCITX_ASSERT(logs.find("deleteLetter=0") != std::string::npos)
                << logs;
            FCITX_ASSERT(logs.find("maxEdits=2") != std::string::npos)
                << logs;
            FCITX_ASSERT(logs.find("Pinyin typo correction candidates=") !=
                         std::string::npos)
                << logs;
            FCITX_ASSERT(logs.find("editCount=") != std::string::npos)
                << logs;
            FCITX_ASSERT(logs.find("repeatDelete=1") != std::string::npos)
                << logs;
            FCITX_ASSERT(logs.find("substitute=1") != std::string::npos)
                << logs;
        }

        // Per-input typo candidate cap: 100 single-syllable words corrected
        // from the same typo edge must be trimmed to 64.
        {
            PinyinIME capIme(
                std::make_unique<PinyinDictionary>(),
                std::make_unique<UserLanguageModel>(LIBIME_BINARY_DIR
                                                    "/data/sc.lm"));
            capIme.dict()->load(PinyinDictionary::SystemDict,
                                LIBIME_BINARY_DIR "/data/sc.dict",
                                PinyinDictFormat::Binary);
            for (int i = 0; i < 200; ++i) {
                capIme.dict()->addWord(PinyinDictionary::UserDict, "shang",
                                       "候" + std::to_string(i), 0.0F);
            }
            capIme.setNBest(0);
            capIme.setWordCandidateLimit(15);
            capIme.setPartialLongWordLimit(4);
            capIme.setScoreFilter(1.0F);
            capIme.setFuzzyFlags(baseFlags | PinyinFuzzyFlag::TypoCorrection);
            PinyinContext capCtx(&capIme);
            capCtx.type("shabng");
            size_t typoCandidates = 0;
            for (const auto &candidate : capCtx.candidates()) {
                if (hasTypoCorrection(candidate)) {
                    ++typoCandidates;
                }
            }
            FCITX_ASSERT(typoCandidates == 62) << typoCandidates;
            checkCandidateSet(capCtx);
            capCtx.setCursor(3);
            size_t cursorTypoCandidates = 0;
            for (const auto &candidate : capCtx.candidatesToCursor()) {
                if (hasTypoCorrection(candidate)) {
                    ++cursorTypoCandidates;
                }
            }
            FCITX_ASSERT(cursorTypoCandidates <= 64)
                << cursorTypoCandidates;
            checkCandidatesToCursorSet(capCtx);
        }

        // M2.1 memory features must stay off and disabled by default.
        FCITX_ASSERT(!ime.selectionMemory().enabled());
        FCITX_ASSERT(!ime.typoAliasMemory().enabled());

        // Freeze the Android-equivalent default (TwoEdit=false) Top-1
        // outputs on the libime side as well: PartialFinal is off and the
        // QWERTY correction profile plus the same word limits are enabled.
        {
            PinyinIME defaultIme(
                std::make_unique<PinyinDictionary>(),
                std::make_unique<UserLanguageModel>(LIBIME_BINARY_DIR
                                                    "/data/sc.lm"));
            defaultIme.dict()->load(PinyinDictionary::SystemDict,
                                    LIBIME_BINARY_DIR "/data/sc.dict",
                                    PinyinDictFormat::Binary);
            defaultIme.setNBest(2);
            defaultIme.setWordCandidateLimit(15);
            defaultIme.setPartialLongWordLimit(4);
            defaultIme.setScoreFilter(1.0F);
            defaultIme.setCorrectionProfile(
                std::make_shared<PinyinCorrectionProfile>(
                    BuiltinPinyinCorrectionProfile::Qwerty));
            defaultIme.setFuzzyFlags(
                PinyinFuzzyFlags{PinyinFuzzyFlag::CommonTypo,
                                 PinyinFuzzyFlag::AdvancedTypo,
                                 PinyinFuzzyFlag::Letter,
                                 PinyinFuzzyFlag::Inner,
                                 PinyinFuzzyFlag::InnerShort,
                                 PinyinFuzzyFlag::VE_UE,
                                 PinyinFuzzyFlag::TypoCorrection,
                                 PinyinFuzzyFlag::Correction});
            PinyinContext defaultCtx(&defaultIme);
            const std::vector<std::pair<std::string, std::string>>
                defaultTop = {
                    {"nnihooma", "你活泼吗"},
                    {"shhangnni", "上您"},
                    {"shabng", "上"},
                };
            for (const auto &[input, expected] : defaultTop) {
                defaultCtx.clear();
                defaultCtx.type(input);
                FCITX_ASSERT(!defaultCtx.candidates().empty()) << input;
                FCITX_ASSERT(defaultCtx.candidates().front().toString() ==
                             expected)
                    << input << " got "
                    << defaultCtx.candidates().front().toString();
            }
            defaultCtx.clear();
            defaultCtx.type("nnihooma");
            for (const auto &candidate : defaultCtx.candidates()) {
                FCITX_ASSERT(typoCorrectionEditCount(candidate) <= 1)
                    << candidate.toString();
            }
            defaultCtx.clear();
            defaultCtx.type("beijin");
            FCITX_ASSERT(!defaultCtx.candidates().empty());
            FCITX_ASSERT(defaultCtx.candidates().front().toString() == "北进")
                << defaultCtx.candidates().front().toString();
        }

        ime.setFuzzyFlags(baseFlags);
        PinyinContext offCtx(&ime);
        offCtx.type("aishangnni");
        FCITX_ASSERT(!offCtx.candidates().empty());
        FCITX_ASSERT(offCtx.candidates().front().toString() == "爱上你你");
        for (const auto &candidate : offCtx.candidates()) {
            FCITX_ASSERT(!hasTypoCorrection(candidate));
        }
    }

    testPinyinMemory();

    return 0;
}
