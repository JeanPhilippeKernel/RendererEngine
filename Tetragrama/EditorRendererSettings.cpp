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

        // The coroutine frame owns the directory anchor and values until the worker resumes it.
        // It never borrows the editor, panel, or live VFS context.
        struct SaveAwaiter
        {
            ZENGINE_COROUTINE_NAMESPACE::coroutine_handle<> Continuation = {};
            ZEngine::Helpers::Ref<VFSPublicationDirectory>  Directory    = {};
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
                    work->Error = work->Directory
                                      ->WithRoot(
                                          [](void* context, VFSPublicationRootLease& root) {
                                              const auto* settings = static_cast<const RendererSettings*>(context);
                                              return ZEngine::Rendering::SaveRendererSettings(root, *settings);
                                          },
                                          &work->Settings)
                                      .Error();
                    work->Directory.reset();
                    const auto continuation = work->Continuation;
                    continuation.resume();
                });
            }
            VFSError await_resume() const noexcept
            {
                return Error;
            }
        };

        std::future<VFSError> SaveAsync(ZEngine::Helpers::Ref<VFSPublicationDirectory> directory, RendererSettings settings)
        {
            co_return co_await SaveAwaiter{.Directory = std::move(directory), .Settings = settings};
        }

        // Revert uses the already committed in-memory copy and needs no disk I/O.
        std::future<VFSError> RevertAsync()
        {
            co_return VFSError::OK;
        }
    } // namespace

    bool Editor::BindRendererSettingsProject(IVFSContext* project)
    {
        m_renderer_settings_project = project;
        m_renderer_settings_directory.reset();
        if (!project)
        {
            return true;
        }
        const auto directory = VFSPath::Parse("/Settings");
        return directory.Succeeded() && project->PreparePublicationDirectory(directory.Value(), &m_renderer_settings_directory).Succeeded();
    }

    bool Editor::PreviewRendererSettings(const RendererSettings& settings)
    {
        if (!CanEditProjectRendererSettings() || !Session.OnOwnerThread() || !ZEngine::Rendering::ValidRendererSettings(settings) || m_renderer_operation == RendererSettingsOperation::Saving || m_renderer_operation == RendererSettingsOperation::Reverting)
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
        if (!CanEditProjectRendererSettings() || !Session.OnOwnerThread() || !ZEngine::Rendering::ValidRendererSettings(settings) || m_renderer_operation == RendererSettingsOperation::Saving || m_renderer_operation == RendererSettingsOperation::Reverting)
        {
            return false;
        }
        if (!m_renderer_settings_directory)
        {
            return false;
        }
        m_renderer_operation_value  = settings;
        m_renderer_operation_future = SaveAsync(m_renderer_settings_directory, settings);
        m_renderer_operation        = RendererSettingsOperation::Saving;
        return true;
    }

    bool Editor::RevertRendererSettings()
    {
        if (!CanEditProjectRendererSettings() || !Session.OnOwnerThread() || m_renderer_operation == RendererSettingsOperation::Saving || m_renderer_operation == RendererSettingsOperation::Reverting)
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
            // Keep the draft for retry, but do not leave an unsaved preview
            // active after a failed save.
            m_renderer_preview_active = false;
            m_renderer_operation      = RendererSettingsOperation::Failed;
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
