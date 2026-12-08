# The module is built on request only (root option NAU_ENABLE_MGPU).
if(NOT NAU_ENABLE_MGPU)
  return()
endif()

set(TargetName Mgpu)

set(PlasmaShader ${CMAKE_CURRENT_SOURCE_DIR}/src/bridge/generate_plasma.hlsl)
set(PlasmaBytecode ${CMAKE_CURRENT_BINARY_DIR}/mgpu_plasma_bytecode.h)
set(Dxc ${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/tools/directx-dxc/dxc.exe)
add_custom_command(
  OUTPUT ${PlasmaBytecode}
  COMMAND ${Dxc} -T cs_6_0 -E GeneratePlasma -O3 -Fh ${PlasmaBytecode} -Vn g_mgpuPlasmaBytecode ${PlasmaShader}
  DEPENDS ${PlasmaShader} ${Dxc}
  VERBATIM
)

nau_collect_files(Sources
  DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/src
  RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}

  MASK "*.cpp" "*.h"
)

nau_collect_files(PublicHeaders
  DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/include
  RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}

  MASK "*.h"
)

nau_add_module(${TargetName}
  SOURCES ${Sources} ${PublicHeaders} ${PlasmaBytecode}
  FOLDER "${NauEngineFolder}/core/modules"
  EXPORT_AS_LIBRARY
)

target_link_libraries(${TargetName} PRIVATE
  Render
  d3d12
  dxgi
)

# Makes nau/mgpu/bridge/mgpu_bridge.h declare the bridge itself instead of the inline stubs.
target_compile_definitions(${TargetName} PUBLIC NAU_ENABLE_MGPU=1)

target_include_directories(${TargetName} PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:$<INSTALL_PREFIX>/include/core/modules/mgpu/include>
)

target_include_directories(${TargetName} PRIVATE
  ${CMAKE_CURRENT_BINARY_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR}/../render/src
)

source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR}/src PREFIX Source FILES ${Sources})
source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR}/include PREFIX Headers FILES ${PublicHeaders})

install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/include
    DESTINATION ${CMAKE_INSTALL_PREFIX}/include/core/modules/mgpu
    FILES_MATCHING
      PATTERN "*.h"
)

nau_install(${TargetName} core)

# Console check of the transfer between two adapters.
if(NAU_CORE_SAMPLES)
  add_subdirectory(samples/bridge_transfer_test)
endif()
