from pathlib import Path
import struct,json,sys
out=Path(sys.argv[1]);out.mkdir(exist_ok=True,parents=True)
# Hand-authored 2.0 FNT in one NE RT_FONT resource. A is an outlined box, B cross.
rowsA=[0,0x7e,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x7e,0,0]
rowsB=[0,0x18,0x18,0x18,0x7e,0x7e,0x18,0x18,0x18,0x18,0,0]
f=bytearray(118+12+36);name=b'9E Raster\0';face=len(f);f+=name
u16=lambda off,val:struct.pack_into('<H',f,off,val)
u32=lambda off,val:struct.pack_into('<I',f,off,val)
u16(0,0x200);u32(2,len(f));u16(68,9);u16(70,96);u16(72,96);u16(74,9);u16(76,2);u16(83,400);u16(86,8);u16(88,12);f[90]=0x30;u16(91,8);u16(93,8);f[95]=65;f[96]=66;f[97]=0;f[98]=0;u16(99,1);u32(105,face)
for i,rows in enumerate([rowsA,rowsB,rowsA]):u16(118+4*i,8);u16(120+4*i,130+12*i);f[130+12*i:142+12*i]=bytes(rows)
ne=bytearray(256);ne[:2]=b'MZ';struct.pack_into('<I',ne,0x3c,0x80);ne[128:130]=b'NE';struct.pack_into('<H',ne,128+0x24,0x40);struct.pack_into('<HHHHIHHHHHH',ne,192,0,0x8008,1,0,0,256,len(f),0,0x8001,0,0)
# Resource entry begins at 202 (shift + typeinfo); set exact entry, then end type.
struct.pack_into('<HHI',ne,194,0x8008,1,0);struct.pack_into('<6H',ne,202,256,len(f),0,0x8001,0,0);struct.pack_into('<H',ne,214,0)
(out/'9e-raster.fon').write_bytes(ne+f)
(out/'9e-raster-oracle.json').write_text(json.dumps({'source':'hand-authored NE/FNT v2; no Mime code','cell':[8,12],'ascent':9,'internalLeading':2,'A':rowsA,'B':rowsB},indent=2))
