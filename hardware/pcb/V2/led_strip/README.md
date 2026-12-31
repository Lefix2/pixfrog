# pixfrog pcb_led — barrettes LED du profilé LINEA20 (rev A, 2026-11-11)

Deux PCB LED de **249,75 × 20,9 × 1,0 mm** (quatre cartes par mètre, 1 mm de marge de montage par mètre),
deux rangées de WS2815B (12 V, double signal DIN/BIN) à 8 mm l'une de l'autre, pilotées deux à deux.
LED face au diffuseur avec un 100 nF par LED entre les deux rangées, **au dos les connecteurs et le condensateur
de 10 µF**. KiCad 10.
Rien n'a encore été fabriqué : la révision est A.

LED : **WS2815B-V1 à face blanche** (C5446699) depuis le 2026-12-22, à la place de la WS2815B-B-V1 à face noire
(C22371536) : mêmes broches, mêmes plages. JLCPCB la dessine à l'envers de l'empreinte KiCad : le champ
`FT Rotation Offset` = 180 de chaque LED la remet dans le bon sens, sans lui elle serait montée GND sur le +12 V.

| Dossier | Densité | LED | État |
|---|---|---|---|
| `pcb_led_120/` | 120 px/m | 2 × 30 au pas de 8,333 mm | schéma ERC 0/0, PCB routé DRC 0/0, parité 0 |
| `pcb_led_60/` | 60 px/m | 2 × 15 au pas de 16,667 mm | idem |
| `common/lib/` | — | librairie `pixfrog_lilypad` (symboles, empreintes) et les six modèles 3D JLCPCB utilisés | — |
| `common/gen/` | — | générateurs (schéma via Konnect, PCB via le python de KiCad) | — |

Chaque projet a son README (connecteurs, nets, alimentation, état, pipeline).

## Connecteurs (au dos)

| Position depuis le bord haut | 1 | 2 | 3 | 4 | 5 | 6 |
|---|---|---|---|---|---|---|
| Signal | +12V | +12V | DATA | BI | GND | GND |
| IN (J1, mâle 1×6 coudé CMS 2,54, C46061679), bord gauche | 1 | 2 | 3 | 4 | 5 | 6 |
| FEED (J3, JST PH 6P couché CMS, C265405), à droite de IN, ouvert vers l'intérieur | 1 | 2 | 3 | 4 | 5 | 6 |
| OUT (J2, femelle 1×6 coudée CMS 2,54, C46061770), bord droit | 6 | 5 | 4 | 3 | 2 | 1 |

La première barrette est alimentée par la lilypad (cordon PHR-6 1:1 dans FEED) ; les suivantes par le
chaînage IN/OUT.

## Courants (12 V, cuivre 1 oz supposé)

- FEED : 2 contacts × 2 A = **4 A** ; traversée IN/OUT : 2 contacts × 3 A et quatre vias +12V à chaque bout
  (0,8/0,4 et 0,6/0,3).
- Plan +12V (côté LED, à 3,5 mm de chaque grand bord) : 3,4 mm de cuivre au plus étroit de chaque pas de LED
  (2,1 mm sur 1,5 mm au droit de FEED sur la 120, 3,2 mm au droit de IN sur la 60), médiane 7,9 mm sur la 120 et
  11,3 mm sur la 60 ; résistance estimée d'un bout à l'autre 18 et 14 mΩ. Besoin : 3,6 A par mètre de 120 px/m au
  blanc plein.
- Plan GND (dos, à 1,2 mm de chaque grand bord) : 5,8 mm au plus étroit, 17 mm en médiane, 8 mΩ.
- Consommation ≤ 15 mA par LED : 0,9 A par carte 120, 0,45 A par carte 60.

## Panneau de production (JLCPCB)

Une barre d'un mètre prend quatre cartes identiques, qui ne diffèrent que par les connecteurs montés :

| Variante | Place dans la barre | Montés | Non monté |
|---|---|---|---|
| A | première carte | OUT (J2), FEED (J3) | IN (J1) |
| B | les deux du milieu | IN (J1), OUT (J2) | FEED (J3) |
| C | dernière carte | IN (J1) | OUT (J2), FEED (J3) |

`common/gen/panel_pcb_led.py <carte> [X]` (python de KiCad) fabrique un panneau de X jeux (A, B, B, C), 4 par défaut,
et l'écrit avec ses fichiers de production dans `<projet>/fab/panel_<X>xABBC/` (non versionné) : le panneau
`.kicad_pcb`, l'archive des gerbers, la nomenclature et les positions. Ces fichiers sortent du code du plugin
Fabrication Toolkit, avec les réglages du projet : même format et mêmes rotations que l'export d'une carte seule.
La carte du projet est seulement lue.

- Cartes empilées sur leur grand côté, sans espace, séparées au V-cut ; deux rails de 5 mm en haut et en bas, avec
  quatre trous d'outillage de 2 mm et trois mires de 1 mm sur chaque face. Les petits bords, où dépassent IN et OUT,
  restent libres.
- JLCPCB ne lit les V-cuts que dans le gerber de contour. Dans le panneau `.kicad_pcb`, les traits sont sur la couche
  User.1 et Edge.Cuts ne porte que le rectangle extérieur : le DRC et la vue 3D restent valables. L'outil les trace
  dans le gerber de contour avec la même ouverture que le contour, et la mention « V-CUT » à droite de chaque trait.
  Un export refait depuis KiCad avec le plugin (option « User.1 », écrite dans le fichier d'options posé à côté du
  panneau) les y met aussi, mais comme de simples graphismes : l'archive à envoyer est celle de l'outil.
- Repères `<repère>_<carte>` (`J2_01`… `J2_16`), carte 01 du côté du rail qui porte la légende ; un connecteur non
  monté est marqué « ne pas monter » et absent de la nomenclature et des positions. Sa pâte à braser est gardée,
  sauf avec `--no-paste-dnp`.
- 4 jeux : 16 cartes, 249,75 × 344,4 mm ; 2 jeux : 8 cartes, 249,75 × 177,2 mm. JLCPCB publie 250 × 250 mm au plus
  pour un panneau assemblé (475 × 475 mm pour le V-cut seul) : le panneau de 4 jeux est à faire confirmer avant commande.
- Tolérance de contour d'un bord au V-cut chez JLCPCB : ± 0,4 mm, contre ± 0,2 mm pour un bord fraisé. Les deux grands
  bords de chaque carte sont des bords de V-cut.
- Commande : « Panel by Customer », assemblage Standard sur les deux faces, nomenclature et positions données pour
  le panneau entier (ne pas les faire répéter par JLCPCB), avec une remarque disant que la population diffère d'une
  carte à l'autre.

L'outil contrôle chaque sortie : toute position du panneau est celle de la carte seule décalée du pas des cartes, et
la nomenclature liste exactement les mêmes pièces. Contrôlé le 2026-11-15 sur la 120 en 4 jeux : DRC du panneau
0 erreur, 0 liaison manquante ; 1964 poses (16 × 124 moins 20 connecteurs) ; cuivre, pâte et perçages égaux à 16 fois
ceux de la carte seule. Rien n'est commandé.

## Historique

Projets développés dans une copie de travail Windows (`Documents/dev/pixfrog/lilypad/`) puis déplacés ici
le 2026-11-01. Les tables de librairies sont relatives (`${KIPRJMOD}/../common/lib/...`).
Les fichiers de fabrication (gerbers, perçage, nomenclature, positions) et les exports STEP ne sont pas
versionnés : `common/gen/fab_pcb_led.py` les écrit dans le dossier `fab/` de chaque projet.

2026-11-11, rev A (les lettres B à F étaient des étapes de travail, aucune carte n'a été produite) :

- le plan +12V ne passe plus sous les lèvres du profilé (retrait de 3,5 mm le long des grands bords côté LED) et le
  plan GND ne passe plus sur ses appuis (retrait de 1,2 mm au dos) ;
- un 100 nF par LED, côté LED entre les deux rangées, y compris pour le dernier pixel de la 120 (C59, C60, ajoutés
  au schéma) ;
- le condensateur de 10 µF (C61) est seul au dos avec les connecteurs, debout entre les embases IN et FEED ; l'embase
  FEED de la 120 est décalée de 1,3 mm vers la droite pour lui faire la place (la 60 est inchangée) ;
- les liaisons D0 / B0 de l'entrée sont conservées en données (`common/gen/in_routes_*.json`) : le résultat de
  Freerouting, avec le passage entre les deux embases redessiné à la main sous C61. `layout_pcb_led.py` sort
  maintenant les cartes entièrement routées.

Un essai avec tous les condensateurs au dos a été fait puis abandonné le même jour (commit `a3b66f6`) : les LED
placées au-dessus des embases se retrouvaient à 15 mm et plus de leur condensateur.

`drc.json` et netlists régénérés ; DRC 0 erreur, 0 liaison manquante, parité 0 sur les deux cartes.
