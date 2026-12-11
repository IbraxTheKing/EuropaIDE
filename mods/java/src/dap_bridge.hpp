#pragma once

// Pont entre l'hote des Mods et l'adaptateur de debogage java-debug, qui
// ecoute sur un port TCP local (ouvert par JDT LS) : l'hote lance
// « europa-mod-java --dap-bridge <hote> <port> » comme adaptateur, et le pont
// recopie stdin vers le socket et le socket vers stdout.

#include <string>

namespace eu::javamod {

// Renvoie le code de sortie du processus.
int run_dap_bridge(const std::string& host, int port);

}  // namespace eu::javamod
