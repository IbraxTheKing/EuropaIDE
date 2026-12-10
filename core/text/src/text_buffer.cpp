#include "europa/text/text_buffer.hpp"

#include <algorithm>
#include <utility>

namespace eu::text {

namespace {

// Decoupe en lignes (sans fins de ligne) ; \r\n, \n et \r separent.
std::vector<std::string> split_lines(std::string_view text, LineEnding* first_eol) {
    std::vector<std::string> out;
    std::size_t start = 0;
    bool found = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c != '\n' && c != '\r') continue;
        out.emplace_back(text.substr(start, i - start));
        const bool crlf = c == '\r' && i + 1 < text.size() && text[i + 1] == '\n';
        if (!found && first_eol) {
            *first_eol = crlf ? LineEnding::CrLf : LineEnding::Lf;
            found = true;
        }
        if (crlf) ++i;
        start = i + 1;
    }
    out.emplace_back(text.substr(start));
    return out;
}

bool is_continuation(unsigned char c) { return (c & 0xC0) == 0x80; }

}  // namespace

TextBuffer::TextBuffer(std::string_view text) {
    LineEnding eol = LineEnding::Lf;
    lines_ = split_lines(text, &eol);
    eol_ = eol;
}

std::string_view TextBuffer::line(std::size_t index) const noexcept {
    return index < lines_.size() ? std::string_view(lines_[index]) : std::string_view();
}

std::size_t TextBuffer::length() const noexcept {
    std::size_t n = 0;
    for (const auto& l : lines_) n += l.size();
    const std::size_t eol = eol_ == LineEnding::CrLf ? 2 : 1;
    return n + (lines_.size() - 1) * eol;
}

std::string TextBuffer::text() const {
    return text(Position{0, 0}, Position{lines_.size() - 1, lines_.back().size()});
}

std::string TextBuffer::text(Position from, Position to) const {
    from = clamp(from);
    to = clamp(to);
    if (to < from) std::swap(from, to);
    const std::string_view eol = eol_ == LineEnding::CrLf ? "\r\n" : "\n";
    if (from.line == to.line) return lines_[from.line].substr(from.column, to.column - from.column);
    std::string out = lines_[from.line].substr(from.column);
    for (std::size_t l = from.line + 1; l < to.line; ++l) {
        out += eol;
        out += lines_[l];
    }
    out += eol;
    out += lines_[to.line].substr(0, to.column);
    return out;
}

Position TextBuffer::clamp(Position p) const noexcept {
    if (p.line >= lines_.size()) return Position{lines_.size() - 1, lines_.back().size()};
    const std::string& l = lines_[p.line];
    p.column = std::min(p.column, l.size());
    while (p.column > 0 && p.column < l.size() && is_continuation(static_cast<unsigned char>(l[p.column]))) {
        --p.column;
    }
    return p;
}

Position TextBuffer::end_of(Position at, std::string_view text) const {
    const auto parts = split_lines(text, nullptr);
    if (parts.size() == 1) return Position{at.line, at.column + parts[0].size()};
    return Position{at.line + parts.size() - 1, parts.back().size()};
}

Position TextBuffer::raw_insert(Position at, std::string_view text) {
    auto parts = split_lines(text, nullptr);
    std::string& first = lines_[at.line];
    if (parts.size() == 1) {
        first.insert(at.column, parts[0]);
        return Position{at.line, at.column + parts[0].size()};
    }
    std::string tail = first.substr(at.column);
    first.resize(at.column);
    first += parts.front();
    const Position end{at.line + parts.size() - 1, parts.back().size()};
    parts.back() += tail;
    lines_.insert(lines_.begin() + static_cast<std::ptrdiff_t>(at.line) + 1,
                  std::make_move_iterator(parts.begin() + 1), std::make_move_iterator(parts.end()));
    return end;
}

std::string TextBuffer::raw_erase(Position from, Position to) {
    // Texte retire normalise en \n : il sera reinsere tel quel.
    std::string removed;
    if (from.line == to.line) {
        removed = lines_[from.line].substr(from.column, to.column - from.column);
        lines_[from.line].erase(from.column, to.column - from.column);
        return removed;
    }
    removed = lines_[from.line].substr(from.column);
    for (std::size_t l = from.line + 1; l < to.line; ++l) {
        removed += '\n';
        removed += lines_[l];
    }
    removed += '\n';
    removed += lines_[to.line].substr(0, to.column);
    lines_[from.line].resize(from.column);
    lines_[from.line] += lines_[to.line].substr(to.column);
    lines_.erase(lines_.begin() + static_cast<std::ptrdiff_t>(from.line) + 1,
                 lines_.begin() + static_cast<std::ptrdiff_t>(to.line) + 1);
    return removed;
}

void TextBuffer::record(Edit edit) {
    redo_.clear();
    if (boundary_ || undo_.empty()) {
        undo_.push_back(Group{{}, state_, 0});
        boundary_ = false;
        state_ = next_state_++;
    }
    undo_.back().edits.push_back(std::move(edit));
    undo_.back().state_after = state_;
    ++version_;
}

Position TextBuffer::insert(Position at, std::string_view text) {
    return replace(at, at, text);
}

void TextBuffer::erase(Position from, Position to) { replace(from, to, {}); }

Position TextBuffer::replace(Position from, Position to, std::string_view text) {
    from = clamp(from);
    to = clamp(to);
    if (to < from) std::swap(from, to);
    if (from == to && text.empty()) return from;
    Edit e{from, {}, {}};
    if (from != to) e.removed = raw_erase(from, to);
    Position end = from;
    if (!text.empty()) {
        // Texte normalise en \n pour l'historique.
        std::string normalized;
        const auto parts = split_lines(text, nullptr);
        for (std::size_t i = 0; i < parts.size(); ++i) {
            if (i) normalized += '\n';
            normalized += parts[i];
        }
        end = raw_insert(from, normalized);
        e.inserted = std::move(normalized);
    }
    record(std::move(e));
    return end;
}

bool TextBuffer::undo(Position* cursor) {
    if (undo_.empty()) return false;
    Group g = std::move(undo_.back());
    undo_.pop_back();
    Position c{};
    for (auto it = g.edits.rbegin(); it != g.edits.rend(); ++it) {
        if (!it->inserted.empty()) raw_erase(it->at, end_of(it->at, it->inserted));
        c = it->removed.empty() ? it->at : raw_insert(it->at, it->removed);
    }
    state_ = g.state_before;
    redo_.push_back(std::move(g));
    boundary_ = true;
    ++version_;
    if (cursor) *cursor = c;
    return true;
}

bool TextBuffer::redo(Position* cursor) {
    if (redo_.empty()) return false;
    Group g = std::move(redo_.back());
    redo_.pop_back();
    Position c{};
    for (const auto& e : g.edits) {
        if (!e.removed.empty()) raw_erase(e.at, end_of(e.at, e.removed));
        c = e.inserted.empty() ? e.at : raw_insert(e.at, e.inserted);
    }
    state_ = g.state_after;
    undo_.push_back(std::move(g));
    boundary_ = true;
    ++version_;
    if (cursor) *cursor = c;
    return true;
}

}  // namespace eu::text
