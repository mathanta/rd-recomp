import struct,sys
def lz10(d):
    assert d[0]==0x10
    n=int.from_bytes(d[1:4],'little'); o=bytearray(); i=4
    while len(o)<n:
        f=d[i]; i+=1
        for b in range(8):
            if len(o)>=n: break
            if f&(0x80>>b):
                v=d[i]<<8|d[i+1]; i+=2
                for _ in range((v>>12)+3): o.append(o[-((v&0xfff)+1)])
            else: o.append(d[i]); i+=1
    return bytes(o)

