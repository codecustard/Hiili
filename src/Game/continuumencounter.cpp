#include "Game/continuumencounter.hpp"
#include "Game/beasts.hpp"
#include "Game/continuum.hpp"
#include "Net/protocol.hpp"

#include "tinygltf/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>

namespace Tomulo {
    namespace Continuum {
        namespace {
            using Json = nlohmann::json;

            // A stranger's text as shown in chat: printable ASCII (the letters of Latin-1 without their accents: "piñata" is
            // "pinata"), runs of space as one, at most cut bytes.
            std::string cleaned(const std::string& text, size_t cut) {
                static const char* const latin = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
                std::string out;
                for (size_t i = 0; i < text.size() && out.size() < cut; i++) {
                    const unsigned char c = static_cast<unsigned char>(text[i]);
                    char put = ' ';
                    if (c >= 32 && c < 127) {
                        put = static_cast<char>(c);
                    } else if (c == 0xC3 && i + 1 < text.size()) {
                        const unsigned char next = static_cast<unsigned char>(text[i + 1]);
                        if (next >= 0x80 && next <= 0xBF) put = latin[next - 0x80];
                        i++;
                    } else if (c >= 0xC0) {
                        // (Another character of several bytes: one space for it.)
                        while (i + 1 < text.size() && (static_cast<unsigned char>(text[i + 1]) & 0xC0) == 0x80) i++;
                    }
                    if (put == ' ' && (out.empty() || out.back() == ' ')) continue;
                    out += put;
                }
                while (!out.empty() && out.back() == ' ') out.pop_back();
                return out;
            }
            std::string textOf(const Json& object, const char* key, size_t cut) {
                if (!object.is_object()) return std::string();
                const auto it = object.find(key);
                return it != object.end() && it->is_string() ? cleaned(it->get<std::string>(), cut) : std::string();
            }
            // A word for matching: lower case letters only ("Mother Goose" "mothergoose", "eoc/billy-goat" "billygoat").
            std::string squashed(const std::string& text) {
                std::string out;
                const size_t slash = text.rfind('/');
                for (size_t i = slash == std::string::npos ? 0 : slash + 1; i < text.size(); i++) {
                    const char c = text[i];
                    if (c >= 'a' && c <= 'z') out += c;
                    else if (c >= 'A' && c <= 'Z') out += static_cast<char>(c - 'A' + 'a');
                }
                return out;
            }
            // The words of a text, lower case ("a horse-sized duck": a, horse, sized, duck).
            std::vector<std::string> wordsOf(const std::string& text) {
                std::vector<std::string> words;
                std::string word;
                const size_t slash = text.rfind('/');
                for (size_t i = slash == std::string::npos ? 0 : slash + 1; i <= text.size(); i++) {
                    const char c = i < text.size() ? text[i] : ' ';
                    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
                        word += static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
                    } else if (!word.empty()) {
                        words.push_back(word);
                        word.clear();
                    }
                }
                return words;
            }
            // A plural made one ("geese" goose, "ponies" pony, "foxes" fox, "toddlers" toddler).
            std::string single(const std::string& word) {
                static const std::map<std::string, std::string> odd = {{"geese", "goose"}, {"mice", "mouse"}, {"oxen", "ox"}, {"children", "child"},
                                                                       {"wolves", "wolf"}, {"sheep", "sheep"}, {"deer", "deer"}, {"moose", "moose"}};
                const auto it = odd.find(word);
                if (it != odd.end()) return it->second;
                const size_t n = word.size();
                if (n > 4 && word.compare(n - 3, 3, "ies") == 0) return word.substr(0, n - 3) + "y";
                if (n > 4 && (word.compare(n - 4, 4, "ches") == 0 || word.compare(n - 4, 4, "shes") == 0 || word.compare(n - 3, 3, "xes") == 0)) return word.substr(0, n - 2);
                if (n > 3 && word.back() == 's' && word[n - 2] != 's') return word.substr(0, n - 1);
                return word;
            }

            // The Hiili animals a foe may be: the ones that walk the land (no birds of the air, sea animals, people, nor the
            // dungeon boss), by name: the first ones of Net::Species, then every beast.
            struct Named {
                std::string name;
                uint8_t species;
            };
            const std::vector<Named>& landAnimals() {
                static const std::vector<Named> all = [] {
                    namespace S = Net::Species;
                    std::vector<Named> list = {{"chicken", S::Chicken}, {"cow", S::Cow}, {"duck", S::Duck}, {"frog", S::Frog}, {"sheep", S::Sheep}, {"wolf", S::Wolf},
                                               {"horse", S::Horse}, {"unicorn", S::Unicorn}, {"pig", S::Pig}, {"crocodile", S::Crocodile}, {"chimera", S::Chimera},
                                               {"manticore", S::Manticore}};
                    for (int i = 0; i < Beasts::Count; i++) list.push_back({Beasts::List[i].name, static_cast<uint8_t>(Beasts::FirstSpecies + i)});
                    return list;
                }();
                return all;
            }
            const Named* animalNamed(const std::string& name) {
                for (const Named& one : landAnimals()) {
                    if (squashed(one.name) == squashed(name)) return &one;
                }
                return nullptr;
            }
            // Words that are not an animal's name here, and the animal they come as: the nearest in look and in how they fight.
            const std::map<std::string, std::string>& kin() {
                static const std::map<std::string, std::string> words = {
                    {"goose", "duck"}, {"mothergoose", "duck"}, {"swan", "duck"}, {"duckling", "duck"}, {"mallard", "duck"},
                    {"goat", "mountain goat"}, {"billygoat", "mountain goat"}, {"billy", "mountain goat"}, {"ram", "mountain goat"},
                    {"toddler", "meerkat"}, {"child", "meerkat"}, {"kid", "meerkat"}, {"baby", "meerkat"}, {"gnome", "meerkat"}, {"imp", "meerkat"}, {"goblin", "meerkat"},
                    {"pinata", "alpaca"}, {"llama", "alpaca"}, {"donkey", "tarpan"}, {"pony", "horse"}, {"mule", "tarpan"},
                    {"kaiju", "komodo dragon"}, {"dragon", "komodo dragon"}, {"lizard", "komodo dragon"}, {"dinosaur", "komodo dragon"}, {"gecko", "sand lizard"},
                    {"hen", "chicken"}, {"rooster", "chicken"}, {"chick", "chicken"}, {"turkey", "wild turkey"}, {"bird", "chicken"},
                    {"bull", "cow"}, {"ox", "musk ox"}, {"calf", "cow"}, {"hog", "wild boar"}, {"boar", "wild boar"}, {"piglet", "pig"}, {"lamb", "sheep"},
                    {"dog", "feral dog"}, {"hound", "feral dog"}, {"puppy", "feral dog"}, {"rat", "giant rat"}, {"mouse", "giant rat"}, {"cat", "wildcat"},
                    {"kitten", "wildcat"}, {"spider", "giant spider"}, {"scorpion", "giant scorpion"}, {"snake", "rattlesnake"}, {"serpent", "rattlesnake"},
                    {"bear", "brown bear"}, {"fox", "red fox"}, {"deer", "roe deer"}, {"stag", "red stag"}, {"monkey", "baboon"}, {"ape", "gorilla"},
                    {"toad", "frog"}, {"alligator", "crocodile"}, {"croc", "crocodile"}, {"bunny", "rabbit"}, {"hare", "rabbit"}, {"beetle", "dune scarab"},
                    {"bug", "dune scarab"}, {"tortoise", "giant tortoise"}, {"turtle", "giant tortoise"}, {"rhino", "rhinoceros"}, {"hippo", "hippopotamus"},
                    {"cougar", "lynx"}, {"puma", "lynx"}, {"panther", "jaguar"}, {"buffalo", "water buffalo"}, {"mammoth", "Mammothrax"}, {"worm", "Duneworm"}};
                return words;
            }
        }

        uint8_t foeSpecies(const std::string& like, const std::string& word, bool boss, std::string& as, bool& matched) {
            matched = true;
            for (const std::string& source : {like, word}) {
                if (source.empty()) continue;
                // The whole of it first ("mountain goat", "Mother Goose"), then its words from the last ("a horse-sized duck":
                // duck), each as it is and made one.
                std::vector<std::string> tries = {squashed(source), single(squashed(source))};
                const std::vector<std::string> words = wordsOf(source);
                for (auto it = words.rbegin(); it != words.rend(); ++it) {
                    tries.push_back(*it);
                    tries.push_back(single(*it));
                }
                for (const std::string& t : tries) {
                    if (t.empty()) continue;
                    if (const Named* animal = animalNamed(t)) {
                        as = animal->name;
                        return animal->species;
                    }
                    const auto other = kin().find(t);
                    if (other != kin().end()) {
                        const Named* animal = animalNamed(other->second);
                        if (animal != nullptr) {
                            as = animal->name;
                            return animal->species;
                        }
                    }
                }
            }
            // Nothing like it here: a dire wolf for a crowd's foe, a brown bear for a boss.
            matched = false;
            const Named* stand = animalNamed(boss ? "brown bear" : "dire wolf");
            as = stand->name;
            return stand->species;
        }

        int scaledCount(const Wave& wave, const Foe& foe, int maxFoes) {
            if (foe.boss) return std::min(foe.count, 3);
            int crowd = 0, bosses = 0;
            for (const Foe& one : wave.foes) (one.boss ? bosses : crowd) += one.boss ? std::min(one.count, 3) : one.count;
            const int room = std::max(1, maxFoes - bosses);
            if (crowd <= room) return foe.count;
            return std::max(1, static_cast<int>(std::lround(static_cast<double>(foe.count) * room / crowd)));
        }

        bool readEncounter(const std::string& text, Encounter& out, std::string& error) {
            out = Encounter();
            if (text.size() > MaxRecordBytes) {
                error = "the record is over " + std::to_string(MaxRecordBytes / 1024) + " KB";
                return false;
            }
            const Json record = Json::parse(text, nullptr, false);
            if (record.is_discarded() || !record.is_object()) {
                error = "not JSON";
                return false;
            }
            if (textOf(record, "schema", 64) != "continuum.content/0") {
                error = "not a Continuum record (schema continuum.content/0)";
                return false;
            }
            out.kind = textOf(record, "kind", 32);
            if (out.kind == "world") {
                error = "that is a world, not an encounter: /continuum load builds it";
                return false;
            }
            if (out.kind != "run" && out.kind != "encounter") {
                error = "a record of kind \"" + out.kind + "\": /continuum run reads kind \"encounter\" or \"run\"";
                return false;
            }
            out.game = textOf(record, "game", 64);
            out.id = textOf(record, "id", 64);
            out.name = textOf(record, "name", 80);
            const auto bodyAt = record.find("body");
            if (bodyAt == record.end() || !bodyAt->is_object()) {
                error = "no body";
                return false;
            }
            const Json& body = *bodyAt;
            out.blurb = textOf(body, "blurb", 200);
            const bool run = out.kind == "run";
            // A run's waves are in its game's own file (body.file); an encounter's in its body.
            const Json* holder = &body;
            if (run) {
                const auto file = body.find("file");
                if (file == body.end() || !file->is_object()) {
                    error = "a run with no body.file";
                    return false;
                }
                holder = &*file;
            }
            // A run's foes are described once (body.file.foes[]: id, name, art): matched by their name ("Komodo dragon"),
            // not their id ("hb-komodo"), and drawn as their own picture when Hiili can read it.
            std::map<std::string, std::pair<std::string, std::string>> described;
            if (run) {
                if (const auto foes = holder->find("foes"); foes != holder->end() && foes->is_array()) {
                    for (const Json& f : *foes) {
                        if (!f.is_object() || described.size() >= 64) continue;
                        const std::string id = textOf(f, "id", 64);
                        if (!id.empty()) described[id] = {textOf(f, "name", 64), textOf(f, "art", 128)};
                    }
                }
            }
            if (const auto assets = record.find("assets"); assets != record.end() && assets->is_object()) {
                for (auto it = assets->begin(); it != assets->end() && out.assets.size() < 64; ++it) {
                    if (it.value().is_string() && it.key().size() <= 128 && it.value().get<std::string>().size() <= 256) out.assets.push_back({it.key(), it.value().get<std::string>()});
                }
            }
            const auto wavesAt = holder->find("waves");
            if (wavesAt == holder->end() || !wavesAt->is_array() || wavesAt->empty()) {
                error = run ? "no body.file.waves" : "no body.waves";
                return false;
            }
            // The boss: its word and its name.
            std::string bossWord, bossLike;
            if (const auto boss = holder->find("boss"); boss != holder->end() && boss->is_object()) {
                bossWord = textOf(*boss, run ? "id" : "is", 64);
                bossLike = run ? textOf(*boss, "id", 64) : textOf(*boss, "like", 64);
                if (const auto d = described.find(bossWord); run && d != described.end() && !d->second.first.empty()) bossLike = d->second.first;
                out.bossName = textOf(*boss, "name", 80);
                if (out.bossName.empty()) out.bossName = bossLike;
            }
            const char* entriesKey = run ? "foes" : "creatures";
            bool numbersLeft = false;
            for (const Json& w : *wavesAt) {
                if (out.waves.size() >= MaxWaves) {
                    out.notes.push_back("only the first " + std::to_string(MaxWaves) + " waves");
                    break;
                }
                if (!w.is_object()) continue;
                Wave wave;
                wave.name = textOf(w, "name", 80);
                wave.tip = textOf(w, "tip", 160);
                const auto entries = w.find(entriesKey);
                if (entries == w.end() || !entries->is_array()) continue;
                for (const Json& e : *entries) {
                    if (wave.foes.size() >= MaxWaveEntries || !e.is_object()) continue;
                    Foe foe;
                    foe.word = textOf(e, run ? "foe" : "is", 64);
                    foe.like = run ? foe.word : textOf(e, "like", 64);
                    if (const auto d = described.find(foe.word); run && d != described.end()) {
                        if (!d->second.first.empty()) foe.like = d->second.first;
                        foe.art = d->second.second;
                    }
                    if (foe.like.empty()) foe.like = foe.word;
                    if (foe.like.empty()) continue;
                    const auto count = e.find("count");
                    foe.count = count != e.end() && count->is_number() ? static_cast<int>(std::clamp(count->get<double>(), 0.0, static_cast<double>(MaxFoeCount))) : 1;
                    if (foe.count < 1) continue;
                    const auto boss = e.find("boss");
                    foe.boss = boss != e.end() && boss->is_boolean() && boss->get<bool>();
                    foe.lane = textOf(e, "lane", 16);
                    for (const char* number : {"hp", "atk", "r", "speed"}) numbersLeft = numbersLeft || e.contains(number);
                    foe.species = foeSpecies(foe.like, foe.word, foe.boss, foe.as, foe.matched);
                    wave.foes.push_back(foe);
                }
                if (!wave.foes.empty()) out.waves.push_back(wave);
            }
            if (out.waves.empty()) {
                error = "no wave has any creature in it";
                return false;
            }
            if (numbersLeft) out.notes.push_back("the game's own numbers (hp, atk) are not Hiili's: left out");
            // The boss last: when no wave has it, a wave of its own after the others.
            if (!bossWord.empty()) {
                bool found = false;
                for (const Wave& wave : out.waves) {
                    for (const Foe& foe : wave.foes) found = found || squashed(foe.word) == squashed(bossWord);
                }
                if (!found) {
                    Wave last;
                    last.name = out.bossName;
                    Foe foe;
                    foe.word = bossWord;
                    foe.like = bossLike.empty() ? bossWord : bossLike;
                    if (const auto d = described.find(bossWord); d != described.end()) foe.art = d->second.second;
                    foe.boss = true;
                    foe.species = foeSpecies(foe.like, foe.word, true, foe.as, foe.matched);
                    last.foes.push_back(foe);
                    out.waves.push_back(last);
                }
            }
            if (out.name.empty()) out.name = out.id.empty() ? std::string("an encounter") : out.id;
            return true;
        }
    }
}
