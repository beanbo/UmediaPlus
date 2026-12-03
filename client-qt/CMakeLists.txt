cmake_minimum_required(VERSION 3.24)
project(umediaplus_client LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 6.5 REQUIRED COMPONENTS Quick Gui Qml Network)
qt_standard_project_setup(REQUIRES 6.5)

# libVLC version select. Default = vendored 3.0.21 (current working CPU player). UMP_VLC4=ON builds
# against vendored 4.0.x (D3D11 output callbacks → the RTX VSR path, docs/19-adr-0004). Use a SEPARATE
# build dir for the 4.x variant so the 3.x build/DLLs aren't clobbered.
option(UMP_VLC4 "Build against vendored libVLC 4.x (D3D11/RTX video path)" OFF)
if(UMP_VLC4)
    set(VLC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/vlc-4.0.0")
    message(STATUS "UmediaPlus: building against libVLC 4.x at ${VLC_DIR}")
else()
    set(VLC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/vlc-3.0.21")
endif()
set(VLC_SDK "${VLC_DIR}/sdk")
if(ANDROID)
    set(VLC_SDK "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/vlc-headers")
endif()
if(NOT EXISTS "${VLC_SDK}/include/vlc/vlc.h")
    message(FATAL_ERROR "libVLC SDK not found at ${VLC_SDK}/include")
endif()
# Public builds start in direct Unet mode. Gateway settings belong to each installation.
set(UMP_DEFAULT_SERVER_IP "")
set(UMP_DEFAULT_USE_GATEWAY_INT 0)
set(UMP_TMDB_RELAY_DEFAULT "")
option(UMP_DEBUG_TOOLS "Debug build: relay logs to the gateway, crash breadcrumbs, on-screen HUD" OFF)
if(UMP_DEBUG_TOOLS)
    set(UMP_DEBUG_TOOLS_INT 1)
else()
    set(UMP_DEBUG_TOOLS_INT 0)
endif()
# Package version, single source of truth. It reaches THREE places that must agree: the APK's
# android:versionCode (below), the compiled-in UMP_VERSION_CODE the running app reports, and the OTA
# manifest tools/build-tv-apk.ps1 publishes next to the package. Before this, versionCode was frozen
# at 1 and the updater only checked "is the download bigger than 1 MB", so the TV would happily
# re-install the build it was already running — or an older one.
set(UMP_VERSION_CODE "129" CACHE STRING "Android versionCode; bump on every published build")
set(UMP_VERSION_NAME "1.45.1" CACHE STRING "Human-readable version shown in Android settings")
configure_file(config.h.in config.h @ONLY)

qt_add_executable(umediaplus_client
    main.cpp
    src/VlcVideoItem.h   src/VlcVideoItem.cpp
    # GUI-thread probe for the emulator harness (UMP_GUI_PROBE=1 only): late-beat gaps + key→frame
    src/GuiProbe.cpp
    # The screens' measuring instrument (UMP_GLYPH_BENCH / UMP_KEY_LOG only): glyph creation bench, key-down marks
    src/ScreenProbe.cpp
    src/Catalog.h        src/Catalog.cpp
    src/Tmdb.h           src/Tmdb.cpp
    src/PublicGateway.h
    src/Settings.h
    src/Watchlist.h src/Watchlist.cpp src/WatchSessions.h src/MusicQueue.h src/StandbyClip.h
    # «Желаемое»: the gateway's list of titles no source carries, and their downloads onto the HDD
    src/Wanted.h         src/Wanted.cpp
    # Kids mode (docs/27-kids-mode.md): the kids profile in place of the grown-up's, PIN to leave
    src/KidsMode.h       src/KidsMode.cpp
    src/SearchHistory.h
    # Search overlay pipeline: pure logic (index, ranking, merge, live cache — unit-tested by the
    # standalone tests/search_core project, which compiles SearchCore + SearchModel only), the
    # diffing results model, and the `Search` QML singleton that drives them.
    src/SearchCore.h       src/SearchCore.cpp
    src/SearchModel.h      src/SearchModel.cpp
    src/SearchController.h src/SearchController.cpp
    # Home's shelves as a row-by-row diffing model (perf audit 03.11.2026, P1) — tests/shelf_model.
    src/ShelfModel.h       src/ShelfModel.cpp
    # ArtRect.qml's cover placeholder as one vertex-coloured item (04.11.2026, wave 3) — tests/art_gradient.
    src/ArtGradient.h      src/ArtGradient.cpp
    # Glyph.qml's icons as cached rasters (04.11.2026, screens performance work) — tests/glyph_raster.
    src/GlyphIcon.h        src/GlyphIcon.cpp
    # Incubation.drive(): Main.qml builds the player screen in slices at full speed (04.11.2026, screens)
    src/Incubation.h
    src/VideoEnhance.h   src/VideoEnhance.cpp
    src/D3D11VideoSink.h src/D3D11VideoSink.cpp
    src/ProgressStore.h  src/ProgressStore.cpp
    src/Streams.h
    src/RemoteRelay.h
    src/DebugRelay.h
    # What a UI STALL was blocked on: a watcher thread samples the GUI thread's stack during the stall
    # (Android; no-ops elsewhere) — tests/stall_sampler, tools/symbolize_stall.
    src/StallSampler.h   src/StallSampler.cpp
    src/Updater.h
    src/TvBridge.h       src/TvBridge.cpp
    src/MicProbe.h       src/MicProbe.cpp
    src/Haiku.h          src/Haiku.cpp
    # Трой doing without saying: the player's commands (VoiceMedia) and the scenes an agent's plain
    # «Готово, …» becomes (VoiceScene) — pure text logic, unit-tested by the standalone tests/voice_media.
    src/VoiceMedia.h     src/VoiceMedia.cpp
    src/VoiceScene.h     src/VoiceScene.cpp
    # Kids mode by voice (docs/27-kids-mode.md, stage 5): its phrases, whose voice may leave it, which kids title
    # answers «включи …» — tests/voice_media (tst_voice_kids).
    src/VoiceKids.h      src/VoiceKids.cpp
    src/Launcher.h       src/Launcher.cpp
    src/ScreenAwake.h    src/ScreenAwake.cpp
    src/QtHttpClient.h
    src/UmediaDirect.h   src/UmediaDirect.cpp
    src/YouTubeApi.h
    src/VideoCaps.h
    # DIRECT MODE: the TV falls back to talking to umedia.click itself when the gateway is down.
    # These two are compiled straight out of core/ — NOT copied. core/domain.h states the intent
    # ("Plain std C++ so core/ can be linked by the Qt client…") and the pair depends on nothing but
    # the standard library plus the IHttpClient port, which src/QtHttpClient.h implements over
    # QNetworkAccessManager. Linking the whole ump_core target instead would drag in the gateway's
    # json/httplib-facing pieces for no gain; these are the only two direct mode needs.
    ../core/sources/UmediaAdapter.cpp
    ../core/sources/UmediaXml.cpp
)
include(../cmake/BuildIdentity.cmake)
ump_build_identity(umediaplus_client client-qt)


if(UMP_VLC4)
    target_compile_definitions(umediaplus_client PRIVATE UMP_VLC4=1)
endif()

# NVIDIA RTX video-enhancement path is D3D11 (Windows-only). VideoEnhance probes the GPU via DXGI.
if(WIN32)
    target_link_libraries(umediaplus_client PRIVATE dxgi)
endif()

# The GPU render/VSR path (docs/19-adr-0004) uses D3D11 + Qt RHI native-texture interop. The latter
# needs Qt's private headers (rhi/qrhi.h, qsgplaintexture_p.h). Only the Windows libVLC-4.x build.
if(WIN32 AND UMP_VLC4)
    find_package(Qt6 REQUIRED COMPONENTS GuiPrivate QuickPrivate)
    target_link_libraries(umediaplus_client PRIVATE
        d3d11 dxguid Qt6::GuiPrivate Qt6::QuickPrivate)
endif()

# Theme is a QML-file singleton.
set_source_files_properties(qml/Theme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)

qt_add_qml_module(umediaplus_client
    URI App
    VERSION 1.0
    QML_FILES
        qml/Theme.qml
        qml/Dpad.qml
        qml/Main.qml
        qml/components/GatewaySetup.qml
        qml/components/UMark.qml
        qml/components/Logo.qml
        qml/components/ArtRect.qml
        qml/components/Glyph.qml
        qml/components/FocusRing.qml
        qml/components/RatingPill.qml
        qml/components/ProgressBar.qml
        qml/components/Btn.qml
        qml/components/Poster.qml
        qml/components/PosterStrip.qml
        qml/components/ContinueCard.qml
        qml/components/ContinueStrip.qml
        qml/components/SelectChip.qml
        qml/components/Menu.qml
        qml/components/Toggle.qml
        qml/components/Shelf.qml
        qml/components/SettingRow.qml
        qml/components/RemoteHint.qml
        qml/components/SearchCard.qml
        qml/components/KeyboardPane.qml
        qml/components/Screensaver.qml
        qml/components/YtCard.qml
        qml/components/YtStrip.qml
        qml/components/YtGrid.qml
        qml/components/YtLazyGrid.qml
        qml/components/YouTubeFeed.qml
        qml/components/YouTubePlayerPanel.qml
        qml/components/SaverWeather.qml
        qml/components/HomeNotices.qml
        qml/components/SaverNext.qml
        qml/components/PinPad.qml
        qml/components/ShelfSettings.qml
        qml/components/WidePlaybackList.qml
        qml/components/IdentityReview.qml
        qml/components/KidsEpisodes.qml
        qml/components/KidsTimePreview.qml
        qml/components/HoldMenu.qml
        qml/components/ProfileMenu.qml
        qml/components/KidsAnswer.qml
        qml/components/KidsFox.qml
        qml/components/KidsReport.qml
        qml/screens/KidsHome.qml
        qml/screens/KidsTitleScreen.qml
        qml/screens/KidsCurateScreen.qml
        qml/screens/KidsSettingsScreen.qml
        qml/screens/HomeScreen.qml
        qml/screens/TitleScreen.qml
        qml/screens/PlayerScreen.qml
        qml/screens/MusicPlayerScreen.qml
        qml/screens/MusicAlbumScreen.qml
        qml/screens/MusicMeta.js
        qml/screens/SearchOverlay.qml
        qml/screens/SearchNav.js
        qml/screens/YouTubePages.js
        qml/screens/SettingsScreen.qml
        qml/screens/ShowScreen.qml
        qml/screens/PhotoGallery.qml
        qml/screens/WeatherScreen.qml
        qml/screens/YouTubeScreen.qml
        qml/screens/YouTubeChannelScreen.qml
        qml/screens/YouTubePlaylistScreen.qml
        qml/screens/WantedScreen.qml
)

option(UMP_BUILD_UI_CHECKS "Include the offscreen Qt release fixture" OFF)
if(UMP_BUILD_UI_CHECKS)
    target_compile_definitions(umediaplus_client PRIVATE UMP_BUILD_UI_CHECKS=1)
    target_sources(umediaplus_client PRIVATE tests/release/ReleaseObserver.h)
    if(WIN32)
        target_link_libraries(umediaplus_client PRIVATE psapi)
    endif()
    set_source_files_properties(tests/release/ReleaseCheck.qml PROPERTIES QT_RESOURCE_ALIAS ReleaseCheck.qml)
    qt_target_qml_sources(umediaplus_client QML_FILES tests/release/ReleaseCheck.qml)
endif()

qt_add_resources(umediaplus_client "assets"
    PREFIX "/"
    FILES
        assets/fonts/Manrope.ttf
        assets/tmdb.png
        assets/noise.png
        assets/air-fryer-ready.png
        assets/catalog.json
        assets/appicon.png
        assets/standby.mp4
)
# NB: the running-app/taskbar/Alt-Tab icon is set via QGuiApplication::setWindowIcon(appicon.png).
# A Windows .rc for the Explorer file-icon is intentionally omitted — windres can't preprocess the
# target's include dirs because the source path contains a space ("Smart Home").

target_include_directories(umediaplus_client PRIVATE
    "${VLC_SDK}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_BINARY_DIR}"
    # …so the direct-mode sources resolve their own "ports/IHttpClient.h" / "sources/UmediaXml.h"
    # includes exactly as they do in the gateway build.
    "${CMAKE_CURRENT_SOURCE_DIR}/../core"
)
target_link_libraries(umediaplus_client PRIVATE
    Qt6::Quick Qt6::Gui Qt6::Qml Qt6::Network)
# GlyphIcon parses Theme.glyphs with Qt Quick's own SVG path parser (the one PathSvg used): a private header.
find_package(Qt6 REQUIRED COMPONENTS QuickPrivate)
target_link_libraries(umediaplus_client PRIVATE Qt6::QuickPrivate)

# libVLC link target differs by platform. Windows links the vendored import lib (+ copies the DLLs
# below). Android links the staged libVLC-Android .so for the current ABI (from the libvlc-all AAR;
# the "all" build statically links the plugins into libvlc.so, so no plugin dir is needed) and bundles
# it into the APK via QT_ANDROID_EXTRA_LIBS. The C API headers (${VLC_SDK}/include) are shared.
if(ANDROID)
    # The I420 fast path (src/YuvVideoNode.h) uploads raw R8 planes via the QRhi API (rhi/qrhi.h needs
    # GuiPrivate include dirs) and ships qsb-compiled YUV→RGB shaders (shaders/yuv.{vert,frag}).
    find_package(Qt6 REQUIRED COMPONENTS ShaderTools GuiPrivate QuickPrivate)
    target_link_libraries(umediaplus_client PRIVATE Qt6::GuiPrivate Qt6::QuickPrivate)
    # Media3/ExoPlayer engine, C++ side (JNI wrapper around org.umediaplus.UmpExoPlayer). Android
    # only: the desktop compiles nothing of it and keeps playing through libVLC. The Java side and
    # its Media3 dependency come in through android/ (src/org/umediaplus + build.gradle); all calls
    # are JNI by name, so this compiles and links without them — at runtime a package built without
    # the Java engine simply reports it unavailable and plays everything through libVLC.
    target_sources(umediaplus_client PRIVATE src/ExoEngine.h src/ExoEngine.cpp)
    # BATCHABLE is mandatory for Qt Quick materials: the scene-graph renderer asks for the batchable
    # vertex-shader variant, and without it the pipeline fails ("No GLSL shader code found") → black video.
    qt6_add_shaders(umediaplus_client "ump_yuv_shaders"
        BATCHABLE
        PREFIX "/shaders"
        BASE shaders
        FILES shaders/yuv.vert shaders/yuv.frag)
    set(VLC_ANDROID_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/vlc-android/${CMAKE_ANDROID_ARCH_ABI}")
    if(NOT EXISTS "${VLC_ANDROID_DIR}/libvlc.so")
        message(FATAL_ERROR "libVLC-Android .so missing for ABI ${CMAKE_ANDROID_ARCH_ABI} at ${VLC_ANDROID_DIR}")
    endif()
    target_link_libraries(umediaplus_client PRIVATE "${VLC_ANDROID_DIR}/libvlc.so")
    # Bundle libvlc.so via QT_ANDROID_EXTRA_LIBS (Qt's QtLoader eager-loads everything listed here at
    # app startup — fine for libvlc.so's plain C API). libvlcjni.so must NOT go through that path: its
    # JNI_OnLoad expects the AAR's Java classes (org.videolan.libvlc.*), which we never bundle (we call
    # libVLC's C API directly, per docs/17 — the JNI wrapper classes aren't needed for that). An eager
    # load aborts the whole process at startup with a fatal JNI error (ClassNotFoundException pending at
    # NewGlobalRef), before any UI even shows. Instead, stage it under the package source dir's
    # libs/<ABI>/ passthrough, which androiddeployqt packages into the APK WITHOUT registering it for
    # auto-load — so the lazy `System.loadLibrary("vlcjni")` in VlcVideoItem::ensurePlayer() (which
    # already tolerates its own failure) is the only thing that ever loads it, and only right before a
    # video actually plays.
    # OpenSSL 3 for Qt's TLS backend (KDAB android_openssl prebuilts, third_party/android_openssl).
    # Qt for Android does NOT ship it: without these two the APK had only the plugin
    # (libplugins_tls_qopensslbackend) and every https:// request on the TV died with
    # "Failed to load libssl/libcrypto" / "TLS initialization failed" — all covers in direct mode
    # went blank (tv_debug.log, 22.09.2026 21:37). Qt 6.5+ looks for the *_3.so names.
    set(UMP_OPENSSL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/android_openssl/${CMAKE_ANDROID_ARCH_ABI}")
    set(UMP_OPENSSL_LIBS "")
    if(EXISTS "${UMP_OPENSSL_DIR}/libcrypto_3.so" AND EXISTS "${UMP_OPENSSL_DIR}/libssl_3.so")
        set(UMP_OPENSSL_LIBS "${UMP_OPENSSL_DIR}/libcrypto_3.so" "${UMP_OPENSSL_DIR}/libssl_3.so")
    else()
        message(WARNING "OpenSSL for ${CMAKE_ANDROID_ARCH_ABI} missing at ${UMP_OPENSSL_DIR} — https will not work on the device")
    endif()
    set_property(TARGET umediaplus_client PROPERTY QT_ANDROID_EXTRA_LIBS
        "${VLC_ANDROID_DIR}/libvlc.so" ${UMP_OPENSSL_LIBS})
    set(VLCJNI_LIBS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/android/libs/${CMAKE_ANDROID_ARCH_ABI}")
    file(MAKE_DIRECTORY "${VLCJNI_LIBS_DIR}")
    file(COPY "${VLC_ANDROID_DIR}/libvlcjni.so" DESTINATION "${VLCJNI_LIBS_DIR}")
    # Android-TV overlay: client-qt/android/ holds a manifest based on Qt 6.11's own template plus the
    # leanback bits (LEANBACK_LAUNCHER category + banner + leanback/touchscreen not-required) and the
    # banner drawable, so the same APK installs on a phone AND lands on the Android-TV home row.
    set_property(TARGET umediaplus_client PROPERTY
        QT_ANDROID_PACKAGE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/android")
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/../Design/troy-live.html"
                   "${CMAKE_CURRENT_BINARY_DIR}/troy-assets/troy-live.html" COPYONLY)
    # Qt 6.11 requires minSdk >= 28; the emulator image is android-36.
    set_property(TARGET umediaplus_client PROPERTY QT_ANDROID_PACKAGE_NAME "org.umediaplus.tv")
    set_property(TARGET umediaplus_client PROPERTY QT_ANDROID_MIN_SDK_VERSION 28)
    set_property(TARGET umediaplus_client PROPERTY QT_ANDROID_TARGET_SDK_VERSION 34)
    # Without these two androiddeployqt substitutes its default "1" into the manifest placeholders,
    # so every build ever produced claimed to be version 1 and Android had no way to tell them apart.
    set_property(TARGET umediaplus_client PROPERTY QT_ANDROID_VERSION_CODE ${UMP_VERSION_CODE})
    set_property(TARGET umediaplus_client PROPERTY QT_ANDROID_VERSION_NAME ${UMP_VERSION_NAME})
    # Plugins the TV never uses (03.11.2026, startup): Qt's loader dlopens, at every start, each Qt library any
    # packaged plugin needs — the QML debugger's 13 qmltooling plugins pulled in Qt Quick 3D Utils, the SVG ones
    # Qt Svg; no image here is SVG, GIF or ICO (covers are JPEG/PNG).
    qt_import_plugins(umediaplus_client
        EXCLUDE_BY_TYPE qmltooling iconengines
        EXCLUDE Qt6::QSvgPlugin Qt6::QGifPlugin Qt6::QICOPlugin)
else()
    target_link_libraries(umediaplus_client PRIVATE "${VLC_SDK}/lib/libvlc.dll.a")
endif()

# Windows: drop libVLC's DLLs next to the exe. (No-op on Android, where the .so is packaged above.)
if(WIN32)
    add_custom_command(TARGET umediaplus_client POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${VLC_DIR}/libvlc.dll" "${VLC_DIR}/libvlccore.dll"
            "$<TARGET_FILE_DIR:umediaplus_client>"
        VERBATIM)
endif()
