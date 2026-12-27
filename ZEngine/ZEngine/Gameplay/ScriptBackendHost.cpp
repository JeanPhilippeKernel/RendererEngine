#include <ZEngine/Gameplay/ScriptBackendHost.h>
#include <ZEngine/Profiling/Profiling.h>
#include <cmath>
#include <cstddef>

namespace ZEngine::Gameplay
{
    struct ScriptHostCallLease
    {
        bool&              Busy;
        bool&              ResetPending;
        ScriptBackendHost& Host;
        ScriptHostCallLease(bool& busy, bool& pending, ScriptBackendHost& host) noexcept : Busy(busy), ResetPending(pending), Host(host)
        {
            Busy = true;
        }
        ~ScriptHostCallLease()
        {
            Busy = false;
            if (ResetPending)
            {
                ResetPending = false;
                Host.Reset();
            }
        }
    };

    static bool EqualAsset(const ZE_ScriptAssetId& a, const ZE_ScriptAssetId& b) noexcept
    {
        for (size_t i = 0; i < ZE_SCRIPT_UUID_SIZE; ++i)
        {
            if (a.bytes[i] != b.bytes[i])
            {
                return false;
            }
        }
        return true;
    }

    ScriptBackendHost::~ScriptBackendHost()
    {
        Reset();
    }

    size_t ScriptBackendHost::FindActiveInstance(ZE_ScriptInstanceId instance) const noexcept
    {
        for (size_t i = 0; i < m_instance_count; ++i)
        {
            if (m_instances[i].Id == instance && m_instances[i].Active)
            {
                return i;
            }
        }
        return m_instance_count;
    }

    ZE_ScriptStatus ScriptBackendHost::Admit(ZE_ScriptBackendQuery query) noexcept
    {
        if (!query)
        {
            return ZE_SCRIPT_INVALID_ARGUMENT;
        }
        if (m_admitted || m_world || m_busy)
        {
            return ZE_SCRIPT_INVALID_STATE;
        }
        ScriptHostCallLease        lease{m_busy, m_reset_pending, *this};
        const ZE_ScriptBackendAPI* api = query(ZE_SCRIPT_ABI_MAJOR, ZE_SCRIPT_ABI_MINOR);
        if (m_reset_pending)
        {
            return ZE_SCRIPT_INVALID_STATE;
        }
        constexpr size_t required = offsetof(ZE_ScriptBackendAPI, destroy_world) + sizeof(ZE_ScriptBackendAPI::destroy_world);
        if (!api || api->struct_size < required || api->abi_major != ZE_SCRIPT_ABI_MAJOR || api->abi_minor != ZE_SCRIPT_ABI_MINOR || api->reserved || !api->create_world || !api->activate || !api->fixed_update || !api->frame_update || !api->stop_instance || !api->destroy_world)
        {
            return ZE_SCRIPT_INCOMPATIBLE_ABI;
        }
        if (api->capabilities & ZE_SCRIPT_CAP_CODE_RELOAD)
        {
            constexpr size_t reload_required = offsetof(ZE_ScriptBackendAPI, collect_retired) + sizeof(ZE_ScriptBackendAPI::collect_retired);
            if (api->struct_size < reload_required || !api->plan_reload || !api->read_affected || !api->prepare_reload || !api->publish_reload || !api->discard_reload || !api->release_plan || !api->collect_retired)
            {
                return ZE_SCRIPT_INCOMPATIBLE_ABI;
            }
            m_api.plan_reload     = api->plan_reload;
            m_api.read_affected   = api->read_affected;
            m_api.prepare_reload  = api->prepare_reload;
            m_api.publish_reload  = api->publish_reload;
            m_api.discard_reload  = api->discard_reload;
            m_api.release_plan    = api->release_plan;
            m_api.collect_retired = api->collect_retired;
        }
        m_api.struct_size   = api->struct_size < sizeof(m_api) ? api->struct_size : static_cast<uint32_t>(sizeof(m_api));
        m_api.abi_major     = api->abi_major;
        m_api.abi_minor     = api->abi_minor;
        m_api.capabilities  = api->capabilities;
        m_api.create_world  = api->create_world;
        m_api.activate      = api->activate;
        m_api.fixed_update  = api->fixed_update;
        m_api.frame_update  = api->frame_update;
        m_api.stop_instance = api->stop_instance;
        m_api.destroy_world = api->destroy_world;
        m_admitted          = true;
        return ZE_SCRIPT_OK;
    }

    ZE_ScriptStatus ScriptBackendHost::Prepare(const ZE_ScriptHostAPI& host, const ZE_ScriptWorldDesc& desc, ZE_ScriptDiagnostic* diagnostic) noexcept
    {
        if (!m_admitted || m_world || m_busy)
        {
            return ZE_SCRIPT_INVALID_STATE;
        }
        constexpr size_t required = sizeof(ZE_ScriptHostAPI);
        if (host.struct_size < required || host.abi_major != ZE_SCRIPT_ABI_MAJOR || host.abi_minor != ZE_SCRIPT_ABI_MINOR || host.reserved || desc.struct_size < sizeof(ZE_ScriptWorldDesc) || desc.reserved || !desc.world || desc.instance_count > MaxInstances || (desc.instance_count && !desc.instances) || (desc.action_count && !desc.actions))
        {
            return ZE_SCRIPT_INVALID_ARGUMENT;
        }
        for (size_t i = 0; i < desc.instance_count; ++i)
        {
            if (desc.instances[i].struct_size < sizeof(ZE_ScriptInstanceDesc) || !desc.instances[i].instance)
            {
                return ZE_SCRIPT_INVALID_ARGUMENT;
            }
            for (size_t j = 0; j < i; ++j)
            {
                if (desc.instances[i].instance == desc.instances[j].instance)
                {
                    return ZE_SCRIPT_INVALID_ARGUMENT;
                }
            }
        }
        ScriptHostCallLease lease{m_busy, m_reset_pending, *this};
        m_host                           = host;
        m_host.struct_size               = sizeof(m_host);
        ZE_ScriptBackendWorld* candidate = nullptr;
        const auto             status    = m_api.create_world(&m_host, &desc, &candidate, diagnostic);
        if (status != ZE_SCRIPT_OK || !candidate || m_reset_pending)
        {
            if (candidate)
            {
                m_api.destroy_world(candidate);
            }
            m_host = {};
            return m_reset_pending ? ZE_SCRIPT_INVALID_STATE : status == ZE_SCRIPT_OK ? ZE_SCRIPT_BACKEND_ERROR : status;
        }
        m_world          = candidate;
        m_world_id       = desc.world;
        m_instance_count = static_cast<size_t>(desc.instance_count);
        for (size_t i = 0; i < m_instance_count; ++i)
        {
            m_instances[i] = {desc.instances[i].instance, desc.instances[i].asset, true};
        }
        return ZE_SCRIPT_OK;
    }

    ZE_ScriptStatus ScriptBackendHost::Activate(ZE_ScriptDiagnostic* diagnostic) noexcept
    {
        if (!m_world || m_activated || m_failed || m_busy)
        {
            return ZE_SCRIPT_INVALID_STATE;
        }
        ScriptHostCallLease lease{m_busy, m_reset_pending, *this};
        const auto          status = m_api.activate(m_world, diagnostic);
        if (m_reset_pending)
        {
            return ZE_SCRIPT_INVALID_STATE;
        }
        if (status == ZE_SCRIPT_OK)
        {
            m_activated = true;
        }
        else
        {
            m_failed = true;
        }
        return status;
    }

    ZE_ScriptStatus ScriptBackendHost::Update(const ZE_ScriptStepDesc& step, ZE_ScriptDiagnostic* diagnostic) noexcept
    {
        if (!m_world || !m_activated || m_failed || m_busy)
        {
            return ZE_SCRIPT_INVALID_STATE;
        }
        if (step.struct_size < sizeof(ZE_ScriptStepDesc) || step.reserved || !step.token || !step.instance || !std::isfinite(step.delta_seconds))
        {
            return ZE_SCRIPT_INVALID_ARGUMENT;
        }
        if (FindActiveInstance(step.instance) == m_instance_count)
        {
            return ZE_SCRIPT_INVALID_STATE;
        }
        ScriptHostCallLease lease{m_busy, m_reset_pending, *this};
        const auto          status = m_api.fixed_update(m_world, &step, diagnostic);
        if (m_reset_pending)
        {
            return ZE_SCRIPT_INVALID_STATE;
        }
        if (status != ZE_SCRIPT_OK)
        {
            m_failed = true;
        }
        return status;
    }

    ZE_ScriptStatus ScriptBackendHost::Stop(const ZE_ScriptStepDesc& step, ZE_ScriptDiagnostic* diagnostic) noexcept
    {
        if (!m_world || !m_activated || m_busy)
        {
            return ZE_SCRIPT_INVALID_STATE;
        }
        if (step.struct_size < sizeof(ZE_ScriptStepDesc) || step.reserved || !step.token || !step.instance)
        {
            return ZE_SCRIPT_INVALID_ARGUMENT;
        }
        const auto index = FindActiveInstance(step.instance);
        if (index == m_instance_count)
        {
            return ZE_SCRIPT_INVALID_STATE;
        }
        ScriptHostCallLease lease{m_busy, m_reset_pending, *this};
        const auto          status = m_api.stop_instance(m_world, &step, diagnostic);
        m_instances[index].Active  = false;
        return m_reset_pending ? ZE_SCRIPT_INVALID_STATE : status;
    }

    ZE_ScriptStatus ScriptBackendHost::Frame(const ZE_ScriptStepDesc& step, ZE_ScriptDiagnostic* diagnostic) noexcept
    {
        if (!m_world || !m_activated || m_failed || m_busy)
        {
            return ZE_SCRIPT_INVALID_STATE;
        }
        if (step.struct_size < sizeof(ZE_ScriptStepDesc) || step.reserved || !step.token || !step.instance || !std::isfinite(step.delta_seconds) || step.delta_seconds < 0.f)
        {
            return ZE_SCRIPT_INVALID_ARGUMENT;
        }
        if (FindActiveInstance(step.instance) == m_instance_count)
        {
            return ZE_SCRIPT_INVALID_STATE;
        }
        ScriptHostCallLease lease{m_busy, m_reset_pending, *this};
        const auto          status = m_api.frame_update(m_world, &step, diagnostic);
        if (m_reset_pending)
        {
            return ZE_SCRIPT_INVALID_STATE;
        }
        if (status != ZE_SCRIPT_OK)
        {
            m_failed = true;
        }
        return status;
    }

    ZE_ScriptStatus ScriptBackendHost::Reload(const ZE_ScriptReloadRequest& request, ReloadValidator validate, void* context, ZE_ScriptDiagnostic* diagnostic) noexcept
    {
        ZENGINE_PROFILE_SCOPE("Gameplay.ScriptReload.Transaction");
        if (!m_world || !m_activated || m_failed || m_busy)
        {
            return ZE_SCRIPT_INVALID_STATE;
        }
        if (!(m_api.capabilities & ZE_SCRIPT_CAP_CODE_RELOAD))
        {
            return ZE_SCRIPT_RESTART_REQUIRED;
        }
        if (request.struct_size < sizeof(request) || request.reserved || request.world != m_world_id || !request.request_generation || request.request_generation <= m_request_generation || !request.source_revision || !request.code.data || !request.code.size || !request.code_format.data || !request.code_format.size || !validate || EqualAsset(request.asset, ZE_ScriptAssetId{}))
        {
            return ZE_SCRIPT_INVALID_ARGUMENT;
        }
        size_t expected = 0;
        for (size_t i = 0; i < m_instance_count; ++i)
        {
            if (m_instances[i].Active && EqualAsset(m_instances[i].Asset, request.asset))
            {
                ++expected;
            }
        }
        if (!expected)
        {
            return ZE_SCRIPT_NOT_FOUND;
        }
        ScriptHostCallLease lease{m_busy, m_reset_pending, *this};
        m_request_generation = request.request_generation;
        if (!validate(context, request) || m_reset_pending)
        {
            return ZE_SCRIPT_INVALID_STATE;
        }
        ZE_ScriptReloadPlan* plan   = nullptr;
        auto                 status = m_api.plan_reload(m_world, &request, &plan, diagnostic);
        if (status != ZE_SCRIPT_OK || !plan || m_reset_pending)
        {
            if (plan)
            {
                m_api.release_plan(m_world, plan);
            }
            return m_reset_pending ? ZE_SCRIPT_INVALID_STATE : status == ZE_SCRIPT_OK ? ZE_SCRIPT_BACKEND_ERROR : status;
        }
        uint64_t count                                                           = 0;
        status                                                                   = m_api.read_affected(plan, nullptr, 0, &count);
        Core::Containers::FixedArray<ZE_ScriptInstanceId, MaxInstances> affected = {};
        if (status == ZE_SCRIPT_OK && count && count <= affected.size())
        {
            uint64_t reported = 0;
            status            = m_api.read_affected(plan, affected.data(), count, &reported);
            if (status == ZE_SCRIPT_OK && reported != count)
            {
                status = ZE_SCRIPT_BACKEND_ERROR;
            }
        }
        else
        {
            status = ZE_SCRIPT_BACKEND_ERROR;
        }
        size_t changed = 0;
        for (size_t i = 0; status == ZE_SCRIPT_OK && i < count; ++i)
        {
            size_t found = 0;
            while (found < m_instance_count && m_instances[found].Id != affected[i])
            {
                ++found;
            }
            if (found == m_instance_count || !m_instances[found].Active)
            {
                status = ZE_SCRIPT_BACKEND_ERROR;
                break;
            }
            for (size_t j = 0; j < i; ++j)
            {
                if (affected[j] == affected[i])
                {
                    status = ZE_SCRIPT_BACKEND_ERROR;
                }
            }
            if (EqualAsset(m_instances[found].Asset, request.asset))
            {
                ++changed;
            }
        }
        if (status != ZE_SCRIPT_OK || changed != expected || m_reset_pending)
        {
            m_api.release_plan(m_world, plan);
            return m_reset_pending ? ZE_SCRIPT_INVALID_STATE : status == ZE_SCRIPT_OK ? ZE_SCRIPT_BACKEND_ERROR : status;
        }
        ZE_ScriptReloadCandidate* candidate = nullptr;
        status                              = m_api.prepare_reload(m_world, plan, &candidate, diagnostic);
        if (status == ZE_SCRIPT_OK && candidate && !m_reset_pending)
        {
            Core::Containers::FixedArray<ZE_ScriptInstanceId, MaxInstances> rechecked = {};
            uint64_t                                                        reported  = 0;
            status                                                                    = m_api.read_affected(plan, rechecked.data(), count, &reported);
            if (status == ZE_SCRIPT_OK && reported != count)
            {
                status = ZE_SCRIPT_BACKEND_ERROR;
            }
            for (size_t i = 0; status == ZE_SCRIPT_OK && i < count; ++i)
            {
                if (rechecked[i] != affected[i])
                {
                    status = ZE_SCRIPT_BACKEND_ERROR;
                }
            }
        }
        const bool valid = status == ZE_SCRIPT_OK && candidate && !m_reset_pending && validate(context, request) && !m_reset_pending;
        if (!valid)
        {
            if (candidate)
            {
                m_api.discard_reload(m_world, candidate);
            }
            m_api.release_plan(m_world, plan);
            return m_reset_pending ? ZE_SCRIPT_INVALID_STATE : status != ZE_SCRIPT_OK ? status : candidate ? ZE_SCRIPT_INVALID_STATE : ZE_SCRIPT_BACKEND_ERROR;
        }
        m_api.publish_reload(m_world, candidate);
        m_api.release_plan(m_world, plan);
        m_api.collect_retired(m_world);
        return ZE_SCRIPT_OK;
    }

    void ScriptBackendHost::Reset() noexcept
    {
        if (m_busy)
        {
            m_reset_pending = true;
            return;
        }
        ScriptHostCallLease lease{m_busy, m_reset_pending, *this};
        if (m_world)
        {
            m_api.destroy_world(m_world);
            m_world = nullptr;
        }
        m_activated          = false;
        m_failed             = false;
        m_host               = {};
        m_world_id           = 0;
        m_instance_count     = 0;
        m_request_generation = 0;
    }
} // namespace ZEngine::Gameplay
