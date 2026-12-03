#include "SearchCore.h"

#include <QSet>
#include <algorithm>
#include <cstdlib>
#include <utility>

namespace SearchCore {

namespace {

void appendCodePoint(QString &out, char32_t c)
{
    if (QChar::requiresSurrogates(c)) {
        out.append(QChar(QChar::highSurrogate(c)));
        out.append(QChar(QChar::lowSurrogate(c)));
    } else {
        out.append(QChar(char16_t(c)));
    }
}

// The genre alias table: every group is one genre, spelled as umedia (Russian) and IMDb (English)
// tag it. Normalized through normForSearch at first use, so the lookups below agree with the query
// side byte for byte («мультфильм» becomes "мультфилм" there — ь is dropped — and so it must here).
struct GenreTable {
    QList<QStringList> groups;          // normalized
    QHash<QString, int> groupOf;        // normalized name -> group
};

const GenreTable &genreTable()
{
    static const GenreTable table = [] {
        static const char16_t *const raw[][4] = {
            {u"драма", u"drama", nullptr, nullptr},
            {u"криминал", u"crime", nullptr, nullptr},
            {u"комедия", u"comedy", nullptr, nullptr},
            {u"фантастика", u"sci-fi", u"science fiction", nullptr},
            {u"ужасы", u"horror", nullptr, nullptr},
            {u"триллер", u"thriller", nullptr, nullptr},
            // «Анимация» is what the Home genre shelf calls it; umedia tags the same cards «мультфильм».
            {u"мультфильм", u"анимация", u"animation", nullptr},
            {u"документальный", u"documentary", nullptr, nullptr},
            {u"боевик", u"action", nullptr, nullptr},
            {u"мелодрама", u"romance", nullptr, nullptr},
            {u"детектив", u"mystery", nullptr, nullptr},
            {u"приключения", u"adventure", nullptr, nullptr},
            {u"фэнтези", u"fantasy", nullptr, nullptr},
            {u"семейный", u"family", nullptr, nullptr},
            {u"военный", u"war", nullptr, nullptr},
            {u"история", u"history", nullptr, nullptr},
            {u"вестерн", u"western", nullptr, nullptr},
            {u"биография", u"biography", nullptr, nullptr},
            {u"музыка", u"music", nullptr, nullptr},
            {u"спорт", u"sport", nullptr, nullptr},
        };
        GenreTable t;
        for (const auto &row : raw) {
            QStringList g;
            for (const char16_t *name : row)
                if (name) g << normForSearch(QString::fromUtf16(name));
            const int gi = int(t.groups.size());
            for (const QString &n : std::as_const(g))
                t.groupOf.insert(n, gi);
            t.groups << g;
        }
        return t;
    }();
    return table;
}

// A query with its derived pieces, computed once per search instead of once per title.
struct Query {
    QString nq, original;
    int year = 0;
    QStringList tokens;
    bool digits = false;
    QString spaced;     // " " + nq: a genre matches on a word start ("fi" → "sci fi")

    explicit Query(const QString &q) : nq(q), original(q)
    {
        tokens = nq.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (tokens.size() > 1) {
            for (qsizetype i = tokens.size(); i-- > 0;) {
                bool ok = false;
                const int n = tokens[i].toInt(&ok);
                if (ok && tokens[i].size() == 4 && n >= 1880 && n <= 2099) {
                    year = n; tokens.removeAt(i); nq = tokens.join(QLatin1Char(' ')); break;
                }
            }
        }
        digits = !nq.isEmpty();
        for (const QChar ch : nq)
            if (!ch.isDigit()) { digits = false; break; }
        spaced = QLatin1Char(' ') + nq;
    }
};

int rankFor(const Item &e, const Query &q)
{
    const QString &nq = q.nq;
    if (nq.isEmpty())
        return -1;
    const bool hasOrig = !e.nOrig.isEmpty();
    if (q.year && (e.nTitle == q.original || (hasOrig && e.nOrig == q.original))) return 0;
    if (q.year && e.year != q.year) return -1;
    if (e.nTitle == nq || (hasOrig && e.nOrig == nq))
        return 0;
    if (e.nTitle.startsWith(nq) || (hasOrig && e.nOrig.startsWith(nq)))
        return 1;
    if (e.nTitle.contains(nq) || (hasOrig && e.nOrig.contains(nq)))
        return 2;
    // Reordered or partial words: every token somewhere in the title or the original title.
    if (q.tokens.size() > 1) {
        bool all = true;
        for (const QString &tok : q.tokens)
            if (!e.nTitle.contains(tok) && !(hasOrig && e.nOrig.contains(tok))) { all = false; break; }
        if (all)
            return 2;
    }
    // Digit query → years that START with it, and only real years: "0" must not match 2010, and a
    // year-0 (feed-omitted) title must not match every digit query.
    if (q.digits && e.year > 0 && QString::number(e.year).startsWith(nq))
        return 3;
    for (const QString &g : e.nGenres)
        if (g.startsWith(nq) || g.contains(q.spaced))
            return 3;
    return -1;
}

void fillDisplay(Item &it, const QString &id, const QVariantMap &t)
{
    it.id = id.isEmpty() ? t.value(QStringLiteral("id")).toString() : id;
    it.title = t.value(QStringLiteral("title")).toString();
    it.year = t.value(QStringLiteral("year")).toInt();
    it.genres = t.value(QStringLiteral("genres")).toStringList();
    it.genre = it.genres.value(0);
    it.poster = t.value(QStringLiteral("poster")).toString();
    it.imdb = t.value(QStringLiteral("imdb")).toDouble();
    it.available = t.value(QStringLiteral("available"), true).toBool();
    it.type = t.value(QStringLiteral("type")).toString();
    it.source = t.value(QStringLiteral("source")).toString();
    it.g0 = t.value(QStringLiteral("g0")).toString();
    it.g1 = t.value(QStringLiteral("g1")).toString();
    it.origTitle = t.value(QStringLiteral("origTitle")).toString();
    it.imdbId = t.value(QStringLiteral("imdbId")).toString();
    it.posterKey = posterKeyFor(it.id, it.title, it.year, it.imdbId);
    it.full = t;
}

void computeNorms(Item &it)
{
    if (it.id.startsWith(QLatin1String("torr_"))) {
        // Matched and ranked by the film's name, not by the release blurb around it: «драма» inside
        // «[1958, США, триллер, мелодрама, …]» made these outrank every real drama (B17).
        QString derivedOrig;
        const QString clean = cleanTorrentTitle(it.title, &derivedOrig);
        it.nTitle = normForSearch(clean);
        it.nOrig = normForSearch(it.origTitle.isEmpty() ? derivedOrig : it.origTitle);
    } else {
        it.nTitle = normForSearch(it.title);
        it.nOrig = normForSearch(it.origTitle);
    }
    if (it.nOrig == it.nTitle)
        it.nOrig.clear();
    it.nGenres.clear();
    for (const QString &g : std::as_const(it.genres))
        for (const QString &f : genreForms(g))
            if (!it.nGenres.contains(f)) it.nGenres << f;
}

} // namespace

// ---- text -------------------------------------------------------------------------------------

QString normForSearch(const QString &s)
{
    // Hand-rolled equivalent of the former `lower → ё/ъ/ь → & → [^\p{L}\p{N}]+ → " " → simplified`
    // chain: the index normalizes every title, original title and genre on each catalog revision,
    // and a regex replace per string made that rebuild tens of milliseconds on the TV.
    const QString a = s.toLower();
    QString out;
    out.reserve(a.size());
    bool gap = false;   // a separator since the last kept character
    auto put = [&](char32_t c) {
        if (gap && !out.isEmpty())
            out.append(QLatin1Char(' '));
        gap = false;
        appendCodePoint(out, c);
    };
    const qsizetype n = a.size();
    for (qsizetype i = 0; i < n; ++i) {
        char32_t c = a.at(i).unicode();
        if (QChar::isHighSurrogate(c) && i + 1 < n && a.at(i + 1).isLowSurrogate()) {
            c = QChar::surrogateToUcs4(a.at(i), a.at(i + 1));
            ++i;
        }
        // Typo tolerance (mirrors core/Catalog.cpp): ё->е, and the hard/soft signs are dropped
        // outright, joining their neighbours ("сверхестественное" == "Сверхъестественное").
        if (c == U'ё') c = U'е';
        if (c == U'ъ' || c == U'ь')
            continue;
        if (c == U'&') {   // "R&B" -> "r and b", not "randb"
            gap = true;
            put(U'a'); put(U'n'); put(U'd');
            gap = true;
            continue;
        }
        if (QChar::isLetterOrNumber(c))
            put(c);
        else
            gap = true;
    }
    for (const QLatin1String art : {QLatin1String("the "), QLatin1String("a "), QLatin1String("an ")}) {
        if (out.startsWith(art)) { out.remove(0, art.size()); break; }
    }
    return out;
}

QString lookupNorm(const QString &s)
{
    // Code-unit by code-unit, like the server walks UTF-8: Cyrillic (U+0400..U+04FF) is all in the
    // BMP, and everything it does not fold it copies through unchanged — surrogates included.
    QString a;
    a.reserve(s.size() + 8);
    for (const QChar ch : s) {
        const char16_t c = ch.unicode();
        if (c == u'&') { a += QLatin1String(" and "); continue; }
        if (c < 0x80) {
            const char16_t lc = (c >= u'A' && c <= u'Z') ? char16_t(c + 32) : c;
            const bool keep = (lc >= u'a' && lc <= u'z') || (lc >= u'0' && lc <= u'9');
            a.append(keep ? QChar(lc) : QChar(u' '));
            continue;
        }
        if (c >= 0x0400 && c <= 0x04FF) {
            int cp = c;
            if (cp >= 0x0400 && cp <= 0x040F) cp += 0x50;
            else if (cp >= 0x0410 && cp <= 0x042F) cp += 0x20;
            else if (((cp >= 0x0460 && cp <= 0x0481) || (cp >= 0x048A && cp <= 0x04BF)
                      || (cp >= 0x04D0 && cp <= 0x04FF)) && (cp & 1) == 0) cp += 1;
            if (cp == 0x0451) cp = 0x0435;                   // ё -> е
            if (cp == 0x044A || cp == 0x044C) continue;      // drop ъ / ь
            a.append(QChar(char16_t(cp)));
            continue;
        }
        a.append(ch);
    }
    QString r;
    r.reserve(a.size());
    bool ws = false;
    for (const QChar ch : std::as_const(a)) {
        if (ch == u' ') {
            if (!ws && !r.isEmpty()) r.append(u' ');
            ws = true;
        } else {
            r.append(ch);
            ws = false;
        }
    }
    while (r.endsWith(u' ')) r.chop(1);
    return r;
}

int codePoints(const QString &s)
{
    int n = 0;
    for (const QChar ch : s)
        if (!ch.isLowSurrogate()) ++n;
    return n;
}

QString cleanTorrentTitle(const QString &raw, QString *orig)
{
    static const QString seps[] = {QStringLiteral(" / "), QStringLiteral("["), QStringLiteral("("),
                                   QStringLiteral(" - ")};
    auto cutAt = [](const QString &s) {
        qsizetype cut = s.size();
        for (const QString &sep : seps) {
            const qsizetype p = s.indexOf(sep);
            if (p >= 0 && p < cut) cut = p;
        }
        return cut;
    };
    const qsizetype cut = cutAt(raw);
    const QString clean = raw.left(cut).trimmed();
    if (orig) {
        orig->clear();
        const qsizetype slash = raw.indexOf(seps[0]);
        if (slash >= 0 && slash == cut) {   // «Русское / Original (…) […]»: the part after the slash
            const QString rest = raw.mid(slash + seps[0].size());
            *orig = rest.left(cutAt(rest)).trimmed();
        }
    }
    return clean.isEmpty() ? raw.trimmed() : clean;
}

QStringList genreForms(const QString &genre)
{
    const QString n = normForSearch(genre);
    if (n.isEmpty())
        return {};
    const GenreTable &t = genreTable();
    const int gi = t.groupOf.value(n, -1);
    if (gi < 0)
        return {n};
    QStringList out{n};
    for (const QString &alias : t.groups.at(gi))
        if (alias != n) out << alias;
    return out;
}

bool isGenreQuery(const QString &nq)
{
    return !nq.isEmpty() && genreTable().groupOf.contains(nq);
}

// ---- items ------------------------------------------------------------------------------------

bool Item::sameDisplay(const Item &o) const
{
    return id == o.id && title == o.title && year == o.year && genre == o.genre && poster == o.poster
           && imdb == o.imdb && available == o.available && type == o.type && source == o.source
           && g0 == o.g0 && g1 == o.g1 && posterKey == o.posterKey;
}

QString posterKeyFor(const QString &id, const QString &title, int year, const QString &imdbId)
{
    if (!imdbId.isEmpty())
        return imdbId;
    return id + QLatin1Char('#') + title + QLatin1Char('|') + QString::number(year);
}

Item itemFromMap(const QString &id, const QVariantMap &t)
{
    Item it;
    fillDisplay(it, id, t);
    computeNorms(it);
    return it;
}

void prepareLive(Item &it)
{
    // Built the way the gateway builds each index entry's norm (server/main.cpp, loadImdbSeries and
    // setSeriesIdx): the title's lookupNorm, then a space and the original title's, when it has one.
    it.lookupHay = lookupNorm(it.title);
    if (!it.origTitle.isEmpty()) {
        it.lookupHay += QLatin1Char(' ');
        it.lookupHay += lookupNorm(it.origTitle);
    }
}

int rankOf(const Item &e, const QString &nq, const QStringList &tokens, bool digits)
{
    Query q(nq);
    if (!q.year) { q.tokens = tokens; q.digits = digits; }
    return rankFor(e, q);
}

void filterLiveYear(QList<Item> &items, const QString &normalized)
{
    const Query query(normalized);
    if (query.year) {
        items.removeIf([&](const Item &item) {
            return item.year != query.year && item.nTitle != normalized && item.nOrig != normalized;
        });
    }
}

QList<Item> rankItems(const QList<Item> &items, const QString &nq)
{
    const Query q(nq);
    struct Hit { int rank; int idx; };
    QList<Hit> hits;
    for (int i = 0; i < items.size(); ++i) {
        const int r = rankFor(items.at(i), q);
        if (r >= 0) hits.append({r, i});
    }
    // Stable: within equal rank, rating and year, the catalog's own order stays. Rating before
    // year, so a tie no longer means "oldest id first" (B17).
    std::stable_sort(hits.begin(), hits.end(), [&items](const Hit &a, const Hit &b) {
        if (a.rank != b.rank) return a.rank < b.rank;
        const Item &x = items.at(a.idx), &y = items.at(b.idx);
        if (x.imdb != y.imdb) return x.imdb > y.imdb;
        return x.year > y.year;
    });
    QList<Item> out;
    out.reserve(hits.size());
    for (const Hit &h : std::as_const(hits))
        out.append(items.at(h.idx));
    return out;
}

// ---- index ------------------------------------------------------------------------------------

std::shared_ptr<const Index> Index::build(const QVariantMap &titles, const QStringList &homeIds,
                                          const Overlay &overlay, const Index *prev, int browseSize)
{
    std::shared_ptr<Index> idx(new Index);
    idx->m_entries.reserve(titles.size());
    for (auto it = titles.constBegin(); it != titles.constEnd(); ++it) {
        QVariantMap t = it.value().toMap();
        if (t.value(QStringLiteral("_session")).toBool())
            continue;
        if (overlay)
            overlay(it.key(), t);
        Item e;
        fillDisplay(e, it.key(), t);
        const Item *p = prev ? prev->find(e.id) : nullptr;
        if (p && p->title == e.title && p->origTitle == e.origTitle && p->genres == e.genres) {
            e.nTitle = p->nTitle;   // unchanged strings: keep what was normalized last time
            e.nOrig = p->nOrig;
            e.nGenres = p->nGenres;
        } else {
            computeNorms(e);
        }
        idx->m_byId.insert(e.id, int(idx->m_entries.size()));
        idx->m_entries.append(std::move(e));
    }

    // Browse sample (empty query): what Home leads with, in Home's order — the curated shelves are
    // the best guess at "what to watch" we have — then the best-rated titles if Home is short. It
    // used to be the 14 lowest ids, i.e. 1920s silent films (B14).
    QSet<QString> taken;
    for (const QString &id : homeIds) {
        if (idx->m_browse.size() >= browseSize) break;
        if (taken.contains(id)) continue;
        const Item *e = idx->find(id);
        if (!e || !e->available) continue;
        taken.insert(id);
        idx->m_browse.append(*e);
    }
    if (idx->m_browse.size() < browseSize) {
        QList<int> order(idx->m_entries.size());
        for (int i = 0; i < order.size(); ++i) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&idx](int a, int b) {
            return idx->m_entries.at(a).imdb > idx->m_entries.at(b).imdb;
        });
        for (int i : std::as_const(order)) {
            if (idx->m_browse.size() >= browseSize) break;
            const Item &e = idx->m_entries.at(i);
            if (!e.available || taken.contains(e.id)) continue;
            taken.insert(e.id);
            idx->m_browse.append(e);
        }
    }
    return idx;
}

QList<Item> Index::match(const QString &nq) const
{
    if (nq.isEmpty())
        return m_browse;
    return rankItems(m_entries, nq);
}

const Item *Index::find(const QString &id) const
{
    const auto it = m_byId.constFind(id);
    return it == m_byId.constEnd() ? nullptr : &m_entries.at(*it);
}

// ---- merge ------------------------------------------------------------------------------------

QList<Item> merge(const QList<Item> &local, const QList<Item> &live)
{
    // A live hit is ALSO merged into the catalog map (so Title/Player can open it); should the same
    // id ever be listed locally too, it re-enters below in the gateway's own ranking.
    QSet<QString> liveIds;
    for (const Item &h : live) liveIds.insert(h.id);
    QList<Item> out;
    out.reserve(local.size() + live.size());
    for (const Item &l : local)
        if (!liveIds.contains(l.id)) out.append(l);

    QHash<QString, int> byImdb;          // tconst -> index in out
    QHash<QString, QList<int>> byTitle;  // normalized title -> indices in out
    auto note = [&](const Item &t, int idx) {
        if (!t.imdbId.isEmpty() && !byImdb.contains(t.imdbId)) byImdb.insert(t.imdbId, idx);
        byTitle[t.nTitle].append(idx);
    };
    auto sameAs = [&](const Item &t) -> int {   // index of an already-listed duplicate, or -1
        if (!t.imdbId.isEmpty())
            if (const auto f = byImdb.constFind(t.imdbId); f != byImdb.constEnd()) return *f;
        const auto f = byTitle.constFind(t.nTitle);
        if (f == byTitle.constEnd()) return -1;
        for (int idx : *f) {
            const int ly = out.at(idx).year;
            if (!t.year || !ly || std::abs(t.year - ly) <= 1) return idx;
        }
        return -1;
    };
    for (int i = 0; i < out.size(); ++i) note(out.at(i), i);
    for (const Item &h : live) {
        const int dup = sameAs(h);
        if (dup < 0) { note(h, int(out.size())); out.append(h); continue; }
        if (!out.at(dup).available && h.available)
            out[dup] = h;   // same title, but this one plays — it takes the slot
    }
    return out;
}

// ---- live answers -----------------------------------------------------------------------------

bool liveMatches(const Item &hit, const QString &nq, const QStringList &tokens)
{
    if (hit.lookupHay.contains(nq))
        return true;
    for (const QString &t : tokens)
        if (!hit.lookupHay.contains(t)) return false;
    return true;
}

QList<Item> narrow(const QList<Item> &hits, const QString &nq)
{
    const QStringList tokens = nq.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    QList<Item> out;
    for (const Item &h : hits)
        if (liveMatches(h, nq, tokens)) out.append(h);
    return out;
}

bool narrowIsAuthoritative(const QList<Item> &hits, const QList<Item> &narrowed)
{
    // `narrowed` is an order-preserving subset of `hits`, so equal counts of playable hits mean
    // none was dropped.
    const auto playable = [](const QList<Item> &l) {
        return std::count_if(l.cbegin(), l.cend(), [](const Item &h) { return h.available; });
    };
    return playable(narrowed) == playable(hits);
}

const LiveAnswer *LiveCache::exact(const QString &nq, qint64 nowMs)
{
    auto it = m_map.find(nq);
    if (it == m_map.end())
        return nullptr;
    if (m_ttlMs > 0 && nowMs - it->atMs > m_ttlMs) {
        m_map.erase(it);
        m_order.removeOne(nq);
        return nullptr;
    }
    m_order.removeOne(nq);
    m_order.append(nq);
    return &*it;
}

LiveCache::Prefix LiveCache::bestPrefix(const QString &nq, qint64 nowMs) const
{
    Prefix best;
    bool bestUncapped = false;
    for (auto it = m_map.cbegin(); it != m_map.cend(); ++it) {
        const QString &k = it.key();
        if (k.isEmpty() || k.size() >= nq.size() || !nq.startsWith(k))
            continue;
        if (m_ttlMs > 0 && nowMs - it->atMs > m_ttlMs)
            continue;
        const bool uncapped = !it->capped;
        if (!best.answer || (uncapped && !bestUncapped)
            || (uncapped == bestUncapped && k.size() > best.key.size())) {
            best.key = k;
            best.answer = &*it;
            bestUncapped = uncapped;
        }
    }
    return best;
}

void LiveCache::put(const QString &nq, LiveAnswer a)
{
    m_map.insert(nq, std::move(a));
    m_order.removeOne(nq);
    m_order.append(nq);
    while (m_order.size() > m_capacity)
        m_map.remove(m_order.takeFirst());
}

} // namespace SearchCore
