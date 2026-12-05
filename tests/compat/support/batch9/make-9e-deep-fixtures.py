from pathlib import Path
import runpy,sys,struct,array
from fontTools.ttLib import TTFont,newTable
from fontTools.ttLib.tables._g_l_y_f import Glyph
from fontTools.ttLib.tables.ttProgram import Program
from fontTools.ttLib.tables._c_m_a_p import CmapSubtable
s=Path(__file__).resolve().parent
ctx=runpy.run_path(str(s/'make-9e-metrics-fixtures.py'));make=ctx['make'];out=ctx['out']
make('9e-vdmx.ttf','9E VDMX')
f=TTFont(out/'9e-vdmx.ttf');t=newTable('VDMX');t.version=1;t.numRecs=1;t.numRatios=1;t.ratRanges=[dict(bCharSet=1,xRatio=1,yStartRatio=1,yEndRatio=1,groupIndex=0)];t.groups=[{8:(8,-2),9:(10,-2),10:(11,-3)}];t.groupIndex=[0];f['VDMX']=t;f.save(out/'9e-vdmx.ttf')
make('9e-linear.ttf','9E Linear',units=2048,asc=1900,desc=500,adv=1234)
f=TTFont(out/'9e-linear.ttf');f['head'].flags&=~0x14;f.save(out/'9e-linear.ttf')
for name in ('9E Symbol','Symbol','Wingdings'):
 file=name.replace(' ','-').lower()+'.ttf';make(file,name)
 f=TTFont(out/file);c=CmapSubtable.newSubtable(4);c.platformID=3;c.platEncID=0;c.language=0;c.cmap={0xf020:'space',0xf041:'A',0xf095:'B'};f['cmap'].tables=[c];f['OS/2'].ulCodePageRange1=0x80000000;f.save(out/file)
make('9e-cvt.ttf','9E CVT')
f=TTFont(out/'9e-cvt.ttf');t=newTable('cvt ');t.values=array.array('h',[200]);f['cvt ']=t
# A writes CVT[0]=8px; B reads it into the right phantom point. Both programs are hand-written TT bytecode.
for glyph,asm in [('A',['PUSHW[ ]','0','512','WCVTP[ ]']),('B',['SVTCA[1]','PUSHB[ ]','5','0','RCVT[ ]','SCFS[ ]'])]:
 p=Program();p.fromAssembly(asm);f['glyf'][glyph].program=p
f['maxp'].maxSizeOfInstructions=32;f['maxp'].maxStackElements=8;f['maxp'].maxZones=2;f['head'].flags|=0x14;f.save(out/'9e-cvt.ttf')

make('9e-fitting.ttf','9E Fitting')
f=TTFont(out/'9e-fitting.ttf');p=Program();p.fromAssembly(['SVTCA[1]','PUSHB[ ]','32','GETINFO[ ]','IF[ ]','PUSHW[ ]','5','640','SCFS[ ]','ELSE[ ]','PUSHW[ ]','5','448','SCFS[ ]','EIF[ ]']);f['glyf']['A'].program=p;f['head'].flags|=0x14;f['maxp'].maxStackElements=8;f['maxp'].maxSizeOfInstructions=40;f.save(out/'9e-fitting.ttf')
make('9e-curves.ttf','9E Curves',rect=(0,0,1000,1000))
f=TTFont(out/'9e-curves.ttf')
from fontTools.pens.ttGlyphPen import TTGlyphPen
p=TTGlyphPen(None);p.moveTo((0,0));p.lineTo((1000,0));p.lineTo((1000,200));p.qCurveTo((500,1000),(0,200));p.closePath();f['glyf']['A']=p.glyph()
p=TTGlyphPen(None)
for points in [[(0,0),(1000,0),(1000,1000),(0,1000)],[(300,300),(300,700),(700,700),(700,300)]]:
 p.moveTo(points[0])
 for pt in points[1:]:p.lineTo(pt)
 p.closePath()
f['glyf']['B']=p.glyph();f.save(out/'9e-curves.ttf')

make('9e-bold.ttf','9E Bold',adv=1200,rect=(0,0,1000,1000))

# A separate hand-authored FNT family for default mapper selection.
runpy.run_path(str(s/'make-9e-raster-fixture.py'))
p=out/'9e-raster.fon';data=p.read_bytes();data=data.replace(b'9E Raster\0',b'Fixedsys\0\0');(out/'9e-fixedsys.fon').write_bytes(data)
