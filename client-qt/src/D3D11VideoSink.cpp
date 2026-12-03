#include "D3D11VideoSink.h"

#if defined(Q_OS_WIN) && defined(UMP_VLC4)

#include <d3d11_1.h>
#include <dxgi1_2.h>

// NVIDIA RTX Video Super Resolution is enabled through a semi-documented D3D11 VideoProcessor stream
// extension (same path browsers use). GUID + payload per public reverse-engineering of the NVIDIA
// driver: {version=1, method=2 (SuperResolution), enable=1}. On non-NVIDIA / unsupported drivers the
// call simply fails and we fall back to a plain VideoProcessor scale (≈copy at 1:1).
static const GUID kNvidiaVsrGuid =
    { 0xD43CE1B3, 0x1F4B, 0x48AC, { 0xBA, 0xEE, 0xC3, 0xC2, 0x53, 0x3E, 0x5F, 0x67 } };

D3D11VideoSink::D3D11VideoSink() = default;

D3D11VideoSink::~D3D11VideoSink()
{
    releaseTarget();
    if (m_vctx) { m_vctx->Release(); m_vctx = nullptr; }
    if (m_vdev) { m_vdev->Release(); m_vdev = nullptr; }
    if (m_ctx)  { m_ctx->Release();  m_ctx  = nullptr; }
    if (m_dev)  { m_dev->Release();  m_dev  = nullptr; }
}

bool D3D11VideoSink::init()
{
    if (m_dev) return true;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    // VIDEO_SUPPORT → enables D3D11VA/NVDEC hardware decode + the VideoProcessor; BGRA for interop;
    // multithreaded by default (no SINGLETHREADED flag) as the libVLC output contract requires.
    const UINT flags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    const HRESULT hr = D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
        levels, static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
        &m_dev, nullptr, &m_ctx);
    if (FAILED(hr) || !m_dev) { m_dev = nullptr; m_ctx = nullptr; return false; }
    return true;
}

bool D3D11VideoSink::attach(libvlc_media_player_t *mp)
{
    if (!mp || !m_dev) return false;
    return libvlc_video_set_output_callbacks(
        mp, libvlc_video_engine_d3d11,
        setup_cb, cleanup_cb,
        nullptr,                 // window_cb — resize handled by update_output
        update_output_cb, swap_cb, make_current_cb,
        nullptr,                 // getProcAddress — D3D11 doesn't need it
        nullptr,                 // metadata_cb — HDR10 metadata (future)
        select_plane_cb, this);
}

void D3D11VideoSink::detachOutput(libvlc_media_player_t *mp)
{
    if (!mp) return;
    // engine=disable + all-null callbacks unregisters our output so no further callback can reach a
    // sink that's about to be destroyed (libvlc_media_player_stop_async is async; release may not have
    // drained the render thread yet).
    libvlc_video_set_output_callbacks(
        mp, libvlc_video_engine_disable,
        nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
}

HANDLE D3D11VideoSink::currentSharedHandle(QSize *size) const
{
    QMutexLocker lk(&m_lock);
    if (!m_haveFrame) return nullptr;
    if (size) *size = m_size;
    return m_sharedHandle;
}

// ---- libVLC D3D11 output callbacks (libVLC render thread) -------------------

bool D3D11VideoSink::setup_cb(void **opaque, const libvlc_video_setup_device_cfg_t *,
                              libvlc_video_setup_device_info_t *out)
{
    auto *self = static_cast<D3D11VideoSink *>(*opaque);
    if (!self || !self->m_ctx) return false;
    out->d3d11.device_context = self->m_ctx;
    // We never touch m_ctx outside these callbacks (Qt uses its OWN device), so no mutex is needed.
    out->d3d11.context_mutex = nullptr;
    return true;
}

void D3D11VideoSink::cleanup_cb(void *opaque)
{
    if (auto *self = static_cast<D3D11VideoSink *>(opaque))
        self->releaseTarget();
}

bool D3D11VideoSink::update_output_cb(void *opaque, const libvlc_video_render_cfg_t *cfg,
                                      libvlc_video_output_cfg_t *out)
{
    auto *self = static_cast<D3D11VideoSink *>(opaque);
    if (!self || !cfg) return false;
    if (!self->ensureTarget(cfg->width, cfg->height)) return false;
    out->dxgi_format = DXGI_FORMAT_R8G8B8A8_UNORM;   // single RGBA plane → one RTV in select_plane
    out->full_range  = true;
    out->colorspace  = libvlc_video_colorspace_BT709;
    out->primaries   = libvlc_video_primaries_BT709;
    out->transfer    = libvlc_video_transfer_func_SRGB;
    out->orientation = libvlc_video_orient_top_left;
    return true;
}

void D3D11VideoSink::swap_cb(void *opaque)
{
    auto *self = static_cast<D3D11VideoSink *>(opaque);
    if (!self || !self->m_mutex || !self->m_decodeTex) return;
    // libVLC just finished rendering the frame into m_decodeTex on m_ctx. Take the shared target,
    // process/copy the frame into it, then hand it to Qt. AcquireSync returns S_OK on success;
    // WAIT_TIMEOUT (0x102) is NOT a FAILED HRESULT, so check explicitly and drop the frame on
    // contention instead of writing without the lock.
    if (self->m_mutex->AcquireSync(kKeyProducer, 1000) != S_OK) return;
    self->blitToShared();
    self->m_ctx->Flush();                       // submit the blit before the consumer device reads
    self->m_mutex->ReleaseSync(kKeyConsumer);   // hand the finished frame to Qt
    { QMutexLocker lk(&self->m_lock); self->m_haveFrame = true; }
    if (self->m_frameCb) self->m_frameCb();
}

bool D3D11VideoSink::make_current_cb(void *, bool)
{
    // No-op: libVLC renders into the non-shared m_decodeTex; the keyed mutex is taken in swap_cb.
    return true;
}

bool D3D11VideoSink::select_plane_cb(void *opaque, size_t plane, void *out)
{
    auto *self = static_cast<D3D11VideoSink *>(opaque);
    if (!self || plane != 0 || !self->m_decodeRtv) return false;   // RGBA → single plane
    *static_cast<ID3D11RenderTargetView **>(out) = self->m_decodeRtv;
    return true;
}

// ---- render targets + NVIDIA VSR VideoProcessor ----------------------------

void D3D11VideoSink::blitToShared()
{
    if (m_vpReady && m_vp && m_vpIn && m_vpOut && m_vctx) {
        D3D11_VIDEO_PROCESSOR_STREAM s = {};
        s.Enable = TRUE;
        s.pInputSurface = m_vpIn;
        if (SUCCEEDED(m_vctx->VideoProcessorBlt(m_vp, m_vpOut, 0, 1, &s)))
            return;
    }
    m_ctx->CopyResource(m_tex, m_decodeTex);   // fallback: no VideoProcessor available
}

bool D3D11VideoSink::ensureVideoProcessor(unsigned w, unsigned h)
{
    if (!m_vdev && FAILED(m_dev->QueryInterface(__uuidof(ID3D11VideoDevice),
                                                reinterpret_cast<void **>(&m_vdev))))
        return false;
    if (!m_vctx && FAILED(m_ctx->QueryInterface(__uuidof(ID3D11VideoContext),
                                                reinterpret_cast<void **>(&m_vctx))))
        return false;
    if (!m_vdev || !m_vctx) return false;

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd = {};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputWidth = w;  cd.InputHeight = h;
    cd.OutputWidth = w; cd.OutputHeight = h;   // 1:1 — VSR enhances at native res; Qt scales to window
    cd.InputFrameRate  = { 60, 1 };
    cd.OutputFrameRate = { 60, 1 };
    cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    if (FAILED(m_vdev->CreateVideoProcessorEnumerator(&cd, &m_vpenum)) || !m_vpenum) return false;
    if (FAILED(m_vdev->CreateVideoProcessor(m_vpenum, 0, &m_vp)) || !m_vp) return false;

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd = {};
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ivd.Texture2D.MipSlice = 0;
    if (FAILED(m_vdev->CreateVideoProcessorInputView(m_decodeTex, m_vpenum, &ivd, &m_vpIn)) || !m_vpIn)
        return false;

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd = {};
    ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ovd.Texture2D.MipSlice = 0;
    if (FAILED(m_vdev->CreateVideoProcessorOutputView(m_tex, m_vpenum, &ovd, &m_vpOut)) || !m_vpOut)
        return false;

    // Progressive content, no default auto-processing (let VSR be the enhancement), full-range sRGB.
    m_vctx->VideoProcessorSetStreamFrameFormat(m_vp, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    m_vctx->VideoProcessorSetStreamAutoProcessingMode(m_vp, 0, FALSE);
    if (ID3D11VideoContext1 *vctx1 = nullptr;
        SUCCEEDED(m_vctx->QueryInterface(__uuidof(ID3D11VideoContext1),
                                         reinterpret_cast<void **>(&vctx1))) && vctx1) {
        vctx1->VideoProcessorSetStreamColorSpace1(m_vp, 0, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        vctx1->VideoProcessorSetOutputColorSpace1(m_vp, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        vctx1->Release();
    }

    // Turn on NVIDIA RTX Video Super Resolution. Best-effort: a rejected extension still leaves a
    // working (plain) VideoProcessor, so m_vpReady is set regardless.
    struct { UINT version, method, enable; } ext = { 1u, 2u, 1u };
    m_vsrActive = SUCCEEDED(
        m_vctx->VideoProcessorSetStreamExtension(m_vp, 0, &kNvidiaVsrGuid, sizeof(ext), &ext));

    m_vpReady = true;
    return true;
}

bool D3D11VideoSink::ensureTarget(unsigned w, unsigned h)
{
    if (w == 0 || h == 0) return false;
    if (m_tex && m_size.width() == int(w) && m_size.height() == int(h)) return true;
    releaseTarget();

    // Intermediate target libVLC renders into (RGBA8, RT + SRV, NOT shared).
    D3D11_TEXTURE2D_DESC dd = {};
    dd.Width = w; dd.Height = h; dd.MipLevels = 1; dd.ArraySize = 1;
    dd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; dd.SampleDesc.Count = 1;
    dd.Usage = D3D11_USAGE_DEFAULT;
    dd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(m_dev->CreateTexture2D(&dd, nullptr, &m_decodeTex))) { m_decodeTex = nullptr; return false; }
    if (FAILED(m_dev->CreateRenderTargetView(m_decodeTex, nullptr, &m_decodeRtv))) { releaseTarget(); return false; }

    // Shared keyed-mutex output (the VideoProcessor / copy writes here; Qt reads it).
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    td.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    if (FAILED(m_dev->CreateTexture2D(&td, nullptr, &m_tex))) { releaseTarget(); return false; }
    if (FAILED(m_tex->QueryInterface(__uuidof(IDXGIKeyedMutex), reinterpret_cast<void **>(&m_mutex)))) {
        releaseTarget(); return false;
    }
    IDXGIResource1 *res = nullptr;
    if (FAILED(m_tex->QueryInterface(__uuidof(IDXGIResource1), reinterpret_cast<void **>(&res))) || !res) {
        releaseTarget(); return false;
    }
    HRESULT hr = res->CreateSharedHandle(
        nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &m_sharedHandle);
    res->Release();
    if (FAILED(hr)) { releaseTarget(); return false; }

    ensureVideoProcessor(w, h);   // best-effort; blitToShared() falls back to CopyResource if absent

    QMutexLocker lk(&m_lock);
    m_size = QSize(int(w), int(h));
    m_haveFrame = false;
    return true;
}

void D3D11VideoSink::releaseTarget()
{
    m_vpReady = false; m_vsrActive = false;
    if (m_vpIn)      { m_vpIn->Release();      m_vpIn = nullptr; }
    if (m_vpOut)     { m_vpOut->Release();     m_vpOut = nullptr; }
    if (m_vp)        { m_vp->Release();        m_vp = nullptr; }
    if (m_vpenum)    { m_vpenum->Release();    m_vpenum = nullptr; }
    if (m_decodeRtv) { m_decodeRtv->Release(); m_decodeRtv = nullptr; }
    if (m_decodeTex) { m_decodeTex->Release(); m_decodeTex = nullptr; }
    if (m_mutex)     { m_mutex->Release();     m_mutex = nullptr; }
    if (m_tex)       { m_tex->Release();       m_tex = nullptr; }
    if (m_sharedHandle) { CloseHandle(m_sharedHandle); m_sharedHandle = nullptr; }
    QMutexLocker lk(&m_lock);
    m_haveFrame = false;
    m_size = QSize();
}

#endif // Q_OS_WIN && UMP_VLC4
