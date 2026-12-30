#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Core/VFS/VFSFileIO.h>
#include <ZEngine/Rendering/RendererSettingsFile.h>

namespace ZEngine::Rendering
{
    using namespace Core;
    using namespace Core::VFS;

    namespace
    {
        constexpr size_t SerializedSettingsCapacity = 2048;
        constexpr size_t MaxSettingsBytes           = 4096;
        static_assert(SerializedSettingsCapacity <= MaxSettingsBytes);
    } // namespace

    VFSResult<void> LoadRendererSettings(IVFSContext& project, RendererSettings* output)
    {
        if (!output)
        {
            return VFSResult<void>::Fail(VFSError::InvalidPath);
        }
        const auto path = VFSPath::Parse("/Settings/Renderer.json");
        if (path.Failed())
        {
            return VFSResult<void>::Fail(path.Error());
        }
        const auto opened = project.Open(path.Value(), VFSOpenFlags::Read);
        if (opened.Failed())
        {
            return VFSResult<void>::Fail(opened.Error());
        }
        auto*                                             file  = opened.Value();
        Containers::FixedArray<uint8_t, MaxSettingsBytes> bytes = {};
        const auto                                        size  = file->Size();
        VFSResult<size_t>                                 read  = VFSResult<size_t>::Fail(VFSError::SizeLimitExceeded);
        if (size.Succeeded() && size.Value() <= bytes.size())
        {
            read = file->ReadAll({bytes.data(), static_cast<size_t>(size.Value())});
        }
        const auto closed = project.CloseChecked(file);
        if (size.Failed())
        {
            return VFSResult<void>::Fail(size.Error());
        }
        if (read.Failed())
        {
            return VFSResult<void>::Fail(read.Error());
        }
        if (closed.Failed())
        {
            return closed;
        }
        if (read.Value() != size.Value() || !ParseRendererSettings({bytes.data(), read.Value()}, output))
        {
            return VFSResult<void>::Fail(VFSError::Corrupted);
        }
        return VFSResult<void>::Ok();
    }

    VFSResult<void> LoadRendererSettingsOrDefaults(IVFSContext& project, RendererSettings* output)
    {
        if (!output)
        {
            return VFSResult<void>::Fail(VFSError::InvalidPath);
        }
        RendererSettings loaded = {};
        const auto       result = LoadRendererSettings(project, &loaded);
        if (result.Failed() && result.Error() != VFSError::NotFound)
        {
            return result;
        }
        *output = loaded;
        return VFSResult<void>::Ok();
    }

    VFSResult<void> SaveRendererSettings(IVFSContext& project, const RendererSettings& settings)
    {
        Containers::FixedArray<char, SerializedSettingsCapacity> bytes = {};
        size_t                                                   size  = 0;
        if (!SerializeRendererSettings(settings, {bytes.data(), bytes.size()}, &size))
        {
            return VFSResult<void>::Fail(VFSError::Corrupted);
        }
        const auto directory = VFSPath::Parse("/Settings");
        const auto path      = VFSPath::Parse("/Settings/Renderer.json");
        if (directory.Failed() || path.Failed())
        {
            return VFSResult<void>::Fail(VFSError::InvalidPath);
        }
        const auto created = project.CreateDir(directory.Value());
        if (created.Failed() && created.Error() != VFSError::AlreadyExists)
        {
            return created;
        }
        return WriteFileAtomically(project, path.Value(), {reinterpret_cast<const uint8_t*>(bytes.data()), size});
    }

    VFSResult<void> SaveRendererSettings(VFSPublicationRootLease& settings_root, const RendererSettings& settings)
    {
        Containers::FixedArray<char, SerializedSettingsCapacity> bytes = {};
        size_t                                                   size  = 0;
        const auto                                               path  = VFSRelativePath::Parse("Renderer.json");
        if (path.Failed() || !SerializeRendererSettings(settings, {bytes.data(), bytes.size()}, &size))
        {
            return VFSResult<void>::Fail(VFSError::Corrupted);
        }
        return WriteFileAtomically(settings_root, path.Value(), {reinterpret_cast<const uint8_t*>(bytes.data()), size});
    }
} // namespace ZEngine::Rendering
