// BGRA to NV12 on the GPU (shaders/nv12.hlsl, BT.709 limited range), for encoders that don't take
// BGRA: x264 reads the planes back from two textures, Quick Sync encodes one NV12 texture.
#pragma once

#include <windows.h>
#include <d3d11.h>

#include <winrt/base.h>

#include <cstdint>

namespace ombra {

// Where one picture is drawn: its two planes, which may be two textures or one NV12 texture.
struct Nv12Target {
    winrt::com_ptr<ID3D11RenderTargetView> luma;    // R8, width x height
    winrt::com_ptr<ID3D11RenderTargetView> chroma;  // R8G8, half that size
    uint32_t width = 0, height = 0;                 // even
};

class Nv12Converter {
public:
    // `width` x `height`: the picture in the source texture, both even.
    HRESULT Init(ID3D11Device* device, uint32_t width, uint32_t height);

    // Draws `src` into `target`. A target larger than the picture (an encoder's aligned size) gets
    // the picture's last row and column repeated. Binds its own pipeline state on `ctx`; on a shared
    // immediate context the caller holds the device lock.
    void Draw(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* src, const Nv12Target& target) const;

private:
    winrt::com_ptr<ID3D11VertexShader> vs_;
    winrt::com_ptr<ID3D11PixelShader>  ps_luma_, ps_chroma_;
    winrt::com_ptr<ID3D11Buffer>       params_;
};

// The plane views of one NV12 texture, which needs D3D11_BIND_RENDER_TARGET. Don't add
// D3D11_BIND_DECODER for Quick Sync: some Intel drivers refuse the pair, and encode without it.
HRESULT CreateNv12Target(ID3D11Device* device, ID3D11Texture2D* nv12, Nv12Target& target);

}  // namespace ombra
