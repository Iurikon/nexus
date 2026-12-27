"""Asymmetric Nerazim figures, with phase-driven poses and role props."""
from math import cos, pi, sin, sqrt, tau

import lib

from .shapes import arc, bone, cloth, ease, moon, oval, reed, sheet, smoke, wave


RAIMENT = {
    "designer": "slate_light", "tester": "teal", "implementer": "slate",
    "reviewer": "ivory_shade", "artist": "violet_cloth", "lead": "navy",
}


def tatters(k, colour, p, opacity, spread):
    for j, (cx, cy, dx, dy, z, width) in enumerate((
            (-.13,-.10,-.060,-.037,.134,.075), (.02,-.158,.032,.017,.101,.092),
            (.123,.107,.116,.061,.060,.083))):
        flutter = 0.041*wave(p-0.18-j*0.19)
        rows = [[(cx + t*(dx + flutter + spread*(j-0.8)) + s*width*(1-.45*t),
                  cy + dy*t + 0.022*sin(s*4+t*8)*t,
                  0.286*(1-t) + (z + 0.044*s**2 + 0.026*sin(7*s+j))*t)
                 for s in (-1,-.7,-.37,0,.37,.7,1)] for t in (0,.18,.36,.55,.72,.86,1)]
        k.veil(sheet(rows), colour, opacity, fade=(z+0.002,0.225),
               roughness=0.8, name=f"Fading lower tatter {j+1}")


def body(k, colour, p, opacity, lower_alpha, spread, seam):
    shape = lib.lathe(((0,.222),(.115,.222),(.169,.268),(.200,.376),
                       (.211,.46),(.180,.508),(0,.514)), n=30)
    cloth(k, shape, colour, rot=(0,-6,9), alpha=lower_alpha, name="Wrapped lower robe")
    for j in range(3):
        a = -160 + 37*j
        ctrl = [(x,y,.287 + .061*j + .054*t/16,.014,.011)
                for t,(x,y) in enumerate(arc(.176+.012*j,a,a+154,16,.174+.009*j))]
        cloth(k, reed(ctrl, up=(0,0,1), samples=18, section=6),
              ("navy",colour,.40), alpha=lower_alpha, name="Lower spiral wrap")
    tatters(k, colour, p, lower_alpha, spread)
    shape = lib.lathe(((0,.467),(.190,.467),(.200,.535),(.167,.658),
                       (.143,.811),(.129,.871),(0,.885)), n=32)
    with k.at(rot=(0,-4,0), pivot=(0,0,.58)):
        cloth(k, shape, colour, alpha=opacity, name="Linen torso")
        wraps = (
            ((-.157,-.063,.834,.024,.016),(-.093,-.133,.779,.045,.020),
             (.033,-.169,.686,.043,.019),(.137,-.13,.590,.031,.016),(.168,-.068,.546,.014,.011)),
            ((.110,-.071,.808,.023,.014),(.055,-.142,.741,.040,.021),
             (-.078,-.163,.638,.035,.020),(-.165,-.095,.579,.027,.016),(-.181,-.041,.549,.013,.012)),
        )
        for j, ctrl in enumerate(wraps):
            cloth(k, reed(ctrl, curl=.22), (colour,"ivory_shade",.20) if j==0 else (colour,"navy",.34),
                  alpha=opacity, name="Crossed torso fold")
        for j in range(4):
            ctrl = lib.curve(wraps[0], 24)[j*6:j*6+7]
            glow = [(x,y-0.019,z-.017,.009,.006) for x,y,z,*_ in ctrl]
            mesh = reed(glow, samples=8, section=6)
            if seam is not None:
                light = 0.53 + 0.36*wave(seam - (3-j)*0.14)
                k.glow(mesh, "cyan", bright=light, name="Teal wrap seam")
            else:
                cloth(k, mesh, "obsidian", alpha=opacity, name="Cold wrap seam")
    with k.at((-.275,-.018,.862),(78,-15,2)):
        bone(k, moon(.086,.048,107,.052), rot=(0,0,177), name="Left bone shoulder crescent")
    rows = [[(.153+.102*t+s*(.063-.025*t)+spread*t*.35,
              -.04+.061*t+.034*sin(s*4+t*5),
              .869-.318*t+.027*sin(s*7)*t**4)
             for s in (-1,-.65,-.3,0,.3,.65,1)] for t in (0,.18,.36,.55,.72,.86,1)]
    k.veil(sheet(rows), colour, opacity, fade=(.55,.687), roughness=.8, name="Right shoulder fall")


def mask_mesh():
    rows = []
    for j in range(17):
        v = j/16
        z = -.192+.378*v
        w = sqrt(max(.001,1-(z/.216)**2))
        right_edge = 0.045 + 0.030*cos(tau*(v-.42))
        left_edge = -.217*w
        rows.append(tuple((x, -.030-.190*sqrt(max(.025,1-(x/.232)**2-(z/.226)**2)),z)
                          for x in (left_edge+(right_edge-left_edge)*t/16 for t in range(17))))
    return sheet(rows)


def face(k, state, p, eye_phase, enlargement):
    oval(k,"obsidian",(0,.0,1.10),(.222,.189,.218),name="Shadowed head",roughness=.74)
    bone(k, lib.cached(("nerazim half mask",), mask_mesh), (0,-.013,1.10),
         colour="ivory", name="Ivory half mask")
    ctrl = ((-.183,-.132,1.125,.011,.007),(-.145,-.169,1.061,.012,.007),
            (-.100,-.198,1.008,.010,.005),(-.060,-.195,.954,.003,.003))
    bone(k, reed(ctrl), colour="gold_deep", name="Mask engraving")
    blink = state=="idle" and 7/12-.001 <= p < 8/12-.001
    for side in (-1,1):
        x = side*.080
        z = 1.10 + .003*side
        socket_y = -.235 if side<0 else -.183
        oval(k,"void",(x,socket_y,z),(.054,.016,.044),rot=(0,-8*side,side*12),
             roughness=.88,name="Recessed eye socket")
        if blink:
            continue
        colour = "error" if state=="error" else "cyan_core"
        brightness = 0.93 if state=="talk" else 0.80
        if state=="error" and side==1:
            brightness = .47+.38*eye_phase
        if state=="done":
            pts = ((-.030,-.004),(-.021,.009),(0,.016),(.021,.009),(.029,-.004))
            k.glow(lib.stroke(pts,.017,True), colour,(x,socket_y-.018,z),(90,0,0),
                   bright=brightness,name="Happy eye arc")
        else:
            height = .036 if state=="work" else .051
            eye = ((-.034,-.006),(-.023,-height/2),(.013,-height*.42),(.033,.002),
                   (.018,height*.50),(-.013,height*.50))
            scale = enlargement[0 if side==-1 else 1]
            angle = -16*side if state=="error" else 0
            k.glow(lib.flat(eye),colour,(x,socket_y-.018,z),(90,0,angle),scale,bright=brightness,
                   name="Eye")
        k.halo((x,socket_y-.019,z),lib.circle(.026,18,.022),4 if side>0 else 3,
               colour,.28 if side>0 else .19,behind=.008,name="Soft eye halo")


def headgear(k, role, colour, p, opacity):
    if role=="designer":
        with k.at((-.055,.051,1.323),(8,-12,12)):
            bone(k, moon(.39,.083,117,.043), rot=(0,0,170), name="Tilted crescent brim")
            cloth(k, lib.lathe(((0,0),(.173,0),(.161,.092),(.097,.139),(0,.155)),n=28),
                  colour, alpha=opacity, name="Wrapped crown")
        rows = [[(-.34 - .033*t + s*.076*(1-.20*t) + .038*t*wave(p-.18-t*.20),
                  .046+.067*t+.034*cos(s*5+t*4),1.277-.419*t + .038*s*t)
                 for s in (-1,-.65,-.3,0,.3,.65,1)] for t in (0,.16,.32,.5,.68,.84,1)]
        k.veil(sheet(rows),colour,opacity,fade=(.85,1.02),roughness=.8,name="Brim veil")
    elif role=="tester":
        for j in range(3):
            with k.at((-.007,.006,1.216+.031*j),(6,-13+6*j,11*j)):
                cloth(k,lib.torus(.166-.021*j,.024,n=32,squash=.69),
                      ("ivory_shade",colour,0.34),alpha=opacity,name="Head bandage")
        long = ((-.139,.029,1.22,.024,.020),(-.227,.030,1.37,.021,.014),
                (-.323,.048,1.49,.018,.012),(-.348,.063,1.61,.011,.010))
        short = ((.123,.067,1.22,.021,.019),(.176,.095,1.31,.016,.013),
                 (.204,.098,1.39,.005,.006))
        bone(k,reed(long),name="Long curved feeler")
        bone(k,reed(short),colour="gold_deep",name="Short curved feeler")
        oval(k,"gold_deep",(-.348,.063,1.617),(.041,.032,.039),name="Lantern bead cage")
        if opacity>.99:
            k.crystal(lib.ball(12,8),"violet",(-.349,.039,1.622),scale=(.025,.018,.029),
                      name="Lantern bead light")
    elif role=="implementer":
        hood = lib.lathe(((0,0),(.213,0),(.241,.055),(.232,.111),(.174,.169),(0,.194)),n=28)
        cloth(k,hood,colour,(-.031,.010,1.176),scale=(1.09,1.03,1),alpha=opacity,name="Dense cowl")
        ctrl = ((-.225,-.065,1.257,.018,.019),(-.155,-.173,1.268,.065,.028),
                (-.012,-.207,1.279,.067,.028),(.147,-.157,1.275,.057,.024),
                (.233,-.070,1.248,.012,.016))
        cloth(k,reed(ctrl,up=(0,0,1),curl=.34),("navy",colour,.60),alpha=opacity,
              name="Flat forward hood peak")
        for side in (-1,1):
            flare = .065 if side<0 else .015
            ctrl = ((side*.208,.029,1.259,.045,.040),(side*(.222+flare),.030,1.12,.081,.063),
                    (side*(.177+flare),.029,.982,.075,.045),(side*.167,.063,.792,.008,.012))
            cloth(k,reed(ctrl),colour,alpha=opacity,name="Heavy cowl fold")
    elif role=="reviewer":
        ctrl = ((-.01,.034,1.197,.209,.166),(-.006,.047,1.344,.170,.138),
                (-.024,.056,1.505,.106,.094),(-.090,.061,1.666,.072,.062),
                (-.193,.046,1.706,.065,.055),(-.266,.034,1.628,.042,.038),
                (-.304,.017,1.550,.004,.005))
        cloth(k,reed(ctrl,section=12,samples=32,curl=.18),("navy",colour,.34),
              alpha=opacity,name="Folded narrow hood")
        ctrl = ((.132,-.104,1.236,.014,.010),(.050,-.078,1.51,.017,.011),
                (-.112,-.004,1.673,.014,.010),(-.249,.013,1.599,.005,.004))
        cloth(k,reed(ctrl),colour,alpha=opacity,name="Hood seam")
    elif role=="artist":
        cloth(k,lib.ball(24,12),colour,(-.010,.018,1.295),scale=(.197,.168,.169),
              alpha=opacity,name="Turban underwrap")
        for j in range(4):
            with k.at((-.012,.019,1.211+j*.064),(14-8*j,-12+5*j,29+j*17)):
                cloth(k,lib.torus(.217-.016*j,.044-j*.003,n=36,squash=.79),
                      (colour,"violet_light",.11 if j%2==0 else .28),alpha=opacity,name="Turban winding")
        f = .052*wave(p-.18)
        ctrl = ((-.151,.12,1.31,.065,.035),(-.287,.142,1.333,.075,.026),
                (-.428,.155+f,1.31+f,.091,.022),(-.55,.138+f,1.39+f,.043,.016),
                (-.578,.135+f,1.409+f,.003,.003))
        cloth(k,reed(ctrl,section=8,curl=.48),colour,alpha=opacity,name="Trailing turban scarf")
    else:
        bone(k,reed(((-.065,.044,1.275,.073,.048),(-.09,.044,1.333,.070,.045),
                     (-.114,.052,1.415,.037,.021))),colour="gold_deep",name="Moon crown mount")
        for j,(r,z,x) in enumerate(((.235,1.548,-.116),(.191,1.731,-.103),(.126,1.595,-.046))):
            with k.at((x,.052+j*.019,z),(90,0,-12+j*7)):
                bone(k,moon(r,.076-.009*j,127,.048-j*.006),rot=(0,0,-101+j*9),
                     name=f"Moon crown crescent {j+1}")
        rows = [[(-.191-.082*t+s*(.117+.103*t)+(.039*wave(p-.18-t*.25)-.72*0.13)*t,
                  .103+.047*t+.062*cos(s*5+t*3),.888-.647*t+.055*sin(s*5)*t**5)
                 for s in (-1,-.7,-.38,0,.38,.7,1)] for t in (0,.15,.3,.45,.6,.75,.9,1)]
        lining = [[(x,y+.018,z) for x,y,z in row] for row in rows]
        k.veil(sheet(lining),"ivory_shade",opacity,fade=(.24,.41),roughness=.81,name="Half cape lining")
        k.veil(sheet(rows),colour,opacity,fade=(.24,.41),roughness=.8,name="Long half cape")


def hand(k, pos, side, colour, opacity, size=1, opening=0):
    with k.at(pos, (8-25*opening,-9*side,14*side), scale=size):
        cloth(k,lib.ball(20,10),colour,scale=(.061,.068,.064),alpha=opacity,name="Wrapped hand")
        for j in range(3):
            x = (j-1)*.025
            z = .030 + opening*(.023+j*.007)
            bone(k,lib.ball(16,8),(x,-.049-opening*.019,z),scale=(.014,.028,.027+opening*.011),
                 colour="ivory",name="Bone finger cap")


def designer_prop(k, left, right, p, working, energy):
    scroll = (-.404,-.127,.864 + .48*(left[2]-.70) if not working else .831)
    angle = -83 + 167*ease(p/.75)
    path = arc(.115,-83,max(angle,-82),24,.134)
    retract = ease((p-.76)/.24)
    tip_x,tip_z = (a+(b-a)*retract for a,b in zip(path[-1],path[0]))
    with k.at(scroll,(90,-9,16)):
        outline = ((-.124,-.173),(-.145,-.113),(-.151,-.021),(-.137,.108),
                   (-.102,.196),(.130,.166),(.150,.094),(.134,-.067),(.101,-.183))
        k.holo(lib.flat(outline),"cyan_deep",.47*energy,name="Floating light scroll")
        for a,b in ((0,5),(5,9)):
            k.holo(lib.stroke(outline[a:b],.012,True),"cyan",.73*energy,
                   (0,0,.002),name="Scroll boundary")
        for j in range(3):
            k.holo(lib.stroke(((-.084,-.13+.036*j),(.069-.016*j,-.124+.036*j)),.010,True),
                   "cyan_core",.56*energy,(0,0,.005),name="Scroll ruling")
        if working:
            glow = (0.32 + .65*ease(p/.31)) * (1-ease((p-.78)/.22))
            glow = min(1, glow + .35*max(0,1-abs(p-.75)/.08))
            k.holo(lib.stroke(path,.023,True),"cyan_core",glow,
                   (-.033,.019,.009),name="Drawn moon trace")
    px,py,pz = left
    reach = (
        (scroll[0]+tip_x-.034,scroll[1]-.015,scroll[2]+tip_z+.018)
        if working else (px-.063,py+.011,pz+.257)
    )
    heel = (px+.038,py-.039,pz-.024)
    bone(k,reed(((*heel,.016,.013),(px,py-.019,pz,.019,.014),
                 tuple((a+b)/2 for a,b in zip((px,py,pz),reach))+(.012,.009,),
                 (*reach,.002,.002))),name="Long bone needle")
    if working:
        k.halo(reach,lib.circle(.013),4,"cyan_core",.26*energy,name="Needle light")


def tester_prop(k, left, right, p, working, energy):
    flick = wave(p)
    swing = 25*flick if working else 0
    lift = .219 if energy<.15 else .193
    origin = (right[0]+.075,right[1]+.048,right[2]+lift)
    x,y,z = right
    bone(k,reed(((x,y,z,.010,.009),(x+.019,y+.025,z+.09,.016,.012),
                 (x+.024,y+.032,z+.163,.013,.011),(*origin,.008,.007))),
         colour="gold_deep",name="Curved censer support")
    with k.at(origin,(8*flick if working else 0,swing,0)):
        bone(k,reed(((0,0,0,.008,.007),(.022,.002,-.081,.008,.007),
                     (.007,-.001,-.160,.009,.008))),colour="gold_deep",name="Censer cord")
        with k.at((.007,0,-.153)):
            bone(k,lib.lathe(((0,-.055),(.049,-.051),(.082,-.022),(.096,.018),
                              (.081,.025),(.062,-.017),(0,-.028)),n=24),name="Censer cup")
            bone(k,moon(.076,.019,109,.018),(0,.018,.036),(90,0,160),name="Censer cage")
            if energy>0.15:
                flare = max(0,1-abs(p-.5)/.14) if working else 0
                k.crystal(lib.gem(((.019,-.02,1),(.063,.022,1),(.054,.048,.8),
                                   (.003,.092,.7)),7),"violet",scale=1+.17*flare,
                          bright=(.85+.22*flare)*energy,name="Violet ember")
                k.halo((0,0,.036),lib.circle(.044),4,"violet",.22*energy,name="Censer haze")
                if working:
                    puff = ((p-.25)*2) % 1
                    smoke(k,(.036*puff,-.015,.026+.15*puff),.18+.07*puff,.058,p,
                          .33*sin(pi*puff), "Censer smoke puff",angle=74)
                    scan = min(1,max(0,(p-.45)/.29))
                    k.holo(lib.stroke(arc(.127,18,337),.016,True),"violet_light",
                           .95*sin(pi*scan),(0,0,.10-.16*scan),name="Descending scan ring")


def implementer_prop(k, left, right, p, working, energy):
    with k.at(left,(-12,10,-16)):
        bone(k,lib.ball(24,12),(.003,.007,.021),scale=(.102,.069,.086),name="Large bone gauntlet")
        for z in (-.033,.013,.061):
            bone(k,moon(.083,.039,84,.036),(0,-.040,z),(0,0,-95),colour="gold_deep",
                 name="Gauntlet lames")
    stroke = max(0,1-abs(p-.25)/.15,1-abs(p-.70)/.15) if working else 0
    with k.at(right,(10,-25+65*stroke,-8)):
        bone(k,reed(((0,0,-.019,.025,.02),(.004,-.007,.065,.016,.013),
                     (.043,-.004,.157,.035,.017),(.105,-.011,.209,.029,.010))),
             name="Curved chisel")
    join = ease((p-.14)/.55) if working else 0
    close = ease((p-.76)/.24) if working else 0
    roll = 63*ease((p-.69)/.19)*(1-close)
    target = (.385,-.070,.954 + .38*(right[2]-.70))
    with k.at(target,(81,0,roll)):
        for j in range(3):
            phase = 110+j*120
            glow = .69 if not working else .22+.72*join*(1-close)
            assembled = join*(1-close)
            k.holo(lib.stroke(arc(.133+j*.036*(1-assembled),phase,phase+64+49*assembled,18),.025,True),
                   "cyan",glow*energy,name="Unfinished arc fragment")
            if working:
                t = (p+.29*j) % 1
                k.holo(lib.ball(10,6),"cyan_core",stroke*.9,(.14+.09*t,
                       (j-1)*.063+.03*wave(t),.012),scale=.013,name="Chisel shaving")


def reviewer_prop(k, left, right, p, working, energy):
    t = (.5-.5*cos(tau*p)) if working else 0
    centre = (.38-.54*t,-.218-.132*t,.972+.131*t+.040*sin(pi*t)+.39*(right[2]-.70))
    ctrl = ((right[0],right[1],right[2]+.007,.017,.016),
            (.338,-.237,.786,.014,.013),(centre[0],centre[1],centre[2]-.147,.013,.012))
    bone(k,reed(ctrl),name="Lens stem")
    with k.at(centre,(90,-9,11)):
        bone(k,moon(.176,.042,140,.031),rot=(0,0,-25),name="Crescent lens frame")
        k.holo(lib.flat(lib.circle(.163,32,.170)),"cyan_deep",(.19 if working else .23)*energy,
               (0,0,.004),name="Lens glass")
        k.holo(lib.stroke(arc(.170,91,167),.012,True),"cyan_core",.57*energy,
               (0,0,.015),name="Lens glint")
    x,y,z = left
    ctrl = tuple((x+.08*t,y+.06*t,z+.032-.079*sin(pi*t),.006,.005)
                 for t in (0,.2,.4,.6,.8,1))
    bone(k,reed(ctrl),colour="gold_deep",name="Tally cord")
    for j in range(5):
        t = .10 + .18*j + (.075*wave(2*p-j*.21) if working else 0)
        bone(k,lib.ball(12,8),(x+.08*t,y+.06*t-.009,z+.032-.079*sin(pi*t)),
             scale=(.017,.014,.020),name="Tally bead")


def artist_prop(k, left, right, p, working, energy):
    x,y,z = right
    with k.at((x,y,z),(11,19+23*wave(p) if working else 19,17)):
        bone(k,reed(((-.160,0,-.040,.011,.009),(-.058,0,-.012,.023,.019),
                     (.12,0,.101,.023,.019),(.276,.007,.205,.013,.010))),
             name="Long brush haft")
        cloth(k,reed(((.242,0,.183,.022,.021),(.291,0,.212,.030,.023),
                       (.348,.008,.235,.025,.016),(.382,.028,.242,.002,.002))),
              "violet_cloth",name="Brush bristles")
        smoke(k,(.341,.01,.247),.138,.040,p,.31*energy,"Smoking brush tip",angle=22)
    if working:
        t = ease(p/.78)
        fade = 1-.90*ease((p-.75)/.25)
        for j in range(10):
            a,b = t*j/10,t*(j+1)/10
            pts = tuple((.51 + .19*s,.733+.124*sin(tau*(s-.16))+.17*s)
                        for s in (a,(a+b)/2,b))
            k.holo(lib.stroke(pts,.022+.015*(j/10),True),("violet","cyan",j/9),
                   fade*.85*ease(t*10),(0,-.262,0),(90,0,8),name="Painted S stroke")
        smoke(k,(.47,-.241,.85),.31,.070,p,.34*ease((p-.65)/.25)*fade,
              "Paint dispersing into smoke",angle=32)
    for j in range(3):
        pos = (.34+j*.070,-.24+.026*j,.74+.026*j + (0.06*wave(p-j/3) if working else 0))
        k.holo(lib.ball(12,8),"violet",.74*energy,pos,scale=(.026-.004*j,.019,.030),
               name="Suspended paint drop")


def lead_prop(k, left, right, p, working, energy):
    x,y,z = right
    with k.at((x+.021,y-.008,z+.178)):
        oval(k,"void",(0,0,0),(.106,.106,.106),name="Palm void orb",roughness=.43,specular=.24)
        with k.at(rot=(62,-16,17+12*wave(p) if working else 17)):
            bone(k,moon(.137,.024,133,.023),rot=(0,0,165),name="Loose orb ring")
        with k.at(rot=lib.CAM_DEG):
            k.holo(lib.stroke(arc(.106,115,390),.013,True),"cyan",.88*energy,
                   (0,0,.026),name="Orb rim")
            k.card(lib.halo_card(lib.circle(.031),.041),"violet",.30*energy,
                   (-.016,.005,.111),name="Orb violet interior")
    if working:
        for j in range(3):
            t = (p - j/3) % 1
            f = sin(pi*t)**1.17
            a = tau*t+.89*j
            spot = (x+(0.29*cos(a)-x)*f,y+(.13*sin(a)-y)*f,z+.17+(.78+j*.08)*f)
            k.holo(lib.ball(14,8),"cyan_core",.93*f,spot,scale=.033-.004*j,name="Orbiting spark")
            k.halo(spot,lib.circle(.014),5,"cyan",.29*f,name="Trail spark halo")


PROPS = {
    "designer": designer_prop, "tester": tester_prop, "implementer": implementer_prop,
    "reviewer": reviewer_prop, "artist": artist_prop, "lead": lead_prop,
}


def status_mark(k, state, p):
    with k.at(lib.RIGHT * (46*lib.PX) + lib.UP * (136*lib.PX), lib.CAM_DEG):
        if state=="talk":
            outline = lib.rounded(.228,.177,.045,7)
            bubble = tuple(outline) + (outline[0],)
            k.glow(lib.flat(outline),"void",name="Speech bubble outline")
            k.glow(lib.stroke(bubble,.016),"cyan_core",(0,0,.002),name="Speech bubble edge")
            tail = ((-.063,-.073),(-.113,-.119),(-.091,-.064))
            k.glow(lib.flat(tail),"void",(0,0,.003),name="Speech bubble tail")
            k.glow(lib.stroke(tail,.011),"cyan_core",(0,0,.004),name="Speech tail edge")
            for j in range(3):
                bright = .36+.60*max(0,wave(p-j/3))
                k.glow(lib.flat(lib.circle(.018,14)), "cyan_core",(-.060+.060*j,.004,.006),
                       bright=bright,name="Speech dot")
            colour, pulse = "cyan_core", .65
        elif state=="done":
            scale = ease((p-.20)/.30)
            if scale <= 0:
                return
            with k.at(scale=scale):
                check = ((-.086,-.005),(-.026,-.074),(.090,.088))
                k.glow(lib.stroke(check,.064),"void",name="Check outline")
                k.glow(lib.stroke(check,.037),"success",(0,0,.004),name="Chartreuse check")
            colour, pulse = "success", scale
        else:
            pulse = .80+.20*cos(tau*2*p)
            diamond = ((0,.102),(-.089,0),(0,-.102),(.089,0))
            k.glow(lib.flat(diamond),"void",name="Error glyph outline")
            k.glow(lib.stroke(diamond+(diamond[0],),.014),"error",(0,0,.002),
                   bright=pulse,name="Error lozenge")
            k.glow(lib.stroke(((0,.060),(0,-.016)),.024),"error",(0,0,.005),
                   bright=pulse,name="Exclamation stem")
            k.glow(lib.flat(lib.circle(.013,12)),"error",(0,-.049,.005),
                   bright=pulse,name="Exclamation dot")
            colour = "error"
        k.holo(lib.flat(lib.crescent(.094,.015,68,16)),colour,.66*pulse,
               (0,-.042,.006),(0,0,-88),name="Status crescent")


def rise(p):
    return -.030*ease(p/.10) + .130*ease((p-.10)/.25) - .100*ease((p-.35)/.50)


def hands_pose(role, state, p):
    t = p-.10
    left = (-.23,-.27,.70)
    right = (.23,-.27,.70)
    opening_left = 0
    opening_right = 0
    if state=="work":
        if role=="designer":
            s = ease(p/.75) * (1-ease((p-.79)/.21))
            left = (-.25-.05*s,-.30,.663+.145*s)
            right = (.226,-.28,.701+.016*wave(t))
        elif role=="tester":
            right = (.212+.060*wave(t),-.253+.04*wave(t+.21),.719+.032*wave(2*t))
        elif role=="implementer":
            impact = max(0,1-abs(p-.25)/.15,1-abs(p-.70)/.15)
            left = (-.24-.022*wave(t),-.282,.722+.029*wave(t+.16))
            right = (.21+.064*impact,-.276-.047*impact,.754-.091*impact+.016*wave(t))
        elif role=="reviewer":
            scan = .5-.5*cos(tau*t)
            right = (.245-.25*scan,-.272-.07*scan,.714+.043*sin(pi*scan))
        elif role=="artist":
            right = (.174+.10*wave(t+.15),-.266,.801+.088*wave(t))
        elif role=="lead":
            right = (.25+.042*wave(t),-.265-.036*wave(t+.25),.744+.061*wave(t+.13))
    elif state=="talk":
        t = ease((t%1)/.32)*(1-ease(((t%1)-.52)/.36))
        if role=="designer":
            right = (.23+.06*t,-.27-.03*t,.70+.236*t)
            opening_right = t
        else:
            left = (-.23-.08*t,-.27-.03*t,.70+.236*t)
            opening_left = t
    elif state=="done":
        t = ease((p-.07)/.27)*(1-ease((p-.44)/.39))
        left = (-.23-.065*t,-.27-.017*t,.70+.18*t)
        right = (.23+.06*t,-.27-.025*t,.70+.17*t)
        opening_left,opening_right = t, t*.50
    elif state=="error":
        left = (-.213,-.307,.687+.008*wave(2*t))
        right = (.230,-.292,.695+.009*wave(2*t+.25))
    return left,right,opening_left,opening_right


def build(k, i, n):
    p = i/n
    role = k.role
    state = k.name.rsplit("_",1)[1]
    colour = RAIMENT[role]
    opacity,z,head_z,tilt,turn,spread,energy = 1,0,0,0,0,0,1
    head_roll,head_pitch,cloth_phase,seam = 0,0,p,p+.10
    magnification = (1,1)
    if state=="idle":
        z = .025*wave(p)
        head_z = .025*wave(p-.05)-z
    elif state=="work":
        z = .011*wave(2*p)
        head_z = .011*wave(2*(p-.05))-z
        tilt = 7 + 1.8*wave(p+.13)
        if role=="reviewer":
            lens_x = .38-.54*(.5-.5*cos(tau*p))
            magnification = tuple(1+.5*max(0,1-abs(lens_x-x)/.12) for x in (-.08,.08))
    elif state=="talk":
        turn = -10*ease(p/.30)*(1-ease((p-.51)/.32))
        z = .018*wave(p+.04)
        head_pitch = 4*wave(2*(p-.05))
    elif state=="done":
        z = rise(p)
        head_z = rise(p-.05)-z
        spread = .106*ease((p-.11)/.34)*(1-ease((p-.54)/.31))
        cloth_phase = min(.85,p)
    elif state=="error":
        z = -.06 + .009*wave(2*p)
        head_roll = -16 + 2.4*wave(p)
        tilt = 9+2.6*wave(p-.05)
        opacity = .825+.175*cos(2*tau*p)
        cloth_phase,seam,energy = 0,None,.075
    lower_alpha = .80+.20*cos(tau*p) if state=="idle" else opacity
    left,right,open_left,open_right = hands_pose(role,state,p)
    k.ground(lib.circle(.17,24,.13), reach_px=7, alpha=.34)
    with k.at(rot=(0,0,25+turn)):
        with k.at((0,0,z),(tilt,0,0),pivot=(0,0,.53)):
            body(k,colour,cloth_phase,opacity,lower_alpha,spread,seam)
            with k.at((0,0,head_z),(head_pitch,head_roll,0),pivot=(0,0,1.10)):
                headgear(k,role,colour,cloth_phase,opacity)
                face(k,state,p,.5+.5*wave(2*p),magnification)
        delay = .025*(wave(p-.10)-wave(p)) if state=="idle" else 0
        with k.at((0,0,z+delay)):
            for side,pos,opening in ((-1,left,open_left),(1,right,open_right)):
                hand(k,pos,side,colour,opacity,size=1.6 if role=="implementer" and side==-1 else 1,
                     opening=opening)
            PROPS[role](k,left,right,cloth_phase if state=="done" else p,state=="work",energy)
            if state=="talk":
                t = (p+.09)%1
                palm = right if role=="designer" else left
                smoke(k,(palm[0]-.067*t,palm[1],palm[2]+.051+.109*t),.17,.053,p,
                      .31*sin(pi*t), "Breath leaving open palm",angle=63)
    if state=="done":
        t = ease(p/.42)
        for side in (-1,1):
            smoke(k,(side*(.095+.18*t),.008,.21-.084*t),.23+.11*t,.065,p,
                  .34*ease(p/.15)*(1-ease((p-.45)/.40)), "Cloth rising out of smoke",angle=side*33)
    if state in ("talk","done","error"):
        status_mark(k,state,p)
