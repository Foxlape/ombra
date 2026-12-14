#include "ombra/nv12_converter.h"

#include "ombra/shaders/nv12_Chroma.h"
#include "ombra/shaders/nv12_Luma.h"
#include "ombra/shaders/scale_vs.h"

namespace ombra {

HRESULT Nv12Converter::Init(ID3D11Device* device, uint32_t width, uint32_t height) {
    HRESULT hr = device->CreateVertexShader(kScaleVS, sizeof(kScaleVS), nullptr, vs_.put());
    if (SUCCEEDED(hr)) hr = device->CreatePixelShader(kNv12LumaPS, sizeof(kNv12LumaPS), nullptr, ps_luma_.put());
    if (SUCCEEDED(hr)) hr = device->CreatePixelShader(kNv12ChromaPS, sizeof(kNv12ChromaPS), nullptr, ps_chroma_.put());
    if (FAILED(hr)) return hr;

    const int32_t     params[4] = {static_cast<int32_t>(width) - 1, static_cast<int32_t>(height) - 1, 0, 0};
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(params);
    bd.Usage     = D3D11_USAGE_IMMUTABLE;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    const D3D11_SUBRESOURCE_DATA init{params, 0, 0};
    return device->CreateBuffer(&bd, &init, params_.put());
}

void Nv12Converter::Draw(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* src, const Nv12Target& target) const {
    ID3D11Buffer* params = params_.get();
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs_.get(), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, &params);
    ctx->PSSetShaderResources(0, 1, &src);
    ctx->RSSetState(nullptr);
    ctx->OMSetBlendState(nullptr, nullptr, 0xffffffff);
    ctx->OMSetDepthStencilState(nullptr, 0);

    const auto pass = [&](ID3D11RenderTargetView* rtv, ID3D11PixelShader* ps, uint32_t w, uint32_t h) {
        const D3D11_VIEWPORT vp{0.f, 0.f, static_cast<float>(w), static_cast<float>(h), 0.f, 1.f};
        ctx->RSSetViewports(1, &vp);
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->Draw(3, 0);
    };
    pass(target.luma.get(), ps_luma_.get(), target.width, target.height);
    pass(target.chroma.get(), ps_chroma_.get(), target.width / 2, target.height / 2);

    ID3D11ShaderResourceView* no_srv = nullptr;
    ctx->PSSetShaderResources(0, 1, &no_srv);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
}

HRESULT CreateNv12Target(ID3D11Device* device, ID3D11Texture2D* nv12, Nv12Target& target) {
    D3D11_TEXTURE2D_DESC td{};
    nv12->GetDesc(&td);
    target.width  = td.Width;
    target.height = td.Height;
    // The view's format picks the plane: R8 is Y, R8G8 is CbCr.
    D3D11_RENDER_TARGET_VIEW_DESC rd{};
    rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    rd.Format        = DXGI_FORMAT_R8_UNORM;
    const HRESULT hr = device->CreateRenderTargetView(nv12, &rd, target.luma.put());
    if (FAILED(hr)) return hr;
    rd.Format = DXGI_FORMAT_R8G8_UNORM;
    return device->CreateRenderTargetView(nv12, &rd, target.chroma.put());
}

}  // namespace ombra
