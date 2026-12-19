// Continuum (Game/continuum.hpp) on the server. Hiili as one Continuum world (Game/continuumworld.hpp: every item kind and
// every statue standing in the world), stored on Walrus testnet by Server/continuumpublisher.hpp when an admin asks
// (/continuum publish; on a schedule only with --continuum-update-minutes): everyone's /continuum world tells where it
// is; an admin's game sends the beasts along (handleContinuumBeasts), made where the textures are. And the admins'
// /continuum pond|load, which builds a world made by another game here: read (built in, from the server's continuum
// folder, or from Walrus with its chunks and sculptures) by Server/continuumloader.hpp, laid out round the admin, its
// ground dug and filled (ponds, boulders), its pieces and statues put down. Everything is the "continuum" owner's (only admins take it down), so
// /continuum clear takes it all down again and puts the ground back. Nothing anywhere here is signed.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif
#include <enet/enet.h>

#include "server.hpp"
#include "Game/continuum.hpp"
#include "Game/continuumworld.hpp"
#include "Game/fishing.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <sstream>

namespace Tomulo {
    namespace {
        const std::string& ContinuumOwner = Building::ImportedOwner;
        // The folder (in the server's working folder) /continuum load reads <name>.world.json from.
        const std::string ContinuumFolder = "continuum";

        // The land's ground at (x, z), as Server's landHeight: looked for from 60 m over the generated ground, so a sky
        // island over it is not taken for it.
        float continuumGround(const Terrain::Field& terrain, double x, double z) {
            const float from = static_cast<float>(Terrain::generatedSurface(static_cast<int32_t>(std::lround(x * 1000.0)), static_cast<int32_t>(std::lround(z * 1000.0)), terrain.getSeed())) * 0.001f + 60.0f;
            return terrain.groundHeight(x, z, from);
        }
        // A file name an admin may give: a-z, 0-9 and '-', so nothing outside the folder is read.
        bool continuumName(const std::string& name) {
            if (name.empty() || name.size() > 64) return false;
            for (char c : name) {
                if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
            }
            return true;
        }
    }

    void Server::handleContinuumCommand(Player& player, const std::vector<std::string>& args) {
        const std::string what = args.empty() ? std::string() : args[0];
        if (what == "pond" || what == "load") {
            if (refuseWorldChange(player, 0)) {
                return;
            }
            if (continuumLoader.busy()) {
                tellPlayer(player, "A world is still being read: wait for it");
                return;
            }
            ContinuumLoader::Job job;
            job.admin = player.name;
            job.aggregator = ContinuumPublisher::TestnetAggregator;
            const std::string source = what == "pond" ? std::string("pond") : args.size() > 1 ? args[1] : std::string();
            if (source == "pond") {
                job.text = Continuum::pondRecord();
            } else if (source == "hiili") {
                // This server's own world, as other games read it (/continuum world).
                std::string published;
                continuumPublisher.latest(job.blob, published);
                if (job.blob.empty()) {
                    tellPlayer(player, "Hiili's own Continuum world isn't stored yet: /continuum publish");
                    return;
                }
            } else if (source.compare(0, 7, "walrus:") == 0) {
                job.blob = source.substr(7);
                bool sound = job.blob.size() >= 20 && job.blob.size() <= 64;
                for (char c : job.blob) sound = sound && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_');
                if (!sound) {
                    tellPlayer(player, "A walrus: reference is walrus:<blob id> (letters, digits, - and _)");
                    return;
                }
            } else {
                if (!continuumName(source)) {
                    tellPlayer(player, "/continuum load <walrus:<blob id> | hiili | name> builds a world from Walrus, this server's own, or " + ContinuumFolder
                                           + "/<name>.world.json of the server's folder (a-z, 0-9 and - in the name)");
                    return;
                }
                std::ifstream in(ContinuumFolder + "/" + source + ".world.json", std::ios::binary);
                if (!in) {
                    tellPlayer(player, "No " + ContinuumFolder + "/" + source + ".world.json in the server's folder");
                    return;
                }
                // (Read a little past the cap, so a bigger file is told as too big rather than cut.)
                job.text.resize(Continuum::MaxRecordBytes + 1);
                in.read(&job.text[0], static_cast<std::streamsize>(job.text.size()));
                job.text.resize(static_cast<size_t>(in.gcount()));
                if (job.text.empty()) {
                    tellPlayer(player, ContinuumFolder + "/" + source + ".world.json is empty");
                    return;
                }
            }
            const bool fromWalrus = !job.blob.empty();
            continuumLoader.load(std::move(job));
            tellPlayer(player, fromWalrus ? "Reading the world from Walrus testnet (its chunks and sculptures too)..." : "Reading the world...");
            return;
        }
        if (what == "run") {
            // "/continuum run <walrus:<blob id> | name>": an encounter (or a run) fought round the admin; "stop" ends it,
            // "next" sends the wave on off and brings the next.
            const std::string source = args.size() > 1 ? args[1] : std::string();
            if (source == "stop" || source == "next") {
                if (!continuumRun.on) {
                    tellPlayer(player, "No Continuum run is on");
                } else if (source == "stop") {
                    endContinuumRun("The run was stopped by " + player.name);
                } else {
                    flock.dismissFoes(continuumRun.key);
                    continuumRun.foes.clear();
                    tellContinuumRun("Wave " + std::to_string(continuumRun.wave + 1) + " was sent off by " + player.name);
                    continuumRun.wave++;
                    if (continuumRun.wave >= continuumRun.encounter.waves.size()) {
                        endContinuumRun(continuumRun.encounter.name + " is over");
                    } else {
                        continuumRun.nextWaveAt = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count() + 1.0;
                    }
                }
                return;
            }
            if (source.empty()) {
                if (continuumRun.on) {
                    const Continuum::Encounter& run = continuumRun.encounter;
                    double nearest = 1e18, farthest = 0.0;
                    const Tomulo::GameObject* me = scene.findById(player.id);
                    for (uint32_t id : continuumRun.foes) {
                        const Chickens::Chicken* foe = flock.find(id);
                        if (foe == nullptr || foe->dead || me == nullptr) continue;
                        const double d = glm::distance(foe->position, me->transform.position);
                        nearest = std::min(nearest, d), farthest = std::max(farthest, d);
                    }
                    tellPlayer(player, run.name + ": wave " + std::to_string(std::min(continuumRun.wave + 1, run.waves.size())) + " of " + std::to_string(run.waves.size()) + ", "
                                           + std::to_string(continuumRun.foes.size()) + " foes left"
                                           + (farthest > 0.0 ? " (" + std::to_string(std::lround(nearest)) + " to " + std::to_string(std::lround(farthest)) + " m from you)" : std::string()));
                }
                tellPlayer(player, "/continuum run <walrus:<blob id> | name> fights an encounter made by another game (kind \"encounter\" or \"run\") round you, wave by wave, "
                                   "the boss last (name: " + ContinuumFolder + "/<name>.run.json); /continuum run next sends a wave off, /continuum run stop ends it");
                return;
            }
            if (refuseWorldChange(player, 0)) {
                return;
            }
            if (continuumRun.on) {
                tellPlayer(player, continuumRun.encounter.name + " is still on: /continuum run stop first");
                return;
            }
            if (continuumLoader.busy()) {
                tellPlayer(player, "A Continuum record is still being read: wait for it");
                return;
            }
            ContinuumLoader::Job job;
            job.admin = player.name;
            job.aggregator = ContinuumPublisher::TestnetAggregator;
            job.encounter = true;
            if (source.compare(0, 7, "walrus:") == 0) {
                job.blob = source.substr(7);
                bool sound = job.blob.size() >= 20 && job.blob.size() <= 64;
                for (char c : job.blob) sound = sound && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_');
                if (!sound) {
                    tellPlayer(player, "A walrus: reference is walrus:<blob id> (letters, digits, - and _)");
                    return;
                }
            } else {
                if (!continuumName(source)) {
                    tellPlayer(player, "/continuum run <walrus:<blob id> | name>: name is " + ContinuumFolder + "/<name>.run.json of the server's folder (a-z, 0-9 and - in the name)");
                    return;
                }
                job.folder = ContinuumFolder;
                std::ifstream in(ContinuumFolder + "/" + source + ".run.json", std::ios::binary);
                if (!in) {
                    tellPlayer(player, "No " + ContinuumFolder + "/" + source + ".run.json in the server's folder");
                    return;
                }
                job.text.resize(Continuum::MaxRecordBytes + 1);
                in.read(&job.text[0], static_cast<std::streamsize>(job.text.size()));
                job.text.resize(static_cast<size_t>(in.gcount()));
                if (job.text.empty()) {
                    tellPlayer(player, ContinuumFolder + "/" + source + ".run.json is empty");
                    return;
                }
            }
            const bool fromWalrus = !job.blob.empty();
            continuumLoader.load(std::move(job));
            tellPlayer(player, fromWalrus ? "Reading the encounter from Walrus testnet..." : "Reading the encounter...");
            return;
        }
        if (what == "clear") {
            if (refuseWorldChange(player, 0)) {
                return;
            }
            if (continuumRun.on) {
                endContinuumRun("The run was stopped (/continuum clear)");
            }
            const auto clearing = std::chrono::steady_clock::now();
            std::vector<std::pair<uint32_t, glm::dvec3>> ours;
            std::vector<uint64_t> statues;
            for (const auto& entry : world.getObjects()) {
                if (entry.second.owner == ContinuumOwner) {
                    ours.push_back({entry.first, entry.second.position});
                    if (entry.second.asset == Building::StatueAsset) statues.push_back(entry.second.uid);
                }
            }
            for (uint64_t uid : statues) {
                world.setSculpt(uid, Sculpt::Block());
                world.setSculptState(uid, Sculpt::State());
                world.statueNames.erase(uid);
            }
            for (const auto& one : ours) {
                world.remove(scene, one.first);
                sendObjectRemoved(one.first, one.second);
            }
            // The ponds' water taken away, then the ground as it was: the ponds dug and the boulders, undone newest first.
            for (const ContinuumWater& kept : continuumWaters) {
                double x0 = 1e18, z0 = 1e18, x1 = -1e18, z1 = -1e18;
                for (size_t e : kept.water) {
                    const Continuum::Earthwork& work = kept.shape.earth[e];
                    for (const auto& end : {std::make_pair(work.x, work.z), std::make_pair(work.kind == Continuum::Earthwork::Kind::Channel ? work.x2 : work.x, work.kind == Continuum::Earthwork::Kind::Channel ? work.z2 : work.z)}) {
                        x0 = std::min(x0, end.first - work.radius), x1 = std::max(x1, end.first + work.radius);
                        z0 = std::min(z0, end.second - work.radius), z1 = std::max(z1, end.second + work.radius);
                    }
                }
                Terrain::Edit dry;
                if (terrain.dryArea(kept.ox + x0 - 8.0, kept.oz + z0 - 8.0, kept.ox + x1 + 8.0, kept.oz + z1 + 8.0, dry) > 0) {
                    dry.center.y = kept.level;
                    broadcastTerrainEdit(dry, 0, 0);
                }
            }
            continuumWaters.clear();
            // Its koi out of the water.
            if (flock.removePets(ContinuumOwner) > 0) syncPets();
            const size_t earthworks = continuumEarth.size();
            for (auto it = continuumEarth.rbegin(); it != continuumEarth.rend(); ++it) {
                terrain.undo(*it);
                Terrain::Edit back;
                back.kind = it->kind;
                back.material = it->material;
                back.center = it->center;
                back.changes.assign(it->previous.rbegin(), it->previous.rend());
                back.water.assign(it->waterPrevious.rbegin(), it->waterPrevious.rend());
                broadcastTerrainEdit(back, 0, 0);
            }
            continuumEarth.clear();
            terrainDirty = true;
            std::cout << "[server] Continuum: cleared in " << static_cast<int>(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - clearing).count()) << " ms" << std::endl;
            std::cout << "[server] admin " << player.name << " took down " << ours.size() << " Continuum pieces and " << earthworks << " earthworks" << std::endl;
            tellPlayer(player, "Took down " + std::to_string(ours.size()) + " pieces of Continuum worlds" + (earthworks > 0 ? " and put the ground back" : ""));
            return;
        }
        if (what == "roll") {
            // "/continuum roll [table] [seed]": continuum.roll/0 on the world last built, the same answer in any game.
            std::shared_ptr<const Continuum::Record> record;
            if (continuumText.empty() || !Continuum::validate(continuumText, &record).ok) {
                tellPlayer(player, "No Continuum world built since the server started: /continuum pond");
                return;
            }
            const std::vector<std::string> tables = Continuum::tables(*record);
            const std::string table = args.size() > 1 ? args[1] : (tables.empty() ? std::string() : tables.front());
            const std::string seed = args.size() > 2 ? args[2] : player.name + "-" + std::to_string(static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count()));
            Continuum::Outcome outcome;
            std::string error;
            if (!Continuum::roll(*record, table, seed, outcome, error)) {
                tellPlayer(player, error);
                return;
            }
            tellPlayer(player, "Rolled " + table + " with seed \"" + seed + "\" (practice): " + Continuum::wrapSign(outcome.says, 80, 1));
            return;
        }
        if (what == "ponds") {
            // How the water built stands: its depth over the floor in each pond's middle and on its shelf, and whether any of
            // it runs outside its bank.
            if (continuumWaters.empty()) {
                tellPlayer(player, "No Continuum ponds since the server started (or since /continuum clear)");
                return;
            }
            std::ostringstream told;
            told << std::fixed << std::setprecision(2);
            int n = 0;
            for (const ContinuumWater& kept : continuumWaters) {
                for (size_t e : kept.water) {
                    const Continuum::Earthwork& work = kept.shape.earth[e];
                    if (work.kind != Continuum::Earthwork::Kind::Pond) continue;
                    auto depthAt = [&](double px, double pz) {
                        const float floor = terrain.groundHeight(kept.ox + px, kept.oz + pz, kept.level + 1.0f);
                        const float top = terrain.waterTopAt(kept.ox + px, floor + 0.05f, kept.oz + pz);
                        return top > -1e8f ? top - floor : 0.0f;
                    };
                    float shelf = 1e9f;
                    int wet = 0, samples = 0;
                    for (int k = 0; k < 8; k++) {
                        const double a = 6.2831853 * k / 8.0, r = Continuum::pondShelfAt(Continuum::rimAt(work, work.x + std::cos(a), work.z + std::sin(a)));
                        const double px = work.x + std::cos(a) * r, pz = work.z + std::sin(a) * r;
                        // (Not where a channel runs out of it: that is deeper.)
                        if (std::fabs(Continuum::waterDepthAt(kept.shape, kept.water, px, pz) - Continuum::PondShelf) < 0.01) shelf = std::min(shelf, depthAt(px, pz));
                    }
                    for (int k = 0; k < 24; k++) {
                        const double a = 6.2831853 * k / 24.0, out = Continuum::rimAt(work, work.x + std::cos(a), work.z + std::sin(a)) + 3.0;
                        const double px = work.x + std::cos(a) * out, pz = work.z + std::sin(a) * out;
                        if (Continuum::waterEdgeAt(kept.shape, kept.water, px, pz) < 1.5) continue;
                        samples++;
                        if (depthAt(px, pz) > 0.02f) wet++;
                    }
                    told << (n++ ? "; " : "") << "pond " << n << ": level " << kept.level << ", middle " << depthAt(work.x, work.z) << " m deep, shelf " << shelf << " m, " << wet << "/" << samples
                         << " wet outside, floor " << terrain.groundHeight(kept.ox + work.x, kept.oz + work.z, kept.level + 1.0f) << " dug to " << kept.level - Continuum::PondDepth;
                }
            }
            tellPlayer(player, told.str());
            return;
        }
        if (what == "publish") {
            if (continuumPublisher.busy()) {
                tellPlayer(player, "An update of Hiili's Continuum world is already on its way");
                return;
            }
            startContinuumUpdate(player.name);
            tellPlayer(player, std::string("Updating Hiili's Continuum world") + (continuumPublisher.storing() ? " on Walrus testnet..." : " (written to continuum/world only: storing is off)..."));
            return;
        }
        tellPlayer(player, "/continuum world tells where other games load Hiili (every item kind and every statue, one Continuum world); /continuum publish updates it now");
        tellPlayer(player, "/continuum pond builds a world made by another game (Continuum's test pond) just north of you, in Hiili: its water a pond, its creatures, people and plants statues");
        tellPlayer(player, "/continuum load <walrus:<blob id> | hiili | name> builds one from Walrus (with its chunks and sculptures), this server's own, or " + ContinuumFolder
                               + "/<name>.world.json; /continuum roll [table] [seed]; /continuum ponds tells how its water stands; /continuum clear takes it all down and puts the ground back");
        tellPlayer(player, "/continuum run <walrus:<blob id> | name> fights an encounter made by another game round you, wave by wave, the boss last (/continuum run tells more)");
    }

    // ---- Building a world read by the loader ----
    void Server::buildContinuum(const ContinuumLoader::Done& done) {
        Player* player = findPlayerByName(done.admin);
        if (!done.ok) {
            std::cout << "[server] Continuum: reading a world for " << done.admin << " failed: " << done.error << std::endl;
            if (player != nullptr) tellPlayer(*player, "Reading the world failed: " + done.error);
            return;
        }
        const Tomulo::GameObject* body = player != nullptr ? scene.findById(player->id) : nullptr;
        if (body == nullptr || !worldOpen()) {
            return;
        }
        const Continuum::Plan& plan = done.plan;
        // The start place a few meters north of the admin, who stands south of it (on its path, if it has one there).
        double startHalf = 8.0;
        for (const Continuum::Plan::Plot& plot : plan.plots) {
            if (plot.x == 0.0 && plot.z == 0.0) startHalf = plot.side * 0.5;
        }
        const double ox = std::round(body->transform.position.x), oz = std::round(body->transform.position.z - startHalf - 3.0);
        const auto started = std::chrono::steady_clock::now();

        // The ground first: ponds dug and filled, boulders of stone (each edit kept, so /continuum clear puts it back).
        int ponds = 0, boulders = 0;
        auto keep = [&](Terrain::Edit& edit) {
            if (edit.changes.empty() && edit.water.empty()) return;
            broadcastTerrainEdit(edit, 0, 0);
            fellTrees(edit);
            continuumEarth.push_back(std::move(edit));
        };
        // Each water (a pond, or ponds joined by channels) at one level: under the lowest ground round it, so nothing runs
        // out of it. Its ground is shaped in one go: the floor under the water (a deep middle, a shelf for lilies, a beach),
        // a bank round it raised where the ground is lower than that and cut back where it is steeper than loose ground
        // stands; then it is filled to its level.
        // (Ponds joined on paper but on ground more than 2 m apart in height are each a water of their own: one level
        // would dig deep into the hill under the higher.)
        std::vector<std::vector<size_t>> waters;
        for (const std::vector<size_t>& water : Continuum::waters(plan)) {
            float lowest = 1e9f, highest = -1e9f;
            for (size_t e : water) {
                if (plan.earth[e].kind != Continuum::Earthwork::Kind::Pond) continue;
                const float middle = continuumGround(terrain, ox + plan.earth[e].x, oz + plan.earth[e].z);
                lowest = std::min(lowest, middle), highest = std::max(highest, middle);
            }
            if (highest - lowest <= 0.6f) {
                waters.push_back(water);
                continue;
            }
            for (size_t e : water) {
                if (plan.earth[e].kind == Continuum::Earthwork::Kind::Pond) waters.push_back({e});
            }
        }
        std::vector<float> levels(waters.size(), std::nanf(""));
        for (size_t wi = 0; wi < waters.size(); wi++) {
            const std::vector<size_t>& water = waters[wi];
            double x0 = 1e18, z0 = 1e18, x1 = -1e18, z1 = -1e18;
            float level = 1e9f;
            bool parcel = false;
            for (size_t e : water) {
                const Continuum::Earthwork& work = plan.earth[e];
                const double r = work.radius * (1.0 + work.wobble) + (work.kind == Continuum::Earthwork::Kind::Channel ? Continuum::ChannelBend : 0.0);
                x0 = std::min({x0, work.x - r, work.kind == Continuum::Earthwork::Kind::Channel ? work.x2 - r : work.x - r});
                x1 = std::max({x1, work.x + r, work.kind == Continuum::Earthwork::Kind::Channel ? work.x2 + r : work.x + r});
                z0 = std::min({z0, work.z - r, work.kind == Continuum::Earthwork::Kind::Channel ? work.z2 - r : work.z - r});
                z1 = std::max({z1, work.z + r, work.kind == Continuum::Earthwork::Kind::Channel ? work.z2 + r : work.z + r});
                if (work.kind != Continuum::Earthwork::Kind::Pond) continue;
                // Its level by the ground in its ponds' middles, a little lower (up to 0.6 m under it) where the ground round
                // falls away (on a slope): a bank raised there is ground nobody's grass grows on, a pond lying low in its
                // hollow looks as if it was always there.
                const float middle = continuumGround(terrain, ox + work.x, oz + work.z);
                if (foreignParcel(*player, glm::dvec3(ox + work.x, middle, oz + work.z)) != nullptr) parcel = true;
                float rimLow = middle;
                for (int k = 0; k < 24; k++) {
                    const double a = 6.2831853 * k / 24.0, out = Continuum::rimAt(work, work.x + std::cos(a), work.z + std::sin(a)) + 0.6;
                    rimLow = std::min(rimLow, continuumGround(terrain, ox + work.x + std::cos(a) * out, oz + work.z + std::sin(a) * out));
                }
                level = std::min(level, std::min(middle - 0.15f, std::max(rimLow - 0.4f, middle - 0.6f)));
            }
            if (parcel || level > 1e8f) continue;
            levels[wi] = level;
            // The bank: no steeper than 0.6 m a meter near the water (as loose ground stands), then eased back into the land as it was by the
            // margin's end (no step where the shaping stops).
            const double margin = 10.0;
            Terrain::Edit edit;
            terrain.shapeGround(ox + x0 - margin, oz + z0 - margin, ox + x1 + margin, oz + z1 + margin, [&](double x, double z, float ground) {
                const double px = x - ox, pz = z - oz;
                const double depth = Continuum::waterDepthAt(plan, water, px, pz);
                if (!std::isnan(depth)) return level - static_cast<float>(depth);
                const double edge = Continuum::waterEdgeAt(plan, water, px, pz);
                if (edge > margin) return std::nanf("");
                const float bank = level + static_cast<float>(Continuum::PondBank);
                const float low = bank - static_cast<float>(std::max(0.0, edge - 1.0) * 0.6), high = bank + static_cast<float>(edge * 0.6);
                const float held = std::clamp(ground, low, high);
                const double t = std::clamp((edge - margin * 0.4) / (margin * 0.6), 0.0, 1.0), ease = t * t * (3.0 - 2.0 * t);
                const float target = held + (ground - held) * static_cast<float>(ease);
                if (std::fabs(target - ground) < 0.1f) return std::nanf("");
                return target;
            }, Terrain::Soil, edit);
            keep(edit);
            // Filled to its level at once, level (not poured to run: water runs only where someone is near, and the admin may
            // walk away).
            Terrain::Edit filling;
            terrain.fillWater(ox + x0, oz + z0, ox + x1, oz + z1, level, [&](double x, double z) { return !std::isnan(Continuum::waterDepthAt(plan, water, x - ox, z - oz)); }, filling);
            keep(filling);
            for (size_t e : water) ponds += plan.earth[e].kind == Continuum::Earthwork::Kind::Pond ? 1 : 0;
            {
                ContinuumWater kept;
                kept.ox = ox;
                kept.oz = oz;
                kept.shape.earth = plan.earth;
                kept.water = water;
                kept.level = level;
                continuumWaters.push_back(std::move(kept));
            }
        }
        for (const Continuum::Earthwork& work : plan.earth) {
            if (work.kind != Continuum::Earthwork::Kind::Boulder) continue;
            const double cx = ox + work.x, cz = oz + work.z;
            const float ground = continuumGround(terrain, cx, cz);
            if (foreignParcel(*player, glm::dvec3(cx, ground, cz)) != nullptr) continue;
            Terrain::Edit edit;
            terrain.place(Terrain::Rock, static_cast<float>(work.radius), glm::dvec3(cx, ground + work.radius * 0.35, cz), glm::vec3(0.0f, 1.0f, 0.0f), 1u << 30, edit);
            keep(edit);
            boulders++;
        }
        if (!plan.earth.empty()) terrainDirty = true;

        // Where each piece stands: what isn't a statue and stands over water floats on it (a dock's planks, a floating
        // lantern); a statue stands on the ground (a lily on the pond's shelf, a fish over its floor by its lift); the
        // statues of one object all on the lowest ground under them.
        auto waterLevelAt = [&](double px, double pz) {
            for (size_t wi = 0; wi < waters.size(); wi++) {
                if (!std::isnan(levels[wi]) && Continuum::waterDepthAt(plan, waters[wi], px, pz) > 0.08) return levels[wi];
            }
            return std::nanf("");
        };
        std::map<int, float> groupGround;
        for (const Continuum::Piece& piece : plan.pieces) {
            if (piece.group == 0) continue;
            const float ground = continuumGround(terrain, ox + piece.x, oz + piece.z);
            auto found = groupGround.find(piece.group);
            if (found == groupGround.end() || ground < found->second) groupGround[piece.group] = ground;
        }
        int down = 0, onParcels = 0, statues = 0;
        std::map<std::string, int> refused;
        for (size_t p = 0; p < plan.pieces.size(); p++) {
            const Continuum::Piece& piece = plan.pieces[p];
            const double x = ox + piece.x, z = oz + piece.z;
            const glm::dvec3 spot(x, continuumGround(terrain, x, z), z);
            if (foreignParcel(*player, spot) != nullptr) {
                onParcels++;
                continue;
            }
            const bool statue = piece.asset == Building::StatueAsset;
            if (statue && (piece.sculpture == nullptr || piece.sculpture->block.empty())) continue;
            float ground = static_cast<float>(spot.y);
            if (piece.group != 0) ground = groupGround[piece.group];
            const float water = waterLevelAt(piece.x, piece.z);
            // (On a dock's platform: a plank over the water's top.)
            if (!statue && !std::isnan(water) && water > ground) ground = water + (piece.onDeck ? 0.13f : 0.0f);
            // A path's plank leans with the ground under it (over the water it lies level).
            double slopeX = 0.0, slopeZ = 0.0;
            if (piece.followsGround && std::isnan(water)) {
                slopeX = continuumGround(terrain, x + 0.5, z) - continuumGround(terrain, x - 0.5, z);
                slopeZ = continuumGround(terrain, x, z + 0.5) - continuumGround(terrain, x, z - 0.5);
            }
            Building::PlacedObject added;
            const Building::Result result = Continuum::put(world, scene, piece, x, ground + piece.lift, z, ContinuumOwner, added, slopeX, slopeZ);
            if (result != Building::Result::Ok) {
                refused[Building::resultText(result)]++;
                continue;
            }
            down++;
            sendAt(added.position, Net::encode(objectAddMessage(added)));
            if (piece.sculpture != nullptr && added.asset == Building::StatueAsset) {
                world.setSculpt(added.uid, piece.sculpture->block);
                world.setSculptState(added.uid, piece.sculpture->state);
                world.fitStatue(scene, added.id, world.getSculpt(added.uid));
                if (!piece.sculpture->name.empty()) world.statueNames[added.uid] = piece.sculpture->name;
                broadcastSculpt(added);
                statues++;
            }
            if (!piece.text.empty()) {
                Net::SignMessage sign;
                sign.sign = added.id;
                sign.text = Building::cleanSignText(piece.text);
                world.setSignText(added.id, sign.text);
                sendAt(added.position, Net::encode(sign));
            }
        }
        // The pond's fish: Hiili's own koi let go in its water (they swim there), pets of the world's (nothing hurts them;
        // /continuum clear takes them out), each of its kind (its pet number decides it: Chickens::koiByte).
        int koi = 0;
        for (const Continuum::Plan::Swimmer& swimmer : plan.swimmers) {
            double x = ox + swimmer.x, z = oz + swimmer.z;
            float surface = 0.0f;
            if (foreignParcel(*player, glm::dvec3(x, 0.0, z)) != nullptr || !Fishing::koiSpotNear(terrain, x, z, Fishing::KoiDepth, surface)) continue;
            Breeding::Pet pet;
            pet.species = Net::Species::Koi;
            pet.tag.pet = flock.newPetNumber();
            for (int tries = 0; tries < 80 && (Tomulo::Chickens::koiByte(pet.tag.pet) & 15) != swimmer.kind; tries++) pet.tag.pet = flock.newPetNumber();
            pet.tag.name = "koi";
            pet.tag.owner = ContinuumOwner;
            pet.tag.home = glm::dvec2(x, z);
            pet.position = glm::dvec3(x, surface - 0.04f - Tomulo::Chickens::KoiDraft, z);
            pet.yaw = static_cast<float>(koi * 77 % 360);
            flock.addPet(pet);
            koi++;
        }
        if (koi > 0) syncPets();
        terrainDirty = true;
        continuumText = Continuum::recordText(*done.record);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        std::cout << "[server] admin " << done.admin << " built Continuum world " << Continuum::worldRef(*done.record) << " at " << ox << ", " << oz << ": " << down << "/"
                  << plan.pieces.size() << " pieces (" << statues << " statues), " << ponds << " ponds, " << boulders << " boulders in " << static_cast<int>(ms) << " ms (read in "
                  << static_cast<int>(done.seconds * 1000.0) << " ms)" << std::endl;
        if (player == nullptr) return;
        std::ostringstream told;
        told << "Built \"" << Continuum::wrapSign(Continuum::name(*done.record), 60, 1) << "\" (" << Continuum::worldRef(*done.record) << "), made in another game: "
             << plan.plots.size() << " places, " << down << " pieces, " << statues << " of them statues";
        if (done.modelsWanted > 0) told << " (" << done.models << " sculptures exactly as carved)";
        if (ponds > 0) told << ", " << ponds << (ponds == 1 ? " pond" : " ponds");
        if (boulders > 0) told << ", " << boulders << (boulders == 1 ? " boulder" : " boulders");
        if (koi > 0) told << ", " << koi << " koi swimming";
        if (done.chunksDeclared > 0) told << "; " << done.chunks << " of its " << done.chunksDeclared << " chunks read";
        if (plan.markers > 0) told << "; " << plan.markers << " things nobody could name, as curios with their names";
        if (onParcels > 0) told << ", " << onParcels << " left out on others' parcels";
        for (const auto& r : refused) told << ", " << r.second << " refused (" << r.first << ")";
        tellPlayer(*player, told.str());
        for (const std::string& note : plan.notes) {
            tellPlayer(*player, "  " + note);
        }
        const std::vector<std::string> tables = Continuum::tables(*done.record);
        if (!tables.empty()) {
            tellPlayer(*player, "/continuum roll " + tables.front() + " [seed] rolls it as every game that reads this world would; /continuum clear takes it all down");
        }
    }

    // ---- Hiili as one Continuum world ----
    const std::string& Server::continuumKey() {
        if (!continuumSecret.empty()) {
            return continuumSecret;
        }
        const size_t slash = config.worldPath.find_last_of("/\\");
        const std::string path = (slash == std::string::npos ? std::string() : config.worldPath.substr(0, slash + 1)) + "continuum.secret";
        std::ifstream in(path);
        std::getline(in, continuumSecret);
        if (continuumSecret.size() < 32) {
            uint8_t bytes[32];
            if (!Net::randomBytes(bytes, sizeof(bytes))) {
                // (Never a key anyone could guess: no handles until the random source works.)
                continuumSecret.clear();
                return continuumSecret;
            }
            static const char digits[] = "0123456789abcdef";
            continuumSecret.clear();
            for (uint8_t b : bytes) {
                continuumSecret += digits[b >> 4];
                continuumSecret += digits[b & 15];
            }
            std::ofstream out(path, std::ios::trunc);
            out << continuumSecret << "\n";
            if (!out) std::cout << "[server] Continuum: could not write " << path << " (owners' handles change on restart)" << std::endl;
        }
        return continuumSecret;
    }

    void Server::startContinuumUpdate(const std::string& askedBy) {
        // The statues standing in the world (in uid order), copied for the publisher's thread: every sculpture kept by a
        // placed object's uid is a sculpting table's or a statue's; only the statues are finished work standing in the world.
        ContinuumPublisher::Snapshot snapshot;
        snapshot.askedBy = askedBy;
        snapshot.unixNow = static_cast<int64_t>(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
        const std::string& key = continuumKey();
        for (const auto& entry : world.getSculpts()) {
            const Building::PlacedObject* object = world.findByUid(entry.first);
            if (object == nullptr || object->asset != Building::StatueAsset || entry.second.empty()) continue;
            // (Not what /continuum built from other games' worlds: those are their work, not Hiili's.)
            if (object->owner == ContinuumOwner) continue;
            Continuum::Statue statue;
            statue.uid = entry.first;
            statue.sculpture.block = entry.second;
            statue.sculpture.state = world.getSculptState(entry.first);
            const auto named = world.statueNames.find(entry.first);
            statue.sculpture.name = named != world.statueNames.end() ? named->second : std::string();
            if (!object->owner.empty() && !key.empty()) statue.owner = Continuum::authorHandle(key, object->owner);
            snapshot.statues.push_back(std::move(statue));
        }
        std::cout << "[server] Continuum: updating Hiili's world (" << snapshot.statues.size() << " statues)" << (askedBy.empty() ? "" : " for " + askedBy) << std::endl;
        continuumPublisher.update(std::move(snapshot));
    }

    void Server::handleContinuumBeasts(Player& player, const Net::ContinuumBeastsMessage& message) {
        // (Anyone else is told what /continuum publish tells them in chat.)
        if (!player.admin) {
            handleContinuumWorld(player, {"publish"});
            return;
        }
        if (continuumPublisher.busy()) {
            tellPlayer(player, "An update of Hiili's Continuum world is already on its way");
            return;
        }
        // Every one checked before anything is kept: the publisher's thread reads the folder only while an update runs, and
        // none does now.
        std::vector<std::pair<std::string, std::string>> beasts;
        std::set<std::string> ids;
        std::string error;
        if (message.beasts.empty()) error = "no beasts came";
        for (const Net::ContinuumBeastsMessage::Beast& beast : message.beasts) {
            std::string record;
            if (!ids.insert(beast.id).second) error = beast.id + " came twice";
            else if (Continuum::checkMob(beast.id, beast.record, beast.glb, record, error)) beasts.emplace_back(beast.id, std::move(record));
            if (!error.empty()) break;
        }
        if (!error.empty()) {
            std::cout << "[server] Continuum: the beasts from " << player.name << " were refused: " << error << std::endl;
            tellPlayer(player, "The beasts your game made were refused (" + error + "): nothing was published");
            return;
        }
        // In place of what was in continuum/mobs/ (as hiili_continuummobs writes it): a beast that is gone is published no more.
        const std::filesystem::path folder = std::filesystem::path(ContinuumFolder) / "mobs";
        std::error_code failed;
        std::filesystem::create_directories(folder, failed);
        for (const auto& entry : std::filesystem::directory_iterator(folder, failed)) {
            const std::string name = entry.path().filename().string();
            if (name.compare(0, 4, "mob-") == 0 && ids.count(name) == 0) std::filesystem::remove_all(entry.path(), failed);
        }
        bool kept = !failed;
        for (size_t i = 0; i < beasts.size() && kept; i++) {
            std::filesystem::create_directories(folder / beasts[i].first, failed);
            std::ofstream record(folder / beasts[i].first / "record.json", std::ios::binary | std::ios::trunc);
            record << beasts[i].second;
            std::ofstream glb(folder / beasts[i].first / "mob.glb", std::ios::binary | std::ios::trunc);
            glb << message.beasts[i].glb;
            kept = !failed && record.good() && glb.good();
        }
        if (!kept) {
            std::cout << "[server] Continuum: could not write the beasts to " << folder.string() << std::endl;
            tellPlayer(player, "The beasts could not be kept in the server's " + folder.generic_string() + ": nothing was published");
            return;
        }
        std::cout << "[server] Continuum: " << player.name << "'s game made " << beasts.size() << " beasts" << std::endl;
        startContinuumUpdate(player.name);
        tellPlayer(player, "Updating Hiili's Continuum world with the " + std::to_string(beasts.size()) + " beasts your game made"
                               + (continuumPublisher.storing() ? " on Walrus testnet..." : " (written to continuum/world only: storing is off)..."));
    }

    void Server::handleContinuumWorld(Player& player, const std::vector<std::string>& args) {
        (void)args;
        std::string blob, published;
        continuumPublisher.latest(blob, published);
        if (blob.empty()) {
            tellPlayer(player, continuumPublisher.storing() ? "Hiili's Continuum world isn't stored yet" + std::string(continuumPublisher.busy() ? ": the first update is on its way" : " (an admin stores it: /continuum publish)")
                                                            : "Hiili's Continuum world is only written to the server's continuum/world folder (storing is off)");
            return;
        }
        tellPlayer(player, "Hiili as one Continuum world (every item kind and every statue standing in the world): walrus:" + blob
                               + (published.empty() ? std::string() : ", published " + published) + ". Any Continuum game loads it by that, and its"
                               " galleries and each statue's own record from it; all " + Continuum::License + ", free to reuse and remix");
        if (continuumPublisher.publisherUrl() == ContinuumPublisher::TestnetPublisher) {
            tellPlayer(player, std::string("The record: ") + ContinuumPublisher::TestnetAggregator + "/v1/blobs/" + blob);
        }
    }

    void Server::stepContinuum() {
        // The server's own updates: every continuumUpdateMinutes, counted from the last version stored (state.json, so a
        // restart does not start the wait again), the first at least a few minutes after the start; never stored, a few
        // minutes after it. Not on servers with bots, which are tests, nor on a cluster's servers but the first, which
        // keeps the world clock.
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        if (config.continuumUpdateMinutes > 0.0 && config.bots == 0 && worldClock()) {
            if (continuumNextUpdate == 0.0) {
                const double interval = config.continuumUpdateMinutes * 60.0;
                double wait = std::min(180.0, interval);
                const int64_t stored = continuumPublisher.latestStoredAt();
                if (stored > 0) {
                    const double unixNow = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
                    wait = std::max(wait, static_cast<double>(stored) + interval - unixNow);
                }
                continuumNextUpdate = now + wait;
            } else if (now >= continuumNextUpdate) {
                continuumNextUpdate = now + config.continuumUpdateMinutes * 60.0;
                if (!continuumPublisher.busy()) startContinuumUpdate(std::string());
            }
        }
        for (const ContinuumLoader::Done& read : continuumLoader.take()) {
            if (read.isEncounter) {
                startContinuumRun(read);
            } else {
                buildContinuum(read);
            }
        }
        stepContinuumRun();
        for (const ContinuumPublisher::Done& done : continuumPublisher.take()) {
            std::string said;
            if (!done.ok) {
                said = "Updating Hiili's Continuum world failed: " + done.error;
            } else if (!done.changed) {
                said = "Hiili's Continuum world is up to date (" + std::to_string(done.items) + " item kinds, " + std::to_string(done.statues) + " statues, " + std::to_string(done.beasts) + " beasts): walrus:" + done.blob;
            } else if (done.blob.empty()) {
                said = "Hiili's Continuum world written to continuum/world (" + std::to_string(done.items) + " item kinds, " + std::to_string(done.statues) + " statues, " + std::to_string(done.beasts) + " beasts)";
            } else {
                said = "Hiili's Continuum world updated (" + std::to_string(done.items) + " item kinds, " + std::to_string(done.statues) + " statues, " + std::to_string(done.beasts) + " beasts; stored "
                       + std::to_string(done.filesStored) + " files, " + std::to_string(done.recordsStored) + " statue records, " + std::to_string(done.chunksStored) + " gallery chunks, "
                       + std::to_string(done.beastsStored) + " beast records and the world; " + Continuum::License + "): walrus:" + done.blob;
            }
            std::cout << "[server] Continuum: " << said << std::endl;
            if (!done.askedBy.empty()) {
                if (Player* player = findPlayerByName(done.askedBy)) tellPlayer(*player, said);
            }
        }
    }

    // ---- An encounter fought here (/continuum run) ----

    void Server::tellContinuumRun(const std::string& text) {
        // Whoever is near it, and the admin who started it wherever they are.
        for (const auto& entry : players) {
            const Player& player = entry.second;
            const Tomulo::GameObject* body = scene.findById(player.id);
            const bool close = body != nullptr && glm::distance(glm::dvec2(body->transform.position.x, body->transform.position.z), glm::dvec2(continuumRun.at.x, continuumRun.at.z)) < RunReach * 1.5;
            if (close || player.name == continuumRun.admin) tellPlayer(player, text);
        }
    }

    void Server::startContinuumRun(const ContinuumLoader::Done& done) {
        Player* player = findPlayerByName(done.admin);
        if (!done.ok) {
            std::cout << "[server] Continuum: reading an encounter failed: " << done.error << std::endl;
            if (player != nullptr) tellPlayer(*player, "Reading the encounter failed: " + done.error);
            return;
        }
        const Tomulo::GameObject* body = player != nullptr ? scene.findById(player->id) : nullptr;
        if (body == nullptr || !worldOpen() || continuumRun.on) {
            return;
        }
        continuumRun = ContinuumRun();
        continuumRun.on = true;
        // (Numbers from 1, never 0: 0 is no encounter's.)
        continuumRun.key = ++continuumRuns;
        continuumRun.encounter = done.encounter;
        for (const Continuum::Look& look : done.encounter.looks) {
            Net::ContinuumLooksMessage::Look sent;
            sent.name = look.name.substr(0, 40);
            sent.width = static_cast<uint8_t>(look.width);
            sent.height = static_cast<uint8_t>(look.height);
            sent.rgba.assign(look.rgba.begin(), look.rgba.end());
            continuumRun.looks.looks.push_back(std::move(sent));
        }
        continuumRun.admin = done.admin;
        continuumRun.at = body->transform.position;
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        continuumRun.nextWaveAt = now + 5.0;
        continuumRun.lastLook = now;
        const Continuum::Encounter& run = continuumRun.encounter;
        std::cout << "[server] Continuum: admin " << done.admin << " started the " << run.kind << " \"" << run.name << "\" of " << run.game << " (" << run.waves.size() << " waves) at "
                  << std::lround(continuumRun.at.x) << ", " << std::lround(continuumRun.at.z) << std::endl;
        tellContinuumRun(run.name + (run.game.empty() ? std::string() : " (from " + run.game + ")") + (run.blurb.empty() ? std::string() : ": " + run.blurb));
        tellContinuumRun(std::to_string(run.waves.size()) + " waves" + (run.bossName.empty() ? std::string() : ", then " + run.bossName) + ". The first comes in 5 seconds: stay within "
                         + std::to_string(static_cast<int>(RunReach)) + " m of here");
        for (const std::string& note : run.notes) {
            if (player != nullptr) tellPlayer(*player, "(" + note + ")");
        }
    }

    void Server::continuumWave() {
        ContinuumRun& run = continuumRun;
        const Continuum::Wave& wave = run.encounter.waves[run.wave];
        run.foes.clear();
        run.lastNear.clear();
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        run.waveStarted = now;
        run.nextWaveAt = 0.0;
        // Each kind of foe comes from a side of its own (one lane's from the same side), on a ring round the middle, a boss
        // farther out; a crowd spread wider.
        int asked = 0, came = 0;
        std::string here;
        for (size_t k = 0; k < wave.foes.size(); k++) {
            const Continuum::Foe& foe = wave.foes[k];
            const int count = Continuum::scaledCount(wave, foe, RunWaveFoes);
            asked += foe.count;
            const double angle = foe.lane.empty() ? 6.2831853 * ((static_cast<double>(k) + 0.5) / static_cast<double>(wave.foes.size()) + 0.13 * static_cast<double>(run.wave))
                                                  : 6.2831853 * (Continuum::fnv1a32(foe.lane) % 360) / 360.0;
            const double out = foe.boss ? 24.0 : 18.0;
            const glm::dvec3 middle(run.at.x + std::cos(angle) * out, run.at.y, run.at.z + std::sin(angle) * out);
            const float spread = static_cast<float>(std::min(10.0, 2.0 + std::sqrt(static_cast<double>(count)) * 1.2));
            for (int i = 0; i < count; i++) {
                // (No ground for it on its side, water or a cliff: nearer the middle.)
                uint32_t id = flock.summonFoe(foe.species, middle, spread, run.key, foe.boss);
                if (id == 0) id = flock.summonFoe(foe.species, run.at, 8.0f, run.key, foe.boss);
                if (id != 0) {
                    run.foes.push_back(id);
                    came++;
                    if (foe.look >= 0 && static_cast<size_t>(foe.look) < run.looks.looks.size()) {
                        run.looks.foes.push_back({id, static_cast<uint8_t>(foe.look), static_cast<uint8_t>(foe.boss ? 30 : 14)});
                    }
                }
            }
            if (foe.like != foe.as && here.find(foe.like + " as") == std::string::npos) {
                here += (here.empty() ? "" : ", ") + foe.like + " as " + foe.as + (foe.matched ? "" : " (nothing like it here)");
            }
        }
        if (!run.looks.looks.empty()) sendContinuumLooks();
        std::string said = "Wave " + std::to_string(run.wave + 1) + " of " + std::to_string(run.encounter.waves.size()) + (wave.name.empty() ? std::string() : ": " + wave.name);
        if (came < asked) {
            said += " (" + std::to_string(came) + " of its " + std::to_string(asked) + " here)";
        }
        tellContinuumRun(said + (wave.tip.empty() ? std::string() : ". " + wave.tip));
        if (!here.empty()) tellContinuumRun("(Here: " + here + ")");
        std::cout << "[server] Continuum: run \"" << run.encounter.name << "\" wave " << run.wave + 1 << ": " << came << " foes" << std::endl;
        if (came == 0) {
            // (No ground for any of them: the next.)
            run.wave++;
            run.nextWaveAt = now + RunPauseSeconds;
        }
    }

    void Server::stepContinuumRun() {
        ContinuumRun& run = continuumRun;
        if (!run.on) {
            return;
        }
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        if (now - run.lastLook < 0.25) {
            return;
        }
        run.lastLook = now;
        // Who is alive there?
        std::vector<glm::dvec3> standing;
        for (const auto& entry : players) {
            const Tomulo::GameObject* body = scene.findById(entry.second.id);
            if (body != nullptr && entry.second.health > 0.0f
                && glm::distance(glm::dvec2(body->transform.position.x, body->transform.position.z), glm::dvec2(run.at.x, run.at.z)) < RunReach) {
                standing.push_back(body->transform.position);
            }
        }
        if (!standing.empty()) {
            run.emptySince = -1.0;
        } else if (run.emptySince < 0.0) {
            run.emptySince = now;
        } else if (now - run.emptySince > RunLostSeconds) {
            endContinuumRun(run.encounter.name + " is lost: nobody was left standing there");
            return;
        }
        if (run.nextWaveAt > 0.0) {
            if (now >= run.nextWaveAt) {
                if (run.wave >= run.encounter.waves.size()) {
                    endContinuumRun(run.encounter.name + " is over");
                } else {
                    continuumWave();
                }
            }
            return;
        }
        // The wave on: the foes dead or gone dropped.
        run.foes.erase(std::remove_if(run.foes.begin(), run.foes.end(), [&](uint32_t id) {
            const Chickens::Chicken* foe = flock.find(id);
            return foe == nullptr || foe->dead;
        }), run.foes.end());
        // Stragglers brought round: within RunNear of the nearest one standing there, from the side it is on.
        for (uint32_t id : run.foes) {
            const Chickens::Chicken* foe = flock.find(id);
            double& seen = run.lastNear.emplace(id, run.waveStarted).first->second;
            const glm::dvec3* nearest = nullptr;
            double best = 1e18;
            for (const glm::dvec3& at : standing) {
                const double d = glm::distance(glm::dvec2(at.x, at.z), glm::dvec2(foe->position.x, foe->position.z));
                if (d < best) best = d, nearest = &at;
            }
            if (nearest == nullptr || best < RunNear) {
                seen = now;
            } else if (now - seen > RunStraySeconds) {
                const glm::dvec2 away = glm::normalize(glm::dvec2(foe->position.x - nearest->x, foe->position.z - nearest->z));
                if (flock.bringFoe(id, glm::dvec3(nearest->x + away.x * RunNear * 0.8, nearest->y, nearest->z + away.y * RunNear * 0.8), 2.0f)) {
                    std::cout << "[server] Continuum: run \"" << run.encounter.name << "\": a " << Chickens::speciesName(foe->species) << " that got stuck " << std::lround(best) << " m off was brought round" << std::endl;
                }
                seen = now;
            }
        }
        const bool last = run.wave + 1 >= run.encounter.waves.size();
        if (run.foes.empty()) {
            if (last) {
                endContinuumRun(run.encounter.name + " is won" + (run.encounter.bossName.empty() ? std::string() : ": " + run.encounter.bossName + " is beaten") + "!");
                return;
            }
            run.wave++;
            run.nextWaveAt = now + RunPauseSeconds;
            tellContinuumRun("Wave " + std::to_string(run.wave) + " is beaten. The next comes in " + std::to_string(static_cast<int>(RunPauseSeconds)) + " seconds");
            return;
        }
        if (now - run.waveStarted > RunWaveSeconds) {
            flock.dismissFoes(run.key);
            run.foes.clear();
            if (last) {
                endContinuumRun(run.encounter.name + " is over: the last of the boss's wave got away");
                return;
            }
            run.wave++;
            run.nextWaveAt = now + RunPauseSeconds;
            tellContinuumRun("The rest of wave " + std::to_string(run.wave) + " ran off. The next comes in " + std::to_string(static_cast<int>(RunPauseSeconds)) + " seconds");
        }
    }

    void Server::endContinuumRun(const std::string& said) {
        const int gone = flock.dismissFoes(continuumRun.key);
        std::cout << "[server] Continuum: run \"" << continuumRun.encounter.name << "\": " << said << " (" << gone << " foes taken away)" << std::endl;
        tellContinuumRun(said);
        continuumRun.on = false;
        continuumRun.foes.clear();
        if (!continuumRun.looks.looks.empty()) {
            continuumRun.looks = Net::ContinuumLooksMessage();
            sendContinuumLooks();
        }
    }

    void Server::sendContinuumLooks() {
        // (Every player: one who walks up later already has them. Empty: the run is over.)
        Net::ContinuumLooksMessage& message = continuumRun.looks;
        if (message.foes.size() > Net::ContinuumLooksMessage::MaxFoes) {
            message.foes.erase(message.foes.begin(), message.foes.end() - static_cast<std::ptrdiff_t>(Net::ContinuumLooksMessage::MaxFoes));
        }
        const std::vector<uint8_t> bytes = Net::encode(message);
        for (const auto& entry : players) {
            send(entry.second.peer, bytes, Net::ReliableChannel, true);
        }
    }
}
