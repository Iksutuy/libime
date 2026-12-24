/*
 * SPDX-FileCopyrightText: 2026 fcitx5-android-bibi-keyboard contributors
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <sstream>
#include <string>
#include <string_view>
#include <fcitx-utils/log.h>
#include "libime/pinyin/userselectionmemory.h"
#include "libime/pinyin/usertypoaliasmemory.h"

namespace {

using libime::UserSelectionMemory;
using libime::UserTypoAliasMemory;
using Clock = std::chrono::system_clock;
using TimePoint = Clock::time_point;

constexpr int64_t kDay = 24 * 60 * 60;
constexpr int64_t kTtl = 180 * kDay;

TimePoint at(int64_t seconds) {
    return TimePoint{} + std::chrono::seconds(seconds);
}

bool closeTo(float actual, float expected) {
    return std::fabs(actual - expected) < 1e-4F;
}

void testSelectionThresholdAndBoost() {
    UserSelectionMemory memory;
    FCITX_ASSERT(!memory.enabled());
    memory.setEnabled(true);
    FCITX_ASSERT(memory.enabled());
    FCITX_ASSERT(memory.empty());

    FCITX_ASSERT(closeTo(memory.boost("你好", "ni'hao", at(100)), 0.0F));
    memory.record("你好", "ni'hao", at(100));
    FCITX_ASSERT(memory.size() == 1);
    // Count 1 is below the threshold and must not boost.
    FCITX_ASSERT(closeTo(memory.boost("你好", "ni'hao", at(100)), 0.0F));

    memory.record("你好", "ni'hao", at(200));
    FCITX_ASSERT(closeTo(memory.boost("你好", "ni'hao", at(200)), 0.5F));
    // Different text or pinyin never matches.
    FCITX_ASSERT(closeTo(memory.boost("你号", "ni'hao", at(200)), 0.0F));
    FCITX_ASSERT(closeTo(memory.boost("你好", "ni'hao2", at(200)), 0.0F));

    memory.record("你好", "ni'hao", at(300));
    memory.record("你好", "ni'hao", at(400));
    FCITX_ASSERT(closeTo(memory.boost("你好", "ni'hao", at(400)), 1.0F));

    for (int i = 0; i < 10; ++i) {
        memory.record("你好", "ni'hao", at(500 + i));
    }
    // Boost is fixed and capped at 1.5 regardless of further count.
    FCITX_ASSERT(closeTo(memory.boost("你好", "ni'hao", at(600)), 1.5F));
    const auto *entry = memory.find("你好", "ni'hao", at(600));
    FCITX_ASSERT(entry);
    FCITX_ASSERT(entry->count == 14) << entry->count;
    FCITX_ASSERT(entry->lastSeen == 509) << entry->lastSeen;
}

void testSelectionTtl() {
    UserSelectionMemory memory;
    memory.setEnabled(true);
    memory.record("a", "a", at(1000));
    memory.record("a", "a", at(1000));
    FCITX_ASSERT(closeTo(memory.boost("a", "a", at(1000 + kTtl)), 0.5F));
    FCITX_ASSERT(closeTo(memory.boost("a", "a", at(1000 + kTtl + 1)), 0.0F));
    FCITX_ASSERT(memory.find("a", "a", at(1000 + kTtl + 1)) == nullptr);

    // Recording after expiry restarts the count from 1.
    memory.record("a", "a", at(1000 + 200 * kDay));
    FCITX_ASSERT(memory.size() == 1);
    FCITX_ASSERT(closeTo(memory.boost("a", "a", at(1000 + 200 * kDay)), 0.0F));
    memory.record("a", "a", at(1000 + 200 * kDay + 1));
    FCITX_ASSERT(closeTo(memory.boost("a", "a", at(1000 + 200 * kDay + 1)),
                         0.5F));

    // Prune removes expired entries.
    FCITX_ASSERT(memory.prune(at(1000 + 381 * kDay)) == 1);
    FCITX_ASSERT(memory.empty());
    FCITX_ASSERT(memory.prune(at(1000 + 381 * kDay)) == 0);
}

void testSelectionCapacity() {
    UserSelectionMemory memory;
    const size_t capacity = UserSelectionMemory::DefaultCapacity;
    for (size_t i = 0; i < capacity + 5; ++i) {
        memory.record("word" + std::to_string(i), "py", at(1000 + i));
    }
    FCITX_ASSERT(memory.size() == capacity);
    for (size_t i = 0; i < 5; ++i) {
        FCITX_ASSERT(memory.find("word" + std::to_string(i), "py", at(5000)) ==
                     nullptr)
            << i;
    }
    FCITX_ASSERT(memory.find("word5", "py", at(5000)) != nullptr);
    FCITX_ASSERT(memory.find("word" + std::to_string(capacity + 4), "py",
                             at(5000)) != nullptr);
}

void testSelectionRoundtrip() {
    UserSelectionMemory memory;
    memory.setEnabled(true);
    const std::string tabText = "tab\ttext";
    const std::string newlineText = "line\nbreak";
    const std::string slashText = "back\\slash";
    memory.record(tabText, "ta'b", at(100));
    memory.record(tabText, "ta'b", at(110));
    memory.record(newlineText, "li'ne", at(120));
    memory.record(newlineText, "li'ne", at(130));
    memory.record(slashText, "ba'ck", at(140));
    memory.record(slashText, "ba'ck", at(150));
    memory.record("单次", "dan'ci", at(160));

    std::stringstream out;
    memory.save(out, at(200));
    const std::string data = out.str();
    FCITX_ASSERT(data.starts_with(
        "# libime-pinyin-selection-memory v1\n"))
        << data;
    // Raw tabs/newlines in fields must be escaped to keep one record per line.
    FCITX_ASSERT(data.find("tab\\ttext") != std::string::npos) << data;
    FCITX_ASSERT(data.find("line\\nbreak") != std::string::npos) << data;
    FCITX_ASSERT(data.find("back\\\\slash") != std::string::npos) << data;

    UserSelectionMemory loaded;
    loaded.setEnabled(true);
    std::istringstream in(data);
    loaded.load(in, at(200));
    FCITX_ASSERT(loaded.size() == 4);
    FCITX_ASSERT(closeTo(loaded.boost(tabText, "ta'b", at(200)), 0.5F));
    FCITX_ASSERT(closeTo(loaded.boost(newlineText, "li'ne", at(200)), 0.5F));
    FCITX_ASSERT(closeTo(loaded.boost(slashText, "ba'ck", at(200)), 0.5F));
    FCITX_ASSERT(closeTo(loaded.boost("单次", "dan'ci", at(200)), 0.0F));
    const auto *entry = loaded.find(tabText, "ta'b", at(200));
    FCITX_ASSERT(entry);
    FCITX_ASSERT(entry->count == 2);
    FCITX_ASSERT(entry->lastSeen == 110);
}

void testSelectionLoadLastWins() {
    std::istringstream in(
        "# libime-pinyin-selection-memory v1\n"
        "\n"
        "# text\tpinyin\tcount\tlast_seen\n"
        "word\tpy\t1\t100\n"
        "word\tpy\t3\t200\n");
    UserSelectionMemory memory;
    memory.load(in, at(300));
    FCITX_ASSERT(memory.size() == 1);
    const auto *entry = memory.find("word", "py", at(300));
    FCITX_ASSERT(entry);
    FCITX_ASSERT(entry->count == 3) << entry->count;
    FCITX_ASSERT(entry->lastSeen == 200) << entry->lastSeen;
}

void testSelectionLoadPrunesTtlAndCapacity() {
    const int64_t now = 400 * kDay;
    std::ostringstream out;
    out << "# libime-pinyin-selection-memory v1\n";
    out << "expired\tpy\t2\t" << (now - kTtl - 1) << "\n";
    out << "fresh\tpy\t2\t" << (now - 1) << "\n";
    {
        std::istringstream in(out.str());
        UserSelectionMemory memory;
        memory.load(in, at(now));
        FCITX_ASSERT(memory.size() == 1);
        FCITX_ASSERT(memory.find("expired", "py", at(now)) == nullptr);
        FCITX_ASSERT(memory.find("fresh", "py", at(now)) != nullptr);
    }
    {
        const size_t capacity = UserSelectionMemory::DefaultCapacity;
        std::ostringstream big;
        big << "# libime-pinyin-selection-memory v1\n";
        for (size_t i = 0; i < capacity + 3; ++i) {
            big << "w" << i << "\tpy\t2\t" << (1000 + i) << "\n";
        }
        std::istringstream in(big.str());
        UserSelectionMemory memory;
        memory.load(in, at(5000));
        FCITX_ASSERT(memory.size() == capacity);
        FCITX_ASSERT(memory.find("w0", "py", at(5000)) == nullptr);
        FCITX_ASSERT(memory.find("w2", "py", at(5000)) == nullptr);
        FCITX_ASSERT(memory.find("w3", "py", at(5000)) != nullptr);
        FCITX_ASSERT(memory.find("w" + std::to_string(capacity + 2), "py",
                                 at(5000)) != nullptr);
    }
}

void testSelectionCorruptLoadKeepsOldValues() {
    UserSelectionMemory memory;
    memory.record("keep", "py", at(100));
    memory.record("keep", "py", at(110));

    auto expectLoadFailure = [&](const std::string &data) {
        bool threw = false;
        try {
            std::istringstream in(data);
            memory.load(in, at(500));
        } catch (const std::exception &) {
            threw = true;
        }
        FCITX_ASSERT(threw) << data;
        // Previous values must survive a failed load.
        FCITX_ASSERT(memory.size() == 1);
        FCITX_ASSERT(closeTo(memory.boost("keep", "py", at(500)), 0.5F));
    };

    expectLoadFailure("");
    expectLoadFailure("not a header\n");
    expectLoadFailure("# libime-pinyin-selection-memory v2\n");
    expectLoadFailure("# libime-pinyin-selection-memory v1\n"
                      "missing-fields\n");
    expectLoadFailure("# libime-pinyin-selection-memory v1\n"
                      "word\tpy\t-1\t100\n");
    expectLoadFailure("# libime-pinyin-selection-memory v1\n"
                      "word\tpy\t2\tnotanumber\n");
    expectLoadFailure("# libime-pinyin-selection-memory v1\n"
                      "word\tpy\t2\n");
    expectLoadFailure("# libime-pinyin-selection-memory v1\n"
                      "word\tpy\t2\t100\textra\n");
    expectLoadFailure("# libime-pinyin-selection-memory v1\n"
                      "bad\\escape\tpy\t2\t100\n");
}

void testSelectionSaveSkipsExpired() {
    UserSelectionMemory memory;
    memory.record("old", "py", at(1000));
    memory.record("old", "py", at(1000));
    memory.record("new", "py", at(1000 + 170 * kDay));
    memory.record("new", "py", at(1000 + 170 * kDay));
    const int64_t now = 1000 + 181 * kDay;
    std::ostringstream out;
    memory.save(out, at(now));
    const std::string data = out.str();
    FCITX_ASSERT(data.find("old\tpy") == std::string::npos) << data;
    FCITX_ASSERT(data.find("new\tpy") != std::string::npos) << data;
}

void testSelectionRemoveAndClear() {
    UserSelectionMemory memory;
    memory.record("a", "a", at(100));
    memory.record("b", "b", at(100));
    FCITX_ASSERT(memory.remove("a", "a"));
    FCITX_ASSERT(!memory.remove("a", "a"));
    FCITX_ASSERT(memory.size() == 1);
    memory.clear();
    FCITX_ASSERT(memory.empty());
}

void testSelectionIgnoresEmptyKeys() {
    UserSelectionMemory memory;
    memory.record("", "py", at(100));
    memory.record("word", "", at(100));
    FCITX_ASSERT(memory.empty());
}

void testAliasThresholdAndTarget() {
    UserTypoAliasMemory memory;
    FCITX_ASSERT(!memory.enabled());
    memory.setEnabled(true);
    FCITX_ASSERT(memory.enabled());
    FCITX_ASSERT(memory.empty());

    memory.record("aishangnni", "爱上你", "ai'shang'ni", at(100));
    FCITX_ASSERT(memory.size() == 1);
    FCITX_ASSERT(closeTo(memory.boost("aishangnni", "爱上你", "ai'shang'ni",
                                      at(100)),
                         0.0F));
    FCITX_ASSERT(closeTo(memory.boost("AISHANGNNI", "爱上你", "ai'shang'ni",
                                      at(100)),
                         0.0F));

    memory.record("aishangnni", "爱上你", "ai'shang'ni", at(200));
    FCITX_ASSERT(closeTo(memory.boost("aishangnni", "爱上你", "ai'shang'ni",
                                      at(200)),
                         0.5F));
    FCITX_ASSERT(closeTo(memory.boost("aishangnni", "爱上尼", "ai'shang'ni",
                                      at(200)),
                         0.0F));
    FCITX_ASSERT(closeTo(memory.boost("aishangnni", "爱上你", "ai'shang'ni2",
                                      at(200)),
                         0.0F));
    FCITX_ASSERT(closeTo(memory.boost("other", "爱上你", "ai'shang'ni", at(200)),
                         0.0F));

    // Re-recording the same raw input updates the target (last selection wins)
    // and keeps counting.
    memory.record("aishangnni", "爱上妮", "ai'shang'ni", at(300));
    const auto *entry = memory.find("aishangnni", at(300));
    FCITX_ASSERT(entry);
    FCITX_ASSERT(entry->word == "爱上妮") << entry->word;
    FCITX_ASSERT(entry->count == 3) << entry->count;
    FCITX_ASSERT(entry->lastSeen == 300);
    FCITX_ASSERT(closeTo(memory.boost("aishangnni", "爱上你", "ai'shang'ni",
                                      at(300)),
                         0.0F));
    FCITX_ASSERT(closeTo(memory.boost("aishangnni", "爱上妮", "ai'shang'ni",
                                      at(300)),
                         0.5F * std::log2(3.0F)));
}

void testAliasTtl() {
    UserTypoAliasMemory memory;
    memory.setEnabled(true);
    memory.record("nnihooma", "你好吗", "ni'hao'ma", at(1000));
    memory.record("nnihooma", "你好吗", "ni'hao'ma", at(1000));
    FCITX_ASSERT(closeTo(memory.boost("nnihooma", "你好吗", "ni'hao'ma",
                                      at(1000 + kTtl)),
                         0.5F));
    FCITX_ASSERT(closeTo(memory.boost("nnihooma", "你好吗", "ni'hao'ma",
                                      at(1000 + kTtl + 1)),
                         0.0F));
    FCITX_ASSERT(memory.find("nnihooma", at(1000 + kTtl + 1)) == nullptr);
    memory.record("nnihooma", "你好吗", "ni'hao'ma", at(1000 + 200 * kDay));
    FCITX_ASSERT(memory.size() == 1);
    FCITX_ASSERT(closeTo(memory.boost("nnihooma", "你好吗", "ni'hao'ma",
                                      at(1000 + 200 * kDay)),
                         0.0F));
    FCITX_ASSERT(memory.prune(at(1000 + 400 * kDay)) == 1);
    FCITX_ASSERT(memory.empty());
}

void testAliasCapacity() {
    UserTypoAliasMemory memory;
    const size_t capacity = UserTypoAliasMemory::DefaultCapacity;
    for (size_t i = 0; i < capacity + 3; ++i) {
        memory.record("raw" + std::to_string(i), "词" + std::to_string(i), "ci",
                      at(1000 + i));
    }
    FCITX_ASSERT(memory.size() == capacity);
    FCITX_ASSERT(memory.find("raw0", at(5000)) == nullptr);
    FCITX_ASSERT(memory.find("raw2", at(5000)) == nullptr);
    FCITX_ASSERT(memory.find("raw3", at(5000)) != nullptr);
    FCITX_ASSERT(memory.find("raw" + std::to_string(capacity + 2), at(5000)) !=
                 nullptr);
}

void testAliasRoundtripAndLastWins() {
    UserTypoAliasMemory memory;
    memory.setEnabled(true);
    memory.record("shabng", "上", "shang", at(100));
    memory.record("shabng", "上", "shang", at(110));
    memory.record("raw\twith\ttabs", "词\t语", "ci'yu", at(120));
    memory.record("raw\twith\ttabs", "词\t语", "ci'yu", at(130));

    std::stringstream out;
    memory.save(out, at(200));
    const std::string data = out.str();
    FCITX_ASSERT(data.starts_with(
        "# libime-pinyin-typo-alias-memory v1\n"))
        << data;
    FCITX_ASSERT(data.find("raw\\twith\\ttabs") != std::string::npos) << data;
    FCITX_ASSERT(data.find("词\\t语") != std::string::npos) << data;

    UserTypoAliasMemory loaded;
    std::istringstream in(data);
    loaded.load(in, at(200));
    FCITX_ASSERT(loaded.size() == 2);
    FCITX_ASSERT(closeTo(loaded.boost("shabng", "上", "shang", at(200)), 0.5F));
    const auto *entry = loaded.find("raw\twith\ttabs", at(200));
    FCITX_ASSERT(entry);
    FCITX_ASSERT(entry->word == "词\t语") << entry->word;
    FCITX_ASSERT(entry->pinyin == "ci'yu");
    FCITX_ASSERT(entry->count == 2);

    std::istringstream duplicate(
        "# libime-pinyin-typo-alias-memory v1\n"
        "raw\tword\tpy\t1\t100\n"
        "raw\tword2\tpy2\t4\t200\n");
    UserTypoAliasMemory lastWins;
    lastWins.load(duplicate, at(300));
    FCITX_ASSERT(lastWins.size() == 1);
    const auto *latest = lastWins.find("raw", at(300));
    FCITX_ASSERT(latest);
    FCITX_ASSERT(latest->word == "word2") << latest->word;
    FCITX_ASSERT(latest->pinyin == "py2") << latest->pinyin;
    FCITX_ASSERT(latest->count == 4) << latest->count;
    FCITX_ASSERT(latest->lastSeen == 200) << latest->lastSeen;
}

void testAliasCorruptLoadKeepsOldValues() {
    UserTypoAliasMemory memory;
    memory.record("keep", "词", "ci", at(100));
    memory.record("keep", "词", "ci", at(110));

    auto expectLoadFailure = [&](const std::string &data) {
        bool threw = false;
        try {
            std::istringstream in(data);
            memory.load(in, at(500));
        } catch (const std::exception &) {
            threw = true;
        }
        FCITX_ASSERT(threw) << data;
        FCITX_ASSERT(memory.size() == 1);
        FCITX_ASSERT(closeTo(memory.boost("keep", "词", "ci", at(500)), 0.5F));
    };

    expectLoadFailure("");
    expectLoadFailure("# wrong header\n");
    expectLoadFailure("# libime-pinyin-typo-alias-memory v1\n"
                      "only\tthree\tfields\n");
    expectLoadFailure("# libime-pinyin-typo-alias-memory v1\n"
                      "raw\tword\tpy\tx\t100\n");
    expectLoadFailure("# libime-pinyin-typo-alias-memory v1\n"
                      "raw\tword\tpy\t2\t100\textra\n");
    expectLoadFailure("# libime-pinyin-typo-alias-memory v1\n"
                      "raw\tword\tpy\t2\t-5\n");
    expectLoadFailure("# libime-pinyin-typo-alias-memory v1\n"
                      "raw\\q\tword\tpy\t2\t100\n");
}

void testAliasRemoveTargetAndClear() {
    UserTypoAliasMemory memory;
    memory.record("r1", "词", "ci", at(100));
    memory.record("r2", "词", "ci", at(100));
    memory.record("r3", "字", "zi", at(100));
    FCITX_ASSERT(memory.remove("r1"));
    FCITX_ASSERT(!memory.remove("r1"));
    FCITX_ASSERT(memory.size() == 2);
    FCITX_ASSERT(memory.removeTarget("词", "ci") == 1);
    FCITX_ASSERT(memory.size() == 1);
    FCITX_ASSERT(memory.find("r2", at(100)) == nullptr);
    FCITX_ASSERT(memory.find("r3", at(100)) != nullptr);
    memory.clear();
    FCITX_ASSERT(memory.empty());
}

void testAliasIgnoresEmptyFields() {
    UserTypoAliasMemory memory;
    memory.record("", "词", "ci", at(100));
    memory.record("raw", "", "ci", at(100));
    memory.record("raw", "词", "", at(100));
    FCITX_ASSERT(memory.empty());
}

} // namespace

int main() {
    testSelectionThresholdAndBoost();
    testSelectionTtl();
    testSelectionCapacity();
    testSelectionRoundtrip();
    testSelectionLoadLastWins();
    testSelectionLoadPrunesTtlAndCapacity();
    testSelectionCorruptLoadKeepsOldValues();
    testSelectionSaveSkipsExpired();
    testSelectionRemoveAndClear();
    testSelectionIgnoresEmptyKeys();
    testAliasThresholdAndTarget();
    testAliasTtl();
    testAliasCapacity();
    testAliasRoundtripAndLastWins();
    testAliasCorruptLoadKeepsOldValues();
    testAliasRemoveTargetAndClear();
    testAliasIgnoresEmptyFields();
    return 0;
}
