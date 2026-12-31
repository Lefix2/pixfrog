# pixfrog lilypad PWR — carte alimentation d'une ligne de barres (2026-11)

Carte logée avec l'alimentation 48 V d'une sortie du contrôleur, une Mean Well RSP-500-48. Elle reçoit la
liaison RS-485 du contrôleur (XLR3), la répète dans les deux sens, et envoie vers les barres le 48 V protégé et
la liaison (XLR4). KiCad 10. Schéma et carte faits, rien de fabriqué.

- **Schéma** : A raccordements, bus 48 V, terre ; B disjoncteur et mesures ; C alimentation logique
  (LM5164) ; D RP2040 ; E RS-485 (2 × THVD2450). 125 composants, 88 équipotentielles.
- **Carte** : 100 × 40 mm, quatre couches, quatre vis M3. L'alimentation arrive par le haut, le contrôleur par la
  gauche, les barres partent par la droite. Placée et routée par les scripts de `gen/`, voir « La carte ».
- **Même cœur que la carte LED** (`../led/`) : RP2040, flash, quartz, USB-C, alimentation logique, sur les mêmes
  broches. Ce bloc n'est dessiné qu'une fois, dans `../core/` ; la bibliothèque KiCad est commune, dans `../lib/`
  (voir `../README.md`).

## Raccordements

Quatre borniers à vis, un par câble. La puissance passe par des borniers au pas de 5,08 mm (DORABO DB128V, 16 A,
fil jusqu'à 2,5 mm²), les liaisons RS-485 par des borniers au pas de 3,5 mm (DORABO DB125, fil de 0,08 à 1,3 mm²,
donc 0,5 mm² avec ou sans embout). Chaque borne a son nom sur la carte.

La borne 1 d'un bornier est à gauche quand on regarde ses entrées de fil. Partout la borne 1 est le 0 V ou le
blindage ; J2 et J4 sont numérotés comme un XLR, dans l'ordre de la norme DMX512 : 1 = blindage, 2 = D−, 3 = D+.
D+ est la broche A d'un THVD2450, D− sa broche B.

| Repère | Bord | Rôle | Bornes 1, 2, 3 | Vu de dessus | Vers |
|---|---|---|---|---|---|
| J1 (3 bornes, 5,08) | haut | Alimentation 48 V | 0 V · +48 V · terre | terre à gauche, dans le coin ; 0 V à droite | sortie de l'alimentation et sa borne de terre |
| J2 (3 bornes, 3,5) | gauche | RS-485 amont (contrôleur) | blindage · D− · D+ | blindage en haut | XLR3 : broches 1, 2 et 3 |
| J3 (2 bornes, 5,08) | droite | 48 V protégé (barres) | 0 V · +48 V | +48 V en haut | XLR4 : broches 1 et 4 |
| J4 (3 bornes, 3,5) | droite, sous J3 | RS-485 aval (barres) | blindage · D− · D+ | D+ en haut, blindage en bas | XLR4 : corps, broches 2 et 3 |

| Repère | Rôle | |
|---|---|---|
| H1 à H4 | Fixation, aux coins | Quatre vis M3 sur l'équipotentielle de terre, isolée de la masse de la carte |
| J5 | USB-C vertical | Programmation et debug du RP2040, alimente la logique sans le 48 V |
| TP1…TP10 | Pastilles de test | RX, 48V, 48P, GND, TX, 3V3, CLK, DIO, RUN (pas de TP4) |

`gen/layout_pwr.py` refuse de placer la carte si une borne ne porte pas ce que dit ce tableau, ou si D+ n'arrive
pas sur la broche A de son transceiver (`WIRING` dans `gen/geom_pwr.py`).

## Terre et blindages

- **Blindage aval** (câble vers les barres) : c'est ici qu'il est mis à la terre. J4 « SH » → R2 (0 Ω) → terre,
  c'est-à-dire J1 « PE » et les quatre vis H1 à H4.
- **Blindage amont** (câble du contrôleur) : J2 « SH » ne va à la terre que par C1 (10 nF, haute fréquence
  seulement). Ce fil est la broche 1 du XLR3 : côté contrôleur c'est le commun isolé de la sortie (shield V2),
  qui n'est relié à rien d'autre. Deux variantes de montage, sans toucher au cuivre :
  - un 0 Ω à la place de C1 met ce blindage à la terre ici, comme celui de l'aval ;
  - R1 (0 Ω, non monté) le relie au 0 V de la carte : il devient le commun de la liaison RS-485.
- **Masse de la carte** (0 V) : isolée de la terre. C2 et R3, qui les relieraient, ne sont pas montés.

Le bornier amont n'a pas de borne 0 V : sans R1, la liaison avec le contrôleur n'a que ses deux fils D+ et D−, voir
« Points ouverts ».

Deux points de montage :

- dans un coffret métallique, le corps d'une embase XLR touche la tôle, donc la terre. C'est voulu pour le XLR4,
  dont le corps porte le blindage aval. Le corps du XLR3 n'est relié à rien sur la carte ;
- J1 « PE » est une terre de blindage. La mise à la terre de protection du coffret et de l'alimentation se fait
  par le câblage secteur, pas à travers la carte.

## Fonctions

**Disjoncteur (feuille B).** LM5069-2, MOSFET Q1 (Infineon IPB020N10N5LF, 100 V, 2,0 mΩ, D2PAK) et shunt R5
de 6 mΩ. Chiffres tirés de la fiche technique du LM5069 (SNVS452G) :

| Grandeur | Valeur | Réglée par |
|---|---|---|
| Limitation de courant | 8,1 A mini, 9,2 A typique, 10,3 A maxi | R5 (seuil 48,5 / 55 / 61,5 mV) |
| Coupure rapide | vers 17,5 A (13 à 22 A) | R5 (seuil 80 / 105 / 130 mV) |
| Puissance maxi dans Q1 au démarrage et en limitation | environ 52 W sous 48 V | R10 = 33 kΩ (équation 9) |
| Durée admise en limitation | 22 ms, puis coupure et réarmement automatique | C6 = 470 nF |
| Mise en service | au-dessus de 30,4 V, arrêt sous 26,2 V | R7, R8, R9 |
| Surtension | coupure au-dessus de 60,7 V | R7, R8, R9 |

Le démarrage charge les condensateurs des barres à puissance constante : 22 ms suffisent pour environ 1 mF,
0,65 mF avec la marge de 50 % que demande TI. Une carte LED apporte 35,5 µF : dix barres font 0,36 mF, dix-huit
0,64 mF.

**Tenue de Q1.** Au démarrage ou sur un court-circuit, Q1 porte environ 54 V et 1 A (52 W) pendant 22 ms. TI
demande une tenue de 1,3 fois ce besoin (fiche du LM5069, § 9.2.1.2.5). L'IPB020N10N5LF est fait pour ce
régime ; valeurs lues sur son diagramme 3 à 54 V :

| Durée | Boîtier à 25 °C | Boîtier à 85 °C |
|---|---|---|
| 1 ms | 23 A | 12 A |
| 10 ms | 12 A | 6 A |
| continu | 4 A | 2 A |

Même en continu il tient deux fois le besoin. Les deux MOSFET en boîtier 5 × 6 mm de l'étude ne le tenaient pas :
STL90N10F7, 1,2 A à 85 °C sur une courbe extrapolée (sa fiche s'arrête à 1 ms) ; CSD19532Q5B, 0,5 A.

Remplacement possible sur la même empreinte : IPB033N10N5LF (C536498), 7 A pendant 10 ms et 2,5 A en continu à 25 °C. Le
suffixe « LF » compte : l'IPB017N10N5 sans « LF » ne tient que 0,55 A pendant 10 ms.

**Commande.** `PROT_OFF` (GPIO8) : à l'état haut ou en l'air, le 48 V est coupé ; le firmware le met à l'état
bas pour mettre la sortie en service. Une carte non programmée ne sort donc pas de 48 V. `PROT_PG` (GPIO9) passe
à l'état haut quand la sortie est établie. Veille et réarmement passent par `PROT_OFF`.

**Demi-puissance (4 A).** Pas de second seuil matériel : le firmware coupe par `PROT_OFF` d'après la mesure de
courant. Le seuil de 8 A du LM5069 reste la protection.

**Fusibles.** F1, lent, 10 A (2410), en tête de carte : secours si Q1 reste en court-circuit. F2, 630 mA, sur
l'alimentation logique, prise avant le disjoncteur.

**Mesures (ADC du RP2040).** ADC0 : CTN de la carte. ADC1 : tension de sortie. ADC2 : tension d'entrée.
ADC3 : courant. Tensions : pont 100 kΩ / 4,7 kΩ, 44,9 mV par volt. Courant : INA281A2 (50 V/V) sur R5, 0,3 V par
ampère.

**LEDs.** D3 : 48 V présent en sortie (câblée sur la sortie, sans firmware). D9 : défaut. D10 : état et données,
comme sur la carte LED.

**RS-485.** Deux THVD2450, récepteurs toujours actifs, terminaison de 120 Ω de chaque côté. R70 et R71 tiennent
les entrées DE à la masse : la carte se tait tant que le firmware ne dit rien. D11 et D12 (SM712) ne sont pas
montées, voir leur champ POP.

## Broches du RP2040

| Broche | Signal | Carte LED |
|---|---|---|
| GPIO0, 1, 2 | port aval : TX, RX, DE (UART0) | identique |
| GPIO23, 24, 25 | port amont : DE, TX, RX (UART1) | identique |
| GPIO8 | `PROT_OFF` | `BUCK_EN`, de sens inverse (haut = marche) |
| GPIO9 | `PROT_PG` | `BUCK_PG` |
| GPIO10, 15, 14 | ID0, ID1, ID2 : la carte alim lit **100** | la carte LED lit 001 |
| GPIO11 | LED d'état | identique |
| GPIO12 | LED de défaut | libre |
| GPIO16, 17 | UART de debug : TX, RX | identique |
| GPIO21, 22 | libres | données et horloge du ruban |
| ADC0 à ADC3 | CTN, tension de sortie, tension d'entrée, courant | ADC1 : tension du ruban |

## Alimentations Mean Well pour une ligne

Une ligne demande 48 V et 8 A, soit 384 W. Chiffres lus le 2026-11-15 dans les fiches techniques Mean Well.

| Modèle | Sortie 48 V | Refroidissement | En surcharge | Boîtier (mm) | Raccordement |
|---|---|---|---|---|---|
| HLG-480H-48A | 10 A, 480 W, réglable 40,8 à 50,4 V | sans ventilateur, étanche IP65 | courant constant, reprise seule | 262 × 125 × 43,8, 2,8 kg | câbles de 300 mm ; la terre est dans le câble secteur |
| HEP-480-48A | 10 A, 480 W | sans ventilateur, IP65, −55 à +65 °C | courant constant, reprise seule | 262 × 125 × 43,8, 2,8 kg | câbles |
| UHP-500-48 | 10,45 A, 502 W, réglable 45,6 à 50,4 V | sans ventilateur, par le fond : pleine puissance sur une plaque d'aluminium de 450 × 450 × 3 mm | hoquet, reprise seule | 232 × 81 × 31, 0,9 kg | borniers à vis |
| **RSP-500-48** | 10,5 A, 504 W, réglable 41 à 56 V | ventilateur | courant constant, reprise seule | 230 × 127 × 40,5, 1,3 kg | bornier, marche/arrêt à distance |
| SP-480-48 | 10 A, 480 W | ventilateur | courant constant, reprise seule | 278 × 127 × 43, 1,7 kg | bornier, marche/arrêt à distance |
| LRS-600-48 | 12,5 A, 600 W, réglable 45,6 à 52,8 V | ventilateur | courant constant, puis arrêt après 3 s jusqu'à remise sous tension | 225 × 124 × 41, 0,95 kg | bornier ; pas de correction du facteur de puissance |
| NDR-480-48 | 10 A, 480 W, réglable 48 à 55 V | convection, rail DIN | courant constant, puis arrêt après 3 s | 85,5 × 125,2 × 128,5, 1,5 kg | borniers |

Toutes ont une correction du facteur de puissance, sauf la LRS-600.

**Retenue le 2026-11-15 : RSP-500-48.** Ce que sa fiche implique pour la carte :

- raccordement : tout est sur une même face. Bornier de sortie TB2, bornes 4 à 6 (+V) vers J1 « +48V »,
  bornes 1 à 3 (−V) vers J1 « 0V » ; borne FG du bornier secteur TB1 vers J1 « PE » ;
- surcharge : elle limite entre 105 et 130 % de sa puissance, soit 11 à 13,7 A, sans se couper. Le disjoncteur de
  la carte (8,1 à 10,3 A) agit donc toujours avant elle ;
- ventilateur : il ne tourne qu'au-dessus de 50 °C environ, mesurés dans l'alimentation ;
- tension : réglable de 41 à 56 V par SVR1, sous le seuil de surtension de la carte (60,7 V) ;
- fixation : trous M4 dessous et sur les deux côtés ; laisser libres ses grilles d'aération ;
- la marche/arrêt à distance (CN100) ne sert pas : la carte prend sa logique sur le 48 V.

Les autres restent possibles sans toucher à la carte. La HLG-480H-48A est la variante silencieuse et étanche ;
l'UHP-500-48 la variante plate, si le coffret sert de radiateur. La LRS-600 n'a pas de correction du facteur de
puissance et reste coupée après une surcharge.

## La carte

**100 × 40 mm, quatre couches, 1,6 mm, quatre vis M3 aux coins.** Tous les composants sont dessus.

```
                    alimentation 48 V
                  terre  +48 V  0 V
             ┌──────┴─────┴─────┴──────────────── 100 mm ──────────────────────────────┐
             │ ○ H1 [     J1     ]            U2                                  H2 ○ │
             │ C1 R1              F1 ═ D1 ════ R5 ═══ Q1 ═══ 48 V protégé ═══► ┌────┐  ├─► +48 V
 blindage  ──┤ ┌────┐                          U1                              │ J3 │  ├─► 0 V
       D−  ──┤ │ J2 │ U8                  LED FAULT            LED 48V         ├────┤  │      40 mm
       D+  ──┤ └────┘            L1       LED STAT   flash   BOOT         U9   │ J4 │  ├─► D+
             │                   U3   Y1    RP2040                 USB-C       └────┘  ├─► D−
             │ ○ H3   F2                                                    R2    H4 ○ ├─► blindage
             └─────────────────────────────────────────────────────────────────────────┘
  contrôleur          └─────────────────── bloc commun ../core ───────────────┘            barres
```

| | |
|---|---|
| Contour | 100 × 40 mm, cuivre à 0,5 mm du bord |
| Fixation | 4 trous Ø 3,2 mm à 4 mm des bords, soit un entraxe de 92 × 32 mm ; pastilles Ø 6,4 mm reliées à la terre |
| Bord du haut | J1, l'arrivée de l'alimentation : terre, +48 V, 0 V de gauche à droite |
| Bord de gauche | J2, la liaison du contrôleur : blindage, D−, D+ de haut en bas |
| Bord de droite | J3 puis J4, le départ vers les barres : +48 V, 0 V, puis D+, D−, blindage |
| Bord du bas | bloc commun : USB-C vertical, bouton BOOT, pastilles de debug |
| LED | « STAT » et « FAULT » au milieu de la carte, « 48V » à côté du bornier de sortie |
| Hauteur | environ 14 mm au-dessus de la carte (borniers de puissance) et 3,5 mm dessous ; 21 mm en tout sur entretoises de 5 mm |
| Courant fort | dans la moitié haute, de J1 à J3 ; la logique dans la moitié basse |

Pourquoi ce format :

- chaque câble a son bord et son bornier : l'alimentation en haut, le contrôleur à gauche, les barres à droite ;
- la hauteur est celle de ce qu'il faut empiler : le bloc commun (19 mm) sous le trajet du 48 V (20 mm). Le bord de
  droite est plein : les deux borniers entre les deux vis ;
- posée en travers devant l'alimentation, ses 100 mm tiennent dans la largeur de la RSP-500 (127 mm). Ils dépassent
  celle de l'UHP-500 (81 mm) ;
- sous 100 × 100 mm, la tranche de prix la plus basse chez JLCPCB.

### Couches

| Couche | Contenu |
|---|---|
| F.Cu | composants, signaux, trajet du 48 V (pistes larges et plans), masse |
| In1.Cu | plan de masse entier |
| In2.Cu | 48 V protégé, en double du dessus ; masse ; quelques signaux |
| B.Cu | signaux, ceinture de terre, 48 V d'entrée sous J1, 3,3 V du RP2040, masse |

### Trajet du 48 V

Dessiné par coordonnées dans l'ordre du courant : J1 → fusible F1 → (TVS D1, condensateurs C3 à C5) → shunt R5 →
Q1 → J3. Le LM5069 (U1) est sous le shunt, l'amplificateur de courant (U2) au-dessus ; chacun le lit par deux
pistes à lui (Kelvin).

La borne +48 V de J1 est entre la borne de terre, dans le coin, et la borne 0 V. Le cuivre en descend, puis passe
sous la borne 0 V pour rejoindre le fusible, à 0,4 mm d'elle : ce passage est fait sur les deux faces, réunies par
huit vias devant le fusible. Largeurs de cuivre mesurées sur la carte, pistes et plans confondus :

| Tronçon | Équipotentielle | Cuivre |
|---|---|---|
| J1 → F1 | `48V_IN` | 6,1 mm dessus et autant dessous à la sortie de la borne ; 4,4 mm dessus et autant dessous sur 5,5 mm, sous la borne 0 V ; huit vias de 0,8 / 0,4 mm devant le fusible |
| F1 → R5 | `48V_A` | 5,5 mm |
| R5 → Q1 | `48V_SNS` | 3,6 mm sur 3 mm de long |
| Q1 → J3 | `48V_PROT` | 5,4 à 12,5 mm dessus, 5,0 mm sur le dernier mm ; plus 11,2 mm en In2, relié par dix vias de 0,8 / 0,4 mm |

Le passage de 3,6 mm a la largeur de la plage du shunt qu'il joint. Le retour (0 V, de J3 à J1) passe par les
plans de masse.

Les vias ne portent qu'une part du courant, celle de la couche qu'ils desservent. À l'entrée, les deux faces ont
la même largeur : la moitié du courant passe dessous et remonte par les huit vias, soit 0,5 A par via à 8 A. À
la sortie, le cuivre In2 en porte environ 40 %, soit 0,3 A par via. Un via de 0,4 mm métallisé à 18 µm (supposé)
a la section d'une piste de 0,65 mm : IPC-2221 lui donne 1,7 A pour 10 °C d'échauffement. Les broches des
borniers traversent la carte et relient elles aussi les couches.

Calculé, pas mesuré, pour un cuivre de 35 µm dehors et de 17,5 µm dedans (supposés) : ces quatre tronçons font
environ 3 mΩ, soit 0,2 W à 8 A, à côté de 0,38 W dans le shunt et de 0,13 W dans Q1. IPC-2221 donne environ 20 °C
d'échauffement pour une piste longue de 3,6 mm à 8 A ; ici le passage fait 3 mm, entre la plage du shunt et la
semelle de Q1.

### Règles

Règles de la carte : isolement mini 0,1 mm, piste mini 0,1 mm, via mini 0,45 / 0,2 mm, cuivre à 0,25 mm des trous
et à 0,5 mm du bord. Classes d'équipotentielles (mm) :

| Classe | Équipotentielles | Isolement | Piste | Via |
|---|---|---|---|---|
| `PWR_48V` | `48V_IN`, `48V_A`, `48V_SNS`, `48V_PROT`, `VLOGIC`, `VLOGIC_IN` | 0,3 | 0,3 | 0,8 / 0,4 |
| `HV` | `PROT_GATE`, `PROT_G`, `LOG_SW`, `LOG_BST` (montent à 48 V) | 0,3 | 0,25 | 0,6 / 0,3 |
| `PWR` | `VBUS`, `3V3_USB` | 0,2 | 0,4 | 0,8 / 0,4 |
| `3V3` | `+3V3` | celui du voisin | 0,3 | 0,8 / 0,4 |
| `RS485` | `UP_DP`, `UP_DM`, `DN_DP`, `DN_DM` (D+ et D− de l'amont et de l'aval) | 0,2 | 0,25 | 0,6 / 0,3 |
| `EARTH` | `CHASSIS`, `SHIELD_A`, `SHIELD_B` | 1,0 (règle) | 0,6 | 0,6 / 0,3 |
| défaut | le reste | 0,15 | 0,15 | 0,45 / 0,2 |

`pixfrog_lilypad_pwr.kicad_dru` ajoute trois règles :

- **48 V** : 0,3 mm autour des classes `PWR_48V` et `HV`, sur toutes les couches, comme sur la carte LED (la TVS
  écrête vers 87 V, ligne 51 à 100 V d'IPC-2221B) ;
- **broches au pas fin** : 0,15 mm entre les broches de U1, U2, U3 et Q1, là où les deux cuivres touchent
  l'emprise du composant. Le pas du boîtier fixe cet écart ;
- **terre et blindages** : 1 mm entre la classe `EARTH` et tout cuivre qui n'est pas de la terre.

### Routage

`gen/route_pwr.py`, dans cet ordre :

1. le bloc commun arrive avec son cuivre (pistes, vias, plan 3,3 V) ;
2. le trajet du 48 V, par coordonnées ;
3. la terre, par coordonnées : une piste de 0,6 mm en B.Cu fait le tour de trois côtés, joint les quatre vis et
   la borne de terre de J1, qui va aussi droit à la vis H1 par 1 mm de cuivre en F.Cu ; chaque blindage va de sa
   borne à ses composants en F.Cu (C1 et R1 entre H1 et J2, R2 à côté de H4) ;
4. le reste par le routeur du shield V2 (`../../pixfrog_shield/gen/gridroute4.py`, grille de 0,1 mm), en trois
   passes qui ont chacune la largeur et l'isolement de leurs équipotentielles : 48 V ; paires RS-485 et 3,3 V ;
   signaux, avec un via de chaque pastille de masse vers le plan. Chaque paire RS-485 se croise une fois entre son
   bornier et son transceiver, puisque D− est sur la borne 2 et sur la broche B de la puce : le fil D− part de la
   broche traversante du bornier en In2 sur 5 mm et remonte par un via. Le routeur laisse des bouts de piste noyés
   dans une autre piste de la même équipotentielle, là où deux chemins se rejoignent ou au dernier pas vers l'axe
   d'une piste plus large : `drop_stubs` de `gridroute4.py` les retire (119), KiCad en signalait un comme
   extrémité libre ;
5. les plans : masse sur les quatre couches, 48 V dessus le long de son trajet, 48 V d'entrée dessous sous J1,
   48 V protégé en In2.

Résultat : 835 segments (675 dessus, 56 dessous, 104 en In2) et 161 vias (140 de 0,45 / 0,2 mm, 2 de
0,6 / 0,3 mm, 19 de 0,8 / 0,4 mm).

### Refaire la carte

`gen/geom_pwr.py` porte toute la géométrie (contour, vis, position de chaque composant, classes, légendes),
`gen/layout_pwr.py` place, `gen/route_pwr.py` route. Ils se lancent dans un dossier de travail hors du dépôt, sur
une copie du projet posée à côté d'une copie de `../lib` :

```sh
KPY="/c/Program Files/KiCad/10.0/bin/python.exe"      # python de KiCad (pcbnew)
W=/chemin/du/dossier/de/travail
mkdir -p "$W/pwr" && cp -r ../lib "$W/lib"
cp *.kicad_sch *.kicad_pro *.kicad_dru sym-lib-table fp-lib-table "$W/pwr/"
kicad-cli sch export netlist --format kicadxml -o "$W/net.xml" pixfrog_lilypad_pwr.kicad_sch
"$KPY" gen/layout_pwr.py "$W/net.xml" "$W/pwr/pixfrog_lilypad_pwr.kicad_pcb"       # placement et règles
mv "$W/pwr/pixfrog_lilypad_pwr.kicad_pcb" "$W/placed.kicad_pcb"
"$KPY" gen/route_pwr.py "$W/placed.kicad_pcb" "$W/net.xml" "$W/pwr/pixfrog_lilypad_pwr.kicad_pcb"   # 3 min
"$KPY" ../../pixfrog_shield/gen/check_v2.py "$W/pwr" "$W/chk"                       # ERC, DRC, parité
cp "$W/pwr/pixfrog_lilypad_pwr.kicad_pcb" "$W/pwr/pixfrog_lilypad_pwr.kicad_pro" .  # KiCad fermé
```

Rejoué de zéro le 2026-11-20 : la carte obtenue est celle du dépôt, à la piste près. Une retouche faite à la
main dans KiCad est perdue à la régénération : la reporter dans `gen/`.

## Écarts avec l'étude d'octobre 2026

- Broches du RP2040 alignées sur la carte LED (l'étude avait le port aval sur GPIO18 à 20 et le port amont
  dans un autre ordre).
- U2 : INA281**A2** (C2908677). L'INA281B2 de l'étude a un autre brochage et aurait reçu le 48 V sur sa broche
  d'alimentation.
- Raccordements : quatre borniers à vis à la place des vis M3 sur écrou CMS et des fils soudés ; quatre vis de
  fixation au lieu de deux.
- Q1 : MOSFET « Linear FET » en D2PAK à la place du STL90N10F7 en boîtier 5 × 6 mm, voir « Tenue de Q1 ». D'abord
  l'IPB017N10N5LF (D2PAK-7) ; IPB020N10N5LF (D2PAK à trois broches) depuis le 2026-12-23, JLCPCB n'ayant plus que 5 pièces
  du premier. Deux vias relient au plan la plage de masse voisine de Q1.
- Ajoutés : fusible de secours F1, fusible F2 de l'alimentation logique, mesure de la tension de sortie
  (R42, R43, C37), rappels R70 et R71, option R1 (blindage amont au 0 V), pastilles de test SWD, RUN, TX et 3V3.
- Retirés : connecteur Tag-Connect (remplacé par les pastilles), LED d'alimentation 3,3 V, LED « données »
  (D10 fait l'état et les données), les trois résistances d'identification non montées.

## Points ouverts

1. **Fusible F1** : 8 A en continu, c'est 80 % de son calibre. La RSP-500-48 limite entre 11 et 13,7 A : avec Q1
   collé et un défaut sur la ligne, le fusible voit 110 à 137 % de son calibre et met du temps à fondre.
2. **Capacité de la ligne** : rester sous 0,65 mF au total, sinon augmenter C6.
3. **Code d'identification 100** et sens de `PROT_OFF` : à reporter dans le firmware.
4. **Polarité** : depuis le 2026-11-20 les fils de la paire s'appellent D+ et D− sur toutes les cartes, D− sur la
   broche 2 des XLR et D+ sur la broche 3, l'ordre de la norme DMX512 et de la page produit. Le shield V2 le fait
   sans inversion (voir son README). Aucune liaison n'a encore été essayée.
5. **Référence de la liaison amont** : le bornier J2 n'a que D−, D+ et le blindage. Sans R1, rien ne relie le commun
   isolé de la sortie du contrôleur au 0 V de la carte : la liaison compte sur la plage de mode commun des
   THVD2450. Non essayé. R1 (0 Ω, non monté) donne cette référence par le blindage.
6. **Échauffement du trajet 48 V** : calculé seulement (voir « Trajet du 48 V »). À mesurer à 8 A sur la première
   carte, au shunt et sous la borne 0 V de J1.
7. **Q1 chez JLCPCB** : JLCPCB le dessine à l'envers de KiCad et autour d'un autre point ; deux champs le corrigent
   (voir « Assemblage »). À regarder sur le visualiseur de JLCPCB à la commande.
8. **Trous des borniers** : 1,5 mm (DB128V) et 1,3 mm (DB125), repris des empreintes que LCSC donne pour ces
   pièces. Les fiches techniques DORABO n'ont pas été lues (téléchargement refusé) : à comparer à leur plan de
   perçage avant de commander.
9. **Montage devant la RSP-500** : la position de son ventilateur par rapport à ses borniers n'a pas été
   vérifiée. La carte ne doit pas masquer ses grilles.

## Assemblage chez JLCPCB

Tous les composants à acheter ont un code LCSC, présent dans la base JLCPCB du 2026-11-15 : 112 composants
(dont les cinq non montés), 61 codes. Stock le plus bas : U3 (LM5164DDAR, C477928), 183 pièces. Les quatre
borniers sont traversants : J1 DB128V-5.08-3P (C2915640), J3 DB128V-5.08-2P (C2915639, 23 481 pièces), J2 et J4
DB125-3.5-3P (C466971, 22 489 pièces). Q1 (IPB020N10N5LF, C536484) : 281 pièces le 2026-12-23.

Attributs KiCad posés : « ne pas monter » sur C2, R3, R1, D11, D12 ; « exclu de la nomenclature » et « exclu des
fichiers de position » sur H1 à H4 et sur les pastilles TP1 à TP10.

Les fichiers de fabrication (gerbers, nomenclature, positions) ne sont pas dans le dépôt : ils sortent du plugin
Fabrication Toolkit. Deux champs du plugin corrigent ce que JLCPCB pose :

| Pièces | Champ | Sans lui |
|---|---|---|
| U5 (RP2040), U3 (LM5164) | `FT Rotation Offset` 270 | posé un quart de tour à côté (trouvé sur la carte LED) |
| U4 (AP2112K), U7 (USBLC6-2SC6) | `FT Rotation Offset` 90 | posé un quart de tour à côté (trouvé sur la carte LED) |
| D2 (SS310) | `FT Rotation Offset` 180 | montée à l'envers, sortie 48 V en court-circuit : JLCPCB numérote 1 l'anode de cette pièce, KiCad la cathode (trouvé le 2026-12-22) |
| Q1 (IPB020N10N5LF) | `FT Rotation Offset` 180 et `FT Position Offset` −3.37,0 | posé à l'envers et 3,37 mm à côté : JLCPCB dessine les pattes de l'autre côté et ne prend pas le centre du boîtier comme origine |

Contrôle du 2026-11-20 avec `../../pixfrog_shield/gen/jlc_check_v2.py`, sur le fichier de positions sorti du
plugin dans un dossier de travail : il pose chaque empreinte de la bibliothèque JLCPCB là où le fichier le dit
et la compare à la carte. Il compare des numéros de plages : une diode numérotée à l'envers chez JLCPCB (D2) lui
échappe, la polarité se juge sur le nom des broches.

- 107 pièces contrôlées, toutes sur leurs plages sauf Q1, signalé à 0,54 mm (refait le 2026-12-23). Les numéros de plages ne diffèrent
  que pour SW1 et J5, où plusieurs plages portent le même signal ;
- Q1 : le boîtier est bien posé, corps centré à 0,00 mm, grille, drain et source sur les bonnes plages (contrôle par
  nom de broche). L'écart est dans la longueur des pattes : JLCPCB dessine leurs plages 0,54 mm plus loin du corps que
  KiCad ;
- borniers : plages confondues avec celles de JLCPCB (0,00 mm), mêmes numéros. D'après le contour des empreintes
  JLCPCB, le corps est à 0,3 mm du bord de carte pour J1 et J3, à 1,5 mm environ pour J2 et J4. Pour J2 et J4, le
  côté des entrées de fil est déduit de ce contour (le corps dépasse plus des broches de ce côté) : à regarder sur
  le visualiseur de JLCPCB, avec Q1.

```sh
# ../easyeda : un fichier <code LCSC>.json par pièce (cache local, non versionné), voir l'en-tête du script
"$KPY" ../../pixfrog_shield/gen/jlc_check_v2.py pixfrog_lilypad_pwr.kicad_pcb "$W/positions.csv" ../easyeda
```

## Bibliothèques et bloc commun

- `../lib/pixfrog_lilypad.kicad_sym` et `../lib/pixfrog_lilypad.pretty` : la bibliothèque des cartes lilypad,
  référencée par `${KIPRJMOD}/../lib/...`. Cette carte en utilise l'empreinte de l'USB-C vertical et les trois empreintes de borniers `TerminalBlock_DORABO_…`. Celles-ci sont les
  empreintes Phoenix de KiCad de même pas, avec les trous que LCSC donne pour les pièces DORABO (1,5 mm au lieu de
  1,3 pour le pas de 5,08 ; 1,3 mm au lieu de 1,2 pour le pas de 3,5) : `../lib/terminal_blocks.py` les fabrique.
- `../core/` : l'alimentation logique et le RP2040, placés et routés une fois. La carte les pose décalés de
  (−108,0 ; 19,4) mm par rapport à la carte LED : 61 composants, 362 pistes et vias.

```sh
"$KPY" ../core/core_block.py check pixfrog_lilypad_pwr.kicad_pcb -108.0 19.4     # le bloc est-il intact ?
```

## État au 2026-11-20

- Schéma : ERC 0 erreur, 0 avertissement.
- Carte : DRC 0 erreur, 0 avertissement, 0 liaison manquante ; parité avec le schéma 0 écart.
- Bloc commun : identique au fragment de `../core/`.
- Vue 3D : modèles génériques de KiCad ; les borniers sont montrés par les modèles Phoenix de même pas. L'USB-C
  vertical, les vis et les pastilles de test n'ont pas de modèle.
- Rien de fabriqué, rien de mesuré.

```sh
kicad-cli sch erc --severity-all pixfrog_lilypad_pwr.kicad_sch
kicad-cli pcb drc --refill-zones --schematic-parity --severity-all pixfrog_lilypad_pwr.kicad_pcb
```
