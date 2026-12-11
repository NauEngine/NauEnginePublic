# Nau Engine

## Find the implementation and its test

| Area | Source directory | Build target | Check |
|---|---|---|---|
| Math, I/O, async, RTTI, allocators | [Kernel](engine/core/kernel), public headers in `include/nau` and implementations in `src` | `NauKernel` | `test_runtime` for allocators and runtime types, `test_kernel` for math and I/O |
| Application lifecycle and global properties | [Application framework](engine/core/app_framework) | `NauFramework` | `test_app`, e.g. `TestGlobalProperties.ReadPropsFromJson` |
| Scene objects, components and cameras | [Scene module](engine/core/modules/scene) | `CoreScene` | `test_scene`, e.g. `TestCameraManager.SceneCamera` |
| Rendering backend and higher-level graphics | [Render](engine/core/modules/render) and [Graphics](engine/core/modules/graphics) | `Render` or `Graphics` | Run the sample that reproduces the issue. For DX12 camera previews, use the `CameraViewportPreviewDX12` test below. |
| USD prims and property access | [USD proxy](tools/usd_tools/usd_proxy) | `UsdProxy` (DLL build) | Build `test_usd_proxy`. Its CTest name is `UsdProxy`. |

For other subsystems, follow the local `CMakeLists.txt` under `engine/core/modules` to the implementation and test targets. Asset and shader compilers live in `tools`. Use `samples` to exercise changes in a running engine and `project_templates` for files copied into new projects. The editor UI and editor-to-engine bridge live in NauEditorPublic.

## Build on Windows

Run PowerShell from the repository root. Start a fresh clone with `git submodule update --init --recursive`. The VS presets use Visual Studio 2022, MSVC v143, the Windows 10 SDK and a bootstrapped vcpkg at `VCPKG_ROOT`. Use CMake with preset schema 5 support (3.24+) and Python 3.10+ with `cymbal` and `clang`. ECS generation also needs LLVM/libclang.

```powershell
cmake --preset win_vs2022_x64
cmake --build --preset 'VS Debug' --target NauKernel
```

Choose the target that owns the change. The preset above builds static libraries. For USD tools and plugins, configure `win_vs2022_x64_dll` and use the `VS Debug DLL` build preset. For SDK work, install the completed build with `cmake --install build/win_vs2022_x64 --config Debug` (adjust the directory for DLL builds). The top-level CMake file sets the install prefix to `output/`.

For a clean dependency build, choose a new binary directory with `-B` and pass that directory to both `cmake --build` and `ctest --test-dir`.

## Make the change

- Follow [the Core SDK style guide](doc/coding_style_guide.md) and [.clang-format](.clang-format). The core uses C++20 and prefers EASTL. Follow the surrounding API's error and type-query conventions, such as `nau::Result` and Nau RTTI. Compiler RTTI and exceptions default to off.
- After adding, moving or removing a source matched by `nau_collect_files`, rerun configure. Its file glob runs at configure time. For an ECS system, edit the `*.cpp.inl` input. CMake generates the corresponding `*.cpp.gen.es.cpp` in the build tree.

## Verify the affected behavior

Standalone builds enable engine tests with `NAU_CORE_TESTS`. Build the affected test executable before running CTest. This example checks one runtime allocator case in Debug.

```powershell
cmake --build --preset 'VS Debug' --target test_runtime
ctest --test-dir build/win_vs2022_x64 -C Debug -R '^TestAllocator\.StringAllocator$' --no-tests=error --output-on-failure
```

Use `ctest --test-dir build/win_vs2022_x64 -C Debug -N` to find registered names before choosing a filter. The generated `run_tests.bat` embeds a build path and omits the configuration. For `test_kernel`, CTest registration is disabled in its [target definition](engine/core/kernel/tests/test_kernel/CMakeLists.txt). Build that target and run `.\build\win_vs2022_x64\bin\Debug\test_kernel.exe` directly, using `--gtest_filter` for a focused run.

The Render module skips its `test_render` directory. For a camera-preview regression, configure `win_vs2022_x64` with `-DNAU_TEST_CAMERA_PREVIEW_DX12=ON`, build `CameraViewportPreviewDX12` and run the CTest case of the same name in a Windows DX12 graphics session. [Sample configuration](samples/sceneBase/CMakeLists.txt) · [Test registration](samples/sceneBase/tests/CMakeLists.txt)

## Changes consumed by NauEditorPublic

If a change affects an API, runtime behavior or asset format used by the editor, run the owning engine test here. Then configure the editor with `-DNAU_ROOT_DIR=<absolute path to this checkout>` and rebuild the consuming editor target in the editor's build directory. Reproduce the affected workflow there. For example, a camera-manager change can need both `test_scene` here and a viewport check in `NauEditor`.

The editor uses `NAU_ROOT_DIR` when defined and otherwise reads `NAU_ENGINE_SOURCE_DIR`. It adds that source tree as a CMake subdirectory and turns off engine core tests. On Windows, standalone engine configuration persists `NAU_ENGINE_SOURCE_DIR` for future processes. [Environment setup](cmake/platformSpec/set_env.bat)
