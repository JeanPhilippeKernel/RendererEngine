#pragma once

#include <ZEngine/Gameplay/ScriptBackendABI.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define FAKE_BACKEND_VALID            UINT32_C(0)
#define FAKE_BACKEND_TRUNCATED        UINT32_C(1)
#define FAKE_BACKEND_WRONG_MAJOR      UINT32_C(2)
#define FAKE_BACKEND_NEWER_MINOR      UINT32_C(3)
#define FAKE_BACKEND_MISSING_CALLBACK UINT32_C(4)
#define FAKE_BACKEND_PARTIAL_RELOAD   UINT32_C(5)
#define FAKE_BACKEND_CREATE_FAIL      UINT32_C(6)
#define FAKE_BACKEND_ACTIVATE_FAIL    UINT32_C(7)
#define FAKE_BACKEND_UPDATE_FAIL      UINT32_C(8)
#define FAKE_BACKEND_REQUIRED_PREFIX  UINT32_C(9)
#define FAKE_BACKEND_NULL_WORLD       UINT32_C(10)
#define FAKE_BACKEND_RELOAD_VALID     UINT32_C(11)
#define FAKE_BACKEND_RELOAD_OMITS     UINT32_C(12)
#define FAKE_BACKEND_RELOAD_DUPLICATE UINT32_C(13)
#define FAKE_BACKEND_RELOAD_UNKNOWN   UINT32_C(14)
#define FAKE_BACKEND_RELOAD_FAIL      UINT32_C(15)
#define FAKE_BACKEND_RELOAD_CHANGED   UINT32_C(16)

    void                                      FakeBackendReset(uint32_t mode);
    uint32_t                                  FakeBackendCreated(void);
    uint32_t                                  FakeBackendActivated(void);
    uint32_t                                  FakeBackendUpdated(void);
    uint32_t                                  FakeBackendDestroyed(void);
    uint32_t                                  FakeBackendPublished(void);
    uint32_t                                  FakeBackendDiscarded(void);
    uint32_t                                  FakeBackendReleasedPlans(void);
    uint32_t                                  FakeBackendCollected(void);
    uint64_t                                  FakeBackendLayout(uint32_t index);
    const ZE_ScriptBackendAPI* ZE_SCRIPT_CALL FakeBackendQuery(uint32_t host_major, uint32_t host_max_minor);

#ifdef __cplusplus
}
#endif
