import pcbnew as p,math,json
from pathlib import Path
from route_design import Router
from build_design import vec,pos,track,via
r=Path(__file__).resolve().parents[1];file=r/'mainboard/ed103tc2-main-v1.kicad_pcb'
import sexpdata as sx
from build_design import child,tag,dump
tree=sx.loads((r/'baseline_interface_v3.kicad_pcb').read_text(encoding='utf8'))
keep=[]
for t in tree:
 if tag(t) in ['segment','via']:
  pts=[child(t,k)[1:3] for k in (['at'] if tag(t)=='via' else ['start','end'])]
  xs=[float(v[0]) for v in pts];ys=[float(v[1]) for v in pts]
  if max(xs)>69 and min(xs)<81 and max(ys)>-10 and min(ys)<3:continue
 keep.append(t)
dump(keep,r/'cleared_v4.kicad_pcb')
b=p.LoadBoard(str(r/'cleared_v4.kicad_pcb'))
# Board x=25..125 maps to body x=51..151; x_body=x_board+26.
moves={'J1':(75,-8.8,180),'D9':(86,-7,0),'D8':(88,-7,0),
       'J9':(106,-2,0),'SW3':(120,-8.8,180),
       'U14':(31,28,0),'C48':(31,24,0),'C49':(31,32,0)}
anchors=[]
for ref,(x,y,a) in moves.items():
 f=b.FindFootprintByReference(ref)
 for pad in f.Pads():
  if pad.GetNetCode()<=0 or pad.GetNetname().startswith('unconnected-'):continue
  temp=p.PAD(f);temp.SetPosition(pad.GetPosition());temp.SetNet(pad.GetNet());temp.SetLayerSet(pad.GetLayerSet())
  anchors.append((ref,pad,temp,pad.GetNetname()))
 f.SetPosition(vec(x,y));f.SetOrientationDegrees(a)
 f.Reference().SetVisible(False);f.Value().SetVisible(False)
for t in b.GetDrawings():
 if isinstance(t,p.PCB_TEXT) and 'V3.1' in t.GetText():t.SetText(t.GetText().replace('V3.1','V4.0'))
router=Router(b,(25,-10.5,125,64.5));router.width=.2
escaped=[]
for ref,a,anchor,name in anchors:
 if ref=='J1' and a.GetNumber() in ['A5','A6','A7','B5','B6','B7']:
  xy=(p.ToMM(a.GetPosition().x),{'A5':1.5,'A6':-.5,'A7':-1.5,'B5':1.5,'B6':-.5,'B7':.5}[a.GetNumber()])
  track(b,[pos(a),xy],name,width=.2)
  via(b,xy,name)
  temp=p.PAD(a.GetParentFootprint());temp.SetPosition(vec(*xy));temp.SetNet(a.GetNet());temp.SetLayerSet(a.GetLayerSet())
  ls=p.LSET();ls.AddLayer(p.B_Cu);temp.SetLayerSet(ls)
  escaped.append((ref,temp,anchor,name))
 else:escaped.append((ref,a,anchor,name))
anchors=escaped
first_usb={};filtered=[];seen=set()
for ref,a,anchor,name in anchors:
 key=(ref,name,pos(a))
 if key in seen:continue
 seen.add(key)
 if ref=='J1' and name in ['/USB_D+','/USB_D-']:
  if name in first_usb:anchor=first_usb[name]
  else:first_usb[name]=a
 filtered.append((ref,a,anchor,name))
anchors=filtered
for ref,a,anchor,name in anchors:
 print('Connecting',ref,a.GetNumber(),name,flush=True)
 router.connect(a,anchor,name)
 p.SaveBoard(str(r/'routing_checkpoint.kicad_pcb'),b)
p.ZONE_FILLER(b).Fill(b.Zones());p.SaveBoard(str(file),b)
print('Saved; full DRC mandatory')
