# Console check of the Mgpu transfer bridge outside the engine. Needs two hardware adapters.
# Exit code: 0 when every transfer matched, 1 on a mismatch or an error, 2 when the bridge could not start.
set(TargetName MgpuBridgeTransferTest)

add_executable(${TargetName} main.cpp)

target_link_libraries(${TargetName} PRIVATE MgpuPlasmaSample d3d12 dxgi)

nau_add_compile_options(${TargetName})

set_target_properties(${TargetName} PROPERTIES
  FOLDER "${NauEngineFolder}/core/modules"
  VS_DEBUGGER_WORKING_DIRECTORY "$<TARGET_FILE_DIR:${TargetName}>"
)
