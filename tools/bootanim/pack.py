# ADN boot animation pack: header + offset table + raw-deflate frames (480x272 shown, pitch 512, RGBA)
import zlib,glob,sys,struct
from PIL import Image
src,out=sys.argv[1],sys.argv[2]
fs=sorted(glob.glob(src+'/f*.png'));W,H,P,FPS=480,272,512,30
blobs=[]
for f in fs:
    im=Image.open(f).convert('RGBA').resize((W,H),Image.BILINEAR)
    can=Image.new('RGBA',(P,H),(0,0,0,255));can.paste(im,(0,0))
    c=zlib.compressobj(9,zlib.DEFLATED,-15);blobs.append(c.compress(can.tobytes())+c.flush())
hdr=struct.pack('<4sHHHHI',b'ADN1',W,H,P,FPS,len(blobs))
off=len(hdr)+8*len(blobs);tab=b''
for b in blobs: tab+=struct.pack('<II',off,len(b));off+=len(b)
open(out,'wb').write(hdr+tab+b''.join(blobs))
print(len(blobs),'images',round(off/1e6,2),'Mo')
