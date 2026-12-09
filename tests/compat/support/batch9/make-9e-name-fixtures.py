from pathlib import Path
import sys,runpy,json
from fontTools.ttLib import TTFont
S=Path(__file__).resolve().parents[4];O=Path(sys.argv[1]);O.mkdir(exist_ok=True)
sys.argv=[str(S/'tests/compat/support/batch9/make-9e-font-fixtures.py'),str(O)];ns=runpy.run_path(sys.argv[0]);make=ns['make']
base='Batch9Name'+('X'*21);assert len(base)==31
for n in (30,31,32):make(base[:n] if n<32 else base+'Y',O/f'9e-name{n}.ttf')
f=TTFont(O/'9e-name30.ttf');alias=base
for nameid,value in [(1,alias),(4,alias+' Regular')]:f['name'].setName(value,nameid,3,1,0x804)
f.save(O/'9e-alias.ttf')
# Existing variable fixture already has five independent static outlines.
sys.argv=[str(S/'tests/compat/support/batch9/make-fonts.py'),str(O)];runpy.run_path(sys.argv[0])
f=TTFont(O/'variable.ttf')
for rec in f['name'].names:
 if rec.nameID in (1,16):rec.string='Batch9E Ordered'.encode(rec.getEncoding())
 if rec.nameID in (3,4):rec.string='Batch9E Ordered Regular'.encode(rec.getEncoding())
# Reversed lexical names distinguish fvar order from sorting by name; keep base
# default at 400 and tie the first two instances at requested weight 625.
insts=f['fvar'].instances
insts[0].coordinates['wght']=550;insts[1].coordinates['wght']=700;insts[3].coordinates['wght']=850
for i,inst in enumerate(insts):
 en=['Zulu','Alpha','Regular','Omega','Heavy'][i];zh=['首序','次序','常规','中重','最重'][i]
 for lang,value in [(0x409,en),(0x804,zh)]:f['name'].setName(value,inst.subfamilyNameID,3,1,lang)
f['name'].setName('Batch9E Ordered',16,3,1,0x409);f['name'].setName('九E顺序字体',1,3,1,0x804);f['name'].setName('九E顺序字体',16,3,1,0x804)
f.save(O/'9e-order.ttf')
(O/'9e-names-expected.json').write_text(json.dumps({'family30':base[:30],'family31':base,'family32':base+'Y','orderFamily':'Batch9E Ordered','fvarOrder':['Zulu','Alpha','Regular','Omega','Heavy'],'weights':[550,700,400,850,900]},ensure_ascii=False,indent=2)+'\n')
