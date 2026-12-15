import QtQuick
import App   // UmediaDirect — poster URLs are un-proxied when the gateway is unreachable (see _src)

// Cinematic duotone gradient placeholder (stands in for posters/stills, like the
// prototype's frameStyle/posterStyle + ArtLayers). Angled linear gradient + light
// leak + vignette + fine grain. Replace with real artwork in production.
Item {
    id: art
    property color c0: "#1a1a22"
    property color c1: "#5a5a6a"
    property real angle: 135        // CSS-style degrees (0 = up)
    property real leak: 0.55
    property real vignette: 0.5
    property real grain: 0        // default: no grain on plain gradient covers (cards/episodes)
    // Real artwork URL (poster/backdrop/still). When it loads it fades in over the gradient; the
    // gradient stays as the loading/fallback layer (empty url or load error -> gradient only).
    property string posterUrl: ""
    property var fallbackUrls: []
    property var _failedUrls: []
    readonly property string effectivePosterUrl: {
        if (posterUrl !== "" && !_failedUrls.includes(posterUrl)) return posterUrl
        for (const url of fallbackUrls)
            if (url && !_failedUrls.includes(url)) return url
        return ""
    }
    // Crop anchor for PreserveAspectCrop. Wide (16:9) surfaces showing a PORTRAIT poster crop away
    // the top+bottom; centered that means torsos («вид на животы»). cropTop anchors the crop to the
    // image top, where a poster's faces/composition live. Irrelevant when the art matches the aspect.
    property bool cropTop: false
    // Upper bound on the width a cover is DECODED at, whatever this item's size (perf-audit-2026-11-03
    // P6). Qt 6.11 scales a PreserveAspectCrop/Fit image to the requested sourceSize in both directions
    // (QQuickImageProviderWithOptions::loadSize upscales too), so 1.5 × the 1920-wide title backdrop
    // turned a 500×750 poster into 2880×4320 — ~50 MB of RGBA, upscaled on the CPU, on every title
    // opened. Stretching a smaller decode up to the item is the GPU's job and costs nothing. 1280 keeps
    // a 16:9 backdrop or YouTube frame (w1280, the widest landscape art the app gets) at its own size;
    // a portrait poster at worst becomes 1280×1920 (~9 MB). The title backdrops, which only ever show a
    // portrait poster sliced to a strip under a dark overlay, ask for 960. Cards and episode frames (at
    // most ~520 px wide, so ≤ ~780 requested) never reach the cap.
    property int maxDecodeWidth: 1280
    // Emitted ONCE when the artwork has definitively failed to load (after the retries below). A signal,
    // not a bound property, so a parent's fallback (e.g. switch posterUrl to a TMDB cover) can't feed
    // back into the poster Image and create a binding loop.
    signal loadFailed()

    // The gradient placeholder. It only ever shows THROUGH a missing/loading cover, so it is hidden as soon as
    // real artwork is up — but since a cover always loads asynchronously (at least one frame), EVERY card pays
    // for creating it. It was a Canvas rasterised on the GUI thread (perf-audit-2026-11-03 P6), then five
    // Rectangles with gradients built by a Loader: ~32 objects and ~30 bindings of trigonometry per card, the
    // largest part of a card's creation left on the TV (wave 3, 04.11.2026). Now it is ONE C++ item
    // (src/ArtGradient.h): a lattice of vertex-coloured triangles with the original Canvas look — the CSS-angle
    // c0→c1 gradient, a round light leak of c1, a radial vignette — computed in C++ and batched by the renderer.
    ArtGradient {
        anchors.fill: parent
        visible: poster.status !== Image.Ready
        c0: art.c0
        c1: art.c1
        angle: art.angle
        leak: art.leak
        vignette: art.vignette
    }

    // fine grain (also lazy: one more full-surface Image per poster otherwise)
    Loader {
        anchors.fill: parent
        active: art.grain > 0 && poster.status !== Image.Ready
        sourceComponent: Image {
            source: "qrc:/assets/noise.png"
            fillMode: Image.Tile
            opacity: art.grain
        }
    }

    // Auto-retry counter: some covers fail to load on a transient network/CDN hiccup
    // and would otherwise stay on the gradient forever. We retry a couple of times
    // with a cache-busting suffix (TMDB/umedia CDNs ignore the extra query param).
    property int _retry: 0
    onPosterUrlChanged: _failedUrls = []
    onEffectivePosterUrlChanged: { retryTimer.stop(); _retry = 0 }

    // real artwork (loads async, cached); covers the gradient once ready, gradient is the fallback
    Image {
        id: poster
        anchors.fill: parent
        // Every stored cover URL is gateway-proxied ("…:8770/api/img?u=<original>"), so with the
        // gateway down they would ALL fail and the whole «Продолжить» row would go to flat gradients.
        // The original URL is right there in the `u` parameter, so in direct mode we unwrap it — and
        // do NOT fetch the https original as is: the TV APK shipped without libssl for months, and
        // its one direct-mode evening logged 59 × «TLS initialization failed» on exactly these covers
        // (tv_debug.log, 22.09.2026). directPoster moves them onto plain HTTP instead: umedia.click
        // over http, TMDB images through the TMDB relay's image route. Done here, at the single point
        // every cover passes through, rather than in each of the bindings that feed posterUrl.
        // Online this is a no-op: _src is posterUrl unchanged.
        readonly property string _src: UmediaDirect.active ? UmediaDirect.directPoster(art.effectivePosterUrl)
                                                           : art.effectivePosterUrl
        source: _src === "" ? ""
              : (art._retry > 0
                 ? _src + (_src.indexOf("?") >= 0 ? "&" : "?") + "_r=" + art._retry
                 : _src)
        fillMode: Image.PreserveAspectCrop
        verticalAlignment: art.cropTop ? Image.AlignTop : Image.AlignVCenter
        asynchronous: true
        cache: true
        smooth: true
        // Cap decode resolution to ~1.5× the display size: full-res posters across a
        // whole grid exhaust the image cache and make later covers fail to load. And never past
        // maxDecodeWidth (see there): for a big surface 1.5× is an upscale, not a cap.
        sourceSize.width: art.width > 0 ? Math.min(Math.ceil(art.width * 1.5), art.maxDecodeWidth) : 0
        visible: status === Image.Ready
        opacity: status === Image.Ready ? 1 : 0
        Behavior on opacity { NumberAnimation { duration: 220; easing.type: Easing.OutCubic } }
        onStatusChanged: {
            if (status === Image.Error) {
                if (art._retry < 2) retryTimer.start()
                else if (art.fallbackUrls.length > 0) art._failedUrls = art._failedUrls.concat(art.effectivePosterUrl)
                else art.loadFailed()
            }
        }
    }
    Timer { id: retryTimer; interval: 1500; onTriggered: if (poster.status === Image.Error) art._retry++ }
    // (The placeholder follows c0/c1/angle through its bindings; the Canvas needed a repaint call.)
}
