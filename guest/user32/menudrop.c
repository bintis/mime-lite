/* Popup menu drop targets forward OLE data to the item object supplied by the owner. */
#include "user32_private.h"
#include <mime/win32/oleidl.h>
typedef HRESULT (WINAPI *REGISTER_DROP)(HWND,IDropTarget*);
typedef HRESULT (WINAPI *REVOKE_DROP)(HWND);
typedef HRESULT (WINAPI *OLE_INIT)(void*);
typedef void (WINAPI *OLE_UNINIT)(void);
typedef struct MENU_DROP {
    IDropTarget Iface;
    LONG Refs;
    HWND Window,Owner;
    HMENU Menu;
    IDropTarget *Item;
    IDataObject *Data;
    UINT Index;
    BOOL Initialized,Revoked;
    HMODULE Module;
} MENU_DROP;
static const GUID drop_iid={0x00000122,0,0,{0xc0,0,0,0,0,0,0,0x46}};
static const GUID unknown_iid={0,0,0,{0xc0,0,0,0,0,0,0,0x46}};
static REVOKE_DROP revoke_drop;static OLE_UNINIT uninit_ole;
static ULONG WINAPI addref(IDropTarget *self){return InterlockedIncrement(&((MENU_DROP*)self)->Refs);}
static ULONG WINAPI release(IDropTarget *self){MENU_DROP*d=(void*)self;ULONG n=InterlockedDecrement(&d->Refs);if(!n){if(d->Item)d->Item->lpVtbl->Release(d->Item);if(d->Data)d->Data->lpVtbl->Release(d->Data);UserFree(d);}return n;}
static HRESULT WINAPI query(IDropTarget*self,REFIID iid,void **out){if(!out)return E_POINTER;*out=nullptr;if(!memcmp(iid,&drop_iid,sizeof(GUID))||!memcmp(iid,&unknown_iid,sizeof(GUID))){*out=self;addref(self);return S_OK;}return E_NOINTERFACE;}
static void leave_item(MENU_DROP*d){if(d->Item){IDropTarget*t=d->Item;d->Item=nullptr;t->lpVtbl->DragLeave(t);t->lpVtbl->Release(t);}d->Index=(UINT)-1;}
static HRESULT over(MENU_DROP*d,DWORD keys,POINTL at,DWORD *effect,BOOL enter)
{
    if(!effect)return E_POINTER;
    if(d->Revoked){*effect=DROPEFFECT_NONE;return S_OK;}
    POINT pt={at.x,at.y};int index=MenuItemFromPoint(d->Owner,d->Menu,pt);
    if(index<0||!IsWindow(d->Window)){leave_item(d);*effect=DROPEFFECT_NONE;return S_OK;}
    if(enter||d->Index!=(UINT)index||!d->Item){
        leave_item(d);
        MENUGETOBJECTINFO info={0,(UINT)index,d->Menu,(void*)&drop_iid,nullptr};
        LRESULT answer=SendMessageW(d->Owner,WM_MENUGETOBJECT,0,(LPARAM)&info);
        if(answer!=1||!info.pvObj){*effect=DROPEFFECT_NONE;return S_OK;}
        if(d->Revoked||!IsWindow(d->Window)){IDropTarget*t=info.pvObj;t->lpVtbl->Release(t);*effect=DROPEFFECT_NONE;return S_OK;}
        d->Item=info.pvObj;d->Index=(UINT)index;
        IDropTarget*t=d->Item;t->lpVtbl->AddRef(t);IDataObject*data=d->Data;if(data)data->lpVtbl->AddRef(data);
        HRESULT hr=t->lpVtbl->DragEnter(t,data,keys,at,effect);if(data)data->lpVtbl->Release(data);t->lpVtbl->Release(t);if(d->Revoked)*effect=DROPEFFECT_NONE;return hr;
    }
    IDropTarget*t=d->Item;t->lpVtbl->AddRef(t);HRESULT hr=t->lpVtbl->DragOver(t,keys,at,effect);t->lpVtbl->Release(t);if(d->Revoked)*effect=DROPEFFECT_NONE;return hr;
}
static HRESULT WINAPI enter(IDropTarget*self,IDataObject*data,DWORD keys,POINTL at,DWORD*effect){MENU_DROP*d=(void*)self;leave_item(d);IDataObject*old=d->Data;d->Data=nullptr;if(old)old->lpVtbl->Release(old);if(d->Revoked){if(effect)*effect=DROPEFFECT_NONE;return S_OK;}d->Data=data;if(data)data->lpVtbl->AddRef(data);return over(d,keys,at,effect,TRUE);}
static HRESULT WINAPI dragover(IDropTarget*self,DWORD keys,POINTL at,DWORD*effect){return over((void*)self,keys,at,effect,FALSE);}
static HRESULT WINAPI leave(IDropTarget*self){MENU_DROP*d=(void*)self;leave_item(d);if(d->Data){IDataObject*old=d->Data;d->Data=nullptr;old->lpVtbl->Release(old);}return S_OK;}
static HRESULT WINAPI drop(IDropTarget*self,IDataObject*data,DWORD keys,POINTL at,DWORD*effect){MENU_DROP*d=(void*)self;HRESULT hr=over(d,keys,at,effect,FALSE);IDropTarget*t=d->Item;d->Item=nullptr;if(t){hr=t->lpVtbl->Drop(t,data,keys,at,effect);t->lpVtbl->Release(t);}else if(effect)*effect=DROPEFFECT_NONE;leave(self);return hr;}
static const IDropTargetVtbl vtable={query,addref,release,enter,dragover,leave,drop};
void *UserRegisterMenuDrop(HWND popup,HWND owner,HMENU menu)
{
    MENUINFO mi={.cbSize=sizeof(mi),.fMask=MIM_STYLE};if(!GetMenuInfo(menu,&mi)||!(mi.dwStyle&MNS_DRAGDROP))return nullptr;
    HMODULE ole=LoadLibraryW(L"ole32.dll");if(!ole)return nullptr;
    REGISTER_DROP reg=(REGISTER_DROP)GetProcAddress(ole,"RegisterDragDrop");
    revoke_drop=(REVOKE_DROP)GetProcAddress(ole,"RevokeDragDrop");
    OLE_INIT init=(OLE_INIT)GetProcAddress(ole,"OleInitialize");uninit_ole=(OLE_UNINIT)GetProcAddress(ole,"OleUninitialize");
    if(!reg||!revoke_drop||!init||!uninit_ole){FreeLibrary(ole);return nullptr;}
    HRESULT hr=init(nullptr);if(FAILED(hr)){FreeLibrary(ole);return nullptr;}
    MENU_DROP*d=UserAlloc(sizeof(*d));if(!d){uninit_ole();FreeLibrary(ole);return nullptr;}
    d->Iface.lpVtbl=&vtable;d->Refs=1;d->Window=popup;d->Owner=owner;d->Menu=menu;d->Index=(UINT)-1;d->Initialized=TRUE;d->Module=ole;
    if(FAILED(reg(popup,&d->Iface))){release(&d->Iface);uninit_ole();FreeLibrary(ole);return nullptr;}
    return d;
}
void UserRevokeMenuDrop(void *opaque)
{
    MENU_DROP*d=opaque;if(!d)return;
    d->Revoked=TRUE;HMODULE module=d->Module;revoke_drop(d->Window);leave(&d->Iface);release(&d->Iface);uninit_ole();FreeLibrary(module);
}
