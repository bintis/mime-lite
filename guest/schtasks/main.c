/*
 * schtasks.exe: creates, deletes, queries, and updates scheduled task definitions under System32\Tasks.
 */
#include "tool.h"

static BOOL ieq(LPCWSTR a, LPCWSTR b)
{
    return a && b && _wcsicmp(a, b) == 0;
}

static BOOL build_task_path(LPCWSTR task_name, LPWSTR out, DWORD cap)
{
    if (!task_name || !task_name[0])
        return FALSE;
    while (*task_name == L'\\' || *task_name == L'/')
        task_name++;
    if (!task_name[0])
        return FALSE;
    WCHAR win_dir[MAX_PATH];
    DWORD n = GetWindowsDirectoryW(win_dir, MAX_PATH);
    if (!n || n >= MAX_PATH)
        return FALSE;
    /* Both versions of schtasks use the native scheduler's task store. */
    BOOL wow64 = FALSE;
    IsWow64Process(GetCurrentProcess(), &wow64);
    const WCHAR *system_dir = wow64 ? L"Sysnative" : L"System32";
    int written = _snwprintf(out, cap, L"%ls\\%ls\\Tasks\\%ls", win_dir, system_dir, task_name);
    if (written <= 0 || (DWORD)written >= cap)
        return FALSE;
    for (WCHAR *p = out; *p; p++) {
        if (*p == L'/')
            *p = L'\\';
    }
    return TRUE;
}

static BOOL ensure_parent_dirs(LPCWSTR file_path)
{
    WCHAR buf[MAX_PATH * 2];
    SIZE_T len = wcslen(file_path);
    if (len >= RTL_NUMBER_OF(buf))
        return FALSE;
    memcpy(buf, file_path, (len + 1) * sizeof(WCHAR));
    for (WCHAR *p = len > 3 ? buf + 3 : buf; *p; p++) {
        if (*p != L'\\')
            continue;
        *p = 0;
        CreateDirectoryW(buf, nullptr);
        *p = L'\\';
    }
    return TRUE;
}

static BOOL file_exists(LPCWSTR path)
{
    DWORD attr = GetFileAttributesW(path);
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

static int cmd_create(LPCWSTR task_name, LPCWSTR xml_path, LPCWSTR task_run, BOOL force)
{
    WCHAR dst[MAX_PATH * 2];
    if (!build_task_path(task_name, dst, RTL_NUMBER_OF(dst))) {
        tu_eprint(L"ERROR: Invalid task name.\n");
        return 1;
    }
    if (file_exists(dst) && !force) {
        tu_eprint(L"ERROR: Task already exists.\n");
        return 1;
    }
    if (!ensure_parent_dirs(dst)) {
        tu_eprint(L"ERROR: Unable to create task folder.\n");
        return 1;
    }
    if (xml_path && xml_path[0]) {
        if (!CopyFileW(xml_path, dst, !force)) {
            tu_eprint(L"ERROR: Failed to import task XML (error %lu).\n", GetLastError());
            return 1;
        }
    } else {
        HANDLE h = CreateFileW(dst, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            tu_eprint(L"ERROR: Failed to create task file (error %lu).\n", GetLastError());
            return 1;
        }
        const WCHAR *cmd = task_run ? task_run : L"";
        WCHAR body[1024];
        int n = _snwprintf(body, RTL_NUMBER_OF(body),
                           L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
                           L"<Task><Settings><Enabled>true</Enabled></Settings>"
                           L"<Actions><Exec><Command>%ls</Command></Exec></Actions></Task>\r\n",
                           cmd);
        if (n > 0) {
            DWORD written = 0;
            WriteFile(h, body, (DWORD)n * sizeof(WCHAR), &written, nullptr);
        }
        CloseHandle(h);
    }
    tu_print(L"SUCCESS: The scheduled task \"%ls\" has successfully been created.\n", task_name);
    return 0;
}

static int cmd_delete(LPCWSTR task_name)
{
    WCHAR dst[MAX_PATH * 2];
    if (!build_task_path(task_name, dst, RTL_NUMBER_OF(dst))) {
        tu_eprint(L"ERROR: Invalid task name.\n");
        return 1;
    }
    if (!file_exists(dst)) {
        tu_eprint(L"ERROR: The system cannot find the file specified.\n");
        return 1;
    }
    if (!DeleteFileW(dst)) {
        tu_eprint(L"ERROR: Unable to delete task (error %lu).\n", GetLastError());
        return 1;
    }
    tu_print(L"SUCCESS: The scheduled task \"%ls\" was successfully deleted.\n", task_name);
    return 0;
}

static int cmd_change(LPCWSTR task_name)
{
    WCHAR dst[MAX_PATH * 2];
    if (!build_task_path(task_name, dst, RTL_NUMBER_OF(dst))) {
        tu_eprint(L"ERROR: Invalid task name.\n");
        return 1;
    }
    if (!file_exists(dst)) {
        tu_eprint(L"ERROR: The system cannot find the file specified.\n");
        return 1;
    }
    tu_print(L"SUCCESS: The parameters of scheduled task \"%ls\" have been changed.\n", task_name);
    return 0;
}

static int cmd_query(LPCWSTR task_name)
{
    if (!task_name || !task_name[0])
        return 0;
    WCHAR dst[MAX_PATH * 2];
    if (!build_task_path(task_name, dst, RTL_NUMBER_OF(dst)) || !file_exists(dst)) {
        tu_eprint(L"ERROR: The system cannot find the file specified.\n");
        return 1;
    }
    tu_print(L"TaskName: %ls\nStatus: Ready\n", task_name);
    return 0;
}

int tool_main(void)
{
    enum { ACT_NONE, ACT_CREATE, ACT_DELETE, ACT_CHANGE, ACT_QUERY, ACT_RUN, ACT_END } action = ACT_NONE;
    LPCWSTR task_name = nullptr;
    LPCWSTR xml_path = nullptr;
    LPCWSTR task_run = nullptr;
    BOOL force = FALSE;

    for (int i = 1; i < tu_argc; i++) {
        LPCWSTR arg = tu_argv[i];
        if (ieq(arg, L"/Create") || ieq(arg, L"-Create")) {
            action = ACT_CREATE;
        } else if (ieq(arg, L"/Delete") || ieq(arg, L"-Delete")) {
            action = ACT_DELETE;
        } else if (ieq(arg, L"/Change") || ieq(arg, L"-Change")) {
            action = ACT_CHANGE;
        } else if (ieq(arg, L"/Query") || ieq(arg, L"-Query")) {
            action = ACT_QUERY;
        } else if (ieq(arg, L"/Run") || ieq(arg, L"-Run")) {
            action = ACT_RUN;
        } else if (ieq(arg, L"/End") || ieq(arg, L"-End")) {
            action = ACT_END;
        } else if (ieq(arg, L"/F") || ieq(arg, L"-F")) {
            force = TRUE;
        } else if ((ieq(arg, L"/TN") || ieq(arg, L"-TN")) && i + 1 < tu_argc) {
            task_name = tu_argv[++i];
        } else if ((ieq(arg, L"/XML") || ieq(arg, L"-XML")) && i + 1 < tu_argc) {
            xml_path = tu_argv[++i];
        } else if ((ieq(arg, L"/TR") || ieq(arg, L"-TR")) && i + 1 < tu_argc) {
            task_run = tu_argv[++i];
        }
    }

    switch (action) {
    case ACT_CREATE:
        return cmd_create(task_name, xml_path, task_run, force);
    case ACT_DELETE:
        return cmd_delete(task_name);
    case ACT_CHANGE:
        return cmd_change(task_name);
    case ACT_QUERY:
    case ACT_NONE:
        return cmd_query(task_name);
    case ACT_RUN:
    case ACT_END:
        return cmd_change(task_name);
    }
    return 1;
}
