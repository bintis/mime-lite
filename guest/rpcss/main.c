/*
 * rpcss.dll: the RpcSs and DcomLaunch services. mime keeps the class table and the running object table in shared
 * sections of ole32; the service owns the hint table those sections are read through, as windows' rpcss does.
 */
#include <mime/svcstub.h>

void RpStartHintService(void);

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    return TRUE;
}

void WINAPI ServiceMain(DWORD argc, LPWSTR *argv)
{
    svc_stub_run(argc, argv);
    RpStartHintService();
}
