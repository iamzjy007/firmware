"""Correct V2's FP shape coordinates: pcbnew shape setters use board space."""
import math
from pathlib import Path
import pcbnew as pcb
from build_design import ROOT,vec

def correct(board,directory):
    f=board.FindFootprintByReference('U6');origin=f.GetPosition();ox=pcb.ToMM(origin.x);oy=pcb.ToMM(origin.y);a=math.radians(f.GetOrientationDegrees());count=0
    def transform(v):
        x,y=pcb.ToMM(v.x),pcb.ToMM(v.y)
        return vec(ox+x*math.cos(a)+y*math.sin(a),oy-x*math.sin(a)+y*math.cos(a))
    for g in f.GraphicalItems():
        if isinstance(g,pcb.PCB_SHAPE) and abs(pcb.ToMM(g.GetStart().x))<20:
            start,end=transform(g.GetStart()),transform(g.GetEnd());g.SetStart(start);g.SetEnd(end);count+=1
    pcb.FootprintSave(str(directory/'ED103.pretty'),f)
    return count

if __name__=='__main__':
    d=ROOT/'mainboard';p=d/'ed103tc2-main-v1.kicad_pcb';b=pcb.LoadBoard(str(p));print('Corrected U6 outline segments:',correct(b,d));pcb.SaveBoard(str(p),b)
