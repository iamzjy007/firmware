"""Build a fit-only STEP from the archived P18D assembly and P18D1 S STEP."""
from pathlib import Path
import csv
import sys
from zipfile import ZipFile
from tempfile import TemporaryDirectory
from OCP.STEPControl import STEPControl_Reader, STEPControl_Writer, STEPControl_AsIs
from OCP.IFSelect import IFSelect_RetDone
from OCP.Bnd import Bnd_Box
from OCP.BRep import BRep_Builder
from OCP.BRepBndLib import BRepBndLib
from OCP.BRepExtrema import BRepExtrema_DistShapeShape
from OCP.TopAbs import TopAbs_SOLID
from OCP.TopExp import TopExp_Explorer
from OCP.TopoDS import TopoDS_Compound
from OCP.TopLoc import TopLoc_Location
from OCP.gp import gp_Trsf, gp_Vec

base=Path(__file__).resolve().parents[2]/'pcb'/'P18D'
def require(ok, reason):
    if not ok:
        raise ValueError(reason)

def bounds(shape):
    b=Bnd_Box()
    BRepBndLib.AddOptimal_s(shape,b,False,False)
    return [round(v,5) for v in b.Get()]

def solids(shape):
    e=TopExp_Explorer(shape,TopAbs_SOLID)
    while e.More():
        yield e.Current()
        e.Next()

def step(path):
    r=STEPControl_Reader()
    require(r.ReadFile(str(path))==IFSelect_RetDone,path)
    return r

def root(r,i):
    require(r.TransferRoot(i),i)
    return r.Shape(r.NbShapes())

def group(shapes):
    b=BRep_Builder()
    c=TopoDS_Compound()
    b.MakeCompound(c)
    for s in shapes:
        b.Add(c,s)
    return c

def rebuild(out,tmp):
    with ZipFile(next(base.glob('P18D_伴音*.zip'))) as p, ZipFile(next(base.glob('P18D1_*.zip'))) as q:
        for archive, name, target in [(p,'fit/P18D_S_assembly.step','assy'),
                                     (p,'fit/reference/P18D_S.step','old'),
                                     (q,'00_看图/P18D1_S.step','d1')]:
            (tmp/target).write_bytes(archive.read(name))
        for name in p.namelist():
            if name.startswith(('fit/common/','fit/standard/')) and name.endswith(('.step','.stl')):
                (out/Path(name).name).write_bytes(p.read(name))
        (out/'P18D1_S_reference.step').write_bytes(q.read('00_看图/P18D1_S.step'))
    r=step(tmp/'assy')
    require(r.NbRootsForTransfer()==21,'assembly root count')
    roots=[root(r,i) for i in range(1,22)]
    require(bounds(roots[9])==[51,-93.6,-8,179,-2.5,-6.4],'1.60 mm nominal PCB')
    trans=gp_Trsf()
    trans.SetTranslation(gp_Vec(51,-93.6,-8))
    loc=TopLoc_Location(trans)
    def components(n):
        shapes=list(solids(root(step(tmp/n),1)))
        require(len(shapes)==788 and bounds(shapes[-1])==[0,0,0,128,91.1,1.5162],n)
        return [s.Moved(loc) for s in shapes[:-1]]
    before,after=components('old'),components('d1')
    ref=list(solids(roots[10]))
    require(len(ref)==len(before) and all(bounds(a)==bounds(b) for a,b in zip(ref,before)), 'old placement transform')
    delta={i for i,(a,b) in enumerate(zip(before,after)) if bounds(a)!=bounds(b)}
    changed={207:'R730',286:'R731',547:'R586',648:'R754',772:'R755'}
    require(delta==set(changed),delta)
    roots[10]=group(after)
    print('D1 placed',len(after),changed,flush=True)
    with (out/'nominal.csv').open('w',encoding='utf-8-sig',newline='') as f:
        w=csv.writer(f)
        w.writerow(['位号','外形中心X','外形中心Y','外形中心Z','后壳距离mm','M04距离mm','最近线束中心线mm'])
        wires=group(roots[11:])
        for i,name in changed.items():
            a=after[i]
            bounds_a=bounds(a)
            vals=[]
            for b in (roots[0],roots[4],wires):
                job=BRepExtrema_DistShapeShape(a,b)
                require(job.IsDone(),'distance')
                vals.append(round(job.Value(),4))
            w.writerow([name,*[round((bounds_a[j]+bounds_a[j+3])/2,4) for j in range(3)],*vals])
            print(name,vals,flush=True)
    # Preserve all 21 root positions and original nominal PCB; no STEP export to a fabricator.
    writer=STEPControl_Writer()
    for shape in roots:
        require(writer.Transfer(shape,STEPControl_AsIs)==IFSelect_RetDone,'export')
    path=out/'P18D1_S_fit_only.step'
    require(writer.Write(str(path))==IFSelect_RetDone,'write')
    rr=step(path)
    require(rr.NbRootsForTransfer()==21,'reimport')
    recount=0
    for i,original in enumerate(roots,1):
        shape=root(rr,i)
        require(all(abs(x-y)<0.001 for x,y in zip(bounds(shape),bounds(original))),i)
        if i==11:
            boxes=list(map(bounds,solids(shape)))
            require(len(boxes)==787 and all(boxes[j]==bounds(after[j]) for j in changed),'updated solids')
            recount=len(boxes)
    print('STEP REIMPORT OK',recount,flush=True)

if __name__=='__main__':
    out=Path(sys.argv[1]).resolve()
    out.mkdir(parents=True,exist_ok=True)
    with TemporaryDirectory(dir=out) as tmp:
        rebuild(out,Path(tmp))
