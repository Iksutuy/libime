/*
 * SPDX-FileCopyrightText: 2017-2017 CSSlayer <wengxt@gmail.com>
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "pinyincontext.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <functional>
#include <iterator>
#include <limits>
#include <list>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <boost/container_hash/hash.hpp>
#include <fcitx-utils/charutils.h>
#include <fcitx-utils/inputbuffer.h>
#include <fcitx-utils/keysym.h>
#include <fcitx-utils/log.h>
#include <fcitx-utils/macros.h>
#include <fcitx-utils/signals.h>
#include <fcitx-utils/stringutils.h>
#include <fcitx-utils/utf8.h>
#include "libime/core/historybigram.h"
#include "libime/core/inputbuffer.h"
#include "libime/core/languagemodel.h"
#include "libime/core/lattice.h"
#include "libime/core/segmentgraph.h"
#include "libime/core/userlanguagemodel.h"
#include "libime/pinyin/constants.h"
#include "pinyindecoder.h"
#include "pinyindecoder_p.h"
#include "pinyinencoder.h"
#include "pinyinime.h"
#include "pinyinmatchstate.h"

namespace libime {

namespace {
enum class LearnWordResult {
    Normal,  /// word is consisted all from regular word from dict.
    Custom,  /// word is consisted with custom word (e.g. symbol replacement).
    Ignored, /// not learned as word.
};

enum class SelectedPinyinType {
    Normal,
    Custom,
    Separator,
};

// Get encoded full pinyin.
std::string sentenceEncodedFullPinyin(const SentenceResult &candidate) {
    std::string pinyin;
    size_t length = 0;
    for (const auto &node : candidate.sentence()) {
        if (!node->as<PinyinLatticeNode>().encodedPinyin().empty()) {
            length += node->as<PinyinLatticeNode>().encodedPinyin().size();
        }
    }
    pinyin.reserve(length);
    for (const auto &node : candidate.sentence()) {
        if (!node->as<PinyinLatticeNode>().encodedPinyin().empty()) {
            pinyin += node->as<PinyinLatticeNode>().encodedPinyin();
        }
    }
    return pinyin;
}

size_t candidateSelectTo(const SentenceResult &candidate) {
    return candidate.sentence().empty()
               ? 0
               : candidate.sentence().back()->to()->index();
}

struct SelectedPinyin {
    SelectedPinyin(size_t s, PinyinWordNode word, SelectedPinyinType type,
                   bool typo = false)
        : offset_(s), word_(std::move(word)), type_(type), typo_(typo) {}

    const std::string &encodedPinyin() const { return word_.encodedPinyin(); }

    size_t offset_;
    PinyinWordNode word_;
    SelectedPinyinType type_;
    bool typo_ = false;
};

// Normalize raw input for typo alias memory: lower-case ASCII letters and
// apostrophes only. Returns empty when the input contains anything else.
std::string normalizeAliasRaw(std::string_view input) {
    std::string raw;
    raw.reserve(input.size());
    bool hasLetter = false;
    for (char c : input) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
        if ((c >= 'a' && c <= 'z') || c == '\'') {
            hasLetter = hasLetter || c != '\'';
            raw.push_back(c);
        } else {
            return {};
        }
    }
    return hasLetter ? raw : std::string{};
}

// Whether one parsed segment is a complete pinyin syllable (not an
// initial-only abbreviation) or only separator apostrophes.
bool isCompletePinyinSegment(std::string_view segment) {
    if (segment.empty()) {
        return false;
    }
    const bool onlySeparators =
        std::all_of(segment.begin(), segment.end(),
                    [](char c) { return c == '\''; });
    if (onlySeparators) {
        return true;
    }
    const auto syllables =
        PinyinEncoder::stringToSyllables(segment, PinyinFuzzyFlag::None);
    for (const auto &[initial, finals] : syllables) {
        for (const auto &[final, fuzzyFlags] : finals) {
            (void)fuzzyFlags;
            if (initial != PinyinInitial::Invalid &&
                final != PinyinFinal::Invalid &&
                final != PinyinFinal::Zero) {
                return true;
            }
        }
    }
    return false;
}

// Input is a complete sequence of full pinyin syllables (plain parse, no
// fuzzy flags, no Letter/TypoCorrection). Legal inputs must not be recorded as
// typo aliases.
bool isCompletePinyinInput(std::string_view input) {
    if (input.empty()) {
        return false;
    }
    for (char c : input) {
        if (!(c == '\'' || (c >= 'a' && c <= 'z'))) {
            return false;
        }
    }
    const auto graph = PinyinEncoder::parseUserPinyin(std::string(input),
                                                      PinyinFuzzyFlag::None);
    if (!graph.checkGraph()) {
        return false;
    }
    std::vector<bool> reachable(graph.size() + 1, false);
    reachable[0] = true;
    for (size_t i = 0; i < graph.size(); ++i) {
        if (!reachable[i]) {
            continue;
        }
        const auto *node = graph.getNode(i);
        if (!node) {
            continue;
        }
        for (const auto &next : node->nexts()) {
            if (reachable[next.index()]) {
                continue;
            }
            if (isCompletePinyinSegment(graph.segment(i, next.index()))) {
                reachable[next.index()] = true;
            }
        }
    }
    return reachable[graph.size()];
}

// Encoded pinyin is a sequence of (initial, final) byte pairs. Validate the
// pair count, both ranges and the initial/final combination so a malformed
// even-length value is not treated as complete pinyin.
bool isCompleteEncodedPinyin(std::string_view encoded) {
    if (encoded.empty() || encoded.size() % 2 != 0) {
        return false;
    }
    for (size_t i = 0; i < encoded.size(); i += 2) {
        if (!PinyinEncoder::isValidInitial(encoded[i]) ||
            !PinyinEncoder::isValidFinal(encoded[i + 1])) {
            return false;
        }
        const auto initial = static_cast<PinyinInitial>(encoded[i]);
        const auto final = static_cast<PinyinFinal>(encoded[i + 1]);
        if (!PinyinEncoder::isValidInitialFinal(initial, final)) {
            return false;
        }
    }
    return true;
}

struct CandidateDedupByPinyin {
    std::string text_;
    std::string fullPinyin_;

    bool operator==(const CandidateDedupByPinyin &other) const {
        return text_ == other.text_ && fullPinyin_ == other.fullPinyin_;
    }
};

struct CandidateDedupByPinyinHash {
    size_t operator()(const CandidateDedupByPinyin &key) const {
        size_t seed = std::hash<std::string>()(key.text_);
        boost::hash_combine(seed, std::hash<std::string>()(key.fullPinyin_));
        return seed;
    }
};

CandidateDedupByPinyin candidateDedupByPinyin(const SentenceResult &candidate) {
    return {.text_ = candidate.toString(),
            .fullPinyin_ = sentenceEncodedFullPinyin(candidate)};
}

struct CandidateDedupBySelectRange {
    std::string text_;
    std::string end_;

    bool operator==(const CandidateDedupBySelectRange &other) const {
        return text_ == other.text_ && end_ == other.end_;
    }
};

struct CandidateDedupBySelectRangeHash {
    size_t operator()(const CandidateDedupBySelectRange &key) const {
        size_t seed = std::hash<std::string>()(key.text_);
        boost::hash_combine(seed, std::hash<std::string>()(key.end_));
        return seed;
    }
};

CandidateDedupBySelectRange
candidateDedupBySelectRange(const SentenceResult &candidate) {
    return {.text_ = candidate.toString(),
            .end_ = std::to_string(candidateSelectTo(candidate))};
}

bool hasCorrection(const SentenceResult &candidate) {
    return std::ranges::any_of(
        candidate.sentence(), [](const LatticeNode *node) {
            return node->as<PinyinLatticeNode>().isCorrection();
        });
}

constexpr size_t maxTypoCorrectionCandidatesPerInput = 64;

size_t maxTypoCorrections(PinyinFuzzyFlags flags) {
    return flags.test(PinyinFuzzyFlag::TypoCorrectionTwoEdit) ? 2 : 1;
}

bool hasTypoCorrection(const SentenceResult &candidate) {
    return std::ranges::any_of(
        candidate.sentence(), [](const LatticeNode *node) {
            const auto &pinyinNode = node->as<PinyinLatticeNode>();
            return pinyinNode.typoCorrectionType() !=
                       PinyinTypoCorrectionType::None ||
                   pinyinNode.typoCorrectionCount() > 0;
        });
}

struct TypoCorrectionStats {
    size_t edits = 0;
    size_t nodes = 0;
};

TypoCorrectionStats typoCorrectionStats(const SentenceResult &candidate) {
    TypoCorrectionStats stats;
    for (const auto *node : candidate.sentence()) {
        const auto &pinyinNode = node->as<PinyinLatticeNode>();
        const size_t nodeEdits =
            pinyinNode.typoCorrectionCount() != 0
                ? pinyinNode.typoCorrectionCount()
                : (pinyinNode.typoCorrectionType() !=
                           PinyinTypoCorrectionType::None
                       ? 1
                       : 0);
        if (nodeEdits == 0) {
            continue;
        }
        ++stats.nodes;
        stats.edits += nodeEdits;
    }
    return stats;
}

// The dictionary applies the second-edit surcharge per matched word path.
// When two edits fall on different word nodes in one sentence, apply the
// missing surcharge once so the total edit cost stays consistent.
void applyCrossNodeTypoEditSurcharge(SentenceResult &candidate) {
    const auto stats = typoCorrectionStats(candidate);
    if (stats.nodes > 1) {
        candidate.adjustScore(
            static_cast<float>(stats.nodes - 1) *
            PINYIN_TYPO_SECOND_EDIT_EXTRA_COST_FACTOR * std::log10(0.5F));
    }
}

} // namespace

class PinyinContextPrivate : public fcitx::QPtrHolder<PinyinContext> {
public:
    PinyinContextPrivate(PinyinContext *q, PinyinIME *ime)
        : QPtrHolder(q), ime_(ime), matchState_(q) {}

    std::vector<std::vector<SelectedPinyin>> selected_;

    bool sp_ = false;
    int maxSentenceLength_ = -1;
    PinyinIME *ime_;
    SegmentGraph segs_;
    Lattice lattice_;
    PinyinMatchState matchState_;
    std::vector<SentenceResult> candidates_;
    std::unordered_set<std::string> candidatesSet_;
    mutable bool candidatesToCursorNeedUpdate_ = true;
    mutable std::vector<SentenceResult> candidatesToCursor_;
    mutable std::unordered_set<std::string> candidatesToCursorSet_;
    std::vector<fcitx::ScopedConnection> conn_;
    std::list<PinyinWordNode> contextWords_;

    size_t alignCursorToNextSegment() const {
        FCITX_Q();
        auto currentCursor = q->cursor();
        auto start = q->selectedLength();
        if (currentCursor < start) {
            return start;
        }
        while (!segs_.getNode(currentCursor - start) &&
               currentCursor < q->size()) {
            currentCursor += 1;
        }
        return currentCursor;
    }

    bool needCandidatesToCursor() const {
        FCITX_Q();
        if (q->cursor() == q->selectedLength()) {
            return false;
        }

        return alignCursorToNextSegment() != q->size();
    }

    void clearCandidates() {
        candidates_.clear();
        candidatesToCursor_.clear();
        candidatesToCursorNeedUpdate_ = false;
        candidatesSet_.clear();
        candidatesToCursorSet_.clear();
    }

    void updateCandidatesToCursor() const {
        FCITX_Q();
        if (!candidatesToCursorNeedUpdate_) {
            return;
        }
        candidatesToCursorNeedUpdate_ = false;
        candidatesToCursor_.clear();
        candidatesToCursorSet_.clear();

        std::unordered_map<CandidateDedupByPinyin, size_t,
                           CandidateDedupByPinyinHash>
            duplicateByPinyin;
        // Tracks candidates copied from candidates_ that may already carry the
        // memory boost applied in update(). Such entries are not boosted again
        // here, so a hot enable/disable of memory stays consistent with
        // candidates_ and sentence().
        std::vector<char> preBoosted;
        auto insertCandidate = [this, &duplicateByPinyin,
                                &preBoosted](SentenceResult candidate,
                                             bool alreadyBoosted) {
            if (!alreadyBoosted) {
                // Candidates copied from candidates_ already carry the
                // cross-node edit surcharge applied in update().
                applyCrossNodeTypoEditSurcharge(candidate);
            }
            auto byPinyin = candidateDedupByPinyin(candidate);
            auto byPinyinIter = duplicateByPinyin.find(byPinyin);
            if (byPinyinIter != duplicateByPinyin.end()) {
                auto &oldCandidate = candidatesToCursor_[byPinyinIter->second];
                if (std::make_tuple(candidateSelectTo(candidate),
                                    candidate.score()) >
                    std::make_tuple(candidateSelectTo(oldCandidate),
                                    oldCandidate.score())) {
                    oldCandidate = std::move(candidate);
                    preBoosted[byPinyinIter->second] =
                        alreadyBoosted ? 1 : 0;
                }
                return;
            }

            candidatesToCursor_.push_back(std::move(candidate));
            preBoosted.push_back(alreadyBoosted ? 1 : 0);
            duplicateByPinyin.emplace(byPinyin, candidatesToCursor_.size() - 1);
            candidatesToCursorSet_.insert(std::move(byPinyin.text_));
        };

        auto start = q->selectedLength();
        auto currentCursor = alignCursorToNextSegment();
        // Poke best sentence from lattice, ignore nbest option for now.
        auto nodeRange = lattice_.nodes(&segs_.node(currentCursor - start));
        if (!nodeRange.empty()) {
            insertCandidate(nodeRange.front().toSentenceResult(), false);
        }
        for (const auto &candidate : candidates_) {
            const auto &sentence = candidate.sentence();
            if (sentence.size() == 1) {
                if (candidateSelectTo(candidate) + start > currentCursor) {
                    continue;
                }
                // Single-word candidates are copied from candidates_ and may
                // already carry the boost applied in update().
                insertCandidate(candidate, true);
            } else if (sentence.size() > 1) {
                auto newSentence = sentence;
                while (!newSentence.empty() &&
                       newSentence.back()->to()->index() + start >
                           currentCursor) {
                    newSentence.pop_back();
                }
                if (!newSentence.empty()) {
                    const auto score = newSentence.back()->score();
                    SentenceResult partial(std::move(newSentence), score);
                    insertCandidate(std::move(partial), false);
                }
            }
        }

        std::unordered_set<CandidateDedupBySelectRange,
                           CandidateDedupBySelectRangeHash>
            duplicateByRange;
        size_t write = 0;
        size_t cursorTypoCandidates = 0;
        const size_t beforeWrite = candidatesToCursor_.size();
        for (size_t i = 0; i < candidatesToCursor_.size(); ++i) {
            auto &candidate = candidatesToCursor_[i];
            const bool duplicate =
                !duplicateByRange
                     .insert(candidateDedupBySelectRange(candidate))
                     .second;
            if (duplicate && hasCorrection(candidate)) {
                continue;
            }
            if (hasTypoCorrection(candidate) &&
                ++cursorTypoCandidates >
                    maxTypoCorrectionCandidatesPerInput) {
                continue;
            }
            if (write != i) {
                candidatesToCursor_[write] = std::move(candidate);
                preBoosted[write] = preBoosted[i];
            }
            ++write;
        }
        candidatesToCursor_.resize(write);
        preBoosted.resize(write);
        if (candidatesToCursor_.size() != beforeWrite) {
            // Keep the cursor candidate set in sync after range-dedup and the
            // per-input typo candidate cap removed entries.
            candidatesToCursorSet_.clear();
            for (const auto &candidate : candidatesToCursor_) {
                candidatesToCursorSet_.insert(candidate.toString());
            }
        }

        // Apply the same memory boost to the lattice best sentence and
        // partial sentences. Do not re-sort across tiers here: the insertion
        // order already keeps the best sentence / partial sentences ahead of
        // word candidates, so boosting must not let a short word jump over a
        // complete sentence. Full-input candidates are sorted in update().
        const auto &selectionMemory = ime_->selectionMemory();
        const auto &typoAliasMemory = ime_->typoAliasMemory();
        const bool selectionEnabled = selectionMemory.enabled();
        const bool aliasEnabled = typoAliasMemory.enabled();
        if ((selectionEnabled || aliasEnabled) && !candidatesToCursor_.empty()) {
            const auto memoryStart = std::chrono::steady_clock::now();
            const auto now = std::chrono::system_clock::now();
            std::string aliasRaw;
            if (aliasEnabled && !sp_) {
                aliasRaw = normalizeAliasRaw(q->userInput());
            }
            size_t memoryHits = 0;
            size_t selectionHits = 0;
            size_t aliasHits = 0;
            for (size_t i = 0; i < candidatesToCursor_.size(); ++i) {
                if (preBoosted[i]) {
                    continue;
                }
                auto &candidate = candidatesToCursor_[i];
                const auto text = candidate.toString();
                if (text.empty()) {
                    continue;
                }
                const auto pinyin = q->candidateFullPinyin(candidate);
                if (pinyin.empty()) {
                    continue;
                }
                float boost = 0.0F;
                if (selectionEnabled) {
                    const float value =
                        selectionMemory.boost(text, pinyin, now);
                    if (value > 0.0F) {
                        ++selectionHits;
                        boost = std::max(boost, value);
                    }
                }
                if (!aliasRaw.empty()) {
                    const float value = typoAliasMemory.boost(
                        aliasRaw, text, pinyin, now);
                    if (value > 0.0F) {
                        ++aliasHits;
                        boost = std::max(boost, value);
                    }
                }
                if (boost > 0.0F) {
                    candidate.adjustScore(boost);
                    ++memoryHits;
                }
            }
            if (memoryHits > 0) {
                const auto elapsedMs =
                    std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - memoryStart)
                        .count();
                FCITX_INFO()
                    << "Pinyin memory boost (cursor): selectionHits="
                    << selectionHits << " typoAliasHits=" << aliasHits
                    << " candidates=" << candidatesToCursor_.size()
                    << " minCount=" << UserSelectionMemory::MinBoostCount
                    << " elapsedMs=" << elapsedMs;
            }
        }

    }

    template <typename FillSentence>
    void selectHelper(const FillSentence &fillSentence) {
        FCITX_Q();
        selected_.emplace_back();

        auto &selection = selected_.back();
        fillSentence(selection);
        // add some special code for handling separator at the end
        auto remain =
            std::string_view(q->userInput()).substr(q->selectedLength());
        if (!remain.empty()) {
            if (std::all_of(remain.begin(), remain.end(),
                            [](char c) { return c == '\''; })) {
                selection.emplace_back(q->size(), PinyinWordNode({}, 0),
                                       SelectedPinyinType::Separator);
            }
        }

        q->update();
    }

    void select(const SentenceResult &sentence) {
        FCITX_Q();
        auto offset = q->selectedLength();
        selectHelper([offset, &sentence,
                      this](std::vector<SelectedPinyin> &selection) {
            for (const auto &p : sentence.sentence()) {
                selection.emplace_back(
                    offset + p->to()->index(),
                    PinyinWordNode{
                        {p->word(), p->as<PinyinLatticeNode>().encodedPinyin()},
                        ime_->model()->index(p->word())},
                    SelectedPinyinType::Normal,
                    p->as<PinyinLatticeNode>().typoCorrectionType() !=
                        PinyinTypoCorrectionType::None);
            }
        });
    }

    void selectCustom(size_t inputLength, std::string_view segment,
                      std::string_view encodedPinyin) {
        FCITX_Q();
        auto offset = q->selectedLength();
        selectHelper([this, offset, &segment, inputLength,
                      &encodedPinyin](std::vector<SelectedPinyin> &selection) {
            auto index = ime_->model()->index(segment);
            selection.emplace_back(
                offset + inputLength,
                PinyinWordNode{{segment, encodedPinyin}, index},
                SelectedPinyinType::Custom);
        });
    }

    std::tuple<LearnWordResult, std::string> learnWord() {
        std::string ss;
        std::string pinyin;
        if (selected_.empty()) {
            return {LearnWordResult::Ignored, ""};
        }
        // don't learn existing word.
        if (selected_.size() == 1 && selected_[0].size() == 1) {
            return {LearnWordResult::Ignored, ""};
        }
        // Validate the learning word.
        // All single || custom || length <= 4
        bool hasCustom = false;
        size_t totalPinyinLength = 0;
        bool isAllSingleWord = true;
        for (auto &s : selected_) {
            isAllSingleWord =
                isAllSingleWord &&
                (s.empty() || (s.size() == 1 &&
                               (s[0].type_ == SelectedPinyinType::Separator ||
                                s[0].encodedPinyin().size() == 2)));
            for (auto &item : s) {
                if (item.type_ == SelectedPinyinType::Separator) {
                    continue;
                }
                if (item.type_ == SelectedPinyinType::Custom) {
                    hasCustom = true;
                }
                // We can't learn non pinyin word.
                if (item.encodedPinyin().empty() ||
                    item.encodedPinyin().size() % 2 != 0) {
                    return {LearnWordResult::Ignored, ""};
                }
                totalPinyinLength += item.encodedPinyin().size() / 2;
            }
        }

        FCITX_Q();
        if (!hasCustom) {
            if ((!isAllSingleWord && totalPinyinLength > 4)) {
                return {LearnWordResult::Ignored, ""};
            }
            if (ime_->model()->containsNonUnigram(q->selectedWords())) {
                return {LearnWordResult::Ignored, ""};
            }
        }

        for (auto &s : selected_) {
            for (auto &item : s) {
                if (item.type_ == SelectedPinyinType::Separator) {
                    continue;
                }
                assert(!item.encodedPinyin().empty());
                assert(item.encodedPinyin().size() % 2 == 0);
                ss += item.word_.word();
                if (!pinyin.empty()) {
                    pinyin.push_back('\'');
                }
                pinyin += PinyinEncoder::decodeFullPinyin(item.encodedPinyin());
            }
        }

        if (auto opt = ime_->dict()->lookupWord(PinyinDictionary::UserDict,
                                                pinyin, ss)) {
            return {LearnWordResult::Ignored, ""};
        }

        ime_->dict()->addWord(PinyinDictionary::UserDict, pinyin, ss,
                              hasCustom ? -1 : 0);

        auto encodedPinyin = PinyinEncoder::encodeFullPinyinWithFlags(
            pinyin, PinyinFuzzyFlag::VE_UE);

        return {hasCustom ? LearnWordResult::Custom : LearnWordResult::Normal,
                std::string(encodedPinyin.data(), encodedPinyin.size())};
    }
};

void matchPinyinCase(std::string_view ref, std::string &actualPinyin) {
    if (ref.size() != fcitx::utf8::length(actualPinyin)) {
        return;
    }

    auto iter = fcitx::utf8::MakeUTF8CharIterator(actualPinyin.begin(),
                                                  actualPinyin.end());
    for (size_t i = 0; i < ref.size(); ++i, ++iter) {
        if (fcitx::charutils::isupper(ref[i])) {
            auto charRange = iter.charRange();
            if (iter.charLength() == 1 &&
                fcitx::charutils::islower(iter.view()[0])) {
                *charRange.first = fcitx::charutils::toupper(*charRange.first);
            } else if (*iter == 0x00fc) {
                *charRange.first = 0xc3;
                *std::next(charRange.first) = 0x9c;
            }
        }
    }
}

PinyinContext::PinyinContext(PinyinIME *ime)
    : InputBuffer(fcitx::InputBufferOption::AsciiOnly),
      d_ptr(std::make_unique<PinyinContextPrivate>(this, ime)) {
    FCITX_D();
    d->conn_.emplace_back(
        ime->connect<PinyinIME::optionChanged>([this]() { clear(); }));
    d->conn_.emplace_back(
        ime->dict()->connect<PinyinDictionary::dictionaryChanged>(
            [this](size_t) {
                FCITX_D();
                d->matchState_.clear();
            }));
}

PinyinContext::~PinyinContext() {}

void PinyinContext::setUseShuangpin(bool sp) {
    FCITX_D();
    d->sp_ = sp;
    d->matchState_.clear();
}

bool PinyinContext::useShuangpin() const {
    FCITX_D();
    return d->sp_;
}

void PinyinContext::setMaxSentenceLength(int length) {
    FCITX_D();
    d->maxSentenceLength_ = length;
    d->matchState_.clear();
}

int PinyinContext::maxSentenceLength() const {
    FCITX_D();
    return d->maxSentenceLength_;
}

bool PinyinContext::typeImpl(const char *s, size_t length) {
    FCITX_D();
    if (d->maxSentenceLength_ > 0 && !d->candidates_.empty()) {
        auto size = 0;
        for (const auto &s : d->candidates_[0].sentence()) {
            // This is pinyin length + 1
            auto segLength = s->path().size();
            size +=
                std::max(static_cast<decltype(segLength)>(1), segLength) - 1;
        }
        if (size > d->maxSentenceLength_) {
            return false;
        }
    }
    auto changed = cancelTill(cursor());
    changed = InputBuffer::typeImpl(s, length) || changed;
    if (changed) {
        update();
    }
    return changed;
}

void PinyinContext::erase(size_t from, size_t to) {
    if (from == to) {
        return;
    }

    // check if erase everything
    if (from == 0 && to >= size()) {
        FCITX_D();
        d->clearCandidates();
        d->selected_.clear();
        d->lattice_.clear();
        d->matchState_.clear();
        d->segs_ = SegmentGraph();
    } else {
        cancelTill(from);
    }
    InputBuffer::erase(from, to);

    if (!empty()) {
        update();
    }
}

void PinyinContext::setCursor(size_t pos) {
    FCITX_D();
    auto oldCursor = cursor();
    auto cancelled = cancelTill(pos);
    InputBuffer::setCursor(pos);
    if (cancelled) {
        update();
    } else {
        if (cursor() != oldCursor) {
            d->candidatesToCursorNeedUpdate_ = true;
        }
    }
}

int PinyinContext::pinyinBeforeCursor() const {
    FCITX_D();
    auto len = selectedLength();
    auto c = cursor();
    if (c < len) {
        return -1;
    }
    c -= len;
    if (!d->candidates_.empty()) {
        for (const auto &s : d->candidates_[0].sentence()) {
            for (auto iter = s->path().begin(),
                      end = std::prev(s->path().end());
                 iter < end; iter++) {
                auto from = (*iter)->index();
                auto to = (*std::next(iter))->index();
                if (to >= c) {
                    return from + len;
                }
            }
        }
    }
    return -1;
}

int PinyinContext::pinyinAfterCursor() const {
    FCITX_D();
    auto len = selectedLength();
    auto c = cursor();
    if (c < len) {
        return -1;
    }
    c -= len;
    if (!d->candidates_.empty()) {
        for (const auto &s : d->candidates_[0].sentence()) {
            for (auto iter = s->path().begin(),
                      end = std::prev(s->path().end());
                 iter < end; iter++) {
                auto to = (*std::next(iter))->index();
                if (to > c) {
                    return to + len;
                }
            }
        }
    }
    return -1;
}

const std::vector<SentenceResult> &PinyinContext::candidates() const {
    FCITX_D();
    return d->candidates_;
}

const std::unordered_set<std::string> &PinyinContext::candidateSet() const {
    FCITX_D();
    return d->candidatesSet_;
}

const std::vector<SentenceResult> &PinyinContext::candidatesToCursor() const {
    FCITX_D();
    if (!d->needCandidatesToCursor()) {
        return d->candidates_;
    }
    d->updateCandidatesToCursor();
    return d->candidatesToCursor_;
}

const std::unordered_set<std::string> &
PinyinContext::candidatesToCursorSet() const {
    FCITX_D();
    if (!d->needCandidatesToCursor()) {
        return d->candidatesSet_;
    }
    d->updateCandidatesToCursor();
    return d->candidatesToCursorSet_;
}

void PinyinContext::select(size_t idx) {
    FCITX_D();
    const auto &candidates = this->candidates();
    assert(idx < candidates.size());
    d->select(candidates[idx]);
}

void PinyinContext::selectCandidatesToCursor(size_t idx) {
    FCITX_D();
    const auto &candidates = this->candidatesToCursor();
    assert(idx < candidates.size());
    d->select(candidates[idx]);
}

void PinyinContext::selectCustom(size_t inputLength, std::string_view segment,
                                 std::string_view encodedPinyin) {
    FCITX_D();
    if (inputLength == 0 && selectedLength() + inputLength > size()) {
        throw std::out_of_range("Invalid input length");
    }
    if (encodedPinyin.size() % 2 != 0) {
        throw std::invalid_argument("Invalid encoded pinyin");
    }
    d->selectCustom(inputLength, segment, encodedPinyin);
}

bool PinyinContext::cancelTill(size_t pos) {
    bool cancelled = false;
    while (selectedLength() > pos) {
        cancel();
        cancelled = true;
    }
    return cancelled;
}

void PinyinContext::cancel() {
    FCITX_D();
    if (!d->selected_.empty()) {
        d->selected_.pop_back();

        // There is no point to reuse any existing matching state.
        // For example, cancel from (tao zi) tao zi to  tao zi tao zi.
        // Even if they share the same prefix, the start state won't be same.
        d->lattice_.clear();
        d->matchState_.clear();
        d->segs_ = SegmentGraph();
    }
    update();
}

State PinyinContext::state() const {
    FCITX_D();
    auto *model = d->ime_->model();
    State state = model->nullState();
    for (const auto &word : d->contextWords_) {
        State temp;
        model->score(state, word, temp);
        state = std::move(temp);
    }
    for (const auto &s : d->selected_) {
        for (const auto &item : s) {
            if (item.word_.word().empty()) {
                continue;
            }
            State temp;
            model->score(state, item.word_, temp);
            state = std::move(temp);
        }
    }
    return state;
}

void PinyinContext::update() {
    FCITX_D();
    const auto updateStart = std::chrono::steady_clock::now();
    if (empty()) {
        clear();
        return;
    }

    if (selected()) {
        d->clearCandidates();
    } else {
        size_t start = 0;
        State state = this->state();
        if (!d->selected_.empty()) {
            start = d->selected_.back().back().offset_;
        }
        SegmentGraph newGraph;
        if (auto spProfile = d->matchState_.shuangpinProfile()) {
            newGraph = PinyinEncoder::parseUserShuangpin(
                userInput().substr(start), *spProfile, d->ime_->fuzzyFlags());
        } else {
            newGraph = PinyinEncoder::parseUserPinyin(
                userInput().substr(start), d->ime_->correctionProfile().get(),
                d->ime_->fuzzyFlags());
        }
        d->segs_.merge(
            newGraph,
            [d](const std::unordered_set<const SegmentGraphNode *> &nodes) {
                d->lattice_.discardNode(nodes);
                d->matchState_.discardNode(nodes);
            });
        auto &graph = d->segs_;

        d->ime_->decoder()->decode(d->lattice_, d->segs_, d->ime_->nbest(),
                                   state, d->ime_->maxDistance(),
                                   d->ime_->minPath(), d->ime_->beamSize(),
                                   d->ime_->frameSize(), &d->matchState_);

        d->clearCandidates();

        // Add n-best result.
        for (size_t i = 0, e = d->lattice_.sentenceSize(); i < e; i++) {
            d->candidates_.push_back(d->lattice_.sentence(i));
        }

        const auto *bos = &graph.start();

        auto beginSize = d->candidates_.size();
        const auto distancePenalty =
            d->ime_->model()->unknownPenalty() / PINYIN_DISTANCE_PENALTY_FACTOR;
        std::vector<size_t> distances(graph.size() + 1, 0);
        for (size_t i = graph.size(); i > 0; i--) {
            const auto *graphNode = graph.getNode(i);
            if (!graphNode) {
                continue;
            }
            if (i < graph.size()) {
                const auto *next = graphNode->firstNext();
                assert(next);
                const auto nextIndex = next->index();
                assert(nextIndex > i && nextIndex <= graph.size());
                distances[i] = distances[nextIndex] + 1;
            }
            const auto adjust =
                static_cast<float>(distances[i]) * distancePenalty;

            float min = 0;
            float max = -std::numeric_limits<float>::max();

            // Enumerate over all the lattice node, if from == bos, this is
            // a dictionary word match.
            // Add all words that does not contain pinyin correction.
            for (const auto &latticeNode : d->lattice_.nodes(graphNode)) {
                if (latticeNode.from() == bos &&
                    !static_cast<const PinyinLatticeNode &>(latticeNode)
                         .isCorrection()) {
                    if (!d->ime_->model()->isNodeUnknown(latticeNode)) {
                        min = std::min(latticeNode.score(), min);
                        max = std::max(latticeNode.score(), max);
                    }
                    d->candidates_.push_back(
                        latticeNode.toSentenceResult(adjust));
                }
            }

            // Filter correction word based on score
            for (const auto &latticeNode : d->lattice_.nodes(graphNode)) {
                if (latticeNode.from() == bos &&
                    static_cast<const PinyinLatticeNode &>(latticeNode)
                        .isCorrection()) {
                    if ((latticeNode.score() > min &&
                         latticeNode.score() + d->ime_->maxDistance() > max) ||
                        static_cast<const PinyinLatticeNode &>(latticeNode)
                                .encodedPinyin()
                                .size() <= 2) {
                        d->candidates_.push_back(
                            latticeNode.toSentenceResult(adjust));
                    }
                }
            }

            // This part is the phrase that's constructable from lattice.
            for (const auto &latticeNode : d->lattice_.nodes(graphNode)) {
                if (latticeNode.from() != bos && latticeNode.score() > min &&
                    latticeNode.score() + d->ime_->maxDistance() > max &&
                    !static_cast<const PinyinLatticeNode &>(latticeNode)
                         .anyCorrectionOnPath()) {
                    d->candidates_.push_back(
                        latticeNode.toSentenceResult(adjust));
                }
            }
        }
        // Enforce the edit budget across the whole sentence, since each
        // matched word starts its own path and may carry edits.
        const size_t maxTypoEdits = maxTypoCorrections(d->ime_->fuzzyFlags());
        {
            const size_t total = d->candidates_.size();
            size_t newBeginSize = 0;
            size_t write = 0;
            for (size_t i = 0; i < total; ++i) {
                auto &candidate = d->candidates_[i];
                const auto typoStats = typoCorrectionStats(candidate);
                if (typoStats.edits > maxTypoEdits) {
                    continue;
                }
                applyCrossNodeTypoEditSurcharge(candidate);
                if (i != write) {
                    d->candidates_[write] = std::move(d->candidates_[i]);
                }
                if (i < beginSize) {
                    ++newBeginSize;
                }
                ++write;
            }
            if (write != total) {
                FCITX_DEBUG()
                    << "Pinyin typo correction skipped over-budget "
                       "candidates: removed="
                    << (total - write) << " maxEdits=" << maxTypoEdits;
                d->candidates_.resize(write);
                beginSize = newBeginSize;
            }
        }
        // Selection / typo alias memory: adjust scores of already generated
        // candidates only. Never add or remove candidates.
        size_t memoryHits = 0;
        {
            const auto &selectionMemory = d->ime_->selectionMemory();
            const auto &typoAliasMemory = d->ime_->typoAliasMemory();
            const bool selectionEnabled = selectionMemory.enabled();
            const bool aliasEnabled = typoAliasMemory.enabled();
            if ((selectionEnabled || aliasEnabled) &&
                !d->candidates_.empty()) {
                const auto memoryStart = std::chrono::steady_clock::now();
                const auto now = std::chrono::system_clock::now();
                std::string aliasRaw;
                if (aliasEnabled && !d->sp_) {
                    aliasRaw = normalizeAliasRaw(userInput());
                }
                size_t selectionHits = 0;
                size_t aliasHits = 0;
                for (auto &candidate : d->candidates_) {
                    const auto text = candidate.toString();
                    if (text.empty()) {
                        continue;
                    }
                    const auto pinyin = candidateFullPinyin(candidate);
                    if (pinyin.empty()) {
                        continue;
                    }
                    float boost = 0.0F;
                    if (selectionEnabled) {
                        const float value =
                            selectionMemory.boost(text, pinyin, now);
                        if (value > 0.0F) {
                            ++selectionHits;
                            boost = std::max(boost, value);
                        }
                    }
                    if (!aliasRaw.empty()) {
                        const float value = typoAliasMemory.boost(
                            aliasRaw, text, pinyin, now);
                        if (value > 0.0F) {
                            ++aliasHits;
                            boost = std::max(boost, value);
                        }
                    }
                    if (boost > 0.0F) {
                        candidate.adjustScore(boost);
                        ++memoryHits;
                    }
                }
                if (memoryHits > 0) {
                    const auto elapsedMs =
                        std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - memoryStart)
                            .count();
                    FCITX_INFO()
                        << "Pinyin memory boost: selectionHits="
                        << selectionHits << " typoAliasHits=" << aliasHits
                        << " candidates=" << d->candidates_.size()
                        << " minCount=" << UserSelectionMemory::MinBoostCount
                        << " elapsedMs=" << elapsedMs;
                }
            }
        }
        if (memoryHits > 0) {
            // Keep the n-best full-sentence tier ahead of dictionary word
            // candidates, but let boosted entries move inside their tier.
            std::stable_sort(d->candidates_.begin(),
                             d->candidates_.begin() + beginSize,
                             std::greater<>());
            std::stable_sort(d->candidates_.begin() + beginSize,
                             d->candidates_.end(), std::greater<>());
        } else {
            std::sort(d->candidates_.begin() + beginSize, d->candidates_.end(),
                      std::greater<>());
        }
        {
            // Hard cap on typo-corrected candidates per input. Keep the best
            // ones after sorting, and trim before candidateSet_ is rebuilt.
            size_t index = 0;
            size_t typoCandidates = 0;
            size_t removedBeforeBegin = 0;
            const size_t before = d->candidates_.size();
            std::erase_if(
                d->candidates_,
                [&index, &typoCandidates, &removedBeforeBegin, beginSize](
                    const SentenceResult &candidate) {
                    const bool beforeBeginSize = index++ < beginSize;
                    if (!hasTypoCorrection(candidate)) {
                        return false;
                    }
                    if (++typoCandidates >
                        maxTypoCorrectionCandidatesPerInput) {
                        if (beforeBeginSize) {
                            ++removedBeforeBegin;
                        }
                        return true;
                    }
                    return false;
                });
            if (removedBeforeBegin > 0) {
                beginSize -= removedBeforeBegin;
            }
            if (typoCandidates > maxTypoCorrectionCandidatesPerInput) {
                FCITX_DEBUG()
                    << "Pinyin typo correction candidate cap applied: removed="
                    << (before - d->candidates_.size())
                    << " limit=" << maxTypoCorrectionCandidatesPerInput;
            }
        }
        {
            size_t index = 0;
            size_t count = 0;
            const auto limit = d->ime_->wordCandidateLimit();
            std::unordered_set<CandidateDedupByPinyin,
                               CandidateDedupByPinyinHash>
                duplicateByPinyin;
            std::unordered_set<CandidateDedupBySelectRange,
                               CandidateDedupBySelectRangeHash>
                duplicateByRange;
            auto &candidatesSet = d->candidatesSet_;
            candidatesSet.clear();
            std::erase_if(
                d->candidates_,
                [&candidatesSet, &duplicateByPinyin, &duplicateByRange, &index,
                 &count, beginSize, limit](const SentenceResult &candidate) {
                    bool beforeBeginSize = index++ < beginSize;
                    auto byPinyin = candidateDedupByPinyin(candidate);
                    if (duplicateByPinyin.contains(byPinyin)) {
                        return true;
                    }
                    auto byRange = candidateDedupBySelectRange(candidate);
                    if (duplicateByRange.contains(byRange) &&
                        hasCorrection(candidate)) {
                        return true;
                    }

                    if (!beforeBeginSize && limit) {
                        const bool isSinglePinyinWord =
                            candidate.sentence().size() == 1 &&
                            candidate.sentence()
                                    .front()
                                    ->as<PinyinLatticeNode>()
                                    .encodedPinyin()
                                    .size() == 2;
                        if (!isSinglePinyinWord) {
                            if (count >= limit) {
                                return true;
                            }
                            count++;
                        }
                    }

                    candidatesSet.insert(byPinyin.text_);
                    duplicateByPinyin.insert(std::move(byPinyin));
                    duplicateByRange.insert(std::move(byRange));
                    return false;
                });
        }

        if (d->ime_->fuzzyFlags().test(PinyinFuzzyFlag::TypoCorrection)) {
            std::array<size_t, 7> typeCounts{};
            size_t typoCandidateCount = 0;
            size_t typoNodeCount = 0;
            size_t typoEditCount = 0;
            float bestTypoScore = -std::numeric_limits<float>::max();
            for (const auto &candidate : d->candidates_) {
                bool hasTypo = false;
                for (const auto *node : candidate.sentence()) {
                    const auto &pinyinNode =
                        node->as<PinyinLatticeNode>();
                    const auto type = pinyinNode.typoCorrectionType();
                    if (type != PinyinTypoCorrectionType::None) {
                        hasTypo = true;
                        ++typoNodeCount;
                        ++typeCounts[static_cast<size_t>(type)];
                        const size_t nodeEdits =
                            pinyinNode.typoCorrectionCount() != 0
                                ? pinyinNode.typoCorrectionCount()
                                : 1;
                        typoEditCount += nodeEdits;
                        if (nodeEdits > 1) {
                            const auto secondType =
                                pinyinNode.typoCorrectionSecondType();
                            if (secondType !=
                                PinyinTypoCorrectionType::None) {
                                ++typeCounts[static_cast<size_t>(secondType)];
                            }
                        }
                    }
                }
                if (hasTypo) {
                    ++typoCandidateCount;
                    bestTypoScore = std::max(bestTypoScore, candidate.score());
                }
            }
            if (typoCandidateCount > 0) {
                const auto elapsedMs =
                    std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - updateStart)
                        .count();
                FCITX_INFO()
                    << "Pinyin typo correction candidates="
                    << typoCandidateCount << "/" << d->candidates_.size()
                    << " nodes=" << typoNodeCount
                    << " repeatDelete=" << typeCounts[1]
                    << " missingInsert=" << typeCounts[2]
                    << " adjacentSwap=" << typeCounts[3]
                    << " neighborReplace=" << typeCounts[4]
                    << " substitute=" << typeCounts[5]
                    << " deleteLetter=" << typeCounts[6]
                    << " editCount=" << typoEditCount
                    << " maxEdits=" << maxTypoEdits
                    << " bestScore=" << bestTypoScore
                    << " editCost="
                    << (PINYIN_TYPO_CORRECTION_COST_FACTOR *
                        std::log10(0.5F))
                    << " substituteCost="
                    << (PINYIN_TYPO_SUBSTITUTE_COST_FACTOR *
                        std::log10(0.5F))
                    << " inputLength=" << userInput().size()
                    << " elapsedMs=" << elapsedMs;
            }
        }

        d->candidatesToCursorNeedUpdate_ = true;
    }

    if (cursor() < selectedLength()) {
        setCursor(selectedLength());
    }
}

bool PinyinContext::selected() const {
    FCITX_D();
    if (userInput().empty()) {
        return false;
    }

    if (!d->selected_.empty()) {
        if (d->selected_.back().back().offset_ == size()) {
            return true;
        }
    }

    return false;
}

std::string PinyinContext::selectedSentence() const {
    FCITX_D();
    std::string ss;
    for (const auto &s : d->selected_) {
        for (const auto &item : s) {
            ss += item.word_.word();
        }
    }
    return ss;
}

size_t PinyinContext::selectedLength() const {
    FCITX_D();
    if (!d->selected_.empty()) {
        return d->selected_.back().back().offset_;
    }
    return 0;
}

std::string PinyinContext::preedit() const {
    return preedit(ime()->preeditMode());
}

std::pair<std::string, size_t> PinyinContext::preeditWithCursor() const {
    return preeditWithCursor(ime()->preeditMode());
}

std::string PinyinContext::preedit(PinyinPreeditMode mode) const {
    return preeditWithCursor(mode).first;
}

std::pair<std::string, size_t>
PinyinContext::preeditWithCursor(PinyinPreeditMode mode) const {
    FCITX_D();
    std::string ss = selectedSentence();
    const auto len = selectedLength();
    auto c = cursor();
    size_t actualCursor = ss.size();
    // should not happen
    c = std::max(c, len);

    auto resultSize = ss.size();

    if (!d->candidates_.empty()) {
        bool first = true;
        for (const auto &node : d->candidates_[0].sentence()) {
            for (auto iter = node->path().begin(),
                      end = std::prev(node->path().end());
                 iter < end; iter++) {
                if (!first) {
                    ss += " ";
                    resultSize += 1;
                } else {
                    first = false;
                }
                auto from = (*iter)->index();
                auto to = (*std::next(iter))->index();
                size_t cursorInPinyin = c - from - len;
                const size_t startPivot = resultSize;
                auto pinyin = d->segs_.segment(from, to);
                MatchedPinyinSyllables syls;
                if (mode == PinyinPreeditMode::Pinyin) {
                    // The reason that we don't use fuzzy flag from option is
                    // that we'd like to keep the preedit as is. Otherwise,
                    // "qign" would be displayed as "qing", which would be
                    // confusing to user about what is actually being typed.
                    syls = useShuangpin()
                               ? PinyinEncoder::shuangpinToSyllables(
                                     pinyin, *ime()->shuangpinProfile(),
                                     PinyinFuzzyFlag::None)
                               : PinyinEncoder::stringToSyllables(
                                     pinyin, PinyinFuzzyFlag::None);
                }
                std::string actualPinyin;
                if (!syls.empty() && !syls.front().second.empty()) {
                    std::string_view candidatePinyin =
                        node->as<PinyinLatticeNode>().encodedPinyin();
                    auto nthPinyin = std::distance(node->path().begin(), iter);
                    PinyinInitial bestInitial = syls[0].first;
                    PinyinFinal bestFinal = syls[0].second[0].first;

                    // Try to match the candidate syllables from all possible
                    // none-fuzzy possible syls.
                    if (static_cast<size_t>((nthPinyin * 2) + 2) <=
                        candidatePinyin.size()) {
                        auto candidateInitial = static_cast<PinyinInitial>(
                            candidatePinyin[nthPinyin * 2]);
                        auto candidateFinal = static_cast<PinyinFinal>(
                            candidatePinyin[(nthPinyin * 2) + 1]);

                        bool found = false;
                        for (const auto &initial : syls) {
                            for (const auto &[final, fuzzy] : initial.second) {
                                if (fuzzy) {
                                    continue;
                                }
                                if (candidateInitial == initial.first &&
                                    (final == PinyinFinal::Invalid ||
                                     candidateFinal == final)) {
                                    bestInitial = initial.first;
                                    if (final != PinyinFinal::Invalid) {
                                        bestFinal = final;
                                    }
                                    found = true;
                                    break;
                                }
                            }
                            if (found) {
                                break;
                            }
                        }
                    }

                    actualPinyin = PinyinEncoder::initialFinalToPinyinString(
                        bestInitial, bestFinal);
                    if (!useShuangpin()) {
                        matchPinyinCase(pinyin, actualPinyin);
                    }
                }
                if (!actualPinyin.empty()) {
                    if (c > from + len && c <= to + len) {
                        if (useShuangpin()) {
                            switch (cursorInPinyin) {
                            case 0:
                                break;
                            case 1:
                                if (pinyin.size() == 2 &&
                                    syls[0].first == PinyinInitial::Zero) {
                                    actualPinyin = fcitx::stringutils::concat(
                                        "_", actualPinyin);
                                }
                                // Zero case, we just append one.
                                if (syls[0].first != PinyinInitial::Zero) {
                                    cursorInPinyin =
                                        PinyinEncoder::initialToString(
                                            syls[0].first)
                                            .size();
                                }
                                break;
                            default:
                                cursorInPinyin = actualPinyin.size();
                                break;
                            }
                        } else {
                            cursorInPinyin =
                                std::min(actualPinyin.size(), cursorInPinyin);
                            cursorInPinyin = fcitx::utf8::ncharByteLength(
                                actualPinyin.begin(), cursorInPinyin);
                        }
                    }
                    ss.append(actualPinyin);
                    resultSize += actualPinyin.size();
                } else {
                    ss.append(pinyin.data(), pinyin.size());
                    resultSize += pinyin.size();
                }
                if (c > from + len && c <= to + len) {
                    actualCursor = startPivot + cursorInPinyin;
                }
            }
        }
    }
    if (c == size()) {
        actualCursor = resultSize;
    }
    return {ss, actualCursor};
}

std::vector<std::string> PinyinContext::selectedWords() const {
    FCITX_D();
    std::vector<std::string> newSentence;
    for (const auto &s : d->selected_) {
        for (const auto &item : s) {
            if (item.type_ != SelectedPinyinType::Separator) {
                newSentence.push_back(item.word_.word());
            }
        }
    }
    return newSentence;
}

std::vector<HistoryBigram::WordWithCode>
PinyinContext::selectedWordsWithPinyin() const {
    FCITX_D();
    std::vector<HistoryBigram::WordWithCode> newSentence;
    for (const auto &s : d->selected_) {
        for (const auto &item : s) {
            if (item.type_ != SelectedPinyinType::Separator) {
                newSentence.emplace_back(item.word_.word(),
                                         item.encodedPinyin());
            }
        }
    }
    return newSentence;
}

std::string PinyinContext::selectedFullPinyin() const {
    FCITX_D();
    std::string pinyin;
    for (const auto &s : d->selected_) {
        for (const auto &item : s) {
            if (!item.encodedPinyin().empty()) {
                if (!pinyin.empty()) {
                    pinyin.push_back('\'');
                }
                pinyin += PinyinEncoder::decodeFullPinyin(item.encodedPinyin());
            }
        }
    }
    return pinyin;
}

std::string PinyinContext::candidateFullPinyin(size_t idx) const {
    FCITX_D();
    return candidateFullPinyin(d->candidates_[idx]);
}

std::string
PinyinContext::candidateFullPinyin(const SentenceResult &candidate) const {
    std::string pinyin;
    for (const auto &node : candidate.sentence()) {
        if (!node->as<PinyinLatticeNode>().encodedPinyin().empty()) {
            if (!pinyin.empty()) {
                pinyin.push_back('\'');
            }
            pinyin += PinyinEncoder::decodeFullPinyin(
                node->as<PinyinLatticeNode>().encodedPinyin());
        }
    }
    return pinyin;
}

void PinyinContext::learnMemory() {
    FCITX_D();
    if (!selected()) {
        return;
    }

    // Record selection / typo alias memory. Both are opt-in; disabled memory
    // keeps the previous behavior untouched.
    const auto now = std::chrono::system_clock::now();
    bool hasItem = false;
    bool completePinyin = true;
    bool hasTypo = false;
    for (const auto &segment : d->selected_) {
        for (const auto &item : segment) {
            if (item.type_ == SelectedPinyinType::Separator) {
                continue;
            }
            hasItem = true;
            if (!isCompleteEncodedPinyin(item.encodedPinyin())) {
                completePinyin = false;
            }
            hasTypo = hasTypo || item.typo_;
        }
    }
    if (!hasItem || !completePinyin) {
        return;
    }
    const auto text = selectedSentence();
    const auto pinyin = selectedFullPinyin();
    if (text.empty() || pinyin.empty()) {
        return;
    }
    if (auto &selectionMemory = d->ime_->selectionMemory();
        selectionMemory.enabled()) {
        selectionMemory.record(text, pinyin, now);
    }
    if (auto &typoAliasMemory = d->ime_->typoAliasMemory();
        typoAliasMemory.enabled() && hasTypo && !useShuangpin()) {
        const auto raw = normalizeAliasRaw(userInput());
        if (!raw.empty() && !isCompletePinyinInput(raw)) {
            typoAliasMemory.record(raw, text, pinyin, now);
        }
    }
}

void PinyinContext::learn() {
    FCITX_D();
    if (!selected()) {
        return;
    }

    learnMemory();

    std::vector<HistoryBigram::WordWithCode> newSentence;
    if (auto [result, encodedWordPinyin] = d->learnWord();
        result != LearnWordResult::Ignored) {
        // Do not insert custom to history for the first time.
        if (result == LearnWordResult::Normal) {
            // Create new sentence with the whole new learned word.
            newSentence.push_back({sentence(), encodedWordPinyin});
        } else {
            return;
        }
    } else {
        newSentence = selectedWordsWithPinyin();
    }

    if (std::ranges::any_of(newSentence, [](const auto &word) {
            return word.second.empty();
        })) {
        // Don't add to history if there is any non-pinyin word.
        return;
    }

    auto context = contextWordsWithPinyin();
    d->ime_->model()->history().addWithContext(contextWordsWithPinyin(),
                                               std::move(newSentence));
}

void PinyinContext::setContextWords(
    const std::vector<std::string> &contextWords) {
    FCITX_D();
    d->contextWords_.clear();
    appendContextWords(contextWords);
}

void PinyinContext::clearContextWords() {
    FCITX_D();
    d->contextWords_.clear();
}

void PinyinContext::appendContextWords(
    const std::vector<std::string> &contextWords) {
    FCITX_D();

    size_t needed = LanguageModel::maxOrder() - 1;

    for (const auto &word :
         std::span{contextWords}.last(std::min(contextWords.size(), needed))) {
        d->contextWords_.push_back(
            PinyinWordNode({word, ""}, d->ime_->model()->index(word)));
    }
    while (d->contextWords_.size() > needed) {
        d->contextWords_.pop_front();
    }
}

std::vector<std::string> PinyinContext::contextWords() const {
    FCITX_D();
    std::vector<std::string> words;
    words.reserve(d->contextWords_.size());
    for (const auto &word : d->contextWords_) {
        words.push_back(word.word());
    }
    return words;
}

void PinyinContext::setContextWordsWithPinyin(
    const std::vector<HistoryBigram::WordWithCode> &contextWordsWithPinyin) {
    FCITX_D();
    d->contextWords_.clear();
    appendContextWordsWithPinyin(contextWordsWithPinyin);
}

void PinyinContext::appendContextWordsWithPinyin(
    const std::vector<HistoryBigram::WordWithCode> &contextWordsWithPinyin) {
    FCITX_D();

    size_t needed = LanguageModel::maxOrder() - 1;

    for (const auto &word : std::span{contextWordsWithPinyin}.last(
             std::min(contextWordsWithPinyin.size(), needed))) {
        d->contextWords_.push_back(
            PinyinWordNode(word, d->ime_->model()->index(word.first)));
    }
    while (d->contextWords_.size() > needed) {
        d->contextWords_.pop_front();
    }
}

std::vector<HistoryBigram::WordWithCode>
PinyinContext::contextWordsWithPinyin() const {
    FCITX_D();
    std::vector<HistoryBigram::WordWithCode> words;
    words.reserve(d->contextWords_.size());
    for (const auto &word : d->contextWords_) {
        words.push_back({word.word(), word.encodedPinyin()});
    }
    return words;
}

bool PinyinContext::learnWord() { return false; }

PinyinIME *PinyinContext::ime() const {
    FCITX_D();
    return d->ime_;
}
} // namespace libime
