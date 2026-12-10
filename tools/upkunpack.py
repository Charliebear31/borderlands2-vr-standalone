# Unpacks a fully compressed UE3 package (Borderlands 2: LZO1X chunks, the file next to it
# named <pkg>.uncompressed_size holds the size) into a plain .upk, for looking inside.
# usage: upkunpack.py <in.upk> <out.upk>
import struct, sys

def lzo1x(src, out_len):
    dst = bytearray()
    ip = 0
    def lit(n):
        nonlocal ip
        dst.extend(src[ip:ip + n]); ip += n
    def copy(dist, n):
        p = len(dst) - dist
        if p < 0: raise ValueError('lzo: bad distance')
        for i in range(n): dst.append(dst[p + i])
    def length(base, mask_bits):
        nonlocal ip
        if t_ := (t & mask_bits): return t_ + base
        n = 0
        while src[ip] == 0: n += 255; ip += 1
        n += mask_bits + src[ip]; ip += 1
        return n + base
    t = src[ip]
    state = 0
    if t > 17:
        ip += 1; lit(t - 17); state = 4 if t - 17 >= 4 else t - 17
    while True:
        t = src[ip]; ip += 1
        if t < 16:
            if state == 0:
                n = length(3, 15); lit(n); state = 4; continue
            if state < 4:   # M1 short match after 1-3 literals
                dist = 1 + (t >> 2) + (src[ip] << 2); ip += 1
                copy(dist, 2); n = t & 3
            else:           # M1 after 4+ literals
                dist = 1 + 0x800 + (t >> 2) + (src[ip] << 2); ip += 1
                copy(dist, 3); n = t & 3
        elif t >= 64:       # M2
            dist = 1 + ((t >> 2) & 7) + (src[ip] << 3); ip += 1
            copy(dist, (t >> 5) - 1 + 2); n = t & 3
        elif t >= 32:       # M3
            n_ = length(2, 31)
            d = src[ip] | (src[ip + 1] << 8); ip += 2
            copy(1 + (d >> 2), n_); n = d & 3
        else:               # M4 (16..31)
            n_ = length(2, 7)
            d = src[ip] | (src[ip + 1] << 8); ip += 2
            dist = ((t & 8) << 11) + (d >> 2)
            if dist == 0: break
            copy(dist + 0x4000, n_); n = d & 3
        state = n
        if n: lit(n)
    if len(dst) != out_len: raise ValueError('lzo: got %d bytes, want %d' % (len(dst), out_len))
    return bytes(dst)

def unpack(data):
    tag, chunk = struct.unpack_from('<II', data, 0)
    assert tag == 0x9E2A83C1, 'not a compressed package'
    csize, usize = struct.unpack_from('<II', data, 8)
    n = (usize + chunk - 1) // chunk
    # one block: tag, block size, summary (compressed, uncompressed), sub-block table, LZO data
    chunks = [struct.unpack_from('<II', data, 16 + 8 * i) for i in range(n)]
    p = 16 + 8 * n
    out = bytearray()
    for c, u in chunks:
        out += lzo1x(data[p:p + c], u); p += c
    return bytes(out)

if __name__ == '__main__':
    raw = open(sys.argv[1], 'rb').read()
    out = unpack(raw)
    open(sys.argv[2], 'wb').write(out)
    print('%s: %d bytes' % (sys.argv[2], len(out)))
