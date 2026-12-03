#include "ArtGradient.h"

#include <QSGGeometryNode>
#include <QSGVertexColorMaterial>

#include <algorithm>
#include <cmath>

namespace {
// Cells of at most this many item pixels: the leak and the vignette are radial, the GPU interpolates linearly
// between vertices, so a big surface (the 1920-wide hero, a title backdrop) needs a finer lattice than a card.
constexpr double kCellPx = 40.0;
constexpr int kMinCells = 8;   // a small card's leak spans few pixels: 4 cells missed its peak by 11 levels
constexpr int kMaxCells = 48;

} // namespace

int ArtGradient::cells(double px)
{
    return std::clamp(int(std::ceil(px / kCellPx)), kMinCells, kMaxCells);
}

ArtGradient::ArtGradient(QQuickItem *parent) : QQuickItem(parent)
{
    setFlag(ItemHasContents, true);
}

void ArtGradient::setC0(const QColor &c)
{
    if (c == m_c0) return;
    m_c0 = c;
    emit c0Changed();
    update();
}

void ArtGradient::setC1(const QColor &c)
{
    if (c == m_c1) return;
    m_c1 = c;
    emit c1Changed();
    update();
}

void ArtGradient::setAngle(qreal a)
{
    if (a == m_angle || (std::isnan(a) && std::isnan(m_angle))) return;
    m_angle = a;
    emit angleChanged();
    update();
}

void ArtGradient::setLeak(qreal l)
{
    if (l == m_leak) return;
    m_leak = l;
    emit leakChanged();
    update();
}

void ArtGradient::setVignette(qreal v)
{
    if (v == m_vignette) return;
    m_vignette = v;
    emit vignetteChanged();
    update();
}

QRgb ArtGradient::colorAt(double u, double v, double w, double h, const QColor &c0, const QColor &c1,
                          double angleDeg, double leak, double vignette)
{
    // A NaN angle (an undefined `ga` upstream) must not turn the whole card NaN.
    const double rad = (std::isfinite(angleDeg) ? angleDeg : 135.0) * M_PI / 180.0;
    // The CSS gradient line: direction (sin θ, −cos θ), length |w·sin θ| + |h·cos θ|; a pixel's position along
    // it is t = ½ + a·(u − ½) + b·(v − ½) with a = w·vx / len, b = h·vy / len.
    const double vx = std::sin(rad), vy = -std::cos(rad);
    const double len = std::max(0.001, std::abs(w * vx) + std::abs(h * vy));
    const double t = std::clamp(0.5 + (w * vx / len) * (u - 0.5) + (h * vy / len) * (v - 0.5), 0.0, 1.0);
    const double r1 = c1.redF(), g1 = c1.greenF(), b1 = c1.blueF();
    double r = c0.redF() + (r1 - c0.redF()) * t;
    double g = c0.greenF() + (g1 - c0.greenF()) * t;
    double b = c0.blueF() + (b1 - c0.blueF()) * t;

    const double x = u * w, y = v * h;
    // The light leak: c1 at 0.6·leak on the leak point, linearly gone 0.55 × 0.62 of the long side away.
    if (leak > 0) {
        const double lx = (0.5 + 0.42 * std::cos(rad)) * w, ly = (0.46 + 0.30 * std::sin(rad)) * h;
        const double reach = std::max(1e-6, std::max(w, h) * 0.341);
        const double al = 0.6 * leak * std::max(0.0, 1.0 - std::hypot(x - lx, y - ly) / reach);
        r += (r1 - r) * al;
        g += (g1 - g) * al;
        b += (b1 - b) * al;
    }
    // The vignette: transparent within r0 of (0.5, 0.42), `vignette` black at rEnd, linear between.
    if (vignette > 0) {
        const double r0 = std::min(w, h) * 0.2, rEnd = std::max(w, h) * 0.75;
        const double d = std::hypot(x - 0.5 * w, y - 0.42 * h);
        const double av = vignette * std::clamp((d - r0) / std::max(1.0, rEnd - r0), 0.0, 1.0);
        r *= 1.0 - av;
        g *= 1.0 - av;
        b *= 1.0 - av;
    }
    const auto byte = [](double c) { return int(std::lround(std::clamp(c, 0.0, 1.0) * 255.0)); };
    return qRgb(byte(r), byte(g), byte(b));
}

void ArtGradient::geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry)
{
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    if (newGeometry.size() != oldGeometry.size())
        update();
}

QSGNode *ArtGradient::updatePaintNode(QSGNode *old, UpdatePaintNodeData *)
{
    const double w = width(), h = height();
    if (w <= 0 || h <= 0) {
        delete old;
        return nullptr;
    }
    const int nx = cells(w), ny = cells(h);
    const int vertices = (nx + 1) * (ny + 1), indices = nx * ny * 6;

    auto *node = static_cast<QSGGeometryNode *>(old);
    if (!node) {
        node = new QSGGeometryNode;
        auto *geometry = new QSGGeometry(QSGGeometry::defaultAttributes_ColoredPoint2D(), vertices, indices,
                                         QSGGeometry::UnsignedShortType);
        geometry->setDrawingMode(QSGGeometry::DrawTriangles);
        node->setGeometry(geometry);
        node->setFlag(QSGNode::OwnsGeometry);
        node->setMaterial(new QSGVertexColorMaterial);
        node->setFlag(QSGNode::OwnsMaterial);
    }
    QSGGeometry *geometry = node->geometry();
    if (geometry->vertexCount() != vertices || geometry->indexCount() != indices)
        geometry->allocate(vertices, indices);

    QSGGeometry::ColoredPoint2D *v = geometry->vertexDataAsColoredPoint2D();
    for (int j = 0; j <= ny; ++j) {
        const double fv = double(j) / ny;
        for (int i = 0; i <= nx; ++i) {
            const double fu = double(i) / nx;
            const QRgb c = colorAt(fu, fv, w, h, m_c0, m_c1, m_angle, m_leak, m_vignette);
            v[j * (nx + 1) + i].set(float(fu * w), float(fv * h), uchar(qRed(c)), uchar(qGreen(c)),
                                    uchar(qBlue(c)), 255);
        }
    }
    quint16 *ix = geometry->indexDataAsUShort();
    for (int j = 0; j < ny; ++j) {
        for (int i = 0; i < nx; ++i) {
            const quint16 tl = quint16(j * (nx + 1) + i), tr = quint16(tl + 1);
            const quint16 bl = quint16(tl + nx + 1), br = quint16(bl + 1);
            *ix++ = tl; *ix++ = bl; *ix++ = tr;
            *ix++ = tr; *ix++ = bl; *ix++ = br;
        }
    }
    node->markDirty(QSGNode::DirtyGeometry);
    return node;
}
