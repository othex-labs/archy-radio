"""Save everything an app logs over USB serial to a file: py -P listen-save.py COMx out.txt seconds"""
import sys, time, serial
s = serial.Serial(); s.port = sys.argv[1]; s.baudrate = 115200; s.timeout = 0.2
s.dtr = False; s.rts = False
end = time.time() + float(sys.argv[3]); f = open(sys.argv[2], "ab"); shots = 0
while time.time() < end:
    try:
        if not s.is_open: s.open()
        d = s.read(4096)
    except serial.SerialException:
        try: s.close()
        except Exception: pass
        time.sleep(0.5); continue
    if d:
        f.write(d); f.flush()
        n = d.count(b"SHOT END")
        if n: shots += n; print("shot", shots, flush=True)
