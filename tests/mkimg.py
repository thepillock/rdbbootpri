import struct, sys
BS = int(sys.argv[2]) if len(sys.argv) > 2 else 512
img = bytearray(BS * 64)
def csum(b, n):
    s = sum(struct.unpack('>%dl' % n, bytes(b[:n*4]))) 
    return (-(s - struct.unpack('>l', bytes(b[8:12]))[0])) & 0xffffffff
def put(blk, longs):
    b = bytearray(BS); 
    for i, v in longs.items(): struct.pack_into('>L', b, i*4, v & 0xffffffff)
    n = longs[1]; struct.pack_into('>L', b, 8, 0)
    s = sum(struct.unpack('>%dL' % n, bytes(b[:n*4]))) & 0xffffffff
    struct.pack_into('>L', b, 8, (-s) & 0xffffffff)
    img[blk*BS:(blk+1)*BS] = b
    return b
# RDSK at block 1, part list at 3
put(1, {0:0x5244534B, 1:64, 3:7, 4:BS, 5:0x17, 6:0xffffffff, 7:3})
def part(blk, nxt, name, flags, pri, lo, hi, dostype):
    longs = {0:0x50415254, 1:64, 3:7, 4:nxt, 5:flags}
    nb = bytes([len(name)]) + name.encode()
    nb = nb.ljust(32, b'\0')
    for i in range(8): longs[9+i] = struct.unpack('>L', nb[i*4:i*4+4])[0]
    env = [16, 128, 0, 16, 1, 63, 2, 0, 0, lo, hi, 30, 0, 0x1fe00, 0x7ffffffe, pri, dostype]
    for i, v in enumerate(env): longs[32+i] = v
    put(blk, longs)
part(3, 4, "DH0", 1, 0, 2, 999, 0x444f5303)
part(4, 5, "DH1", 1, -1, 1000, 1999, 0x444f5307)
part(5, 0xffffffff, "WORK", 0, 0, 2000, 9999, 0x50465303)
open(sys.argv[1], 'wb').write(img)
# Write each partition's first block (as FORMAT would) into a sparse image:
# DH0 formatted DOS\1 (matches RDB), DH1 formatted DOS\3 but RDB says DOS\7
# start = lowcyl * heads(16) * blockspertrack(63) blocks of 512 bytes
with open(sys.argv[1], 'r+b') as f:
    for lo, t in ((2, b'DOS\x01'), (1000, b'DOS\x03')):   # WORK left unformatted
        f.seek(lo * 16 * 63 * 512); f.write(t + bytes(508))
