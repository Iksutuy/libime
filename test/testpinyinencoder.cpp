/*
 * SPDX-FileCopyrightText: 2017-2017 CSSlayer <wengxt@gmail.com>
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include <algorithm>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <fcitx-utils/log.h>
#include "libime/core/segmentgraph.h"
#include "libime/pinyin/constants.h"
#include "libime/pinyin/pinyincorrectionprofile.h"
#include "libime/pinyin/pinyinencoder.h"
#include "libime/pinyin/shuangpinprofile.h"

using namespace libime;

void dfs(const SegmentGraph &segs,
         const std::vector<std::string> &expectedMatch = {}) {
    FCITX_ASSERT(segs.checkGraph());

    bool checked = false;
    auto callback = [&checked,
                     &expectedMatch](const SegmentGraphBase &segs,
                                     const std::vector<size_t> &path) {
        size_t start = 0;
        std::vector<std::string> result;
        for (auto end : path) {
            result.push_back(std::string(segs.segment(start, end)));
            start = end;
        }
        if (!checked && !expectedMatch.empty()) {
            if (result == expectedMatch) {
                checked = true;
            }
        }
        FCITX_INFO() << result;
        return true;
    };

    segs.dfs(callback);
    FCITX_ASSERT(checked || expectedMatch.empty())
        << segs.data() << " " << expectedMatch;
}

void check(std::string py, PinyinFuzzyFlags flags,
           const std::vector<std::string> &expectedMatch) {
    dfs(PinyinEncoder::parseUserPinyin(std::move(py), flags), expectedMatch);
}

std::string typoTypeName(PinyinTypoCorrectionType type) {
    switch (type) {
    case PinyinTypoCorrectionType::None:
        return "none";
    case PinyinTypoCorrectionType::RepeatDelete:
        return "repeat";
    case PinyinTypoCorrectionType::MissingInsert:
        return "insert";
    case PinyinTypoCorrectionType::AdjacentSwap:
        return "swap";
    case PinyinTypoCorrectionType::NeighborReplace:
        return "replace";
    case PinyinTypoCorrectionType::Substitute:
        return "substitute";
    case PinyinTypoCorrectionType::DeleteLetter:
        return "delete-letter";
    }
    return "unknown";
}

std::vector<std::string> collectTypoCorrections(std::string_view raw,
                                                PinyinFuzzyFlags flags) {
    std::vector<std::string> result;
    auto syls =
        PinyinEncoder::stringToSyllablesWithFuzzyFlags(raw, nullptr, flags);
    for (const auto &p : syls) {
        for (const auto &f : p.second) {
            if (!isTypoCorrection(f.second)) {
                continue;
            }
            FCITX_ASSERT(typoCorrectionType(f.second) !=
                         PinyinTypoCorrectionType::None);
            result.push_back(
                PinyinEncoder::initialToString(p.first) +
                PinyinEncoder::finalToString(f.first) + ":" +
                typoTypeName(typoCorrectionType(f.second)));
        }
    }
    std::sort(result.begin(), result.end());
    return result;
}

void checkTypo(std::string_view raw, PinyinFuzzyFlags flags,
               std::vector<std::string> expected) {
    std::sort(expected.begin(), expected.end());
    auto result = collectTypoCorrections(raw, flags);
    FCITX_ASSERT(result == expected)
        << "raw=" << raw << " result=" << result << " expected=" << expected;
}

bool hasPath(const SegmentGraph &graph,
             const std::vector<std::string> &expected) {
    bool found = false;
    graph.dfs([&found, &expected](const SegmentGraphBase &segs,
                                 const std::vector<size_t> &path) {
        size_t start = 0;
        std::vector<std::string> result;
        for (auto end : path) {
            result.push_back(std::string(segs.segment(start, end)));
            start = end;
        }
        if (result == expected) {
            found = true;
        }
        return true;
    });
    return found;
}

bool hasEdge(const SegmentGraph &graph, size_t from, size_t to) {
    for (const auto &node : graph.nodes(from)) {
        for (const auto &next : node.nexts()) {
            if (next.index() == to) {
                return true;
            }
        }
    }
    return false;
}

size_t countTypoEdges(const SegmentGraph &graph, PinyinFuzzyFlags flags) {
    size_t count = 0;
    for (size_t i = 0; i < graph.data().size(); ++i) {
        for (const auto &node : graph.nodes(i)) {
            for (const auto &next : node.nexts()) {
                auto segment = graph.segment(node, next);
                auto syls = PinyinEncoder::stringToSyllablesWithFuzzyFlags(
                    segment, nullptr, flags);
                bool isTypoEdge = false;
                for (const auto &initial : syls) {
                    for (const auto &final : initial.second) {
                        if (isTypoCorrection(final.second)) {
                            isTypoEdge = true;
                        }
                    }
                }
                if (isTypoEdge) {
                    ++count;
                }
            }
        }
    }
    return count;
}

int main() {
    check("wa'nan'''", PinyinFuzzyFlag::None, {"wa", "'", "nan", "'''"});
    check("lvenu", PinyinFuzzyFlag::None, {"lve", "nu"});
    check("woaizuguotiananmen", PinyinFuzzyFlag::None,
          {"wo", "ai", "zu", "guo", "tian", "an", "men"});
    check("wanan", PinyinFuzzyFlag::None, {"wan", "an"});
    check("biiiiiilp", PinyinFuzzyFlag::None, {"bi", "iiiiilp"});
    check("zhm", PinyinFuzzyFlag::None, {"zh", "m"});
    check("zzhzhhzhzh", PinyinFuzzyFlag::None,
          {"z", "zh", "zh", "h", "zh", "zh"});
    check("shuou", PinyinFuzzyFlag::None, {"shu", "ou"});
    check("tanan", PinyinFuzzyFlag::None, {"tan", "an"});
    check("lven", PinyinFuzzyFlag::None, {"lv", "en"});
    check("ananananana", PinyinFuzzyFlag::None,
          {"an", "an", "an", "an", "an", "a"});
    check("wa'nan", PinyinFuzzyFlag::None, {"wa", "'", "nan"});
    check("xian", PinyinFuzzyFlag::None, {"xian"});
    check("xian", PinyinFuzzyFlag::Inner, {"xi", "an"});
    check("xi'an", PinyinFuzzyFlag::Inner, {"xi", "'", "an"});
    check("kuai", PinyinFuzzyFlag::None, {"kuai"});
    check("kuai", PinyinFuzzyFlag::Inner, {"ku", "ai"});
    check("jiaou", PinyinFuzzyFlag::Inner, {"jia", "ou"});
    check("jin'an", PinyinFuzzyFlag::Inner, {"jin", "'", "an"});
    check("qie", PinyinFuzzyFlag::Inner, {"qie"});
    check("qie", PinyinFuzzyFlag::InnerShort, {"qi", "e"});
    check("qi'e", PinyinFuzzyFlag::Inner, {"qi", "'", "e"});
    check("nng", PinyinFuzzyFlag::InnerShort, {"n", "ng"});

    FCITX_ASSERT(PinyinEncoder::stringToSyllables(
                     "niagn", PinyinFuzzyFlags{PinyinFuzzyFlag::L_N,
                                               PinyinFuzzyFlag::IAN_IANG,
                                               PinyinFuzzyFlag::CommonTypo}) ==
                 MatchedPinyinSyllables{
                     {PinyinInitial::N,
                      {{PinyinFinal::IANG, true}, {PinyinFinal::IAN, true}}},
                     {PinyinInitial::L,
                      {{PinyinFinal::IANG, true}, {PinyinFinal::IAN, true}}}});
    FCITX_ASSERT(
        PinyinEncoder::stringToSyllablesWithFuzzyFlags(
            "niagn", nullptr,
            PinyinFuzzyFlags{PinyinFuzzyFlag::L_N, PinyinFuzzyFlag::IAN_IANG,
                             PinyinFuzzyFlag::CommonTypo}) ==
        MatchedPinyinSyllablesWithFuzzyFlags{
            {PinyinInitial::N,
             {{PinyinFinal::IANG,
               PinyinFuzzyFlags{PinyinFuzzyFlag::CommonTypo}},
              {PinyinFinal::IAN, PinyinFuzzyFlags{PinyinFuzzyFlag::CommonTypo,
                                                  PinyinFuzzyFlag::IAN_IANG}}}},
            {PinyinInitial::L,
             {{PinyinFinal::IANG, PinyinFuzzyFlags{PinyinFuzzyFlag::CommonTypo,
                                                   PinyinFuzzyFlag::L_N}},
              {PinyinFinal::IAN, PinyinFuzzyFlags{PinyinFuzzyFlag::CommonTypo,
                                                  PinyinFuzzyFlag::IAN_IANG,
                                                  PinyinFuzzyFlag::L_N}}}}});

    FCITX_ASSERT(PinyinEncoder::stringToSyllables(
                     "n", PinyinFuzzyFlags{PinyinFuzzyFlag::L_N,
                                           PinyinFuzzyFlag::IAN_IANG,
                                           PinyinFuzzyFlag::CommonTypo}) ==
                 MatchedPinyinSyllables{
                     {PinyinInitial::N, {{PinyinFinal::Invalid, false}}},
                     {PinyinInitial::L, {{PinyinFinal::Invalid, true}}}});

    FCITX_ASSERT(PinyinEncoder::stringToSyllables(
                     "r", PinyinFuzzyFlags{PinyinFuzzyFlag::L_R}) ==
                 MatchedPinyinSyllables{
                     {PinyinInitial::R, {{PinyinFinal::Invalid, false}}},
                     {PinyinInitial::L, {{PinyinFinal::Invalid, true}}}});

    FCITX_ASSERT(PinyinEncoder::stringToSyllables(
                     "cuagn", {PinyinFuzzyFlag::C_CH, PinyinFuzzyFlag::UAN_UANG,
                               PinyinFuzzyFlag::CommonTypo}) ==
                 MatchedPinyinSyllables{
                     {PinyinInitial::C, {{PinyinFinal::UAN, true}}},
                     {PinyinInitial::CH,
                      {{PinyinFinal::UAN, true}, {PinyinFinal::UANG, true}}}});

    FCITX_ASSERT(PinyinEncoder::stringToSyllables(
                     "e", PinyinFuzzyFlags{PinyinFuzzyFlag::PartialFinal}) ==
                 MatchedPinyinSyllables{{PinyinInitial::Zero,
                                         {{PinyinFinal::E, false},
                                          {PinyinFinal::EI, true},
                                          {PinyinFinal::EN, true},
                                          {PinyinFinal::ENG, true},
                                          {PinyinFinal::ER, true}}}});
    FCITX_ASSERT(PinyinEncoder::stringToSyllables(
                     "din", PinyinFuzzyFlags{PinyinFuzzyFlag::CommonTypo}) ==
                 MatchedPinyinSyllables{
                     {PinyinInitial::D,
                      {{PinyinFinal::ING, true}, {PinyinFinal::IN, false}}}});

    FCITX_ASSERT(PinyinEncoder::stringToSyllables("E", PinyinFuzzyFlags{}) ==
                 MatchedPinyinSyllables{
                     {PinyinInitial::Zero, {{PinyinFinal::Letter_E, false}}}});

    FCITX_ASSERT(PinyinEncoder::stringToSyllables(
                     "e", PinyinFuzzyFlags{PinyinFuzzyFlag::Letter}) ==
                 MatchedPinyinSyllables{{PinyinInitial::Zero,
                                         {{PinyinFinal::E, false},
                                          {PinyinFinal::Letter_E, true}}}});

    for (const auto &syl : PinyinEncoder::stringToSyllables(
             "e", PinyinFuzzyFlags{PinyinFuzzyFlag::PartialFinal})) {
        for (auto f : syl.second) {
            FCITX_INFO() << PinyinSyllable(syl.first, f.first).toString();
        }
    }
    {
        // xiang o n
        check("xian", PinyinFuzzyFlag::None, {"xian"});

        // xian gong
        check("xiangong", PinyinFuzzyFlag::None, {"xian", "gong"});

        // xiang o n
        check("xiangon", PinyinFuzzyFlag::None, {"xiang", "o", "n"});

        // yan d
        check("yand", PinyinFuzzyFlag::None, {"yan", "d"});
        // hua c o
        check("huaco", PinyinFuzzyFlag::None, {"hua", "c", "o"});
        // hua c o
        check("xion", PinyinFuzzyFlag::None, {"xi", "o", "n"});
        check("xiana", PinyinFuzzyFlag::None, {"xian", "a"});

        check("Xguang", PinyinFuzzyFlag::None, {"X", "guang"});
    }

    {
        auto graph = PinyinEncoder::parseUserPinyin("", PinyinFuzzyFlag::None);
        {
            auto graph2 =
                PinyinEncoder::parseUserPinyin("z", PinyinFuzzyFlag::None);
            graph.merge(graph2);
        }
        dfs(graph, {"z"});
        {
            auto graph2 =
                PinyinEncoder::parseUserPinyin("zn", PinyinFuzzyFlag::None);
            graph.merge(graph2);
        }
        dfs(graph, {"z", "n"});
        {
            auto graph2 =
                PinyinEncoder::parseUserPinyin("z", PinyinFuzzyFlag::None);
            graph.merge(graph2);
        }
        dfs(graph, {"z"});
    }
    {
        auto result =
            PinyinEncoder::stringToSyllables("z", PinyinFuzzyFlag::None);
        for (const auto &p : result) {
            for (auto f : p.second) {
                FCITX_INFO() << PinyinEncoder::initialToString(p.first)
                             << PinyinEncoder::finalToString(f.first);
            }
        }
    }

    bool hasException = false;
    try {
        PinyinEncoder::encodeFullPinyin("lue");
    } catch (const std::invalid_argument &) {
        hasException = true;
    }
    FCITX_ASSERT(hasException);

    {
        auto result = PinyinEncoder::encodeFullPinyinWithFlags(
            "lue", PinyinFuzzyFlag::VE_UE);
        FCITX_ASSERT(PinyinEncoder::decodeFullPinyin(result) == "lve");
    }
    {
        auto result = PinyinEncoder::encodeOneUserPinyin("nihao");
        FCITX_ASSERT(PinyinEncoder::decodeFullPinyin(result) == "ni'hao");
    }
    {
        auto result = PinyinEncoder::encodeOneUserPinyin("xian");
        FCITX_ASSERT(PinyinEncoder::decodeFullPinyin(result) == "xian");
    }
    {
        auto result = PinyinEncoder::encodeOneUserPinyin("xi'an");
        FCITX_ASSERT(PinyinEncoder::decodeFullPinyin(result) == "xi'an");
    }
    {
        auto result = PinyinEncoder::encodeOneUserPinyin("nh");
        FCITX_ASSERT(PinyinEncoder::decodeFullPinyin(result) == "n'h");
    }
    {
        auto result = PinyinEncoder::encodeOneUserPinyin("nfi");
        FCITX_INFO() << PinyinEncoder::decodeFullPinyin(result);
    }
    {
        auto result = PinyinEncoder::initialFinalToPinyinString(
            libime::PinyinInitial::N, libime::PinyinFinal::VE);
        FCITX_ASSERT(result == "nüe");
    }
    {
        auto result = PinyinEncoder::initialFinalToPinyinString(
            libime::PinyinInitial::L, libime::PinyinFinal::V);
        FCITX_ASSERT(result == "lü");
    }

    check("zhunipingan", PinyinFuzzyFlag::Inner, {"zhu", "ni", "ping", "an"});
    check("zhunipingan", PinyinFuzzyFlag::Inner, {"zhu", "ni", "pin", "gan"});
    check("zhuna", PinyinFuzzyFlag::Inner, {"zhu", "na"});
    check("zhuna", PinyinFuzzyFlag::Inner, {"zhun", "a"});

    check("sangeren", PinyinFuzzyFlag::Inner, {"san", "ge", "ren"});

    check("jiao", PinyinFuzzyFlag::Inner, {"jiao"});
    check("jiao", PinyinFuzzyFlag::Inner, {"ji", "ao"});
    check("jiao", PinyinFuzzyFlag::Inner, {"jia", "o"});

    {
        PinyinCorrectionProfile profile(BuiltinPinyinCorrectionProfile::Qwerty);
        auto graph = PinyinEncoder::parseUserPinyin(
            "zhyi", &profile, PinyinFuzzyFlag::Correction);
        dfs(graph, {"zhyi"});

        graph = PinyinEncoder::parseUserPinyin("xianguaoyige", &profile,
                                               PinyinFuzzyFlag::Correction);
        dfs(graph, {"xiang", "uao", "yi", "ge"});
        dfs(graph, {"xian", "gu", "ao", "yi", "ge"});

        graph = PinyinEncoder::parseUserPinyin("suang", &profile,
                                               PinyinFuzzyFlag::Correction);
        dfs(graph, {"suan", "g"});

        graph = PinyinEncoder::parseUserPinyin(
            "to", &profile,
            {PinyinFuzzyFlag::PartialFinal, PinyinFuzzyFlag::InnerShort});
        dfs(graph, {"to"});
        graph = PinyinEncoder::parseUserPinyin(
            "ton", &profile,
            {PinyinFuzzyFlag::PartialFinal, PinyinFuzzyFlag::InnerShort});
        dfs(graph, {"ton"});
        graph = PinyinEncoder::parseUserPinyin("to", &profile,
                                               PinyinFuzzyFlag::InnerShort);
        dfs(graph, {"t", "o"});
        graph = PinyinEncoder::parseUserPinyin(
            "xiana", &profile,
            {PinyinFuzzyFlag::PartialFinal, PinyinFuzzyFlag::InnerShort});
        dfs(graph, {"xian", "a"});
        dfs(graph, {"xia", "na"});
        dfs(graph, {"xi", "a", "na"});
    }

    {
        ShuangpinProfile sp(ShuangpinBuiltinProfile::Xiaohe);
        PinyinCorrectionProfile profile(BuiltinPinyinCorrectionProfile::Qwerty);

        auto graph = PinyinEncoder::parseUserShuangpin(
            "xnqiee", sp, PinyinFuzzyFlag::Correction);
        dfs(graph, {"xn", "qi", "ee"});
        graph = PinyinEncoder::parseUserShuangpin("znwiee", sp,
                                                  PinyinFuzzyFlag::Correction);
        dfs(graph, {"z", "nw", "ie", "e"});

        graph = PinyinEncoder::parseUserShuangpin("wokeyityxxboli", sp,
                                                  PinyinFuzzyFlag::Correction);
        dfs(graph, {"wo", "ke", "yi", "ty", "xx", "bo", "li"});
        graph = PinyinEncoder::parseUserShuangpin("wokeyityxzboli", sp,
                                                  PinyinFuzzyFlag::Correction);
        dfs(graph, {"wo", "ke", "yi", "ty", "x", "z", "bo", "li"});
    }


    {
        const auto typo = PinyinFuzzyFlags{PinyinFuzzyFlag::TypoCorrection};
        checkTypo("nni", typo, {"ni:repeat", "nin:swap"});
        checkTypo("nnni", typo, {"ni:repeat"});
        checkTypo("shag", typo, {"shang:insert"});
        checkTypo("in", typo, {"ni:swap"});
        checkTypo("shhang", typo, {"shang:repeat", "shuang:replace"});
        checkTypo("shab", typo, {"shan:replace"});
        checkTypo("hoo", typo,
                  {"hao:substitute", "hou:substitute", "huo:substitute"});
        checkTypo("gi", typo, {});
        checkTypo("", typo, {});
        checkTypo("NNI", typo, {});

        // Legitimate input must not produce edit-level corrections.
        checkTypo("jinn", typo, {"jin:repeat"});
        checkTypo("fann", typo, {"fan:repeat"});
        checkTypo("haoo", typo, {"hao:repeat"});
        checkTypo("fannao", typo, {});
        checkTypo("nhao", typo, {});
        checkTypo("womend", typo, {});
        checkTypo("llo", typo, {});
        checkTypo("xian", typo, {});
        checkTypo("nni", PinyinFuzzyFlags{PinyinFuzzyFlag::None}, {});

        check("aishangnni", typo, {"ai", "shang", "nni"});
        check("aishangnnni", typo, {"ai", "shang", "nnni"});
        check("nihooma", typo, {"ni", "hoo", "ma"});
        check("aishagni", typo, {"ai", "shag", "ni"});
        check("aishangin", typo, {"ai", "shang", "in"});
        check("shab", typo, {"shab"});
        check("aishhangni", typo, {"ai", "shhang", "ni"});
        check("fannao", typo, {"fan", "nao"});
        check("jinni", typo, {"jin", "ni"});
        check("hello", typo, {"he", "l", "lo"});
        check("xi'an", typo, {"xi", "'", "an"});
        check("nhao", typo, {"n", "hao"});
        check("womend", typo, {"wo", "men", "d"});

        auto fannaoGraph = PinyinEncoder::parseUserPinyin("fannao", typo);
        FCITX_ASSERT(!hasPath(fannaoGraph, {"fa", "nna", "o"}))
            << "fannao must not be typo-corrected across a syllable boundary";
        auto helloGraph = PinyinEncoder::parseUserPinyin("hello", typo);
        FCITX_ASSERT(!hasPath(helloGraph, {"he", "llo"}))
            << "hello must not be typo-corrected";
        auto jinniGraph = PinyinEncoder::parseUserPinyin("jinni", typo);
        FCITX_ASSERT(!hasPath(jinniGraph, {"jinn", "i"}))
            << "jinni must not be typo-corrected";

        auto emptyGraph = PinyinEncoder::parseUserPinyin("", typo);
        FCITX_ASSERT(emptyGraph.checkGraph());
        auto upperGraph =
            PinyinEncoder::parseUserPinyin("AISHANGNNI", typo);
        FCITX_ASSERT(upperGraph.checkGraph());

        // Length limit: input length 64 still gets a typo edge, 65 does not.
        const std::string atLimit = "nni" + std::string(61, 'a');
        const std::string overLimit = "nni" + std::string(62, 'a');
        auto atLimitGraph = PinyinEncoder::parseUserPinyin(atLimit, typo);
        auto overLimitGraph = PinyinEncoder::parseUserPinyin(overLimit, typo);
        FCITX_ASSERT(atLimitGraph.checkGraph());
        FCITX_ASSERT(overLimitGraph.checkGraph());
        FCITX_ASSERT(hasEdge(atLimitGraph, 0, 3));
        FCITX_ASSERT(!hasEdge(overLimitGraph, 0, 3));

        // Edge limit: "hon" repeated 21 times would create more than 32
        // typo edges, but the parser must stop at exactly 32.
        std::string maxEdgeInput;
        for (int i = 0; i < 21; ++i) {
            maxEdgeInput += "hon";
        }
        auto maxEdgeGraph = PinyinEncoder::parseUserPinyin(maxEdgeInput, typo);
        FCITX_ASSERT(maxEdgeGraph.checkGraph());
        FCITX_ASSERT(countTypoEdges(maxEdgeGraph, typo) == 32)
            << countTypoEdges(maxEdgeGraph, typo);

        // M2.2: DeleteLetter is a single edit controlled by TypoCorrection.
        checkTypo("shabng", typo, {"shang:delete-letter"});
        checkTypo("haoo", typo, {"hao:repeat"});
        checkTypo("nhao", typo, {});
        checkTypo("nihao", typo, {});
        checkTypo("bani", typo, {});
        checkTypo("sihang", typo, {});
        checkTypo("beijin", typo, {});

        // The option bit alone is neither a typo marker nor an enabler.
        const auto twoEditOnly = PinyinFuzzyFlags{
            PinyinFuzzyFlag::TypoCorrectionTwoEdit};
        FCITX_ASSERT(!isTypoCorrection(twoEditOnly));
        FCITX_ASSERT(typoCorrectionType(twoEditOnly) ==
                     PinyinTypoCorrectionType::None);
        checkTypo("shabng", twoEditOnly, {});
        checkTypo("nni", twoEditOnly, {});

        const auto deleteLetterFlags =
            typoCorrectionFlags(PinyinTypoCorrectionType::DeleteLetter);
        FCITX_ASSERT(isTypoCorrection(deleteLetterFlags));
        FCITX_ASSERT(typoCorrectionType(deleteLetterFlags) ==
                     PinyinTypoCorrectionType::DeleteLetter);
        FCITX_ASSERT(typoCorrectionCostFactor(
                         PinyinTypoCorrectionType::DeleteLetter) ==
                     PINYIN_TYPO_CORRECTION_COST_FACTOR);

        // DeleteLetter produces a single correction edge for shabng, while
        // already-parseable sequences must not get a DeleteLetter edge.
        auto shabngGraph = PinyinEncoder::parseUserPinyin("shabng", typo);
        FCITX_ASSERT(hasEdge(shabngGraph, 0, 6));
        for (std::string_view exact :
             {"nihao", "bani", "nhao", "sihang", "beijin"}) {
            auto graph = PinyinEncoder::parseUserPinyin(
                std::string(exact), typo);
            FCITX_ASSERT(!hasEdge(graph, 0, exact.size()))
                << exact << " must not get a whole-input typo edge";
        }
        // haoo/nihaoo keep RepeatDelete (haoo -> hao) and stay typo-free
        // for the already parseable full input.
        auto nihaooGraph = PinyinEncoder::parseUserPinyin("nihaoo", typo);
        FCITX_ASSERT(hasEdge(nihaooGraph, 2, 6));
        FCITX_ASSERT(!hasEdge(nihaooGraph, 0, 6));

        // M2.2: two edits across separate fragments are only generated when
        // TypoCorrectionTwoEdit is enabled. "in" is not strictly parseable
        // (a fragment starting with i/u/v is rejected without Letter), so the
        // nni edge needs a remaining edit budget of one.
        const auto twoEdit =
            typo | PinyinFuzzyFlag::TypoCorrectionTwoEdit;
        auto nniSingleGraph = PinyinEncoder::parseUserPinyin("nniin", typo);
        FCITX_ASSERT(!hasPath(nniSingleGraph, {"nni", "in"}));
        auto nniTwoGraph = PinyinEncoder::parseUserPinyin("nniin", twoEdit);
        FCITX_ASSERT(hasPath(nniTwoGraph, {"nni", "in"}));
        auto nnihoomaTwo = PinyinEncoder::parseUserPinyin("nnihooma", twoEdit);
        FCITX_ASSERT(hasPath(nnihoomaTwo, {"nni", "hoo", "ma"}));
        // Rescue edges (valid complete syllables swallowed by a longer fuzzy
        // match) do not consume an edit and must still appear after the
        // two-edit budget is exhausted.
        auto budgetGraph =
            PinyinEncoder::parseUserPinyin("inninnxian", twoEdit);
        FCITX_ASSERT(hasEdge(budgetGraph, 6, 8));
        FCITX_ASSERT(hasEdge(budgetGraph, 6, 9));
        FCITX_ASSERT(hasPath(budgetGraph, {"inn", "inn", "xi", "an"}));

        // TwoEdit=false must keep M2.1's conservative exactCovered behavior
        // with the Android-like fuzzy set: the fuzzy "nnih" edge blocks the
        // hoo correction at position 3 until TwoEdit is enabled.
        const PinyinFuzzyFlags androidFlags{
            PinyinFuzzyFlag::VE_UE, PinyinFuzzyFlag::CommonTypo,
            PinyinFuzzyFlag::AdvancedTypo, PinyinFuzzyFlag::Letter,
            PinyinFuzzyFlag::Inner, PinyinFuzzyFlag::InnerShort,
            PinyinFuzzyFlag::TypoCorrection, PinyinFuzzyFlag::Correction};
        PinyinCorrectionProfile profile(
            BuiltinPinyinCorrectionProfile::Qwerty);
        auto defaultAndroid = PinyinEncoder::parseUserPinyin(
            "nnihooma", &profile, androidFlags);
        FCITX_ASSERT(!hasEdge(defaultAndroid, 3, 6));
        auto twoAndroid = PinyinEncoder::parseUserPinyin(
            "nnihooma", &profile,
            androidFlags | PinyinFuzzyFlag::TypoCorrectionTwoEdit);
        FCITX_ASSERT(hasEdge(twoAndroid, 3, 6));
        auto shTwoGraph = PinyinEncoder::parseUserPinyin("shhangnni", twoEdit);
        FCITX_ASSERT(hasPath(shTwoGraph, {"shhang", "nni"}));
        checkTypo("shabng", twoEdit, {"shang:delete-letter"});

        // A legitimate exact sequence is kept intact under two-edit mode.
        auto beijinTwo = PinyinEncoder::parseUserPinyin("beijin", twoEdit);
        FCITX_ASSERT(hasPath(beijinTwo, {"bei", "jin"}));
        FCITX_ASSERT(!hasEdge(beijinTwo, 0, 6));
    }

    return 0;
}
