/* the host's own firmware tables, handed to the guest so it sees the machine it runs on. */
#ifndef MIME_FIRMWARE_H
#define MIME_FIRMWARE_H

#include "mime_host.h"

#include "../include/mime/abi.h"

#include <stdbool.h>
#include <stddef.h>

/*
 * reads the acpi tables and the smbios of this machine into one MimeFirmware blob, with the edid of a panel when one
 * has it. false with an error when the tables or the smbios cannot be read. root is needed, the /sys/firmware tables
 * are root only.
 */
bool mime_firmware_build(MimeFirmware **out, size_t *size);

/* the firmware mime up saved for this start, false when there is none. */
bool mime_firmware_load(const MimePaths *paths, MimeFirmware **out, size_t *size);

/* saves the firmware read as root for the machine, false with an error when it cannot be written. */
bool mime_firmware_save(const MimePaths *paths, const MimeFirmware *firmware, size_t size);

/* true when strict host hardware capture is requested via MIME_REQUIRE_HW_CAPTURE=1 (or --strict-hw). */
bool mime_firmware_require_strict(void);

/* saves host DMI fingerprint alongside firmware.bin and pci.bin so cached snapshots stay bound to this machine. */
bool mime_firmware_save_meta(const MimePaths *paths);

/* true when a cached root-captured firmware.bin + pci.bin pair exists and matches this machine's DMI. */
bool mime_firmware_snapshot_valid(const MimePaths *paths);

#endif
