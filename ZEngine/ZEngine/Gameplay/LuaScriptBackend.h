#pragma once

#include <ZEngine/Gameplay/ScriptBackendABI.h>

#define ZE_LUA_SCRIPT_FORMAT       "text/x-lua"
/** Compatibility action names for legacy Lua callbacks with no action map. */
#define ZE_LUA_LEGACY_MOVE_ACTION  "zengine.legacy.move_x"
#define ZE_LUA_LEGACY_RESET_ACTION "zengine.legacy.reset"

#ifdef __cplusplus
extern "C"
{
#endif

    /** Negotiate the statically linked Lua adapter's backend API. */
    const ZE_ScriptBackendAPI* ZE_SCRIPT_CALL ZE_QueryLuaScriptBackend(uint32_t host_major, uint32_t host_max_minor);

#ifdef __cplusplus
}
#endif
