#include "europa/rpc/framing.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>

namespace eu::rpc {

namespace {

bool iequals(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
           });
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

}  // namespace

std::string frame(std::string_view body) {
    std::string out = "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n";
    out.append(body);
    return out;
}

void FrameReader::feed(std::string_view bytes) {
    // Compacte de temps en temps ce qui a deja ete consomme.
    if (start_ > 0 && start_ >= buffer_.size() / 2) {
        buffer_.erase(0, start_);
        start_ = 0;
    }
    buffer_.append(bytes);
}

std::optional<std::string> FrameReader::next() {
    if (corrupted_) return std::nullopt;
    const std::string_view view(buffer_.data() + start_, buffer_.size() - start_);
    const auto header_end = view.find("\r\n\r\n");
    if (header_end == std::string_view::npos) {
        if (view.size() > 8192) corrupted_ = true;  // en-tete demesure
        return std::nullopt;
    }
    std::optional<std::size_t> length;
    std::string_view headers = view.substr(0, header_end);
    while (!headers.empty()) {
        const auto eol = headers.find("\r\n");
        const auto line = headers.substr(0, eol);
        const auto colon = line.find(':');
        if (colon != std::string_view::npos && iequals(trim(line.substr(0, colon)), "Content-Length")) {
            const auto value = trim(line.substr(colon + 1));
            std::size_t n = 0;
            const auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), n);
            if (ec != std::errc{} || ptr != value.data() + value.size()) {
                corrupted_ = true;
                return std::nullopt;
            }
            length = n;
        }
        if (eol == std::string_view::npos) break;
        headers.remove_prefix(eol + 2);
    }
    if (!length || *length > max_message_) {
        corrupted_ = true;
        return std::nullopt;
    }
    const std::size_t body_start = header_end + 4;
    if (view.size() - body_start < *length) return std::nullopt;
    std::string body(view.substr(body_start, *length));
    start_ += body_start + *length;
    return body;
}

}  // namespace eu::rpc
