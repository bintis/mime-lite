/*
 * Windows.Management.Deployment.PackageManager: queries installed MSIX/AppX packages.
 * Mime currently has no installed Store/Centennial packages, so package queries return empty collections.
 */
#include "combase_private.h"
#include <mime/winrt_object.h>
#include <mime/win32/winrt_async.h>

const WCHAR CbPackageManagerClass[] = L"Windows.Management.Deployment.PackageManager";

static const IID IID_IPackageManager_ = {
    0x9A7D4B65, 0x5E8F, 0x4FC7, {0xA2, 0xE5, 0x7F, 0x69, 0x25, 0xCB, 0x8B, 0x53}
};
static const IID IID_IPackageManager2_ = {
    0xF7AAD08D, 0x0840, 0x46F2, {0xB5, 0xD8, 0xCA, 0xD4, 0x76, 0x93, 0xA0, 0x95}
};
static const IID IID_IPackageManager3_ = {
    0xDAAD9948, 0x36F1, 0x41A7, {0x91, 0x88, 0xBC, 0x26, 0x3E, 0x0D, 0xCB, 0x72}
};
static const IID IID_IPackageManager9_ = {
    0x1AA79035, 0xCC71, 0x4B2E, {0x80, 0xA6, 0xC7, 0x04, 0x1D, 0x85, 0x79, 0xA7}
};

/* ------------------------------------------------------------------ empty IVector<Package> */

typedef struct IVectorPackage IVectorPackage;
#define IVectorPackage_METHODS(T)                                                                                      \
    MIME_INSPECTABLE_METHODS(T)                                                                                        \
    HRESULT(STDMETHODCALLTYPE *GetAt)(T * This, UINT32 index, void **item);                                            \
    HRESULT(STDMETHODCALLTYPE *get_Size)(T * This, UINT32 * size);                                                     \
    HRESULT(STDMETHODCALLTYPE *GetView)(T * This, void **view);                                                        \
    HRESULT(STDMETHODCALLTYPE *IndexOf)(T * This, void *value, UINT32 *index, BOOLEAN *found);                         \
    HRESULT(STDMETHODCALLTYPE *SetAt)(T * This, UINT32 index, void *value);                                            \
    HRESULT(STDMETHODCALLTYPE *InsertAt)(T * This, UINT32 index, void *value);                                         \
    HRESULT(STDMETHODCALLTYPE *RemoveAt)(T * This, UINT32 index);                                                      \
    HRESULT(STDMETHODCALLTYPE *Append)(T * This, void *value);                                                         \
    HRESULT(STDMETHODCALLTYPE *RemoveAtEnd)(T * This);                                                                 \
    HRESULT(STDMETHODCALLTYPE *Clear)(T * This);                                                                       \
    HRESULT(STDMETHODCALLTYPE *GetMany)(T * This, UINT32 start, UINT32 capacity, void **items, UINT32 *actual);        \
    HRESULT(STDMETHODCALLTYPE *ReplaceAll)(T * This, UINT32 count, void **items);
MIME_COM_INTERFACE(IVectorPackage)

WRT_INSPECTABLE_THUNKS(IVectorPackage)

static HRESULT STDMETHODCALLTYPE pkgvec_get_at(IVectorPackage *This, UINT32 index, void **item)
{
    if (!item)
        return E_POINTER;
    *item = nullptr;
    return E_BOUNDS;
}

static HRESULT STDMETHODCALLTYPE pkgvec_size(IVectorPackage *This, UINT32 *size)
{
    if (!size)
        return E_POINTER;
    *size = 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE pkgvec_get_view(IVectorPackage *This, void **view)
{
    if (!view)
        return E_POINTER;
    *view = nullptr;
    return CbNewVectorView(CB_VECTOR_PACKAGES, nullptr, 0, view);
}

static HRESULT STDMETHODCALLTYPE pkgvec_index_of(IVectorPackage *This, void *value, UINT32 *index, BOOLEAN *found)
{
    if (!index || !found)
        return E_POINTER;
    *index = 0;
    *found = FALSE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE pkgvec_set_at(IVectorPackage *This, UINT32 index, void *value)
{
    return E_BOUNDS;
}

static HRESULT STDMETHODCALLTYPE pkgvec_insert_at(IVectorPackage *This, UINT32 index, void *value)
{
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pkgvec_remove_at(IVectorPackage *This, UINT32 index)
{
    return E_BOUNDS;
}

static HRESULT STDMETHODCALLTYPE pkgvec_append(IVectorPackage *This, void *value)
{
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pkgvec_remove_end(IVectorPackage *This)
{
    return E_BOUNDS;
}

static HRESULT STDMETHODCALLTYPE pkgvec_clear(IVectorPackage *This)
{
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE pkgvec_get_many(IVectorPackage *This, UINT32 start, UINT32 capacity, void **items,
                                                 UINT32 *actual)
{
    if (!actual)
        return E_POINTER;
    *actual = 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE pkgvec_replace_all(IVectorPackage *This, UINT32 count, void **items)
{
    return count ? E_NOTIMPL : S_OK;
}

static const IVectorPackageVtbl g_pkgvec_vtbl = {
    WRT_INSPECTABLE_ENTRIES(IVectorPackage),
    pkgvec_get_at,
    pkgvec_size,
    pkgvec_get_view,
    pkgvec_index_of,
    pkgvec_set_at,
    pkgvec_insert_at,
    pkgvec_remove_at,
    pkgvec_append,
    pkgvec_remove_end,
    pkgvec_clear,
    pkgvec_get_many,
    pkgvec_replace_all,
};

WRT_INSPECTABLE_THUNKS(IIterableAny)

static HRESULT STDMETHODCALLTYPE pkgvec_first(IIterableAny *This, IIteratorAny **iterator)
{
    if (!iterator)
        return E_POINTER;
    *iterator = nullptr;
    IUnknown *view = nullptr;
    HRESULT hr = CbNewVectorView(CB_VECTOR_PACKAGES, nullptr, 0, (void **)&view);
    if (FAILED(hr))
        return hr;
    IIterableAny *iterable = nullptr;
    hr = view->lpVtbl->QueryInterface(view, &IID_IIterablePackage, (void **)&iterable);
    view->lpVtbl->Release(view);
    if (FAILED(hr))
        return hr;
    hr = iterable->lpVtbl->First(iterable, iterator);
    iterable->lpVtbl->Release(iterable);
    return hr;
}

static const IIterableAnyVtbl g_pkgvec_iter_vtbl = {
    WRT_INSPECTABLE_ENTRIES(IIterableAny),
    pkgvec_first,
};

static void pkgvec_destroy(WRT_OBJECT *object)
{
    CbFree(object);
}

static const WRT_CLASS g_pkgvec_class = {
    L"Windows.Foundation.Collections.IVector`1<Windows.ApplicationModel.Package>",
    2,
    {&IID_IVectorPackage, &IID_IIterablePackage},
    0,
    pkgvec_destroy,
};

static HRESULT empty_packages_vector(IVectorPackage **packages)
{
    if (!packages)
        return E_POINTER;
    *packages = nullptr;
    WRT_OBJECT *object = CbAlloc(sizeof(*object));
    if (!object)
        return E_OUTOFMEMORY;
    memset(object, 0, sizeof(*object));
    const void *vtables[2] = {&g_pkgvec_vtbl, &g_pkgvec_iter_vtbl};
    WrtInit(object, &g_pkgvec_class, vtables);
    *packages = (IVectorPackage *)&object->Ifaces[0];
    return S_OK;
}

static HRESULT empty_packages(IIterableAny **packages)
{
    if (!packages)
        return E_POINTER;
    *packages = nullptr;
    IUnknown *view = nullptr;
    HRESULT hr = CbNewVectorView(CB_VECTOR_PACKAGES, nullptr, 0, (void **)&view);
    if (FAILED(hr))
        return hr;
    hr = view->lpVtbl->QueryInterface(view, &IID_IIterablePackage, (void **)packages);
    view->lpVtbl->Release(view);
    return hr;
}

/* ------------------------------------------------------------------ IPackageManager */

typedef struct IPackageManager IPackageManager;
#define IPackageManager_METHODS(T)                                                                                     \
    MIME_INSPECTABLE_METHODS(T)                                                                                        \
    HRESULT(STDMETHODCALLTYPE *AddPackageAsync)(T * This, IInspectable * package_uri, IIterableAny * deps,             \
                                                UINT32 options, IInspectable * *operation);                            \
    HRESULT(STDMETHODCALLTYPE *UpdatePackageAsync)(T * This, IInspectable * package_uri, IIterableAny * deps,          \
                                                   UINT32 options, IInspectable * *operation);                         \
    HRESULT(STDMETHODCALLTYPE *RemovePackageAsync)(T * This, HSTRING full_name, IInspectable * *operation);            \
    HRESULT(STDMETHODCALLTYPE *StagePackageAsync)(T * This, IInspectable * package_uri, IIterableAny * deps,           \
                                                  IInspectable * *operation);                                          \
    HRESULT(STDMETHODCALLTYPE *RegisterPackageAsync)(T * This, IInspectable * manifest_uri, IIterableAny * deps,       \
                                                     UINT32 options, IInspectable * *operation);                       \
    HRESULT(STDMETHODCALLTYPE *FindPackages)(T * This, IIterableAny * *packages);                                      \
    HRESULT(STDMETHODCALLTYPE *FindPackagesByUserSecurityId)(T * This, HSTRING user_sid, IIterableAny * *packages);    \
    HRESULT(STDMETHODCALLTYPE *FindPackagesByNamePublisher)(T * This, HSTRING name, HSTRING publisher,                 \
                                                            IIterableAny * *packages);                                 \
    HRESULT(STDMETHODCALLTYPE *FindPackagesByUserSecurityIdNamePublisher)(T * This, HSTRING user_sid, HSTRING name,    \
                                                                          HSTRING publisher,                           \
                                                                          IIterableAny * *packages);                   \
    HRESULT(STDMETHODCALLTYPE *FindUsers)(T * This, HSTRING full_name, IIterableAny * *users);                         \
    HRESULT(STDMETHODCALLTYPE *SetPackageState)(T * This, HSTRING full_name, UINT32 state);                            \
    HRESULT(STDMETHODCALLTYPE *FindPackageByPackageFullName)(T * This, HSTRING full_name, IInspectable * *package);    \
    HRESULT(STDMETHODCALLTYPE *CleanupPackageForUserAsync)(T * This, HSTRING name, HSTRING user_sid,                   \
                                                           IInspectable * *operation);                                 \
    HRESULT(STDMETHODCALLTYPE *FindPackagesByPackageFamilyName)(T * This, HSTRING family_name,                         \
                                                                IIterableAny * *packages);                             \
    HRESULT(STDMETHODCALLTYPE *FindPackagesByUserSecurityIdPackageFamilyName)(T * This, HSTRING user_sid,              \
                                                                              HSTRING family_name,                     \
                                                                              IIterableAny * *packages);               \
    HRESULT(STDMETHODCALLTYPE *FindPackageByUserSecurityIdPackageFullName)(T * This, HSTRING user_sid,                 \
                                                                           HSTRING full_name,                          \
                                                                           IInspectable * *package);
MIME_COM_INTERFACE(IPackageManager)

WRT_INSPECTABLE_THUNKS(IPackageManager)

static HRESULT STDMETHODCALLTYPE pm_add_async(IPackageManager *This, IInspectable *uri, IIterableAny *deps,
                                              UINT32 options, IInspectable **op)
{
    if (op)
        *op = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pm_update_async(IPackageManager *This, IInspectable *uri, IIterableAny *deps,
                                                 UINT32 options, IInspectable **op)
{
    if (op)
        *op = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pm_remove_async(IPackageManager *This, HSTRING full_name, IInspectable **op)
{
    if (op)
        *op = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pm_stage_async(IPackageManager *This, IInspectable *uri, IIterableAny *deps,
                                                IInspectable **op)
{
    if (op)
        *op = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pm_register_async(IPackageManager *This, IInspectable *uri, IIterableAny *deps,
                                                   UINT32 options, IInspectable **op)
{
    if (op)
        *op = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pm_find(IPackageManager *This, IIterableAny **packages)
{
    return empty_packages(packages);
}

static HRESULT STDMETHODCALLTYPE pm_find_by_sid(IPackageManager *This, HSTRING user_sid, IIterableAny **packages)
{
    return empty_packages(packages);
}

static HRESULT STDMETHODCALLTYPE pm_find_by_name_pub(IPackageManager *This, HSTRING name, HSTRING publisher,
                                                     IIterableAny **packages)
{
    return empty_packages(packages);
}

static HRESULT STDMETHODCALLTYPE pm_find_by_sid_name_pub(IPackageManager *This, HSTRING user_sid, HSTRING name,
                                                         HSTRING publisher, IIterableAny **packages)
{
    return empty_packages(packages);
}

static HRESULT STDMETHODCALLTYPE pm_find_users(IPackageManager *This, HSTRING full_name, IIterableAny **users)
{
    if (users)
        *users = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pm_set_state(IPackageManager *This, HSTRING full_name, UINT32 state)
{
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pm_find_by_full_name(IPackageManager *This, HSTRING full_name, IInspectable **package)
{
    if (!package)
        return E_POINTER;
    *package = nullptr;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE pm_cleanup_async(IPackageManager *This, HSTRING name, HSTRING user_sid,
                                                  IInspectable **op)
{
    if (op)
        *op = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pm_find_by_family(IPackageManager *This, HSTRING family_name, IIterableAny **packages)
{
    return empty_packages(packages);
}

static HRESULT STDMETHODCALLTYPE pm_find_by_sid_family(IPackageManager *This, HSTRING user_sid, HSTRING family_name,
                                                       IIterableAny **packages)
{
    return empty_packages(packages);
}

static HRESULT STDMETHODCALLTYPE pm_find_by_sid_full_name(IPackageManager *This, HSTRING user_sid, HSTRING full_name,
                                                          IInspectable **package)
{
    if (!package)
        return E_POINTER;
    *package = nullptr;
    return S_OK;
}

static const IPackageManagerVtbl g_pm_vtbl = {
    WRT_INSPECTABLE_ENTRIES(IPackageManager),
    pm_add_async,
    pm_update_async,
    pm_remove_async,
    pm_stage_async,
    pm_register_async,
    pm_find,
    pm_find_by_sid,
    pm_find_by_name_pub,
    pm_find_by_sid_name_pub,
    pm_find_users,
    pm_set_state,
    pm_find_by_full_name,
    pm_cleanup_async,
    pm_find_by_family,
    pm_find_by_sid_family,
    pm_find_by_sid_full_name,
};

/* ------------------------------------------------------------------ IPackageManager2 */

typedef struct IPackageManager2 IPackageManager2;
#define IPackageManager2_METHODS(T)                                                                                    \
    MIME_INSPECTABLE_METHODS(T)                                                                                        \
    HRESULT(STDMETHODCALLTYPE *RemovePackageWithOptionsAsync)(T * This, HSTRING full_name, UINT32 options,             \
                                                              IInspectable * *op);                                     \
    HRESULT(STDMETHODCALLTYPE *StagePackageWithOptionsAsync)(T * This, IInspectable * uri, IIterableAny * deps,        \
                                                             UINT32 options, IInspectable * *op);                      \
    HRESULT(STDMETHODCALLTYPE *RegisterPackageWithOptionsAsync)(T * This, IInspectable * uri, IIterableAny * deps,     \
                                                                UINT32 options, IInspectable * *op);                   \
    HRESULT(STDMETHODCALLTYPE *FindPackagesWithPackageTypes)(T * This, UINT32 types, IIterableAny * *packages);        \
    HRESULT(STDMETHODCALLTYPE *FindPackagesByUserSecurityIdWithPackageTypes)(T * This, HSTRING sid, UINT32 types,      \
                                                                             IIterableAny * *packages);                \
    HRESULT(STDMETHODCALLTYPE *FindPackagesByNamePublisherWithPackageTypes)(T * This, HSTRING name, HSTRING publisher, \
                                                                            UINT32 types, IIterableAny * *packages);   \
    HRESULT(STDMETHODCALLTYPE *FindPackagesByUserSecurityIdNamePublisherWithPackageTypes)(                             \
        T * This, HSTRING sid, HSTRING name, HSTRING publisher, UINT32 types, IIterableAny * *packages);               \
    HRESULT(STDMETHODCALLTYPE *FindPackagesByPackageFamilyNameWithPackageTypes)(T * This, HSTRING family,              \
                                                                                UINT32 types,                          \
                                                                                IIterableAny * *packages);             \
    HRESULT(STDMETHODCALLTYPE *FindPackagesByUserSecurityIdPackageFamilyNameWithPackageTypes)(                         \
        T * This, HSTRING sid, HSTRING family, UINT32 types, IIterableAny * *packages);                                \
    HRESULT(STDMETHODCALLTYPE *StageUserDataAsync)(T * This, HSTRING full_name, IInspectable * *op);
MIME_COM_INTERFACE(IPackageManager2)

WRT_INSPECTABLE_THUNKS(IPackageManager2)

static HRESULT STDMETHODCALLTYPE pm2_remove_opts(IPackageManager2 *This, HSTRING full_name, UINT32 options,
                                                 IInspectable **op)
{
    if (op)
        *op = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pm2_stage_opts(IPackageManager2 *This, IInspectable *uri, IIterableAny *deps,
                                                UINT32 options, IInspectable **op)
{
    if (op)
        *op = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pm2_register_opts(IPackageManager2 *This, IInspectable *uri, IIterableAny *deps,
                                                   UINT32 options, IInspectable **op)
{
    if (op)
        *op = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pm2_find_types(IPackageManager2 *This, UINT32 types, IIterableAny **packages)
{
    return empty_packages(packages);
}

static HRESULT STDMETHODCALLTYPE pm2_find_sid_types(IPackageManager2 *This, HSTRING sid, UINT32 types,
                                                    IIterableAny **packages)
{
    return empty_packages(packages);
}

static HRESULT STDMETHODCALLTYPE pm2_find_np_types(IPackageManager2 *This, HSTRING name, HSTRING publisher,
                                                   UINT32 types, IIterableAny **packages)
{
    return empty_packages(packages);
}

static HRESULT STDMETHODCALLTYPE pm2_find_sid_np_types(IPackageManager2 *This, HSTRING sid, HSTRING name,
                                                       HSTRING publisher, UINT32 types, IIterableAny **packages)
{
    return empty_packages(packages);
}

static HRESULT STDMETHODCALLTYPE pm2_find_fam_types(IPackageManager2 *This, HSTRING family, UINT32 types,
                                                    IIterableAny **packages)
{
    return empty_packages(packages);
}

static HRESULT STDMETHODCALLTYPE pm2_find_sid_fam_types(IPackageManager2 *This, HSTRING sid, HSTRING family,
                                                        UINT32 types, IIterableAny **packages)
{
    return empty_packages(packages);
}

static HRESULT STDMETHODCALLTYPE pm2_stage_userdata(IPackageManager2 *This, HSTRING full_name, IInspectable **op)
{
    if (op)
        *op = nullptr;
    return E_NOTIMPL;
}

static const IPackageManager2Vtbl g_pm2_vtbl = {
    WRT_INSPECTABLE_ENTRIES(IPackageManager2),
    pm2_remove_opts,
    pm2_stage_opts,
    pm2_register_opts,
    pm2_find_types,
    pm2_find_sid_types,
    pm2_find_np_types,
    pm2_find_sid_np_types,
    pm2_find_fam_types,
    pm2_find_sid_fam_types,
    pm2_stage_userdata,
};

/* ------------------------------------------------------------------ IPackageManager3 */

typedef struct IPackageManager3 IPackageManager3;
#define IPackageManager3_METHODS(T)                                                                                    \
    MIME_INSPECTABLE_METHODS(T)                                                                                        \
    HRESULT(STDMETHODCALLTYPE *AddPackageVolumeAsync)(T * This, HSTRING store_path, IInspectable * *op);               \
    HRESULT(STDMETHODCALLTYPE *AddPackageAsync)(T * This, IInspectable * uri, IIterableAny * deps, UINT32 options,     \
                                                IInspectable * volume, IInspectable * *op);                            \
    HRESULT(STDMETHODCALLTYPE *ClearPackageStatus)(T * This, HSTRING full_name, UINT32 status);                        \
    HRESULT(STDMETHODCALLTYPE *RegisterPackageByFullNameAsync)(T * This, HSTRING full_name, IIterableAny * deps,       \
                                                               UINT32 options, IInspectable * *op);                    \
    HRESULT(STDMETHODCALLTYPE *FindPackageVolumeByName)(T * This, HSTRING name, IInspectable * *volume);               \
    HRESULT(STDMETHODCALLTYPE *FindPackageVolumes)(T * This, IIterableAny * *volumes);                                 \
    HRESULT(STDMETHODCALLTYPE *GetDefaultPackageVolume)(T * This, IInspectable * *volume);                             \
    HRESULT(STDMETHODCALLTYPE *MovePackageToVolumeAsync)(T * This, HSTRING full_name, UINT32 options,                  \
                                                         IInspectable * volume, IInspectable * *op);                   \
    HRESULT(STDMETHODCALLTYPE *RemovePackageVolumeAsync)(T * This, IInspectable * volume, IInspectable * *op);         \
    HRESULT(STDMETHODCALLTYPE *SetDefaultPackageVolume)(T * This, IInspectable * volume);                              \
    HRESULT(STDMETHODCALLTYPE *SetPackageStatus)(T * This, HSTRING full_name, UINT32 status);                          \
    HRESULT(STDMETHODCALLTYPE *SetPackageVolumeOfflineAsync)(T * This, IInspectable * volume, IInspectable * *op);     \
    HRESULT(STDMETHODCALLTYPE *SetPackageVolumeOnlineAsync)(T * This, IInspectable * volume, IInspectable * *op);      \
    HRESULT(STDMETHODCALLTYPE *StagePackageAsync)(T * This, IInspectable * uri, IIterableAny * deps, UINT32 options,   \
                                                  IInspectable * volume, IInspectable * *op);                          \
    HRESULT(STDMETHODCALLTYPE *StageUserDataAsync)(T * This, HSTRING full_name, UINT32 options, IInspectable * *op);
MIME_COM_INTERFACE(IPackageManager3)

WRT_INSPECTABLE_THUNKS(IPackageManager3)

static HRESULT STDMETHODCALLTYPE pm3_notimpl_1(IPackageManager3 *This, HSTRING a, IInspectable **op)
{
    if (op)
        *op = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pm3_notimpl_add(IPackageManager3 *This, IInspectable *a, IIterableAny *b, UINT32 c,
                                                 IInspectable *d, IInspectable **op)
{
    if (op)
        *op = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pm3_status(IPackageManager3 *This, HSTRING full_name, UINT32 status)
{
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pm3_reg_full(IPackageManager3 *This, HSTRING full_name, IIterableAny *deps,
                                              UINT32 options, IInspectable **op)
{
    if (op)
        *op = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pm3_find_vols(IPackageManager3 *This, IIterableAny **vols)
{
    if (vols)
        *vols = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pm3_def_vol(IPackageManager3 *This, IInspectable **vol)
{
    if (vol)
        *vol = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pm3_move(IPackageManager3 *This, HSTRING full_name, UINT32 options, IInspectable *vol,
                                          IInspectable **op)
{
    if (op)
        *op = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pm3_vol_op(IPackageManager3 *This, IInspectable *vol, IInspectable **op)
{
    if (op)
        *op = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pm3_set_def_vol(IPackageManager3 *This, IInspectable *vol)
{
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pm3_stage_ud(IPackageManager3 *This, HSTRING full_name, UINT32 options,
                                              IInspectable **op)
{
    if (op)
        *op = nullptr;
    return E_NOTIMPL;
}

static const IPackageManager3Vtbl g_pm3_vtbl = {
    WRT_INSPECTABLE_ENTRIES(IPackageManager3),
    pm3_notimpl_1,
    pm3_notimpl_add,
    pm3_status,
    pm3_reg_full,
    pm3_notimpl_1,
    pm3_find_vols,
    pm3_def_vol,
    pm3_move,
    pm3_vol_op,
    pm3_set_def_vol,
    pm3_status,
    pm3_vol_op,
    pm3_vol_op,
    pm3_notimpl_add,
    pm3_stage_ud,
};

/* ------------------------------------------------------------------ IPackageManager9 */

typedef struct IPackageManager9 IPackageManager9;
#define IPackageManager9_METHODS(T)                                                                                    \
    MIME_INSPECTABLE_METHODS(T)                                                                                        \
    HRESULT(STDMETHODCALLTYPE *FindProvisionedPackages)(T * This, IVectorPackage * *packages);                         \
    HRESULT(STDMETHODCALLTYPE *AddPackageByUriAsync)(T * This, IInspectable * uri, IInspectable * options,             \
                                                     IInspectable * *op);                                              \
    HRESULT(STDMETHODCALLTYPE *StagePackageByUriAsync)(T * This, IInspectable * uri, IInspectable * options,           \
                                                       IInspectable * *op);                                            \
    HRESULT(STDMETHODCALLTYPE *RegisterPackageByUriAsync)(T * This, IInspectable * uri, IInspectable * options,        \
                                                          IInspectable * *op);                                         \
    HRESULT(STDMETHODCALLTYPE *StageUserDataWithOptionsAsync)(T * This, HSTRING full_name, IInspectable * options,     \
                                                              IInspectable * *op);
MIME_COM_INTERFACE(IPackageManager9)

WRT_INSPECTABLE_THUNKS(IPackageManager9)

static HRESULT STDMETHODCALLTYPE pm9_find_provisioned(IPackageManager9 *This, IVectorPackage **packages)
{
    return empty_packages_vector(packages);
}

static HRESULT STDMETHODCALLTYPE pm9_uri_op(IPackageManager9 *This, IInspectable *uri, IInspectable *options,
                                            IInspectable **op)
{
    if (op)
        *op = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE pm9_stage_ud(IPackageManager9 *This, HSTRING full_name, IInspectable *options,
                                              IInspectable **op)
{
    if (op)
        *op = nullptr;
    return E_NOTIMPL;
}

static const IPackageManager9Vtbl g_pm9_vtbl = {
    WRT_INSPECTABLE_ENTRIES(IPackageManager9),
    pm9_find_provisioned,
    pm9_uri_op,
    pm9_uri_op,
    pm9_uri_op,
    pm9_stage_ud,
};

/* ------------------------------------------------------------------ PackageManager object */

static void pm_destroy(WRT_OBJECT *object)
{
    CbFree(object);
}

static const WRT_CLASS g_pm_class = {
    CbPackageManagerClass,
    4,
    {&IID_IPackageManager_, &IID_IPackageManager2_, &IID_IPackageManager3_, &IID_IPackageManager9_},
    0,
    pm_destroy,
};

/* ------------------------------------------------------------------ activation factory */

typedef struct IPackageManagerFactory IPackageManagerFactory;
#define IPackageManagerFactory_METHODS(T)                                                                              \
    MIME_INSPECTABLE_METHODS(T)                                                                                        \
    HRESULT(STDMETHODCALLTYPE *ActivateInstance)(T * This, IInspectable * *instance);
MIME_COM_INTERFACE(IPackageManagerFactory)

WRT_INSPECTABLE_THUNKS(IPackageManagerFactory)

static HRESULT STDMETHODCALLTYPE factory_activate(IPackageManagerFactory *This, IInspectable **instance)
{
    if (!instance)
        return E_POINTER;
    *instance = nullptr;
    WRT_OBJECT *object = CbAlloc(sizeof(*object));
    if (!object)
        return E_OUTOFMEMORY;
    memset(object, 0, sizeof(*object));
    const void *vtables[4] = {&g_pm_vtbl, &g_pm2_vtbl, &g_pm3_vtbl, &g_pm9_vtbl};
    WrtInit(object, &g_pm_class, vtables);
    *instance = (IInspectable *)&object->Ifaces[0];
    return S_OK;
}

static const IPackageManagerFactoryVtbl g_factory_vtbl = {
    WRT_INSPECTABLE_ENTRIES(IPackageManagerFactory), factory_activate,
};

static void factory_destroy(WRT_OBJECT *object)
{
    object->Refs = 1;
}

static const WRT_CLASS g_factory_class = {
    CbPackageManagerClass, 1, {&IID_IActivationFactory}, 0, factory_destroy,
};
static WRT_OBJECT g_factory;
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK make_factory(PINIT_ONCE once, PVOID parameter, PVOID *context)
{
    const void *vtables[1] = {&g_factory_vtbl};
    WrtInit(&g_factory, &g_factory_class, vtables);
    return TRUE;
}

HRESULT CbPackageManagerFactory(REFIID riid, void **factory)
{
    InitOnceExecuteOnce(&g_once, make_factory, nullptr, nullptr);
    return WrtQuery(&g_factory.Ifaces[0], riid, factory);
}
