// Add-ons (addon_manifest.h): manifest parsing and the installed-add-ons scan. No GPU, no engine.

#include <doctest/doctest.h>

#include "support/test_env.h"

#include "ombra/addon_launch.h"
#include "ombra/addon_manifest.h"
#include "ombra/paths.h"
#include "ombra/util.h"

#include <windows.h>
#include <sddl.h>

#include <filesystem>
#include <fstream>
#include <string>

namespace ombra::test {

namespace {

namespace fs = std::filesystem;

// A valid clip-action manifest, with `rest` (",\"key\":value...") added before the closing brace.
std::string ManifestWith(const std::string& id = "motion-blur", const std::string& version = "1.2.3",
                         const std::string& rest = "") {
    return R"({"id":")" + id + R"(","name":"Motion blur","version":")" + version +
           R"(","author":"Ombra","api":1,"entry":"bin/blur.exe","scopes":["clip_read","clip_write","progress"],)"
           R"("triggers":["clip_action"],"clip_actions":[{"id":"blur","title":"Motion blur..."}])" +
           rest + "}";
}

std::optional<AddonManifest> Parse(const std::string& text, std::string* error_out = nullptr) {
    std::string error;
    std::optional<AddonManifest> m = ParseAddonManifest(text, error);
    if (error_out) *error_out = error;
    return m;
}

void WriteText(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

}  // namespace

TEST_CASE("addons: a full manifest parses") {
    std::string error;
    const std::optional<AddonManifest> m = Parse(ManifestWith(), &error);
    REQUIRE_MESSAGE(m, error);
    CHECK(m->id == "motion-blur");
    CHECK(m->name == "Motion blur");
    CHECK(m->version == AddonVersion{1, 2, 3});
    CHECK(m->author == "Ombra");
    CHECK(m->api == 1);
    CHECK(m->entry == "bin\\blur.exe");
    CHECK(HasScope(m->scopes, AddonScope::kClipRead));
    CHECK(HasScope(m->scopes, AddonScope::kClipWrite));
    CHECK(HasScope(m->scopes, AddonScope::kProgress));
    CHECK_FALSE(HasScope(m->scopes, AddonScope::kClips));
    CHECK(m->access == AddonAccess::kConfined);
    CHECK(m->triggers == static_cast<uint32_t>(AddonTrigger::kClipAction));
    REQUIRE(m->clip_actions.size() == 1);
    CHECK(m->clip_actions[0].id == "blur");
    CHECK(m->clip_actions[0].title == "Motion blur...");
}

TEST_CASE("addons: unknown fields are ignored, unknown values that decide access are refused") {
    CHECK(Parse(ManifestWith("a", "1.0.0", R"(,"future_field":{"x":1})")));
    CHECK(Parse(ManifestWith("a", "1.0.0", R"(,"access":"full")"))->access == AddonAccess::kFull);
    CHECK_FALSE(Parse(ManifestWith("a", "1.0.0", R"(,"access":"admin")")));
    CHECK_FALSE(Parse(R"({"id":"a","name":"A","version":"1.0.0","author":"x","api":1,"entry":"a.exe",)"
                      R"("scopes":["delete_clips"],"triggers":["clip_saved"]})"));
    CHECK_FALSE(Parse(R"({"id":"a","name":"A","version":"1.0.0","author":"x","api":1,"entry":"a.exe",)"
                      R"("triggers":["on_boot"]})"));
    CHECK(Parse(R"({"id":"a","name":"A","version":"1.0.0","author":"x","api":1,"entry":"a.exe",)"
                R"("triggers":["clip_saved"]})"));
}

TEST_CASE("addons: ids") {
    for (const char* good : {"a", "motion-blur", "ombra.league", "x1.y-2", "abcdefghijabcdefghijabcdefghijabcdefghij"})
        CHECK_MESSAGE(ValidAddonId(good), good);
    for (const char* bad : {"", "Motion", "a..b", ".a", "a.", "a-", "-a", "a_b", "a b", "a/b", "\xc3\xa9",
                            "abcdefghijabcdefghijabcdefghijabcdefghijk"})
        CHECK_FALSE_MESSAGE(ValidAddonId(bad), bad);
}

TEST_CASE("addons: versions") {
    CHECK(ParseAddonVersion("0.0.0") == AddonVersion{0, 0, 0});
    CHECK(ParseAddonVersion("10.20.30") == AddonVersion{10, 20, 30});
    for (const char* bad : {"", "1", "1.2", "1.2.3.4", "01.2.3", "1.2.3-beta", "v1.2.3", "1..3", "4294967296.0.0", " 1.2.3"})
        CHECK_FALSE_MESSAGE(ParseAddonVersion(bad), bad);
    CHECK(AddonVersion{1, 10, 0} > AddonVersion{1, 9, 9});
    CHECK(AddonVersionText({2, 0, 11}) == "2.0.11");
}

TEST_CASE("addons: the entry stays inside the add-on's folder") {
    auto with_entry = [](const std::string& entry) {
        return Parse(R"({"id":"a","name":"A","version":"1.0.0","author":"x","api":1,"entry":")" + entry +
                     R"(","triggers":["clip_saved"]})");
    };
    CHECK(with_entry("a.exe"));
    CHECK(with_entry("bin/A.EXE")->entry == "bin\\A.EXE");
    for (const char* bad : {"", "a.dll", "../a.exe", "bin/../../a.exe", "./a.exe", "C:/a.exe", "C:a.exe",
                            "/a.exe", "\\\\\\\\server\\\\a.exe", "bin//a.exe", "a.exe.", "bin./a.exe", "a .exe ",
                            "a?.exe", "a\\u0001.exe"})
        CHECK_FALSE_MESSAGE(with_entry(bad), bad);
}

TEST_CASE("addons: triggers and what they start must agree") {
    const std::string head = R"({"id":"a","name":"A","version":"1.0.0","author":"x","api":1,"entry":"a.exe",)";
    CHECK_FALSE(Parse(head + R"("triggers":["clip_action"]})"));                       // no actions
    CHECK_FALSE(Parse(head + R"("triggers":["clip_saved"],"clip_actions":[{"id":"b","title":"B"}]})"));
    CHECK_FALSE(Parse(head + R"("triggers":["game"]})"));                              // no games
    CHECK(Parse(head + R"("triggers":["game"],"games":["League of Legends.exe"]})"));
    CHECK_FALSE(Parse(head + R"("triggers":["clip_action"],"clip_actions":[{"id":"b","title":"B"},{"id":"b","title":"C"}]})"));
    CHECK_FALSE(Parse(head + R"("triggers":[]})"));
    CHECK_FALSE(Parse(head.substr(0, head.size() - 1) + "}"));                          // no triggers
}

TEST_CASE("addons: required fields and their shapes") {
    std::string error;
    CHECK_FALSE(Parse("not json", &error));
    CHECK(error.find("JSON") != std::string::npos);
    CHECK_FALSE(Parse("[]"));
    CHECK_FALSE(Parse(R"({"type":"skin"})", &error));
    CHECK(error.find("skin") != std::string::npos);
    for (const char* field : {"id", "name", "version", "author", "api", "entry"}) {
        // Drop one field from an otherwise valid manifest by renaming its key.
        std::string text = ManifestWith();
        const std::string key = std::string("\"") + field + "\":";
        const size_t at = text.find(key);
        REQUIRE(at != std::string::npos);
        text.replace(at, key.size(), std::string("\"x_") + field + "\":");
        CHECK_FALSE_MESSAGE(Parse(text), field);
    }
    CHECK_FALSE(Parse(ManifestWith("a", "1.0.0").replace(ManifestWith("a", "1.0.0").find("\"api\":1"), 7, "\"api\":0")));
    CHECK_FALSE(Parse(ManifestWith("a", "1.0.0").replace(ManifestWith("a", "1.0.0").find("\"api\":1"), 7, "\"api\":1.5")));
}

TEST_CASE("addons: the scan keeps the highest valid version of each id") {
    const fs::path root = fs::path(TestOutputPath(L"addons-scan"));
    fs::remove_all(root);
    WriteText(root / "motion-blur" / "1.0.0" / "addon.json", ManifestWith("motion-blur", "1.0.0"));
    WriteText(root / "motion-blur" / "1.10.0" / "addon.json", ManifestWith("motion-blur", "1.10.0"));
    WriteText(root / "motion-blur" / "1.9.0" / "addon.json", ManifestWith("motion-blur", "1.9.0"));
    // Invalid, folder lies about its version, folder lies about its id, too new an API: all skipped.
    WriteText(root / "motion-blur" / "2.0.0" / "addon.json", "{");
    WriteText(root / "motion-blur" / "3.0.0" / "addon.json", ManifestWith("motion-blur", "1.0.0"));
    WriteText(root / "other" / "1.0.0" / "addon.json", ManifestWith("motion-blur", "1.0.0"));
    std::string needs_api_9 = ManifestWith("future", "1.0.0");
    needs_api_9.replace(needs_api_9.find("\"api\":1"), 7, "\"api\":9");
    WriteText(root / "future" / "1.0.0" / "addon.json", needs_api_9);
    // Too large to read.
    WriteText(root / "big" / "1.0.0" / "addon.json", ManifestWith("big", "1.0.0", ",\"pad\":\"" +
                                                    std::string(kAddonManifestMaxBytes, 'x') + "\""));
    WriteText(root / "watermark" / "0.1.0" / "addon.json", ManifestWith("watermark", "0.1.0"));
    fs::create_directories(root / "empty" / "1.0.0");

    const std::vector<InstalledAddon> found = ScanAddons(root.wstring(), 1);
    REQUIRE(found.size() == 2);
    CHECK(found[0].manifest.id == "motion-blur");
    CHECK(found[0].manifest.version == AddonVersion{1, 10, 0});
    CHECK(found[0].dir == (root / "motion-blur" / "1.10.0").wstring());
    CHECK(found[0].entry_path == (root / "motion-blur" / "1.10.0").wstring() + L"\\bin\\blur.exe");
    CHECK(found[1].manifest.id == "watermark");

    CHECK(ScanAddons(root.wstring(), 9).size() == 3);  // "future" fits a newer API
    CHECK(ScanAddons((root / "missing").wstring(), 1).empty());
    CHECK(ScanAddons(L"", 1).empty());
}

TEST_CASE("addons: an isolated instance keeps its add-ons in its own folder") {
    CHECK(AddonsRoot() == Instance().data_dir + L"\\addons");
    CHECK(Instance().isolated);
}

namespace {

// Installs ombra-addon-stub.exe as add-on `id` under this run's add-ons root, doing `instructions`
// (addon_stub.cpp's stub.txt).
InstalledAddon InstallStub(const std::string& id, const std::string& instructions, bool full_access = false) {
    wchar_t self[MAX_PATH]{};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    const fs::path stub = fs::path(self).parent_path() / L"ombra-addon-stub.exe";
    const fs::path dir  = fs::path(AddonsRoot()) / id / "1.0.0";
    fs::remove_all(dir);
    fs::create_directories(dir);
    fs::copy_file(stub, dir / L"stub.exe");
    WriteText(dir / "stub.txt", instructions);
    WriteText(dir / "addon.json", R"({"id":")" + id + R"(","name":"Stub","version":"1.0.0","author":"Tests","api":1,)"
                                  R"("entry":"stub.exe","triggers":["clip_saved"])" +
                                  (full_access ? R"(,"access":"full")" : "") + "}");
    for (InstalledAddon& a : ScanAddons(AddonsRoot(), 1))
        if (a.manifest.id == id) return a;
    FAIL("the stub add-on didn't scan");
    return {};
}

// One line from an overlapped pipe handle, or "" after `timeout_ms` or a closed pipe.
std::string ReadLineFrom(HANDLE pipe, DWORD timeout_ms) {
    std::string    text;
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    OVERLAPPED     ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    while (text.find('\n') == std::string::npos) {
        char  buf[1024];
        DWORD got = 0;
        ResetEvent(ov.hEvent);
        if (!ReadFile(pipe, buf, sizeof(buf), nullptr, &ov)) {
            if (GetLastError() != ERROR_IO_PENDING) break;
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline || WaitForSingleObject(ov.hEvent, static_cast<DWORD>(deadline - now)) != WAIT_OBJECT_0) {
                CancelIoEx(pipe, &ov);
                GetOverlappedResult(pipe, &ov, &got, TRUE);
                break;
            }
        }
        if (!GetOverlappedResult(pipe, &ov, &got, FALSE) || got == 0) break;
        text.append(buf, got);
    }
    CloseHandle(ov.hEvent);
    const size_t nl = text.find('\n');
    return nl == std::string::npos ? std::string() : text.substr(0, nl);
}

// A stand-in for Ombra's pipe: one listening instance with the same owner-only DACL.
struct OwnerOnlyPipe {
    std::wstring name;
    HANDLE       h = INVALID_HANDLE_VALUE;
    OwnerOnlyPipe() {
        name = L"\\\\.\\pipe\\OmbraAddonTest-" + std::to_wstring(GetCurrentProcessId());
        PSECURITY_DESCRIPTOR sd = nullptr;
        ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;GA;;;OW)(A;;GA;;;SY)", SDDL_REVISION_1, &sd, nullptr);
        SECURITY_ATTRIBUTES sa{sizeof(sa), sd, FALSE};
        h = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_REJECT_REMOTE_CLIENTS, 4, 4096,
                             4096, 0, &sa);
        LocalFree(sd);
    }
    ~OwnerOnlyPipe() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};

struct ContainerCleanup {
    std::string id;
    ~ContainerCleanup() { DeleteAddonContainer(id); }
};

}  // namespace

TEST_CASE("addons: an isolated instance's containers never share the installed Ombra's") {
    const std::wstring name = AddonContainerName("abcdefghijabcdefghijabcdefghijabcdefghij");
    CHECK(name.rfind(L"Ombra.Addon.abcdefghij", 0) == 0);
    CHECK(name != L"Ombra.Addon.abcdefghijabcdefghijabcdefghijabcdefghij");
    CHECK(name.size() <= 64);
}

TEST_CASE("addons: a confined add-on talks only over the connection it was handed") {
    const OwnerOnlyPipe ombra_pipe;
    REQUIRE(ombra_pipe.h != INVALID_HANDLE_VALUE);
    const std::wstring user_file = TestOutputPath(L"addons-user-file.txt");
    WriteText(user_file, "private");

    for (const bool full_access : {false, true}) {
        CAPTURE(full_access);
        const std::string      id = full_access ? "stub-full" : "stub-confined";
        const ContainerCleanup cleanup{id};
        const InstalledAddon   addon = InstallStub(
            id, "probe\n" + NarrowUtf8(ombra_pipe.name) + "\n" + NarrowUtf8(user_file) + "\n", full_access);
        std::string                 error;
        std::optional<AddonProcess> process = LaunchAddon(addon, error);
        REQUIRE_MESSAGE(process, error);
        const HANDLE pipe = process->TakePipe();
        REQUIRE(pipe);
        const std::string line = ReadLineFrom(pipe, 10000);
        if (full_access) {
            CHECK(line == R"({"type":"probe","pipe_by_name":0,"user_file":0})");
        } else {
            CHECK(line == R"({"type":"probe","pipe_by_name":5,"user_file":5})");  // ERROR_ACCESS_DENIED
        }
        CloseHandle(pipe);
    }
}

TEST_CASE("addons: closing an add-on ends its process, and an exit reaches its connection") {
    const ContainerCleanup cleanup{"stub-wait"};
    const InstalledAddon   addon = InstallStub("stub-wait", "wait\n");
    std::string                 error;
    std::optional<AddonProcess> process = LaunchAddon(addon, error);
    REQUIRE_MESSAGE(process, error);
    HANDLE watch = nullptr;
    REQUIRE(DuplicateHandle(GetCurrentProcess(), process->process(), GetCurrentProcess(), &watch, SYNCHRONIZE, FALSE, 0));
    CHECK(WaitForSingleObject(watch, 200) == WAIT_TIMEOUT);  // it waits on its connection
    process->Close();
    CHECK(WaitForSingleObject(watch, 5000) == WAIT_OBJECT_0);
    CloseHandle(watch);

    const ContainerCleanup crash_cleanup{"stub-crash"};
    const InstalledAddon   crashing = InstallStub("stub-crash", "crash\n");
    process = LaunchAddon(crashing, error);
    REQUIRE_MESSAGE(process, error);
    const HANDLE pipe = process->TakePipe();
    REQUIRE(WaitForSingleObject(process->process(), 10000) == WAIT_OBJECT_0);
    DWORD code = 0;
    CHECK(GetExitCodeProcess(process->process(), &code));
    CHECK(code == 0xC0000005);
    CHECK(ReadLineFrom(pipe, 2000).empty());  // broken pipe, not a hang
    CloseHandle(pipe);
}

TEST_CASE("addons: a missing entry fails to start and leaves nothing behind") {
    const ContainerCleanup cleanup{"stub-missing"};
    InstalledAddon addon = InstallStub("stub-missing", "exit\n");
    fs::remove(fs::path(addon.entry_path));
    std::string error;
    CHECK_FALSE(LaunchAddon(addon, error));
    CHECK(error == "couldn't start the add-on");
}

}  // namespace ombra::test
