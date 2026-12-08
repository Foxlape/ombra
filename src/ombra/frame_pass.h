// A frame pass: a step between ReencodeClip's decode and encode that may change the frames. Each
// decoded frame goes in; 0 or 1 frames come out, encoded at the pass's own rate, which is at most
// the source's. Motion blur blends a window of frames and keeps one in N; a watermark changes each
// one. The output starts at the time of the frame its first one answered.
//
// AddonFramePass is the one `ombra.exe export --frame-pass` runs: the frames go to an add-on
// through two shared textures, and the two talk over a pipe the engine made for them
// (protocol.h "frame_pass" has the messages the add-on sees).
#pragma once

#include <windows.h>
#include <d3d11.h>

#include <winrt/base.h>

#include <cstdint>
#include <string>

namespace ombra {

class FramePass {
public:
    virtual ~FramePass() = default;
    // Frames per second it hands back. Fixed before Open: the encoder opens at it.
    virtual uint32_t OutFps() const = 0;
    // Before the first frame, on the device that decodes and encodes. Frames are `width` x
    // `height` BGRA; the source runs at `fps` and holds about `frames` of them.
    virtual bool Open(ID3D11Device* device, uint32_t width, uint32_t height, uint32_t fps, uint32_t frames,
                      std::string& error) = 0;
    // `frame` holds input frame `index`, shown at `time_s` in the source. True with `out` set when
    // the pass wrote a frame to encode into `frame`.
    virtual bool Frame(ID3D11Texture2D* frame, uint32_t index, double time_s, bool& out, std::string& error) = 0;
    // After the last frame, called until `out` is false: frames the pass still holds.
    virtual bool Flush(ID3D11Texture2D* frame, bool& out, std::string& error) = 0;
    // How the export ended, after the file is written (or not).
    virtual void Done(bool ok, const std::string& error) = 0;
};

// Milliseconds AddonFramePass waits for the add-on to answer or let go of a texture before it
// gives up.
inline constexpr DWORD kFramePassSyncTimeoutMs = 10000;
// Frames an add-on may still hand back after the last one: a second of the source.
inline uint32_t FramePassFlushLimit(uint32_t fps) { return fps; }

class AddonFramePass final : public FramePass {
public:
    // `pipe`: overlapped, read and write, the export's end. `addon`: the add-on's process, with
    // PROCESS_DUP_HANDLE, where the textures go. Both stay the caller's. `timeout_ms`: how long it
    // waits on the add-on (INFINITE for a developer's, which a breakpoint may hold).
    AddonFramePass(HANDLE pipe, HANDLE addon, uint32_t out_fps, DWORD timeout_ms = kFramePassSyncTimeoutMs)
        : pipe_(pipe), addon_(addon), out_fps_(out_fps), timeout_ms_(timeout_ms) {}
    ~AddonFramePass() override;
    AddonFramePass(const AddonFramePass&)            = delete;
    AddonFramePass& operator=(const AddonFramePass&) = delete;

    uint32_t OutFps() const override { return out_fps_; }
    bool Open(ID3D11Device* device, uint32_t width, uint32_t height, uint32_t fps, uint32_t frames,
              std::string& error) override;
    bool Frame(ID3D11Texture2D* frame, uint32_t index, double time_s, bool& out, std::string& error) override;
    bool Flush(ID3D11Texture2D* frame, bool& out, std::string& error) override;
    void Done(bool ok, const std::string& error) override;

private:
    // One overlapped read or write on the pipe, given up after timeout_ms_.
    bool Io(bool write, void* data, DWORD size, DWORD& done);
    bool Send(const std::string& line);
    bool Receive(std::string& line);
    // Why the pipe failed, for the error.
    const char* Lost() const {
        return timed_out_ ? "the add-on stopped answering" : "the add-on closed the frame connection";
    }
    // Waits for the add-on's answer to a "frame" or "end" ("type" `type`), then takes its output.
    bool Answer(const char* type, ID3D11Texture2D* frame, bool& out, std::string& error);

    HANDLE                            pipe_  = nullptr;
    HANDLE                            addon_ = nullptr;
    uint32_t                          out_fps_ = 0;
    DWORD                             timeout_ms_ = kFramePassSyncTimeoutMs;
    uint32_t                          fps_ = 0;
    uint32_t                          flushed_ = 0;
    winrt::com_ptr<ID3D11DeviceContext> context_;
    winrt::com_ptr<ID3D11Texture2D>   in_, out_;
    winrt::com_ptr<IDXGIKeyedMutex>   in_mutex_, out_mutex_;
    std::string                       pending_;  // bytes read past the last line
    HANDLE                            io_event_ = nullptr;
    bool                              timed_out_ = false;
};

}  // namespace ombra
