// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#include "jolt_asset_factory.h"

#include "nau/assets/mesh_asset_accessor.h"
#include "nau/physics/jolt/jolt_physics_assets.h"


namespace nau::physics::jolt
{
    eastl::vector<const rtti::TypeInfo*> JoltAssetFactory::getAssetViewTypes() const
    {
        return {
            &rtti::getTypeInfo<physics::ConvexHullAssetView>(),
            &rtti::getTypeInfo<physics::TriMeshAssetView>()};
    }

    async::Task<IAssetView::Ptr> JoltAssetFactory::createAssetView(nau::Ptr<> accessor, const rtti::TypeInfo& viewType)
    {
        auto* meshAccessor = accessor ? accessor->as<IMeshAssetAccessor*>() : nullptr;
        if (!meshAccessor)
        {
            NAU_LOG_ERROR("Collision model does not contain mesh geometry");
            co_return nullptr;
        }
        if (viewType == rtti::getTypeInfo<physics::ConvexHullAssetView>())
        {
            co_return rtti::createInstance<JoltConvexHullAssetView>(*meshAccessor);
        }
        else if (viewType == rtti::getTypeInfo<physics::TriMeshAssetView>())
        {
            co_return rtti::createInstance<JoltTriMeshAssetView>(*meshAccessor);
        }
        else
        {
            NAU_FAILURE("Unknown physics asset view type");
        }

        co_return nullptr;
    }
}  // namespace nau::physics
