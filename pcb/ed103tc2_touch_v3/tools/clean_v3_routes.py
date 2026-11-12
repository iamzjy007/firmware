"""Remove disconnected remnants only on the two explicitly rerouted signals.

Never suppress a DRC category; require zero remaining violations/unconnected items.
"""
import json,subprocess
import pcbnew as pcb
from build_design import ROOT,CLI

def main():
    directory=ROOT/'mainboard';path=directory/'ed103tc2-main-v1.kicad_pcb';report=directory/'drc-work.json'
    for attempt in range(8):
        subprocess.run([str(CLI),'pcb','drc','--format','json','-o',str(report),str(path)],check=True,capture_output=True)
        data=json.loads(report.read_text(encoding='utf-8'))
        if not data['violations'] and not data['unconnected_items']:
            print('V3 route cleanup: zero DRC and zero unconnected items.');return
        board=pcb.LoadBoard(str(path));tracks={str(t.m_Uuid.AsString()):t for t in board.GetTracks()};remove=[]
        for violation in data['violations']:
            if violation['type'] not in ['via_dangling','track_dangling']:continue
            for item in violation['items']:
                t=tracks.get(item.get('uuid'))
                if t is not None and t.GetNetname() in ['/UART_3.3V','/GPIO_1']:remove.append(t)
        if not remove:raise RuntimeError('Nontrivial DRC issue remains; inspect drc-work.json')
        for t in remove:board.Remove(t)
        pcb.SaveBoard(str(path),board)
    raise RuntimeError('Cleanup did not converge')

if __name__=='__main__':main()
