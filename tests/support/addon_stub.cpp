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
// The rest say hello first (4 when that fails) and exit 0 when all went as described, else the
// step's number (10 and up):
//   read                            clip_read: reads "ftyp" through the handle; the path itself
//                                   won't open
//   refused <type>                  <type> is refused with not_allowed
//   write <label>                   clip_write: can't unhide or delete the file; copies its clip
//                                   through the handles; finishing with
//                                   the handle open is still_open; finishing after closing it works
//   junk                            clip_write of something that isn't a clip: finishing is
//                                   not_a_clip
//   abandon                         clip_write: writes its clip in, then exits without finishing
//   progress                        progress 0.5 "Blurring", then as wait
//   frames <fps>                    frame_pass at <fps> (the clip's when empty): keeps the frames
//                                   that rate needs, painted solid blue; then clip_write_finish
//   frames-hang                     frame_pass, takes the frames, then never answers one
//   frames-crash                    frame_pass, answers 3 frames, then crashes (as crash)
// Windows subsystem, so it never opens a console window.

#include "ombra/json.h"

#include <windows.h>
#include <d3d11_1.h>
#include <dxgi1_4.h>
#include <winrt/base.h>

#include <cmath>
#include <cstring>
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

std::string g_pending;
int         g_next_id = 2;  // the hello is 1

// Sends {"type":type, "id", ...fields} and returns the reply (null when the connection broke).
ombra::JsonValue Request(const std::string& type, ombra::JsonValue fields = ombra::JsonValue::MakeObject()) {
    fields.Set("type", ombra::JsonValue::MakeStr(type));
    fields.Set("id", ombra::JsonValue::MakeNum(g_next_id++));
    std::string line;
    if (!WriteLine(ombra::WriteJsonCompact(fields)) || !ReadLine(g_pending, line)) return {};
    try {
        return ombra::ParseJson(line);
    } catch (const std::string&) {
        return {};
    }
}

bool Ok(const ombra::JsonValue& reply) {
    const ombra::JsonValue* ok = reply.Find("ok");
    return !ok || ok->type != ombra::JsonValue::Type::Bool || ok->b;
}

std::string ErrorOf(const ombra::JsonValue& reply) {
    const ombra::JsonValue* e = reply.Find("error");
    return e && e->type == ombra::JsonValue::Type::String ? e->str : std::string();
}

HANDLE HandleOf(const ombra::JsonValue& reply) {
    const ombra::JsonValue* h = reply.Find("handle");
    if (!h || h->type != ombra::JsonValue::Type::Number) return nullptr;
    return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(h->num));
}

// Copies all of `from` (from its start) into `to`.
bool Copy(HANDLE from, HANDLE to) {
    SetFilePointer(from, 0, nullptr, FILE_BEGIN);
    char  buf[64 * 1024];
    DWORD got = 0;
    while (ReadFile(from, buf, sizeof(buf), &got, nullptr) && got) {
        DWORD wrote = 0;
        if (!WriteFile(to, buf, got, &wrote, nullptr) || wrote != got) return false;
    }
    return true;
}

int Hello() {
    std::string line;
    if (!WriteLine(R"({"type":"hello","api":1,"id":1})") || !ReadLine(g_pending, line)) return 4;
    return line.find("\"ok\":true") == std::string::npos ? 4 : 0;
}

// Opens the clip it was handed, read only; null on any failure.
HANDLE ReadClip(std::wstring* path = nullptr) {
    const ombra::JsonValue read = Request("clip_read");
    if (!Ok(read)) return nullptr;
    if (path) {
        const ombra::JsonValue* p = read.Find("path");
        if (!p || p->type != ombra::JsonValue::Type::String) return nullptr;
        const int n = MultiByteToWideChar(CP_UTF8, 0, p->str.c_str(), -1, nullptr, 0);
        path->assign(n, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, p->str.c_str(), -1, path->data(), n);
        path->pop_back();
    }
    return HandleOf(read);
}

HANDLE WriteClip(const std::wstring& label) {
    ombra::JsonValue fields = ombra::JsonValue::MakeObject();
    if (!label.empty()) {
        std::string s(WideCharToMultiByte(CP_UTF8, 0, label.c_str(), -1, nullptr, 0, nullptr, nullptr), '\0');
        WideCharToMultiByte(CP_UTF8, 0, label.c_str(), -1, s.data(), static_cast<int>(s.size()), nullptr, nullptr);
        s.pop_back();
        fields.Set("label", ombra::JsonValue::MakeStr(s));
    }
    const ombra::JsonValue reply = Request("clip_write", std::move(fields));
    return Ok(reply) ? HandleOf(reply) : nullptr;
}

// The frame connection's lines (frame_pass.h): its own pipe, read like the API's.
struct FrameLink {
    HANDLE      pipe = nullptr;
    std::string pending;
    bool Send(const std::string& line) const {
        const std::string data  = line + "\n";
        DWORD             wrote = 0;
        return WriteFile(pipe, data.data(), static_cast<DWORD>(data.size()), &wrote, nullptr) && wrote == data.size();
    }
    ombra::JsonValue Receive() {
        for (;;) {
            const size_t nl = pending.find('\n');
            if (nl != std::string::npos) {
                const std::string line = pending.substr(0, nl);
                pending.erase(0, nl + 1);
                try {
                    return ombra::ParseJson(line);
                } catch (const std::string&) {
                    return {};
                }
            }
            char  buf[1024];
            DWORD got = 0;
            if (!ReadFile(pipe, buf, sizeof(buf), &got, nullptr) || got == 0) return {};
            pending.append(buf, got);
        }
    }
};

std::string TypeOf(const ombra::JsonValue& msg) {
    const ombra::JsonValue* t = msg.Find("type");
    return t && t->type == ombra::JsonValue::Type::String ? t->str : std::string();
}

double NumOf(const ombra::JsonValue& msg, const char* key) {
    const ombra::JsonValue* v = msg.Find(key);
    return v && v->type == ombra::JsonValue::Type::Number ? v->num : -1;
}

int FramesMode(const std::wstring& mode, const std::wstring& arg) {
    ombra::JsonValue fields = ombra::JsonValue::MakeObject();
    fields.Set("label", ombra::JsonValue::MakeStr("Frames"));
    if (!arg.empty()) fields.Set("fps", ombra::JsonValue::MakeNum(_wtoi(arg.c_str())));
    const ombra::JsonValue reply = Request("frame_pass", std::move(fields));
    FrameLink              link{HandleOf(reply)};
    if (!Ok(reply) || !link.pipe) return 10;

    const ombra::JsonValue open = link.Receive();
    if (TypeOf(open) != "open") return 11;
    using winrt::com_ptr;
    const std::string luid_text = open.Find("adapter") ? open.Find("adapter")->str : std::string();
    const uint64_t    luid_num  = _strtoui64(luid_text.c_str(), nullptr, 16);
    LUID              luid{static_cast<DWORD>(luid_num & 0xFFFFFFFFu), static_cast<LONG>(luid_num >> 32)};
    com_ptr<IDXGIFactory4> factory;
    com_ptr<IDXGIAdapter>  adapter;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.put()))) ||
        FAILED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(adapter.put()))))
        return 12;
    com_ptr<ID3D11Device>        device;
    com_ptr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(adapter.get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                 nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put())))
        return 13;
    com_ptr<ID3D11Device1>   device1 = device.as<ID3D11Device1>();
    com_ptr<ID3D11Texture2D> in, out;
    const auto shared = [&](const char* key) {
        return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(NumOf(open, key)));
    };
    if (FAILED(device1->OpenSharedResource1(shared("input"), IID_PPV_ARGS(in.put()))) ||
        FAILED(device1->OpenSharedResource1(shared("output"), IID_PPV_ARGS(out.put()))))
        return 14;
    com_ptr<IDXGIKeyedMutex>        in_mutex = in.as<IDXGIKeyedMutex>(), out_mutex = out.as<IDXGIKeyedMutex>();
    com_ptr<ID3D11RenderTargetView> target;
    if (FAILED(device->CreateRenderTargetView(out.get(), nullptr, target.put()))) return 15;
    if (!link.Send(R"({"type":"open"})")) return 16;

    const double fps = NumOf(open, "fps"), out_fps = NumOf(open, "out_fps");
    int          answered = 0;
    for (;;) {
        const ombra::JsonValue msg  = link.Receive();
        const std::string      type = TypeOf(msg);
        if (type == "end") {
            if (!link.Send(R"({"type":"end","output":false})")) return 17;
            continue;
        }
        if (type == "done") break;
        if (type != "frame") return 18;
        if (mode == L"frames-hang") {
            std::string line;
            while (ReadLine(g_pending, line)) {
            }
            return 0;
        }
        if (mode == L"frames-crash" && answered == 3) return static_cast<int>(0xC0000005);
        // Input frame i is kept when it is the first at or past the next output tick.
        const double i    = NumOf(msg, "index");
        const bool   keep = std::ceil(i * out_fps / fps) < std::ceil((i + 1) * out_fps / fps);
        if (in_mutex->AcquireSync(1, 5000) != S_OK) return 19;
        in_mutex->ReleaseSync(0);
        if (keep) {
            if (out_mutex->AcquireSync(0, 5000) != S_OK) return 20;
            const float blue[4] = {0.f, 0.f, 1.f, 1.f};
            context->ClearRenderTargetView(target.get(), blue);
            out_mutex->ReleaseSync(1);
        }
        if (!link.Send(keep ? R"({"type":"frame","output":true})" : R"({"type":"frame","output":false})")) return 21;
        ++answered;
    }
    CloseHandle(link.pipe);
    return Ok(Request("clip_write_finish")) ? 0 : 22;
}

int ClipMode(const std::wstring& mode, const std::wstring& arg) {
    if (const int hello = Hello()) return hello;
    if (mode.rfind(L"frames", 0) == 0) return FramesMode(mode, arg);
    if (mode == L"refused") {
        std::string type;  // ASCII request names
        for (const wchar_t c : arg) type += static_cast<char>(c);
        const ombra::JsonValue reply = Request(type);
        return !Ok(reply) && ErrorOf(reply) == "not_allowed" ? 0 : 10;
    }
    if (mode == L"progress") {
        ombra::JsonValue fields = ombra::JsonValue::MakeObject();
        fields.Set("fraction", ombra::JsonValue::MakeNum(0.5));
        fields.Set("text", ombra::JsonValue::MakeStr("Blurring"));
        if (!Ok(Request("progress", std::move(fields)))) return 10;
        std::string line;
        while (ReadLine(g_pending, line)) {
        }
        return 0;
    }
    std::wstring path;
    const HANDLE clip = ReadClip(&path);
    if (!clip) return 10;
    if (mode == L"read") {
        char  head[8]{};
        DWORD got = 0;
        if (!ReadFile(clip, head, sizeof(head), &got, nullptr) || got != 8 || std::memcmp(head + 4, "ftyp", 4) != 0)
            return 11;
        CloseHandle(clip);
        return OpenError(path, GENERIC_READ) == ERROR_ACCESS_DENIED ? 0 : 12;
    }
    const HANDLE out = WriteClip(mode == L"write" ? arg : std::wstring());
    if (!out) return 13;
    if (mode == L"junk") {
        DWORD wrote = 0;
        WriteFile(out, "not a clip", 10, &wrote, nullptr);
        CloseHandle(out);
        const ombra::JsonValue finish = Request("clip_write_finish");
        return !Ok(finish) && ErrorOf(finish) == "not_a_clip" ? 0 : 14;
    }
    FILE_BASIC_INFO basic{};
    basic.FileAttributes = FILE_ATTRIBUTE_NORMAL;
    if (SetFileInformationByHandle(out, FileBasicInfo, &basic, sizeof(basic))) return 18;  // unhid it
    FILE_DISPOSITION_INFO gone{TRUE};
    if (SetFileInformationByHandle(out, FileDispositionInfo, &gone, sizeof(gone))) return 19;  // deleted it
    if (!Copy(clip, out)) return 15;
    CloseHandle(clip);
    if (mode == L"abandon") return 0;
    const ombra::JsonValue early = Request("clip_write_finish");
    if (Ok(early) || ErrorOf(early) != "still_open") return 16;
    CloseHandle(out);
    return Ok(Request("clip_write_finish")) ? 0 : 17;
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
    if (mode == L"read" || mode == L"refused" || mode == L"write" || mode == L"junk" || mode == L"abandon" ||
        mode == L"progress" || mode == L"frames" || mode == L"frames-hang" || mode == L"frames-crash")
        return ClipMode(mode, lines[1]);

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
