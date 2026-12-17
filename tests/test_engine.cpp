#include "fangcun/CandidateRanker.hpp"
#include "fangcun/FangCunEngine.hpp"
#include "fangcun/FlypyConverter.hpp"
#include "fangcun/InputScheme.hpp"
#include "fangcun/MixedInput.hpp"

#include "KeyHandler.hpp"
#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#define FC_ASSERT(cond, msg)                                                      \
    do {                                                                          \
        if (!(cond)) {                                                            \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " - " << msg \
                      << std::endl;                                               \
            return 1;                                                             \
        }                                                                         \
    } while (0)

bool containsText(const std::vector<std::string>& items, std::string_view target) {
    return std::find(items.begin(), items.end(), target) != items.end();
}

int runKeyHandlerTests();

int main() {
    using namespace fangcun;

    std::filesystem::path assetDir(reinterpret_cast<const char8_t*>(FANGCUN_ASSETS_DIR));
    std::filesystem::path tempDataDir = std::filesystem::temp_directory_path() / "fangcun_win_test_data";
    std::error_code ec;
    std::filesystem::remove_all(tempDataDir, ec);
    std::filesystem::create_directories(tempDataDir, ec);

    // 1. PinyinCode & FlypyConverter tests
    FC_ASSERT(PinyinCode::normalize("U:n") == "vn", "u: normalization failed");
    FC_ASSERT(PinyinCode::digits("nihao") == "64426", "digits mapping failed");
    FC_ASSERT(FlypyConverter::toCode("zhong") == std::optional<std::string>("vs"), "zhong -> vs failed");
    FC_ASSERT(FlypyConverter::toCode("shu") == std::optional<std::string>("uu"), "shu -> uu failed");
    FC_ASSERT(FlypyConverter::toCode("shuang") == std::optional<std::string>("ul"), "shuang -> ul failed");
    FC_ASSERT(FlypyConverter::toCode("pin") == std::optional<std::string>("pb"), "pin -> pb failed");

    // Transient SQLite failures must not become durable empty/partial caches.
    // These databases are isolated fixtures; the packaged dictionary is untouched.
    {
        const auto fixtureAssets = tempDataDir / "locked-assets";
        std::filesystem::create_directories(fixtureAssets);
        const auto fixtureDb = fixtureAssets / "dict.db";
        const auto fixtureU8 = fixtureDb.u8string();
        const std::string fixturePath(reinterpret_cast<const char*>(fixtureU8.data()), fixtureU8.size());
        sqlite3* raw = nullptr;
        FC_ASSERT(sqlite3_open(fixturePath.c_str(), &raw) == SQLITE_OK, "Cannot create locked dictionary fixture");
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> writer(raw, &sqlite3_close);
        FC_ASSERT(sqlite3_exec(writer.get(),
            "CREATE TABLE metadata(key TEXT PRIMARY KEY,value TEXT);"
            "INSERT INTO metadata VALUES('entries','745701');"
            "CREATE TABLE entries(code TEXT,text TEXT,weight INTEGER,len INTEGER);"
            "CREATE INDEX idx_entries_code ON entries(code);"
            "INSERT INTO entries VALUES('aa','我',900,1),('bb','爱',800,1),('cc','你',700,1);",
            nullptr, nullptr, nullptr) == SQLITE_OK, "Cannot initialize locked dictionary fixture");
        DictionaryRepository dictionary(fixtureAssets, tempDataDir / "locked-data");
        FC_ASSERT(dictionary.prepare(InputScheme::Flypy), "Fixture must be opened before the external lock");
        const auto before = dictionary.diagnostics();
        FC_ASSERT(sqlite3_exec(writer.get(), "BEGIN EXCLUSIVE", nullptr, nullptr, nullptr) == SQLITE_OK,
                  "Cannot acquire the transient writer lock");
        FC_ASSERT(dictionary.lookup("aabbcc", InputScheme::Flypy).all().empty(),
                  "A busy dictionary cannot report partial success");
        FC_ASSERT(dictionary.diagnostics().sqlQueries > before.sqlQueries,
                  "The lock fixture must reach actual dictionary SQL");
        FC_ASSERT(sqlite3_exec(writer.get(), "ROLLBACK", nullptr, nullptr, nullptr) == SQLITE_OK,
                  "Cannot release the transient writer lock");
        auto recovered = dictionary.lookup("aabbcc", InputScheme::Flypy).all();
        FC_ASSERT(std::any_of(recovered.begin(), recovered.end(), [](const DictionaryEntry& entry) {
            return entry.text == "我爱你";
        }), "A transient lock must not poison subsequent sentence/segment lookups");
        const auto afterRecovery = dictionary.diagnostics();
        FC_ASSERT(!dictionary.lookup("aabbcc", InputScheme::Flypy).all().empty() &&
                  dictionary.diagnostics().sqlQueries == afterRecovery.sqlQueries,
                  "A successful recovery must still use the normal result cache");
    }

    {
        const auto fixtureAssets = tempDataDir / "partial-assets";
        std::filesystem::create_directories(fixtureAssets);
        const auto fixtureU8 = (fixtureAssets / "dict.db").u8string();
        const std::string fixturePath(reinterpret_cast<const char*>(fixtureU8.data()), fixtureU8.size());
        sqlite3* raw = nullptr;
        FC_ASSERT(sqlite3_open(fixturePath.c_str(), &raw) == SQLITE_OK, "Cannot create partial SQL fixture");
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> writer(raw, &sqlite3_close);
        FC_ASSERT(sqlite3_exec(writer.get(),
            "CREATE TABLE metadata(key TEXT PRIMARY KEY,value TEXT);"
            "INSERT INTO metadata VALUES('entries','745701');"
            "CREATE TABLE raw_entries(code TEXT,text TEXT,weight INTEGER,len INTEGER,broken INTEGER);"
            "CREATE INDEX idx_fixture_order ON raw_entries(code,weight DESC,len ASC);"
            "INSERT INTO raw_entries VALUES('aa','我',900,1,0),('aa','啊',800,1,1);"
            "CREATE VIEW entries AS SELECT code,"
            "CASE WHEN broken=1 THEN abs(-9223372036854775808) ELSE text END AS text,weight,len FROM raw_entries;",
            nullptr, nullptr, nullptr) == SQLITE_OK, "Cannot initialize partial SQL fixture");
        sqlite3_stmt* probe = nullptr;
        FC_ASSERT(sqlite3_prepare_v2(writer.get(),
            "SELECT code,text,weight,len FROM entries WHERE code='aa' ORDER BY weight DESC,len ASC LIMIT 80",
            -1, &probe, nullptr) == SQLITE_OK, "Cannot prepare the partial-row fixture probe");
        const int firstRow = sqlite3_step(probe);
        const int failedRow = sqlite3_step(probe);
        sqlite3_finalize(probe);
        FC_ASSERT(firstRow == SQLITE_ROW && failedRow == SQLITE_ERROR,
                  "Fixture must yield one row before its deterministic SQLite error");

        DictionaryRepository dictionary(fixtureAssets, tempDataDir / "partial-data");
        FC_ASSERT(dictionary.lookup("aa", InputScheme::Flypy).all().empty(),
                  "A statement that fails after one row must not expose partial candidates");
        FC_ASSERT(sqlite3_exec(writer.get(), "UPDATE raw_entries SET broken=0", nullptr, nullptr, nullptr) == SQLITE_OK,
                  "Cannot repair the transient SQL fixture");
        const auto recovered = dictionary.lookup("aa", InputScheme::Flypy).all();
        FC_ASSERT(recovered.size() == 2 && recovered[0].text == "我" && recovered[1].text == "啊",
                  "Partial SQL failure must not poison the exact/prefix result cache");
        dictionary.close();

        FangCunEngine engine(fixtureAssets, tempDataDir / "frequency-data");
        const auto unlearned = engine.candidates("aa", InputScheme::Flypy, false);
        FC_ASSERT(!unlearned.empty() && unlearned.front() == "我",
                  "Unlearned fixture ordering must follow dictionary weight");
        engine.learn("啊");
        FC_ASSERT(engine.candidates("aa", InputScheme::Flypy, false).front() == "我",
                  "One accidental selection must not override dictionary weight");
        engine.learn("啊");
        for (int repeat = 0; repeat < 3; ++repeat) {
            const auto learned = engine.candidates("aa", InputScheme::Flypy, false);
            FC_ASSERT(!learned.empty() && learned.front() == "啊", "Warm frequency snapshot must reflect learning");
        }
        engine.clearLearning();
        const auto cleared = engine.candidates("aa", InputScheme::Flypy, false);
        FC_ASSERT(!cleared.empty() && cleared.front() == "我",
                  "Clearing learning must invalidate the frequency snapshot");

        // The companion uses another SQLite connection. A refresh must invalidate the
        // warm rank cache, without deleting learning on an ordinary settings change.
        {
            UserStore companion(tempDataDir / "frequency-data");
            FC_ASSERT(companion.incrementFrequency("啊", 123), "Companion fixture learning failed");
            FC_ASSERT(companion.incrementFrequency("啊", 124), "Old frequency fixture failed");
            engine.reloadUserData();
            FC_ASSERT(engine.candidates("aa", InputScheme::Flypy, false).front() == "我", "Expired boost");
            const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            FC_ASSERT(companion.incrementFrequency("啊", now) && companion.allFrequencies()["啊"] == 1,
                      "The first new use should reset expired counts");
            FC_ASSERT(companion.incrementFrequency("啊", now), "Second selection failed");
            const auto beforeRefresh = engine.candidates("aa", InputScheme::Flypy, false);
            FC_ASSERT(!beforeRefresh.empty() && beforeRefresh.front() == "我",
                      "External frequency changes wait for the authoritative refresh");
            engine.reloadUserData();
            const auto externalLearned = engine.candidates("aa", InputScheme::Flypy, false);
            FC_ASSERT(!externalLearned.empty() && externalLearned.front() == "啊",
                      "Companion refresh must reload durable frequencies");
            FC_ASSERT(companion.allFrequencies()["啊"] == 2,
                      "Refreshing user data must not delete durable learning");
            FC_ASSERT(companion.clearLearning(), "Companion clear learning failed");
            engine.reloadUserData();
            const auto externalCleared = engine.candidates("aa", InputScheme::Flypy, false);
            FC_ASSERT(!externalCleared.empty() && externalCleared.front() == "我",
                      "A companion learning clear must invalidate the warmed rank cache");
        }
        engine.close();
    }

    // Background warm-up: activation returns at once, queries still work, and
    // closing during a warm-up neither hangs nor crashes.
    {
        FangCunEngine warm(assetDir, tempDataDir);
        warm.prepareAsync(InputScheme::Flypy);
        const auto warmed = warm.candidates("ulpb", InputScheme::Flypy, false);
        FC_ASSERT(containsText(warmed, "双拼"), "Queries must work while or after the background warm-up runs");
        warm.close();
        FangCunEngine closing(assetDir, tempDataDir);
        closing.prepareAsync(InputScheme::Pinyin);
        closing.close();
    }

    // 2. Real Dictionary Engine tests
    {
        FangCunEngine engine(assetDir, tempDataDir);

        // Test case 1: Xiaohe Flypy "wojbtmhfkdxb" -> "我今天很开心"
        auto flypySentence = engine.candidates("wojbtmhfkdxb", InputScheme::Flypy, true);
        FC_ASSERT(!flypySentence.empty(), "Flypy sentence returned empty");
        FC_ASSERT(containsText(flypySentence, "我今天很开心"),
                  "Flypy 'wojbtmhfkdxb' did not contain '我今天很开心'");

        // Test case 2: Xiaohe exact word "ulpb" -> "双拼"
        auto flypyWord = engine.candidates("ulpb", InputScheme::Flypy, true);
        FC_ASSERT(containsText(flypyWord, "双拼"), "Flypy 'ulpb' did not contain '双拼'");

        // Test case 3: Full Pinyin "wojintianhenkaixin" -> "我今天很开心"
        auto pinyinSentence = engine.candidates("wojintianhenkaixin", InputScheme::Pinyin, true);
        FC_ASSERT(!pinyinSentence.empty(), "Pinyin sentence returned empty");
        FC_ASSERT(containsText(pinyinSentence, "我今天很开心"),
                  "Pinyin 'wojintianhenkaixin' did not contain '我今天很开心'");

        // Test case 4: NineKey "64426" -> "你好"
        auto nineKeyWord = engine.candidates("64426", InputScheme::NineKey, true);
        FC_ASSERT(containsText(nineKeyWord, "你好"), "NineKey '64426' did not contain '你好'");

        // Test case 5: MixedInput case preservation and ambiguity handling
        auto mixedAi = engine.candidates("ai", InputScheme::Pinyin, true);
        FC_ASSERT(!mixedAi.empty() && !MixedInput::isEnglish(mixedAi.front()),
                  "Lowercase 'ai' should stay Chinese-first in Pinyin");
        auto mixedHe = engine.candidates("he", InputScheme::Flypy, true);
        FC_ASSERT(!mixedHe.empty() && !MixedInput::isEnglish(mixedHe.front()),
                  "Lowercase 'he' should stay Chinese-first in Flypy");

        auto mixedAcronym = engine.candidates("AI", InputScheme::Flypy, true);
        FC_ASSERT(!mixedAcronym.empty() && mixedAcronym.front() == "AI",
                  "Acronym 'AI' should be first candidate");

        // Test case 6: Learning persistence and clearLearning
        engine.learn("方寸");
        auto freqs = engine.userStore().allFrequencies();
        FC_ASSERT(freqs["方寸"] == 1, "Learning frequency not persisted");
        engine.clearLearning();
        freqs = engine.userStore().allFrequencies();
        FC_ASSERT(freqs.empty(), "clearLearning did not clear user_freq");

        // Test case 7: Personal dictionary compilation across all 3 schemes
        std::string errMsg;
        FC_ASSERT(engine.userStore().addPersonalWord("方寸测试", "fang cun ce shi", &errMsg),
                  "Failed to add personal word: " + errMsg);
        auto pFlypy = engine.candidates("fhcyceui", InputScheme::Flypy, false);
        FC_ASSERT(containsText(pFlypy, "方寸测试"), "Personal word not found in Flypy");
        auto pPinyin = engine.candidates("fangcunceshi", InputScheme::Pinyin, false);
        FC_ASSERT(containsText(pPinyin, "方寸测试"), "Personal word not found in Pinyin");
        auto pNine = engine.candidates("326428623744", InputScheme::NineKey, false);
        FC_ASSERT(containsText(pNine, "方寸测试"), "Personal word not found in NineKey");

        FC_ASSERT(engine.candidates("Revit", InputScheme::Flypy, true).front() == "Revit", "Mixed Revit");
        FC_ASSERT(engine.userStore().addPersonalWord("电缆桥架", "dian lan qiao jia", &errMsg), errMsg);
        FC_ASSERT(engine.userStore().addPersonalWord("净空", "jing kong", &errMsg), errMsg);
        FC_ASSERT(engine.candidates("dmljqnjx", InputScheme::Flypy, false).front() == "电缆桥架", "Flypy");
        FC_ASSERT(engine.candidates("jingkong", InputScheme::Pinyin, false).front() == "净空", "Pinyin");
        FC_ASSERT(engine.candidates("jkks", InputScheme::Flypy, false).front() == "净空", "Flypy");
        FC_ASSERT(!containsText(engine.candidates("lihao", InputScheme::Pinyin, false), "你好"), "Fuzzy default");
        FC_ASSERT(containsText(engine.candidates("lihao", InputScheme::Pinyin, false, nullptr, true), "你好"), "Fuzzy pinyin");
        FC_ASSERT(containsText(engine.candidates("lihc", InputScheme::Flypy, false, nullptr, true), "你好"), "Fuzzy Flypy");

        // Exercise the real dictionary, candidate merge and key state machine in one
        // continuous Chinese-mode session. Digit 2 selects 桥架, Enter keeps raw mm.
        {
            uint64_t generation = 0;
            tsf::KeyHandler keys(
                [&](uint64_t gen, std::string, InputScheme, bool) { return generation = gen; },
                [](std::string_view) {}, [] {});
            keys.setScheme(InputScheme::Flypy);
            std::string output;
            for (char c : std::string("Revit 2024 de qnjx2jkks ui  250 mm\r")) {
                tsf::KeyInput key{static_cast<uint32_t>(c), c};
                if (!keys.shouldEatKey(key)) {
                    keys.observePassThrough(key);
                    output.push_back(c);
                    continue;
                }
                auto action = keys.onKeyDown(key);
                if (keys.candidatesPending()) {
                    const auto input = keys.composing();
                    action = keys.onAsyncCandidates(generation, input,
                        engine.candidates(input, keys.scheme(), keys.mixedInput()));
                }
                if (action.commitText) {
                    output += action.textToCommit;
                    keys.acknowledgeCommit(action.commitReceipt, true);
                }
            }
            FC_ASSERT(output == "Revit 2024 的桥架净空是 250 mm" && keys.composing().empty(),
                      "Mixed input should finish without a dangling preedit: " + output);
        }

        // Companion edits are visible only after reloading; refresh keeps unrelated words.
        {
            UserStore companion(tempDataDir);
            FC_ASSERT(companion.addPersonalWord("锦鹤茶庐", "jin he cha lu", &errMsg),
                      "Companion personal word add failed: " + errMsg);
            FC_ASSERT(engine.userStore().personalEntries("jinhechalu", InputScheme::Pinyin).empty(),
                      "The compiled personal cache must stay stable before refresh");
            engine.reloadUserData();
            const auto added = engine.userStore().personalEntries("jinhechalu", InputScheme::Pinyin);
            FC_ASSERT(std::any_of(added.begin(), added.end(), [](const auto& item) { return item.text == "锦鹤茶庐"; }),
                      "Refresh must expose the companion's committed personal word");
            FC_ASSERT(containsText(engine.candidates("jinhechalu", InputScheme::Pinyin, false), "锦鹤茶庐"),
                      "Refreshed personal words must reach the normal candidate path");
            FC_ASSERT(containsText(engine.candidates("fhcyceui", InputScheme::Flypy, false), "方寸测试"),
                      "Refresh must preserve existing personal words");
            FC_ASSERT(companion.removePersonalWord("锦鹤茶庐", "jin he cha lu"), "Companion removal failed");
            engine.reloadUserData();
            FC_ASSERT(engine.userStore().personalEntries("jinhechalu", InputScheme::Pinyin).empty(),
                      "Refresh must remove a companion-deleted word from the compiled cache");
        }

        // Longer typing remains bounded and returns a complete Chinese phrase,
        // including after an explicitly canceled request for the same code.
        std::string longFlypy;
        for (int i = 0; i < 17; ++i) longFlypy += "wo";
        std::atomic<bool> canceled{true};
        FC_ASSERT(engine.candidates(longFlypy, InputScheme::Flypy, false, &canceled).empty(),
                  "Canceled long input must not return results");
        const auto longCandidates = engine.candidates(longFlypy, InputScheme::Flypy, false);
        FC_ASSERT(!longCandidates.empty(), "A following uncanceled long query must recover candidates");
        for (const auto& text : longCandidates) {
            const auto points = std::count_if(text.begin(), text.end(), [](unsigned char c) { return (c & 0xC0) != 0x80; });
            FC_ASSERT(points == 17, "Long Flypy composition must retain every syllable without truncating the tail");
        }

        // Test case 8: Async query with generation check
        std::mutex m;
        std::condition_variable cv;
        bool done = false;
        std::vector<std::string> asyncResult;
        engine.queryAsync("wojbtmhfkdxb", InputScheme::Flypy, true,
                          [&](uint64_t, std::string, InputScheme, bool, std::vector<std::string> res) {
                              std::lock_guard<std::mutex> lk(m);
                              asyncResult = std::move(res);
                              done = true;
                              cv.notify_one();
                          });
        {
            std::unique_lock<std::mutex> lk(m);
            FC_ASSERT(cv.wait_for(lk, std::chrono::seconds(5), [&] { return done; }),
                      "Async query timed out");
        }
        FC_ASSERT(containsText(asyncResult, "我今天很开心"),
                  "Async query result missing '我今天很开心'");

        engine.close();
    }

    if (runKeyHandlerTests() != 0) {
        return 1;
    }

    std::filesystem::remove_all(tempDataDir, ec);
    std::cout << "[PASS] All FangCun core engine and keyhandler tests passed!" << std::endl;
    return 0;
}
