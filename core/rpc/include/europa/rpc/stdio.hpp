#pragma once

// Cote enfant : JSON-RPC sur stdin/stdout du processus courant (Mods,
// serveurs de test). stdout est reserve aux messages : journaliser sur stderr.

#include <memory>

#include "europa/rpc/peer.hpp"

namespace eu::rpc {

// Cree l'extremite qui ecrit sur stdout (mode binaire sous Windows).
[[nodiscard]] std::shared_ptr<Peer> stdio_peer();

// Lit stdin jusqu'a la fin du flux et transmet chaque message a `peer`.
// Renvoie 0 a la fin normale du flux, 1 si le flux est corrompu.
int run_stdio(Peer& peer);

}  // namespace eu::rpc
