#!/usr/bin/env python3
# Regenerates docs/performance-*.png for the READMEs.
# Numbers come from device logs we have read; update LANG/cards when a new
# log arrives, then run: python3 tools/performance_graphic.py
from PIL import Image, ImageDraw, ImageFont
import math, os

W, H = 1600, 1440
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "docs")
FD = "/usr/share/fonts/truetype/noto/"
def font(name, size): return ImageFont.truetype(FD+name, size)
F_TITLE = font("NotoSansDisplay-ExtraBoldItalic.ttf", 72)
F_SUB   = font("NotoSans-SemiBold.ttf", 30)
F_HDR   = font("NotoSansDisplay-Bold.ttf", 26)
F_NAME  = font("NotoSansDisplay-ExtraBold.ttf", 38)
F_GPU   = font("NotoSans-SemiBold.ttf", 26)
F_SET   = font("NotoSans-Regular.ttf", 27)
F_FPS   = font("NotoSansDisplay-ExtraBoldItalic.ttf", 64)
F_FPSL  = font("NotoSansDisplay-Bold.ttf", 24)
F_STAT  = font("NotoSansDisplay-Bold.ttf", 25)
F_FOOT  = font("NotoSans-Regular.ttf", 25)
F_PRE   = font("NotoSansDisplay-Bold.ttf", 24)
F_PRES  = font("NotoSans-Regular.ttf", 22)

NAVY1=(4,14,32); NAVY2=(10,34,66); CARD=(13,38,72); CARD2=(17,48,88)
CYAN=(0,229,255); CYAN2=(34,211,238); WHITE=(245,250,255); MUT=(168,196,226)
GREEN=(52,255,170); LIME=(163,230,53); YELL=(250,204,21); ORNG=(251,146,60)

LANG = {
 "en": dict(title="PERFORMANCE ON REAL PHONES", sub="PES 2018 Android  ·  match FPS from device logs we have read  ·  10 Dec 2026",
   full="FULL SPEED", dev="THE DEVELOPER'S PHONE — ONE PHONE, THREE SETUPS",
   tester="Tester phone", exhi="Exhibition match · driver and settings not recorded",
   s1="Turnip · internal 2x · scene 100% · MSAA on",
   s3="System driver · scene 50% fixed · long session",
   s4="MaliSX2 · Medium preset · 30 limit + frame generation",
   s5="System driver · scene 63% + dynamic res · crowd off · 30 + frame gen",
   smooth="Smooth", playable="Playable", median="median, real frames",
   presets="QUALITY PRESETS", preset_names=["Potato","Low","Medium","High","Maxed"],
   foot="Settings differ per entry and phones heat up in a long match — read each number with its setup.",
   foot2="Phone not listed? Send a log through the in-game Bug Report menu and it can be added with real numbers."),
 "id": dict(title="PERFORMA DI HP NYATA", sub="PES 2018 Android  ·  FPS pertandingan dari log perangkat yang sudah dibaca  ·  10 Des 2026",
   full="KECEPATAN PENUH", dev="HP PENGEMBANG — SATU HP, TIGA PENGATURAN",
   tester="HP tester", exhi="Pertandingan Exhibition · driver dan pengaturan tidak tercatat",
   s1="Turnip · internal 2x · skala render 100% · MSAA aktif",
   s3="Driver bawaan · skala render 50% tetap · main lama",
   s4="MaliSX2 · preset Sedang · batas 30 + frame generation",
   s5="Driver bawaan · skala 63% + resolusi dinamis · penonton mati · 30 + frame gen",
   smooth="Lancar", playable="Bisa dimainkan", median="median, frame asli",
   presets="PRESET KUALITAS", preset_names=["Rata Tanah","Rendah","Sedang","Tinggi","Rata Kanan"],
   foot="Pengaturan tiap hasil beda dan HP memanas di pertandingan panjang — baca angkanya bareng pengaturannya.",
   foot2="HP-mu belum ada? Kirim log lewat menu Lapor Bug di game, nanti ditambahkan dengan angka nyata."),
 "es": dict(title="RENDIMIENTO EN MÓVILES REALES", sub="PES 2018 Android  ·  FPS de partido de registros de dispositivo leídos  ·  10 dic 2026",
   full="VELOCIDAD PLENA", dev="EL MÓVIL DEL DESARROLLADOR — UN MÓVIL, TRES CONFIGURACIONES",
   tester="Móvil de un tester", exhi="Partido de exhibición · controlador y ajustes no registrados",
   s1="Turnip · interno 2x · escena 100% · MSAA activo",
   s3="Controlador del sistema · escena 50% fija · sesión larga",
   s4="MaliSX2 · preset Medio · límite 30 + generación de fotogramas",
   s5="Sistema · escena 63% + res. dinámica · sin público · 30 + gen. fotogramas",
   smooth="Fluido", playable="Jugable", median="mediana, fotogramas reales",
   presets="PREAJUSTES DE CALIDAD", preset_names=["Mínimo","Bajo","Medio","Alto","Máximo"],
   foot="Los ajustes difieren en cada resultado y los móviles se calientan — lee cada número con su configuración.",
   foot2="¿Tu móvil no aparece? Envía un registro desde el menú de informes del juego y se añadirá con números reales."),
 "pt": dict(title="DESEMPENHO EM CELULARES REAIS", sub="PES 2018 Android  ·  FPS de partida de logs de aparelho lidos  ·  10 dez 2026",
   full="VELOCIDADE TOTAL", dev="O CELULAR DO DESENVOLVEDOR — UM CELULAR, TRÊS CONFIGURAÇÕES",
   tester="Celular de um tester", exhi="Partida de exibição · driver e ajustes não registrados",
   s1="Turnip · interno 2x · cena 100% · MSAA ligado",
   s3="Driver do sistema · cena 50% fixa · sessão longa",
   s4="MaliSX2 · preset Médio · limite 30 + geração de quadros",
   s5="Sistema · cena 63% + res. dinâmica · sem torcida · 30 + geração de quadros",
   smooth="Liso", playable="Jogável", median="mediana, quadros reais",
   presets="PRESETS DE QUALIDADE", preset_names=["Mínimo","Baixo","Médio","Alto","Máximo"],
   foot="Os ajustes diferem em cada resultado e os celulares esquentam — leia cada número com sua configuração.",
   foot2="Seu celular não está aqui? Envie um log pelo menu de relatório do jogo e ele entra com números reais."),
}

def lerp(a,b,t): return tuple(int(a[i]+(b[i]-a[i])*t) for i in range(3))

def bg():
    img = Image.new("RGB",(W,H),NAVY1); d=ImageDraw.Draw(img,"RGBA")
    for y in range(H):
        d.line([(0,y),(W,y)], fill=lerp(NAVY1,NAVY2,y/H))
    # diagonal light bands
    for i,x in enumerate(range(-400,W,260)):
        d.polygon([(x,H),(x+120,H),(x+520,0),(x+400,0)], fill=(0,229,255,10 if i%2 else 6))
    # pitch circle + line, faint, right side
    d.ellipse([W-520,-260,W+260,520], outline=(0,229,255,36), width=3)
    d.ellipse([W-300,-40,W+40,300], outline=(0,229,255,22), width=2)
    d.line([(W-130,0),(W-130,H)], fill=(0,229,255,18), width=2)
    # top cyan slash bar
    d.polygon([(0,0),(W,0),(W,10),(0,26)], fill=CYAN)
    return img,d

def slant(d,x,y,w,h,cut,fill,outline=None,width=1):
    pts=[(x+cut,y),(x+w,y),(x+w-cut,y+h),(x,y+h)]
    d.polygon(pts,fill=fill)
    if outline: d.line(pts+[pts[0]],fill=outline,width=width)
    return pts

def header(d,x,y,text,color=CYAN):
    slant(d,x,y,14,34,8,color)
    d.text((x+28,y+2),text,font=F_HDR,fill=color)

def card(d,x,y,w,h,name,gpu,setup,fps,fps_hi,color,status,note=None):
    slant(d,x,y,w,h,22,CARD+(255,),(0,229,255,70),2)
    slant(d,x,y,10,h,22,color)  # left accent (approx, clipped look ok)
    d.polygon([(x,y),(x+10,y),(x+10-0,y+h),(x,y+h)],fill=color)
    d.text((x+38,y+16),name,font=F_NAME,fill=WHITE)
    nw=d.textlength(name,font=F_NAME)
    d.text((x+48+nw,y+26),"·  "+gpu,font=F_GPU,fill=CYAN2)
    d.text((x+38,y+62),setup,font=F_SET,fill=MUT)
    # fps bar under setup
    bx,by,bw=x+38,y+h-24,w-430
    slant(d,bx,by,bw,12,6,(255,255,255,28))
    frac=min(fps_hi,61)/61
    slant(d,bx,by,max(40,bw*frac),12,6,color)
    for t in (30,60):
        tx=bx+bw*t/61
        d.line([(tx,by-4),(tx,by+16)],fill=(255,255,255,90),width=2)
    # fps number right
    fw=d.textlength(fps,font=F_FPS)
    d.text((x+w-48-fw,y+8),fps,font=F_FPS,fill=color)
    d.text((x+w-48-d.textlength("FPS",font=F_FPSL),y+76),"FPS",font=F_FPSL,fill=MUT)
    # status pill left of fps
    sw=d.textlength(status,font=F_STAT)+36
    sx=x+w-150-fw-sw
    slant(d,sx,y+22,sw,42,12,(0,0,0,90),color,2)
    d.text((sx+18,y+29),status,font=F_STAT,fill=color)
    if note:
        d.text((sx+sw-d.textlength(note,font=F_PRES),y+70),note,font=F_PRES,fill=MUT)

def make(code,L):
    img,d=bg()
    d.text((64,44),L["title"],font=F_TITLE,fill=WHITE)
    tw=d.textlength(L["title"],font=F_TITLE)
    slant(d,64,132,min(tw,900),8,4,CYAN)
    d.text((64,156),L["sub"],font=F_SUB,fill=MUT)
    x,w=64,W-128
    y=216
    header(d,x,y,L["full"],GREEN); y+=52
    card(d,x,y,w,128,L["tester"],"Adreno 830",L["s1"],"60–61",61,GREEN,L["smooth"]); y+=146
    card(d,x,y,w,128,"Xiaomi 14T Pro","Mali-G720",L["exhi"],"60",60,GREEN,L["smooth"]); y+=166
    header(d,x,y,L["dev"],YELL); y+=52
    card(d,x,y,w,128,"Xiaomi 22101316G","Mali-G68 MC4",L["s3"],"53–61",61,LIME,L["smooth"]); y+=146
    card(d,x,y,w,128,"Xiaomi 22101316G","Mali-G68 MC4",L["s4"],"25–30",30,YELL,L["playable"]); y+=146
    card(d,x,y,w,128,"Xiaomi 22101316G","Mali-G68 MC4",L["s5"],"27",27,ORNG,L["playable"],L["median"]); y+=160
    # presets strip
    header(d,x,y,L["presets"],CYAN); y+=50
    scales=["50%","60%","75%","85%","100%"]
    pw=(w-4*16)/5
    for i,(nm,sc) in enumerate(zip(L["preset_names"],scales)):
        px=x+i*(pw+16)
        slant(d,px,y,pw,74,14,CARD2+(255,),(0,229,255,60),1)
        # load bars
        for b in range(5):
            c=CYAN if b<=i else (255,255,255,40)
            slant(d,px+18+b*22,y+44,16,12,4,c)
        d.text((px+18,y+8),nm,font=F_PRE,fill=WHITE)
        d.text((px+pw-18-d.textlength(sc,font=F_PRE),y+8),sc,font=F_PRE,fill=CYAN2)
    y+=96
    d.text((x,y),L["foot"],font=F_FOOT,fill=MUT); y+=38
    d.text((x,y),L["foot2"],font=F_FOOT,fill=MUT)
    path=os.path.join(OUT,f"performance-{code}.png")
    img.save(path,optimize=True)
    print(path,img.size,os.path.getsize(path))

for code,L in LANG.items(): make(code,L)
