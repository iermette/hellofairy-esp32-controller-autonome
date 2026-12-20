#!/usr/bin/env python3
"""Envoie un dessin sur la matrice 20x20 de la guirlande.

Le dessin est une grille 20 lignes x 20 colonnes de caracteres :
  . = eteint   W = blanc   B = bleu   O = orange   R = rouge

Le firmware place le pixel i de l'API sur la LED d'index i, or la
guirlande indexe ses LED en column-major (index = colonne*20 + ligne,
d'apres pixel_protocol.py de l'integration de reference). On emet donc
le hex en ordre column-major pour compenser.

Usage : python3 scripts/dessiner.py
"""
import sys
import urllib.parse
import urllib.request

CARTE = "http://192.168.0.131"

DESIGN = [
    "..W.......W.......W.",
    "....W...........W...",
    ".......BBBBBB.......",
    ".......BBBBBB.......",
    "......BBBBBBBB......",
    "........WWWW........",
    ".......WBWWBW.......",
    ".......WWOOWW.......",
    "........WWWW........",
    "......RRRRRRRR......",
    "......WWWWWWWR......",
    ".....WWWWWWWWWW.....",
    ".....WWWWWBWWWW.....",
    ".....WWWWWWWWWW.....",
    ".....WWWWWBWWWW.....",
    "......WWWWWWWW......",
    ".......WWWWWW.......",
    "....................",
    "..W..W...W...W...W..",
    ".WWWWWW.WWWW.WWWWWW.",
]

COULEURS = {
    ".": (0x00, 0x00, 0x00),
    "W": (0xFF, 0xFF, 0xFF),
    "B": (0x00, 0x00, 0xFF),
    "O": (0xFF, 0x88, 0x00),
    "R": (0xFF, 0x00, 0x00),
}


def verifier(dessin):
    if len(dessin) != 20:
        sys.exit(f"le dessin doit faire 20 lignes, pas {len(dessin)}")
    for i, ligne in enumerate(dessin):
        if len(ligne) != 20:
            sys.exit(f"ligne {i} : {len(ligne)} caracteres, pas 20")
        inconnus = set(ligne) - set(COULEURS)
        if inconnus:
            sys.exit(f"ligne {i} : caracteres inconnus {sorted(inconnus)}")


def hexa_column_major(dessin):
    # index i = colonne*20 + ligne  ->  on parcourt colonnes puis lignes
    out = []
    for colonne in range(20):
        for ligne in range(20):
            r, v, b = COULEURS[dessin[ligne][colonne]]
            out.append(f"{r:02x}{v:02x}{b:02x}")
    return "".join(out)


def envoyer(hexa, motion=0, vitesse=50, bri=100):
    data = urllib.parse.urlencode({
        "pixels": hexa,
        "motion": str(motion),
        "speed": str(vitesse),
        "bri": str(bri),
        "fit": "stretch",
    }).encode()
    req = urllib.request.Request(CARTE + "/api/upload", data=data)
    with urllib.request.urlopen(req, timeout=20) as reponse:
        return reponse.status, reponse.read().decode()


if __name__ == "__main__":
    verifier(DESIGN)
    hexa = hexa_column_major(DESIGN)
    if len(hexa) != 400 * 6:
        sys.exit(f"hex attendu : {400 * 6} caracteres, recu : {len(hexa)}")
    statut, corps = envoyer(hexa)
    print(f"HTTP {statut} : {corps}")