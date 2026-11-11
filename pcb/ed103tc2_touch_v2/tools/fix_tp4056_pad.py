"""Apply the TP4056 exposed-pad correction to the existing routed mainboard.

Run with KiCad's Python. This preserves the other existing board placements and
tracks; the copper zones are refilled after the pad changes net.
"""
from pathlib import Path
import subprocess

import pcbnew as pcb
import sexpdata as sx

from build_design import ROOT, CLI, IO, S, Schematic, child, dump, ground_tp4056_pad, tag, vec


def main():
    directory = ROOT / "mainboard"
    sch_path = directory / "ed103tc2-main-v1.kicad_sch"
    board_path = directory / "ed103tc2-main-v1.kicad_pcb"
    sch = Schematic("ed103tc2-main-v1", sch_path, sx.loads(sch_path.read_text(encoding="utf-8")))
    board = pcb.LoadBoard(str(board_path))
    ground_tp4056_pad(board, sch)
    sch.save()
    pcb.ZONE_FILLER(board).Fill(board.Zones())
    pcb.SaveBoard(str(board_path), board)

    u11 = next(f for f in board.GetFootprints() if f.GetReference() == "U11")
    clone = u11.Duplicate()
    clone.SetPosition(vec(0, 0))
    clone.SetOrientationDegrees(0)
    IO.FootprintSave(str(directory / "ED103.pretty"), clone)

    lib_path = directory / "tp4056.kicad_sym"
    lib = sx.loads(lib_path.read_text(encoding="utf-8"))
    definition = next(x for x in lib if tag(x) == "symbol" and x[1] == "TP4056")
    pin_group = next(x for x in definition if tag(x) == "symbol" and x[1] == "TP4056_1_1")
    thermal = next(x for x in pin_group if tag(x) == "pin" and child(x, "number")[1] == "9")
    thermal[1] = S("passive")
    dump(lib, lib_path)

    subprocess.run([str(CLI), "sch", "export", "netlist", "--format", "kicadxml",
                    "-o", str(directory / "netlist.xml"), str(sch_path)], check=True)
    print("TP4056 pad 9 grounded; schematic, PCB, footprint, library and netlist updated")


if __name__ == "__main__":
    main()
