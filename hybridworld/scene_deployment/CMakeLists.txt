# InRealm2 SL Hybrid Viewer - Native Scene Deployment Module
# Integrate into indra/newview/CMakeLists.txt via add_subdirectory(hybridworld/scene_deployment)

add_library(hybridworld_scene_deployment STATIC
    inrealm_deployment_types.h
    inrealm_glb_scene_planner.h
    inrealm_glb_scene_planner.cpp
    inrealm_sl_deployment_processor.h
    inrealm_sl_deployment_processor.cpp
)

target_include_directories(hybridworld_scene_deployment
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_SOURCE_DIR}/llprimitive
        ${CMAKE_SOURCE_DIR}/llcommon
        ${CMAKE_SOURCE_DIR}/llmath
        ${CMAKE_SOURCE_DIR}/newview
)

target_link_libraries(hybridworld_scene_deployment
    PUBLIC
        llcommon
        llmath
        llprimitive
        ll::boost
        ll::openssl
)

target_compile_features(hybridworld_scene_deployment PUBLIC cxx_std_20)
