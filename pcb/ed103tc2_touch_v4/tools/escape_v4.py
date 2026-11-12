import pcbnew as p
from pathlib import Path
from build_design import track,via,vec,pos,pad
from route_design import Router
r=Path(__file__).resolve().parents[1];file=r/'mainboard/ed103tc2-main-v1.kicad_pcb';b=p.LoadBoard(str(file))
track(b,[(74.75,-3.955),(74.75,-1.5)],'/USB_D-',width=.2)
track(b,[(75.75,-3.955),(75.75,.5)],'/USB_D-',width=.2)
f=b.FindFootprintByReference('SW2');a=pad(f,1);via(b,pos(a),'/IO0')
temp=p.PAD(f);temp.SetNet(a.GetNet());temp.SetPosition(a.GetPosition());ls=p.LSET();ls.AddLayer(p.B_Cu);temp.SetLayerSet(ls)
target=pad(b.FindFootprintByReference('U1'),1) if False else None
# Existing endpoint belonging to the other IO0 island from DRC.
temp2=p.PAD(f);temp2.SetNet(a.GetNet());temp2.SetPosition(vec(64.2,28.4));ls2=p.LSET();ls2.AddLayer(p.B_Cu);temp2.SetLayerSet(ls2)
router=Router(b,(25,-10.5,125,64.5));router.width=.2
try:router.connect(temp,temp2,'/IO0')
finally:
 p.ZONE_FILLER(b).Fill(b.Zones());p.SaveBoard(str(file),b)
