# InRealm Mode Module for Second Life Hybrid Viewer
include(TinyGLTF)

add_library(hybridworld_inrealm_mode STATIC
    inrealm_mode_types.h
    inrealm_parcel_filter.h
    inrealm_parcel_filter.cpp
    inrealm_terrain_renderer.h
    inrealm_terrain_renderer.cpp
    inrealm_water_renderer.h
    inrealm_water_renderer.cpp
    inrealm_scene_builder.h
    inrealm_scene_builder.cpp
    inrealm_mode_controller.h
    inrealm_mode_controller.cpp
    inrealm_asset_loader.h
    inrealm_asset_loader.cpp
    inrealm_imago_decor_client.h
    inrealm_imago_decor_client.cpp
    inrealm_sl_host_bridge.h
    inrealm_sl_host_bridge.cpp
    inrealm_portrait_controller.h
    inrealm_portrait_controller.cpp
)

target_include_directories(hybridworld_inrealm_mode
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${TINYGLTF_INCLUDE_DIR}
        ${CMAKE_SOURCE_DIR}/llcommon
        ${CMAKE_SOURCE_DIR}/llcorehttp
        ${CMAKE_SOURCE_DIR}/llimage
        ${CMAKE_SOURCE_DIR}/llmath
        ${CMAKE_SOURCE_DIR}/llprimitive
        ${CMAKE_SOURCE_DIR}/llrender
        ${CMAKE_SOURCE_DIR}/newview
)

target_link_libraries(hybridworld_inrealm_mode
    PUBLIC
        llaudio
        llappearance
        llcharacter
        llcommon
        llcorehttp
        llfilesystem
        llimage
        llinventory
        lllogin
        llmath
        llmeshoptimizer
        llmessage
        llplugin
        llprimitive
        llrender
        llui
        llwindow
        llxml
        ll::boost
        ll::openssl
        ll::tracy
)

target_compile_features(hybridworld_inrealm_mode PUBLIC cxx_std_20)
target_compile_options(hybridworld_inrealm_mode PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
