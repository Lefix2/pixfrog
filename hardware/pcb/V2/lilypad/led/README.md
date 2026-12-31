# pixfrog lilypad LED — carte de ligne d'une barre LED (rev A1, 2026-11)

Carte logée au fond du profilé LINEA20, sous la première barrette LED (`../../led_strip/` dans le dépôt). Elle laisse
passer le bus 48 V et le RS-485 d'une barre à la suivante, et alimente et pilote le ruban de sa barre.
KiCad 10.

- **Carte** : 230,5 × 20,6 × 1,6 mm, 4 couches, tous les composants dessus.
  F.Cu signaux et plan de masse, In1 masse, In2 bus 48 V, B.Cu lignes lentes et masse.
- **Cuivre interne à commander en 1 oz** : In2 porte le courant de toute la ligne (8 A).
- **Schéma** : A bus 48 V, B protection et mesure, C alimentation logique (LM5164), D RP2040,
  E RS-485 (2 × THVD2450), F buck du ruban (LM5148), G sortie ruban.

## Raccordements

| Repère | Rôle | Détail |
|---|---|---|
| J1 (IN), J3 (OUT) | Bouts de carte, câble soudé | 48V et GND : fils de 2 mm² à plat sur pastilles 8 × 4,5 mm à grille de vias ; D+, D− (la paire RS-485 : D+ est la broche A des THVD2450, D− leur broche B) ; SH (drain du blindage) ; vis M3 vers le profilé ; deux trous pour un collier sur la gaine |
| J7 (FEED) | Vers la barrette LED | JST PH 6 voies couché, cordon PHR-6 1:1 : 1, 2 = VSTRIP ; 3 = DATA ; 4 = BI (tenu bas) ou CLK ; 5, 6 = GND |
| J5 | USB-C vertical | Programmation et debug du RP2040 |
| TP1…TP10 | Pastilles de test | 48V, 48P, 3V3, VSTRIP, GND, CLK, DIO, RUN, TX, RX |

RP2040 : port amont sur GPIO24 (TX), 25 (RX), 23 (DE) ; port aval sur GPIO0 (TX), 1 (RX), 2 (DE).

## Variantes et nomenclature

Le schéma est dessiné pour la variante **12 V 4 A**. Les variantes 5 V 8 A et 24 V 2 A changent L2, R61,
R53 à R57 : voir `nomenclature/nomenclature_variantes.csv`. `nomenclature/nomenclature.py` l'écrit, avec
les trois `bom_jlc_*.csv` au format JLCPCB, qui ne sont pas versionnés (comme tous les fichiers de fabrication).

Onze composants portent l'attribut « ne pas monter » : C2, R3 (RC masse-blindage), D11, D12 (TVS RS-485),
C55, C56, R62, R49 (options du buck), R54, R55, R56 (variante 24 V). L'option « EXCLUDE DNP » du
Fabrication Toolkit est activée.

## Assemblage chez JLCPCB (vérifié le 2026-11-15)

Les fichiers de fabrication sortent du plugin Fabrication Toolkit de KiCad (dossier `production/`, non versionné).
Tous les composants sont sur le dessus.

**Rotations.** JLCPCB dessine certaines pièces dans un autre sens que KiCad. Le plugin corrige les boîtiers
courants ; dix pièces portent en plus un champ `FT Rotation Offset`, des degrés ajoutés à leur angle dans le
fichier de positions :

| Pièces | Décalage | Sans lui |
|---|---|---|
| U5 (RP2040) | 270 | posé un quart de tour à côté : les pastilles coïncident, pas les broches |
| U10 (LM5148), U3 (LM5164), Q3, Q4 (ISC0805NLS) | 270 | un quart de tour à côté, hors des pastilles |
| U4 (AP2112K), U7 (USBLC6-2SC6), U12 (74HCT2G17GV) | 90 | un quart de tour à côté, hors des pastilles |
| C50, C55 (22 µF 100 V) | 180 | posé à l'envers, le + sur la masse |

Q3 et Q4 portent en plus `FT Position Offset` −0.93,0 : l'origine du dessin JLCPCB de l'ISC0805NLS est à 0,93 mm du
centre du boîtier, vers les sources. Sans lui, les deux MOSFET sont posés à côté d'autant.

`../../pixfrog_shield/gen/jlc_check_v2.py` le contrôle sur chaque pastille : il pose chaque empreinte de la
bibliothèque JLCPCB là où le fichier de positions le dit et la compare à la carte. Avec ces champs, les 132 pièces
à code LCSC sont sur leurs pastilles (0,35 mm d'écart au plus) et sur les bonnes broches ; la polarité des diodes,
des LED et du condensateur chimique a été lue sur le nom des broches de l'empreinte JLCPCB.

```sh
# ../easyeda : un fichier <code LCSC>.json par pièce (cache local, non versionné), voir l'en-tête du script
"$KPY" ../../pixfrog_shield/gen/jlc_check_v2.py pixfrog_lilypad_led.kicad_pcb production/positions.csv ../easyeda
```

**Sans composant.** H1, J1, J3 et TP1 à TP10 n'ont rien à poser : leurs symboles sont marqués « exclu de la
nomenclature » et leurs empreintes « exclue des fichiers de position » (cochés à la main dans KiCad, les outils
Konnect ne savent pas le faire). Ils ne sortent dans aucun des deux fichiers.

**Stocks JLCPCB du 2026-11-15.** Tous les codes de la carte et ceux des variantes existent chez JLCPCB. Deux
pièces ont été remplacées ce jour-là faute de stock :

- C61 à C64 : YAGEO CC1206KKX7RZBB223 (C107202, 630 V, terminaison standard, 8 002 pièces) à la place du KEMET
  C1206X223KDRACTU à terminaison souple (C2170849, 26 pièces, soit 6 cartes). La terminaison souple reste
  préférable à cet endroit, près des vis.
- U12 : 74HCT2G17GW-Q100H (C547569, entrées à hystérésis, 71 pièces) à la place du 74HCT2G34GW-Q100H (C547575,
  19 pièces). Changé encore depuis, voir plus bas.

À surveiller : U3 (LM5164DDAR, C477928), 183 pièces contre 1657 le 12 novembre.

**Q3, Q4 changés le 2026-12-23.** L'ISC0805NLS (ISC0805NLSATMA1, C3278703, 505 pièces ce jour-là) prend la place du
BSC0805LS (C534374), arrêté par Infineon et épuisé chez JLCPCB ; c'est le remplaçant qu'Infineon désigne. Mêmes broches,
même empreinte KiCad, 100 V aussi. Résistance maximale de 7,8 mΩ à 10 V (7,0 avant) et de 10,7 mΩ à 4,5 V (8,5 avant),
charge de grille plus faible (13 nC typiques à 4,5 V au lieu de 16).

**U12 changé le 2026-12-23.** Le 74HCT2G17GV (74HCT2G17GV,125, C547566, 448 pièces ce jour-là) prend la place du
74HCT2G17GW-Q100H, épuisé chez JLCPCB. Même circuit de Nexperia, mêmes numéros de broches, mais boîtier plus grand :
SOT457 (2,9 × 1,5 mm) au lieu de SOT363. Empreinte KiCad `SOT-23-6`, pièce décalée de 0,64 et 0,55 mm, pistes voisines
refaites, et via du `5V_BUF` à côté de C58 passé de 0,8 / 0,4 à 0,45 / 0,2 mm, faute de place : il n'alimente que U12
et C59. Ne pas prendre un 74LVC2G17 : sous 5 V son seuil haut peut dépasser les 3,3 V du RP2040.

**Empreinte à comparer à la fiche technique.** R5 (shunt 20 mΩ 3 W, C5375467) : JLCPCB dessine deux plages de
3,6 × 2,5 mm, l'empreinte 2512 de KiCad deux plages de 1,2 × 3,35 mm.

## Bibliothèques

`../lib/pixfrog_lilypad.kicad_sym` et `../lib/pixfrog_lilypad.pretty` : la bibliothèque commune aux cartes
lilypad, référencée par `${KIPRJMOD}/../lib/...`. L'alimentation logique et le RP2040 de cette carte sont la
référence du bloc commun `../core/` (voir `../README.md`). Les modèles 3D des composants (`lib/easyeda.3dshapes/`, 68 fichiers
STEP nommés par leur code LCSC, 93 Mo) ne sont pas versionnés : sans eux la carte s'ouvre et se fabrique
normalement, seule la vue 3D est incomplète. U12 garde le modèle générique de KiCad ; le trou H1, les bouts
de carte J1 et J3 et les pastilles de test n'ont pas de modèle.

## État au 2026-11-20

- La paire RS-485 s'appelle D+ et D− depuis le 2026-11-20, à la place de A et B : équipotentielles `UP_DP`,
  `UP_DM` (amont) et `DN_DP`, `DN_DM` (aval), broches du symbole des bouts de carte, sérigraphie des deux bouts et
  légende du dos. Renommage seul : aucune piste, aucune pastille n'a bougé.
- Schéma : ERC 0 erreur, 0 avertissement.
- Carte : DRC 0 erreur, 0 liaison non connectée. Avertissements : chevauchement de sérigraphie Q3 / Q4 ;
  deux exclusions (empreinte mixte de J5, sérigraphie de C50).
- Parité schéma / carte : 3 écarts connus, les filtres d'empreinte de symbole de U6, Q3 et Q4. Les pastilles
  de test portent dans le schéma le nom court gravé sur la carte (RX, TX, CLK, DIO, 48V, 48P, 3V3) : une mise à
  jour de la carte depuis le schéma ne touche plus à la sérigraphie.
- Références LCSC : toutes les pièces à monter en ont une, dans les trois variantes (base JLCPCB du
  2026-11-15), voir « Assemblage chez JLCPCB ».
