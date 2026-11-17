#include <mime/win32/commctrl.h>
static unsigned failures, inserted, deleted, callback;
static HWND expected;
static void check(BOOL ok, const char *s) { DWORD n=0,w; while(s[n])n++; WriteFile(GetStdHandle((DWORD)-11),ok?"PASS ":"FAIL ",5,&w,0);WriteFile(GetStdHandle((DWORD)-11),s,n,&w,0);WriteFile(GetStdHandle((DWORD)-11),"\r\n",2,&w,0);if(!ok)failures++; }
static BOOL eq(PCWSTR a, PCWSTR b) { while(*a && *a==*b){a++;b++;}return *a==*b; }
static LRESULT CALLBACK parent_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if(m==WM_NOTIFYFORMAT)return NFR_UNICODE;
    if(m==WM_NOTIFY){NMCOMBOBOXEXW*n=(void*)l;
        if(n->hdr.code==CBEN_INSERTITEM)inserted++;
        if(n->hdr.code==CBEN_DELETEITEM)deleted++;
        if(n->hdr.code==CBEN_GETDISPINFOW){callback++;n->ceItem.pszText=L"callback text";}
        check(n->hdr.hwndFrom==expected && n->hdr.idFrom==76,"notification identifies outer control");
    }
    return DefWindowProcW(h,m,w,l);
}
static unsigned put_name(WORD *p, unsigned at, PCWSTR name) {
    do { p[at++] = *name; } while (*name++);
    return at;
}
static void put_dword(WORD *p, unsigned at, DWORD v) { p[at] = LOWORD(v); p[at+1] = HIWORD(v); }
static INT_PTR CALLBACK dialog_proc(HWND h, UINT m, WPARAM w, LPARAM l) { return 0; }
static void test_dialog(HWND parent, HINSTANCE mod) {
    WORD t[128] = {};
    put_dword(t,0,WS_CHILD|DS_CONTROL); t[4]=2; t[7]=100; t[8]=100;
    unsigned at=12;
    put_dword(t,at,WS_CHILD|CBS_DROPDOWNLIST); t[at+6]=100;t[at+7]=50;t[at+8]=0x3f8;
    at=put_name(t,at+9,WC_COMBOBOXEXW);t[at++]=0;t[at++]=0;
    at=(at+1)&~1u;
    put_dword(t,at,WS_CHILD);t[at+6]=20;t[at+7]=10;t[at+8]=0x3f6;at+=9;
    t[at++]=0xffff;t[at++]=0x80;at=put_name(t,at,L"...");t[at++]=0;
    HWND dlg=CreateDialogIndirectParamW(mod,(LPCDLGTEMPLATEW)t,parent,dialog_proc,0);
    check(dlg && GetDlgItem(dlg,0x3f8) && GetDlgItem(dlg,0x3f6),"dialog creates extended combo and following button");
    if(dlg)DestroyWindow(dlg);
}
void mainCRTStartup(void) {
    INITCOMMONCONTROLSEX init={sizeof(init),ICC_USEREX_CLASSES};check(InitCommonControlsEx(&init),"init extended classes");
    HINSTANCE mod=GetModuleHandleW(0); WNDCLASSW cls={.lpfnWndProc=parent_proc,.hInstance=mod,.lpszClassName=L"ComboExTest"};RegisterClassW(&cls);
    HWND parent=CreateWindowExW(0,cls.lpszClassName,L"",WS_OVERLAPPED,0,0,300,200,0,0,mod,0);
    test_dialog(parent,mod);
    HWND h=CreateWindowExW(0,WC_COMBOBOXEXW,L"",WS_CHILD|CBS_DROPDOWNLIST,0,0,200,100,parent,(HMENU)76,mod,0);expected=h;
    check(h!=0,"create ComboBoxEx32");
    if(h){
        HWND combo=(HWND)SendMessageW(h,CBEM_GETCOMBOCONTROL,0,0);
        check(combo && combo!=h && GetParent(combo)==h,"real combo child");
        check(!SendMessageW(h,CBEM_GETEDITCONTROL,0,0),"dropdownlist has no edit");
        COMBOBOXEXITEMW in={.mask=CBEIF_TEXT|CBEIF_IMAGE|CBEIF_INDENT|CBEIF_LPARAM,.iItem=-1,.pszText=L"first",.iImage=2,.iIndent=3,.lParam=0x12345};
        check(SendMessageW(h,CBEM_INSERTITEMW,0,(LPARAM)&in)==0,"insert unicode item");
        COMBOBOXEXITEMA a={.mask=CBEIF_TEXT,.iItem=-1,.pszText="second"};
        check(SendMessageW(h,CBEM_INSERTITEMA,0,(LPARAM)&a)==1,"insert ansi item");
        check(inserted==2 && SendMessageW(h,CB_GETCOUNT,0,0)==2,"insert notifications and count");
        WCHAR text[64]; COMBOBOXEXITEMW get={.mask=in.mask,.iItem=0,.pszText=text,.cchTextMax=64};
        check(SendMessageW(h,CBEM_GETITEMW,0,(LPARAM)&get) && eq(text,L"first") && get.iImage==2 && get.iIndent==3 && get.lParam==0x12345,"get extended attributes");
        check(SendMessageW(h,CB_GETITEMDATA,0,0)==0x12345,"public item data is application data");
        check(SendMessageW(h,CB_SETCURSEL,1,0)==1,"select second");
        in.iItem=0;in.pszText=L"updated";check(SendMessageW(h,CBEM_SETITEMW,0,(LPARAM)&in),"set item text and attributes");
        check(SendMessageW(h,CB_GETCURSEL,0,0)==1 && deleted==0,"set preserves selection without delete notification");
        check(SendMessageW(h,CBEM_GETITEMW,0,(LPARAM)&get) && eq(text,L"updated"),"read updated text");
        char shorttext[4];COMBOBOXEXITEMA get_a={.mask=CBEIF_TEXT,.iItem=1,.pszText=shorttext,.cchTextMax=4};
        check(SendMessageW(h,CBEM_GETITEMA,0,(LPARAM)&get_a) && shorttext[0]=='s' && shorttext[3]==0,"ansi get bounds and terminator");
        in=(COMBOBOXEXITEMW){.mask=CBEIF_TEXT,.iItem=-1,.pszText=LPSTR_TEXTCALLBACKW};
        check(SendMessageW(h,CBEM_INSERTITEMW,0,(LPARAM)&in)==2,"insert callback item");get.iItem=2;
        check(SendMessageW(h,CBEM_GETITEMW,0,(LPARAM)&get) && callback && eq(text,L"callback text"),"callback resolves text through parent");
        check(SendMessageW(h,CBEM_SETEXTENDEDSTYLE,0,CBES_EX_NOEDITIMAGE)==0 && SendMessageW(h,CBEM_GETEXTENDEDSTYLE,0,0)==CBES_EX_NOEDITIMAGE,"extended style roundtrip");
        HIMAGELIST images=ImageList_Create(16,16,ILC_COLOR32,1,1);
        check(images && !SendMessageW(h,CBEM_SETIMAGELIST,0,(LPARAM)images) && (HIMAGELIST)SendMessageW(h,CBEM_GETIMAGELIST,0,0)==images,"image list roundtrip");
        check(SendMessageW(h,CB_DELETESTRING,1,0)==2 && deleted==1,"delete notifies and updates count");
        get.iItem=99;check(!SendMessageW(h,CBEM_GETITEMW,0,(LPARAM)&get),"invalid item rejected");
        SendMessageW(h,CB_RESETCONTENT,0,0);check(deleted==3 && !SendMessageW(h,CB_GETCOUNT,0,0),"reset frees all items and notifies");
        DestroyWindow(h);check(ImageList_GetImageCount(images)==0,"control does not destroy caller image list");ImageList_Destroy(images);
    }
    HWND edit=CreateWindowExW(0,WC_COMBOBOXEXW,L"",WS_CHILD|CBS_DROPDOWN,0,0,200,100,parent,0,mod,0);
    check(edit && IsWindow((HWND)SendMessageW(edit,CBEM_GETEDITCONTROL,0,0)),"editable style exposes edit child");
    if(edit)DestroyWindow(edit);DestroyWindow(parent);
    check(!failures,"REGRESSION PASS");ExitProcess(!!failures);
}
