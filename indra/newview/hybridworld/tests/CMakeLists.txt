cmake_minimum_required(VERSION 3.20)
project(HybridWorldStandaloneTests LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(hybridworld_core STATIC
    ../hybridworld_state.cpp
    ../hybridworld_vegetation.cpp
    ../hybridworld_render_adapter.cpp
    ../hybridworld_scene.cpp
    ../hybridworld_scene_package.cpp
    ../hybridworld_presentation_adapter.cpp
    ../hybridworld_input_router.cpp
    ../hybridworld_character_controller.cpp
    ../hybridworld_sync_protocol.cpp
    ../hybridworld_sync_client.cpp
    ../hybridworld_controller.cpp
    hybridworld_runtime_api_standalone.cpp
    hybridworld_runtime_websocket_standalone.cpp
)

target_compile_definitions(hybridworld_core PUBLIC HYBRIDWORLD_STANDALONE=1)
target_include_directories(hybridworld_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
if (WIN32)
    target_link_libraries(hybridworld_core PUBLIC ws2_32)
endif()

add_executable(test_hybridworld test_hybridworld.cpp)
target_link_libraries(test_hybridworld PRIVATE hybridworld_core)
target_compile_definitions(test_hybridworld PRIVATE
    HYBRIDWORLD_TEST_GLTF_PATH="${CMAKE_CURRENT_SOURCE_DIR}/test_room.gltf"
)

add_executable(test_scene_package test_scene_package.cpp)
target_link_libraries(test_scene_package PRIVATE hybridworld_core)

add_executable(test_cpp_sync_client test_cpp_sync_client.cpp)
target_link_libraries(test_cpp_sync_client PRIVATE hybridworld_core)

add_executable(test_hybridworld_vegetation test_hybridworld_vegetation.cpp)
target_link_libraries(test_hybridworld_vegetation PRIVATE hybridworld_core)

enable_testing()
add_test(NAME HybridWorldCoreTests COMMAND test_hybridworld)
add_test(NAME HybridWorldScenePackageTests COMMAND test_scene_package)
add_test(NAME HybridWorldVegetationTests COMMAND test_hybridworld_vegetation)
