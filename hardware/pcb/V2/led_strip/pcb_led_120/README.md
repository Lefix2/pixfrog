# pixfrog pcb_led_120 — barrette LED 120 px/m (rev A, 2026-11-11)

PCB LED du profilé LINEA20 : **249,75 × 20,9 × 1,0 mm**, quatre cartes par mètre, deux rangées de
30 WS2815B (12 V, 5050, double signal DIN/BIN) à 8 mm l'une de l'autre, au pas de 8,333 mm,
pilotées deux à deux (30 pixels par carte). LED face au diffuseur avec un 100 nF par LED entre les deux rangées, **au dos les
connecteurs et le condensateur de 10 µF**. Projet frère : `pcb_led_60/` (60 px/m).

Générateurs (`common/gen/`) :
- `design_pcb_led.py` : composants et nets, appliqués au schéma via Konnect (`build.py`) ;
- `layout_pcb_led.py 120 pixfrog_pcb_led_120.net out.kicad_pcb` : placement, +12V, chaînes de
  données, voies BIN, sortie OUT, plans (moteur KiCad), puis les liaisons D0 / B0
  de l'entrée reprises de `in_routes_120.json` : la carte sort routée ;
- `route_pcb_led.py` : Freerouting, seulement si `in_routes_120.json` est supprimé pour refaire D0 / B0 ;
- `attach_models.py` puis `fix_models_pcb_led.py` : modèles 3D ;
- `fab_pcb_led.py pcb_led_120/pixfrog_pcb_led_120.kicad_pcb pcb_led_120/fab` : fabrication ;
- `panel_pcb_led.py pcb_led_120/pixfrog_pcb_led_120.kicad_pcb 4` : panneau de production JLCPCB, 4 × (A, B, B, C),
  avec ses fichiers (voir « Panneau de production » dans le README du dossier parent).

## Choix de conception

- Deux projets séparés (60 et 120 px/m) au lieu d'une carte à deux peuplements : plus de ponts
  0 Ω ni de sélecteurs, toutes les pièces sont montées.
- Au dos : IN (J1), FEED (J3), OUT (J2) et le condensateur de 10 µF (C61), entre IN et FEED.
- FEED : JST **PH** 6P couché CMS (S6B-PH-SM4-TB, C265405), à droite de IN, **ouverture vers
  l'intérieur de la carte** (le cordon se branche par la droite, sans buter contre le mâle IN),
  broche 1 vers le bord haut. Le XH 6P couché (S6B-XH-SM4-TB) fait 20,7 mm sur ses pastilles et
  ne passe pas entre les picots du profilé (18,5 mm libres) ; le PH fait 15,9 mm.

## Connecteurs (au dos)

| Position depuis le bord haut | 1 | 2 | 3 | 4 | 5 | 6 |
|---|---|---|---|---|---|---|
| Signal | +12V | +12V | DATA | BI | GND | GND |
| IN (J1, mâle 1×6 coudé 2,54, C46061679) et FEED (J3) | 1 | 2 | 3 | 4 | 5 | 6 |
| OUT (J2, femelle 1×6 coudée 2,54, C46061770) | 6 | 5 | 4 | 3 | 2 | 1 |

Nets de données : `D<pixel>_<rangée>` = DO de la LED du pixel, rangée 1 (A, en haut) ou 2 (B) : U1 → D1_1,
U2 → D1_2, U3 → D2_1… ; `D0` = DATA et `B0` = BI à l'entrée. OUT.4 = D30_1 (DO de la dernière LED de la
rangée A), OUT.3 = D29_1 (son DIN : BI de la carte suivante, deux pixels en arrière).

## Alimentation et condensateurs

F.Cu : plan +12V entre y 3,5 et 17,4 mm (rien de +12V sous les lèvres du profilé, qui recouvrent 3,1 mm de chaque
grand bord). B.Cu : plan GND entre y 1,2 et 19,7 mm (les appuis du profilé portent sur 0,95 mm de chaque bord), un
via par LED et par 100 nF. Vias +12V : quatre à IN, trois à FEED, quatre à OUT (`P12_VIAS` dans
`layout_pcb_led.py`), reliés au dos aux pastilles +12V des connecteurs.

- **100 nF** (0603), un par LED sur sa broche VCC, côté LED dans la bande entre les deux rangées : celui de la
  rangée A à droite de l'axe de la LED, celui de la rangée B à gauche. Trois d'entre eux (C1, C3, C4) n'ont pas
  de via de masse propre, la place au dos étant prise par D0, B0 et l'embase FEED : leur masse rejoint par une
  piste F.Cu le via d'un voisin.
- **10 µF** (C61, 1210), seul condensateur du dos : debout entre les embases IN et FEED, pastille 1 sur la liaison
  +12V des deux embases, pastille 2 dans le plan de masse à côté des broches 5 et 6 de IN. D0 et B0 passent d'une
  embase à l'autre sous son corps, entre ses pastilles.
- **Embase FEED** décalée de 1,3 mm vers la droite par rapport au premier tracé (pastilles de x 11,9 à 15,4 mm,
  corps jusqu'à x 21,7 mm) : c'est ce qui donne les 2,8 mm nécessaires à C61. À reporter dans l'assemblage Fusion.
- Section du plan +12V : 3,4 mm au plus étroit de chaque pas de LED, 2,1 mm sur 1,5 mm au droit de FEED, 7,9 mm en médiane ;
  résistance estimée d'un bout à l'autre 18 mΩ en 1 oz.
- Section du plan GND : 6,6 mm au plus étroit, 17,2 mm en médiane ; 8 mΩ.

## État

- Schéma : ERC 0 erreur / 0 avertissement ; netlist `pixfrog_pcb_led_120.net`.
- PCB `pixfrog_pcb_led_120.kicad_pcb` : routé, **DRC 0 erreur, 0 liaison manquante, parité schéma 0**
  (`drc.json`). Les avertissements `lib_footprint_mismatch` sont voulus (sérigraphie retirée sur les LED et les
  condensateurs, cours redessinées, modèles 3D des connecteurs remplacés).
- Règles (`.kicad_pro`) : isolement 0,2, piste 0,25 (min 0,2), via 0,6 / 0,3 (min 0,5 / 0,3), cuivre-bord 0,5.
- Modèles 3D : modèles JLCPCB/EasyEDA de chaque code LCSC (`common/lib/easyeda.3dshapes`) ; STEP
  `pixfrog_pcb_led_120.step` régénéré le 2026-11-11. `render_in_bot.png` date d'avant le passage de C61 au dos.
- Fabrication : `../common/gen/fab_pcb_led.py` écrit `fab/` (gerbers, perçage, `-pos.csv` et `-bom.csv` JLCPCB,
  124 pièces : 120 dessus, 4 dessous) ; ce dossier n'est pas versionné.
- Rien n'est commandé ni mesuré.
