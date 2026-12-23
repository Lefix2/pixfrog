"""Nomenclature de la carte pixfrog lilypad LED (rev A1), par variante de tension du ruban.
Lit le schema avec kicad-cli (aucun fichier KiCad n'est modifie) et ecrit, a cote de ce script :
  nomenclature_variantes.csv   une ligne par article, avec les trois variantes en colonnes (separateur ';', pour Excel)
  bom_jlc_12V4A.csv, bom_jlc_5V8A.csv, bom_jlc_24V2A.csv   au format JLCPCB (Comment, Designator, Footprint, LCSC Part #)
usage : python nomenclature.py            (python 3, bibliotheque standard seulement)
"""
import csv, os, re, subprocess, sys, tempfile, collections
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "pixfrog_lilypad_led.kicad_sch")
KICAD_CLI = r"C:\Program Files\KiCad\10.0\bin\kicad-cli.exe"
VARIANTS = ["12V4A", "5V8A", "24V2A"]

# Ce qui change d'une variante a l'autre : repere -> variante -> (valeur, LCSC) ou None = non monte.
# Source : champs POP du schema (feuille F) ; references LCSC verifiees le 2026-11-11 dans la base JLCPCB du jour.
SAME = lambda v, l: {k: (v, l) for k in VARIANTS}
OVERRIDE = {
    "L2":  {"12V4A": ("22uH SRP1265A-220M", "C2041465"), "5V8A": ("4.7uH SRP1265A-4R7M", "C780205"), "24V2A": ("47uH SRP1265A-470M", "C840530")},
    "R61": {"12V4A": ("8mR 1% 1W", "C7420012"), "5V8A": ("5mR 1% 1W", "C7419996"), "24V2A": ("15mR 1% 1W", "C393096")},
    "R53": {"12V4A": ("49.9k", "C23184"), "5V8A": ("24.9k 1%", "C25962"), "24V2A": None},
    "R54": {"12V4A": None, "5V8A": None, "24V2A": ("287k 1%", "C22972")},
    "R55": {"12V4A": None, "5V8A": None, "24V2A": ("10k", "C25804")},
    "R56": {"12V4A": None, "5V8A": None, "24V2A": ("0R", "C21189")},
    "R57": {"12V4A": ("0R", "C21189"), "5V8A": ("0R", "C21189"), "24V2A": None},
}
NOTE = {
    "L2": "self du buck : meme serie Bourns SRP1265A, meme empreinte",
    "R61": "shunt du buck (seuil 60 mV) : 8 mR = 7,5 A crete, 5 mR = 12 A, 15 mR = 4 A. 15 mR : TA-I RLM12FTCMR015 (une autre serie que les 5 et 8 mR, FOJAN FRM121WF, qui n'existe pas en 15 mR chez JLCPCB)",
    "R53": "selection de la sortie fixe du LM5148 : 49,9k = 12 V, 24,9k = 5 V, absent = pont R54/R55",
    "R54": "pont de contre-reaction 24 V (haut)",
    "R55": "pont de contre-reaction 24 V (bas)",
    "R56": "VCCX a la masse : 24 V seulement",
    "R57": "VCCX sur 5V_BUF : 12 V et 5 V",
    "C61": "blindage vers profile : X7R 630 V mini. YAGEO CC1206KKX7RZBB223 (630 V, terminaison standard), retenu le 2026-11-15. Une terminaison souple serait mieux ici : KEMET C1206X223KDRACTU (C2170849, 1 kV), 26 en stock JLCPCB ce jour-la, soit 6 cartes",
    "R68": "fuite blindage vers profile, 2 x 510k en serie : 1206, 200 V mini chacun. YAGEO RC1206FR-07510KL",
    "C2": "option RC masse-blindage", "R3": "option RC masse-blindage",
    "U12": "entrees a hysteresis et seuils TTL ; retenu le 2026-12-23 (448 en stock JLCPCB) a la place du 74HCT2G17GW-Q100H (C547569, SOT363), epuise : meme circuit, memes broches, boitier SOT457. Pas de 74LVC2G17 : seuil haut trop eleve pour du 3,3 V",
    "Q3": "remplace le 2026-12-23 le BSC0805LS (C534374), arrete par Infineon et epuise chez JLCPCB ; remplacant designe par Infineon, memes broches et meme empreinte",
    "D11": "TVS RS-485 : non monte (le THVD2450 tient +/-70 V, un SM712 de 13 V annulerait cette tenue)",
    "C55": "option : second condensateur de tete", "C56": "option : amortisseur du noeud SW", "R62": "option : amortisseur du noeud SW",
    "R49": "option : PFM a la masse (FPWM)",
    "J7": "2 contacts JST PH de 2 A pour VSTRIP : 4 A au plus, donc la variante 5 V 8 A ne peut pas sortir 8 A par ce connecteur",
}
NOTE.update({"Q4": NOTE["Q3"], "C62": NOTE["C61"], "C63": NOTE["C61"], "C64": NOTE["C61"], "R69": NOTE["R68"], "D12": NOTE["D11"]})

def export():
    out = os.path.join(tempfile.gettempdir(), "lilypad_led_bom_raw.csv")
    # ${DNP} = attribut KiCad « ne pas monter » (kicad-cli le fusionne avec un champ nomme DNP : une seule colonne)
    cmd = [KICAD_CLI, "sch", "export", "bom", "--fields", "Reference,Value,Footprint,LCSC,${DNP},POP", "--labels", "Reference,Value,Footprint,LCSC,DNPattr,POP",
           "--field-delimiter", ";", "--string-delimiter", '"', "-o", out, ROOT]
    subprocess.run(cmd, check=True, capture_output=True)
    with open(out, encoding="utf-8") as f: return list(csv.DictReader(f, delimiter=";"))
def refkey(r):
    m = re.match(r"([A-Za-z]+)(\d+)", r); return (m.group(1), int(m.group(2)))
def nopart(r):
    """reperes sans composant a acheter : pastilles de test, trous, bouts de carte"""
    return r["Reference"].startswith("TP") or r["Reference"].startswith("H") or r["POP"].startswith("no part")

rows = sorted(export(), key=lambda r: refkey(r["Reference"]))
parts = [r for r in rows if not nopart(r)]
fitted = {v: [] for v in VARIANTS}                       # variante -> [(repere, valeur, empreinte, lcsc)]
never = []                                                # non montes dans toutes les variantes
for r in parts:
    ref = r["Reference"]; fp = r["Footprint"].split(":")[-1]
    if ref in OVERRIDE:
        for v in VARIANTS:
            o = OVERRIDE[ref][v]
            if o is not None: fitted[v].append((ref, o[0], fp, o[1]))
        continue
    if r["DNPattr"].strip(): never.append((ref, r["Value"], fp, r["LCSC"])); continue      # attribut KiCad « ne pas monter »
    for v in VARIANTS: fitted[v].append((ref, r["Value"], fp, r["LCSC"]))

# ---------------------------------------------------------------- fichiers JLCPCB
for v in VARIANTS:
    groups = collections.OrderedDict()
    for ref, val, fp, lcsc in fitted[v]: groups.setdefault((val, fp, lcsc), []).append(ref)
    with open(os.path.join(HERE, "bom_jlc_%s.csv" % v), "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f); w.writerow(["Comment", "Designator", "Footprint", "LCSC Part #"])
        for (val, fp, lcsc), refs in groups.items(): w.writerow([val, ",".join(refs), fp, lcsc])
    missing = sorted({ref for ref, val, fp, lcsc in fitted[v] if not lcsc}, key=refkey)
    print("%-6s : %3d composants montes, %2d lignes, sans reference LCSC : %s" % (v, len(fitted[v]), len(groups), " ".join(missing) or "aucun"))

# ---------------------------------------------------------------- tableau des variantes
where = collections.defaultdict(set)                      # (repere, valeur, empreinte, lcsc) -> variantes ou il est monte
for v in VARIANTS:
    for item in fitted[v]: where[item].add(v)
table = collections.OrderedDict()                         # (valeur, empreinte, lcsc, variantes) -> {variante: [reperes]}
for v in VARIANTS:                                        # un repere qui depend de la variante n'est jamais fondu avec les communs
    for item in fitted[v]:
        ref, val, fp, lcsc = item
        table.setdefault((val, fp, lcsc, tuple(x for x in VARIANTS if x in where[item])), {}).setdefault(v, []).append(ref)
def line_refs(d): return sorted({r for refs in d.values() for r in refs}, key=refkey)
with open(os.path.join(HERE, "nomenclature_variantes.csv"), "w", newline="", encoding="utf-8-sig") as f:
    w = csv.writer(f, delimiter=";")
    w.writerow(["pixfrog lilypad LED rev A1 - nomenclature par variante (quantites par carte ; vide = non monte)"])
    w.writerow(["Reperes", "Valeur", "Empreinte", "LCSC"] + VARIANTS + ["Remarque"])
    common = [(k, d) for k, d in table.items() if len(k[3]) == len(VARIANTS)]
    varying = [(k, d) for k, d in table.items() if len(k[3]) != len(VARIANTS)]
    for title, block in (("Selon la variante", sorted(varying, key=lambda kd: refkey(line_refs(kd[1])[0]))), ("Communs aux trois variantes", common)):
        w.writerow([title])
        for (val, fp, lcsc, _), d in block:
            refs = line_refs(d); notes = []
            for r in refs:
                if r in NOTE and NOTE[r] not in notes: notes.append(NOTE[r])
            w.writerow([" ".join(refs), val, fp, lcsc if lcsc else "a choisir"] + [len(d[v]) if v in d else "" for v in VARIANTS] + [" / ".join(notes)])
    w.writerow(["Non montes dans les trois variantes (empreintes d'option)"])
    for ref, val, fp, lcsc in never: w.writerow([ref, val, fp, lcsc, "", "", "", NOTE.get(ref, "")])
    # depuis le 2026-11-15 ces symboles sont « exclus de la nomenclature » dans le schema : kicad-cli ne les sort plus
    w.writerow(["Sans composant (rien a acheter) : " + (" ".join(r["Reference"] for r in rows if nopart(r))
                                                        or "le trou H1, les bouts de carte J1 et J3, les pastilles de test TP1 a TP10 (exclus de la nomenclature dans le schema)")])
print("non montes partout :", " ".join(r[0] for r in never))
print("sans composant     :", " ".join(r["Reference"] for r in rows if nopart(r)) or "(exclus de la nomenclature dans le schema)")
print("ecrit dans", HERE)
