#include "GlyphIcon.h"

#include <QCoreApplication>
#include <QJSValue>
#include <QMutexLocker>
#include <QPainter>
#include <QPen>
#include <QQmlEngine>
#include <QQuickWindow>
#include <QSGSimpleTextureNode>
#include <QSGTexture>
#include <QSet>
#include <QtQuick/private/qquickpath_p.h>
#include <algorithm>
#include <cmath>

// ---- GlyphRaster -------------------------------------------------------------------------------------------

GlyphRaster &GlyphRaster::instance()
{
    static GlyphRaster r;
    return r;
}

void GlyphRaster::define(const QString &name, const QString &d, bool fill)
{
    Shape s;
    s.d = d;
    s.fill = fill;
    QMutexLocker lock(&m_mutex);
    m_shapes.insert(name, s);
    m_loaded = true;
}

bool GlyphRaster::has(const QString &name) const
{
    QMutexLocker lock(&m_mutex);
    return m_shapes.contains(name);
}

bool GlyphRaster::loaded() const
{
    QMutexLocker lock(&m_mutex);
    return m_loaded;
}

QVariantMap GlyphRaster::tableFrom(QVariant themeGlyphs)
{
    if (themeGlyphs.metaType() == QMetaType::fromType<QJSValue>())
        themeGlyphs = themeGlyphs.value<QJSValue>().toVariant();
    return themeGlyphs.toMap();
}

void GlyphRaster::load(const QVariantMap &table)
{
    for (auto it = table.cbegin(); it != table.cend(); ++it) {
        const QVariantMap e = it.value().toMap();
        define(it.key(), e.value(QStringLiteral("d")).toString(), e.value(QStringLiteral("fill")).toBool());
    }
}

QString GlyphRaster::key(const QString &name, const QColor &color, qreal stroke, int px, int pad)
{
    return name + QLatin1Char('|') + QString::number(color.rgba(), 16) + QLatin1Char('|')
           + QString::number(qRound(stroke * 100)) + QLatin1Char('|') + QString::number(px) + QLatin1Char('|')
           + QString::number(pad);
}

QImage GlyphRaster::image(const QString &name, const QColor &color, qreal stroke, int px, int pad)
{
    const QString k = key(name, color, stroke, px, pad);
    Shape s;
    {
        QMutexLocker lock(&m_mutex);
        const auto hit = m_images.constFind(k);
        if (hit != m_images.constEnd())
            return *hit;
        const auto it = m_shapes.find(name);
        if (it == m_shapes.end())
            return QImage();
        if (!it->parsed) {   // once per name; ShapePath's default fill rule is odd-even, and so is QPainterPath's
            QQuickPathSvg svg;
            svg.setPath(it->d);
            svg.addToPath(it->path, QQuickPathData{});
            it->valid = !it->path.isEmpty();
            it->parsed = true;
        }
        if (!it->valid)
            return QImage();
        s = *it;
    }
    const QImage img = render(s, color, stroke, px, pad);   // outside the lock: two threads may draw the same once
    QMutexLocker lock(&m_mutex);
    ++m_renders;
    // A screen uses a few dozen (name, colour, size) and they repeat across screens; past this many something
    // animates a size or a colour — start over rather than keep every step of it.
    if (m_images.size() >= 512)
        m_images.clear();
    m_images.insert(k, img);
    return img;
}

QImage GlyphRaster::render(const Shape &s, const QColor &color, qreal stroke, int px, int pad)
{
    const int side = px + 2 * pad;
    QImage img(side, side, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    p.translate(pad, pad);
    p.scale(px / 24.0, px / 24.0);
    if (s.fill)
        p.fillPath(s.path, color);
    else   // as the ShapePath had it: round caps and joins, width in units of the 24-unit box
        p.strokePath(s.path, QPen(color, stroke, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    return img;
}

int GlyphRaster::cachedImages() const
{
    QMutexLocker lock(&m_mutex);
    return int(m_images.size());
}

int GlyphRaster::renders() const
{
    QMutexLocker lock(&m_mutex);
    return m_renders;
}

void GlyphRaster::clearImages()
{
    QMutexLocker lock(&m_mutex);
    m_images.clear();
    m_renders = 0;
}

// ---- textures (render thread) -------------------------------------------------------------------------------
// One texture per drawn image and window, shared by every icon showing it: a screen of 30 cards shows the same
// two icons 30 times, and each upload is a GPU call of its own. Counted by the nodes using it; one nobody uses
// is kept a while (the player's chrome, a page opened again) and the least recently used go past kIdleMax.
// All of it goes when the window's scene graph does (sceneGraphInvalidated) — the nodes go with it.

namespace {

struct TexEntry { QSGTexture *tex = nullptr; int refs = 0; quint64 used = 0; };
struct TexCache { QHash<QString, TexEntry> entries; quint64 clock = 0; int idle = 0; };
constexpr int kIdleMax = 256;
QMutex g_texMutex;
QHash<QQuickWindow *, TexCache> g_tex;
QSet<QQuickWindow *> g_texWatched;   // windows whose invalidation clears their cache (GUI thread)

template <typename Draw>
QSGTexture *acquireTexture(QQuickWindow *w, const QString &key, Draw draw)
{
    QMutexLocker lock(&g_texMutex);
    TexCache &c = g_tex[w];
    TexEntry &e = c.entries[key];
    if (!e.tex) {
        const QImage img = draw();
        if (img.isNull()) { c.entries.remove(key); return nullptr; }
        e.tex = w->createTextureFromImage(img, QQuickWindow::TextureCanUseAtlas);
        e.tex->setFiltering(QSGTexture::Linear);
    } else if (e.refs == 0) {
        --c.idle;
    }
    ++e.refs;
    e.used = ++c.clock;
    return e.tex;
}

void releaseTexture(QQuickWindow *w, const QString &key)
{
    QMutexLocker lock(&g_texMutex);
    const auto ci = g_tex.find(w);
    if (ci == g_tex.end())
        return;   // the scene graph is gone already, and its textures with it
    TexCache &c = *ci;
    const auto it = c.entries.find(key);
    if (it == c.entries.end() || --it->refs > 0)
        return;
    if (++c.idle <= kIdleMax)
        return;
    // Past the limit: drop the least recently used quarter of the idle ones.
    QList<QPair<quint64, QString>> idle;
    for (auto e = c.entries.cbegin(); e != c.entries.cend(); ++e)
        if (e->refs == 0) idle.append({e->used, e.key()});
    std::sort(idle.begin(), idle.end());
    for (int i = 0; i < idle.size() / 4; ++i) {
        delete c.entries.take(idle.at(i).second).tex;
        --c.idle;
    }
}

void dropTextures(QQuickWindow *w)
{
    QMutexLocker lock(&g_texMutex);
    const TexCache c = g_tex.take(w);
    for (const TexEntry &e : c.entries)
        delete e.tex;
}

class GlyphNode final : public QSGSimpleTextureNode
{
public:
    GlyphNode(QQuickWindow *w, const QString &key, QSGTexture *t) : m_window(w), m_key(key)
    {
        setOwnsTexture(false);   // the cache's
        setTexture(t);
        setFiltering(QSGTexture::Linear);
    }
    ~GlyphNode() override { releaseTexture(m_window, m_key); }
    const QString &key() const { return m_key; }

private:
    QQuickWindow *m_window;   // a key into the cache only — never dereferenced here
    QString m_key;
};

}   // namespace

// ---- GlyphIcon ---------------------------------------------------------------------------------------------

GlyphIcon::GlyphIcon(QQuickItem *parent) : QQuickItem(parent)
{
    setFlag(ItemHasContents);
    setImplicitSize(m_size, m_size);
}

void GlyphIcon::setName(const QString &v)
{
    if (v == m_name)
        return;
    m_name = v;
    if (isComponentComplete())
        learnNames();
    update();
    emit nameChanged();
}

void GlyphIcon::setSize(int v)
{
    if (v == m_size)
        return;
    m_size = v;
    setImplicitSize(v, v);
    update();
    emit sizeChanged();
}

void GlyphIcon::setColor(const QColor &v)
{
    if (v == m_color)
        return;
    m_color = v;
    update();
    emit colorChanged();
}

void GlyphIcon::setStroke(qreal v)
{
    if (qFuzzyCompare(v, m_stroke))
        return;
    m_stroke = v;
    update();
    emit strokeChanged();
}

void GlyphIcon::componentComplete()
{
    QQuickItem::componentComplete();
    learnNames();
}

void GlyphIcon::learnNames()
{
    if (m_name.isEmpty() || GlyphRaster::instance().loaded())
        return;
    QQmlEngine *engine = qmlEngine(this);
    QObject *theme = engine ? engine->singletonInstance<QObject *>("App", "Theme") : nullptr;
    if (!theme)
        return;
    // The table as text, once per process (the paths are parsed when first drawn).
    GlyphRaster::instance().load(GlyphRaster::tableFrom(theme->property("glyphs")));
}

void GlyphIcon::itemChange(ItemChange change, const ItemChangeData &value)
{
    if (change == ItemSceneChange) {
        // The stage's scale follows the window's size (the desktop's window; the TV's never changes): redraw
        // for the new pixel size rather than stretch the old picture.
        if (m_window)
            m_window->disconnect(this);
        m_window = value.window;
        if (m_window) {
            connect(m_window, &QWindow::widthChanged, this, &QQuickItem::update);
            connect(m_window, &QWindow::heightChanged, this, &QQuickItem::update);
            QQuickWindow *w = m_window;
            QMutexLocker lock(&g_texMutex);
            if (!g_texWatched.contains(w)) {
                g_texWatched.insert(w);
                connect(w, &QQuickWindow::sceneGraphInvalidated, w, [w] { dropTextures(w); }, Qt::DirectConnection);
                connect(w, &QObject::destroyed, qApp, [w] {
                    dropTextures(w);
                    QMutexLocker l(&g_texMutex);
                    g_texWatched.remove(w);
                }, Qt::DirectConnection);
            }
        }
    } else if (change == ItemDevicePixelRatioHasChanged) {
        update();
    }
    QQuickItem::itemChange(change, value);
}

QSGNode *GlyphIcon::updatePaintNode(QSGNode *old, UpdatePaintNodeData *)
{
    auto *node = static_cast<GlyphNode *>(old);
    QQuickWindow *win = window();
    if (!win || m_name.isEmpty() || m_size <= 0) {
        delete node;
        return nullptr;
    }
    // Device pixels per unit of this item, from where it really is: the stage's scale (and any scale above
    // it) times the window's devicePixelRatio. 1.0 on the TV (stage ×0.5, dpr 2) and on a full-HD desktop.
    const qreal dpr = win->effectiveDevicePixelRatio();
    const QPointF o = mapToScene(QPointF(0, 0));
    const QPointF ex = mapToScene(QPointF(1, 0)) - o, ey = mapToScene(QPointF(0, 1)) - o;
    const qreal ux = std::hypot(ex.x(), ex.y()) * dpr, uy = std::hypot(ey.x(), ey.y()) * dpr;
    const int px = qMax(1, qRound(m_size * ux));
    const int pad = GlyphRaster::padFor(px);
    const QString key = GlyphRaster::key(m_name, m_color, m_stroke, px, pad);
    if (!node || node->key() != key) {
        delete node;   // gives its texture back
        node = nullptr;
        QSGTexture *t = acquireTexture(win, key, [&] { return GlyphRaster::instance().image(m_name, m_color, m_stroke, px, pad); });
        if (!t)
            return nullptr;   // an unknown name: nothing, as an empty PathSvg drew
        node = new GlyphNode(win, key, t);
    }
    // The picture's pixels onto the screen's: the box plus its margin, and — when nothing rotates the icon — its
    // corner moved onto a whole device pixel (a centred icon is often half a pixel off; sampled there, every
    // edge would blur across two pixels).
    const qreal k = qreal(px) / m_size;
    QRectF r(-pad / k, -pad / k, (px + 2 * pad) / k, (px + 2 * pad) / k);
    if (qAbs(ex.y()) < 1e-6 && qAbs(ey.x()) < 1e-6 && ux > 0 && uy > 0) {
        const QPointF dev = mapToScene(r.topLeft()) * dpr;
        r.translate((std::round(dev.x()) - dev.x()) / ux, (std::round(dev.y()) - dev.y()) / uy);
    }
    node->setRect(r);
    return node;
}
