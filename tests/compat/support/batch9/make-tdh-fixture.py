from pathlib import Path
import struct, subprocess as s, sys

E = Path(sys.argv[1]).resolve()
E.mkdir(parents=True, exist_ok=True)

# Build synthetic CRIM/WEVT with two events:
# Event Id=7, Version=1 (original 3 properties: Count, Text, Names[2])
# Event Id=8, Version=1 (full TDH input type matrix 1..21 + dynamic Binary + dynamic count + zero-length array)
# Flags: 0x1=COUNT_FROM_PROP, 0x2=FIXED_COUNT, 0x4=LEN_FROM_PROP
ev7_items = [
    (0, 8, 0, 0, "Count"),        # UInt32
    (0, 1, 0, 0, "Text"),         # UnicodeString (null-term)
    (2, 1, 2, 0, "Names"),        # Fixed count=2 UnicodeString array
]
ev8_items = [
    (0, 1, 0, 0, "UStr"),         # 1: UnicodeString
    (0, 2, 0, 0, "AStr"),         # 2: AnsiString
    (0, 3, 0, 0, "I8"),           # 3: Int8
    (0, 4, 0, 0, "U8"),           # 4: UInt8
    (0, 5, 0, 0, "I16"),          # 5: Int16
    (0, 6, 0, 0, "U16"),          # 6: UInt16
    (0, 7, 0, 0, "I32"),          # 7: Int32
    (0, 8, 0, 0, "U32"),          # 8: UInt32
    (0, 9, 0, 0, "I64"),          # 9: Int64
    (0, 10, 0, 0, "U64"),         # 10: UInt64
    (0, 11, 0, 0, "F32"),         # 11: Float
    (0, 12, 0, 0, "F64"),         # 12: Double
    (0, 13, 0, 0, "Bool"),        # 13: Boolean (4B)
    (0, 6, 0, 0, "BinLen"),       # index 13: UInt16 length for Binary
    (4, 14, 0, 13, "Bin"),        # 14: Binary with dynamic length from prop 13
    (0, 15, 0, 0, "GuidVal"),     # 15: GUID (16B)
    (0, 16, 0, 0, "PtrVal"),      # 16: Pointer (4B or 8B per EVENT_HEADER_FLAG_32_BIT_HEADER)
    (0, 17, 0, 0, "FtVal"),       # 17: FileTime (8B)
    (0, 18, 0, 0, "StVal"),       # 18: SystemTime (16B)
    (0, 19, 0, 0, "SidVal"),      # 19: SID (variable)
    (0, 20, 0, 0, "Hex32"),       # 20: HexInt32 (4B)
    (0, 21, 0, 0, "Hex64"),       # 21: HexInt64 (8B)
    (0, 4, 0, 0, "DynCnt"),       # index 22: UInt8 dynamic array count
    (1, 6, 22, 0, "DynArr"),      # dynamic UInt16 array using prop 22
    (0, 4, 0, 0, "ZeroCnt"),      # index 24: UInt8 zero count
    (1, 8, 24, 0, "ZeroArr"),     # zero-length UInt32 array using prop 24
    (0, 8, 0, 0, "Tail"),         # trailing sentinel UInt32 after zero-length array
]

# Layout:
# 0..36: CRIM header (16B) + 1 provider entry (20B) -> WEVT at 36
# 36..64: WEVT header (16B) + 1 element entry (8B) + 4B pad -> EVNT at 64
# 64..176: EVNT header (16B) + 2 events (2 * 48 = 96B) = 112B -> TEMP7 at 176
# TEMP7: 20B header + 3*20B items = 80B -> TEMP8 at 256
# TEMP8: 20B header + 27*20B items = 560B -> names start at 816
temp7_off = 176
items7_off = temp7_off + 20
temp8_off = items7_off + len(ev7_items) * 20
items8_off = temp8_off + 20
names_off = items8_off + len(ev8_items) * 20

# Pack names
name_offsets = {}
names_blob = bytearray()
cur = names_off
for _, _, _, _, nm in ev7_items + ev8_items:
    if nm not in name_offsets:
        name_offsets[nm] = cur
        enc = (nm + "\0").encode("utf-16le")
        rec = struct.pack("<I", len(enc) + 4) + enc
        # 4-byte align
        while len(rec) % 4:
            rec += b"\x00"
        names_blob += rec
        cur += len(rec)

total_size = cur
b = bytearray(total_size)
def u32(at, v): struct.pack_into("<I", b, at, v)
def u16(at, v): struct.pack_into("<H", b, at, v)

# CRIM
b[0:4] = b"CRIM"
u32(4, total_size)
u32(12, 1)
b[16:32] = bytes.fromhex("11223344556677889900112233445566")
u32(32, 36)

# WEVT at 36
b[36:40] = b"WEVT"
u32(48, 1)
u32(56, 64)

# EVNT at 64
b[64:68] = b"EVNT"
u32(72, 2)
# Event 0: Id=7, Version=1, Template=temp7_off
u16(80, 7); b[82] = 1; u32(100, temp7_off)
# Event 1: Id=8, Version=1, Template=temp8_off
u16(128, 8); b[130] = 1; u32(148, temp8_off)

# TEMP7
b[temp7_off:temp7_off+4] = b"TEMP"
u32(temp7_off + 8, len(ev7_items))
u32(temp7_off + 16, items7_off)
for idx, (flags, intype, cnt, ln, nm) in enumerate(ev7_items):
    at = items7_off + idx * 20
    u32(at, flags); b[at + 4] = intype; u16(at + 12, cnt); u16(at + 14, ln); u32(at + 16, name_offsets[nm])

# TEMP8
b[temp8_off:temp8_off+4] = b"TEMP"
u32(temp8_off + 8, len(ev8_items))
u32(temp8_off + 16, items8_off)
for idx, (flags, intype, cnt, ln, nm) in enumerate(ev8_items):
    at = items8_off + idx * 20
    u32(at, flags); b[at + 4] = intype; u16(at + 12, cnt); u16(at + 14, ln); u32(at + 16, name_offsets[nm])

b[names_off:names_off+len(names_blob)] = names_blob

(E / "events.bin").write_bytes(b)
(E / "fixture.rc").write_text('LANGUAGE 0, 0\n1 WEVT_TEMPLATE "' + str(E / "events.bin") + '"\n')
s.run(["llvm-rc", "/fo", str(E / "fixture.res"), str(E / "fixture.rc")], check=True)
for arch, machine in [("x64", "x64"), ("x86", "x86")]:
    s.run(["lld-link", "/dll", "/noentry", "/machine:" + machine,
           "/out:" + str(E / ("tdh-fixture-" + arch + ".dll")), str(E / "fixture.res")], check=True)
