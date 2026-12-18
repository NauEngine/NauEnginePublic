// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.


#include "nau/asset_tools/compilers/usd_compilers.h"

#include <nau/shared/file_system.h>
#include <nau/shared/logger.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/sdf/copyUtils.h>
#include <pxr/usd/sdf/layer.h>

#include "nau/asset_tools/asset_compiler.h"
#include "nau/asset_tools/asset_utils.h"
#include "nau/asset_tools/db_manager.h"
#include "nau/usd_meta_tools/usd_meta_manager.h"
#include "usd_translator/usd_mesh_adapter.h"
#include "usd_translator/usd_mesh_composer.h"
#include "usd_translator/usd_translator.h"
#include <nau/asset_tools/compilers/material_compilers.h>

namespace nau
{
    namespace compilers
    {
        namespace
        {
            bool isDirty(const std::string& path, const std::time_t& lastModified)
            {
                const std::time_t modTime = std::filesystem::last_write_time(std::filesystem::u8path(path)).time_since_epoch().count();
                return lastModified != modTime;
            }

            std::string genericPathToUtf8(const std::filesystem::path& path)
            {
                const auto utf8 = path.generic_u8string();
                return {reinterpret_cast<const char*>(utf8.data()), utf8.size()};
            }

        } // namespace

        nau::Result<AssetMetaInfo> UsdMeshAssetCompiler::compile(PXR_NS::UsdStageRefPtr stage, const std::string& outputPath, const std::string& projectRootPath, const nau::UsdMetaInfo& metaInfo, int folderIndex)
        {
            FileSystem fs;
            AssetDatabaseManager& dbManager = AssetDatabaseManager::instance();

            auto extraInfo = reinterpret_cast<ExtraInfoMesh*>(metaInfo.extraInfo.get());

            NAU_ASSERT(extraInfo, "Invalid extra info!");

            PXR_NS::UsdPrim primToCompile = stage->GetPrimAtPath(PXR_NS::SdfPath(extraInfo->meshSource));

            if (!primToCompile.IsValid())
            {
                return NauMakeError("Prim {} is invalid!", extraInfo->meshSource);
            }

            const auto& typeName = primToCompile.GetTypeName().GetString();

            if (typeName != "Mesh")
            {
                return NauMakeError("Prim {} is not a mesh!", extraInfo->meshSource);
            }

            const auto projectRoot = std::filesystem::u8path(projectRootPath);
            const auto assetPath = std::filesystem::u8path(metaInfo.assetPath);
            auto relativeSource = utils::getContentRelativePath(assetPath, projectRoot);
            const auto relativeMeta = utils::getContentRelativePath(std::filesystem::u8path(stage->GetRootLayer()->GetRealPath()), projectRoot);
            if (relativeSource.empty() || relativeMeta.empty())
            {
                return NauMakeError("Cannot resolve source and meta paths for mesh {} relative to project content", metaInfo.assetPath);
            }

            const auto dbMeta = dbManager.get(metaInfo.uid);
            const std::string sourcePath = std::format("{}+[{}]", genericPathToUtf8(relativeSource.replace_extension()), primToCompile.GetName().GetString());
            const std::string nausdPath = genericPathToUtf8(relativeMeta);

            if (!dbMeta.isError() && dbManager.compiled(metaInfo.uid)
                && !isDirty(metaInfo.assetPath, dbMeta->lastModified))
            {
                if (dbMeta->sourcePath != sourcePath.c_str()
                    || std::filesystem::u8path(dbMeta->nausdPath.c_str()).lexically_normal()
                        != std::filesystem::u8path(nausdPath).lexically_normal())
                {
                    auto updatedMeta = *dbMeta;
                    updatedMeta.sourcePath = sourcePath.c_str();
                    updatedMeta.nausdPath = nausdPath.c_str();
                    return updatedMeta;
                }

                return NauMakeError("Skipping compilation, asset's {} prim {} is not dirty!", metaInfo.assetPath, primToCompile.GetName().GetString());
            }

            const std::filesystem::path basePath = std::filesystem::u8path(outputPath) / std::to_string(folderIndex);
            std::string output = pathToUtf8((basePath / toString(metaInfo.uid))) + ".gltf";

            if (!std::filesystem::exists(basePath))
            {
                std::filesystem::create_directories(basePath);
            }

            const auto exportResult = stage->Export(output, true,
            {
                {"computeTangents", extraInfo->generateTangents ? "true" : "false"},
                {"flipU", extraInfo->flipU ? "true" : "false"},
                {"flipV", extraInfo->flipV ? "true" : "false"}
            });

            if (!exportResult)
            {
                return NauMakeError("Failed to export prim {} to gltf!", primToCompile.GetName().GetString());
            }

            const std::filesystem::path dbPath = std::filesystem::path(std::to_string(folderIndex)) / (toString(metaInfo.uid) + ".gltf");

            AssetMetaInfo composedMeshMeta;
            composedMeshMeta.uid = metaInfo.uid;
            composedMeshMeta.dbPath = dbPath.string().c_str();
            composedMeshMeta.kind = "Model";
            composedMeshMeta.sourceType = assetPath.extension().string().c_str() + 1;
            composedMeshMeta.sourcePath = sourcePath.c_str();
            composedMeshMeta.nausdPath = nausdPath.c_str();
            composedMeshMeta.dirty = false;
            composedMeshMeta.lastModified = std::filesystem::last_write_time(std::filesystem::u8path(metaInfo.assetPath)).time_since_epoch().count();

            LOG_INFO("Saved model {}", output);

            return composedMeshMeta;
        }
    }  // namespace compilers
}  // namespace nau
