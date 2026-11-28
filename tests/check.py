import struct, sys
BS = int(sys.argv[2]) if len(sys.argv) > 2 else 512
img = open(sys.argv[1],'rb').read()
for blk in (1,3,4,5):
    b = img[blk*BS:(blk+1)*BS]
    n = struct.unpack('>L', b[4:8])[0]
    s = sum(struct.unpack('>%dL' % n, b[:n*4])) & 0xffffffff
    extra = ''
    if blk >= 3: extra = ' name=%s pri=%d' % (b[37:37+b[36]].decode(), struct.unpack('>l', b[47*4:48*4])[0])
    print('blk', blk, 'sum_ok' if s == 0 else 'SUM BAD', extra)
