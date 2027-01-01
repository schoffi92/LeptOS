#!/usr/bin/env python3
# tools/badges.py <set> <dir> - draws a game's achievement badges (64x64 PNG: a
# disc, a gold ring, a white symbol) into <dir>. The sets: leptgp (LeptOS GP,
# kept in src/packs/leptgp/badges) and doom (src/packs/doom/badges). Run once;
# the PNGs are kept in the tree.
import zlib, struct, math, sys, os
S=64
def png(path, px):
    raw=b''.join(b'\0'+bytes(px[y*S*4:(y+1)*S*4]) for y in range(S))
    def chunk(t,d): return struct.pack('>I',len(d))+t+d+struct.pack('>I',zlib.crc32(t+d)&0xffffffff)
    open(path,'wb').write(b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',S,S,8,6,0,0,0))+chunk(b'IDAT',zlib.compress(raw,9))+chunk(b'IEND',b''))
def inpoly(x,y,pts):
    c=False; n=len(pts)
    for i in range(n):
        x1,y1=pts[i]; x2,y2=pts[(i+1)%n]
        if (y1>y)!=(y2>y) and x < (x2-x1)*(y-y1)/(y2-y1)+x1: c=not c
    return c
def star(cx,cy,r1,r2,n=5,rot=-math.pi/2):
    return [(cx+(r1 if i%2==0 else r2)*math.cos(rot+i*math.pi/n), cy+(r1 if i%2==0 else r2)*math.sin(rot+i*math.pi/n)) for i in range(2*n)]
def glyph(kind,x,y):
    if kind=='flag':
        if 18<=x<46 and 20<=y<44: return ((int((x-18)//7)+int((y-20)//6))%2==0)
        return False
    if kind=='star': return inpoly(x,y,star(32,33,17,7))
    if kind=='one': return (29<=x<36 and 18<=y<46) or (24<=x<36 and 18<=y<23 and x+y<55) or (24<=x<41 and 41<=y<46)
    if kind=='check': return inpoly(x,y,[(18,32),(23,27),(29,33),(42,20),(47,25),(29,43)])
    if kind=='ghost': return ((x-32)**2+(y-28)**2<=121 or (21<=x<=43 and 28<=y<=42)) and not ((x-28)**2+(y-27)**2<=5 or (x-36)**2+(y-27)**2<=5)
    if kind=='globe': d=(x-32)**2+(y-32)**2; return 150<=d<=225 or (abs(x-32)<=1 and d<=225) or (abs(y-32)<=1 and d<=225)
    if kind=='hundred': return any(abs(math.hypot(x-cx,y-32)-5)<1.6 for cx in (34,46)) or (18<=x<22 and 26<=y<39)
    if kind=='clock': d=math.hypot(x-32,y-32); return abs(d-14)<2 or (abs(x-32)<=1 and 22<=y<=32) or (32<=x<=40 and abs(y-32)<=1)
    if kind=='bolt': return inpoly(x,y,[(35,16),(22,35),(31,35),(27,48),(42,28),(33,28)])
    if kind=='cone': return inpoly(x,y,[(32,17),(43,44),(21,44)]) and not (24<=y<=27 or 34<=y<=37)
    if kind=='drop': return (x-32)**2+(y-37)**2<=81 or inpoly(x,y,[(32,16),(40.5,33),(23.5,33)])
    if kind=='door': return ((21<=x<43 and 16<=y<47) and not (25<=x<39 and 20<=y<47)) or (27<=x<37 and 22<=y<47 and not (x-34)**2+(y-35)**2<=3)
    if kind=='question': d=math.hypot(x-32,y-26); return (abs(d-8)<2.5 and not (y>26 and x<32)) or (30<=x<34 and 33<=y<38) or (x-32)**2+(y-44)**2<=6
    if kind=='crosshair': d=math.hypot(x-32,y-32); return abs(d-11)<2 or ((abs(x-32)<=1 or abs(y-32)<=1) and (d>=5 and d<=17))
    if kind=='key': return abs(math.hypot(x-24,y-32)-6)<2.2 or (30<=x<46 and 30<=y<34) or (38<=x<41 and 34<=y<40) or (43<=x<46 and 34<=y<38)
    if kind=='saw': return (18<=x<34 and 27<=y<37) or (34<=x<46 and 29<=y<35 and not (int(x)%4<2 and y<31)) or (14<=x<20 and 25<=y<39)
    if kind=='skull': return ((x-32)**2+(y-29)**2<=144 or (25<=x<39 and 29<=y<45)) and not ((x-27)**2+(y-29)**2<=10 or (x-37)**2+(y-29)**2<=10 or (31<=x<33 and 35<=y<38) or (y>=41 and int(x)%4==0))
    if kind=='cross': return (29<=x<35 and 16<=y<48) or (21<=x<43 and 23<=y<29)
    return False
def badge(path,rgb,kind):
    px=bytearray(S*S*4)
    for y in range(S):
        for x in range(S):
            d=math.hypot(x+0.5-32,y+0.5-32)
            if d>30.5: continue
            c=(232,184,48) if d>26 else rgb
            if d<=26 and glyph(kind,x+0.5,y+0.5): c=(255,255,255)
            a=255 if d<=29.5 else int(255*(30.5-d))
            i=(y*S+x)*4; px[i:i+4]=bytes((*c,a))
    png(path,px)
SETS={
 'leptgp':[('first_lap',(52,120,200),'one'),('first_race',(40,40,48),'flag'),('clean_race',(46,150,90),'check'),
    ('beat_ghost',(110,150,210),'ghost'),('grand_tour',(150,80,170),'globe'),('centurion',(200,70,60),'hundred'),
    ('endurance',(90,90,110),'clock'),('storm',(60,70,90),'bolt'),('off_track',(220,120,30),'cone')],
 'doom':[('first_blood',(150,20,20),'drop'),('hangar',(90,90,100),'door'),('episode_one',(120,60,30),'star'),
    ('secret_level',(70,50,110),'question'),('all_kills',(170,40,30),'crosshair'),('all_secrets',(170,130,30),'key'),
    ('under_par',(40,110,90),'clock'),('chainsaw',(130,90,40),'saw'),('ultra',(60,20,20),'skull'),
    ('hundred_kills',(110,30,30),'hundred'),('died',(50,50,60),'cross')],
}
if len(sys.argv)!=3 or sys.argv[1] not in SETS: sys.exit('usage: badges.py leptgp|doom <dir>')
os.makedirs(sys.argv[2],exist_ok=True)
for name,rgb,kind in SETS[sys.argv[1]]:
    badge(os.path.join(sys.argv[2],name+'.png'),rgb,kind)
print('ok')
