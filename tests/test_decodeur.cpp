#include <ArduinoJson.h>
#include "../libretita/decodeur.h"
#include <iostream>
using namespace libretita;
void run(const char* nom, std::string brut){
  std::string t = nettoyer(brut);
  Vente v = decoder(t);
  JsonDocument d; remplirJson(d["vente"].to<JsonObject>(), v);
  std::cout << nom << " reconnue=" << v.reconnue << " " ; serializeJson(d, std::cout); std::cout << "\n";
}
int main(){
  run("manuel", "\x1b@KRETZ S.A.\nRUTA NAC. NRO 9 - KM 276\nFECHA: 01/01/10      T.0008\nHORA: 00:07\nFRUTILLA\n 0.515kg @  10.50$/kg\n                5.40$\n01 ART.   TOTAL =   5.40$\nMUCHAS GRACIAS POR SU COMPRA\n\x1dV\x41\x00");
  run("2 articles virgule", "FECHA: 14/11/26  T.0012\nHORA: 18:05\n 0.515kg @  1.200,00$/kg\n            618,00$\n 1.000kg @  900.00$/kg\n            900.00$\n02 ART.   TOTAL =   1.518,00$\n");
  run("grammes + unitaire", "FECHA: 15/11/26 T.0013\n 250g @ 2000.00$/kg\n 500.00$\n 3 u @ 150.00$\n 450.00$\n02 ART. TOTAL = 950.00$\n");
  run("rapport totaux", "TOTALES\nT_GRAL      125430.50$\nSIN PLU     98000.00$\n");
  run("bruit", "xx\n");
}
