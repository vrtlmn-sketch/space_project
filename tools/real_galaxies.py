#!/usr/bin/env python3
"""Real galaxies at their real places -> templates/universes/real_galaxies.json

    python3 -I tools/real_galaxies.py <dir with NGC.csv and addendum.csv> [count]

Source: OpenNGC (github.com/mattiaverga/OpenNGC, CC-BY-SA-4.0): sky position,
apparent size, axis ratio, position angle, magnitude, Hubble type, redshift.
Distances: measured ones for the galaxies near us (KNOWN, where a redshift says
nothing), the cluster's own for Virgo and Fornax members, Hubble's law past that.

The EXTRA dwarfs and the KNOWN galaxies that are in it were checked against the
Local Volume Database (github.com/apace7/local_volume_database) on 2026-12-20;
Maffei 1 and 2 are at Anand et al. 2019's 5.73 Mpc. About 120 of KNOWN, mostly
past 20 Mly, are not in that database and have not been checked.

Scene axes, seen from the Sun: -Z the galactic centre, +X galactic longitude
90, -Y the north galactic pole (the frame the project's real stars are in).
Positions are light-years from the Sun. `N` is the normal of the galaxy's disc:
the tilt is from the axis ratio, its direction on the sky from the position
angle. Which edge is the near one is not in a catalogue and is picked by the
name, except where NEAR says so.
"""
import csv, hashlib, json, math, os, re, sys

H0 = 70.0
# Mly. The first twenty are the user's own list.
KNOWN = {
 'ESO056-115':.163, 'NGC0292':.200, 'NGC0224':2.54, 'ESO356-004':.460, 'NGC0598':2.73, 'NGC0055':6.5,
 'NGC5457':21.6, 'NGC0253':11.4, 'NGC3031':11.7, 'NGC5128':12.5, 'NGC2403':9.7, 'NGC0300':6.1, 'IC0342':10.7,
 'NGC4945':11.0, 'NGC3109':4.35, 'NGC4258':24.7, 'NGC0205':2.67, 'NGC4244':14.0, 'IC1613':2.38,
 'NGC0221':2.49, 'NGC0147':2.40, 'NGC0185':2.05, 'NGC6822':1.86, 'IC0010':2.51, 'IC5152':6.4, 'ESO351-030':0.27,
 'PGC000143':3.23, 'PGC088608':.29, 'UGC05470':.82, 'PGC029653':4.59, 'UGC05373':4.44, 'NGC3034':11.5,
 'NGC3077':12.5, 'NGC2976':11.6, 'IC2574':13.1, 'NGC4236':14.4, 'UGC04305':11.1, 'NGC2366':10.4, 'NGC1560':9.76,
 'NGC1569':10.4, 'NGC0404':10.0, 'NGC0247':12.1, 'NGC7793':12.2, 'NGC0625':13.3, 'NGC0045':21.7, 'NGC0024':23.8,
 'NGC0059':16.0, 'NGC5236':15.0, 'NGC5253':11.4, 'NGC5102':11.9, 'NGC5206':10.4, 'NGC5264':15.6, 'NGC5408':17.4,
 'NGC5237':10.5, 'ESO383-087':10.4, 'ESO274-001':8.90, 'ESO097-013':13.7, 'ESO270-017':22.5, 'IC4662':8.0,
 'IC3104':7.4, 'NGC1313':13.9, 'NGC2915':14.0, 'NGC1705':18.7, 'NGC1311':17.8, 'IC1959':19.7, 'IC5052':17.9,
 'NGC6789':11.7, 'NGC6503':20.4, 'NGC6946':25.2, 'NGC4449':13.9, 'NGC4214':9.19, 'NGC4395':15.5, 'NGC4163':9.7,
 'NGC4190':9.2, 'NGC4068':14.2, 'NGC3738':17.3, 'NGC3741':10.5, 'NGC4144':22.1, 'NGC4605':18.1, 'NGC5204':14.9,
 'NGC5238':14.7, 'NGC5474':22.2, 'NGC5477':21.7, 'NGC5585':22.8, 'NGC5023':19.7, 'NGC5229':16.7, 'NGC5949':46.0,
 'IC4182':14.5, 'NGC4736':16.0, 'NGC4826':17.3, 'NGC2683':30.6, 'NGC0784':17.7, 'NGC2903':30.0, 'NGC3115':31.6,
 'NGC2784':32.0, 'NGC3621':21.7, 'NGC5068':16.8, 'NGC5055':29.0, 'NGC5194':24.7, 'NGC5195':25.0, 'NGC4631':24.0,
 'NGC4656 NED01':24.0, 'NGC4490':27.0, 'NGC4485':27.0, 'NGC4618':25.5, 'NGC4625':25.5, 'NGC4242':24.9,
 'NGC4248':22.7, 'NGC3627':33.0, 'NGC3623':39.8, 'NGC3628':35.9, 'NGC3593':35.3, 'NGC3368':35.0, 'NGC3351':33.0,
 'NGC3379':35.0, 'NGC3384':35.0, 'NGC3377':34.0, 'NGC3412':36.0, 'NGC3489':39.0, 'NGC3521':35.0, 'NGC3344':32.0,
 'NGC3184':40.0, 'NGC3198':47.0, 'NGC2841':46.0, 'NGC0628':32.0, 'NGC0925':30.0, 'NGC0891':32.5, 'NGC1023':34.0,
 'NGC0672':23.5, 'IC1727':23.5, 'NGC1156':25.4, 'NGC1058':30.0, 'NGC6744':30.0, 'NGC1291':33.0, 'NGC1269':33.0,
 'NGC1512':38.0, 'NGC1510':38.0, 'NGC4594':31.1, 'NGC4565':39.0, 'NGC4559':29.0, 'NGC4725':41.0, 'NGC4414':62.0,
 'NGC4051':54.0, 'NGC4096':37.0, 'NGC3486':36.0, 'NGC3432':30.0, 'NGC2500':33.0, 'NGC2541':41.0, 'NGC2537':23.0,
 'NGC2552':26.0, 'NGC4136':32.0, 'NGC4150':45.0, 'NGC4278':53.0, 'NGC4448':50.0, 'NGC4460':31.0, 'NGC2835':40.0,
 'NGC7331':40.0, 'NGC7640':28.0, 'NGC7713':33.0, 'IC5332':30.0, 'NGC1637':32.0, 'NGC1744':30.0, 'NGC2090':39.0,
 'NGC2427':38.0, 'NGC4038':65.0, 'NGC4039':65.0, 'NGC1316':62.0, 'NGC1317':62.0, 'NGC5866':50.0, 'NGC5907':54.0,
 'NGC1068':47.0, 'NGC1055':52.0, 'NGC1300':61.0, 'NGC1232':60.0, 'NGC2997':37.0, 'NGC1097':45.0, 'NGC1365':56.0,
 'NGC1566':58.0, 'NGC1672':52.0, 'NGC2207':90.0, 'IC2163':90.0, 'NGC1275':230.0, 'NGC6872':212.0, 'NGC3310':55.0,
 'NGC2685':42.0, 'NGC7479':105.0, 'NGC7814':47.0, 'NGC4111':49.0, 'NGC4274':52.0, 'NGC4314':43.0, 'NGC4216':55.0,
 'IC2233':34.0, 'NGC4707':21.0, 'NGC4204':26.0, 'NGC4080':50.0, 'NGC5832':32.0, 'NGC0855':31.0, 'IC4710':24.0,
 'NGC6684':45.0, 'NGC1533':60.0, 'NGC1800':26.0, 'NGC0949':36.0, 'IC1574':16.0, 'IC4247':16.2, 'IC4316':14.3,
 'IC3687':14.9, 'NGC4789A':12.7, 'NGC4455':21.1, 'NGC3274':21.0, 'NGC4310':47.0, 'NGC2337':39.0, 'NGC3299':34.0,
}
NAMED = {     # OpenNGC name: (name shown, arcmin across or None, description or None)
 'ESO056-115':('Large Magellanic Cloud',645,"A prominent dwarf satellite galaxy of the Milky Way spanning more than 21 times the width of the full Moon in the southern sky. Located about 163,000 light-years away, it is easily visible to the naked eye as a luminous cloud across Dorado and Mensa."),
 'SgrdSph':('Sagittarius Dwarf Spheroidal',450,"An elliptical loop-shaped satellite galaxy currently being torn apart and absorbed by the Milky Way at a distance of roughly 80,400 light-years. Despite stretching 15 times wider than the full Moon, its stars are so sparsely scattered against the Milky Way's core that it cannot be seen visually as a distinct object."),
 'NGC0292':('Small Magellanic Cloud',320,"A dwarf irregular galaxy in the constellation Tucana that spans over 10 times the width of the full Moon. Sitting roughly 200,000 light-years from Earth, it forms a famous naked-eye pair with its larger neighbor in the Southern Hemisphere."),
 'NGC0224':('Andromeda Galaxy',190,"The nearest major spiral galaxy to the Milky Way, located about 2.54 million light-years away in Andromeda. Stretching over six full Moons across the sky, it is the most distant object easily visible to the unaided eye under dark conditions."),
 'ESO356-004':('Fornax Dwarf',84,"A diffuse dwarf spheroidal galaxy orbiting the Milky Way at a distance of around 460,000 light-years. Although it covers an area nearly three times wider than the full Moon, its extremely low surface brightness makes it invisible without large telescopes or long-exposure imaging."),
 'NGC0598':('Triangulum Galaxy',69,"The third-largest member of our Local Group, situated roughly 2.73 million light-years away in the constellation Triangulum. Spanning more than twice the width of the full Moon, its face-on spiral structure is best viewed through binoculars under very dark skies."),
 'NGC0055':('NGC 55 (String of Pearls)',32,"An irregular, edge-on galaxy located about 6.5 million light-years away in the southern constellation Sculptor. Slightly wider than the full Moon, its bright, elongated shape shows mottled star-forming knots in binoculars and small telescopes."),
 'NGC5457':('Pinwheel Galaxy',29,"A grand-design face-on spiral galaxy in Ursa Major lying roughly 21.6 million light-years from Earth. Nearly as wide as the full Moon, its light is spread thinly across a broad disk, making dark skies and a medium telescope ideal for spotting its spiral arms."),
 'NGC0253':('Sculptor Galaxy',28,"A bright starburst galaxy tilted nearly edge-on at a distance of about 11.4 million light-years in Sculptor. Stretching almost the full width of the Moon, it appears as a vivid silver streak easily picked up in 10x50 binoculars."),
 'NGC3031':("Bode's Galaxy",27,"A classic, tightly wound spiral galaxy in Ursa Major located roughly 11.7 million light-years away. Spanning about 90% of the Moon's width, its bright oval core makes it one of the easiest galaxies to spot with binoculars in the northern sky."),
 'NGC5128':('Centaurus A',26,"A dramatic lenticular galaxy around 12 to 13 million light-years away, famous for the thick, dark dust lane bisecting its bright core. Covering nearly 86% of the Moon's width, it is a standout binocular and small-telescope target in the Southern Hemisphere."),
 'NGC2403':('NGC 2403',24,"An intermediate spiral galaxy in Camelopardalis situated roughly 9.7 million light-years from Earth. Spanning nearly four-fifths the width of the full Moon, it features numerous glowing star-forming regions visible in small telescopes."),
 'NGC0300':('NGC 300',22,"A bright, nearly face-on spiral galaxy in the constellation Sculptor lying about 6.1 million light-years away. Covering roughly three-quarters of the Moon's apparent width, it is a prominent member of the Sculptor Group best observed from southern latitudes."),
 'IC0342':('Hidden Galaxy',22,"A large intermediate spiral galaxy in Camelopardalis located roughly 10.7 million light-years away. Although it spans over 70% of the Moon's width, heavy dust along the Milky Way's equator dims its light by several magnitudes, requiring a medium telescope to reveal."),
 'NGC4945':('NGC 4945',20,"A bright, nearly edge-on barred spiral galaxy in Centaurus situated about 11 million light-years from Earth. Stretching two-thirds the width of the full Moon, it hosts an active galactic nucleus hidden behind dense lanes of dust."),
 'NGC3109':('NGC 3109',19,"A small, edge-on spiral or irregular galaxy on the outskirts of the Local Group, roughly 4.35 million light-years away in Hydra. Spanning nearly two-thirds of the Moon's width, its faint, elongated glow requires a medium-to-large telescope."),
 'NGC4258':('Messier 106',19,"An active spiral galaxy in Canes Venatici located around 24.7 million light-years from Earth. Covering nearly two-thirds of the Moon's apparent width, it features a bright core powered by a supermassive black hole and sweeping outer spiral arms."),
 'NGC0205':('Messier 110',18,"A dwarf elliptical satellite galaxy orbiting the Andromeda Galaxy at a distance of roughly 2.67 million light-years. Spanning more than half the width of the full Moon, it appears as a soft, elongated smudge in small telescopes."),
 'NGC4244':('Silver Needle Galaxy',17,"A razor-thin, edge-on spiral galaxy in Canes Venatici lying roughly 14 million light-years away. Stretching over half the width of the full Moon, it presents a long, delicate sliver of light through a medium amateur telescope."),
 'IC1613':('IC 1613',17,"An isolated irregular dwarf galaxy in the constellation Cetus, situated about 2.38 million light-years away within our Local Group. Covering more than half the Moon's width, its very low surface brightness makes it a challenging target for dark-sky observers."),
 'ESO351-030':('Sculptor Dwarf',40,None), 'PGC088608':('Sextans Dwarf',30,None), 'PGC000143':('Wolf-Lundmark-Melotte',11.5,None),
 'UGC04305':('Holmberg II',None,None), 'ESO270-017':('Fourcade-Figueroa Galaxy',None,None), 'NGC4486':('Messier 87',None,None),
 'NGC4565':('Needle Galaxy',None,None), 'NGC0253B':('',None,None), 'NGC2537':('Bear Paw Galaxy',None,None),
 'NGC4826':('Black Eye Galaxy',None,None), 'NGC4254':('Messier 99',None,None),
}
FIRST = ['ESO056-115','SgrdSph','NGC0292','NGC0224','ESO356-004','NGC0598','NGC0055','NGC5457','NGC0253','NGC3031','NGC5128',
         'NGC2403','NGC0300','IC0342','NGC4945','NGC3109','NGC4258','NGC0205','NGC4244','IC1613']
# Not in OpenNGC: name, RA, Dec, Mly, arcmin, axis ratio, PA, B mag, type, constellation
EXTRA = [
 ('SgrdSph','18:55:03','-30:28:42',.0804,450,.48,104,5.1,'E','Sgr'),
 ('Draco Dwarf','17:20:12','+57:54:55',.266,35.5,.69,89,11.4,'E','Dra'),
 ('Ursa Minor Dwarf','15:09:09','+67:13:21',.228,30.2,.45,50,11.4,'E','UMi'),
 ('Carina Dwarf','06:41:37','-50:57:58',.342,23.4,.66,60,11.8,'E','Car'),
 ('Leo II','11:13:29','+22:09:06',.68,12,.93,38,12.6,'E','Leo'),
 ('Andromeda II','01:16:30','+33:25:09',2.17,12,.84,31,13.3,'E','And'),
 ('Andromeda III','00:35:34','+36:29:52',2.35,4.5,.41,140,15.0,'E','And'),
 ('Leo A','09:59:27','+30:44:47',2.6,5.1,.6,104,12.9,'IB','Leo'),
 ('Phoenix Dwarf','01:51:06','-44:26:41',1.33,4.9,.70,8,13.4,'I','Phe'),
 ('Tucana Dwarf','22:41:50','-64:25:10',2.89,2.9,.45,97,15.9,'E','Tuc'),
 ('Pegasus Dwarf Irregular','23:28:36','+14:44:35',2.89,5,.44,126,13.2,'I','Peg'),
 ('Aquarius Dwarf','20:46:52','-12:50:53',3.2,2.2,.5,99,14.3,'I','Aqr'),
 ('Sagittarius Dwarf Irregular','19:29:59','-17:40:41',3.90,2.9,.44,87,14.1,'I','Sgr'),
 ('Cetus Dwarf','00:26:11','-11:02:40',2.46,5,.67,63,14.0,'E','Cet'),
 ('Antlia Dwarf','10:04:04','-27:19:52',4.3,2,.60,135,15.9,'E','Ant'),
 # behind the Milky Way's dust: size and magnitude as they would be without it
 ('Maffei 1','02:36:35','+59:39:19',18.7,23,.72,84,6.9,'E','Cas'),
 ('Maffei 2','02:41:55','+59:36:15',18.7,16,.37,26,8.2,'SBbc','Cas'),
]
DIM = {'IC0342':2.0,'IC0010':3.5,'NGC6946':1.24,'ESO097-013':3.0,'NGC4945':.64,'NGC0224':.23,'ESO056-115':.3,
       'NGC0292':.14,'NGC6822':.85,'NGC1569':2.5,'NGC1560':.7,'SgrdSph':.5}          # B mag lost in our own dust
# Total B magnitudes where the catalogue has the middle of the galaxy only
MAG = {'ESO356-004':8.1,'ESO351-030':9.2,'PGC088608':11.0}
AXIS = {'ESO356-004':.70,'ESO351-030':.68}
NEAR = {'NGC0224':+1}                         # +1: the north-western (or western) long edge is the near one
FORCE = {'NGC0292':'I','NGC3034':'Sd','NGC3077':'I'}
EXTRAS = {    # what a Hubble type alone does not say
 'NGC5194':{'arms':2,'grand':1}, 'NGC3031':{'arms':2,'grand':1}, 'NGC0628':{'arms':2,'grand':1}, 'NGC5457':{'arms':4},
 'NGC5236':{'arms':2,'grand':1}, 'NGC1300':{'arms':2,'grand':1}, 'NGC1365':{'arms':2,'grand':1}, 'NGC0224':{'arms':2},
 'NGC0598':{'floc':1}, 'NGC5055':{'floc':1}, 'NGC2841':{'floc':1}, 'NGC7793':{'floc':1}, 'NGC4414':{'floc':1},
 'NGC0300':{'floc':1}, 'NGC2403':{'floc':1}, 'NGC3521':{'floc':1}, 'ESO056-115':{'floc':1},
 'NGC5128':{'lane':1,'pa':33-90+180,'i':80}, 'NGC4594':{'lane':1},
}
CON = dict(zip("And Ant Aps Aqr Aql Ara Ari Aur Boo Cae Cam Cnc CVn CMa CMi Cap Car Cas Cen Cep Cet Cha Cir Col Com CrA CrB Crv Crt Cru Cyg Del Dor Dra Equ Eri For Gem Gru Her Hor Hya Hyi Ind Lac Leo LMi Lep Lib Lup Lyn Lyr Men Mic Mon Mus Nor Oct Oph Ori Pav Peg Per Phe Pic Psc PsA Pup Pyx Ret Sge Sgr Sco Scl Sct Ser Se1 Se2 Sex Tau Tel Tri TrA Tuc UMa UMi Vel Vir Vol Vul".split(),
 "Andromeda,Antlia,Apus,Aquarius,Aquila,Ara,Aries,Auriga,Boötes,Caelum,Camelopardalis,Cancer,Canes Venatici,Canis Major,Canis Minor,Capricornus,Carina,Cassiopeia,Centaurus,Cepheus,Cetus,Chamaeleon,Circinus,Columba,Coma Berenices,Corona Australis,Corona Borealis,Corvus,Crater,Crux,Cygnus,Delphinus,Dorado,Draco,Equuleus,Eridanus,Fornax,Gemini,Grus,Hercules,Horologium,Hydra,Hydrus,Indus,Lacerta,Leo,Leo Minor,Lepus,Libra,Lupus,Lynx,Lyra,Mensa,Microscopium,Monoceros,Musca,Norma,Octans,Ophiuchus,Orion,Pavo,Pegasus,Perseus,Phoenix,Pictor,Pisces,Piscis Austrinus,Puppis,Pyxis,Reticulum,Sagitta,Sagittarius,Scorpius,Sculptor,Scutum,Serpens,Serpens,Serpens,Sextans,Taurus,Telescopium,Triangulum,Triangulum Australe,Tucana,Ursa Major,Ursa Minor,Vela,Virgo,Volans,Vulpecula".split(',')))

def deg(s, hours):
    a = s.lstrip('+-').split(':'); v = float(a[0]) + float(a[1]) / 60 + float(a[2]) / 3600
    return (-v if s[0] == '-' else v) * (15 if hours else 1)
def dot(a, b): return sum(x * y for x, y in zip(a, b))
def eq(ra, de): return (math.cos(de) * math.cos(ra), math.cos(de) * math.sin(ra), math.sin(de))
# J2000 equatorial: the north galactic pole and the galactic centre
NGP = eq(math.radians(192.85948), math.radians(27.12825))
GC  = eq(math.radians(266.40499), math.radians(-28.93617))
t = dot(GC, NGP); GC = tuple(g - t * n for g, n in zip(GC, NGP)); t = math.sqrt(dot(GC, GC)); GC = tuple(g / t for g in GC)
L90 = (NGP[1]*GC[2]-NGP[2]*GC[1], NGP[2]*GC[0]-NGP[0]*GC[2], NGP[0]*GC[1]-NGP[1]*GC[0])
def scene(v): return (dot(v, L90), -dot(v, NGP), -dot(v, GC))
def rnd(name, k): return int.from_bytes(hashlib.sha256(f'{name}/{k}'.encode()).digest()[:4], 'big') / 2**32
STAGE = {'E':-5,'E?':-5,'E-S0':-3,'S0':-2,'S0-a':0,'Sa':1,'Sab':2,'Sb':3,'Sbc':4,'Sc':5,'Scd':6,'Sd':7,'Sm':9,'S?':4,'I':10}
def kind(h):
    bar = 0.0; s = h
    if s.startswith('SAB'): bar, s = .5, 'S' + s[3:]
    elif s.startswith('SB'): bar, s = 1.0, 'S' + s[2:]
    elif s.startswith('I'): s = 'I'
    return STAGE.get(s), bar
def words(T, bar):
    if T <= -4: return 'elliptical galaxy'
    if T <= 0:  return 'lenticular galaxy'
    if T >= 10: return 'irregular galaxy'
    return 'barred spiral galaxy' if bar == 1 else 'spiral galaxy'
def shown(x):
    n = x['Name']
    if n in NAMED: return NAMED[n][0]
    c = x.get('Common names') or ''
    if c: return c.split(',')[0]
    if x.get('M'): return 'Messier ' + x['M'].lstrip('0')
    m = re.match(r'(NGC|IC|UGC|PGC)0*(\d+)(.*)', n)
    return f'{m[1]} {m[2]}{m[3]}'.replace(' NED0', ' ') if m else n

def main():
    src = sys.argv[1]; count = int(sys.argv[2]) if len(sys.argv) > 2 else 2000
    rows = []
    for names in (('NGC.csv','ngc.csv'), ('addendum.csv','add.csv')):
        f = next(p for p in (os.path.join(src, n) for n in names) if os.path.exists(p))
        rows += [x for x in csv.DictReader(open(f, encoding='utf-8'), delimiter=';') if x['Type'] in ('G','GPair','GTrpl')]
    for n, ra, de, d, maj, q, pa, b, h, con in EXTRA:
        KNOWN[n] = d
        rows.append({'Name':n,'RA':ra,'Dec':de,'MajAx':maj,'MinAx':maj*q,'PosAng':pa,'B-Mag':b,'V-Mag':'','Hubble':h,'RadVel':'','Const':con,'Common names':n,'M':''})
    out = []
    for x in rows:
        n = x['Name']
        if not x['MajAx'] or not (x['B-Mag'] or x['V-Mag']): continue
        T, bar = kind(FORCE.get(n, x['Hubble']))
        if T is None:
            if n not in KNOWN: continue
            T = 4
        u = eq(math.radians(deg(x['RA'], 1)), math.radians(deg(x['Dec'], 0)))
        g = scene(u)                                         # x = l 90, y = -b, z = -(l 0)
        v = float(x['RadVel']) + 300 * g[0] if x['RadVel'] else None      # seen from the Local Group's middle
        if n in KNOWN: mly = KNOWN[n]
        elif v is None: continue
        else:
            near = lambda ra, de: math.degrees(math.acos(max(-1, min(1, dot(u, eq(math.radians(ra), math.radians(de)))))))
            if   near(187.7, 12.4) < 10 and v < 2800: mly = 53.8 + 7 * (rnd(n, 'd') - .5)        # Virgo cluster
            elif near(54.6, -35.5) < 4 and 600 < v < 2500: mly = 62 + 4 * (rnd(n, 'd') - .5)     # Fornax cluster
            elif near(194.95, 27.98) < 1.5 and 4000 < v < 10000: mly = 320 + 12 * (rnd(n, 'd') - .5)  # Coma cluster
            else: mly = max(v, 350) / H0 * 3.2616
        B = MAG.get(n) or float(x['B-Mag'] or float(x['V-Mag']) + .8)
        maj = float(x['MajAx']); q = min(float(x['MinAx']) / maj, 1) if x['MinAx'] else .85
        q = AXIS.get(n, q)
        if n in NAMED and NAMED[n][1]: maj = NAMED[n][1]
        pa = float(x['PosAng']) if x['PosAng'] != '' else 180 * rnd(n, 'pa')
        ex = dict(EXTRAS.get(n, {}))
        # How bright its surface is (B, per square arcsecond, our own dust
        # taken out), against 23.0, a large spiral's. It is the same from any distance.
        A = DIM.get(n, min(.14 / max(abs(g[1]), .05), 2.0))
        sb = B - A + 2.5 * math.log10(math.pi / 4 * maj * maj * max(q, .05) * 3600)
        light = min(max(10 ** (-.4 * (sb - 23.0)), .03), 2.5)
        # A disc (or a flattened ball) of thickness c seen at inclination i has q^2 = cos^2 i + c^2 sin^2 i.
        if T <= -3:   c = max(q * (.72 + .28 * rnd(n, 'c')), .3) if q > .3 else q
        elif T >= 10: c = min(.25, q * .95)
        else:         c = min(.13 if T > 0 else .2, q * .98)
        ci = math.sqrt(max(0., min(1., (q*q - c*c) / (1 - c*c)))); 
        if 'i' in ex: ci = math.cos(math.radians(ex['i']))
        if 'pa' in ex: pa = ex['pa']
        si = math.sqrt(1 - ci*ci)
        ra, de = math.radians(deg(x['RA'], 1)), math.radians(deg(x['Dec'], 0))
        north = (-math.sin(de)*math.cos(ra), -math.sin(de)*math.sin(ra), math.cos(de)); east = (-math.sin(ra), math.cos(ra), 0.)
        p = math.radians(pa)
        # across the long axis, on its north-western side
        m = tuple(a * math.sin(p) - b * math.cos(p) for a, b in zip(north, east))
        s = NEAR.get(n) or (1 if rnd(n, 's') < .5 else -1)
        N = tuple(ci * a + s * si * b for a, b in zip(u, m))
        if n not in NEAR and rnd(n, 'w') < .5: N = tuple(-a for a in N)       # which way the arms wind
        ly = mly * 1e6; r = ly * math.tan(math.radians(maj / 60 / 2))
        name = shown(x)
        size = 2 * r
        about = NAMED[n][2] if n in NAMED else None
        if not about:
            far  = f'{mly*1000:,.0f} thousand' if mly < 1 else (f'{mly:.2f} million' if mly < 10 else f'{mly:,.0f} million')
            wide = f'{size:,.0f}' if size < 1000 else f'{round(size, -3 if size >= 10000 else -2):,.0f}'
            cat  = re.sub(r'^([A-Z]+)0*(\d)', r'\1 \2', n) if re.match(r'(NGC|IC|UGC|PGC)\d', n) else ''
            ident = f' ({cat})' if cat and cat != name else ''
            w = words(T, bar); about = f"{'An' if w[0] in 'aeiou' else 'A'} {w}{ident} in {CON.get(x['Const'], x['Const'])}, {far} light-years away and about {wide} light-years across."
        out.append({'id':n,'name':name,'B':B - A,'pos':[float(f'{a*ly:.9g}') for a in g],'r':float(f'{r:.5g}'),'T':T,'bar':bar,
                    'N':[round(a, 5) for a in scene(N)],'c':round(c, 3),'light':round(light, 3),
                    'extra':{k:v for k, v in ex.items() if k not in ('pa','i')},'about':about})
    known = {x[0] for x in EXTRA} | set(KNOWN)
    rank = {n:i for i, n in enumerate(FIRST)}
    out.sort(key=lambda o: (0, rank[o['id']]) if o['id'] in rank else (1 if o['id'] in known else 2, o['B']))
    out = out[:count]
    seen = {}
    for o in out: seen.setdefault(o['name'], []).append(o)
    for nm, l in seen.items():
        if len(l) > 1:
            for o in l: o['name'] = nm + ' (' + re.sub(r'^([A-Z]+)0*(\d)', r'\1 \2', o['id']) + ')'
    missing = [n for n in KNOWN if n not in {o['id'] for o in out}]
    dst = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'templates', 'universes', 'real_galaxies.json')
    with open(dst, 'w', encoding='utf-8') as f:
        f.write('{"source":"OpenNGC, github.com/mattiaverga/OpenNGC, CC-BY-SA-4.0; made by tools/real_galaxies.py",\n"galaxies":[\n')
        for o in out: o.pop('B')
        f.write(',\n'.join(json.dumps({k:v for k, v in o.items() if v not in ({}, 0.0) or k == 'T'}, ensure_ascii=False, separators=(',', ':')) for o in out))
        f.write('\n]}\n')
    print(len(out), 'written; asked for but not found:', missing)
    d = sorted(math.sqrt(dot(o['pos'], o['pos'])) / 1e6 for o in out)
    print('Mly: median %.0f, 90%% %.0f, furthest %.0f' % (d[len(d)//2], d[len(d)*9//10], d[-1]))
    for o in out[:40]: print(o['name'], 'ly', round(math.sqrt(dot(o['pos'], o['pos']))), 'radius', o['r'], 'T', o['T'], 'light', o['light'], o['extra'])
    big = sorted(out, key=lambda o: -o['r'])[:8]; print('largest', [(o['name'], o['r']) for o in big])
main()
