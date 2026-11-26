/* The base BITS download interfaces. */
#ifndef MIME_WIN32_BITS_H
#define MIME_WIN32_BITS_H

#include <mime/win32/objbase.h>

MIME_DEFINE_GUID(CLSID_BackgroundCopyManager, 0x4991D34B, 0x80A1, 0x4291, 0x83, 0xB6, 0x33, 0x28, 0x36, 0x6B, 0x90, 0x97);
MIME_DEFINE_GUID(IID_IBackgroundCopyManager, 0x5CE34C0D, 0x0DC9, 0x4C1F, 0x89, 0x7C, 0xDA, 0xA1, 0xB7, 0x8C, 0xEE, 0x7C);
MIME_DEFINE_GUID(IID_IBackgroundCopyJob, 0x37668D37, 0x507E, 0x4160, 0x93, 0x16, 0x26, 0x30, 0x6D, 0x15, 0x0B, 0x12);
MIME_DEFINE_GUID(IID_IBackgroundCopyJob2, 0x54B50739, 0x686F, 0x45EB, 0x9D, 0xFF, 0xD6, 0xA9, 0xA0, 0xFA, 0xA9, 0xAF);
MIME_DEFINE_GUID(IID_IBackgroundCopyJob3, 0x443C8934, 0x90FF, 0x48ED, 0xBC, 0xDE, 0x26, 0xF5, 0xC7, 0x45, 0x00, 0x42);
MIME_DEFINE_GUID(IID_IBackgroundCopyJob4, 0x659CDEAE, 0x489E, 0x11D9, 0xA9, 0xCD, 0x00, 0x0D, 0x56, 0x96, 0x52, 0x51);
MIME_DEFINE_GUID(IID_IBackgroundCopyFile, 0x01B7BD23, 0xFB88, 0x4A77, 0x84, 0x90, 0x58, 0x91, 0xD3, 0xE4, 0x65, 0x3A);
MIME_DEFINE_GUID(IID_IBackgroundCopyError, 0x19C613A0, 0xFCB8, 0x4F28, 0x81, 0xAE, 0x89, 0x7C, 0x3D, 0x07, 0x8F, 0x81);
MIME_DEFINE_GUID(IID_IEnumBackgroundCopyJobs, 0x1AF4F612, 0x3B71, 0x466F, 0x8F, 0x58, 0x7B, 0x6F, 0x73, 0xAC, 0x57, 0xAD);
MIME_DEFINE_GUID(IID_IEnumBackgroundCopyFiles, 0xCA51E165, 0xC365, 0x424C, 0x8D, 0x41, 0x24, 0xAA, 0xA4, 0xFF, 0x3C, 0x40);
MIME_DEFINE_GUID(IID_IBackgroundCopyCallback, 0x97EA99C7, 0x0186, 0x4AD4, 0x8D, 0xF9, 0xC5, 0xB4, 0xE0, 0xED, 0x6B, 0x22);

typedef enum {
    BG_JOB_STATE_QUEUED, BG_JOB_STATE_CONNECTING, BG_JOB_STATE_TRANSFERRING, BG_JOB_STATE_SUSPENDED,
    BG_JOB_STATE_ERROR, BG_JOB_STATE_TRANSIENT_ERROR, BG_JOB_STATE_TRANSFERRED, BG_JOB_STATE_ACKNOWLEDGED,
    BG_JOB_STATE_CANCELLED,
} BG_JOB_STATE;

typedef enum { BG_JOB_TYPE_DOWNLOAD, BG_JOB_TYPE_UPLOAD, BG_JOB_TYPE_UPLOAD_REPLY } BG_JOB_TYPE;
typedef enum { BG_JOB_PRIORITY_FOREGROUND, BG_JOB_PRIORITY_HIGH, BG_JOB_PRIORITY_NORMAL, BG_JOB_PRIORITY_LOW } BG_JOB_PRIORITY;
typedef enum { BG_JOB_PROXY_USAGE_PRECONFIG, BG_JOB_PROXY_USAGE_NO_PROXY,
               BG_JOB_PROXY_USAGE_OVERRIDE, BG_JOB_PROXY_USAGE_AUTODETECT } BG_JOB_PROXY_USAGE;

typedef struct { LPWSTR RemoteName, LocalName; } BG_FILE_INFO;
typedef struct { ULONGLONG BytesTotal, BytesTransferred; ULONG FilesTotal, FilesTransferred; } BG_JOB_PROGRESS;
typedef struct { ULONGLONG BytesTotal, BytesTransferred; BOOL Completed; } BG_FILE_PROGRESS;
typedef struct { FILETIME CreationTime, ModificationTime, TransferCompletionTime; } BG_JOB_TIMES;
typedef struct { ULONGLONG InitialOffset, Length; } BG_FILE_RANGE;

#define BG_SIZE_UNKNOWN ((ULONGLONG)-1)
#define BG_LENGTH_TO_EOF ((ULONGLONG)-1)
#define BG_NOTIFY_JOB_TRANSFERRED 1
#define BG_NOTIFY_JOB_ERROR 2
#define BG_NOTIFY_DISABLE 4
#define BG_NOTIFY_JOB_MODIFICATION 8

typedef struct IBackgroundCopyManager IBackgroundCopyManager;
typedef struct IBackgroundCopyJob IBackgroundCopyJob;
typedef struct IBackgroundCopyFile IBackgroundCopyFile;
typedef struct IBackgroundCopyError IBackgroundCopyError;
typedef struct IEnumBackgroundCopyJobs IEnumBackgroundCopyJobs;
typedef struct IEnumBackgroundCopyFiles IEnumBackgroundCopyFiles;
typedef struct IBackgroundCopyCallback IBackgroundCopyCallback;

#define IBackgroundCopyManager_METHODS(T) \
    MIME_IUNKNOWN_METHODS(T) \
    HRESULT(STDMETHODCALLTYPE *CreateJob)(T *, LPCWSTR, BG_JOB_TYPE, GUID *, IBackgroundCopyJob **); \
    HRESULT(STDMETHODCALLTYPE *GetJob)(T *, REFGUID, IBackgroundCopyJob **); \
    HRESULT(STDMETHODCALLTYPE *EnumJobs)(T *, DWORD, IEnumBackgroundCopyJobs **); \
    HRESULT(STDMETHODCALLTYPE *GetErrorDescription)(T *, HRESULT, DWORD, LPWSTR *);
MIME_COM_INTERFACE(IBackgroundCopyManager)

#define IBackgroundCopyJob_METHODS(T) \
    MIME_IUNKNOWN_METHODS(T) \
    HRESULT(STDMETHODCALLTYPE *AddFileSet)(T *, ULONG, BG_FILE_INFO *); \
    HRESULT(STDMETHODCALLTYPE *AddFile)(T *, LPCWSTR, LPCWSTR); \
    HRESULT(STDMETHODCALLTYPE *EnumFiles)(T *, IEnumBackgroundCopyFiles **); \
    HRESULT(STDMETHODCALLTYPE *Suspend)(T *); \
    HRESULT(STDMETHODCALLTYPE *Resume)(T *); \
    HRESULT(STDMETHODCALLTYPE *Cancel)(T *); \
    HRESULT(STDMETHODCALLTYPE *Complete)(T *); \
    HRESULT(STDMETHODCALLTYPE *GetId)(T *, GUID *); \
    HRESULT(STDMETHODCALLTYPE *GetType)(T *, BG_JOB_TYPE *); \
    HRESULT(STDMETHODCALLTYPE *GetProgress)(T *, BG_JOB_PROGRESS *); \
    HRESULT(STDMETHODCALLTYPE *GetTimes)(T *, BG_JOB_TIMES *); \
    HRESULT(STDMETHODCALLTYPE *GetState)(T *, BG_JOB_STATE *); \
    HRESULT(STDMETHODCALLTYPE *GetError)(T *, IBackgroundCopyError **); \
    HRESULT(STDMETHODCALLTYPE *GetOwner)(T *, LPWSTR *); \
    HRESULT(STDMETHODCALLTYPE *SetDisplayName)(T *, LPCWSTR); \
    HRESULT(STDMETHODCALLTYPE *GetDisplayName)(T *, LPWSTR *); \
    HRESULT(STDMETHODCALLTYPE *SetDescription)(T *, LPCWSTR); \
    HRESULT(STDMETHODCALLTYPE *GetDescription)(T *, LPWSTR *); \
    HRESULT(STDMETHODCALLTYPE *SetPriority)(T *, BG_JOB_PRIORITY); \
    HRESULT(STDMETHODCALLTYPE *GetPriority)(T *, BG_JOB_PRIORITY *); \
    HRESULT(STDMETHODCALLTYPE *SetNotifyFlags)(T *, ULONG); \
    HRESULT(STDMETHODCALLTYPE *GetNotifyFlags)(T *, ULONG *); \
    HRESULT(STDMETHODCALLTYPE *SetNotifyInterface)(T *, IUnknown *); \
    HRESULT(STDMETHODCALLTYPE *GetNotifyInterface)(T *, IUnknown **); \
    HRESULT(STDMETHODCALLTYPE *SetMinimumRetryDelay)(T *, ULONG); \
    HRESULT(STDMETHODCALLTYPE *GetMinimumRetryDelay)(T *, ULONG *); \
    HRESULT(STDMETHODCALLTYPE *SetNoProgressTimeout)(T *, ULONG); \
    HRESULT(STDMETHODCALLTYPE *GetNoProgressTimeout)(T *, ULONG *); \
    HRESULT(STDMETHODCALLTYPE *GetErrorCount)(T *, ULONG *); \
    HRESULT(STDMETHODCALLTYPE *SetProxySettings)(T *, BG_JOB_PROXY_USAGE, LPCWSTR, LPCWSTR); \
    HRESULT(STDMETHODCALLTYPE *GetProxySettings)(T *, BG_JOB_PROXY_USAGE *, LPWSTR *, LPWSTR *); \
    HRESULT(STDMETHODCALLTYPE *TakeOwnership)(T *);
MIME_COM_INTERFACE(IBackgroundCopyJob)

/* The inherited entries occupy the initial slots of this vtable. */
typedef struct {
    IBackgroundCopyJobVtbl base;
    HRESULT (STDMETHODCALLTYPE *SetNotifyCmdLine)(IBackgroundCopyJob *, LPCWSTR, LPCWSTR);
    HRESULT (STDMETHODCALLTYPE *GetNotifyCmdLine)(IBackgroundCopyJob *, LPWSTR *, LPWSTR *);
    HRESULT (STDMETHODCALLTYPE *GetReplyProgress)(IBackgroundCopyJob *, void *);
    HRESULT (STDMETHODCALLTYPE *GetReplyData)(IBackgroundCopyJob *, BYTE **, ULONGLONG *);
    HRESULT (STDMETHODCALLTYPE *SetReplyFileName)(IBackgroundCopyJob *, LPCWSTR);
    HRESULT (STDMETHODCALLTYPE *GetReplyFileName)(IBackgroundCopyJob *, LPWSTR *);
    HRESULT (STDMETHODCALLTYPE *SetCredentials)(IBackgroundCopyJob *, const void *);
    HRESULT (STDMETHODCALLTYPE *RemoveCredentials)(IBackgroundCopyJob *, DWORD, DWORD);
    HRESULT (STDMETHODCALLTYPE *ReplaceRemotePrefix)(IBackgroundCopyJob *, LPCWSTR, LPCWSTR);
    HRESULT (STDMETHODCALLTYPE *AddFileWithRanges)(IBackgroundCopyJob *, LPCWSTR, LPCWSTR, DWORD, BG_FILE_RANGE *);
    HRESULT (STDMETHODCALLTYPE *SetFileACLFlags)(IBackgroundCopyJob *, DWORD);
    HRESULT (STDMETHODCALLTYPE *GetFileACLFlags)(IBackgroundCopyJob *, DWORD *);
} IBackgroundCopyJob3Vtbl;

typedef struct {
    IBackgroundCopyJob3Vtbl inherited;
    HRESULT (STDMETHODCALLTYPE *SetPeerCachingFlags)(IBackgroundCopyJob *, DWORD);
    HRESULT (STDMETHODCALLTYPE *GetPeerCachingFlags)(IBackgroundCopyJob *, DWORD *);
    HRESULT (STDMETHODCALLTYPE *GetOwnerIntegrityLevel)(IBackgroundCopyJob *, ULONG *);
    HRESULT (STDMETHODCALLTYPE *GetOwnerElevationState)(IBackgroundCopyJob *, BOOL *);
    HRESULT (STDMETHODCALLTYPE *SetMaximumDownloadTime)(IBackgroundCopyJob *, ULONG);
    HRESULT (STDMETHODCALLTYPE *GetMaximumDownloadTime)(IBackgroundCopyJob *, ULONG *);
} IBackgroundCopyJob4Vtbl;

#define IBackgroundCopyFile_METHODS(T) \
    MIME_IUNKNOWN_METHODS(T) \
    HRESULT(STDMETHODCALLTYPE *GetRemoteName)(T *, LPWSTR *); \
    HRESULT(STDMETHODCALLTYPE *GetLocalName)(T *, LPWSTR *); \
    HRESULT(STDMETHODCALLTYPE *GetProgress)(T *, BG_FILE_PROGRESS *);
MIME_COM_INTERFACE(IBackgroundCopyFile)

#define IBackgroundCopyError_METHODS(T) \
    MIME_IUNKNOWN_METHODS(T) \
    HRESULT(STDMETHODCALLTYPE *GetError)(T *, DWORD *, HRESULT *); \
    HRESULT(STDMETHODCALLTYPE *GetFile)(T *, IBackgroundCopyFile **); \
    HRESULT(STDMETHODCALLTYPE *GetErrorDescription)(T *, DWORD, LPWSTR *); \
    HRESULT(STDMETHODCALLTYPE *GetErrorContextDescription)(T *, DWORD, LPWSTR *); \
    HRESULT(STDMETHODCALLTYPE *GetProtocol)(T *, LPWSTR *);
MIME_COM_INTERFACE(IBackgroundCopyError)

#define BITS_ENUM_METHODS(T, ITEM) \
    MIME_IUNKNOWN_METHODS(T) \
    HRESULT(STDMETHODCALLTYPE *Next)(T *, ULONG, ITEM **, ULONG *); \
    HRESULT(STDMETHODCALLTYPE *Skip)(T *, ULONG); \
    HRESULT(STDMETHODCALLTYPE *Reset)(T *); \
    HRESULT(STDMETHODCALLTYPE *Clone)(T *, T **); \
    HRESULT(STDMETHODCALLTYPE *GetCount)(T *, ULONG *);
#define IEnumBackgroundCopyJobs_METHODS(T) BITS_ENUM_METHODS(T, IBackgroundCopyJob)
#define IEnumBackgroundCopyFiles_METHODS(T) BITS_ENUM_METHODS(T, IBackgroundCopyFile)
MIME_COM_INTERFACE(IEnumBackgroundCopyJobs)
MIME_COM_INTERFACE(IEnumBackgroundCopyFiles)

#define IBackgroundCopyCallback_METHODS(T) \
    MIME_IUNKNOWN_METHODS(T) \
    HRESULT(STDMETHODCALLTYPE *JobTransferred)(T *, IBackgroundCopyJob *); \
    HRESULT(STDMETHODCALLTYPE *JobError)(T *, IBackgroundCopyJob *, IBackgroundCopyError *); \
    HRESULT(STDMETHODCALLTYPE *JobModification)(T *, IBackgroundCopyJob *, DWORD);
MIME_COM_INTERFACE(IBackgroundCopyCallback)

#endif
