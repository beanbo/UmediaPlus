cmake_minimum_required(VERSION 3.24)
project(UmediaPlus LANGUAGES CXX)

# Monorepo top level.
#   core/      Qt-independent C++ domain + catalog + progress (linked by all)
#   server/    headless PC-gateway (cpp-httplib over core)
#   tests/     Catch2 unit tests for core
#   client-qt/ Qt 6 / QML UI client (links libVLC; needs Qt6)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(UMP_BUILD_CLIENT "Build the Qt 6 / QML client (needs Qt6)" ON)
option(UMP_BUILD_SERVER "Build the headless PC-gateway server"     ON)
option(UMP_BUILD_TESTS  "Build core unit tests"                    OFF)

add_subdirectory(core)

if(UMP_BUILD_SERVER)
    add_subdirectory(server)
endif()
if(UMP_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
if(UMP_BUILD_CLIENT)
    add_subdirectory(client-qt)
endif()
