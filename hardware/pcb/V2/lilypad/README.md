# pixfrog lilypad — les cartes d'une ligne de barres

Deux cartes KiCad 10 autour du même cœur : un RP2040, une alimentation logique prise sur le 48 V et deux ports
RS-485.

| Dossier | Carte |
|---|---|
| [`led/`](led/README.md) | carte de ligne d'une barre : au fond du profilé, elle alimente et pilote le ruban |
| [`pwr/`](pwr/README.md) | carte alimentation d'une ligne : logée avec l'alimentation 48 V, disjoncteur 8 A et répéteur RS-485 |

Ce qu'elles partagent est ici, en un seul exemplaire. Rien n'est copié d'une carte à l'autre.

| Dossier | Contenu | Utilisé par |
|---|---|---|
| `lib/` | `pixfrog_lilypad.kicad_sym` et `pixfrog_lilypad.pretty` : les symboles et empreintes que KiCad n'a pas | les deux projets, par `${KIPRJMOD}/../lib/...` dans leurs `sym-lib-table` et `fp-lib-table` |
| `core/` | le bloc commun, placé et routé une fois : `core_block.kicad_pcb` et son outil `core_block.py` | `pwr/gen/` ; la carte LED en est la référence |
| `easyeda/` | cache local des empreintes de la bibliothèque JLCPCB, un `<code LCSC>.json` par pièce ; non versionné | `jlc_check_v2.py`, pour les deux cartes |

Les scripts généraux ne sont pas recopiés ici, les scripts d'une carte les importent :
`hardware/pcb/V1/gen/boardlib.py` (poser des empreintes d'après la netlist) et
`hardware/pcb/V2/pixfrog_shield/gen/` (`gridroute4.py` le routeur, `check_v2.py` ERC et DRC, `jlc_check_v2.py`
le contrôle des empreintes JLCPCB, `render_v2.py` les vues).

## La bibliothèque (`lib/`)

| Élément | Carte |
|---|---|
| Symboles `LM5148RGY`, `TPS70950DBV`, `Lilypad_End_Pads` | LED |
| Symbole `NMOS_D2PAK-7_G1_D4_S23567` | plus aucune : Q1 de la carte PWR est passé au D2PAK à trois broches le 2026-12-23 |
| Empreintes `LM5148_RGY_VQFN-24…`, `Lilypad_End_Left`, `Lilypad_End_Right` | LED |
| Empreinte `USB_C_Receptacle_G-Switch_GT-USB-7055BB_Vertical` | LED et PWR |
| Empreintes `TerminalBlock_DORABO_DB128V-5.08-2P…`, `…DB128V-5.08-3P…`, `…DB125-3.5-3P…` | PWR |
| Symbole `WS2815B` | aucune des deux : les rubans le prennent dans leur bibliothèque |

Les trois empreintes de borniers ne sont pas dessinées à la main : `lib/terminal_blocks.py` (python de KiCad) prend
l'empreinte Phoenix de même pas dans la bibliothèque de KiCad, contour et modèle 3D compris, et lui donne les
trous de l'empreinte que LCSC fournit pour la pièce DORABO (1,5 mm pour le pas de 5,08, 1,3 mm pour le pas de
3,5). À relancer si une mise à jour de KiCad change ces empreintes.

Les rubans (`../led_strip/`) ont encore leur bibliothèque à eux, du même nom, dans `../led_strip/common/lib/`.
Trois symboles (`LM5148RGY`, `TPS70950DBV`, `WS2815B`) et deux empreintes (LM5148, USB-C) sont dans les deux,
identiques au 2026-11-16.

## Le bloc commun (`core/`)

L'alimentation logique (LM5164, 48 V vers 3,3 V), le RP2040 avec sa flash, son quartz et ses découplages, le port
USB-C, le bouton BOOT, la LED d'état et les pastilles de debug : 61 composants des feuilles C et D du schéma.
`core_block.kicad_pcb` les contient placés et routés : 362 pistes et vias, le plan 3,3 V de la face soudure, la
légende des pastilles. C'est un fragment, pas une carte : ni contour ni règles.

Une carte le pose avec un décalage, puis route le reste :

```python
import core_block                         # avec B, la boardlib.Board de la carte
blk = core_block.Block()
blk.place(B, dx, dy)                      # les 61 composants ; vérifie empreinte, valeur et feuille de chacun
blk.copper(B, dx, dy)                     # leurs pistes, leurs vias, le plan 3,3 V
```

Ce que le schéma d'une carte doit respecter pour ces composants : mêmes repères, mêmes valeurs, mêmes empreintes,
sur les feuilles C et D. Restent propres à chaque carte, bien que dessinés sur ces feuilles : les résistances
d'identification (R35 à R40), les LED D8 et D9 et leurs résistances (R32, R33), ce que la carte mesure (C37, R42,
R43, RT1) et TP4.

```sh
KPY="/c/Program Files/KiCad/10.0/bin/python.exe"      # python de KiCad (pcbnew)

# reprendre le bloc sur la carte de référence -> core/core_block.kicad_pcb
kicad-cli sch export netlist --format kicadxml -o "$W/led.xml" led/pixfrog_lilypad_led.kicad_sch
"$KPY" core/core_block.py extract led/pixfrog_lilypad_led.kicad_pcb "$W/led.xml"

# le bloc d'une carte est-il celui du fragment ? (décalage en mm depuis la carte de référence)
"$KPY" core/core_block.py check led/pixfrog_lilypad_led.kicad_pcb
"$KPY" core/core_block.py check pwr/pixfrog_lilypad_pwr.kicad_pcb -108.0 19.4
```

Pour changer le bloc : le modifier sur la carte LED, relancer `extract`, régénérer la carte PWR (voir
`pwr/README.md`, « Refaire la carte »), puis `check` sur les deux. Au 2026-11-16, `check` ne trouve aucun écart
sur les deux cartes.
