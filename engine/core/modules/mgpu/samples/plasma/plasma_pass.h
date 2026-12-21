#pragma once

#include "nau/mgpu/bridge/mgpu_bridge.h"

namespace nau::mgpu::sample
{
    inline constexpr bridge::TextureDesc PLASMA_TEXTURE{640, 360, DXGI_FORMAT_R8G8B8A8_UNORM};

    Result<eastl::shared_ptr<bridge::ITransferProducer>> createPlasmaPass(ID3D12Device& device);
}
