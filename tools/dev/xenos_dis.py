import struct, sys, glob, os
CF = ['nop','exec','exece','cexec','cexece','pexec','pexece','loop','endloop','call','ret','jmp','alloc','cexec_x','cexece_x','pexec_x']
VEC = ['add','mul','max','min','seq','sgt','sge','sne','frc','trunc','floor','mad','cndeq','cndge','cndgt','dp4','dp3','dp2add','cube','max4','setpeq_push','setpne_push','setpgt_push','setpge_push','killeq','killgt','killge','killne','dst','maxa']
SC = {0:'adds',1:'adds_prev',2:'muls',3:'muls_prev',4:'muls_prev2',5:'maxs',6:'mins',7:'seqs',8:'sgts',9:'sges',10:'snes',11:'frcs',12:'truncs',13:'floors',14:'exp',15:'logc',16:'log',17:'rcpc',18:'rcpf',19:'rcp',20:'rsqc',21:'rsqf',22:'rsq',23:'maxas',24:'maxasf',25:'subs',26:'subs_prev',27:'setp_eq',28:'setp_ne',29:'setp_gt',30:'setp_ge',31:'setp_inv',32:'setp_pop',33:'setp_clr',34:'setp_rstr',35:'kills_eq',36:'kills_gt',37:'kills_ge',38:'kills_ne',39:'kills_one',40:'sqrt',42:'mulsc0',43:'mulsc1',44:'addsc0',45:'addsc1',46:'subsc0',47:'subsc1',48:'sin',49:'cos',50:'retain_prev'}
def bits(v, lo, n): return (v >> lo) & ((1 << n) - 1)
def load(fn):
    b = open(fn, 'rb').read()
    return list(struct.unpack('>%dI' % (len(b)//4), b))
def unpack_cf(d):
    a = (d[0], d[1] & 0xFFFF)
    b = ((d[1] >> 16) | (d[2] << 16)) & 0xFFFFFFFF, d[2] >> 16
    return [a, b]
def dis(fn):
    d = load(fn)
    print('=====', os.path.basename(fn), len(d), 'dwords')
    # find CF count
    maxcf = len(d)
    cfs = []
    i = 0
    while i + 2 < maxcf + 0 and i < len(d):
        for (w0, w1) in unpack_cf(d[i:i+3]):
            op = bits(w1, 12, 4)
            cfs.append((op, w0, w1))
            if op in (1,2,3,4,5,6):
                addr = bits(w0, 0, 12)
                maxcf = min(maxcf, addr*3)
        i += 3
        if i >= maxcf: break
    for idx, (op, w0, w1) in enumerate(cfs):
        if op == 0: continue
        line = '%02d: %s' % (idx, CF[op])
        if op in (1,2,3,4,5,6):
            addr = bits(w0,0,12); cnt = bits(w0,12,3); seq = bits(w0,16,12)
            line += ' addr=%d count=%d seq=%s' % (addr, cnt, bin(seq))
            if op in (3,4): line += ' bool=%d cond=%d' % (bits(w1,2,8), bits(w1,10,1))
            if op in (5,6): line += ' pcond=%d' % bits(w1,10,1)
            print(line)
            for k in range(cnt):
                ins = d[(addr+k)*3:(addr+k)*3+3]
                isf = bits(seq, 2*k, 1)
                if isf:
                    fop = bits(ins[0],0,5)
                    if fop == 0:
                        print('    vfetch dst=r%d src=r%d const=%d sel=%d fmt=%d stride=%d off=%d dstswiz=%03x signed=%d norm=%d' % (bits(ins[0],12,6), bits(ins[0],5,6), bits(ins[0],20,5), bits(ins[0],25,2), bits(ins[1],16,6), bits(ins[2],0,8), bits(ins[2],8,23), bits(ins[1],0,12), bits(ins[1],12,1), 1-bits(ins[1],13,1)))
                    else:
                        print('    tfetch op=%d dst=r%d src=r%d const=%d dim=%d dstswiz=%03x srcswiz=%d' % (fop, bits(ins[0],12,6), bits(ins[0],5,6), bits(ins[0],20,5), bits(ins[2],15,2) if False else bits(ins[2],20,2), bits(ins[1],0,12), bits(ins[0],26,6)))
                else:
                    vop = bits(ins[2],24,5); sop = bits(ins[0],26,6)
                    exp = bits(ins[0],15,1)
                    print('    alu v=%s(wm=%x d=%d) s=%s(wm=%x d=%d) export=%d pred=%d src=%02x/%02x/%02x sel=%d%d%d' % (VEC[vop] if vop<len(VEC) else vop, bits(ins[0],16,4), bits(ins[0],0,6), SC.get(sop,sop), bits(ins[0],20,4), bits(ins[0],8,6), exp, bits(ins[1],28,1), bits(ins[2],16,8), bits(ins[2],8,8), bits(ins[2],0,8), bits(ins[2],31,1), bits(ins[2],30,1), bits(ins[2],29,1)))
        else:
            print(line, hex(w0), hex(w1))
if __name__ == '__main__':
    for fn in sorted(glob.glob(sys.argv[1] + '/*.bin')): dis(fn)
