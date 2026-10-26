import serial, time, sys
ser = serial.Serial('COM3', 115200, timeout=0.3)
ser.setDTR(False); ser.setRTS(True); time.sleep(0.12); ser.setRTS(False); time.sleep(0.05)
ser.reset_input_buffer()
buf=b''; t0=time.time()
while time.time()-t0 < 45:
    c=ser.read(4096)
    if c:
        buf+=c
        sys.stdout.write(c.decode('utf-8','replace')); sys.stdout.flush()
        if b'ready: heap' in buf or b'blufi hold' in buf and b'mem ui init' in buf:
            if b'ready: heap' in buf:
                break
            if time.time()-t0 > 25 and b'mem ui init' in buf:
                break
print('\n==== KEY LINES ====')
text=buf.decode('utf-8','replace')
for line in text.splitlines():
    if any(k in line for k in ['blufi hold','Compile time','ELF','classic BT','bitmap-only','mem ui init','ready: heap','PWR','power','hold acquire','hold fail','epd_clear','task_wdt']):
        print(line)
ser.close()
