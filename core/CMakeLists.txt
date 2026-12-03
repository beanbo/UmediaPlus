# Qt-independent domain core: linkable by the Qt client, the headless server,
# and unit tests (docs/05-architecture.md). No Qt headers allowed here.
add_library(ump_core STATIC
    Catalog.cpp
    ProgressStore.cpp
    DemoAdapter.cpp
    SourceRegistry.cpp
    Imdb.cpp
    LocalMedia.cpp
    LocalNfo.cpp
    CatalogOps.cpp
    Tmdb.cpp
    OpenSubtitles.cpp
    MusicLibrary.cpp
    Podcasts.cpp
    sources/TraktClient.cpp
    sources/UmediaXml.cpp
    sources/UmediaAdapter.cpp
    sources/TorrServerAdapter.cpp
    sources/JellyfinAdapter.cpp
    sources/PlexAdapter.cpp
    sources/DlnaClient.cpp
    sources/SubsonicAdapter.cpp
    sources/XtreamAdapter.cpp
    sources/M3uPlaylist.cpp
    sources/WebDavAdapter.cpp
    sources/AudiobookshelfAdapter.cpp
    sources/YouTubeMusicAdapter.cpp
    sources/YouTubeAdapter.cpp
)

target_compile_features(ump_core PUBLIC cxx_std_20)

target_include_directories(ump_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/third_party
)
