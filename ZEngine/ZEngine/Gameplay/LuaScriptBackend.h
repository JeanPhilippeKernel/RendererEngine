#pragma once

#include <ZEngine/Gameplay/ScriptBackendABI.h>

#define ZE_LUA_SCRIPT_FORMAT       "text/x-lua"

#ifdef __cplusplus
extern "C"
{
#endif

    /** Negotiate the statically linked Lua adapter's backend API. */
    const ZE_ScriptBackendAPI* ZE_SCRIPT_CALL ZE_QueryLuaScriptBackend(uint32_t host_major, uint32_t host_max_minor);

#ifdef __cplusplus
}
#endif
