# Nbeam 3D Vision 3.2.0

Mise à jour de la version 3.1.0 : la source 3D **Katanga** (images envoyées directement par le jeu), un nouvel effet **DLP RVB** et un sélecteur d'effet en liste déroulante. Vos profils et réglages sont conservés.

## Nouveautés

### 3D
- **Nouvelle source 3D « Katanga (envoyée par le jeu) »** (expérimentale) : un jeu lancé avec un mod 3D à sortie Katanga (geo-11 avec `direct_mode = katanga_vr` dans `d3dxdm.ini`, wiz3D) remet les deux yeux, entiers, directement à Nbeam : rien n'est écrasé. Le panneau 3D indique si le jeu est connecté ; en attendant, l'image est affichée en 2D.
- **Correction de l'offset, méthode « Signal en avance renvoyé »** : l'œil coupé trop tôt est d'abord remis, pour qu'il reste ouvert pendant le rafraîchissement en retard, puis le signal est renvoyé à son bon moment.

### Effets
- **DLP RVB** : un nouvel effet à part, l'image change de couleur à chaque nouvelle image (rouge / cyan, ou rouge / vert / bleu avec la case **3 couleurs**) et garde cette couleur pendant toutes ses sous-images, comme une roue chromatique DLP.
- **Liste déroulante « Effet »** (BFI ou DLP RVB). Avec BFI, l'interrupteur horizontal **Balayage MPRT** (activé = balayage MPRT, désactivé = BFI normal) remplace l'ancien interrupteur vertical.

### Interface
- Info-bulles et traductions (français / anglais) mises à jour ; version 3.2.0 affichée dans le bandeau, la fenêtre « À propos » et les propriétés de l'exe.

## Corrections

- En 3D avec une seule sous-image (Hz de l'écran = Hz de l'émetteur), la section Rendu / Shader est grisée et l'image passe sans retouche, avec un message qui l'explique.
- « Unable to open shader file » : le shader est maintenant cherché à côté de l'exe, même après l'ouverture d'une boîte de dialogue de fichiers.

## Problèmes connus

- **Désynchronisation temporaire quand la souris est visible.** Pour régler la 3D, préférez les raccourcis clavier ou le mini menu de l'émetteur.
- **Lossless Scaling (LSFG) capturé : le pointeur de la souris n'est pas visible dans le HUD.** Les clics marchent, mais il faut viser sans voir le pointeur ; pour taper du texte dans le HUD, arrêtez la mise à l'échelle.
- Les images en file à 0 (tearing) sont déconseillées avec le BFI et le balayage MPRT.

## Contenu de l'archive

- `Nbeam3DVision.exe` : le programme (il lance aussi la fenêtre du test des voitures)
- `Shaders\bfi.hlsl` : le shader du balayage MPRT (à garder à côté de l'exe)
- `README.md` : le mode d'emploi complet ; `RELEASE.md` : ces notes
- `LICENSE`, `THIRD_PARTY_NOTICES.md` : licences

## Installation / mise à jour

1. Décompressez l'archive dans un dossier où Nbeam peut écrire.
2. Pour une mise à jour, quittez d'abord Nbeam par le menu de l'icône de notification, puis remplacez l'exe et le dossier `Shaders` (supprimez l'ancien `CRTBeamSimulator.hlsl`). Vos profils (`Profils\`) et votre configuration sont conservés.
3. Lancez `Nbeam3DVision.exe`.

**2D vers 3D (IA)** : `onnxruntime.dll`, `onnxruntime_providers_shared.dll` et le modèle `.onnx` ne sont **pas fournis** (licence et taille). Copiez-les vous-même à côté de l'exe (voir le README). Sans eux, tout le reste fonctionne.

## Prérequis

- Windows 10 (1903) ou 11, 64 bits, carte graphique DirectX 11 (RTX 3050 ou AMD équivalent recommandé).
- Processeur : 4 cœurs / 8 threads minimum (Intel Core i5 8e génération ou AMD Ryzen 3 3100), 6 cœurs / 12 threads recommandé (Intel Core i5-10400 ou AMD Ryzen 5 3600 et plus récents).
- Écran 80 Hz minimum (100 Hz recommandé pour la 3D ou le BFI), 240 Hz ou plus pour les deux ensemble.

> **Attention** — images qui clignotent très vite (prudence si vous êtes photosensible) ; risque de rémanence temporaire sur un écran lent avec le BFI ou le balayage MPRT. Utilisation à vos risques et périls.

Licence MIT. Basé sur [ShaderBeam](https://github.com/mausimus/ShaderBeam) de mausimus. Crédits complets dans le README.

**Full Changelog** : https://github.com/anto1444/Nbeam3DVision/compare/v3.1.0...v3.2.0
