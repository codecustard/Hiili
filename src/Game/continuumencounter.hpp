#pragma once

// A Continuum encounter: waves of creatures and a boss, made by another game, fought in Hiili (the admins' /continuum run,
// Server/servercontinuum.cpp). Two shapes of record are read:
//   - kind "encounter" (Continuum proposal 0007, github.com/codecustard/continuum/pull/11, a draft): body.waves[] in
//     order, each with creatures[] of { is (the game's own word), like (a plain noun), count, boss?, size?, traits? }, and
//     body.boss { is, like, name };
//   - kind "run" (Every One Counts' own, described by hand): body.file.waves[], each with foes[] of { foe, count, boss?,
//     lane? }, and body.file.boss { id, name, short }.
// Each creature becomes the Hiili animal nearest its words (foeSpecies: a goose a duck, a billy goat a mountain goat, a
// toddler a meerkat), else a stand-in. The game's own numbers (hp, atk, lanes' meaning) are not Hiili's and are left out.
// No network, no keys: the record's text is given. Every string in it is a stranger's: shown (cleaned, cut), never acted on.

#include <cstdint>
#include <string>
#include <vector>

namespace Tomulo {
    namespace Continuum {
        struct Foe {
            // The record's word ("goose", "eoc/goose") and its plain noun ("goose"; the word without its namespace when the
            // record gives none).
            std::string word;
            std::string like;
            // As many as the record says (fewer may come: scaledCount).
            int count = 1;
            bool boss = false;
            // The record's lane, if any: the foes of one lane come from the same side.
            std::string lane;
            // The Hiili animal it is (Net::Species), and its name; matched false: no animal like it, a stand-in.
            uint8_t species = 0;
            std::string as;
            bool matched = false;
            // A run's foe with a picture of its own (body.file.foes[].art, a path in the record's assets): that path, and
            // its look in Encounter::looks once the loader has read it (-1: none, drawn as the Hiili animal).
            std::string art;
            int look = -1;
        };
        // A foe's own picture, cut to what is not see-through and down to at most LookSide pixels on a side: RGBA, a row at
        // a time from the top. Drawn in Hiili as a flat figure of voxels that walks as its animal does (Client/chickenview.cpp).
        struct Look {
            // Its picture's path, and the name of the first foe drawn with it ("Raider").
            std::string art, name;
            int width = 0, height = 0;
            std::vector<uint8_t> rgba;
        };
        constexpr int LookSide = 40;
        // A foe's picture from a file's bytes: PNG or JPG (a WebP is not read), cut to what is not see-through and shrunk
        // to at most LookSide on a side (Game/continuummodel.cpp, where the picture reader is). False: not one Hiili reads.
        bool readLook(const std::string& bytes, Look& look);
        struct Wave {
            std::string name;
            std::string tip;
            std::vector<Foe> foes;
        };
        struct Encounter {
            // "run" or "encounter", and the record's game, id and name, its one line, and its boss's name.
            std::string kind, game, id, name, blurb, bossName;
            // In order; the boss's wave last.
            std::vector<Wave> waves;
            // What was read but not used (the game's own numbers), for the admin.
            std::vector<std::string> notes;
            // The record's assets (path -> blob id, URL or file name), and the foes' pictures read from them
            // (ContinuumLoader).
            std::vector<std::pair<std::string, std::string>> assets;
            std::vector<Look> looks;
        };
        // At most this many waves and creature entries in one wave are read, and this many of one entry.
        constexpr size_t MaxWaves = 32, MaxWaveEntries = 32;
        constexpr int MaxFoeCount = 1000;

        // Reads a record's text: false (and why) if it is not an encounter or a run.
        bool readEncounter(const std::string& text, Encounter& encounter, std::string& error);
        // The Hiili animal for a creature's words (plain noun first, then the game's word): what it is called here, and
        // whether it is like it (false: a stand-in, a big one for a boss).
        uint8_t foeSpecies(const std::string& like, const std::string& word, bool boss, std::string& as, bool& matched);
        // How many of a wave's foe come in Hiili: a wave of more than maxFoes in all is scaled down to that (each at least
        // one); a boss is never scaled, but at most 3 of it.
        int scaledCount(const Wave& wave, const Foe& foe, int maxFoes);
    }
}
