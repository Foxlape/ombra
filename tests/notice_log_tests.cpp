// notice_log.h: the Earlier list's file round trip, its cap and age limit, and ids that never come
// back. Runs in the test OMBRA_HOME (test_env.h), so it never touches the real list.

#include <doctest/doctest.h>

#include "ombra/notice_log.h"
#include "ombra/paths.h"

#include <ctime>
#include <filesystem>
#include <fstream>

namespace ombra::test {

namespace {
constexpr int64_t kNow = 1'800'000'000;
constexpr int64_t kDay = 24 * 3600;

Notice Make(uint64_t id, int64_t t) {
    Notice n;
    n.id = id;
    n.unix_time = t;
    n.event = L"save_failed";
    return n;
}
}  // namespace

TEST_CASE("notice_log: JSON keeps every parameter") {
    Notice n = Make(7, kNow);
    n.event = L"save_elsewhere";
    n.params.app = L"Caf\u00e9 app";
    n.params.game = L"Deadlock";
    n.params.reason = L"no space";
    n.params.last_resort = {L"D:\\Ombra", FolderRefusal::kFull};
    n.params.seconds = 30.5;
    n.params.count = 2;
    const std::vector<Notice> back = NoticesFromJson(NoticesToJson({n}));
    REQUIRE(back.size() == 1);
    CHECK(back[0].id == 7);
    CHECK(back[0].unix_time == kNow);
    CHECK(back[0].event == L"save_elsewhere");
    CHECK(back[0].params.app == L"Caf\u00e9 app");
    CHECK(back[0].params.game == L"Deadlock");
    CHECK(back[0].params.reason == L"no space");
    CHECK(back[0].params.last_resort.folder == L"D:\\Ombra");
    CHECK(back[0].params.last_resort.reason == FolderRefusal::kFull);
    CHECK(back[0].params.seconds == 30.5);
    CHECK(back[0].params.count == 2);
}

TEST_CASE("notice_log: malformed entries are skipped") {
    JsonValue root = NoticesToJson({Make(1, kNow), Make(2, kNow)});
    root.obj[0].second.arr[0].Set("event", JsonValue::MakeNum(3));  // not a string
    const std::vector<Notice> back = NoticesFromJson(root);
    REQUIRE(back.size() == 1);
    CHECK(back[0].id == 2);
}

TEST_CASE("notice_log: prune drops aged entries, then the oldest past the cap") {
    std::vector<Notice> list;
    list.push_back(Make(1, kNow - kNoticeMaxAgeDays * kDay - 1));  // just past the age limit
    list.push_back(Make(2, kNow - kNoticeMaxAgeDays * kDay));      // exactly at it: kept
    PruneNotices(list, kNow);
    REQUIRE(list.size() == 1);
    CHECK(list[0].id == 2);

    list.clear();
    for (uint64_t i = 1; i <= kMaxNotices + 3; ++i) list.push_back(Make(i, kNow));
    PruneNotices(list, kNow);
    REQUIRE(list.size() == kMaxNotices);
    CHECK(list.front().id == 4);
    CHECK(list.back().id == kMaxNotices + 3);
}

TEST_CASE("notice_log: record, list newest first, dismiss, clear; ids never reused") {
    REQUIRE(ClearNotices());
    NoticeParams p;
    p.game = L"Deadlock";
    REQUIRE(RecordNotice(L"save_failed", p, kNow));
    REQUIRE(RecordNotice(L"cpu_encoder", {}, kNow + 5));
    std::vector<Notice> list = ListNotices(kNow + 10);
    REQUIRE(list.size() == 2);
    CHECK(list[0].event == L"cpu_encoder");
    CHECK(list[1].event == L"save_failed");
    CHECK(list[1].params.game == L"Deadlock");
    const uint64_t newest = list[0].id;

    CHECK(DismissNotice(newest));
    CHECK_FALSE(DismissNotice(newest));  // already gone
    REQUIRE(RecordNotice(L"bookmark_full", {}, kNow + 20));
    list = ListNotices(kNow + 20);
    REQUIRE(list.size() == 2);
    CHECK(list[0].id > newest);  // the dismissed id stays retired

    REQUIRE(ClearNotices());
    CHECK(ListNotices(kNow + 20).empty());
    REQUIRE(RecordNotice(L"save_failed", {}, kNow + 30));
    CHECK(ListNotices(kNow + 30)[0].id > list[0].id);  // clearing keeps the counter

    // Aged entries vanish from the list even before the next write prunes them.
    CHECK(ListNotices(kNow + 30 + kNoticeMaxAgeDays * kDay + 1).empty());
    REQUIRE(ClearNotices());
}

TEST_CASE("notice_log: a broken file is set aside and new ids start past any it held") {
    const std::filesystem::path path = std::filesystem::path(Instance().data_dir) / L"notices.json";
    const std::filesystem::path bad  = path.wstring() + L".bad";
    std::filesystem::remove(bad);
    { std::ofstream(path, std::ios::binary | std::ios::trunc) << "{\"notices\":[{\"id\":1,"; }
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    REQUIRE(RecordNotice(L"save_failed", {}, now));
    CHECK(std::filesystem::exists(bad));
    const auto list = ListNotices(now);
    REQUIRE(list.size() == 1);
    CHECK(list[0].id >= static_cast<uint64_t>(now));
    REQUIRE(ClearNotices());
    std::filesystem::remove(bad);
}

}  // namespace ombra::test
