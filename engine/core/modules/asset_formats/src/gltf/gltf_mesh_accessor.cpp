// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.


#include "./gltf_mesh_accessor.h"

namespace nau
{
    namespace
    {
        inline nau::ElementFormat gltf2ElementFormat(unsigned gltfDataType)
        {
            // constexpr unsigned Signed8 = 5120;
            constexpr unsigned Unsigned8 = 5121;
            // constexpr unsigned Signed16 = 5122;
            constexpr unsigned Unsigned16 = 5123;
            constexpr unsigned Unsigned32 = 5125;
            constexpr unsigned Float32 = 5126;

            if(gltfDataType == Unsigned8)
            {
                return ElementFormat::Uint8;
            }
            else if(gltfDataType == Unsigned16)
            {
                return ElementFormat::Uint16;
            }
            else if(gltfDataType == Unsigned32)
            {
                return ElementFormat::Uint32;
            }
            else if(gltfDataType == Float32)
            {
                return ElementFormat::Float;
            }
            NAU_ASSERT(false, "Unknown element format");

            return ElementFormat::Float;
        }

        inline nau::AttributeType gltf2AttributeType(eastl::string_view type)
        {
            if(strings::icaseEqual(type, "SCALAR"))
            {
                return AttributeType::Scalar;
            }
            else if(strings::icaseEqual(type, "VEC2"))
            {
                return AttributeType::Vec2;
            }
            else if(strings::icaseEqual(type, "VEC3"))
            {
                return AttributeType::Vec3;
            }
            else if(strings::icaseEqual(type, "VEC4"))
            {
                return AttributeType::Vec4;
            }

            NAU_ASSERT("Unknown attribute type ({})", type);
            return AttributeType::Scalar;
        }

        inline size_t formatByteSize(ElementFormat format)
        {
            if(format == ElementFormat::Uint8)
            {
                return sizeof(uint8_t);
            }
            else if(format == ElementFormat::Uint16)
            {
                return sizeof(uint16_t);
            }

            NAU_ASSERT(format == ElementFormat::Uint32 || format == ElementFormat::Float);
            NAU_ASSERT(sizeof(float) == sizeof(uint32_t));

            return sizeof(uint32_t);
        }

        inline size_t attributeComponentsCount(AttributeType type)
        {
            if(type == AttributeType::Scalar)
            {
                return 1;
            }
            else if(type == AttributeType::Vec2)
            {
                return 2;
            }
            else if(type == AttributeType::Vec3)
            {
                return 3;
            }

            NAU_ASSERT(type == AttributeType::Vec4);

            return 4;
        }

    }  // namespace

    GltfMeshAssetAccessor::GltfMeshAssetAccessor(const GltfFile& file, size_t meshIndex, const eastl::vector<io::IFile::Ptr>& bufferFiles)
    {
        NAU_ASSERT(meshIndex < file.meshes.size());

        const auto& mesh = file.meshes[meshIndex];
        if(mesh.primitives.empty())
        {
            return;
        }

        const auto& subMesh = mesh.primitives.front();

        const auto& posAccessor = file.accessors[subMesh.attributes.at("POSITION")];
        const auto& indexAccessor = file.accessors[subMesh.indices];
        const auto& indexBufferView = file.bufferViews[indexAccessor.bufferView];

        m_meshDescription.indexCount = indexAccessor.count;
        m_meshDescription.vertexCount = posAccessor.count;
        m_meshDescription.indexFormat = gltf2ElementFormat(indexAccessor.componentType);
        NAU_ASSERT(gltf2AttributeType(indexAccessor.type) == AttributeType::Scalar);
        NAU_ASSERT(m_meshDescription.indexFormat == ElementFormat::Uint16 || m_meshDescription.indexFormat == ElementFormat::Uint32);

        m_vertAttributes.reserve(subMesh.attributes.size());
        m_binaryAccessors.reserve(subMesh.attributes.size() + 1);  // +1 - indices

        auto& binaryAccessor = m_binaryAccessors.emplace_back();

        binaryAccessor.file = bufferFiles[indexBufferView.buffer];
        binaryAccessor.attrib = nullptr;
        binaryAccessor.offset = indexBufferView.byteOffset;
        binaryAccessor.size = indexBufferView.byteLength;

        for(const auto& [attribName, accessorIndex] : subMesh.attributes)
        {
            const auto& accessor = file.accessors[accessorIndex];
            const auto& bufferView = file.bufferViews[accessor.bufferView];
            NAU_ASSERT(!bufferView.byteStride, "STRIDE IS NOT SUPPORTED");

            VertAttribDescription& vertAttribDescription = m_vertAttributes.emplace_back();

            if(const auto [semanticName, semanticIndex] = strings::cut(attribName, '_'); !semanticName.empty())
            {
                vertAttribDescription.semantic = std::string{semanticName.data(), semanticName.size()};
                vertAttribDescription.semanticIndex = strings::lexicalCast<unsigned>(semanticIndex);
            }
            else
            {
                vertAttribDescription.semantic = std::string{attribName.data(), attribName.size()};
                vertAttribDescription.semanticIndex = 0;
            }

            vertAttribDescription.attributeType = gltf2AttributeType(accessor.type);
            vertAttribDescription.elementFormat = gltf2ElementFormat(accessor.componentType);
            
            NAU_ASSERT(bufferView.byteLength == attributeComponentsCount(vertAttribDescription.attributeType) * formatByteSize(vertAttribDescription.elementFormat) * accessor.count);

            auto& binaryAccessor = m_binaryAccessors.emplace_back();
            binaryAccessor.file = bufferFiles[bufferView.buffer];
            binaryAccessor.attrib = &vertAttribDescription;
            binaryAccessor.offset = bufferView.byteOffset;
            binaryAccessor.size = bufferView.byteLength;
        }
    }

    ElementFormatFlag GltfMeshAssetAccessor::getSupportedIndexTypes() const
    {
        return ElementFormat::Uint16 | ElementFormat::Uint32;
    }

    MeshDescription GltfMeshAssetAccessor::getDescription() const
    {
        return m_meshDescription;
    }

    eastl::vector<VertAttribDescription> GltfMeshAssetAccessor::getVertAttribDescriptions() const
    {
        return m_vertAttributes;
    }

    Result<> GltfMeshAssetAccessor::copyVertAttribs(eastl::span<OutputVertAttribDescription> outputLayout) const
    {
        const auto findAccessor = [&](const VertAttribDescription& desc) -> const BinaryAccessor*
        {
            // + 1 - skip indices
            auto iter = eastl::find_if(m_binaryAccessors.begin() + 1, m_binaryAccessors.end(), [&desc](const BinaryAccessor& ba)
            {
                return ba.attrib && (ba.attrib->semantic == desc.semantic && ba.attrib->semanticIndex == desc.semanticIndex);
            });

            return iter != m_binaryAccessors.end() ? &(*iter) : nullptr;
        };

        for(const auto& outputDesc : outputLayout)
        {
            auto const binAccessor = findAccessor(outputDesc);
            if (!binAccessor)
            {
                continue;
            }

            NAU_ASSERT(outputDesc.byteStride == 0);
            NAU_ASSERT(outputDesc.attributeType == binAccessor->attrib->attributeType);

            auto stream = binAccessor->file->createStream(io::AccessMode::Read);
            stream->setPosition(io::OffsetOrigin::Begin, binAccessor->offset);

            auto* reader = stream->as<io::IStreamReader*>();
            NAU_ASSERT(reader);

            if (binAccessor->attrib->elementFormat == outputDesc.elementFormat)
            {
                NAU_ASSERT(outputDesc.outputBufferSize == binAccessor->size);

                const auto bytesRead = io::copyFromStream(outputDesc.outputBuffer, outputDesc.outputBufferSize, *reader);
                NauCheckResult(bytesRead);
                if (*bytesRead != outputDesc.outputBufferSize)
                {
                    return NauMakeError("Incomplete glTF vertex data");
                }
            }
            else
            {
                NAU_ASSERT(outputDesc.elementFormat == ElementFormat::Uint32);
                uint32_t* buf = reinterpret_cast<uint32_t*>(outputDesc.outputBuffer);
                
                const size_t elementCount = binAccessor->size / formatByteSize(binAccessor->attrib->elementFormat);
                NAU_ASSERT(outputDesc.outputBufferSize == elementCount * 4);

                if (binAccessor->attrib->elementFormat == ElementFormat::Uint8)
                {
                    std::vector<uint8_t> tmpU8;
                    tmpU8.resize(elementCount);

                    io::copyFromStream(tmpU8.data(), binAccessor->size, *reader).ignore();

                    for (size_t i = 0; i < elementCount; ++i)
                    {
                        buf[i] = static_cast<uint32_t>(tmpU8[i]);
                    }
                }
                else if (binAccessor->attrib->elementFormat == ElementFormat::Uint16)
                {
                    NAU_ASSERT(outputDesc.outputBufferSize == binAccessor->size * 2);

                    std::vector<uint16_t> tmpU16;
                    tmpU16.resize(elementCount);

                    io::copyFromStream(tmpU16.data(), binAccessor->size, *reader).ignore();

                    for (size_t i = 0; i < elementCount; ++i)
                    {
                        buf[i] = static_cast<uint32_t>(tmpU16[i]);
                    }
                }
            }
        }

        return ResultSuccess;
    }

    Result<> GltfMeshAssetAccessor::copyIndices(void* outputBuffer, size_t outputBufferSize, ElementFormat outputIndexFormat) const
    {
        const size_t count = m_meshDescription.indexCount;
        if (count == 0)
        {
            return ResultSuccess;
        }

        const ElementFormat inputFormat = m_meshDescription.indexFormat;
        if (!getSupportedIndexTypes().has(inputFormat) ||
            (outputIndexFormat != inputFormat && outputIndexFormat != ElementFormat::Uint16))
        {
            return NauMakeError("Unsupported glTF index conversion");
        }

        const auto& accessor = m_binaryAccessors.front();
        const size_t inputBytes = formatByteSize(inputFormat) * count;
        if (!outputBuffer || outputBufferSize < formatByteSize(outputIndexFormat) * count || accessor.size < inputBytes)
        {
            return NauMakeError("Invalid glTF index buffer size");
        }

        auto stream = accessor.file->createStream(io::AccessMode::Read);
        stream->setPosition(io::OffsetOrigin::Begin, accessor.offset);
        auto& reader = stream->as<io::IStreamReader&>();
        std::vector<uint32_t> wideIndices;
        if (inputFormat != outputIndexFormat)
        {
            wideIndices.resize(count);
        }
        const auto bytesRead = io::copyFromStream(wideIndices.empty() ? outputBuffer : wideIndices.data(), inputBytes, reader);
        NauCheckResult(bytesRead);
        if (*bytesRead != inputBytes)
        {
            return NauMakeError("Incomplete glTF index data");
        }
        if (!wideIndices.empty())
        {
            auto* indices = static_cast<uint16_t*>(outputBuffer);
            for (size_t i = 0; i < count; ++i)
            {
                indices[i] = static_cast<uint16_t>(wideIndices[i]);
            }
        }
        return ResultSuccess;
    }
}  // namespace nau
