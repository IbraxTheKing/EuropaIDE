#pragma once

#include <expected>
#include <string>
#include <string_view>
#include <utility>

namespace eu {

enum class ErrorCode {
    Unknown = 1,
    InvalidArgument,
    NotFound,
    AlreadyExists,
    PermissionDenied,
    Cancelled,
    Io,
    Parse,
    Unsupported,
    Internal,
};

[[nodiscard]] std::string_view to_string(ErrorCode code) noexcept;

// Erreur du Core : un code stable et un message lisible.
// Aucune exception ne traverse une API publique : on renvoie Expected<T>.
class Error {
public:
    explicit Error(ErrorCode code, std::string message = {})
        : code_(code), message_(std::move(message)) {}

    [[nodiscard]] ErrorCode code() const noexcept { return code_; }
    [[nodiscard]] const std::string& message() const noexcept { return message_; }

    // "not_found: fichier introuvable"
    [[nodiscard]] std::string describe() const;

    friend bool operator==(const Error&, const Error&) = default;

private:
    ErrorCode code_;
    std::string message_;
};

template <class T>
using Expected = std::expected<T, Error>;

[[nodiscard]] inline std::unexpected<Error> make_error(ErrorCode code, std::string message = {}) {
    return std::unexpected<Error>(std::in_place, code, std::move(message));
}

}  // namespace eu
