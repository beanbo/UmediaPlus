#pragma once
#include <QObject>
#include <QSettings>
#include <QUrl>
#include <QString>
#include <QStringList>
#include <QtQml/qqmlregistration.h>

#include "SearchCore.h"

// Recent search queries — most-recent-first, de-duplicated, capped — persisted in QSettings. The
// SearchOverlay surfaces them as quick "Недавнее" chips when the query box is empty. Exposed to QML
// as a singleton; GUI-thread only, so no locking needed.
class SearchHistory : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
public:
    explicit SearchHistory(QObject *parent = nullptr)
        : QObject(parent)
        // Verification runs (screenshot scripts, UMP_SEARCH_TYPE traces) submit searches like a
        // user does; with this set they cannot rewrite the user's real «Недавнее».
        , m_readOnly(qEnvironmentVariable("UMP_SEARCH_HISTORY_READONLY") == QLatin1String("1"))
    {}

    Q_INVOKABLE QStringList recent(int limit = 8) const {
        QStringList l = m_s.value(key()).toStringList();
        if (limit >= 0 && l.size() > limit) l = l.mid(0, limit);
        return l;
    }

    // Record a query: trimmed, moved to the front, list capped at 20 (B19):
    //   - under 2 letters is not a query anyone wants back (one keyboard press recorded «а»);
    //   - an entry is cut at 60 characters, so one pasted paragraph cannot take over the chip row;
    //   - the same query in another case or with ё/е («Брат» from a chip, «брат» from the keyboard)
    //     is ONE entry — the newest spelling wins.
    // No sync(): QSettings writes itself back from its own event-loop pass and on destruction; a
    // sync per search was a settings-file rewrite on the GUI thread for every Enter.
    Q_INVOKABLE void add(const QString &query) {
        if (m_readOnly) return;
        QString q = query.trimmed();
        if (SearchCore::codePoints(q) < 2) return;
        if (SearchCore::codePoints(q) > kMaxLen) {
            QString cut;
            int n = 0;
            for (qsizetype i = 0; i < q.size() && n < kMaxLen; ++i) {   // by code point, never half a pair
                cut.append(q.at(i));
                if (q.at(i).isHighSurrogate() && i + 1 < q.size()) cut.append(q.at(++i));
                ++n;
            }
            q = cut.trimmed();
        }
        const QString nq = SearchCore::normForSearch(q);
        if (nq.isEmpty()) return;   // punctuation only
        QStringList l = m_s.value(key()).toStringList();
        for (qsizetype i = l.size() - 1; i >= 0; --i)
            if (SearchCore::normForSearch(l.at(i)) == nq) l.removeAt(i);
        l.prepend(q);
        while (l.size() > 20) l.removeLast();
        m_s.setValue(key(), l);
        emit changed();
    }

    Q_INVOKABLE void remove(const QString &query) {
        if (m_readOnly) return;
        const QString path = key();
        auto list = m_s.value(path).toStringList();
        if (!list.removeAll(query)) return;
        m_s.setValue(path, list);
        emit changed();
    }

    Q_INVOKABLE void clear() {
        if (m_readOnly) return;
        m_s.remove(key());
        emit changed();
    }

signals:
    void changed();

private:
    static constexpr int kMaxLen = 60;
    QString key() const {
        const bool kid = m_s.value("kidsMode", false).toBool();
        const QString viewer = m_s.value(kid ? "kidsId" : "profileName", kid ? QString() : QStringLiteral("Зритель")).toString();
        const QString path = QStringLiteral("recentQueries/") + (kid ? "child-" : "adult-") + QUrl::toPercentEncoding(viewer);
        if (!kid && !m_s.contains(path) && m_s.contains("searchHistory")) {
            if (m_readOnly) return QStringLiteral("searchHistory");
            m_s.setValue(path, m_s.value("searchHistory"));
            m_s.remove("searchHistory");
        }
        return path;
    }
    mutable QSettings m_s;
    const bool m_readOnly;
};
