// Generated from RELEASE.md: the release notes shown in About (first character: T title, H section, S subsection, B bullet, N note, P paragraph)
#pragma once

static const char* const RELEASE_NOTES_FR[] = {
    "TNbeam 3D Vision 3.2.0",
    "PMise \303\240 jour de la version 3.1.0 : la source 3D **Katanga** (images envoy\303\251es directement par le jeu), un nouvel effet **DLP RVB** et un s\303\251lecteur d'effet en liste d\303\251roulante. Vos profils et r\303\251glages sont conserv\303\251s.",
    "HNouveaut\303\251s",
    "S3D",
    "B**Nouvelle source 3D \302\253 Katanga (envoy\303\251e par le jeu) \302\273** (exp\303\251rimentale) : un jeu lanc\303\251 avec un mod 3D \303\240 sortie Katanga (geo-11 avec direct_mode = katanga_vr dans d3dxdm.ini, wiz3D) remet les deux yeux, entiers, directement \303\240 Nbeam : rien n'est \303\251cras\303\251. Le panneau 3D indique si le jeu est connect\303\251 ; en attendant, l'image est affich\303\251e en 2D.",
    "B**Correction de l'offset, m\303\251thode \302\253 Signal en avance renvoy\303\251 \302\273** : l'\305\223il coup\303\251 trop t\303\264t est d'abord remis, pour qu'il reste ouvert pendant le rafra\303\256chissement en retard, puis le signal est renvoy\303\251 \303\240 son bon moment.",
    "SEffets",
    "B**DLP RVB** : un nouvel effet \303\240 part, l'image change de couleur \303\240 chaque nouvelle image (rouge / cyan, ou rouge / vert / bleu avec la case **3 couleurs**) et garde cette couleur pendant toutes ses sous-images, comme une roue chromatique DLP.",
    "B**Liste d\303\251roulante \302\253 Effet \302\273** (BFI ou DLP RVB). Avec BFI, l'interrupteur horizontal **Balayage MPRT** (activ\303\251 = balayage MPRT, d\303\251sactiv\303\251 = BFI normal) remplace l'ancien interrupteur vertical.",
    "SInterface",
    "BInfo-bulles et traductions (fran\303\247ais / anglais) mises \303\240 jour ; version 3.2.0 affich\303\251e dans le bandeau, la fen\303\252tre \302\253 \303\200 propos \302\273 et les propri\303\251t\303\251s de l'exe.",
    "HCorrections",
    "BEn 3D avec une seule sous-image (Hz de l'\303\251cran = Hz de l'\303\251metteur), la section Rendu / Shader est gris\303\251e et l'image passe sans retouche, avec un message qui l'explique.",
    "B\302\253 Unable to open shader file \302\273 : le shader est maintenant cherch\303\251 \303\240 c\303\264t\303\251 de l'exe, m\303\252me apr\303\250s l'ouverture d'une bo\303\256te de dialogue de fichiers.",
    "HProbl\303\250mes connus",
    "B**D\303\251synchronisation temporaire quand la souris est visible.** Pour r\303\251gler la 3D, pr\303\251f\303\251rez les raccourcis clavier ou le mini menu de l'\303\251metteur.",
    "B**Lossless Scaling (LSFG) captur\303\251 : le pointeur de la souris n'est pas visible dans le HUD.** Les clics marchent, mais il faut viser sans voir le pointeur ; pour taper du texte dans le HUD, arr\303\252tez la mise \303\240 l'\303\251chelle.",
    "BLes images en file \303\240 0 (tearing) sont d\303\251conseill\303\251es avec le BFI et le balayage MPRT.",
    nullptr };

static const char* const RELEASE_NOTES_EN[] = {
    "TNbeam 3D Vision 3.2.0",
    "PUpdate of version 3.1.0: the **Katanga** 3D source (pictures sent straight by the game), a new **DLP RVB** effect and an effect selector as a drop-down list. Your profiles and settings are kept.",
    "HWhat's new",
    "S3D",
    "B**New 3D source \"Katanga (sent by the game)\"** (experimental): a game started with a 3D mod that has a Katanga output (geo-11 with direct_mode = katanga_vr in d3dxdm.ini, wiz3D) hands both eyes, whole, straight to Nbeam: nothing is squeezed. The 3D panel shows whether the game is connected; until then the picture is shown in 2D.",
    "B**Offset correction, \"Early signal sent again\" method**: the eye that was cut short is put back first, so that it stays open for the late refresh, then the signal is sent again at its right time.",
    "SEffects",
    "B**DLP RVB**: a new, separate effect; the picture changes colour with every new image (red / cyan, or red / green / blue with the **3 Colors** box) and keeps that colour for all its SubFrames, like a DLP colour wheel.",
    "B**Effect drop-down list** (BFI or DLP RVB). With BFI, the horizontal **MPRT sweep** switch (on = MPRT sweep, off = plain BFI) replaces the old vertical switch.",
    "SInterface",
    "BTooltips and translations (French / English) updated; version 3.2.0 shown in the banner, the About window and the exe properties.",
    "HFixes",
    "BIn 3D with a single SubFrame (display Hz = emitter Hz), the Render / Shader section is greyed out and the picture goes through untouched, with a message that says why.",
    "B\"Unable to open shader file\": the shader is now looked up next to the exe, even after a file dialog was opened.",
    "HKnown issues",
    "B**Temporary desynchronization when the mouse is visible.** To adjust 3D, prefer the keyboard shortcuts or the emitter's mini menu.",
    "B**Captured Lossless Scaling (LSFG): the mouse pointer is not visible in the HUD.** Clicks work, but you aim without seeing the pointer; to type text in the HUD, stop the scaling.",
    "BFrames in queue at 0 (tearing) are not recommended with BFI and the MPRT sweep.",
    nullptr };
