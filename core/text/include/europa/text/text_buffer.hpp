#pragma once

// Tampon de texte des editeurs : lignes UTF-8, modifications et
// annuler/retablir. Le shell (Rust) y accede par l'API C (europa_core.h).
//
// Representation v1 : un tableau de lignes (sans fin de ligne). Simple et
// suffisant pour des fichiers de quelques Mo ; une structure par morceaux
// (piece tree) pourra la remplacer sans changer cette interface.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace eu::text {

// Position dans le texte : ligne et colonne en octets UTF-8 (0-based).
struct Position {
    std::size_t line = 0;
    std::size_t column = 0;

    friend auto operator<=>(const Position&, const Position&) = default;
};

enum class LineEnding { Lf, CrLf };

class TextBuffer {
public:
    // Les fins de ligne \n, \r\n et \r sont reconnues ; la premiere trouvee
    // devient celle du document (LF si aucune).
    explicit TextBuffer(std::string_view text = {});

    [[nodiscard]] std::size_t line_count() const noexcept { return lines_.size(); }
    // Ligne sans fin de ligne ; vide si l'indice depasse.
    [[nodiscard]] std::string_view line(std::size_t index) const noexcept;
    // Taille du texte en octets, fins de ligne comprises.
    [[nodiscard]] std::size_t length() const noexcept;
    [[nodiscard]] std::string text() const;
    [[nodiscard]] std::string text(Position from, Position to) const;

    [[nodiscard]] LineEnding line_ending() const noexcept { return eol_; }
    void set_line_ending(LineEnding eol) noexcept { eol_ = eol; }

    // Ramene une position dans le texte (ligne et colonne bornees, colonne
    // reculee au debut d'un caractere UTF-8).
    [[nodiscard]] Position clamp(Position p) const noexcept;

    // Insere `text` (fins de ligne quelconques) ; renvoie la fin de l'insertion.
    Position insert(Position at, std::string_view text);
    // Supprime [from, to) (bornes remises dans l'ordre).
    void erase(Position from, Position to);
    // Remplace [from, to) par `text` ; renvoie la fin du texte insere.
    Position replace(Position from, Position to, std::string_view text);

    // Les modifications entre deux limites forment un seul pas d'annulation.
    void undo_boundary() noexcept { boundary_ = true; }
    [[nodiscard]] bool can_undo() const noexcept { return !undo_.empty(); }
    [[nodiscard]] bool can_redo() const noexcept { return !redo_.empty(); }
    // Annule le dernier pas ; renvoie la position du curseur a restaurer.
    bool undo(Position* cursor = nullptr);
    bool redo(Position* cursor = nullptr);

    // Augmente a chaque modification (annulations comprises).
    [[nodiscard]] std::uint64_t version() const noexcept { return version_; }
    // Etat enregistre : `modified()` redevient faux si on y revient par
    // annuler/retablir.
    void mark_saved() noexcept { saved_state_ = state_; }
    [[nodiscard]] bool modified() const noexcept { return state_ != saved_state_; }

private:
    struct Edit {
        Position at;
        std::string removed;
        std::string inserted;
    };
    struct Group {
        std::vector<Edit> edits;
        std::uint64_t state_before = 0;
        std::uint64_t state_after = 0;
    };

    Position raw_insert(Position at, std::string_view text);
    std::string raw_erase(Position from, Position to);
    [[nodiscard]] Position end_of(Position at, std::string_view text) const;
    void record(Edit edit);

    std::vector<std::string> lines_;
    LineEnding eol_ = LineEnding::Lf;
    std::vector<Group> undo_;
    std::vector<Group> redo_;
    bool boundary_ = true;
    std::uint64_t version_ = 0;
    std::uint64_t state_ = 0;
    std::uint64_t next_state_ = 1;
    std::uint64_t saved_state_ = 0;
};

}  // namespace eu::text
