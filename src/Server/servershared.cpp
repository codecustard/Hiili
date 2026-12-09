// A shared place (Continuum's draft 0010, github.com/codecustard/continuum docs/mmo.md), off unless --continuum-shared-relay
// is given. The Continuum world an admin last built here (/continuum pond, /continuum load) is joined on that shared relay
// as one place, in this server's name. Players of other games' servers in it come here as visitors: stand-ins of no server
// of the cluster (SharedVisitorNode), walking where their server says they are on the built world and hopping when they
// wave or jump; nothing else they do is taken (no chat, no blows, no trades: the relay is told so, and it is checked here
// again). This server's players standing on the built world go there with their name, the place and the spot only.
// /continuum clear, or a server started without the flag, ends it. Nothing is stored and nothing is signed but the messages.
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

#include <chrono>
#include <cmath>
#include <ctime>
#include <fstream>
#include <iostream>

#include "Game/continuumsculpt.hpp"
#include "tinygltf/json.hpp"
#include "Wallet/hash.hpp"

namespace Tomulo {
    namespace {
        using Json = nlohmann::json;
        // What visitors may do here besides being seen: emotes only.
        const std::vector<std::string> SharedVerbs = {"wave", "jump"};
        constexpr double SharedMovesPerSecond = 5.0;
        constexpr double VisitorSpeed = 4.0;
        constexpr double HopSeconds = 0.6;
        double steadySeconds() {
            return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }
        // A visitor's name tag: their handle and their server, cut and kept to letters, digits and a few marks.
        std::string visitorName(const std::string& handle, const std::string& address) {
            const size_t at = address.rfind('@');
            std::string name;
            for (char c : handle.substr(0, 16)) {
                if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == ' ') name += c;
            }
            return (name.empty() ? "visitor" : name) + "@" + (at == std::string::npos ? std::string("?") : address.substr(at + 1, 16));
        }
    }

    void Server::sharedSend(const std::string& body) {
        const uint8_t* seed = reinterpret_cast<const uint8_t*>(sharedSeed.data());
        sharedLink.send(SharedPlace::envelope(seed, sharedRef, config.sharedName, sharedN++, Continuum::rfc3339(static_cast<int64_t>(std::time(nullptr))), body));
    }

    void Server::sharedEnd() {
        if (sharedLink.running()) {
            if (sharedLink.connected()) {
                sharedSend(Json{{"t", "leave"}}.dump());
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            }
            sharedLink.stop();
            std::cout << "[server] shared place: left " << sharedRef << std::endl;
        }
        for (const auto& entry : sharedVisitors) removeProxy(entry.second.id);
        sharedVisitors.clear();
        sharedMine.clear();
        sharedRef.clear();
    }

    void Server::stepSharedPlace(float deltaTime) {
        if (config.sharedRelay.empty()) {
            return;
        }
        // The place is the world last built here; none (or taken down): nobody is there.
        if (continuumWaters.empty() || continuumText.empty()) {
            if (!sharedRef.empty()) sharedEnd();
            return;
        }
        const ContinuumWater& built = continuumWaters.back();
        if (sharedRef.empty()) {
            Json record = Json::parse(continuumText, nullptr, false);
            if (!record.is_object() || !record["game"].is_string() || !record["id"].is_string()) return;
            sharedRef = record["game"].get<std::string>() + "/world:" + record["id"].get<std::string>();
            // The key: 32 random bytes the first time, kept beside the world file (or in the working folder).
            const std::string keyPath = (config.worldPath == "none" ? std::string("hiili") : config.worldPath) + ".shared-key";
            std::string text;
            std::ifstream(keyPath) >> text;
            if (!SharedPlace::fromBase64url(text, sharedSeed) || sharedSeed.size() != 32) {
                sharedSeed.assign(32, '\0');
                Kas::randomBytes(reinterpret_cast<uint8_t*>(&sharedSeed[0]), 32);
                std::ofstream(keyPath, std::ios::trunc) << SharedPlace::base64url(reinterpret_cast<const uint8_t*>(sharedSeed.data()), 32) << "\n";
            }
            uint8_t pub[32];
            SharedPlace::publicKey(reinterpret_cast<const uint8_t*>(sharedSeed.data()), pub);
            std::string error;
            if (!sharedLink.start(config.sharedRelay, error)) {
                std::cout << "[server] shared place: " << error << std::endl;
                config.sharedRelay.clear();
                return;
            }
            std::cout << "[server] shared place: joining " << sharedRef << " on " << config.sharedRelay << " as " << config.sharedName
                      << " (place-list entry: {\"name\":\"" << config.sharedName << "\",\"key\":\"" << SharedPlace::base64url(pub, 32) << "\"})" << std::endl;
        }
        const double now = steadySeconds();
        // A new line to the relay (the first, or after it was down): join again, and everyone is said again.
        if (sharedLink.connected() && sharedLink.connections() != sharedUps) {
            sharedUps = sharedLink.connections();
            sharedSend(Json{{"t", "join"}, {"visitors", SharedVerbs}}.dump());
            for (const auto& entry : sharedVisitors) removeProxy(entry.second.id);
            sharedVisitors.clear();
            sharedMine.clear();
        }

        // Where a spot on the built world is: each place a plot of `side` meters round its middle (x east, y south), as the
        // world was laid out (Continuum::plan) round (ox, oz).
        // Where one stands at (wx, wz): on the ground, or on the water of a pond built there.
        auto standY = [&](double wx, double wz) {
            double wy = terrain.groundHeight(wx, wz, 400.0f);
            for (const ContinuumWater& water : continuumWaters) {
                if (!std::isnan(Continuum::waterDepthAt(water.shape, water.water, wx - water.ox, wz - water.oz))) wy = std::max(wy, static_cast<double>(water.level));
            }
            return wy;
        };
        auto toWorld = [&](const std::string& place, double x, double y, glm::dvec3& out) {
            for (const Continuum::Plan::Plot& plot : built.shape.plots) {
                if (plot.id != place) continue;
                const double wx = built.ox + plot.x + (std::clamp(x, 0.0, 1.0) - 0.5) * plot.side;
                const double wz = built.oz + plot.z + (std::clamp(y, 0.0, 1.0) - 0.5) * plot.side;
                out = glm::dvec3(wx, standY(wx, wz), wz);
                return true;
            }
            return false;
        };

        // What came in: other servers' players come, move, wave and go.
        std::string text;
        while (sharedLink.poll(text)) {
            Json m = Json::parse(text, nullptr, false);
            if (!m.is_object() || !m["t"].is_string()) continue;
            const std::string t = m["t"];
            if (t == "error") {
                std::cout << "[server] shared place: the relay says " << m.value("error", std::string("?")) << std::endl;
                continue;
            }
            std::vector<Json> arrivals;
            if (t == "welcome") {
                std::cout << "[server] shared place: in " << sharedRef << " with " << m.value("servers", Json::array()).dump() << std::endl;
                for (const Json& p : m.value("players", Json::array())) arrivals.push_back(p);
            } else if (t == "entered") {
                arrivals.push_back(m);
            }
            if (!m["player"].is_string() && arrivals.empty()) continue;
            for (const Json& p : arrivals) {
                if (!p["player"].is_string() || sharedVisitors.count(p["player"]) != 0 || sharedVisitors.size() >= 64) continue;
                const std::string address = p["player"];
                // Where it stands, or until it says: at the first place's middle (no place: not shown).
                glm::dvec3 target;
                if (!(p["place"].is_string() && p["at"].is_object() && toWorld(p["place"], p["at"].value("x", 0.5), p["at"].value("y", 0.5), target))
                    && (built.shape.plots.empty() || !toWorld(built.shape.plots.front().id, 0.5, 0.5, target))) continue;
                Tomulo::GameObject& object = Tomulo::World::spawnPlayer(scene, "visitor", 0, 0, &terrain);
                Player& visitor = players[object.id];
                visitor.id = object.id;
                visitor.name = visitorName(p.value("handle", std::string()), address);
                visitor.look = Tomulo::Appearance::defaultLook(static_cast<int>(std::hash<std::string>()(address) % 8));
                visitor.node = SharedVisitorNode;
                SharedVisitor& v = sharedVisitors[address];
                v.id = object.id;
                v.target = target;
                object.transform.position = v.target;
                object.snap();
                visitor.remoteState.transform = object.transform;
                std::cout << "[server] shared place: " << address << " came as " << visitor.name << std::endl;
            }
            if (t == "entered" || t == "welcome") continue;
            auto found = sharedVisitors.find(m["player"].get<std::string>());
            if (found == sharedVisitors.end()) continue;
            if (t == "moved" && m["place"].is_string() && m["at"].is_object()) {
                toWorld(m["place"], m["at"].value("x", 0.5), m["at"].value("y", 0.5), found->second.target);
            } else if (t == "exited") {
                std::cout << "[server] shared place: " << found->first << " left" << std::endl;
                removeProxy(found->second.id);
                sharedVisitors.erase(found);
            } else if (t == "acted" && m["verb"].is_string()) {
                // The relay sends only the verbs said in the join; anything else is dropped here too (0010's visitor rules).
                const std::string verb = m["verb"];
                if (std::find(SharedVerbs.begin(), SharedVerbs.end(), verb) == SharedVerbs.end()) {
                    std::cout << "[server] shared place: ignored " << found->first << "'s " << verb << " (visitors here may only wave and jump)" << std::endl;
                    continue;
                }
                found->second.hopUntil = now + HopSeconds;
            }
        }

        // Visitors walk to where they were last said to be, and hop while waving.
        for (auto& entry : sharedVisitors) {
            SharedVisitor& v = entry.second;
            Tomulo::GameObject* body = scene.findById(v.id);
            auto it = players.find(v.id);
            if (body == nullptr || it == players.end()) continue;
            glm::dvec3 at = body->transform.position;
            const glm::dvec3 to = v.target - at;
            const double flat = std::hypot(to.x, to.z), step = VisitorSpeed * deltaTime;
            if (flat > 1e-3) {
                const double k = std::min(1.0, step / flat);
                at.x += to.x * k, at.z += to.z * k;
                body->transform.rotation.y = static_cast<float>(glm::degrees(std::atan2(-to.z, to.x)));
            }
            at.y = standY(at.x, at.z);
            const double left = v.hopUntil - now;
            if (left > 0.0) at.y += 4.0 * 0.5 * (left / HopSeconds) * (1.0 - left / HopSeconds);
            body->transform.position = at;
            it->second.remoteState.transform = body->transform;
            it->second.remoteState.flags = left > 0.0 ? Net::EntityState::Leaping : 0;
        }

        // This server's players on the built world: there, with their name and spot; gone from it: out.
        if (!sharedLink.connected()) return;
        std::set<uint32_t> here;
        for (auto& entry : players) {
            const Player& player = entry.second;
            if (player.remote() || player.bot || player.peer == nullptr) continue;
            const Tomulo::GameObject* body = scene.findById(entry.first);
            if (body == nullptr) continue;
            const glm::dvec3& p = body->transform.position;
            for (const Continuum::Plan::Plot& plot : built.shape.plots) {
                const double x = (p.x - (built.ox + plot.x)) / plot.side + 0.5, y = (p.z - (built.oz + plot.z)) / plot.side + 0.5;
                if (x < 0.0 || x > 1.0 || y < 0.0 || y > 1.0) continue;
                here.insert(entry.first);
                const std::string id = "p" + std::to_string(entry.first);
                auto mine = sharedMine.find(entry.first);
                if (mine == sharedMine.end()) {
                    sharedSend(Json{{"t", "enter"}, {"player", id}, {"handle", player.name}, {"look", {{"shape", "person"}}}}.dump());
                    mine = sharedMine.emplace(entry.first, SharedMine{}).first;
                    mine->second.sentAt = -1e9;
                }
                SharedMine& said = mine->second;
                if ((said.place != plot.id || std::hypot(said.x - x, said.y - y) > 0.01) && now - said.sentAt >= 1.0 / SharedMovesPerSecond) {
                    sharedSend(Json{{"t", "move"}, {"player", id}, {"place", plot.id}, {"at", {{"x", std::round(x * 1000) / 1000}, {"y", std::round(y * 1000) / 1000}}}}.dump());
                    said = SharedMine{plot.id, x, y, now};
                }
                break;
            }
        }
        for (auto it = sharedMine.begin(); it != sharedMine.end();) {
            if (here.count(it->first) != 0) {
                ++it;
                continue;
            }
            sharedSend(Json{{"t", "exit"}, {"player", "p" + std::to_string(it->first)}}.dump());
            it = sharedMine.erase(it);
        }
    }
}
