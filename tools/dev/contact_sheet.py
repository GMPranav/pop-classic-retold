# contact sheet of PNGs using only stdlib (zlib) - decode stored/deflate PNGs written by our dumper
import sys, zlib, struct, glob, os
def read_png(fn):
    d = open(fn,'rb').read()
    pos = 8; idat = b''; w=h=0
    while pos < len(d):
        ln, = struct.unpack('>I', d[pos:pos+4]); t = d[pos+4:pos+8]; body = d[pos+8:pos+8+ln]
        if t == b'IHDR': w,h = struct.unpack('>II', body[:8])
        elif t == b'IDAT': idat += body
        pos += 12 + ln
    raw = zlib.decompress(idat)
    rows = []
    stride = w*4+1
    for y in range(h):
        rows.append(raw[y*stride+1:(y+1)*stride])
    return w,h,rows
def write_png(fn, w, h, rows):
    raw = b''.join(b'\x00'+r for r in rows)
    def chunk(t, b): 
        c = struct.pack('>I', len(b)) + t + b
        return c + struct.pack('>I', zlib.crc32(t+b) & 0xffffffff)
    open(fn,'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w,h,8,6,0,0,0)) + chunk(b'IDAT', zlib.compress(raw,6)) + chunk(b'IEND', b''))
files = sys.argv[2:]
out = sys.argv[1]
scale = 4  # downscale factor
cols = 3
thumbs = []
for fn in files:
    w,h,rows = read_png(fn)
    tw, th = w//scale, h//scale
    t = []
    for y in range(th):
        r = rows[y*scale]
        t.append(b''.join(r[x*scale*4:x*scale*4+4] for x in range(tw)))
    thumbs.append((tw,th,t))
tw, th = thumbs[0][0], thumbs[0][1]
rowsN = (len(thumbs)+cols-1)//cols
sheet = []
for ry in range(rowsN):
    for y in range(th):
        line = b''
        for cx in range(cols):
            i = ry*cols+cx
            line += thumbs[i][2][y] if i < len(thumbs) else b'\x00'*(tw*4)
        sheet.append(line)
write_png(out, tw*cols, th*rowsN, sheet)
print(tw*cols, th*rowsN)
