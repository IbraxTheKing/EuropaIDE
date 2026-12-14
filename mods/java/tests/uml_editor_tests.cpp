#include <catch2/catch_test_macros.hpp>

#include "uml_editor.hpp"

using namespace eu::javamod::uml;
using eu::Json;

namespace {

const char* kModel = R"({
  "version": 1,
  "classes": [
    {"id": "com.acme.Compte", "name": "Compte", "package": "com.acme", "kind": "abstract",
     "attributes": [{"name": "solde", "type": "double", "visibility": "-"}],
     "operations": [{"name": "deposer", "returnType": "void", "visibility": "+", "parameters": [{"name": "montant", "type": "double"}]}],
     "x": 60, "y": 40},
    {"id": "com.acme.Client", "name": "Client", "package": "com.acme", "kind": "class", "x": 360, "y": 40}
  ],
  "relations": [{"from": "com.acme.Client", "to": "com.acme.Compte", "kind": "aggregation", "label": "comptes", "multiplicity": "0..*"}]
})";

const Json* node(const Json& reply, const std::string& id) {
    for (const auto& n : reply["document"]["nodes"]) {
        if (n.value("id", std::string()) == id) return &n;
    }
    return nullptr;
}

}  // namespace

TEST_CASE("syntaxe UML des membres", "[uml-editor]") {
    const Json a = parse_attribute("- solde : double");
    REQUIRE(a.is_object());
    CHECK(a["name"] == "solde");
    CHECK(a["type"] == "double");
    CHECK(attribute_text(a) == "- solde : double");

    const Json o = parse_operation("+ payer(montant: double) : boolean");
    REQUIRE(o.is_object());
    CHECK(o["name"] == "payer");
    CHECK(o["returnType"] == "boolean");
    CHECK(operation_text(o) == "+ payer(montant: double) : boolean");

    CHECK(parse_attribute("").is_null());
    CHECK(parse_operation("pas une operation").is_null());
}

TEST_CASE("document de graphe d'un diagramme", "[uml-editor]") {
    Editor ed;
    const Json r = ed.open("s1", "/w/d.uml.json", kModel);
    CHECK(r["modified"] == false);
    const Json* compte = node(r, "com.acme.Compte");
    REQUIRE(compte);
    CHECK((*compte)["header"][0]["text"] == "Compte");
    CHECK((*compte)["header"][1]["text"] == "com.acme");
    CHECK((*compte)["header"][0]["italic"] == true);
    CHECK((*compte)["sections"][0][0]["id"] == "attr:0");
    CHECK((*compte)["sections"][1][0]["text"] == "+ deposer(montant: double) : void");
    const auto& edge = r["document"]["edges"][0];
    CHECK(edge["id"] == "r0");
    CHECK(edge["start"] == "diamond");
    CHECK(edge["label"] == "comptes  0..*");
    CHECK(r["document"]["tools"].size() == 8);
}

TEST_CASE("modifications et enregistrement", "[uml-editor]") {
    Editor ed;
    ed.open("s", "/w/d.uml.json", kModel);

    // Nouvelle classe a la position du double-clic, dans le paquet de la selection.
    Json r = ed.edit("s", Json{{"kind", "create"}, {"at", {200, 300}}, {"value", "interface Payable"}, {"selection", {{"node", "com.acme.Client"}}}});
    CHECK(r["modified"] == true);
    CHECK(r["select"]["node"] == "com.acme.Payable");
    REQUIRE(node(r, "com.acme.Payable"));
    CHECK((*node(r, "com.acme.Payable"))["y"] == 300);

    // Realisation : relation et liste implements de la classe.
    r = ed.edit("s", Json{{"kind", "connect"}, {"from", "com.acme.Client"}, {"to", "com.acme.Payable"}, {"edgeKind", "implements"}});
    CHECK(r["select"]["edge"] == "r1");
    CHECK(r["document"]["edges"][1]["line"] == "dashed");

    // Membre ajoute, modifie, puis supprime par un texte vide.
    r = ed.edit("s", Json{{"kind", "tool"}, {"tool", "addAttribute"}, {"value", "- nom : String"}, {"selection", {{"node", "com.acme.Client"}}}});
    CHECK(r["select"]["item"] == "attr:0");
    r = ed.edit("s", Json{{"kind", "edit"}, {"node", "com.acme.Client"}, {"item", "attr:0"}, {"value", "+ payer() : boolean"}});
    CHECK((*node(r, "com.acme.Client"))["sections"][1][0]["text"] == "+ payer() : boolean");
    CHECK((*node(r, "com.acme.Client"))["sections"][0].empty());

    // Renommer : les relations suivent.
    r = ed.edit("s", Json{{"kind", "edit"}, {"node", "com.acme.Compte"}, {"value", "Account"}});
    CHECK(r["document"]["edges"][0]["to"] == "com.acme.Account");

    // Syntaxe illisible : message, modele inchange.
    r = ed.edit("s", Json{{"kind", "create"}, {"value", "1nvalide"}});
    CHECK(r.contains("message"));

    // Supprimer une classe retire ses relations.
    r = ed.edit("s", Json{{"kind", "delete"}, {"node", "com.acme.Payable"}});
    CHECK(r["document"]["edges"].size() == 1);

    const Json saved = Json::parse(ed.save("s")["text"].get<std::string>());
    CHECK(saved["classes"].size() == 2);
    CHECK(saved["classes"][1]["implements"] == Json::array({"Payable"}));
    CHECK(ed.edit("s", Json{{"kind", "move"}, {"node", "com.acme.Client"}, {"x", 10}, {"y", 20}})["modified"] == true);

    ed.close("s");
    CHECK_THROWS(ed.save("s"));
}

TEST_CASE("outils lies au projet", "[uml-editor]") {
    Editor ed;
    std::string seen;
    ed.extract = [&](const Json&, const std::string& path) {
        seen = path;
        return Json{{"model", Json::parse(kModel)}};
    };
    ed.open("s", "/w/vide.uml.json", "");
    Json r = ed.edit("s", Json{{"kind", "tool"}, {"tool", "extract"}});
    CHECK(seen == "/w/vide.uml.json");
    CHECK(r["document"]["nodes"].size() == 2);
    CHECK(r["modified"] == true);
    r = ed.edit("s", Json{{"kind", "tool"}, {"tool", "generate"}});
    CHECK(r["message"].get<std::string>().find("inconnu") != std::string::npos);
    ed.generate = [](const Json&, const std::string&) { return Json{{"created", {"a.java", "b.java"}}, {"updated", Json::array()}, {"skipped", {"c.java"}}}; };
    r = ed.edit("s", Json{{"kind", "tool"}, {"tool", "generate"}});
    CHECK(r["message"] == "Code généré : 2 fichier(s) créé(s), 0 complété(s), 1 ignoré(s).");
    CHECK_THROWS(ed.open("t", "/w/x.uml.json", "[1,2]"));
}
