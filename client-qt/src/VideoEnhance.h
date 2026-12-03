#pragma once
#include <QString>

// Platform capability probe for NVIDIA RTX video enhancement (RTX Video Super
// Resolution / HDR). The enhancement runs in a D3D11 Video Processor over the
// decoded GPU frame, so it requires: a Windows build, the libVLC 4.x D3D11
// output path (UMP_VLC4), and an NVIDIA GPU. On anything else — notably the
// Android TV build — this reports unsupported and the player keeps the standard
// decode/output path (Android TV gets its own OS-level upscaling, e.g. NVIDIA
// Shield AI Enhanced). See docs/19-adr-0004.
namespace VideoEnhance {

struct Caps {
    bool    supported = false;   // Windows + UMP_VLC4 + NVIDIA adapter present
    QString adapterName;         // primary GPU description (Settings subtitle)
};

// Probed once (DXGI adapter enumeration) and cached.
Caps detect();

inline bool supportsVsr() { return detect().supported; }

} // namespace VideoEnhance
