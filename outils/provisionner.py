#!/usr/bin/env python3
"""
Charge la cle et le secret d'un boîtier Libretita par le câble USB.

Le CSV vient de la webapp :  npm run device:create -- 20
    cle,secret,code_activation,url_activation

Usage :
    pip install pyserial
    python provisionner.py boitiers.csv                 # prend la prochaine ligne libre
    python provisionner.py boitiers.csv --port COM3     # Windows, si le port n'est pas trouvé tout seul
    python provisionner.py boitiers.csv --cle K7RM2QXA  # recharger un boîtier précis

Le script :
  - choisit la première cle pas encore utilisée (liste dans <csv>.utilises),
  - l'envoie au boîtier et vérifie sa réponse,
  - ajoute la ligne dans etiquettes.csv (cle, code d'activation, lien) pour imprimer l'étiquette.
    Le SECRET n'est jamais écrit sur l'étiquette.

Gardez le CSV d'origine en lieu sûr : le serveur ne garde pas les secrets,
ils ne peuvent pas être retrouvés.
"""
import argparse
import csv
import os
import sys
import time

try:
    import serial
    import serial.tools.list_ports
except ImportError:
    sys.exit("Il manque pyserial : pip install pyserial")


def trouver_port():
    ports = list(serial.tools.list_ports.comports())
    candidats = [p for p in ports if any(m in (p.description or "") + (p.manufacturer or "")
                                         for m in ("CP210", "CH340", "CH910", "USB", "UART", "Silicon", "wch"))]
    choix = candidats or ports
    if len(choix) == 1:
        return choix[0].device
    if not choix:
        sys.exit("Aucun port série trouvé. L'ESP32 est-il branché (câble de données) ?")
    print("Plusieurs ports trouvés :")
    for p in choix:
        print("  ", p.device, "-", p.description)
    sys.exit("Relancez avec --port <port>.")


def lire_csv(chemin):
    with open(chemin, newline="", encoding="utf-8-sig") as f:
        lignes = list(csv.DictReader(f))
    for l in lignes:
        if not l.get("cle") or not l.get("secret"):
            sys.exit("Le CSV doit avoir les colonnes cle,secret,code_activation,url_activation")
    return lignes


def attendre(ser, attendu, delai):
    fin = time.time() + delai
    tampon = ""
    while time.time() < fin:
        morceau = ser.read(ser.in_waiting or 1).decode("utf-8", "replace")
        if morceau:
            tampon += morceau
            for ligne in tampon.splitlines():
                if ligne.startswith(attendu):
                    return ligne
                if ligne.startswith("ERREUR"):
                    return ligne
    return None


def main():
    ap = argparse.ArgumentParser(description="Provisionner un boîtier Libretita")
    ap.add_argument("csv")
    ap.add_argument("--port")
    ap.add_argument("--cle", help="cle précise à (re)charger")
    a = ap.parse_args()

    lignes = lire_csv(a.csv)
    fichier_utilises = a.csv + ".utilises"
    utilises = set()
    if os.path.exists(fichier_utilises):
        utilises = {l.strip() for l in open(fichier_utilises, encoding="utf-8") if l.strip()}

    if a.cle:
        ligne = next((l for l in lignes if l["cle"].upper() == a.cle.upper()), None)
        if not ligne:
            sys.exit(f"Cle {a.cle} absente du CSV.")
    else:
        ligne = next((l for l in lignes if l["cle"] not in utilises), None)
        if not ligne:
            sys.exit("Toutes les cles du CSV sont déjà utilisées. Créez-en d'autres avec npm run device:create.")

    port = a.port or trouver_port()
    print(f"Port {port} — boîtier {ligne['cle']}")
    with serial.Serial(port, 115200, timeout=0.2) as ser:
        time.sleep(2.5)                     # l'ESP32 redémarre à l'ouverture du port
        ser.reset_input_buffer()
        ser.write(f"PROVISION {ligne['cle']} {ligne['secret']}\n".encode())
        rep = attendre(ser, "OK PROVISION", 10)
        if not rep or not rep.startswith("OK PROVISION " + ligne["cle"].upper()):
            sys.exit(f"Échec : réponse du boîtier = {rep!r}. Le firmware Libretita est-il bien installé ?")
        ser.write(b"INFO\n")
        info = attendre(ser, "INFO", 5)
        print("Boîtier :", info or "(pas de réponse INFO)")

    if ligne["cle"] not in utilises:
        with open(fichier_utilises, "a", encoding="utf-8") as f:
            f.write(ligne["cle"] + "\n")
    etiq = os.path.join(os.path.dirname(os.path.abspath(a.csv)), "etiquettes.csv")
    nouveau = not os.path.exists(etiq)
    with open(etiq, "a", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        if nouveau:
            w.writerow(["cle", "code_activation", "url_activation"])
        w.writerow([ligne["cle"], ligne.get("code_activation", ""), ligne.get("url_activation", "")])

    print("\nOK. Pour l'étiquette :")
    print("  Cle              :", ligne["cle"])
    print("  Code d'activation:", ligne.get("code_activation", ""))
    print("  QR code (lien)   :", ligne.get("url_activation", ""))


if __name__ == "__main__":
    main()
