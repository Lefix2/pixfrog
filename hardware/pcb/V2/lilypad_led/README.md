# pixfrog lilypad LED — carte de ligne d'une barre LED (rev A1, 2026-11)

Carte logée au fond du profilé LINEA20, sous la première barrette LED (`../led_strip/` dans le dépôt). Elle laisse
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
| J1 (IN), J3 (OUT) | Bouts de carte, câble soudé | 48V et GND : fils de 2 mm² à plat sur pastilles 8 × 4,5 mm à grille de vias ; A, B ; SH (drain du blindage) ; vis M3 vers le profilé ; deux trous pour un collier sur la gaine |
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

## Bibliothèques

`lib/pixfrog_lilypad.kicad_sym` et `lib/pixfrog_lilypad.pretty` (les quatre empreintes propres au projet),
référencées par `${KIPRJMOD}/lib/...`. Les modèles 3D des composants (`lib/easyeda.3dshapes/`, 68 fichiers
STEP nommés par leur code LCSC, 93 Mo) ne sont pas versionnés : sans eux la carte s'ouvre et se fabrique
normalement, seule la vue 3D est incomplète. U12 garde le modèle générique de KiCad ; le trou H1, les bouts
de carte J1 et J3 et les pastilles de test n'ont pas de modèle.

## État au 2026-11-11

- Schéma : ERC 0 erreur, 0 avertissement.
- Carte : DRC 0 erreur, 0 liaison non connectée. Avertissements : chevauchement de sérigraphie Q3 / Q4 ;
  deux exclusions (empreinte mixte de J5, sérigraphie de C50).
- Parité schéma / carte : 10 écarts connus. Sept noms courts de pastilles de test saisis sur la carte
  seulement (le schéma dit 48V_A, 48V_PROT, +3V3, DBG_RX, DBG_TX, SWCLK, SWDIO) ; trois filtres d'empreinte
  de symbole (U6, Q3, Q4).
- Références LCSC : toutes les pièces à monter en ont une, dans les trois variantes (vérifié dans la base
  JLCPCB du 2026-11-11, 68 codes sur la carte, tous présents). Deux stocks faibles ce jour-là : C61 à C64
  (C2170849, KEMET à terminaison souple, 26 pièces soit 6 cartes ; repli à terminaison standard C107202) et
  U12 (C547575, 19 pièces ; même boîtier et même brochage : C547569, 74HCT2G17GW-Q100H).
