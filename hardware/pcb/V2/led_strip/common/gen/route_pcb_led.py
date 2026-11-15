# pixfrog pcb_led: signal routing of the LED bar by Freerouting (autorouter), KiCad's own engine for the DSN / SES
# round trip. usage: route_pcb_led.py placed.kicad_pcb workdir out.kicad_pcb [passes]
#   1. export copy: the placed board (power copper locked, pours kept as planes) + a no-track rule area on F.Cu over
#      the middle band between the LED pad rows (the +12V path and the decoupling caps), so the autorouter keeps it whole and
#      crosses it on B.Cu (vias stay allowed: a via-keepout is global in Freerouting); Specctra DSN export
#   2. Freerouting 2.5 headless (-de / -do / -mp), session file .ses
#   3. the session is imported into the export copy, the rule area is removed, the pours are refilled, the board is saved
import os, sys, subprocess, time
import pcbnew

src, work, out = sys.argv[1], sys.argv[2], sys.argv[3]
passes = sys.argv[4] if len(sys.argv) > 4 else '40'
JAVA = r"C:\Program Files\Eclipse Adoptium\jdk-25.0.3.9-hotspot\bin\java.exe"
JAR = os.path.join(os.environ['LOCALAPPDATA'], 'konnect', 'freerouting-2.5.0.jar')
mm = pcbnew.FromMM
os.makedirs(work, exist_ok=True)
base = os.path.splitext(os.path.basename(out))[0]
dsn, ses, log = (os.path.join(work, base + e) for e in ('.dsn', '.ses', '.log'))

b = pcbnew.LoadBoard(src)
SPINE_KEEP = (8.6, 12.3)                                           # between the inner pad rows of the LEDs
L = b.GetBoardEdgesBoundingBox().GetWidth() / 1e6
RAS = []
for x0, x1 in ((0.5, L - 0.5),):
    ra = pcbnew.ZONE(b); ra.SetIsRuleArea(True); ra.SetLayer(pcbnew.F_Cu); ra.SetZoneName('SPINE_KEEP')
    ra.SetDoNotAllowTracks(True); ra.SetDoNotAllowVias(False); ra.SetDoNotAllowPads(False); ra.SetDoNotAllowZoneFills(False); ra.SetDoNotAllowFootprints(False)
    o = ra.Outline(); o.NewOutline()
    for x, y in ((x0, SPINE_KEEP[0]), (x1, SPINE_KEEP[0]), (x1, SPINE_KEEP[1]), (x0, SPINE_KEEP[1])): o.Append(mm(x), mm(y))
    b.Add(ra); RAS.append(ra)
LIP = 3.3                                                          # the lips cover 3.1 mm of each long edge of the LED face: no
for y0, y1 in ((0.35, LIP), (20.9 - LIP, 20.9 - 0.35)):            # autorouter track on F.Cu there, and no via (a via keep-out is global)
    ra = pcbnew.ZONE(b); ra.SetIsRuleArea(True); ra.SetLayer(pcbnew.F_Cu); ra.SetZoneName('LIP_KEEP')
    ra.SetDoNotAllowTracks(True); ra.SetDoNotAllowVias(True); ra.SetDoNotAllowPads(False); ra.SetDoNotAllowZoneFills(False); ra.SetDoNotAllowFootprints(False)
    o = ra.Outline(); o.NewOutline()
    for x, y in ((0.5, y0), (L - 0.5, y0), (L - 0.5, y1), (0.5, y1)): o.Append(mm(x), mm(y))
    b.Add(ra); RAS.append(ra)
print('locked (scripted power copper)', sum(1 for t in b.GetTracks() if t.IsLocked()), 'free', sum(1 for t in b.GetTracks() if not t.IsLocked()))   # a routed input = incremental pass
edges = [d for d in b.GetDrawings() if d.GetLayer() == pcbnew.Edge_Cuts]       # outline inset by 0.15 mm in the export: Freerouting's
for d in edges: b.Remove(d)                                                   # 0.2 mm boundary clearance then meets the 0.5 mm edge rule
W = 20.9
box = pcbnew.PCB_SHAPE(b); box.SetShape(pcbnew.SHAPE_T_RECT); box.SetLayer(pcbnew.Edge_Cuts); box.SetWidth(mm(0.05))
box.SetStart(pcbnew.VECTOR2I(mm(0.35), mm(0.35))); box.SetEnd(pcbnew.VECTOR2I(mm(L - 0.35), mm(W - 0.35))); b.Add(box)
# the GND pour is left out of the export: the B.Cu signals would cut it into islands, so Freerouting routes GND like a signal
# (every GND pad and via joined by tracks); the pour is filled over the result afterwards
gz = [z for z in b.Zones() if not z.GetIsRuleArea() and z.GetNetname() == 'GND' and not os.environ.get('KEEP_GND')]   # KEEP_GND=1: GND exported as a plane
for z in gz: b.Remove(z)
print('export', pcbnew.ExportSpecctraDSN(b, dsn), dsn)

t0 = time.time()
with open(log, 'w') as lf:
    r = subprocess.run([JAVA, '-jar', JAR, '-de', dsn, '-do', ses, '--router.autorouter.max_passes=' + passes] + (['-is', os.environ['FR_IS']] if os.environ.get('FR_IS') else []) + ['-l', 'en', '--gui.enabled=false'],
                       stdout=lf, stderr=subprocess.STDOUT, timeout=3600,
                       env=dict(os.environ, FREEROUTING__ROUTER__FANOUT__ENABLED='false', FREEROUTING__ROUTER__AUTOMATIC_NECKDOWN='false'))   # no fanout, no neck-down (no CLI flags)
print('freerouting exit', r.returncode, 'in %.0f s' % (time.time() - t0), 'ses', os.path.exists(ses))
if not os.path.exists(ses): raise SystemExit('no session file, see ' + log)

n0 = len(b.GetTracks())
ok = pcbnew.ImportSpecctraSES(b, ses)
tr = list(b.GetTracks())
print('import', ok, 'tracks+vias before', n0, 'after', len(tr), 'vias', sum(1 for t in tr if t.GetClass() == 'PCB_VIA'))
for ra in RAS: b.Remove(ra)
b.Remove(box)
for z in gz: b.Add(z)
for d in edges: b.Add(d)
pcbnew.ZONE_FILLER(b).Fill(b.Zones())
pcbnew.SaveBoard(out, b)
print('saved', out)
