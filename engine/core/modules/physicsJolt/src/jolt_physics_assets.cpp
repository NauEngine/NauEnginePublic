// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#include "nau/physics/jolt/jolt_physics_assets.h"

namespace nau::physics::jolt
{
    namespace
    {
        template <typename Index>
        JPH::IndexedTriangleList readTriangles(IMeshAssetAccessor& meshAccessor, const MeshDescription& meshDesc)
        {
            std::vector<Index> indices(meshDesc.indexCount);
            if (!meshAccessor.copyIndices(indices.data(), indices.size() * sizeof(Index), meshDesc.indexFormat))
            {
                return {};
            }

            JPH::IndexedTriangleList triangles;
            triangles.reserve(indices.size() / 3);
            for (size_t i = 0; i < indices.size(); i += 3)
            {
                const uint32_t a = indices[i], b = indices[i + 1], c = indices[i + 2];
                if (a >= meshDesc.vertexCount || b >= meshDesc.vertexCount || c >= meshDesc.vertexCount)
                {
                    NAU_LOG_ERROR("Collision mesh contains an out-of-range vertex index");
                    return {};
                }
                triangles.emplace_back(a, b, c, 0);
            }
            return triangles;
        }

        void fillMeshTopology(IMeshAssetAccessor& meshAccessor, JPH::VertexList& positions, JPH::IndexedTriangleList& triangles)
        {
            static_assert(sizeof(JPH::Float3) == sizeof(float[3]));

            const MeshDescription meshDesc = meshAccessor.getDescription();
            if (meshDesc.vertexCount == 0 || meshDesc.indexCount == 0 || meshDesc.indexCount % 3 != 0)
            {
                return;
            }

            positions.resize(meshDesc.vertexCount);

            std::array<OutputVertAttribDescription, 1> vOutput;

            vOutput.front().semantic = "POSITION";
            vOutput.front().semanticIndex = 0;
            vOutput.front().elementFormat = ElementFormat::Float;
            vOutput.front().attributeType = AttributeType::Vec3;
            vOutput.front().outputBuffer = positions.data();
            vOutput.front().outputBufferSize = sizeof(JPH::Float3) * positions.size();
            vOutput.front().byteStride = 0;

            if (!meshAccessor.copyVertAttribs(vOutput))
            {
                return;
            }

            if (meshDesc.indexFormat == ElementFormat::Uint16)
            {
                triangles = readTriangles<uint16_t>(meshAccessor, meshDesc);
            }
            else if (meshDesc.indexFormat == ElementFormat::Uint32)
            {
                triangles = readTriangles<uint32_t>(meshAccessor, meshDesc);
            }
            else
            {
                NAU_LOG_ERROR("Unsupported collision mesh index format");
            }
        }

    }  // namespace

    JoltConvexHullAssetView::JoltConvexHullAssetView(IMeshAssetAccessor& meshAccessor)
    {
        JPH::VertexList positions;
        JPH::IndexedTriangleList triangles;
        fillMeshTopology(meshAccessor, positions, triangles);

        JPH::Array<JPH::Vec3> chPoints(triangles.size() * 3);
        size_t idx = 0;
        for (const JPH::IndexedTriangle& tri : triangles)
        {
            const JPH::Float3& p0 = positions[tri.mIdx[0]];
            const JPH::Float3& p1 = positions[tri.mIdx[1]];
            const JPH::Float3& p2 = positions[tri.mIdx[2]];

            chPoints[idx++] = JPH::Vec3{p0.x, p0.y, p0.z};
            chPoints[idx++] = JPH::Vec3{p1.x, p1.y, p1.z};;
            chPoints[idx++] = JPH::Vec3{p2.x, p2.y, p2.z};;
        }

        m_convexHullShapeSettings.emplace(std::move(chPoints));
    }

    JPH::ConvexHullShapeSettings& JoltConvexHullAssetView::getShapeSettings()
    {
        NAU_FATAL(m_convexHullShapeSettings);
        return *m_convexHullShapeSettings;
    }

    JoltTriMeshAssetView::JoltTriMeshAssetView(IMeshAssetAccessor& meshAccessor)
    {
        JPH::VertexList positions;
        JPH::IndexedTriangleList triangles;
        fillMeshTopology(meshAccessor, positions, triangles);

        m_meshShapeSettings.emplace(std::move(positions), std::move(triangles));
    }

    JPH::MeshShapeSettings& JoltTriMeshAssetView::getShapeSettings()
    {
        NAU_FATAL(m_meshShapeSettings);
        return *m_meshShapeSettings;
    }
}  // namespace nau::physics::jolt
