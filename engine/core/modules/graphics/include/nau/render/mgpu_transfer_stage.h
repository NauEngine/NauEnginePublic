#pragma once

#if defined(NAU_ENABLE_MGPU)

#include "nau/utils/functor.h"

class BaseTexture;

namespace nau::render
{
    using MgpuTransferStage = Functor<void(BaseTexture&)>;
    using MgpuTransferStageFactory = MgpuTransferStage (*)();

    void setMgpuTransferStageFactory(MgpuTransferStageFactory factory);
}

#endif
