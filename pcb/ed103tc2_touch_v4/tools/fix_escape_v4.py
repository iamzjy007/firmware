import pcbnew as p,sexpdata as sx,math
from pathlib import Path
from build_design import vec,pos,track,via,tag,child,dump,pad
from route_design import Router
r=Path(__file__).resolve().parents[1];file=r/'mainboard/ed103tc2-main-v1.kicad_pcb'
tree=sx.loads(file.read_text(encoding='utf8'))
tree=[t for t in tree if not (tag(t)=='via' and child(t,'at')[1:3]==[51.3,16.0])]
dump(tree,file);b=p.LoadBoard(str(file))
for v in list(b.GetTracks()):
 if isinstance(v,p.PCB_VIA) and v.GetNetname()=='/USB_D+' and math.dist(pos(v),(75.25,-.5))<.01:
  before=v.GetPosition();after=vec(75.1,-.5);v.SetPosition(after)
  for t in b.GetTracks():
   if isinstance(t,p.PCB_VIA) or t.GetNetCode()!=v.GetNetCode():continue
   if t.GetStart()==before:t.SetStart(after)
   if t.GetEnd()==before:t.SetEnd(after)
for xy in [(74.75,-1.5),(75.75,.5)]:
 if not any(isinstance(t,p.PCB_VIA) and math.dist(pos(t),xy)<.01 for t in b.GetTracks()):via(b,xy,'/USB_D-')
router=Router(b,(25,-10.5,125,64.5));router.width=.2
a=pad(b.FindFootprintByReference('SW2'),1);x,y=pos(a)
blocked=router.masks(a.GetNetCode(),.46);small=router.masks(a.GetNetCode(),.26);found=None
for distance in [1,1.5,2,2.5,3]:
 for deg in [90,-90,0,180,45,-45,135,-135]:
  xx=x+distance*math.cos(math.radians(deg));yy=y+distance*math.sin(math.radians(deg));gx,gy=router.xy((xx,yy))
  if any(blocked[:,gy,gx]):continue
  pts=[router.xy((x+(xx-x)*k/30,y+(yy-y)*k/30)) for k in range(31)]
  if any(small[0,py,px] for px,py in pts):continue
  found=(xx,yy);break
 if found:break
if not found:found=(x,y)
track(b,[(x,y),found],'/IO0',width=.2);via(b,found,'/IO0')
# The back trace already runs to the former pad via; bridge to it on B.Cu.
temp=p.PAD(a.GetParentFootprint());temp.SetPosition(vec(*found));temp.SetNet(a.GetNet());ls=p.LSET();ls.AddLayer(p.B_Cu);temp.SetLayerSet(ls)
temp2=pad(b.FindFootprintByReference('Q4'),3)
router.connect(temp,temp2,'/IO0')
p.ZONE_FILLER(b).Fill(b.Zones());p.SaveBoard(str(file),b)
