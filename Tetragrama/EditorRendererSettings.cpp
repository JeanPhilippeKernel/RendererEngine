#include <Tetragrama/Editor.h>
#include <ZEngine/Core/Coroutine.h>
#include <ZEngine/Core/VFS/VFSRootLease.h>
#include <ZEngine/Helpers/ThreadPool.h>
#include <ZEngine/Rendering/RendererSettingsFile.h>
#include <chrono>
#include <utility>

namespace Tetragrama
{
    namespace
    {
        using namespace ZEngine::Core::VFS;
        using ZEngine::Rendering::RendererSettings;

        // The coroutine frame owns the root and values until the worker resumes it.
        // It never borrows the editor, panel, or live VFS context.
        struct SaveAwaiter
        {
            ZENGINE_COROUTINE_NAMESPACE::coroutine_handle<> Continuation = {};
            VFSPublicationRootLease                         Root         = {};
            VFSError                                        Error        = VFSError::Cancelled;
            RendererSettings                                Settings     = {};

            bool                                            await_ready() const noexcept
            {
                return false;
            }
            bool await_suspend(ZENGINE_COROUTINE_NAMESPACE::coroutine_handle<> continuation) noexcept
            {
                Continuation = continuation;
                return ZEngine::Helpers::ThreadPoolHelper::Submit(this, [](void* context) {
                    auto* work  = static_cast<SaveAwaiter*>(context);
                    work->Error = ZEngine::Rendering::SaveRendererSettings(work->Root, work->Settings).Error();
                    work->Root.Reset();
                    const auto continuation = work->Continuation;
                    continuation.resume();
                });
            }
            VFSError await_resume() const noexcept
            {
                return Error;
            }
        };

        std::future<VFSError> SaveAsync(VFSPublicationRootLease root, RendererSettings settings)
        {
            co_return co_await SaveAwaiter{.Root = std::move(root), .Settings = settings};
        }

        // Revert uses the already committed in-memory copy and needs no disk I/O.
        std::future<VFSError> RevertAsync()
        {
            co_return VFSError::OK;
        }
    } // namespace

    bool Editor::PreviewRendererSettings(const RendererSettings& settings)
    {
        if (!m_renderer_settings_project || !Session.OnOwnerThread() || !ZEngine::Rendering::ValidRendererSettings(settings) || m_renderer_operation == RendererSettingsOperation::Saving || m_renderer_operation == RendererSettingsOperation::Reverting)
        {
            return false;
        }
        m_renderer_preview        = settings;
        m_renderer_preview_active = true;
        return true;
    }

    void Editor::DiscardRendererSettingsPreview()
    {
        m_renderer_preview_active = false;
    }

    bool Editor::SetProjectRendererSettings(const RendererSettings& settings)
    {
        if (!m_renderer_settings_project || !Session.OnOwnerThread() || !ZEngine::Rendering::ValidRendererSettings(settings) || m_renderer_operation == RendererSettingsOperation::Saving || m_renderer_operation == RendererSettingsOperation::Reverting)
        {
            return false;
        }
        const auto directory = VFSPath::Parse("/Settings");
        if (directory.Failed())
        {
            return false;
        }
        const auto created = m_renderer_settings_project->CreateDir(directory.Value());
        if (created.Failed() && created.Error() != VFSError::AlreadyExists)
        {
            return false;
        }
        VFSPublicationRootLease root = {};
        if (m_renderer_settings_project->AcquirePublicationRoot(directory.Value(), &root).Failed())
        {
            return false;
        }
        m_renderer_operation_value  = settings;
        m_renderer_operation_future = SaveAsync(std::move(root), settings);
        m_renderer_operation        = RendererSettingsOperation::Saving;
        return true;
    }

    bool Editor::RevertRendererSettings()
    {
        if (!m_renderer_settings_project || !Session.OnOwnerThread() || m_renderer_operation == RendererSettingsOperation::Saving || m_renderer_operation == RendererSettingsOperation::Reverting)
        {
            return false;
        }
        m_renderer_operation_value  = m_renderer_settings;
        m_renderer_operation_future = RevertAsync();
        m_renderer_operation        = RendererSettingsOperation::Reverting;
        return true;
    }

    void Editor::PollRendererSettingsOperation()
    {
        if ((m_renderer_operation != RendererSettingsOperation::Saving && m_renderer_operation != RendererSettingsOperation::Reverting) || !m_renderer_operation_future.valid() || m_renderer_operation_future.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        {
            return;
        }
        const auto operation = m_renderer_operation;
        VFSError   error     = VFSError::IOError;
        try
        {
            error = m_renderer_operation_future.get();
        }
        catch (...)
        {
            error = VFSError::IOError;
        }
        if (error != VFSError::OK)
        {
            m_renderer_operation = RendererSettingsOperation::Failed;
            return;
        }
        if (operation == RendererSettingsOperation::Saving)
        {
            m_renderer_settings  = m_renderer_operation_value;
            m_renderer_operation = RendererSettingsOperation::Saved;
        }
        else
        {
            m_renderer_operation = RendererSettingsOperation::Reverted;
        }
        m_renderer_preview_active = false;
    }

    void Editor::ClearRendererSettingsOperation()
    {
        if (m_renderer_operation != RendererSettingsOperation::Saving && m_renderer_operation != RendererSettingsOperation::Reverting)
        {
            m_renderer_operation = RendererSettingsOperation::Idle;
        }
    }
} // namespace Tetragrama
