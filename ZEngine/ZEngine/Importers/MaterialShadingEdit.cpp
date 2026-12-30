#include <ZEngine/Importers/MaterialAssetDocument.h>
#include <ZEngine/Importers/MaterialShadingEdit.h>
#include <cstring>

namespace ZEngine::Importers::AssetCodec
{
    namespace VFS = Core::VFS;
    using namespace Core::Containers;

    VFS::VFSResult<void> WriteMaterialShadingEdit(ArrayView<const uint8_t> source, Rendering::Materials::ShadingModel mode, Core::Serialization::JSONWriteFn write, void* context)
    {
        if (!write || !source.data() || mode > Rendering::Materials::ShadingModel::Unlit)
        {
            return VFS::VFSResult<void>::Fail(VFS::VFSError::InvalidPath);
        }
        MaterialAssetReader material  = {};
        const auto          validated = material.Read(source, {}, ZMega(1), MaterialReadPolicy::SourceCompatible);
        if (validated.Failed() || validated.Value()->UUID.is_nil())
        {
            return VFS::VFSResult<void>::Fail(validated.Failed() ? validated.Error() : VFS::VFSError::Corrupted);
        }
        Core::Serialization::JSONReader      reader(source);
        constexpr size_t                     KeyScratchCapacity = 4097;
        FixedArray<char, KeyScratchCapacity> scratch            = {};
        StringView                           key                = {};
        if (!reader.BeginObject())
        {
            return VFS::VFSResult<void>::Fail(reader.Error());
        }
        size_t start = 0, end = 0;
        bool   found = false;
        while (reader.Member(scratch, &key))
        {
            if (key == "shading_model")
            {
                start            = reader.Offset();
                StringView value = {};
                if (found || !reader.String(scratch, &value))
                {
                    return VFS::VFSResult<void>::Fail(VFS::VFSError::Corrupted);
                }
                end   = reader.Offset();
                found = true;
            }
            else if (!reader.SkipValue(scratch))
            {
                return VFS::VFSResult<void>::Fail(reader.Error());
            }
        }
        const size_t object_end = reader.Offset();
        if (!reader.Finish() || !object_end || source[object_end - 1] != '}')
        {
            return VFS::VFSResult<void>::Fail(reader.Error());
        }
        const char*  replacement = mode == Rendering::Materials::ShadingModel::Unlit ? "\"UNLIT\"" : "\"LIT\"";
        const char*  insertion   = mode == Rendering::Materials::ShadingModel::Unlit ? ",\"shading_model\":\"UNLIT\"" : ",\"shading_model\":\"LIT\"";
        const char*  value       = found ? replacement : insertion;
        const size_t length      = std::strlen(value);
        if (!found)
        {
            start = end = object_end - 1;
        }
        if (source.size() - (end - start) > ZMega(1) - length)
        {
            return VFS::VFSResult<void>::Fail(VFS::VFSError::SizeLimitExceeded);
        }
        const auto first = write(context, {source.data(), start});
        if (first.Failed())
        {
            return first;
        }
        const auto second = write(context, {reinterpret_cast<const uint8_t*>(value), length});
        if (second.Failed())
        {
            return second;
        }
        return write(context, {source.data() + end, source.size() - end});
    }
} // namespace ZEngine::Importers::AssetCodec
