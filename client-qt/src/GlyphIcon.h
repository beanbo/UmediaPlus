#pragma once
// Icons as cached rasters (04.11.2026, the screens performance work). Glyph.qml used to be a Shape with the
// curve renderer and a PathSvg per icon: every instance parsed its SVG path and built its curve geometry on
// the GUI thread (the TV's stall sampler: QQuickPath::componentComplete → QQuickSvgParser::parsePathDataFast
// inside a 948 ms YouTube answer) — and there are icons everywhere: two per poster and YouTube card, fourteen
// in the player, ten in the music player. Now Glyph.qml is a GlyphIcon: one item, no QML objects under it. The
// path of each name is parsed once per process (from the same table, Theme.glyphs), and each (name, colour,
// stroke, size in device pixels) is drawn once, antialiased, by QPainter — a texture the scene graph draws as
// it draws any image. The size is taken in DEVICE pixels from the item's place in the scene: the 1920×1080
// stage is scaled to the panel (×0.5 on the TV, whose devicePixelRatio is 2), so a 24 px icon is drawn into
// exactly the pixels it covers and stays as crisp as the curve renderer made it.
#include <QColor>
#include <QHash>
#include <QImage>
#include <QMutex>
#include <QPainterPath>
#include <QPointer>
#include <QQuickItem>
#include <QString>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

// The process-wide part: name → path (the 24×24 viewBox), and the drawn icons. Thread-safe — the scene graph
// asks for the image on the render thread; the table is filled on the GUI thread.
class GlyphRaster
{
public:
    static GlyphRaster &instance();

    // `d` is SVG path data in the 24×24 viewBox; `fill` = a filled icon (else stroked, round caps and joins).
    // Parsed the first time an image of it is asked for. An empty or unparsable `d` draws nothing (as PathSvg).
    void define(const QString &name, const QString &d, bool fill);
    bool has(const QString &name) const;
    // The whole table at once — Theme.glyphs as a map name → {d, fill}; true once anything was loaded.
    bool loaded() const;
    void load(const QVariantMap &table);
    // Theme.glyphs as QObject::property() returns it (a `var`: a QJSValue in the variant) → name → {d, fill}.
    static QVariantMap tableFrom(QVariant themeGlyphs);

    // The icon drawn at `px` device pixels for its 24-unit box, with `pad` pixels of margin on every side (a
    // stroke may reach past the box) — a (px + 2·pad)² premultiplied image, cached. Null for an unknown name.
    QImage image(const QString &name, const QColor &color, qreal stroke, int px, int pad);
    static QString key(const QString &name, const QColor &color, qreal stroke, int px, int pad);
    // Margin for a box of `px` pixels: 2 units of the 24-unit box (strokes up to 4 wide), in whole pixels.
    static int padFor(int px) { return (px + 11) / 12; }

    int cachedImages() const;   // tests and telemetry
    int renders() const;        // how many images were drawn (cache misses)
    void clearImages();

private:
    struct Shape { QString d; QPainterPath path; bool fill = false; bool parsed = false; bool valid = false; };
    static QImage render(const Shape &s, const QColor &color, qreal stroke, int px, int pad);
    mutable QMutex m_mutex;
    QHash<QString, Shape> m_shapes;
    QHash<QString, QImage> m_images;
    int m_renders = 0;
    bool m_loaded = false;
};

// Glyph.qml's root: the icon `name` (Theme.glyphs) in a size×size box, recoloured by `color`, stroke width in
// units of the 24-unit box. Its implicit size is `size`, like the old Item.
class GlyphIcon : public QQuickItem
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString name READ name WRITE setName NOTIFY nameChanged)
    Q_PROPERTY(int size READ size WRITE setSize NOTIFY sizeChanged)
    Q_PROPERTY(QColor color READ color WRITE setColor NOTIFY colorChanged)
    Q_PROPERTY(qreal stroke READ stroke WRITE setStroke NOTIFY strokeChanged)
public:
    explicit GlyphIcon(QQuickItem *parent = nullptr);

    QString name() const { return m_name; }
    void setName(const QString &v);
    int size() const { return m_size; }
    void setSize(int v);
    QColor color() const { return m_color; }
    void setColor(const QColor &v);
    qreal stroke() const { return m_stroke; }
    void setStroke(qreal v);

signals:
    void nameChanged();
    void sizeChanged();
    void colorChanged();
    void strokeChanged();

protected:
    void componentComplete() override;
    void itemChange(ItemChange change, const ItemChangeData &value) override;
    QSGNode *updatePaintNode(QSGNode *old, UpdatePaintNodeData *) override;

private:
    void learnNames();   // GUI thread: Theme.glyphs into GlyphRaster, the first time any icon needs it

    QString m_name;
    int m_size = 24;
    QColor m_color = QColor(0xf4, 0xf6, 0xfb);   // Theme.text1 — Glyph.qml binds it to the token itself
    qreal m_stroke = 2;
    QPointer<QQuickWindow> m_window;
};
