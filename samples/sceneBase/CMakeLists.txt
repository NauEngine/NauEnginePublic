set(TargetName SceneBaseSample)

nau_collect_files(Sources
    DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}
    RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}
    MASK "*.cpp" "*.h"
    EXCLUDE "^tests/"
)

if(NOT NAU_ENABLE_MGPU)
  list(FILTER Sources EXCLUDE REGEX "^sample_components/mgpu_toggle[.](cpp|h)$")
endif()

add_executable(${TargetName}
    ${Sources}
)

target_link_libraries(${TargetName} PRIVATE
    SampleCommonLib
    Animation
    Physics
    Graphics
    VFX
)

if(NAU_ENABLE_MGPU)
  target_link_libraries(${TargetName} PRIVATE MgpuPlasmaSample)
  target_compile_definitions(${TargetName} PRIVATE NAU_ENABLE_MGPU=1)
endif()

target_precompile_headers(${TargetName} PRIVATE pch.h)
target_include_directories(${TargetName} PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/content/shaders/include)

if(NOT NauSDKLibraries)
  file(GLOB_RECURSE SceneBaseShaderSources CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/content/shaders/src/*.hlsl"
    "${CMAKE_CURRENT_SOURCE_DIR}/content/shaders/include/*.hlsli"
    "${CMAKE_CURRENT_SOURCE_DIR}/content/shaders/meta/*.blk"
  )
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${SceneBaseShaderSources})
  file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/content/shaders DESTINATION ${CMAKE_CURRENT_SOURCE_DIR}/resources)

  nau_add_default_shaders(${TargetName} content shaders
    INCLUDES
    ${CMAKE_CURRENT_SOURCE_DIR}/../../engine/core/modules/render/include/nau/shaders
  )
  nau_add_default_shaders(${TargetName} resources shaders
    INCLUDES
    ${CMAKE_CURRENT_SOURCE_DIR}/../../engine/core/modules/render/include/nau/shaders
  )
endif()

nau_collect_files(SourcesMaterials
    DIRECTORIES content/materials
    MASK  "*.json"
    EXCLUDE
    "/platform/.*"
)
source_group(shaders/materials FILES ${SourcesMaterials})
target_sources(${TargetName} PRIVATE ${SourcesMaterials})

nau_target_link_modules(${TargetName}
    PlatformApp
    Animation
    CoreScene
    CoreAssets
    GraphicsAssets
    DebugRenderer
    CoreAssetFormats
    CoreInput
    Graphics
    Physics
    PhysicsJolt
    VFX
)

if(NauSDKLibraries)
  target_link_directories(inputDemo PUBLIC ${NauSDKLibraries})
endif()

nau_add_compile_options(${TargetName})

source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR} FILES ${Sources})

set_target_properties(${TargetName} PROPERTIES
    FOLDER "${NauEngineFolder}/samples"
)

if(WIN32)
  option(NAU_TEST_CAMERA_PREVIEW_DX12 "Build the camera preview regression for a Windows DX12 graphics session" OFF)
  if(NAU_TEST_CAMERA_PREVIEW_DX12)
    if(BUILD_SHARED_LIBS)
      message(FATAL_ERROR "CameraViewportPreviewDX12 requires BUILD_SHARED_LIBS=OFF. Render.dll does not export fast_capture_screen.")
    endif()
    add_subdirectory(tests)
  endif()
endif()
