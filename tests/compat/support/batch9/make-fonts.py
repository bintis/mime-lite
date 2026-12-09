import sys
from pathlib import Path
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.designspaceLib import DesignSpaceDocument,AxisDescriptor,SourceDescriptor,InstanceDescriptor
from fontTools.varLib import build
from fontTools.varLib.instancer import instantiateVariableFont
E=Path(sys.argv[1]).resolve();out=E;out.mkdir(exist_ok=True)
names=['.notdef','space','A','B','acute','Aacute']
def glyph(rects):
 p=TTGlyphPen(None)
 for x,y,w,h in rects:p.moveTo((x,y));p.lineTo((x+w,y));p.lineTo((x+w,y+h));p.lineTo((x,y+h));p.closePath()
 return p.glyph()
doc=DesignSpaceDocument();axis=AxisDescriptor();axis.name='Weight';axis.tag='wght';axis.minimum=100;axis.default=400;axis.maximum=900;doc.addAxis(axis)
for weight,wide in [(100,60),(400,120),(900,240)]:
 fb=FontBuilder(1000,isTTF=True);fb.setupGlyphOrder(names);fb.setupCharacterMap({32:'space',65:'A',66:'B',193:'Aacute'})
 gs={'.notdef':glyph([(0,0,50,50)]),'space':glyph([]),'A':glyph([(20,-40,wide,700)]),'B':glyph([(0,0,wide+80,600)]),'acute':glyph([(10,750,40,50)])};pen=TTGlyphPen(gs);pen.addComponent('A',(1,0,0,1,0,0));pen.addComponent('acute',(1,0,0,1,wide,0));gs['Aacute']=pen.glyph();fb.setupGlyf(gs);fb.setupHorizontalMetrics({g:(500+wide,0) for g in names});fb.setupHorizontalHeader(ascent=850,descent=-150);fb.setupNameTable({'familyName':'Batch9 Variable','styleName':str(weight),'uniqueFontIdentifier':'Batch9-'+str(weight),'fullName':'Batch9 Variable '+str(weight),'psName':'Batch9Variable-'+str(weight)});fb.setupOS2(sTypoAscender=850,sTypoDescender=-150,usWinAscent=850,usWinDescent=150);fb.setupPost();path=out/f'master-{weight}.ttf';fb.save(path)
 source=SourceDescriptor();source.path=str(path);source.name=str(weight);source.location={'Weight':weight}
 if weight==400:source.copyInfo=source.copyLib=source.copyFeatures=True
 doc.addSource(source)
for w in [100,250,400,650,900]:
 inst=InstanceDescriptor();inst.familyName='Batch9 Variable';inst.styleName=str(w);inst.name=str(w);inst.location={'Weight':w};doc.addInstance(inst)
doc.write(out/'test.designspace');font,_,_=build(doc);font.save(out/'variable.ttf')
for index,w in enumerate([100,250,400,650,900]):instantiateVariableFont(font,{'wght':w},inplace=False).save(out/f'reference-{index}.ttf')
print('Generated independent variable font and five static references.')

# Guest GDI references have unique names so the variable face cannot shadow them.
from fontTools.ttLib import TTFont
for i in range(5):
 ref=TTFont(out/f'reference-{i}.ttf')
 for n in ref['name'].names:
  if n.nameID in [1,3,4,6,16]:n.string=(f'Batch9 Reference {i}').encode(n.getEncoding())
  if n.nameID in [2,17]:n.string='Regular'.encode(n.getEncoding())
 ref.save(out/f'variable-ref{i}.ttf')

italic = TTFont(out / 'master-400.ttf')
italic_names = {
    1: 'Batch9 Static', 2: 'Italic', 3: 'Batch9 Static Italic fixture',
    4: 'Batch9 Static Italic', 6: 'Batch9Static-Italic',
    16: 'Batch9 Static', 17: 'Italic',
}
for record in italic['name'].names:
    if record.nameID in italic_names:
        record.string = italic_names[record.nameID].encode(record.getEncoding())
italic['OS/2'].fsSelection |= 1
italic['head'].macStyle |= 2
italic['post'].italicAngle = -12
italic.save(out / 'variable-italic.ttf')
