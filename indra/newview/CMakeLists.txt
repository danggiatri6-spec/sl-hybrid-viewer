# -*- cmake -*-

project(viewer)

include(00-Common)
# DON'T move Linking.cmake to its place in the alphabetized list below: it
# sets variables on which the 3p .cmake files depend.
include(Linking)

include(Boost)
include(bugsplat)
include(BuildPackagesInfo)
# Luau isn't an autobuild package, so stage its license separately.
file(MAKE_DIRECTORY "${AUTOBUILD_INSTALL_DIR}/LICENSES")
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/luau.txt" "${AUTOBUILD_INSTALL_DIR}/LICENSES/luau.txt" COPYONLY)
include(BuildVersion)
include(CMakeCopyIfDifferent)
include(CubemapToEquirectangularJS)
include(DragDrop)
if (USE_DISCORD)
  include(Discord)
endif ()
include(EXPAT)
include(Hunspell)
include(JPEGEncoderBasic)
include(LLAppearance)
include(LLAudio)
include(LLCA)
include(LLCommon)
include(LLCoreHttp)
include(LLImage)
include(LLKDU)
include(LLPhysicsExtensions)
include(LLPrimitive)
include(LLWindow)
include(NDOF)
include(NVAPI)
include(OPENAL)
include(OpenGL)
include(OpenSSL)
include(OpenXR)
include(PNG)
include(TemplateCheck)
include(TinyEXR)
include(ThreeJS)
include(Tracy)
include(UI)
include(Velopack)
include(ViewerMiscLibs)
include(ViewerManager)
include(VisualLeakDetector)
include(ZLIBNG)
include(LLPrimitive)

if (HAVOK)
   # When using HAVOK_TPV, the library is precompiled, so no need for this

   # Stub and probably havok lib itself is a hack, autobuild loads a 3p that is really a source tarball
   # which includes a CMakeList.txt and then this whole source tree gets pushed into out build ... :/
   # To make matters worse there is a internal assumption about the structure of the viewers CMake layout,
   # which means we need to duct tape this togther ...

   add_subdirectory(${LLPHYSICSEXTENSIONS_SRC_DIR} llphysicsextensions)
   if (NOT "${LLPHYSICSEXTENSIONS_STUB_DIR}" STREQUAL "")
      # for darwin universal builds we need both real llphysicsextensions and the stub for aarch64 fallback
      # this will only be set when HAVOK is ON, otherwise the normal stub fallback will be in effect
      add_subdirectory(${LLPHYSICSEXTENSIONS_STUB_DIR} llphysicsextensionsstub)
   endif()

   # Another hack that works with newer cmake versions:
   cmake_policy( SET CMP0079 NEW)
   if( TARGET llphysicsextensionsstub )
      target_link_libraries(llphysicsextensionsstub llcommon llmath)
   endif()
   if( TARGET llphysicsextensions )
      target_link_libraries(llphysicsextensions llrender )
      if (DARWIN)
        target_compile_options( llphysicsextensions  PRIVATE -Wno-unused-local-typedef)
      endif (DARWIN)
   endif()
endif ()

configure_file(llversioninfovars.h.in llversioninfovars.h @ONLY)

set(viewer_SOURCE_FILES
    gltfscenemanager.cpp
    hybridworld/hybridworld_object.cpp
    hybridworld/hybridworld_state.cpp
    hybridworld/hybridworld_render_adapter.cpp
    hybridworld/hybridworld_scene.cpp
    hybridworld/hybridworld_scene_package.cpp
    hybridworld/hybridworld_presentation_adapter.cpp
    hybridworld/hybridworld_input_router.cpp
    hybridworld/hybridworld_character_controller.cpp
    hybridworld/hybridworld_runtime_api.cpp
    hybridworld/hybridworld_scene_delivery.cpp
    hybridworld/hybridworld_runtime_websocket.cpp
    hybridworld/hybridworld_sync_protocol.cpp
    hybridworld/hybridworld_sync_client.cpp
    hybridworld/hybridworld_controller.cpp
    hybridworld/hybridworld_viewer_bridge.cpp