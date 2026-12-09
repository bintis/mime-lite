#include <mime/win32/roapi.h>
#include <mime/win32/connectivity.h>
#include <mime/win32/keycredential.h>
#include <mime/win32/winbase.h>
static unsigned failures;
static void check(BOOL ok,const char*s){HANDLE o=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(o,ok?"PASS ":"FAIL ",5,0,0);WriteFile(o,s,lstrlenA(s),0,0);WriteFile(o,"\r\n",2,0,0);failures+=!ok;}
static HSTRING str(const WCHAR*s){HSTRING h=0;WindowsCreateString(s,lstrlenW(s),&h);return h;}
static const GUID device2={0x493b4f34,0xa84f,0x45fd,{0x91,0x67,0x15,0xd1,0xcb,0x1b,0xd1,0xf9}};
static const WCHAR *classes[]={L"Windows.Media.Devices.MediaDevice",L"Windows.Devices.Enumeration.DeviceInformation",L"Windows.Networking.Connectivity.NetworkInformation",L"Windows.Security.Credentials.KeyCredentialManager"};
static const WCHAR *dlls[]={L"Windows.Media.Devices.dll",L"Windows.Devices.Enumeration.dll",L"Windows.Networking.Connectivity.dll",L"CryptoWinRT.dll"};
typedef HRESULT(WINAPI*FACTORY)(HSTRING,IActivationFactory**);
static BOOL owned(void *object,HMODULE module){MEMORY_BASIC_INFORMATION m={0};void**v=*(void***)object;return VirtualQuery(v[0],&m,sizeof(m))==sizeof(m)&&m.AllocationBase==module;}
static void run(void){
 for(unsigned i=0;i<4;i++){
  HMODULE module=LoadLibraryW(dlls[i]);FACTORY get=module?(FACTORY)GetProcAddress(module,"DllGetActivationFactory"):0;check(get!=0,"dedicated self-developed DLL exports factory");if(!get)continue;
  HSTRING name=str(classes[i]);IActivationFactory*a=0,*b=0;HRESULT hr=get(name,&a);check(hr==S_OK&&a,"direct DLL activation");
  hr=RoGetActivationFactory(name,&IID_IActivationFactory,(void**)&b);check(hr==S_OK&&b,"registry Ro activation");
  if(a&&b){IUnknown*x=0,*y=0;a->lpVtbl->QueryInterface(a,&IID_IUnknown,(void**)&x);b->lpVtbl->QueryInterface(b,&IID_IUnknown,(void**)&y);check(x==y,"direct and registry activation share identity");x->lpVtbl->Release(x);y->lpVtbl->Release(y);
   check(owned(a,module)&&owned(b,module),"actual vtable functions belong to destination DLL");HSTRING output=(void*)1;check(a->lpVtbl->GetRuntimeClassName(a,&output)==E_ILLEGAL_METHOD_CALL&&!output,"static factory class name error with null output");
   check(a->lpVtbl->GetRuntimeClassName(a,0)==E_POINTER,"factory class name null pointer guarded");
  }
  IActivationFactory*bad=(void*)1;check(get(0,&bad)==CLASS_E_CLASSNOTAVAILABLE&&!bad,"empty class refused");HSTRING wrong=str(L"Mime.NoSuchClass");bad=(void*)1;check(get(wrong,&bad)==CLASS_E_CLASSNOTAVAILABLE&&!bad,"unknown class refused");WindowsDeleteString(wrong);
  if(i==1&&a){void*stat=0;a->lpVtbl->QueryInterface(a,&device2,&stat);check(stat!=0,"device statics2 interface");if(stat){void**v=*(void***)stat;typedef HRESULT(STDMETHODCALLTYPE*AQ)(void*,INT32,HSTRING*);AQ aq=(AQ)v[6];
   static const WCHAR*expect[]={
    L"System.Devices.InterfaceClassGuid:=\"{2eef81be-33fa-4800-9670-1cd474972c3f}\" AND System.Devices.InterfaceEnabled:=System.StructuredQueryType.Boolean#True",
    L"System.Devices.InterfaceClassGuid:=\"{e6327cad-dcec-4949-ae8a-991e976a79d2}\" AND System.Devices.InterfaceEnabled:=System.StructuredQueryType.Boolean#True",
    L"(System.Devices.InterfaceClassGuid:=\"{53f5630d-b6bf-11d0-94f2-00a0c91efb8b}\" AND System.Storage.Portable:=System.StructuredQueryType.Boolean#True AND NOT System.Storage.SystemCritical:=System.StructuredQueryType.Boolean#True) OR (System.Devices.InterfaceClassGuid:=\"{6AC27878-A6FA-4155-BA85-F98F491D4F33}\" AND NOT System.Shell.OmitFromView:=\"True\") AND System.Devices.InterfaceEnabled:=System.StructuredQueryType.Boolean#True",
    L"System.Devices.InterfaceClassGuid:=\"{e5323777-f976-4f5b-9b55-b94699c46e44}\" AND System.Devices.InterfaceEnabled:=System.StructuredQueryType.Boolean#True AND (System.Devices.WinPhone8CameraFlags:=[] OR System.Devices.WinPhone8CameraFlags:<4096)",
    L"System.Devices.InterfaceClassGuid:=\"{6bdd1fc6-810f-11d0-bec7-08002be2092f}\" AND System.Devices.InterfaceEnabled:=System.StructuredQueryType.Boolean#True AND System.Devices.WiaDeviceType:=1",
    L"System.Devices.InterfaceClassGuid:=\"{BFA794E4-F964-4FDB-90F6-51056BFE4B44}\" AND System.Devices.InterfaceEnabled:=System.StructuredQueryType.Boolean#True"};
   for(int c=1;c<=6;c++){HSTRING h=0;check(aq(stat,c,&h)==S_OK&&h&&!lstrcmpW(WindowsGetStringRawBuffer(h,0),expect[c-1]),"device class exact independent AQS");WindowsDeleteString(h);}
   HSTRING h=(void*)1;check(aq(stat,7,&h)==E_INVALIDARG&&!h,"invalid class seven rejected");h=(void*)1;check(aq(stat,-1,&h)==E_INVALIDARG&&!h,"invalid negative class rejected");((IUnknown*)stat)->lpVtbl->Release(stat);
  }}
  if(i==2&&a){INetworkInformationStatics*n=0;a->lpVtbl->QueryInterface(a,&IID_INetworkInformationStatics,(void**)&n);IConnectionProfile*p=0;check(n&&n->lpVtbl->GetInternetConnectionProfile(n,&p)==S_OK&&p,"real network profile retained");if(p){IConnectionCost*c=0;p->lpVtbl->GetConnectionCost(p,&c);check(c&&c->lpVtbl->get_NetworkCostType(c,0)==E_INVALIDARG,"network cost null contract");if(c)c->lpVtbl->Release(c);IConnectionProfile6*p6=0;p->lpVtbl->QueryInterface(p,&IID_IConnectionProfile6,(void**)&p6);BOOLEAN yes=0;check(p6&&p6->lpVtbl->IsDomainAuthenticatedBy(p6,0,&yes)==S_OK&&yes,"domain None is authenticated");if(p6)p6->lpVtbl->Release(p6);p->lpVtbl->Release(p);}if(n)n->lpVtbl->Release(n);}
  if(a)a->lpVtbl->Release(a);if(b)b->lpVtbl->Release(b);WindowsDeleteString(name);
  WCHAR key[512],expected[MAX_PATH];lstrcpyW(key,L"SOFTWARE\\Microsoft\\WindowsRuntime\\ActivatableClassId\\");lstrcatW(key,classes[i]);
  for(unsigned j=0;j<2;j++){HKEY h=0;DWORD view=j?KEY_WOW64_32KEY:KEY_WOW64_64KEY;LONG e=RegOpenKeyExW(HKEY_LOCAL_MACHINE,key,0,KEY_READ|view,&h);WCHAR value[MAX_PATH]={0};DWORD type=0,bytes=sizeof(value);lstrcpyW(expected,j?L"C:\\Windows\\SysWOW64\\":L"C:\\Windows\\System32\\");lstrcatW(expected,dlls[i]);check(!e&&!RegQueryValueExW(h,L"DllPath",0,&type,(BYTE*)value,&bytes)&&type==REG_SZ&&!lstrcmpiW(value,expected),"both registry views have correct module path");if(!e)RegCloseKey(h);}
 }
}
void mainCRTStartup(void){check(SUCCEEDED(RoInitialize(1)),"initialize MTA");run();RoUninitialize();check(SUCCEEDED(RoInitialize(0)),"initialize STA");run();RoUninitialize();unsigned n=failures;check(!n,"BATCH9A RUNTIME MODULES REGRESSION PASS");ExitProcess(n!=0);}
