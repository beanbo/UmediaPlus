# Лицензия и исходники зависимостей

Исходный код публичного клиента Umedia+ распространяется по GNU GPL версии 3. Лицензия входит в репозиторий и архив шлюза. Компоненты третьих сторон сохраняют свои лицензии. [GNU GPLv3](../LICENSE)

| Компонент выпуска | Версия и исходники |
|---|---|
| Qt Core, Gui, Network, Qml, Quick и Controls | 6.7.3, [архив Qt с исходниками модулей](https://download.qt.io/archive/qt/6.7/6.7.3/submodules/) |
| Java-мост Qt Android | Вызов setDefaultFocusHighlightEnabled защищён проверкой API. [Исходник QtWindow](https://github.com/qt/qtbase/blob/v6.7.3/src/android/jar/src/org/qtproject/qt/android/QtWindow.java) · [Сценарий сборки моста](https://github.com/beanbo/UmediaPlus/blob/android6/tools/patch-qt-android6.py) |
| libVLC для Android | org.videolan.android:libvlc-all:3.6.0, [релиз VLC Android с рецептами сборки](https://code.videolan.org/videolan/vlc-android/-/tree/3.6.0), [артефакты Maven](https://repo.maven.apache.org/maven2/org/videolan/android/libvlc-all/3.6.0/) |
| VLC public SDK headers | VLC 3.0.21, [исходники и лицензии VideoLAN](https://download.videolan.org/pub/videolan/vlc/3.0.21/) |
| AndroidX Media3 и AndroidX Core | Media3 1.11.1 и Core 1.17.0, [Media3](https://github.com/androidx/media/tree/1.11.1), [AndroidX](https://android.googlesource.com/platform/frameworks/support/) |
| NextLib и FFmpeg | nextlib-media3ext 1.11.1-0.16.0, GPLv3. В теге есть исходники библиотеки, привязка FFmpeg и инструкции сборки. [NextLib](https://github.com/anilbeesetti/nextlib/tree/v1.11.1-0.16.0) |
| OpenSSL для Qt/Android | Библиотеки KDAB. Версии и сценарии сборки привязаны к [коммиту KDAB/android_openssl](https://github.com/KDAB/android_openssl/tree/b71f1470962019bd89534a2919f5925f93bc5779). |
| cpp-httplib и nlohmann/json | 0.46.1 и 3.12.0, MIT. Заголовки с указанием авторства находятся в третьесторонних зависимостях. [cpp-httplib](https://github.com/yhirose/cpp-httplib/tree/v0.46.1) · [JSON for Modern C++](https://github.com/nlohmann/json/tree/v3.12.0) |
| Manrope | SIL Open Font License. [Текст лицензии и авторство](../licenses/Manrope-OFL.txt) |
| Three.js | MIT. Авторство и уведомление сохранены в исходнике сцены. [Three.js](https://github.com/mrdoob/three.js) |
| MinGW-w64 и GCC runtime для Windows | MinGW 13.1.0 из Qt Tools, [исходники GCC 13.1](https://ftp.gnu.org/gnu/gcc/gcc-13.1.0/) и [MinGW-w64](https://www.mingw-w64.org/downloads/) |
| Дополнения YouTube и подготовка серий | По выбору пользователя загружаются [yt-dlp 2026.11.23](https://github.com/yt-dlp/yt-dlp/tree/2026.11.23), [Deno 2.9.8](https://github.com/denoland/deno/tree/v2.9.8) и [PyAV 18.1.0](https://pypi.org/project/av/18.1.0/). |

TMDB и логотип TMDB принадлежат их владельцам. This product uses the TMDB API but is not endorsed or certified by TMDB. [TMDB](https://www.themoviedb.org/)
