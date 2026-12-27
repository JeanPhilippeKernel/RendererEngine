#pragma once

#include <stdint.h>

#if defined(_WIN32)
#define ZE_SCRIPT_CALL __cdecl
#else
#define ZE_SCRIPT_CALL
#endif

#ifdef __cplusplus
extern "C"
{
#endif

/** @file
 * In-process gameplay backend ABI. Pointer/length pairs are borrowed for the
 * call unless a function explicitly specifies a longer lifetime or transfer.
 * The first supported release is pending external loading and qualification.
 */
#define ZE_SCRIPT_ABI_MAJOR        UINT32_C(1)
#define ZE_SCRIPT_ABI_MINOR        UINT32_C(4)

#define ZE_SCRIPT_OK               INT32_C(0)
#define ZE_SCRIPT_INVALID_ARGUMENT INT32_C(1)
#define ZE_SCRIPT_INCOMPATIBLE_ABI INT32_C(2)
#define ZE_SCRIPT_INVALID_STATE    INT32_C(3)
#define ZE_SCRIPT_BACKEND_ERROR    INT32_C(4)
#define ZE_SCRIPT_BUFFER_TOO_SMALL INT32_C(5)
#define ZE_SCRIPT_RESTART_REQUIRED INT32_C(6)
#define ZE_SCRIPT_NOT_FOUND        INT32_C(7)

#define ZE_SCRIPT_CAP_CODE_RELOAD  UINT64_C(1)
#define ZE_SCRIPT_UUID_SIZE        16
#define ZE_SCRIPT_LOG_MAX_BYTES    1024
#define ZE_SCRIPT_LOG_INFO         UINT32_C(1)
#define ZE_SCRIPT_LOG_WARN         UINT32_C(2)
#define ZE_SCRIPT_LOG_ERROR        UINT32_C(3)
#define ZE_SCRIPT_MOTION_STATIC    UINT32_C(0)
#define ZE_SCRIPT_MOTION_KINEMATIC UINT32_C(1)
#define ZE_SCRIPT_MOTION_DYNAMIC   UINT32_C(2)

    typedef int32_t                         ZE_ScriptStatus;
    typedef uint64_t                        ZE_ScriptWorldId;
    typedef uint64_t                        ZE_ScriptInstanceId;
    typedef uint64_t                        ZE_ScriptCallToken;
    /** Opaque world-scoped Actor identity; never a native pointer or ECS ID. */
    typedef uint64_t                        ZE_ScriptActorHandle;

    /** Backend-owned opaque world; release it with destroy_world. */
    typedef struct ZE_ScriptBackendWorld    ZE_ScriptBackendWorld;
    /** Backend-owned reload plan; release it with release_plan. */
    typedef struct ZE_ScriptReloadPlan      ZE_ScriptReloadPlan;
    /** Unpublished replacement, consumed by publish_reload or discard_reload. */
    typedef struct ZE_ScriptReloadCandidate ZE_ScriptReloadCandidate;

    /** Borrowed UTF-8 text with an explicit byte length; no terminator required. */
    typedef struct ZE_ScriptText
    {
        const char* data;
        uint64_t    size;
    } ZE_ScriptText;

    /** Borrowed byte sequence with an explicit length. */
    typedef struct ZE_ScriptBytes
    {
        const uint8_t* data;
        uint64_t       size;
    } ZE_ScriptBytes;

    /** UUID in canonical 16-byte network order. */
    typedef struct ZE_ScriptUUID
    {
        uint8_t bytes[ZE_SCRIPT_UUID_SIZE];
    } ZE_ScriptUUID;
    typedef ZE_ScriptUUID ZE_ScriptAssetId;

#define ZE_SCRIPT_FIELD_NUMBER UINT32_C(1)
#define ZE_SCRIPT_FIELD_ACTOR  UINT32_C(2)

    /** Name and type of a host-owned field exposed to an instance. */
    typedef struct ZE_ScriptFieldDesc
    {
        uint32_t      struct_size;
        uint32_t      type;
        ZE_ScriptText key;
    } ZE_ScriptFieldDesc;

    /** Named input action and its configured positive and negative keys. */
    typedef struct ZE_ScriptActionDesc
    {
        uint32_t      struct_size;
        uint32_t      reserved;
        ZE_ScriptText name;
        ZE_ScriptText positive_key;
        ZE_ScriptText negative_key;
    } ZE_ScriptActionDesc;

    /** Identity, source and declared fields for one prepared script instance. */
    typedef struct ZE_ScriptInstanceDesc
    {
        uint32_t                  struct_size;
        uint32_t                  reserved;
        ZE_ScriptInstanceId       instance;
        ZE_ScriptActorHandle      actor;
        ZE_ScriptAssetId          asset;
        ZE_ScriptText             behavior;
        ZE_ScriptText             code_format;
        ZE_ScriptBytes            code;
        const ZE_ScriptFieldDesc* fields;
        uint64_t                  field_count;
    } ZE_ScriptInstanceDesc;

    /** Caller-owned diagnostic buffer. Size and required exclude the terminator;
     * capacity includes it. A nonempty valid buffer is NUL-terminated on write. */
    typedef struct ZE_ScriptDiagnostic
    {
        uint32_t struct_size;
        uint32_t reserved;
        char*    data;
        uint64_t capacity;
        uint64_t size;
        uint64_t required;
    } ZE_ScriptDiagnostic;

    /** Three-component value passed by copy across the ABI. */
    typedef struct ZE_ScriptVec3
    {
        float x;
        float y;
        float z;
    } ZE_ScriptVec3;

    /** Snapshot of a named action for the current fixed update. */
    typedef struct ZE_ScriptActionValue
    {
        float    axis;
        uint32_t is_button;
        uint32_t just_pressed;
    } ZE_ScriptActionValue;

    /** Copied local-space component values, never native ECS pointers. */
    typedef struct ZE_ScriptTransform
    {
        ZE_ScriptVec3 position;
        ZE_ScriptVec3 rotation_radians;
        ZE_ScriptVec3 scale;
    } ZE_ScriptTransform;

    /** Copied rigid body descriptor; reading it does not simulate physics. */
    typedef struct ZE_ScriptRigidBody
    {
        uint32_t motion_type; /* ZE_SCRIPT_MOTION_* */
        float    mass;
        float    friction;
        float    restitution;
    } ZE_ScriptRigidBody;

    /** Versioned host services. Callbacks validate tokens and world-scoped handles;
     * reads return copies and staged writes are invisible until host admission. */
    typedef struct ZE_ScriptHostAPI
    {
        uint32_t struct_size;
        uint32_t abi_major;
        uint32_t abi_minor;
        uint32_t reserved;
        void*    context;

        /** Read a named number field owned by the host. */
        ZE_ScriptStatus(ZE_SCRIPT_CALL* read_number)(void* context, ZE_ScriptCallToken token, ZE_ScriptInstanceId instance, ZE_ScriptText field, double* output);
        /** Resolve a declared Actor-reference field; NOT_FOUND means it was destroyed. */
        ZE_ScriptStatus(ZE_SCRIPT_CALL* read_reference)(void* context, ZE_ScriptCallToken token, ZE_ScriptInstanceId instance, ZE_ScriptText field, ZE_ScriptActorHandle* output);
        /** Read a named input action from the current step snapshot. */
        ZE_ScriptStatus(ZE_SCRIPT_CALL* read_action)(void* context, ZE_ScriptCallToken token, ZE_ScriptText action, ZE_ScriptActionValue* output);
        /** Resolve an admitted Actor UUID to a world-scoped handle. */
        ZE_ScriptStatus(ZE_SCRIPT_CALL* resolve_actor)(void* context, ZE_ScriptCallToken token, const ZE_ScriptUUID* uuid, ZE_ScriptActorHandle* output);
        /** Read an Actor's position from the current step snapshot. */
        ZE_ScriptStatus(ZE_SCRIPT_CALL* read_position)(void* context, ZE_ScriptCallToken token, ZE_ScriptActorHandle actor, ZE_ScriptVec3* output);
        /** Stage an admitted position write for publication after the step. */
        ZE_ScriptStatus(ZE_SCRIPT_CALL* stage_position)(void* context, ZE_ScriptCallToken token, ZE_ScriptActorHandle actor, const ZE_ScriptVec3* value);
        /** Stage an instance's status text for publication after the step. */
        ZE_ScriptStatus(ZE_SCRIPT_CALL* stage_status)(void* context, ZE_ScriptCallToken token, ZE_ScriptInstanceId instance, ZE_ScriptText text);
        /** Messages are borrowed and observable even if
         * an update later fails. Token zero identifies admitted initialization
         * or committed reload diagnostics, outside an update. */
        ZE_ScriptStatus(ZE_SCRIPT_CALL* log)(void* context, ZE_ScriptCallToken token, ZE_ScriptInstanceId instance, uint32_t level, ZE_ScriptText text);
        /** NOT_FOUND means the live Actor has no such
         * component. Values are snapshots; no ECS address escapes the host. */
        ZE_ScriptStatus(ZE_SCRIPT_CALL* read_transform)(void* context, ZE_ScriptCallToken token, ZE_ScriptActorHandle actor, ZE_ScriptTransform* output);
        /** Read a copied rigid body descriptor. */
        ZE_ScriptStatus(ZE_SCRIPT_CALL* read_rigid_body)(void* context, ZE_ScriptCallToken token, ZE_ScriptActorHandle actor, ZE_ScriptRigidBody* output);
        /** Queue destruction of the current Actor at the next safe boundary. */
        ZE_ScriptStatus(ZE_SCRIPT_CALL* destroy_actor)(void* context, ZE_ScriptCallToken token, ZE_ScriptActorHandle actor);
    } ZE_ScriptHostAPI;

    /** Descriptors and code are borrowed for create_world only. The backend must
     * retain its own admitted copies of anything needed after that call. */
    typedef struct ZE_ScriptWorldDesc
    {
        uint32_t                     struct_size;
        uint32_t                     reserved;
        ZE_ScriptWorldId             world;
        const ZE_ScriptInstanceDesc* instances;
        uint64_t                     instance_count;
        const ZE_ScriptActionDesc*   actions;
        uint64_t                     action_count;
        /** Optional source names indexed like instances, borrowed during creation. */
        const ZE_ScriptText*         source_names;
    } ZE_ScriptWorldDesc;

    /** Call-scoped fixed update identity, token and elapsed seconds. */
    typedef struct ZE_ScriptStepDesc
    {
        uint32_t            struct_size;
        uint32_t            reserved;
        ZE_ScriptCallToken  token;
        ZE_ScriptInstanceId instance;
        float               delta_seconds;
    } ZE_ScriptStepDesc;

    /** Immutable code and format remain borrowed until the plan is released.
     * A request changes code only; the admitted field schema is unchanged. */
    typedef struct ZE_ScriptReloadRequest
    {
        uint32_t         struct_size;
        uint32_t         reserved;
        ZE_ScriptWorldId world;
        uint64_t         request_generation;
        uint64_t         source_revision;
        ZE_ScriptAssetId asset;
        ZE_ScriptText    code_format;
        ZE_ScriptBytes   code;
        /** Optional updated source name, borrowed for the reload transaction. */
        ZE_ScriptText    source_name;
    } ZE_ScriptReloadRequest;

    /** Versioned backend lifecycle and optional transactional reload operations. */
    typedef struct ZE_ScriptBackendAPI
    {
        uint32_t struct_size;
        uint32_t abi_major;
        uint32_t abi_minor;
        uint32_t reserved;
        uint64_t capabilities;

        /** Prepare an unpublished world and return backend-owned state. */
        ZE_ScriptStatus(ZE_SCRIPT_CALL* create_world)(const ZE_ScriptHostAPI* host, const ZE_ScriptWorldDesc* desc, ZE_ScriptBackendWorld** output, ZE_ScriptDiagnostic* diagnostic);
        /** Activate a prepared world before its fixed updates. */
        ZE_ScriptStatus(ZE_SCRIPT_CALL* activate)(ZE_ScriptBackendWorld* world, ZE_ScriptDiagnostic* diagnostic);
        /** Run one instance under the host-provided call token. */
        ZE_ScriptStatus(ZE_SCRIPT_CALL* fixed_update)(ZE_ScriptBackendWorld* world, const ZE_ScriptStepDesc* step, ZE_ScriptDiagnostic* diagnostic);
        /** Run one Actor's variable-rate callback once per active game frame. */
        ZE_ScriptStatus(ZE_SCRIPT_CALL* frame_update)(ZE_ScriptBackendWorld* world, const ZE_ScriptStepDesc* step, ZE_ScriptDiagnostic* diagnostic);
        /** Retire one Actor's script before its entity and components are destroyed. */
        ZE_ScriptStatus(ZE_SCRIPT_CALL* stop_instance)(ZE_ScriptBackendWorld* world, const ZE_ScriptStepDesc* step, ZE_ScriptDiagnostic* diagnostic);
        /** Release a world and its backend-owned resources. */
        void(ZE_SCRIPT_CALL* destroy_world)(ZE_ScriptBackendWorld* world);

        /** Plan the complete reload unit; required when code reload is advertised. */
        ZE_ScriptStatus(ZE_SCRIPT_CALL* plan_reload)(ZE_ScriptBackendWorld* world, const ZE_ScriptReloadRequest* request, ZE_ScriptReloadPlan** output, ZE_ScriptDiagnostic* diagnostic);
        /** Report affected instances without publishing a partial result. */
        ZE_ScriptStatus(ZE_SCRIPT_CALL* read_affected)(const ZE_ScriptReloadPlan* plan, ZE_ScriptInstanceId* output, uint64_t capacity, uint64_t* required);
        /** Prepare unpublished replacements without mutating the active generation. */
        ZE_ScriptStatus(ZE_SCRIPT_CALL* prepare_reload)(ZE_ScriptBackendWorld* world, const ZE_ScriptReloadPlan* plan, ZE_ScriptReloadCandidate** output, ZE_ScriptDiagnostic* diagnostic);
        /** Publish and consume a prepared candidate at a safe boundary; must not fail. */
        void(ZE_SCRIPT_CALL* publish_reload)(ZE_ScriptBackendWorld* world, ZE_ScriptReloadCandidate* candidate);
        /** Destroy an unpublished candidate without changing active instances. */
        void(ZE_SCRIPT_CALL* discard_reload)(ZE_ScriptBackendWorld* world, ZE_ScriptReloadCandidate* candidate);
        /** Release a plan and end the request's borrowed source lifetime. */
        void(ZE_SCRIPT_CALL* release_plan)(ZE_ScriptBackendWorld* world, ZE_ScriptReloadPlan* plan);
        /** Publication transfers the candidate to the world but
         * does not destroy retired VMs. The host collects after publication. */
        void(ZE_SCRIPT_CALL* collect_retired)(ZE_ScriptBackendWorld* world);
    } ZE_ScriptBackendAPI;

    /** Negotiate a backend table for the host's major and maximum minor versions. */
    typedef const ZE_ScriptBackendAPI*(ZE_SCRIPT_CALL* ZE_ScriptBackendQuery)(uint32_t host_major, uint32_t host_max_minor);

#ifdef __cplusplus
}
#endif
