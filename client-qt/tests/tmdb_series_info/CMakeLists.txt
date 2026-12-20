# Unit tests for Tmdb spoiler-free series synopsis and trailer ranking helpers.
cmake_minimum_required(VERSION 3.24)
project(tst_tmdb_series_info LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Network Qml Test)

set(UMP_CLIENT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(UMP_CLIENT_SRC "${UMP_CLIENT_DIR}/src")

set(VLC_DIR "")
set(UMP_DEFAULT_SERVER_IP "")
set(UMP_DEFAULT_USE_GATEWAY_INT 0)
set(UMP_DEBUG_TOOLS_INT 0)
set(UMP_VERSION_CODE 1)
set(UMP_VERSION_NAME "test")
set(UMP_TMDB_RELAY_DEFAULT "")
configure_file("${UMP_CLIENT_DIR}/config.h.in" "${CMAKE_CURRENT_BINARY_DIR}/config.h" @ONLY)

add_executable(tst_tmdb_series_info
    tst_tmdb_series_info.cpp
    ${UMP_CLIENT_SRC}/Tmdb.h
    ${UMP_CLIENT_SRC}/Tmdb.cpp
)
target_include_directories(tst_tmdb_series_info PRIVATE "${UMP_CLIENT_SRC}" "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_tmdb_series_info PRIVATE Qt6::Core Qt6::Network Qt6::Qml Qt6::Test)

enable_testing()
add_test(NAME tst_tmdb_series_info COMMAND tst_tmdb_series_info)
