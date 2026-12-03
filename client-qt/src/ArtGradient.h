#pragma once
// The cover placeholder's duotone art (ArtRect.qml) as ONE item (04.11.2026, perf wave 3).
//
// It was five Rectangles with five Gradients and eighteen GradientStops — ~28 objects and ~30 JS bindings of
// trigonometry per card, created with every Poster/ContinueCard/episode row, because a cover always loads
// asynchronously (at least one frame of placeholder). On the TV a card's creation is tens of ms and the
// placeholder was the largest part left (the shelves agent's count). Here it is one QQuickItem whose scene-graph
// node is a grid of vertex-coloured triangles: the colour of each vertex is computed exactly, the GPU
// interpolates between them, the renderer batches it across cards. No bindings, no per-card JS.
//
// The look is the original Canvas one (before perf-audit P6): the CSS-angle c0→c1 gradient (exact — it is
// linear, so the interpolation reproduces it), a round light leak of c1 and a radial vignette (both exact at
// the vertices, linear between them on a lattice of ≤ 40 px cells). The P6 Rectangle version had to approximate
// the leak with a band and the vignette with two crossed falloffs.
#include <QColor>
#include <QQuickItem>
#include <QRgb>
#include <QtQml/qqmlregistration.h>

class ArtGradient : public QQuickItem
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QColor c0 READ c0 WRITE setC0 NOTIFY c0Changed)
    Q_PROPERTY(QColor c1 READ c1 WRITE setC1 NOTIFY c1Changed)
    Q_PROPERTY(qreal angle READ angle WRITE setAngle NOTIFY angleChanged)          // CSS degrees, 0 = up
    Q_PROPERTY(qreal leak READ leak WRITE setLeak NOTIFY leakChanged)              // 0..1
    Q_PROPERTY(qreal vignette READ vignette WRITE setVignette NOTIFY vignetteChanged)   // 0..1
public:
    explicit ArtGradient(QQuickItem *parent = nullptr);

    QColor c0() const { return m_c0; }
    QColor c1() const { return m_c1; }
    qreal angle() const { return m_angle; }
    qreal leak() const { return m_leak; }
    qreal vignette() const { return m_vignette; }
    void setC0(const QColor &c);
    void setC1(const QColor &c);
    void setAngle(qreal a);
    void setLeak(qreal l);
    void setVignette(qreal v);

    // The placeholder's colour at (u, v) ∈ [0, 1]² of a w × h item (opaque). Public for tests/art_gradient.
    static QRgb colorAt(double u, double v, double w, double h, const QColor &c0, const QColor &c1,
                        double angleDeg, double leak, double vignette);
    // Lattice cells along a side of `px` item pixels.
    static int cells(double px);

signals:
    void c0Changed();
    void c1Changed();
    void angleChanged();
    void leakChanged();
    void vignetteChanged();

protected:
    QSGNode *updatePaintNode(QSGNode *old, UpdatePaintNodeData *) override;
    void geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) override;

private:
    QColor m_c0 = QColor(0x1a, 0x1a, 0x22);
    QColor m_c1 = QColor(0x5a, 0x5a, 0x6a);
    qreal m_angle = 135;
    qreal m_leak = 0.55;
    qreal m_vignette = 0.5;
};
