#pragma once
// Android video fast path: a scene-graph node that samples the three I420 planes as R8 textures and
// converts YUV→RGB in the fragment shader (shaders/yuv.frag). Replaces the RGBA route whose CPU
// swscale + full-frame copies capped the TV at ~2 fps.
//
// The planes go through PlaneTexture — a QSGTexture that uploads the raw bytes into an explicit
// QRhiTexture::R8 (so the shader's .r is BY CONSTRUCTION the plane byte). The first attempt used the
// private QSGPlainTexture with Grayscale8 QImages and rendered green: its internal format juggling
// left the sampled .r at 0 while the bytes in memory were fine (probe Y=235 U=128 V=128).
#ifdef Q_OS_ANDROID
#include <QSGGeometryNode>
#include <QSGGeometry>
#include <QSGMaterial>
#include <QSGMaterialShader>
#include <QSGRendererInterface>
#include <QSGTexture>
#include <QByteArray>
#include <QSize>
#include <QRectF>
#include <QDateTime>
#include <rhi/qrhi.h>
#include "DebugRelay.h"

// Single-channel (R8) streaming texture.
//
// TWO LESSONS FROM THIS DEVICE, both proven by telemetry rather than guessed:
//  1. The batch renderer never calls commitTextureOperations() on textures a CUSTOM material hands
//     back from updateSampledImage — the marker inside it never fired, so the planes stayed empty
//     (green frame).
//  2. QSGRendererInterface::CommandListResource is null in updatePaintNode (logged "rhi=1 cb=0") —
//     a command buffer only exists while the render pass is being recorded, so uploading from there
//     was impossible too.
// The place that has BOTH a QRhi and a live resource-update batch is the shader's updateSampledImage
// via QSGMaterialShader::RenderState — so the plane bytes are staged here with setData() (render
// thread, producer mutex held) and flushed in commit() from the shader. All public API.
class PlaneTexture : public QSGTexture
{
public:
    ~PlaneTexture() override { delete m_tex; }

    // `w`/`h` are texture dimensions; `bpp` is bytes per texel (1 = R8 luma, 2 = RG8 interleaved UV).
    void setData(const uchar *bytes, int w, int h, int stride, int bpp = 1)
    {
        // Pack to exactly w*h*bpp when the source is padded: GLES2 has no UNPACK_ROW_LENGTH, so a
        // stride that differs from the row length forces the RHI onto a row-by-row upload path
        // (hundreds of GL calls per plane — the 2 fps we measured). Packed data uploads as one block.
        const int row = w * bpp;
        const int n = row * h;
        if (m_pending.size() != n)     // reuse the allocation: this runs for every displayed frame
            m_pending.resize(n);
        if (stride == row) {
            memcpy(m_pending.data(), bytes, size_t(n));
        } else {
            char *dst = m_pending.data();
            for (int y = 0; y < h; ++y)
                memcpy(dst + qsizetype(y) * row, bytes + qsizetype(y) * stride, size_t(row));
        }
        m_pendingSize = QSize(w, h);
        m_format = (bpp == 2) ? QRhiTexture::RG8 : QRhiTexture::R8;
        m_dirty = true;
    }

    void commit(QRhi *rhi, QRhiResourceUpdateBatch *batch)
    {
        if (!m_dirty || !rhi || !batch || m_pendingSize.isEmpty())
            return;
        // NB: m_dirty is cleared only after the upload is queued. Clearing it up front meant a failed
        // texture creation silently swallowed the frame — and a plane with no texture samples as
        // zero, which through the BT.709 maths is exactly a flat green picture.
        if (!m_tex || m_tex->pixelSize() != m_pendingSize || m_texFormat != m_format) {
            delete m_tex;
            m_tex = rhi->newTexture(m_format, m_pendingSize);
            if (!m_tex || !m_tex->create()) {
                UmpDebug::note(QStringLiteral("PlaneTexture create FAILED fmt=%1 %2x%3 (supported: %4)")
                               .arg(int(m_format)).arg(m_pendingSize.width()).arg(m_pendingSize.height())
                               .arg(rhi->isTextureFormatSupported(m_format)));
                delete m_tex;
                m_tex = nullptr;
                return;
            }
            m_texFormat = m_format;
            UmpDebug::note(QStringLiteral("PlaneTexture created fmt=%1 %2x%3 (R8 sup=%4 RG8 sup=%5)")
                           .arg(int(m_format)).arg(m_pendingSize.width()).arg(m_pendingSize.height())
                           .arg(rhi->isTextureFormatSupported(QRhiTexture::R8))
                           .arg(rhi->isTextureFormatSupported(QRhiTexture::RG8)));
        }
        // Packed upload (no setDataStride): see setData().
        batch->uploadTexture(m_tex, QRhiTextureUploadDescription(
                                        {QRhiTextureUploadEntry(0, 0, QRhiTextureSubresourceUploadDescription(m_pending))}));
        m_dirty = false;
    }

    qint64 comparisonKey() const override { return qint64(quintptr(this)); }
    QRhiTexture *rhiTexture() const override { return m_tex; }
    QSize textureSize() const override { return m_tex ? m_tex->pixelSize() : m_pendingSize; }
    bool hasAlphaChannel() const override { return false; }
    bool hasMipmaps() const override { return false; }

private:
    QRhiTexture *m_tex = nullptr;
    QByteArray m_pending;
    QSize m_pendingSize;
    QRhiTexture::Format m_format = QRhiTexture::R8;
    QRhiTexture::Format m_texFormat = QRhiTexture::R8;
    bool m_dirty = false;
};

class YuvVideoMaterial;

class YuvVideoShader : public QSGMaterialShader
{
public:
    YuvVideoShader()
    {
        setShaderFileName(VertexStage,   QLatin1String(":/shaders/yuv.vert.qsb"));
        setShaderFileName(FragmentStage, QLatin1String(":/shaders/yuv.frag.qsb"));
    }
    bool updateUniformData(RenderState &state, QSGMaterial *newMaterial, QSGMaterial *) override;
    void updateSampledImage(RenderState &state, int binding, QSGTexture **texture,
                            QSGMaterial *newMaterial, QSGMaterial *) override;
};

class PlaneTexture;

class YuvVideoMaterial : public QSGMaterial
{
public:
    QSGMaterialType *type() const override
    {
        static QSGMaterialType t;
        return &t;
    }
    QSGMaterialShader *createShader(QSGRendererInterface::RenderMode) const override
    {
        return new YuvVideoShader;
    }
    int compare(const QSGMaterial *other) const override
    {
        return this == other ? 0 : (this < other ? -1 : 1);
    }
    PlaneTexture *tex[2] = {nullptr, nullptr};   // Y (binding 1), interleaved UV (binding 2)
    float matrix = 1.0f;      // 0 = BT.601 (SD), 1 = BT.709 (HD/UHD)
    float fullRange = 0.0f;   // 0 = limited/TV range, 1 = full/PC range
};

inline bool YuvVideoShader::updateUniformData(RenderState &state, QSGMaterial *newMaterial, QSGMaterial *)
{
    auto *m = static_cast<YuvVideoMaterial *>(newMaterial);
    bool changed = false;
    QByteArray *buf = state.uniformData();
    if (state.isMatrixDirty()) {
        memcpy(buf->data(), state.combinedMatrix().constData(), 64);
        changed = true;
    }
    if (state.isOpacityDirty()) {
        const float o = state.opacity();
        memcpy(buf->data() + 64, &o, 4);
        changed = true;
    }
    memcpy(buf->data() + 68, &m->matrix, 4);
    memcpy(buf->data() + 72, &m->fullRange, 4);
    return true;   // colour-space uniforms are cheap; always re-upload so a stream change takes effect
}

inline void YuvVideoShader::updateSampledImage(RenderState &state, int binding, QSGTexture **texture,
                                               QSGMaterial *newMaterial, QSGMaterial *)
{
    auto *m = static_cast<YuvVideoMaterial *>(newMaterial);
    if (binding < 1 || binding > 2 || !m->tex[binding - 1])
        return;
    PlaneTexture *t = m->tex[binding - 1];
    // The only point in the pipeline holding BOTH a QRhi and a live update batch (see the class note).
    const qint64 t0 = QDateTime::currentMSecsSinceEpoch();
    t->commit(state.rhi(), state.resourceUpdateBatch());
    if (binding == 1)   // Y plane carries the timing sample (all three are the same code path)
        UmpDebug::state().upMs = int(QDateTime::currentMSecsSinceEpoch() - t0);
    *texture = t;
}

class YuvVideoNode : public QSGGeometryNode
{
public:
    YuvVideoNode()
        : m_geo(QSGGeometry::defaultAttributes_TexturedPoint2D(), 4)
    {
        setGeometry(&m_geo);
        setMaterial(&m_mat);
        for (PlaneTexture *t : {&m_texY, &m_texUV}) {
            t->setFiltering(QSGTexture::Linear);
            t->setHorizontalWrapMode(QSGTexture::ClampToEdge);
            t->setVerticalWrapMode(QSGTexture::ClampToEdge);
        }
        m_mat.tex[0] = &m_texY;
        m_mat.tex[1] = &m_texUV;
        markDirty(QSGNode::DirtyMaterial);
    }

    // Stages an NV12 frame (called on the render thread with the producer mutex held); the actual GPU
    // upload happens in the shader's updateSampledImage. `visibleH` crops the decoder's aligned buffer
    // height (e.g. 738 rows for 720 visible) via texture coordinates.
    void setPlanes(const uchar *base, int w, int h, int yPitch, int cPitch, int visibleH)
    {
        const qint64 t0 = QDateTime::currentMSecsSinceEpoch();
        const uchar *uv = base + qsizetype(yPitch) * h;
        m_texY.setData(base, w, h, yPitch);                 // R8 luma
        m_texUV.setData(uv, w / 2, h / 2, cPitch, 2);       // RG8: one texel = one (U,V) pair
        UmpDebug::state().copyMs = int(QDateTime::currentMSecsSinceEpoch() - t0);
        const qreal crop = (visibleH > 0 && visibleH < h) ? qreal(visibleH) / h : 1.0;
        if (crop != m_crop) {
            m_crop = crop;
            m_rect = QRectF();   // force geometry rebuild with the new source rect
        }
        markDirty(QSGNode::DirtyMaterial);
    }

    bool hasFrame() const { return m_texY.textureSize().width() > 0; }

    // SD is mastered for BT.601, HD/UHD for BT.709 (the 576-line split is the standard boundary).
    void setColorSpace(int frameHeight, bool fullRange)
    {
        const float mtx = frameHeight > 576 ? 1.0f : 0.0f;
        const float fr = fullRange ? 1.0f : 0.0f;
        if (mtx != m_mat.matrix || fr != m_mat.fullRange) {
            m_mat.matrix = mtx;
            m_mat.fullRange = fr;
            markDirty(QSGNode::DirtyMaterial);
        }
    }

    void setRect(const QRectF &r)
    {
        if (r == m_rect)
            return;
        m_rect = r;
        QSGGeometry::updateTexturedRectGeometry(&m_geo, r, QRectF(0, 0, 1, m_crop));
        markDirty(QSGNode::DirtyGeometry);
    }

private:
    QSGGeometry m_geo;
    YuvVideoMaterial m_mat;
    PlaneTexture m_texY, m_texUV;
    QRectF m_rect;
    qreal m_crop = 1.0;
};
#endif // Q_OS_ANDROID
