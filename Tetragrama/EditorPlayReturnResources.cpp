#include <Tetragrama/EditorPlayReturnResources.h>
#include <Tetragrama/EditorScene.h>
#include <Tetragrama/EditorSceneCandidate.h>
#include <algorithm>
#include <limits>

using ZEngine::ECS::SceneCancelResult;
using ZEngine::ECS::SceneRequestId;
using ZEngine::Rendering::Scenes::AuthoringFrameMaterialCapture;

namespace Tetragrama
{
    bool EditorPlayReturnResources::Begin(Resources& resources, ZEngine::Applications::AppRenderPipeline& pipeline, EditorScene& authoring, const EditorSceneCandidate& candidate, uint64_t generation, const ZEngine::Rendering::Scenes::SceneInitialView& view, Resources::ScenePreparationSlotReservation& slot)
    {
        if (m_owner != std::this_thread::get_id() || m_state != State::Idle || !slot || !pipeline.Device || pipeline.Device->RRM != &resources || !generation || generation > std::numeric_limits<uint64_t>::max() - 2 || !view.Captured || !view.Width || !view.Height || !candidate.HasRetainedMeshVersions() || !candidate.HasRetainedMaterialBindings())
        {
            return false;
        }
        SceneRequestId request = {};
        if (!m_requests.Admit(generation + 1, &request))
        {
            return false;
        }
        if (!m_requests.TryStart(request))
        {
            (void) m_requests.Cancel(request);
            (void) m_requests.Acknowledge(request);
            return false;
        }
        Resources::SceneResourcePreparationResult source = {};
        if (!candidate.PollRenderResources(&source) || source.State != Resources::SceneResourcePreparationState::ResourcesRetained || source.Environment != Resources::SceneEnvironmentPreparationState::Ready || source.ExpectedGeneration != generation)
        {
            (void) m_requests.Cancel(request);
            (void) m_requests.FinishCleanup(request);
            (void) m_requests.Acknowledge(request);
            return false;
        }
        const Resources::SceneEnvironmentInput  environment = {authoring.Sky, authoring.CelestialLight, authoring.SkyRevision.value.load(std::memory_order_acquire), source.Id};
        const Resources::SceneInitialFrameInput frame       = {
            {authoring.Instances.data(), authoring.Instances.size()},
            authoring.PendingLights, authoring.Grid, view
        };
        Resources::SceneResourcePreparationId id = {};
        if (!resources.PrepareSceneResources(request, generation + 1, candidate.RequiredMeshes(), &id, Resources::ScenePreparationContent::MeshMaterials, &environment, &frame, true, nullptr, candidate.RetainedMeshVersions(), candidate.RetainedMaterialBindings(), true, true, &slot))
        {
            (void) m_requests.Cancel(request);
            (void) m_requests.FinishCleanup(request);
            (void) m_requests.Acknowledge(request);
            return false;
        }
        m_request              = request;
        m_id                   = id;
        m_resources            = &resources;
        m_pipeline             = &pipeline;
        m_authoring            = &authoring;
        m_candidate            = &candidate;
        m_authoring_generation = generation;
        m_instance_count       = authoring.Instances.size();
        m_instances_copied     = 0;
        m_release_requested    = false;
        m_state                = State::CopyingInstances;
        return true;
    }

    bool EditorPlayReturnResources::Pump()
    {
        if (m_owner != std::this_thread::get_id())
        {
            return false;
        }
        if (m_state == State::Releasing)
        {
            return ReleaseStep();
        }
        if (m_state != State::Idle && (!m_pipeline || !m_pipeline->Device || m_pipeline->Device->RRM != m_resources))
        {
            return false;
        }
        if (m_state == State::CopyingInstances)
        {
            if (!m_authoring || !m_candidate || m_authoring->Instances.size() != m_instance_count)
            {
                return false;
            }
            if (m_instances_copied < m_instance_count)
            {
                const size_t count = std::min(size_t{64}, m_instance_count - m_instances_copied);
                if (!m_resources->AppendSceneResourceInstances(m_id, {m_authoring->Instances.data() + m_instances_copied, count}))
                {
                    return false;
                }
                m_instances_copied += count;
                if (m_instances_copied < m_instance_count)
                {
                    return true;
                }
            }
            if (!m_pipeline->BeginAuthoringMaterialCapture(*m_resources, m_id, m_authoring_generation, m_candidate->RetainedMaterialBindings(), &m_capture_ticket))
            {
                // The capture handoff is shared with other render work. A busy
                // handoff is backpressure; the retained input stays valid.
                return true;
            }
            m_candidate = nullptr;
            m_authoring = nullptr;
            m_state     = State::Capturing;
        }
        if (m_state == State::Capturing)
        {
            AuthoringFrameMaterialCapture::Outcome outcome = {};
            if (!m_pipeline->PollAuthoringMaterialCapture(m_capture_ticket, &outcome))
            {
                return false;
            }
            if (outcome == AuthoringFrameMaterialCapture::Outcome::Pending)
            {
                return true;
            }
            if (!m_pipeline->AcknowledgeAuthoringMaterialCapture(m_capture_ticket))
            {
                return false;
            }
            m_capture_ticket = 0;
            if (outcome != AuthoringFrameMaterialCapture::Outcome::Captured)
            {
                return false;
            }
            m_state = State::Preparing;
        }
        if (m_state == State::Preparing || m_state == State::Ready)
        {
            Resources::SceneResourcePreparationResult result = {};
            if (!m_resources->PollSceneResourcePreparation(m_id, &result) || result.ExpectedGeneration != m_authoring_generation + 1 || result.State == Resources::SceneResourcePreparationState::Failed || result.State == Resources::SceneResourcePreparationState::Releasing)
            {
                return false;
            }
            if (result.State == Resources::SceneResourcePreparationState::ResourcesRetained && (result.Environment == Resources::SceneEnvironmentPreparationState::Ready || result.Environment == Resources::SceneEnvironmentPreparationState::NotRequested))
            {
                m_state = State::Ready;
            }
        }
        return true;
    }

    void EditorPlayReturnResources::TagFrame(ZEngine::Applications::RenderFrameState& frame) const
    {
        if (m_owner != std::this_thread::get_id() || m_state != State::Capturing || frame.SceneGeneration != m_authoring_generation)
        {
            return;
        }
        AuthoringFrameMaterialCapture::Outcome outcome = {};
        if (m_pipeline->PollAuthoringMaterialCapture(m_capture_ticket, &outcome) && outcome == AuthoringFrameMaterialCapture::Outcome::Pending)
        {
            frame.AuthoringMaterialCapture = m_capture_ticket;
        }
    }

    bool EditorPlayReturnResources::Ready() const noexcept
    {
        if (m_owner != std::this_thread::get_id() || m_state != State::Ready || !m_resources)
        {
            return false;
        }
        Resources::SceneResourcePreparationResult child       = {};
        Resources::SceneResourcePreparationResult source      = {};
        Resources::SceneEnvironmentPreparation    environment = {};
        return m_resources->PollSceneResourcePreparation(m_id, &child) && child.ExpectedGeneration == m_authoring_generation + 1 && child.State == Resources::SceneResourcePreparationState::ResourcesRetained && child.Environment == Resources::SceneEnvironmentPreparationState::Ready && m_resources->GetSceneEnvironmentPreparation(m_id, &environment) && !environment.Cancelled && environment.Input.SharedSource && m_resources->PollSceneResourcePreparation(environment.Input.SharedSource, &source) && source.ExpectedGeneration == m_authoring_generation &&
               source.State == Resources::SceneResourcePreparationState::ResourcesRetained && (source.Environment == Resources::SceneEnvironmentPreparationState::Ready || source.Environment == Resources::SceneEnvironmentPreparationState::Activated);
    }

    bool EditorPlayReturnResources::Cancel()
    {
        if (m_owner != std::this_thread::get_id() || m_state == State::Idle)
        {
            return false;
        }
        if (m_state != State::Releasing)
        {
            if (m_capture_ticket)
            {
                (void) m_pipeline->CancelAuthoringMaterialCapture(m_capture_ticket);
            }
            if (m_requests.Cancel(m_request) != SceneCancelResult::Cancelled)
            {
                return false;
            }
            m_authoring = nullptr;
            m_candidate = nullptr;
            m_state     = State::Releasing;
        }
        return ReleaseStep();
    }

    bool EditorPlayReturnResources::ReleaseStep()
    {
        if (m_capture_ticket)
        {
            AuthoringFrameMaterialCapture::Outcome outcome = {};
            if (!m_pipeline->PollAuthoringMaterialCapture(m_capture_ticket, &outcome) || outcome == AuthoringFrameMaterialCapture::Outcome::Pending)
            {
                return true;
            }
            if (!m_pipeline->AcknowledgeAuthoringMaterialCapture(m_capture_ticket))
            {
                return false;
            }
            m_capture_ticket = 0;
        }
        if (!m_release_requested)
        {
            if (!m_resources->ReleaseSceneResourcePreparation(m_id))
            {
                return false;
            }
            m_release_requested = true;
        }
        Resources::SceneResourcePreparationResult result = {};
        if (m_resources->PollSceneResourcePreparation(m_id, &result))
        {
            return true;
        }
        if (!m_requests.FinishCleanup(m_request) || !m_requests.Acknowledge(m_request))
        {
            return false;
        }
        m_request              = {};
        m_id                   = {};
        m_resources            = nullptr;
        m_pipeline             = nullptr;
        m_authoring_generation = 0;
        m_instances_copied     = 0;
        m_instance_count       = 0;
        m_release_requested    = false;
        m_state                = State::Idle;
        return true;
    }

    void EditorPlayReturnResources::ShutdownAfterReadersJoined()
    {
        if (m_owner != std::this_thread::get_id() || m_state == State::Idle)
        {
            return;
        }
        if (m_pipeline)
        {
            m_pipeline->DrainAuthoringMaterialCaptureAfterReadersJoined();
        }
        if (m_capture_ticket)
        {
            (void) m_pipeline->AcknowledgeAuthoringMaterialCapture(m_capture_ticket);
            m_capture_ticket = 0;
        }
        if (!m_release_requested)
        {
            (void) m_resources->ReleaseSceneResourcePreparation(m_id);
        }
        // Resource manager shutdown now owns the remaining GPU retirement.
        (void) m_requests.Cancel(m_request);
        (void) m_requests.FinishCleanup(m_request);
        (void) m_requests.Acknowledge(m_request);
        m_request   = {};
        m_id        = {};
        m_resources = nullptr;
        m_pipeline  = nullptr;
        m_authoring = nullptr;
        m_candidate = nullptr;
        m_state     = State::Idle;
    }
} // namespace Tetragrama
