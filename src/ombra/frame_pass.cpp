#include "ombra/frame_pass.h"

#include "ombra/json.h"
#include "ombra/log.h"

#include <dxgi1_2.h>

#include <cstdio>

namespace ombra {
namespace {

using winrt::com_ptr;

// A line longer than this from the add-on is refused: its answers are a few dozen bytes.
constexpr size_t kMaxLineBytes = 4096;

std::string Hr(const char* what, HRESULT hr) {
    char buf[160];
    std::snprintf(buf, sizeof(buf), "%s failed (0x%08lX)", what, static_cast<unsigned long>(hr));
    return buf;
}

// A BGRA texture other processes open by an NT handle, guarded by a keyed mutex.
bool MakeShared(ID3D11Device* device, uint32_t w, uint32_t h, com_ptr<ID3D11Texture2D>& tex,
                com_ptr<IDXGIKeyedMutex>& mutex, std::string& error) {
    D3D11_TEXTURE2D_DESC td{};
    td.Width            = w;
    td.Height           = h;
    td.MipLevels        = 1;
    td.ArraySize        = 1;
    td.Format           = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.BindFlags        = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    td.MiscFlags        = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    const HRESULT hr    = device->CreateTexture2D(&td, nullptr, tex.put());
    if (FAILED(hr)) {
        error = Hr("CreateTexture2D(shared)", hr);
        return false;
    }
    mutex = tex.as<IDXGIKeyedMutex>();
    return true;
}

// `tex`'s NT handle as a handle in `process`; 0 when it couldn't be.
uint64_t ShareInto(ID3D11Texture2D* tex, HANDLE process) {
    com_ptr<IDXGIResource1> resource;
    HANDLE                  local = nullptr;
    if (FAILED(tex->QueryInterface(IID_PPV_ARGS(resource.put()))) ||
        FAILED(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr,
                                            &local)))
        return 0;
    HANDLE remote = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), local, process, &remote, 0, FALSE,
                         DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE))
        return 0;
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(remote));
}

const JsonValue* Typed(const JsonValue& msg, const char* type) {
    const JsonValue* t = msg.Find("type");
    return t && t->type == JsonValue::Type::String && t->str == type ? t : nullptr;
}

}  // namespace

bool AddonFramePass::Io(bool write, void* data, DWORD size, DWORD& done) {
    if (!io_event_) io_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!io_event_) return false;
    OVERLAPPED ov{};
    ov.hEvent = io_event_;
    done      = 0;
    const BOOL started = write ? WriteFile(pipe_, data, size, nullptr, &ov) : ReadFile(pipe_, data, size, nullptr, &ov);
    if (!started && GetLastError() != ERROR_IO_PENDING) return false;
    if (WaitForSingleObject(io_event_, kFramePassSyncTimeoutMs) != WAIT_OBJECT_0) {
        CancelIoEx(pipe_, &ov);
        GetOverlappedResult(pipe_, &ov, &done, TRUE);  // the cancel lands before `ov` goes away
        timed_out_ = true;
        return false;
    }
    return GetOverlappedResult(pipe_, &ov, &done, FALSE) != 0;
}

bool AddonFramePass::Send(const std::string& line) {
    std::string data = line + "\n";
    DWORD       wrote = 0;
    return Io(true, data.data(), static_cast<DWORD>(data.size()), wrote) && wrote == data.size();
}

bool AddonFramePass::Receive(std::string& line) {
    for (;;) {
        const size_t nl = pending_.find('\n');
        if (nl != std::string::npos) {
            line = pending_.substr(0, nl);
            pending_.erase(0, nl + 1);
            return true;
        }
        if (pending_.size() > kMaxLineBytes) return false;
        char  buf[1024];
        DWORD got = 0;
        if (!Io(false, buf, sizeof(buf), got) || got == 0) return false;
        pending_.append(buf, got);
    }
}

AddonFramePass::~AddonFramePass() {
    if (io_event_) CloseHandle(io_event_);
}

bool AddonFramePass::Open(ID3D11Device* device, uint32_t width, uint32_t height, uint32_t fps, uint32_t frames,
                          std::string& error) {
    fps_ = fps;
    device->GetImmediateContext(context_.put());
    if (!MakeShared(device, width, height, in_, in_mutex_, error) ||
        !MakeShared(device, width, height, out_, out_mutex_, error))
        return false;
    const uint64_t in_handle  = ShareInto(in_.get(), addon_);
    const uint64_t out_handle = ShareInto(out_.get(), addon_);
    if (!in_handle || !out_handle) {
        error = "couldn't hand the frames to the add-on";
        Log::Warn("frame pass: sharing a texture failed (%lu)", GetLastError());
        return false;
    }
    DXGI_ADAPTER_DESC desc{};
    {
        com_ptr<IDXGIDevice>  dxgi;
        com_ptr<IDXGIAdapter> adapter;
        if (FAILED(device->QueryInterface(IID_PPV_ARGS(dxgi.put()))) || FAILED(dxgi->GetAdapter(adapter.put())) ||
            FAILED(adapter->GetDesc(&desc))) {
            error = "couldn't name the GPU for the add-on";
            return false;
        }
    }
    char luid[17];
    std::snprintf(luid, sizeof(luid), "%08lx%08lx", static_cast<unsigned long>(desc.AdapterLuid.HighPart),
                  static_cast<unsigned long>(desc.AdapterLuid.LowPart));

    JsonValue open = JsonValue::MakeObject();
    open.Set("type", JsonValue::MakeStr("open"));
    open.Set("adapter", JsonValue::MakeStr(luid));
    open.Set("width", JsonValue::MakeNum(width));
    open.Set("height", JsonValue::MakeNum(height));
    open.Set("fps", JsonValue::MakeNum(fps));
    open.Set("out_fps", JsonValue::MakeNum(out_fps_));
    open.Set("frames", JsonValue::MakeNum(frames));
    open.Set("input", JsonValue::MakeNum(static_cast<double>(in_handle)));
    open.Set("output", JsonValue::MakeNum(static_cast<double>(out_handle)));
    std::string line;
    if (!Send(WriteJsonCompact(open)) || !Receive(line)) {
        error = Lost();
        return false;
    }
    try {
        if (Typed(ParseJson(line), "open")) return true;
    } catch (const std::string&) {
    }
    error = "the add-on didn't take the frames";
    Log::Warn("frame pass: the add-on answered open with %.200s", line.c_str());
    return false;
}

bool AddonFramePass::Answer(const char* type, ID3D11Texture2D* frame, bool& out, std::string& error) {
    std::string line;
    if (!Receive(line)) {
        error = Lost();
        return false;
    }
    const JsonValue* output = nullptr;
    JsonValue        msg;
    try {
        msg = ParseJson(line);
        if (Typed(msg, type)) output = msg.Find("output");
    } catch (const std::string&) {
    }
    if (!output || output->type != JsonValue::Type::Bool) {
        error = "the add-on's frame pass failed";
        Log::Warn("frame pass: the add-on answered %s with %.200s", type, line.c_str());
        return false;
    }
    out = output->b;
    if (!out) return true;
    HRESULT hr = out_mutex_->AcquireSync(1, kFramePassSyncTimeoutMs);
    if (hr != S_OK) {
        error = hr == static_cast<HRESULT>(WAIT_TIMEOUT) ? "the add-on didn't hand its frame over" : Hr("AcquireSync(output)", hr);
        return false;
    }
    context_->CopyResource(frame, out_.get());
    out_mutex_->ReleaseSync(0);
    return true;
}

bool AddonFramePass::Frame(ID3D11Texture2D* frame, uint32_t index, double time_s, bool& out, std::string& error) {
    const HRESULT hr = in_mutex_->AcquireSync(0, kFramePassSyncTimeoutMs);
    if (hr != S_OK) {
        error = hr == static_cast<HRESULT>(WAIT_TIMEOUT) ? "the add-on didn't give the last frame back" : Hr("AcquireSync(input)", hr);
        return false;
    }
    context_->CopyResource(in_.get(), frame);
    in_mutex_->ReleaseSync(1);
    JsonValue msg = JsonValue::MakeObject();
    msg.Set("type", JsonValue::MakeStr("frame"));
    msg.Set("index", JsonValue::MakeNum(index));
    msg.Set("time", JsonValue::MakeNum(time_s));
    if (!Send(WriteJsonCompact(msg))) {
        error = Lost();
        return false;
    }
    return Answer("frame", frame, out, error);
}

bool AddonFramePass::Flush(ID3D11Texture2D* frame, bool& out, std::string& error) {
    if (!Send(R"({"type":"end"})")) {
        error = Lost();
        return false;
    }
    if (!Answer("end", frame, out, error)) return false;
    if (out && ++flushed_ > FramePassFlushLimit(fps_)) {
        error = "the add-on kept handing frames back after the last one";
        return false;
    }
    return true;
}

void AddonFramePass::Done(bool ok, const std::string& error) {
    JsonValue msg = JsonValue::MakeObject();
    msg.Set("type", JsonValue::MakeStr(ok ? "done" : "error"));
    if (!ok) msg.Set("message", JsonValue::MakeStr(error));
    Send(WriteJsonCompact(msg));  // it may be gone already
}

}  // namespace ombra
