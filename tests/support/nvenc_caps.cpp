#include "support/nvenc_caps.h"

#include "ombra/encode_target.h"
#include "ombra/gputopo.h"

#include <dxgi1_2.h>
#include <winrt/base.h>

namespace ombra::test {

bool NvencRecordsAv1() {
    static const bool av1 = [] {
        winrt::com_ptr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.put())))) return false;
        winrt::com_ptr<IDXGIAdapter1> adapter;
        for (UINT i = 0; factory->EnumAdapters1(i, adapter.put()) != DXGI_ERROR_NOT_FOUND; ++i, adapter = nullptr) {
            DXGI_ADAPTER_DESC1 desc{};
            if (FAILED(adapter->GetDesc1(&desc)) || desc.VendorId != kVendorNvidia) continue;
            if (ProbeNvenc(adapter.get()).av1) return true;
        }
        return false;
    }();
    return av1;
}

}  // namespace ombra::test
