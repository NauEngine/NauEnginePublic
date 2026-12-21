# MGPU transfer verification

Configure a static Windows build with `NAU_ENABLE_MGPU=ON` and `NAU_CORE_SAMPLES=ON`. Build `MgpuBridgeTransferTest` and run it from the directory containing the executable.

```powershell
.\MgpuBridgeTransferTest.exe 120
.\MgpuBridgeTransferTest.exe 120 --debug
.\MgpuBridgeTransferTest.exe 120 --debug --low-power-primary
.\MgpuBridgeTransferTest.exe 120 --debug --gpu-only
```

Each run initializes the same bridge three times. Each cycle fills all three slots before polling, verifies backpressure while a slot is held by the consumer, verifies that a slot keeps the same GPU texture, and drains every transfer in order. The pixel check compares the bytes of the secondary output with the bytes of the primary GPU texture and checks that the image contains non-flat opaque plasma. Before shutdown, the test refills all three slots and checks that background retirement releases the producer without polling the bridge again. `--debug` reports DX12 warnings and errors as test failures. `--gpu-only` measures the transfer path used by SceneBase with capture disabled. Compare the printed adapter names to confirm the direction, since adapter preference depends on the system.

On a machine with only one hardware DX12 adapter, run `MgpuBridgeTransferTest.exe --expect-unavailable`. This succeeds when the bridge reports that it needs a second adapter. Without this flag, an unavailable bridge returns exit code 2 and a transfer error returns 1.

In SceneBase, press **M** repeatedly during rendering. On compatible hardware, the image from the secondary adapter alternates with the scene and the UI remains visible over both. Resize the main window and open a second window to check that the transfer affects only the main swapchain. With MGPU off, the scene continues rendering. With `NAU_ENABLE_MGPU=OFF`, `SceneBaseSample` omits the MGPU component.

To use a different compute pass, configure `TransferBridge` with the output width, height and DXGI format. The bridge accepts single-mip, single-plane 2D textures without MSAA. The format must support row-major cross-adapter resources. Use one calling thread per bridge. To select a primary device without the renderer, pass `nullptr` to `initialize`.

Implement `ITransferProducer::record` to record the pass on the supplied secondary compute command list and return the output texture and its final state. Retain resources and descriptors used by the GPU through the producer object. The bridge restores the source's state after copying. Optional `ITransferCapture` callbacks record diagnostic commands on each adapter while the respective texture is in `COPY_SOURCE`.

`submit` reports backpressure when all three slots are occupied. Poll `pump` to acquire completed results without waiting. The result is a texture from the pool in `COMMON` on the primary device. Keep the slot until the consumer's GPU work completes and the texture is in `COMMON`, then call `releaseFrame` to return it to the pool. SceneBase imports each slot once and checks the driver's GPU event query after the last blit before returning the slot. Its read-only blit uses the DX12 driver's implicit promotion and decay.

`shutdown` schedules background retirement and returns without waiting for the GPU. Start a new pool with `initialize`. SceneBase releases imports and queries in `DeviceResetEventHandler::preRecovery` and creates resources on the recovered device on the next render callback if MGPU is enabled.
