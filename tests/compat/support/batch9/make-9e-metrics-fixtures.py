from pathlib import Path
import sys,json
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.pens.t2CharStringPen import T2CharStringPen
from fontTools.ttLib import newTable
from fontTools.ttLib.tables.O_S_2f_2 import Panose
out=Path(sys.argv[1]);out.mkdir(exist_ok=True,parents=True)
def make(file,family,weight=400,panose=(2,11,0,0),units=1000,asc=800,desc=200,adv=600,rect=(50,0,550,700),cff=False,italic=0):
 fb=FontBuilder(units,isTTF=not cff);names=['.notdef','space','A','B'];fb.setupGlyphOrder(names);fb.setupCharacterMap({32:'space',65:'A',66:'B'})
 glyphs={}
 for n in names:
  p=T2CharStringPen(adv,None) if cff else TTGlyphPen(None)
  if n!='space':
   x0,y0,x1,y1=rect;p.moveTo((x0,y0));p.lineTo((x1,y0));p.lineTo((x1,y1));
   if n=='B' and cff:p.curveTo((x1,y1+100),(x0,y1+100),(x0,y1))
   else:p.lineTo((x0,y1))
   p.closePath()
  glyphs[n]=p.getCharString() if cff else p.glyph()
 if cff:fb.setupCFF(family.replace(' ','')+'-Regular',{'FullName':family+' Regular','FamilyName':family,'Weight':'Regular'},glyphs,{})
 else:fb.setupGlyf(glyphs)
 fb.setupHorizontalMetrics({n:(adv,rect[0] if n!='space' else 0) for n in names});fb.setupHorizontalHeader(ascent=asc-50,descent=-desc,lineGap=100,caretSlopeRise=1,caretSlopeRun=0)
 style='Bold' if weight==700 else 'Regular';fb.setupNameTable({'familyName':family,'styleName':style,'uniqueFontIdentifier':file,'fullName':family+' '+style,'psName':family.replace(' ','')+'-'+style})
 pn=Panose();pn.bFamilyType,pn.bSerifStyle,pn.bWeight,pn.bProportion=panose
 fb.setupOS2(version=4,sTypoAscender=700,sTypoDescender=-200,sTypoLineGap=100,usWinAscent=asc,usWinDescent=desc,usWeightClass=weight,panose=pn,sxHeight=400,sCapHeight=700,fsSelection=32 if weight==700 else 64,yStrikeoutSize=20,yStrikeoutPosition=300,ySubscriptXSize=600,ySubscriptYSize=700)
 fb.setupPost(italicAngle=italic,underlinePosition=-100,underlineThickness=20)
 fb.setupMaxp();fb.font['head'].flags|=0x10
 gasp=newTable('gasp');gasp.gaspRange={65535:15};fb.font['gasp']=gasp
 fb.save(out/file)
make('9e-metrics.ttf','9E Metrics',units=2048,asc=1900,desc=500,adv=1234,rect=(102,0,1126,1434))
make('9e-map-regular.ttf','9E Mapper')
make('9e-map-bold.ttf','9E Mapper',weight=700,adv=800,rect=(50,0,750,700))
make('9e-script.ttf','9E Script',panose=(3,0,0,0))
make('9e-mono.ttf','9E Mono',panose=(2,2,0,9))
make('9e-unknown.ttf','9E Unknown',panose=(2,0,0,0))
make('9e-gray.ttf','9E Gray',rect=(25,0,525,700))
make('9e-cff.otf','9E CFF',cff=True)
make('9e-angle.ttf','9E Angle',italic=-16.33)
(out/'9e-font-oracle.json').write_text(json.dumps({'source':'Independent FontTools geometry and explicit metrics. No Mime source loaded.','metrics':{'upem':2048,'asc':1900,'desc':500,'advance':1234,'outline':[102,0,1126,1434]},'pixel':{'upem':1000,'advance':600,'outline':[25,0,525,700]},'weights':{'regular_advance':600,'bold_advance':800,'selection_cases':{'400':'regular','600':'simulated regular','650':'bold'}},'cff':{'A':'rectangle','B':'rectangle with cubic top controls y=800'}},indent=2))
