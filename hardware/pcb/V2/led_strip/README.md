# pixfrog pcb_led — barrettes LED du profilé LINEA20 (rev A, 2026-11-11)

Deux PCB LED de **249,75 × 20,9 × 1,0 mm** (quatre cartes par mètre, 1 mm de marge de montage par mètre),
deux rangées de WS2815B (12 V, double signal DIN/BIN) à 8 mm l'une de l'autre, pilotées deux à deux.
LED face au diffuseur avec un 100 nF par LED entre les deux rangées, **au dos les connecteurs et le condensateur
de 10 µF**. KiCad 10.
Rien n'a encore été fabriqué : la révision est A.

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
