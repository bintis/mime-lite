/* Reference ACPI firmware tables embedded via C23 #embed (byte-identical to acpi_tables.bin). */
#ifndef ACPI_TABLES_H
#define ACPI_TABLES_H

#ifndef ACPI_TABLE_INFO_DEFINED
#define ACPI_TABLE_INFO_DEFINED
typedef struct ACPI_TABLE_INFO {
    ULONG Signature;
    const UCHAR *Data;
    ULONG Size;
} ACPI_TABLE_INFO;
#endif

static const UCHAR acpi_blob[] = {
#embed "acpi_tables.bin"
};

static const ACPI_TABLE_INFO acpi_tables[] = {
    { 0x50434146, acpi_blob + 0, 276 },
    { 0x43495041, acpi_blob + 276, 1049 },
    { 0x54445447, acpi_blob + 1325, 156 },
    { 0x4746434d, acpi_blob + 1481, 172 },
    { 0x54545050, acpi_blob + 1653, 570 },
    { 0x54524f49, acpi_blob + 2223, 5285 },
    { 0x54525343, acpi_blob + 7508, 47406 },
    { 0x32474244, acpi_blob + 54914, 1518 },
    { 0x54524742, acpi_blob + 56432, 56 },
    { 0x56454453, acpi_blob + 56488, 110 },
    { 0x52435053, acpi_blob + 56598, 80 },
    { 0x324d5054, acpi_blob + 56678, 84 },
    { 0x54524542, acpi_blob + 56762, 48 },
    { 0x54445046, acpi_blob + 56810, 52 },
    { 0x4d44534d, acpi_blob + 56862, 85 },
    { 0x54445353, acpi_blob + 56947, 9274 },
    { 0x54445344, acpi_blob + 66221, 258108 },
};

#define ACPI_TABLE_COUNT (sizeof(acpi_tables) / sizeof(acpi_tables[0]))

#endif
