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
    // Taille maximale d'un message (corps). Au-dela, le flux est declare
    // corrompu : un pair qui annonce 2 Go ne fait pas grossir le tampon.
    static constexpr std::size_t kDefaultMaxMessage = std::size_t{64} * 1024 * 1024;

    FrameReader() = default;
    explicit FrameReader(std::size_t max_message) : max_message_(max_message) {}

    void feed(std::string_view bytes);
    [[nodiscard]] std::optional<std::string> next();
    // En-tete invalide ou message trop gros : le flux est inutilisable.
    [[nodiscard]] bool corrupted() const noexcept { return corrupted_; }

private:
    std::string buffer_;
    std::size_t start_ = 0;
    std::size_t max_message_ = kDefaultMaxMessage;
    bool corrupted_ = false;
};

}  // namespace eu::rpc
