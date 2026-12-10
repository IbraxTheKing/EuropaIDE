#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "uml.hpp"

namespace fs = std::filesystem;
using namespace eu::javamod;
using namespace eu::javamod::uml;

namespace {

const char* kJava = R"java(
package com.acme.boutique;

import java.util.List;

/** Une commande. { pas une accolade } */
@Entity
public class Commande extends Document implements Serializable, Comparable<Commande> {
    public static final String PREFIXE = "CMD-{";
    private final List<Ligne> lignes = new ArrayList<>();
    protected Client client;
    int total, remise = 0;
    private Map<String, Produit> index;

    public Commande(Client client) { this.client = client; }

    @Override
    public int compareTo(Commande autre) {
        if (total < autre.total) { return -1; }
        return 0;
    }

    public <T extends Ligne> List<T> lignes(Class<T> type, int max) { return null; }

    static class Ligne {
        Produit produit;
        int quantite;
    }
}

interface Document {
    String titre();
    default String resume() { return titre(); }
}

enum Statut { NOUVELLE("n"), PAYEE("p") { @Override public String toString() { return "x"; } }, ANNULEE;
    private final String code;
    Statut() { this("?"); }
    Statut(String c) { code = c; }
}

record Produit(String nom, double prix) implements Document {
    public String titre() { return nom; }
}
)java";

const char* kKotlin = R"kt(
package com.acme.jeu

import kotlin.math.max

data class Joueur(val nom: String, var score: Int = 0, private val id: Long) : Comparable<Joueur> {
    val badges: MutableList<Badge> = mutableListOf()
    var arme: Arme? = null
    lateinit var partie: Partie

    override fun compareTo(other: Joueur): Int = score - other.score

    fun gagner(points: Int, bonus: Int = 2) {
        score += max(points, 0) +
            bonus
        val local = "${nom} {"
    }

    companion object {
        const val MAX = 10
        fun creer(nom: String): Joueur = Joueur(nom, 0, 1)
    }
}

abstract class Arme(val degats: Int) {
    abstract fun frapper(cible: Joueur): Boolean
}

class Epee : Arme(5), Rangeable {
    override fun frapper(cible: Joueur): Boolean { return true }
}

interface Rangeable

enum class Badge { OR, ARGENT, BRONZE }

object Partie {
    val joueurs = mutableListOf<Joueur>()
}

fun main() {
    println(Joueur("a", 1, 2))
}
)kt";

const Class* find(const std::vector<Class>& v, std::string_view name) {
    for (const auto& c : v) {
        if (c.name == name) return &c;
    }
    return nullptr;
}

const Attribute* attr(const Class& c, std::string_view name) {
    for (const auto& a : c.attributes) {
        if (a.name == name) return &a;
    }
    return nullptr;
}

const Operation* op(const Class& c, std::string_view name) {
    for (const auto& o : c.operations) {
        if (o.name == name) return &o;
    }
    return nullptr;
}

}  // namespace

TEST_CASE("lecture des classes Java") {
    const auto classes = parse_java(kJava);
    const Class* cmd = find(classes, "Commande");
    REQUIRE(cmd);
    CHECK(cmd->package == "com.acme.boutique");
    CHECK(cmd->kind == "class");
    CHECK(cmd->extends == std::vector<std::string>{"Document"});
    CHECK(cmd->implements == std::vector<std::string>{"Serializable", "Comparable<Commande>"});
    REQUIRE(attr(*cmd, "PREFIXE"));
    CHECK(attr(*cmd, "PREFIXE")->is_static);
    CHECK(attr(*cmd, "lignes")->type == "List<Ligne>");
    CHECK(attr(*cmd, "lignes")->visibility == '-');
    CHECK(attr(*cmd, "client")->visibility == '#');
    CHECK(attr(*cmd, "total")->visibility == '~');
    CHECK(attr(*cmd, "remise"));
    CHECK(attr(*cmd, "index")->type == "Map<String, Produit>");
    REQUIRE(op(*cmd, "Commande"));
    CHECK(op(*cmd, "Commande")->return_type.empty());
    CHECK(op(*cmd, "compareTo")->return_type == "int");
    CHECK(op(*cmd, "compareTo")->parameters.size() == 1);
    CHECK(op(*cmd, "lignes")->return_type == "List<T>");
    CHECK(op(*cmd, "lignes")->parameters.size() == 2);
    CHECK(cmd->attributes.size() == 6);
    CHECK(cmd->operations.size() == 3);

    const Class* ligne = find(classes, "Commande.Ligne");
    REQUIRE(ligne);
    CHECK(ligne->attributes.size() == 2);

    const Class* doc = find(classes, "Document");
    REQUIRE(doc);
    CHECK(doc->kind == "interface");
    CHECK(op(*doc, "titre")->is_abstract);
    CHECK_FALSE(op(*doc, "resume")->is_abstract);
    CHECK(op(*doc, "titre")->visibility == '+');

    const Class* statut = find(classes, "Statut");
    REQUIRE(statut);
    CHECK(statut->literals == std::vector<std::string>{"NOUVELLE", "PAYEE", "ANNULEE"});
    CHECK(attr(*statut, "code"));

    const Class* produit = find(classes, "Produit");
    REQUIRE(produit);
    CHECK(produit->kind == "record");
    CHECK(produit->attributes.size() == 2);
    CHECK(attr(*produit, "prix")->type == "double");
    CHECK(produit->implements == std::vector<std::string>{"Document"});
}

TEST_CASE("lecture des classes Kotlin") {
    const auto classes = parse_kotlin(kKotlin);
    const Class* j = find(classes, "Joueur");
    REQUIRE(j);
    CHECK(j->package == "com.acme.jeu");
    CHECK(j->kind == "data");
    CHECK(j->implements == std::vector<std::string>{"Comparable<Joueur>"});
    CHECK(attr(*j, "nom")->type == "String");
    CHECK(attr(*j, "nom")->is_final);
    CHECK_FALSE(attr(*j, "score")->is_final);
    CHECK(attr(*j, "id")->visibility == '-');
    CHECK(attr(*j, "badges")->type == "MutableList<Badge>");
    CHECK(attr(*j, "arme")->type == "Arme?");
    CHECK(attr(*j, "partie")->type == "Partie");
    CHECK(attr(*j, "MAX")->is_static);
    CHECK_FALSE(attr(*j, "local"));
    CHECK(op(*j, "compareTo")->return_type == "Int");
    CHECK(op(*j, "gagner")->parameters.size() == 2);
    CHECK(op(*j, "gagner")->parameters[1].type == "Int");
    CHECK(op(*j, "creer")->is_static);
    CHECK_FALSE(find(classes, "Joueur.Companion"));

    const Class* arme = find(classes, "Arme");
    REQUIRE(arme);
    CHECK(arme->kind == "abstract");
    CHECK(op(*arme, "frapper")->is_abstract);
    const Class* epee = find(classes, "Epee");
    REQUIRE(epee);
    CHECK(epee->extends == std::vector<std::string>{"Arme"});
    CHECK(epee->implements == std::vector<std::string>{"Rangeable"});
    CHECK(find(classes, "Rangeable")->kind == "interface");
    CHECK(find(classes, "Badge")->literals == std::vector<std::string>{"OR", "ARGENT", "BRONZE"});
    CHECK(find(classes, "Partie")->kind == "object");
    CHECK(classes.size() == 6);
}

TEST_CASE("relations deduites et JSON aller-retour") {
    Model m;
    m.classes = parse_kotlin(kKotlin);
    infer_relations(m);
    auto has = [&](std::string_view from, std::string_view to, std::string_view kind, std::string_view mult = {}) {
        for (const auto& r : m.relations) {
            if (r.from.ends_with(from) && r.to.ends_with(to) && r.kind == kind && (mult.empty() || r.multiplicity == mult)) return true;
        }
        return false;
    };
    CHECK(has("Epee", "Arme", "extends"));
    CHECK(has("Epee", "Rangeable", "implements"));
    CHECK(has("Joueur", "Badge", "association", "0..*"));
    CHECK(has("Joueur", "Arme", "association", "0..1"));
    CHECK(has("Joueur", "Partie", "association", "1"));
    layout(m);
    for (const auto& c : m.classes) CHECK((c.x != 0 || c.y != 0));
    const auto back = from_json(to_json(m));
    CHECK(back.classes.size() == m.classes.size());
    CHECK(back.relations.size() == m.relations.size());
    CHECK(back.find("com.acme.jeu.Joueur")->attributes.size() == m.find("Joueur")->attributes.size());
    CHECK(to_plantuml(m).find("com.acme.jeu.Arme <|-- com.acme.jeu.Epee") != std::string::npos);
}

TEST_CASE("code genere depuis le diagramme") {
    Model m;
    Class compte;
    compte.name = "Compte";
    compte.package = "com.banque";
    compte.kind = "abstract";
    compte.attributes = {{"solde", "double", '-', false, false}};
    compte.operations = {{"crediter", "void", {{"montant", "double"}}, '+', false, false},
                         {"interets", "double", {}, '+', false, true}};
    Class client;
    client.name = "Client";
    client.package = "com.banque.clients";
    Class epargne;
    epargne.name = "Epargne";
    epargne.package = "com.banque";
    epargne.language = Language::Kotlin;
    epargne.operations = {{"interets", "Double", {}, '+', false, false}};
    m.classes = {compte, client, epargne};
    m.relations = {{"com.banque.Compte", "com.banque.clients.Client", "association", "titulaire", "1"},
                   {"com.banque.clients.Client", "com.banque.Compte", "association", "", "0..*"},
                   {"com.banque.Epargne", "com.banque.Compte", "extends", "", ""}};
    const auto java = class_source(m.classes[0], m);
    CHECK(java.find("package com.banque;") == 0);
    CHECK(java.find("import com.banque.clients.Client;") != std::string::npos);
    CHECK(java.find("public abstract class Compte {") != std::string::npos);
    CHECK(java.find("private double solde;") != std::string::npos);
    CHECK(java.find("private Client titulaire;") != std::string::npos);
    CHECK(java.find("public void crediter(double montant) {") != std::string::npos);
    CHECK(java.find("public abstract double interets();") != std::string::npos);
    const auto cl = class_source(m.classes[1], m);
    CHECK(cl.find("import java.util.List;") != std::string::npos);
    CHECK(cl.find("private List<Compte> comptes;") != std::string::npos);
    const auto kt = class_source(m.classes[2], m);
    CHECK(kt.find("class Epargne : Compte() {") != std::string::npos);
    CHECK(kt.find("fun interets(): Double {") != std::string::npos);
    // Le code genere se relit a l'identique.
    const auto reparsed = parse_java(java);
    REQUIRE(reparsed.size() == 1);
    CHECK(reparsed[0].attributes.size() == 2);
    CHECK(reparsed[0].operations.size() == 2);

    // Fusion dans un fichier existant : seuls les membres manquants.
    const std::string existing = "package com.banque;\n\npublic abstract class Compte {\n    private double solde;\n}\n";
    const auto merged = merge_into(existing, m.classes[0], m);
    REQUIRE(merged);
    CHECK(merged->find("private double solde;") == merged->rfind("private double solde;"));
    CHECK(merged->find("private Client titulaire;") != std::string::npos);
    CHECK(merged->find("public abstract double interets();") != std::string::npos);
    CHECK(merged->ends_with("}\n"));
    CHECK(parse_java(*merged)[0].operations.size() == 2);
    // Classe Kotlin sans corps.
    const auto kmerged = merge_into("package com.banque\n\nclass Epargne(val taux: Double) : Compte()\n", m.classes[2], m);
    REQUIRE(kmerged);
    CHECK(kmerged->find("class Epargne(val taux: Double) : Compte() {\n") != std::string::npos);
    CHECK(parse_kotlin(*kmerged)[0].operations.size() == 1);
}

TEST_CASE("extraction d'un projet et generation sur disque") {
    const fs::path d = fs::temp_directory_path() / "europa-uml-test";
    fs::remove_all(d);
    fs::create_directories(d / "src/main/java/com/acme/boutique");
    std::ofstream(d / "src/main/java/com/acme/boutique/Commande.java") << kJava;
    fs::create_directories(d / "target/classes");
    std::ofstream(d / "target/classes/Ignore.java") << "class Ignore {}";
    auto m = extract(d, d);
    CHECK(m.find("Commande"));
    CHECK_FALSE(m.find("Ignore"));
    CHECK(m.find("Commande")->file == "src/main/java/com/acme/boutique/Commande.java");
    // Nouvelle classe dessinee, et operation ajoutee a une classe existante.
    Class facture;
    facture.name = "Facture";
    facture.package = "com.acme.boutique.compta";
    m.classes.push_back(facture);
    m.relations.push_back({"com.acme.boutique.compta.Facture", "com.acme.boutique.Commande", "association", "commande", "1"});
    m.find("Produit")->operations.push_back({"remiser", "double", {{"taux", "double"}}, '+', false, false});
    const auto report = generate(m, d, d);
    CHECK(report.created == std::vector<std::string>{"src/main/java/com/acme/boutique/compta/Facture.java"});
    CHECK(report.updated == std::vector<std::string>{"src/main/java/com/acme/boutique/Commande.java"});
    CHECK(report.skipped.size() == 1);  // Commande.Ligne : imbriquee
    std::stringstream s;
    {
        // Ferme avant remove_all (Windows refuse de supprimer un fichier ouvert).
        std::ifstream in(d / "src/main/java/com/acme/boutique/compta/Facture.java");
        s << in.rdbuf();
    }
    CHECK(s.str().find("import com.acme.boutique.Commande;") != std::string::npos);
    CHECK(s.str().find("private Commande commande;") != std::string::npos);
    // Deuxieme generation : plus rien a changer.
    auto again = extract(d, d);
    for (auto& c : again.classes) {
        if (const auto* o = m.find(c.qualified())) c.operations = o->operations;
    }
    const auto second = generate(again, d, d);
    CHECK(second.created.empty());
    CHECK(second.updated.empty());
    fs::remove_all(d);
}
