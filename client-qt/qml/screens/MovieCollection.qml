import QtQuick
import App

// Each screen owns its pending selection. A lookup can finish after Back, a profile
// change or a new entry. Only the screen still waiting for that part may start it.
Item {
    id: movies
    visible: false
    required property bool eligible
    required property string filmId
    required property string filmName
    required property int year
    required property string imdbId
    signal play(var entry)
    signal failed(string message)

    readonly property string query: eligible && Tmdb.enabled && !KidsMode.active && filmId !== ""
        && filmId.indexOf("ytv_") !== 0 && (imdbId !== "" || (filmName !== "" && year > 0))
        ? JSON.stringify([Settings.profileName, filmId, filmName, year, imdbId]) : ""
    property var group: ({})
    readonly property var parts: group.parts || []
    readonly property int index: group.index === undefined ? -1 : group.index
    readonly property bool available: query !== "" && index >= 0 && parts.length > 1
    readonly property bool hasNext: available && index + 1 < parts.length
    readonly property string name: group.name || "Коллекция"
    property string token: ""
    property int selection: -1
    property string pendingId: ""
    readonly property bool busy: token !== ""

    onQueryChanged: {
        cancel()
        group = ({})
        discover.stop()
        if (query) discover.restart()
    }
    Timer {
        id: discover
        interval: 180
        onTriggered: if (movies.query) Tmdb.fetchMovieCollection(movies.query, movies.filmName, movies.year, movies.imdbId)
    }
    function cancel() {
        token = ""
        selection = -1
        pendingId = ""
    }
    function choose(i) {
        if (!available || busy || !parts[i]) return
        selection = i
        token = Date.now() + "/" + Math.random()
        // The current movie may have a source-specific id known only to history.
        if (i === index && Catalog.title(filmId).available !== false) finish(filmId)
        else Tmdb.fetchMovieIdentity(token, parts[i].movieId)
    }
    function fail() {
        cancel()
        failed("Не удалось открыть фильм. Проверьте источник или попробуйте ещё раз.")
    }
    function finish(id) {
        const card = Catalog.title(id)
        if (!available || !busy || !id || card.available === false || card.type !== "movie") { fail(); return }
        const part = parts[selection]
        const entry = { id: id, type: "movie", s: 0, e: 0, title: card.title || part.title,
                        poster: card.poster || part.poster, year: card.year || part.year,
                        imdbId: card.imdbId || Catalog.imdbIdFor(id) }
        cancel()
        play(entry)
    }
    Connections {
        target: Tmdb
        function onMovieCollectionReady(key, result) {
            if (movies.query && key === movies.query) movies.group = result
        }
        function onMovieIdentityReady(key, movieId, tc) {
            if (!movies.available || !movies.busy || key !== movies.token
                    || movies.parts[movies.selection].movieId !== movieId) return
            if (!tc) { movies.fail(); return }
            const id = Catalog.movieIdFor(tc)
            if (!id) { movies.fail(); return }
            const card = Catalog.title(id)
            if (card.type === "movie" && card.available !== false) { movies.finish(id); return }
            // Register only the selection, never an entire franchise of unverified titles.
            Catalog.rememberTitle(Object.assign({}, movies.parts[movies.selection],
                                                { id: id, imdbId: tc, available: false }))
            movies.pendingId = id
            Catalog.requestResolve(id, key)
        }
    }
    Connections {
        target: Catalog
        function onMovieSourceReady(key, id, ok) {
            if (!movies.available || !movies.busy || key !== movies.token || id !== movies.pendingId) return
            if (ok) movies.finish(id)
            else movies.fail()
        }
    }
}
