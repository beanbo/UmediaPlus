#include "VideoEnhance.h"
#include <QtGlobal>

// The feature is only meaningful on the Windows + libVLC-4.x (D3D11) build. On a
// 3.x build or a non-Windows platform we never compile the GPU path, so report
// unsupported regardless of the GPU.
#if defined(Q_OS_WIN) && defined(UMP_VLC4)

#include <dxgi.h>

namespace {

constexpr UINT kVendorNvidia = 0x10DE;

VideoEnhance::Caps probe()
{
    VideoEnhance::Caps caps;

    IDXGIFactory1 *factory = nullptr;
    if (FAILED(CreateDXGIFactory1(IID_IDXGIFactory1, reinterpret_cast<void **>(&factory))) || !factory)
        return caps;

    IDXGIAdapter1 *adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc))) {
            const bool software = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
            if (!software && desc.VendorId == kVendorNvidia) {
                caps.supported = true;
                caps.adapterName = QString::fromWCharArray(desc.Description);
                adapter->Release();
                break;
            }
            // Remember the first real GPU as a fallback label even if not NVIDIA.
            if (caps.adapterName.isEmpty() && !software)
                caps.adapterName = QString::fromWCharArray(desc.Description);
        }
        adapter->Release();
        adapter = nullptr;
    }
    factory->Release();
    return caps;
}

} // namespace

VideoEnhance::Caps VideoEnhance::detect()
{
    static const Caps cached = probe();
    return cached;
}

#else  // non-Windows or libVLC 3.x build

VideoEnhance::Caps VideoEnhance::detect() { return {}; }

#endif
