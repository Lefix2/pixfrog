partdown 3
assembly "Fixation LINEA20 v5.3 pour crochet" {
  param longueur = 450 mm in 450..2000 mm "Longueur du rail"
  param traits: count = 5 in 1..6 "Traits des leviers (5 : retenu)"

  use rail = part("rail.part", longueur: longueur)
  use diffuseur = part("diffuseur.part", longueur: longueur)

  // Corps à rail et adaptateur pour crochet
  use corps_crochet = part("corps.part")
  use levier_crochet = part("levier.part", traits: traits)
  use adaptateur_crochet = part("adaptateur_crochet.part")
  use rondelle_m10 = part("rondelle_m10.part")
  use vis_m10 = part("vis_m10.part")
  use tige_m10 = part("tige_m10.part")
  use crochet = part("crochet_schema.part")
  use ecrou_m10 = part("ecrou_m10.part")

  joint clipser_diffuseur = prismatic(rail.ouverture, diffuseur.appui, limit: 0..40 mm, at: 0 mm, same_way: true)

  // Le corps s'enfile par un bout du rail : la valeur est la position de son bout côté adaptateur
  joint glisser_corps_crochet = prismatic(rail.bout, corps_crochet.origine, limit: -80 mm..longueur + 10 mm, at: 50 mm, same_way: true)
  joint ouvrir_levier_crochet = revolute(corps_crochet.axe_levier, levier_crochet.moyeu, limit: 0..120 deg, at: 0 deg, same_way: true)
  joint enfiler_adaptateur_crochet = prismatic(corps_crochet.origine, adaptateur_crochet.origine, limit: -90..0 mm, at: 0 mm, same_way: true)
  joint glisser_rondelle_m10 = prismatic(adaptateur_crochet.fente, rondelle_m10.fente, limit: 0..30 mm, at: 0 mm, same_way: true)
  // La tête n'entre par dessous que coins dans l'axe de la barre (0) ; à 30, un plat fait face à la tige, qui la bloque
  joint monter_vis_m10 = cylindrical(adaptateur_crochet.axe_vis, vis_m10.axe, limit: 0..360 deg, at: 30 deg, limit_z: -45..0 mm, at_z: 0 mm, same_way: true)
  joint glisser_tige_m10 = prismatic(adaptateur_crochet.broche, tige_m10.broche, limit: 0..40 mm, at: 0 mm, same_way: true)
  joint poser_crochet = cylindrical(adaptateur_crochet.axe_vis, crochet.axe, limit: 0..360 deg, limit_z: 0..60 mm, at_z: 0 mm, same_way: true)
  joint visser_ecrou_m10 = cylindrical(adaptateur_crochet.axe_vis, ecrou_m10.axe, limit: 0..360 deg, limit_z: 0..60 mm, at_z: 0 mm, same_way: true)

  // Recouvrements voulus au repos : la came dans le patin (dessiné au repos, il fléchit), la dent sous l'adaptateur
  // (languette relevée de 0,3), les filets M10 (non dessinés). Vers 90 deg, 0,6 mm3 entre levier et corps :
  // c'est le cran de fin de course du levier, voulu lui aussi
  check clearance(levier_crochet, adaptateur_crochet) >= 1 mm
  check clearance(adaptateur_crochet, rail) >= 1 mm

  // Jeu du corps dans le rail, sur toute la barre
  check clearance(corps_crochet, rail) >= 0.05 mm

  // Tige de 2,5 dans son trou
  check clearance(tige_m10, adaptateur_crochet) >= 0.1 mm
}
