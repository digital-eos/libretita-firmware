// Décodeur du résumé de vente envoyé par une balance Kretz Novel Eco 2
// (imprimante configurée en TM_T58 / EPSON, manuel §14.3).
//
// Exemple de texte reçu :
//     KRETZ S.A.
//     FECHA: 01/01/10      T.0008
//     HORA: 00:07
//      0.515kg @  10.50$/kg
//                     5.40$
//     01 ART.   TOTAL =   5.40$
//
// Écrit en C++ standard (std::string) pour pouvoir être testé sur ordinateur.
#pragma once
#include <ArduinoJson.h>
#include <cctype>
#include <cstdlib>
#include <string>
#include <vector>

namespace libretita {

struct Article {
  double quantite = 0;
  std::string unite;       // "kg" ou "u"
  double prix_unitaire = 0;
  bool a_sous_total = false;
  double sous_total = 0;
};

struct Vente {
  bool reconnue = false;   // vrai seulement si c'est bien une vente (ligne TOTAL + articles ou nb d'articles)
  std::string numero;      // "" si absent
  std::string date;        // "" si absente
  bool a_total = false;
  double total = 0;
  bool a_nb = false;
  int nb_articles = 0;
  std::vector<Article> articles;
};

// Retire les commandes d'imprimante ESC/POS et les caractères de contrôle.
inline std::string nettoyer(const std::string& brut) {
  std::string out;
  for (size_t i = 0; i < brut.size(); i++) {
    unsigned char c = brut[i];
    if (c == 0x1B || c == 0x1D) { i += 2; continue; }   // ESC x n / GS x n
    if (c == '\n') { out += '\n'; continue; }
    if (c >= 32 && c < 127) out += (char)c;
  }
  // supprime les espaces en début/fin de texte
  size_t a = out.find_first_not_of(" \n");
  size_t b = out.find_last_not_of(" \n");
  return a == std::string::npos ? std::string() : out.substr(a, b - a + 1);
}

inline std::string majuscules(std::string s) {
  for (auto& c : s) c = (char)toupper((unsigned char)c);
  return s;
}

inline std::string rogner(const std::string& s) {
  size_t a = s.find_first_not_of(" \t");
  if (a == std::string::npos) return "";
  size_t b = s.find_last_not_of(" \t");
  return s.substr(a, b - a + 1);
}

// "1.505,40" -> 1505.40 ; "1505.40" -> 1505.40 ; "5,4" -> 5.4
inline double nombre(std::string s) {
  std::string t;
  for (char c : s) if (isdigit((unsigned char)c) || c == '.' || c == ',' || c == '-') t += c;
  bool virgule = t.find(',') != std::string::npos, point = t.find('.') != std::string::npos;
  std::string u;
  for (char c : t) {
    if (virgule && point && c == '.') continue;        // séparateur de milliers
    u += (c == ',') ? '.' : c;
  }
  return strtod(u.c_str(), nullptr);
}

// Premier nombre trouvé à partir de "depuis". Renvoie false s'il n'y en a pas.
inline bool jeton(const std::string& s, size_t depuis, std::string& tok, size_t& fin) {
  size_t i = depuis;
  while (i < s.size() && !isdigit((unsigned char)s[i])) i++;
  if (i >= s.size()) return false;
  size_t j = i;
  while (j < s.size() && (isdigit((unsigned char)s[j]) || s[j] == '.' || s[j] == ',')) j++;
  tok = s.substr(i, j - i);
  while (!tok.empty() && (tok.back() == '.' || tok.back() == ',')) tok.pop_back();
  fin = j;
  return true;
}

// Ligne qui ne contient qu'un montant, ex. "          5.40$"
inline bool montantSeul(const std::string& ligne, double& v) {
  std::string l = rogner(ligne);
  if (l.empty()) return false;
  bool chiffre = false;
  for (char c : l) {
    if (isdigit((unsigned char)c)) chiffre = true;
    else if (c != '.' && c != ',' && c != '$' && c != ' ') return false;
  }
  if (!chiffre) return false;
  v = nombre(l);
  return true;
}

inline Vente decoder(const std::string& texte) {
  Vente v;
  std::vector<std::string> lignes;
  size_t p = 0;
  while (p <= texte.size()) {
    size_t n = texte.find('\n', p);
    if (n == std::string::npos) n = texte.size();
    std::string l = texte.substr(p, n - p);
    if (!rogner(l).empty()) lignes.push_back(l);
    p = n + 1;
  }

  std::string date, heure;
  for (size_t i = 0; i < lignes.size(); i++) {
    const std::string& l = lignes[i];
    std::string up = majuscules(l);
    std::string tok; size_t fin;

    size_t f = up.find("FECHA");
    if (f != std::string::npos) {
      size_t deux = l.find(':', f);
      if (deux != std::string::npos) {
        size_t a = l.find_first_not_of(' ', deux + 1);
        if (a != std::string::npos) date = l.substr(a, l.find(' ', a) - a);
      }
    }
    size_t h = up.find("HORA");
    if (h != std::string::npos) {
      size_t deux = l.find(':', h);
      if (deux != std::string::npos) {
        size_t a = l.find_first_not_of(' ', deux + 1);
        if (a != std::string::npos) heure = l.substr(a, l.find(' ', a) - a);
      }
    }
    // numéro de ticket : "T.0008"
    for (size_t k = 0; k + 2 < up.size(); k++) {
      if (up[k] == 'T' && up[k + 1] == '.' && isdigit((unsigned char)up[k + 2]) &&
          (k == 0 || up[k - 1] == ' ')) {
        size_t e = k + 2;
        while (e < up.size() && isdigit((unsigned char)up[e])) e++;
        v.numero = up.substr(k + 2, e - k - 2);
        break;
      }
    }

    size_t t = up.find("TOTAL");
    if (t != std::string::npos) {
      size_t eg = l.find('=', t);
      if (jeton(l, eg != std::string::npos ? eg : t + 5, tok, fin)) { v.total = nombre(tok); v.a_total = true; }
      // "02 ART."
      size_t art = up.find("ART");
      if (art != std::string::npos && jeton(l, 0, tok, fin) && fin <= art) {
        v.nb_articles = atoi(tok.c_str());
        v.a_nb = true;
      }
      continue;
    }

    size_t at = l.find('@');
    if (at != std::string::npos) {
      Article a;
      std::string gauche = l.substr(0, at), droite = l.substr(at + 1);
      if (!jeton(gauche, 0, tok, fin)) continue;
      a.quantite = nombre(tok);
      std::string unite;
      while (fin < gauche.size() && gauche[fin] == ' ') fin++;
      while (fin < gauche.size() && isalpha((unsigned char)gauche[fin])) unite += (char)tolower((unsigned char)gauche[fin++]);
      if (unite == "g") { a.quantite /= 1000.0; unite = "kg"; }
      a.unite = (!unite.empty() && unite[0] == 'k') ? "kg" : "u";
      if (!jeton(droite, 0, tok, fin)) continue;
      a.prix_unitaire = nombre(tok);
      double st;
      if (i + 1 < lignes.size() && montantSeul(lignes[i + 1], st)) { a.sous_total = st; a.a_sous_total = true; i++; }
      v.articles.push_back(a);
    }
  }

  if (!date.empty()) v.date = heure.empty() ? date : date + " " + heure;
  if (v.a_nb == false && !v.articles.empty()) { v.nb_articles = (int)v.articles.size(); v.a_nb = true; }
  // Un rapport de totaux ou un texte inconnu ne doit pas être compté comme une vente.
  v.reconnue = v.a_total && (!v.articles.empty() || v.a_nb);
  return v;
}

// Remplit l'objet "vente" du JSON. Champs à null si la vente n'est pas reconnue.
inline void remplirJson(JsonObject o, const Vente& v) {
  if (!v.reconnue) {
    o["numero_ticket"] = nullptr; o["date_balance"] = nullptr;
    o["nb_articles"] = nullptr;   o["total"] = nullptr;
    o["articles"].to<JsonArray>();
    return;
  }
  if (v.numero.empty()) o["numero_ticket"] = nullptr; else o["numero_ticket"] = v.numero;
  if (v.date.empty()) o["date_balance"] = nullptr; else o["date_balance"] = v.date;
  o["nb_articles"] = v.nb_articles;
  o["total"] = v.total;
  JsonArray arr = o["articles"].to<JsonArray>();
  for (const auto& a : v.articles) {
    JsonObject x = arr.add<JsonObject>();
    x["quantite"] = a.quantite;
    x["unite"] = a.unite;
    x["prix_unitaire"] = a.prix_unitaire;
    if (a.a_sous_total) x["sous_total"] = a.sous_total; else x["sous_total"] = nullptr;
  }
}

}  // namespace libretita
