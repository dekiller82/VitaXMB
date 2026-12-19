import sys
from PIL import Image, ImageDraw, ImageFont, ImageFilter
F='assets/font.otf'; out=sys.argv[1]
W,HB=960,170
ft=ImageFont.truetype(F,24); fo=ImageFont.truetype(F,24)
def band(yes):
    im=Image.new('RGBA',(W,HB),(0,0,0,225))
    d=ImageDraw.Draw(im)
    d.line([(0,0),(W,0)],fill=(255,255,255,140),width=2); d.line([(0,HB-2),(W,HB-2)],fill=(255,255,255,140),width=2)
    txt=Image.new('RGBA',(W,HB),(0,0,0,0)); t=ImageDraw.Draw(txt)
    def ctext(cx,cy,s,f,col): 
        b=t.textbbox((0,0),s,font=f); t.text((cx-(b[2]-b[0])/2-b[0],cy-(b[3]-b[1])/2-b[1]),s,font=f,fill=col)
    ctext(W/2,46,'Quitter le jeu ?',ft,(255,255,255,255))
    xo,xn,y=370,590,112
    sel_x = xo if yes else xn
    # PSP-like selection: soft white box
    gl=Image.new("RGBA",(W,HB),(0,0,0,0)); g=ImageDraw.Draw(gl); g.rounded_rectangle([sel_x-72,y-23,sel_x+72,y+23],radius=16,outline=(190,215,255,200),width=4); gl=gl.filter(ImageFilter.GaussianBlur(4)); im.alpha_composite(gl)
    bx=Image.new("RGBA",(W,HB),(0,0,0,0)); ImageDraw.Draw(bx).rounded_rectangle([sel_x-70,y-21,sel_x+70,y+21],radius=14,outline=(255,255,255,170),width=2,fill=(255,255,255,22)); im.alpha_composite(bx)   # composited: the band stays opaque under the box
    ctext(xo,y,'Oui',fo,(255,255,255,255) if yes else (170,170,170,255))
    ctext(xn,y,'Non',fo,(255,255,255,255) if not yes else (170,170,170,255))
    sh=txt.copy(); sh=Image.merge('RGBA',(*[Image.new('L',(W,HB),0)]*3,sh.split()[3].point(lambda a:a*0.8))).filter(ImageFilter.GaussianBlur(2))
    im.alpha_composite(sh,(1,2)); im.alpha_composite(txt)
    return im
for k,yes in (('no',0),('yes',1)):
    b=band(yes); b.save(f'{out}/home-{k}.png'); open(f'{out}/home-{k}.raw','wb').write(b.tobytes())
print('ok')
