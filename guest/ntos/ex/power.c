#include "../ntos.h"
#include "../se/se.h"
#define SHUTDOWN_PRIVILEGE 19
/*
 * measured on windows 11 without a battery: on the mains, every other field zero, so GetSystemPowerStatus of the
 * genuine kernel32 reports no system battery. an input needs the shutdown privilege, as for most levels.
 */
static NTSTATUS battery_state(PVOID input, PVOID output, ULONG output_length)
{
    struct {
        BOOLEAN AcOnLine;
        BOOLEAN BatteryPresent;
        BOOLEAN Charging;
        BOOLEAN Discharging;
        BOOLEAN Spare1[3];
        UCHAR Tag;
        ULONG MaxCapacity;
        ULONG RemainingCapacity;
        ULONG Rate;
        ULONG EstimatedTime;
        ULONG DefaultAlert1;
        ULONG DefaultAlert2;
    } state = {.AcOnLine = TRUE};
    if (input && !SepSinglePrivilegeCheck(SHUTDOWN_PRIVILEGE, KeGetPreviousMode()))
        return STATUS_PRIVILEGE_NOT_HELD;
    if (!output || !output_length)
        return STATUS_INVALID_PARAMETER;
    if (output_length < sizeof(state))
        return STATUS_BUFFER_TOO_SMALL;
    if (KeGetPreviousMode() == UserMode)
        return KiCopyToUser(output, &state, sizeof(state));
    memcpy(output, &state, sizeof(state));
    return STATUS_SUCCESS;
}


NTSTATUS NTAPI NtPowerInformation(ULONG level, PVOID input, ULONG input_length, PVOID output, ULONG output_length)
{
    if (level == 5)
        return battery_state(input, output, output_length);
    return STATUS_INVALID_PARAMETER;
}
