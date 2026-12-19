from PIL import Image
a=Image.open('ho/ho10_w1.png').convert('RGB'); b=Image.open('bg-new.png').convert('RGB')
a.paste(b.crop((0,0,960,46)),(0,0))
a.save('logo/bgonly.png')
