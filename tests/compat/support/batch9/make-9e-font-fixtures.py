"""Independent geometry/name fixtures; no Mime implementation is imported."""
import json,sys
from pathlib import Path
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
out=Path(sys.argv[1]);out.mkdir(parents=True,exist_ok=True)
def make(name,path):
 fb=FontBuilder(1000,isTTF=True);names=['.notdef']+[f'g{x}' for x in range(32,127)]
 fb.setupGlyphOrder(names);fb.setupCharacterMap({x:f'g{x}' for x in range(32,127)})
 glyphs={}
 for n in names:
  p=TTGlyphPen(None)
  if n!='g32':
   p.moveTo((50,0));p.lineTo((550,0));p.lineTo((550,700));p.lineTo((50,700));p.closePath()
  glyphs[n]=p.glyph()
 fb.setupGlyf(glyphs);fb.setupHorizontalMetrics({n:(600,50 if n!='g32' else 0) for n in names})
 fb.setupHorizontalHeader(ascent=800,descent=-200,lineGap=0)
 fb.setupNameTable({'familyName':name,'styleName':'Regular','uniqueFontIdentifier':name+' Fixture','fullName':name+' Regular','psName':name.replace(' ','')+'-Regular'})
 fb.setupOS2(sTypoAscender=800,sTypoDescender=-200,sTypoLineGap=0,usWinAscent=800,usWinDescent=200)
 fb.setupPost(underlinePosition=-100,underlineThickness=50);fb.save(path)
make('Batch9E Pixel',out/'9e-pixel.ttf')
(out/'9e-font-fixtures.json').write_text(json.dumps({'unitsPerEm':1000,'advance':600,'ascent':800,'descent':200,'rectangle':[50,0,550,700],'source':'FontTools FontBuilder; independent hand-specified geometry'},indent=2)+'\n')
