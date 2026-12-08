set(PlasmaShader ${CMAKE_CURRENT_SOURCE_DIR}/generate_plasma.hlsl)
set(PlasmaBytecode ${CMAKE_CURRENT_BINARY_DIR}/mgpu_plasma_bytecode.h)
set(Dxc ${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/tools/directx-dxc/dxc.exe)
add_custom_command(
  OUTPUT ${PlasmaBytecode}
  COMMAND ${Dxc} -T cs_6_0 -E GeneratePlasma -O3 -Fh ${PlasmaBytecode} -Vn g_mgpuPlasmaBytecode ${PlasmaShader}
  DEPENDS ${PlasmaShader} ${Dxc}
  VERBATIM
)

add_library(MgpuPlasmaSample STATIC plasma_pass.cpp plasma_pass.h ${PlasmaBytecode})
target_link_libraries(MgpuPlasmaSample PUBLIC Mgpu)
target_include_directories(MgpuPlasmaSample PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(MgpuPlasmaSample PRIVATE ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../../../render/src)
nau_add_compile_options(MgpuPlasmaSample)
set_target_properties(MgpuPlasmaSample PROPERTIES FOLDER "${NauEngineFolder}/samples")
