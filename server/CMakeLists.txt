# Headless PC-gateway server: cpp-httplib (header-only) over the Qt-independent
# ump_core. Built from the repo-root CMakeLists via add_subdirectory(server).
add_executable(ump_server main.cpp)
option(UMP_MEDIA_IO_FIXTURE "Enable the Windows mid-read storage test fixture" OFF)
if(UMP_MEDIA_IO_FIXTURE AND WIN32)
    target_compile_definitions(ump_server PRIVATE UMP_MEDIA_IO_FIXTURE=1)
endif()
include(../cmake/BuildIdentity.cmake)
ump_build_identity(ump_server server)

target_compile_features(ump_server PRIVATE cxx_std_20)

target_link_libraries(ump_server PRIVATE ump_core)

target_include_directories(ump_server PRIVATE
    ${CMAKE_SOURCE_DIR}/third_party
    ${CMAKE_SOURCE_DIR}/third_party/httplib)

# An idle kept-alive connection is polled for "server stopping" every this many microseconds while it
# waits for the client's next request (data wakes it at once either way). httplib's 10 ms meant 100
# wakeups a second per idle connection; 250 ms only bounds how long a stop waits for them (perf 03.11.2026).
target_compile_definitions(ump_server PRIVATE CPPHTTPLIB_KEEPALIVE_TIMEOUT_CHECK_INTERVAL_USECOND=250000)

# NOTE: HTTPS downloads are NOT enabled. cpp-httplib 0.46 (vendored) hard-requires OpenSSL >= 3.0, but
# the bundled MinGW toolchain only ships OpenSSL 1.1.1 (C:/Qt/Tools/mingw1310_64/opt). With Archive.org
# removed, every resolvable source is plain http (umedia / TorrServer / local), so there is no https
# source to download anyway. Revisit if an https source is added AND an OpenSSL 3.x build is available.

# cpp-httplib needs Winsock on Windows. WinHTTP: the keep-alive HTTPS client behind CurlHttpClient
# (server/WinHttpClient.h, perf audit P8).
if(WIN32)
    target_link_libraries(ump_server PRIVATE ws2_32 winhttp psapi)   # psapi: memMark (UMP_MEM_TRACE)
endif()

# zlib for server/Gunzip.h (the TMDB relay answers gzip even unasked). The MinGW toolchain ships it
# in its default include/lib paths; elsewhere use a found ZLIB, or build without (UMP_NO_ZLIB: a
# compressed body is then simply unreadable, as before).
if(MINGW)
    target_compile_options(ump_server PRIVATE -Wa,-mbig-obj)
    target_link_libraries(ump_server PRIVATE z)
else()
    find_package(ZLIB QUIET)
    if(ZLIB_FOUND)
        target_link_libraries(ump_server PRIVATE ZLIB::ZLIB)
    else()
        target_compile_definitions(ump_server PRIVATE UMP_NO_ZLIB)
    endif()
endif()
