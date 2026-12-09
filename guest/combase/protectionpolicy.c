/*
 * Windows.Security.EnterpriseData.ProtectionPolicyManager: Windows Information Protection (WIP / EDP) policy queries.
 * Desktop apps such as Microsoft Office 2024 query IProtectionPolicyManagerStatics2::get_IsProtectionEnabled at
 * startup and throw an unhandled exception if the activation factory is absent. Mime has no enterprise data
 * protection policy configured, so protection is reported as disabled and access checks are allowed.
 */
#include "combase_private.h"
#include <mime/winrt_object.h>

const WCHAR CbProtectionPolicyManagerClass[] = L"Windows.Security.EnterpriseData.ProtectionPolicyManager";

MIME_DEFINE_GUID(IID_IProtectionPolicyManagerStatics, 0xC0BFFC66, 0x8C3D, 0x4D56, 0x88, 0x04, 0xC6, 0x8F, 0x0A, 0xD3,
                 0x2E, 0xC5);
MIME_DEFINE_GUID(IID_IProtectionPolicyManagerStatics2, 0xB68F9A8C, 0x39E0, 0x4649, 0xB2, 0xE4, 0x07, 0x0A, 0xB8, 0xA5,
                 0x79, 0xB3);
MIME_DEFINE_GUID(IID_IProtectionPolicyManagerStatics3, 0x48FF9E8C, 0x6A6F, 0x4D9F, 0xBC, 0xED, 0x18, 0xAB, 0x53, 0x7A,
                 0xA0, 0x15);
MIME_DEFINE_GUID(IID_IProtectionPolicyManagerStatics4, 0x20B794DB, 0xCCBD, 0x490F, 0x8C, 0x83, 0x49, 0xCC, 0xB7, 0x7A,
                 0xEA, 0x6C);

/* ProtectionPolicyEvaluationResult: Allowed = 0. EnforcementLevel: NoProtection = 0. */
typedef struct IProtectionPolicyManagerFactory IProtectionPolicyManagerFactory;
#define IProtectionPolicyManagerFactory_METHODS(T)                                                                     \
    MIME_INSPECTABLE_METHODS(T)                                                                                        \
    HRESULT(STDMETHODCALLTYPE *ActivateInstance)(T * This, IInspectable * *instance);
MIME_COM_INTERFACE(IProtectionPolicyManagerFactory)
WRT_INSPECTABLE_THUNKS(IProtectionPolicyManagerFactory)

typedef struct IProtectionPolicyManagerStatics IProtectionPolicyManagerStatics;
#define IProtectionPolicyManagerStatics_METHODS(T)                                                                     \
    MIME_INSPECTABLE_METHODS(T)                                                                                        \
    HRESULT(STDMETHODCALLTYPE *IsIdentityManaged)(T * This, HSTRING identity, BOOLEAN * result);                       \
    HRESULT(STDMETHODCALLTYPE *TryApplyProcessUIPolicy)(T * This, HSTRING identity, BOOLEAN * result);                 \
    HRESULT(STDMETHODCALLTYPE *ClearProcessUIPolicy)(T * This);                                                        \
    HRESULT(STDMETHODCALLTYPE *CreateCurrentThreadNetworkContext)(T * This, HSTRING identity,                          \
                                                                  IInspectable * *context);                            \
    HRESULT(STDMETHODCALLTYPE *GetPrimaryManagedIdentityForNetworkEndpointAsync)(T * This, IInspectable * endpoint,    \
                                                                                 IInspectable * *operation);           \
    HRESULT(STDMETHODCALLTYPE *RevokeContent)(T * This, HSTRING identity);                                             \
    HRESULT(STDMETHODCALLTYPE *GetForCurrentView)(T * This, IInspectable * *result);                                   \
    HRESULT(STDMETHODCALLTYPE *add_ProtectedAccessSuspending)(T * This, IInspectable * handler, INT64 * token);        \
    HRESULT(STDMETHODCALLTYPE *remove_ProtectedAccessSuspending)(T * This, INT64 token);                               \
    HRESULT(STDMETHODCALLTYPE *add_ProtectedAccessResumed)(T * This, IInspectable * handler, INT64 * token);           \
    HRESULT(STDMETHODCALLTYPE *remove_ProtectedAccessResumed)(T * This, INT64 token);                                  \
    HRESULT(STDMETHODCALLTYPE *add_ProtectedContentRevoked)(T * This, IInspectable * handler, INT64 * token);          \
    HRESULT(STDMETHODCALLTYPE *remove_ProtectedContentRevoked)(T * This, INT64 token);                                 \
    HRESULT(STDMETHODCALLTYPE *CheckAccess)(T * This, HSTRING source, HSTRING target, INT32 * result);                 \
    HRESULT(STDMETHODCALLTYPE *RequestAccessAsync)(T * This, HSTRING source, HSTRING target,                           \
                                                   IInspectable * *operation);
MIME_COM_INTERFACE(IProtectionPolicyManagerStatics)
WRT_INSPECTABLE_THUNKS(IProtectionPolicyManagerStatics)

typedef struct IProtectionPolicyManagerStatics2 IProtectionPolicyManagerStatics2;
#define IProtectionPolicyManagerStatics2_METHODS(T)                                                                    \
    MIME_INSPECTABLE_METHODS(T)                                                                                        \
    HRESULT(STDMETHODCALLTYPE *HasContentBeenRevokedSince)(T * This, HSTRING identity, INT64 since, BOOLEAN * result); \
    HRESULT(STDMETHODCALLTYPE *CheckAccessForApp)(T * This, HSTRING source, HSTRING app, INT32 * result);              \
    HRESULT(STDMETHODCALLTYPE *RequestAccessForAppAsync)(T * This, HSTRING source, HSTRING app,                        \
                                                         IInspectable * *operation);                                   \
    HRESULT(STDMETHODCALLTYPE *GetEnforcementLevel)(T * This, HSTRING identity, INT32 * result);                       \
    HRESULT(STDMETHODCALLTYPE *IsUserDecryptionAllowed)(T * This, HSTRING identity, BOOLEAN * result);                 \
    HRESULT(STDMETHODCALLTYPE *IsProtectionUnderLockRequired)(T * This, HSTRING identity, BOOLEAN * result);           \
    HRESULT(STDMETHODCALLTYPE *add_PolicyChanged)(T * This, IInspectable * handler, INT64 * token);                    \
    HRESULT(STDMETHODCALLTYPE *remove_PolicyChanged)(T * This, INT64 token);                                           \
    HRESULT(STDMETHODCALLTYPE *get_IsProtectionEnabled)(T * This, BOOLEAN * value);
MIME_COM_INTERFACE(IProtectionPolicyManagerStatics2)
WRT_INSPECTABLE_THUNKS(IProtectionPolicyManagerStatics2)

typedef struct IProtectionPolicyManagerStatics3 IProtectionPolicyManagerStatics3;
#define IProtectionPolicyManagerStatics3_METHODS(T)                                                                    \
    MIME_INSPECTABLE_METHODS(T)                                                                                        \
    HRESULT(STDMETHODCALLTYPE *RequestAccessWithAuditingInfoAsync)(T * This, HSTRING source, HSTRING target,           \
                                                                   IInspectable * audit, IInspectable * *operation);   \
    HRESULT(STDMETHODCALLTYPE *RequestAccessWithMessageAsync)(T * This, HSTRING source, HSTRING target,                \
                                                              IInspectable * audit, HSTRING message,                   \
                                                              IInspectable * *operation);                              \
    HRESULT(STDMETHODCALLTYPE *RequestAccessForAppWithAuditingInfoAsync)(T * This, HSTRING source, HSTRING app,        \
                                                                         IInspectable * audit,                         \
                                                                         IInspectable * *operation);                   \
    HRESULT(STDMETHODCALLTYPE *RequestAccessForAppWithMessageAsync)(T * This, HSTRING source, HSTRING app,             \
                                                                    IInspectable * audit, HSTRING message,             \
                                                                    IInspectable * *operation);                        \
    HRESULT(STDMETHODCALLTYPE *LogAuditEvent)(T * This, HSTRING source, HSTRING target, IInspectable * audit);
MIME_COM_INTERFACE(IProtectionPolicyManagerStatics3)
WRT_INSPECTABLE_THUNKS(IProtectionPolicyManagerStatics3)

typedef struct IProtectionPolicyManagerStatics4 IProtectionPolicyManagerStatics4;
#define IProtectionPolicyManagerStatics4_METHODS(T)                                                                    \
    MIME_INSPECTABLE_METHODS(T)                                                                                        \
    HRESULT(STDMETHODCALLTYPE *IsRoamableProtectionEnabled)(T * This, HSTRING identity, BOOLEAN * result);             \
    HRESULT(STDMETHODCALLTYPE *RequestAccessWithBehaviorAsync)(T * This, HSTRING source, HSTRING target,               \
                                                               IInspectable * audit, HSTRING message, INT32 behavior,  \
                                                               IInspectable * *operation);                             \
    HRESULT(STDMETHODCALLTYPE *RequestAccessForAppWithBehaviorAsync)(T * This, HSTRING source, HSTRING app,            \
                                                                     IInspectable * audit, HSTRING message,            \
                                                                     INT32 behavior, IInspectable * *operation);       \
    HRESULT(STDMETHODCALLTYPE *RequestAccessToFilesForAppAsync)(T * This, IInspectable * files, HSTRING app,           \
                                                                IInspectable * audit, IInspectable * *operation);      \
    HRESULT(STDMETHODCALLTYPE *RequestAccessToFilesForAppWithMessageAndBehaviorAsync)(                                 \
        T * This, IInspectable * files, HSTRING app, IInspectable * audit, HSTRING message, INT32 behavior,            \
        IInspectable * *operation);                                                                                    \
    HRESULT(STDMETHODCALLTYPE *RequestAccessToFilesForProcessAsync)(T * This, IInspectable * files, UINT32 pid,        \
                                                                    IInspectable * audit, IInspectable * *operation);  \
    HRESULT(STDMETHODCALLTYPE *RequestAccessToFilesForProcessWithMessageAndBehaviorAsync)(                             \
        T * This, IInspectable * files, UINT32 pid, IInspectable * audit, HSTRING message, INT32 behavior,             \
        IInspectable * *operation);                                                                                    \
    HRESULT(STDMETHODCALLTYPE *IsFileProtectionRequiredAsync)(T * This, IInspectable * target, HSTRING identity,       \
                                                              IInspectable * *operation);                              \
    HRESULT(STDMETHODCALLTYPE *IsFileProtectionRequiredForNewFileAsync)(T * This, IInspectable * folder,               \
                                                                        HSTRING identity, HSTRING file_name,           \
                                                                        IInspectable * *operation);                    \
    HRESULT(STDMETHODCALLTYPE *get_PrimaryManagedIdentity)(T * This, HSTRING * value);                                 \
    HRESULT(STDMETHODCALLTYPE *GetPrimaryManagedIdentityForIdentity)(T * This, HSTRING identity, HSTRING * value);
MIME_COM_INTERFACE(IProtectionPolicyManagerStatics4)
WRT_INSPECTABLE_THUNKS(IProtectionPolicyManagerStatics4)

static volatile LONG g_token = 1;

static HRESULT STDMETHODCALLTYPE ppm_activate(IProtectionPolicyManagerFactory *This, IInspectable **instance)
{
    if (!instance)
        return E_POINTER;
    *instance = nullptr;
    return E_NOTIMPL;
}

/* IProtectionPolicyManagerStatics */
static HRESULT STDMETHODCALLTYPE ppm_is_identity_managed(IProtectionPolicyManagerStatics *This, HSTRING identity,
                                                         BOOLEAN *result)
{
    if (!result)
        return E_POINTER;
    *result = FALSE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ppm_try_apply_ui(IProtectionPolicyManagerStatics *This, HSTRING identity,
                                                  BOOLEAN *result)
{
    if (!result)
        return E_POINTER;
    *result = FALSE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ppm_clear_ui(IProtectionPolicyManagerStatics *This)
{
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ppm_create_net_ctx(IProtectionPolicyManagerStatics *This, HSTRING identity,
                                                    IInspectable **context)
{
    if (!context)
        return E_POINTER;
    *context = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE ppm_get_primary_for_endpoint(IProtectionPolicyManagerStatics *This,
                                                              IInspectable *endpoint, IInspectable **operation)
{
    if (!operation)
        return E_POINTER;
    *operation = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE ppm_revoke_content(IProtectionPolicyManagerStatics *This, HSTRING identity)
{
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ppm_get_for_current_view(IProtectionPolicyManagerStatics *This, IInspectable **result)
{
    if (!result)
        return E_POINTER;
    *result = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE ppm_add_event_s1(IProtectionPolicyManagerStatics *This, IInspectable *handler,
                                                  INT64 *token)
{
    if (!token)
        return E_POINTER;
    *token = InterlockedIncrement(&g_token);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ppm_remove_event_s1(IProtectionPolicyManagerStatics *This, INT64 token)
{
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ppm_check_access(IProtectionPolicyManagerStatics *This, HSTRING source, HSTRING target,
                                                  INT32 *result)
{
    if (!result)
        return E_POINTER;
    *result = 0; /* ProtectionPolicyEvaluationResult_Allowed */
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ppm_request_access_async(IProtectionPolicyManagerStatics *This, HSTRING source,
                                                          HSTRING target, IInspectable **operation)
{
    if (!operation)
        return E_POINTER;
    *operation = nullptr;
    return E_NOTIMPL;
}

/* IProtectionPolicyManagerStatics2 */
static HRESULT STDMETHODCALLTYPE ppm_has_revoked_since(IProtectionPolicyManagerStatics2 *This, HSTRING identity,
                                                       INT64 since, BOOLEAN *result)
{
    if (!result)
        return E_POINTER;
    *result = FALSE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ppm_check_access_for_app(IProtectionPolicyManagerStatics2 *This, HSTRING source,
                                                          HSTRING app, INT32 *result)
{
    if (!result)
        return E_POINTER;
    *result = 0; /* ProtectionPolicyEvaluationResult_Allowed */
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ppm_request_access_for_app_async(IProtectionPolicyManagerStatics2 *This,
                                                                  HSTRING source, HSTRING app, IInspectable **operation)
{
    if (!operation)
        return E_POINTER;
    *operation = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE ppm_get_enforcement_level(IProtectionPolicyManagerStatics2 *This, HSTRING identity,
                                                           INT32 *result)
{
    if (!result)
        return E_POINTER;
    *result = 0; /* EnforcementLevel_NoProtection */
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ppm_is_user_decryption_allowed(IProtectionPolicyManagerStatics2 *This,
                                                                HSTRING identity, BOOLEAN *result)
{
    if (!result)
        return E_POINTER;
    *result = TRUE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ppm_is_under_lock_required(IProtectionPolicyManagerStatics2 *This, HSTRING identity,
                                                            BOOLEAN *result)
{
    if (!result)
        return E_POINTER;
    *result = FALSE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ppm_add_policy_changed(IProtectionPolicyManagerStatics2 *This, IInspectable *handler,
                                                        INT64 *token)
{
    if (!token)
        return E_POINTER;
    *token = InterlockedIncrement(&g_token);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ppm_remove_policy_changed(IProtectionPolicyManagerStatics2 *This, INT64 token)
{
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ppm_get_is_protection_enabled(IProtectionPolicyManagerStatics2 *This, BOOLEAN *value)
{
    if (!value)
        return E_POINTER;
    *value = FALSE;
    return S_OK;
}

/* IProtectionPolicyManagerStatics3 */
static HRESULT STDMETHODCALLTYPE ppm_req_audit_async(IProtectionPolicyManagerStatics3 *This, HSTRING source,
                                                     HSTRING target, IInspectable *audit, IInspectable **operation)
{
    if (!operation)
        return E_POINTER;
    *operation = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE ppm_req_msg_async(IProtectionPolicyManagerStatics3 *This, HSTRING source,
                                                   HSTRING target, IInspectable *audit, HSTRING message,
                                                   IInspectable **operation)
{
    if (!operation)
        return E_POINTER;
    *operation = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE ppm_log_audit(IProtectionPolicyManagerStatics3 *This, HSTRING source, HSTRING target,
                                               IInspectable *audit)
{
    return S_OK;
}

/* IProtectionPolicyManagerStatics4 */
static HRESULT STDMETHODCALLTYPE ppm_is_roamable_enabled(IProtectionPolicyManagerStatics4 *This, HSTRING identity,
                                                         BOOLEAN *result)
{
    if (!result)
        return E_POINTER;
    *result = FALSE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ppm_req_behavior_async(IProtectionPolicyManagerStatics4 *This, HSTRING source,
                                                        HSTRING target, IInspectable *audit, HSTRING message,
                                                        INT32 behavior, IInspectable **operation)
{
    if (!operation)
        return E_POINTER;
    *operation = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE ppm_req_files_app_async(IProtectionPolicyManagerStatics4 *This, IInspectable *files,
                                                         HSTRING app, IInspectable *audit, IInspectable **operation)
{
    if (!operation)
        return E_POINTER;
    *operation = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE ppm_req_files_app_msg_async(IProtectionPolicyManagerStatics4 *This,
                                                             IInspectable *files, HSTRING app, IInspectable *audit,
                                                             HSTRING message, INT32 behavior, IInspectable **operation)
{
    if (!operation)
        return E_POINTER;
    *operation = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE ppm_req_files_proc_async(IProtectionPolicyManagerStatics4 *This, IInspectable *files,
                                                          UINT32 pid, IInspectable *audit, IInspectable **operation)
{
    if (!operation)
        return E_POINTER;
    *operation = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE ppm_req_files_proc_msg_async(IProtectionPolicyManagerStatics4 *This,
                                                              IInspectable *files, UINT32 pid, IInspectable *audit,
                                                              HSTRING message, INT32 behavior, IInspectable **operation)
{
    if (!operation)
        return E_POINTER;
    *operation = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE ppm_is_file_prot_async(IProtectionPolicyManagerStatics4 *This, IInspectable *target,
                                                        HSTRING identity, IInspectable **operation)
{
    if (!operation)
        return E_POINTER;
    return CbAsyncFinished(CB_ASYNC_BOOL, S_OK, FALSE, nullptr, (void **)operation);
}

static HRESULT STDMETHODCALLTYPE ppm_is_new_file_prot_async(IProtectionPolicyManagerStatics4 *This,
                                                            IInspectable *folder, HSTRING identity, HSTRING file_name,
                                                            IInspectable **operation)
{
    if (!operation)
        return E_POINTER;
    return CbAsyncFinished(CB_ASYNC_BOOL, S_OK, FALSE, nullptr, (void **)operation);
}

static HRESULT STDMETHODCALLTYPE ppm_get_primary_managed_identity(IProtectionPolicyManagerStatics4 *This,
                                                                  HSTRING *value)
{
    if (!value)
        return E_POINTER;
    *value = nullptr;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ppm_get_primary_for_identity(IProtectionPolicyManagerStatics4 *This, HSTRING identity,
                                                              HSTRING *value)
{
    if (!value)
        return E_POINTER;
    *value = nullptr;
    return S_OK;
}

static const IProtectionPolicyManagerFactoryVtbl factory_vtbl = {
    WRT_INSPECTABLE_ENTRIES(IProtectionPolicyManagerFactory),
    ppm_activate,
};

static const IProtectionPolicyManagerStaticsVtbl statics1_vtbl = {
    WRT_INSPECTABLE_ENTRIES(IProtectionPolicyManagerStatics),
    ppm_is_identity_managed,
    ppm_try_apply_ui,
    ppm_clear_ui,
    ppm_create_net_ctx,
    ppm_get_primary_for_endpoint,
    ppm_revoke_content,
    ppm_get_for_current_view,
    ppm_add_event_s1,
    ppm_remove_event_s1,
    ppm_add_event_s1,
    ppm_remove_event_s1,
    ppm_add_event_s1,
    ppm_remove_event_s1,
    ppm_check_access,
    ppm_request_access_async,
};

static const IProtectionPolicyManagerStatics2Vtbl statics2_vtbl = {
    WRT_INSPECTABLE_ENTRIES(IProtectionPolicyManagerStatics2),
    ppm_has_revoked_since,
    ppm_check_access_for_app,
    ppm_request_access_for_app_async,
    ppm_get_enforcement_level,
    ppm_is_user_decryption_allowed,
    ppm_is_under_lock_required,
    ppm_add_policy_changed,
    ppm_remove_policy_changed,
    ppm_get_is_protection_enabled,
};

static const IProtectionPolicyManagerStatics3Vtbl statics3_vtbl = {
    WRT_INSPECTABLE_ENTRIES(IProtectionPolicyManagerStatics3),
    ppm_req_audit_async,
    ppm_req_msg_async,
    ppm_req_audit_async,
    ppm_req_msg_async,
    ppm_log_audit,
};

static const IProtectionPolicyManagerStatics4Vtbl statics4_vtbl = {
    WRT_INSPECTABLE_ENTRIES(IProtectionPolicyManagerStatics4),
    ppm_is_roamable_enabled,
    ppm_req_behavior_async,
    ppm_req_behavior_async,
    ppm_req_files_app_async,
    ppm_req_files_app_msg_async,
    ppm_req_files_proc_async,
    ppm_req_files_proc_msg_async,
    ppm_is_file_prot_async,
    ppm_is_new_file_prot_async,
    ppm_get_primary_managed_identity,
    ppm_get_primary_for_identity,
};

static void factory_destroy(WRT_OBJECT *object)
{
    object->Refs = 1;
}

static const WRT_CLASS factory_class = {
    CbProtectionPolicyManagerClass,
    5,
    {&IID_IActivationFactory, &IID_IProtectionPolicyManagerStatics, &IID_IProtectionPolicyManagerStatics2,
     &IID_IProtectionPolicyManagerStatics3, &IID_IProtectionPolicyManagerStatics4},
    0,
    factory_destroy,
};

static WRT_OBJECT g_factory;
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK make(PINIT_ONCE once, PVOID parameter, PVOID *context)
{
    const void *vtables[5] = {&factory_vtbl, &statics1_vtbl, &statics2_vtbl, &statics3_vtbl, &statics4_vtbl};
    WrtInit(&g_factory, &factory_class, vtables);
    return TRUE;
}

HRESULT CbProtectionPolicyManagerFactory(REFIID riid, void **factory)
{
    InitOnceExecuteOnce(&g_once, make, nullptr, nullptr);
    return WrtQuery(&g_factory.Ifaces[0], riid, factory);
}
