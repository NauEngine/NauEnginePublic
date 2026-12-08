#include "plasma_pass.h"

#include <cstring>

#include "drv3d_DX12/device.h"
#include "mgpu_plasma_bytecode.h"
#include "nau/platform/windows/diag/win_error.h"

namespace nau::mgpu::sample
{
    namespace
    {
        constexpr uint32_t GROUP_SIZE = 8;
        constexpr uint32_t PLASMA_WAVES = 64;

        class PlasmaDescriptorHeap final : public drv3d_dx12::ManagedDescriptorHeapBase
        {
        public:
            explicit PlasmaDescriptorHeap(ID3D12Device& device) :
                ManagedDescriptorHeapBase(&device, device.GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV),
                    1, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV)
            {
            }
        };

        class PlasmaPass final : public bridge::ITransferProducer
        {
        public:
            explicit PlasmaPass(ID3D12Device& device) :
                m_descriptors(device)
            {
            }

            Result<> initialize(ID3D12Device& device)
            {
                if (!m_descriptors.getHandle())
                {
                    return NauMakeError("Could not create the plasma descriptor heap");
                }
                const CD3DX12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Tex2D(
                    PLASMA_TEXTURE.format, PLASMA_TEXTURE.width, PLASMA_TEXTURE.height, 1, 1, 1, 0,
                    D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
                const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_DEFAULT);
                const HRESULT texture = device.CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, COM_ARGS(&m_texture));
                if (FAILED(texture))
                {
                    return NauMakeErrorT(diag::WinCodeError)(eastl::string{"Create plasma texture"}, static_cast<unsigned>(texture));
                }
                device.CreateUnorderedAccessView(m_texture.Get(), nullptr, nullptr, m_descriptors.getCpuAddress(0));

                const HRESULT signature = device.CreateRootSignature(0, g_mgpuPlasmaBytecode, sizeof(g_mgpuPlasmaBytecode),
                    COM_ARGS(&m_signature.signature));
                if (FAILED(signature))
                {
                    return NauMakeErrorT(diag::WinCodeError)(eastl::string{"Create plasma root signature"}, static_cast<unsigned>(signature));
                }

                drv3d_dx12::ComputeShaderModule shader;
                shader.debugName = "MGPU plasma";
                shader.header.shaderType = static_cast<uint16_t>(dxil::ShaderStage::COMPUTE);
                shader.byteCodeSize = sizeof(g_mgpuPlasmaBytecode);
                shader.ident = {ShaderHashValue::calculate(g_mgpuPlasmaBytecode, shader.byteCodeSize),
                    static_cast<uint32_t>(shader.byteCodeSize)};
                shader.byteCode = eastl::make_unique<uint8_t[]>(shader.byteCodeSize);
                std::memcpy(shader.byteCode.get(), g_mgpuPlasmaBytecode, shader.byteCodeSize);

                drv3d_dx12::PipelineCache cache;
                drv3d_dx12::backend::PipelineNameGenerator names;
                constexpr auto onError = drv3d_dx12::RecoverablePipelineCompileBehavior::REPORT_ERROR;
                ComPtr<ID3D12Device2> pipelineDevice;
                const HRESULT queried = device.QueryInterface(COM_ARGS(&pipelineDevice));
                if (FAILED(queried))
                {
                    return NauMakeErrorT(diag::WinCodeError)(eastl::string{"Query the plasma pipeline device"}, static_cast<unsigned>(queried));
                }
                drv3d_dx12::ComputePipeline pipeline(m_signature, eastl::move(shader), pipelineDevice.Get(), cache, onError, false, names);
                m_pipeline = pipeline.loadAndGetHandle(pipelineDevice.Get(), cache, onError, false, names);
                if (!m_pipeline)
                {
                    return NauMakeError("Could not create the plasma compute pipeline");
                }
                return ResultSuccess;
            }

            Result<bridge::TransferSource> record(ID3D12GraphicsCommandList& commands, uint64_t id) override
            {
                ID3D12DescriptorHeap* const heaps[] = {m_descriptors.getHandle()};
                const uint32_t params[] = {static_cast<uint32_t>(id), PLASMA_TEXTURE.width, PLASMA_TEXTURE.height, PLASMA_WAVES};
                commands.SetPipelineState(m_pipeline.Get());
                commands.SetComputeRootSignature(m_signature.signature.Get());
                commands.SetDescriptorHeaps(1, heaps);
                commands.SetComputeRoot32BitConstants(0, 4, params, 0);
                commands.SetComputeRootDescriptorTable(1, m_descriptors.getGpuAddress(0));
                commands.Dispatch((PLASMA_TEXTURE.width + GROUP_SIZE - 1) / GROUP_SIZE,
                    (PLASMA_TEXTURE.height + GROUP_SIZE - 1) / GROUP_SIZE, 1);
                return bridge::TransferSource{m_texture, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
            }

        private:
            PlasmaDescriptorHeap m_descriptors;
            drv3d_dx12::ComputePipelineSignature m_signature;
            ComPtr<ID3D12PipelineState> m_pipeline;
            ComPtr<ID3D12Resource> m_texture;
        };
    }

    Result<eastl::shared_ptr<bridge::ITransferProducer>> createPlasmaPass(ID3D12Device& device)
    {
        eastl::shared_ptr<PlasmaPass> pass = eastl::make_shared<PlasmaPass>(device);
        if (Result<> initialized = pass->initialize(device); !initialized)
        {
            return initialized.getError();
        }
        return eastl::shared_ptr<bridge::ITransferProducer>{eastl::move(pass)};
    }
}
