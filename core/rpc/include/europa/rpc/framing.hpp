#pragma once

// Cadrage des messages JSON-RPC sur un flux d'octets, identique a LSP et DAP :
//
//   Content-Length: 52\r\n
//   \r\n
//   {"jsonrpc":"2.0","id":1,"method":"initialize",...}

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace eu::rpc {

// Ajoute l'en-tete Content-Length devant `body`.
[[nodiscard]] std::string frame(std::string_view body);

// Decoupe un flux d'octets en messages. Les octets arrivent par morceaux
// quelconques (feed) ; next() rend chaque message complet, dans l'ordre.
class FrameReader {
public:
    void feed(std::string_view bytes);
    [[nodiscard]] std::optional<std::string> next();
    // En-tete invalide : le flux est inutilisable.
    [[nodiscard]] bool corrupted() const noexcept { return corrupted_; }

private:
    std::string buffer_;
    std::size_t start_ = 0;
    bool corrupted_ = false;
};

}  // namespace eu::rpc
