/* Batch 10 dual-arch verification: 10B (WTSQueryUserToken, UBPM ETW session), 10-HW1 (real host CPU/DMI/microcode),
 * and 10-HW2 (ACPI/SMBIOS firmware tables & real PCI device tree). */
#include <mime/nt.h>
#include <mime/ntapi.h>
#include <mime/win32/winbase.h>

DECLSPEC_IMPORT BOOL WINAPI WTSQueryUserToken(ULONG id, PHANDLE token);
DECLSPEC_IMPORT UINT WINAPI EnumSystemFirmwareTables(DWORD provider, PVOID buffer, DWORD size);
DECLSPEC_IMPORT UINT WINAPI GetSystemFirmwareTable(DWORD provider, DWORD id, PVOID buffer, DWORD size);

typedef struct {
    ULONG WnodeSize, ProviderId;
    UINT64 HistoricalContext;
    INT64 TimeStamp;
    GUID Guid;
    ULONG ClientContext, Flags;
    ULONG BufferSize, MinimumBuffers, MaximumBuffers, MaximumFileSize, LogFileMode, FlushTimer, EnableFlags;
    LONG AgeLimit;
    ULONG NumberOfBuffers, FreeBuffers, EventsLost, BuffersWritten, LogBuffersLost, RealTimeBuffersLost;
    HANDLE LoggerThreadId;
    ULONG LogFileNameOffset, LoggerNameOffset;
} TRACE_PROPERTIES_;

DECLSPEC_IMPORT ULONG WINAPI ControlTraceW(UINT64 handle, LPCWSTR name, TRACE_PROPERTIES_ *properties, ULONG code);

static unsigned failures;

static void check(BOOL ok, const char *label)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, label, (DWORD)lstrlenA(label), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    if (!ok)
        failures++;
}

static BOOL read_reg_sz(HKEY root, LPCWSTR subkey, LPCWSTR value, WCHAR *out, DWORD chars)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return FALSE;
    DWORD type = 0, bytes = chars * sizeof(WCHAR);
    LSTATUS st = RegQueryValueExW(key, value, nullptr, &type, (BYTE *)out, &bytes);
    RegCloseKey(key);
    return st == ERROR_SUCCESS && type == REG_SZ && out[0] != 0;
}

static void test_10b_wts_and_ubpm(void)
{
    SetLastError(0);
    BOOL ok = WTSQueryUserToken(1, nullptr);
    check(!ok && GetLastError() == ERROR_INVALID_PARAMETER, "WTSQueryUserToken(NULL) returns ERROR_INVALID_PARAMETER");

    HANDLE tok = (HANDLE)(ULONG_PTR)0x1234;
    SetLastError(0);
    ok = WTSQueryUserToken(1, &tok);
    check(!ok && GetLastError() == ERROR_PRIVILEGE_NOT_HELD,
          "WTSQueryUserToken as non-SYSTEM returns ERROR_PRIVILEGE_NOT_HELD");

    /* UBPM real-time trace session created by services.exe TriggerStart (code 0 = EVENT_TRACE_CONTROL_QUERY). */
    struct {
        TRACE_PROPERTIES_ p;
        WCHAR name[64];
        WCHAR file[64];
    } q;
    memset(&q, 0, sizeof(q));
    q.p.WnodeSize = sizeof(q);
    q.p.LoggerNameOffset = sizeof(TRACE_PROPERTIES_);
    q.p.LogFileNameOffset = sizeof(TRACE_PROPERTIES_) + sizeof(q.name);
    ULONG err = ControlTraceW(0, L"UBPM", &q.p, 0);
    check(err == ERROR_SUCCESS, "UBPM ETW custom trigger session is active");
}

static void test_10hw1_cpu_and_dmi(void)
{
#if defined(__x86_64__) || defined(__i386__)
    unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
    __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(1), "c"(0));
    check((ecx & (1u << 31)) == 0, "CPUID leaf 1 bit 31 (hypervisor present) is clear");

    char vendor[13] = {};
    __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0), "c"(0));
    memcpy(vendor, &ebx, 4);
    memcpy(vendor + 4, &edx, 4);
    memcpy(vendor + 8, &ecx, 4);
    check(lstrcmpA(vendor, "AuthenticAMD") == 0 || lstrcmpA(vendor, "GenuineIntel") == 0,
          "CPUID leaf 0 reports real x86 CPU vendor");
#endif

    WCHAR proc_name[128] = {}, bios_vendor[128] = {}, sys_mfg[128] = {};
    check(read_reg_sz(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                      L"ProcessorNameString", proc_name, RTL_NUMBER_OF(proc_name)),
          "CentralProcessor\\0 ProcessorNameString populated");
    check(read_reg_sz(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\BIOS", L"BIOSVendor", bios_vendor,
                      RTL_NUMBER_OF(bios_vendor)),
          "BIOS\\BIOSVendor populated from host DMI");
    check(read_reg_sz(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\BIOS", L"SystemManufacturer", sys_mfg,
                      RTL_NUMBER_OF(sys_mfg)),
          "BIOS\\SystemManufacturer populated from host DMI");

    HKEY cpu = nullptr;
    BOOL has_meta = FALSE;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0, KEY_READ, &cpu) ==
        ERROR_SUCCESS) {
        DWORD type = 0, size = 0;
        has_meta = RegQueryValueExW(cpu, L"Update Revision", nullptr, &type, nullptr, &size) == ERROR_SUCCESS &&
                   size == 4 &&
                   RegQueryValueExW(cpu, L"Platform Specific Field 1", nullptr, &type, nullptr, &size) ==
                       ERROR_SUCCESS &&
                   RegQueryValueExW(cpu, L"CPU Meta Data", nullptr, &type, nullptr, &size) == ERROR_SUCCESS;
        RegCloseKey(cpu);
    }
    check(has_meta, "CentralProcessor\\0 has Update Revision / Platform Specific Field 1 / CPU Meta Data");
}

static void test_10hw2_acpi_smbios_pci(void)
{
    UINT acpi_bytes = EnumSystemFirmwareTables('ACPI', nullptr, 0);
    check(acpi_bytes >= 4 && (acpi_bytes % 4) == 0, "EnumSystemFirmwareTables('ACPI') returns non-empty table list");

    UINT facp_bytes = GetSystemFirmwareTable('ACPI', 'PCAF' /* little-endian 'FACP' */, nullptr, 0);
    if (!facp_bytes)
        facp_bytes = GetSystemFirmwareTable('ACPI', 0x50434146u, nullptr, 0);
    check(facp_bytes >= 36, "GetSystemFirmwareTable('ACPI', FACP) returns valid FACP size");

    UINT rsmb_bytes = GetSystemFirmwareTable('RSMB', 0, nullptr, 0);
    check(rsmb_bytes >= 32, "GetSystemFirmwareTable('RSMB', 0) returns valid SMBIOS size");

    HKEY pci = nullptr;
    DWORD pci_count = 0;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Enum\\PCI", 0, KEY_READ, &pci) ==
        ERROR_SUCCESS) {
        WCHAR name[160];
        for (DWORD i = 0;; i++) {
            DWORD chars = RTL_NUMBER_OF(name);
            if (RegEnumKeyExW(pci, i, name, &chars, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
                break;
            pci_count++;
        }
        RegCloseKey(pci);
    }
    check(pci_count >= 1, "SYSTEM\\CurrentControlSet\\Enum\\PCI contains scanned PCI devices");
}

void mainCRTStartup(void)
{
    test_10b_wts_and_ubpm();
    test_10hw1_cpu_and_dmi();
    test_10hw2_acpi_smbios_pci();
    ExitProcess(failures ? 1 : 0);
}
