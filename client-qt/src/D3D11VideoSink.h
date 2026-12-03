#pragma once
#include <QtGlobal>

// GPU video output for the Windows + libVLC-4.x build (docs/19-adr-0004). Only compiled there; on any
// other configuration this header is empty and VlcVideoItem keeps the CPU path.
#if defined(Q_OS_WIN) && defined(UMP_VLC4)

#include <QSize>
#include <QMutex>
#include <functional>
#include <d3d11.h>
#include <vlc/vlc.h>

// libVLC 4.x renders each decoded frame into a D3D11 texture WE own (output-callbacks model:
// setup→update_output→select_plane). We give it a PRIVATE intermediate texture (m_decodeTex); after
// the frame, a D3D11 VideoProcessor blits it into a DXGI **shared, keyed-mutex** texture (m_tex),
// applying NVIDIA RTX Video Super Resolution via a stream extension (M22). If the VideoProcessor or
// the NVIDIA extension is unavailable, the blit degrades to a plain CopyResource — the GPU path still
// works, just without enhancement.
//
// The private device is multithreaded (no SINGLETHREADED flag) and separate from Qt's RHI device —
// required, because libVLC renders on its own thread and the contract forbids unsynchronised
// cross-thread use of one ID3D11DeviceContext. The Qt side opens m_tex via its shared NT handle and
// samples it; the keyed mutex serialises producer (this sink) vs consumer (Qt).
//
// Threading: libVLC callbacks run on libVLC's render thread; currentSharedHandle()/the keyed-mutex
// keys are read from Qt's render thread. m_lock guards the published handle/size.
class D3D11VideoSink
{
public:
    // Keyed-mutex keys for the single shared texture (producer/consumer ping-pong).
    static constexpr UINT64 kKeyProducer = 0;   // this sink may write
    static constexpr UINT64 kKeyConsumer = 1;   // Qt may read

    D3D11VideoSink();
    ~D3D11VideoSink();

    // Create the private D3D11 device. Returns false if D3D11 is unavailable → caller keeps CPU path.
    bool init();
    bool isReady() const { return m_dev != nullptr; }

    // Register the libVLC D3D11 output callbacks on a media player.
    bool attach(libvlc_media_player_t *mp);
    // Unhook the output callbacks (engine=disable) so libVLC won't call back into this sink after the
    // owner releases the player / deletes the sink. MUST be called before release on the GPU path.
    static void detachOutput(libvlc_media_player_t *mp);

    // Called from libVLC's render thread after each frame — VlcVideoItem posts a queued update().
    void setFrameCallback(std::function<void()> cb) { m_frameCb = std::move(cb); }

    // Qt render thread: the shared NT handle + size of the current render target, or nullptr handle if
    // no frame has been produced yet. The handle is owned by the sink (valid until size change/dtor).
    HANDLE currentSharedHandle(QSize *size) const;

    // True once the NVIDIA RTX VSR VideoProcessor extension was accepted by the driver (diagnostics).
    bool vsrActive() const { return m_vsrActive; }

private:
    static bool setup_cb(void **opaque, const libvlc_video_setup_device_cfg_t *cfg,
                         libvlc_video_setup_device_info_t *out);
    static void cleanup_cb(void *opaque);
    static bool update_output_cb(void *opaque, const libvlc_video_render_cfg_t *cfg,
                                 libvlc_video_output_cfg_t *out);
    static void swap_cb(void *opaque);
    static bool make_current_cb(void *opaque, bool enter);
    static bool select_plane_cb(void *opaque, size_t plane, void *out);

    bool ensureTarget(unsigned w, unsigned h);
    void releaseTarget();
    bool ensureVideoProcessor(unsigned w, unsigned h);   // NVIDIA VSR; false → plain-copy fallback
    void blitToShared();                                 // m_decodeTex -> m_tex, on m_ctx

    ID3D11Device           *m_dev   = nullptr;   // private device shared with libVLC
    ID3D11DeviceContext    *m_ctx   = nullptr;
    ID3D11Texture2D        *m_decodeTex = nullptr;   // libVLC renders here (intermediate, RGBA8)
    ID3D11RenderTargetView *m_decodeRtv = nullptr;
    ID3D11Texture2D        *m_tex   = nullptr;       // shared keyed-mutex output (RGBA8)
    IDXGIKeyedMutex        *m_mutex = nullptr;
    HANDLE                  m_sharedHandle = nullptr;

    // NVIDIA RTX Video Super Resolution: D3D11 VideoProcessor + the semi-documented stream extension.
    ID3D11VideoDevice              *m_vdev    = nullptr;
    ID3D11VideoContext             *m_vctx    = nullptr;
    ID3D11VideoProcessor           *m_vp      = nullptr;
    ID3D11VideoProcessorEnumerator *m_vpenum  = nullptr;
    ID3D11VideoProcessorInputView  *m_vpIn    = nullptr;
    ID3D11VideoProcessorOutputView *m_vpOut   = nullptr;
    bool                            m_vpReady  = false;   // VideoProcessor blit path usable
    bool                            m_vsrActive = false;  // NVIDIA VSR extension accepted by driver

    mutable QMutex m_lock;     // guards the published handle/size for the Qt thread
    QSize          m_size;
    bool           m_haveFrame = false;
    std::function<void()> m_frameCb;
};

#endif // Q_OS_WIN && UMP_VLC4
