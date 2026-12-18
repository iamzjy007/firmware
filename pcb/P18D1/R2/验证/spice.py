"""KiCad 9 ngspice DLL. Behavioral slope envelopes only. Does not model the internal current limiter."""
from pathlib import Path
import ctypes as C,os,numpy as np,csv
root=Path(__file__).resolve().parents[1];save=root/'test'
K=Path(os.environ.get('KICAD9_BIN','C:/Program Files/KiCad/9.0/bin'))
os.add_dll_directory(str(K))
os.environ['SPICE_LIB_DIR']=str(K)
C.windll.kernel32.SetErrorMode(3)
lib=C.CDLL(str(K/'ngspice.dll'))
class Vec(C.Structure):
 _fields_=[('name',C.c_char_p),('type',C.c_int),('flags',C.c_short),('data',C.POINTER(C.c_double)),('imag',C.c_void_p),('n',C.c_int)]
lib.ngGet_Vec_Info.argtypes=[C.c_char_p];lib.ngGet_Vec_Info.restype=C.POINTER(Vec)
logs=[]
@C.CFUNCTYPE(C.c_int,C.c_char_p,C.c_int,C.c_void_p)
def printer(s,i,ptr):
 if b'error' in s.lower() or b'abort' in s.lower() or b'warning' in s.lower():logs.append(s.decode('utf8','replace'))
 return 0
@C.CFUNCTYPE(C.c_int,C.c_int,C.c_bool,C.c_bool,C.c_int,C.c_void_p)
def end(*args):return 0
lib.ngSpice_Init(printer,None,end,None,None,None,None)
def cmd(s):return lib.ngSpice_Command(s.encode())
def get(n):
 v=lib.ngGet_Vec_Info(n.encode());assert bool(v),(n,logs[-6:])
 return np.ctypeslib.as_array(v.contents.data,shape=(v.contents.n,)).copy()
def run(cir,vs):
 logs.clear()
 cmd('destroy all')
 cmd('set nomoremode')
 a=cir.strip().splitlines()
 ret=lib.ngSpice_Circ((C.c_char_p*(len(a)+1))(*[s.encode('ascii')for s in a],None))
 assert ret==0,logs[-6:]
 cmd('run')
 q=[get(i)for i in vs]
 assert not any('error' in l.lower() or 'abort' in l.lower()for l in logs),logs[-5:]
 return q
def emit(n,rows):
 with (save/n).open('w',newline='',encoding='utf-8-sig')as f:csv.writer(f).writerows(rows)
