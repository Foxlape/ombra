// Nv12Converter: one NV12 texture (Quick Sync's input) must get the bytes two plane textures get
// (x264's input), and both the BT.709 limited values computed here.

#include <doctest/doctest.h>

#include "ombra/encode_target.h"
#include "ombra/gputopo.h"
#include "ombra/nv12_converter.h"
#include "ombra/util.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

namespace ombra::test {

namespace {

// Neither side is a multiple of 16, so the NV12 texture has padding right and below.
constexpr uint32_t kWidth = 310, kHeight = 180, kAlignedW = 320, kAlignedH = 192;

struct Planes {
    std::vector<uint8_t> y, uv;  // tightly packed, kWidth bytes a row
};

// Noise: every channel changes from pixel to pixel, so a shifted or swapped read can't match.
std::vector<uint8_t> Pattern() {
    std::vector<uint8_t> px(size_t(kWidth) * kHeight * 4);
    uint32_t             seed = 12345;
    for (size_t i = 0; i < px.size(); ++i) {
        seed  = seed * 1664525 + 1013904223;
        px[i] = i % 4 == 3 ? uint8_t{255} : static_cast<uint8_t>(seed >> 24);
    }
    return px;
}

Planes Expected(const std::vector<uint8_t>& px) {
    Planes     p;
    const auto channel = [&](uint32_t x, uint32_t y, int c) { return px[(size_t(y) * kWidth + x) * 4 + c] / 255.0; };
    const auto luma    = [](double r, double g, double b) { return 0.2126 * r + 0.7152 * g + 0.0722 * b; };
    for (uint32_t y = 0; y < kHeight; ++y)
        for (uint32_t x = 0; x < kWidth; ++x)
            p.y.push_back(static_cast<uint8_t>(
                std::lround(16 + 219 * luma(channel(x, y, 2), channel(x, y, 1), channel(x, y, 0)))));
    for (uint32_t y = 0; y < kHeight; y += 2)
        for (uint32_t x = 0; x < kWidth; x += 2) {
            double bgr[3]{};
            for (int c = 0; c < 3; ++c)
                for (uint32_t i = 0; i < 4; ++i) bgr[c] += channel(x + (i & 1), y + (i >> 1), c) / 4;
            const double l = luma(bgr[2], bgr[1], bgr[0]);
            p.uv.push_back(static_cast<uint8_t>(std::lround(128 + 224 * (bgr[0] - l) / 1.8556)));
            p.uv.push_back(static_cast<uint8_t>(std::lround(128 + 224 * (bgr[2] - l) / 1.5748)));
        }
    return p;
}

winrt::com_ptr<ID3D11Texture2D> MakeTexture(ID3D11Device* device, DXGI_FORMAT format, uint32_t w, uint32_t h,
                                            UINT bind, const void* pixels = nullptr, uint32_t pitch = 0) {
    D3D11_TEXTURE2D_DESC td{};
    td.Width            = w;
    td.Height           = h;
    td.MipLevels        = 1;
    td.ArraySize        = 1;
    td.Format           = format;
    td.SampleDesc.Count = 1;
    td.BindFlags        = bind;
    const D3D11_SUBRESOURCE_DATA    init{pixels, pitch, 0};
    winrt::com_ptr<ID3D11Texture2D> texture;
    const HRESULT hr = device->CreateTexture2D(&td, pixels ? &init : nullptr, texture.put());
    REQUIRE_MESSAGE(SUCCEEDED(hr), "CreateTexture2D format " << int(format) << " hr " << hr);
    return texture;
}

// The first `rows` rows of `row_bytes` each. NV12 maps as its Y rows followed by its CbCr rows.
std::vector<uint8_t> ReadBack(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11Texture2D* texture,
                              uint32_t row_bytes, uint32_t rows) {
    D3D11_TEXTURE2D_DESC td{};
    texture->GetDesc(&td);
    td.Usage          = D3D11_USAGE_STAGING;
    td.BindFlags      = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    winrt::com_ptr<ID3D11Texture2D> stage;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&td, nullptr, stage.put())));
    ctx->CopyResource(stage.get(), texture);
    D3D11_MAPPED_SUBRESOURCE map{};
    REQUIRE(SUCCEEDED(ctx->Map(stage.get(), 0, D3D11_MAP_READ, 0, &map)));
    std::vector<uint8_t> out;
    for (uint32_t y = 0; y < rows; ++y) {
        const auto* row = static_cast<const uint8_t*>(map.pData) + size_t(y) * map.RowPitch;
        out.insert(out.end(), row, row + row_bytes);
    }
    ctx->Unmap(stage.get(), 0);
    return out;
}

int WorstDifference(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    REQUIRE(a.size() == b.size());
    int worst = 0;
    for (size_t i = 0; i < a.size(); ++i) worst = (std::max)(worst, std::abs(int(a[i]) - int(b[i])));
    return worst;
}

void CheckConverter(const AdapterFacts& adapter) {
    winrt::com_ptr<ID3D11Device>        device;
    winrt::com_ptr<ID3D11DeviceContext> ctx;
    std::string                         error;
    REQUIRE_MESSAGE(CreateD3D11DeviceOnAdapter(adapter.luid, device, ctx, error), error);

    const std::vector<uint8_t> px  = Pattern();
    const auto                 src = MakeTexture(device.get(), DXGI_FORMAT_B8G8R8A8_UNORM, kWidth, kHeight,
                                                 D3D11_BIND_SHADER_RESOURCE, px.data(), kWidth * 4);
    winrt::com_ptr<ID3D11ShaderResourceView> srv;
    REQUIRE(SUCCEEDED(device->CreateShaderResourceView(src.get(), nullptr, srv.put())));
    Nv12Converter converter;
    REQUIRE(SUCCEEDED(converter.Init(device.get(), kWidth, kHeight)));

    // Two textures, as X264Encoder draws them.
    const auto luma   = MakeTexture(device.get(), DXGI_FORMAT_R8_UNORM, kWidth, kHeight, D3D11_BIND_RENDER_TARGET);
    const auto chroma = MakeTexture(device.get(), DXGI_FORMAT_R8G8_UNORM, kWidth / 2, kHeight / 2, D3D11_BIND_RENDER_TARGET);
    Nv12Target split;
    split.width  = kWidth;
    split.height = kHeight;
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(luma.get(), nullptr, split.luma.put())));
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(chroma.get(), nullptr, split.chroma.put())));
    converter.Draw(ctx.get(), srv.get(), split);
    const Planes two{ReadBack(device.get(), ctx.get(), luma.get(), kWidth, kHeight),
                     ReadBack(device.get(), ctx.get(), chroma.get(), kWidth, kHeight / 2)};
    const Planes expected = Expected(px);
    CHECK(WorstDifference(two.y, expected.y) <= 1);
    CHECK(WorstDifference(two.uv, expected.uv) <= 1);

    // One NV12 texture at the encoder's aligned size.
    const auto nv12 = MakeTexture(device.get(), DXGI_FORMAT_NV12, kAlignedW, kAlignedH, D3D11_BIND_RENDER_TARGET);
    Nv12Target target;
    REQUIRE(SUCCEEDED(CreateNv12Target(device.get(), nv12.get(), target)));
    CHECK(target.width == kAlignedW);
    CHECK(target.height == kAlignedH);
    converter.Draw(ctx.get(), srv.get(), target);
    const std::vector<uint8_t> one = ReadBack(device.get(), ctx.get(), nv12.get(), kAlignedW, kAlignedH * 3 / 2);

    // The picture is byte for byte the split one; the padding repeats its last column and row.
    size_t wrong_y = 0, wrong_uv = 0;
    for (uint32_t y = 0; y < kAlignedH; ++y)
        for (uint32_t x = 0; x < kAlignedW; ++x)
            wrong_y += one[size_t(y) * kAlignedW + x] !=
                       two.y[size_t((std::min)(y, kHeight - 1)) * kWidth + (std::min)(x, kWidth - 1)];
    for (uint32_t y = 0; y < kHeight / 2; ++y)
        for (uint32_t x = 0; x < kWidth; ++x)
            wrong_uv += one[size_t(kAlignedH + y) * kAlignedW + x] != two.uv[size_t(y) * kWidth + x];
    CHECK(wrong_y == 0);
    CHECK(wrong_uv == 0);
}

}  // namespace

TEST_CASE("Nv12Converter: one NV12 texture gets the planes x264 gets (WARP)") {
    for (const auto& a : EnumerateAdapters(nullptr)) {
        if (!a.software) continue;
        CheckConverter(a);
        return;
    }
    FAIL("no software (WARP) adapter");
}

TEST_CASE("gpu: Nv12Converter gives every GPU's NV12 texture the planes x264 gets" * doctest::test_suite("gpu")) {
    for (const auto& a : EnumerateAdapters(nullptr)) {
        if (a.software) continue;
        MESSAGE("adapter " << NarrowUtf8(a.description));
        CheckConverter(a);
    }
}

}  // namespace ombra::test
