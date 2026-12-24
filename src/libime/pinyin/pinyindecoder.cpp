/*
 * SPDX-FileCopyrightText: 2017-2017 CSSlayer <wengxt@gmail.com>
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "libime/pinyin/pinyindecoder.h"
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include "libime/core/languagemodel.h"
#include "libime/core/lattice.h"
#include "libime/core/segmentgraph.h"
#include "pinyindecoder_p.h"

namespace libime {

PinyinLatticeNode::PinyinLatticeNode(
    std::string_view word, WordIndex idx, SegmentGraphPath path,
    const State &state, float cost,
    std::unique_ptr<PinyinLatticeNodePrivate> data)
    : LatticeNode(word, idx, std::move(path), state, cost),
      d_ptr(std::move(data)) {}

PinyinLatticeNode::~PinyinLatticeNode() = default;

const std::string &PinyinLatticeNode::encodedPinyin() const {
    static const std::string empty;
    if (!d_ptr) {
        return empty;
    }
    return d_ptr->encodedPinyin_;
}

bool PinyinLatticeNode::isCorrection() const {
    if (!d_ptr) {
        return false;
    }
    return d_ptr->isCorrection_;
}

PinyinTypoCorrectionType PinyinLatticeNode::typoCorrectionType() const {
    if (!d_ptr) {
        return PinyinTypoCorrectionType::None;
    }
    return d_ptr->typoType_;
}

PinyinTypoCorrectionType
PinyinLatticeNode::typoCorrectionSecondType() const {
    if (!d_ptr) {
        return PinyinTypoCorrectionType::None;
    }
    return d_ptr->typoSecondType_;
}

size_t PinyinLatticeNode::typoCorrectionCount() const {
    if (!d_ptr) {
        return 0;
    }
    return d_ptr->typoCount_;
}

size_t PinyinLatticeNode::typoCorrectionCostFactor() const {
    if (!d_ptr) {
        return 0;
    }
    return d_ptr->typoCostFactor_;
}

bool PinyinLatticeNode::anyCorrectionOnPath() const {
    const auto *pivot = this;
    while (pivot) {
        if (pivot->isCorrection()) {
            return true;
        }
        pivot = static_cast<PinyinLatticeNode *>(pivot->prev());
    }
    return false;
}

LatticeNode *PinyinDecoder::createLatticeNodeImpl(
    const SegmentGraphBase &graph, const LanguageModelBase *model,
    std::string_view word, WordIndex idx, SegmentGraphPath path,
    const State &state, float cost, std::unique_ptr<LatticeNodeData> data,
    bool onlyPath) const {
    std::unique_ptr<PinyinLatticeNodePrivate> pinyinData(
        static_cast<PinyinLatticeNodePrivate *>(data.release()));
    if (model->isUnknown(idx, word)) {
        // we don't really care about a lot of unknown single character
        // which is not used for candidates
        if ((pinyinData && pinyinData->encodedPinyin_.size() == 2) &&
            path.front() != &graph.start() && !onlyPath) {
            return nullptr;
        }
    }

    return new PinyinLatticeNode(word, idx, std::move(path), state, cost,
                                 std::move(pinyinData));
}
} // namespace libime
