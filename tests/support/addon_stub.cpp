// ombra-addon-stub.exe: the add-on the tests install (addon_tests.cpp). Never shipped.
//
// It does what `stub.txt` beside it says, one word on the first line, with optional arguments on
// the next lines:
//   probe <pipe name> <file path>   reports, as one JSON line on its connection, what its sandbox
//                                   allowed: opening Ombra's pipe by name and reading a user file
//                                   (the Win32 error of each, 0 for success)
//   exit                            exits 0 at once (a clip action that finished)
//   crash                          exits at once with an access-violation exit code (no real
//                                   fault: a fault would raise a crash dialog on a test machine)
//   wait                            reads until the connection closes, then exits 0
//   hello <action> <clip path>      says hello and exits 0 if the reply's "run" is that clip
//                                   action on that clip, 3 if it names another, 4 if no good reply
// Windows subsystem, so it never opens a console window.

#include "ombra/json.h"

#include <windows.h>

#include <cwchar>
#include <string>

namespace {

HANDLE g_pipe = nullptr;

bool WriteLine(const std::string& line) {
    const std::string data = line + "\n";
    DWORD             wrote = 0;
    return WriteFile(g_pipe, data.data(), static_cast<DWORD>(data.size()), &wrote, nullptr) && wrote == data.size();
}

bool ReadLine(std::string& pending, std::string& line) {
    for (;;) {
        const size_t nl = pending.find('\n');
        if (nl != std::string::npos) {
            line = pending.substr(0, nl);
            pending.erase(0, nl + 1);
            return true;
        }
        char  buf[4096];
        DWORD got = 0;
        if (!ReadFile(g_pipe, buf, sizeof(buf), &got, nullptr) || got == 0) return false;
        pending.append(buf, got);
    }
}

std::wstring Trim(std::wstring s) {
    while (!s.empty() && (s.back() == L'\r' || s.back() == L'\n' || s.back() == L' ')) s.pop_back();
    return s;
}

// stub.txt beside this exe, as lines (UTF-8).
std::wstring ReadInstructions() {
    wchar_t self[MAX_PATH]{};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring path(self);
    path.erase(path.find_last_of(L'\\') + 1);
    path += L"stub.txt";
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return {};
    char  buf[4096];
    DWORD got = 0;
    ReadFile(f, buf, sizeof(buf), &got, nullptr);
    CloseHandle(f);
    const int n = MultiByteToWideChar(CP_UTF8, 0, buf, static_cast<int>(got), nullptr, 0);
    std::wstring text(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, buf, static_cast<int>(got), text.data(), n);
    return text;
}

DWORD OpenError(const std::wstring& path, DWORD access) {
    HANDLE h = CreateFileW(path.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError();
    CloseHandle(h);
    return 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR cmdline, int) {
    const wchar_t* arg = std::wcsstr(cmdline, L"--ombra-pipe=");
    if (!arg) return 2;
    g_pipe = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(_wcstoui64(arg + 13, nullptr, 10)));

    std::wstring lines[3];
    {
        const std::wstring text = ReadInstructions();
        size_t start = 0;
        for (std::wstring& l : lines) {
            const size_t end = text.find(L'\n', start);
            l = Trim(text.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start));
            if (end == std::wstring::npos) break;
            start = end + 1;
        }
    }
    const std::wstring& mode = lines[0];

    if (mode == L"crash") return static_cast<int>(0xC0000005);

    if (mode == L"probe") {
        const DWORD pipe_by_name = OpenError(lines[1], GENERIC_READ | GENERIC_WRITE);
        const DWORD user_file    = OpenError(lines[2], GENERIC_READ);
        WriteLine("{\"type\":\"probe\",\"pipe_by_name\":" + std::to_string(pipe_by_name) +
                  ",\"user_file\":" + std::to_string(user_file) + "}");
    }

    if (mode == L"exit") return 0;

    std::string pending, line;
    if (mode == L"hello") {
        if (!WriteLine(R"({"type":"hello","api":1,"id":1})") || !ReadLine(pending, line)) return 4;
        ombra::JsonValue reply;
        try {
            reply = ombra::ParseJson(line);
        } catch (const std::string&) {
            return 4;
        }
        const ombra::JsonValue* ok  = reply.Find("ok");
        const ombra::JsonValue* run = reply.Find("run");
        if (!ok || !ok->b || !run) return 4;
        auto str = [&](const char* key) {
            const ombra::JsonValue* v = run->Find(key);
            return v && v->type == ombra::JsonValue::Type::String ? v->str : std::string();
        };
        auto narrow = [](const std::wstring& w) {
            std::string s(WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr), '\0');
            WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), static_cast<int>(s.size()), nullptr, nullptr);
            s.pop_back();
            return s;
        };
        return str("trigger") == "clip_action" && str("action") == narrow(lines[1]) && str("path") == narrow(lines[2])
                   ? 0
                   : 3;
    }
    while (ReadLine(pending, line)) {
    }
    return 0;
}
