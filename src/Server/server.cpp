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

#include <limits>
#include "Game/sculpt.hpp"
#include "Game/storage.hpp"
#include "Terrain/trees.hpp"
#include "Game/crafting.hpp"
#include "Game/chestloot.hpp"
#include "Game/combat.hpp"
#include "Game/fishing.hpp"
#include "Game/cooking.hpp"
#include "Game/drops.hpp"
#include "Game/gems.hpp"
#include "Game/jewellery.hpp"
#include "Game/sorcery.hpp"
#include "Game/farming.hpp"
#include "Game/herbplants.hpp"
#include "Game/npc.hpp"
#include "Game/town.hpp"
#include "Game/skills.hpp"
#include "Wallet/hash.hpp"
#include "Simulation/threads.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <map>
#include <numeric>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace Tomulo {
    static std::atomic<bool> stopRequested{false};
    // Defined with the trade helpers. A strike that names a tool the player does not carry lands as a fist.
    static uint8_t ownedWeapon(const Terrain::Inventory& inventory, uint8_t weapon);
    // The land's ground at (x, z), for a teleport to something on the land (a village, a dungeon's entrance, a volcano, a point
    // of the map): looked for from 60 m over the generated ground, so a sky island over it (Terrain::SkyIsland, 260 m and more
    // over the highest ground near) is not taken for it.
    static float landHeight(const Terrain::Field& terrain, double x, double z) {
        const float from = static_cast<float>(Terrain::generatedSurface(static_cast<int32_t>(std::lround(x * 1000.0)), static_cast<int32_t>(std::lround(z * 1000.0)), terrain.getSeed())) * 0.001f + 60.0f;
        return terrain.groundHeight(x, z, from);
    }

    // peer->data holds the player id (0 = connected but no Hello yet).
    static uint32_t peerPlayer(ENetPeer* peer) {
        return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(peer->data));
    }
    static void setPeerPlayer(ENetPeer* peer, uint32_t id) {
        peer->data = reinterpret_cast<void*>(static_cast<uintptr_t>(id));
    }
    static std::string peerAddress(ENetPeer* peer) {
        char ip[64] = "?";
        enet_address_get_host_ip(&peer->address, ip, sizeof(ip));
        return std::string(ip) + ":" + std::to_string(peer->address.port);
    }

namespace {
    // Linux: what waits unread in the receive queue of the UDP socket on this port, and the datagrams the kernel dropped
    // there (from /proc/net/udp); false elsewhere or when not found.
    // (Of all the sockets on the port, added up.)
    bool udpQueue(uint16_t port, uint64_t& queued, uint64_t& drops) {
#ifdef __linux__
        bool found = false;
        std::ifstream table("/proc/net/udp");
        std::string line;
        std::getline(table, line);
        while (std::getline(table, line)) {
            unsigned localPort = 0;
            unsigned long rx = 0;
            if (std::sscanf(line.c_str(), " %*u: %*x:%x %*x:%*x %*x %*x:%lx", &localPort, &rx) != 2 || localPort != port) {
                continue;
            }
            std::istringstream fields(line);
            std::string field, last;
            while (fields >> field) {
                last = field;
            }
            queued += rx;
            drops += std::strtoull(last.c_str(), nullptr, 10);
            found = true;
        }
        return found;
#else
        (void)port;
        (void)queued;
        (void)drops;
#endif
        return false;
    }
    // Seconds on the wall clock (trees grow back while the server is stopped too).
    // Before a server of a new protocol (a new release) first loads a world: a copy of everything it is kept in (the world file,
    // the terrain's header and drained lakes and its regions), named <file>.before-protocol-<N>, once per protocol, so the
    // release can be rolled back with the world as the last one left it. The terrain of the format before regions is kept
    // as <terrain>.before-regions by its first save in the new one besides.
    void backupForRelease(const std::string& worldPath, const std::string& terrainPath) {
        namespace fs = std::filesystem;
        std::error_code code;
        const std::string suffix = ".before-protocol-" + std::to_string(Net::ProtocolVersion);
        if (!fs::exists(worldPath, code) || fs::exists(worldPath + suffix, code)) {
            return;
        }
        uintmax_t bytes = 0;
        for (const std::string& path : {worldPath, terrainPath, terrainPath + ".lakes", terrainPath + ".regions"}) {
            if (!fs::exists(path, code)) {
                continue;
            }
            fs::copy(path, path + suffix, fs::copy_options::recursive | fs::copy_options::overwrite_existing, code);
            if (code) {
                std::cout << "[server] backing up " << path << " failed: " << code.message() << std::endl;
                continue;
            }
            if (fs::is_directory(path, code)) {
                for (const fs::directory_entry& entry : fs::recursive_directory_iterator(path, code)) {
                    bytes += entry.is_regular_file(code) ? entry.file_size(code) : 0;
                }
            } else {
                bytes += fs::file_size(path, code);
            }
        }
        std::cout << "[server] first start of protocol " << Net::ProtocolVersion << " on this world: its files copied to *" << suffix << " (" << bytes / (1024 * 1024)
                  << " MB), to roll back with" << std::endl;
    }
    double unixSeconds() {
        return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
    }
    double steadySeconds() {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    // std::this_thread::sleep_for sleeping the full amount at once is only as precise as the OS scheduler's
    // timer (on Windows, often ~15 ms by default), which is far coarser than a 20-50 Hz tick needs. Sleeping
    // in a loop that always wakes a little early and yields the rest of the way keeps the tick rate steady
    // without resorting to a platform-specific timer resolution call.
    void preciseSleepFor(double seconds) {
        constexpr std::chrono::duration<double> SleepMargin{0.002};
        auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
        auto now = std::chrono::steady_clock::now();
        while (deadline - now > SleepMargin) {
            std::this_thread::sleep_for(deadline - now - SleepMargin);
            now = std::chrono::steady_clock::now();
        }
        while (now < deadline) {
            std::this_thread::yield();
            now = std::chrono::steady_clock::now();
        }
    }
}

    Server::Server(const ServerConfig& config) : config{config}, simulation{&scene, config.tickRate, 5}, world{config.maxObjects},
                                                 terrain{config.terrainSeed != 0 ? config.terrainSeed : Terrain::DefaultSeed} {
        if (this->config.snapshotInterval == 0) {
            this->config.snapshotInterval = static_cast<uint8_t>(std::clamp(std::lround(config.tickRate / 30.0), 1L, 255L));
        }
        // (Fine water units in a centimeter of depth: 255 * WaterFine to a voxel.)
        waterToldStep = static_cast<uint32_t>(std::lround(config.waterStepCm * Terrain::FullFill * Terrain::WaterFine / (Terrain::VoxelSize * 100.0)));
        Tomulo::World::build(scene);
        world.setTerrain(&terrain);
        // (Which objects' boxes change, for the players' colliders: updateColliderGrid.)
        world.setTrackBoxes(true);
        terrain.setWaterFlow(true);
        // The key logins are sealed to. It lasts, next to the accounts: clients remember it and refuse a server whose key changed.
        {
            std::string keyError;
            if (this->config.requireAccounts) {
                const size_t slash = this->config.accountsPath.find_last_of("/\\");
                const std::string keyPath = (slash == std::string::npos ? std::string() : this->config.accountsPath.substr(0, slash + 1)) + "login-key.txt";
                if (!Net::loadOrCreateKey(keyPath, loginSecret, loginPublic, keyError)) {
                    throw std::runtime_error("Login key: " + keyError);
                }
                std::cout << "[server] login key " << Net::keyToHex(loginPublic) << " (" << keyPath << ")" << std::endl;
            } else if (!Net::makeKeyPair(loginSecret, loginPublic)) {
                throw std::runtime_error("Login key: the system's random source failed");
            }
        }
        continuumPublisher.start(this->config.continuumPublisher, "continuum/world");
        if (this->config.requireAccounts) {
            accounts.setPath(this->config.accountsPath);
            mailer.setWebhook(this->config.mailWebhook);
            std::string accountsError;
            if (!accounts.load(accountsError)) {
                throw std::runtime_error("Accounts file: " + accountsError);
            }
            std::cout << "[server] accounts: " << accounts.count() << " in " << this->config.accountsPath << " (clients log in, or register with --register), "
                      << accounts.admins().size() << " admin, " << accounts.banned().size() << " banned" << std::endl;
        } else {
            std::cout << "[server] accounts are off: anyone can join under any name" << std::endl;
        }
        loadModeration();
        terrain.setTreeClock(unixSeconds());
        // New trees do not grow within 8 m of anything players placed: build without trees coming up. (Grass and what lies in it
        // keep off as far; only 1.5 m off what a Continuum world brought, Building::ImportedGrowthClearance.)
        // Players walking into new ground need the generator's tiles there, most of a millisecond each: other threads
        // make them ahead (prepareTiles in step), and the caches are sized for many players spread out. Half the machine's
        // threads: a thousand players spread over the world, walking, kept eight of them (the most there were) busy all the
        // time, and a tile not ready when a player steps on it is made by the tick's own movement.
        const int threads = hardwareThreads();
        const int preparers = std::max(1, threads / 2);
        terrain.startPreparing(preparers);
        // The players move on every thread the machine has: the tick's own and these.
        const int moverThreads = config.threads >= 0 ? config.threads : threads - 1;
        movers = std::make_unique<Workers>(moverThreads);
        // The animals that move only themselves step on them too (Chickens::Flock::runner), the terrain read from every thread.
        if (moverThreads > 0) {
            flock.runner = [this](size_t count, const std::function<void(size_t)>& job) {
                terrain.beginParallel();
                movers->run(count, job);
                terrain.endParallel();
            };
        }
        std::cout << "[server] " << threads << " hardware threads: the tick and " << moverThreads << " more move the players and the animals and make the snapshots, "
                  << preparers << " make terrain ahead of them" << (this->config.requireAccounts ? ", " + std::to_string(std::max(1, threads / 8)) + " check logins" : std::string())
                  << std::endl;
        terrain.setGeneratedCache(size_t(1) << 17);
        terrain.setTreeBlocker([this](int32_t xMm, int32_t zMm) {
            return world.anyWithin(xMm * 0.001, zMm * 0.001, Building::GrowthClearance, Building::ImportedOwner, Building::ImportedGrowthClearance);
        });
        if (config.worldPath != "none") {
            // The terrain first: placed objects are checked against it.
            terrainPath = Terrain::pathForWorld(config.worldPath);
            backupForRelease(config.worldPath, terrainPath);
            std::string terrainError;
            size_t loaded = 0;
            if (!terrain.load(terrainPath, terrainError, &loaded)) {
                throw std::runtime_error("Terrain file: " + terrainError);
            }
            if (config.terrainSeed != 0 && terrain.getSeed() != config.terrainSeed) {
                std::cout << "[server] " << terrainPath << " was made with seed " << terrain.getSeed() << ", keeping it (--seed " << config.terrainSeed << " ignored)" << std::endl;
            }
            std::cout << "[server] terrain " << terrainPath << ": seed " << terrain.getSeed() << ", " << loaded << " modified voxels loaded" << std::endl;
            // What differs from the generated ground, found now for every edited chunk (and kept until it changes): the
            // first player walking into each area would otherwise wait for it on the tick.
            {
                const auto started = std::chrono::steady_clock::now();
                const size_t found = terrain.modified().size();
                std::cout << "[server] terrain: " << found << " voxels differ from the generated ground (found in "
                          << static_cast<int>(std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() * 1000.0) << " ms)" << std::endl;
            }
            terrain.setWaterFlow(true);
            // All poured water, and the holes dug before (a lake may run into them): it goes on running from where it was,
            // at its own pace. (Not run ahead to rest before anyone joins: a fall out of a lake, which never runs dry, would
            // pour hours of water in a moment and fill whatever it falls into.)
            terrain.wakeAllWater();
            // Trees whose ground was dug away before they could fall are gone.
            size_t fallen = Terrain::Trees::fellInEditedGround(terrain);
            if (fallen > 0) {
                std::cout << "[server] " << fallen << " tree(s) without ground fell" << std::endl;
                terrainDirty = true;
            }
            std::string error;
            std::vector<std::string> warnings;
            if (!world.load(config.worldPath, scene, error, &warnings)) {
                throw std::runtime_error("World file: " + error);
            }
            for (const std::string& warning : warnings) {
                std::cout << "[server] " << config.worldPath << ": " << warning << std::endl;
            }
            std::cout << "[server] world " << config.worldPath << ": " << world.getObjects().size() << " placed objects loaded" << std::endl;
            // Drops of the last run lie a while longer from now.
            for (const auto& entry : world.getObjects()) {
                if (Drops::isDrop(entry.second.asset)) {
                    noteDrop(entry.second.uid);
                }
            }
            if (!dropExpiry.empty()) {
                std::cout << "[server] " << dropExpiry.size() << " dropped items lie about" << std::endl;
            }
        }
        // What seeds grew into stands in the field again (Game/farming.hpp): the trees with their age, the herb plants.
        {
            const int64_t now = static_cast<int64_t>(std::time(nullptr));
            for (const auto& entry : world.farmGrown()) {
                const Farming::Grown& grown = entry.second;
                if (Farming::isTreeSeed(grown.seed)) {
                    terrain.plantTree(entry.first, static_cast<uint8_t>(Farming::grows(grown.seed)), grown.groundMm, static_cast<double>(std::max<int64_t>(0, now - grown.grownAt)));
                } else {
                    terrain.plantHerb(Herblore::Plants::plantedKeyOf(grown.xMm, grown.zMm), Farming::grows(grown.seed), grown.xMm, grown.zMm, grown.groundMm);
                }
            }
            if (!world.farmSeeds().empty() || !world.farmGrown().empty()) {
                std::cout << "[server] farming: " << world.farmSeeds().size() << " seeds planted, " << world.farmGrown().size() << " grown" << std::endl;
            }
        }
        setupCluster();
        // The tagged animals of the world file, resting where they were (after setupCluster: they take this server's ids).
        {
            std::vector<Breeding::Pet> pets;
            for (const auto& entry : world.getPets()) {
                pets.push_back(entry.second);
            }
            flock.adoptPets(pets);
            if (!pets.empty()) {
                std::cout << "[server] breeding: " << pets.size() << " tagged animals" << std::endl;
            }
        }
        setupParcels();
        Net::initialize();
        simulation.setStepCallback([this](float deltaTime) { step(deltaTime); });
        // (Nothing here reads the previous transforms or spins.)
        simulation.setSceneSteps(false);

        ENetAddress address;
        address.host = ENET_HOST_ANY;
        address.port = config.port;
        if (!config.bindAddress.empty() && enet_address_set_host_ip(&address, config.bindAddress.c_str()) != 0) {
            Net::shutdown();
            throw std::runtime_error("Invalid bind address: " + config.bindAddress);
        }
        // The hosts: one, or (Linux) several on the same port, each with a thread of its own and its share of the clients
        // (ServerConfig::networkThreads). Each has room for the clients and the other servers of a cluster (within ENet's 4095).
        int hostCount = config.networkThreads > 0 ? config.networkThreads : std::clamp(hardwareThreads() / 20, 1, 16);
#ifndef __linux__
        if (hostCount > 1) {
            if (config.networkThreads > 1) {
                std::cout << "[server] --network-threads: only Linux lets several sockets share a port; one here" << std::endl;
            }
            hostCount = 1;
        }
#endif
        // At most 4095 clients a host (ENet's peer ids): a --max-clients past what the hosts hold is cut down to that.
        const size_t mostClients = static_cast<size_t>(ENET_PROTOCOL_MAXIMUM_PEER_ID) * static_cast<size_t>(hostCount);
        if (this->config.maxClients > mostClients) {
            std::cout << "[server] --max-clients " << this->config.maxClients << ": at most " << ENET_PROTOCOL_MAXIMUM_PEER_ID << " a network thread, " << mostClients
                      << " with " << hostCount << (hostCount > 1 ? " of them" : " (--network-threads, Linux only)") << std::endl;
            this->config.maxClients = mostClients;
        }
        // Each host has room for twice its share of --max-clients (the kernel does not spread them evenly), up to ENet's 4095:
        // ENet walks all of a host's peer slots every pass, used or not.
        const size_t share = (this->config.maxClients * 2 + static_cast<size_t>(hostCount) - 1) / static_cast<size_t>(hostCount);
        for (int i = 0; i < hostCount; i++) {
            const size_t peers = std::min<size_t>((hostCount > 1 ? std::min(share, this->config.maxClients) : this->config.maxClients) + links.size(), ENET_PROTOCOL_MAXIMUM_PEER_ID);
            ENetHost* made = hostCount > 1 ? enet_host_create_shared(&address, peers, Net::ChannelCount, 0, 0) : enet_host_create(&address, peers, Net::ChannelCount, 0, 0);
            if (made == nullptr) {
                for (auto& net : netHosts) {
                    enet_host_destroy(net->host);
                }
                netHosts.clear();
                Net::shutdown();
                throw std::runtime_error("Failed to listen on port " + std::to_string(config.port) + " (in use?)");
            }
            auto net = std::make_unique<NetHost>();
            net->host = made;
            net->mutex = i == 0 ? &enetMutex : &net->ownMutex;
            net->backlog = std::make_unique<std::atomic<uint8_t>[]>(made->peerCount);
            net->crypto.resize(made->peerCount);
            // Every client's snapshot goes out in one burst at the end of a tick: with hundreds of players that is
            // megabytes, and what does not fit the socket's buffer ENet drops without a word (snapshots lost, reliable
            // messages sent again and again). ENet's own 256 KB is for a handful of clients.
            enet_socket_set_option(made->socket, ENET_SOCKOPT_SNDBUF, 16 * 1024 * 1024);
            enet_socket_set_option(made->socket, ENET_SOCKOPT_RCVBUF, 16 * 1024 * 1024);
            netHosts.push_back(std::move(net));
        }
        host = netHosts[0]->host;
        // What the system gave. Linux caps it at net.core.rmem_max and wmem_max (about 208 KB unless raised, and it reports
        // double what it keeps, so the 16 MB asked for shows as 32 MB when it is given): with a thousand players a burst does not fit, the kernel drops their packets (their
        // acknowledgements too), and their connections time out while the server itself runs fine.
        {
            int receiveBuffer = 0;
            int sendBuffer = 0;
#ifdef _WIN32
            int length = sizeof(int);
#else
            socklen_t length = sizeof(int);
#endif
            getsockopt(host->socket, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<char*>(&receiveBuffer), &length);
            length = sizeof(int);
            getsockopt(host->socket, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<char*>(&sendBuffer), &length);
            std::cout << "[server] socket buffers: receive " << receiveBuffer / 1024 << " KB, send " << sendBuffer / 1024 << " KB"
                      << (netHosts.size() > 1 ? " (each of " + std::to_string(netHosts.size()) + " sockets on the port, a network thread each)" : std::string()) << std::endl;
            if (receiveBuffer < 16 * 1024 * 1024 || sendBuffer < 16 * 1024 * 1024) {
                std::cout << "[server] the socket buffers are small for many players (their packets get dropped in bursts and they time"
                          << " out). On Linux: sudo sysctl -w net.core.rmem_max=33554432 net.core.wmem_max=33554432 (and in"
                          << " /etc/sysctl.d/ to keep it), then start the server again" << std::endl;
            }
        }
        for (int i = 0; i < config.bots; i++) {
            addPlayer("bot" + std::to_string(i + 1), nullptr, true);
        }
        networkRunning = true;
        for (size_t i = 0; i < netHosts.size(); i++) {
            netHosts[i]->thread = std::thread(&Server::networkLoop, this, i);
        }
        if (config.requireAccounts) {
            const int logins = std::max(1, hardwareThreads() / 8);
            for (int i = 0; i < logins; i++) {
                loginThreads.emplace_back(&Server::loginLoop, this);
            }
        }
        std::cout << "[server] listening on " << (config.bindAddress.empty() ? "all interfaces" : config.bindAddress) << " port " << config.port
                  << ", " << config.tickRate << " Hz, snapshot every " << int(this->config.snapshotInterval)
                  << (this->config.snapshotInterval == 1 ? " tick (" : " ticks (") << config.tickRate / this->config.snapshotInterval << "/s)"
                  << (config.bots > 0 ? ", bots " + std::to_string(config.bots) : std::string()) << std::endl;
    }
    Server::~Server() {
        // Normally run() has already stopped and joined the network thread before returning; this is only
        // reached if the constructor threw after starting it, or run() never ran.
        if (networkRunning.load()) {
            networkRunning = false;
        }
        for (auto& net : netHosts) {
            if (net->thread.joinable()) {
                net->thread.join();
            }
        }
        // (A joinable thread left over would end the program.)
        joinSave();
        // A run that an exception ended: what changed is saved all the same (after a clean stop, nothing is left to).
        try {
            saveAll();
        } catch (const std::exception& e) {
            std::cout << "[server] saving at the end failed: " << e.what() << std::endl;
        }
        stopLogins();
        // (The accounts are written on a thread of their own: the last changes go in before the program ends.)
        accounts.flush();
        for (auto& net : netHosts) {
            enet_host_destroy(net->host);
        }
        netHosts.clear();
        host = nullptr;
        Net::shutdown();
    }
    void Server::stop() {
        stopRequested = true;
    }

    // Runs on its own thread for the server's whole lifetime: services the ENet host (receiving packets and
    // accepting/dropping connections) and hands decoded events to the tick thread via eventQueue. Nothing here
    // touches game state (players, world, terrain) directly, so it needs no lock beyond enetMutex (which only
    // guards the ENet host/peer calls themselves) and eventQueueMutex.
    void Server::networkLoop(size_t index) {
        NetHost& net = *netHosts[index];
        while (networkRunning.load()) {
            const auto turnStart = std::chrono::steady_clock::now();
            std::vector<QueuedNetEvent> batch;
            bool more = false;
            std::vector<Outgoing> toSend;
            {
                std::lock_guard<std::mutex> lock(net.handedMutex);
                toSend.swap(net.handed);
            }
            {
                std::lock_guard<std::mutex> lock(*net.mutex);
                deliver(net, toSend);
                const auto serviceStart = std::chrono::steady_clock::now();
                // Polls without blocking: a waiting enet_host_service holds enetMutex for the whole wait,
                // which would starve the tick thread's send()/flush() of the lock almost completely (they
                // need it every tick). The wait for the socket below, outside the lock, paces this loop instead.
                // One enet_host_service reads at most 256 datagrams; with hundreds of players more than that come
                // in between two passes, so it goes again (a few times) while it keeps reading full loads.
                for (int pass = 0; pass < 16; pass++) {
                    const uint32_t before = net.host->totalReceivedPackets;
                    ENetEvent event;
                    int result = enet_host_service(net.host, &event, 0);
                    while (result > 0) {
                        QueuedNetEvent queued;
                        queued.type = event.type;
                        queued.peer = event.peer;
                        queued.connectID = event.peer != nullptr ? event.peer->connectID : 0;
                        bool forTick = true;
                        if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                            forTick = openIncoming(net, event.peer, event.channelID, event.packet->data, event.packet->dataLength,
                                                   (event.packet->flags & ENET_PACKET_FLAG_RELIABLE) != 0, queued.data);
                            enet_packet_destroy(event.packet);
                        } else if (event.type == ENET_EVENT_TYPE_CONNECT) {
                            startCrypto(net, event.peer, queued);
                        } else if (event.type == ENET_EVENT_TYPE_DISCONNECT) {
                            PeerCrypto& crypto = net.crypto[static_cast<size_t>(event.peer - net.host->peers)];
                            crypto.session.stop();
                            std::fill(crypto.ephemeralSecret.begin(), crypto.ephemeralSecret.end(), 0);
                            crypto.ready = false;
                        }
                        if (forTick) {
                            batch.push_back(std::move(queued));
                        }
                        result = enet_host_check_events(net.host, &event);
                    }
                    more = net.host->totalReceivedPackets - before >= 256;
                    if (!more) {
                        break;
                    }
                }
                if (more) {
                    networkBehind++;
                }
                const auto peersStart = std::chrono::steady_clock::now();
                networkPartMicros[NetService] += static_cast<uint64_t>(std::chrono::duration<double, std::micro>(peersStart - serviceStart).count());
                // The peers looked over at most every 10 ms (the tick reads their backlog once a tick; this loop goes round
                // thousands of times a second, and there are as many peers as --max-clients).
                const bool scanPeers = peersStart - net.lastPeerScan >= std::chrono::milliseconds(10);
                if (scanPeers) {
                    net.lastPeerScan = peersStart;
                }
                uint32_t throttled = 0, silent = 0, unacked = 0;
                // Milliseconds since an ENet time stamp (as ENET_TIME_DIFFERENCE, 0 for one just after the service time).
                const auto since = [&net](enet_uint32 time) {
                    const enet_uint32 ahead = time - net.host->serviceTime;
                    return ahead < 86400000u ? 0u : net.host->serviceTime - time;
                };
                for (size_t i = 0; scanPeers && i < net.host->peerCount; i++) {
                    ENetPeer& peer = net.host->peers[i];
                    net.backlog[i].store(enet_list_empty(&peer.outgoingSendReliableCommands) ? 0 : 1, std::memory_order_relaxed);
                    if (peer.state != ENET_PEER_STATE_CONNECTED) {
                        continue;
                    }
                    throttled += peer.packetThrottle <= ENET_PEER_PACKET_THROTTLE_SCALE / 8 ? 1 : 0;
                    silent += since(peer.lastReceiveTime) > 1000 ? 1 : 0;
                    if (!enet_list_empty(&peer.sentReliableCommands)) {
                        const auto* oldest = reinterpret_cast<const ENetOutgoingCommand*>(enet_list_front(&peer.sentReliableCommands));
                        unacked += since(oldest->sentTime) > 1000 ? 1 : 0;
                    }
                }
                if (scanPeers) {
                    net.throttled.store(throttled, std::memory_order_relaxed);
                    net.silent.store(silent, std::memory_order_relaxed);
                    net.unacked.store(unacked, std::memory_order_relaxed);
                }
                networkPartMicros[NetPeers] += static_cast<uint64_t>(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - peersStart).count());
            }
            const auto eventsStart = std::chrono::steady_clock::now();
            if (!batch.empty()) {
                std::lock_guard<std::mutex> lock(eventQueueMutex);
                for (auto& queued : batch) {
                    eventQueue.push_back(std::move(queued));
                }
            }
            networkPartMicros[NetEvents] += static_cast<uint64_t>(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - eventsStart).count());
            networkBusyMicros += static_cast<uint64_t>(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - turnStart).count());
            if (!more) {
                // Until something arrives, at most a millisecond (ENet also has resends and timeouts to look after).
                // Waking on the socket rather than sleeping: a plain 1 ms sleep is some 15 ms on Windows.
                enet_uint32 condition = ENET_SOCKET_WAIT_RECEIVE;
                enet_socket_wait(net.host->socket, &condition, 1);
            }
        }
    }

    void Server::run() {
        using Clock = std::chrono::steady_clock;
        auto start = Clock::now();
        auto last = start;
        auto statsStart = start;
        uint64_t statsTick = simulation.getTick();
        uint32_t statsIn = netTotal(TotalReceivedData);
        uint32_t statsOut = netTotal(TotalSentData);
        uint64_t statsDropped = simulation.getDroppedSteps();
        // Time the tick thread spent working (not sleeping) since the last stats line, and the longest wake-up.
        double busySeconds = 0.0, busiestSeconds = 0.0;
        // The parts' times when the tick woke, and those of the longest wake-up (ms/s says where the time went in all,
        // these where it went in the worst moment).
        std::array<double, PartCount> partsAtWake{}, busiestParts{};
        // A wake-up over SlowTickSeconds is told on the log, where its time went: the parts of the loop here (also those
        // outside every part: the steps run, the cluster, the stats, the positions, the save, the parcels) and the parts
        // of the steps.
        enum Section { SectionReceive, SectionLogins, SectionSteps, SectionSnapshots, SectionAreas, SectionCluster, SectionStats, SectionPositions, SectionSave, SectionParcels, SectionCount };
        static const char* const sectionNames[SectionCount] = {"receive", "logins", "steps", "snapshots", "areas", "cluster", "stats", "positions", "save", "parcels"};
        std::array<double, SectionCount> sections{};
        // The longest time between two snapshots going out since the last stats line (what a client sees as a stutter).
        Clock::time_point lastSnapshotAt = start;
        double longestSnapshotGap = 0.0;
        Clock::time_point sectionFrom;
        auto section = [&](Section done) {
            const auto at = Clock::now();
            sections[done] = std::chrono::duration<double>(at - sectionFrom).count();
            sectionFrom = at;
        };
        static const char* const partNames[PartCount] = {"receive", "move", "players", "animals", "loot", "towns", "ground", "snapshots", "areas", "tiles", "(colliders)", "(enet wait)"};
        while (!stopRequested) {
            // Sleep until the next step is due; networkLoop() keeps receiving on its own thread meanwhile, so
            // a packet never has to wait for this sleep to end before it is read off the socket (only before
            // it is actually applied to the game, which happens below).
            double untilStep = (1.0 - simulation.interpolationAlpha()) * simulation.getStepSeconds();
            if (untilStep > 0.0) {
                preciseSleepFor(untilStep);
            }
            const auto woke = Clock::now();
            partsAtWake = partSeconds;
            sections.fill(0.0);
            sectionFrom = woke;
            {
                PartTimer timer(*this, PartReceive);
                // (Swapped out, not copied: a copy of every packet under the lock held the network threads up meanwhile.)
                std::deque<QueuedNetEvent> batch;
                {
                    std::lock_guard<std::mutex> lock(eventQueueMutex);
                    batch.swap(eventQueue);
                }
                for (QueuedNetEvent& queued : batch) {
                    switch (queued.type) {
                        case ENET_EVENT_TYPE_CONNECT:
                            peerConnections[queued.peer] = queued.connectID;
                            peerChallenges.erase(queued.peer);
                            if (queued.ready) {
                                peerKeys[queued.peer] = PeerKey{queued.challenge, queued.ephemeral};
                            } else {
                                peerKeys.erase(queued.peer);
                            }
                            handleConnect(queued.peer);
                            break;
                        case ENET_EVENT_TYPE_RECEIVE:
                            handleReceive(queued.peer, queued.data.data(), queued.data.size());
                            break;
                        case ENET_EVENT_TYPE_DISCONNECT:
                            handleDisconnect(queued.peer);
                            peerConnections.erase(queued.peer);
                            peerChallenges.erase(queued.peer);
                            peerKeys.erase(queued.peer);
                            resetAsks.erase(queued.peer);
                            break;
                        default:
                            break;
                    }
                }
            }
            section(SectionReceive);
            {
                PartTimer timer(*this, PartReceive);
                finishLogins();
            }
            section(SectionLogins);

            auto now = Clock::now();
            const double passed = std::chrono::duration<double>(now - last).count();
            auto snapshotIfDue = [&]() {
                if (simulation.getTick() >= lastSnapshotTick + config.snapshotInterval) {
                    PartTimer timer(*this, PartSnapshots);
                    broadcastSnapshot();
                    sendClusterStates();
                    lastSnapshotTick = simulation.getTick();
                    const auto sentAt = Clock::now();
                    longestSnapshotGap = std::max(longestSnapshotGap, std::chrono::duration<double>(sentAt - lastSnapshotAt).count());
                    lastSnapshotAt = sentAt;
                }
            };
            // (Catching up several steps in one wake-up, the snapshots due between them go out between them: sent only
            // after all of them, the clients had none for 150-200 ms, a stutter.)
            const int stepsRun = simulation.advance(passed, [&]() {
                snapshotIfDue();
                handOutbox();
            });
            last = now;
            section(SectionSteps);
            snapshotIfDue();
            section(SectionSnapshots);
            {
                PartTimer timer(*this, PartAreas);
                streamAreas(passed);
            }
            serveFarEdits();
            section(SectionAreas);
            updateCluster(steadySeconds());
            sendAwayIdle(steadySeconds());
            updateModeration();
            handOutbox();
            section(SectionCluster);
            // (This wake-up's parts, taken before the stats line starts them again from nothing.)
            std::array<double, PartCount> wakeParts{};
            for (size_t part = 0; part < wakeParts.size(); part++) {
                wakeParts[part] = partSeconds[part] - partsAtWake[part];
            }

            double statsSeconds = std::chrono::duration<double>(now - statsStart).count();
            if (statsSeconds >= 1.0) {
                if (config.printStats) {
                    std::cout << std::fixed << std::setprecision(1) << "[server] tick " << simulation.getTick()
                              << ", sim " << (simulation.getTick() - statsTick) / statsSeconds << " Hz"
                              << ", busy " << 100.0 * busySeconds / statsSeconds << "% (longest " << busiestSeconds * 1000.0 << " ms of "
                              << simulation.getStepSeconds() * 1000.0 << ")"
                              << ", dropped steps " << simulation.getDroppedSteps() - statsDropped
                              << ", players " << players.size()
                              << (clustered() ? " (" + std::to_string(std::count_if(players.begin(), players.end(), [](const auto& entry) { return entry.second.remote(); }))
                                                    + " on other servers, " + std::to_string(std::count_if(links.begin(), links.end(), [](const ClusterLink& link) { return link.ready; }))
                                                    + " linked)" : std::string())
                              << ", objects " << world.getObjects().size()
                              << ", terrain edits " << terrainEdits << " (" << slumpEdits << " slumping" << (slumpEdits > 0 ? " last at (" + std::to_string(std::lround(lastSlumpAt.x)) + ", " + std::to_string(std::lround(lastSlumpAt.y)) + ", " + std::to_string(std::lround(lastSlumpAt.z)) + ")" : std::string()) << ", " << terrainBytes / 1024.0 / statsSeconds << " kB/s, " << terrainVoxels << " voxels " << terrainWater << " water columns; water columns running " << terrain.activeWater() << " asleep " << terrain.sleepingWater() << ")"
                              << ", areas " << areasSent / statsSeconds << "/s (" << areaBytes / 1024.0 / statsSeconds << " kB/s, "
                              << std::accumulate(players.begin(), players.end(), size_t(0), [](size_t sum, const auto& entry) { return sum + entry.second.areaQueue.size(); })
                              << " waiting)"
                              << ", snapshots " << snapshotsSent / statsSeconds << "/s (longest gap " << longestSnapshotGap * 1000.0 << " ms, "
                              << snapshotBytes / 1024.0 / statsSeconds << " kB/s, " << (snapshotPackets > 0 ? static_cast<double>(snapshotBytes) / snapshotPackets : 0.0)
                              << " B each with " << (snapshotPackets > 0 ? static_cast<double>(snapshotPlayers) / snapshotPackets : 0.0) << " players "
                              << (snapshotPackets > 0 ? static_cast<double>(snapshotAnimals) / snapshotPackets : 0.0) << " animals; " << snapshotsQuiet / statsSeconds << "/s left out with nothing to tell)"
                              << ", steps on foot/s " << movesClaimed.load() / statsSeconds << " claimed, " << movesIdle.load() / statsSeconds << " still, "
                              << movesStepped.load() / statsSeconds << " stepped (" << claimsRefused.load() << " claims refused, " << claimsWrong.load() << " wrong)"
                              << ", in " << (netTotal(TotalReceivedData) - statsIn) / 1024.0 / statsSeconds << " kB/s"
                              << ", out " << (netTotal(TotalSentData) - statsOut) / 1024.0 / statsSeconds << " kB/s";
                    {
                        uint32_t throttled = 0, silent = 0, unacked = 0;
                        for (const auto& net : netHosts) {
                            throttled += net->throttled.load();
                            silent += net->silent.load();
                            unacked += net->unacked.load();
                        }
                        // (Busy: each thread's share of its time, on average.)
                        std::cout << "; network: " << netHosts.size() << (netHosts.size() == 1 ? " thread" : " threads") << ", busy "
                                  << 100.0 * networkBusyMicros.exchange(0) * 1e-6 / statsSeconds / static_cast<double>(netHosts.size()) << "%, behind "
                                  << networkBehind.exchange(0) << ", peers throttled " << throttled << " silent " << silent << " unacked " << unacked
                                  << ", refused " << refusedPackets.exchange(0);
                    }
                    uint64_t queued = 0, drops = 0;
                    if (udpQueue(config.port, queued, drops)) {
                        std::cout << ", socket queue " << queued / 1024 << " kB (" << drops << " dropped)";
                    }
                    {
                        // The network thread's parts, and the datagrams: the flush's microseconds per one sent tell ENet's
                        // own work from the system's (a send call is a few microseconds).
                        static const char* const netPartNames[NetworkPartCount] = {"queue", "flush", "service", "peers", "events"};
                        uint64_t micros[NetworkPartCount];
                        for (int part = 0; part < NetworkPartCount; part++) {
                            micros[part] = networkPartMicros[static_cast<size_t>(part)].exchange(0);
                        }
                        const uint32_t sentPackets = netTotal(TotalSentPackets) - statsSentPackets;
                        const uint32_t receivedPackets = netTotal(TotalReceivedPackets) - statsReceivedPackets;
                        statsSentPackets = netTotal(TotalSentPackets);
                        statsReceivedPackets = netTotal(TotalReceivedPackets);
                        std::cout << std::setprecision(1) << "; network ms/s:";
                        for (int part = 0; part < NetworkPartCount; part++) {
                            std::cout << " " << netPartNames[part] << " " << micros[part] * 1e-3 / statsSeconds;
                        }
                        std::cout << " (datagrams out " << sentPackets / statsSeconds << "/s, " << (sentPackets > 0 ? static_cast<double>(micros[NetFlush]) / sentPackets : 0.0)
                                  << " us each in the flush; in " << receivedPackets / statsSeconds << "/s, " << (receivedPackets > 0 ? static_cast<double>(micros[NetService]) / receivedPackets : 0.0)
                                  << " us each in the service; packets handed to ENet " << networkSends.exchange(0) / statsSeconds << "/s)";
                    }
                    std::cout << std::setprecision(0) << "; ms/s:";
                    for (int part = 0; part < PartCount; part++) {
                        std::cout << " " << partNames[part] << " " << partSeconds[static_cast<size_t>(part)] * 1000.0 / statsSeconds;
                    }
                    {
                        // (The busy time none of them covers: the step's own work between them, handing out, the cluster.)
                        double covered = 0.0;
                        for (int part = 0; part < PartColliders; part++) {
                            covered += partSeconds[static_cast<size_t>(part)];
                        }
                        std::cout << " rest " << std::max(0.0, busySeconds - covered) * 1000.0 / statsSeconds;
                    }
                    {
                        static const char* const snapshotPartNames[SnapshotPartCount] = {"players", "animals", "build", "after"};
                        std::cout << "; move ms/s: setup " << moveSplit[0] * 1000.0 / statsSeconds << " walk " << moveSplit[1] * 1000.0 / statsSeconds << " one by one "
                                  << moveSplit[2] * 1000.0 / statsSeconds << " (walkers, all threads' ms/s: " << walkSeconds * 1000.0 / statsSeconds << ")";
                        moveSplit.fill(0.0);
                        walkSeconds = 0.0;
                        std::cout << "; snapshots ms/s:";
                        for (int part = 0; part < SnapshotPartCount; part++) {
                            std::cout << " " << snapshotPartNames[part] << " " << snapshotSplit[static_cast<size_t>(part)] * 1000.0 / statsSeconds;
                        }
                        snapshotSplit.fill(0.0);
                        static const char* const buildPartNames[BuildPartCount] = {"search", "choose", "acks", "players", "animals", "encode"};
                        std::cout << " (build, all " << movers->threads() + 1 << " threads' ms/s:";
                        for (int part = 0; part < BuildPartCount; part++) {
                            std::cout << " " << buildPartNames[part] << " " << buildSplit[static_cast<size_t>(part)] * 1000.0 / statsSeconds;
                        }
                        std::cout << ")";
                        buildSplit.fill(0.0);
                    }
                    // (Density: the share of the full numbers of animals wanted now, kept down by their time budget.)
                    std::cout << "; animals " << flock.all().size() << ", density " << flock.density * 100.0f << "%";
                    std::cout << "; animals ms/s: players " << animalSplit[0] * 1000.0 / statsSeconds << " obstacles " << animalSplit[1] * 1000.0 / statsSeconds << " lights "
                              << animalSplit[2] * 1000.0 / statsSeconds << " flock " << animalSplit[3] * 1000.0 / statsSeconds << " raids " << animalSplit[4] * 1000.0 / statsSeconds
                              << " pets " << animalSplit[5] * 1000.0 / statsSeconds << " (flock: stepping " << flock.partSeconds[0] * 1000.0 / statsSeconds << " apart "
                              << flock.partSeconds[1] * 1000.0 / statsSeconds << " gone/lairs " << flock.partSeconds[2] * 1000.0 / statsSeconds << " new ones "
                              << flock.partSeconds[3] * 1000.0 / statsSeconds << "; stepping: before " << flock.stepSplit[0] * 1000.0 / statsSeconds << " together "
                              << flock.stepSplit[1] * 1000.0 / statsSeconds << " in turn " << flock.stepSplit[2] * 1000.0 / statsSeconds << ", "
                              << static_cast<double>(flock.steppedTogether) / statsSeconds << "/s together";
                    {
                        // (The kinds stepped in turn the most, per second.)
                        std::vector<std::pair<uint64_t, int>> kinds;
                        uint64_t inTurn = 0;
                        for (int species = 0; species < 256; species++) {
                            if (flock.inTurnSpecies[static_cast<size_t>(species)] > 0) {
                                kinds.emplace_back(flock.inTurnSpecies[static_cast<size_t>(species)], species);
                                inTurn += flock.inTurnSpecies[static_cast<size_t>(species)];
                            }
                        }
                        std::sort(kinds.rbegin(), kinds.rend());
                        std::cout << ", " << static_cast<double>(inTurn) / statsSeconds << "/s in turn:";
                        for (size_t i = 0; i < kinds.size() && i < 6; i++) {
                            std::cout << " " << Tomulo::Chickens::speciesName(static_cast<uint8_t>(kinds[i].second)) << " " << static_cast<double>(kinds[i].first) / statsSeconds;
                        }
                    }
                    {
                        // (The new ones: before the places' turns, then the kinds whose tries took the most, ms/s with tries and
                        // those that brought one per second; "camps" the beasts' herds at their camps.)
                        std::cout << "; new ones: places " << flock.spawnPlacesSeconds * 1000.0 / statsSeconds;
                        std::vector<std::pair<double, int>> kinds;
                        for (int kind = 0; kind < 256; kind++) {
                            if (flock.spawnTries[static_cast<size_t>(kind)] > 0) {
                                kinds.emplace_back(flock.spawnSeconds[static_cast<size_t>(kind)], kind);
                            }
                        }
                        std::sort(kinds.rbegin(), kinds.rend());
                        for (size_t i = 0; i < kinds.size() && i < 6; i++) {
                            const size_t kind = static_cast<size_t>(kinds[i].second);
                            std::cout << " " << (kind == 255 ? std::string("camps") : Tomulo::Chickens::speciesName(static_cast<uint8_t>(kind))) << " "
                                      << kinds[i].first * 1000.0 / statsSeconds << " (" << static_cast<double>(flock.spawnTries[kind]) / statsSeconds << "/s, "
                                      << static_cast<double>(flock.spawnMade[kind]) / statsSeconds << " made)";
                        }
                        flock.spawnPlacesSeconds = 0.0;
                        flock.spawnSeconds.fill(0.0);
                        flock.spawnTries.fill(0);
                        flock.spawnMade.fill(0);
                    }
                    std::cout << ")";
                    animalSplit.fill(0.0);
                    flock.partSeconds.fill(0.0);
                    flock.stepSplit.fill(0.0);
                    flock.steppedTogether = 0;
                    flock.inTurnSpecies.fill(0);
                    std::cout << "; tiles waiting " << terrain.tilesWaiting() << ", made where read " << static_cast<double>(terrain.takeTilesMadeOnRead()) / statsSeconds << "/s";
                    std::cout << "; longest tick ms:";
                    for (int part = 0; part < PartCount; part++) {
                        if (busiestParts[static_cast<size_t>(part)] >= 0.001) {
                            std::cout << " " << partNames[part] << " " << busiestParts[static_cast<size_t>(part)] * 1000.0;
                        }
                    }
                    std::cout << std::endl;
                    std::cout.unsetf(std::ios::floatfield);
                    std::cout.precision(6);
                }
                statsStart = now;
                statsTick = simulation.getTick();
                statsIn = netTotal(TotalReceivedData);
                statsOut = netTotal(TotalSentData);
                statsDropped = simulation.getDroppedSteps();
                busySeconds = 0.0;
                busiestSeconds = 0.0;
                longestSnapshotGap = 0.0;
                snapshotsSent = 0;
                snapshotPackets = 0;
                snapshotBytes = 0;
                snapshotPlayers = 0;
                snapshotAnimals = 0;
                snapshotsQuiet = 0;
                terrainEdits = 0;
                slumpEdits = 0;
                terrainBytes = 0;
                terrainVoxels = 0;
                terrainWater = 0;
                areasSent = 0;
                areaBytes = 0;
                movesClaimed = 0;
                movesIdle = 0;
                movesStepped = 0;
                claimsRefused = 0;
                claimsWrong = 0;
                partSeconds.fill(0.0);
                partsAtWake.fill(0.0);
                busiestParts.fill(0.0);
            }
            section(SectionStats);
            double elapsed = std::chrono::duration<double>(now - start).count();
            if (elapsed - lastPositionTime >= PositionIntervalSeconds) {
                lastPositionTime = elapsed;
                for (const auto& entry : players) {
                    rememberPosition(entry.second, true);
                }
            }
            section(SectionPositions);
            if (elapsed - lastSaveTime >= SaveIntervalSeconds) {
                const bool terrainDue = terrainDirty && elapsed - lastTerrainSaveTime >= config.terrainSaveMinutes * 60.0;
                if ((world.isDirty() || terrainDue) && startSave(terrainDue)) {
                    lastSaveTime = elapsed;
                    if (terrainDue) lastTerrainSaveTime = elapsed;
                }
            }
            section(SectionSave);
            updateParcels();
            updateMarket();
            section(SectionParcels);
            const double busy = std::chrono::duration<double>(Clock::now() - woke).count();
            busySeconds += busy;
            if (busy > busiestSeconds) {
                busiestSeconds = busy;
                busiestParts = wakeParts;
            }
            if (busy > SlowTickSeconds) {
                std::cout << std::fixed << std::setprecision(0) << "[server] slow tick " << simulation.getTick() << ": " << busy * 1000.0 << " ms (" << stepsRun << " steps):";
                for (int i = 0; i < SectionCount; i++) {
                    if (sections[static_cast<size_t>(i)] >= 0.001) {
                        std::cout << " " << sectionNames[i] << " " << sections[static_cast<size_t>(i)] * 1000.0;
                    }
                }
                std::cout << "; the steps' parts:";
                for (int part = 0; part < PartCount; part++) {
                    if (wakeParts[static_cast<size_t>(part)] >= 0.001) {
                        std::cout << " " << partNames[part] << " " << wakeParts[static_cast<size_t>(part)] * 1000.0;
                    }
                }
                std::cout << std::endl;
                std::cout.unsetf(std::ios::floatfield);
                std::cout.precision(6);
            }
            if (config.duration > 0.0 && elapsed >= config.duration) {
                std::cout << "[server] duration reached" << std::endl;
                break;
            }
        }
        // Players still connected are remembered where they stand (and the other servers of a cluster are told).
        for (const auto& entry : players) {
            rememberPosition(entry.second, true);
        }
        flushJournal(steadySeconds(), true);
        handOutbox();
        // Stop and join the network thread before touching the host directly again (shutdownClients below
        // calls enet_host_service itself, which must not run concurrently with networkLoop).
        networkRunning = false;
        for (auto& net : netHosts) {
            if (net->thread.joinable()) {
                net->thread.join();
            }
        }
        for (auto& net : netHosts) {
            std::lock_guard<std::mutex> handedLock(net->handedMutex);
            std::lock_guard<std::mutex> lock(*net->mutex);
            deliver(*net, net->handed);
            enet_host_flush(net->host);
        }
        stopLogins();
        // Saved first, then the clients let go (that waits up to a second): a closed console window gives the program only
        // a few seconds (main.cpp).
        saveAll();
        shutdownClients();
        std::cout << "[server] stopped after " << simulation.getTick() << " ticks" << std::endl;
    }
    void Server::saveAll() {
        if (world.isDirty() || terrainDirty) {
            saveWorld();
        }
        if (ledger && ledger->dirty()) {
            std::string parcelError;
            if (!ledger->save(parcelError)) {
                std::cout << "[server] saving the parcels failed: " << parcelError << std::endl;
            }
        }
    }

    void Server::loginLoop() {
        std::unique_lock<std::mutex> lock(loginMutex);
        while (true) {
            loginWake.wait(lock, [this] { return loginStopping || !loginJobs.empty(); });
            if (loginStopping) {
                return;
            }
            LoginJob job = std::move(loginJobs.front());
            loginJobs.pop_front();
            lock.unlock();
            std::string password;
            uint32_t birth = 0;
            job.result = Net::openCredentials(loginSecret, loginPublic, job.challenge, job.sealed, password, birth)
                             ? accounts.login(job.name, password, job.registerAccount, birth, job.canonical, job.error)
                             : Accounts::Result::BadFormat;
            lock.lock();
            loginsDone.push_back(std::move(job));
        }
    }
    void Server::stopLogins() {
        {
            std::lock_guard<std::mutex> lock(loginMutex);
            loginStopping = true;
        }
        loginWake.notify_all();
        for (std::thread& thread : loginThreads) {
            if (thread.joinable()) {
                thread.join();
            }
        }
        loginThreads.clear();
    }
    void Server::finishLogins() {
        std::vector<LoginJob> done;
        {
            std::lock_guard<std::mutex> lock(loginMutex);
            done.swap(loginsDone);
        }
        for (LoginJob& job : done) {
            ENetPeer* peer = job.peer;
            loggingIn.erase(peer);
            // Still the same connection (it may have gone, and its slot been taken by another, while the hash was made)?
            auto connection = peerConnections.find(peer);
            const bool here = connection != peerConnections.end() && connection->second == job.connectID;
            if (!here || peerPlayer(peer) != 0) {
                continue;
            }
            const Accounts::Result login = job.result;
            if (login != Accounts::Result::Ok && login != Accounts::Result::Registered) {
                std::cout << "[server] " << peerAddress(peer) << " could not log in as " << job.name << ": " << Accounts::resultText(login) << std::endl;
                uint32_t reason = login == Accounts::Result::UnknownAccount ? Net::ReasonUnknownAccount
                                  : login == Accounts::Result::BadPassword ? Net::ReasonBadPassword
                                  : login == Accounts::Result::Locked ? Net::ReasonLocked
                                  : login == Accounts::Result::BadBirth ? Net::ReasonBirthDate
                                  : login == Accounts::Result::TooYoung ? Net::ReasonTooYoung
                                                                      : Net::ReasonBadAccount;
                disconnectLater(peer, reason);
                continue;
            }
            if (login == Accounts::Result::Registered) {
                std::cout << "[server] new account " << job.canonical << " from " << peerAddress(peer) << " (" << accounts.count() << " accounts)" << std::endl;
                if (!job.error.empty()) {
                    std::cout << "[server] saving the accounts failed: " << job.error << std::endl;
                }
                sendAccount(job.canonical);
            }
            {
                // The Hello said which Terms were accepted (and was refused if not these): the account keeps that, and when.
                std::string termsError;
                if (accounts.setTerms(job.canonical, Net::TermsVersion, static_cast<int64_t>(std::time(nullptr)), termsError)) {
                    if (!termsError.empty()) {
                        std::cout << "[server] saving the accounts failed: " << termsError << std::endl;
                    }
                    sendAccount(job.canonical);
                }
            }
            // One login per account at a time.
            bool playing = false;
            for (const auto& entry : players) {
                std::string a = entry.second.name, b = job.canonical;
                std::transform(a.begin(), a.end(), a.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                std::transform(b.begin(), b.end(), b.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                playing = playing || (!entry.second.bot && a == b);
            }
            if (playing) {
                std::cout << "[server] " << job.canonical << " is already playing" << std::endl;
                disconnectLater(peer, Net::ReasonAlreadyOnline);
                continue;
            }
            joinPlayer(peer, job.canonical);
        }
    }
    void Server::joinPlayer(ENetPeer* peer, const std::string& playerName) {
        if (config.requireAccounts && accounts.isBanned(playerName)) {
            std::cout << "[server] " << playerName << " from " << peerAddress(peer) << " is banned" << std::endl;
            disconnectLater(peer, Net::ReasonBanned);
            return;
        }
        Player& player = addPlayer(playerName, peer, false);
        player.lastActive = steadySeconds();
        // What they said before leaving a little while ago (for a report on them).
        takeLeftChat(player);
        setPeerPlayer(peer, player.id);
        player.admin = config.requireAccounts && accounts.isAdmin(playerName);
        if (player.admin) {
            std::cout << "[server] " << playerName << " is an admin" << std::endl;
        }
        Net::WelcomeMessage welcome;
        welcome.playerId = player.id;
        welcome.tickRate = static_cast<float>(simulation.getTickRate());
        welcome.snapshotInterval = config.snapshotInterval;
        welcome.terrainSeed = terrain.getSeed();
        welcome.hasLook = world.hasLook(playerName);
        send(peer, Net::encode(welcome), Net::ReliableChannel, true);
        // The world around the player (what players placed and dug there) comes in areas, nearest first, from the
        // next tick on (streamAreas). Then the rest of what there is to know.
        // The sculptures this player carries, and how many.
        {
            Net::StatuesMessage statues;
            if (const std::map<int, Sculpt::Carried>* mine = world.statuesOf(playerName)) {
                statues.count = static_cast<uint16_t>(mine->size());
                for (const auto& held : *mine) {
                    Net::StatueInfoMessage info;
                    info.place = static_cast<uint8_t>(held.first);
                    info.present = true;
                    info.name = held.second.name;
                    info.behaviors[0] = held.second.state.behaviors[0];
                    info.behaviors[1] = held.second.state.behaviors[1];
                    info.blueprint = held.second.blueprint;
                    Sculpt::runs(held.second.block, info.runs);
                    send(peer, Net::encode(info), Net::ReliableChannel, true);
                }
            }
            send(peer, Net::encode(statues), Net::ReliableChannel, true);
        }
        sendTreesSync(peer);
        sendHerbPlants(peer);
        sendFarm(peer);
        // The arrows stuck about (the flying ones land before long).
        for (const FlyingArrow& arrow : arrows) {
            if (arrow.stuck) {
                send(peer, Net::encode(arrowMessage(arrow, Net::ArrowMessage::Stuck)), Net::ReliableChannel, true);
            }
        }
        // ... and the newcomer itself; the others when they come into its snapshots (introduce).
        introduce(player, player);
        sendInventory(player);
        sendExperience(player);
        sendQuests(player);
        for (const Quests::Quest& quest : player.quests) {
            if (Quests::isFirstStep(quest)) tellFirstStep(player, quest);
        }
        if (player.health < player.maxHealth()) {
            sendVitals(player, 0);
            player.sentHealth = player.healthByte();
        }
        sendWeather(peer);
        sendSeason(peer);
        // The land parcels: where they are, what this player owns, and what is on sale.
        {
            Net::ParcelsMessage known;
            known.full = true;
            known.parcels = parcelMap.all();
            send(peer, Net::encode(known), Net::ReliableChannel, true);
        }
        if (ledger && ledger->setShirt(player.name, player.look.shirt)) {
            parcelMap.set(ledger->active());
            broadcastParcels(parcelMap.all(), true);
        }
        sendOwnedParcels(player);
        sendParcelOffer(player);
        if (ledger) {
            for (const Net::ParcelStatusMessage& status : ledger->pending(player.name)) {
                sendParcelStatus(player, status);
            }
            deliverCoins(player);
        }
        deliverMail(player);
        // Its friends and blocks, and its friends here are told it came (serverfriends.cpp).
        friendJoined(player);
        if (config.requireAccounts && mailer.enabled() && accounts.email(playerName).empty()) {
            tellPlayer(player, "Add an e-mail address with /email <address> so you can reset your password if you lose it");
        }
    }

    void Server::deliverCoins(Player& player) {
        if (!ledger || player.bot || player.remote() || player.peer == nullptr) {
            return;
        }
        const Terrain::ItemKind coin = Terrain::lootItem(Terrain::CoinLoot);
        for (const ParcelLedger::CoinGrant& grant : ledger->coinGrants()) {
            if (grant.owner != player.name || world.coinsDelivered(player.name, grant.txid)) {
                continue;
            }
            // The purse takes any number (up to its 32-bit limit, which no purchase gets near).
            player.inventory.loot[static_cast<size_t>(Terrain::CoinLoot)] += std::min(grant.coins, player.inventory.roomFor(coin));
            // The bag and the mark go into the same world save (and the same player record): given once.
            world.markCoinsDelivered(player.name, grant.txid);
            world.setInventory(player.name, player.inventory);
            sendInventory(player);
            tellPlayer(player, std::to_string(grant.coins) + " coins were put in your bag");
            std::cout << "[server] parcels: " << player.name << " got " << grant.coins << " bought coins (payment " << grant.txid << ")" << std::endl;
        }
    }

    void Server::handleConnect(ENetPeer* peer) {
        if (handleClusterConnect(peer)) {
            return;
        }
        setPeerPlayer(peer, 0);
        std::cout << "[server] connection from " << peerAddress(peer) << std::endl;
    }
    void Server::handleKeyRequest(ENetPeer* peer) {
        // The key to seal a login to, and a challenge that holds for this connection only. (Asked for, not offered on
        // connecting: a server of the cluster connects here too, and expects its own first word.)
        // (Both made on connecting, by the network thread: it keeps the ephemeral key's secret half and starts the
        // encryption when the Hello comes.)
        auto given = peerKeys.find(peer);
        if (given == peerKeys.end()) {
            std::cout << "[server] the system's random source failed: " << peerAddress(peer) << " can't log in" << std::endl;
            disconnectLater(peer, Net::ReasonServerShutdown);
            return;
        }
        auto found = peerChallenges.insert_or_assign(peer, given->second.challenge).first;
        // First what this server is, so a client of another protocol says who has to update, and sends no password.
        Net::ServerVersionMessage version;
        version.version = Net::gameVersion();
        send(peer, Net::encode(version), Net::ReliableChannel, true);
        Net::ServerKeyMessage key;
        key.publicKey.assign(loginPublic.begin(), loginPublic.end());
        key.challenge.assign(found->second.begin(), found->second.end());
        key.ephemeral.assign(given->second.ephemeral.begin(), given->second.ephemeral.end());
        send(peer, Net::encode(key), Net::ReliableChannel, true);
    }
    void Server::handleResetPassword(ENetPeer* peer, const Net::ResetPasswordMessage& message) {
        auto answer = [&](uint8_t status) {
            Net::ResetResultMessage result;
            result.status = status;
            send(peer, Net::encode(result), Net::ReliableChannel, true);
        };
        auto lower = [](std::string text) {
            std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return text;
        };
        if (!config.requireAccounts) {
            return;
        }
        const double now = steadySeconds();
        // A connection may ask a few times (a code, then some tries at it), however many names it tries.
        if (++resetAsks[peer] > 8) {
            answer(Net::ResetWait);
            return;
        }
        std::string name = Net::sanitizeName(message.name), canonical;
        const bool known = accounts.find(name, canonical);
        const std::string key = lower(known ? canonical : name);
        if (message.sealed.empty()) {
            if (!mailer.enabled()) {
                answer(Net::ResetMailOff);
                return;
            }
            // One code a minute per name (names without an account too, and the answer is the same either way: this does
            // not say which names exist).
            auto asked = resetAsked.find(key);
            if (asked != resetAsked.end() && now - asked->second < 60.0) {
                answer(Net::ResetWait);
                return;
            }
            if (resetAsked.size() > 20000) {
                resetAsked.clear();
            }
            resetAsked[key] = now;
            const std::string address = known ? accounts.email(canonical) : std::string();
            uint8_t bytes[4];
            if (!address.empty() && Net::randomBytes(bytes, 4)) {
                const uint32_t value = (static_cast<uint32_t>(bytes[0]) | static_cast<uint32_t>(bytes[1]) << 8 | static_cast<uint32_t>(bytes[2]) << 16 | static_cast<uint32_t>(bytes[3]) << 24) % 100000000u;
                char digits[16];
                std::snprintf(digits, sizeof(digits), "%08u", value);
                ResetCode& reset = resetCodes[key];
                reset.code = digits;
                reset.expires = now + 900.0;
                reset.tries = 0;
                mailer.send(address, "Your Hiili password reset code",
                            "Someone (hopefully you) asked to reset the password of the Hiili account " + canonical + ".\n\nYour code: " + reset.code
                                + "\n\nIt works for 15 minutes. Type it on the login screen (Forgot password) with the new password you want.\n"
                                  "If you did not ask for this, ignore this mail: your password has not changed.\n");
                std::cout << "[server] a password reset code was e-mailed for " << canonical << " (asked from " << peerAddress(peer) << ")" << std::endl;
            }
            answer(Net::ResetCodeSent);
            return;
        }
        auto challenge = peerChallenges.find(peer);
        std::string password;
        uint32_t number = 0;
        if (challenge == peerChallenges.end() || !Net::openCredentials(loginSecret, loginPublic, challenge->second, message.sealed, password, number)) {
            disconnectLater(peer, Net::ReasonBadMessage);
            return;
        }
        auto reset = resetCodes.find(key);
        if (!known || reset == resetCodes.end() || reset->second.expires < now) {
            if (reset != resetCodes.end()) {
                resetCodes.erase(reset);
            }
            answer(Net::ResetBadCode);
            return;
        }
        char digits[16];
        std::snprintf(digits, sizeof(digits), "%08u", number);
        // Compared without stopping at the first difference; five wrong tries end the code.
        unsigned char difference = 0;
        for (size_t i = 0; i < 8; i++) {
            difference |= static_cast<unsigned char>(digits[i] ^ reset->second.code[i]);
        }
        if (difference != 0) {
            if (++reset->second.tries >= 5) {
                resetCodes.erase(reset);
            }
            std::cout << "[server] wrong password reset code for " << canonical << " from " << peerAddress(peer) << std::endl;
            answer(Net::ResetBadCode);
            return;
        }
        std::string error;
        if (password.size() < Accounts::MinPasswordLength || !accounts.setPassword(canonical, password, error)) {
            // (The code stays good for a better password.)
            answer(Net::ResetBadPassword);
            return;
        }
        resetCodes.erase(reset);
        std::cout << "[server] " << canonical << " reset the password with an e-mailed code (from " << peerAddress(peer) << ")" << std::endl;
        if (!error.empty()) std::cout << "[server] saving the accounts failed: " << error << std::endl;
        sendAccount(canonical);
        answer(Net::ResetChanged);
    }
    void Server::disconnectLater(ENetPeer* peer, uint32_t reason) {
        Outgoing out;
        out.peers.push_back(target(peer));
        out.disconnect = reason;
        outbox.push_back(std::move(out));
    }
    std::pair<ENetPeer*, uint32_t> Server::target(ENetPeer* peer) const {
        auto found = peerConnections.find(peer);
        return {peer, found != peerConnections.end() ? found->second : 0u};
    }
    size_t Server::netHostIndex(ENetPeer* peer) const {
        for (size_t i = 0; i < netHosts.size(); i++) {
            if (peer->host == netHosts[i]->host) {
                return i;
            }
        }
        return 0;
    }
    Server::NetHost& Server::netHostOf(ENetPeer* peer) const {
        return *netHosts[netHostIndex(peer)];
    }
    uint32_t Server::netTotal(NetTotal which) const {
        uint32_t total = 0;
        for (const auto& net : netHosts) {
            total += which == TotalSentData ? net->host->totalSentData : which == TotalReceivedData ? net->host->totalReceivedData
                     : which == TotalSentPackets ? net->host->totalSentPackets : net->host->totalReceivedPackets;
        }
        return total;
    }
    bool Server::backlogged(ENetPeer* peer) const {
        const NetHost& net = netHostOf(peer);
        const size_t slot = static_cast<size_t>(peer - net.host->peers);
        return slot < net.host->peerCount && net.backlog[slot].load(std::memory_order_relaxed) != 0;
    }
    void Server::handOutbox() {
        if (outbox.empty()) {
            return;
        }
        // Each host's thread gets what goes to its own peers: a message to peers on several hosts goes to each with its share.
        std::vector<std::vector<Outgoing>> shares(netHosts.size());
        for (Outgoing& out : outbox) {
            if (netHosts.size() == 1) {
                shares[0].push_back(std::move(out));
                continue;
            }
            size_t first = netHosts.size();
            bool mixed = false;
            for (const auto& target : out.peers) {
                const size_t index = netHostIndex(target.first);
                if (first == netHosts.size()) {
                    first = index;
                } else if (index != first) {
                    mixed = true;
                    break;
                }
            }
            if (!mixed) {
                shares[first == netHosts.size() ? 0 : first].push_back(std::move(out));
                continue;
            }
            std::vector<Outgoing> split(netHosts.size());
            for (const auto& target : out.peers) {
                split[netHostIndex(target.first)].peers.push_back(target);
            }
            for (size_t i = 0; i < netHosts.size(); i++) {
                if (!split[i].peers.empty()) {
                    split[i].bytes = out.bytes;
                    split[i].channel = out.channel;
                    split[i].reliable = out.reliable;
                    split[i].disconnect = out.disconnect;
                    shares[i].push_back(std::move(split[i]));
                }
            }
        }
        outbox.clear();
        for (size_t i = 0; i < netHosts.size(); i++) {
            if (shares[i].empty()) {
                continue;
            }
            NetHost& net = *netHosts[i];
            std::lock_guard<std::mutex> lock(net.handedMutex);
            if (net.handed.empty()) {
                net.handed.swap(shares[i]);
            } else {
                for (Outgoing& out : shares[i]) {
                    net.handed.push_back(std::move(out));
                }
            }
        }
    }
    void Server::deliver(NetHost& net, std::vector<Outgoing>& items) {
        const auto queueStart = std::chrono::steady_clock::now();
        uint64_t sends = 0;
        bool any = false;
        for (Outgoing& out : items) {
            if (out.disconnect != ~0u) {
                for (const auto& [peer, connection] : out.peers) {
                    if (connection == 0 || peer->connectID == connection) {
                        enet_peer_disconnect_later(peer, out.disconnect);
                    }
                }
                continue;
            }
            // (An unreliable one bigger than a datagram is split into unreliable pieces too: ENet would send them reliably, and
            // the client would open it as a reliable one: Net::Session.)
            const uint32_t flags = out.reliable ? ENET_PACKET_FLAG_RELIABLE : ENET_PACKET_FLAG_UNRELIABLE_FRAGMENT;
            // One packet shared by the connections not encrypted yet (before their Hello; the cluster's links); each other one
            // its own, sealed for it.
            ENetPacket* plain = nullptr;
            for (const auto& [peer, connection] : out.peers) {
                // (Not to another connection that took the slot meanwhile.)
                if (peer->state != ENET_PEER_STATE_CONNECTED || (connection != 0 && peer->connectID != connection)) {
                    continue;
                }
                Net::Session& session = net.crypto[static_cast<size_t>(peer - net.host->peers)].session;
                if (!session.active()) {
                    if (plain == nullptr) {
                        plain = enet_packet_create(out.bytes.data(), out.bytes.size(), flags);
                    }
                    enet_peer_send(peer, out.channel, plain);
                    sends++;
                    continue;
                }
                ENetPacket* sealed = enet_packet_create(nullptr, Net::Session::sealedSize(out.bytes.size(), out.reliable), flags);
                if (sealed == nullptr) {
                    continue;
                }
                if (!session.seal(out.bytes.data(), out.bytes.size(), out.channel, out.reliable, sealed->data) || enet_peer_send(peer, out.channel, sealed) != 0) {
                    enet_packet_destroy(sealed);
                    // (A reliable one's number is spent: nothing after it could be opened.)
                    if (out.reliable) {
                        enet_peer_disconnect_later(peer, Net::ReasonBadMessage);
                    }
                    continue;
                }
                sends++;
            }
            if (plain != nullptr && plain->referenceCount == 0) {
                enet_packet_destroy(plain);
            }
            any = true;
        }
        items.clear();
        const auto flushStart = std::chrono::steady_clock::now();
        if (any) {
            enet_host_flush(net.host);
        }
        networkSends += sends;
        networkPartMicros[NetQueue] += static_cast<uint64_t>(std::chrono::duration<double, std::micro>(flushStart - queueStart).count());
        networkPartMicros[NetFlush] += static_cast<uint64_t>(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - flushStart).count());
    }
    void Server::startCrypto(NetHost& net, ENetPeer* peer, QueuedNetEvent& queued) {
        PeerCrypto& crypto = net.crypto[static_cast<size_t>(peer - net.host->peers)];
        crypto.session.stop();
        crypto.ready = Net::randomBytes(crypto.challenge.data(), crypto.challenge.size()) && Net::makeKeyPair(crypto.ephemeralSecret, crypto.ephemeral);
        queued.ready = crypto.ready;
        queued.challenge = crypto.challenge;
        queued.ephemeral = crypto.ephemeral;
    }
    bool Server::openIncoming(NetHost& net, ENetPeer* peer, uint8_t channel, const uint8_t* data, size_t size, bool reliable, std::vector<uint8_t>& out) {
        PeerCrypto& crypto = net.crypto[static_cast<size_t>(peer - net.host->peers)];
        if (crypto.session.active()) {
            if (crypto.session.open(data, size, channel, reliable, out)) {
                return true;
            }
            // Made up, changed, sent again, or not sealed at all: never for the tick. (A reliable one lost: what follows it on
            // its channel can't be opened either.)
            refusedPackets++;
            if (reliable) {
                enet_peer_disconnect_later(peer, Net::ReasonBadMessage);
            }
            return false;
        }
        out.assign(data, data + size);
        // The Hello starts it (once a connection): all that comes after it, both ways, is sealed. The tick checks the Hello
        // itself as before; one it refuses ends the connection anyway.
        if (crypto.ready && Net::peekType(data, size) == static_cast<uint8_t>(Net::MessageType::Hello)) {
            Net::HelloMessage hello;
            Net::SessionKeys keys;
            if (Net::decode(data, size, hello) && hello.version == Net::ProtocolVersion &&
                Net::helloSessionKeys(loginSecret, loginPublic, crypto.ephemeralSecret, crypto.ephemeral, crypto.challenge, hello.sealed, keys)) {
                crypto.session.start(keys, true);
            }
            std::fill(keys.toServer.begin(), keys.toServer.end(), 0);
            std::fill(keys.toClient.begin(), keys.toClient.end(), 0);
            std::fill(crypto.ephemeralSecret.begin(), crypto.ephemeralSecret.end(), 0);
            crypto.ready = false;
        }
        return true;
    }
    void Server::handleReceive(ENetPeer* peer, const uint8_t* data, size_t size) {
        if (handleClusterReceive(peer, data, size)) {
            return;
        }
        uint32_t id = peerPlayer(peer);
        if (id != 0 && Net::peekType(data, size) != static_cast<uint8_t>(Net::MessageType::Input)) {
            auto active = players.find(id);
            if (active != players.end()) {
                active->second.lastActive = steadySeconds();
            }
        }
        switch (static_cast<Net::MessageType>(Net::peekType(data, size))) {
            case Net::MessageType::KeyRequest: {
                if (id == 0) {
                    handleKeyRequest(peer);
                }
                break;
            }
            case Net::MessageType::ResetPassword: {
                Net::ResetPasswordMessage message;
                if (id != 0) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    disconnectLater(peer, Net::ReasonBadMessage);
                    break;
                }
                handleResetPassword(peer, message);
                break;
            }
            case Net::MessageType::Hello: {
                Net::HelloMessage hello;
                if (id != 0) {
                    break;
                }
                if (!Net::decode(data, size, hello)) {
                    disconnectLater(peer, Net::ReasonBadMessage);
                    break;
                }
                if (hello.version != Net::ProtocolVersion) {
                    std::cout << "[server] " << peerAddress(peer) << " uses protocol " << hello.version << ", need " << Net::ProtocolVersion << std::endl;
                    disconnectLater(peer, Net::ReasonVersionMismatch);
                    break;
                }
                if (clustered()) {
                    const size_t clients = static_cast<size_t>(std::count_if(players.begin(), players.end(), [](const auto& entry) { return entry.second.peer != nullptr; }));
                    if (clients >= config.maxClients) {
                        std::cout << "[server] " << peerAddress(peer) << " refused: " << clients << " players, the most (--max-clients)" << std::endl;
                        disconnectLater(peer, Net::ReasonServerShutdown);
                        break;
                    }
                }
                std::string playerName = Net::sanitizeName(hello.name);
                if (config.requireAccounts) {
                    if (hello.terms != Net::TermsVersion) {
                        std::cout << "[server] " << peerAddress(peer) << " refused: the Terms of Service not accepted" << std::endl;
                        disconnectLater(peer, Net::ReasonTerms);
                        break;
                    }
                    // Sealed to a challenge this connection was given, or it is no login at all.
                    auto challenge = peerChallenges.find(peer);
                    if (challenge == peerChallenges.end()) {
                        disconnectLater(peer, Net::ReasonBadMessage);
                        break;
                    }
                    // Who is this? The password's hash is made on a login thread (it takes a while on purpose), and the join
                    // goes on in finishLogins once it is checked.
                    // A new account's name goes through the chat filter (one made already keeps its name).
                    std::string known;
                    if (hello.registerAccount && !accounts.find(playerName, known) && !nameAllowed(playerName)) {
                        disconnectLater(peer, Net::ReasonBadName);
                        break;
                    }
                    if (loggingIn.insert(peer).second) {
                        LoginJob job;
                        job.peer = peer;
                        job.connectID = target(peer).second;
                        job.name = playerName;
                        job.sealed = hello.sealed;
                        job.challenge = challenge->second;
                        job.registerAccount = hello.registerAccount;
                        {
                            std::lock_guard<std::mutex> lock(loginMutex);
                            loginJobs.push_back(std::move(job));
                        }
                        loginWake.notify_one();
                    }
                    break;
                }
                if (!nameAllowed(playerName)) {
                    disconnectLater(peer, Net::ReasonBadName);
                    break;
                }
                joinPlayer(peer, playerName);
                break;
            }
            case Net::MessageType::LookRequest: {
                Net::LookRequestMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot || !Net::decode(data, size, message)) {
                    break;
                }
                // The character the player made: kept with the player, and shown to everyone.
                it->second.look = message.look;
                world.setLook(it->second.name, message.look);
                Net::AppearanceMessage appearance;
                appearance.id = it->second.id;
                appearance.look = message.look;
                broadcast(Net::encode(appearance), Net::ReliableChannel, true);
                if (clustered()) {
                    Cluster::LookMessage look;
                    look.id = it->second.id;
                    look.look = message.look;
                    clusterBroadcast(Cluster::encode(look));
                }
                std::cout << "[server] " << it->second.name << " made a character: " << Tomulo::Appearance::code(message.look) << std::endl;
                // The walls of the player's parcels take the new shirt colour.
                if (ledger && ledger->setShirt(it->second.name, message.look.shirt)) {
                    parcelMap.set(ledger->active());
                    broadcastParcels(parcelMap.all(), true);
                }
                break;
            }
            case Net::MessageType::WalletLink:
            case Net::MessageType::ParcelClaim:
            case Net::MessageType::ParcelActivate: {
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                Player& player = it->second;
                const Net::MessageType type = static_cast<Net::MessageType>(Net::peekType(data, size));
                if (type == Net::MessageType::WalletLink) {
                    Net::WalletLinkMessage message;
                    if (Net::decode(data, size, message)) handleWalletLink(player, message);
                } else if (type == Net::MessageType::ParcelClaim) {
                    Net::ParcelClaimMessage message;
                    if (Net::decode(data, size, message)) handleParcelClaim(player, message);
                    else sendParcelStatus(player, Net::ParcelStatusMessage::ClaimRefused, "the payment could not be read");
                } else {
                    Net::ParcelActivateMessage message;
                    if (Net::decode(data, size, message)) handleParcelActivate(player, message);
                }
                break;
            }
            case Net::MessageType::Input: {
                Net::InputMessage message;
                auto it = players.find(id);
                if (it == players.end() || !Net::decode(data, size, message, it->second.lastReceivedSequence, static_cast<uint32_t>(simulation.getTick()))) {
                    break;
                }
                // Each message repeats recent inputs; queue only the ones not seen yet. Sequence gaps
                // (inputs lost beyond the repeats) are skipped, the client's reconciliation fixes them.
                Player& player = it->second;
                for (const Tomulo::PlayerInput& input : message.inputs) {
                    if (input.buttons != 0 || input.yaw != player.lastYaw) {
                        player.lastActive = steadySeconds();
                        player.lastYaw = input.yaw;
                    }
                }
                // (Taken in when its next snapshot is made.)
                if (message.snapshotAck != 0 && player.acks.size() < 8) {
                    player.acks.push_back(message.snapshotAck);
                }
                for (size_t i = 0; i < message.inputs.size(); i++) {
                    uint32_t sequence = message.firstSequence + static_cast<uint32_t>(i);
                    if (sequence > player.lastReceivedSequence) {
                        Player::QueuedInput queued;
                        queued.sequence = sequence;
                        queued.input = message.inputs[i];
                        // (The claim is the newest input's.)
                        queued.hasClaim = message.hasClaim && i + 1 == message.inputs.size();
                        queued.claim = message.claim;
                        player.inputQueue.push_back(queued);
                        player.lastReceivedSequence = sequence;
                    }
                }
                while (player.inputQueue.size() > MaxQueuedInputs) {
                    player.inputQueue.pop_front();
                }
                break;
            }
            case Net::MessageType::PlaceRequest: {
                Net::PlaceRequestMessage message;
                auto it = players.find(id);
                if (it == players.end()) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                if (refuseWorldChange(it->second, message.requestId)) {
                    break;
                }
                handlePlace(it->second, message);
                break;
            }
            case Net::MessageType::ChopRequest: {
                Net::ChopRequestMessage message;
                auto it = players.find(id);
                if (it == players.end()) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                if (refuseWorldChange(it->second, message.requestId)) {
                    break;
                }
                handleChop(it->second, message);
                break;
            }
            case Net::MessageType::Swing: {
                Net::SwingMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot || !Net::decode(data, size, message)) {
                    break;
                }
                // Passed on to the players near, at most a few a second per player (a swing is only for show).
                const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
                const Tomulo::GameObject* swinger = scene.findById(it->second.id);
                if (now - it->second.lastSwing < 0.1 || swinger == nullptr) {
                    break;
                }
                it->second.lastSwing = now;
                message.id = it->second.id;
                sendNear(swinger->transform.position, Net::encode(message));
                break;
            }
            case Net::MessageType::ChatRequest: {
                Net::ChatMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot || !Net::decode(data, size, message, Net::MessageType::ChatRequest)) {
                    break;
                }
                handleChat(it->second, message.text);
                break;
            }
            case Net::MessageType::Held: {
                Net::HeldMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot || !Net::decode(data, size, message)) {
                    break;
                }
                // Only a number to draw a tool for: whatever the client says, the others just see a different tool. It goes
                // out in the snapshots.
                it->second.held = message.kind;
                break;
            }
            case Net::MessageType::AttackRequest: {
                Net::AttackRequestMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot || !Net::decode(data, size, message)) {
                    break;
                }
                handleAttack(it->second, message);
                break;
            }
            case Net::MessageType::Equip: {
                Net::EquipMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot || !Net::decode(data, size, message)) {
                    break;
                }
                handleEquip(it->second, message);
                break;
            }
            case Net::MessageType::ShootRequest: {
                Net::ShootRequestMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot || !Net::decode(data, size, message)) {
                    break;
                }
                handleShoot(it->second, message);
                break;
            }
            case Net::MessageType::ShipPlace: {
                Net::ShipPlaceMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot || !Net::decode(data, size, message)) {
                    break;
                }
                handleShipPlace(it->second, message);
                break;
            }
            case Net::MessageType::CannonRequest: {
                Net::CannonRequestMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot || !Net::decode(data, size, message)) {
                    break;
                }
                handleCannon(it->second, message);
                break;
            }
            case Net::MessageType::CastRequest: {
                Net::CastRequestMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot || !Net::decode(data, size, message)) {
                    break;
                }
                handleCast(it->second, message);
                break;
            }
            case Net::MessageType::SkillRequest: {
                Net::SkillRequestMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot || !Net::decode(data, size, message)) {
                    break;
                }
                handleSkill(it->second, message);
                break;
            }
            case Net::MessageType::LootRequest: {
                Net::LootRequestMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot || !Net::decode(data, size, message)) {
                    break;
                }
                handleLoot(it->second, message);
                break;
            }
            case Net::MessageType::CraftRequest: {
                Net::CraftRequestMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot || !Net::decode(data, size, message)) {
                    break;
                }
                handleCraft(it->second, message);
                break;
            }
            case Net::MessageType::Door: {
                Net::DoorMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                if (refuseWorldChange(it->second, 0)) {
                    break;
                }
                handleDoor(it->second, message);
                break;
            }
            case Net::MessageType::Sign: {
                Net::SignMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                if (refuseWorldChange(it->second, 0)) {
                    break;
                }
                handleSign(it->second, message);
                break;
            }
            case Net::MessageType::SculptRequest: {
                Net::SculptRequestMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                if (refuseWorldChange(it->second, 0)) {
                    break;
                }
                handleSculpt(it->second, message);
                break;
            }
            case Net::MessageType::MarketRequest: {
                Net::MarketRequestMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                if (refuseWorldChange(it->second, 0)) {
                    break;
                }
                handleMarket(it->second, message);
                break;
            }
            case Net::MessageType::NoticeRequest: {
                Net::NoticeRequestMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                if (refuseWorldChange(it->second, 0)) {
                    break;
                }
                handleNotice(it->second, message);
                break;
            }
            case Net::MessageType::QuestRequest: {
                Net::QuestRequestMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot || !Net::decode(data, size, message)) {
                    break;
                }
                handleQuest(it->second, message);
                break;
            }
            case Net::MessageType::NpcRequest: {
                Net::NpcRequestMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot || !Net::decode(data, size, message)) {
                    break;
                }
                handleNpc(it->second, message);
                break;
            }
            case Net::MessageType::Fish: {
                Net::FishMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                handleFish(it->second, message);
                break;
            }
            case Net::MessageType::Destroy: {
                Net::DestroyMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                handleDestroy(it->second, message);
                break;
            }
            case Net::MessageType::Drop: {
                Net::DropMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                handleDrop(it->second, message);
                break;
            }
            case Net::MessageType::PickUp: {
                Net::PickUpMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot || !Net::decode(data, size, message)) {
                    break;
                }
                handlePickUp(it->second, message);
                break;
            }
            case Net::MessageType::Ignite: {
                Net::IgniteMessage message;
                auto it = players.find(id);
                if (it != players.end() && !it->second.bot && Net::decode(data, size, message)) {
                    handleIgnite(it->second, message);
                }
                break;
            }
            case Net::MessageType::Douse: {
                Net::DouseMessage message;
                auto it = players.find(id);
                if (it != players.end() && !it->second.bot && Net::decode(data, size, message)) {
                    handleDouse(it->second, message);
                }
                break;
            }
            case Net::MessageType::Cook: {
                Net::CookMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                handleCook(it->second, message);
                break;
            }
            case Net::MessageType::Eat: {
                Net::EatMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                handleEat(it->second, message);
                break;
            }
            case Net::MessageType::FarmPlant: {
                Net::FarmPlantMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                handleFarmPlant(it->second, message);
                break;
            }
            case Net::MessageType::HerbPick: {
                Net::HerbPickMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                handleHerbPick(it->second, message);
                break;
            }
            case Net::MessageType::CutGem: {
                Net::CutGemMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                handleCutGem(it->second, message);
                break;
            }
            case Net::MessageType::PetTag: {
                Net::PetTagMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                if (!Net::decode(data, size, message, Net::MessageType::PetTag)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                handlePetTag(it->second, message);
                break;
            }
            case Net::MessageType::StatueName: {
                Net::StatueNameMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                handleStatueName(it->second, message);
                break;
            }
            case Net::MessageType::MapRequest: {
                Net::MapRequestMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot || !Net::decode(data, size, message)) {
                    break;
                }
                mapService().request(id, it->second.name, message, steadySeconds());
                break;
            }
            case Net::MessageType::FarEditsRequest: {
                Net::FarEditsRequestMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot || !Net::decode(data, size, message)) {
                    break;
                }
                askFarEdits(it->second, message);
                break;
            }
            case Net::MessageType::MapPetsRequest: {
                auto it = players.find(id);
                if (it == players.end() || it->second.bot || size != 1) {
                    break;
                }
                handleMapPets(it->second, steadySeconds());
                break;
            }
            case Net::MessageType::BirthDate: {
                Net::BirthDateMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot || !Net::decode(data, size, message)) {
                    break;
                }
                handleBirthDate(it->second, message);
                break;
            }
            case Net::MessageType::Dismantle: {
                Net::DismantleMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                handleDismantle(it->second, message);
                break;
            }
            case Net::MessageType::Clone: {
                Net::CloneMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                handleClone(it->second, message);
                break;
            }
            case Net::MessageType::StatuePack: {
                Net::StatuePackMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                if (refuseWorldChange(it->second, 0)) {
                    break;
                }
                handleStatuePack(it->second, message);
                break;
            }
            case Net::MessageType::SculptConfig: {
                Net::SculptConfigMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                if (refuseWorldChange(it->second, 0)) {
                    break;
                }
                handleSculptConfig(it->second, message);
                break;
            }
            case Net::MessageType::SculptUse: {
                Net::SculptUseMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                if (refuseWorldChange(it->second, 0)) {
                    break;
                }
                handleSculptUse(it->second, message);
                break;
            }
            case Net::MessageType::Seat: {
                Net::SeatMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                // (Into a boat takes it out of the world; getting up is always allowed.)
                if (message.object != 0 && refuseWorldChange(it->second, 0)) {
                    break;
                }
                handleSeat(it->second, message);
                break;
            }
            case Net::MessageType::StorageRequest: {
                Net::StorageRequestMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                if (refuseWorldChange(it->second, 0)) {
                    break;
                }
                handleStorage(it->second, message);
                break;
            }
            case Net::MessageType::TradeRequest: {
                Net::TradeRequestMessage message;
                auto it = players.find(id);
                if (it == players.end() || it->second.bot || !Net::decode(data, size, message)) {
                    break;
                }
                handleTrade(it->second, message);
                break;
            }
            case Net::MessageType::RemoveRequest: {
                Net::RemoveRequestMessage message;
                auto it = players.find(id);
                if (it == players.end()) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                if (refuseWorldChange(it->second, message.requestId)) {
                    break;
                }
                handleRemove(it->second, message);
                break;
            }
            case Net::MessageType::TerrainRequest: {
                Net::TerrainRequestMessage message;
                auto it = players.find(id);
                if (it == players.end()) {
                    break;
                }
                if (!Net::decode(data, size, message)) {
                    reject(it->second, 0, Building::Result::BadRequest);
                    break;
                }
                if (refuseWorldChange(it->second, message.requestId)) {
                    break;
                }
                handleTerrain(it->second, message);
                break;
            }
            default:
                break;
        }
    }
    void Server::handleDisconnect(ENetPeer* peer) {
        if (handleClusterDisconnect(peer)) {
            return;
        }
        uint32_t id = peerPlayer(peer);
        // A login still being checked for it comes to nothing (finishLogins sees the connection gone).
        loggingIn.erase(peer);
        std::cout << "[server] " << peerAddress(peer) << " disconnected" << std::endl;
        if (id != 0) {
            removePlayer(id);
        }
        setPeerPlayer(peer, 0);
    }

    Server::Player& Server::addPlayer(const std::string& name, ENetPeer* peer, bool bot) {
        std::set<int> usedSlots;
        std::set<int> usedColors;
        for (const auto& entry : players) {
            usedSlots.insert(entry.second.spawnSlot);
            usedColors.insert(entry.second.colorIndex);
        }
        int slot = 0;
        while (usedSlots.count(slot)) slot++;
        int color = 0;
        while (color < Tomulo::World::PlayerColors && usedColors.count(color)) color++;
        if (color == Tomulo::World::PlayerColors) color = slot % Tomulo::World::PlayerColors;

        Tomulo::GameObject& object = Tomulo::World::spawnPlayer(scene, name, color, slot, &terrain);
        // A player who has been here before starts where they were (or on the ground there, if it
        // was dug away or built over meanwhile), everyone else at a spawn point.
        glm::dvec3 saved;
        if (!bot && !world.getPlayerPosition(name, saved) && config.randomSpawn) {
            // A first visit: somewhere in the world, on gentle ground without a tree in the way.
            glm::dvec3 start;
            if (randomStart(start)) {
                object.transform.position = start;
                std::cout << "[server] " << name << " starts at (" << start.x << ", " << start.y << ", " << start.z << ")" << std::endl;
            }
        } else if (!bot && world.getPlayerPosition(name, saved)) {
            const double limit = Tomulo::World::PlayerAreaHalfSize;
            saved.x = std::clamp(saved.x, -limit, limit);
            saved.z = std::clamp(saved.z, -limit, limit);
            saved.y = std::max(saved.y, static_cast<double>(terrain.groundHeight(saved.x, saved.z, static_cast<float>(saved.y) + 2.0f)));
            object.transform.position = saved;
            std::cout << "[server] " << name << " continues at (" << saved.x << ", " << saved.y << ", " << saved.z << ")" << std::endl;
        }
        object.snap();
        Player& player = players[object.id];
        player.id = object.id;
        player.name = name;
        player.colorIndex = color;
        player.look = !bot && world.hasLook(name) ? world.getLook(name) : Tomulo::Appearance::defaultLook(color);
        player.spawnSlot = slot;
        player.peer = peer;
        player.bot = bot;
        player.inventory = bot ? Terrain::Inventory() : world.getInventory(name);
        player.experience = bot ? Skills::Experience() : world.getExperience(name);
        player.combatLevel = static_cast<uint8_t>(Skills::combatLevel(player.experience));
        if (!bot) {
            Quests::decode(world.getQuestLog(name), player.quests, player.trackedQuest);
            // The one-time hints (serverhints.cpp): none in the first seconds, while the first steps are said.
            player.hints = world.getHints(name);
            player.hintAt = steadySeconds() - 15.0 + 8.0;
        }
        player.health = player.maxHealth();
        if (auto hurt = leftHealth.find(name); !bot && hurt != leftHealth.end()) {
            player.health = std::clamp(hurt->second, 0.01f, 1.0f) * player.maxHealth();
        }
        // The first time a person joins they get one shovel, one pickaxe, one axe and one crafting table.
        if (!bot && !world.hasGear(name)) {
            player.inventory.giveStarterTools();
            world.setInventory(name, player.inventory);
            world.markGear(name);
        }
        // The first steps (Game/quests.hpp), the first time, for an account with no levels yet.
        if (!bot) {
            startFirstSteps(player);
        }
        std::cout << "[server] " << name << " joined as player " << player.id << " (color " << color << ")" << std::endl;
        for (const auto& other : players) {
            if (other.second.boatWood >= 0 && !other.second.shipPieces.empty()) {
                sendShipPieces(other.second, &player);
            }
        }
        // (The others learn of the new player when it comes into their snapshots: introduce.)
        if (clustered()) {
            Cluster::JoinMessage join;
            join.id = player.id;
            join.name = player.name;
            join.look = player.look;
            join.kills = player.kills;
            clusterBroadcast(Cluster::encode(join));
            Cluster::CombatLevelMessage level;
            level.id = player.id;
            level.level = player.combatLevel;
            clusterBroadcast(Cluster::encode(level));
        }
        return player;
    }
    void Server::removePlayer(uint32_t id) {
        auto it = players.find(id);
        if (it == players.end() || it->second.remote()) {
            return;
        }
        std::cout << "[server] " << it->second.name << " left" << std::endl;
        const bool forgotten = it->second.forgotten;
        // What they said stays a while, for a report on them (not of a deleted account).
        if (!forgotten) {
            keepLeftChat(it->second);
        }
        for (uint32_t area : it->second.knownAreas) {
            unwatchArea(area);
        }
        it->second.knownAreas.clear();
        // A boat being rowed stays where it is, on the water.
        if (Tomulo::GameObject* body = scene.findById(id)) {
            leavePassenger(it->second, *body);
            leaveBoat(it->second, *body);
            dismount(it->second, *body);
        }
        endTrade(id, Net::TradeStateMessage::EventPartnerCancelled, Net::TradeStateMessage::EventNone);
        if (it->second.cookFire != 0) {
            endCooking(it->second, Net::CookMessage::Cancelled);
        }
        if (!forgotten) {
            rememberPosition(it->second, true);
        }
        if (!forgotten && !it->second.bot && it->second.health < it->second.maxHealth()) {
            leftHealth[it->second.name] = it->second.health / it->second.maxHealth();
        } else {
            leftHealth.erase(it->second.name);
        }
        if (maps) {
            maps->forget(id);
        }
        friendLeft(it->second);
        const std::string name = it->second.name;
        players.erase(it);
        // A deleted account: what it did between the deletion and going (its bag, a pet it got off, the squares it walked
        // into) goes too.
        if (forgotten) {
            world.forgetPlayer(name);
            flock.releaseAll(name);
            if (maps) {
                maps->forgetExplored(name);
            }
        }
        // The last player out is written at once (the server may be closed right after); with others still on, the next
        // save takes it (every SaveIntervalSeconds), so a crowd leaving does not write the world once each.
        if (std::none_of(players.begin(), players.end(), [](const auto& entry) { return entry.second.peer != nullptr; })) {
            saveWorld();
        }
        scene.removeObject(id);
        Net::DespawnMessage despawn;
        despawn.id = id;
        broadcast(Net::encode(despawn), Net::ReliableChannel, true);
        for (auto& entry : players) {
            entry.second.knownPlayers.erase(id);
        }
        if (clustered()) {
            Cluster::LeaveMessage leave;
            leave.id = id;
            clusterBroadcast(Cluster::encode(leave));
            // What it carries goes to the others now: it may join one of them next.
            flushJournal(steadySeconds(), true);
        }
    }
    void Server::introduce(Player& viewer, const Player& other) {
        if (viewer.peer == nullptr || !viewer.knownPlayers.insert(other.id).second) {
            return;
        }
        std::vector<std::vector<uint8_t>> messages;
        messages.push_back(Net::encode(spawnMessage(other)));
        if (other.kills > 0) {
            Net::KillsMessage kills;
            kills.id = other.id;
            kills.kills = other.kills;
            messages.push_back(Net::encode(kills));
        }
        if (other.cookFire != 0) {
            messages.push_back(Net::encode(cookMessage(other, Net::CookMessage::Cooking)));
        }
        if (other.combatLevel != 0) {
            Net::CombatLevelMessage level;
            level.id = other.id;
            level.level = other.combatLevel;
            messages.push_back(Net::encode(level));
        }
        sendBatch(viewer.peer, messages, Net::ReliableChannel, true);
    }
    Net::SpawnMessage Server::spawnMessage(const Player& player) {
        Net::SpawnMessage message;
        message.id = player.id;
        message.look = player.look;
        message.name = player.name;
        Tomulo::GameObject* object = scene.findById(player.id);
        if (object != nullptr) {
            message.transform = object->transform;
        }
        return message;
    }

    namespace {
        int64_t colliderKey(int cx, int cz) {
            return (static_cast<int64_t>(cx) << 32) ^ static_cast<uint32_t>(cz);
        }
    }
    const std::vector<Tomulo::World::Box>& Server::currentColliders() {
        // (Up to date with what changed since the tick's start: a handler that placed something and asks at once.)
        updateColliderGrid();
        colliderRevision = world.getRevision();
        return colliderFlat;
    }
    void Server::addColliderObject(const Tomulo::GameObject& object) {
        std::vector<Tomulo::World::Box> boxes;
        if (!Tomulo::World::objectColliders(object, boxes)) {
            return;
        }
        ColliderPlaces& places = colliderCellsOf[object.id];
        for (const Tomulo::World::Box& box : boxes) {
            places.flat.push_back(static_cast<uint32_t>(colliderFlat.size()));
            colliderFlat.push_back(box);
            colliderFlatOwner.push_back(object.id);
            // As far as World::stepBody looks for a box, and the slack.
            const float reach = glm::length(glm::vec2(box.half.x, box.half.z)) + Tomulo::World::PlayerRadius * 1.5f + 3.5f + ColliderSlack;
            const int x0 = static_cast<int>(std::floor((box.center.x - reach) / ColliderCell));
            const int x1 = static_cast<int>(std::floor((box.center.x + reach) / ColliderCell));
            const int z0 = static_cast<int>(std::floor((box.center.z - reach) / ColliderCell));
            const int z1 = static_cast<int>(std::floor((box.center.z + reach) / ColliderCell));
            for (int cz = z0; cz <= z1; cz++) {
                for (int cx = x0; cx <= x1; cx++) {
                    const int64_t key = colliderKey(cx, cz);
                    colliderCells[key].push_back({object.id, box});
                    if (std::find(places.cells.begin(), places.cells.end(), key) == places.cells.end()) {
                        places.cells.push_back(key);
                    }
                }
            }
        }
    }
    void Server::removeColliderObject(uint32_t sceneId) {
        auto found = colliderCellsOf.find(sceneId);
        if (found == colliderCellsOf.end()) {
            return;
        }
        for (int64_t key : found->second.cells) {
            auto cell = colliderCells.find(key);
            if (cell == colliderCells.end()) {
                continue;
            }
            std::vector<ColliderEntry>& entries = cell->second;
            entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const ColliderEntry& entry) { return entry.sceneId == sceneId; }), entries.end());
            if (entries.empty()) {
                colliderCells.erase(cell);
            }
        }
        // Its boxes out of the flat list, the highest place first: the last box moves into each hole, and the place of the
        // object it belongs to is set right. (The last is never this object's own: its higher places went before.)
        std::vector<uint32_t> places = std::move(found->second.flat);
        colliderCellsOf.erase(found);
        std::sort(places.begin(), places.end(), std::greater<uint32_t>());
        for (uint32_t place : places) {
            const uint32_t last = static_cast<uint32_t>(colliderFlat.size() - 1);
            if (place != last) {
                colliderFlat[place] = colliderFlat[last];
                colliderFlatOwner[place] = colliderFlatOwner[last];
                auto moved = colliderCellsOf.find(colliderFlatOwner[last]);
                if (moved != colliderCellsOf.end()) {
                    for (uint32_t& theirs : moved->second.flat) {
                        if (theirs == last) {
                            theirs = place;
                            break;
                        }
                    }
                }
            }
            colliderFlat.pop_back();
            colliderFlatOwner.pop_back();
        }
    }
    void Server::updateColliderGrid() {
        std::vector<uint32_t> changed;
        bool all = false;
        world.takeChangedBoxes(changed, all);
        if (all || !colliderGridMade) {
            PartTimer timer(*this, PartColliders);
            colliderCells.clear();
            colliderCellsOf.clear();
            colliderFlat.clear();
            colliderFlatOwner.clear();
            for (const Tomulo::GameObject* object : scene.getObjects()) {
                if (object != nullptr) {
                    addColliderObject(*object);
                }
            }
            colliderGridMade = true;
            return;
        }
        std::sort(changed.begin(), changed.end());
        changed.erase(std::unique(changed.begin(), changed.end()), changed.end());
        for (uint32_t sceneId : changed) {
            removeColliderObject(sceneId);
            if (const Tomulo::GameObject* object = scene.findById(sceneId)) {
                addColliderObject(*object);
            }
        }
    }
    void Server::nearColliders(const glm::dvec3& at, std::vector<Tomulo::World::Box>& out) const {
        out.clear();
        auto cell = colliderCells.find(colliderKey(static_cast<int>(std::floor(at.x / ColliderCell)), static_cast<int>(std::floor(at.z / ColliderCell))));
        if (cell == colliderCells.end()) {
            return;
        }
        out.reserve(cell->second.size());
        for (const ColliderEntry& entry : cell->second) {
            out.push_back(entry.box);
        }
    }
    MapService& Server::mapService() {
        if (!maps) {
            const bool kept = config.worldPath != "none";
            maps = std::make_unique<MapService>(terrain.getSeed(), config.mapFog, kept ? config.worldPath + ".explored" : std::string(),
                                                kept ? config.worldPath + ".mapcache" : std::string());
            std::string error;
            if (!maps->load(error)) {
                std::cout << "[server] the map's explored squares: " << error << std::endl;
            }
        }
        return *maps;
    }
    void Server::step(float deltaTime) {
        // Sculptures shared through Continuum that finished storing: their players are told (servercontinuum.cpp).
        stepContinuum();
        // The shared place, when one is set: visitors in, this server's players out (servershared.cpp).
        stepSharedPlace(deltaTime);
        // The world map: tiles drawn go out to who asked; with fog of war, where everyone stands is explored (each second).
        {
            MapService& map = mapService();
            map.poll(terrain, steadySeconds(), [this](uint32_t id, const std::vector<uint8_t>& bytes) {
                auto it = players.find(id);
                if (it != players.end() && it->second.peer != nullptr) {
                    send(it->second.peer, bytes, Net::ReliableChannel, true);
                }
            });
            if (map.fog() && simulation.getTick() % 20 == 0) {
                for (const auto& entry : players) {
                    if (entry.second.bot || entry.second.remote()) continue;
                    if (const Tomulo::GameObject* body = scene.findById(entry.first)) {
                        map.explore(entry.second.name, body->transform.position.x, body->transform.position.z);
                    }
                }
            }
        }
        // The tiles the preparing threads made go in; every few ticks the ones around each player are asked for, far
        // enough ahead that a walking (or galloping) player finds them made.
        std::optional<PartTimer> tilesTimer(std::in_place, *this, PartTiles);
        terrain.takePreparedTiles();
        if (simulation.getTick() % 10 == 5) {
            terrain.trimTiles();
        }
        // Round a player (not a bot: no animals come to those) as far as its animals are awake and new ones come
        // (AnimalTilesRadius), so moving them and finding them spots does not make tiles on the tick, and the cache keeps
        // them all (with many players far apart it was too small, and they were made again and again).
        if (simulation.getTick() % 4 == 0) {
            size_t wanted = 0;
            for (const auto& entry : players) {
                wanted += entry.second.bot ? 12 : AnimalTiles;
            }
            terrain.setTileCache(std::max<size_t>(4096, wanted));
            if (simulation.getTick() % 20 == 0) {
                prepareStarts();
            }
            // (Each player's only when it came into another tile or a while has passed: a thousand players each asking for
            // the 130 tiles round them every few ticks was tens of thousands of lookups a tick.)
            const double clock = steadySeconds();
            for (auto& entry : players) {
                if (const Tomulo::GameObject* body = entry.second.remote() ? nullptr : scene.findById(entry.first)) {
                    const glm::dvec3& at = body->transform.position;
                    const int64_t tile = Chickens::squareKey(static_cast<int64_t>(std::floor(at.x / 16.0)), static_cast<int64_t>(std::floor(at.z / 16.0)));
                    if (tile == entry.second.preparedTile && clock - entry.second.preparedAt < PrepareAgainSeconds) {
                        continue;
                    }
                    entry.second.preparedTile = tile;
                    entry.second.preparedAt = clock;
                    // (What it stands on and is about to first, then its animals' ground.)
                    terrain.prepareTiles(at.x, at.z, 24.0f, true);
                    if (!entry.second.bot) {
                        terrain.prepareTiles(at.x, at.z, AnimalTilesRadius);
                    }
                }
            }
        }
        tilesTimer.reset();
        // Sculptures woken by a neighbour passing E on.
        chainClock += deltaTime;
        if (!pendingPasses.empty()) {
            std::vector<PendingPass> due;
            for (auto it = pendingPasses.begin(); it != pendingPasses.end();) {
                if (it->at <= chainClock) {
                    due.push_back(*it);
                    it = pendingPasses.erase(it);
                } else {
                    ++it;
                }
            }
            for (const PendingPass& pass : due) {
                activateSculpture(pass.object, pass.visited);
            }
        }
        // Trees that fell grow with the real time.
        terrain.setTreeClock(unixSeconds());
        double time = simulation.getTick() * simulation.getStepSeconds();
        std::optional<PartTimer> moveTimer(std::in_place, *this, PartMove);
        auto moveLap = std::chrono::steady_clock::now();
        auto lapMove = [&](size_t part) {
            const auto now = std::chrono::steady_clock::now();
            moveSplit[part] += std::chrono::duration<double>(now - moveLap).count();
            moveLap = now;
        };
        // (The boxes in their squares, up to date with the objects: nearColliders reads them.)
        updateColliderGrid();
        // The other players are solid too: where the others are right now (the ones moved earlier this tick included).
        // Only players within a few metres can ever collide (World::PlayerRadius is 0.3 m), so they are bucketed
        // into a coarse grid once per tick: looking up "the others near me" then costs a handful of cell lookups
        // instead of scanning every player on the server (which would make each tick cost O(players^2)).
        constexpr float GridCellSize = 4.0f;
        auto cellKey = [](int cx, int cz) {
            return (static_cast<int64_t>(cx) << 32) ^ static_cast<uint32_t>(cz);
        };
        auto cellOf = [&](const glm::dvec3& position) {
            return std::make_pair(static_cast<int>(std::floor(position.x / GridCellSize)), static_cast<int>(std::floor(position.z / GridCellSize)));
        };
        // (Emptied, not made anew; the empty cells go now and then.)
        const bool sweepMoveGrids = simulation.getTick() % 200 == 0;
        auto emptyCells = [&](auto& grid) {
            for (auto it = grid.begin(); it != grid.end();) {
                if (sweepMoveGrids && it->second.empty()) {
                    it = grid.erase(it);
                } else {
                    it->second.clear();
                    ++it;
                }
            }
        };
        auto& playerGrid = movePlayerGrid;
        emptyCells(playerGrid);
        for (const auto& other : players) {
            if (const Tomulo::GameObject* body = scene.findById(other.first)) {
                const auto [cx, cz] = cellOf(body->transform.position);
                playerGrid[cellKey(cx, cz)].emplace_back(other.first, body->transform.position);
            }
        }
        // (Into a buffer of the calling thread's, kept between calls: the walkers run on several threads at once, and a
        // vector made and freed for each of a thousand players a tick was heap work for nothing.)
        auto othersOf = [&](uint32_t id, const glm::dvec3& position) -> const std::vector<glm::dvec3>& {
            thread_local std::vector<glm::dvec3> others;
            others.clear();
            const auto [cx, cz] = cellOf(position);
            for (int dz = -1; dz <= 1; dz++) {
                for (int dx = -1; dx <= 1; dx++) {
                    auto it = playerGrid.find(cellKey(cx + dx, cz + dz));
                    if (it == playerGrid.end()) {
                        continue;
                    }
                    for (const auto& [otherId, otherPosition] : it->second) {
                        if (otherId != id) {
                            others.push_back(otherPosition);
                        }
                    }
                }
            }
            return others;
        };
        // The living animals are solid to the players (not a bird in the air).
        std::vector<Tomulo::World::Body> animals;
        for (const Tomulo::Chickens::Chicken& animal : flock.all()) {
            if (!animal.dead && !Tomulo::Chickens::flying(animal)) {
                animals.push_back({animal.position, Tomulo::Chickens::bodyRadius(animal.species), Tomulo::Chickens::bodyHeight(animal.species)});
            }
        }
        // And by squares of AnimalCell, so each walker is given only those near it (every player going through every
        // animal, two or three times a step, grew with both). One so big it could reach past the squares round a player
        // (BigAnimal) is given to all.
        constexpr float AnimalCell = 8.0f;
        constexpr float BigAnimal = 5.0f;
        auto animalCellOf = [&](const glm::dvec3& position) {
            return std::make_pair(static_cast<int>(std::floor(position.x / AnimalCell)), static_cast<int>(std::floor(position.z / AnimalCell)));
        };
        auto& animalGrid = moveAnimalGrid;
        emptyCells(animalGrid);
        std::vector<uint32_t> bigAnimals;
        for (uint32_t i = 0; i < animals.size(); i++) {
            if (animals[i].radius > BigAnimal) {
                bigAnimals.push_back(i);
            } else {
                const auto [cx, cz] = animalCellOf(animals[i].feet);
                animalGrid[cellKey(cx, cz)].push_back(i);
            }
        }
        auto animalsNear = [&](const glm::dvec3& at, std::vector<Tomulo::World::Body>& out) {
            out.clear();
            const auto [cx, cz] = animalCellOf(at);
            for (int dz = -1; dz <= 1; dz++) {
                for (int dx = -1; dx <= 1; dx++) {
                    auto it = animalGrid.find(cellKey(cx + dx, cz + dz));
                    if (it == animalGrid.end()) {
                        continue;
                    }
                    for (uint32_t i : it->second) {
                        out.push_back(animals[i]);
                    }
                }
            }
            for (uint32_t i : bigAnimals) {
                out.push_back(animals[i]);
            }
        };
        // Material put onto the player (buried in the ground): hurt once, by how far it has to be pushed out.
        auto checkBuried = [&](Player& player, const Tomulo::GameObject& object) {
            // (Seated, the body is from the hips up: its origin is where its feet would be standing, HipHeight under the hips,
            // and on a low seat, a bench or a statue shaped as a chair, that is in the ground beside it. Checked as standing,
            // sitting down hurt as if buried.)
            const float shift = player.seat != 0
                                    ? Tomulo::World::buriedDistance(terrain, object.transform.position + glm::dvec3(0.0, Building::HipHeight, 0.0),
                                                                    Tomulo::World::PlayerHeight - Building::HipHeight)
                                    : Tomulo::World::buriedDistance(terrain, object.transform.position);
            if (shift > 0.15f && !player.buried) {
                player.crushDamage = std::min(0.8f, 0.1f + 0.25f * shift);
            }
            player.buried = shift > 0.15f;
        };
        // One step on foot (World::applyInput, on the movers' threads: it changes only this player). The server need not
        // step it itself when
        // - the player stands still (no movement keys, no push, not falling), the last step left it where it was and
        //   nothing near it changed since (the terrain and objects of its areas, the lakes): it stays where it is;
        // - the client's prediction says where it ended (Net::MoveClaim) and that checks out (World::plausibleStep: on
        //   the ground before and after, as far as the keys go, the body fits there): it is taken, and one in
        //   ClaimCheckEvery is stepped anyway and compared (a player whose claims were wrong ClaimStrikes times in a
        //   minute has them stepped for ClaimDistrustSeconds).
        // With another player or an animal close enough to bump into, the client's prediction pushes the body out of them
        // where it draws them (a snapshot or two late), not where they are: stepping it here would put it elsewhere and pull
        // the player back. Its claim is taken there too, a little farther (CrowdShove) and not deep inside a body where it
        // really is (CrowdOverlap), and not compared. Prediction and server run the same code, so a step taken from the
        // client is where the server would have put it.
        auto crowded = [&](const glm::dvec3& at, const std::vector<glm::dvec3>& others, const std::vector<Tomulo::World::Body>& nearAnimals) {
            for (const glm::dvec3& other : others) {
                if (glm::length(glm::dvec2(other.x - at.x, other.z - at.z)) < 1.2 && std::fabs(other.y - at.y) < 2.5) {
                    return true;
                }
            }
            for (const Tomulo::World::Body& animal : nearAnimals) {
                if (glm::length(glm::dvec2(animal.feet.x - at.x, animal.feet.z - at.z)) < animal.radius + Tomulo::World::PlayerRadius + 0.6f
                    && std::fabs(animal.feet.y - at.y) < animal.height + 2.0f) {
                    return true;
                }
            }
            return false;
        };
        // Not deeper than CrowdOverlap inside another player or an animal, as World::separate sees the bodies.
        auto clearOfBodies = [&](const glm::dvec3& at, bool crouched, const std::vector<glm::dvec3>& others, const std::vector<Tomulo::World::Body>& nearAnimals) {
            const float height = crouched ? Tomulo::World::CrouchHeight : Tomulo::World::PlayerHeight;
            for (const glm::dvec3& other : others) {
                if (std::fabs(other.y - at.y) < Tomulo::World::PlayerHeight
                    && glm::length(glm::dvec2(other.x - at.x, other.z - at.z)) < 2.0f * Tomulo::World::PlayerRadius - CrowdOverlap) {
                    return false;
                }
            }
            for (const Tomulo::World::Body& animal : nearAnimals) {
                if (at.y < animal.feet.y + animal.height && animal.feet.y < at.y + height
                    && glm::length(glm::dvec2(animal.feet.x - at.x, animal.feet.z - at.z)) < Tomulo::World::PlayerRadius + animal.radius - CrowdOverlap) {
                    return false;
                }
            }
            return true;
        };
        auto restKeyAt = [&](const glm::dvec3& at) {
            const float level = terrain.lakeLevel();
            uint32_t levelBits = 0;
            std::memcpy(&levelBits, &level, sizeof(levelBits));
            uint64_t key = (static_cast<uint64_t>(terrain.lakesStamp()) << 32) ^ levelBits;
            for (int az = Terrain::areaAlongZ(at.z - 2.0f); az <= Terrain::areaAlongZ(at.z + 2.0f); az++) {
                for (int ax = Terrain::areaAlongX(at.x - 2.0f); ax <= Terrain::areaAlongX(at.x + 2.0f); ax++) {
                    key = key * 1000003u + terrain.areaStamp(ax, az);
                    key = key * 1000003u + world.areaRevision(Terrain::areaKey(ax, az));
                }
            }
            return key;
        };
        auto stepOnFoot = [&](Player& player, Tomulo::GameObject& object, const Player::QueuedInput& queued, const std::vector<glm::dvec3>& others) {
            const Tomulo::PlayerInput& input = queued.input;
            constexpr uint8_t Moves = Tomulo::PlayerInput::Forward | Tomulo::PlayerInput::Back | Tomulo::PlayerInput::Left | Tomulo::PlayerInput::Right
                                      | Tomulo::PlayerInput::Jump | Tomulo::PlayerInput::Crouch;
            const glm::dvec3 before = object.transform.position;
            const bool still = (input.buttons & Moves) == 0 && input.moves == 0 && player.verticalSpeed == 0.0f && player.push == glm::vec3(0.0f);
            thread_local std::vector<Tomulo::World::Body> nearAnimals;
            animalsNear(before, nearAnimals);
            const bool alone = !crowded(before, others, nearAnimals);
            if (still && alone && player.atRest && player.restKey == restKeyAt(before)) {
                object.transform.rotation.y = -input.yaw;
                movesIdle++;
                return;
            }
            thread_local std::vector<Tomulo::World::Box> boxes;
            nearColliders(before, boxes);
            const double now = steadySeconds();
            if (queued.hasClaim && now >= player.distrustUntil && player.verticalSpeed == 0.0f && queued.claim.verticalSpeed == 0.0f) {
                if (Tomulo::World::plausibleStep(before, input, deltaTime, terrain, &boxes, player.push, queued.claim.position, queued.claim.crouched, alone ? 0.0f : CrowdShove)
                    && (alone || clearOfBodies(queued.claim.position, queued.claim.crouched, others, nearAnimals))) {
                    bool wrong = false;
                    if (alone && ++player.claimTurn % ClaimCheckEvery == 0) {
                        // Stepped anyway now and then, and compared.
                        Tomulo::Transform stepped = object.transform;
                        float verticalSpeed = player.verticalSpeed;
                        glm::vec3 push = player.push;
                        bool crouched = player.crouched;
                        Tomulo::World::applyInput(stepped, verticalSpeed, input, deltaTime, &terrain, &boxes, &others, &push, &nearAnimals, &crouched);
                        if (glm::distance(stepped.position, queued.claim.position) > 0.005f || verticalSpeed != 0.0f || crouched != queued.claim.crouched) {
                            wrong = true;
                            object.transform = stepped;
                            player.verticalSpeed = verticalSpeed;
                            player.push = push;
                            player.crouched = crouched;
                            claimsWrong++;
                            player.claimStrikes = now - player.lastClaimStrike > 60.0 ? 1 : player.claimStrikes + 1;
                            player.lastClaimStrike = now;
                            if (player.claimStrikes >= ClaimStrikes) {
                                player.distrustUntil = now + ClaimDistrustSeconds;
                                player.claimStrikes = 0;
                            }
                        }
                    }
                    if (!wrong) {
                        // Taken: where the client says, as stepBody would leave the rest (facing, standing, the push fading).
                        object.transform.position = queued.claim.position;
                        object.transform.rotation.y = -input.yaw;
                        player.claimTakenSequence = queued.sequence;
                        player.claimTakenPosition = queued.claim.position;
                        player.verticalSpeed = 0.0f;
                        player.crouched = queued.claim.crouched;
                        player.push *= std::exp(-Tomulo::World::PushDecay * deltaTime);
                        if (glm::dot(player.push, player.push) < 0.0025f) {
                            player.push = glm::vec3(0.0f);
                        }
                        movesClaimed++;
                    }
                    player.atRest = still && object.transform.position == before && player.verticalSpeed == 0.0f && player.push == glm::vec3(0.0f);
                    player.restKey = player.atRest ? restKeyAt(before) : 0;
                    return;
                }
                claimsRefused++;
            }
            Tomulo::World::applyInput(object, player.verticalSpeed, input, deltaTime, &terrain, &boxes, &others, &player.push, &nearAnimals, &player.crouched);
            movesStepped++;
            player.atRest = still && object.transform.position == before && player.verticalSpeed == 0.0f && player.push == glm::vec3(0.0f);
            player.restKey = player.atRest ? restKeyAt(before) : 0;
        };
        // One input per tick, exactly like the client predicted it. With nothing queued the
        // player waits (its client is behind or packets are late); a backlog is worked off
        // two inputs per tick.
        auto applyInputs = [&](Player& player, Tomulo::GameObject& body) {
            Tomulo::GameObject* object = &body;
            int count = player.inputQueue.size() > CatchUpThreshold ? 2 : 1;
            for (int i = 0; i < count && !player.inputQueue.empty(); i++) {
                Player::QueuedInput& queued = player.inputQueue.front();
                const Tomulo::PlayerInput& input = queued.input;
                const uint8_t fresh = static_cast<uint8_t>(input.buttons & ~player.lastButtons);
                player.quickMove = 0;
                player.yaw = input.yaw;
                player.blocking = (input.buttons & Tomulo::PlayerInput::Block) != 0 && player.inventory.shield != 0 && player.boatWood < 0 && player.passengerOf == 0
                                  && player.seat == 0 && !player.riding;
                player.lastButtons = input.buttons;
                constexpr uint8_t GetUp = Tomulo::PlayerInput::Forward | Tomulo::PlayerInput::Back | Tomulo::PlayerInput::Left
                                          | Tomulo::PlayerInput::Right | Tomulo::PlayerInput::Jump;
                if (player.riding) {
                    // On horseback the movement keys ride the animal (Space jumps it, Shift gallops); E gets off (handleSeat).
                    const std::vector<glm::dvec3>& others = othersOf(player.id, object->transform.position);
                    thread_local std::vector<Tomulo::World::Box> boxes;
                    nearColliders(object->transform.position, boxes);
                    Tomulo::World::ride(object->transform, player.verticalSpeed, input, deltaTime, mountKind(player), &terrain, &boxes, &others, &player.push, &animals,
                                    Tomulo::Chickens::mountFlies(player.mount.species, player.mount.tag.wings));
                } else if (player.passengerOf != 0) {
                    // A passenger is carried (carryPassengers); jump gets off. On a longship Forward pulls an oar, which trains
                    // Seafaring as rowing does.
                    if ((fresh & Tomulo::PlayerInput::Jump) != 0) {
                        leavePassenger(player, *object);
                    } else if (static_cast<Tomulo::World::BoatKind>(player.boatKind) == Tomulo::World::BoatKind::Longship
                               && (input.buttons & Tomulo::PlayerInput::Forward) != 0 && steadySeconds() - player.lastSailXp >= 1.0) {
                        player.lastSailXp = steadySeconds();
                        grantXp(player, Skills::Sailing, Skills::sailingXpPerSecond(player.experience.level(Skills::Sailing)));
                    }
                } else if (player.boatWood >= 0) {
                    // In a boat the movement keys row it; jump gets out. (At a flying ship's wheel Space climbs: E moors it.)
                    const Tomulo::World::BoatKind kind = static_cast<Tomulo::World::BoatKind>(player.boatKind);
                    if ((fresh & Tomulo::PlayerInput::Jump) != 0 && !Tomulo::World::flies(kind)) {
                        leaveBoat(player, *object);
                        updateColliderGrid();
                    } else {
                        const int sailing = player.experience.level(Skills::Sailing);
                        // (A ship's helmsman away at a cannon steers nothing: it holds its course, World::helmInput.)
                        // (The boat goes from its own point; a helmsman away at a cannon is carried along at it: boatOrigin.)
                        const Tomulo::PlayerInput steering = Tomulo::World::helmInput(input, object->transform.rotation.y, Tomulo::World::packHelm(player.helmPlace, player.helmUnderWay));
                        Tomulo::Transform boat = object->transform;
                        boat.position = boatOrigin(player, *object);
                        // (It runs into the other boats about it, rowed and moored.)
                        thread_local std::vector<Tomulo::World::BoatHull> hulls;
                        boatHullsNear(player, boat.position, hulls);
                        Tomulo::World::rowBoat(boat, steering, deltaTime, terrain, Tomulo::World::boatRowSpeed(kind, player.boatWood, sailing, player.boatCrew),
                                               kind, boatWind(), Tomulo::World::boatSailSpeed(kind, player.boatWood, sailing), &hulls);
                        object->transform.rotation = boat.rotation;
                        object->transform.position = boat.position + glm::dvec3(Tomulo::World::boatPlaceOffset(kind, boat.rotation.y, player.helmPlace));
                        // Sailing xp: once a second while actually under way (the oars moving it, not just sitting in it; a flying
                        // ship climbing or coming down too).
                        constexpr uint8_t Rowing = Tomulo::PlayerInput::Forward | Tomulo::PlayerInput::Back | Tomulo::PlayerInput::Left | Tomulo::PlayerInput::Right;
                        constexpr uint8_t Climbing = Tomulo::PlayerInput::Jump | Tomulo::PlayerInput::Crouch;
                        const double now = steadySeconds();
                        if ((input.buttons & (Tomulo::World::flies(kind) ? Rowing | Climbing : Rowing)) != 0 && now - player.lastSailXp >= 1.0) {
                            player.lastSailXp = now;
                            grantXp(player, Skills::Sailing, Skills::sailingXpPerSecond(player.experience.level(Skills::Sailing)));
                        }
                    }
                } else {
                    if (player.seat != 0 && (fresh & GetUp) != 0) {
                        standUp(player, *object);
                    }
                    if (player.seat == 0) {
                        const std::vector<glm::dvec3>& others = othersOf(player.id, object->transform.position);
                        // Swiftness and leaping potions, and a frost spell's chill (the client predicts the same from what it was told).
                        const float chill = player.potionOn(Herblore::Chilled) ? Sorcery::chillFactor(player.potionLevels[Herblore::Chilled]) : 1.0f;
                        Tomulo::World::setWalkBoost(chill * (player.potionOn(Herblore::SwiftnessPotion) ? Herblore::swiftFactor(player.potionLevels[Herblore::SwiftnessPotion]) : 1.0f),
                                                    player.potionOn(Herblore::LeapingPotion) ? Herblore::leapSpeedFactor(player.potionLevels[Herblore::LeapingPotion]) : 1.0f);
                        // A roll, a leap or a slide is the client's to start, once in a while and for so long. (A little sooner than the
                        // client lets itself: inputs do not all arrive evenly.)
                        if (queued.input.moves == 0) {
                            player.quickMoveSteps = 0;
                        } else {
                            if (player.quickMoveSteps == 0) {
                                const double now = steadySeconds();
                                if (now < player.quickMoveReadyAt) {
                                    queued.input.moves = 0;
                                } else {
                                    player.quickMoveReadyAt = now + 0.75 * Tomulo::World::QuickMoveCooldown;
                                }
                            }
                            if (queued.input.moves != 0 && ++player.quickMoveSteps > Tomulo::World::quickMoveSteps(queued.input.moves, deltaTime)) {
                                queued.input.moves = 0;
                            }
                            queued.input.moveStep = static_cast<uint8_t>(std::min(player.quickMoveSteps - 1, 255));
                            player.quickMove = queued.input.moves;
                        }
                        stepOnFoot(player, *object, queued, others);
                        Tomulo::World::setWalkBoost(1.0f, 1.0f);
                    }
                }
                player.lastAppliedSequence = queued.sequence;
                player.inputQueue.pop_front();
            }
        };
        // Players on foot move on several threads at once (movers): walking reads the terrain, the colliders, the
        // animals and where the others were at the start of the tick, and changes only the walker's own body and
        // state, so the order does not matter. Riders, rowers, passengers and the seated change more than that
        // (boats, mounts, the colliders) and go one by one after them, as before.
        std::vector<std::pair<Player*, Tomulo::GameObject*>> walkers;
        std::vector<std::pair<Player*, Tomulo::GameObject*>> oneByOne;
        for (auto& entry : players) {
            Player& player = entry.second;
            Tomulo::GameObject* object = player.remote() ? nullptr : scene.findById(player.id);
            if (object == nullptr) {
                continue;
            }
            if (player.bot) {
                // (A server's own bot walks about on its own, World::demoInput: stepped with the walkers, on the movers. One by
                // one on the tick they were, and --bots was capped at 8.)
                walkers.emplace_back(&player, object);
                continue;
            }
            // On a seat the body stays where it is held, unless the seat is gone or a strike throws the player off.
            if (player.seat != 0) {
                checkBuried(player, *object);
                const Building::PlacedObject* seat = world.find(player.seat);
                if (seat == nullptr || glm::length(player.push) > 1.0f) {
                    standUp(player, *object);
                    updateColliderGrid();
                }
                oneByOne.emplace_back(&player, object);
            } else if (player.riding || player.passengerOf != 0 || player.boatWood >= 0) {
                checkBuried(player, *object);
                oneByOne.emplace_back(&player, object);
            } else {
                walkers.emplace_back(&player, object);
            }
        }
        std::vector<double> walkTimes(walkers.size());
        auto walk = [&](size_t i) {
            const auto from = std::chrono::steady_clock::now();
            Player& player = *walkers[i].first;
            Tomulo::GameObject& object = *walkers[i].second;
            if (player.bot) {
                const std::vector<glm::dvec3>& nearby = othersOf(player.id, object.transform.position);
                thread_local std::vector<Tomulo::World::Box> boxes;
                nearColliders(object.transform.position, boxes);
                thread_local std::vector<Tomulo::World::Body> nearAnimals;
                animalsNear(object.transform.position, nearAnimals);
                Tomulo::World::applyInput(object, player.verticalSpeed, Tomulo::World::demoInput(time, player.id), deltaTime, &terrain, &boxes, &nearby, &player.push, &nearAnimals,
                                          &player.crouched);
            } else {
                checkBuried(player, object);
                applyInputs(player, object);
            }
            walkTimes[i] = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
        };
        lapMove(0);
        if (walkers.size() >= 16 && movers->threads() > 0) {
            terrain.beginParallel();
            // (One at a time: a step is some 150 us in a crowd.)
            movers->run(walkers.size(), walk, 1);
            terrain.endParallel();
        } else {
            for (size_t i = 0; i < walkers.size(); i++) {
                walk(i);
            }
        }
        lapMove(1);
        for (double seconds : walkTimes) {
            walkSeconds += seconds;
        }
        for (const auto& entry : oneByOne) {
            applyInputs(*entry.first, *entry.second);
        }
        lapMove(2);
        moveTimer.reset();
        std::optional<PartTimer> playersTimer(std::in_place, *this, PartPlayers);
        // The water and the lava around every player, on the movers' threads (the ground does not change until the
        // vitals below are done); then each player's vitals in turn, as before.
        std::vector<std::pair<Player*, Tomulo::GameObject*>> living;
        for (auto& entry : players) {
            Player& player = entry.second;
            if (Tomulo::GameObject* object = player.bot || player.remote() ? nullptr : scene.findById(player.id)) {
                living.emplace_back(&player, object);
            }
        }
        std::vector<VitalsProbe> probes(living.size());
        auto probe = [&](size_t i) {
            probes[i] = probeVitals(*living[i].first, *living[i].second);
        };
        if (living.size() >= 16 && movers->threads() > 0) {
            terrain.beginParallel();
            movers->run(living.size(), probe);
            terrain.endParallel();
        } else {
            for (size_t i = 0; i < living.size(); i++) {
                probe(i);
            }
        }
        for (size_t i = 0; i < living.size(); i++) {
            Player& player = *living[i].first;
            Tomulo::GameObject* object = living[i].second;
            // A hard blow (a cow's ram, a heavy strike) throws a rider off (to another place: what is around it is looked
            // at again).
            if (player.riding && glm::length(player.push) > 9.0f) {
                dismount(player, *object);
                probes[i] = probeVitals(player, *object);
            }
            updateVitals(player, *object, deltaTime, probes[i]);
            noteHintProbe(player, *object, probes[i]);
            updateCooking(player, *object);
            // Refill build and dig tokens.
            player.buildTokens = std::min(BuildBurst, player.buildTokens + BuildRate * deltaTime);
            player.digTokens = std::min(DigBurst, player.digTokens + DigRate * deltaTime);
        }
        // Passengers ride along with the boats their rowers moved this tick.
        carryPassengers();
        stepArrows(deltaTime);
        stepCannonBalls(deltaTime);
        mendHulls(deltaTime);
        stepBurns();
        // The one-time hints, once a second.
        if (simulation.getTick() % 20 == 3) {
            updateHints();
        }
        playersTimer.reset();
        // Loose soil and clay settle and slide down slopes steeper than their angle of repose (in a cluster, on its first
        // server: it sends the others what slid).
        Terrain::Edit slump;
        if (!worldClock()) {
            terrain.forgetMarkedColumns();
        } else {
            PartTimer timer(*this, PartGround);
            if (terrain.slump(SlumpBudget, slump)) {
                lastSlumpAt = slump.center;
                broadcastTerrainEdit(slump, 0, 0);
                fellTrees(slump);
                fireFromLava(slump);
                reclaimLooseTorches();
                terrainDirty = true;
                slumpEdits++;
            }
        }
        {
            std::optional<PartTimer> animalTimer(std::in_place, *this, PartAnimals);
            // (The animals' part split for the stats: the players handed to them, their obstacles and lights, the flock's
            // own update, the raids and the pets.)
            auto lapFrom = std::chrono::steady_clock::now();
            auto lap = [&](size_t slot) {
                const auto now = std::chrono::steady_clock::now();
                animalSplit[slot] += std::chrono::duration<double>(now - lapFrom).count();
                lapFrom = now;
            };
            std::vector<Tomulo::Chickens::Target> targets;
            for (const auto& entry : players) {
                if (!entry.second.bot) {
                    if (const Tomulo::GameObject* body = scene.findById(entry.first)) {
                        const glm::dvec3& at = body->transform.position;
                        // A sanctuary potion keeps the animals and monsters off, as a safe parcel does (and their blows below).
                        Tomulo::Chickens::Target target{entry.first, at, entry.second.yaw, true, parcelMap.safe(at.x, at.z) || entry.second.potionOn(Herblore::SanctuaryPotion)};
                        target.remote = entry.second.remote();
                        target.combatLevel = entry.second.combatLevel;
                        target.afloat = entry.second.boatWood >= 0 || entry.second.passengerOf != 0;
                        // (The boss's quake passes under a player in the air. One of another server's is taken to be on the
                        // ground: its server knows, and the ground there need not be made here. The others are looked at
                        // below, on the movers' threads.)
                        target.grounded = entry.second.remote() || (entry.second.remoteState.flags & Net::EntityState::Seated) != 0;
                        targets.push_back(target);
                    }
                }
            }
            auto ground = [&](size_t i) {
                Tomulo::Chickens::Target& target = targets[i];
                if (target.remote) {
                    return;
                }
                // The terrain under the feet: whether they stand on it, and whether they are up in the air over it (on
                // anything: built, placed or ridden), measured from the water where there is water on it (a boat, a swimmer).
                const glm::dvec3& at = target.position;
                const float below = terrain.groundHeight(at.x, at.z, at.y + 0.2f);
                if (!target.grounded) {
                    target.grounded = std::fabs(at.y - below) < 0.3f;
                }
                if (below > Tomulo::Terrain::NoGroundBelow && at.y - below > Tomulo::Chickens::AloftHeight) {
                    const float floor = std::max(below, terrain.waterTopAt(at.x, below + 0.05f, at.z));
                    target.aloft = at.y - floor > Tomulo::Chickens::AloftHeight;
                }
                // Up out of the water on something (a moored ship's deck, a pier): out of a shark's reach, as one in a boat is; and
                // so is one down in a ship's hold.
                if (below > Tomulo::Terrain::NoGroundBelow) {
                    const float water = terrain.waterTopAt(at.x, below + 0.05f, at.z);
                    if (water > below + 0.3f && at.y - water > 0.6f) {
                        target.afloat = true;
                    } else if (water > at.y - 0.5f) {
                        thread_local std::vector<Tomulo::World::Box> boxes;
                        nearColliders(at, boxes);
                        target.afloat = target.afloat || Tomulo::World::inHold(&boxes, at);
                    }
                }
            };
            if (targets.size() >= 32 && movers->threads() > 0) {
                terrain.beginParallel();
                movers->run(targets.size(), ground);
                terrain.endParallel();
            } else {
                for (size_t i = 0; i < targets.size(); i++) {
                    ground(i);
                }
            }
            std::vector<Tomulo::Chickens::Ram> rams;
            // The animals of the hotspots come by the time of day (as the clients' sky shows it). Those of the other servers
            // of a cluster count too: a place where their players and these meet gets no more.
            lap(0);
            flock.setNight(Fishing::nightAt(unixSeconds()));
            flock.setTime(static_cast<int64_t>(unixSeconds()));
            std::vector<Tomulo::Chickens::Chicken> others;
            for (const ClusterLink& link : links) {
                others.insert(others.end(), link.animalBodies.begin(), link.animalBodies.end());
            }
            // What the animals go around and the lights hunters keep away from, made again at most once a second (the
            // objects change several times a second with many players about, a loot chest each time, and going through
            // every box and the whole scene each time was a good part of the tick).
            if (simulation.getTick() % 20 == 0) {
                const std::vector<Tomulo::World::Box>& obstacles = currentColliders();
                flock.setObstacles(obstacles, colliderRevision);
                lap(1);
                flock.setLights(scene, world.getRevision());
                lap(2);
            }
            flock.setFlames(&flames);
            flock.hurry = simulation.behind();
            flock.update(deltaTime, targets, rams, others.empty() ? nullptr : &others);
            lap(3);
            updateRaids();
            lap(4);
            updatePets(deltaTime);
            lap(5);
            animalTimer.reset();
            if (worldClock()) {
                {
                    PartTimer timer(*this, PartLoot);
                    updateLootChests(deltaTime);
                    updateDrops();
                }
                PartTimer timer(*this, PartTowns);
                updateTowns(deltaTime);
                updateQuests(static_cast<float>(deltaTime));
            }
            // What the edits changed, found again a little at a time (the save then finds it kept, not all at once).
            if (!simulation.behind()) {
                PartTimer timer(*this, PartGround);
                terrain.warmModified(TerrainWarmMs);
            }
            // A cow that reached the one who hit it rams it, the boss strikes: hurt, and thrown away from the animal.
            for (const Tomulo::Chickens::Ram& ram : rams) {
                auto victim = players.find(ram.player);
                const Tomulo::Chickens::Chicken* animal = flock.find(ram.animal);
                Tomulo::GameObject* body = victim != players.end() ? scene.findById(ram.player) : nullptr;
                if (animal == nullptr || body == nullptr || victim->second.potionOn(Herblore::SanctuaryPotion)) {
                    continue;
                }
                const bool boss = Net::isBoss(animal->species);
                const std::string by = boss ? Tomulo::Chickens::speciesName(animal->species) : std::string("a ") + Tomulo::Chickens::speciesName(animal->species);
                const int attack = Skills::effectiveLevel(Net::combatLevel(animal->species), 1);
                // Harder the higher the animal's level (Skills::monsterDamageFactor).
                const float damage = ram.damage * Skills::monsterDamageFactor(Net::combatLevel(animal->species));
                if (victim->second.remote()) {
                    // A player of another server: that server takes the blow.
                    sendHit(victim->second, nullptr, by, ram.from, damage, ram.throwSpeed, ram.lift, Cluster::HitMessage::Animal, attack);
                    continue;
                }
                takeRam(victim->second, *body, damage, ram.from, ram.throwSpeed, ram.lift, by, attack);
            }
            // The boss's news, to everyone near it.
            for (const Tomulo::Chickens::Shout& shout : flock.takeShouts()) {
                Net::ChatMessage chat;
                const bool owl = shout.species == Net::Species::MajesticOwl;
                chat.name = owl ? "Majestic Owl" : "Krikkenkakkelkookel";
                if (shout.kind == Tomulo::Chickens::Shout::Kind::Wake) {
                    chat.text = owl ? "wakes on its roost, spreads its golden wings and hoots!" : "wakes, rears up and roars!";
                } else if (shout.kind == Tomulo::Chickens::Shout::Kind::Enrage) {
                    chat.text = owl ? "is enraged! Its feathers bristle and it takes to the sky." : "is enraged! Its wings beat and its eyes burn.";
                } else if (shout.kind == Tomulo::Chickens::Shout::Kind::Call) {
                    chat.text = "screeches to the sky, and griffins answer!";
                } else {
                    auto killer = players.find(shout.player);
                    chat.text = "has been slain" + (killer != players.end() ? " by " + killer->second.name : std::string()) + "! Press [F] by it for a share of its hoard.";
                    std::cout << "[server] " << chat.name << " was slain" << (killer != players.end() ? " by " + killer->second.name : std::string()) << std::endl;
                }
                showNear(shout.position, Net::ChickenRange, Net::encode(chat, Net::MessageType::Chat));
            }
        }
        // Fire: the first server decides what burns (the others are told, and keep their copy going).
        {
            PartTimer timer(*this, PartGround);
            updateFire(static_cast<float>(deltaTime));
        }
        // (Every server lets lightning fall round its own players.)
        {
            PartTimer timer(*this, PartGround);
            updateLightning(static_cast<float>(deltaTime));
        }
        // The world's event (every server: its own people, its own players).
        updateSeason();
        // The weather and the running water: the first server's (in a cluster it sends them to the others).
        if (!worldClock()) {
            return;
        }
        PartTimer groundTimer(*this, PartGround);
        updateWeather(deltaTime);
        // Picked herb plants grow back (Game/herbplants.hpp).
        herbRegrowCheck += deltaTime;
        if (herbRegrowCheck >= 5.0) {
            herbRegrowCheck = 0.0;
            regrowHerbs();
        }
        // Planted seeds get their water and grow (Game/farming.hpp).
        farmCheck += deltaTime;
        if (farmCheck >= 1.0) {
            farmCheck = 0.0;
            updateFarm();
        }
        // Poured water runs downhill, one cell per step.
        flowClock += deltaTime;
        if (flowClock >= Terrain::FlowInterval) {
            flowClock = 0.0f;
            Terrain::Edit flow;
            // (Only where someone has the area; in a cluster the other servers' players see this server's water too, so
            // it all runs.)
            const std::function<bool(uint32_t)> watched = [this](uint32_t area) { return areaWatchers.count(area) != 0; };
            const bool moved = terrain.flow(Terrain::FlowBudget, flow, clustered() ? nullptr : &watched);
            if (moved) {
                // (Two steps in one message: a column that moved twice goes once, and the messages are fewer.)
                pendingFlow.kind = flow.kind;
                pendingFlow.material = flow.material;
                pendingFlow.changes.insert(pendingFlow.changes.end(), flow.changes.begin(), flow.changes.end());
                pendingFlow.water.insert(pendingFlow.water.end(), flow.water.begin(), flow.water.end());
                pendingFlowSteps++;
                reclaimLooseTorches();
                terrainDirty = true;
            }
            if (pendingFlowSteps >= FlowSendEvery || (!moved && pendingFlowSteps > 0)) {
                broadcastTerrainEdit(pendingFlow, 0, 0, true);
                pendingFlow.clear();
                pendingFlowSteps = 0;
            }
        }
        // Lakes that lose water go down (Field::updateLakes: finding a lake's extent takes a few ms a tick). The players
        // hear of it at most once a second, at once when a lake's extent changed.
        bool reshaped = false;
        if (terrain.updateLakes(2.0, reshaped)) {
            lakesToSend = true;
            lakeRegionsToSend = lakeRegionsToSend || reshaped;
            terrainDirty = true;
        }
        lakeSendClock += deltaTime;
        if (lakesToSend && (lakeRegionsToSend || lakeSendClock >= 1.0f)) {
            sendWeather(nullptr, lakeRegionsToSend);
            lakesToSend = false;
            lakeRegionsToSend = false;
            lakeSendClock = 0.0f;
        }
    }

    void Server::takeRam(Player& victim, Tomulo::GameObject& body, float damage, const glm::dvec3& from, float throwSpeed, float lift, const std::string& by, int attack) {
        // As much of it lands as the animal's level against the victim's Defence lets; a raised shield, armour and a guard
        // take their share of that too.
        const double rammedAt = steadySeconds();
        victim.lastHurt = rammedAt;
        const float blocked = shieldTakes(victim, body, from, false);
        const float armour = Combat::protection(Combat::wornArmour(victim.inventory));
        // (Rolled: Combat::damageRoll.)
        const float rammed = damage * Combat::damageRoll(damageRandom) * Skills::hitShare(attack, victim.effectiveLevel(Skills::Defence)) * (1.0f - blocked) * (1.0f - armour)
                             * (rammedAt < victim.guardUntil ? Combat::GuardShare : 1.0f);
        sendSplat(victim.id, body.transform.position + glm::dvec3(0.0f, Tomulo::World::PlayerHeight * 0.75f, 0.0f), std::clamp(victim.health - victim.hitDamage, 0.0f, rammed),
                  Net::HitSplatMessage::Melee);
        victim.hitDamage += rammed;
        victim.hitBy = by;
        victim.hitByAnimal = true;
        // (A negative throw pulls the player toward the animal: an octopus's grip.)
        if (throwSpeed == 0.0f && lift <= 0.0f) {
            return;
        }
        glm::vec3 away(body.transform.position.x - from.x, 0.0f, body.transform.position.z - from.z);
        away = glm::length(away) > 1e-3f ? glm::normalize(away) : glm::vec3(1.0f, 0.0f, 0.0f);
        glm::vec3 push = victim.push + away * (throwSpeed * (blocked > 0.0f ? Combat::BlockThrow : 1.0f));
        if (glm::length(push) > Tomulo::World::MaxPush) {
            push = glm::normalize(push) * Tomulo::World::MaxPush;
        }
        victim.push = push;
        victim.verticalSpeed = std::max(victim.verticalSpeed, lift * (blocked > 0.0f ? 0.5f : 1.0f));
    }

    void Server::handleTerrain(Player& player, const Net::TerrainRequestMessage& request) {
        Terrain::Tool tool = static_cast<Terrain::Tool>(request.tool);
        // A higher Mining level, and a better pickaxe tier, both work the pickaxe faster (less of the dig budget per
        // swing): the player's best tier is used, same as Field::dig.
        const int pickaxeTier = Terrain::bestPickaxeTier(player.inventory);
        const double digCost = tool == Terrain::Tool::Pickaxe
            ? Skills::reductionFactor(player.experience.level(Skills::Mining)) / Terrain::toolTierSpeed(pickaxeTier) : 1.0;
        if (player.digTokens < digCost) {
            reject(player, request.requestId, Building::Result::RateLimited);
            return;
        }
        player.digTokens -= digCost;
        bool validTool = tool == Terrain::Tool::Shovel || tool == Terrain::Tool::Pickaxe || tool == Terrain::Tool::Bucket || tool == Terrain::Tool::Leveller;
        // The shovel, the pickaxe and the bucket are all items. Putting material down still names a tool, but it
        // does not spend one.
        if (validTool && request.action == Net::TerrainRequestMessage::Dig) {
            const bool missing = (tool == Terrain::Tool::Shovel && player.inventory.tools[Terrain::ToolShovel] < 1)
                || (tool == Terrain::Tool::Pickaxe && pickaxeTier < 0)
                || (tool == Terrain::Tool::Bucket && !Terrain::hasBucket(player.inventory))
                || (tool == Terrain::Tool::Leveller && player.inventory.levellers < 1);
            if (missing) {
                reject(player, request.requestId, Building::Result::NeedTool);
                return;
            }
        }
        float normalLength = glm::length(request.normal);
        if (!validTool || !(normalLength > 0.5f && normalLength < 1.5f)) {
            reject(player, request.requestId, Building::Result::BadRequest);
            return;
        }
        glm::vec3 normal = request.normal / normalLength;
        Tomulo::GameObject* object = scene.findById(player.id);
        if (object == nullptr) {
            return;
        }
        // At the ground's surface: no digging behind rock or through objects from afar. The surface
        // may have moved a little since the client aimed (slumping, its own digs on the way), so
        // the point slides along the normal onto the surface here, up to SnapRange.
        glm::dvec3 point;
        if (!terrain.snapToSurface(request.point, normal, Terrain::SnapRange, point)) {
            reject(player, request.requestId, Building::Result::BadRequest);
            return;
        }
        // Within reach of the player's eyes (a little extra for movement during the round trip).
        glm::dvec3 eye = object->transform.position + glm::dvec3(0.0f, Tomulo::World::PlayerEyeHeight, 0.0f);
        if (glm::distance(eye, point) > Terrain::Reach + 0.75f) {
            reject(player, request.requestId, Building::Result::OutOfReach);
            return;
        }
        // Not in someone else's parcel (an edit that only reaches into one is clipped at its edge by the terrain).
        if (foreignParcel(player, point) != nullptr) {
            reject(player, request.requestId, Building::Result::ParcelProtected);
            return;
        }
        terrain.setEditableParcels(parcelMap.idsOf(player.name));
        struct EditableReset {
            Terrain::Field& field;
            ~EditableReset() { field.setEditableParcels({}); }
        } editableReset{terrain};
        Terrain::Edit edit;
        const char* verb = "dug";
        if (request.action == Net::TerrainRequestMessage::Dig) {
            uint32_t capacityLeft = tool == Terrain::Tool::Bucket
                ? std::max(player.inventory.roomFor(Terrain::Water), player.inventory.roomFor(Terrain::LavaItem)) : player.inventory.roomAny();
            if (capacityLeft == 0) {
                reject(player, request.requestId, Building::Result::InventoryFull);
                return;
            }
            const int miningLevel = player.experience.level(Skills::Mining);
            // The leveller flattens toward the height the client locked when the button went down (Field::level clamps it).
            const bool worked = tool == Terrain::Tool::Leveller ? terrain.level(point, request.level, player.inventory, edit)
                                                                : terrain.dig(tool, point, normal, player.inventory, edit, miningLevel);
            if (!worked) {
                // A pickaxe that could work the ground but is not skilled enough says what it takes.
                const uint8_t aimed = terrain.materialAt(point, normal);
                if (tool == Terrain::Tool::Pickaxe && Terrain::toolWorks(tool, Terrain::bestPickaxeTier(player.inventory), aimed)
                    && miningLevel < Terrain::miningLevelNeeded(aimed) && player.peer != nullptr) {
                    Net::ChatMessage chat;
                    chat.name = "Mining";
                    chat.text = std::string("You need Mining level ") + std::to_string(Terrain::miningLevelNeeded(aimed)) + " to mine " + Terrain::materialName(aimed);
                    send(player.peer, Net::encode(chat, Net::MessageType::Chat), Net::ReliableChannel, true);
                }
                reject(player, request.requestId, Building::Result::WrongTool);
                return;
            }
        } else {
            // Either tool puts down any carried material: the player chooses which.
            uint8_t material = request.material;
            bool dump = request.action == Net::TerrainRequestMessage::Dump;
            // Water and lava are poured with the bucket, and the bucket pours only those. Lava wants an iron one.
            const bool liquid = material == Terrain::Water || material == Terrain::Lava;
            if (material == Terrain::Air || material >= Terrain::MaterialCount || liquid != (tool == Terrain::Tool::Bucket)) {
                reject(player, request.requestId, Building::Result::WrongTool);
                return;
            }
            if (material == Terrain::Lava && Terrain::bestBucketTier(player.inventory) < Terrain::TierIron) {
                reject(player, request.requestId, Building::Result::NeedTool);
                return;
            }
            uint32_t available = player.inventory.units[material];
            if (available == 0 || !terrain.place(material, dump ? Terrain::dumpRadius(request.dumpTenths) : Terrain::PlaceRadius, point, normal, available, edit)) {
                reject(player, request.requestId, Building::Result::NothingToPlace);
                return;
            }
            // Putting down only ever costs: never more than carried, and nothing of any material may be gained.
            bool honest = true;
            for (int m = 1; m < Terrain::MaterialCount; m++) {
                if (edit.units[m] > 0 || (edit.units[m] < 0 && static_cast<uint32_t>(-edit.units[m]) > player.inventory.units[m])) {
                    honest = false;
                }
            }
            if (!honest) {
                terrain.undo(edit);
                reject(player, request.requestId, Building::Result::NothingToPlace);
                return;
            }
            verb = dump ? "dumped" : "placed";
        }
        uint32_t moved = 0;
        double miningXp = 0.0;
        for (int m = 1; m < Terrain::MaterialCount; m++) {
            player.inventory.units[m] = static_cast<uint32_t>(static_cast<int64_t>(player.inventory.units[m]) + edit.units[m]);
            moved += static_cast<uint32_t>(std::abs(edit.units[m]));
            // Mining xp: ore and rock gained by digging with the pickaxe (not soil, clay, sand or gravel).
            if (request.action == Net::TerrainRequestMessage::Dig && tool == Terrain::Tool::Pickaxe && edit.units[m] > 0) {
                miningXp += static_cast<double>(edit.units[m]) * Skills::miningXpPerUnit(static_cast<Terrain::Material>(m));
                questDeed(player, Quests::Kind::Mine, edit.center, static_cast<uint16_t>(m), static_cast<uint32_t>(edit.units[m]));
                if (Quests::firstStepOre(static_cast<uint8_t>(m))) {
                    firstStepDeed(player, Quests::StepOre, static_cast<uint16_t>(m), static_cast<uint32_t>(edit.units[m]));
                }
            }
        }
        // Gems turn up uncut in the rock and ore a pickaxe breaks (the chisel cuts them: handleCutGem).
        if (request.action == Net::TerrainRequestMessage::Dig && tool == Terrain::Tool::Pickaxe) {
            static std::mt19937 gemRandom{std::random_device{}()};
            const int tier = Terrain::bestPickaxeTier(player.inventory);
            for (int m = 1; m < Terrain::MaterialCount; m++) {
                if (edit.units[m] <= 0) {
                    continue;
                }
                const int gem = Gems::roll(gemRandom, static_cast<uint8_t>(m), static_cast<uint32_t>(edit.units[m]), tier);
                const Terrain::ItemKind kind = Terrain::lootItem(Gems::uncutLoot(std::max(gem, 0)));
                if (gem >= 0 && player.inventory.roomFor(kind) > 0) {
                    player.inventory.loot[static_cast<size_t>(Gems::uncutLoot(gem))] += 1;
                    // At most one gem from a blow.
                    break;
                }
            }
        }
        terrainDirty = true;
        world.setInventory(player.name, player.inventory);
        if (miningXp > 0.0) {
            player.miningXpCarry += miningXp;
            const double whole = std::floor(player.miningXpCarry);
            if (whole >= 1.0) {
                player.miningXpCarry -= whole;
                grantXp(player, Skills::Mining, whole);
            }
        }
        size_t bytes = broadcastTerrainEdit(edit, request.requestId, player.id);
        fellTrees(edit);
        // Water poured on a fire puts it out at once (what it soaks is looked at again by the flames themselves), and lava
        // poured sets alight what it runs onto.
        if (request.action != Net::TerrainRequestMessage::Dig && request.material == Terrain::Water && (!flames.empty() || !burntGrass.empty())) {
            if (worldClock()) {
                douseAround(edit.center, Fire::DouseRadius, Fire::DouseHeight);
                waterOnBurnt(edit.center);
            } else {
                Net::DouseMessage douse;
                douse.point = edit.center;
                clusterSend(0, Cluster::wrap(Cluster::Type::FireRequest, Net::encode(douse)));
            }
        }
        fireFromLava(edit);
        // Only the torches round this edit: walking every torch in the world on each swing stalled the server
        // once the towns brought hundreds of them. (Slumping stays within a few meters of the edit.)
        reclaimLooseTorches(&edit.center, 12.0f);
        sendInventory(player);
        std::cout << std::fixed << std::setprecision(0) << "[server] " << player.name << " " << verb << " " << Terrain::unitsToLiters(moved) << " L "
                  << Terrain::carriedName(edit.material) << ": " << edit.changes.size() << " voxels, edit " << bytes << " bytes to each of "
                  << players.size() << " players, carrying " << Terrain::unitsToLiters(player.inventory.total()) << " L" << std::endl;
        std::cout.unsetf(std::ios::floatfield);
        std::cout.precision(6);
    }
    size_t Server::broadcastTerrainEdit(const Terrain::Edit& edit, uint32_t requestId, uint32_t playerId, bool running) {
        Net::TerrainEditMessage message;
        message.requestId = requestId;
        message.playerId = playerId;
        message.kind = static_cast<uint8_t>(edit.kind);
        message.material = edit.material;
        message.center = edit.center;
        // A voxel (or a column of water) can change more than once in an edit (slumping, running water); only its final
        // value counts.
        std::map<Terrain::VoxelIndex, size_t> last;
        for (size_t i = 0; i < edit.changes.size(); i++) {
            last[edit.changes[i].index] = i;
        }
        for (size_t i = 0; i < edit.changes.size(); i++) {
            if (last[edit.changes[i].index] == i) {
                message.changes.push_back(edit.changes[i]);
            }
        }
        std::map<Terrain::ColumnIndex, Terrain::WaterStack> water;
        for (const Terrain::WaterChange& change : edit.water) {
            water[change.column] = change.stack;
        }
        // (How far a column's water moved from what was told: as far as it is a step, if any layer came or went.)
        auto movedFrom = [](const Terrain::WaterStack& now, const Terrain::WaterStack& told) {
            if (now.count != told.count) {
                return std::numeric_limits<uint32_t>::max();
            }
            uint32_t most = 0;
            for (int i = 0; i < now.count; i++) {
                const Terrain::WaterLayer& a = now.layers[static_cast<size_t>(i)];
                const Terrain::WaterLayer& b = told.layers[static_cast<size_t>(i)];
                if (a.floor != b.floor) {
                    return std::numeric_limits<uint32_t>::max();
                }
                most = std::max(most, a.surface > b.surface ? a.surface - b.surface : b.surface - a.surface);
            }
            return most;
        };
        // (Running: the columns left untold that have come to rest since, at their level now.)
        if (running) {
            for (auto it = waterUntold.begin(); it != waterUntold.end();) {
                if (water.count(*it) == 0 && !terrain.waterMoving(*it)) {
                    water[*it] = terrain.waterStack(static_cast<int>(*it % Terrain::SizeX), static_cast<int>(*it / Terrain::SizeX));
                    it = waterUntold.erase(it);
                } else {
                    ++it;
                }
            }
        }
        std::vector<Terrain::WaterChange> waterChanges;
        for (const auto& entry : water) {
            auto told = waterTold.find(entry.first);
            if (running && told != waterTold.end() && entry.second.count != 0 && terrain.waterMoving(entry.first)
                && movedFrom(entry.second, told->second) < waterToldStep) {
                waterUntold.insert(entry.first);
                continue;
            }
            if (running) {
                waterUntold.erase(entry.first);
            }
            if (told != waterTold.end() && told->second == entry.second && running) {
                continue;
            }
            if (entry.second.count == 0) {
                if (told != waterTold.end()) waterTold.erase(told);
            } else if (told != waterTold.end()) {
                told->second = entry.second;
            } else {
                waterTold.emplace(entry.first, entry.second);
            }
            waterChanges.push_back({entry.first, entry.second});
        }
        if (running && message.changes.empty() && waterChanges.empty()) {
            return 0;
        }
        size_t total = 0;
        // The voxels in parts, then the water in parts (the first part carries both).
        size_t voxelStart = 0;
        size_t waterStart = 0;
        do {
            Net::TerrainEditMessage part = message;
            const size_t voxelEnd = std::min(message.changes.size(), voxelStart + Net::MaxTerrainChanges);
            const size_t waterEnd = std::min(waterChanges.size(), waterStart + Net::MaxWaterChanges);
            part.changes.assign(message.changes.begin() + static_cast<std::ptrdiff_t>(voxelStart), message.changes.begin() + static_cast<std::ptrdiff_t>(voxelEnd));
            part.water.assign(waterChanges.begin() + static_cast<std::ptrdiff_t>(waterStart), waterChanges.begin() + static_cast<std::ptrdiff_t>(waterEnd));
            voxelStart = voxelEnd;
            waterStart = waterEnd;
            // (Running water alone goes as the shorter WaterFlow; the other servers of a cluster take TerrainEdits.)
            const bool flowOnly = running && part.changes.empty();
            std::vector<uint8_t> bytes = flowOnly ? Net::encodeWaterFlow(part) : Net::encode(part);
            terrainBytes += bytes.size() * sendTerrainMessage(part, bytes, playerId);
            terrainVoxels += part.changes.size();
            terrainWater += part.water.size();
            total += bytes.size();
            if (clustered()) {
                const std::vector<uint8_t> clusterBytes = flowOnly ? Net::encode(part) : bytes;
                if (worldClock()) {
                    clusterBroadcast(Cluster::wrap(Cluster::Type::TerrainEdit, clusterBytes));
                } else {
                    clusterSend(0, Cluster::wrap(Cluster::Type::TerrainEdit, clusterBytes));
                }
            }
        } while (voxelStart < message.changes.size() || waterStart < waterChanges.size());
        terrainEdits++;
        return total;
    }
    // Rain comes and goes (a few minutes of each); the lakes fall by day (the sun is up for half of the 20 minute day) and
    // rise while it rains. Told to the players when it has changed a little.
    void Server::updateWeather(float deltaTime) {
        static std::mt19937 random{std::random_device{}()};
        weatherTimer -= deltaTime;
        if (weatherTimer <= 0.0f) {
            raining = !raining;
            std::uniform_real_distribution<float> clear(1200.0f, 2700.0f);
            std::uniform_real_distribution<float> wet(120.0f, 240.0f);
            weatherTimer = raining ? wet(random) : clear(random);
            std::uniform_real_distribution<float> unit(0.0f, 1.0f);
            storming = raining && unit(random) < Storm::Chance;
            if (storming) {
                weatherTimer *= Storm::LongerThanRain;
            }
            std::cout << "[server] " << (storming ? "a storm breaks" : raining ? "it starts to rain" : "the rain stops") << " (for " << static_cast<int>(weatherTimer) << " s)" << std::endl;
        }
        rain += ((raining ? 1.0f : 0.0f) - rain) * std::min(1.0f, deltaTime / 20.0f);
        storm += ((storming ? 1.0f : 0.0f) - storm) * std::min(1.0f, deltaTime / 20.0f);
        const double dayPart = std::fmod(unixSeconds(), 1200.0) / 1200.0;
        const bool sunUp = dayPart > 0.25 && dayPart < 0.75;
        float level = terrain.lakeLevel();
        if (rain > 0.3f) {
            level += 0.0025f * rain * deltaTime;
            // (The rain fills drained lakes back up too.)
            terrain.refillLakes(0.0025f * rain * deltaTime);
        } else if (sunUp) {
            level -= 0.0004f * deltaTime;
        }
        level = std::clamp(level, Terrain::LakeLowMm * 0.001f, Terrain::LakeHighMm * 0.001f);
        terrain.setLakeLevel(level);
        // When the lake has come up or gone down 2 cm, the holes near it follow (the ground water fills them to its level).
        if (std::fabs(level - seededLake) > 0.02f) {
            seededLake = level;
            terrain.seedLake();
        }
        const int rainByte = static_cast<int>(std::lround(rain * 255.0f));
        const int stormByte = static_cast<int>(std::lround(storm * 255.0f));
        if (std::abs(rainByte - sentRain) >= 6 || (rainByte != sentRain && (rainByte == 0 || rainByte == 255)) || std::abs(terrain.lakeLevel() - sentLake) >= 0.05f
            || std::abs(stormByte - sentStorm) >= 6 || (stormByte != sentStorm && (stormByte == 0 || stormByte == 255))) {
            sendWeather(nullptr);
        }
    }
    // To one player, or (no peer) to everyone.
    void Server::sendWeather(_ENetPeer* peer, bool regions) {
        Net::WeatherMessage message;
        message.rain = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(rain * 255.0f)), 0, 255));
        message.lakeLevel = terrain.lakeLevel();
        // The drained lakes: their extent to a player who just came, or to all when it changed; else their levels.
        message.lakes = terrain.lakeRegions();
        if (peer == nullptr && !regions) {
            for (Terrain::LakeRegion& lake : message.lakes) {
                lake.bits.clear();
            }
        }
        std::vector<uint8_t> bytes = Net::encode(message);
        Net::StormMessage stormNow;
        stormNow.amount = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(storm * 255.0f)), 0, 255));
        if (peer != nullptr) {
            send(peer, bytes, Net::ReliableChannel, true);
            send(peer, Net::encode(stormNow), Net::ReliableChannel, true);
            return;
        }
        broadcast(bytes, Net::ReliableChannel, true);
        if (stormNow.amount != sentStorm) {
            broadcast(Net::encode(stormNow), Net::ReliableChannel, true);
        }
        sentRain = message.rain;
        sentLake = message.lakeLevel;
        sentStorm = stormNow.amount;
        if (clustered() && worldClock()) {
            Cluster::WeatherMessage weather;
            weather.rain = message.rain;
            weather.storm = stormNow.amount;
            weather.lakeLevel = message.lakeLevel;
            clusterBroadcast(Cluster::encode(weather));
        }
    }
    void Server::sendVitals(const Player& player, uint8_t event) {
        if (player.peer == nullptr) {
            return;
        }
        Net::VitalsMessage message;
        message.breath = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(player.breath * 255.0f)), 0, 255));
        message.health = static_cast<uint8_t>(player.healthByte());
        message.maxHitpoints = static_cast<uint8_t>(std::clamp(player.experience.level(Skills::Hitpoints), 1, 255));
        message.mana = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(player.mana * 255.0f)), 0, 255));
        message.event = event;
        send(player.peer, Net::encode(message), Net::ReliableChannel, true);
    }
    // Breath goes down while the head is under water and comes back in the air; with no breath left the health runs
    // out and the player drowns: it comes up at a new place, with what it carries.
    Server::VitalsProbe Server::probeVitals(const Player& player, const Tomulo::GameObject& object) const {
        VitalsProbe probe;
        const glm::dvec3 head = object.transform.position + glm::dvec3(0.0f, player.riding ? Tomulo::World::rideEyeHeight(mountKind(player)) : Tomulo::World::PlayerEyeHeight, 0.0f);
        probe.headUnder = terrain.waterTopAt(head.x, head.y, head.z) > -1.0e8f;
        const glm::dvec3& feet = object.transform.position;
        // (Down in a ship's hold the water round the hull is higher than the feet, and not on them.)
        thread_local std::vector<Tomulo::World::Box> boxes;
        nearColliders(feet, boxes);
        probe.waterTop = Tomulo::World::waterTopFor(terrain, &boxes, feet, 0.4f);
        probe.feetWet = probe.waterTop > -1.0e8f;
        probe.climbing = !player.riding && player.seat == 0 && Tomulo::World::climbing(boxes, feet);
        probe.lava = !player.riding && player.seat == 0 && terrain.lavaAt(feet);
        probe.fire = !player.riding && player.seat == 0 && flames.burningAt(feet);
        // (For the lava hint, serverhints.cpp.)
        probe.lavaNear = !probe.lava && wantsLavaLook(player) && lavaNearFeet(feet);
        return probe;
    }
    void Server::updateVitals(Player& player, Tomulo::GameObject& object, float deltaTime, const VitalsProbe& probe) {
        const bool underwater = probe.headUnder;
        // Potions that ran out end here (Game/herblore.hpp), and the client is told.
        const double potionNow = steadySeconds();
        for (int potion = 0; potion < Herblore::EffectKinds; potion++) {
            double& until = player.potionUntil[static_cast<size_t>(potion)];
            if (until > 0.0 && potionNow >= until) {
                until = 0.0;
                player.potionLevels[static_cast<size_t>(potion)] = 0;
                if (player.peer != nullptr) {
                    Net::PotionMessage message;
                    message.potion = static_cast<uint8_t>(potion);
                    send(player.peer, Net::encode(message), Net::ReliableChannel, true);
                }
            }
        }
        if (underwater) {
            // A swimming potion makes the breath last longer.
            const float breathFactor = player.potionOn(Herblore::SwimmingPotion) ? Herblore::SwimBreathFactor : 1.0f;
            // A water breathing potion: the breath does not run out.
            if (!player.potionOn(Herblore::WaterBreathingPotion)) {
                player.breath = std::max(0.0f, player.breath - deltaTime / (BreathSeconds * breathFactor));
            }
        } else {
            player.breath = std::min(1.0f, player.breath + deltaTime * 0.5f);
        }
        // Mana comes back on its own, faster with Sorcery (Game/sorcery.hpp).
        // (A gem's ring worn brings it back faster: Jewellery::manaBonus.)
        player.mana = std::min(1.0f, player.mana + deltaTime * Sorcery::manaPerSecond(player.experience.level(Skills::Magic)) * (1.0f + Jewellery::manaBonus(player.inventory)));
        // Fall damage: the speed of the fall when the feet land (water on the way down catches the player).
        bool fell = false;
        bool hurt = false;
        const glm::dvec3 feet = object.transform.position;
        if (probe.feetWet || probe.climbing) {
            player.fallSpeed = 0.0f;
        } else if (player.verticalSpeed < -0.05f) {
            player.fallSpeed = std::max(player.fallSpeed, -player.verticalSpeed);
        } else {
            // A featherfall potion takes the fall damage away.
            if (player.fallSpeed > FallSafeSpeed && !player.potionOn(Herblore::FeatherfallPotion)) {
                player.health = std::max(0.0f, player.health - player.maxHealth() * (player.fallSpeed - FallSafeSpeed) / (FallDeadlySpeed - FallSafeSpeed));
                hurt = true;
                fell = player.health <= 0.0f;
            }
            player.fallSpeed = 0.0f;
        }
        bool struck = false;
        // A stoneskin potion takes a quarter off every blow and crush.
        if (player.potionOn(Herblore::StoneskinPotion)) {
            const float factor = Herblore::stoneskinFactor(player.potionLevels[Herblore::StoneskinPotion]);
            player.hitDamage *= factor;
            player.crushDamage *= factor;
        }
        if (player.hitDamage > 0.0f) {
            player.health = std::max(0.0f, player.health - player.hitDamage);
            player.hitDamage = 0.0f;
            hurt = true;
            struck = true;
        }
        // A bolt of lightning (serverstorm.cpp). No potion or armour helps, only a roof.
        const bool lightning = player.boltDamage > 0.0f;
        if (lightning) {
            player.health = std::max(0.0f, player.health - player.boltDamage * player.maxHealth());
            player.boltDamage = 0.0f;
            hurt = true;
        }
        bool crushed = false;
        if (player.crushDamage > 0.0f) {
            player.health = std::max(0.0f, player.health - player.crushDamage * player.maxHealth());
            player.crushDamage = 0.0f;
            hurt = true;
            crushed = true;
        }
        // Health comes back by itself a hit point a minute (Skills::HealthPerSecond, OSRS's); eating cooked food gives it back
        // faster (handleEat), and so does a regeneration potion while it lasts.
        if (player.health > 0.0f) {
            float regain = Skills::HealthPerSecond;
            if (player.potionOn(Herblore::RegenerationPotion)) {
                regain += Herblore::regenerationPerSecond(player.potionLevels[Herblore::RegenerationPotion]) * player.maxHealth();
            }
            player.health = std::min(player.maxHealth(), player.health + regain * deltaTime);
        }
        if (underwater && player.breath <= 0.0f) {
            player.health = std::max(0.0f, player.health - player.maxHealth() * deltaTime / DrownSeconds);
        }
        // Lava burns whoever stands in it (not someone up on a horse or in a boat over it).
        // (A fire resistance potion keeps it off.)
        const bool burning = probe.lava && !player.potionOn(Herblore::FireResistance);
        const bool startedBurning = burning && !player.burning;
        player.burning = burning;
        if (burning) {
            player.health = std::max(0.0f, player.health - player.maxHealth() * deltaTime * Terrain::LavaBurnPerSecond);
        }
        // A fire burns more slowly than lava does (Game/fire.hpp), and the same potion keeps it off.
        const bool inFire = probe.fire && !player.potionOn(Herblore::FireResistance);
        const bool caughtFire = inFire && !player.inFire;
        player.inFire = inFire;
        if (inFire) {
            player.health = std::max(0.0f, player.health - player.maxHealth() * deltaTime * Fire::BurnPerSecond);
        }
        const bool burned = burning && player.health <= 0.0f;
        const bool burnedInFire = !burned && inFire && player.health <= 0.0f;
        uint8_t event = hurt ? (crushed ? 4 : struck ? (player.hitByAnimal ? 8 : 6) : lightning ? 14 : 3) : startedBurning ? 10 : caughtFire ? 12 : 0;
        if (player.health <= 0.0f) {
            // Dead: back at the middle of the world (0, 0), with what the player carries. A boat stays on the water, a horse
            // where it is.
            leavePassenger(player, object);
            leaveBoat(player, object);
            dismount(player, object);
            glm::dvec3 start(0.0, terrain.groundHeight(0.0, 0.0, 100.0f), 0.0);
            if (!player.remote() && !player.bot) {
                bedSpawn(player, start);
            }
            object.transform.position = start;
            object.snap();
            player.seat = 0;
            player.seatPose = Building::SeatPose::None;
            player.verticalSpeed = 0.0f;
            player.push = glm::vec3(0.0f);
            player.inputQueue.clear();
            player.breath = 1.0f;
            player.health = player.maxHealth();
            player.fallSpeed = 0.0f;
            player.burning = false;
            player.inFire = false;
            // A spell's burn goes out.
            burns.erase(std::remove_if(burns.begin(), burns.end(), [&](const Burn& burn) { return burn.target == player.id; }), burns.end());
            event = struck ? 7 : crushed ? 5 : fell ? 2 : lightning ? 15 : burned ? 11 : burnedInFire ? 13 : 1;
            if (struck) {
                for (auto& killer : players) {
                    if (!player.hitByAnimal && killer.second.name == player.hitBy && killer.first != player.id && killer.second.kills < 65535) {
                        if (killer.second.remote()) {
                            Cluster::KillCreditMessage credit;
                            credit.killer = killer.second.originId;
                            credit.victim = player.id;
                            clusterSend(killer.second.node, Cluster::encode(credit));
                            continue;
                        }
                        killer.second.kills++;
                        sendKills(killer.second, player.id);
                    }
                }
            }
            if (player.kills != 0) {
                // The one who died is clean again.
                player.kills = 0;
                sendKills(player);
            }
            std::cout << "[server] " << player.name << (struck ? (" was killed by " + player.hitBy + " and respawns at (") : crushed ? " was crushed by the ground and respawns at (" : fell ? " fell to death and respawns at (" : lightning ? " was killed by lightning and respawns at (" : burned ? " burned to death in lava and respawns at (" : burnedInFire ? " burned to death in a fire and respawns at (" : " drowned and respawns at (") << start.x << ", " << start.y << ", " << start.z << ")" << std::endl;
        }
        const int breathByte = std::clamp(static_cast<int>(std::lround(player.breath * 255.0f)), 0, 255);
        const int healthByte = player.healthByte();
        const int manaByte = std::clamp(static_cast<int>(std::lround(player.mana * 255.0f)), 0, 255);
        // Told when it changes by a few percent (and always when it gets back to full).
        if (event != 0 || std::abs(breathByte - player.sentBreath) >= 8 || std::abs(healthByte - player.sentHealth) >= 8 || std::abs(manaByte - player.sentMana) >= 8
            || ((breathByte == 255 || healthByte == 255 || manaByte == 255)
                && (breathByte != player.sentBreath || healthByte != player.sentHealth || manaByte != player.sentMana))) {
            sendVitals(player, event);
            player.sentBreath = breathByte;
            player.sentHealth = healthByte;
            player.sentMana = manaByte;
        }
    }

    void Server::refreshCombatLevel(Player& player) {
        const uint8_t level = static_cast<uint8_t>(Skills::combatLevel(player.experience));
        if (player.remote() || level == player.combatLevel) {
            return;
        }
        player.combatLevel = level;
        Net::CombatLevelMessage message;
        message.id = player.id;
        message.level = level;
        const std::vector<uint8_t> encoded = Net::encode(message);
        for (auto& entry : players) {
            if (entry.second.peer != nullptr && entry.second.knownPlayers.count(player.id) != 0) {
                send(entry.second.peer, encoded, Net::ReliableChannel, true);
            }
        }
        if (clustered()) {
            Cluster::CombatLevelMessage told;
            told.id = player.id;
            told.level = level;
            clusterBroadcast(Cluster::encode(told));
        }
    }

    void Server::sendKills(const Player& player, uint32_t victim) {
        Net::KillsMessage message;
        message.id = player.id;
        message.kills = player.kills;
        message.victim = victim;
        broadcast(Net::encode(message), Net::ReliableChannel, true);
        if (clustered() && !player.remote()) {
            Cluster::KillsMessage kills;
            kills.id = player.id;
            kills.kills = player.kills;
            const std::pair<int, uint32_t> who = globalPlayer(victim);
            kills.victimNode = static_cast<uint8_t>(who.first);
            kills.victim = who.second;
            clusterBroadcast(Cluster::encode(kills));
        }
    }

    // A strike from a player: the tool is the client's word, but the reach, the pace and who can be hit are checked here.
    void Server::handleChat(Player& player, const std::string& text) {
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        // A few lines a second at most.
        if (now - player.lastChat < 0.4) {
            return;
        }
        Net::ChatMessage message;
        message.text = Net::sanitizeChat(text);
        if (!message.text.empty() && message.text[0] == '/') {
            // A command: it goes to nobody (an admin key in it must not be heard).
            player.lastChat = now;
            handleCommand(player, message.text);
            return;
        }
        const Tomulo::GameObject* speaker = scene.findById(player.id);
        if (message.text.empty() || speaker == nullptr) {
            return;
        }
        player.lastChat = now;
        // Muted, or the chat filter's (servermoderation.cpp): not sent, or sent masked.
        if (!moderateChat(player, message.text)) {
            return;
        }
        message.id = player.id;
        message.name = player.name;
        const std::vector<uint8_t> bytes = Net::encode(message, Net::MessageType::Chat);
        int heard = 0;
        // (Not to those who blocked the speaker: serverfriends.cpp.)
        std::string speakerKey = player.name;
        std::transform(speakerKey.begin(), speakerKey.end(), speakerKey.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        for (const auto& entry : players) {
            const Tomulo::GameObject* listener = scene.findById(entry.first);
            if (entry.second.peer == nullptr || listener == nullptr || entry.second.blocked.has(speakerKey)) {
                continue;
            }
            if (glm::distance(speaker->transform.position, listener->transform.position) <= Net::ChatRange) {
                send(entry.second.peer, bytes, Net::ReliableChannel, true);
                heard++;
            }
        }
        if (clustered()) {
            Cluster::NearMessage around;
            around.at = speaker->transform.position;
            around.range = Net::ChatRange;
            around.message = bytes;
            clusterBroadcast(Cluster::encode(around));
        }
        std::cout << "Chat " << player.name << " (" << heard << " heard here): " << message.text << std::endl;
    }

    void Server::handleChickenStrike(Player& player, const Net::AttackRequestMessage& request) {
        // Attacking anything ends a sanctuary potion.
        endPotion(player, Herblore::SanctuaryPotion);
        // Only a weapon or a tool in hand strikes an animal, not the fist.
        if (ownedWeapon(player.inventory, request.weapon) == static_cast<uint8_t>(Net::Weapon::Fist)) {
            return;
        }
        Tomulo::Chickens::Chicken* chicken = flock.find(request.target);
        Tomulo::GameObject* self = scene.findById(player.id);
        if (const Net::ChickenEntry* remote = chicken == nullptr && self != nullptr ? remoteAnimal(request.target) : nullptr) {
            // One of another server's: the reach and the pace are checked here, the hit is done there.
            const bool boss = Net::isBoss(remote->species);
            const bool flying = !boss && remote->state == Net::ChickenState::Flying;
            // (The client's aim forgives a little: Net::MeleeSlack, and a big body's side.)
            const float bulk = Tomulo::Chickens::bodyRadius(remote->species) + Net::MeleeSlack;
            const double now = steadySeconds();
            const uint8_t held = ownedWeapon(player.inventory, request.weapon);
            if (remote->state == Net::ChickenState::Dead || flying || now - player.lastStrike < Net::weaponSeconds(held) * 0.8
                || glm::distance(self->transform.position, remote->position) > Net::weaponReach(held) + 1.0f + bulk) {
                return;
            }
            player.lastStrike = now;
            player.combatStyle = request.style;
            const float took = hitRemoteAnimal(player, request.target, self->transform.position, meleeBlow(player, wieldedWeapon(player, request.weapon)),
                                               player.effectiveLevel(Skills::Attack), false);
            grantMeleeXp(player, took * Skills::MeleeXpPerDamage);
            return;
        }
        // (No blade reaches a bird in the air: only an arrow does.)
        if (chicken == nullptr || chicken->dead || self == nullptr || Tomulo::Chickens::flying(*chicken)) {
            return;
        }
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        // (The boss is big: its middle is further away when the blade reaches it.)
        // (Every body's side, and the client's forgiving aim: Net::MeleeSlack.)
        const float bulk = Tomulo::Chickens::bodyRadius(chicken->species) + Net::MeleeSlack;
        const uint8_t held = ownedWeapon(player.inventory, request.weapon);
        if (now - player.lastStrike < Net::weaponSeconds(held) * 0.8 || glm::distance(self->transform.position, chicken->position) > Net::weaponReach(held) + 1.0f + bulk) {
            return;
        }
        player.lastStrike = now;
        const uint8_t weapon = wieldedWeapon(player, request.weapon);
        player.combatStyle = request.style;
        bool killed = false;
        const float took = strikeAnimal(*chicken, meleeBlow(player, weapon), player.effectiveLevel(Skills::Attack), {player.id, self->transform.position}, false, &killed, 0,
                                        meleeThrow(player, weapon));
        if (killed && Tomulo::Npc::person(chicken->species)) {
            std::cout << "[server] " << player.name << " killed a " << Tomulo::Npc::name(chicken->species) << " (" << chicken->person.cellX << ", " << chicken->person.cellZ << ", "
                      << static_cast<int>(chicken->person.who) << ")" << std::endl;
        } else if (killed) {
            std::cout << "[server] " << player.name << " killed " << (Net::isBoss(chicken->species) ? "" : "a ") << Tomulo::Chickens::speciesName(chicken->species) << std::endl;
        }
        grantMeleeXp(player, took * Skills::MeleeXpPerDamage);
    }
    void Server::handleLoot(Player& player, const Net::LootRequestMessage& request) {
        Tomulo::Chickens::Chicken* chicken = flock.find(request.target);
        Tomulo::GameObject* self = scene.findById(player.id);
        int owner = -1;
        if (const Net::ChickenEntry* remote = chicken == nullptr && self != nullptr ? remoteAnimal(request.target, &owner) : nullptr) {
            // Taken from another server's animal: that server says what it dropped (Cluster::LootGivenMessage).
            if (remote->state == Net::ChickenState::Dead && glm::distance(self->transform.position, remote->position) <= Net::LootReach + 1.0f) {
                Cluster::LootMessage loot;
                loot.animal = request.target;
                loot.looter = player.id;
                clusterSend(owner, Cluster::encode(loot));
            }
            return;
        }
        if (chicken == nullptr || !chicken->dead || self == nullptr || glm::distance(self->transform.position, chicken->position) > Net::LootReach + 1.0f) {
            return;
        }
        const uint8_t species = chicken->species;
        const Tomulo::Chickens::Loot dropped = flock.loot(*chicken, player.id);
        // (What does not fit in the bag is lost, like wood.)
        bool any = false;
        for (int kind = 0; kind < Terrain::LootKinds; kind++) {
            player.inventory.loot[static_cast<size_t>(kind)] += std::min(dropped.pieces[kind], player.inventory.roomFor(Terrain::lootItem(kind)));
            any = any || dropped.pieces[kind] > 0;
        }
        world.setInventory(player.name, player.inventory);
        sendInventory(player);
        std::cout << "[server] " << player.name << " looted an animal" << std::endl;
        // (Nothing at all: a boss this player took their share of already.)
        if (any) {
            dropParcel(player, species);
        }
    }

    void Server::dropParcel(Player& player, uint8_t species) {
        if (!ledger || player.bot || player.remote()) {
            return;
        }
        std::uniform_real_distribution<float> roll(0.0f, 100.0f);
        const float radius = Tomulo::Chickens::parcelDrop(species, roll(damageRandom));
        if (!(radius > 0.0f)) {
            return;
        }
        const std::string size = std::to_string(static_cast<int>(std::lround(Parcels::area(radius)))) + " m2";
        if (ledger->owned(player.name).size() >= Net::MaxOwnedParcels) {
            tellPlayer(player, std::string("The ") + Tomulo::Chickens::speciesName(species) + " dropped a land parcel of " + size + ", but you have " +
                                   std::to_string(Net::MaxOwnedParcels) + " parcels already, the most there can be");
            return;
        }
        const uint32_t id = ledger->give(player.name, radius, static_cast<int64_t>(std::time(nullptr)));
        std::string error;
        if (!ledger->save(error)) {
            std::cout << "[server] saving the parcels failed: " << error << std::endl;
        }
        std::cout << "[server] " << player.name << " got parcel " << id << " (radius " << radius << " m, " << size << ") from a "
                  << Tomulo::Chickens::speciesName(species) << std::endl;
        sendOwnedParcels(player);
        tellPlayer(player, std::string("The ") + Tomulo::Chickens::speciesName(species) + " dropped a land parcel of " + size +
                               "! Place it from ESC, WALLET, LAND PARCELS");
    }

    void Server::handleAttack(Player& player, const Net::AttackRequestMessage& request) {
        // Attacking anything ends a sanctuary potion.
        endPotion(player, Herblore::SanctuaryPotion);
        if (player.blocking) {
            // Behind the shield nobody strikes.
            return;
        }
        if (request.target >= Net::ChickenIdBase) {
            handleChickenStrike(player, request);
            return;
        }
        auto target = players.find(request.target);
        if (target == players.end() || target->first == player.id) {
            return;
        }
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        // A little faster than the client's pace is allowed (the packets arrive in bunches). Each weapon has its own.
        const uint8_t held = ownedWeapon(player.inventory, request.weapon);
        if (now - player.lastStrike < Net::weaponSeconds(held) * 0.8) {
            return;
        }
        Tomulo::GameObject* self = scene.findById(player.id);
        Tomulo::GameObject* other = scene.findById(target->first);
        if (self == nullptr || other == nullptr || glm::distance(self->transform.position, other->transform.position) > Net::weaponReach(held) + 1.0f) {
            return;
        }
        // Nobody fights in a parcel: neither the one inside nor at the one inside.
        if (parcelMap.safe(self->transform.position.x, self->transform.position.z) || parcelMap.safe(other->transform.position.x, other->transform.position.z)) {
            player.lastStrike = now;
            return;
        }
        player.lastStrike = now;
        player.combatStyle = request.style;
        const uint8_t weapon = wieldedWeapon(player, request.weapon);
        const float damage = meleeBlow(player, weapon);
        float took = 0.0f;
        const float throwSpeed = meleeThrow(player, weapon);
        if (strikePlayer(player, self->transform.position, target->second, *other, damage, throwSpeed, player.effectiveLevel(Skills::Attack), false, &took)) {
            grantMeleeXp(player, took * Skills::MeleeXpPerDamage);
        }
    }

    float Server::shieldTakes(Player& victim, const Tomulo::GameObject& body, const glm::dvec3& from, bool arrow) {
        if (!victim.blocking || victim.inventory.shield == 0 || !Combat::inFront(body.transform.position, victim.yaw, from)) {
            return 0.0f;
        }
        const float share = arrow ? 1.0f : Combat::shieldBlock(Combat::shieldKind(victim.inventory.shield));
        const Terrain::ItemKind broken = Combat::wearShield(victim.inventory);
        world.setInventory(victim.name, victim.inventory);
        sendInventory(victim);
        if (broken != 0) {
            victim.blocking = false;
            std::cout << "[server] " << victim.name << "'s " << Crafting::kindName(broken) << " broke" << std::endl;
            if (victim.peer != nullptr) {
                Net::ChatMessage chat;
                chat.name = "Shield";
                chat.text = "Your " + Crafting::kindName(broken) + " broke";
                send(victim.peer, Net::encode(chat, Net::MessageType::Chat), Net::ReliableChannel, true);
            }
        }
        return share;
    }

    namespace {
        // What struck, for a hit's splat (Net::HitSplatMessage::Kind).
        uint8_t splatKind(bool arrow, uint8_t spell) {
            return spell != 0 ? static_cast<uint8_t>(Net::HitSplatMessage::FirstSpell + spell - 1) : arrow ? Net::HitSplatMessage::Arrow : Net::HitSplatMessage::Melee;
        }
    }
    bool Server::strikePlayer(Player& striker, const glm::dvec3& from, Player& victim, Tomulo::GameObject& body, float damage, float throwSpeed, int attack,
                              bool arrow, float* took, uint8_t spell) {
        if (took != nullptr) {
            *took = 0.0f;
        }
        // Nobody fights in a parcel: neither the one inside nor at the one inside.
        if (parcelMap.safe(from.x, from.z) || parcelMap.safe(body.transform.position.x, body.transform.position.z)) {
            return false;
        }
        // Nor at a new player (serverhints.cpp), decided where the account is: another server's turns the blow away there.
        if (!victim.remote() && newPlayerProtected(victim)) {
            tellProtected(striker, victim);
            return false;
        }
        // A blow at a player ends one's own protection (even at another server's protected player: this one cannot know).
        giveUpProtection(striker);
        if (victim.remote()) {
            // (Its Defence and armour are for that server to count.)
            sendHit(victim, &striker, striker.name, from, damage, throwSpeed, 0.0f, arrow ? Cluster::HitMessage::Arrow : 0, attack);
            if (took != nullptr) {
                // (No more than anyone has: its own server knows how much it had.)
                *took = std::min(damage, Skills::maxHealth(Skills::MaxLevel)) / Skills::combatScale(attack);
            }
            return true;
        }
        const double now = steadySeconds();
        victim.lastHurt = now;
        glm::vec3 away(body.transform.position.x - from.x, 0.0f, body.transform.position.z - from.z);
        away = glm::length(away) > 1e-3f ? glm::normalize(away) : glm::vec3(1.0f, 0.0f, 0.0f);
        auto shove = [this](Player& who, const glm::vec3& direction, float speed) {
            if (who.remote()) {
                Cluster::ShoveMessage message;
                message.id = who.originId;
                message.push = direction * speed;
                message.lift = 2.5f;
                clusterSend(who.node, Cluster::encode(message));
                return;
            }
            glm::vec3 push = who.push + direction * speed;
            if (glm::length(push) > Tomulo::World::MaxPush) {
                push = glm::normalize(push) * Tomulo::World::MaxPush;
            }
            who.push = push;
            who.verticalSpeed = std::max(who.verticalSpeed, 2.5f);
        };
        const bool guarding = now < victim.guardUntil;
        // A raised shield takes its share of a hit from in front (wearing down), the armour worn its share of the rest, a
        // guard most of what is left.
        const float blocked = shieldTakes(victim, body, from, arrow);
        damage *= 1.0f - blocked;
        throwSpeed *= blocked > 0.0f ? Combat::BlockThrow : 1.0f;
        // As much of the blow lands as the striker's attack against the victim's Defence lets.
        damage *= Skills::hitShare(attack, victim.effectiveLevel(Skills::Defence)) * Combat::damageRoll(damageRandom);
        const float armour = Combat::protection(Combat::wornArmour(victim.inventory));
        const float taken = damage * (1.0f - armour) * (guarding ? Combat::GuardShare : 1.0f);
        if (took != nullptr) {
            // (Priced for xp as a blow of the striker's level was before Hitpoints: Skills::combatScale.)
            *took = std::clamp(victim.health - victim.hitDamage, 0.0f, taken) / Skills::combatScale(attack);
        }
        sendSplat(victim.id, body.transform.position + glm::dvec3(0.0f, Tomulo::World::PlayerHeight * 0.75f, 0.0f), std::clamp(victim.health - victim.hitDamage, 0.0f, taken),
                  splatKind(arrow, spell));
        victim.hitDamage += taken;
        victim.hitBy = striker.name;
        victim.hitByAnimal = false;
        if (guarding) {
            // The guard turns the blow: the striker is thrown back.
            shove(striker, -away, 9.0f);
        } else {
            // Thrown away from the hit, the harder the more it hurts, and a little up.
            shove(victim, away, throwSpeed);
        }
        return true;
    }

    void Server::handleEquip(Player& player, const Net::EquipMessage& request) {
        // Jewellery (Game/jewellery.hpp): its own two slots after the shield's; any level may wear any piece.
        int jewelMetal = 0, jewelType = 0, jewelGem = -1;
        const bool jewel = request.kind != 0 && Jewellery::of(request.kind, jewelMetal, jewelType, jewelGem);
        if (jewel || (request.kind == 0 && (request.piece == Jewellery::RingSlot || request.piece == Jewellery::NecklaceSlot))) {
            const bool done = jewel ? Jewellery::putOn(player.inventory, request.kind) : Jewellery::takeOff(player.inventory, request.piece - Jewellery::RingSlot);
            if (!done) {
                reject(player, 0, jewel ? Building::Result::NeedIngredients : Building::Result::NoRoom);
            } else {
                world.setInventory(player.name, player.inventory);
            }
            sendInventory(player);
            return;
        }
        // Armour takes Defence to wear.
        int metal = -1, piece = -1;
        if (request.kind != 0 && Combat::armourOf(request.kind, metal, piece) && player.experience.level(Skills::Defence) < Combat::armourLevel(metal)) {
            if (player.peer != nullptr) {
                Net::ChatMessage chat;
                chat.name = "Armour";
                chat.text = "You need Toughness level " + std::to_string(Combat::armourLevel(metal)) + " to wear " + Crafting::kindName(request.kind);
                send(player.peer, Net::encode(chat, Net::MessageType::Chat), Net::ReliableChannel, true);
            }
            reject(player, 0, Building::Result::NeedIngredients);
            sendInventory(player);
            return;
        }
        const bool done = request.kind == 0 ? Combat::takeOff(player.inventory, request.piece) : Combat::putOn(player.inventory, request.kind);
        if (!done) {
            reject(player, 0, request.kind == 0 ? Building::Result::NoRoom : Building::Result::NeedIngredients);
        } else {
            world.setInventory(player.name, player.inventory);
        }
        sendInventory(player);
    }
    Net::ArrowMessage Server::arrowMessage(const FlyingArrow& arrow, uint8_t state) const {
        Net::ArrowMessage message;
        message.id = arrow.id;
        message.shooter = arrow.shooter;
        message.state = state;
        message.position = arrow.position;
        message.velocity = arrow.velocity;
        message.spell = arrow.spell;
        return message;
    }
    void Server::handleShoot(Player& player, const Net::ShootRequestMessage& request) {
        // Attacking anything ends a sanctuary potion.
        endPotion(player, Herblore::SanctuaryPotion);
        Tomulo::GameObject* self = scene.findById(player.id);
        const double now = steadySeconds();
        const int bow = Combat::bowTier(request.bow);
        if (self == nullptr || player.blocking || now - player.lastShot < Combat::ShotSeconds * 0.8 || request.draw < Combat::MinDraw * 0.9f || bow < 0
            || player.inventory.items(request.bow) < 1) {
            return;
        }
        if (player.experience.level(Skills::Ranged) < Combat::bowLevel(bow)) {
            // (The client does not shoot it either; said at most every few seconds all the same.)
            if (player.peer != nullptr && now >= player.levelNoticeAt) {
                player.levelNoticeAt = now + 4.0;
                Net::ChatMessage chat;
                chat.name = "Archery";
                chat.text = "You need Archery level " + std::to_string(Combat::bowLevel(bow)) + " to shoot " + Crafting::kindName(request.bow);
                send(player.peer, Net::encode(chat, Net::MessageType::Chat), Net::ReliableChannel, true);
            }
            return;
        }
        // The best arrow carried that the archer's Ranged level may shoot.
        const int arrowTier = Combat::bestArrow(player.inventory, player.experience.level(Skills::Ranged));
        if (arrowTier < 0) {
            reject(player, 0, Building::Result::NeedIngredients);
            return;
        }
        player.lastShot = now;
        player.inventory.loot[static_cast<size_t>(Terrain::lootOf(Combat::arrowItem(arrowTier)))] -= 1;
        world.setInventory(player.name, player.inventory);
        sendInventory(player);
        const float draw = std::min(request.draw, 1.0f);
        const glm::vec3 direction = glm::normalize(request.direction);
        const glm::dvec3 eye = self->transform.position + glm::dvec3(0.0f, player.riding ? Tomulo::World::rideEyeHeight(mountKind(player)) : player.crouched ? Tomulo::World::CrouchEyeHeight : Tomulo::World::PlayerEyeHeight, 0.0f);
        FlyingArrow arrow;
        arrow.id = nextArrowId++;
        arrow.shooter = player.id;
        // From in front of the eye (the tip a little past the bow).
        arrow.position = eye + glm::dvec3(direction * 0.6f);
        arrow.velocity = direction * Combat::arrowSpeed(draw);
        arrow.damage = Combat::arrowDamage(draw) * Combat::bowDamage(bow) * Combat::arrowTierDamage(arrowTier) * Skills::damageFactor(player.effectiveLevel(Skills::Ranged))
                       * Combat::gearDamage(Combat::wornArmour(player.inventory), Combat::ArcherGear) * (1.0f + Jewellery::arrowBonus(player.inventory));
        arrow.arrowTier = static_cast<uint8_t>(arrowTier);
        arrow.throwSpeed = Combat::arrowThrow(draw);
        arrow.peaceful = parcelMap.safe(self->transform.position.x, self->transform.position.z);
        arrows.push_back(arrow);
        sendNear(arrow.position, Net::encode(arrowMessage(arrow, Net::ArrowMessage::Flying)));
    }
    void Server::handleCast(Player& player, const Net::CastRequestMessage& request) {
        Tomulo::GameObject* self = scene.findById(player.id);
        const double now = steadySeconds();
        // A cut gem casts its own bolt and is used up by it; a staff the spell chosen in the book (Sorcery::castSpell), and
        // is kept.
        const int spell = Sorcery::castSpell(request.gem, static_cast<int>(request.spell) - 1);
        if (self == nullptr || spell < 0 || player.blocking || player.health <= 0.0f || player.inventory.items(request.gem) < 1
            || now - player.lastCast < Sorcery::CastSeconds * 0.8 || now < player.spellReady[static_cast<size_t>(spell)] - 0.3) {
            return;
        }
        const Sorcery::Spell& cast = Sorcery::spell(spell);
        // (The client does not cast what it may not either; told all the same.)
        if (player.experience.level(Skills::Magic) < cast.level) {
            sorceryNotice(player, "You need Sorcery level " + std::to_string(cast.level) + " to cast " + cast.name);
            return;
        }
        const int staff = Sorcery::staffGemOf(request.gem);
        if (staff >= 0 && !Sorcery::staffCasts(staff, spell)) {
            sorceryNotice(player, "The " + Crafting::kindName(request.gem) + " cannot channel " + cast.name + ": it needs the "
                                      + Crafting::kindName(Sorcery::staffItem(Sorcery::focusGem(spell))) + " or better");
            return;
        }
        if (player.mana < cast.mana) {
            // (The client knows its mana and does not ask; this is for one a little ahead of the server's count.)
            return;
        }
        const glm::dvec2 target(request.targetX, request.targetZ);
        if (Sorcery::strikes(spell)) {
            // Attacking anything ends a sanctuary potion.
            endPotion(player, Herblore::SanctuaryPotion);
        } else if (!castOnSelf(player, *self, spell, glm::normalize(request.direction), request.hasTarget != 0 ? &target : nullptr)) {
            return;
        }
        player.lastCast = now;
        player.spellReady[static_cast<size_t>(spell)] = now + cast.cooldown;
        player.mana -= cast.mana;
        sendVitals(player, 0);
        player.sentMana = std::clamp(static_cast<int>(std::lround(player.mana * 255.0f)), 0, 255);
        player.sentHealth = player.healthByte();
        if (Sorcery::gemOfItem(request.gem) >= 0) {
            player.inventory.loot[static_cast<size_t>(Terrain::lootOf(request.gem))] -= 1;
            world.setInventory(player.name, player.inventory);
            sendInventory(player);
        }
        if (!Sorcery::strikes(spell)) {
            grantXp(player, Skills::Magic, Sorcery::castXp(spell));
            std::cout << "[server] " << player.name << " cast " << cast.name << std::endl;
            return;
        }
        // (A gem's necklace worn makes it strike harder: Jewellery::spellBonus.)
        const float damage = cast.power * Skills::damageFactor(player.effectiveLevel(Skills::Magic)) * (1.0f + Jewellery::spellBonus(player.inventory))
                            * Combat::gearDamage(Combat::wornArmour(player.inventory), Combat::MageGear);
        const glm::dvec3 feet = self->transform.position;
        sendSpellEffect(player.id, spell, Net::SpellEffectMessage::Cast, feet);
        if (cast.kind == Sorcery::Nova) {
            // Around the caster at once, no bolt.
            spellArea(player, spell, damage, feet + glm::dvec3(0.0, Tomulo::World::PlayerHeight * 0.5f, 0.0), 0, parcelMap.safe(feet.x, feet.z));
            return;
        }
        const glm::vec3 direction = glm::normalize(request.direction);
        const glm::dvec3 eye = feet + glm::dvec3(0.0, player.riding ? Tomulo::World::rideEyeHeight(mountKind(player)) : player.crouched ? Tomulo::World::CrouchEyeHeight : Tomulo::World::PlayerEyeHeight, 0.0);
        FlyingArrow bolt;
        bolt.id = nextArrowId++;
        bolt.shooter = player.id;
        bolt.spell = static_cast<uint8_t>(spell + 1);
        bolt.position = eye + glm::dvec3(direction * 0.6f);
        bolt.velocity = direction * Sorcery::BoltSpeed;
        bolt.damage = damage;
        bolt.throwSpeed = Sorcery::throwSpeed(spell);
        bolt.peaceful = parcelMap.safe(feet.x, feet.z);
        arrows.push_back(bolt);
        sendNear(bolt.position, Net::encode(arrowMessage(bolt, Net::ArrowMessage::Flying)));
    }
    void Server::sorceryNotice(Player& player, const std::string& text) {
        const double now = steadySeconds();
        if (player.peer == nullptr || now < player.levelNoticeAt) {
            return;
        }
        player.levelNoticeAt = now + 2.0;
        Net::ChatMessage chat;
        chat.name = "Sorcery";
        chat.text = text;
        send(player.peer, Net::encode(chat, Net::MessageType::Chat), Net::ReliableChannel, true);
    }
    bool Server::castOnSelf(Player& player, Tomulo::GameObject& body, int spell, const glm::vec3& direction, const glm::dvec2* target) {
        const Sorcery::Spell& cast = Sorcery::spell(spell);
        const double now = steadySeconds();
        const glm::dvec3 from = body.transform.position;
        if (player.remote()) {
            return false;
        }
        switch (cast.kind) {
            case Sorcery::Heal: {
                if (cast.effect < 0 && player.health >= player.maxHealth()) {
                    sorceryNotice(player, "Your health is full");
                    return false;
                }
                player.health = std::min(player.maxHealth(), player.health + cast.power * player.maxHealth());
                if (cast.effect >= 0) {
                    startEffect(player, cast.effect, cast.effectTier, cast.effectSeconds);
                }
                sendSpellEffect(player.id, spell, Net::SpellEffectMessage::Cast, from);
                return true;
            }
            case Sorcery::Ward: {
                if (player.potionOn(cast.effect) && player.potionLevels[static_cast<size_t>(cast.effect)] > cast.effectTier) {
                    sorceryNotice(player, std::string("A stronger ") + cast.name + " is on you already");
                    return false;
                }
                startEffect(player, cast.effect, cast.effectTier, cast.effectSeconds);
                sendSpellEffect(player.id, spell, Net::SpellEffectMessage::Cast, from);
                return true;
            }
            case Sorcery::GoHome:
            case Sorcery::GoToTown:
            case Sorcery::GoAhead:
            case Sorcery::GoToPoint: break;
            default: return false;
        }
        if (cast.kind != Sorcery::GoAhead && now - player.lastHurt < Sorcery::TeleportCombatSeconds) {
            sorceryNotice(player, "You cannot teleport so soon after being struck");
            return false;
        }
        const std::vector<Tomulo::World::Box>& colliders = currentColliders();
        // Somewhere the body fits, at feet or a little above (a slope, a step).
        auto standAt = [&](glm::dvec3& feet) {
            for (float up : {0.0f, 0.3f, 0.7f, 1.2f, 2.0f}) {
                if (Tomulo::World::bodyFits(terrain, colliders, feet + glm::dvec3(0.0, up, 0.0))) {
                    feet.y += up;
                    return true;
                }
            }
            return false;
        };
        glm::dvec3 to(0.0);
        if (cast.kind == Sorcery::GoHome) {
            // Where one comes back after dying: one's bed, or the middle of the world.
            to = glm::dvec3(0.0, terrain.groundHeight(0.0, 0.0, 100.0f), 0.0);
            if (!player.bot) {
                bedSpawn(player, to);
            }
        } else if (cast.kind == Sorcery::GoToTown) {
            Tomulo::Terrain::TownSite site;
            if (!Town::nearestSite(terrain.getSeed(), from.x, from.z, Sorcery::TownReach, site)) {
                sorceryNotice(player, "No village within " + std::to_string(static_cast<int>(Sorcery::TownReach / 1000.0f)) + " km");
                return false;
            }
            const double edge = Tomulo::World::PlayerAreaHalfSize;
            const double x = std::clamp(site.x, -edge, edge);
            const double z = std::clamp(site.z, -edge, edge);
            to = glm::dvec3(x, landHeight(terrain, x, z), z);
            standAt(to);
        } else if (cast.kind == Sorcery::GoToPoint) {
            // Map teleport: to the point picked on the map, within the spell's reach, onto the ground there (never under it:
            // not into a dungeon or a lair), not into water, someone else's parcel or (fog of war) a square not explored.
            if (target == nullptr) {
                sorceryNotice(player, std::string(cast.name) + " is cast from the world map ([M]): Shift+click where to go");
                return false;
            }
            const double edge = Tomulo::World::PlayerAreaHalfSize - 2.0;
            const double x = target->x, z = target->y;
            const double reach = std::hypot(x - from.x, z - from.z);
            if (reach > cast.radius + 1.0) {
                sorceryNotice(player, "Too far: " + std::to_string(static_cast<int>(std::lround(reach / 100.0)) / 10) + "." + std::to_string(static_cast<int>(std::lround(reach / 100.0)) % 10)
                                          + " km (" + cast.name + " goes up to " + std::to_string(static_cast<int>(cast.radius / 1000.0f)) + " km)");
                return false;
            }
            if (std::fabs(x) > edge || std::fabs(z) > edge) {
                sorceryNotice(player, "That is past the edge of the world");
                return false;
            }
            if (maps != nullptr && maps->fog() && !maps->isExplored(player.name, x, z)) {
                sorceryNotice(player, "You can only teleport where you have been (the map is dark there)");
                return false;
            }
            if (parcelMap.foreignAt(player.name, x, z) != nullptr) {
                sorceryNotice(player, "That is someone else's land");
                return false;
            }
            // The ground there, or a little aside where the body fits (a tree, a wall, a steep step).
            bool found = false;
            bool wet = false;
            for (float ring : {0.0f, 1.5f, 3.0f, 5.0f}) {
                for (int step = 0; step < (ring == 0.0f ? 1 : 8) && !found; step++) {
                    const double angle = step * 0.7853981633974483;
                    const double px = x + std::cos(angle) * ring, pz = z + std::sin(angle) * ring;
                    glm::dvec3 feet(px, landHeight(terrain, px, pz), pz);
                    if (terrain.waterTopAt(px, static_cast<float>(feet.y) + 0.2f, pz) > -1.0e8f || terrain.waterLevelAt(px, pz) > feet.y + 0.2) {
                        wet = true;
                        continue;
                    }
                    if (standAt(feet)) {
                        to = feet;
                        found = true;
                    }
                }
                if (found) break;
            }
            if (!found) {
                sorceryNotice(player, wet ? "There is water there: pick dry land" : "Nowhere to stand there");
                return false;
            }
        } else {
            // Blink: toward where the view aims, short of the ground, a tree or a placed piece in the way, onto the ground
            // under that; back toward the caster until the body fits.
            const glm::dvec3 eye = from + glm::dvec3(0.0, Tomulo::World::PlayerEyeHeight, 0.0);
            float reach = cast.radius;
            glm::dvec3 point;
            glm::vec3 normal;
            float distance = 0.0f;
            if (terrain.raycast(eye, direction, reach, point, normal, distance)) {
                reach = std::min(reach, distance);
            }
            Terrain::Trees::Tree tree;
            if (Terrain::Trees::raycast(terrain, eye, direction, reach, tree, distance)) {
                reach = std::min(reach, distance);
            }
            if (Tomulo::World::raycastBoxes(colliders, eye, direction, reach, distance)) {
                reach = std::min(reach, distance);
            }
            bool found = false;
            for (float along = reach - Tomulo::World::PlayerRadius - 0.2f; along >= 1.0f && !found; along -= 0.5f) {
                const glm::dvec3 aim = eye + glm::dvec3(direction * along);
                const float ground = terrain.groundHeight(aim.x, aim.z, static_cast<float>(aim.y));
                if (ground < aim.y - 20.0) {
                    continue;
                }
                to = glm::dvec3(aim.x, ground, aim.z);
                found = standAt(to);
            }
            if (!found) {
                sorceryNotice(player, "Nowhere to stand there");
                return false;
            }
        }
        sendSpellEffect(player.id, spell, Net::SpellEffectMessage::Cast, from);
        teleport(player, body, to);
        sendSpellEffect(player.id, spell, Net::SpellEffectMessage::Arrive, to, from);
        return true;
    }
    void Server::sendSpellEffect(uint32_t caster, int spell, uint8_t kind, const glm::dvec3& at, const glm::dvec3& from) {
        Net::SpellEffectMessage message;
        message.caster = caster;
        message.spell = static_cast<uint8_t>(spell);
        message.kind = kind;
        message.position = at;
        message.from = from;
        sendNear(at, Net::encode(message));
    }
    void Server::startEffect(Player& player, int effect, int tier, float seconds) {
        const size_t index = static_cast<size_t>(effect);
        if (player.remote() || (player.potionOn(effect) && player.potionLevels[index] > tier)) {
            return;
        }
        player.potionUntil[index] = steadySeconds() + seconds;
        player.potionLevels[index] = tier;
        if (player.peer != nullptr) {
            Net::PotionMessage message;
            message.potion = static_cast<uint8_t>(effect);
            message.boost = static_cast<uint16_t>(tier);
            message.seconds = seconds;
            send(player.peer, Net::encode(message), Net::ReliableChannel, true);
        }
    }
    bool Server::spellHit(Player& caster, int spell, float damage, const glm::dvec3& from, uint32_t target, float* took) {
        const Sorcery::Spell& cast = Sorcery::spell(spell);
        const int attack = caster.attackLevel(Skills::Magic);
        const uint8_t splat = static_cast<uint8_t>(spell + 1);
        float landed = 0.0f;
        bool local = true;
        auto victim = players.find(target);
        if (victim != players.end()) {
            Tomulo::GameObject* body = scene.findById(target);
            if (body == nullptr || target == caster.id
                || !strikePlayer(caster, from, victim->second, *body, damage, Sorcery::throwSpeed(spell), attack, true, &landed, splat)) {
                return false;
            }
            local = !victim->second.remote();
            if (local && cast.chillSeconds > 0.0f) {
                startEffect(victim->second, Herblore::Chilled, cast.chillTier, cast.chillSeconds);
            }
        } else if (Tomulo::Chickens::Chicken* animal = flock.find(target)) {
            if (animal->dead) {
                return false;
            }
            landed = strikeAnimal(*animal, damage, attack, {caster.id, from}, true, nullptr, splat);
            if (cast.chillSeconds > 0.0f && !animal->dead) {
                animal->chill = std::max(animal->chill, cast.chillSeconds);
                animal->slow = Sorcery::chillFactor(cast.chillTier);
            }
        } else if (remoteAnimal(target) != nullptr) {
            // (Another server's: the strike only, that server does the rest.)
            landed = hitRemoteAnimal(caster, target, from, damage, attack, true);
            local = false;
        } else {
            return false;
        }
        if (local && cast.burnSeconds > 0.0f) {
            Burn burn;
            burn.target = target;
            burn.caster = caster.id;
            burn.spell = spell;
            burn.attack = attack;
            burn.ticks = std::max(1, static_cast<int>(std::lround(cast.burnSeconds / Sorcery::BurnTickSeconds)));
            burn.perTick = damage * Sorcery::BurnShare / static_cast<float>(burn.ticks);
            burn.next = steadySeconds() + Sorcery::BurnTickSeconds;
            // A new burn on one burning already starts it over.
            auto same = std::find_if(burns.begin(), burns.end(), [&](const Burn& other) { return other.target == target; });
            if (same != burns.end()) {
                *same = burn;
            } else {
                burns.push_back(burn);
            }
        }
        if (took != nullptr) {
            *took = landed;
        }
        return true;
    }
    namespace {
        // Where the strike of a spell meets a body: its middle.
        glm::dvec3 middleOf(const glm::dvec3& feet, float height) { return feet + glm::dvec3(0.0, height * 0.5f, 0.0); }
    }
    void Server::spellArea(Player& caster, int spell, float damage, const glm::dvec3& at, uint32_t skip, bool peaceful) {
        const float reach = Sorcery::spell(spell).radius;
        // Who is within reach (from the middle of the body), and how far: the strikes come after, as they may move them.
        std::vector<std::pair<uint32_t, float>> within;
        if (!peaceful) {
            for (const auto& entry : players) {
                const Tomulo::GameObject* body = entry.first != caster.id && entry.first != skip ? scene.findById(entry.first) : nullptr;
                const float distance = body != nullptr ? glm::distance(middleOf(body->transform.position, Tomulo::World::PlayerHeight), at) : 1.0e9f;
                if (distance <= reach + Tomulo::World::PlayerRadius) {
                    within.push_back({entry.first, distance});
                }
            }
        }
        for (const Tomulo::Chickens::Chicken& animal : flock.all()) {
            const float distance = glm::distance(middleOf(animal.position, Tomulo::Chickens::bodyHeight(animal.species)), at) - Tomulo::Chickens::bodyRadius(animal.species);
            if (!animal.dead && animal.id != skip && distance <= reach) {
                within.push_back({animal.id, distance});
            }
        }
        for (const ClusterLink& link : links) {
            for (const Net::ChickenEntry& animal : link.animals) {
                const float distance = glm::distance(middleOf(animal.position, Tomulo::Chickens::bodyHeight(animal.species)), at) - Tomulo::Chickens::bodyRadius(animal.species);
                if (animal.state != Net::ChickenState::Dead && animal.id != skip && distance <= reach) {
                    within.push_back({animal.id, distance});
                }
            }
        }
        double xp = 0.0;
        for (const auto& [target, distance] : within) {
            const float share = 1.0f - (1.0f - Sorcery::EdgeShare) * std::clamp(distance / std::max(reach, 0.1f), 0.0f, 1.0f);
            float took = 0.0f;
            if (spellHit(caster, spell, damage * share, at, target, &took)) {
                xp += took;
            }
        }
        grantXp(caster, Skills::Magic, xp * Skills::MagicXpPerDamage);
    }
    void Server::spellChain(Player& caster, int spell, float damage, glm::dvec3 at, uint32_t first, bool peaceful) {
        const Sorcery::Spell& cast = Sorcery::spell(spell);
        std::vector<uint32_t> struck{first};
        auto taken = [&](uint32_t id) { return id == caster.id || std::find(struck.begin(), struck.end(), id) != struck.end(); };
        double xp = 0.0;
        for (int jump = 0; jump < cast.jumps; jump++) {
            damage *= Sorcery::ChainShare;
            // The nearest not struck yet.
            uint32_t next = 0;
            glm::dvec3 nextAt(0.0);
            float nearest = cast.radius;
            auto consider = [&](uint32_t id, const glm::dvec3& middle) {
                const float distance = glm::distance(middle, at);
                if (!taken(id) && distance <= nearest) {
                    nearest = distance;
                    next = id;
                    nextAt = middle;
                }
            };
            if (!peaceful) {
                for (const auto& entry : players) {
                    if (const Tomulo::GameObject* body = scene.findById(entry.first); body != nullptr && entry.second.health > 0.0f) {
                        consider(entry.first, middleOf(body->transform.position, Tomulo::World::PlayerHeight));
                    }
                }
            }
            for (const Tomulo::Chickens::Chicken& animal : flock.all()) {
                if (!animal.dead) {
                    consider(animal.id, middleOf(animal.position, Tomulo::Chickens::bodyHeight(animal.species)));
                }
            }
            for (const ClusterLink& link : links) {
                for (const Net::ChickenEntry& animal : link.animals) {
                    if (animal.state != Net::ChickenState::Dead) {
                        consider(animal.id, middleOf(animal.position, Tomulo::Chickens::bodyHeight(animal.species)));
                    }
                }
            }
            if (next == 0) {
                break;
            }
            sendSpellEffect(caster.id, spell, Net::SpellEffectMessage::Burst, nextAt, at);
            float took = 0.0f;
            if (spellHit(caster, spell, damage, at, next, &took)) {
                xp += took;
            }
            struck.push_back(next);
            at = nextAt;
        }
        grantXp(caster, Skills::Magic, xp * Skills::MagicXpPerDamage);
    }
    void Server::stepBurns() {
        const double now = steadySeconds();
        for (auto it = burns.begin(); it != burns.end();) {
            Burn& burn = *it;
            if (now < burn.next) {
                ++it;
                continue;
            }
            burn.next += Sorcery::BurnTickSeconds;
            burn.ticks--;
            auto caster = players.find(burn.caster);
            const Tomulo::GameObject* casterBody = caster != players.end() ? scene.findById(burn.caster) : nullptr;
            const uint8_t splat = splatKind(true, static_cast<uint8_t>(burn.spell + 1));
            float took = 0.0f;
            bool out = false;
            auto victim = players.find(burn.target);
            Tomulo::GameObject* body = victim != players.end() ? scene.findById(burn.target) : nullptr;
            if (body != nullptr && !victim->second.remote()) {
                Player& burning = victim->second;
                // Out in a parcel (nobody fights there) or dead.
                if (burning.health <= 0.0f || parcelMap.safe(body->transform.position.x, body->transform.position.z)) {
                    out = true;
                } else {
                    // As the strike did: the caster's Sorcery against the Defence, the armour taking its share.
                    const float armour = Combat::protection(Combat::wornArmour(burning.inventory));
                    const float taken = burn.perTick * Skills::hitShare(burn.attack, burning.effectiveLevel(Skills::Defence)) * (1.0f - armour);
                    const float left = std::clamp(burning.health - burning.hitDamage, 0.0f, taken);
                    sendSplat(burning.id, body->transform.position + glm::dvec3(0.0f, Tomulo::World::PlayerHeight * 0.75f, 0.0f), left, splat);
                    burning.hitDamage += taken;
                    burning.lastHurt = now;
                    if (caster != players.end()) {
                        burning.hitBy = caster->second.name;
                        burning.hitByAnimal = false;
                    }
                    took = left / Skills::combatScale(burn.attack);
                }
            } else if (Tomulo::Chickens::Chicken* animal = flock.find(burn.target); animal != nullptr && !animal->dead) {
                took = strikeAnimal(*animal, burn.perTick, burn.attack, {burn.caster, casterBody != nullptr ? casterBody->transform.position : animal->position}, true,
                                    nullptr, splat);
            } else {
                out = true;
            }
            if (caster != players.end() && took > 0.0f) {
                grantXp(caster->second, Skills::Magic, took * Skills::MagicXpPerDamage);
            }
            if (out || burn.ticks <= 0) {
                it = burns.erase(it);
            } else {
                ++it;
            }
        }
    }
    namespace {
        // Where along the segment a to b (0 to 1) it comes nearest the upright segment from low to high (the same x and z),
        // and how near: for an arrow meeting a body.
        float nearestToUpright(const glm::dvec3& a, const glm::dvec3& b, const glm::dvec3& lowest, float height, float& distance) {
            float best = 0.0f;
            distance = 1.0e9f;
            // (From a: small numbers.)
            const glm::vec3 step(b - a);
            const glm::vec3 low(lowest - a);
            // A few samples along the step are plenty: it is under a meter at the speed of an arrow and a tick.
            constexpr int Samples = 8;
            for (int i = 0; i <= Samples; i++) {
                const float t = static_cast<float>(i) / Samples;
                const glm::vec3 p = step * t;
                const float y = std::clamp(p.y, low.y, low.y + height);
                const float d = glm::length(p - glm::vec3(low.x, y, low.z));
                if (d < distance) {
                    distance = d;
                    best = t;
                }
            }
            return best;
        }
    }
    void Server::stepArrows(float deltaTime) {
        if (arrows.empty()) {
            return;
        }
        const double now = steadySeconds();
        // (The world's boxes, asked for once an arrow flies: a list of every box there is, not copied.)
        const std::vector<Tomulo::World::Box>* boxes = nullptr;
        for (auto it = arrows.begin(); it != arrows.end();) {
            FlyingArrow& arrow = *it;
            if (arrow.stuck) {
                // Picked up by a player walking over it (when the bag has room), or gone when its time is up.
                bool gone = now > arrow.stuckUntil;
                for (auto& entry : players) {
                    const Tomulo::GameObject* body = gone || entry.second.bot ? nullptr : scene.findById(entry.first);
                    if (body == nullptr) {
                        continue;
                    }
                    const glm::vec3 to(arrow.position - body->transform.position);
                    if (glm::length(glm::vec2(to.x, to.z)) < Combat::ArrowPickupReach && to.y > -0.8f && to.y < Tomulo::World::PlayerHeight + 0.3f
                        && entry.second.inventory.roomFor(Combat::arrowItem(arrow.arrowTier)) > 0) {
                        entry.second.inventory.loot[static_cast<size_t>(Terrain::lootOf(Combat::arrowItem(arrow.arrowTier)))] += 1;
                        world.setInventory(entry.second.name, entry.second.inventory);
                        sendInventory(entry.second);
                        gone = true;
                        break;
                    }
                }
                if (gone) {
                    sendNear(arrow.position, Net::encode(arrowMessage(arrow, Net::ArrowMessage::Gone)));
                    it = arrows.erase(it);
                } else {
                    ++it;
                }
                continue;
            }
            if (boxes == nullptr) {
                boxes = &currentColliders();
            }
            const glm::dvec3 from = arrow.position;
            glm::dvec3 to = from;
            glm::vec3 velocity = arrow.velocity;
            if (arrow.spell != 0) {
                // A bolt flies straight.
                to = from + glm::dvec3(velocity * deltaTime);
            } else {
                Combat::stepArrow(to, velocity, deltaTime);
            }
            arrow.age += deltaTime;
            const glm::vec3 step(to - from);
            const float length = glm::length(step);
            if (arrow.age > (arrow.spell != 0 ? Sorcery::BoltFlightSeconds : Combat::ArrowFlightSeconds) || to.y < Tomulo::Terrain::OriginY || length < 1e-5f) {
                // A Burst spell bursts where its flight ends.
                auto shooter = players.find(arrow.shooter);
                if (arrow.spell != 0 && Sorcery::spell(arrow.spell - 1).kind == Sorcery::Burst && shooter != players.end()) {
                    sendSpellEffect(arrow.shooter, arrow.spell - 1, Net::SpellEffectMessage::Burst, arrow.position);
                    spellArea(shooter->second, arrow.spell - 1, arrow.damage, arrow.position, 0, arrow.peaceful);
                }
                sendNear(arrow.position, Net::encode(arrowMessage(arrow, Net::ArrowMessage::Gone)));
                it = arrows.erase(it);
                continue;
            }
            const glm::vec3 direction = step / length;
            // The nearest thing along this step (a share of it): the ground, a tree, a placed piece, a player, an animal.
            float nearest = 1.0f;
            int what = 0;  // 0 nothing, 1 sticks, 2 a player, 3 an animal
            uint32_t victim = 0;
            {
                glm::dvec3 point;
                glm::vec3 normal;
                float distance = 0.0f;
                if (terrain.raycast(from, direction, length, point, normal, distance) && distance / length < nearest) {
                    nearest = distance / length;
                    what = 1;
                }
                Terrain::Trees::Tree tree;
                if (Terrain::Trees::raycast(terrain, from, direction, length, tree, distance) && distance / length < nearest) {
                    nearest = distance / length;
                    what = 1;
                }
                if (Tomulo::World::raycastBoxes(*boxes, from, direction, length, distance) && distance / length < nearest) {
                    nearest = distance / length;
                    what = 1;
                }
            }
            for (const auto& entry : players) {
                const Tomulo::GameObject* body = entry.first != arrow.shooter ? scene.findById(entry.first) : nullptr;
                if (body == nullptr) {
                    continue;
                }
                float distance = 0.0f;
                const float t = nearestToUpright(from, to, body->transform.position + glm::dvec3(0.0f, 0.1f, 0.0f), Tomulo::World::PlayerHeight - 0.15f, distance);
                if (distance < Tomulo::World::PlayerRadius + 0.08f && t < nearest) {
                    nearest = t;
                    what = 2;
                    victim = entry.first;
                }
            }
            for (const Tomulo::Chickens::Chicken& animal : flock.all()) {
                if (animal.dead) {
                    continue;
                }
                float distance = 0.0f;
                const float height = Tomulo::Chickens::bodyHeight(animal.species);
                const float t = nearestToUpright(from, to, animal.position + glm::dvec3(0.0f, height * 0.15f, 0.0f), height * 0.7f, distance);
                if (distance < Tomulo::Chickens::arrowRadius(animal) && t < nearest) {
                    nearest = t;
                    what = 3;
                    victim = animal.id;
                }
            }
            // The other servers' animals as they told them.
            for (const ClusterLink& link : links) {
                for (const Tomulo::Chickens::Chicken& animal : link.animalBodies) {
                    if (animal.dead) {
                        continue;
                    }
                    float distance = 0.0f;
                    const float height = Tomulo::Chickens::bodyHeight(animal.species);
                    const float t = nearestToUpright(from, to, animal.position + glm::dvec3(0.0f, height * 0.15f, 0.0f), height * 0.7f, distance);
                    if (distance < Tomulo::Chickens::arrowRadius(animal) && t < nearest) {
                        nearest = t;
                        what = 3;
                        victim = animal.id;
                    }
                }
            }
            if (what == 0) {
                arrow.position = to;
                arrow.velocity = velocity;
                ++it;
                continue;
            }
            arrow.position = from + glm::dvec3(step * nearest);
            arrow.velocity = velocity;
            auto shooter = players.find(arrow.shooter);
            const glm::dvec3 cameFrom = arrow.position - glm::dvec3(direction * 2.0f);
            if (arrow.spell != 0) {
                // A spell's bolt: its strike (with its chill or burn), then a chain's leaps on or a burst's blast around. It
                // is gone on the ground, a tree or a placed piece too (a Burst bursts there).
                const int spell = arrow.spell - 1;
                const Sorcery::Kind kind = Sorcery::spell(spell).kind;
                if (shooter != players.end()) {
                    spellFire(shooter->second, spell, arrow.position);
                    float took = 0.0f;
                    const bool landed = what != 1 && (what != 2 || !arrow.peaceful) && spellHit(shooter->second, spell, arrow.damage, cameFrom, victim, &took);
                    if (landed) {
                        grantXp(shooter->second, Skills::Magic, took * Skills::MagicXpPerDamage);
                        if (what == 2) {
                            std::cout << "[server] " << shooter->second.name << "'s " << Sorcery::spellName(spell) << " hit " << players.find(victim)->second.name << std::endl;
                        }
                    }
                    if (kind == Sorcery::Burst) {
                        sendSpellEffect(arrow.shooter, spell, Net::SpellEffectMessage::Burst, arrow.position);
                        spellArea(shooter->second, spell, arrow.damage, arrow.position, landed ? victim : 0, arrow.peaceful);
                    } else if (kind == Sorcery::Chain && landed) {
                        spellChain(shooter->second, spell, arrow.damage, arrow.position, victim, arrow.peaceful);
                    }
                }
                sendNear(arrow.position, Net::encode(arrowMessage(arrow, what == 1 ? Net::ArrowMessage::Gone : Net::ArrowMessage::Struck)));
                it = arrows.erase(it);
                continue;
            }
            // What it trains, and the level it strikes with: Sorcery for a bolt, Archery for an arrow.
            const Skills::Skill skill = arrow.spell != 0 ? Skills::Magic : Skills::Ranged;
            const float xpPerDamage = arrow.spell != 0 ? Skills::MagicXpPerDamage : Skills::RangedXpPerDamage;
            if (what == 1) {
                arrow.stuck = true;
                arrow.stuckUntil = now + Combat::ArrowStuckSeconds;
                sendNear(arrow.position, Net::encode(arrowMessage(arrow, Net::ArrowMessage::Stuck)));
                ++it;
                continue;
            }
            if (what == 2) {
                auto target = players.find(victim);
                Tomulo::GameObject* body = scene.findById(victim);
                if (target != players.end() && body != nullptr && shooter != players.end() && !arrow.peaceful) {
                    float took = 0.0f;
                    if (strikePlayer(shooter->second, cameFrom, target->second, *body, arrow.damage, arrow.throwSpeed, shooter->second.attackLevel(skill), true,
                                     &took, arrow.spell)) {
                        grantXp(shooter->second, skill, took * xpPerDamage);
                    }
                    std::cout << "[server] " << shooter->second.name << (arrow.spell != 0 ? "'s spell hit " : "'s arrow hit ") << target->second.name << std::endl;
                }
            } else if (Tomulo::Chickens::Chicken* animal = flock.find(victim)) {
                // (A shooter gone meanwhile shoots as a level 1.)
                const int attack = shooter != players.end() ? shooter->second.attackLevel(skill) : Skills::effectiveLevel(1, 0);
                bool killed = false;
                const float took = strikeAnimal(*animal, arrow.damage, attack, {arrow.shooter, cameFrom}, true, &killed, arrow.spell);
                if (shooter != players.end()) {
                    grantXp(shooter->second, skill, took * xpPerDamage);
                    if (killed) {
                        std::cout << "[server] " << shooter->second.name << (arrow.spell != 0 ? " killed an animal with a spell" : " shot an animal") << std::endl;
                    }
                }
            } else if (shooter != players.end() && remoteAnimal(victim) != nullptr) {
                const float took = hitRemoteAnimal(shooter->second, victim, cameFrom, arrow.damage, shooter->second.attackLevel(skill), true);
                grantXp(shooter->second, skill, took * xpPerDamage);
            }
            sendNear(arrow.position, Net::encode(arrowMessage(arrow, Net::ArrowMessage::Struck)));
            it = arrows.erase(it);
        }
    }
    void Server::handleSkill(Player& player, const Net::SkillRequestMessage& request) {
        // Attacking anything ends a sanctuary potion.
        endPotion(player, Herblore::SanctuaryPotion);
        Tomulo::GameObject* self = scene.findById(player.id);
        const uint8_t weapon = wieldedWeapon(player, request.weapon);
        if (self == nullptr || weapon < Net::FirstSword || weapon >= Net::WeaponCount || player.boatWood >= 0 || player.passengerOf != 0 || player.seat != 0
            || player.blocking) {
            return;
        }
        const double now = steadySeconds();
        const int skill = request.skill;
        // (A little early is allowed: the packets arrive in bunches.)
        if (now < player.skillReady[skill] - 0.3) {
            return;
        }
        player.skillReady[skill] = now + Combat::skillCooldown(skill);
        player.lastStrike = now;
        player.combatStyle = request.style;
        // (Any kind of weapon strikes as a sword of its material here: the skills' cooldowns, not the weapon's pace, set
        // how often they land.)
        const float damage = meleeBlow(player, Net::swordOf(weapon)) * Combat::skillDamage(skill);
        const int attack = player.effectiveLevel(Skills::Attack);
        float took = 0.0f;
        const float reach = Combat::skillReach(skill);
        const float yaw = glm::radians(request.yaw);
        const glm::vec3 look(std::cos(yaw), 0.0f, std::sin(yaw));
        const glm::dvec3 from = self->transform.position;
        // Who it may hit: within reach, and for all but the whirlwind ahead of the player.
        auto inReach = [&](const glm::dvec3& at, float bulk = 0.0f) {
            glm::vec3 to(at.x - from.x, 0.0f, at.z - from.z);
            const float distance = glm::length(to) - bulk;
            if (distance > reach + 0.6f || std::fabs(at.y - from.y) > 2.0f + bulk) {
                return -1.0f;
            }
            if (skill != Combat::Whirlwind && distance > 0.3f && glm::dot(to / distance, look) < std::cos(glm::radians(Combat::AheadAngle))) {
                return -1.0f;
            }
            return distance;
        };
        int hits = 0;
        if (skill == Combat::Guard) {
            player.guardUntil = now + Combat::GuardSeconds;
        } else {
            if (skill == Combat::Lunge) {
                // Carried forward (the shove of a hit, the other way).
                player.push = look * Combat::LungeSpeed;
                player.verticalSpeed = std::max(player.verticalSpeed, 1.5f);
            }
            // The whirlwind strikes all around; the others the nearest one ahead.
            const bool all = skill == Combat::Whirlwind;
            float nearest = 1.0e9f;
            Player* nearestPlayer = nullptr;
            Tomulo::GameObject* nearestBody = nullptr;
            Tomulo::Chickens::Chicken* nearestAnimal = nullptr;
            for (auto& entry : players) {
                Tomulo::GameObject* body = entry.first != player.id ? scene.findById(entry.first) : nullptr;
                const float distance = body != nullptr ? inReach(body->transform.position) : -1.0f;
                if (distance < 0.0f) {
                    continue;
                }
                if (all) {
                    if (strikePlayer(player, from, entry.second, *body, damage, Combat::skillThrow(skill), attack, false, &took)) {
                        hits++;
                        grantMeleeXp(player, took * Skills::MeleeXpPerDamage);
                    }
                } else if (distance < nearest) {
                    nearest = distance;
                    nearestPlayer = &entry.second;
                    nearestBody = body;
                    nearestAnimal = nullptr;
                }
            }
            for (const Tomulo::Chickens::Chicken& animal : flock.all()) {
                const float bulk = Net::isBoss(animal.species) ? Tomulo::Chickens::bodyRadius(animal.species) : 0.0f;
                const float distance = animal.dead || Tomulo::Chickens::flying(animal) ? -1.0f : inReach(animal.position, bulk);
                if (distance < 0.0f) {
                    continue;
                }
                Tomulo::Chickens::Chicken* found = flock.find(animal.id);
                if (all) {
                    hits++;
                    grantMeleeXp(player, strikeAnimal(*found, damage, attack, {player.id, from}, false, nullptr, 0, Combat::skillThrow(skill)) * Skills::MeleeXpPerDamage);
                } else if (distance < nearest) {
                    nearest = distance;
                    nearestPlayer = nullptr;
                    nearestAnimal = found;
                }
            }
            // The other servers' animals in reach (the hit is done by theirs).
            uint32_t nearestRemote = 0;
            for (const ClusterLink& link : links) {
                for (const Net::ChickenEntry& animal : link.animals) {
                    const bool boss = Net::isBoss(animal.species);
                    const float bulk = boss ? Tomulo::Chickens::bodyRadius(animal.species) : 0.0f;
                    const bool down = animal.state == Net::ChickenState::Dead || (!boss && animal.state == Net::ChickenState::Flying);
                    const float distance = down ? -1.0f : inReach(animal.position, bulk);
                    if (distance < 0.0f) {
                        continue;
                    }
                    if (all) {
                        hits++;
                        grantMeleeXp(player, hitRemoteAnimal(player, animal.id, from, damage, attack, false) * Skills::MeleeXpPerDamage);
                    } else if (distance < nearest) {
                        nearest = distance;
                        nearestPlayer = nullptr;
                        nearestAnimal = nullptr;
                        nearestRemote = animal.id;
                    }
                }
            }
            if (nearestPlayer != nullptr) {
                if (strikePlayer(player, from, *nearestPlayer, *nearestBody, damage, Combat::skillThrow(skill), attack, false, &took)) {
                    hits++;
                    grantMeleeXp(player, took * Skills::MeleeXpPerDamage);
                }
            } else if (nearestAnimal != nullptr) {
                hits++;
                grantMeleeXp(player, strikeAnimal(*nearestAnimal, damage, attack, {player.id, from}, false, nullptr, 0, Combat::skillThrow(skill)) * Skills::MeleeXpPerDamage);
            } else if (nearestRemote != 0) {
                hits++;
                grantMeleeXp(player, hitRemoteAnimal(player, nearestRemote, from, damage, attack, false) * Skills::MeleeXpPerDamage);
            }
        }
        std::cout << "[server] " << player.name << " used " << Combat::skillName(skill) << " (" << hits << " hit)" << std::endl;
        // Everyone near sees it (and the user's cooldown starts with it).
        Net::SkillMessage message;
        message.id = player.id;
        message.skill = static_cast<uint8_t>(skill);
        showNear(from, Net::ChatRange * 2.0f, Net::encode(message));
    }

    void Server::sendInventory(const Player& player) {
        if (player.peer == nullptr) {
            return;
        }
        Net::InventoryMessage message;
        message.inventory = player.inventory;
        send(player.peer, Net::encode(message), Net::ReliableChannel, true);
    }
    void Server::sendExperience(const Player& player) {
        if (player.peer == nullptr) {
            return;
        }
        for (size_t i = 0; i < Skills::Count; i++) {
            Net::ExperienceMessage message;
            message.skill = static_cast<uint8_t>(i);
            message.xp = static_cast<uint32_t>(player.experience.xp[i]);
            send(player.peer, Net::encode(message), Net::ReliableChannel, true);
        }
    }
    float Server::meleeBlow(const Player& player, uint8_t weapon) const {
        // (A gem's necklace worn makes it strike harder: Jewellery::blowBonus.)
        return Net::weaponDamage(weapon) * Skills::damageFactor(player.effectiveLevel(Skills::Strength)) * (1.0f + Jewellery::blowBonus(player.inventory));
    }
    float Server::meleeThrow(const Player& player, uint8_t weapon) const {
        // (Thrown as by a sword of the same material, times the weapon's own: a warhammer far, a dagger hardly.)
        return (5.0f + 20.0f * meleeBlow(player, Net::swordOf(weapon))) * Net::weaponThrow(weapon);
    }
    float Server::strikeAnimal(Tomulo::Chickens::Chicken& animal, float damage, int attack, const Tomulo::Chickens::Target& by, bool arrow, bool* killed, uint8_t spell,
                               float throwSpeed) {
        // A tagged animal (Game/breeding.hpp) is hurt by no player, its owner neither.
        if (Tomulo::Chickens::tagged(animal)) {
            if (killed != nullptr) {
                *killed = false;
            }
            auto striker = players.find(by.id);
            if (striker != players.end() && steadySeconds() - striker->second.lastPetWarning > 5.0) {
                striker->second.lastPetWarning = steadySeconds();
                tellPlayer(striker->second, striker->second.name == animal.tag.owner ? animal.tag.name + " is your tagged animal: it cannot be hurt"
                                                                                       : animal.tag.name + " is " + animal.tag.owner + "'s tagged animal: it cannot be hurt");
            }
            return 0.0f;
        }
        const float before = std::max(animal.health, 0.0f);
        // (The owl's feathers soften an arrow, Flock::hit, not a spell: a spell's bolt is no arrow to them.)
        const bool shot = arrow && !(animal.species == Net::Species::MajesticOwl && spell != 0);
        // (The animals following the player go for the one it struck: Flock::defend.)
        if (!by.remote) {
            flock.struckByPlayer(by.id, animal.id);
        }
        const bool died = flock.hit(animal, damage * Combat::damageRoll(damageRandom) * Skills::hitShare(attack, Skills::effectiveLevel(Net::defenceLevel(animal.species), 1)), by, shot);
        if (killed != nullptr) {
            *killed = died;
        }
        if (died) {
            questKilled(by.id, animal.species, animal.position);
        }
        const float took = before - std::max(animal.health, 0.0f);
        // A blow that hurt throws it back (not one that killed it: it drops where it stood).
        if (took > 0.0f && !died && throwSpeed > 0.0f) {
            flock.shove(animal, by.position, throwSpeed);
        }
        sendSplat(animal.id, animal.position + glm::dvec3(0.0f, Tomulo::Chickens::bodyHeight(animal.species) * 0.75f, 0.0f), took, splatKind(arrow, spell));
        return took / Skills::combatScale(Skills::effectiveLevel(Net::combatLevel(animal.species), 1));
    }
    void Server::sendSplat(uint32_t target, const glm::dvec3& position, float health, uint8_t kind) {
        Net::HitSplatMessage message;
        message.target = target;
        message.position = position;
        message.kind = kind;
        message.amount = static_cast<uint16_t>(std::clamp(static_cast<int>(std::lround(Skills::hitpoints(std::max(health, 0.0f)))), 0, 65535));
        sendNear(position, Net::encode(message));
    }
    void Server::grantMeleeXp(Player& player, double amount) {
        switch (player.combatStyle) {
            case Combat::Aggressive: grantXp(player, Skills::Strength, amount); break;
            case Combat::Defensive: grantXp(player, Skills::Defence, amount); break;
            case Combat::Controlled:
                grantXp(player, Skills::Attack, amount / 3.0);
                grantXp(player, Skills::Strength, amount / 3.0);
                grantXp(player, Skills::Defence, amount / 3.0);
                break;
            default: grantXp(player, Skills::Attack, amount); break;
        }
    }
    void Server::grantXp(Player& player, Skills::Skill skill, double amount) {
        // A hit that trains a combat skill trains Hitpoints too, a third as much (Skills::HitpointsShare).
        if (Skills::combatSkill(skill)) {
            grantXp(player, Skills::Hitpoints, amount * Skills::HitpointsShare);
        }
        const int before = player.experience.level(skill);
        // Whole xp only, the rest kept for the next time (Skills::add would round it away, or up).
        double& carry = player.xpCarry[static_cast<size_t>(skill)];
        carry += std::max(amount, 0.0);
        const double whole = std::floor(carry);
        carry -= whole;
        if (whole < 1.0) {
            return;
        }
        int newLevel = 0;
        const Skills::Experience was = player.experience;
        const bool leveled = Skills::add(player.experience, skill, whole, newLevel);
        world.setExperience(player.name, player.experience);
        if (leveled) {
            noteProtectionLevels(player, was);
            refreshCombatLevel(player);
        }
        if (leveled && skill == Skills::Hitpoints && player.health > 0.0f) {
            // A Hitpoints level is a hit point more at once (as in OSRS), on top of the whole that grew with it.
            player.health = std::min(player.maxHealth(), player.health + static_cast<float>(newLevel - before) / Skills::HealthUnit);
            sendVitals(player, 0);
            player.sentHealth = player.healthByte();
        }
        if (player.peer == nullptr) {
            return;
        }
        Net::ExperienceMessage message;
        message.skill = static_cast<uint8_t>(skill);
        message.xp = static_cast<uint32_t>(player.experience.xp[static_cast<size_t>(skill)]);
        send(player.peer, Net::encode(message), Net::ReliableChannel, true);
        if (leveled) {
            std::cout << "[server] " << player.name << " reached " << Skills::name(skill) << " level " << newLevel << std::endl;
            Net::ChatMessage chat;
            chat.name = "Skills";
            chat.text = "Congratulations, you've just advanced to level " + std::to_string(newLevel) + " " + Skills::name(skill) + "!";
            send(player.peer, Net::encode(chat, Net::MessageType::Chat), Net::ReliableChannel, true);
        }
    }

    Server::Trade* Server::findTrade(uint32_t playerId) {
        for (Trade& trade : trades) {
            if (trade.a == playerId || trade.b == playerId) {
                return &trade;
            }
        }
        return nullptr;
    }

    void Server::sendTradeState(const Trade& trade, uint32_t playerId, uint8_t event) {
        auto me = players.find(playerId);
        if (me == players.end() || me->second.peer == nullptr) {
            return;
        }
        const int side = trade.a == playerId ? 0 : 1;
        const uint32_t partnerId = side == 0 ? trade.b : trade.a;
        auto partner = players.find(partnerId);
        Net::TradeStateMessage message;
        message.event = event;
        message.partner = partnerId;
        message.partnerName = partner != players.end() ? partner->second.name : std::string();
        if (!trade.open) {
            message.state = side == 0 ? Net::TradeStateMessage::InviteSent : Net::TradeStateMessage::InvitedByPartner;
        } else {
            message.state = Net::TradeStateMessage::Open;
            message.youConfirmed = trade.confirmed[side];
            message.partnerConfirmed = trade.confirmed[1 - side];
            for (const auto& entry : trade.offer[side]) {
                message.yourOffer.push_back({entry.first, entry.second});
            }
            for (const auto& entry : trade.offer[1 - side]) {
                message.partnerOffer.push_back({entry.first, entry.second});
            }
            // What the sculptures the partner offers are, so the window can show them.
            sendStatueTo(me->second, Net::StatueInfoMessage::InPartnerOffer, Net::StatueInfoMessage::ClearAll, nullptr);
            const std::map<int, Sculpt::Carried>* theirs = partner != players.end() ? world.statuesOf(partner->second.name) : nullptr;
            for (const auto& entry : trade.offer[1 - side]) {
                if (theirs == nullptr || !Terrain::isStatueItem(entry.first)) {
                    continue;
                }
                auto found = theirs->find(entry.first - Terrain::StatueItemBase);
                if (found != theirs->end()) {
                    sendStatueTo(me->second, Net::StatueInfoMessage::InPartnerOffer, found->first, &found->second);
                }
            }
        }
        send(me->second.peer, Net::encode(message), Net::ReliableChannel, true);
    }

    void Server::endTrade(uint32_t playerId, uint8_t eventForOther, uint8_t eventForPlayer) {
        for (auto it = trades.begin(); it != trades.end(); ++it) {
            if (it->a != playerId && it->b != playerId) {
                continue;
            }
            const uint32_t other = it->a == playerId ? it->b : it->a;
            trades.erase(it);
            Net::TradeStateMessage none;
            none.event = eventForPlayer;
            auto me = players.find(playerId);
            if (me != players.end() && me->second.peer != nullptr) {
                send(me->second.peer, Net::encode(none), Net::ReliableChannel, true);
            }
            none.event = eventForOther;
            auto them = players.find(other);
            if (them != players.end() && them->second.peer != nullptr) {
                send(them->second.peer, Net::encode(none), Net::ReliableChannel, true);
            }
            return;
        }
    }

    // How much a player holds of an offered kind, in items (a part used item counts as one).
    static uint32_t heldItems(const Terrain::Inventory& inventory, Terrain::ItemKind kind) {
        return inventory.items(kind);
    }
    // Takes `items` of a kind out of an inventory; false if it holds less. A part used item goes first (what is left of
    // a stack never grows from this), so what moves is exactly the units that are there.
    static bool takeItems(Terrain::Inventory& inventory, Terrain::ItemKind kind, uint32_t items, uint32_t& unitsTaken) {
        if (Terrain::isChisel(kind) || Terrain::isTieredPickaxe(kind) || Terrain::isTieredAxe(kind) || Terrain::isBucket(kind) || Terrain::isLeveller(kind) || Terrain::isTool(kind)) {
            uint32_t& count = Terrain::isChisel(kind) ? inventory.chisels[static_cast<size_t>(Terrain::chiselTierOf(kind))]
                : Terrain::isTieredPickaxe(kind) ? inventory.pickaxeTiers[static_cast<size_t>(kind - Terrain::PickaxeTierBase)]
                : Terrain::isTieredAxe(kind) ? inventory.axeTiers[static_cast<size_t>(kind - Terrain::AxeTierBase)]
                : Terrain::isBucket(kind) ? inventory.buckets[static_cast<size_t>(kind - Terrain::BucketItemBase)]
                : Terrain::isLeveller(kind) ? inventory.levellers
                : inventory.tools[static_cast<size_t>(kind - Terrain::toolItem(0))];
            if (count < items) return false;
            count -= items;
            unitsTaken = items;
            return true;
        }
        if (Terrain::isMaterialItem(kind)) {
            const uint8_t material = Terrain::itemMaterial(kind);
            if (items > inventory.items(kind)) return false;
            unitsTaken = std::min<uint32_t>(items * Terrain::itemUnits(material), inventory.units[material]);
            inventory.units[material] -= unitsTaken;
            return true;
        }
        if (!Terrain::isWoodItem(kind)) return false;
        uint32_t& pieces = inventory.woods[static_cast<size_t>(Terrain::woodOfItem(kind))];
        if (pieces < items) return false;
        pieces -= items;
        unitsTaken = items;
        return true;
    }
    static bool giveUnits(Terrain::Inventory& inventory, Terrain::ItemKind kind, uint32_t units) {
        if (units > inventory.roomFor(kind)) return false;
        if (Terrain::isChisel(kind)) {
            inventory.chisels[static_cast<size_t>(Terrain::chiselTierOf(kind))] += units;
        } else if (Terrain::isTieredPickaxe(kind)) {
            inventory.pickaxeTiers[static_cast<size_t>(kind - Terrain::PickaxeTierBase)] += units;
        } else if (Terrain::isTieredAxe(kind)) {
            inventory.axeTiers[static_cast<size_t>(kind - Terrain::AxeTierBase)] += units;
        } else if (Terrain::isBucket(kind)) {
            inventory.buckets[static_cast<size_t>(kind - Terrain::BucketItemBase)] += units;
        } else if (Terrain::isLeveller(kind)) {
            inventory.levellers += units;
        } else if (Terrain::isTool(kind)) {
            inventory.tools[static_cast<size_t>(kind - Terrain::toolItem(0))] += units;
        } else if (Terrain::isWoodItem(kind)) {
            inventory.woods[static_cast<size_t>(Terrain::woodOfItem(kind))] += units;
        } else if (Terrain::isMaterialItem(kind)) {
            inventory.units[Terrain::itemMaterial(kind)] += units;
        } else {
            return false;
        }
        return true;
    }
    // A strike names a tool the player no longer carries: it lands as a fist.
    static uint8_t ownedWeapon(const Terrain::Inventory& inventory, uint8_t weapon) {
        if (weapon == static_cast<uint8_t>(Net::Weapon::Shovel) && inventory.tools[Terrain::ToolShovel] < 1) return static_cast<uint8_t>(Net::Weapon::Fist);
        if (weapon == static_cast<uint8_t>(Net::Weapon::Pickaxe) && Terrain::bestPickaxeTier(inventory) < 0) return static_cast<uint8_t>(Net::Weapon::Fist);
        if (weapon == static_cast<uint8_t>(Net::Weapon::Axe) && Terrain::bestAxeTier(inventory) < 0) return static_cast<uint8_t>(Net::Weapon::Fist);
        if (int type = 0, material = 0; Net::meleeOf(weapon, type, material) && inventory.items(Combat::weaponItem(type, material)) < 1) {
            return static_cast<uint8_t>(Net::Weapon::Fist);
        }
        return weapon < Net::WeaponCount ? weapon : static_cast<uint8_t>(Net::Weapon::Fist);
    }

    uint8_t Server::wieldedWeapon(Player& player, uint8_t weapon) {
        const uint8_t owned = ownedWeapon(player.inventory, weapon);
        int type = 0, material = 0;
        if (!Net::meleeOf(owned, type, material) || player.experience.level(Skills::Attack) >= Combat::weaponLevel(material)) {
            return owned;
        }
        // (Said at most every few seconds: a swing is asked for twice a second.)
        const double now = steadySeconds();
        if (player.peer != nullptr && now >= player.levelNoticeAt) {
            player.levelNoticeAt = now + 4.0;
            Net::ChatMessage chat;
            chat.name = "Melee";
            chat.text = "You need Melee level " + std::to_string(Combat::weaponLevel(material)) + " to wield " + Crafting::kindName(Combat::weaponItem(type, material));
            send(player.peer, Net::encode(chat, Net::MessageType::Chat), Net::ReliableChannel, true);
        }
        return static_cast<uint8_t>(Net::Weapon::Fist);
    }

    bool Server::executeTrade(Trade& trade) {
        auto first = players.find(trade.a);
        auto second = players.find(trade.b);
        if (first == players.end() || second == players.end()) {
            return false;
        }
        Terrain::Inventory bag[2] = {first->second.inventory, second->second.inventory};
        const std::string names[2] = {first->second.name, second->second.name};
        std::map<Terrain::ItemKind, uint32_t> moved[2];
        // Sculptures: each leaves its place in the giver's bag and takes a free place in the other bag (one freed by a
        // sculpture going the other way counts as free). arrive[side]: (the giver's place, the new place) going to side.
        std::vector<std::pair<int, int>> arrive[2];
        for (int side = 0; side < 2; side++) {
            for (const auto& entry : trade.offer[side]) {
                if (entry.second == 0 || !Terrain::isStatueItem(entry.first)) continue;
                const size_t place = static_cast<size_t>(entry.first - Terrain::StatueItemBase);
                if (bag[side].statues[place] == 0) {
                    return false;
                }
                bag[side].statues[place] = 0;
            }
        }
        for (int side = 0; side < 2; side++) {
            for (const auto& entry : trade.offer[side]) {
                if (entry.second == 0 || !Terrain::isStatueItem(entry.first)) continue;
                int free = -1;
                for (int place = 0; place < Terrain::StatueSlots && free < 0; place++) {
                    if (bag[1 - side].statues[static_cast<size_t>(place)] == 0) {
                        free = place;
                    }
                }
                if (free < 0) {
                    return false;
                }
                bag[1 - side].statues[static_cast<size_t>(free)] = 1;
                arrive[1 - side].push_back({entry.first - Terrain::StatueItemBase, free});
            }
        }
        // Everything else offered leaves its owner's bag (so what is not there fails) ...
        for (int side = 0; side < 2; side++) {
            for (const auto& entry : trade.offer[side]) {
                if (entry.second == 0 || Terrain::isStatueItem(entry.first)) continue;
                if (!takeItems(bag[side], entry.first, entry.second, moved[side][entry.first])) {
                    return false;
                }
            }
        }
        // ... and goes into the other bag, which must have the room for it.
        for (int side = 0; side < 2; side++) {
            for (const auto& entry : trade.offer[side]) {
                if (entry.second == 0 || Terrain::isStatueItem(entry.first)) continue;
                if (!giveUnits(bag[1 - side], entry.first, moved[side][entry.first])) {
                    return false;
                }
            }
        }
        for (int side = 0; side < 2; side++) {
            if (bag[side].slotsUsed() > Terrain::CarrySlots) {
                return false;
            }
        }
        // The sculptures change hands: all of them out first, then into their new places.
        std::vector<std::pair<int, Sculpt::Carried>> travelling[2];
        for (int side = 0; side < 2; side++) {
            for (const auto& move : arrive[side]) {
                int place = move.first;
                Sculpt::Carried statue;
                if (world.takeStatue(names[1 - side], place, statue)) {
                    travelling[side].push_back({move.second, statue});
                }
            }
        }
        for (int side = 0; side < 2; side++) {
            for (const auto& entry : travelling[side]) {
                world.putStatue(names[side], entry.first, entry.second);
            }
        }
        first->second.inventory = bag[0];
        second->second.inventory = bag[1];
        if (!arrive[0].empty() || !arrive[1].empty()) {
            sendAllStatues(first->second);
            sendAllStatues(second->second);
        }
        world.setInventory(first->second.name, first->second.inventory);
        world.setInventory(second->second.name, second->second.inventory);
        sendInventory(first->second);
        sendInventory(second->second);
        std::cout << "[server] trade done between " << first->second.name << " and " << second->second.name << std::endl;
        return true;
    }

    void Server::handleTrade(Player& player, const Net::TradeRequestMessage& request) {
        Trade* trade = findTrade(player.id);
        Tomulo::GameObject* self = scene.findById(player.id);
        auto tooFar = [&](uint32_t otherId) {
            Tomulo::GameObject* other = scene.findById(otherId);
            return self == nullptr || other == nullptr || glm::distance(self->transform.position, other->transform.position) > TradeRange;
        };
        switch (request.action) {
            case Net::TradeRequestMessage::Invite: {
                auto target = players.find(request.partner);
                if (target == players.end() || target->second.bot || target->second.remote() || target->first == player.id) {
                    break;
                }
                if (trade != nullptr || findTrade(target->first) != nullptr) {
                    Net::TradeStateMessage busy;
                    busy.event = Net::TradeStateMessage::EventBusy;
                    if (trade == nullptr) send(player.peer, Net::encode(busy), Net::ReliableChannel, true);
                    break;
                }
                if (tooFar(target->first)) {
                    Net::TradeStateMessage distant;
                    distant.event = Net::TradeStateMessage::EventTooFar;
                    send(player.peer, Net::encode(distant), Net::ReliableChannel, true);
                    break;
                }
                Trade made;
                made.a = player.id;
                made.b = target->first;
                trades.push_back(made);
                sendTradeState(trades.back(), made.a, Net::TradeStateMessage::EventNone);
                sendTradeState(trades.back(), made.b, Net::TradeStateMessage::EventNone);
                break;
            }
            case Net::TradeRequestMessage::Accept: {
                if (trade == nullptr || trade->open || trade->b != player.id || trade->a != request.partner) {
                    break;
                }
                if (tooFar(trade->a)) {
                    endTrade(player.id, Net::TradeStateMessage::EventTooFar, Net::TradeStateMessage::EventTooFar);
                    break;
                }
                trade->open = true;
                sendTradeState(*trade, trade->a, Net::TradeStateMessage::EventNone);
                sendTradeState(*trade, trade->b, Net::TradeStateMessage::EventNone);
                break;
            }
            case Net::TradeRequestMessage::Cancel:
                endTrade(player.id, Net::TradeStateMessage::EventPartnerCancelled, Net::TradeStateMessage::EventNone);
                break;
            case Net::TradeRequestMessage::Offer: {
                if (trade == nullptr || !trade->open) {
                    break;
                }
                const int side = trade->a == player.id ? 0 : 1;
                std::map<Terrain::ItemKind, uint32_t> offer;
                for (const Net::TradeOffer& entry : request.offer) {
                    // Only what is carried right now; the same kind twice counts once (the last).
                    const uint32_t items = std::min(entry.items, heldItems(player.inventory, entry.kind));
                    if (items > 0) {
                        offer[entry.kind] = items;
                    } else {
                        offer.erase(entry.kind);
                    }
                }
                trade->offer[side] = offer;
                trade->confirmed[0] = trade->confirmed[1] = false;
                sendTradeState(*trade, trade->a, Net::TradeStateMessage::EventNone);
                sendTradeState(*trade, trade->b, Net::TradeStateMessage::EventNone);
                break;
            }
            case Net::TradeRequestMessage::Confirm:
            case Net::TradeRequestMessage::Unconfirm: {
                if (trade == nullptr || !trade->open) {
                    break;
                }
                const int side = trade->a == player.id ? 0 : 1;
                trade->confirmed[side] = request.action == Net::TradeRequestMessage::Confirm;
                if (trade->confirmed[0] && trade->confirmed[1]) {
                    if (tooFar(trade->a == player.id ? trade->b : trade->a)) {
                        endTrade(player.id, Net::TradeStateMessage::EventTooFar, Net::TradeStateMessage::EventTooFar);
                    } else if (executeTrade(*trade)) {
                        endTrade(player.id, Net::TradeStateMessage::EventDone, Net::TradeStateMessage::EventDone);
                    } else {
                        // Someone no longer has what they offered, or a bag has no room: nothing moved.
                        endTrade(player.id, Net::TradeStateMessage::EventFailed, Net::TradeStateMessage::EventFailed);
                    }
                    break;
                }
                sendTradeState(*trade, trade->a, Net::TradeStateMessage::EventNone);
                sendTradeState(*trade, trade->b, Net::TradeStateMessage::EventNone);
                break;
            }
            default:
                break;
        }
    }

    bool Server::takeBuildToken(Player& player, double cost) {
        if (player.buildTokens < cost) {
            return false;
        }
        player.buildTokens -= cost;
        return true;
    }
    void Server::reject(Player& player, uint32_t requestId, Building::Result result) {
        std::cout << "[server] rejected request " << requestId << " from " << player.name << ": " << Building::resultText(result) << std::endl;
        if (player.peer != nullptr) {
            Net::RejectedMessage message;
            message.requestId = requestId;
            message.result = static_cast<uint8_t>(result);
            send(player.peer, Net::encode(message), Net::ReliableChannel, true);
        }
    }
    void Server::handlePlace(Player& player, const Net::PlaceRequestMessage& request) {
        // A higher Construction level puts a built wood piece up faster (less of the build budget per piece).
        const bool buildingPiece = Building::pieceItemOf(request.asset) != 0;
        const double placeCost = buildingPiece ? Skills::reductionFactor(player.experience.level(Skills::Construction)) : 1.0;
        if (!takeBuildToken(player, placeCost)) {
            reject(player, request.requestId, Building::Result::RateLimited);
            return;
        }
        const uint32_t cost = Building::woodCostOf(request.asset);
        if (player.inventory.totalWood() < cost) {
            reject(player, request.requestId, Building::Result::NeedWood);
            return;
        }
        // The raid's furnishings are the server's alone, and so are drops (Game/drops.hpp).
        if (request.asset.rfind("raid_", 0) == 0 || Drops::isDrop(request.asset)) {
            reject(player, request.requestId, Building::Result::UnknownAsset);
            return;
        }
        const int lootKind = Building::lootKindOf(request.asset);
        const uint32_t lootCost = Building::lootCostOf(request.asset);
        if (lootKind >= 0 && player.inventory.loot[static_cast<size_t>(lootKind)] < lootCost) {
            reject(player, request.requestId, Building::Result::NeedIngredients);
            return;
        }
        const Terrain::ItemKind pieceItem = Building::pieceItemOf(request.asset);
        if (pieceItem != 0 && player.inventory.items(pieceItem) < 1) {
            reject(player, request.requestId, Building::Result::NeedIngredients);
            return;
        }
        const bool table = request.asset == Crafting::TableAsset;
        if (table && player.inventory.table < 1) {
            reject(player, request.requestId, Building::Result::NeedIngredients);
            return;
        }
        // A sculpture from the bag: "statue:<place>" (or "statue", the first one there is).
        const bool statue = Building::isStatue(request.asset) || Building::statuePlaceOf(request.asset) >= 0;
        int statuePlace = Building::statuePlaceOf(request.asset);
        if (statue) {
            const std::map<int, Sculpt::Carried>* mine = world.statuesOf(player.name);
            if (mine == nullptr || mine->empty() || (statuePlace >= 0 && mine->count(statuePlace) == 0)) {
                reject(player, request.requestId, Building::Result::NothingToPlace);
                return;
            }
            // A blueprint is not put down (a cloning machine makes the sculpture of it): "statue" alone is the first
            // real sculpture carried.
            if (statuePlace < 0) {
                for (const auto& held : *mine) {
                    if (!held.second.blueprint) {
                        statuePlace = held.first;
                        break;
                    }
                }
            }
            if (statuePlace < 0 || mine->at(statuePlace).blueprint) {
                tellPlayer(player, "A blueprint is not put down: take it to a cloning machine with the materials it lists");
                reject(player, request.requestId, Building::Result::NothingToPlace);
                return;
            }
        }
        if (const Building::Asset* asset = Building::findAsset(request.asset)) {
            if (foreignParcel(player, request.position, 0.5f * glm::length(asset->size)) != nullptr) {
                reject(player, request.requestId, Building::Result::ParcelProtected);
                return;
            }
        }
        Building::PlacedObject placed;
        // A statue stands upright: only its turn round the vertical is kept (it swings round that axis like a door).
        const glm::vec3 rotation = statue ? glm::vec3(0.0f, request.rotation.y, 0.0f) : request.rotation;
        Building::Result result = world.place(scene, statue ? std::string(Building::StatueAsset) : request.asset, request.position, rotation, player.name, &placed);
        if (result != Building::Result::Ok) {
            reject(player, request.requestId, result);
            return;
        }
        // Put on a moored ship, it is the ship's: it sails with it (Server::takeShipPieces).
        if (const Building::Asset* putAsset = Building::findAsset(placed.asset); putAsset != nullptr && !Building::isBoat(*putAsset)) {
            if (const Building::PlacedObject* ship = world.shipAt(placed.position)) {
                world.setOnShip(placed.uid, ship->uid);
            }
        }
        if (cost > 0 || lootCost > 0 || table || pieceItem != 0) {
            player.inventory.takeWood(cost);
            if (lootKind >= 0) {
                player.inventory.loot[static_cast<size_t>(lootKind)] -= lootCost;
            }
            if (pieceItem != 0) {
                player.inventory.built[static_cast<size_t>(Terrain::pieceSlot(pieceItem))] -= 1;
            }
            if (table) {
                player.inventory.table = 0;
            }
            world.setInventory(player.name, player.inventory);
            sendInventory(player);
        }
        if (pieceItem != 0) {
            // Construction xp: a built wood piece (a wall, a door, furniture, ...) went into the world, unless it is one the
            // player took down before.
            std::vector<uint32_t>& takenDown = piecesTakenDown[player.name];
            const size_t slot = static_cast<size_t>(Terrain::pieceSlot(pieceItem));
            const Building::Asset* asset = Building::findAsset(request.asset);
            if (slot < takenDown.size() && takenDown[slot] > 0) {
                takenDown[slot]--;
            } else if (asset != nullptr) {
                grantXp(player, Skills::Construction,
                        Skills::constructionXpFor(Crafting::woodPerPiece(asset->woodPiece), Terrain::Trees::xpPerPiece(static_cast<uint8_t>(asset->wood))));
                questDeed(player, Quests::Kind::Build, placed.position, 0, 1);
            }
        }
        std::cout << "[server] " << player.name << " placed " << placed.asset << " (object " << placed.id << ") at ("
                  << placed.position.x << ", " << placed.position.y << ", " << placed.position.z << "), rotation (" << placed.rotation.x << ", " << placed.rotation.y << ", " << placed.rotation.z << ")" << std::endl;
        sendAt(placed.position, Net::encode(objectAddMessage(placed)));
        if (table) {
            firstStepDeed(player, Quests::StepTable);
        }
        if (statue) {
            // The sculpture leaves the bag and stands on the new base, with its name and behaviours.
            Sculpt::Carried carried;
            if (world.takeStatue(player.name, statuePlace, carried)) {
                world.setSculpt(placed.uid, carried.block);
                world.setSculptState(placed.uid, carried.state);
                world.fitStatue(scene, placed.id, world.getSculpt(placed.uid));
                if (!carried.name.empty()) {
                    world.statueNames[placed.uid] = carried.name;
                }
                player.inventory.statues[static_cast<size_t>(statuePlace)] = 0;
                world.setInventory(player.name, player.inventory);
                sendInventory(player);
                sendStatueInfo(player, statuePlace);
            }
            broadcastSculpt(placed);
            sendStatues(player);
        }
    }
    void Server::handleCraft(Player& player, const Net::CraftRequestMessage& request) {
        const int matched = Crafting::match(request.cells);
        // What the make trains: Smithing for metalwork, Fletching for bows, arrows and wooden gear, else Crafting. A higher level in it works the table faster (less
        // of the build budget per make).
        const Crafting::Training& training = Crafting::training(matched);
        if (!takeBuildToken(player, Skills::reductionFactor(player.experience.level(training.skill)))) {
            reject(player, 0, Building::Result::RateLimited);
            return;
        }
        // A crafting table has to be within reach (a little more than the client asks for: the player may have moved
        // on) -- except to make the very first one: that one recipe is let through from anywhere.
        const Tomulo::GameObject* self = scene.findById(player.id);
        bool nearTable = false;
        if (self != nullptr) {
            for (const auto& entry : world.getObjects()) {
                if (entry.second.asset == Crafting::TableAsset && glm::distance(self->transform.position, entry.second.position) <= Crafting::TableReach + 1.0f) {
                    nearTable = true;
                    break;
                }
            }
        }
        const bool makingTable = matched >= 0 && Crafting::recipes()[static_cast<size_t>(matched)].id == "crafting_table";
        if (!nearTable && !makingTable) {
            reject(player, 0, Building::Result::NoTable);
            return;
        }
        if (matched >= 0 && player.experience.level(training.skill) < training.level) {
            if (player.peer != nullptr) {
                Net::ChatMessage chat;
                chat.name = Skills::name(training.skill);
                chat.text = std::string("You need ") + Skills::name(training.skill) + " level " + std::to_string(training.level) + " to make "
                    + Crafting::kindName(Crafting::product(Crafting::recipes()[static_cast<size_t>(matched)], request.cells).kind);
                send(player.peer, Net::encode(chat, Net::MessageType::Chat), Net::ReliableChannel, true);
            }
            reject(player, 0, Building::Result::NeedIngredients);
            return;
        }
        int made = -1;
        const std::array<uint32_t, Terrain::MaterialCount> unitsBefore = player.inventory.units;
        switch (Crafting::craft(player.inventory, request.cells, &made)) {
            case Crafting::Outcome::NoRecipe:
                reject(player, 0, Building::Result::NoRecipe);
                return;
            case Crafting::Outcome::NeedIngredients:
                reject(player, 0, Building::Result::NeedIngredients);
                return;
            case Crafting::Outcome::NoRoom:
                reject(player, 0, Building::Result::NoRoom);
                return;
            case Crafting::Outcome::Ok:
                break;
        }
        world.setInventory(player.name, player.inventory);
        sendInventory(player);
        const Crafting::Recipe& recipe = Crafting::recipes()[static_cast<size_t>(made)];
        const Crafting::Stack output = Crafting::product(recipe, request.cells);
        // A part used last item of a dug material counted as a whole one: what the craft took less than whole items is
        // owed back by the dismantler (Crafting::dismantle gives whole ones).
        if (!Terrain::isMaterialItem(output.kind)) {
            std::array<uint32_t, Terrain::MaterialCount> owed = world.craftShortfall(player.name);
            bool changed = false;
            std::map<uint8_t, uint32_t> asked;
            for (Terrain::ItemKind kind : request.cells) {
                if (kind != 0 && Terrain::isMaterialItem(kind)) {
                    asked[Terrain::itemMaterial(kind)] += Terrain::itemUnits(Terrain::itemMaterial(kind));
                }
            }
            for (const auto& entry : asked) {
                const uint32_t removed = unitsBefore[entry.first] - player.inventory.units[entry.first];
                if (removed < entry.second) {
                    owed[entry.first] += entry.second - removed;
                    changed = true;
                }
            }
            if (changed) {
                world.setCraftShortfall(player.name, owed);
            }
        }
        grantXp(player, training.skill, training.xp);
        std::cout << "[server] " << player.name << " crafted " << output.items << " " << Crafting::kindName(output.kind) << std::endl;
        if (Terrain::pickaxeTier(output.kind) >= Terrain::TierStone) {
            firstStepDeed(player, Quests::StepPickaxe);
        }
        const auto endsWith = [&](const char* tail) {
            const size_t n = std::char_traits<char>::length(tail);
            return recipe.id.size() >= n && recipe.id.compare(recipe.id.size() - n, n, tail) == 0;
        };
        if (endsWith("_ingot") || endsWith("_bar")) {
            firstStepDeed(player, Quests::StepIngot);
        }
    }
    void Server::sendNotices(uint32_t boardId) {
        const Building::PlacedObject* board = world.find(boardId);
        Net::NoticesMessage message;
        if (board != nullptr) {
            message.board = boardId;
            message.notices = world.getNotices(board->uid);
        }
        const std::vector<uint8_t> bytes = Net::encode(message);
        for (auto& entry : players) {
            Player& viewer = entry.second;
            if (viewer.openBoard != boardId) {
                continue;
            }
            if (board == nullptr) {
                viewer.openBoard = 0;
            }
            if (viewer.peer != nullptr) {
                send(viewer.peer, bytes, Net::ReliableChannel, true);
            }
        }
    }
    void Server::handleNpc(Player& player, const Net::NpcRequestMessage& request) {
        if (request.action == Net::NpcRequestMessage::Close) {
            // Its trades closed: it walks on.
            flock.letPersonGo(request.person, player.id);
            return;
        }
        if (player.peer == nullptr) {
            return;
        }
        Net::NpcMessage reply;
        reply.person = request.person;
        reply.offer = request.offer;
        // One of the people (Game/npc.hpp), here or of another server of a cluster (its deals are the seed's: the trade is
        // made here, with this player's bag).
        uint8_t species = 0;
        Tomulo::Npc::Person person;
        glm::dvec3 where(0.0);
        bool alive = false;
        bool afraid = false;
        if (const Tomulo::Chickens::Chicken* local = flock.find(request.person)) {
            species = local->species;
            person = local->person;
            where = local->position;
            alive = !local->dead;
            afraid = local->rage > 0.0f || local->panic > 0.0f;
        } else if (const Net::ChickenEntry* remote = remoteAnimal(request.person)) {
            species = remote->species;
            person = remote->person;
            where = remote->position;
            alive = remote->state != Net::ChickenState::Dead;
            afraid = remote->state == Net::ChickenState::Running;
        }
        const Tomulo::GameObject* body = scene.findById(player.id);
        if (!Tomulo::Npc::person(species) || !alive || body == nullptr
            || glm::distance(glm::dvec2(body->transform.position.x, body->transform.position.z), glm::dvec2(where.x, where.z)) > Tomulo::Npc::Reach + 1.5f
            || std::fabs(body->transform.position.y - where.y) > 4.0f) {
            reply.event = Net::NpcMessage::TooFar;
            send(player.peer, Net::encode(reply), Net::ReliableChannel, true);
            return;
        }
        if (afraid) {
            reply.event = Net::NpcMessage::Afraid;
            send(player.peer, Net::encode(reply), Net::ReliableChannel, true);
            return;
        }
        // Talked to, it stops and turns to the player (Flock::holdPerson; one of another server's walks on).
        flock.holdPerson(request.person, player.id);
        // Christmas's people trade nothing: an elf points the way, Santa gives his presents (serverchristmas.cpp).
        if (Tomulo::Npc::festive(species)) {
            if (request.action == Net::NpcRequestMessage::Open) {
                christmasTalk(player, species, person, where, reply);
            }
            return;
        }
        if (request.action == Net::NpcRequestMessage::Open) {
            reply.event = Net::NpcMessage::Opened;
            send(player.peer, Net::encode(reply), Net::ReliableChannel, true);
            return;
        }
        const Tomulo::Npc::Deal deal = Tomulo::Npc::deal(terrain.getSeed(), species, person, request.offer);
        const Tomulo::Npc::Result result = Tomulo::Npc::exchange(player.inventory, deal);
        if (result == Tomulo::Npc::Result::Ok) {
            world.setInventory(player.name, player.inventory);
            sendInventory(player);
            reply.event = Net::NpcMessage::Traded;
            std::cout << "[server] " << player.name << " trades with a " << Tomulo::Npc::name(species) << " (" << person.cellX << ", " << person.cellZ << ", "
                      << static_cast<int>(person.who) << ")" << std::endl;
        } else if (result == Tomulo::Npc::Result::BagFull) {
            reply.event = Net::NpcMessage::BagFull;
        } else {
            reply.event = Net::NpcMessage::NeedItems;
        }
        send(player.peer, Net::encode(reply), Net::ReliableChannel, true);
    }
    void Server::handleNotice(Player& player, const Net::NoticeRequestMessage& request) {
        using Request = Net::NoticeRequestMessage;
        if (request.action == Request::Close) {
            player.openBoard = 0;
            return;
        }
        const Building::PlacedObject* board = world.find(request.board);
        const Tomulo::GameObject* self = scene.findById(player.id);
        // A little more reach than the client allows: the player may have moved on.
        if (board == nullptr || !Notices::isBoard(board->asset) || self == nullptr
            || glm::distance(self->transform.position, board->position) > Notices::Reach + 2.5f) {
            if (player.openBoard == request.board) {
                player.openBoard = 0;
                Net::NoticesMessage closed;
                send(player.peer, Net::encode(closed), Net::ReliableChannel, true);
            }
            reject(player, 0, Building::Result::OutOfReach);
            return;
        }
        if (request.action == Request::Open) {
            player.openBoard = board->id;
            Net::NoticesMessage message;
            message.board = board->id;
            message.notices = world.getNotices(board->uid);
            send(player.peer, Net::encode(message), Net::ReliableChannel, true);
            return;
        }
        if (player.digTokens < 1.0) {
            reject(player, 0, Building::Result::RateLimited);
            return;
        }
        player.digTokens -= 1.0;
        const uint64_t uid = board->uid;
        const uint32_t boardId = board->id;
        std::vector<Notices::Notice> list = world.getNotices(uid);
        auto found = std::find_if(list.begin(), list.end(), [&](const Notices::Notice& notice) { return notice.id == request.notice; });
        auto saveBag = [&](Player& who) {
            world.setInventory(who.name, who.inventory);
            sendInventory(who);
        };
        const size_t messages = static_cast<size_t>(std::count_if(list.begin(), list.end(), [](const Notices::Notice& notice) { return notice.isMessage(); }));
        auto nextId = [&]() {
            uint32_t id = 0;
            for (const Notices::Notice& other : list) {
                id = std::max(id, other.id);
            }
            return id + 1;
        };
        if (request.action == Request::Write) {
            const std::string text = Notices::cleanMessage(request.text);
            if (text.empty()) {
                reject(player, 0, Building::Result::BadRequest);
                return;
            }
            if (messages >= Notices::MaxMessages) {
                reject(player, 0, Building::Result::NoRoom);
                return;
            }
            Notices::Notice note;
            note.id = nextId();
            note.poster = player.name;
            note.text = text;
            list.push_back(note);
            std::cout << "[server] " << player.name << " pinned a note: " << Notices::describe(note) << std::endl;
        } else if (request.action == Request::Remove) {
            // A note comes down by its writer, or by whoever put the board up.
            if (found == list.end() || !found->isMessage() || (found->poster != player.name && board->owner != player.name)) {
                reject(player, 0, Building::Result::BadRequest);
                return;
            }
            std::cout << "[server] " << player.name << " took down a note: " << Notices::describe(*found) << std::endl;
            list.erase(found);
        } else if (found != list.end() && found->isMessage()) {
            // Trading actions are for trade notices only.
            reject(player, 0, Building::Result::BadRequest);
            return;
        } else if (request.action == Request::Post) {
            if (list.size() - messages >= Notices::MaxNotices) {
                reject(player, 0, Building::Result::NoRoom);
                return;
            }
            if (!Notices::tradable(request.wantKind) || !Notices::tradable(request.payKind) || request.wantCount < 1 || request.payCount < 1
                || request.wantCount > Notices::MaxCount || request.payCount > Notices::MaxCount) {
                reject(player, 0, Building::Result::BadRequest);
                return;
            }
            // The payment goes onto the board.
            if (!Notices::take(player.inventory, request.payKind, request.payCount)) {
                reject(player, 0, Building::Result::NeedIngredients);
                sendInventory(player);
                return;
            }
            Notices::Notice notice;
            notice.id = nextId();
            notice.poster = player.name;
            notice.wantKind = request.wantKind;
            notice.wantCount = request.wantCount;
            notice.payKind = request.payKind;
            notice.payCount = request.payCount;
            list.push_back(notice);
            saveBag(player);
            std::cout << "[server] " << player.name << " posted a notice: " << Notices::describe(notice) << std::endl;
        } else if (found == list.end()) {
            reject(player, 0, Building::Result::NothingToPlace);
            sendNotices(boardId);
            return;
        } else if (request.action == Request::Fill) {
            Notices::Notice& notice = *found;
            if (notice.filled || notice.poster == player.name) {
                reject(player, 0, Building::Result::BadRequest);
                return;
            }
            // The wanted items go onto the board for the poster, the payment into the filler's bag.
            if (!Notices::take(player.inventory, notice.wantKind, notice.wantCount)) {
                reject(player, 0, Building::Result::NeedIngredients);
                sendInventory(player);
                return;
            }
            if (!Notices::give(player.inventory, notice.payKind, notice.payCount)) {
                Notices::give(player.inventory, notice.wantKind, notice.wantCount);
                reject(player, 0, Building::Result::NoRoom);
                return;
            }
            notice.filled = true;
            notice.filler = player.name;
            saveBag(player);
            std::cout << "[server] " << player.name << " filled " << notice.poster << "'s notice: " << Notices::describe(notice) << std::endl;
            // The poster hears of it, wherever they are.
            for (auto& entry : players) {
                if (entry.second.name == notice.poster && entry.second.peer != nullptr) {
                    Net::ChatMessage chat;
                    chat.name = "Notice board";
                    chat.text = player.name + " filled your notice (" + Notices::describe(notice) + "): collect it at the board";
                    send(entry.second.peer, Net::encode(chat, Net::MessageType::Chat), Net::ReliableChannel, true);
                }
            }
        } else if (request.action == Request::Cancel || request.action == Request::Collect) {
            Notices::Notice notice = *found;
            if (notice.poster != player.name || notice.filled != (request.action == Request::Collect)) {
                reject(player, 0, Building::Result::BadRequest);
                return;
            }
            // An open notice gives the payment back; a filled one what was brought.
            const Terrain::ItemKind kind = notice.filled ? notice.wantKind : notice.payKind;
            const uint32_t count = notice.filled ? notice.wantCount : notice.payCount;
            if (!Notices::give(player.inventory, kind, count)) {
                reject(player, 0, Building::Result::NoRoom);
                return;
            }
            list.erase(found);
            saveBag(player);
            std::cout << "[server] " << player.name << (notice.filled ? " collected " : " took back ") << "a notice: " << Notices::describe(notice) << std::endl;
        }
        world.setNotices(uid, list);
        sendNotices(boardId);
    }
    void Server::sendChest(uint32_t chestId) {
        const Building::PlacedObject* chest = world.find(chestId);
        Net::StorageMessage message;
        if (chest != nullptr) {
            message.chest = chestId;
            message.contents = world.getChest(chest->uid);
        }
        const std::vector<uint8_t> bytes = Net::encode(message);
        const std::map<int, Sculpt::Carried>* statues = chest != nullptr ? world.chestStatuesOf(chest->uid) : nullptr;
        for (auto& entry : players) {
            Player& viewer = entry.second;
            if (viewer.openChest != chestId) {
                continue;
            }
            if (chest == nullptr) {
                viewer.openChest = 0;
            }
            // The sculptures in it first, so the chest's cells can show them.
            sendStatueTo(viewer, Net::StatueInfoMessage::InChest, Net::StatueInfoMessage::ClearAll, nullptr);
            if (statues != nullptr) {
                for (const auto& held : *statues) {
                    sendStatueTo(viewer, Net::StatueInfoMessage::InChest, held.first, &held.second);
                }
            }
            if (viewer.peer != nullptr) {
                if (chest != nullptr && chest->asset == Building::RaidChestAsset) {
                    // The raid chest shows each player their own reward.
                    Net::StorageMessage own = message;
                    auto mine = raidRewards.find({chestId, viewer.name});
                    own.contents = mine != raidRewards.end() ? mine->second : Terrain::Inventory();
                    send(viewer.peer, Net::encode(own), Net::ReliableChannel, true);
                    continue;
                }
                send(viewer.peer, bytes, Net::ReliableChannel, true);
            }
        }
    }
    void Server::handleDoor(Player& player, const Net::DoorMessage& request) {
        const Building::PlacedObject* door = world.find(request.door);
        const Tomulo::GameObject* self = scene.findById(player.id);
        // A little more reach than the client allows: the player may have moved on.
        if (door == nullptr || !Building::isDoor(door->asset) || self == nullptr
            || glm::distance(self->transform.position, door->position) > Building::DoorReach + 2.5f) {
            reject(player, 0, Building::Result::NoDoor);
            return;
        }
        if (foreignParcel(player, door->position) != nullptr) {
            reject(player, 0, Building::Result::ParcelProtected);
            return;
        }
        if (player.digTokens < 1.0) {
            reject(player, 0, Building::Result::RateLimited);
            return;
        }
        player.digTokens -= 1.0;
        // Half of a double door (Building::DoorJoin): both leaves open and shut together.
        std::vector<const Building::PlacedObject*> leaves{door};
        if (const Building::PlacedObject* mate = world.find(world.doorMate(door->id)); mate != nullptr && foreignParcel(player, mate->position) == nullptr) {
            leaves.push_back(mate);
        }
        if (!request.open) {
            // It does not close onto anyone standing in the doorway.
            for (const Building::PlacedObject* leafDoor : leaves) {
                const Tomulo::GameObject* object = leafDoor->open ? scene.findById(leafDoor->sceneId) : nullptr;
                if (object == nullptr) {
                    continue;
                }
                const World::Box leaf = World::doorLeafBox(object->transform, object->doorJoin);
                for (const auto& entry : players) {
                    const Tomulo::GameObject* body = scene.findById(entry.second.id);
                    if (body == nullptr) {
                        continue;
                    }
                    const glm::dvec3 middle = body->transform.position + glm::dvec3(0.0f, World::PlayerHeight * 0.5f, 0.0f);
                    const glm::vec3 local = glm::transpose(leaf.axes) * glm::vec3(middle - leaf.center);
                    const float reach = World::PlayerRadius * 1.42f;
                    if (std::fabs(local.x) < leaf.half.x + reach && std::fabs(local.y) < leaf.half.y + World::PlayerHeight * 0.5f && std::fabs(local.z) < leaf.half.z + reach) {
                        reject(player, 0, Building::Result::DoorBlocked);
                        return;
                    }
                }
            }
        }
        for (const Building::PlacedObject* leafDoor : leaves) {
            const uint32_t id = leafDoor->id;
            const glm::dvec3 position = leafDoor->position;
            world.setDoorOpen(scene, id, request.open);
            std::cout << "[server] " << player.name << (request.open ? " opened" : " closed") << " door " << id << std::endl;
            Net::DoorMessage state;
            state.door = id;
            state.open = request.open;
            sendAt(position, Net::encode(state));
        }
    }
    void Server::handleSign(Player& player, const Net::SignMessage& request) {
        const Building::PlacedObject* sign = world.find(request.sign);
        const Tomulo::GameObject* self = scene.findById(player.id);
        // A little more reach than the client allows: the player may have moved on.
        if (sign == nullptr || !Building::isSign(sign->asset) || self == nullptr
            || glm::distance(self->transform.position, sign->position) > Building::SignReach + 2.5f) {
            reject(player, 0, Building::Result::NoSign);
            return;
        }
        if (foreignParcel(player, sign->position) != nullptr) {
            reject(player, 0, Building::Result::ParcelProtected);
            return;
        }
        if (othersPiece(player, *sign)) {
            return;
        }
        if (player.digTokens < 1.0) {
            reject(player, 0, Building::Result::RateLimited);
            return;
        }
        player.digTokens -= 1.0;
        const std::string text = Building::cleanSignText(request.text);
        world.setSignText(sign->id, text);
        std::cout << "[server] " << player.name << " wrote on a sign: \"" << text << "\"" << std::endl;
        Net::SignMessage state;
        state.sign = sign->id;
        state.text = text;
        sendAt(sign->position, Net::encode(state));
    }

    void Server::handleSculpt(Player& player, const Net::SculptRequestMessage& request) {
        // Table 0: a sculpture started on the ground (Sculpt::FreeChiselLevel). A statue is put down there for the stroke,
        // and taken away again (nobody has seen it yet) unless the stroke goes through.
        struct Unplace {
            Building::PlacedObjects& world;
            Tomulo::Scene& scene;
            uint32_t id = 0;
            ~Unplace() {
                if (id != 0) {
                    world.remove(scene, id);
                }
            }
        } unplace{world, scene};
        uint32_t started = 0;
        if (request.table == 0) {
            const Tomulo::GameObject* body = scene.findById(player.id);
            const Building::Asset* statueAsset = Building::findAsset(Building::StatueAsset);
            if (request.action != Net::SculptRequestMessage::Add && request.action != Net::SculptRequestMessage::Fill) {
                reject(player, 0, Building::Result::BadRequest);
                return;
            }
            if (player.experience.level(Skills::Sculpting) < Sculpt::FreeChiselLevel) {
                tellPlayer(player, "Sculpting straight on the ground takes Sculpting level " + std::to_string(Sculpt::FreeChiselLevel) + ": use a sculpting table");
                reject(player, 0, Building::Result::NeedLevel);
                return;
            }
            if (statueAsset == nullptr || body == nullptr || glm::distance(body->transform.position, request.ground) > Sculpt::Reach + 2.5f) {
                reject(player, 0, Building::Result::OutOfReach);
                return;
            }
            if (Terrain::bestChiselTier(player.inventory) < 0) {
                reject(player, 0, Building::Result::NeedTool);
                return;
            }
            if (foreignParcel(player, request.ground, 0.5f * glm::length(statueAsset->size)) != nullptr) {
                reject(player, 0, Building::Result::ParcelProtected);
                return;
            }
            if (!takeBuildToken(player)) {
                reject(player, 0, Building::Result::RateLimited);
                return;
            }
            Building::PlacedObject base;
            const Building::Result result = world.place(scene, Building::StatueAsset, request.ground, glm::vec3(0.0f, request.groundYaw, 0.0f), player.name, &base);
            if (result != Building::Result::Ok) {
                reject(player, 0, result);
                return;
            }
            started = base.id;
            unplace.id = started;
        }
        const Building::PlacedObject* table = world.find(started != 0 ? started : request.table);
        const Building::Asset* asset = table != nullptr ? Building::findAsset(table->asset) : nullptr;
        const Tomulo::GameObject* self = scene.findById(player.id);
        Sculpt::Frame frame;
        // A sculpting table's block, or (from Sculpt::FreeChiselLevel) a statue's where it stands.
        const bool statue = asset != nullptr && Building::isStatue(asset->id);
        // A little more reach than the client allows: the player may have moved on.
        if (asset == nullptr || (asset->woodPiece != Terrain::PieceSculptTable && !statue) || self == nullptr
            || glm::distance(self->transform.position, table->position) > Sculpt::Reach + 2.5f
            || !Building::sculptFrame(table->asset, table->position, table->rotation, frame)) {
            reject(player, 0, Building::Result::OutOfReach);
            return;
        }
        if (foreignParcel(player, table->position) != nullptr) {
            reject(player, 0, Building::Result::ParcelProtected);
            return;
        }
        // (One just started on the ground for this stroke is the player's own.)
        if (started == 0 && othersPiece(player, *table)) {
            return;
        }
        if (statue && player.experience.level(Skills::Sculpting) < Sculpt::FreeChiselLevel) {
            tellPlayer(player, "Shaping a statue where it stands takes Sculpting level " + std::to_string(Sculpt::FreeChiselLevel) + ": lift it onto a sculpting table");
            reject(player, 0, Building::Result::NeedLevel);
            return;
        }
        const int chiselTier = Terrain::bestChiselTier(player.inventory);
        if (chiselTier < 0) {
            reject(player, 0, Building::Result::NeedTool);
            return;
        }
        // A higher Sculpting level, and a better chisel tier, both work the chisel faster (less of the dig budget
        // per stroke).
        const double sculptCost = Skills::reductionFactor(player.experience.level(Skills::Sculpting)) / Terrain::toolTierSpeed(chiselTier);
        if (player.digTokens < sculptCost) {
            reject(player, 0, Building::Result::RateLimited);
            return;
        }
        player.digTokens -= sculptCost;
        const Sculpt::Block* stored = world.getSculpt(table->uid);
        Sculpt::Block block = stored != nullptr ? *stored : Sculpt::Block();
        const int filled = request.filled == Net::SculptRequestMessage::NoCell ? -1 : request.filled;
        const int empty = request.empty == Net::SculptRequestMessage::NoCell ? -1 : request.empty;
        const bool fill = request.action == Net::SculptRequestMessage::Fill;
        const bool clear = request.action == Net::SculptRequestMessage::Clear;
        const bool undo = request.action == Net::SculptRequestMessage::Undo;
        const bool adding = request.action == Net::SculptRequestMessage::Add || request.action == Net::SculptRequestMessage::Paint || fill;
        // Every stroke is a list of cells and what each becomes; settle then pays for it from the bag and gives back what
        // is carved or painted over (all of it the same price, Sculpt::cellCost).
        std::vector<Sculpt::Change> changes;
        auto newestUndo = std::find_if(player.sculptUndo.rbegin(), player.sculptUndo.rend(), [&](const SculptStroke& done) { return done.table == table->uid; });
        if (undo) {
            if (newestUndo == player.sculptUndo.rend()) {
                return;
            }
            // Only the cells that are still as the stroke left them (someone else may have carved there since).
            for (const SculptStroke::Cell& cell : newestUndo->cells) {
                if (block.cells[cell.cell] == cell.after) {
                    changes.push_back({cell.cell, cell.before});
                }
            }
        } else if (clear) {
            for (int cell = 0; cell < Sculpt::Cells; cell++) {
                if (block.cells[static_cast<size_t>(cell)] != 0) {
                    changes.push_back({static_cast<uint16_t>(cell), 0});
                }
            }
        } else {
            if (adding && !Sculpt::placeable(request.material)) {
                reject(player, 0, Building::Result::BadRequest);
                return;
            }
            const uint32_t have = adding ? Sculpt::cellsHave(player.inventory, request.material) : 0;
            if (adding && have == 0) {
                reject(player, 0, Building::Result::NothingToPlace);
                return;
            }
            if (fill) {
                // As many whole layers as the bag pays for (none: nothing to place, or the block is full already).
                Sculpt::Box box;
                uint32_t needed = 0;
                if (!Sculpt::fillBox(block, have, box, needed)) {
                    if (needed > 0) {
                        reject(player, 0, Building::Result::NothingToPlace);
                    }
                    return;
                }
                Sculpt::Block grown = block;
                Sculpt::add(grown, box, request.material, have, changes);
            } else {
                static const Sculpt::Action Actions[] = {Sculpt::Carve, Sculpt::Add, Sculpt::Carve, Sculpt::Carve, Sculpt::Paint, Sculpt::Smooth};
                Sculpt::Brush brush;
                brush.radius = request.radius;
                brush.shape = request.shape;
                brush.mirror = request.mirror;
                std::vector<int> cells;
                if (!Sculpt::brushCells(filled, empty, brush, Actions[request.action], cells)) {
                    reject(player, 0, Building::Result::BadRequest);
                    return;
                }
                Sculpt::stroke(block, Actions[request.action], filled, empty, brush, request.material, have, changes);
            }
        }
        uint32_t dropped = 0;
        const Terrain::Inventory bagBefore = player.inventory;
        if (!Sculpt::settle(player.inventory, block, changes, dropped)) {
            reject(player, 0, Building::Result::InventoryFull);
            return;
        }
        if (undo && dropped > 0) {
            // Undone whole or not at all: half an undo could leave cells hanging in the air.
            player.inventory = bagBefore;
            reject(player, 0, Building::Result::NothingToPlace);
            return;
        }
        if (changes.empty()) {
            if (dropped > 0) {
                reject(player, 0, Building::Result::NothingToPlace);
            }
            return;
        }
        // What the cells were, for undo (before they change).
        SculptStroke done;
        done.table = table->uid;
        done.cells.reserve(changes.size());
        for (const Sculpt::Change& change : changes) {
            done.cells.push_back({change.cell, block.cells[change.cell], change.material});
        }
        Sculpt::apply(block, changes);
        if (undo) {
            player.sculptUndo.erase(std::next(newestUndo).base());
        } else {
            // Kept for undo, the oldest dropped first past SculptUndoDepth strokes or SculptUndoCells cells.
            player.sculptUndo.push_back(std::move(done));
            size_t kept = 0;
            for (const SculptStroke& stroke : player.sculptUndo) {
                kept += stroke.cells.size();
            }
            while (player.sculptUndo.size() > 1 && (player.sculptUndo.size() > SculptUndoDepth || kept > SculptUndoCells)) {
                kept -= player.sculptUndo.front().cells.size();
                player.sculptUndo.pop_front();
            }
        }
        world.setSculpt(table->uid, block);
        if (started != 0) {
            // The stroke went through: the new statue stays, and everyone sees it put down (its cells follow).
            unplace.id = 0;
            std::cout << "[server] " << player.name << " started a sculpture on the ground (object " << table->id << ") at (" << table->position.x << ", "
                      << table->position.y << ", " << table->position.z << ")" << std::endl;
            sendAt(table->position, Net::encode(objectAddMessage(*table)));
        }
        // A statue carved to nothing (or the stroke that started it undone) is gone; its material is back in the bag.
        const bool carvedAway = statue && block.empty();
        if (statue && !carvedAway) {
            // Its box is as big as its cells (to bump into, aim at, sit on and swing).
            world.fitStatue(scene, table->id, world.getSculpt(table->uid));
        }
        world.setInventory(player.name, player.inventory);
        sendInventory(player);
        if (!undo) {
            grantXp(player, Skills::Sculpting, Skills::SculptingXpPerStroke);
            questDeed(player, Quests::Kind::Sculpt, table->position, 0, 1);
        }
        if (carvedAway) {
            const uint32_t id = table->id;
            const uint64_t uid = table->uid;
            const glm::dvec3 where = table->position;
            std::cout << "[server] " << player.name << " carved away statue " << id << std::endl;
            player.sculptUndo.erase(std::remove_if(player.sculptUndo.begin(), player.sculptUndo.end(), [&](const SculptStroke& stroke) { return stroke.table == uid; }),
                                    player.sculptUndo.end());
            world.setSculpt(uid, Sculpt::Block());
            world.setSculptState(uid, Sculpt::State());
            world.statueNames.erase(uid);
            woodHits.erase(id);
            world.remove(scene, id);
            sendObjectRemoved(id, where);
            reclaimLooseTorches();
            return;
        }
        Net::SculptMessage message;
        message.table = table->id;
        // Many cells changed (a fill, a clear, a big mirrored brush or its undo): the block's runs when they are shorter.
        if (changes.size() > 256) {
            Sculpt::runs(block, message.runs);
            message.whole = message.runs.size() < changes.size();
        }
        if (!message.whole) {
            message.runs.clear();
            for (const Sculpt::Change& change : changes) {
                message.changes.push_back({change.cell, change.material});
            }
        }
        sendAt(table->position, Net::encode(message));
    }

    const Building::PlacedObject* Server::sculptTableFor(Player& player, uint32_t tableId, bool statueToo, bool anyParcel) {
        const Building::PlacedObject* table = world.find(tableId);
        const Building::Asset* asset = table != nullptr ? Building::findAsset(table->asset) : nullptr;
        const Tomulo::GameObject* self = scene.findById(player.id);
        const bool kind = asset != nullptr && (asset->woodPiece == Terrain::PieceSculptTable || (statueToo && Building::isStatue(asset->id)));
        if (!kind || self == nullptr
            || glm::distance(self->transform.position, table->position) > Sculpt::Reach + 2.5f) {
            reject(player, 0, Building::Result::OutOfReach);
            return nullptr;
        }
        if (!anyParcel && foreignParcel(player, table->position) != nullptr) {
            reject(player, 0, Building::Result::ParcelProtected);
            return nullptr;
        }
        // A higher Sculpting level works the chisel faster (less of the dig budget per use).
        const double cost = Skills::reductionFactor(player.experience.level(Skills::Sculpting));
        if (player.digTokens < cost) {
            reject(player, 0, Building::Result::RateLimited);
            return nullptr;
        }
        player.digTokens -= cost;
        return table;
    }
    bool Server::othersPiece(Player& player, const Building::PlacedObject& piece) {
        // (A player may be called "town": the world's own pieces are anyone's, so the name gets them nothing more.)
        if (piece.owner.empty() || piece.owner == player.name || piece.owner == "town" || piece.owner == "dungeon" || piece.owner == "world") {
            return false;
        }
        tellPlayer(player, "That is " + piece.owner + "'s: only they can change it");
        reject(player, 0, Building::Result::NotYours);
        return true;
    }
    bool Server::freeChiselFor(Player& player, const Building::PlacedObject& table, const char* doing, const char* instead) {
        if (!Building::isStatue(table.asset) || player.experience.level(Skills::Sculpting) >= Sculpt::FreeChiselLevel) {
            return true;
        }
        tellPlayer(player, std::string(doing) + " takes Sculpting level " + std::to_string(Sculpt::FreeChiselLevel) + ": " + instead);
        reject(player, 0, Building::Result::NeedLevel);
        return false;
    }
    void Server::handleSculptConfig(Player& player, const Net::SculptConfigMessage& request) {
        // A sculpting table's sculpture, or (from Sculpt::FreeChiselLevel) a standing statue's.
        const Building::PlacedObject* table = sculptTableFor(player, request.table, true);
        if (table == nullptr || !freeChiselFor(player, *table, "Setting what a standing statue does", "lift it onto a sculpting table") || othersPiece(player, *table)) {
            return;
        }
        Sculpt::State state = world.getSculptState(table->uid);
        state.behaviors[request.slot] = request.behavior;
        // What the behaviours no longer have stops: the light without "light on E", the spinning without "spin on E".
        state.lit = state.lit && state.has(Sculpt::LightOnE);
        state.spinning = state.spinning && state.has(Sculpt::SpinOnE);
        world.setSculptState(table->uid, state);
        Net::SculptStateMessage message;
        message.table = table->id;
        message.state = state;
        sendAt(table->position, Net::encode(message));
    }
    void Server::handleSculptUse(Player& player, const Net::SculptUseMessage& request) {
        // "E for anyone" (Sculpt::PublicE) lets anyone use it in a parcel not theirs.
        const Building::PlacedObject* found = world.find(request.table);
        const bool open = found != nullptr && world.getSculptState(found->uid).has(Sculpt::PublicE);
        const Building::PlacedObject* table = sculptTableFor(player, request.table, true, open);
        if (table == nullptr) {
            return;
        }
        if (!world.getSculptState(table->uid).usesE()) {
            return;
        }
        const uint32_t used = table->id;
        const bool sit = world.getSculptState(table->uid).has(Sculpt::SitOnE) && Building::isStatue(table->asset);
        auto visited = std::make_shared<std::set<uint32_t>>();
        visited->insert(used);
        activateSculpture(used, visited);
        // Sitting is for whoever pressed E (not passed on along a chain).
        if (const Building::PlacedObject* statue = sit ? world.find(used) : nullptr) {
            sitOnStatue(player, *statue);
        }
    }
    void Server::sitOnStatue(Player& player, const Building::PlacedObject& statue) {
        Tomulo::GameObject* self = scene.findById(player.id);
        if (self == nullptr || player.seat != 0 || player.riding || player.passengerOf != 0 || player.boatWood >= 0) {
            return;
        }
        glm::dvec3 hips;
        float yaw = 0.0f;
        bool hasBack = false;
        if (!Building::statueSeat(statue.asset, statue.position, statue.rotation, world.getSculpt(statue.uid), hips, yaw, hasBack)
            || glm::distance(self->transform.position, statue.position) > Building::SeatReach + 2.5f) {
            reject(player, 0, Building::Result::NoSeat);
            return;
        }
        for (const auto& entry : players) {
            if (entry.first != player.id && entry.second.seat == statue.id) {
                reject(player, 0, Building::Result::SeatTaken);
                return;
            }
        }
        // The hips on its seat (Building::statueSeat), facing away from its back, or without one the way the player
        // already looks. Getting up goes off the side faced first (standUp).
        const float facingYaw = hasBack ? yaw : self->transform.rotation.y;
        const glm::vec3 ahead(std::cos(glm::radians(facingYaw)), 0.0f, -std::sin(glm::radians(facingYaw)));
        player.seat = statue.id;
        player.seatPlace = 0;
        player.seatFacing = glm::dot(ahead, Building::pieceAxes(statue.rotation)[2]) >= 0.0f ? 1.0f : -1.0f;
        player.seatPose = Building::SeatPose::Sit;
        self->transform.position = hips - glm::dvec3(0.0, Building::HipHeight, 0.0);
        self->transform.rotation = glm::vec3(0.0f, facingYaw, 0.0f);
        self->snap();
        player.verticalSpeed = 0.0f;
        player.push = glm::vec3(0.0f);
        player.crouched = false;
        player.fallSpeed = 0.0f;
        std::cout << "[server] " << player.name << " sits down on statue " << statue.id << std::endl;
    }
    void Server::slideNextStatue(const Building::PlacedObject& pusher, bool pull) {
        const glm::mat3 axes = Building::pieceAxes(pusher.rotation);
        glm::vec3 ahead(axes[2].x, 0.0f, axes[2].z);
        if (glm::length(ahead) < 0.01f) {
            return;
        }
        ahead = glm::normalize(ahead);
        // The nearest statue ahead (touching, or the next one along the way it faces), not too far to the side.
        uint32_t target = 0;
        float nearest = Sculpt::PushReach;
        for (const auto& entry : world.getObjects()) {
            const Building::PlacedObject& other = entry.second;
            if (other.id == pusher.id || !Building::isStatue(other.asset)) {
                continue;
            }
            const glm::vec3 offset(other.position - pusher.position);
            const float along = glm::dot(offset, ahead);
            const glm::vec3 side = offset - ahead * along;
            if (along > 0.1f && along <= nearest && glm::length(glm::vec2(side.x, side.z)) < 0.75f && std::fabs(offset.y) < 1.5f) {
                nearest = along;
                target = other.id;
            }
        }
        const Building::PlacedObject* moving = target != 0 ? world.find(target) : nullptr;
        const Building::Asset* asset = moving != nullptr ? Building::findAsset(moving->asset) : nullptr;
        if (asset == nullptr) {
            return;
        }
        const glm::dvec3 from = moving->position;
        const glm::dvec3 to = from + glm::dvec3(ahead * (pull ? -Sculpt::PushStep : Sculpt::PushStep));
        // Not out of (or into) a parcel that is not the pushing sculpture's owner's.
        if (!parcelMap.empty() && (parcelMap.foreignAt(pusher.owner, from.x, from.z) != nullptr || parcelMap.foreignAt(pusher.owner, to.x, to.z) != nullptr)) {
            std::cout << "[server] sculpt: statue " << target << " not moved (parcel)" << std::endl;
            return;
        }
        // Ground under the new spot about as high as under the old one (no sliding off a ledge or into a slope).
        const float bottom = static_cast<float>(from.y) - asset->size.y * 0.5f;
        const float groundFrom = terrain.groundHeight(from.x, from.z, bottom + 0.5f);
        const float groundTo = terrain.groundHeight(to.x, to.z, bottom + 0.5f);
        if (std::fabs(groundTo - groundFrom) > 0.3f) {
            std::cout << "[server] sculpt: statue " << target << " not moved (ground)" << std::endl;
            return;
        }
        // Whoever sits on it gets off first.
        for (auto& entry : players) {
            if (entry.second.seat == target) {
                if (Tomulo::GameObject* body = scene.findById(entry.first)) {
                    standUp(entry.second, *body);
                }
            }
        }
        const Building::Result result = world.move(scene, target, to);
        if (result != Building::Result::Ok) {
            std::cout << "[server] sculpt: statue " << target << " not moved (" << static_cast<int>(result) << ")" << std::endl;
            return;
        }
        const Building::PlacedObject* moved = world.find(target);
        if (moved == nullptr) {
            return;
        }
        world.fitStatue(scene, target, world.getSculpt(moved->uid));
        sendObjectRemoved(target, from);
        if (Terrain::areaAt(from.x, from.z) != Terrain::areaAt(moved->position.x, moved->position.z)) {
            sendObjectRemoved(target, moved->position);
        }
        sendAt(moved->position, Net::encode(objectAddMessage(*moved)));
        broadcastSculpt(*moved);
        std::cout << "[server] sculpt: statue " << target << (pull ? " pulled" : " pushed") << " to (" << to.x << ", " << to.y << ", " << to.z << ")" << std::endl;
    }
    void Server::activateSculpture(uint32_t objectId, const std::shared_ptr<std::set<uint32_t>>& visited) {
        const Building::PlacedObject* object = world.find(objectId);
        if (object == nullptr) {
            return;
        }
        const uint64_t uid = object->uid;
        const glm::dvec3 position = object->position;
        const bool statue = Building::isStatue(object->asset);
        const bool wasOpen = object->open;
        Sculpt::State state = world.getSculptState(uid);
        const Sculpt::Block* stored = world.getSculpt(uid);
        Sculpt::Block block = stored != nullptr ? *stored : Sculpt::Block();
        if (Sculpt::use(state, block)) {
            world.setSculpt(uid, block);
            world.fitStatue(scene, objectId, world.getSculpt(uid));
            Net::SculptMessage whole;
            whole.table = objectId;
            whole.whole = true;
            Sculpt::runs(block, whole.runs);
            sendAt(position, Net::encode(whole));
        }
        // A statue swings open or shut like a door (the door state: saved, and its box swings for everyone).
        if (state.has(Sculpt::SwingOnE) && statue && world.setDoorOpen(scene, objectId, !wasOpen)) {
            Net::DoorMessage door;
            door.door = objectId;
            door.open = !wasOpen;
            sendAt(position, Net::encode(door));
        }
        world.setSculptState(uid, state);
        if (statue && (state.has(Sculpt::PushOnE) || state.has(Sculpt::PullOnE))) {
            const Building::PlacedObject pusher = *object;
            if (state.has(Sculpt::PushOnE)) {
                slideNextStatue(pusher, false);
            }
            if (state.has(Sculpt::PullOnE)) {
                slideNextStatue(pusher, true);
            }
        }
        Net::SculptStateMessage message;
        message.table = objectId;
        message.state = state;
        sendAt(position, Net::encode(message));
        // Passing E on: the sculptures right next to it wake a moment later (each once in a chain).
        if (state.has(Sculpt::PassOn)) {
            for (const auto& entry : world.getObjects()) {
                const Building::PlacedObject& other = entry.second;
                const Building::Asset* asset = Building::findAsset(other.asset);
                const bool sculpture = asset != nullptr && (Building::isStatue(asset->id) || asset->woodPiece == Terrain::PieceSculptTable);
                if (!sculpture || visited->count(entry.first) != 0 || glm::distance(other.position, position) > Sculpt::PassReach) {
                    continue;
                }
                visited->insert(entry.first);
                pendingPasses.push_back({entry.first, chainClock + Sculpt::PassDelay, visited});
            }
        }
    }

    void Server::broadcastSculpt(const Building::PlacedObject& object) {
        const Sculpt::Block* stored = world.getSculpt(object.uid);
        Net::SculptMessage whole;
        whole.table = object.id;
        whole.whole = true;
        Sculpt::runs(stored != nullptr ? *stored : Sculpt::Block(), whole.runs);
        sendAt(object.position, Net::encode(whole));
        Net::SculptStateMessage state;
        state.table = object.id;
        state.state = world.getSculptState(object.uid);
        sendAt(object.position, Net::encode(state));
    }
    void Server::sendStatues(const Player& player) {
        if (player.peer == nullptr) {
            return;
        }
        Net::StatuesMessage message;
        const std::map<int, Sculpt::Carried>* mine = world.statuesOf(player.name);
        message.count = static_cast<uint16_t>(mine != nullptr ? mine->size() : 0);
        send(player.peer, Net::encode(message), Net::ReliableChannel, true);
    }
    void Server::sendStatueTo(const Player& player, uint8_t source, int place, const Sculpt::Carried* statue) {
        if (player.peer == nullptr) {
            return;
        }
        Net::StatueInfoMessage info;
        info.source = source;
        info.place = static_cast<uint8_t>(place);
        if (statue != nullptr) {
            info.present = true;
            info.name = statue->name;
            info.behaviors[0] = statue->state.behaviors[0];
            info.behaviors[1] = statue->state.behaviors[1];
            info.blueprint = statue->blueprint;
            Sculpt::runs(statue->block, info.runs);
        }
        send(player.peer, Net::encode(info), Net::ReliableChannel, true);
    }
    void Server::sendStatueInfo(const Player& player, int place) {
        if (place < 0 || place >= Terrain::StatueSlots) {
            return;
        }
        const std::map<int, Sculpt::Carried>* mine = world.statuesOf(player.name);
        auto found = mine != nullptr ? mine->find(place) : std::map<int, Sculpt::Carried>::const_iterator();
        sendStatueTo(player, Net::StatueInfoMessage::InBag, place, mine != nullptr && found != mine->end() ? &found->second : nullptr);
    }
    void Server::sendAllStatues(const Player& player) {
        sendStatueTo(player, Net::StatueInfoMessage::InBag, Net::StatueInfoMessage::ClearAll, nullptr);
        if (const std::map<int, Sculpt::Carried>* mine = world.statuesOf(player.name)) {
            for (const auto& entry : *mine) {
                sendStatueTo(player, Net::StatueInfoMessage::InBag, entry.first, &entry.second);
            }
        }
        sendStatues(player);
    }
    void Server::moveChestStatue(Player& player, const Building::PlacedObject& chest, bool toChest, Terrain::ItemKind kind) {
        const int from = kind - Terrain::StatueItemBase;
        Sculpt::Carried statue;
        if (toChest) {
            const int place = world.freeChestStatuePlace(chest.uid);
            if (place < 0 || world.getChest(chest.uid).slotsUsed() >= Storage::ChestSlots) {
                reject(player, 0, Building::Result::NoRoom);
                return;
            }
            int taken = from;
            if (!world.takeStatue(player.name, taken, statue)) {
                reject(player, 0, Building::Result::NeedIngredients);
                sendInventory(player);
                return;
            }
            world.putChestStatue(chest.uid, place, statue);
            player.inventory.statues[static_cast<size_t>(from)] = 0;
        } else {
            const int place = world.freeStatuePlace(player.name);
            if (place < 0 || player.inventory.roomFor(static_cast<uint8_t>(Terrain::StatueItemBase + place)) < 1) {
                reject(player, 0, Building::Result::NoRoom);
                return;
            }
            if (!world.takeChestStatue(chest.uid, from, statue)) {
                reject(player, 0, Building::Result::NeedIngredients);
                sendChest(chest.id);
                return;
            }
            world.putStatue(player.name, place, statue);
            player.inventory.statues[static_cast<size_t>(place)] = 1;
            sendStatueInfo(player, place);
        }
        if (toChest) {
            sendStatueInfo(player, from);
        }
        world.setInventory(player.name, player.inventory);
        sendInventory(player);
        sendStatues(player);
        sendChest(chest.id);
        std::cout << "[server] " << player.name << (toChest ? " stored" : " took") << " the sculpture \"" << statue.name << "\"" << (toChest ? " in" : " from")
                  << " chest " << chest.id << std::endl;
    }
    void Server::handleDestroy(Player& player, const Net::DestroyMessage& request) {
        if (request.items == 0) {
            return;
        }
        if (Terrain::isStatueItem(request.kind)) {
            // A sculpture is gone with what it was.
            int place = request.kind - Terrain::StatueItemBase;
            Sculpt::Carried statue;
            if (!world.takeStatue(player.name, place, statue)) {
                reject(player, 0, Building::Result::NeedIngredients);
                sendInventory(player);
                return;
            }
            player.inventory.statues[static_cast<size_t>(place)] = 0;
            world.setInventory(player.name, player.inventory);
            sendInventory(player);
            sendStatueInfo(player, place);
            sendStatues(player);
            std::cout << "[server] " << player.name << " destroyed the sculpture \"" << statue.name << "\"" << std::endl;
            return;
        }
        // The rest leaves the bag the way it would go into a chest (a material's part used item with the last of it),
        // into nothing. The crafting table is not destroyed: there is only ever the one.
        Terrain::Inventory gone;
        uint32_t moved = 0;
        const Storage::Outcome outcome = Storage::move(player.inventory, gone, std::numeric_limits<uint32_t>::max(), request.kind, request.items, &moved);
        if (outcome == Storage::Outcome::NotStorable) {
            reject(player, 0, Building::Result::NotRemovable);
            return;
        }
        if (outcome != Storage::Outcome::Ok) {
            reject(player, 0, Building::Result::NeedIngredients);
            sendInventory(player);
            return;
        }
        world.setInventory(player.name, player.inventory);
        sendInventory(player);
        std::cout << "[server] " << player.name << " destroyed " << moved << " " << Crafting::kindName(request.kind) << std::endl;
    }
    void Server::handleDrop(Player& player, const Net::DropMessage& request) {
        if (refuseWorldChange(player, 0)) {
            return;
        }
        const Tomulo::GameObject* self = scene.findById(player.id);
        if (self == nullptr) {
            return;
        }
        // A sculpture is one of a kind (it lives in its place in the bag), and the crafting table is the only one.
        if (!Storage::storable(request.kind) || Terrain::isStatueItem(request.kind)) {
            reject(player, 0, Building::Result::NotStorable);
            return;
        }
        if (player.inventory.items(request.kind) == 0) {
            reject(player, 0, Building::Result::NeedIngredients);
            sendInventory(player);
            return;
        }
        if (!takeBuildToken(player)) {
            reject(player, 0, Building::Result::RateLimited);
            return;
        }
        // Half a meter in front of the feet, on whatever is under that (the ground, a floor, a table, the water), looked for
        // from a little above the feet (a step up); with nothing under it, at the feet.
        const Building::Asset* asset = Building::findAsset(Drops::Asset);
        const float halfHeight = asset != nullptr ? asset->size.y * 0.5f : 0.2f;
        const float yaw = glm::radians(player.yaw);
        const glm::dvec3 feet = self->transform.position;
        glm::dvec3 spot = feet + glm::dvec3(std::cos(yaw), 0.0, std::sin(yaw)) * static_cast<double>(Drops::Ahead);
        Building::RayHit hit;
        if (Building::raycast(scene, spot + glm::dvec3(0.0, 0.6, 0.0), glm::vec3(0.0f, -1.0f, 0.0f), 40.0f, hit, self->id, &terrain)) {
            spot.y = hit.point.y + halfHeight;
        } else {
            spot = feet + glm::dvec3(0.0, halfHeight, 0.0);
        }
        // Into a drop of the same kind right there when it has room, else a new one.
        const std::string assetId = Drops::assetFor(request.kind);
        const Building::PlacedObject* into = nullptr;
        std::vector<const Building::PlacedObject*> nearby;
        for (int az = Terrain::areaAlongZ(spot.z - Drops::MergeRadius); az <= Terrain::areaAlongZ(spot.z + Drops::MergeRadius) && into == nullptr; az++) {
            for (int ax = Terrain::areaAlongX(spot.x - Drops::MergeRadius); ax <= Terrain::areaAlongX(spot.x + Drops::MergeRadius) && into == nullptr; ax++) {
                world.objectsIn(Terrain::areaKey(ax, az), nearby);
                for (const Building::PlacedObject* object : nearby) {
                    if (object->asset == assetId && glm::distance(object->position, spot) < Drops::MergeRadius) {
                        into = object;
                        break;
                    }
                }
            }
        }
        uint32_t moved = 0;
        Storage::Outcome outcome = Storage::Outcome::NoRoom;
        if (into != nullptr) {
            Terrain::Inventory contents = world.getChest(into->uid);
            outcome = Storage::move(player.inventory, contents, Drops::Slots, request.kind, request.items, &moved);
            if (outcome == Storage::Outcome::Ok) {
                world.setChest(into->uid, contents);
                noteDrop(into->uid);
            }
        }
        if (outcome == Storage::Outcome::NoRoom) {
            if (world.getMaxObjects() != 0 && world.getObjects().size() >= world.getMaxObjects()) {
                reject(player, 0, Building::Result::TooManyObjects);
                return;
            }
            Terrain::Inventory contents;
            outcome = Storage::move(player.inventory, contents, Drops::Slots, request.kind, request.items, &moved);
            if (outcome == Storage::Outcome::Ok) {
                Building::PlacedObject object;
                object.asset = assetId;
                object.position = spot;
                object.owner = player.name;
                const Building::PlacedObject& added = world.add(scene, object);
                world.setChest(added.uid, contents);
                noteDrop(added.uid);
                into = &added;
                sendAt(added.position, Net::encode(objectAddMessage(added)));
            }
        }
        if (outcome != Storage::Outcome::Ok) {
            reject(player, 0, outcome == Storage::Outcome::NotStorable ? Building::Result::NotStorable : Building::Result::NeedIngredients);
            sendInventory(player);
            return;
        }
        terrainDirty = true;
        world.setInventory(player.name, player.inventory);
        sendInventory(player);
        std::cout << "[server] " << player.name << " dropped " << moved << " " << Crafting::kindName(request.kind) << " (drop " << into->id << ") at "
                  << spot.x << ", " << spot.y << ", " << spot.z << std::endl;
    }
    void Server::handlePickUp(Player& player, const Net::PickUpMessage& request) {
        if (refuseWorldChange(player, 0)) {
            return;
        }
        // Within reach (a little more than the client asks for: the player may have moved on).
        const Building::PlacedObject* drop = world.find(request.object);
        const Tomulo::GameObject* self = scene.findById(player.id);
        if (drop == nullptr || !Drops::isDrop(drop->asset) || self == nullptr || glm::distance(self->transform.position, drop->position) > Drops::Reach + 1.5f) {
            reject(player, 0, Building::Result::OutOfReach);
            return;
        }
        if (player.digTokens < 1.0) {
            reject(player, 0, Building::Result::RateLimited);
            return;
        }
        player.digTokens -= 1.0;
        const uint64_t uid = drop->uid;
        const uint32_t id = drop->id;
        const glm::dvec3 at = drop->position;
        const Terrain::ItemKind kind = Drops::kindOf(drop->asset);
        // Whatever it holds (one kind, the one it shows, unless the item kinds were numbered again since it was saved).
        Terrain::Inventory contents = world.getChest(uid);
        uint32_t moved = 0;
        bool full = false;
        for (int k = 1; k < Terrain::ItemKindEnd; k++) {
            const Terrain::ItemKind each = static_cast<Terrain::ItemKind>(k);
            if (contents.items(each) == 0 || !Storage::storable(each) || Terrain::isStatueItem(each)) {
                continue;
            }
            uint32_t some = 0;
            full = Storage::move(contents, player.inventory, Terrain::CarrySlots, each, std::numeric_limits<uint32_t>::max(), &some) == Storage::Outcome::NoRoom || full;
            moved += some;
        }
        if (moved == 0 && full) {
            reject(player, 0, Building::Result::InventoryFull);
            return;
        }
        if (Storage::empty(contents)) {
            // All of it taken (or nothing was left in it): it is gone.
            world.setChest(uid, Terrain::Inventory());
            world.remove(scene, id);
            dropExpiry.erase(uid);
            sendObjectRemoved(id, at);
        } else {
            world.setChest(uid, contents);
        }
        terrainDirty = true;
        if (moved == 0) {
            return;
        }
        world.setInventory(player.name, player.inventory);
        sendInventory(player);
        std::cout << "[server] " << player.name << " picked up " << moved << " " << Crafting::kindName(kind) << " (drop " << id << ")" << std::endl;
    }
    void Server::spillChest(const Terrain::Inventory& contents, const glm::dvec3& at, const std::string& owner) {
        if (Storage::empty(contents)) {
            return;
        }
        // Shown as the first kind it holds (a drop takes any mix: Server::handlePickUp takes it all).
        Terrain::ItemKind shown = 0;
        for (int k = 1; k < Terrain::ItemKindEnd && shown == 0; k++) {
            if (contents.items(static_cast<Terrain::ItemKind>(k)) > 0) {
                shown = static_cast<Terrain::ItemKind>(k);
            }
        }
        if (shown == 0) {
            shown = Terrain::lootItem(Terrain::CoinLoot);
        }
        const Building::Asset* look = Building::findAsset(Drops::Asset);
        Building::PlacedObject object;
        object.asset = Drops::assetFor(shown);
        // Afloat, on the top of the water.
        object.position = at + glm::dvec3(0.0, look != nullptr ? look->size.y * 0.5f : 0.15f, 0.0);
        object.owner = owner;
        const Building::PlacedObject& added = world.add(scene, object);
        world.setChest(added.uid, contents);
        noteDrop(added.uid);
        sendAt(added.position, Net::encode(objectAddMessage(added)));
        terrainDirty = true;
        std::cout << "[server] " << owner << "'s ship's chest floats off (drop " << added.id << ")" << std::endl;
    }
    void Server::noteDrop(uint64_t uid) {
        dropExpiry[uid] = steadySeconds() + Drops::DropSeconds;
    }
    void Server::updateDrops() {
        // Once a second is soon enough.
        if (dropExpiry.empty() || simulation.getTick() % 20 != 0) {
            return;
        }
        const double now = steadySeconds();
        for (auto it = dropExpiry.begin(); it != dropExpiry.end();) {
            if (it->second > now) {
                ++it;
                continue;
            }
            const uint64_t uid = it->first;
            it = dropExpiry.erase(it);
            const Building::PlacedObject* drop = world.findByUid(uid);
            if (drop == nullptr || !Drops::isDrop(drop->asset)) {
                continue;
            }
            const uint32_t id = drop->id;
            const glm::dvec3 at = drop->position;
            std::cout << "[server] drop " << id << " (" << Crafting::kindName(Drops::kindOf(drop->asset)) << ", dropped by " << drop->owner << ") is gone" << std::endl;
            world.setChest(uid, Terrain::Inventory());
            world.remove(scene, id);
            sendObjectRemoved(id, at);
            terrainDirty = true;
        }
    }
    void Server::handleCook(Player& player, const Net::CookMessage& request) {
        if (request.state == Net::CookMessage::Stop) {
            // Take our own piece off the fire on purpose; nothing to do if there is none.
            if (player.cookFire != 0) {
                std::cout << "[server] " << player.name << " took " << Crafting::kindName(player.cookKind) << " off the fire on purpose" << std::endl;
                endCooking(player, Net::CookMessage::Cancelled);
            }
            return;
        }
        if (request.state != Net::CookMessage::Start) {
            reject(player, 0, Building::Result::BadRequest);
            return;
        }
        const Building::PlacedObject* fire = world.find(request.fire);
        const Tomulo::GameObject* self = scene.findById(player.id);
        // A little more reach than the client allows: the player may have moved on.
        if (fire == nullptr || !Cooking::isCampfire(fire->asset) || self == nullptr
            || glm::distance(self->transform.position, fire->position) > Cooking::Reach + 2.5f) {
            reject(player, 0, Building::Result::NoFire);
            return;
        }
        if (player.cookFire != 0) {
            reject(player, 0, Building::Result::AlreadyCooking);
            return;
        }
        // A log burns into charcoal, in a stove only (Cooking::charsInStove).
        const bool charcoal = Cooking::charsInStove(request.kind) && Cooking::isStove(fire->asset);
        if (!charcoal && !Cooking::cooks(request.kind)) {
            reject(player, 0, Building::Result::NothingToCook);
            return;
        }
        if (player.inventory.items(request.kind) == 0) {
            reject(player, 0, Building::Result::NeedIngredients);
            sendInventory(player);
            return;
        }
        // The better meats need a Cooking level (Cooking::MeatLadder); the client says so first.
        if (const int need = charcoal ? 1 : Cooking::cookLevel(Terrain::lootOf(request.kind)); player.experience.level(Skills::Cooking) < need) {
            if (player.peer != nullptr) {
                Net::ChatMessage chat;
                chat.name = "Cooking";
                chat.text = "You need Cooking level " + std::to_string(need) + " to cook " + Crafting::kindName(request.kind);
                send(player.peer, Net::encode(chat, Net::MessageType::Chat), Net::ReliableChannel, true);
            }
            reject(player, 0, Building::Result::NothingToCook);
            return;
        }
        if (player.digTokens < 1.0) {
            reject(player, 0, Building::Result::RateLimited);
            return;
        }
        player.digTokens -= 1.0;
        player.cookFire = fire->id;
        player.cookKind = request.kind;
        // A higher Cooking level has food ready sooner.
        player.cookDoneAt = steadySeconds() + (charcoal ? Cooking::CharcoalSeconds
                                                        : Cooking::cookSeconds(Terrain::lootOf(request.kind)) * Skills::reductionFactor(player.experience.level(Skills::Cooking)));
        broadcast(Net::encode(cookMessage(player, Net::CookMessage::Cooking)), Net::ReliableChannel, true);
        std::cout << "[server] " << player.name << " put " << Crafting::kindName(request.kind) << " on " << fire->asset << " " << fire->id << std::endl;
    }
    Net::CookMessage Server::cookMessage(const Player& player, uint8_t state) const {
        Net::CookMessage message;
        message.state = state;
        message.fire = player.cookFire;
        message.cook = player.id;
        message.kind = player.cookKind;
        message.seconds = state == Net::CookMessage::Cooking ? static_cast<float>(std::max(0.0, player.cookDoneAt - steadySeconds())) : 0.0f;
        return message;
    }
    void Server::endCooking(Player& player, uint8_t state) {
        broadcast(Net::encode(cookMessage(player, state)), Net::ReliableChannel, true);
        player.cookFire = 0;
        player.cookKind = 0;
        player.cookDoneAt = 0.0;
    }
    void Server::updateCooking(Player& player, const Tomulo::GameObject& object) {
        if (player.cookFire == 0) {
            return;
        }
        const Building::PlacedObject* fire = world.find(player.cookFire);
        if (fire == nullptr || !Cooking::isCampfire(fire->asset) || glm::distance(object.transform.position, fire->position) > Cooking::Reach + 2.5f
            || player.inventory.items(player.cookKind) == 0) {
            std::cout << "[server] " << player.name << " took " << Crafting::kindName(player.cookKind) << " off the fire uncooked" << std::endl;
            endCooking(player, Net::CookMessage::Cancelled);
            return;
        }
        if (steadySeconds() < player.cookDoneAt) {
            return;
        }
        // A log in a stove comes out as charcoal: it never burns away and trains nothing.
        if (Cooking::charsInStove(player.cookKind)) {
            if (!Cooking::isStove(fire->asset) || !Cooking::charOne(player.inventory, player.cookKind)) {
                reject(player, 0, Building::Result::NoRoom);
                endCooking(player, Net::CookMessage::Cancelled);
                return;
            }
            world.setInventory(player.name, player.inventory);
            sendInventory(player);
            std::cout << "[server] " << player.name << " burned " << Crafting::kindName(player.cookKind) << " into charcoal" << std::endl;
            endCooking(player, Net::CookMessage::Done);
            return;
        }
        // It may burn: less often the higher the Cooking level over what it needs (Cooking::burnChance).
        {
            static std::mt19937 burnRandom{std::random_device{}()};
            const float chance = Cooking::burnChance(Terrain::lootOf(player.cookKind), player.experience.level(Skills::Cooking)) * (Cooking::isStove(fire->asset) ? Cooking::StoveBurnShare : 1.0f);
            if (chance > 0.0f && std::uniform_real_distribution<float>(0.0f, 1.0f)(burnRandom) < chance && Cooking::burnOne(player.inventory, player.cookKind)) {
                world.setInventory(player.name, player.inventory);
                sendInventory(player);
                std::cout << "[server] " << player.name << " burned " << Crafting::kindName(player.cookKind) << std::endl;
                endCooking(player, Net::CookMessage::Burned);
                return;
            }
        }
        if (!Cooking::cookOne(player.inventory, player.cookKind)) {
            reject(player, 0, Building::Result::NoRoom);
            endCooking(player, Net::CookMessage::Cancelled);
            return;
        }
        world.setInventory(player.name, player.inventory);
        sendInventory(player);
        grantXp(player, Skills::Cooking, Cooking::cookXp(Terrain::lootOf(player.cookKind)));
        std::cout << "[server] " << player.name << " cooked " << Crafting::kindName(player.cookKind) << std::endl;
        endCooking(player, Net::CookMessage::Done);
        firstStepDeed(player, Quests::StepCook);
    }
    void Server::handleEat(Player& player, const Net::EatMessage& request) {
        if (Herblore::drinkable(request.kind)) {
            drinkPotion(player, request.kind);
            return;
        }
        if (!Cooking::edible(request.kind)) {
            reject(player, 0, Building::Result::NotFood);
            return;
        }
        uint32_t& pieces = player.inventory.loot[static_cast<size_t>(Terrain::lootOf(request.kind))];
        if (pieces == 0) {
            reject(player, 0, Building::Result::NeedIngredients);
            sendInventory(player);
            return;
        }
        // Eating takes holding the button for Cooking::EatSeconds; a little less is let through for the network's jitter.
        const double now = steadySeconds();
        if (player.health <= 0.0f || now - player.lastEat < Cooking::EatSeconds * 0.75) {
            reject(player, 0, Building::Result::RateLimited);
            return;
        }
        player.lastEat = now;
        pieces -= 1;
        // Food gives back its hit points (Cooking::healthOf); the salve a share of the whole health, as the potions do.
        const int eaten = Terrain::lootOf(request.kind);
        const float gives = eaten == Herblore::PoulticeLoot ? Cooking::healthOf(eaten) * player.maxHealth() : Cooking::healthOf(eaten);
        player.health = std::min(player.maxHealth(), player.health + gives);
        world.setInventory(player.name, player.inventory);
        sendInventory(player);
        sendVitals(player, 9);
        player.sentBreath = std::clamp(static_cast<int>(std::lround(player.breath * 255.0f)), 0, 255);
        player.sentHealth = player.healthByte();
        std::cout << "[server] " << player.name << " ate " << Crafting::kindName(request.kind) << " (health " << player.health << ")" << std::endl;
    }
    // Drinking a potion (Game/herblore.hpp; asked for as an Eat): one out of the bag, its empty vial back in, and its effect
    // on from now for Herblore::seconds (another of the same starts it over). A boost is worked out from the real level now.
    void Server::drinkPotion(Player& player, Terrain::ItemKind kind) {
        const int potion = Herblore::potionOfItem(kind);
        uint32_t& held = player.inventory.loot[static_cast<size_t>(Terrain::lootOf(kind))];
        if (potion < 0 || held == 0) {
            reject(player, 0, Building::Result::NeedIngredients);
            sendInventory(player);
            return;
        }
        const double now = steadySeconds();
        if (player.health <= 0.0f || now - player.lastEat < Herblore::DrinkSeconds * 0.75) {
            reject(player, 0, Building::Result::RateLimited);
            return;
        }
        player.lastEat = now;
        held -= 1;
        // The vial goes back in the slot the potion leaves (or not at all when the bag has no room for it).
        const Terrain::ItemKind vial = Terrain::lootItem(Herblore::VialLoot);
        if (player.inventory.roomFor(vial) > 0) {
            player.inventory.loot[static_cast<size_t>(Herblore::VialLoot)] += 1;
        }
        world.setInventory(player.name, player.inventory);
        sendInventory(player);
        // Its effects (a combination's are those of the potions it combines): each on from now for its time, a boost worked
        // out from the real level now, healing at once.
        std::cout << "[server] " << player.name << " drank " << Crafting::kindName(kind) << " (";
        const Herblore::Effects effects = Herblore::effectsOf(potion);
        for (const Herblore::Effect& entry : effects.list) {
            const int effect = entry.potion;
            if (effect < 0) {
                continue;
            }
            const float lasts = entry.seconds > 0.0f ? entry.seconds : Herblore::seconds(effect);
            const Skills::Skill boosted = effect == Herblore::AttackPotion ? Skills::Attack
                                        : effect == Herblore::StrengthPotion ? Skills::Strength
                                        : effect == Herblore::DefencePotion ? Skills::Defence
                                        : effect == Herblore::ArcheryPotion ? Skills::Ranged : Skills::Herblore;
            // A skill boost's number is the levels it adds, any other effect's its tier (1 plain, 2 super).
            int boost = boosted != Skills::Herblore ? Herblore::boostFor(player.experience.level(boosted), entry.tier) : entry.tier;
            if (lasts > 0.0f) {
                player.potionUntil[static_cast<size_t>(effect)] = now + lasts;
                player.potionLevels[static_cast<size_t>(effect)] = boost;
            }
            if (effect == Herblore::HealingPotion) {
                // At once: the health back (the boost byte tells the client how much, in percent).
                // At once: the health back (the boost byte tells the client how many hit points).
                const float before = player.health;
                player.health = std::min(player.maxHealth(), player.health + Herblore::healingAmount(entry.tier) * player.maxHealth());
                boost = static_cast<int>(std::lround(Skills::hitpoints(player.health - before)));
                sendVitals(player, 9);
                player.sentHealth = player.healthByte();
            }
            if (player.peer != nullptr) {
                Net::PotionMessage message;
                message.potion = static_cast<uint8_t>(effect);
                message.boost = static_cast<uint16_t>(std::clamp(boost, 0, 65535));
                message.seconds = lasts;
                send(player.peer, Net::encode(message), Net::ReliableChannel, true);
            }
            std::cout << " " << Herblore::effectName(effect);
            if (boost > 0) {
                std::cout << " +" << boost;
            }
            std::cout << " " << lasts << " s";
        }
        std::cout << " )" << std::endl;
    }
    void Server::endPotion(Player& player, int potion) {
        double& until = player.potionUntil[static_cast<size_t>(potion)];
        if (until <= 0.0) {
            return;
        }
        until = 0.0;
        player.potionLevels[static_cast<size_t>(potion)] = 0;
        if (player.peer != nullptr) {
            Net::PotionMessage message;
            message.potion = static_cast<uint8_t>(potion);
            send(player.peer, Net::encode(message), Net::ReliableChannel, true);
        }
    }    namespace {
        Net::FarmMessage::Entry seedEntry(const Farming::Seed& seed, int64_t now) {
            Net::FarmMessage::Entry entry;
            entry.what = Net::FarmMessage::Seed;
            entry.seed = static_cast<uint8_t>(seed.seed);
            entry.xMm = seed.xMm;
            entry.zMm = seed.zMm;
            entry.groundMm = seed.groundMm;
            entry.waterLiters = static_cast<uint16_t>(std::clamp(std::lround(seed.water * 1000.0f), 0L, 65535L));
            entry.seconds = seed.readyAt > 0 ? static_cast<uint32_t>(std::max<int64_t>(1, seed.readyAt - now)) : 0u;
            return entry;
        }
        Net::FarmMessage::Entry grownEntry(const Farming::Grown& grown, int64_t now) {
            Net::FarmMessage::Entry entry;
            entry.what = Farming::isTreeSeed(grown.seed) ? Net::FarmMessage::Tree : Net::FarmMessage::Herb;
            entry.seed = static_cast<uint8_t>(grown.seed);
            entry.xMm = grown.xMm;
            entry.zMm = grown.zMm;
            entry.groundMm = grown.groundMm;
            entry.seconds = static_cast<uint32_t>(std::clamp<int64_t>(now - grown.grownAt, 0, 0x7FFFFFFF));
            return entry;
        }
    }
    // Picking a wild herb plant (Game/herbplants.hpp): the cell must have a plant now (the server's own field decides, as
    // the client's did), not picked already, within reach, not in someone else's parcel, and the herb must fit in the bag.
    void Server::handleHerbPick(Player& player, const Net::HerbPickMessage& request) {
        Herblore::Plants::Plant plant;
        const uint64_t key = Herblore::Plants::keyOf(request.cellX, request.cellZ);
        if (!Herblore::Plants::plantInCell(terrain, request.cellX, request.cellZ, plant) || world.herbsPicked().count(key) > 0) {
            reject(player, 0, Building::Result::BadRequest);
            sendHerbPlants(player.peer);
            return;
        }
        const Tomulo::GameObject* self = scene.findById(player.id);
        const glm::dvec3 spot(plant.xMm * 0.001, plant.ground, plant.zMm * 0.001);
        if (self == nullptr || player.health <= 0.0f
            || glm::distance(self->transform.position + glm::dvec3(0.0f, Tomulo::World::PlayerEyeHeight, 0.0f), spot) > Herblore::Plants::Reach + 1.0f) {
            reject(player, 0, Building::Result::OutOfReach);
            return;
        }
        if (foreignParcel(player, spot) != nullptr) {
            reject(player, 0, Building::Result::ParcelProtected);
            return;
        }
        const double now = steadySeconds();
        if (now - player.lastHerbPick < 0.4) {
            reject(player, 0, Building::Result::RateLimited);
            return;
        }
        const Terrain::ItemKind herb = Terrain::lootItem(Herblore::herbLoot(plant.herb));
        if (player.inventory.roomFor(herb) < 1) {
            reject(player, 0, Building::Result::NoRoom);
            return;
        }
        player.lastHerbPick = now;
        player.inventory.loot[static_cast<size_t>(Herblore::herbLoot(plant.herb))] += 1;
        world.setInventory(player.name, player.inventory);
        // A herb grown from a seed is picked Farming::HerbHarvests times in all; the last pick takes it (its spot is plain
        // soil again), the others leave it to grow back as a wild one does.
        bool gone = false;
        if (const Terrain::Field::PlantedHerb* planted = Herblore::Plants::isPlantedCell(request.cellX) ? terrain.plantedHerb(key) : nullptr) {
            const uint64_t grownKey = Terrain::Trees::keyOf(planted->xMm, planted->zMm);
            auto found = world.farmGrown().find(grownKey);
            if (found != world.farmGrown().end()) {
                Farming::Grown grown = found->second;
                grown.harvestsLeft -= 1;
                if (grown.harvestsLeft <= 0) {
                    gone = true;
                    Net::FarmMessage::Entry entry = grownEntry(grown, static_cast<int64_t>(std::time(nullptr)));
                    entry.what = Net::FarmMessage::Gone;
                    world.removeGrown(grownKey);
                    world.regrowHerb(key);
                    terrain.unplantHerb(key);
                    broadcastFarm(entry);
                } else {
                    world.putGrown(grownKey, grown);
                }
            }
        }
        if (!gone) {
            world.pickHerb(key, static_cast<int64_t>(std::time(nullptr)) + Herblore::Plants::RegrowSeconds);
        }
        sendInventory(player);
        grantXp(player, Skills::Herblore, Herblore::Plants::pickXp(plant.herb));
        questDeed(player, Quests::Kind::Herb, spot, 0, 1);
        // Now and then the plant's seed comes with it (Game/farming.hpp).
        dropSeed(player, Farming::herbSeed(plant.herb));
        if (!gone) {
            broadcastHerbPlant(request.cellX, request.cellZ, static_cast<uint32_t>(Herblore::Plants::RegrowSeconds));
        }
        std::cout << "[server] " << player.name << " picked " << (gone ? "the last of " : "") << Terrain::lootName(Herblore::herbLoot(plant.herb)) << " (" << Herblore::Plants::landName(plant.land)
                  << ") at (" << spot.x << ", " << spot.z << ")" << std::endl;
    }
    void Server::burnHerbs(int32_t squareX, int32_t squareZ) {
        namespace Plants = Herblore::Plants;
        const int32_t size = static_cast<int32_t>(Fire::SquareSize * 1000.0f);
        const int32_t minX = squareX * size;
        const int32_t minZ = squareZ * size;
        const int64_t now = static_cast<int64_t>(std::time(nullptr));
        const uint32_t seconds = static_cast<uint32_t>(Fire::BurntSeconds);
        // Grown from seeds: by the voxel column they stand on.
        for (int32_t zMm = minZ; zMm < minZ + size; zMm += 500) {
            for (int32_t xMm = minX; xMm < minX + size; xMm += 500) {
                const uint64_t key = Plants::plantedKeyOf(xMm, zMm);
                const Terrain::Field::PlantedHerb* planted = terrain.plantedHerb(key);
                if (planted == nullptr) {
                    continue;
                }
                const uint64_t grownKey = Terrain::Trees::keyOf(planted->xMm, planted->zMm);
                auto found = world.farmGrown().find(grownKey);
                if (found != world.farmGrown().end()) {
                    Net::FarmMessage::Entry entry = grownEntry(found->second, now);
                    entry.what = Net::FarmMessage::Gone;
                    world.removeGrown(grownKey);
                    broadcastFarm(entry);
                }
                world.regrowHerb(key);
                terrain.unplantHerb(key);
            }
        }
        // Wild: a cell's one plant, if it stands on this square.
        for (int32_t cellZ = Plants::cellOf(minZ); cellZ <= Plants::cellOf(minZ + size - 1); cellZ++) {
            for (int32_t cellX = Plants::cellOf(minX); cellX <= Plants::cellOf(minX + size - 1); cellX++) {
                Plants::Plant plant;
                const uint64_t key = Plants::keyOf(cellX, cellZ);
                if (Plants::plantInCell(terrain, cellX, cellZ, plant) && world.herbsPicked().count(key) == 0 && plant.xMm >= minX && plant.xMm < minX + size
                    && plant.zMm >= minZ && plant.zMm < minZ + size) {
                    world.pickHerb(key, now + static_cast<int64_t>(seconds));
                    broadcastHerbPlant(cellX, cellZ, seconds);
                }
            }
        }
    }
    // Farming (Game/farming.hpp). A seed goes into the bag with Farming::DropChance when a tree is felled with the axe or a
    // herb plant picked (what does not fit is lost, like wood).
    void Server::dropSeed(Player& player, int seed) {
        static std::mt19937 random{std::random_device{}()};
        if (std::uniform_real_distribution<float>(0.0f, 1.0f)(random) >= Farming::DropChance) {
            return;
        }
        const int loot = Farming::seedLoot(seed);
        if (player.inventory.roomFor(Terrain::lootItem(loot)) < 1) {
            return;
        }
        player.inventory.loot[static_cast<size_t>(loot)] += 1;
        world.setInventory(player.name, player.inventory);
        sendInventory(player);
        std::cout << "[server] " << player.name << " found a " << Farming::seedName(seed) << std::endl;
    }
    void Server::farmChat(Player& player, const std::string& text) {
        if (player.peer == nullptr) {
            return;
        }
        Net::ChatMessage chat;
        chat.name = "Farming";
        chat.text = text;
        send(player.peer, Net::encode(chat, Net::MessageType::Chat), Net::ReliableChannel, true);
    }
    // Planting a seed (Net::FarmPlantMessage): one in the bag, the Farming level it takes, soil at the top of the ground there
    // (the server's own field), within reach, not in someone else's parcel, nothing placed on it, and nothing else planted
    // or growing on its spot (Farming::SpotSize); how many stand around it does not matter.
    void Server::handleFarmPlant(Player& player, const Net::FarmPlantMessage& request) {
        const int seed = Farming::seedOfItem(request.kind);
        if (seed < 0) {
            farmChat(player, "That is not a seed");
            reject(player, 0, Building::Result::BadRequest);
            return;
        }
        const int loot = Farming::seedLoot(seed);
        if (player.inventory.loot[static_cast<size_t>(loot)] == 0) {
            farmChat(player, std::string("You have no ") + Farming::seedName(seed) + " in your bag");
            reject(player, 0, Building::Result::NothingToPlace);
            return;
        }
        const double clock = steadySeconds();
        if (clock - player.lastFarmPlant < 0.4) {
            farmChat(player, "Wait a moment before planting another seed");
            reject(player, 0, Building::Result::RateLimited);
            return;
        }
        const int levelNeeded = Farming::levelNeeded(seed);
        if (player.experience.level(Skills::Farming) < levelNeeded) {
            farmChat(player, "You need Farming level " + std::to_string(levelNeeded) + " to plant a " + Farming::seedName(seed));
            reject(player, 0, Building::Result::NeedLevel);
            return;
        }
        float ground = 0.0f;
        if (!Farming::soilAt(terrain, request.xMm, request.zMm, ground)) {
            farmChat(player, "Seeds only grow in soil: this spot's top is not soil (or something is built on it)");
            reject(player, 0, Building::Result::NothingToPlace);
            return;
        }
        const glm::dvec3 spot(request.xMm * 0.001, ground, request.zMm * 0.001);
        const Tomulo::GameObject* self = scene.findById(player.id);
        if (self == nullptr || player.health <= 0.0f
            || glm::distance(self->transform.position + glm::dvec3(0.0f, Tomulo::World::PlayerEyeHeight, 0.0f), spot) > Farming::Reach + 1.0f) {
            farmChat(player, "Too far away to plant there: get within 4 m");
            reject(player, 0, Building::Result::OutOfReach);
            return;
        }
        if (foreignParcel(player, spot) != nullptr) {
            farmChat(player, "This land belongs to someone else: you cannot plant here");
            reject(player, 0, Building::Result::ParcelProtected);
            return;
        }
        if (world.anyWithin(spot.x, spot.z, 0.6f)) {
            farmChat(player, "Something placed stands too close: plant at least 0.6 m from it");
            reject(player, 0, Building::Result::Occupied);
            return;
        }
        // One plant to a spot (Farming::SpotSize, a voxel column), and no other limit: no other seed on it, no herb grown
        // from a seed, no tree trunk.
        const int32_t spotX = Farming::spotOf(request.xMm), spotZ = Farming::spotOf(request.zMm);
        for (const auto& entry : world.farmSeeds()) {
            if (Farming::spotOf(entry.second.xMm) == spotX && Farming::spotOf(entry.second.zMm) == spotZ) {
                farmChat(player, "A seed is already planted on this spot");
                reject(player, 0, Building::Result::Occupied);
                return;
            }
        }
        if (terrain.plantedHerb(Herblore::Plants::plantedKeyOf(request.xMm, request.zMm)) != nullptr) {
            farmChat(player, "A herb already grows on this spot");
            reject(player, 0, Building::Result::Occupied);
            return;
        }
        if (!Terrain::Trees::around(terrain, spot.x, spot.z, Farming::SpotSize).empty()) {
            farmChat(player, "A tree stands on this spot");
            reject(player, 0, Building::Result::Occupied);
            return;
        }
        // Planting takes a bucket (plain or iron) and Farming::WaterNeeded of the water in the bag, in the bag's units as
        // the bucket pours (Terrain::unitsToLiters).
        const uint32_t waterUnits = static_cast<uint32_t>(
            std::ceil(Farming::WaterNeeded * 1000.0f * static_cast<float>(Terrain::FullFill * Terrain::ItemsPerFill) / Terrain::LitersPerVoxel));
        if (!Terrain::hasBucket(player.inventory) || player.inventory.units[Terrain::Water] < waterUnits) {
            farmChat(player, "You need a bucket and 0.2 m3 of water to plant");
            reject(player, 0, Building::Result::NothingToPlace);
            return;
        }
        player.lastFarmPlant = clock;
        player.inventory.loot[static_cast<size_t>(loot)] -= 1;
        player.inventory.units[Terrain::Water] -= waterUnits;
        world.setInventory(player.name, player.inventory);
        Farming::Seed planted;
        planted.seed = seed;
        planted.xMm = request.xMm;
        planted.zMm = request.zMm;
        planted.groundMm = static_cast<int32_t>(std::lround(ground * 1000.0f));
        planted.owner = player.name;
        // It grows right away (no watering).
        planted.readyAt = static_cast<int64_t>(std::time(nullptr)) + Farming::growSeconds(seed);
        world.putSeed(Terrain::Trees::keyOf(request.xMm, request.zMm), planted);
        sendInventory(player);
        grantXp(player, Skills::Farming, Farming::plantXp(seed));
        broadcastFarm(seedEntry(planted, static_cast<int64_t>(std::time(nullptr))));
        {
            const int64_t secondsToGrow = Farming::growSeconds(seed);
            farmChat(player, std::string("Planted ") + Farming::seedName(seed) + " and watered it with 0.2 m3 from your bucket: it is growing and comes up in " + std::to_string(secondsToGrow / 60) + " min"
                                 + (secondsToGrow % 60 != 0 ? " " + std::to_string(secondsToGrow % 60) + " s" : std::string()));
        }
        std::cout << "[server] farm: " << player.name << " planted a " << Farming::seedName(seed) << " at (" << spot.x << ", " << spot.z << "), up in " << Farming::growSeconds(seed) << " s" << std::endl;
    }
    void Server::sendFarm(_ENetPeer* peer) {
        if (peer == nullptr) {
            return;
        }
        const int64_t now = static_cast<int64_t>(std::time(nullptr));
        Net::FarmMessage message;
        auto flush = [&](bool always) {
            if (message.entries.size() >= Net::MaxFarmEntries || (always && !message.entries.empty())) {
                send(peer, Net::encode(message), Net::ReliableChannel, true);
                message.entries.clear();
            }
        };
        for (const auto& entry : world.farmGrown()) {
            message.entries.push_back(grownEntry(entry.second, now));
            flush(false);
        }
        for (const auto& entry : world.farmSeeds()) {
            message.entries.push_back(seedEntry(entry.second, now));
            flush(false);
        }
        flush(true);
    }
    void Server::broadcastFarm(const Net::FarmMessage::Entry& entry) {
        Net::FarmMessage message;
        message.entries.push_back(entry);
        broadcast(Net::encode(message), Net::ReliableChannel, true);
    }
    // Once a second: a seed saved before seeds grew without water starts growing, and one
    // that has grown turns into its tree or herb plant (the xp to whoever planted it, online or not). Trees grown from seeds
    // that were felled since are forgotten (the field's felled trees go on as they always do).
    void Server::updateFarm() {
        const int64_t now = static_cast<int64_t>(std::time(nullptr));
        std::vector<uint64_t> ready;
        std::vector<std::pair<uint64_t, Farming::Seed>> watered;
        for (const auto& entry : world.farmSeeds()) {
            const Farming::Seed& seed = entry.second;
            if (seed.readyAt == 0) {
                Farming::Seed growing = seed;
                growing.readyAt = now + Farming::growSeconds(seed.seed);
                watered.push_back({entry.first, growing});
            } else if (seed.readyAt <= now) {
                ready.push_back(entry.first);
            }
        }
        auto ownerOf = [this](const std::string& name) -> Player* {
            for (auto& entry : players) {
                if (!entry.second.bot && entry.second.name == name) {
                    return &entry.second;
                }
            }
            return nullptr;
        };
        for (const auto& entry : watered) {
            world.putSeed(entry.first, entry.second);
            broadcastFarm(seedEntry(entry.second, now));
            if (Player* owner = ownerOf(entry.second.owner)) {
                farmChat(*owner, std::string("Your ") + Farming::seedName(entry.second.seed) + " is growing");
            }
            std::cout << "[server] farm: a " << Farming::seedName(entry.second.seed) << " of " << entry.second.owner << " started growing at (" << entry.second.xMm * 0.001 << ", "
                      << entry.second.zMm * 0.001 << "), up in " << (entry.second.readyAt - now) << " s" << std::endl;
        }
        for (uint64_t key : ready) {
            const Farming::Seed seed = world.farmSeeds().at(key);
            world.removeSeed(key);
            float ground = 0.0f;
            const bool soil = Farming::soilAt(terrain, seed.xMm, seed.zMm, ground);
            Farming::Grown grown;
            grown.seed = seed.seed;
            grown.xMm = seed.xMm;
            grown.zMm = seed.zMm;
            grown.groundMm = soil ? static_cast<int32_t>(std::lround(ground * 1000.0f)) : seed.groundMm;
            grown.grownAt = now;
            bool grew = soil;
            const uint64_t cell = Herblore::Plants::plantedKeyOf(seed.xMm, seed.zMm);
            if (grew && Farming::isHerbSeed(seed.seed) && terrain.plantedHerb(cell) != nullptr) {
                grew = false;
            }
            if (grew && Farming::isTreeSeed(seed.seed) && !Terrain::Trees::around(terrain, seed.xMm * 0.001, seed.zMm * 0.001, Farming::SpotSize).empty()) {
                grew = false;
            }
            Player* owner = ownerOf(seed.owner);
            if (!grew) {
                std::cout << "[server] farm: a " << Farming::seedName(seed.seed) << " of " << seed.owner << " at (" << seed.xMm * 0.001 << ", " << seed.zMm * 0.001
                          << ") could not grow: " << (!soil ? "no soil on top there any more" : Farming::isHerbSeed(seed.seed) ? "a herb grows on its spot" : "a tree stands on its spot") << std::endl;
                // Its ground was dug away, or something grows there now.
                Net::FarmMessage::Entry gone = seedEntry(seed, now);
                gone.what = Net::FarmMessage::Gone;
                broadcastFarm(gone);
                if (owner != nullptr) {
                    farmChat(*owner, std::string("Your ") + Farming::seedName(seed.seed) + " could not grow there");
                }
                continue;
            }
            if (Farming::isTreeSeed(seed.seed)) {
                terrain.plantTree(key, static_cast<uint8_t>(Farming::grows(seed.seed)), grown.groundMm);
                terrainDirty = true;
            } else {
                terrain.plantHerb(cell, Farming::grows(seed.seed), grown.xMm, grown.zMm, grown.groundMm);
            }
            world.putGrown(key, grown);
            broadcastFarm(grownEntry(grown, now));
            if (owner != nullptr) {
                grantXp(*owner, Skills::Farming, Farming::growXp(seed.seed));
                farmChat(*owner, std::string("Your ") + Farming::seedName(seed.seed) + " has grown");
            } else if (!seed.owner.empty()) {
                Skills::Experience experience = world.getExperience(seed.owner);
                int level = 0;
                Skills::add(experience, Skills::Farming, Farming::growXp(seed.seed), level);
                world.setExperience(seed.owner, experience);
            }
            std::cout << "[server] farm: a " << Farming::seedName(seed.seed) << " of " << seed.owner << " grew at (" << seed.xMm * 0.001 << ", " << seed.zMm * 0.001 << ")" << std::endl;
        }
        std::vector<uint64_t> felled;
        for (const auto& entry : world.farmGrown()) {
            // A felled planted tree is unplanted (Field::fellTree).
            if (Farming::isTreeSeed(entry.second.seed) && terrain.plantedTreeAge(entry.first) < 0.0) {
                felled.push_back(entry.first);
            }
        }
        for (uint64_t key : felled) {
            world.removeGrown(key);
        }
    }
    void Server::sendHerbPlants(_ENetPeer* peer) {
        if (peer == nullptr) {
            return;
        }
        const int64_t now = static_cast<int64_t>(std::time(nullptr));
        Net::HerbPlantsMessage message;
        for (const auto& entry : world.herbsPicked()) {
            message.plants.push_back({Herblore::Plants::keyX(entry.first), Herblore::Plants::keyZ(entry.first),
                                      static_cast<uint32_t>(std::max<int64_t>(1, entry.second - now))});
            if (message.plants.size() == Net::MaxHerbPlants) {
                send(peer, Net::encode(message), Net::ReliableChannel, true);
                message.plants.clear();
            }
        }
        if (!message.plants.empty()) {
            send(peer, Net::encode(message), Net::ReliableChannel, true);
        }
    }
    void Server::broadcastHerbPlant(int32_t cellX, int32_t cellZ, uint32_t seconds) {
        Net::HerbPlantsMessage message;
        message.plants.push_back({cellX, cellZ, seconds});
        broadcast(Net::encode(message), Net::ReliableChannel, true);
    }
    void Server::regrowHerbs() {
        const int64_t now = static_cast<int64_t>(std::time(nullptr));
        std::vector<uint64_t> grown;
        for (const auto& entry : world.herbsPicked()) {
            if (entry.second <= now) {
                grown.push_back(entry.first);
            }
        }
        for (uint64_t key : grown) {
            world.regrowHerb(key);
            broadcastHerbPlant(Herblore::Plants::keyX(key), Herblore::Plants::keyZ(key), 0);
        }
    }
    void Server::handleCutGem(Player& player, const Net::CutGemMessage& request) {
        const int gem = Terrain::isLoot(request.kind) ? Gems::uncutGemOf(Terrain::lootOf(request.kind)) : -1;
        if (gem < 0) {
            reject(player, 0, Building::Result::BadRequest);
            return;
        }
        const int chiselTier = Terrain::bestChiselTier(player.inventory);
        if (chiselTier < 0) {
            reject(player, 0, Building::Result::NeedTool);
            return;
        }
        uint32_t& uncut = player.inventory.loot[static_cast<size_t>(Gems::uncutLoot(gem))];
        if (uncut == 0) {
            reject(player, 0, Building::Result::NeedIngredients);
            sendInventory(player);
            return;
        }
        if (player.experience.level(Skills::Crafting) < Gems::cutLevel(gem)) {
            reject(player, 0, Building::Result::NeedLevel);
            return;
        }
        // One cut takes Gems::CutSeconds (less with a better chisel); a little less is let through for the network's jitter.
        const double now = steadySeconds();
        if (now - player.lastCut < Gems::CutSeconds / Terrain::toolTierSpeed(chiselTier) * 0.75) {
            reject(player, 0, Building::Result::RateLimited);
            return;
        }
        // The uncut stone leaves the bag first: its place may be the one the cut gem takes.
        uncut -= 1;
        if (player.inventory.roomFor(Terrain::lootItem(Gems::loot(gem))) == 0) {
            uncut += 1;
            reject(player, 0, Building::Result::NoRoom);
            return;
        }
        player.lastCut = now;
        player.inventory.loot[static_cast<size_t>(Gems::loot(gem))] += 1;
        world.setInventory(player.name, player.inventory);
        sendInventory(player);
        grantXp(player, Skills::Crafting, Gems::cutXp(gem));
        std::cout << "[server] " << player.name << " cut " << Terrain::lootName(Gems::uncutLoot(gem)) << std::endl;
    }
    void Server::handleFish(Player& player, const Net::FishMessage& request) {
        static std::mt19937 random{std::random_device{}()};
        std::uniform_real_distribution<float> unit(0.0f, 1.0f);
        const double now = steadySeconds();
        const Tomulo::GameObject* self = scene.findById(player.id);
        Net::FishMessage reply;
        if (request.action == Net::FishMessage::Cast) {
            float surface = 0.0f;
            const glm::vec2 flat(request.point.x - (self != nullptr ? self->transform.position.x : 1.0e9f), request.point.z - (self != nullptr ? self->transform.position.z : 1.0e9f));
            // The rod in hand (its tier in kind), if it is in the bag and the Fishing level casts it; else the best one that is.
            const int level = player.experience.level(Skills::Fishing);
            const int rod = request.kind < Fishing::RodTiers && level >= Fishing::rodLevel(request.kind) && player.inventory.items(Fishing::rodItem(request.kind)) > 0
                                ? request.kind
                                : Fishing::bestRod(player.inventory, level);
            if (rod < 0 || self == nullptr
                || glm::length(flat) > Fishing::CastReach + 2.0f || !Fishing::waterAt(terrain, request.point, surface)) {
                player.fishing = false;
                reply.action = Net::FishMessage::Missed;
                reply.kind = Net::FishMessage::NoCast;
                send(player.peer, Net::encode(reply), Net::ReliableChannel, true);
                return;
            }
            player.fishing = true;
            player.hooked = false;
            player.bobber = glm::dvec3(request.point.x, surface, request.point.z);
            // From a fishing skiff (rowing it or sitting in it) the live well's bait brings the fish: a bite sooner, and the angler
            // fishes as if some levels higher (World::SkiffBiteWait, SkiffFishingLevels).
            const bool skiff = (player.boatWood >= 0 || player.passengerOf != 0) && static_cast<Tomulo::World::BoatKind>(player.boatKind) == Tomulo::World::BoatKind::Skiff;
            // A higher Fishing level gets a bite sooner.
            const float wait = (Fishing::MinWait + unit(random) * (Fishing::MaxWait - Fishing::MinWait)) * Skills::reductionFactor(level)
                               * (skiff ? Tomulo::World::SkiffBiteWait : 1.0f);
            player.biteAt = now + wait;
            // What bites depends on the water under the float, the night, the rain and the rod.
            const double wallClock = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
            const float depth = surface - terrain.drawnGround(request.point.x, request.point.z);
            const int biteLevel = skiff ? std::min(Skills::MaxLevel, level + Tomulo::World::SkiffFishingLevels) : level;
            player.fishKind = Fishing::fishFor(unit(random), depth, Fishing::nightAt(wallClock), raining, biteLevel, rod);
            reply.action = Net::FishMessage::Cast;
            reply.point = player.bobber;
            reply.seconds = wait;
            send(player.peer, Net::encode(reply), Net::ReliableChannel, true);
            return;
        }
        if (request.action == Net::FishMessage::Release) {
            releaseKoi(player, request.point);
            return;
        }
        if (request.action != Net::FishMessage::Reel && request.action != Net::FishMessage::Land) {
            return;
        }
        reply.action = Net::FishMessage::Missed;
        reply.kind = Net::FishMessage::NoCast;
        const Terrain::ItemKind fish = Terrain::lootItem(Fishing::lootOf(player.fishKind));
        if (player.fishing && !player.hooked && request.action == Net::FishMessage::Reel) {
            if (now < player.biteAt) {
                reply.kind = Net::FishMessage::TooEarly;
            } else if (now > player.biteAt + Fishing::BiteSeconds + Fishing::ReelSlack) {
                reply.kind = Net::FishMessage::TooLate;
            } else if (player.inventory.roomFor(fish) < 1) {
                reply.kind = Net::FishMessage::BagFull;
            } else {
                // On the hook: now the fight.
                player.hooked = true;
                player.hookedAt = now;
                reply.action = Net::FishMessage::Hooked;
                reply.kind = static_cast<uint8_t>(player.fishKind);
                send(player.peer, Net::encode(reply), Net::ReliableChannel, true);
                return;
            }
        } else if (player.fishing && player.hooked) {
            if (request.action == Net::FishMessage::Reel) {
                reply.kind = Net::FishMessage::Lost;
            } else if (now - player.hookedAt < Fishing::minFightSeconds(player.fishKind)) {
                // Landed faster than anyone could: not believed.
                reply.kind = Net::FishMessage::Lost;
            } else if (player.inventory.roomFor(fish) < 1) {
                reply.kind = Net::FishMessage::BagFull;
            } else {
                player.inventory.loot[static_cast<size_t>(Fishing::lootOf(player.fishKind))] += 1;
                world.setInventory(player.name, player.inventory);
                sendInventory(player);
                grantXp(player, Skills::Fishing, Skills::fishingXpFor(static_cast<int>(Fishing::rarityOf(player.fishKind))));
                if (const GameObject* angler = scene.findById(player.id)) {
                    questDeed(player, Quests::Kind::Fish, angler->transform.position, 0, 1);
                }
                reply.action = Net::FishMessage::Caught;
                reply.kind = static_cast<uint8_t>(player.fishKind);
                std::cout << "[server] " << player.name << " caught a " << Terrain::lootName(Fishing::lootOf(player.fishKind)) << " ("
                          << Fishing::rarityName(Fishing::rarityOf(player.fishKind)) << ")" << std::endl;
            }
        }
        player.fishing = false;
        player.hooked = false;
        send(player.peer, Net::encode(reply), Net::ReliableChannel, true);
    }
    void Server::handleStatueName(Player& player, const Net::StatueNameMessage& request) {
        if (!world.renameStatue(player.name, request.place, Sculpt::cleanName(request.name))) {
            reject(player, 0, Building::Result::NothingToPlace);
            return;
        }
        sendStatueInfo(player, request.place);
    }
    void Server::handleStatuePack(Player& player, const Net::StatuePackMessage& request) {
        // Off a sculpting table, or (from Sculpt::FreeChiselLevel) a standing statue taken up whole.
        const Building::PlacedObject* table = sculptTableFor(player, request.table, true);
        if (table == nullptr || !freeChiselFor(player, *table, "Taking a statue up with the chisel", "a pickaxe knocks it loose") || othersPiece(player, *table)) {
            return;
        }
        const bool standing = Building::isStatue(table->asset);
        const Sculpt::Block* stored = world.getSculpt(table->uid);
        if (stored == nullptr) {
            reject(player, 0, Building::Result::NothingToPlace);
            return;
        }
        // It goes in the bag: a free place of the player's sculptures, and a free bag slot.
        const int place = world.freeStatuePlace(player.name);
        if (place < 0 || player.inventory.roomFor(static_cast<uint8_t>(Terrain::StatueItemBase + place)) < 1) {
            reject(player, 0, Building::Result::InventoryFull);
            return;
        }
        Sculpt::Carried statue;
        statue.block = *stored;
        statue.state = world.getSculptState(table->uid);
        // It is not lit or spinning while carried; its behaviours go with it.
        statue.state.lit = false;
        statue.state.spinning = false;
        statue.name = "Sculpture " + std::to_string(place + 1);
        if (const auto named = world.statueNames.find(table->uid); named != world.statueNames.end() && !named->second.empty()) {
            statue.name = named->second;
        }
        world.putStatue(player.name, place, statue);
        player.inventory.statues[static_cast<size_t>(place)] = 1;
        world.setInventory(player.name, player.inventory);
        // And its blueprint, when there is room for it (a cloning machine draws one of any sculpture later too).
        const int drawn = world.freeStatuePlace(player.name);
        const bool blueprint = drawn >= 0 && player.inventory.roomFor(static_cast<uint8_t>(Terrain::StatueItemBase + drawn)) >= 1;
        if (blueprint) {
            Sculpt::Carried plan = statue;
            plan.blueprint = true;
            world.putStatue(player.name, drawn, plan);
            player.inventory.statues[static_cast<size_t>(drawn)] = 1;
            world.setInventory(player.name, player.inventory);
        }
        const uint32_t id = table->id;
        const uint64_t uid = table->uid;
        world.setSculpt(uid, Sculpt::Block());
        world.setSculptState(uid, Sculpt::State());
        if (standing) {
            // The statue itself goes: what it was is in the bag now (its strokes are no longer anyone's to undo).
            const glm::dvec3 where = table->position;
            for (auto& entry : players) {
                std::deque<SculptStroke>& strokes = entry.second.sculptUndo;
                strokes.erase(std::remove_if(strokes.begin(), strokes.end(), [&](const SculptStroke& stroke) { return stroke.table == uid; }), strokes.end());
            }
            world.statueNames.erase(uid);
            woodHits.erase(id);
            world.remove(scene, id);
            sendObjectRemoved(id, where);
            reclaimLooseTorches();
        } else {
            broadcastSculpt(*table);
        }
        sendStatueInfo(player, place);
        if (blueprint) {
            sendStatueInfo(player, drawn);
            tellPlayer(player, "You also got its blueprint (" + Sculpt::billText(statue.block) + "): a cloning machine makes copies of it");
        }
        sendInventory(player);
        sendStatues(player);
        std::cout << "[server] " << player.name << (standing ? " took up statue " : " lifted the sculpture off table ") << id << " into place " << place << std::endl;
    }

    void Server::handleClone(Player& player, const Net::CloneMessage& request) {
        const Building::PlacedObject* machine = world.find(request.machine);
        const Building::Asset* asset = machine != nullptr ? Building::findAsset(machine->asset) : nullptr;
        const Tomulo::GameObject* self = scene.findById(player.id);
        if (asset == nullptr || asset->woodPiece != Terrain::PieceCloner || self == nullptr
            || glm::distance(self->transform.position, machine->position) > Sculpt::Reach + 2.5f) {
            reject(player, 0, Building::Result::OutOfReach);
            return;
        }
        if (!takeBuildToken(player, 1.0)) {
            reject(player, 0, Building::Result::RateLimited);
            return;
        }
        const std::map<int, Sculpt::Carried>* mine = world.statuesOf(player.name);
        auto found = mine != nullptr ? mine->find(request.place) : std::map<int, Sculpt::Carried>::const_iterator();
        if (mine == nullptr || found == mine->end()) {
            reject(player, 0, Building::Result::NothingToPlace);
            sendAllStatues(player);
            return;
        }
        // A copy, not a reference: putStatue below changes the map.
        const Sculpt::Carried source = found->second;
        const int place = world.freeStatuePlace(player.name);
        if (place < 0 || player.inventory.roomFor(static_cast<uint8_t>(Terrain::StatueItemBase + place)) < 1) {
            reject(player, 0, Building::Result::InventoryFull);
            return;
        }
        Sculpt::Carried made = source;
        made.state.lit = false;
        made.state.spinning = false;
        const std::string name = source.name.empty() ? std::string("the sculpture") : "\"" + source.name + "\"";
        if (source.blueprint) {
            // Everything of the bill is there, or nothing is taken: checked, then taken, then the sculpture, all in this
            // one request (the server handles one at a time), so nothing is made twice or from too little.
            const Sculpt::Bill bill = Sculpt::bill(source.block);
            std::string missing;
            for (int m = 1; m < Terrain::MaterialCount; m++) {
                const uint32_t want = bill[static_cast<size_t>(m)];
                const uint32_t have = player.inventory.units[static_cast<size_t>(m)];
                if (want > have) {
                    missing += (missing.empty() ? "" : ", ") + Sculpt::amountText(static_cast<uint8_t>(m), want - have);
                }
            }
            for (int shade = 0; shade < Sculpt::WoolShades; shade++) {
                const uint32_t want = bill[static_cast<size_t>(Sculpt::woolBillIndex(shade))];
                const uint32_t have = Sculpt::woolCellsHave(player.inventory, shade);
                if (want > have) {
                    missing += (missing.empty() ? "" : ", ") + Sculpt::amountText(static_cast<uint8_t>(Sculpt::woolBillIndex(shade)), want - have);
                }
            }
            if (!missing.empty()) {
                tellPlayer(player, "The cloning machine needs " + Sculpt::billText(source.block) + " for " + name + ". Missing: " + missing);
                reject(player, 0, Building::Result::NeedIngredients);
                return;
            }
            for (int m = 1; m < Terrain::MaterialCount; m++) {
                player.inventory.units[static_cast<size_t>(m)] -= bill[static_cast<size_t>(m)];
            }
            for (int shade = 0; shade < Sculpt::WoolShades; shade++) {
                Sculpt::spendWool(player.inventory, shade, bill[static_cast<size_t>(Sculpt::woolBillIndex(shade))]);
            }
            made.blueprint = false;
        } else {
            // A sculpture in, its blueprint out (the sculpture stays): how older sculptures get theirs.
            made.blueprint = true;
        }
        world.putStatue(player.name, place, made);
        player.inventory.statues[static_cast<size_t>(place)] = 1;
        world.setInventory(player.name, player.inventory);
        sendStatueInfo(player, place);
        sendInventory(player);
        sendStatues(player);
        tellPlayer(player, source.blueprint ? "The cloning machine made " + name + " from " + Sculpt::billText(source.block) + ": with the chisel, L puts it down"
                                            : "The cloning machine drew the blueprint of " + name + " (" + Sculpt::billText(source.block) + ")");
        std::cout << "[server] " << player.name << (source.blueprint ? " cloned the sculpture " : " drew the blueprint of ") << name << " at machine "
                  << machine->id << " into place " << place << std::endl;
    }

    void Server::handleDismantle(Player& player, const Net::DismantleMessage& request) {
        const Building::PlacedObject* machine = world.find(request.machine);
        const Building::Asset* asset = machine != nullptr ? Building::findAsset(machine->asset) : nullptr;
        const Tomulo::GameObject* self = scene.findById(player.id);
        if (asset == nullptr || asset->woodPiece != Terrain::PieceDismantler || self == nullptr
            || glm::distance(self->transform.position, machine->position) > Sculpt::Reach + 2.5f) {
            reject(player, 0, Building::Result::OutOfReach);
            return;
        }
        if (!takeBuildToken(player, 1.0)) {
            reject(player, 0, Building::Result::RateLimited);
            return;
        }
        const Terrain::ItemKind kind = static_cast<Terrain::ItemKind>(request.kind);
        if (Terrain::isStatueItem(kind)) {
            // A sculpture: back into exactly what its cells cost (Sculpt::bill, the carving refund), the sculpture gone. Every
            // material in it comes back, dug ones too, in exact bag units (part items as carving gives them): it costs the
            // same to make, so nothing is gained.
            int place = kind - Terrain::StatueItemBase;
            const std::map<int, Sculpt::Carried>* mine = world.statuesOf(player.name);
            auto found = mine != nullptr ? mine->find(place) : std::map<int, Sculpt::Carried>::const_iterator();
            if (mine == nullptr || found == mine->end()) {
                reject(player, 0, Building::Result::NeedIngredients);
                sendAllStatues(player);
                return;
            }
            if (found->second.blueprint) {
                tellPlayer(player, "A blueprint has no material in it to give back: destroy it, or keep it for the cloning machine");
                reject(player, 0, Building::Result::BadRequest);
                return;
            }
            const Sculpt::Bill bill = Sculpt::bill(found->second.block);
            Terrain::Inventory after = player.inventory;
            after.statues[static_cast<size_t>(place)] = 0;
            for (int m = 1; m < Terrain::MaterialCount; m++) {
                const uint32_t units = bill[static_cast<size_t>(m)];
                if (units == 0) {
                    continue;
                }
                if (after.roomFor(Terrain::materialItem(static_cast<uint8_t>(m))) < units) {
                    tellPlayer(player, "The dismantler would give back " + Sculpt::billText(found->second.block) + ", but that does not fit in your bag");
                    reject(player, 0, Building::Result::InventoryFull);
                    return;
                }
                after.units[static_cast<size_t>(m)] += units;
            }
            for (int shade = 0; shade < Sculpt::WoolShades; shade++) {
                const uint32_t cells = bill[static_cast<size_t>(Sculpt::woolBillIndex(shade))];
                if (cells > 0 && !Sculpt::giveWool(after, shade, cells)) {
                    tellPlayer(player, "The dismantler would give back " + Sculpt::billText(found->second.block) + ", but that does not fit in your bag");
                    reject(player, 0, Building::Result::InventoryFull);
                    return;
                }
            }
            const std::string text = Sculpt::billText(found->second.block);
            Sculpt::Carried gone;
            if (!world.takeStatue(player.name, place, gone)) {
                reject(player, 0, Building::Result::NeedIngredients);
                return;
            }
            player.inventory = after;
            world.setInventory(player.name, player.inventory);
            sendStatueInfo(player, place);
            sendInventory(player);
            sendStatues(player);
            tellPlayer(player, "The dismantler took \"" + (gone.name.empty() ? std::string("the sculpture") : gone.name) + "\" apart: " + text);
            std::cout << "[server] " << player.name << " dismantled the sculpture \"" << gone.name << "\" into " << text << std::endl;
            return;
        }
        Crafting::Reversal reversal;
        std::string why;
        const Crafting::Outcome outcome = Crafting::dismantle(player.inventory, kind, reversal, why);
        if (outcome != Crafting::Outcome::Ok) {
            tellPlayer(player, "The dismantler cannot: " + why);
            reject(player, 0, outcome == Crafting::Outcome::NoRoom ? Building::Result::InventoryFull : Building::Result::NeedIngredients);
            return;
        }
        // Dug materials come back as what the crafts really took: less what this player's crafts are owed (a part item
        // that counted whole), so a fraction of an item where it was one.
        std::array<uint32_t, Terrain::MaterialCount> owed = world.craftShortfall(player.name);
        bool repaid = false;
        std::string text;
        for (const Crafting::Stack& stack : reversal.back) {
            if (Terrain::isMaterialItem(stack.kind)) {
                const uint8_t material = Terrain::itemMaterial(stack.kind);
                const uint32_t given = stack.items * Terrain::itemUnits(material);
                const uint32_t back = std::min(owed[material], given);
                if (back > 0) {
                    player.inventory.units[material] -= back;
                    owed[material] -= back;
                    repaid = true;
                }
                text += (text.empty() ? "" : ", ") + Sculpt::amountText(material, given - back);
                continue;
            }
            text += (text.empty() ? "" : ", ") + std::to_string(stack.items) + " " + Crafting::kindName(stack.kind);
        }
        if (repaid) {
            world.setCraftShortfall(player.name, owed);
        }
        world.setInventory(player.name, player.inventory);
        sendInventory(player);
        tellPlayer(player, "The dismantler took " + std::to_string(reversal.taken) + " " + Crafting::kindName(kind) + " apart: "
                               + (text.empty() ? std::string("nothing was left of it") : text));
        std::cout << "[server] " << player.name << " dismantled " << reversal.taken << " " << Crafting::kindName(kind) << " into " << text << std::endl;
    }

    void Server::handleSeat(Player& player, const Net::SeatMessage& request) {
        Tomulo::GameObject* self = scene.findById(player.id);
        if (self == nullptr) {
            return;
        }
        if (player.passengerOf != 0 && (request.object & Net::SeatMessage::RowerBit) != 0 && (request.object & Net::SeatMessage::MountBit) == 0) {
            // Aboard a ship, E moves along it to the next free place (its own rower's id), or over onto another boat alongside
            // (a boarding party).
            const uint32_t other = request.object & ~Net::SeatMessage::RowerBit;
            if (other == player.passengerOf) {
                nextSeat(player);
                return;
            }
            auto rower = players.find(other);
            if (rower == players.end() || rower->second.remote() || rower->second.boatWood < 0) {
                reject(player, 0, Building::Result::NoSeat);
                return;
            }
            boardAsPassenger(player, *self, rower->second);
            return;
        }
        if (request.object == 0 || player.boatWood >= 0 || player.passengerOf != 0 || player.riding) {
            // E gets up (in a boat: out of it; on horseback: off it).
            if (player.riding) {
                // Off wherever the rider is: on a roof or a wall top, or out of the sky (falling from there, as from any height).
                dismount(player, *self, true);
            } else if (player.passengerOf != 0) {
                leavePassenger(player, *self);
            } else if (player.boatWood >= 0) {
                leaveBoat(player, *self);
            } else {
                standUp(player, *self);
            }
            return;
        }
        if ((request.object & Net::SeatMessage::RowerBit) != 0 && (request.object & Net::SeatMessage::MountBit) != 0) {
            // Onto a horse or a unicorn.
            standUp(player, *self);
            mountAnimal(player, *self, request.object & ~Net::SeatMessage::MountBit);
            return;
        }
        if ((request.object & Net::SeatMessage::RowerBit) != 0) {
            // Into someone's boat, in front of them.
            auto rower = players.find(request.object & ~Net::SeatMessage::RowerBit);
            if (rower == players.end() || rower->second.remote()) {
                reject(player, 0, Building::Result::NoSeat);
                return;
            }
            standUp(player, *self);
            boardAsPassenger(player, *self, rower->second);
            return;
        }
        const Building::PlacedObject* piece = world.find(request.object);
        const Building::Asset* asset = piece != nullptr ? Building::findAsset(piece->asset) : nullptr;
        // A little more reach than the client allows: the player may have moved on (and a boat is long: from its middle, half
        // its length more, a rowing boat's 3.5 m in all, a longship's 6.15 m, measured along the water: a sloop's box is tall).
        const bool boat = asset != nullptr && Building::isBoat(*asset);
        const glm::dvec3 offset = piece != nullptr ? self->transform.position - piece->position : glm::dvec3(0.0);
        const double away = boat ? glm::length(glm::dvec2(offset.x, offset.z)) : glm::length(offset);
        if (asset == nullptr || Building::seatPose(*asset) == Building::SeatPose::None
            || away > Building::SeatReach + (boat ? 2.4f + asset->size.x * 0.5f : 2.5f)) {
            reject(player, 0, Building::Result::NoSeat);
            return;
        }
        if (Building::isBoat(*asset)) {
            standUp(player, *self);
            boardBoat(player, *self, *piece);
            return;
        }
        // The place nearest the player, or a bench's other half when someone is already on that one.
        auto taken = [&](int place) {
            for (const auto& entry : players) {
                if (entry.first != player.id && entry.second.seat == piece->id && entry.second.seatPlace == place) {
                    return true;
                }
            }
            return false;
        };
        const glm::dvec3 from = player.seat != 0 ? self->transform.position + glm::dvec3(0.0f, Building::HipHeight, 0.0f) : self->transform.position;
        int place = Building::nearestSeatPlace(*asset, piece->position, piece->rotation, from);
        if (taken(place)) {
            place = Building::seatPlaces(*asset) > 1 && !taken(1 - place) ? 1 - place : -1;
        }
        if (place < 0) {
            reject(player, 0, Building::Result::SeatTaken);
            return;
        }
        const float facing = Building::seatFacing(*asset, piece->position, piece->rotation, from);
        glm::dvec3 body;
        float yaw = 0.0f;
        if (!Building::seatSpot(*asset, piece->position, piece->rotation, place, facing, body, yaw)) {
            reject(player, 0, Building::Result::NoSeat);
            return;
        }
        player.seat = piece->id;
        player.seatPlace = place;
        player.seatFacing = facing;
        player.seatPose = Building::seatPose(*asset);
        self->transform.position = body;
        self->transform.rotation = glm::vec3(0.0f, yaw, 0.0f);
        self->snap();
        player.verticalSpeed = 0.0f;
        player.push = glm::vec3(0.0f);
        player.crouched = false;
        player.fallSpeed = 0.0f;
        std::cout << "[server] " << player.name << (player.seatPose == Building::SeatPose::Lie ? " lies down in " : " sits down on ") << piece->asset << std::endl;
        // Lying down in a bed of one's own, or one in one's own parcel (or on no one's land), sets the spawn point.
        if (asset->woodPiece == Terrain::PieceBed && (piece->owner == player.name || foreignParcel(player, piece->position) == nullptr)) {
            if (world.getSpawnBed(player.name) != piece->uid) {
                world.setSpawnBed(player.name, piece->uid);
                std::cout << "[server] " << player.name << " set the spawn point to bed " << piece->uid << std::endl;
            }
            tellPlayer(player, "Spawn point set to your bed");
            firstStepDeed(player, Quests::StepBed);
        }
    }
    bool Server::bedSpawn(Player& player, glm::dvec3& feet) {
        const uint64_t uid = world.getSpawnBed(player.name);
        if (uid == 0) {
            return false;
        }
        const Building::PlacedObject* bed = world.findByUid(uid);
        const Building::Asset* asset = bed != nullptr ? Building::findAsset(bed->asset) : nullptr;
        if (asset != nullptr && asset->woodPiece == Terrain::PieceBed) {
            const glm::mat3 axes = Building::pieceAxes(bed->rotation);
            const float floor = static_cast<float>(bed->position.y) - asset->size.y * 0.5f;
            const glm::dvec3 middle(bed->position.x, floor, bed->position.z);
            const float outX = asset->size.x * 0.5f + Tomulo::World::PlayerRadius + 0.05f;
            const float outZ = asset->size.z * 0.5f + Tomulo::World::PlayerRadius + 0.05f;
            // Beside the bed, then off either end; a little higher too, for a slope.
            const glm::dvec3 candidates[4] = {middle + glm::dvec3(axes[0] * outX), middle - glm::dvec3(axes[0] * outX), middle + glm::dvec3(axes[2] * outZ),
                                              middle - glm::dvec3(axes[2] * outZ)};
            const std::vector<Tomulo::World::Box>& colliders = currentColliders();
            for (const glm::dvec3& spot : candidates) {
                for (float up : {0.0f, 0.3f}) {
                    const glm::dvec3 at = spot + glm::dvec3(0.0, up, 0.0);
                    if (Tomulo::World::bodyFits(terrain, colliders, at)) {
                        feet = at;
                        return true;
                    }
                }
            }
        }
        world.setSpawnBed(player.name, 0);
        tellPlayer(player, "Your bed is missing or blocked");
        std::cout << "[server] " << player.name << "'s spawn bed " << uid << " is missing or blocked: default spawn" << std::endl;
        return false;
    }
    void Server::boardBoat(Player& player, Tomulo::GameObject& body, const Building::PlacedObject& boat, int helmPlace) {
        const Building::Asset* asset = Building::findAsset(boat.asset);
        Tomulo::World::BoatKind kind = Tomulo::World::BoatKind::Rowboat;
        float surface = 0.0f;
        if (asset == nullptr || asset->wood < 0 || !Tomulo::World::boatKindOf(asset->woodPiece, kind)) {
            reject(player, 0, Building::Result::NoSeat);
            return;
        }
        if (Tomulo::World::flies(kind)) {
            // A flying ship goes from wherever it lies, in the air or on the ground as well: its waterline is where it is.
            surface = static_cast<float>(boat.position.y) - asset->size.y * 0.5f + Tomulo::World::boatSpec(kind).draft;
        } else if (!Tomulo::World::boatWater(terrain, boat.position.x, boat.position.z, surface, Tomulo::World::boatSpec(kind).minDepth)) {
            reject(player, 0, Building::Result::NoSeat);
            return;
        }
        if (foreignParcel(player, boat.position) != nullptr) {
            reject(player, 0, Building::Result::ParcelProtected);
            return;
        }
        // A skiff, a sloop or a longship takes a Seafaring level to row, sail or steer (anyone may sit in one as a passenger).
        const Tomulo::World::BoatSpec& spec = Tomulo::World::boatSpec(kind);
        if (player.experience.level(Skills::Sailing) < spec.level) {
            tellPlayer(player, std::string("You need Seafaring level ") + std::to_string(spec.level) + " to take the " + Tomulo::World::boatKindName(kind)
                                   + " out (anyone can sit in it while someone who can rows it)");
            reject(player, 0, Building::Result::NeedLevel);
            return;
        }
        // Taken out of the world while it is rowed (the snapshots carry it under the rower).
        const uint32_t id = boat.id;
        const glm::dvec3 at = boat.position;
        const float yaw = boat.rotation.y;
        // Whoever stands on a ship's deck or down in its hold as it sails is its crew (to the free places, as passengers): not
        // left in the air or the water.
        std::vector<uint32_t> aboard;
        if (Tomulo::World::isShip(kind)) {
            const glm::mat3 axes = Building::pieceAxes(boat.rotation);
            const float keel = static_cast<float>(at.y) - asset->size.y * 0.5f;
            const float deck = keel + Building::boatHullHeight(*asset) - Building::ShipBulwark;
            for (const auto& entry : players) {
                const Tomulo::GameObject* other = entry.first != player.id ? scene.findById(entry.first) : nullptr;
                if (other == nullptr || entry.second.remote() || entry.second.boatWood >= 0 || entry.second.passengerOf != 0 || entry.second.riding) {
                    continue;
                }
                const glm::vec3 local = glm::transpose(axes) * glm::vec3(other->transform.position - at);
                const float feet = static_cast<float>(other->transform.position.y);
                if (std::fabs(local.x) < asset->size.x * 0.5f && std::fabs(local.z) < asset->size.z * 0.5f && feet > keel - 0.3f && feet < deck + 4.0f) {
                    aboard.push_back(entry.first);
                }
            }
        }
        player.boatWood = asset->wood;
        player.boatKind = static_cast<uint8_t>(kind);
        player.boatCrew = 0;
        player.boatOwner = boat.owner;
        // Its hull as it was left (Server::boatDamageOf), mending from now on if nobody fires on it.
        player.boatDamage = boatDamageOf(boat);
        player.boatHitAt = 0.0;
        player.mendOwed = 0.0f;
        // Taken at one of its cannons (Server::handleShipPlace) or at the wheel; lying still, it stays still.
        player.helmPlace = Tomulo::World::isShip(kind) && Tomulo::World::boatCannon(kind, helmPlace) != 0 ? helmPlace : -1;
        player.helmUnderWay = false;
        woodHits.erase(id);
        // What is built on it goes with it (Player::shipPieces), and what its chest holds (Player::boatChest), into it again
        // when it is moored.
        takeShipPieces(player, boat);
        player.boatChest = world.getChest(boat.uid);
        world.setChest(boat.uid, Terrain::Inventory());
        world.remove(scene, id);
        sendObjectRemoved(id, at);
        // (Whoever had it open sees it close.)
        sendChest(id);
        body.transform.position = glm::dvec3(at.x, surface + Tomulo::World::boatBodyOffset(kind), at.z) - glm::dvec3(Tomulo::World::boatAhead(yaw) * spec.seatBack)
                                  + glm::dvec3(Tomulo::World::boatPlaceOffset(kind, yaw, player.helmPlace));
        body.transform.rotation = glm::vec3(0.0f, yaw, 0.0f);
        body.snap();
        player.verticalSpeed = 0.0f;
        player.push = glm::vec3(0.0f);
        player.crouched = false;
        player.fallSpeed = 0.0f;
        if (Tomulo::World::isShip(kind) || player.boatDamage > 0.0f) {
            sendHull(player, Net::HullMessage::Aboard);
        }
        for (uint32_t crew : aboard) {
            auto found = players.find(crew);
            Tomulo::GameObject* other = scene.findById(crew);
            if (found != players.end() && other != nullptr) {
                standUp(found->second, *other);
                boardAsPassenger(found->second, *other, player);
            }
        }
        std::cout << "[server] " << player.name << " got into a " << Tomulo::World::boatKindName(kind) << std::endl;
    }
    void Server::leaveBoat(Player& player, Tomulo::GameObject& body) {
        if (player.boatWood < 0) {
            return;
        }
        const int wood = player.boatWood;
        const Tomulo::World::BoatKind kind = static_cast<Tomulo::World::BoatKind>(player.boatKind);
        const Tomulo::World::BoatSpec& spec = Tomulo::World::boatSpec(kind);
        const std::string owner = player.boatOwner.empty() ? player.name : player.boatOwner;
        const float damage = player.boatDamage;
        const int helmPlace = player.helmPlace;
        const Terrain::Inventory chest = player.boatChest;
        player.boatChest = Terrain::Inventory();
        player.helmPlace = -1;
        player.helmUnderWay = false;
        player.boatWood = -1;
        player.boatKind = 0;
        player.boatCrew = 0;
        player.boatOwner.clear();
        player.boatDamage = 0.0f;
        player.mendOwed = 0.0f;
        const std::string assetId = std::string(Terrain::woodPieceName(spec.piece)) + "_" + Terrain::woodId(wood);
        const Building::Asset* asset = Building::findAsset(assetId);
        // The boat's middle, in front of the rower.
        const glm::dvec3 here = body.transform.position - glm::dvec3(Tomulo::World::boatPlaceOffset(kind, body.transform.rotation.y, helmPlace))
                                + glm::dvec3(Tomulo::World::boatAhead(body.transform.rotation.y) * spec.seatBack);
        float surface = static_cast<float>(here.y) - Tomulo::World::boatBodyOffset(kind);
        const bool flying = Tomulo::World::flies(kind);
        if (!flying) {
            Tomulo::World::boatWater(terrain, here.x, here.z, surface, 0.0f);
        }
        // The boat floats on where it is (turned the way it went), with its hull as it is now; if it cannot be put there, it
        // goes into the bag (mended: a boat in the bag is a new one). A flying ship hangs where it is, in the air too (a little
        // higher if, turned to lie as pieces lie, its hull would go into the ground: Building::airMooring).
        glm::dvec3 center(0.0);
        Building::PlacedObject added;
        bool moored = false;
        if (asset != nullptr && flying) {
            center = glm::dvec3(here.x, surface - spec.draft + asset->size.y * 0.5f, here.z);
            for (double lift : {0.0, 0.5, 1.0, 2.0, 3.0}) {
                if (world.place(scene, assetId, center + glm::dvec3(0.0, lift, 0.0), glm::vec3(0.0f, body.transform.rotation.y, 0.0f), owner, &added) == Building::Result::Ok) {
                    moored = true;
                    break;
                }
            }
        } else if (asset != nullptr && Building::boatSpot(terrain, *asset, here.x, here.z, center)
                   && world.place(scene, assetId, center, glm::vec3(0.0f, body.transform.rotation.y, 0.0f), owner, &added) == Building::Result::Ok) {
            moored = true;
        }
        if (moored) {
            world.setChest(added.uid, chest);
            sendAt(added.position, Net::encode(objectAddMessage(added)));
            putShipPieces(player, added);
            // (Its damage after it: told as its text, Server::setBoatDamage, of an object the clients have.)
            if (damage > 0.0f) {
                setBoatDamage(added.id, damage);
            }
            updateColliderGrid();
        } else {
            player.inventory.built[static_cast<size_t>(Terrain::pieceSlot(Terrain::woodPieceItem(spec.piece, wood)))] += 1;
            world.setInventory(player.name, player.inventory);
            sendInventory(player);
            // (What was in its chest, and what was built on it, stays on the water, not in the new one in the bag; from a flying
            // ship up in the air it falls to the ground.)
            Terrain::Inventory lost = chest;
            loseShipPieces(player, lost);
            spillChest(lost, glm::dvec3(here.x, flying ? dropLevel(here.x, here.z, surface) : surface, here.z), owner);
        }
        // A ship lying moored has a deck to stand on: its helmsman and crew get up where they sat, aboard. From any other boat
        // (or a ship that could not be put down) whoever sat in it gets off, ashore or into the water.
        if (moored && Tomulo::World::isShip(kind) && asset != nullptr) {
            const double deck = added.position.y - asset->size.y * 0.5 + (Building::boatHullHeight(*asset) - Building::ShipBulwark) + 0.02;
            auto standUpAboard = [&](Player& who, Tomulo::GameObject& whose) {
                whose.transform.position.y = deck;
                whose.snap();
                who.verticalSpeed = 0.0f;
                who.fallSpeed = 0.0f;
                who.push = glm::vec3(0.0f);
            };
            for (auto& entry : players) {
                if (entry.second.passengerOf == player.id) {
                    if (Tomulo::GameObject* other = scene.findById(entry.first)) {
                        entry.second.passengerOf = 0;
                        entry.second.passengerSeat = 0;
                        entry.second.boatKind = 0;
                        standUpAboard(entry.second, *other);
                    }
                }
            }
            // (The helmsman at a cannon gets up there, where the body is.)
            standUpAboard(player, body);
            std::cout << "[server] " << player.name << " moored the " << Tomulo::World::boatKindName(kind) << std::endl;
            return;
        }
        for (auto& entry : players) {
            if (entry.second.passengerOf == player.id) {
                if (Tomulo::GameObject* other = scene.findById(entry.first)) {
                    leavePassenger(entry.second, *other);
                }
            }
        }
        stepOffBoat(player, body, here, surface, body.transform.rotation.y, overSideOf(kind));
    }
    float Server::overSideOf(Tomulo::World::BoatKind kind) {
        const Building::ShipShape* shape = Building::shipShape(Tomulo::World::boatSpec(kind).piece);
        return Tomulo::World::flies(kind) && shape != nullptr ? shape->beam + 1.0f : 0.0f;
    }
    float Server::dropLevel(double x, double z, float from) const {
        float level = terrain.groundHeight(x, z, from);
        float water = 0.0f;
        if (Tomulo::World::boatWater(terrain, x, z, water, 0.0f) && water > level && water <= from + 1.0f) {
            level = water;
        }
        return std::max(level, Tomulo::Terrain::NoGroundBelow);
    }
    void Server::stepOffBoat(Player& player, Tomulo::GameObject& body, const glm::dvec3& here, float surface, float yawDegrees, float overSide) {
        // Onto dry ground near the boat (the nearest that fits), else into shallow water to wade ashore, else into the water
        // beside it.
        const std::vector<Tomulo::World::Box>& colliders = currentColliders();
        glm::dvec3 spot = here;
        bool ashore = false;
        if (overSide > 0.0f) {
            float water = 0.0f;
            const bool afloat = Tomulo::World::boatWater(terrain, here.x, here.z, water, 0.0f) && water > surface - 0.5f;
            if (!afloat) {
                // From a flying ship up in the air or lying on the ground: over its side, at the height of its deck, to fall
                // (its hull no longer under them once they are off it).
                const float yaw = glm::radians(yawDegrees);
                const glm::vec3 side(std::sin(yaw), 0.0f, std::cos(yaw));
                body.transform.position = Tomulo::World::freeSpotNear(terrain, colliders, glm::dvec3(here.x, surface + 0.5f, here.z) + glm::dvec3(side * overSide));
                body.snap();
                player.verticalSpeed = 0.0f;
                player.fallSpeed = 0.0f;
                std::cout << "[server] " << player.name << " went over the side of the flying ship" << std::endl;
                return;
            }
        }
        for (float wade : {0.12f, 0.6f}) {
            for (float reach = 1.7f; reach <= 6.0f && !ashore; reach += 0.5f) {
                for (int i = 0; i < 16 && !ashore; i++) {
                    const float angle = static_cast<float>(i) * 0.3926991f;
                    const double x = here.x + std::cos(angle) * reach;
                    const double z = here.z + std::sin(angle) * reach;
                    const float ground = terrain.groundHeight(x, z, surface + 3.0f);
                    // A little over the ground (feet right on it count as in it): the body settles onto it.
                    const glm::dvec3 feet(x, ground + 0.1f, z);
                    if (ground > Tomulo::Terrain::NoGroundBelow && ground < surface + 1.5f && terrain.waterTopAt(x, ground + 0.05f, z) < ground + wade
                        && Tomulo::World::bodyFits(terrain, colliders, feet)) {
                        spot = feet;
                        ashore = true;
                    }
                }
            }
        }
        if (!ashore) {
            const float yaw = glm::radians(yawDegrees);
            const glm::vec3 side(std::sin(yaw), 0.0f, std::cos(yaw));
            spot = Tomulo::World::freeSpotNear(terrain, colliders, glm::dvec3(here.x, surface - 1.2f, here.z) + glm::dvec3(side * 1.3f));
        }
        body.transform.position = spot;
        body.snap();
        player.verticalSpeed = 0.0f;
        player.fallSpeed = 0.0f;
        std::cout << "[server] " << player.name << " got out of the boat" << (ashore ? " onto the shore" : " into the water") << std::endl;
    }
    void Server::boardAsPassenger(Player& player, Tomulo::GameObject& body, Player& rower, int wanted) {
        const Tomulo::GameObject* rowerBody = scene.findById(rower.id);
        if (rowerBody == nullptr || rower.boatWood < 0 || &player == &rower) {
            reject(player, 0, Building::Result::NoSeat);
            return;
        }
        // The seat asked for (a ship's place chosen: handleShipPlace), else the first free one (a rowing boat and a skiff have
        // one, a sloop two, a longship six).
        const Tomulo::World::BoatKind kind = static_cast<Tomulo::World::BoatKind>(rower.boatKind);
        const Tomulo::World::BoatSpec& spec = Tomulo::World::boatSpec(kind);
        const std::vector<bool> taken = takenSeats(rower);
        auto free = std::find(taken.begin(), taken.end(), false);
        if (wanted >= 0) {
            if (wanted >= spec.seats || taken[static_cast<size_t>(wanted)]) {
                tellPlayer(player, "That place is taken");
                reject(player, 0, Building::Result::SeatTaken);
                return;
            }
            free = taken.begin() + wanted;
        }
        if (free == taken.end()) {
            reject(player, 0, Building::Result::SeatTaken);
            return;
        }
        const glm::dvec3 middle = boatOrigin(rower, *rowerBody) + glm::dvec3(Tomulo::World::boatAhead(rowerBody->transform.rotation.y) * spec.seatBack);
        if (glm::distance(body.transform.position, middle) > Building::SeatReach + spec.halfLength + 2.4f) {
            reject(player, 0, Building::Result::NoSeat);
            return;
        }
        // Over from another boat alongside (boarding): off that one's seat, not into the water.
        const bool boarding = player.passengerOf != 0 && player.passengerOf != rower.id;
        player.passengerOf = rower.id;
        player.passengerSeat = static_cast<int>(free - taken.begin());
        // (Remembered while aboard, to step off the right way: Player::boatKind; the boat is the rower's.)
        player.boatKind = rower.boatKind;
        player.verticalSpeed = 0.0f;
        player.push = glm::vec3(0.0f);
        player.crouched = false;
        player.fallSpeed = 0.0f;
        carryPassengers();
        body.snap();
        if (Tomulo::World::isShip(kind)) {
            sendHull(rower, Net::HullMessage::Aboard);
            const int side = Tomulo::World::boatCannon(kind, player.passengerSeat);
            tellPlayer(player, std::string(boarding ? "You board " : "You go aboard ") + rower.name + "'s " + Tomulo::World::boatKindName(kind)
                                   + (side != 0 ? std::string(" at a cannon on the ") + (side > 0 ? "port" : "starboard") + " side: the attack button fires it"
                                                : std::string(" on its deck"))
                                   + " (E at another place goes there, jump goes over the side)");
        }
        std::cout << "[server] " << player.name << (boarding ? " boarded " : " got into ") << rower.name << "'s boat" << std::endl;
    }
    void Server::leavePassenger(Player& player, Tomulo::GameObject& body) {
        if (player.passengerOf == 0) {
            return;
        }
        player.passengerOf = 0;
        // Off from the boat's middle, as the rower gets off.
        const glm::vec2 seat = Tomulo::World::boatSeat(static_cast<Tomulo::World::BoatKind>(player.boatKind), player.passengerSeat);
        const float yaw = body.transform.rotation.y;
        const glm::dvec3 here = body.transform.position - glm::dvec3(Tomulo::World::boatAhead(yaw) * seat.x + Tomulo::World::boatLeft(yaw) * seat.y);
        const Tomulo::World::BoatKind kind = static_cast<Tomulo::World::BoatKind>(player.boatKind);
        const float bodyOffset = Tomulo::World::boatBodyOffset(kind);
        player.passengerSeat = 0;
        player.boatKind = 0;
        float surface = static_cast<float>(here.y) - bodyOffset;
        if (!Tomulo::World::flies(kind)) {
            Tomulo::World::boatWater(terrain, here.x, here.z, surface, 0.0f);
        }
        stepOffBoat(player, body, here, surface, body.transform.rotation.y, overSideOf(kind));
    }
    void Server::carryPassengers() {
        // A longship's crew: who of its passengers pulls an oar (holds Forward), counted afresh each time.
        for (auto& entry : players) {
            entry.second.boatCrew = 0;
        }
        for (auto& entry : players) {
            Player& passenger = entry.second;
            if (passenger.passengerOf == 0) {
                continue;
            }
            Tomulo::GameObject* body = scene.findById(entry.first);
            auto rower = players.find(passenger.passengerOf);
            const Tomulo::GameObject* rowerBody = rower != players.end() ? scene.findById(rower->first) : nullptr;
            if (body == nullptr) {
                continue;
            }
            if (rowerBody == nullptr || rower->second.boatWood < 0) {
                leavePassenger(passenger, *body);
                continue;
            }
            // On its seat (a rowing boat's at the bow), facing the bow, sitting as high as the rower.
            const Tomulo::World::BoatKind kind = static_cast<Tomulo::World::BoatKind>(rower->second.boatKind);
            const glm::vec2 seat = Tomulo::World::boatSeat(kind, passenger.passengerSeat);
            const float yaw = rowerBody->transform.rotation.y;
            const glm::vec3 ahead = Tomulo::World::boatAhead(yaw);
            body->transform.position = boatOrigin(rower->second, *rowerBody)
                                       + glm::dvec3(ahead * (Tomulo::World::boatSpec(kind).seatBack + seat.x) + Tomulo::World::boatLeft(yaw) * seat.y);
            body->transform.rotation = glm::vec3(0.0f, yaw, 0.0f);
            passenger.boatKind = rower->second.boatKind;
            if (kind == Tomulo::World::BoatKind::Longship && (passenger.lastButtons & Tomulo::PlayerInput::Forward) != 0) {
                rower->second.boatCrew++;
            }
        }
    }
    glm::vec2 Server::boatWind() const {
        return Tomulo::World::wind(unixSeconds(), static_cast<float>(sentStorm) / 255.0f);
    }
    Tomulo::World::Mount Server::mountKind(const Player& player) {
        if (!player.riding) {
            return Tomulo::World::Mount::None;
        }
        return Tomulo::Chickens::mountKind(player.mount.species);
    }
    void Server::mountAnimal(Player& player, Tomulo::GameObject& body, uint32_t animal) {
        const Tomulo::Chickens::Chicken* found = flock.find(animal);
        // A little more reach than the client allows (a horse is big, and the player may have moved on).
        if (player.riding || player.boatWood >= 0 || player.passengerOf != 0 || found == nullptr || found->dead || !Tomulo::Chickens::rideable(found->species)
            || glm::distance(body.transform.position, found->position) > Net::MeleeReach + 2.0f) {
            reject(player, 0, Building::Result::NoSeat);
            return;
        }
        // A tagged one carries only its owner, and only once grown (Game/breeding.hpp).
        if (Tomulo::Chickens::tagged(*found) && found->tag.owner != player.name) {
            petChat(player, found->tag.name + " is " + found->tag.owner + "'s: only they can ride it");
            return;
        }
        if (!Breeding::grown(found->tag, flock.time())) {
            petChat(player, found->tag.name + " is too young to carry anyone");
            return;
        }
        Tomulo::Chickens::Chicken taken;
        if (!flock.takeMount(animal, taken)) {
            reject(player, 0, Building::Result::NoSeat);
            return;
        }
        player.riding = true;
        player.mount = taken;
        // On its back: the rider's feet are the animal's, facing the way it faces.
        body.transform.position = taken.position;
        body.transform.rotation = glm::vec3(0.0f, taken.yaw, 0.0f);
        body.snap();
        player.verticalSpeed = 0.0f;
        player.push = glm::vec3(0.0f);
        player.crouched = false;
        player.fallSpeed = 0.0f;
        std::cout << "[server] " << player.name << " got on a " << Tomulo::Chickens::speciesName(taken.species) << std::endl;
    }
    void Server::dismount(Player& player, Tomulo::GameObject& body, bool where) {
        if (!player.riding) {
            return;
        }
        player.riding = false;
        // The animal stays where it is, the way it faces; the rider gets down on its left side (else its right, else
        // wherever the body fits nearest).
        glm::dvec3 at = body.transform.position;
        // (Off in the air, as on a disconnect or a death: down on the ground below. Got off there by choice (where), the rider
        // falls from there and a winged mount comes down by itself: Flock::step.)
        const float groundBelow = terrain.groundHeight(at.x, at.z, static_cast<float>(at.y));
        if (!where && Tomulo::Chickens::mountFlies(player.mount.species, player.mount.tag.wings) && groundBelow > Tomulo::Terrain::NoGroundBelow && at.y - groundBelow > 0.5) {
            at.y = groundBelow;
        }
        const float yaw = body.transform.rotation.y;
        flock.releaseMount(player.mount, at, yaw);
        const std::vector<Tomulo::World::Box>& colliders = currentColliders();
        const glm::vec3 ahead = Tomulo::World::boatAhead(yaw);
        const glm::vec3 left(-ahead.z, 0.0f, ahead.x);
        const float out = Tomulo::Chickens::bodyRadius(player.mount.species) + Tomulo::World::PlayerRadius + 0.15f;
        glm::dvec3 spot = Tomulo::World::freeSpotNear(terrain, colliders, at);
        for (const glm::vec3& side : {left, -left, -ahead}) {
            glm::dvec3 feet = at + glm::dvec3(side * out);
            const float ground = terrain.groundHeight(feet.x, feet.z, static_cast<float>(at.y) + 1.0f);
            if (ground > Tomulo::Terrain::NoGroundBelow && std::fabs(ground - at.y) < 1.0f) {
                feet.y = ground;
            }
            if (Tomulo::World::bodyFits(terrain, colliders, feet)) {
                spot = feet;
                break;
            }
        }
        body.transform.position = spot;
        body.transform.rotation = glm::vec3(0.0f, yaw, 0.0f);
        body.snap();
        player.verticalSpeed = 0.0f;
        player.fallSpeed = 0.0f;
        std::cout << "[server] " << player.name << " got off the " << Tomulo::Chickens::speciesName(player.mount.species) << std::endl;
    }
    void Server::standUp(Player& player, Tomulo::GameObject& body) {
        if (player.seat == 0) {
            return;
        }
        const Building::PlacedObject* piece = world.find(player.seat);
        const Building::Asset* asset = piece != nullptr ? Building::findAsset(piece->asset) : nullptr;
        player.seat = 0;
        player.seatPose = Building::SeatPose::None;
        const std::vector<Tomulo::World::Box>& colliders = currentColliders();
        // Where the hips were, on the floor under them.
        glm::dvec3 base = body.transform.position + glm::dvec3(0.0f, Building::HipHeight, 0.0f);
        glm::dvec3 spot = base;
        if (asset != nullptr) {
            const glm::mat3 axes = Building::pieceAxes(piece->rotation);
            const glm::dvec3 axisX(axes[0]), axisZ(axes[2]);
            const float floor = static_cast<float>(piece->position.y) - asset->size.y * 0.5f;
            // Off the side the player faced, then the other side, then off either end: the first spot the body fits in.
            const float outZ = asset->size.z * 0.5f + Tomulo::World::PlayerRadius + 0.05f;
            const float outX = asset->size.x * 0.5f + Tomulo::World::PlayerRadius + 0.05f;
            const glm::dvec3 seatFloor(base.x, floor, base.z);
            const glm::dvec3 middleFloor(piece->position.x, floor, piece->position.z);
            const double along = outZ * player.seatFacing;
            const glm::dvec3 candidates[4] = {seatFloor + axisZ * along, seatFloor - axisZ * along, middleFloor + axisX * static_cast<double>(outX),
                                              middleFloor - axisX * static_cast<double>(outX)};
            bool found = false;
            for (const glm::dvec3& feet : candidates) {
                if (Tomulo::World::bodyFits(terrain, colliders, feet)) {
                    spot = feet;
                    found = true;
                    break;
                }
            }
            if (!found) {
                spot = Tomulo::World::freeSpotNear(terrain, colliders, seatFloor + axisZ * along);
            }
        } else {
            spot = Tomulo::World::freeSpotNear(terrain, colliders, base - glm::dvec3(0.0, Building::HipHeight, 0.0));
        }
        body.transform.position = spot;
        body.snap();
        player.verticalSpeed = 0.0f;
    }

    void Server::handleStorage(Player& player, const Net::StorageRequestMessage& request) {
        auto closeFor = [&]() {
            player.openChest = 0;
            if (player.peer != nullptr) {
                send(player.peer, Net::encode(Net::StorageMessage()), Net::ReliableChannel, true);
            }
        };
        if (request.action == Net::StorageRequestMessage::Close) {
            player.openChest = 0;
            return;
        }
        // A chest within reach (a little more than the client asks for: the player may have moved on), or a moored ship's
        // (Building::shipChest), measured to it.
        const Building::PlacedObject* chest = world.find(request.chest);
        const Tomulo::GameObject* self = scene.findById(player.id);
        glm::dvec3 spot(0.0);
        if (chest == nullptr || !Building::chestSpot(*chest, spot) || self == nullptr
            || glm::distance(self->transform.position, spot) > Storage::ChestReach + 1.5f) {
            reject(player, 0, Building::Result::NoChest);
            closeFor();
            return;
        }
        if (foreignParcel(player, chest->position) != nullptr) {
            reject(player, 0, Building::Result::ParcelProtected);
            closeFor();
            return;
        }
        if (request.action == Net::StorageRequestMessage::Open) {
            player.openChest = chest->id;
            std::cout << "[server] " << player.name << " opened chest " << chest->id << " (placed by " << chest->owner << ")" << std::endl;
            sendChest(chest->id);
            return;
        }
        // Moving: only into or out of the chest that is open.
        if (player.openChest != chest->id) {
            reject(player, 0, Building::Result::NoChest);
            return;
        }
        if (player.digTokens < 1.0) {
            reject(player, 0, Building::Result::RateLimited);
            return;
        }
        player.digTokens -= 1.0;
        if (Terrain::isStatueItem(request.kind)) {
            // (Not in a ship's, nor in a chest on a ship: it goes out of the world as the ship sails, a sculpture is one of a kind.)
            if (!Storage::isChest(chest->asset) || world.shipAt(chest->position) != nullptr) {
                reject(player, 0, Building::Result::NotStorable);
                return;
            }
            moveChestStatue(player, *chest, request.toChest, request.kind);
            return;
        }
        // The raid chest: only taking out of it, from the player's own reward.
        const bool raidChest = chest->asset == Building::RaidChestAsset;
        if (raidChest && request.toChest) {
            reject(player, 0, Building::Result::NotStorable);
            return;
        }
        Terrain::Inventory contents = raidChest ? raidRewards[{chest->id, player.name}] : world.getChest(chest->uid);
        uint32_t moved = 0;
        const Storage::Outcome outcome = request.toChest
            ? Storage::move(player.inventory, contents, Storage::ChestSlots, request.kind, request.items, &moved)
            : Storage::move(contents, player.inventory, Terrain::CarrySlots, request.kind, request.items, &moved);
        switch (outcome) {
            case Storage::Outcome::Ok:
                break;
            case Storage::Outcome::NotStorable:
                reject(player, 0, Building::Result::NotStorable);
                return;
            case Storage::Outcome::Nothing:
                reject(player, 0, Building::Result::NeedIngredients);
                sendChest(chest->id);
                sendInventory(player);
                return;
            case Storage::Outcome::NoRoom:
                reject(player, 0, Building::Result::NoRoom);
                return;
        }
        const uint32_t chestId = chest->id;
        if (raidChest) {
            raidRewards[{chestId, player.name}] = contents;
        } else {
            world.setChest(chest->uid, contents);
        }
        world.setInventory(player.name, player.inventory);
        sendInventory(player);
        sendChest(chestId);
        std::cout << "[server] " << player.name << (request.toChest ? " stored " : " took ") << moved << " " << Crafting::kindName(request.kind)
                  << (request.toChest ? " in" : " from") << " chest " << chestId << std::endl;
    }
    void Server::handleChop(Player& player, const Net::ChopRequestMessage& request) {
        const int axeTier = Terrain::bestAxeTier(player.inventory);
        if (axeTier < 0) {
            reject(player, request.requestId, Building::Result::NeedTool);
            return;
        }
        // A higher Woodcutting level, and a better axe tier, both swing the axe faster (less of the dig budget per hit).
        const double chopCost = Skills::reductionFactor(player.experience.level(Skills::Woodcutting)) / Terrain::toolTierSpeed(axeTier);
        if (player.digTokens < chopCost) {
            reject(player, request.requestId, Building::Result::RateLimited);
            return;
        }
        player.digTokens -= chopCost;
        std::vector<Terrain::Trees::Tree> found = Terrain::Trees::inRect(terrain, request.xMm, request.zMm, request.xMm + 1, request.zMm + 1);
        Tomulo::GameObject* object = scene.findById(player.id);
        if (found.empty() || object == nullptr) {
            reject(player, request.requestId, Building::Result::NoTree);
            return;
        }
        const Terrain::Trees::Tree& tree = found.front();
        // Each kind of tree takes its Woodcutting level, as in Old School RuneScape.
        const int levelNeeded = Terrain::Trees::levelNeeded(tree.kind);
        if (player.experience.level(Skills::Woodcutting) < levelNeeded) {
            if (player.peer != nullptr) {
                Net::ChatMessage chat;
                chat.name = "Lumbering";
                chat.text = "You need Lumbering level " + std::to_string(levelNeeded) + " to chop " + (std::strchr("aeiou", Terrain::woodName(tree.kind)[0]) != nullptr ? "an " : "a ") + Terrain::woodName(tree.kind) + " tree";
                send(player.peer, Net::encode(chat, Net::MessageType::Chat), Net::ReliableChannel, true);
            }
            reject(player, request.requestId, Building::Result::NeedLevel);
            return;
        }
        // Within reach of the trunk (the nearest point of it to the player's eyes).
        glm::dvec3 eye = object->transform.position + glm::dvec3(0.0f, Tomulo::World::PlayerEyeHeight, 0.0f);
        glm::dvec3 trunk(tree.xMm * 0.001, 0.0, tree.zMm * 0.001);
        if (foreignParcel(player, trunk) != nullptr) {
            reject(player, request.requestId, Building::Result::ParcelProtected);
            return;
        }
        trunk.y = std::clamp(eye.y, tree.baseMm * 0.001, (tree.baseMm + tree.trunkMm) * 0.001);
        if (glm::distance(eye, trunk) > Terrain::Reach + 1.0f) {
            reject(player, request.requestId, Building::Result::OutOfReach);
            return;
        }
        const uint64_t key = Terrain::Trees::keyOf(tree.xMm, tree.zMm);
        int& hits = chopHits[key];
        // A lumberjack's brew: each stroke counts twice (with the wood of both).
        const int before = hits;
        hits += player.potionOn(Herblore::LumberjackPotion) ? 2 : 1;
        // The wood of the tree in shares, the last hit gets what is left.
        const int needed = Terrain::Trees::hitsFor(tree);
        const uint32_t total = Terrain::Trees::woodFor(tree);
        const uint32_t share = total / static_cast<uint32_t>(needed);
        const bool last = hits >= needed;
        // (Wood that does not fit in the inventory is lost.)
        // Each species gives its own wood.
        const Terrain::ItemKind woodKind = Terrain::woodItem(tree.kind);
        const uint32_t gained = last ? total - std::min(total, share * static_cast<uint32_t>(std::min(before, needed - 1))) : share * static_cast<uint32_t>(hits - before);
        player.inventory.woods[tree.kind] += std::min(gained, player.inventory.roomFor(woodKind));
        world.setInventory(player.name, player.inventory);
        sendInventory(player);
        grantXp(player, Skills::Woodcutting, static_cast<double>(gained) * Terrain::Trees::xpPerPiece(tree.kind));
        if (last) {
            questDeed(player, Quests::Kind::Chop, trunk, 0, 1);
            firstStepDeed(player, Quests::StepChop);
            chopHits.erase(key);
            terrain.fellTree(key);
            terrainDirty = true;
            // Now and then a felled tree leaves its seed (Game/farming.hpp).
            dropSeed(player, Farming::treeSeed(tree.kind));
            // Away from the one who chopped it.
            Net::TreeFelledMessage message;
            message.animate = 1;
            message.trees.push_back({tree.xMm, tree.zMm, static_cast<float>(glm::degrees(std::atan2(trunk.z - eye.z, trunk.x - eye.x)))});
            std::cout << "[server] " << player.name << " felled a " << Terrain::woodName(tree.kind) << " tree, now " << player.inventory.items(woodKind) << " " << Terrain::woodItemName(tree.kind) << std::endl;
            broadcast(Net::encode(message), Net::ReliableChannel, true);
            if (clustered()) {
                const std::vector<uint8_t> felled = Cluster::wrap(Cluster::Type::TreesFelled, Net::encode(message));
                if (worldClock()) clusterBroadcast(felled); else clusterSend(0, felled);
            }
        }
    }
    void Server::handleRemove(Player& player, const Net::RemoveRequestMessage& request) {
        // Only placed objects can go; the static world and players can't.
        const Building::PlacedObject* object = world.find(request.objectId);
        if (object == nullptr) {
            reject(player, request.requestId, Building::Result::NotRemovable);
            return;
        }
        if (foreignParcel(player, object->position) != nullptr) {
            reject(player, request.requestId, Building::Result::ParcelProtected);
            return;
        }
        // A sculpting table with something on it stays: carve it away first (the material goes back to the bag).
        const bool statue = Building::isStatue(object->asset);
        // A statue goes back in the bag: there must be a free place and a free slot for it.
        const int statuePlace = statue && world.getSculpt(object->uid) != nullptr ? world.freeStatuePlace(player.name) : -1;
        if (statue && world.getSculpt(object->uid) != nullptr
            && (statuePlace < 0 || player.inventory.roomFor(static_cast<uint8_t>(Terrain::StatueItemBase + statuePlace)) < 1)) {
            reject(player, request.requestId, Building::Result::NoRoom);
            return;
        }
        if (!statue && world.getSculpt(object->uid) != nullptr) {
            reject(player, request.requestId, Building::Result::NotEmpty);
            return;
        }
        // A notice board with notices on it stays: their payments and deliveries are held there.
        if (Notices::isBoard(object->asset) && !world.getNotices(object->uid).empty()) {
            reject(player, request.requestId, Building::Result::NotEmpty);
            return;
        }
        // Nor a market stall with lots on it: its goods stay until they are sold or its owner takes them back.
        if (Market::isStall(object->asset) && !world.getStall(object->uid).empty()) {
            reject(player, request.requestId, Building::Result::NotEmpty);
            return;
        }
        // The dungeons' furnishings and the walls that shut a lair stay (Server::updateRaids). A drop is picked up, not
        // taken down (what it holds would be lost).
        if (object->owner == "dungeon" || Drops::isDrop(object->asset)) {
            reject(player, request.requestId, Building::Result::NotRemovable);
            return;
        }
        // A world built from another game's (/continuum pond|load) is an admin's to take down (/continuum clear): its pieces
        // and statues would be things and materials for nothing.
        if (object->owner == "continuum" && !player.admin) {
            reject(player, request.requestId, Building::Result::NotRemovable);
            return;
        }
        // A chest (or a ship with something in its chest, or anything built on it) that still holds something stays: nothing in
        // it can be lost (take it out first).
        if ((Building::keepsItems(object->asset) && !Storage::empty(world.getChest(object->uid))) || !world.piecesOn(object->uid).empty()) {
            reject(player, request.requestId, Building::Result::NotEmpty);
            return;
        }
        // A wooden piece comes down only with an axe. Taking a piece down gives it back. If the bag cannot hold it, it stays put.
        const bool wood = Building::cutsWithAxe(object->asset);
        if (wood && Terrain::bestAxeTier(player.inventory) < 0) {
            reject(player, request.requestId, Building::Result::NeedTool);
            return;
        }
        // A statue comes loose only with a pickaxe, the same way.
        const bool stone = Building::breaksWithPickaxe(object->asset);
        if (stone && Terrain::bestPickaxeTier(player.inventory) < 0) {
            reject(player, request.requestId, Building::Result::NeedTool);
            return;
        }
        // Someone else's crate, pillar or crafting table takes several hits, so one swing cannot clear it.
        // The player who placed it still takes their own down on the first hit. A hit that does not finish
        // it spends a build token and leaves the piece standing. The bag is checked only on the last hit.
        if ((wood || stone) && object->owner != player.name) {
            const auto soFar = woodHits.find(object->id);
            const int hits = (soFar == woodHits.end() ? 0 : soFar->second) + 1;
            if (hits < Building::WoodHits) {
                if (!takeBuildToken(player)) {
                    reject(player, request.requestId, Building::Result::RateLimited);
                    return;
                }
                woodHits[object->id] = hits;
                std::cout << "[server] " << player.name << " hit " << object->asset << " (object " << object->id << ", " << hits << "/" << Building::WoodHits << ", placed by " << object->owner << ")" << std::endl;
                return;
            }
        }
        const uint32_t refund = Building::woodCostOf(object->asset);
        const int lootKind = Building::lootKindOf(object->asset);
        const uint32_t lootRefund = Building::lootCostOf(object->asset);
        const Terrain::ItemKind pieceItem = Building::pieceItemOf(object->asset);
        const bool table = object->asset == Crafting::TableAsset;
        const glm::dvec3 where = object->position;
        if (lootKind >= 0 && lootRefund > 0 && player.inventory.roomFor(Terrain::lootItem(lootKind)) < lootRefund) {
            reject(player, request.requestId, Building::Result::NoRoom);
            return;
        }
        if (table && player.inventory.roomFor(Terrain::TableItem) < 1) {
            reject(player, request.requestId, Building::Result::NoRoom);
            return;
        }
        if (pieceItem != 0 && player.inventory.roomFor(pieceItem) < 1) {
            reject(player, request.requestId, Building::Result::NoRoom);
            return;
        }
        if (!takeBuildToken(player)) {
            reject(player, request.requestId, Building::Result::RateLimited);
            return;
        }
        std::cout << "[server] " << player.name << " removed " << object->asset << " (object " << object->id << ", placed by " << object->owner << ")" << std::endl;
        if (statue) {
            // Taken down, a statue is carried again, by whoever took it down, with its behaviours.
            Sculpt::Carried carried;
            if (const Sculpt::Block* stored = world.getSculpt(object->uid)) {
                carried.block = *stored;
            }
            carried.state = world.getSculptState(object->uid);
            carried.state.lit = false;
            carried.state.spinning = false;
            auto named = world.statueNames.find(object->uid);
            if (named != world.statueNames.end()) {
                carried.name = named->second;
                world.statueNames.erase(named);
            }
            world.setSculpt(object->uid, Sculpt::Block());
            world.setSculptState(object->uid, Sculpt::State());
            if (!carried.block.empty() && statuePlace >= 0) {
                world.putStatue(player.name, statuePlace, carried);
                player.inventory.statues[static_cast<size_t>(statuePlace)] = 1;
                world.setInventory(player.name, player.inventory);
                sendInventory(player);
                sendStatueInfo(player, statuePlace);
            }
            sendStatues(player);
        }
        woodHits.erase(request.objectId);
        world.remove(scene, request.objectId);
        // Whoever had this (empty) chest open sees it close.
        sendChest(request.objectId);
        if (refund > 0 || (lootKind >= 0 && lootRefund > 0) || table || pieceItem != 0) {
            player.inventory.woods[0] += refund;
            if (lootKind >= 0) {
                player.inventory.loot[static_cast<size_t>(lootKind)] += lootRefund;
            }
            if (pieceItem != 0) {
                const size_t slot = static_cast<size_t>(Terrain::pieceSlot(pieceItem));
                player.inventory.built[slot] += 1;
                std::vector<uint32_t>& takenDown = piecesTakenDown[player.name];
                if (takenDown.size() <= slot) {
                    takenDown.resize(slot + 1, 0);
                }
                takenDown[slot]++;
            }
            if (table) {
                player.inventory.table = 1;
            }
            world.setInventory(player.name, player.inventory);
            sendInventory(player);
        }
        sendObjectRemoved(request.objectId, where);
        // A torch standing on the block that just came down has nothing under it.
        reclaimLooseTorches();
    }
    void Server::reclaimLooseTorches(const glm::dvec3* around, float radius) {
        std::vector<uint32_t> ids;
        world.looseTorches(ids, around, radius);
        for (uint32_t id : ids) {
            const Building::PlacedObject* object = world.find(id);
            if (object == nullptr) {
                continue;
            }
            const std::string owner = object->owner;
            const std::string asset = object->asset;
            const glm::dvec3 where = object->position;
            const int lootKind = Building::lootKindOf(asset);
            const uint32_t lootRefund = Building::lootCostOf(asset);
            const uint32_t wood = Building::woodCostOf(asset);
            std::cout << "[server] " << asset << " fell (nothing under it or behind it), object " << id << std::endl;
            world.remove(scene, id);
            if (wood > 0 || (lootKind >= 0 && lootRefund > 0)) {
                Player* holder = nullptr;
                for (auto& entry : players) {
                    if (entry.second.name == owner) {
                        holder = &entry.second;
                        break;
                    }
                }
                if (holder != nullptr && holder->remote()) {
                    Cluster::RefundMessage refund;
                    refund.name = holder->name;
                    refund.wood = wood;
                    refund.lootKind = static_cast<uint16_t>(lootKind >= 0 && lootKind < Terrain::LootKinds ? lootKind : 0xFFFF);
                    refund.loot = lootRefund;
                    clusterSend(holder->node, Cluster::encode(refund));
                } else if (holder != nullptr) {
                    holder->inventory.woods[0] += wood;
                    if (lootKind >= 0 && lootKind < Terrain::LootKinds) {
                        holder->inventory.loot[static_cast<size_t>(lootKind)] += lootRefund;
                    }
                    world.setInventory(holder->name, holder->inventory);
                    sendInventory(*holder);
                } else if (!owner.empty()) {
                    Terrain::Inventory inventory = world.getInventory(owner);
                    inventory.woods[0] += wood;
                    if (lootKind >= 0 && lootKind < Terrain::LootKinds) {
                        inventory.loot[static_cast<size_t>(lootKind)] += lootRefund;
                    }
                    world.setInventory(owner, inventory);
                }
            }
            sendObjectRemoved(id, where);
        }
    }
    void Server::furnishDungeon(uint64_t key) {
        // Once a run: torches by the walls of every room, braziers (campfires) in the lair's corners, crates and barrels
        // in some rooms, a chest in about a third of them (and a big one at the far end of the lair). After a restart the
        // ones already there (saved with the world) are found again instead. (Done over the ticks: updateFurnishing.)
        Furnishing job;
        job.key = key;
        if (!terrain.dungeonRooms(key, job.rooms)) {
            return;
        }
        furnishing.push_back(std::move(job));
    }

    void Server::furnishRoom(Furnishing& job) {
        static const std::string DungeonOwner = "dungeon";
        static std::mt19937 random{std::random_device{}()};
        auto uniform = [&](float low, float high) { return std::uniform_real_distribution<float>(low, high)(random); };
        const auto started = std::chrono::steady_clock::now();
        const size_t r = job.nextRoom++;
        const Terrain::DungeonRoom& room = job.rooms[r];
        std::vector<uint32_t>& chests = raidChests[job.key];
        // Already furnished (before a restart)?
        bool there = false;
        std::vector<const Building::PlacedObject*> standing;
        for (int az = Terrain::areaAlongZ(room.center.y - room.half.y); az <= Terrain::areaAlongZ(room.center.y + room.half.y); az++) {
            for (int ax = Terrain::areaAlongX(room.center.x - room.half.x); ax <= Terrain::areaAlongX(room.center.x + room.half.x); ax++) {
                world.objectsIn(Terrain::areaKey(ax, az), standing);
                for (const Building::PlacedObject* object : standing) {
                    if (object->owner == DungeonOwner && std::fabs(object->position.x - room.center.x) < room.half.x && std::fabs(object->position.z - room.center.y) < room.half.y
                        && std::fabs(object->position.y - room.floor) < 4.0) {
                        there = true;
                        if (object->asset == Building::RaidChestAsset) {
                            raidRewardChest[job.key] = object->id;
                        } else if (Storage::isChest(object->asset)) {
                            chests.push_back(object->id);
                        }
                    }
                }
            }
        }
        if (there) return;
        // The layout (Chickens::dungeonDecor): everything on the floor flush with the walls, no pocket behind it. Planned
        // here in order, the rock and the ground at each piece's spot looked at on the movers at once. (Looking at the rock
        // behind the walls one spot after another, made from the generator there, held the tick a third of a second.)
        std::vector<Tomulo::Chickens::DungeonDecor> decor;
        Tomulo::Chickens::dungeonDecor(room, uniform, decor);
        const size_t first = job.pieces.size();
        for (const Tomulo::Chickens::DungeonDecor& d : decor) {
            FurnishPiece one;
            one.room = r;
            one.decor = d;
            one.asset = Building::findAsset(d.asset);
            job.pieces.push_back(one);
        }
        auto check = [&](size_t k) {
            FurnishPiece& one = job.pieces[first + k];
            const double x = one.decor.x, z = one.decor.z;
            if (one.asset == nullptr) return;
            for (const glm::dvec4& pillar : room.pillars) {
                if (x > pillar.x - 1.0 && x < pillar.z + 1.0 && z > pillar.y - 1.0 && z < pillar.w + 1.0) return;
            }
            // Never in a doorway, nor in front of one: by a wall, the rock just behind it is looked at along the wall (an
            // opening there is a corridor coming in).
            const float reach = std::max(one.asset->size.x, one.asset->size.z) * 0.5f + 1.2f;
            const float knee = room.floor + 1.0f;
            for (int axis = 0; axis < 2; axis++) {
                const double offset = axis == 0 ? x - room.center.x : z - room.center.y;
                const double half = axis == 0 ? room.half.x : room.half.y;
                if (half - std::fabs(offset) > 2.5) continue;
                const double behind = (axis == 0 ? room.center.x : room.center.y) + (offset < 0.0 ? -1.0 : 1.0) * (half + 0.75);
                for (double along = -reach; along <= reach; along += 0.5) {
                    const glm::dvec3 probe = axis == 0 ? glm::dvec3(behind, knee, z + along) : glm::dvec3(x + along, knee, behind);
                    if (terrain.sample(probe) < 0.5f) return;
                }
            }
            const float ground = terrain.groundHeight(x, z, room.floor + 1.5f);
            if (ground < Terrain::NoGroundBelow || std::fabs(ground - room.floor) > 0.6f) return;
            one.ground = ground;
            one.fits = true;
        };
        const size_t count = job.pieces.size() - first;
        if (count >= 8 && movers->threads() > 0) {
            terrain.beginParallel();
            movers->run(count, check);
            terrain.endParallel();
        } else {
            for (size_t k = 0; k < count; k++) check(k);
        }
        job.lookedMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    }

    void Server::updateFurnishing() {
        static const std::string DungeonOwner = "dungeon";
        static std::mt19937 random{std::random_device{}()};
        const auto started = std::chrono::steady_clock::now();
        auto spent = [&]() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(); };
        bool any = false;
        while (!furnishing.empty()) {
            Furnishing& job = furnishing.front();
            // (Something each tick, however long the first step.)
            if (any && spent() >= FurnishSeconds) {
                return;
            }
            any = true;
            if (job.nextPiece < job.pieces.size()) {
                // The pieces worked out so far put down in order, one at a time.
                const auto from = std::chrono::steady_clock::now();
                const FurnishPiece& one = job.pieces[job.nextPiece++];
                if (!one.fits) continue;
                const Tomulo::Chickens::DungeonDecor& d = one.decor;
                Building::PlacedObject added;
                if (world.place(scene, d.asset, glm::dvec3(d.x, one.ground + one.asset->size.y * 0.5f + 0.02f + d.lift, d.z), glm::vec3(0.0f, d.yaw, 0.0f), DungeonOwner, &added)
                    == Building::Result::Ok) {
                    job.placed++;
                    sendAt(added.position, Net::encode(objectAddMessage(added)));
                    if (d.role == 1) raidRewardChest[job.key] = added.id;
                    if (d.role == 2) {
                        raidChests[job.key].push_back(added.id);
                        // (Filled now: the raid may have come, and its chests been filled, before this one was down.)
                        Terrain::Inventory contents;
                        ChestLoot::roll(contents, 2 + static_cast<int>(random() % 3u), 0.3f, random);
                        world.setChest(added.uid, contents);
                    }
                    terrainDirty = true;
                }
                job.putMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
                continue;
            }
            if (job.nextRoom < job.rooms.size()) {
                furnishRoom(job);
                continue;
            }
            // All down: the beasts already down there (the raid fills before it is furnished) step off it onto open floor.
            const auto from = std::chrono::steady_clock::now();
            const std::vector<Tomulo::World::Box>& obstacles = currentColliders();
            flock.setObstacles(obstacles, colliderRevision);
            flock.resettleRaid(job.key);
            std::cout << "[server] dungeon furnished (" << raidChests[job.key].size() << " chests, " << job.placed << " pieces): spots looked at in "
                      << static_cast<int>(job.lookedMs) << " ms, put down in " << static_cast<int>(job.putMs) << ", the beasts' obstacles "
                      << static_cast<int>(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count()) << " (over the ticks)" << std::endl;
            furnishing.pop_front();
        }
    }

    void Server::updateRaids() {
        static const std::string DungeonOwner = "dungeon";
        static std::mt19937 random{std::random_device{}()};
        const bool objects = worldClock();
        const std::vector<Tomulo::Chickens::Flock::RaidState> states = flock.raidStates();
        // The entrance's word: a player stepping into a dungeon's first room is told which kind it is. (Each raid's first
        // rooms are found once a tick: every player looking through every raid's rooms, made again each time, grew with both.)
        struct Entry {
            uint64_t key;
            bool solo;
            Terrain::DungeonRoom room;
        };
        std::vector<Entry> entries;
        {
            std::vector<Terrain::DungeonRoom> rooms;
            for (const Tomulo::Chickens::Flock::RaidState& state : states) {
                if (!terrain.dungeonRooms(state.key, rooms)) continue;
                for (const Terrain::DungeonRoom& room : rooms) {
                    if (room.entry) entries.push_back({state.key, state.solo, room});
                }
            }
        }
        for (auto& entry : players) {
            Player& player = entry.second;
            uint64_t& told = dungeonToldAt[entry.first];
            if (entries.empty() && told == 0) continue;
            const Tomulo::GameObject* body = scene.findById(entry.first);
            if (body == nullptr) continue;
            const glm::dvec3 at = body->transform.position;
            uint64_t in = 0;
            bool solo = false;
            for (const Entry& raid : entries) {
                const Terrain::DungeonRoom& room = raid.room;
                if (std::fabs(at.x - room.center.x) < room.half.x + 1.0 && std::fabs(at.z - room.center.y) < room.half.y + 1.0 && at.y > room.floor - 2.0f && at.y < room.floor + room.height + 1.0f) {
                    in = raid.key;
                    solo = raid.solo;
                }
            }
            if (in != 0 && in != told) {
                tellPlayer(player, solo ? "Solo dungeon: for one player. Packs of lesser beasts and a mini-boss in its lair; slay it for the solo chest's reward."
                                        : "Raid (group): gatekeepers guard the lair of the Krikkenkakkelkookel. Bring friends.");
            }
            told = in;
        }
        for (const Tomulo::Chickens::Flock::RaidState& state : states) {
            if (!objects) break;
            if (raidFurnished.insert(state.key).second) {
                furnishDungeon(state.key);
            }
            if (state.fresh) {
                // A new raid: its chests are filled again (what was left in them goes).
                for (uint32_t id : raidChests[state.key]) {
                    if (const Building::PlacedObject* chest = world.find(id)) {
                        Terrain::Inventory contents;
                        ChestLoot::roll(contents, 2 + static_cast<int>(random() % 3u), 0.3f, random);
                        world.setChest(chest->uid, contents);
                    }
                }
                terrainDirty = true;
            }
            // The lair's doorways: walled up while its gatekeepers live and while the boss fights.
            const bool shut = !state.open || state.fight;
            std::vector<uint32_t>& gates = raidGates[state.key];
            if (shut && gates.empty()) {
                std::vector<Terrain::DungeonRoom> rooms;
                std::vector<glm::dvec4> doors;
                terrain.dungeonRooms(state.key, rooms, &doors);
                float floor = 0.0f;
                for (const Terrain::DungeonRoom& room : rooms) {
                    if (room.lair) floor = room.floor;
                }
                const std::string assetId = std::string(Terrain::woodPieceName(Terrain::PieceWall)) + "_" + Terrain::woodId(6);
                const Building::Asset* asset = Building::findAsset(assetId);
                for (const glm::dvec4& door : doors) {
                    if (asset == nullptr) break;
                    const bool alongZ = std::fabs(door.x - door.z) < 0.01;
                    const double length = alongZ ? door.w - door.y : door.z - door.x;
                    for (int k = 0; k < static_cast<int>(std::lround(length)); k++) {
                        const double x = alongZ ? door.x : door.x + 0.5 + k, z = alongZ ? door.y + 0.5 + k : door.y;
                        // (One left from before a restart is taken again.)
                        uint32_t found = 0;
                        std::vector<const Building::PlacedObject*> standing;
                        world.objectsIn(Terrain::areaKey(Terrain::areaAlongX(x), Terrain::areaAlongZ(z)), standing);
                        for (const Building::PlacedObject* object : standing) {
                            if (object->owner == DungeonOwner && object->asset == assetId && glm::distance(glm::dvec2(object->position.x, object->position.z), glm::dvec2(x, z)) < 0.3) found = object->id;
                        }
                        if (found == 0) {
                            Building::PlacedObject added;
                            if (world.place(scene, assetId, glm::dvec3(x, floor + asset->size.y * 0.5f + 0.02f, z), glm::vec3(0.0f, alongZ ? 90.0f : 0.0f, 0.0f), DungeonOwner, &added) == Building::Result::Ok) {
                                sendAt(added.position, Net::encode(objectAddMessage(added)));
                                found = added.id;
                            }
                        }
                        if (found != 0) gates.push_back(found);
                    }
                }
                terrainDirty = true;
            } else if (!shut && !gates.empty()) {
                for (uint32_t id : gates) {
                    if (const Building::PlacedObject* gate = world.find(id)) {
                        const glm::dvec3 where = gate->position;
                        world.remove(scene, id);
                        sendObjectRemoved(id, where);
                    }
                }
                gates.clear();
                terrainDirty = true;
            }
        }
        // (Not while the steps are catching up.)
        if (objects && !simulation.behind()) {
            updateFurnishing();
        }
        // The boss slain: each who fought it gets the raid's reward, every run (raids may be farmed).
        for (const Tomulo::Chickens::Flock::RaidCleared& cleared : flock.takeRaidClears()) {
            if (cleared.sky) {
                skyRaidChest(cleared);
            }
            for (uint32_t id : cleared.fighters) {
                auto found = players.find(id);
                if (found == players.end()) continue;
                Player& player = found->second;
                questCleared(player, cleared.key);
                Terrain::Inventory reward;
                // (A solo dungeon's mini-boss: a lesser reward, three rolls of somewhat poorer loot and one good prize for a lone
                // player: ChestLoot::soloPrize. The sky raid's owl: the best there is, ChestLoot::owlPrize.)
                if (cleared.solo) {
                    ChestLoot::roll(reward, 3, 0.55f, random);
                    ChestLoot::soloPrize(reward, random);
                } else if (cleared.sky) {
                    ChestLoot::owlPrize(reward, random);
                } else {
                    ChestLoot::roll(reward, 5, 0.75f, random);
                }
                const std::string what = cleared.solo ? "Solo dungeon cleared!" : cleared.sky ? "Sky raid cleared: the Majestic Owl is slain!" : "Raid cleared!";
                std::cout << "[server] " << (cleared.solo ? "solo dungeon" : cleared.sky ? "sky raid" : "raid") << " cleared by " << player.name << std::endl;
                // Into the raid chest, for this player alone (taken out with E there); into the bag if there is no chest.
                auto chestOf = raidRewardChest.find(cleared.key);
                if (chestOf != raidRewardChest.end() && world.find(chestOf->second) != nullptr) {
                    Terrain::Inventory& waiting = raidRewards[{chestOf->second, player.name}];
                    for (int kind = 0; kind < Terrain::LootKinds; kind++) {
                        waiting.loot[static_cast<size_t>(kind)] += reward.loot[static_cast<size_t>(kind)];
                    }
                    if (player.openChest == chestOf->second) sendChest(chestOf->second);
                    tellPlayer(player, what + " Your reward waits in the " + (cleared.solo ? "solo" : "raid") + (cleared.sky ? " chest at the edge of its arena (E to open it)." : " chest by the lair's far wall (E to open it)."));
                    std::cout << "[server] raid reward for " << player.name << " put in the raid chest" << std::endl;
                    continue;
                }
                std::string got;
                for (int kind = 0; kind < Terrain::LootKinds; kind++) {
                    const uint32_t count = std::min(reward.loot[static_cast<size_t>(kind)], player.inventory.roomFor(Terrain::lootItem(kind)));
                    if (count == 0) continue;
                    player.inventory.loot[static_cast<size_t>(kind)] += count;
                    got += (got.empty() ? "" : ", ") + std::to_string(count) + " " + Terrain::lootName(kind);
                }
                sendInventory(player);
                tellPlayer(player, what + " The chest gives you: " + (got.empty() ? std::string("nothing (your bag is full)") : got) + ".");
                std::cout << "[server] raid reward for " << player.name << ": " << got << std::endl;
            }
        }
    }

    void Server::skyRaidChest(const Tomulo::Chickens::Flock::RaidCleared& cleared) {
        // The owl's raid chest (as a dungeon raid's in its lair, Building::RaidChestAsset): at its arena's edge on the side away
        // from the nest, its front to the middle. Found again where it stands (after a restart the server knows it no more), else
        // put there; everyone who fought takes their own reward out of it (raidRewards). None fits: the rewards go into the bags.
        static const std::string DungeonOwner = "dungeon";
        const Building::Asset* asset = Building::findAsset(Building::RaidChestAsset);
        Terrain::SkyIsland island;
        const int32_t cellX = static_cast<int32_t>(std::floor(cleared.at.x / Terrain::SkyCellSize)), cellZ = static_cast<int32_t>(std::floor(cleared.at.z / Terrain::SkyCellSize));
        if (asset == nullptr || !Terrain::skyIslandOfCell(cellX, cellZ, terrain.getSeed(), island) || !island.roost) {
            return;
        }
        const Terrain::Lair arena = Terrain::skyArena(island);
        glm::dvec2 away(arena.center.x - island.nestXMm * 0.001, arena.center.y - island.nestZMm * 0.001);
        away = glm::length(away) > 0.1 ? glm::normalize(away) : glm::dvec2(1.0, 0.0);
        const glm::dvec2 spot = arena.center + away * static_cast<double>(arena.half.x - 2.5f);
        auto known = raidRewardChest.find(cleared.key);
        if (known != raidRewardChest.end() && world.find(known->second) != nullptr) {
            return;
        }
        std::vector<const Building::PlacedObject*> standing;
        for (int az = Terrain::areaAlongZ(spot.y - 3.0f); az <= Terrain::areaAlongZ(spot.y + 3.0f); az++) {
            for (int ax = Terrain::areaAlongX(spot.x - 3.0f); ax <= Terrain::areaAlongX(spot.x + 3.0f); ax++) {
                world.objectsIn(Terrain::areaKey(ax, az), standing);
                for (const Building::PlacedObject* object : standing) {
                    if (object->owner == DungeonOwner && object->asset == Building::RaidChestAsset && glm::distance(glm::dvec2(object->position.x, object->position.z), spot) < 3.0) {
                        raidRewardChest[cleared.key] = object->id;
                        return;
                    }
                }
            }
        }
        const float ground = terrain.groundHeight(spot.x, spot.y, arena.floor + arena.height);
        if (ground < arena.floor - 6.0f) {
            return;
        }
        // (Its front to the arena's middle: at yaw 0 it faces +z, at 180 -z, as the lair's chest at its far wall.)
        const float yaw = static_cast<float>(glm::degrees(std::atan2(-away.x, -away.y)));
        Building::PlacedObject added;
        if (world.place(scene, Building::RaidChestAsset, glm::dvec3(spot.x, ground + asset->size.y * 0.5f + 0.02f, spot.y), glm::vec3(0.0f, yaw, 0.0f), DungeonOwner, &added)
            == Building::Result::Ok) {
            raidRewardChest[cleared.key] = added.id;
            terrainDirty = true;
            sendAt(added.position, Net::encode(objectAddMessage(added)));
            std::cout << "[server] the sky raid's chest put at " << spot.x << ", " << ground << ", " << spot.y << std::endl;
        }
    }

    void Server::updateLootChests(float deltaTime) {
        // Chests of the world: placed objects owned by this name, filled with loot (so they save with the world). Where they lie
        // is the terrain generator's say (Terrain::lootChestSite); this puts one there when a player comes near.
        static const std::string LootChestOwner = "world";
        constexpr float SpawnRange = 100.0f;
        // Each player's surroundings are looked at every 3 seconds, a sixtieth of the players each tick: all of them at
        // once made one long tick (the sites reach 100 m out, often into ground not generated yet).
        (void)deltaTime;
        constexpr uint32_t LootTurns = 60;
        const uint32_t turn = static_cast<uint32_t>(simulation.getTick() % LootTurns);
        static std::mt19937 random{std::random_device{}()};
        auto uniform = [&](float low, float high) { return std::uniform_real_distribution<float>(low, high)(random); };
        const std::string assetId = std::string(Terrain::woodPieceName(Terrain::PieceChest)) + "_" + Terrain::woodId(0);
        const Building::Asset* asset = Building::findAsset(assetId);
        if (asset == nullptr) {
            return;
        }
        for (const auto& entry : players) {
            const Tomulo::GameObject* body = entry.second.bot || entry.first % LootTurns != turn ? nullptr : scene.findById(entry.first);
            if (body == nullptr) {
                continue;
            }
            const glm::dvec3 spot = body->transform.position;
            const int cx0 = static_cast<int>(std::floor((spot.x - SpawnRange) / Terrain::LootChestCellSize));
            const int cx1 = static_cast<int>(std::floor((spot.x + SpawnRange) / Terrain::LootChestCellSize));
            const int cz0 = static_cast<int>(std::floor((spot.z - SpawnRange) / Terrain::LootChestCellSize));
            const int cz1 = static_cast<int>(std::floor((spot.z + SpawnRange) / Terrain::LootChestCellSize));
            for (int cz = cz0; cz <= cz1; cz++) {
                for (int cx = cx0; cx <= cx1; cx++) {
                    double x = 0.0, z = 0.0;
                    float yaw = 0.0f;
                    if (!Terrain::lootChestSite(cx, cz, terrain.getSeed(), x, z, yaw) || glm::distance(glm::dvec2(x, z), glm::dvec2(spot.x, spot.z)) > SpawnRange) {
                        continue;
                    }
                    const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(cx)) << 32) | static_cast<uint32_t>(cz);
                    if (lootChestsMade.count(key) != 0) {
                        continue;
                    }
                    // The ground there made on the preparing threads first (it is often far from where anyone has been):
                    // the chest comes on this player's next look.
                    if (!terrain.tilesReady(x, z, 2.0f)) {
                        terrain.prepareTiles(x, z, 2.0f);
                        continue;
                    }
                    lootChestsMade.insert(key);
                    // Already there (made before a restart)? (The objects of the areas within 1.5 m, not all of the world's.)
                    bool there = false;
                    std::vector<const Building::PlacedObject*> standing;
                    for (int az = Terrain::areaAlongZ(z - 1.5f); az <= Terrain::areaAlongZ(z + 1.5f) && !there; az++) {
                        for (int ax = Terrain::areaAlongX(x - 1.5f); ax <= Terrain::areaAlongX(x + 1.5f) && !there; ax++) {
                            world.objectsIn(Terrain::areaKey(ax, az), standing);
                            for (const Building::PlacedObject* object : standing) {
                                there = there || (object->owner == LootChestOwner && glm::distance(glm::dvec2(object->position.x, object->position.z), glm::dvec2(x, z)) < 1.5);
                            }
                        }
                    }
                    if (there || std::fabs(x) > Tomulo::World::PlayerAreaHalfSize - 20.0f || std::fabs(z) > Tomulo::World::PlayerAreaHalfSize - 20.0f || parcelMap.safe(x, z)) {
                        continue;
                    }
                    const float ground = terrain.groundHeight(x, z, static_cast<float>(spot.y) + 60.0f);
                    if (ground < 0.0f || terrain.waterTopAt(x, ground + 0.05f, z) > ground + 0.1f || terrain.lavaAt(glm::dvec3(x, ground, z))) {
                        continue;
                    }
                    Building::PlacedObject added;
                    const glm::dvec3 center(x, ground + asset->size.y * 0.5f + 0.02f, z);
                    if (world.place(scene, assetId, center, glm::vec3(0.0f, yaw, 0.0f), LootChestOwner, &added) != Building::Result::Ok) {
                        continue;
                    }
                    // What it holds: a few things, mostly food and arrows, now and then a sword, armour, a bow, bars or a gem.
                    struct Prize {
                        int first;
                        int kinds;
                        int low;
                        int high;
                        float weight;
                    };
                    static const Prize prizes[] = {
                        {Terrain::CookedMeatLoot, 1, 2, 5, 30.0f}, {Terrain::ArrowLoot, 1, 6, 16, 25.0f},
                        {Terrain::FirstBarLoot, 6, 1, 4, 22.0f}, {Terrain::FirstUncutGemLoot, 10, 1, 2, 10.0f},
                        {Terrain::FirstSwordLoot, 3, 1, 1, 7.0f}, {Terrain::FirstNewSwordLoot, 6, 1, 1, 4.0f},
                        {Terrain::FirstNewWeaponLoot + 1, Terrain::NewWeaponKinds - 1, 1, 1, 6.0f},
                        {Terrain::FirstArmourLoot, 12, 1, 1, 7.0f}, {Terrain::FirstNewArmourLoot, 24, 1, 1, 3.0f},
                        {Terrain::BowLoot, 1, 1, 1, 7.0f}, {Terrain::FirstWoodBowLoot, Combat::WoodBowTiers - 1, 1, 1, 3.0f},
                        {Terrain::FirstShieldLoot, 2, 1, 1, 7.0f}
                    };
                    float total = 0.0f;
                    for (const Prize& prize : prizes) {
                        total += prize.weight;
                    }
                    Terrain::Inventory contents;
                    const int rolls = 2 + static_cast<int>(uniform(0.0f, 3.99f));
                    for (int roll = 0; roll < rolls; roll++) {
                        float pick = uniform(0.0f, total);
                        for (const Prize& prize : prizes) {
                            pick -= prize.weight;
                            if (pick > 0.0f) {
                                continue;
                            }
                            // The better kinds of a group (the later ones) come less often.
                            const int which = static_cast<int>(uniform(0.0f, 1.0f) * uniform(0.0f, 1.0f) * static_cast<float>(prize.kinds));
                            const int index = std::min(prize.first + which, Terrain::LootKinds - 1);
                            contents.loot[static_cast<size_t>(index)] += static_cast<uint32_t>(uniform(static_cast<float>(prize.low), static_cast<float>(prize.high) + 0.99f));
                            break;
                        }
                    }
                    world.setChest(added.uid, contents);
                    terrainDirty = true;
                    sendAt(added.position, Net::encode(objectAddMessage(added)));
                    std::cout << "[server] loot chest " << added.id << " at " << x << ", " << ground << ", " << z << std::endl;
                }
            }
            // Each sky island has a chest of good loot on its top (Terrain::SkyIsland's chest spot), put there when a player
            // comes within SpawnRange of it (so up there, or flying close: not from the land under it).
            Terrain::SkyIsland sky;
            for (int32_t cz = static_cast<int32_t>(std::floor(spot.z / Terrain::SkyCellSize)) - 1; cz <= static_cast<int32_t>(std::floor(spot.z / Terrain::SkyCellSize)) + 1; cz++) {
                for (int32_t cx = static_cast<int32_t>(std::floor(spot.x / Terrain::SkyCellSize)) - 1; cx <= static_cast<int32_t>(std::floor(spot.x / Terrain::SkyCellSize)) + 1; cx++) {
                    if (!Terrain::skyIslandOfCell(cx, cz, terrain.getSeed(), sky) || skyChestsMade.count(sky.key()) != 0) {
                        continue;
                    }
                    int32_t bottom = 0, top = 0, rock = 0;
                    const double x = sky.chestXMm * 0.001, z = sky.chestZMm * 0.001;
                    if (!sky.spanAt(sky.chestXMm, sky.chestZMm, bottom, top, rock) || glm::distance(glm::dvec3(x, top * 0.001, z), spot) > SpawnRange) {
                        continue;
                    }
                    if (!terrain.tilesReady(x, z, 2.0f)) {
                        terrain.prepareTiles(x, z, 2.0f);
                        continue;
                    }
                    skyChestsMade.insert(sky.key());
                    bool there = false;
                    std::vector<const Building::PlacedObject*> standing;
                    for (int az = Terrain::areaAlongZ(z - 1.5f); az <= Terrain::areaAlongZ(z + 1.5f) && !there; az++) {
                        for (int ax = Terrain::areaAlongX(x - 1.5f); ax <= Terrain::areaAlongX(x + 1.5f) && !there; ax++) {
                            world.objectsIn(Terrain::areaKey(ax, az), standing);
                            for (const Building::PlacedObject* object : standing) {
                                there = there || (object->owner == LootChestOwner && glm::distance(glm::dvec2(object->position.x, object->position.z), glm::dvec2(x, z)) < 1.5);
                            }
                        }
                    }
                    if (there || parcelMap.safe(x, z)) {
                        continue;
                    }
                    // (On the top as it is now: dug away, wherever the ground under the spot is.)
                    const float ground = terrain.groundHeight(x, z, static_cast<float>(top * 0.001) + 4.0f);
                    if (ground < static_cast<float>(sky.bottomMm * 0.001)) {
                        continue;
                    }
                    Building::PlacedObject added;
                    const glm::dvec3 center(x, ground + asset->size.y * 0.5f + 0.02f, z);
                    if (world.place(scene, assetId, center, glm::vec3(0.0f, sky.chestYaw, 0.0f), LootChestOwner, &added) != Building::Result::Ok) {
                        continue;
                    }
                    // Better than a dungeon's chest: four to six rolls favouring the better kinds, and a solo dungeon's sure prize.
                    Terrain::Inventory contents;
                    std::mt19937 roller{random()};
                    ChestLoot::roll(contents, 4 + static_cast<int>(roller() % 3u), 0.6f, roller);
                    ChestLoot::soloPrize(contents, roller);
                    world.setChest(added.uid, contents);
                    terrainDirty = true;
                    sendAt(added.position, Net::encode(objectAddMessage(added)));
                    std::cout << "[server] sky island chest " << added.id << " at " << x << ", " << ground << ", " << z << std::endl;
                }
            }
        }
    }
    void Server::updateTowns(float deltaTime) {
        // One hamlet per village plot (Terrain::townSite), placed when a player comes near and saved with the world.
        // The same check as a loot chest: the world's clock server only, and not again after a restart if it is already there.
        (void)deltaTime;
        static const std::string TownOwner = "town";
        // (Not while the steps are catching up: villages wait a step or two, the players' steps do not.)
        if (simulation.behind()) {
            return;
        }
        // The village being put up goes on.
        if (!pendingTowns.empty()) {
            PendingTown& town = pendingTowns.front();
            const auto placing = std::chrono::steady_clock::now();
            // (As many as fit in TownPlaceSeconds of the tick, at least one: a village's pieces go up evenly whatever else
            // the tick has.)
            for (bool first = true; town.next < town.pieces.size()
                                    && (first || std::chrono::duration<double>(std::chrono::steady_clock::now() - placing).count() < TownPlaceSeconds);
                 town.next++, first = false) {
                const TownPiece& piece = town.pieces[town.next];
                Tomulo::Building::PlacedObject added;
                if (world.place(scene, piece.asset, piece.position, piece.rotation, TownOwner, &added) == Tomulo::Building::Result::Ok) {
                    town.placed++;
                    sendAt(added.position, Net::encode(objectAddMessage(added)));
                }
            }
            town.placeSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - placing).count();
            if (town.next >= town.pieces.size()) {
                terrainDirty = true;
                std::cout << "[server] village at " << town.at.x << ", " << town.at.y << ", " << town.at.z << " (" << town.placed << " pieces, laid out in "
                          << static_cast<int>(town.planSeconds * 1000.0) << " ms and its pieces put up in " << static_cast<int>(town.placeSeconds * 1000.0) << " ms of ticks";
                if (town.removed > 0) {
                    std::cout << ", " << town.removed << " old";
                }
                std::cout << ", put up over " << static_cast<int>(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - town.started).count()) << " ms)" << std::endl;
                pendingTowns.pop_front();
            }
        }
        constexpr float SpawnRange = 180.0f;
        // A village's pieces stand within 42 m of its middle; the ground they are set on a little farther.
        constexpr float TownGroundRadius = 56.0f;
        constexpr uint32_t Turns = 60;
        const uint32_t turn = static_cast<uint32_t>(simulation.getTick() % Turns);
        for (const auto& entry : players) {
            const Tomulo::GameObject* body = entry.second.bot || entry.first % Turns != turn ? nullptr : scene.findById(entry.first);
            if (body == nullptr) {
                continue;
            }
            const glm::dvec3 spot = body->transform.position;
            const int cx0 = static_cast<int>(std::floor((spot.x - SpawnRange) / Tomulo::Terrain::TownCellSize));
            const int cx1 = static_cast<int>(std::floor((spot.x + SpawnRange) / Tomulo::Terrain::TownCellSize));
            const int cz0 = static_cast<int>(std::floor((spot.z - SpawnRange) / Tomulo::Terrain::TownCellSize));
            const int cz1 = static_cast<int>(std::floor((spot.z + SpawnRange) / Tomulo::Terrain::TownCellSize));
            for (int cz = cz0; cz <= cz1; cz++) {
                for (int cx = cx0; cx <= cx1; cx++) {
                    Tomulo::Terrain::TownSite site;
                    if (!Tomulo::Terrain::townSite(cx, cz, terrain.getSeed(), site)
                        || glm::distance(glm::dvec2(site.x, site.z), glm::dvec2(spot.x, spot.z)) > SpawnRange) {
                        continue;
                    }
                    const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(cx)) << 32) | static_cast<uint32_t>(cz);
                    if (townsMade.count(key) != 0) {
                        continue;
                    }
                    // The ground of the whole plot made on the preparing threads first: the village is put up on this
                    // player's next look (a few seconds), not with the ground made on the tick (most of a second).
                    if (!terrain.tilesReady(site.x, site.z, TownGroundRadius)) {
                        terrain.prepareTiles(site.x, site.z, TownGroundRadius);
                        continue;
                    }
                    townsMade.insert(key);
                    const auto townStarted = std::chrono::steady_clock::now();
                    if (std::fabs(site.x) > Tomulo::World::PlayerAreaHalfSize - 40.0f || std::fabs(site.z) > Tomulo::World::PlayerAreaHalfSize - 40.0f
                        || parcelMap.safe(site.x, site.z)) {
                        continue;
                    }
                    const float ground = terrain.groundHeight(site.x, site.z, site.ground + 8.0f);
                    if (std::fabs(ground - site.ground) > 2.0f) {
                        std::cout << "[server] village plot at " << site.x << ", " << site.z << " was dug (ground " << ground << ", plot " << site.ground << ")" << std::endl;
                        continue;
                    }
                    // This plot's own village. One that already has the yew beam keeps its pieces and the ground
                    // under each house is set to the bottom of those walls. An older hamlet is taken down first.
                    // A chest that holds anything, a notice board with notices, and a sculpted block are carried
                    // onto the new pieces.
                    float markerOffsetX = 0.0f;
                    float markerOffsetZ = 0.0f;
                    Tomulo::Town::localToWorld(site.yaw, Tomulo::Town::LayoutMarkerX, Tomulo::Town::LayoutMarkerZ, markerOffsetX, markerOffsetZ);
                    const double markerX = site.x + markerOffsetX;
                    const double markerZ = site.z + markerOffsetZ;
                    const float markerGround = terrain.groundHeight(markerX, markerZ, site.ground + 12.0f);
                    const float markerY = markerGround + Tomulo::Town::LayoutMarkerLift;
                    // (Where its layout's time went, for the log: the plan, the old pieces and the seats, the levelling worked
                    // out and made, the pieces planned.)
                    auto sinceStart = [&]() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - townStarted).count(); };
                    const std::vector<Tomulo::Town::Piece> plan = Tomulo::Town::pieces(terrain.getSeed(), site.cellX, site.cellZ);
                    const double planned = sinceStart();
                    bool marked = false;
                    std::vector<uint32_t> townIds;
                    // (The objects of the areas the plot reaches, not all of the world's: with players everywhere villages go
                    // up all over, and each went through every object there was.)
                    std::vector<const Building::PlacedObject*> nearPlot, inArea;
                    for (int az = Terrain::areaAlongZ(site.z - 42.0); az <= Terrain::areaAlongZ(site.z + 42.0); az++) {
                        for (int ax = Terrain::areaAlongX(site.x - 42.0); ax <= Terrain::areaAlongX(site.x + 42.0); ax++) {
                            world.objectsIn(Terrain::areaKey(ax, az), inArea);
                            nearPlot.insert(nearPlot.end(), inArea.begin(), inArea.end());
                        }
                    }
                    std::sort(nearPlot.begin(), nearPlot.end(), [](const Building::PlacedObject* a, const Building::PlacedObject* b) { return a->id < b->id; });
                    for (const Building::PlacedObject* object : nearPlot) {
                        const double dx = object->position.x - site.x;
                        const double dz = object->position.z - site.z;
                        if (object->owner != TownOwner || dx * dx + dz * dz >= 42.0f * 42.0f) {
                            continue;
                        }
                        townIds.push_back(object->id);
                        if (object->asset == Tomulo::Town::LayoutMarkerAsset
                            && std::fabs(object->position.x - markerX) < 0.2f
                            && std::fabs(object->position.z - markerZ) < 0.2f
                            && std::fabs(object->position.y - markerY) < 0.4f) {
                            marked = true;
                        }
                    }
                    struct HeldStatue {
                        int place = 0;
                        Tomulo::Sculpt::Carried statue;
                    };
                    struct HeldChest {
                        Tomulo::Terrain::Inventory items;
                        std::vector<HeldStatue> statues;
                    };
                    std::vector<HeldChest> heldChests;
                    std::vector<Tomulo::Notices::Notice> heldNotices;
                    Tomulo::Sculpt::Block heldBlock;
                    Tomulo::Sculpt::State heldState;
                    bool heldSculpt = false;
                    int removed = 0;
                    if (!marked) {
                        for (uint32_t id : townIds) {
                            const Building::PlacedObject* object = world.find(id);
                            if (object == nullptr) {
                                continue;
                            }
                            const uint64_t uid = object->uid;
                            const std::string asset = object->asset;
                            if (Storage::isChest(asset) && !Storage::empty(world.getChest(uid))) {
                                HeldChest held;
                                held.items = world.getChest(uid);
                                if (const std::map<int, Tomulo::Sculpt::Carried>* inside = world.chestStatuesOf(uid)) {
                                    for (const auto& entry : *inside) {
                                        HeldStatue one;
                                        one.place = entry.first;
                                        one.statue = entry.second;
                                        held.statues.push_back(one);
                                    }
                                }
                                for (const HeldStatue& one : held.statues) {
                                    Tomulo::Sculpt::Carried taken;
                                    world.takeChestStatue(uid, one.place, taken);
                                }
                                world.setChest(uid, Tomulo::Terrain::Inventory());
                                heldChests.push_back(std::move(held));
                            }
                            if (heldNotices.empty() && asset.rfind("noticeboard_", 0) == 0) {
                                const std::vector<Tomulo::Notices::Notice>& notes = world.getNotices(uid);
                                if (!notes.empty()) {
                                    heldNotices = notes;
                                    world.setNotices(uid, {});
                                }
                            }
                            if (!heldSculpt && asset.rfind("plinth_", 0) == 0) {
                                if (const Tomulo::Sculpt::Block* block = world.getSculpt(uid)) {
                                    if (!block->empty()) {
                                        heldBlock = *block;
                                        heldState = world.getSculptState(uid);
                                        heldSculpt = true;
                                        world.setSculpt(uid, Tomulo::Sculpt::Block());
                                    }
                                }
                            }
                            const glm::dvec3 where = object->position;
                            world.remove(scene, id);
                            sendObjectRemoved(id, where);
                            removed++;
                        }
                    }
                    struct Seat {
                        float base = 0.0f;
                        double x0 = 0.0;
                        double z0 = 0.0;
                        double x1 = 0.0;
                        double z1 = 0.0;
                        bool wide = false;
                    };
                    auto worldOf = [&](float localX, float localZ, double& wx, double& wz) {
                        float ox = 0.0f;
                        float oz = 0.0f;
                        Tomulo::Town::localToWorld(site.yaw, localX, localZ, ox, oz);
                        wx = site.x + ox;
                        wz = site.z + oz;
                    };
                    std::map<int, Seat> seats;
                    std::map<int, std::vector<size_t>> members;
                    for (size_t i = 0; i < plan.size(); i++) {
                        if (plan[i].seat > 0) {
                            members[plan[i].seat].push_back(i);
                        }
                    }
                    // Pieces already on the plot. A second copy of a house can sit lower, on the same spots.
                    struct Standing {
                        uint32_t id = 0;
                        double x = 0.0;
                        double y = 0.0;
                        double z = 0.0;
                        const std::string* asset = nullptr;
                    };
                    std::vector<Standing> standing;
                    if (marked) {
                        standing.reserve(townIds.size());
                        for (uint32_t id : townIds) {
                            const Building::PlacedObject* object = world.find(id);
                            if (object == nullptr) {
                                continue;
                            }
                            standing.push_back(Standing{id, object->position.x, object->position.y, object->position.z, &object->asset});
                        }
                    }
                    for (const auto& group : members) {
                        float lo = 1.0e9f;
                        float hi = -1.0e9f;
                        float top = -1.0e9f;
                        double x0 = 1.0e9;
                        double z0 = 1.0e9;
                        double x1 = -1.0e9;
                        double z1 = -1.0e9;
                        for (size_t index : group.second) {
                            double wx = 0.0;
                            double wz = 0.0;
                            worldOf(plan[index].x, plan[index].z, wx, wz);
                            const float height = terrain.groundHeight(wx, wz, site.ground + 12.0f);
                            lo = std::min(lo, height);
                            hi = std::max(hi, height);
                            top = std::max(top, height);
                            x0 = std::min(x0, wx);
                            x1 = std::max(x1, wx);
                            z0 = std::min(z0, wz);
                            z1 = std::max(z1, wz);
                        }
                        Seat pad;
                        // Past the walls, so the ground drawn against them is still the sill. A pad that
                        // stops on the wall is pulled down toward the slope and the house looks raised.
                        pad.x0 = x0 - 1.2f;
                        pad.z0 = z0 - 1.2f;
                        pad.x1 = x1 + 1.2f;
                        pad.z1 = z1 + 1.2f;
                        pad.wide = std::max(pad.x1 - pad.x0, pad.z1 - pad.z0) >= 4.0f;
                        // A house already standing keeps the foundation it was built on: the top of each stack
                        // minus that stack's tallest piece. A lower copy on the same spot must not pull the pad down.
                        // A new house uses the high ground under it, and never more than 2.5 m above the low side.
                        std::vector<float> foundation;
                        if (marked) {
                            struct Stack {
                                float maxLift = -1.0e9f;
                                float maxY = -1.0e9f;
                                bool scanned = false;
                            };
                            std::map<std::string, std::map<int64_t, Stack>> stacks;
                            for (size_t index : group.second) {
                                double wx = 0.0;
                                double wz = 0.0;
                                worldOf(plan[index].x, plan[index].z, wx, wz);
                                const int64_t key = (static_cast<int64_t>(std::llround(wx * 4.0f)) << 32)
                                    | static_cast<uint32_t>(std::llround(wz * 4.0f));
                                Stack& stack = stacks[plan[index].asset][key];
                                stack.maxLift = std::max(stack.maxLift, plan[index].lift);
                                if (stack.scanned) {
                                    continue;
                                }
                                stack.scanned = true;
                                for (const Standing& one : standing) {
                                    if (*one.asset != plan[index].asset) {
                                        continue;
                                    }
                                    if (std::fabs(one.x - wx) >= 0.2f || std::fabs(one.z - wz) >= 0.2f) {
                                        continue;
                                    }
                                    stack.maxY = std::max(stack.maxY, static_cast<float>(one.y));
                                }
                            }
                            for (const auto& asset : stacks) {
                                for (const auto& stack : asset.second) {
                                    if (stack.second.maxY > -1.0e8f) {
                                        foundation.push_back(stack.second.maxY - stack.second.maxLift);
                                    }
                                }
                            }
                        }
                        if (!foundation.empty()) {
                            std::sort(foundation.begin(), foundation.end());
                            pad.base = foundation[foundation.size() / 2];
                        } else {
                            pad.base = marked ? top + 0.05f : std::min(hi, lo + 2.5f);
                        }
                        seats.emplace(group.first, pad);
                    }
                    // The lower copy of a house is a floor under the real one. Take those pieces away.
                    if (marked) {
                        std::vector<uint32_t> drop;
                        for (const Standing& one : standing) {
                            bool onPlan = false;
                            bool fits = false;
                            for (size_t index = 0; index < plan.size(); index++) {
                                if (plan[index].seat <= 0 || plan[index].asset != *one.asset) {
                                    continue;
                                }
                                double wx = 0.0;
                                double wz = 0.0;
                                worldOf(plan[index].x, plan[index].z, wx, wz);
                                if (std::fabs(one.x - wx) >= 0.2f || std::fabs(one.z - wz) >= 0.2f) {
                                    continue;
                                }
                                onPlan = true;
                                const auto found = seats.find(plan[index].seat);
                                if (found != seats.end() && std::fabs(one.y - (found->second.base + plan[index].lift)) < 0.45f) {
                                    fits = true;
                                    break;
                                }
                            }
                            if (onPlan && !fits) {
                                drop.push_back(one.id);
                            }
                        }
                        for (uint32_t id : drop) {
                            const Building::PlacedObject* one = world.find(id);
                            if (one == nullptr) {
                                continue;
                            }
                            const glm::dvec3 where = one->position;
                            world.remove(scene, id);
                            sendObjectRemoved(id, where);
                            removed++;
                        }
                    }
                    const double seated = sinceStart();
                    double scanned = seated;
                    if (!seats.empty()) {
                        double minX = 1.0e9;
                        double minZ = 1.0e9;
                        double maxX = -1.0e9;
                        double maxZ = -1.0e9;
                        for (const auto& entry : seats) {
                            const float blend = entry.second.wide ? 4.0f : 1.5f;
                            minX = std::min(minX, entry.second.x0 - blend);
                            minZ = std::min(minZ, entry.second.z0 - blend);
                            maxX = std::max(maxX, entry.second.x1 + blend);
                            maxZ = std::max(maxZ, entry.second.z1 + blend);
                        }
                        const float voxel = Tomulo::Terrain::VoxelSize;
                        int vx0 = static_cast<int>(std::floor((minX - Tomulo::Terrain::OriginX) / voxel));
                        int vz0 = static_cast<int>(std::floor((minZ - Tomulo::Terrain::OriginZ) / voxel));
                        int vx1 = static_cast<int>(std::floor((maxX - Tomulo::Terrain::OriginX) / voxel));
                        int vz1 = static_cast<int>(std::floor((maxZ - Tomulo::Terrain::OriginZ) / voxel));
                        vx0 = std::max(0, vx0);
                        vz0 = std::max(0, vz0);
                        vx1 = std::min<int>(Tomulo::Terrain::SizeX - 1, vx1);
                        vz1 = std::min<int>(Tomulo::Terrain::SizeZ - 1, vz1);
                        struct Job {
                            int x;
                            int z;
                            float target;
                            bool soil;
                        };
                        std::vector<Job> jobs;
                        auto outside = [](const Seat& pad, double x, double z) {
                            const double dx = x < pad.x0 ? pad.x0 - x : (x > pad.x1 ? x - pad.x1 : 0.0);
                            const double dz = z < pad.z0 ? pad.z0 - z : (z > pad.z1 ? z - pad.z1 : 0.0);
                            return static_cast<float>(std::sqrt(dx * dx + dz * dz));
                        };
                        // (A row of columns a job, on the movers at once: reading the ground under twenty thousand of them took most of
                        // the time a village's layout held the tick. The rows' jobs are then taken in order, as one after another.)
                        std::vector<std::vector<Job>> rows(static_cast<size_t>(std::max(0, vz1 - vz0 + 1)));
                        auto scanRow = [&](size_t r) {
                            const int vz = vz0 + static_cast<int>(r);
                            std::vector<Job>& row = rows[r];
                            for (int vx = vx0; vx <= vx1; vx++) {
                                if (!terrain.columnEditable(vx, vz)) {
                                    continue;
                                }
                                const double cx = Tomulo::Terrain::OriginX + (vx + 0.5) * voxel;
                                const double cz = Tomulo::Terrain::OriginZ + (vz + 0.5) * voxel;
                                const float cdx = static_cast<float>(cx - site.x);
                                const float cdz = static_cast<float>(cz - site.z);
                                if (cdx * cdx + cdz * cdz < 9.0f) {
                                    continue;
                                }
                                const float mdx = static_cast<float>(cx - markerX);
                                const float mdz = static_cast<float>(cz - markerZ);
                                if (mdx * mdx + mdz * mdz < 2.25f) {
                                    continue;
                                }
                                bool hard = false;
                                bool soil = false;
                                float hardY = 0.0f;
                                float accW = 0.0f;
                                float accH = 0.0f;
                                float maxW = 0.0f;
                                bool influenced = false;
                                for (const auto& entry : seats) {
                                    const Seat& pad = entry.second;
                                    const float blend = pad.wide ? 4.0f : 1.5f;
                                    const float dist = outside(pad, cx, cz);
                                    if (dist >= blend) {
                                        continue;
                                    }
                                    influenced = true;
                                    // The walls stand on this. The floor planks bottom here and top out 0.12 m higher,
                                    // so the ground meets the sill and does not come up into the room.
                                    const float level = pad.base;
                                    if (dist <= 0.0f) {
                                        hard = true;
                                        hardY = level;
                                        soil = cx > pad.x0 + 0.6f && cx < pad.x1 - 0.6f && cz > pad.z0 + 0.6f && cz < pad.z1 - 0.6f;
                                        break;
                                    }
                                    const float t = dist / blend;
                                    const float weight = 1.0f - t * t * (3.0f - 2.0f * t);
                                    accW += weight;
                                    accH += weight * level;
                                    maxW = std::max(maxW, weight);
                                }
                                if (!influenced) {
                                    continue;
                                }
                                const float natural = terrain.groundHeight(cx, cz, site.ground + 20.0f);
                                const float target = hard ? hardY : (accW > 0.0f ? (accH / accW) * maxW + natural * (1.0f - maxW) : natural);
                                if (std::fabs(target - natural) < 0.04f || (!hard && natural < target - 5.0f) || natural < target - 12.0f) {
                                    continue;
                                }
                                row.push_back(Job{vx, vz, target, soil && hard});
                            }
                        };
                        if (rows.size() >= 8 && movers->threads() > 0) {
                            terrain.beginParallel();
                            movers->run(rows.size(), scanRow);
                            terrain.endParallel();
                        } else {
                            for (size_t r = 0; r < rows.size(); r++) scanRow(r);
                        }
                        scanned = sinceStart();
                        for (const std::vector<Job>& row : rows) {
                            for (const Job& job : row) {
                                if (jobs.size() < 20000) jobs.push_back(job);
                            }
                        }
                        if (!jobs.empty()) {
                            Tomulo::Terrain::Edit edit;
                            edit.kind = Tomulo::Terrain::EditKind::Place;
                            edit.material = Tomulo::Terrain::Soil;
                            edit.center = glm::dvec3(site.x, site.ground, site.z);
                            // (Each column's changes worked out on the movers at once, reading only: a column's job reads and changes its
                            // own column, each voxel once. Then made here, in order.)
                            struct Change {
                                Tomulo::Terrain::VoxelChange previous;
                                Tomulo::Terrain::VoxelChange now;
                            };
                            std::vector<std::vector<Change>> changes(jobs.size());
                            auto levelColumn = [&](size_t k) {
                                const Job& job = jobs[k];
                                std::vector<Change>& out = changes[k];
                                auto put = [&](int x, int y, int z, uint8_t fill, uint8_t material) {
                                    if (y < 0 || y >= Tomulo::Terrain::SizeY || !terrain.columnEditable(x, z)) {
                                        return;
                                    }
                                    const Tomulo::Terrain::VoxelIndex id = Tomulo::Terrain::Field::index(x, y, z);
                                    if (terrain.voxelBlocked(id)) {
                                        return;
                                    }
                                    const Tomulo::Terrain::Voxel raw = terrain.at(id);
                                    if (raw.material == Tomulo::Terrain::Water || raw.material == Tomulo::Terrain::Lava || (raw.fill == fill && raw.material == material)) {
                                        return;
                                    }
                                    out.push_back(Change{Tomulo::Terrain::VoxelChange{id, raw.fill, raw.material}, Tomulo::Terrain::VoxelChange{id, fill, material}});
                                };
                                    int y = static_cast<int>(std::floor((job.target + 6.0f - Tomulo::Terrain::OriginY) / voxel));
                                    y = std::clamp(y, 0, Tomulo::Terrain::SizeY - 1);
                                    for (int step = 0; step < 40 && y + 1 < Tomulo::Terrain::SizeY; step++) {
                                        const Tomulo::Terrain::Voxel above = terrain.at(Tomulo::Terrain::Field::index(job.x, y + 1, job.z));
                                        if (above.fill == 0 || above.material == Tomulo::Terrain::Water || above.material == Tomulo::Terrain::Lava) {
                                            break;
                                        }
                                        y++;
                                    }
                                    for (int step = 0; step < 40 && y > 0; step++) {
                                        const Tomulo::Terrain::Voxel here = terrain.at(Tomulo::Terrain::Field::index(job.x, y, job.z));
                                        if (here.fill > 0 && here.material != Tomulo::Terrain::Water && here.material != Tomulo::Terrain::Lava) {
                                            break;
                                        }
                                        y--;
                                    }
                                    const Tomulo::Terrain::Voxel topVoxel = terrain.at(Tomulo::Terrain::Field::index(job.x, y, job.z));
                                    if (topVoxel.fill == 0 || topVoxel.material == Tomulo::Terrain::Water || topVoxel.material == Tomulo::Terrain::Lava) {
                                        return;
                                    }
                                    int ySurface = static_cast<int>(std::floor((job.target - Tomulo::Terrain::OriginY) / voxel));
                                    const float frac = (job.target - Tomulo::Terrain::OriginY) / voxel - static_cast<float>(ySurface);
                                    int fill = static_cast<int>(std::lround(frac * static_cast<float>(Tomulo::Terrain::FullFill)));
                                    if (fill <= 0) {
                                        ySurface -= 1;
                                        fill = Tomulo::Terrain::FullFill;
                                    }
                                    if (fill > Tomulo::Terrain::FullFill) {
                                        fill = Tomulo::Terrain::FullFill;
                                    }
                                    if (ySurface < 1 || ySurface >= Tomulo::Terrain::SizeY - 1) {
                                        return;
                                    }
                                    // Snow stays snow. Soil is the cap everywhere else. The skirt is rock, which does not slump
                                    // off the edge and pull the sill back down the slope.
                                    const uint8_t loose = topVoxel.material == Tomulo::Terrain::Snow
                                        ? static_cast<uint8_t>(Tomulo::Terrain::Snow)
                                        : static_cast<uint8_t>(Tomulo::Terrain::Soil);
                                    const uint8_t cap = job.soil ? loose : static_cast<uint8_t>(Tomulo::Terrain::Rock);
                                    if (y > ySurface) {
                                        for (int cut = y; cut > ySurface; cut--) {
                                            put(job.x, cut, job.z, 0, static_cast<uint8_t>(Tomulo::Terrain::Air));
                                        }
                                    } else if (y < ySurface) {
                                        // The old top is often only partly full. Fill it, or the new ground is a sheet over a gap.
                                        put(job.x, y, job.z, static_cast<uint8_t>(Tomulo::Terrain::FullFill), static_cast<uint8_t>(Tomulo::Terrain::Rock));
                                        for (int raised = y + 1; raised < ySurface; raised++) {
                                            put(job.x, raised, job.z, static_cast<uint8_t>(Tomulo::Terrain::FullFill), static_cast<uint8_t>(Tomulo::Terrain::Rock));
                                        }
                                    }
                                    put(job.x, ySurface, job.z, static_cast<uint8_t>(fill), cap);
                            };
                            if (jobs.size() >= 64 && movers->threads() > 0) {
                                terrain.beginParallel();
                                movers->run(jobs.size(), levelColumn);
                                terrain.endParallel();
                            } else {
                                for (size_t k = 0; k < jobs.size(); k++) levelColumn(k);
                            }
                            const double workedOut = sinceStart();
                            size_t changed = 0;
                            for (const std::vector<Change>& column : changes) {
                                changed += column.size();
                                for (const Change& change : column) {
                                    edit.previous.push_back(change.previous);
                                    edit.changes.push_back(change.now);
                                }
                            }
                            // (All at once: the chunks first edited made on the movers, the caches round the columns dropped
                            // once each. One voxel at a time was a fifth of a second.)
                            terrain.setMany(edit.changes, [this](size_t count, const std::function<void(size_t)>& job) { movers->run(count, job); });
                            const double set = sinceStart();
                            if (!edit.changes.empty()) {
                                broadcastTerrainEdit(edit, 0, 0);
                                std::cout << "[server] village levelling: " << jobs.size() << " columns worked out in " << static_cast<int>((workedOut - scanned) * 1000.0) << " ms, "
                                          << changed << " voxels set in " << static_cast<int>((set - workedOut) * 1000.0) << " ms, sent in " << static_cast<int>((sinceStart() - set) * 1000.0) << " ms" << std::endl;
                                terrainDirty = true;
                            }
                        }
                    }
                    const double levelled = sinceStart();
                    int placed = 0;
                    uint64_t chestUid = 0;
                    uint64_t boardUid = 0;
                    uint64_t plinthUid = 0;
                    auto spotOf = [&](float localX, float localZ, float lift, int seat) {
                        double wx = 0.0;
                        double wz = 0.0;
                        worldOf(localX, localZ, wx, wz);
                        float y = lift;
                        const auto found = seats.find(seat);
                        if (seat > 0 && found != seats.end()) {
                            y += found->second.base;
                        } else {
                            y += terrain.groundHeight(wx, wz, site.ground + 12.0f);
                        }
                        return glm::dvec3(wx, y, wz);
                    };
                    auto placePiece = [&](const std::string& asset, float localX, float localZ, float yaw, float lift, int seat, Tomulo::Building::PlacedObject& added, float pitch = 0.0f) {
                        return world.place(scene, asset, spotOf(localX, localZ, lift, seat), glm::vec3(pitch, yaw + site.yaw, 0.0f), TownOwner, &added);
                    };
                    // The pieces of a village that stands already, by where they are (a quarter meter grid): a planned piece
                    // already there is let be (placing it again only found the spot taken, two thousand times).
                    std::unordered_map<int64_t, std::vector<const Building::PlacedObject*>> there;
                    if (marked) {
                        for (uint32_t id : townIds) {
                            if (const Building::PlacedObject* object = world.find(id)) {
                                there[(static_cast<int64_t>(std::llround(object->position.x * 4.0f)) << 32) ^ static_cast<uint32_t>(std::llround(object->position.z * 4.0f))].push_back(object);
                            }
                        }
                    }
                    auto standsThere = [&](const std::string& asset, const glm::dvec3& at) {
                        const int64_t qx = std::llround(at.x * 4.0);
                        const int64_t qz = std::llround(at.z * 4.0);
                        for (int64_t dz = -1; dz <= 1; dz++) {
                            for (int64_t dx = -1; dx <= 1; dx++) {
                                auto cell = there.find(((qx + dx) << 32) ^ static_cast<uint32_t>(qz + dz));
                                if (cell == there.end()) {
                                    continue;
                                }
                                for (const Building::PlacedObject* object : cell->second) {
                                    if (object->asset == asset && std::fabs(object->position.x - at.x) < 0.2f && std::fabs(object->position.z - at.z) < 0.2f
                                        && std::fabs(object->position.y - at.y) < 0.45f) {
                                        return true;
                                    }
                                }
                            }
                        }
                        return false;
                    };
                    // What an old hamlet held (chests, notices, a sculpture) goes onto the new pieces at once; else the
                    // pieces go up over the next ticks.
                    const bool carrying = !heldChests.empty() || !heldNotices.empty() || heldSculpt;
                    PendingTown later;
                    for (const Tomulo::Town::Piece& piece : plan) {
                        const glm::dvec3 spot = spotOf(piece.x, piece.z, piece.lift, piece.seat);
                        if (marked && standsThere(piece.asset, spot)) {
                            continue;
                        }
                        if (!carrying) {
                            later.pieces.push_back({piece.asset, spot, glm::vec3(piece.pitch, piece.yaw + site.yaw, 0.0f)});
                            continue;
                        }
                        Tomulo::Building::PlacedObject added;
                        if (world.place(scene, piece.asset, spot, glm::vec3(piece.pitch, piece.yaw + site.yaw, 0.0f), TownOwner, &added) != Tomulo::Building::Result::Ok) {
                            continue;
                        }
                        placed++;
                        if (chestUid == 0 && Storage::isChest(piece.asset)) {
                            chestUid = added.uid;
                        }
                        if (boardUid == 0 && piece.asset.rfind("noticeboard_", 0) == 0) {
                            boardUid = added.uid;
                        }
                        if (plinthUid == 0 && piece.asset.rfind("plinth_", 0) == 0) {
                            plinthUid = added.uid;
                        }
                        sendAt(added.position, Net::encode(objectAddMessage(added)));
                    }
                    auto giveChest = [&](uint64_t uid, const HeldChest& held) {
                        world.setChest(uid, held.items);
                        for (const HeldStatue& one : held.statues) {
                            world.putChestStatue(uid, one.place, one.statue);
                        }
                    };
                    int pending = 0;
                    if (!heldChests.empty() && chestUid != 0) {
                        giveChest(chestUid, heldChests[0]);
                        pending = 1;
                    }
                    const float spareX[3] = {2.5f, -2.5f, 0.0f};
                    const float spareZ[3] = {4.25f, 4.25f, 4.75f};
                    for (int spare = 0; pending < static_cast<int>(heldChests.size()) && spare < 3; spare++) {
                        Tomulo::Building::PlacedObject added;
                        if (placePiece("chest_pine", spareX[spare], spareZ[spare], 0.0f, 0.52f, 0, added) != Tomulo::Building::Result::Ok) {
                            continue;
                        }
                        placed++;
                        sendAt(added.position, Net::encode(objectAddMessage(added)));
                        giveChest(added.uid, heldChests[static_cast<size_t>(pending)]);
                        pending++;
                    }
                    if (!heldNotices.empty() && boardUid != 0) {
                        world.setNotices(boardUid, heldNotices);
                    }
                    if (heldSculpt) {
                        if (plinthUid == 0) {
                            Tomulo::Building::PlacedObject added;
                            if (placePiece("plinth_pine", 0.0f, 4.75f, 0.0f, 0.45f, 0, added) == Tomulo::Building::Result::Ok) {
                                plinthUid = added.uid;
                                placed++;
                                sendAt(added.position, Net::encode(objectAddMessage(added)));
                            }
                        }
                        if (plinthUid != 0) {
                            world.setSculpt(plinthUid, heldBlock);
                            world.setSculptState(plinthUid, heldState);
                        }
                    }
                    if (!later.pieces.empty()) {
                        later.removed = removed;
                        later.at = glm::dvec3(site.x, ground, site.z);
                        later.started = townStarted;
                        later.planSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - townStarted).count();
                        std::cout << "[server] village layout: plan " << static_cast<int>(planned * 1000.0) << " ms, old pieces and seats " << static_cast<int>((seated - planned) * 1000.0)
                                  << ", levelling found " << static_cast<int>((scanned - seated) * 1000.0) << ", made " << static_cast<int>((levelled - scanned) * 1000.0)
                                  << ", pieces planned " << static_cast<int>((later.planSeconds - levelled) * 1000.0) << std::endl;
                        pendingTowns.push_back(std::move(later));
                    } else if (placed > 0 || removed > 0) {
                        terrainDirty = true;
                        std::cout << "[server] village at " << site.x << ", " << ground << ", " << site.z << " (" << placed << " pieces";
                        if (removed > 0) {
                            std::cout << ", " << removed << " old";
                        }
                        std::cout << ", " << static_cast<int>(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - townStarted).count()) << " ms)" << std::endl;
                    }
                }
            }
        }
    }
    Net::ObjectAddMessage Server::objectAddMessage(const Building::PlacedObject& object) {
        Net::ObjectAddMessage message;
        message.id = object.id;
        message.asset = object.asset;
        message.position = object.position;
        message.rotation = object.rotation;
        message.owner = object.owner;
        return message;
    }
    bool Server::startCandidate(double& x, double& z) {
        static std::mt19937 random{std::random_device{}()};
        // Away from the edge of the world. (Looked at from the generated columns alone: reading the ground makes its whole
        // tile, and most random spots are water or too high.)
        const double limit = Tomulo::World::PlayerAreaHalfSize - 300.0;
        std::uniform_real_distribution<double> range(-limit, limit);
        auto natural = [&](double px, double pz) {
            return static_cast<float>(Terrain::generatedSurface(static_cast<int32_t>(std::floor(px * 1000.0)), static_cast<int32_t>(std::floor(pz * 1000.0)), terrain.getSeed())) * 0.001f;
        };
        x = range(random);
        z = range(random);
        const float guess = natural(x, z);
        return guess >= -1.0f && guess <= 90.0f && std::fabs(natural(x + 3.0, z) - guess) <= 1.2f && std::fabs(natural(x - 3.0, z) - guess) <= 1.2f
               && std::fabs(natural(x, z + 3.0) - guess) <= 1.2f && std::fabs(natural(x, z - 3.0) - guess) <= 1.2f;
    }
    bool Server::startFits(double x, double z, glm::dvec3& start) {
        // The surface found from high up.
        float y = terrain.groundHeight(x, z, 150.0f);
        // Gentle ground (not a cliff, not the very top of a mountain), no tree trunk near, no
        // placed object close.
        if (y < -1.0f || y > 90.0f) {
            return false;
        }
        bool steep = false;
        for (const glm::vec2& offset : {glm::vec2(3.0f, 0.0f), glm::vec2(-3.0f, 0.0f), glm::vec2(0.0f, 3.0f), glm::vec2(0.0f, -3.0f)}) {
            if (std::fabs(terrain.groundHeight(x + offset.x, z + offset.y, y + 6.0f) - y) > 1.2f) {
                steep = true;
                break;
            }
        }
        if (steep || !Terrain::Trees::around(terrain, x, z, 3.0f).empty() || parcelMap.crowding(x, z, 4.0f) != nullptr) {
            return false;
        }
        // (The objects of the areas within 5 m only: every object for every newcomer grew with both.)
        bool built = false;
        std::vector<const Building::PlacedObject*> inArea;
        for (int az = Terrain::areaAlongZ(z - 5.0); az <= Terrain::areaAlongZ(z + 5.0) && !built; az++) {
            for (int ax = Terrain::areaAlongX(x - 5.0); ax <= Terrain::areaAlongX(x + 5.0) && !built; ax++) {
                world.objectsIn(Terrain::areaKey(ax, az), inArea);
                for (const Building::PlacedObject* object : inArea) {
                    const double dx = object->position.x - x;
                    const double dz = object->position.z - z;
                    if (dx * dx + dz * dz < 25.0) {
                        built = true;
                        break;
                    }
                }
            }
        }
        if (built) {
            return false;
        }
        start = glm::dvec3(x, y, z);
        return true;
    }
    void Server::prepareStarts() {
        if (!terrain.preparing()) {
            return;
        }
        for (int attempt = 0; startSpots.size() < StartSpotsAhead && attempt < 400; attempt++) {
            double x = 0.0, z = 0.0;
            if (startCandidate(x, z)) {
                terrain.prepareTiles(x, z, 8.0f, true);
                startSpots.push_back(glm::dvec2(x, z));
            }
        }
    }
    bool Server::randomStart(glm::dvec3& start) {
        // A spot whose ground the preparing threads made ahead (prepareStarts): looking for one here made its tile on the
        // tick, and with many newcomers that was a third of it.
        for (auto it = startSpots.begin(); it != startSpots.end();) {
            if (!terrain.tilesReady(it->x, it->y, 8.0f)) {
                ++it;
                continue;
            }
            const glm::dvec2 spot = *it;
            it = startSpots.erase(it);
            if (startFits(spot.x, spot.y, start)) {
                prepareStarts();
                return true;
            }
        }
        prepareStarts();
        // None made yet (the first comers): one found here.
        for (int attempt = 0; attempt < 200; attempt++) {
            double x = 0.0, z = 0.0;
            if (startCandidate(x, z) && startFits(x, z, start)) {
                return true;
            }
        }
        return false;
    }
    void Server::rememberPosition(const Player& player, bool markDirty) {
        if (player.bot || player.remote()) {
            return;
        }
        if (const Tomulo::GameObject* object = scene.findById(player.id)) {
            // Only worth a write to disk if they went somewhere (a meter or more).
            glm::dvec3 stored;
            if (markDirty && world.getPlayerPosition(player.name, stored) && glm::distance(stored, object->transform.position) < 1.0f) {
                markDirty = false;
            }
            world.setPlayerPosition(player.name, object->transform.position, markDirty);
        }
    }
    void Server::fellTrees(const Terrain::Edit& edit) {
        std::vector<Terrain::Trees::Fall> falls = Terrain::Trees::fellAfterEdit(terrain, edit);
        if (falls.empty()) {
            return;
        }
        terrainDirty = true;
        Net::TreeFelledMessage message;
        message.animate = 1;
        for (const Terrain::Trees::Fall& fall : falls) {
            message.trees.push_back({fall.tree.xMm, fall.tree.zMm, fall.directionDegrees});
        }
        std::cout << "[server] " << falls.size() << " tree(s) fell" << std::endl;
        broadcast(Net::encode(message), Net::ReliableChannel, true);
        if (clustered()) {
            const std::vector<uint8_t> felled = Cluster::wrap(Cluster::Type::TreesFelled, Net::encode(message));
            if (worldClock()) clusterBroadcast(felled); else clusterSend(0, felled);
        }
    }
    void Server::sendTreesSync(_ENetPeer* peer) {
        const auto& felled = terrain.getFelledTrees();
        if (felled.empty()) {
            return;
        }
        std::vector<uint64_t> keys;
        for (const auto& entry : felled) {
            keys.push_back(entry.first);
        }
        std::sort(keys.begin(), keys.end());
        for (size_t start = 0; start < keys.size(); start += Net::MaxFelledTrees) {
            Net::TreeFelledMessage message;
            message.animate = 0;
            for (size_t i = start; i < std::min(keys.size(), start + Net::MaxFelledTrees); i++) {
                message.trees.push_back({Terrain::Trees::keyX(keys[i]), Terrain::Trees::keyZ(keys[i]), 0.0f, static_cast<int32_t>(terrain.treeSinceFell(keys[i]))});
            }
            send(peer, Net::encode(message), Net::ReliableChannel, true);
        }
    }
    void Server::retryFailedTerrainSave() {
        if (terrainSaveFailed.exchange(false)) {
            terrain.saveEverything();
            terrainDirty = true;
        }
    }
    void Server::saveWorld() {
        // Not while a save started by startSave still writes the same files.
        joinSave();
        retryFailedTerrainSave();
        if (maps) {
            std::string mapError;
            if (!maps->save(mapError)) std::cout << "[server] saving the map's explored squares failed: " << mapError << std::endl;
        }
        // Everyone online is saved where they stand now.
        for (const auto& entry : players) {
            rememberPosition(entry.second, false);
        }
        // And the tagged animals where they stand.
        syncPets();
        if (config.worldPath == "none") {
            world.clearDirty();
            terrainDirty = false;
            return;
        }
        std::string error;
        if (terrainDirty) {
            if (terrain.save(terrainPath, error)) {
                terrainDirty = false;
                std::cout << "[server] saved the terrain to " << terrainPath << std::endl;
            } else {
                std::cout << "[server] saving the terrain failed: " << error << std::endl;
            }
        }
        if (!world.isDirty()) {
            return;
        }
        if (world.save(config.worldPath, error)) {
            world.clearDirty();
            std::cout << "[server] saved " << world.getObjects().size() << " objects to " << config.worldPath << std::endl;
        } else {
            // Stays dirty, so the next save tries again.
            std::cout << "[server] saving the world failed: " << error << std::endl;
        }
    }
    bool Server::startSave(bool withTerrain) {
        if (saveRunning.load()) return false;           // previous write still going; stay dirty
        if (saveThread.joinable()) saveThread.join();
        retryFailedTerrainSave();

        for (const auto& entry : players) rememberPosition(entry.second, false);
        syncPets();
        if (maps) {
            std::string mapError;
            if (!maps->save(mapError)) std::cout << "[server] saving the map's explored squares failed: " << mapError << std::endl;
        }
        if (config.worldPath == "none") {
            world.clearDirty();
            terrainDirty = false;
            return true;
        }

        const bool saveTerrain = withTerrain && terrainDirty;
        const bool saveWorld_  = world.isDirty();
        if (!saveTerrain && !saveWorld_) return true;

        if (saveTerrain) terrainDirty = false;
        if (saveWorld_)  world.clearDirty();

        const std::string tPath = terrainPath;
        const std::string wPath = config.worldPath;
        // What to write is taken here, on the simulation's thread (the next step changes the terrain and the objects): the
        // terrain's changed regions, and a copy of the world's saved state. The world's text is made from that copy on the save
        // thread, with the writing (made here, with a big world and a thousand players, it took the tick some 350 ms).
        Terrain::Field::SaveParts terrainParts;
        const auto copyStarted = std::chrono::steady_clock::now();
        if (saveTerrain) {
            terrainParts = terrain.takeSave();
        }
        // (On the movers' threads, the copying shared out: one job each.)
        auto runner = [this](size_t count, const std::function<void(size_t)>& job) {
            if (movers->threads() > 0) {
                movers->run(count, job, 1);
            } else {
                for (size_t i = 0; i < count; i++) {
                    job(i);
                }
            }
        };
        std::string copyTimings;
        Building::PlacedObjects worldCopy = saveWorld_ ? world.saveCopy(runner, &copyTimings) : Building::PlacedObjects();
        const double copyMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - copyStarted).count();

        saveRunning.store(true);
        saveThread = std::thread([this, saveTerrain, saveWorld_, tPath, wPath, copyMs, copyTimings, terrainParts = std::move(terrainParts), worldCopy = std::move(worldCopy)]() {
            std::string error;
            const auto encodeStarted = std::chrono::steady_clock::now();
            const std::string worldText = saveWorld_ ? worldCopy.encode() : std::string();
            const double encodeMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - encodeStarted).count();
            if (saveTerrain) {
                if (Terrain::Field::writeSave(tPath, terrainParts, error)) {
                    std::cout << "[server] saved the terrain to " << tPath << " (" << terrainParts.regions.size() << " regions changed; taken on the tick: found in "
                              << static_cast<int>(terrainParts.findMs) << " ms, regions " << static_cast<int>(terrainParts.regionsMs) << " ms, lakes "
                              << static_cast<int>(terrainParts.lakesMs) << " ms)" << std::endl;
                } else {
                    std::cout << "[server] saving the terrain failed: " << error << std::endl;
                    terrainSaveFailed.store(true);
                }
            }
            if (saveWorld_) {
                if (writeAtomic(wPath, worldText, error))
                    std::cout << "[server] saved the world to " << wPath << " (taken on the tick in " << static_cast<int>(copyMs) << " ms: " << copyTimings
                              << "; encoded in " << static_cast<int>(encodeMs) << " ms on the save thread)" << std::endl;
                else
                    std::cout << "[server] saving the world failed: " << error << std::endl;
            }
            saveRunning.store(false);
        });
        return true;
    }
    void Server::joinSave() {
        if (saveThread.joinable()) {
            saveThread.join();
        }
    }

    bool Server::writeAtomic(const std::string& path, const std::string& bytes, std::string& error) {
        const std::string temporary = path + ".tmp";
        {
            std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
            if (!file) { error = "cannot write " + temporary; return false; }
            file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            file.flush();
            if (!file) { error = "failed writing " + temporary; return false; }
        }
#ifdef _WIN32
        // (std::rename does not replace an existing file on Windows.)
        if (!MoveFileExA(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            error = "cannot replace " + path + " (error " + std::to_string(GetLastError()) + ")";
            return false;
        }
#else
        if (std::rename(temporary.c_str(), path.c_str()) != 0) {
            error = "cannot replace " + path;
            return false;
        }
#endif
        return true;
    }
    // Is what the others are told of a player the same in both (not the own player's inputAck, speed and push).
    static bool sameLook(const Net::EntityState& a, const Net::EntityState& b) {
        return a.transform.position == b.transform.position && a.transform.rotation == b.transform.rotation && a.transform.scale == b.transform.scale
               && a.flags == b.flags && a.armour == b.armour && a.shield == b.shield && a.jewellery == b.jewellery && a.mount == b.mount
               && a.mountHead == b.mountHead && a.mountTail == b.mountTail && a.mountWings == b.mountWings && a.mountShiny == b.mountShiny
               && a.boatWood == b.boatWood && a.held == b.held;
    }
    static bool sameWire(const Net::AnimalWire& a, const Net::AnimalWire& b) {
        return a.x == b.x && a.y == b.y && a.z == b.z && a.yaw == b.yaw && a.species == b.species && a.state == b.state && a.health == b.health
               && a.growth == b.growth && a.head == b.head && a.tail == b.tail && a.wings == b.wings && a.person == b.person;
    }
    void Server::broadcastSnapshot() {
        // Every player's state once; then each client gets its own player and the players nearby it (Net::SnapshotRange),
        // found through a grid of cells as wide as the range, so a snapshot costs about the same with 50 players on the
        // server or 5000.
        struct Shown {
            Player* player = nullptr;
            glm::dvec3 position = glm::dvec3(0.0);
            Net::EntityState state;
            Net::PlayerWire wire;
        };
        using SnapClock = std::chrono::steady_clock;
        const auto snapStart = SnapClock::now();
        auto lapSnapshot = [&](SnapshotPart part, SnapClock::time_point& from) {
            const auto now = SnapClock::now();
            snapshotSplit[part] += std::chrono::duration<double>(now - from).count();
            from = now;
        };
        auto snapLap = snapStart;
        // (In the order of their ids: each client's view is gone through in it, which is the order its snapshot has them in.)
        struct Found {
            uint32_t id;
            Player* player;
            const Tomulo::GameObject* object;
        };
        std::vector<Found> found;
        found.reserve(players.size());
        for (auto& entry : players) {
            if (const Tomulo::GameObject* object = scene.findById(entry.first)) {
                found.push_back({entry.first, &entry.second, object});
            }
        }
        std::sort(found.begin(), found.end(), [](const Found& a, const Found& b) { return a.id < b.id; });
        std::vector<Shown> bodies;
        bodies.reserve(found.size());
        std::vector<const Tomulo::GameObject*> bodyObjects;
        bodyObjects.reserve(found.size());
        for (const Found& entry : found) {
            bodies.push_back({entry.player, entry.object->transform.position, Net::EntityState(), Net::PlayerWire()});
            bodyObjects.push_back(entry.object);
        }
        // Each one's state (on the movers' threads with many: each reads its own player and writes its own body).
        auto showBody = [&](size_t i) {
            Shown& shown = bodies[i];
            Player& body = *shown.player;
            shown.state = stateOf(body, *bodyObjects[i]);
            shown.wire = Net::wireOf(shown.state);
            // (Its rest's stamp: the others' bases have it, not the rest itself.)
            if (!Net::sameRest(shown.wire, body.restWire)) {
                body.restWire = shown.wire;
                body.restStamp = restStamps.fetch_add(1, std::memory_order_relaxed) + 1;
            }
            shown.wire.restStamp = body.restStamp;
            // How many snapshots it has stood unchanged (what the others are told of it; Net::SnapshotIdleTicks).
            if (sameLook(body.lastState, shown.state)) {
                body.stillTicks = std::min<uint32_t>(body.stillTicks + 1, 255);
            } else {
                body.lastState = shown.state;
                body.stillTicks = 0;
            }
        };
        if (bodies.size() >= 128 && movers->threads() > 0) {
            movers->run(bodies.size(), showBody);
        } else {
            for (size_t i = 0; i < bodies.size(); i++) {
                showBody(i);
            }
        }
        auto cellKey = [](int cx, int cz) {
            return (static_cast<int64_t>(cx) << 32) ^ static_cast<uint32_t>(cz);
        };
        auto cellOf = [](const glm::dvec3& position, float size) {
            return std::make_pair(static_cast<int>(std::floor(position.x / size)), static_cast<int>(std::floor(position.z / size)));
        };
        // (The grids keep their cells' lists from the snapshot before, emptied; the empty cells go now and then.)
        const bool sweepGrids = snapshotsSent % 200 == 0;
        auto resetGrid = [&](std::unordered_map<int64_t, std::vector<uint32_t>>& grid) {
            for (auto it = grid.begin(); it != grid.end();) {
                if (sweepGrids && it->second.empty()) {
                    it = grid.erase(it);
                } else {
                    it->second.clear();
                    ++it;
                }
            }
        };
        std::unordered_map<int64_t, std::vector<uint32_t>>& playerGrid = snapshotPlayerGrid;
        resetGrid(playerGrid);
        for (uint32_t i = 0; i < bodies.size(); i++) {
            const auto [cx, cz] = cellOf(bodies[i].position, Net::SnapshotLeaveRange);
            playerGrid[cellKey(cx, cz)].push_back(i);
        }
        lapSnapshot(SnapPlayers, snapLap);
        // The chickens the same way, in cells of Net::ChickenRange (with those of the other servers of a cluster): only
        // those in the cells next to a client's, the others are in no snapshot.
        // (The clients' own cells first, each once: in a crowd they are a few, and nine for each client was thousands.)
        snapshotAnimalCells.clear();
        std::vector<std::pair<int, int>> clientCells;
        for (const Shown& body : bodies) {
            if (body.player->peer != nullptr) {
                clientCells.push_back(cellOf(body.position, Net::ChickenRange));
            }
        }
        std::sort(clientCells.begin(), clientCells.end());
        clientCells.erase(std::unique(clientCells.begin(), clientCells.end()), clientCells.end());
        for (const auto& [cx, cz] : clientCells) {
            for (int dz = -1; dz <= 1; dz++) {
                for (int dx = -1; dx <= 1; dx++) {
                    snapshotAnimalCells.insert(cellKey(cx + dx, cz + dz));
                }
            }
        }
        std::vector<Net::ChickenEntry> animals;
        std::unordered_map<int64_t, std::vector<uint32_t>>& chickenGrid = snapshotAnimalGrid;
        resetGrid(chickenGrid);
        auto addAnimal = [&](const Net::ChickenEntry& entry) {
            const auto [cx, cz] = cellOf(entry.position, Net::ChickenRange);
            const int64_t key = cellKey(cx, cz);
            if (snapshotAnimalCells.count(key) != 0) {
                chickenGrid[key].push_back(static_cast<uint32_t>(animals.size()));
                animals.push_back(entry);
            }
        };
        for (const Tomulo::Chickens::Chicken& chicken : flock.all()) {
            const auto [cx, cz] = cellOf(chicken.position, Net::ChickenRange);
            if (snapshotAnimalCells.count(cellKey(cx, cz)) != 0) {
                addAnimal(animalEntry(chicken));
            }
        }
        for (const ClusterLink& link : links) {
            for (const Net::ChickenEntry& entry : link.animals) {
                addAnimal(entry);
            }
        }
        std::vector<Net::AnimalWire> animalWires(animals.size());
        for (size_t i = 0; i < animals.size(); i++) {
            animalWires[i] = Net::wireOf(animals[i]);
        }
        // How many snapshots each animal has stood unchanged (as the wire has it: one moving less than a step is not told
        // anything new). An animal away from the clients and back starts again at moving.
        animalStamp++;
        std::vector<uint8_t> animalStill(animals.size());
        for (uint32_t i = 0; i < animals.size(); i++) {
            AnimalRest& rest = animalRest[animals[i].id];
            if (rest.seen + 1 != animalStamp || !sameWire(rest.last, animalWires[i])) {
                rest.last = animalWires[i];
                rest.still = 0;
            } else {
                rest.still = std::min<uint32_t>(rest.still + 1, 255);
            }
            rest.seen = animalStamp;
            animalStill[i] = static_cast<uint8_t>(rest.still);
        }
        if (animalStamp % 200 == 0) {
            for (auto it = animalRest.begin(); it != animalRest.end();) {
                it = it->second.seen != animalStamp ? animalRest.erase(it) : std::next(it);
            }
        }
        snapshotAnimalSpans.clear();
        snapshotAnimalX.clear();
        snapshotAnimalY.clear();
        snapshotAnimalZ.clear();
        snapshotAnimalIndex.clear();
        for (const auto& cell : chickenGrid) {
            if (cell.second.empty()) {
                continue;
            }
            const auto from = static_cast<uint32_t>(snapshotAnimalIndex.size());
            const auto [cx, cz] = cellOf(animals[cell.second.front()].position, Net::ChickenRange);
            const double cornerX = static_cast<double>(cx) * Net::ChickenRange;
            const double cornerZ = static_cast<double>(cz) * Net::ChickenRange;
            for (uint32_t index : cell.second) {
                snapshotAnimalX.push_back(static_cast<float>(animals[index].position.x - cornerX));
                snapshotAnimalY.push_back(static_cast<float>(animals[index].position.y));
                snapshotAnimalZ.push_back(static_cast<float>(animals[index].position.z - cornerZ));
                snapshotAnimalIndex.push_back(index);
            }
            snapshotAnimalSpans[cell.first] = {from, static_cast<uint32_t>(snapshotAnimalIndex.size())};
        }
        lapSnapshot(SnapAnimals, snapLap);
        // Each client's snapshot is made on the movers' threads (it reads the lists above and changes only its own player's
        // inSnapshot), then they all go to ENet at once.
        std::vector<uint32_t> receivers;
        for (uint32_t i = 0; i < bodies.size(); i++) {
            if (bodies[i].player->peer != nullptr) {
                receivers.push_back(i);
            }
        }
        std::vector<std::vector<uint8_t>> packets(receivers.size());
        // (For --stats: the other players and the animals in each.)
        std::vector<std::pair<uint32_t, uint32_t>> contents(receivers.size());
        // The players in each client's view it was not told of yet (introduced before its snapshot goes), and the tagged animals
        // whose names it was not sent yet.
        std::vector<std::vector<uint32_t>> strangers(receivers.size());
        std::vector<std::vector<uint32_t>> petNames(receivers.size());
        // What the clients' searches read of each body, side by side (not through its Player, scattered in memory: in a
        // crowd every client looks at every body).
        std::vector<glm::dvec3> bodyAt(bodies.size());
        std::vector<uint32_t> bodyId(bodies.size());
        std::vector<uint8_t> bodyStill(bodies.size());
        // (And each body by its id, for marking a client's last view: a table by id, the ids are not many more than the objects.)
        const uint32_t slotStamp = snapshotsSent + 1;
        for (size_t i = 0; i < bodies.size(); i++) {
            bodyAt[i] = bodies[i].position;
            bodyId[i] = bodies[i].player->id;
            bodyStill[i] = static_cast<uint8_t>(std::min<uint32_t>(bodies[i].player->stillTicks, 255));
            if (bodyId[i] >= snapshotBodySlots.size()) {
                snapshotBodySlots.resize(static_cast<size_t>(bodyId[i]) + 1024, {0u, 0u});
            }
            snapshotBodySlots[bodyId[i]] = {slotStamp, static_cast<uint32_t>(i)};
        }
        snapshotCellSpans.clear();
        snapshotCellX.clear();
        snapshotCellY.clear();
        snapshotCellZ.clear();
        snapshotCellBody.clear();
        for (const auto& cell : playerGrid) {
            if (cell.second.empty()) {
                continue;
            }
            const auto from = static_cast<uint32_t>(snapshotCellBody.size());
            // (From the corner: floats of where they are in a world hundreds of km wide would be a few cm off.)
            const auto [cx, cz] = cellOf(bodyAt[cell.second.front()], Net::SnapshotLeaveRange);
            const double cornerX = static_cast<double>(cx) * Net::SnapshotLeaveRange;
            const double cornerZ = static_cast<double>(cz) * Net::SnapshotLeaveRange;
            for (uint32_t index : cell.second) {
                snapshotCellX.push_back(static_cast<float>(bodyAt[index].x - cornerX));
                snapshotCellY.push_back(static_cast<float>(bodyAt[index].y));
                snapshotCellZ.push_back(static_cast<float>(bodyAt[index].z - cornerZ));
                snapshotCellBody.push_back(index);
            }
            snapshotCellSpans[cell.first] = {from, static_cast<uint32_t>(snapshotCellBody.size())};
        }
        const uint32_t tick = static_cast<uint32_t>(simulation.getTick());
        // (Each client's build split, added up after.)
        std::vector<std::array<double, BuildPartCount>> buildTimes(receivers.size());
        auto build = [&](size_t k) {
            const Shown& self = bodies[receivers[k]];
            Player& player = *self.player;
            auto buildLap = SnapClock::now();
            auto lapBuild = [&](BuildPart part) {
                const auto now = SnapClock::now();
                buildTimes[k][part] += std::chrono::duration<double>(now - buildLap).count();
                buildLap = now;
            };
            // (What a client's build works in is each thread's own, kept from one client to the next: made anew for each, it was
            // a dozen allocations a client.)
            thread_local Net::SnapshotMessage reusedSnapshot;
            Net::SnapshotMessage& snapshot = reusedSnapshot;
            snapshot.entities.clear();
            snapshot.gone.clear();
            snapshot.chickens.clear();
            snapshot.chickensGone.clear();
            snapshot.players.clear();
            snapshot.playerBases.clear();
            snapshot.playerBaseTicks.clear();
            snapshot.animals.clear();
            snapshot.animalBases.clear();
            snapshot.animalBaseTicks.clear();
            snapshot.baseTick = 0;
            snapshot.missingBases = 0;
            snapshot.ownAsClaimed = false;
            snapshot.ownAsBase = false;
            snapshot.tick = tick;
            // The bodies near it: in, closer than SnapshotRange; already in its view, until beyond SnapshotLeaveRange (only
            // those in between need looking up in it).
            struct Near {
                float key = 0.0f;
                float distance2 = 0.0f;
                uint32_t index = 0;
            };
            thread_local std::vector<Near> reusedNearby;
            std::vector<Near>& nearby = reusedNearby;
            nearby.clear();
            thread_local std::vector<uint32_t> reusedSeen;
            std::vector<uint32_t>& seen = reusedSeen;
            seen.clear();
            const uint32_t selfIndex = receivers[k];
            // The bodies in its last view, marked (the search, the choice and the tiers ask of each body: a mark, not a search
            // of the list each time).
            thread_local std::vector<uint8_t> reusedHad;
            std::vector<uint8_t>& had = reusedHad;
            had.assign(bodies.size(), 0);
            // (One of them with no body now is gone at once; the others by their marks, below.)
            for (uint32_t id : player.inSnapshot) {
                if (id < snapshotBodySlots.size() && snapshotBodySlots[id].first == slotStamp) {
                    had[snapshotBodySlots[id].second] = 1;
                } else {
                    snapshot.gone.push_back(id);
                }
            }
            const glm::dvec3 here = self.position;
            constexpr float Enter2 = Net::SnapshotRange * Net::SnapshotRange;
            constexpr float Leave2 = Net::SnapshotLeaveRange * Net::SnapshotLeaveRange;
            const auto [px, pz] = cellOf(here, Net::SnapshotLeaveRange);
            // (One already in its view weighs as nearer: in a crowd of more than the snapshot takes, it keeps its place
            // unless the others are clearly nearer; at the edge of the nearest ones they blinked in and out as the distances
            // shifted. Those weighing more than cutoff are only counted, in inRange.)
            size_t inRange = 0;
            auto search = [&](float cutoff) {
                inRange = 0;
                nearby.clear();
                for (int dz = -1; dz <= 1; dz++) {
                    for (int dx = -1; dx <= 1; dx++) {
                        auto span = snapshotCellSpans.find(cellKey(px + dx, pz + dz));
                        if (span == snapshotCellSpans.end()) {
                            continue;
                        }
                        const float hx = static_cast<float>(here.x - static_cast<double>(px + dx) * Net::SnapshotLeaveRange);
                        const float hy = static_cast<float>(here.y);
                        const float hz = static_cast<float>(here.z - static_cast<double>(pz + dz) * Net::SnapshotLeaveRange);
                        for (uint32_t i = span->second.first; i < span->second.second; i++) {
                            const float ox = snapshotCellX[i] - hx;
                            const float oy = snapshotCellY[i] - hy;
                            const float oz = snapshotCellZ[i] - hz;
                            const float distance2 = ox * ox + oy * oy + oz * oz;
                            if (distance2 >= Leave2) {
                                continue;
                            }
                            const uint32_t index = snapshotCellBody[i];
                            const bool was = had[index] != 0;
                            if ((distance2 >= Enter2 && !was) || index == selfIndex) {
                                continue;
                            }
                            inRange++;
                            const float key = was ? distance2 * 0.7f : distance2;
                            if (key <= cutoff) {
                                nearby.push_back({key, distance2, index});
                            }
                        }
                    }
                }
            };
            // (In a crowd, only those within about where the snapshot before took them to: the choice was most of the
            // build when every client sorted out its nearest 128 of a thousand. All again if that left too few.)
            search(player.chooseCutoff);
            if (nearby.size() < Net::MaxSnapshotPlayers && inRange > nearby.size()) {
                search(std::numeric_limits<float>::infinity());
            }
            lapBuild(BuildSearch);
            if (nearby.size() > Net::MaxSnapshotPlayers) {
                // The nearest MaxSnapshotPlayers by key: counted into buckets of key first, then all of those in the buckets
                // under the one where the count passes it, and the nearest of that one's few. (A key is under Leave2. One
                // nth_element over the whole view was a tenth of the build with 1500 in it.)
                constexpr size_t Buckets = 1024;
                constexpr float BucketScale = static_cast<float>(Buckets) / Leave2;
                auto bucketOf = [](float key) { return std::min(Buckets - 1, static_cast<size_t>(key * BucketScale)); };
                thread_local std::array<uint32_t, Buckets> reusedCounts;
                std::array<uint32_t, Buckets>& counts = reusedCounts;
                counts.fill(0);
                for (const Near& candidate : nearby) {
                    counts[bucketOf(candidate.key)]++;
                }
                size_t edge = 0;
                size_t below = 0;
                while (below + counts[edge] < Net::MaxSnapshotPlayers) {
                    below += counts[edge++];
                }
                thread_local std::vector<Near> reusedEdge;
                std::vector<Near>& atEdge = reusedEdge;
                atEdge.clear();
                size_t kept = 0;
                for (size_t i = 0; i < nearby.size(); i++) {
                    const size_t bucket = bucketOf(nearby[i].key);
                    if (bucket < edge) {
                        nearby[kept++] = nearby[i];
                    } else if (bucket == edge) {
                        atEdge.push_back(nearby[i]);
                    }
                }
                const size_t wanted = Net::MaxSnapshotPlayers - kept;
                if (wanted < atEdge.size()) {
                    std::nth_element(atEdge.begin(), atEdge.begin() + static_cast<std::ptrdiff_t>(wanted), atEdge.end(), [](const Near& a, const Near& b) { return a.key < b.key; });
                }
                for (size_t i = 0; i < wanted; i++) {
                    nearby[kept++] = atEdge[i];
                }
                nearby.resize(kept);
            }
            if (inRange > Net::MaxSnapshotPlayers) {
                // (A little past the farthest taken: from one snapshot to the next a crowd moves little.)
                float farthest = 0.0f;
                for (const Near& candidate : nearby) {
                    farthest = std::max(farthest, candidate.key);
                }
                player.chooseCutoff = farthest * 1.3f;
            } else {
                player.chooseCutoff = std::numeric_limits<float>::infinity();
            }
            // The tiers' edges: the SnapshotNearPlayers-th and SnapshotMidPlayers-th nearest (ties by index) of those closer
            // than SnapshotMidRange, the farther ones being in the last tier whatever their rank. (Each as one u64, the
            // distance's float bits above the index, which keeps their order: sorting the whole view by two fields was
            // most of the choice in a crowd.)
            constexpr float NearRange2 = Net::SnapshotNearRange * Net::SnapshotNearRange;
            constexpr float MidRange2 = Net::SnapshotMidRange * Net::SnapshotMidRange;
            auto rankOf = [](float distance2, uint32_t index) {
                uint32_t bits = 0;
                std::memcpy(&bits, &distance2, sizeof(bits));
                return (static_cast<uint64_t>(bits) << 32) | index;
            };
            // The view marked (had: bit 1) with each one's distance beside it, in the same pass. Only those within about
            // where the edge was the snapshot before are ranked: with more than SnapshotMidPlayers of them the edges are
            // among them all the same. (All within SnapshotMidRange again if that left too few to be sure.)
            thread_local std::vector<float> reusedDistances;
            std::vector<float>& distanceOf = reusedDistances;
            distanceOf.resize(bodies.size());
            thread_local std::vector<uint64_t> reusedRanked;
            std::vector<uint64_t>& ranked = reusedRanked;
            ranked.clear();
            size_t withinMid = 0;
            const float tierCutoff = player.tierCutoff;
            for (const Near& other : nearby) {
                had[other.index] = static_cast<uint8_t>(had[other.index] | 2);
                distanceOf[other.index] = other.distance2;
                if (other.distance2 < MidRange2) {
                    withinMid++;
                    if (other.distance2 <= tierCutoff) {
                        ranked.push_back(rankOf(other.distance2, other.index));
                    }
                }
            }
            if (ranked.size() <= Net::SnapshotMidPlayers && withinMid > ranked.size()) {
                ranked.clear();
                for (const Near& other : nearby) {
                    if (other.distance2 < MidRange2) {
                        ranked.push_back(rankOf(other.distance2, other.index));
                    }
                }
            }
            uint64_t nearEdge = ~0ull;
            uint64_t midEdge = ~0ull;
            player.tierCutoff = std::numeric_limits<float>::infinity();
            if (ranked.size() > Net::SnapshotMidPlayers) {
                std::nth_element(ranked.begin(), ranked.begin() + static_cast<std::ptrdiff_t>(Net::SnapshotMidPlayers), ranked.end());
                midEdge = ranked[Net::SnapshotMidPlayers];
                const uint32_t bits = static_cast<uint32_t>(midEdge >> 32);
                float edge = 0.0f;
                std::memcpy(&edge, &bits, sizeof(edge));
                player.tierCutoff = edge * 1.3f;
            }
            const size_t firstRanked = std::min(ranked.size(), Net::SnapshotMidPlayers);
            if (firstRanked > Net::SnapshotNearPlayers) {
                std::nth_element(ranked.begin(), ranked.begin() + static_cast<std::ptrdiff_t>(Net::SnapshotNearPlayers), ranked.begin() + static_cast<std::ptrdiff_t>(firstRanked));
                nearEdge = ranked[Net::SnapshotNearPlayers];
            }
            lapBuild(BuildChoose);
            // The far ones (and in a crowd, those past the nearest few) go in every second or fourth snapshot
            // (Net::SnapshotNearRange), each in another one so the snapshots stay about the same size; one coming into
            // view goes in at once.
            // What the client said it has: the snapshots it acked since the last one, each telling what it has of the
            // others and the animals in it (the newest of those for each).
            for (uint32_t ack : player.acks) {
                const Player::SentSnapshot& sent = player.sentSnapshots[ack % Net::SnapshotBaseTicks];
                if (ack == 0 || ack > tick || sent.tick != ack) {
                    continue;
                }
                player.hasPlayers.take(sent.players, ack);
                player.hasAnimals.take(sent.animals, ack);
                player.newestAck = std::max(player.newestAck, ack);
            }
            player.acks.clear();
            // (What is too old to tell from goes now and then.)
            if ((tick + player.id) % 64 == 0) {
                auto recent = [&](uint32_t from) { return from + Net::SnapshotBaseTicks > tick; };
                player.hasPlayers.keepOnly(recent);
                player.hasAnimals.keepOnly(recent);
            }
            lapBuild(BuildAcks);
            snapshot.baseTick = player.newestAck + Net::SnapshotBaseTicks > tick ? player.newestAck : 0;
            // (The players go in id order: their lookups pass along what it has.)
            size_t hasAt = 0;
            auto addPlayer = [&](const Net::PlayerWire& wire) {
                snapshot.players.push_back(wire);
                uint32_t from = 0;
                const Net::PlayerBase* has = player.hasPlayers.find(wire.id, from, hasAt);
                const bool usable = has != nullptr && from + Net::SnapshotBaseTicks > tick;
                snapshot.playerBases.push_back(usable ? has : nullptr);
                snapshot.playerBaseTicks.push_back(usable ? from : 0);
            };
            auto addAnimal = [&](const Net::AnimalWire& wire) {
                snapshot.animals.push_back(wire);
                uint32_t from = 0;
                const Net::AnimalWire* has = player.hasAnimals.find(wire.id, from);
                const bool usable = has != nullptr && from + Net::SnapshotBaseTicks > tick;
                snapshot.animalBases.push_back(usable ? has : nullptr);
                snapshot.animalBaseTicks.push_back(usable ? from : 0);
            };
            snapshot.entities.clear();
            snapshot.entities.push_back(self.state);
            // Its own position where the client has it: where it claimed for the newest input, or as the base snapshot had it.
            snapshot.ownAsClaimed = player.claimTakenSequence != 0 && player.claimTakenSequence == player.lastAppliedSequence
                                    && self.state.transform.position == player.claimTakenPosition;
            const Player::SentSnapshot& base = player.sentSnapshots[snapshot.baseTick % Net::SnapshotBaseTicks];
            snapshot.ownAsBase = snapshot.baseTick != 0 && base.tick == snapshot.baseTick && base.own == self.state.transform.position;
            // Then gone through in the bodies' order, which is by id: the entries go in the order the encoding wants, and the
            // reads go along the arrays. (With a view a small share of the bodies, its own indices sorted, not all the marks.)
            // Each goes in every snapshot, every second or every fourth by its tier.
            static_assert(Net::SnapshotIdleEvery == 4, "the tiers: every 1, 2 or 4 snapshots");
            seen.clear();
            auto showOther = [&](uint32_t index, float distance2) {
                const uint64_t rank = rankOf(distance2, index);
                const uint32_t every = bodyStill[index] >= Net::SnapshotIdleTicks || distance2 >= MidRange2 || rank >= midEdge ? 4
                                       : distance2 >= NearRange2 || rank >= nearEdge ? 2 : 1;
                const uint32_t otherId = bodyId[index];
                const bool was = (had[index] & 1) != 0;
                if (((snapshotsSent + otherId) & (every - 1)) == 0 || !was) {
                    addPlayer(bodies[index].wire);
                }
                seen.push_back(otherId);
                // (One in its last view was introduced then.)
                if (!was && player.knownPlayers.count(otherId) == 0) {
                    strangers[k].push_back(index);
                }
            };
            // (And those of its last view not in this one, by the marks.)
            if (nearby.size() * 8 >= bodies.size()) {
                for (uint32_t index = 0; index < bodies.size(); index++) {
                    const uint8_t mark = had[index];
                    if (mark >= 2) {
                        showOther(index, distanceOf[index]);
                    } else if (mark == 1) {
                        snapshot.gone.push_back(bodyId[index]);
                    }
                }
            } else {
                std::sort(nearby.begin(), nearby.end(), [](const Near& a, const Near& b) { return a.index < b.index; });
                for (const Near& other : nearby) {
                    showOther(other.index, other.distance2);
                }
                for (uint32_t id : player.inSnapshot) {
                    if (id < snapshotBodySlots.size() && snapshotBodySlots[id].first == slotStamp && had[snapshotBodySlots[id].second] < 2) {
                        snapshot.gone.push_back(id);
                    }
                }
            }
            player.inSnapshot.swap(seen);

            lapBuild(BuildPlayers);
            // The chickens nearby it, the far ones not every time (Net::AnimalNearRange), as the players.
            // The nearest ones when there are more than a message takes (a full dungeon has a hundred beasts): before, the
            // first found were sent, in no order, so beasts right by the player could be left out and vanish now and then.
            snapshot.chickens.clear();
            // (By the squares of their distances, from the cells' bodies side by side as the players'.)
            thread_local std::vector<std::pair<float, uint32_t>> reusedClosest;
            std::vector<std::pair<float, uint32_t>>& closest = reusedClosest;
            closest.clear();
            const auto [ax, az] = cellOf(self.position, Net::ChickenRange);
            constexpr float AnimalRange2 = Net::ChickenRange * Net::ChickenRange;
            // (Within about how far the snapshot before took them to, as the players: all again if that left too few.)
            size_t animalsInRange = 0;
            auto searchAnimals = [&](float cutoff) {
                animalsInRange = 0;
                closest.clear();
                for (int dz = -1; dz <= 1; dz++) {
                    for (int dx = -1; dx <= 1; dx++) {
                        auto span = snapshotAnimalSpans.find(cellKey(ax + dx, az + dz));
                        if (span == snapshotAnimalSpans.end()) {
                            continue;
                        }
                        const float hx = static_cast<float>(here.x - static_cast<double>(ax + dx) * Net::ChickenRange);
                        const float hy = static_cast<float>(here.y);
                        const float hz = static_cast<float>(here.z - static_cast<double>(az + dz) * Net::ChickenRange);
                        for (uint32_t i = span->second.first; i < span->second.second; i++) {
                            const float ox = snapshotAnimalX[i] - hx;
                            const float oy = snapshotAnimalY[i] - hy;
                            const float oz = snapshotAnimalZ[i] - hz;
                            const float distance2 = ox * ox + oy * oy + oz * oz;
                            if (distance2 <= AnimalRange2) {
                                animalsInRange++;
                                if (distance2 <= cutoff) {
                                    closest.push_back({distance2, snapshotAnimalIndex[i]});
                                }
                            }
                        }
                    }
                }
            };
            searchAnimals(player.animalCutoff);
            if (closest.size() < Net::MaxChickensPerMessage && animalsInRange > closest.size()) {
                searchAnimals(std::numeric_limits<float>::infinity());
            }
            if (closest.size() > Net::MaxChickensPerMessage) {
                std::nth_element(closest.begin(), closest.begin() + Net::MaxChickensPerMessage, closest.end());
                closest.resize(Net::MaxChickensPerMessage);
            }
            if (animalsInRange > Net::MaxChickensPerMessage) {
                float farthest = 0.0f;
                for (const auto& entry : closest) {
                    farthest = std::max(farthest, entry.first);
                }
                player.animalCutoff = farthest * 1.3f;
            } else {
                player.animalCutoff = std::numeric_limits<float>::infinity();
            }
            // (As the players: in order only at the tiers' edges.)
            {
                const size_t mid = std::min(closest.size(), Net::AnimalMidCount);
                if (closest.size() > mid) {
                    std::nth_element(closest.begin(), closest.begin() + static_cast<std::ptrdiff_t>(mid), closest.end());
                }
                if (mid > Net::AnimalNearCount) {
                    std::nth_element(closest.begin(), closest.begin() + static_cast<std::ptrdiff_t>(Net::AnimalNearCount), closest.begin() + static_cast<std::ptrdiff_t>(mid));
                }
            }
            seen.clear();
            for (size_t rank = 0; rank < closest.size(); rank++) {
                const float distance2 = closest[rank].first;
                const Net::ChickenEntry& animal = animals[closest[rank].second];
                seen.push_back(animal.id);
                uint32_t every = Net::isBoss(animal.species) ? 1
                                 : distance2 >= Net::AnimalMidRange * Net::AnimalMidRange || rank >= Net::AnimalMidCount ? 4
                                 : distance2 >= Net::AnimalNearRange * Net::AnimalNearRange || rank >= Net::AnimalNearCount ? 2 : 1;
                if (!Net::isBoss(animal.species) && animalStill[closest[rank].second] >= Net::SnapshotIdleTicks) {
                    every = std::max(every, Net::SnapshotIdleEvery);
                }
                if ((snapshotsSent + animal.id) % every != 0 && std::binary_search(player.animalsInSnapshot.begin(), player.animalsInSnapshot.end(), animal.id)) {
                    continue;
                }
                addAnimal(animalWires[closest[rank].second]);
                // A tagged one it was not told the name of yet: told right after (PetName).
                if (animal.pet && player.petNamesSent.insert(animal.id).second) {
                    petNames[k].push_back(animal.id);
                }
            }
            std::sort(seen.begin(), seen.end());
            snapshot.chickensGone.clear();
            std::set_difference(player.animalsInSnapshot.begin(), player.animalsInSnapshot.end(), seen.begin(), seen.end(), std::back_inserter(snapshot.chickensGone));
            player.animalsInSnapshot.swap(seen);
            lapBuild(BuildAnimals);
            contents[k] = {static_cast<uint32_t>(snapshot.players.size()), static_cast<uint32_t>(snapshot.animals.size())};
            // Nothing to tell (its own player as the client has it, nobody and nothing near it changed): only every
            // SnapshotIdleEvery-th goes, which keeps the client's clock and what it has of the idle ones fresh. An idle
            // player in a quiet place costs a packet in four.
            const bool quiet = snapshot.players.empty() && snapshot.animals.empty() && snapshot.gone.empty() && snapshot.chickensGone.empty() && snapshot.ownAsBase
                               && sameLook(base.ownState, self.state) && self.state.verticalSpeed == 0.0f && self.state.pushX == 0.0f && self.state.pushZ == 0.0f;
            if (quiet && (tick + player.id) % Net::SnapshotIdleEvery != 0) {
                packets[k].clear();
                lapBuild(BuildEncode);
                return;
            }
            packets[k] = Net::encode(snapshot);
            // What this one told, for when the client says it has it.
            Player::SentSnapshot& sent = player.sentSnapshots[tick % Net::SnapshotBaseTicks];
            sent.tick = tick;
            sent.own = self.state.transform.position;
            sent.ownState = self.state;
            sent.players.resize(snapshot.players.size());
            for (size_t i = 0; i < snapshot.players.size(); i++) {
                sent.players[i] = Net::baseOf(snapshot.players[i]);
            }
            sent.animals.assign(snapshot.animals.begin(), snapshot.animals.end());
            // (By id, each once, as the has-table takes them.)
            auto byId = [](const Net::AnimalWire& a, const Net::AnimalWire& b) { return a.id < b.id; };
            std::sort(sent.animals.begin(), sent.animals.end(), byId);
            sent.animals.erase(std::unique(sent.animals.begin(), sent.animals.end(), [](const Net::AnimalWire& a, const Net::AnimalWire& b) { return a.id == b.id; }),
                               sent.animals.end());
            lapBuild(BuildEncode);
        };
        if (receivers.size() >= 32 && movers->threads() > 0) {
            // (One at a time: a snapshot is some 250 us in a crowd.)
            movers->run(receivers.size(), build, 1);
        } else {
            for (size_t k = 0; k < receivers.size(); k++) {
                build(k);
            }
        }
        lapSnapshot(SnapBuild, snapLap);
        for (const auto& times : buildTimes) {
            for (int part = 0; part < BuildPartCount; part++) {
                buildSplit[static_cast<size_t>(part)] += times[static_cast<size_t>(part)];
            }
        }
        for (size_t k = 0; k < receivers.size(); k++) {
            for (uint32_t index : strangers[k]) {
                introduce(*bodies[receivers[k]].player, *bodies[index].player);
            }
            for (uint32_t id : petNames[k]) {
                const Tomulo::Chickens::Chicken* animal = flock.find(id);
                if (animal == nullptr || !Tomulo::Chickens::tagged(*animal)) {
                    // (Another server's: its name is not known here.)
                    continue;
                }
                Net::PetTagMessage name;
                name.animal = id;
                name.name = animal->tag.name;
                name.owner = animal->tag.owner;
                send(bodies[receivers[k]].player->peer, Net::encode(name, Net::MessageType::PetName), Net::ReliableChannel, true);
            }
        }
        for (size_t k = 0; k < receivers.size(); k++) {
            if (packets[k].empty()) {
                snapshotsQuiet++;
                continue;
            }
            snapshotPackets++;
            snapshotBytes += packets[k].size();
            snapshotPlayers += contents[k].first;
            snapshotAnimals += contents[k].second;
            Outgoing out;
            out.peers.push_back(target(bodies[receivers[k]].player->peer));
            out.bytes = std::move(packets[k]);
            out.channel = Net::UnreliableChannel;
            out.reliable = false;
            outbox.push_back(std::move(out));
        }
        snapshotsSent++;
        lapSnapshot(SnapAfter, snapLap);
    }
    Net::EntityState Server::stateOf(const Player& player, const Tomulo::GameObject& object) const {
        if (player.remote()) {
            // As its server told (the body here is where that put it).
            Net::EntityState state = player.remoteState;
            state.id = player.id;
            state.transform = object.transform;
            state.inputAck = 0;
            state.verticalSpeed = 0.0f;
            state.pushX = 0.0f;
            state.pushZ = 0.0f;
            return state;
        }
        Net::EntityState state;
        state.id = player.id;
        state.inputAck = player.lastAppliedSequence;
        state.transform = object.transform;
        state.verticalSpeed = player.verticalSpeed;
        state.pushX = player.push.x;
        state.pushZ = player.push.z;
        if (player.crouched) state.flags |= Net::EntityState::Crouched;
        if (player.quickMove == Tomulo::PlayerInput::Roll || player.quickMove == Tomulo::PlayerInput::Slide) state.flags |= Net::EntityState::Rolling;
        if (player.quickMove == Tomulo::PlayerInput::Leap || player.quickMove == Tomulo::PlayerInput::Slide) state.flags |= Net::EntityState::Leaping;
        if (player.seatPose == Building::SeatPose::Sit) state.flags |= Net::EntityState::Seated;
        if (player.seatPose == Building::SeatPose::Lie) state.flags |= Net::EntityState::Lying;
        if (player.passengerOf != 0) {
            state.flags |= Net::EntityState::Seated | Net::EntityState::Passenger;
        }
        state.armour = Combat::packWorn(Combat::wornArmour(player.inventory));
        state.shield = Combat::packShield(player.inventory.shield, player.blocking);
        state.jewellery = Jewellery::pack(player.inventory);
        if (player.riding) {
            state.mount = Tomulo::World::packMount(mountKind(player), Tomulo::Chickens::coatOf(player.mount.id));
            state.mountHead = player.mount.tag.head;
            state.mountTail = player.mount.tag.tail;
            state.mountWings = player.mount.tag.wings;
            state.mountShiny = player.mount.tag.shiny;
        }
        if (player.boatWood >= 0) {
            state.flags |= Net::EntityState::Seated | Net::EntityState::Boat;
            state.boatWood = Tomulo::World::packBoat(static_cast<Tomulo::World::BoatKind>(player.boatKind), player.boatWood, player.boatCrew);
            state.helm = Tomulo::World::packHelm(player.helmPlace, player.helmUnderWay);
            const float whole = Tomulo::World::boatSpec(static_cast<Tomulo::World::BoatKind>(player.boatKind)).hull;
            state.hull = static_cast<uint8_t>(std::clamp(std::lround(255.0f * (1.0f - player.boatDamage / std::max(1.0f, whole))), 0L, 255L));
            // (Where the boat is: a helmsman at a cannon is drawn there by the clients, from the helm byte.)
            state.transform.position = boatOrigin(player, object);
        }
        state.held = player.held;
        return state;
    }
    void Server::send(ENetPeer* peer, const std::vector<uint8_t>& bytes, uint8_t channel, bool reliable) {
        // Into the outbox: the network thread gives it to ENet at the end of the tick (handOutbox).
        Outgoing out;
        out.peers.push_back(target(peer));
        out.bytes = bytes;
        out.channel = channel;
        out.reliable = reliable;
        outbox.push_back(std::move(out));
    }
    void Server::sendToPeers(const std::vector<ENetPeer*>& peers, const std::vector<uint8_t>& bytes, uint8_t channel, bool reliable) {
        if (peers.empty()) {
            return;
        }
        Outgoing out;
        out.peers.reserve(peers.size());
        for (ENetPeer* peer : peers) {
            out.peers.push_back(target(peer));
        }
        out.bytes = bytes;
        out.channel = channel;
        out.reliable = reliable;
        outbox.push_back(std::move(out));
    }
    void Server::sendBatch(ENetPeer* peer, const std::vector<std::vector<uint8_t>>& messages, uint8_t channel, bool reliable) {
        for (const std::vector<uint8_t>& bytes : messages) {
            send(peer, bytes, channel, reliable);
        }
    }
    void Server::sendNear(const glm::dvec3& at, const std::vector<uint8_t>& bytes) {
        showNear(at, Net::ShowRange, bytes);
    }
    void Server::sendWithin(const glm::dvec3& at, float range, const std::vector<uint8_t>& bytes) {
        std::vector<ENetPeer*> peers;
        for (const auto& entry : players) {
            const Tomulo::GameObject* object = entry.second.peer != nullptr ? scene.findById(entry.first) : nullptr;
            if (object != nullptr && glm::distance(object->transform.position, at) <= range) {
                peers.push_back(entry.second.peer);
            }
        }
        sendToPeers(peers, bytes, Net::ReliableChannel, true);
    }
    void Server::showNear(const glm::dvec3& at, float range, const std::vector<uint8_t>& bytes) {
        sendWithin(at, range, bytes);
        if (clustered()) {
            Cluster::NearMessage around;
            around.at = at;
            around.range = range;
            around.message = bytes;
            clusterBroadcast(Cluster::encode(around));
        }
    }
    void Server::broadcast(const std::vector<uint8_t>& bytes, uint8_t channel, bool reliable) {
        // Only to peers that finished the Hello handshake.
        std::vector<ENetPeer*> peers;
        peers.reserve(players.size());
        for (const auto& entry : players) {
            if (entry.second.peer != nullptr) {
                peers.push_back(entry.second.peer);
            }
        }
        sendToPeers(peers, bytes, channel, reliable);
    }
    void Server::shutdownClients() {
        size_t pending = 0;
        for (auto& net : netHosts) {
            for (size_t i = 0; i < net->host->peerCount; i++) {
                ENetPeer* peer = &net->host->peers[i];
                if (peer->state == ENET_PEER_STATE_CONNECTED) {
                    enet_peer_disconnect(peer, Net::ReasonServerShutdown);
                    pending++;
                }
            }
        }
        if (pending == 0) {
            return;
        }
        std::cout << "[server] disconnecting " << pending << " client(s)" << std::endl;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);
        ENetEvent event;
        while (pending > 0 && std::chrono::steady_clock::now() < deadline) {
            bool failed = false;
            for (auto& net : netHosts) {
                while (enet_host_service(net->host, &event, netHosts.size() == 1 ? 50 : 10) > 0) {
                    if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                        enet_packet_destroy(event.packet);
                    } else if (event.type == ENET_EVENT_TYPE_DISCONNECT && pending > 0) {
                        pending--;
                    }
                }
                failed = failed || enet_host_service(net->host, &event, 0) < 0;
            }
            if (failed) {
                break;
            }
        }
    }

    // ---- Land parcels ----------------------------------------------------------------------------------------------------

    void Server::setupParcels() {
        terrain.setColumnParcel([this](int column, int row) { return parcelMap.columnParcel(column, row); });
        if (!worldClock()) {
            parcelsOff = "parcels are kept on the cluster's first server";
            marketOff = "stall goods are bought on the cluster's first server";
            std::cout << "[server] parcels: off (" << parcelsOff << "; the parcels come from it)" << std::endl;
            return;
        }
        if (config.worldPath == "none") {
            parcelsOff = "this server keeps no world file";
            marketOff = parcelsOff;
            std::cout << "[server] parcels: off (" << parcelsOff << ")" << std::endl;
            return;
        }
        std::string configPath = config.parcelConfigPath;
        if (configPath.empty()) {
            const size_t slash = config.worldPath.find_last_of("/\\");
            configPath = (slash == std::string::npos ? std::string() : config.worldPath.substr(0, slash + 1)) + "parcels.cfg";
        }
        std::string error;
        {
            std::ifstream probe(configPath);
            if (!probe) {
                if (ParcelConfig::writeTemplate(configPath, error)) {
                    std::cout << "[server] parcels: wrote " << configPath << " with the defaults" << std::endl;
                } else {
                    std::cout << "[server] parcels: " << error << " (using the defaults)" << std::endl;
                }
            }
        }
        {
            std::ifstream probe(configPath);
            if (probe) {
                probe.close();
                if (!parcelConfig.load(configPath, error)) {
                    throw std::runtime_error("Parcel settings: " + error);
                }
            }
        }
        if (!parcelConfig.retired.empty()) {
            std::string keys;
            for (const std::string& key : parcelConfig.retired) keys += (keys.empty() ? "" : ", ") + key;
            std::cout << "[server] parcels: " << configPath << ": ignoring " << keys << " (parcels and coins are not sold any more; these lines can go)" << std::endl;
        }
        ledger.reset(new ParcelLedger(parcelConfig, config.worldPath + ".parcels"));
        if (!ledger->load(error)) {
            throw std::runtime_error("Parcels file: " + error);
        }
        // Parcels stay where they are, whatever the settings say now.
        parcelMap.set(ledger->active());
        for (const std::string& note : ledger->loadNotes()) {
            std::cout << "[server] parcels: dropped " << note << ": parcels and coins are not sold any more, so nothing is given for it; look"
                      << " it up on the chain and settle it by hand (/give parcel, or pay it back)" << std::endl;
        }
        if (!parcelConfig.marketEnabled) {
            marketOff = "stall sales are off on this server";
        } else if (parcelConfig.requireAccounts && !config.requireAccounts) {
            marketOff = "stall sales need accounts (this server runs without them)";
        }
        if (marketOff.empty() || ledger->claimCount() > 0) {
            // Payments being checked are checked to the end even when stall sales are off now.
            chainWorker.reset(new Chain::Worker(Chain::makeRestBackend(parcelConfig.api)));
        }
        std::cout << "[server] stall sales: " << (marketOff.empty() ? "on" : "off (" + marketOff + ")") << ", " << parcelConfig.confirmations << " DAA deep, chain "
                  << parcelConfig.api << " (" << configPath << ")" << std::endl;
        std::cout << "[server] parcels: " << ledger->records().size() << " owned, " << parcelMap.all().size() << " active, "
                  << ledger->claimCount() << " payment(s) being checked" << std::endl;
    }

    Server::Player* Server::findPlayerByName(const std::string& name) {
        for (auto& entry : players) {
            if (!entry.second.bot && !entry.second.remote() && entry.second.name == name) {
                return &entry.second;
            }
        }
        return nullptr;
    }

    Server::Player* Server::findOnline(const std::string& name) {
        auto lower = [](std::string text) {
            std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return text;
        };
        const std::string wanted = lower(name);
        for (auto& entry : players) {
            if (!entry.second.bot && entry.second.peer != nullptr && lower(entry.second.name) == wanted) {
                return &entry.second;
            }
        }
        return nullptr;
    }

    void Server::tellPlayer(const Player& player, const std::string& text) {
        if (player.peer == nullptr) {
            return;
        }
        Net::ChatMessage chat;
        chat.name = "Server";
        chat.text = text;
        send(player.peer, Net::encode(chat, Net::MessageType::Chat), Net::ReliableChannel, true);
    }

    void Server::sendAwayIdle(double nowSeconds) {
        if (config.idleMinutes <= 0.0 || nowSeconds < nextIdleCheck) {
            return;
        }
        nextIdleCheck = nowSeconds + 1.0;
        for (auto& entry : players) {
            Player& player = entry.second;
            if (player.bot || player.remote() || player.peer == nullptr || nowSeconds - player.lastActive < config.idleMinutes * 60.0) {
                continue;
            }
            std::cout << "[server] " << player.name << " was away for " << config.idleMinutes << " minutes: sent away" << std::endl;
            // (The disconnect comes through the outbox; asking again until it does would send it twice, so wait a while.)
            player.lastActive = nowSeconds;
            kick(player, Net::ReasonIdle, "You were away from the keyboard for " + std::to_string(static_cast<int>(config.idleMinutes)) + " minutes");
        }
    }
    void Server::kick(Player& player, uint32_t reason, const std::string& why) {
        if (player.peer == nullptr) {
            return;
        }
        // The line goes out before the disconnect (disconnect_later sends what is queued first).
        tellPlayer(player, why);
        disconnectLater(player.peer, reason);
    }

    void Server::teleport(Player& player, Tomulo::GameObject& body, const glm::dvec3& to) {
        leavePassenger(player, body);
        leaveBoat(player, body);
        dismount(player, body);
        body.transform.position = to;
        body.snap();
        player.seat = 0;
        player.seatPose = Building::SeatPose::None;
        player.verticalSpeed = 0.0f;
        player.push = glm::vec3(0.0f);
        // Not a fall: no damage for the drop from where the player was.
        player.fallSpeed = 0.0f;
        player.inputQueue.clear();
        rememberPosition(player, true);
    }

    // An item /give can hand out, by the name Crafting::kindName gives it ("iron pickaxe", "oak wood", "lava"; a material
    // also by Terrain::materialName, so "rock" is stone), ignoring case, spaces, underscores and dashes, or by its item
    // kind number. Sculptures are not given (each is one of a kind). Without an exact match, close holds the names that
    // contain what was typed.
    static bool giveableKind(const std::string& typed, Terrain::ItemKind& kind, std::vector<std::string>& close) {
        auto squash = [](const std::string& name) {
            std::string out;
            for (char c : name) {
                if (c != ' ' && c != '_' && c != '-') out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return out;
        };
        const std::string wanted = squash(typed);
        if (wanted.empty()) {
            return false;
        }
        auto giveable = [](Terrain::ItemKind k) { return k != 0 && Crafting::validKind(k) && !Terrain::isStatueItem(k); };
        if (std::all_of(wanted.begin(), wanted.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; })) {
            const long number = std::strtol(wanted.c_str(), nullptr, 10);
            if (number > 0 && number < Terrain::ItemKindEnd && giveable(static_cast<Terrain::ItemKind>(number))) {
                kind = static_cast<Terrain::ItemKind>(number);
                return true;
            }
            return false;
        }
        for (int k = 1; k < Terrain::ItemKindEnd; k++) {
            const Terrain::ItemKind candidate = static_cast<Terrain::ItemKind>(k);
            if (!giveable(candidate)) {
                continue;
            }
            const std::string name = Crafting::kindName(candidate);
            const std::string squashed = squash(name);
            const bool material = Terrain::isMaterialItem(candidate);
            if (squashed == wanted || (material && squash(Terrain::materialName(Terrain::itemMaterial(candidate))) == wanted)) {
                kind = candidate;
                return true;
            }
            if (squashed.find(wanted) != std::string::npos) {
                close.push_back(name);
            }
        }
        return false;
    }

    static const char* AutoRaidGranted = "Autoraid: granted";
    void Server::handleCommand(Player& player, const std::string& text) {
        std::istringstream in(text.substr(1));
        std::string command;
        in >> command;
        std::transform(command.begin(), command.end(), command.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        std::vector<std::string> args;
        for (std::string word; in >> word;) {
            args.push_back(word);
        }
        // The words after the first argument, for a reason.
        std::string rest;
        for (size_t i = 1; i < args.size(); i++) {
            rest += (rest.empty() ? "" : " ") + args[i];
        }
        // Everyone's: leading tagged animals (serverpets.cpp).
        if (command == "follow" || command == "stay" || command == "release") {
            std::string name;
            for (const std::string& word : args) {
                name += (name.empty() ? "" : " ") + word;
            }
            handlePetCommand(player, command, name);
            return;
        }
        // Everyone's: the address a lost password's code is sent to.
        if (command == "email") {
            if (!config.requireAccounts) {
                tellPlayer(player, "This server has no accounts");
                return;
            }
            if (args.empty()) {
                const std::string current = accounts.email(player.name);
                tellPlayer(player, current.empty() ? "No e-mail address is kept for your account. /email <address> adds one, so a lost password can be reset"
                                                   : "Your e-mail address is " + current + " (/email <address> changes it, /email none removes it)");
                return;
            }
            std::string error;
            const bool remove = args[0] == "none";
            if (args.size() != 1 || !accounts.setEmail(player.name, remove ? std::string() : args[0], error)) {
                tellPlayer(player, "That is not an e-mail address (name@example.com)");
                return;
            }
            std::cout << "[server] " << player.name << (remove ? " removed" : " set") << " an e-mail address" << std::endl;
            if (!error.empty()) std::cout << "[server] saving the accounts failed: " << error << std::endl;
            tellPlayer(player, remove ? "Your e-mail address is removed" : "Your e-mail address is kept: a lost password's code goes there");
            sendAccount(player.name);
            return;
        }
        // Everyone's: deleting their own account and everything kept of it; an admin's: anyone's (servermoderation.cpp).
        if (command == "deleteaccount") {
            handleDeleteAccount(player, args);
            return;
        }
        // Everyone's /report, and the admins' /mute, /unmute, /mutes, /reports and /filter (servermoderation.cpp).
        if (handleModerationCommand(player, command, args)) {
            return;
        }
        // Everyone's /friend, /block, /msg and /r (serverfriends.cpp).
        if (handleFriendCommand(player, command, args)) {
            return;
        }
        // Everyone's /continuum world: where Hiili's Continuum world is (servercontinuum.cpp).
        if (command == "continuum" && (!player.admin || (!args.empty() && args[0] == "world"))) {
            handleContinuumWorld(player, args);
            return;
        }
        if (!player.admin) {
            tellPlayer(player, "Unknown command /" + command + " (commands are for admins; /msg <player> <message> and /r <message> message anyone, /friend add|remove <player>, /block <player>, /email <address> keeps your address for a lost password, /deleteaccount deletes your account and everything kept of it, /follow [name] and /stay lead your tagged animals, /release <name> lets one go, /report <player> <reason> tells the admins, /continuum world tells where other games load this world)");
            return;
        }
        if (command == "help") {
            tellPlayer(player, "/tp <x> <z>, /tp <x> <y> <z>, /tp <player>, /where");
            tellPlayer(player, "/tp <animal or monster> [max radius] goes to the nearest one, else to its nearest hotspot: /tp polar bear, /tp wild_turkey, /tp behemoroth 9000");
            tellPlayer(player, "/tp beasts lists the animals and monsters /tp knows");
            tellPlayer(player, "/tp volcano [max radius] goes to the crater rim of the nearest volcano (ash fields)");
            tellPlayer(player, "/tp wanderer [max radius] goes to the nearest wanderer (one walks every 3 km square of land)");
            tellPlayer(player, "/tp village [max radius] goes into the nearest village; /tp solo-raid1, /tp raid1 to the entrance of the nearest solo dungeon or group raid; /tp raid2 onto the nearest owl roost (the sky raid)");
            tellPlayer(player, "/regen [radius] puts the ground around you back to generated terrain, caves too, and drains poured water");
            tellPlayer(player, "/unicorn [max radius] teleports to the nearest unicorn glade");
            tellPlayer(player, "/town [max radius] teleports to the village nearest the spawn");
            tellPlayer(player, "/kick <player> [reason], /ban <player> [reason], /unban <player>, /bans");
            tellPlayer(player, "/op <player> makes an account an admin, /admins lists them");
            tellPlayer(player, "/mute <player> [minutes] [reason] (no minutes: until /unmute), /unmute <player>, /mutes");
            tellPlayer(player, "/reports [count | player | #number] reads the players' reports, /filter the chat filter's words and mode");
            tellPlayer(player, "/passwd <player> [new password] resets a lost password (a random one if none is given)");
            tellPlayer(player, "/deleteaccount <player> deletes an account and everything kept of it, for good (a player's own: /deleteaccount)");
            tellPlayer(player, "/birth <player> <YYYY-MM-DD> corrects an account's date of birth (the KAS wallet is from age 18)");
            tellPlayer(player, "/give <item> [count] puts items in your bag: /give iron pickaxe, /give lava 20");
            tellPlayer(player, "/give <part of a name> lists the items it matches");
            tellPlayer(player, "/give parcel <radius 2-128> [player] gives a land parcel, placed like a bought one");
            tellPlayer(player, "/level <skill or all> <1 to 99> [player] sets a skill's level: /level sorcery 50, /level mining 99 Ann");
            tellPlayer(player, "/maxout [melee|archer|mage]: every skill 99, full health, starforged sword, starforged (or stormstalker, starfall) armour, a sunstone staff, the best food and fighting potions");
            tellPlayer(player, "/autoraid [record|stop] (client): plays the nearest dungeon raid by itself, for showcase videos");
            tellPlayer(player, "/tp owl [max radius] onto the nearest roost of the Majestic Owl (the sky raid), by its arena; /bosshp <percent> sets the nearest boss's health");
            tellPlayer(player, "/rain [seconds] makes it rain now (5 min by default), /rain off stops it");
            tellPlayer(player, "/storm [seconds] brings a storm now with its rain and lightning (5 min by default), /storm off stops it");
            tellPlayer(player, "/bolt [meters] lets lightning fall that far ahead of you (25 by default, 0 on you), /bolt <x> <z> at a place");
            tellPlayer(player, "/christmas [on|off|auto] turns Christmas (snow, elves, Santa) on or off on this server, or back to the calendar (December); /christmas santa goes to today's grotto of your square");
            tellPlayer(player, "/continuum world tells where other games load Hiili as one Continuum world (anyone may), /continuum publish updates it now; /continuum pond builds a world made by another game north of you with Hiili's pieces; /continuum load <name>, /continuum roll [table] [seed], /continuum clear");
            tellPlayer(player, "/breed [shiny] <body> [head] [tail] [wings] puts a grown hybrid of them (or a plain one) in front of you, tagged yours: /breed cow pig, /breed brown bear elephant, /breed shiny cow pig wolf, /breed pig pig pig chicken (a flyer, as a griffin, gives its wings: /breed horse horse horse griffin)");
            tellPlayer(player, "/fly puts you on a griffin, /fly <body> <wings> on a rideable animal with a flyer's wings: /fly horse griffin, /fly unicorn eagle");
            return;
        }
        if (command == "breed") {
            adminBreed(player, args);
            return;
        }
        if (command == "fly") {
            adminFly(player, args);
            return;
        }
        if (command == "continuum") {
            handleContinuumCommand(player, args);
            return;
        }
        if (command == "christmas") {
            // "/christmas on|off|auto": Christmas whatever the calendar says, none, or December's (Game/christmas.hpp); "/christmas
            // santa": to Santa's grotto of the square the admin is in, as it is today.
            const std::string what = args.empty() ? std::string() : args[0];
            if (what == "santa" || what == "grotto") {
                Tomulo::GameObject* body = scene.findById(player.id);
                glm::dvec2 grotto;
                const int64_t day = Christmas::day(static_cast<int64_t>(unixSeconds()));
                if (body == nullptr
                    || !flock.christmasMap().grotto(Christmas::regionOf(body->transform.position.x), Christmas::regionOf(body->transform.position.z), day, grotto)) {
                    tellPlayer(player, "This square has no grotto (no dry, gentle ground in it)");
                    return;
                }
                const double sx = grotto.x + 4.0, sz = grotto.y;
                const glm::dvec3 to(sx, landHeight(terrain, sx, sz), sz);
                teleport(player, *body, to);
                std::ostringstream out;
                out << std::fixed << std::setprecision(1) << "Teleported to Santa's grotto at x " << grotto.x << ", z " << grotto.y
                    << (christmasOn() ? "" : " (Christmas is off: /christmas on)");
                tellPlayer(player, out.str());
                return;
            }
            if (what == "on" || what == "off" || what == "auto") {
                christmasMode = what == "on" ? 1 : what == "off" ? -1 : 0;
                updateSeason();
                std::cout << "[server] admin " << player.name << " set Christmas " << what << std::endl;
            } else if (!what.empty()) {
                tellPlayer(player, "/christmas on, /christmas off, /christmas auto (December), /christmas santa");
                return;
            }
            tellPlayer(player, std::string("Christmas is ") + (christmasOn() ? "on" : "off") + (christmasMode == 0 ? " (by the calendar: December)" : " (set by an admin)"));
            return;
        }
        if (command == "rain") {
            // "/rain [seconds]" makes it rain at once (for 5 minutes, or as long as said), "/rain off" stops it at once.
            const bool off = !args.empty() && args[0] == "off";
            const float seconds = !off && !args.empty() ? std::clamp(std::strtof(args[0].c_str(), nullptr), 10.0f, 7200.0f) : 0.0f;
            raining = !off;
            weatherTimer = off ? 1800.0f : (seconds > 0.0f ? seconds : 300.0f);
            rain = off ? 0.0f : 1.0f;
            storming = false;
            storm = 0.0f;
            sendWeather(nullptr);
            tellPlayer(player, off ? "The rain stops" : "It rains for " + std::to_string(static_cast<int>(weatherTimer)) + " s");
            std::cout << "[server] admin " << player.name << (off ? " stopped the rain" : " made it rain") << std::endl;
            return;
        }
        if (command == "storm") {
            // "/storm [seconds]" brings a storm at once (for 5 minutes, or as long as said), "/storm off" stops it and its rain.
            if (!worldClock()) {
                tellPlayer(player, "The weather is the first server's: use /storm there");
                return;
            }
            const bool off = !args.empty() && args[0] == "off";
            const float seconds = !off && !args.empty() ? std::clamp(std::strtof(args[0].c_str(), nullptr), 10.0f, 7200.0f) : 0.0f;
            raining = !off;
            storming = !off;
            weatherTimer = off ? 1800.0f : (seconds > 0.0f ? seconds : 300.0f);
            rain = off ? 0.0f : 1.0f;
            storm = rain;
            sendWeather(nullptr);
            tellPlayer(player, off ? "The storm is over" : "A storm for " + std::to_string(static_cast<int>(weatherTimer)) + " s");
            std::cout << "[server] admin " << player.name << (off ? " stopped the storm" : " brought a storm") << std::endl;
            return;
        }
        if (command == "bolt") {
            // "/bolt [meters]": that far ahead of the admin (25 m, or 0 for right on them), "/bolt <x> <z>": at a place.
            const Tomulo::GameObject* boltBody = scene.findById(player.id);
            if (boltBody == nullptr) {
                return;
            }
            const glm::dvec3 feet = boltBody->transform.position;
            double x = feet.x;
            double z = feet.z;
            // (A slip of the keyboard must not read as 0: right on the admin.)
            for (const std::string& word : args) {
                char* end = nullptr;
                std::strtod(word.c_str(), &end);
                if (end == word.c_str() || *end != '\0') {
                    tellPlayer(player, "/bolt [meters ahead], /bolt <x> <z>");
                    return;
                }
            }
            if (args.size() >= 2) {
                x = std::strtod(args[0].c_str(), nullptr);
                z = std::strtod(args[1].c_str(), nullptr);
                const double edge = Tomulo::World::PlayerAreaHalfSize;
                if (!std::isfinite(x) || !std::isfinite(z) || std::fabs(x) > edge || std::fabs(z) > edge) {
                    tellPlayer(player, "That place is outside the world");
                    return;
                }
            } else {
                const float meters = args.empty() ? 25.0f : std::clamp(std::strtof(args[0].c_str(), nullptr), 0.0f, Storm::SeenReach);
                const float yaw = glm::radians(player.yaw);
                x += static_cast<double>(std::cos(yaw) * meters);
                z += static_cast<double>(std::sin(yaw) * meters);
            }
            const Net::LightningMessage bolt = boltAt(x, z, Storm::CalledSeeksTrees);
            tellPlayer(player, "Lightning at " + std::to_string(static_cast<int>(bolt.at.x)) + " " + std::to_string(static_cast<int>(bolt.at.y)) + " " + std::to_string(static_cast<int>(bolt.at.z))
                               + ", " + std::to_string(static_cast<int>(glm::distance(feet, bolt.at))) + " m from you");
            std::cout << "[server] admin " << player.name << " called lightning at " << bolt.at.x << ", " << bolt.at.y << ", " << bolt.at.z << std::endl;
            return;
        }
        if (command == "autoraid") {
            // The client's raid autopilot asks first and starts only on this answer (only admins get past the check above).
            tellPlayer(player, AutoRaidGranted);
            std::cout << "[server] admin " << player.name << " started the raid autopilot" << std::endl;
            return;
        }
        if (command == "bosshp") {
            // /bosshp PERCENT: the nearest living boss within 60 m (Krikkenkakkelkookel, the Majestic Owl) down or up to that much
            // of its health, for trying a fight's later stages and its end (the raids' rewards) without fighting it all through.
            const Tomulo::GameObject* body = scene.findById(player.id);
            const float percent = args.empty() ? -1.0f : std::strtof(args[0].c_str(), nullptr);
            if (body == nullptr || percent <= 0.0f || percent > 100.0f) {
                tellPlayer(player, "/bosshp PERCENT (more than 0, up to 100)");
                return;
            }
            uint32_t nearest = 0;
            double best = 60.0;
            for (const Tomulo::Chickens::Chicken& animal : flock.all()) {
                const double apart = glm::distance(animal.position, body->transform.position);
                if (Net::isBoss(animal.species) && !animal.dead && apart < best) {
                    best = apart;
                    nearest = animal.id;
                }
            }
            Tomulo::Chickens::Chicken* boss = nearest != 0 ? flock.find(nearest) : nullptr;
            if (boss == nullptr) {
                tellPlayer(player, "No boss within 60 m");
                return;
            }
            boss->health = Net::maxHealth(boss->species) * percent / 100.0f;
            tellPlayer(player, std::string(Tomulo::Chickens::speciesName(boss->species)) + " is at " + std::to_string(static_cast<int>(percent)) + "% of its health");
            std::cout << "[server] admin " << player.name << " set " << Tomulo::Chickens::speciesName(boss->species) << " to " << percent << "% health" << std::endl;
            return;
        }
        if (command == "maxout") {
            // Every skill 99 (Hitpoints 990), health full, and the best arms: astralite sword and armour (put on), a sunstone staff,
            // and a stack of the food that heals most.
            // "/maxout archer" puts on the stormstalker set, "/maxout mage" the starfall one, else (melee) the starforged.
            std::string style = args.empty() ? "melee" : args[0];
            std::transform(style.begin(), style.end(), style.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (style != "melee" && style != "archer" && style != "mage") {
                tellPlayer(player, "/maxout [melee|archer|mage]");
                return;
            }
            handleCommand(player, "/level all " + std::to_string(Skills::MaxLevel));
            const int set = style == "archer" ? Combat::Stormstalker : style == "mage" ? Combat::Starfall : Combat::Starforged;
            std::vector<Terrain::ItemKind> wanted = {Combat::weaponItem(Combat::Sword, Combat::Starforged), Sorcery::staffItem(Sorcery::GemKinds - 1), Combat::bowItem(Combat::BowTiers - 1)};
            for (int piece = 0; piece < Terrain::ArmourPieces; piece++) {
                wanted.push_back(Combat::armourItem(set, piece));
            }
            int bestFood = -1;
            for (int loot = 0; loot < Terrain::LootKinds; loot++) {
                if (Cooking::edible(Terrain::lootItem(loot)) && (bestFood < 0 || Cooking::healthOf(loot) > Cooking::healthOf(bestFood))) {
                    bestFood = loot;
                }
            }
            std::string missed;
            for (Terrain::ItemKind kind : wanted) {
                int metal = 0, piece = 0;
                const bool armour = Combat::armourOf(kind, metal, piece);
                if (armour && player.inventory.worn[static_cast<size_t>(piece)] == kind) continue;
                if (!armour && player.inventory.items(kind) > 0) continue;
                if (Storage::conjure(player.inventory, Terrain::CarrySlots, kind, 1) == 0) {
                    missed += (missed.empty() ? "" : ", ") + Crafting::kindName(kind);
                } else if (armour) {
                    Combat::putOn(player.inventory, kind);
                }
            }
            if (bestFood >= 0) {
                const Terrain::ItemKind food = Terrain::lootItem(bestFood);
                const uint32_t have = player.inventory.items(food);
                if (have < 28) Storage::conjure(player.inventory, Terrain::CarrySlots, food, 28 - have);
            }
            // A quiver of the best arrows.
            {
                const Terrain::ItemKind arrows = Combat::arrowItem(Combat::ArrowTiers - 1);
                const uint32_t have = player.inventory.items(arrows);
                if (have < 200) Storage::conjure(player.inventory, Terrain::CarrySlots, arrows, 200 - have);
            }
            // And the best fighting potions (ten of each): Warlord's draught (super attack, strength, defence and archery,
            // and stoneskin), super stoneskin, and for the worst moments the elixir of life and super healing.
            for (int potion : {Herblore::WarlordsDraught, Herblore::SuperStoneskinPotion, Herblore::ElixirOfLife, Herblore::SuperHealingPotion}) {
                const Terrain::ItemKind kind = Terrain::lootItem(Herblore::potionLoot(potion));
                const uint32_t have = player.inventory.items(kind);
                if (have < 10 && Storage::conjure(player.inventory, Terrain::CarrySlots, kind, 10 - have) == 0 && have == 0) {
                    missed += (missed.empty() ? "" : ", ") + Crafting::kindName(kind);
                }
            }
            if (player.health > 0.0f) {
                player.health = player.maxHealth();
                sendVitals(player, 0);
                player.sentHealth = player.healthByte();
            }
            world.setInventory(player.name, player.inventory);
            sendInventory(player);
            std::cout << "[server] admin " << player.name << " maxed out" << std::endl;
            tellPlayer(player, "Maxed out: every skill 99, astralite sword and armour on, sunstone staff, food, fighting potions" + (missed.empty() ? std::string() : " (no room for " + missed + ")"));
            return;
        }

        // Numbers only: no "nan", "inf" or trailing letters. (A place far out in the world needs a double.)
        auto number = [](const std::string& word, auto& value) {
            char* end = nullptr;
            const double parsed = std::strtod(word.c_str(), &end);
            value = static_cast<std::decay_t<decltype(value)>>(parsed);
            return !word.empty() && end == word.c_str() + word.size() && std::isfinite(parsed);
        };

        Tomulo::GameObject* body = scene.findById(player.id);
        if (command == "where") {
            if (body != nullptr) {
                const glm::dvec3 at = body->transform.position;
                std::ostringstream out;
                out << std::fixed << std::setprecision(1) << "You are at x " << at.x << ", y " << at.y << ", z " << at.z;
                tellPlayer(player, out.str());
            }
            return;
        }
        if (command == "tp") {
            const double edge = Tomulo::World::PlayerAreaHalfSize;
            const double bottom = Terrain::OriginY + 1.0;
            const float top = Terrain::OriginY + static_cast<float>(Terrain::SizeY) * Terrain::VoxelSize - 2.0f;
            double x = 0.0, y = 0.0, z = 0.0;
            glm::dvec3 to(0.0);
            if (body == nullptr) {
                return;
            }
            // A beast's name (Game/beasts.hpp, or "unicorn"), in any case, its words apart, joined by _ or run together, maybe
            // with a max radius after it: the nearest living one the flock has, else the nearest place it lives.
            auto squash = [](const std::string& word) {
                std::string out;
                for (unsigned char c : word) {
                    if (std::isalnum(c)) {
                        out += static_cast<char>(std::tolower(c));
                    }
                }
                return out;
            };
            if (args.size() == 1 && squash(args[0]) == "beasts") {
                std::string all;
                for (int i = 0; i < Tomulo::Beasts::Count; i++) {
                    all += (all.empty() ? "" : ", ") + std::string(Tomulo::Beasts::List[i].name) + " " + std::to_string(Tomulo::Beasts::List[i].level);
                }
                tellPlayer(player, "unicorn, Krikkenkakkelkookel 1000 (every dungeon), the Majestic Owl 2000 (the roost islands: /tp owl), " + all);
                return;
            }
            // /tp volcano [max radius]: onto the crater rim of the nearest volcano (they are in the ash fields).
            if (!args.empty() && squash(args[0]) == "volcano" && args.size() <= 2) {
                double maxRadius = 400000.0;
                if (args.size() == 2 && (!number(args[1], maxRadius) || maxRadius <= 0.0)) {
                    tellPlayer(player, "Usage: /tp volcano [max radius]");
                    return;
                }
                const glm::dvec3 at = body->transform.position;
                Terrain::Volcano volcano;
                if (!Terrain::nearestVolcano(at.x, at.z, terrain.getSeed(), maxRadius, volcano)) {
                    tellPlayer(player, "No volcano within " + std::to_string(static_cast<int>(maxRadius)) + " m");
                    return;
                }
                // The north rim: the crater is 11% of the foot's radius and 60 m more across; stand a little outside it.
                const double rx = std::clamp(volcano.x, -edge, edge);
                const double rz = std::clamp(volcano.z - (volcano.radius * 0.11 + 75.0), -edge, edge);
                to = glm::dvec3(rx, landHeight(terrain, rx, rz), rz);
                teleport(player, *body, to);
                std::ostringstream out;
                out << std::fixed << std::setprecision(1) << "Teleported to the rim of the volcano at x " << volcano.x << ", z " << volcano.z << " ("
                    << static_cast<int>(volcano.height) << " m high), standing at y " << to.y;
                std::cout << "[server] admin " << player.name << ": " << out.str() << std::endl;
                tellPlayer(player, out.str());
                return;
            }
            if (!args.empty() && !number(args[0], x) && !(args.size() == 1 && findOnline(args[0]) != nullptr)) {
                // (The whole world: the highest beasts live 14 km out.)
                float maxRadius = 24000.0f;
                size_t words = args.size();
                if (words > 1 && number(args[words - 1], maxRadius)) {
                    words--;
                    if (maxRadius <= 0.0f) {
                        tellPlayer(player, "Usage: /tp <animal or monster> [max radius]");
                        return;
                    }
                }
                std::string wanted;
                for (size_t i = 0; i < words; i++) {
                    wanted += squash(args[i]);
                }
                // A wandering trader (Game/npc.hpp): beside the nearest one, where its walk has it now (it comes when a player
                // is near).
                if (wanted == "trader" || wanted == "traders" || wanted == "wanderer" || wanted == "wanderers") {
                    const glm::dvec3 at = body->transform.position;
                    Tomulo::Npc::Person person;
                    glm::dvec3 spot;
                    if (!flock.nearestTrader(at, maxRadius, person, spot)) {
                        tellPlayer(player, "No wanderer within " + std::to_string(static_cast<int>(maxRadius)) + " m");
                        return;
                    }
                    const double sx = std::clamp(spot.x + 3.0, -edge, edge), sz = std::clamp(spot.z, -edge, edge);
                    to = glm::dvec3(sx, landHeight(terrain, sx, sz), sz);
                    teleport(player, *body, to);
                    std::ostringstream out;
                    out << std::fixed << std::setprecision(1) << "Teleported to the wanderer (square "
                        << person.cellX << ", " << person.cellZ << (flock.personGone(Net::Species::Trader, person) ? ", dead for now" : "") << ") at x " << to.x << ", y " << to.y
                        << ", z " << to.z;
                    std::cout << "[server] admin " << player.name << ": " << out.str() << std::endl;
                    tellPlayer(player, out.str());
                    return;
                }
                // /tp village: into the village nearest where the admin stands (its plot, Terrain::townSite; /town is the one nearest
                // the spawn), looked for ring by ring of village cells until no nearer one can be left.
                if (wanted == "village" || wanted == "town") {
                    const glm::dvec3 at = body->transform.position;
                    const double cell = Tomulo::Terrain::TownCellSize;
                    const int cellX = static_cast<int>(std::floor(at.x / cell)), cellZ = static_cast<int>(std::floor(at.z / cell));
                    const int span = static_cast<int>(std::ceil(maxRadius / cell)) + 1;
                    Tomulo::Terrain::TownSite site;
                    bool found = false;
                    double best2 = static_cast<double>(maxRadius) * maxRadius;
                    for (int ring = 0; ring <= span; ring++) {
                        // (A cell this many rings out is at least ring - 1 cells away.)
                        if (ring > 1 && (ring - 1) * cell * (ring - 1) * cell > best2) {
                            break;
                        }
                        for (int cz = cellZ - ring; cz <= cellZ + ring; cz++) {
                            for (int cx = cellX - ring; cx <= cellX + ring; cx++) {
                                Tomulo::Terrain::TownSite candidate;
                                if (std::max(std::abs(cx - cellX), std::abs(cz - cellZ)) != ring || !Tomulo::Terrain::townSite(cx, cz, terrain.getSeed(), candidate)) {
                                    continue;
                                }
                                const double distance2 = (candidate.x - at.x) * (candidate.x - at.x) + (candidate.z - at.z) * (candidate.z - at.z);
                                if (distance2 <= best2) {
                                    best2 = distance2;
                                    site = candidate;
                                    found = true;
                                }
                            }
                        }
                    }
                    if (!found) {
                        tellPlayer(player, "No village within " + std::to_string(static_cast<int>(maxRadius)) + " m");
                        return;
                    }
                    const double vx = std::clamp(site.x, -edge, edge), vz = std::clamp(site.z, -edge, edge);
                    to = glm::dvec3(vx, landHeight(terrain, vx, vz), vz);
                    teleport(player, *body, to);
                    std::ostringstream out;
                    out << std::fixed << std::setprecision(1) << "Teleported to the nearest village, " << static_cast<int>(std::sqrt(best2)) << " m off, at x " << to.x << ", y " << to.y
                        << ", z " << to.z;
                    std::cout << "[server] admin " << player.name << ": " << out.str() << std::endl;
                    tellPlayer(player, out.str());
                    return;
                }
                // /tp solo-raid1 and /tp raid1: to the entrance of the nearest solo dungeon (its mini-boss for one player) or of the
                // nearest group raid (its gatekeepers and Krikkenkakkelkookel: /tp krikken goes into its lair).
                if (wanted == "soloraid1" || wanted == "raid1") {
                    const bool solo = wanted == "soloraid1";
                    const glm::dvec3 at = body->transform.position;
                    Terrain::Lair lair;
                    if (!terrain.nearestLair(at.x, at.z, maxRadius, lair, solo ? 1 : 2)) {
                        tellPlayer(player, std::string("No ") + (solo ? "solo dungeon" : "raid dungeon") + " within " + std::to_string(static_cast<int>(maxRadius)) + " m");
                        return;
                    }
                    // (Its key is its cell, packed: Field::lairOfCell.)
                    const int32_t cellX = static_cast<int32_t>(static_cast<uint32_t>(lair.key >> 32)), cellZ = static_cast<int32_t>(static_cast<uint32_t>(lair.key));
                    double ex = lair.center.x, ez = lair.center.y;
                    if (!terrain.dungeonEntrance(cellX, cellZ, ex, ez)) {
                        ex = lair.center.x;
                        ez = lair.center.y;
                    }
                    ex = std::clamp(ex, -edge, edge);
                    ez = std::clamp(ez, -edge, edge);
                    if (!terrain.tilesReady(ex, ez, 4.0f)) {
                        terrain.prepareTiles(ex, ez, 4.0f, true);
                    }
                    to = glm::dvec3(ex, landHeight(terrain, ex, ez), ez);
                    teleport(player, *body, to);
                    std::ostringstream out;
                    out << std::fixed << std::setprecision(1) << "Teleported to the entrance of the nearest " << (solo ? "solo dungeon" : "raid dungeon (Krikkenkakkelkookel, level 1000)")
                        << ", " << static_cast<int>(glm::distance(glm::dvec2(at.x, at.z), glm::dvec2(ex, ez))) << " m off, at x " << to.x << ", y " << to.y << ", z " << to.z;
                    std::cout << "[server] admin " << player.name << ": " << out.str() << std::endl;
                    tellPlayer(player, out.str());
                    return;
                }
                // The Majestic Owl ("owl"): onto the nearest roost island (Terrain::SkyIsland::roost), on its top just outside the
                // arena (stepping in wakes it), looked for ring by ring of sky cells out to the radius.
                if (wanted == "owl" || wanted == "majesticowl" || wanted == "raid2") {
                    const glm::dvec3 at = body->transform.position;
                    const int32_t cellX = static_cast<int32_t>(std::floor(at.x / Terrain::SkyCellSize)), cellZ = static_cast<int32_t>(std::floor(at.z / Terrain::SkyCellSize));
                    const int rings = static_cast<int>(std::min(400.0, maxRadius / Terrain::SkyCellSize + 1.0));
                    bool found = false;
                    Terrain::SkyIsland roost;
                    double best = 1.0e30;
                    // (Square rings: once one is found, a nearer one may still lie in the rings out to 1.42 times as far.)
                    int last = rings;
                    for (int ring = 0; ring <= std::min(rings, last); ring++) {
                        if (found && last == rings) {
                            last = static_cast<int>(std::ceil(ring * 1.42)) + 1;
                        }
                        for (int32_t cz = cellZ - ring; cz <= cellZ + ring; cz++) {
                            for (int32_t cx = cellX - ring; cx <= cellX + ring; cx++) {
                                if (std::max(std::abs(cx - cellX), std::abs(cz - cellZ)) != ring) continue;
                                Terrain::SkyIsland island;
                                if (!Terrain::skyIslandOfCell(cx, cz, terrain.getSeed(), island) || !island.roost) continue;
                                const double apart = std::hypot(island.xMm * 0.001 - at.x, island.zMm * 0.001 - at.z);
                                if (apart <= maxRadius && apart < best) {
                                    best = apart;
                                    roost = island;
                                    found = true;
                                }
                            }
                        }
                    }
                    if (!found) {
                        tellPlayer(player, "No roost island within " + std::to_string(static_cast<int>(maxRadius)) + " m");
                        return;
                    }
                    const Terrain::Lair arena = Terrain::skyArena(roost);
                    const double out = arena.half.x * 1.15;
                    const double px = arena.center.x + out, pz = arena.center.y;
                    if (!terrain.tilesReady(px, pz, 4.0f)) {
                        terrain.prepareTiles(px, pz, 4.0f, true);
                    }
                    const float ground = terrain.groundHeight(px, pz, arena.floor + arena.height + 5.0f);
                    to = glm::dvec3(px, (ground > arena.floor - 20.0f ? ground : arena.floor + arena.height) + 0.5f, pz);
                    teleport(player, *body, to);
                    std::ostringstream out2;
                    out2 << std::fixed << std::setprecision(1) << "Teleported to the roost of the Majestic Owl (level 2000), by its arena at x " << to.x << ", y " << to.y << ", z " << to.z
                         << " (" << static_cast<int>(arena.half.x) << " m round " << arena.center.x << ", " << arena.center.y << ")";
                    tellPlayer(player, out2.str());
                    std::cout << "[server] admin " << player.name << ": " << out2.str() << std::endl;
                    return;
                }
                // Krikkenkakkelkookel (or the start of its name, "krikken"): the nearest one awake, else the lair of the nearest
                // dungeon. It is in every dungeon, in its deepest room, and comes when a player is in that room (Flock::visitLairs).
                if (wanted.size() >= 4 && std::string("krikkenkakkelkookel").compare(0, wanted.size(), wanted) == 0) {
                    const glm::dvec3 at = body->transform.position;
                    const Tomulo::Chickens::Chicken* nearest = nullptr;
                    for (const Tomulo::Chickens::Chicken& animal : flock.all()) {
                        if (animal.species == Net::Species::Krikkenkakkelkookel && !animal.dead && glm::distance(animal.position, at) <= maxRadius
                            && (nearest == nullptr || glm::distance(animal.position, at) < glm::distance(nearest->position, at))) {
                            nearest = &animal;
                        }
                    }
                    Terrain::Lair lair;
                    if (nearest != nullptr) {
                        lair = nearest->lair;
                    } else if (!terrain.nearestLair(at.x, at.z, maxRadius, lair)) {
                        tellPlayer(player, "No dungeon within " + std::to_string(static_cast<int>(maxRadius)) + " m");
                        return;
                    }
                    // In its room, halfway to a wall, clear of the pillars (it sleeps in the middle).
                    to = glm::dvec3(lair.center.x, lair.floor, lair.center.y);
                    const glm::dvec2 ways[] = {{0.6, 0.0}, {-0.6, 0.0}, {0.0, 0.6}, {0.0, -0.6}, {0.4, 0.4}, {-0.4, -0.4}};
                    for (const glm::dvec2& way : ways) {
                        const double px = lair.center.x + way.x * lair.half.x, pz = lair.center.y + way.y * lair.half.y;
                        bool free = true;
                        for (const glm::dvec4& pillar : lair.pillars) {
                            free = free && !(px > pillar.x - 1.0 && px < pillar.z + 1.0 && pz > pillar.y - 1.0 && pz < pillar.w + 1.0);
                        }
                        const float ground = terrain.groundHeight(px, pz, lair.floor + 2.0f);
                        if (free && ground > Tomulo::Terrain::NoGroundBelow && std::fabs(ground - lair.floor) < 1.0f) {
                            to = glm::dvec3(px, ground, pz);
                            break;
                        }
                    }
                    teleport(player, *body, to);
                    std::ostringstream out;
                    out << std::fixed << std::setprecision(1) << "Teleported to " << (nearest != nullptr ? "Krikkenkakkelkookel" : "the lair of Krikkenkakkelkookel in the nearest dungeon")
                        << " (level 1000) at x " << to.x << ", y " << to.y << ", z " << to.z;
                    tellPlayer(player, out.str());
                    return;
                }
                int species = -1;
                std::vector<int> close;
                if (wanted == "unicorn" || wanted == "unicorns") {
                    species = Net::Species::Unicorn;
                }
                for (int i = 0; i < Tomulo::Beasts::Count && species < 0; i++) {
                    const std::string name = squash(Tomulo::Beasts::List[i].name);
                    if (name == wanted || name + "s" == wanted) {
                        species = Tomulo::Beasts::FirstSpecies + i;
                    } else if (!wanted.empty() && name.find(wanted) != std::string::npos) {
                        close.push_back(Tomulo::Beasts::FirstSpecies + i);
                    }
                }
                if (species < 0 && close.size() == 1) {
                    species = close[0];
                }
                if (species < 0 && close.size() > 1) {
                    std::string names;
                    for (int candidate : close) {
                        names += (names.empty() ? "" : ", ") + std::string(Tomulo::Chickens::speciesName(static_cast<uint8_t>(candidate)));
                    }
                    tellPlayer(player, "Which one? " + names);
                    return;
                }
                if (species >= 0) {
                    const uint8_t kind = static_cast<uint8_t>(species);
                    const std::string name = Tomulo::Chickens::speciesName(kind);
                    // A beast lives only in its home biomes, which may be far (the desert and the arctic 400 km out): without a
                    // radius given, the search reaches across the world (beastHome finds the biome first).
                    if (words == args.size() && Tomulo::Beasts::of(kind) != nullptr) {
                        maxRadius = 1100000.0f;
                    }
                    const glm::dvec3 at = body->transform.position;
                    // The nearest living one about (the flock has them near the players only).
                    const Tomulo::Chickens::Chicken* nearest = nullptr;
                    for (const Tomulo::Chickens::Chicken& animal : flock.all()) {
                        if (animal.species == kind && !animal.dead && glm::distance(animal.position, at) <= maxRadius
                            && (nearest == nullptr || glm::distance(animal.position, at) < glm::distance(nearest->position, at))) {
                            nearest = &animal;
                        }
                    }
                    std::string what;
                    if (nearest != nullptr) {
                        // Beside it, not on it.
                        const float back = Tomulo::Chickens::bodyRadius(kind) + 2.5f;
                        const double bx = std::clamp(nearest->position.x - back, -edge, edge), bz = nearest->position.z;
                        const float ground = terrain.groundHeight(bx, bz, nearest->position.y + 4.0f);
                        to = glm::dvec3(bx, ground > Tomulo::Terrain::NoGroundBelow ? ground : nearest->position.y, bz);
                        what = "the nearest " + name;
                    } else {
                        glm::dvec2 spot(0.0);
                        glm::dvec3 home(0.0);
                        if (kind == Net::Species::Unicorn ? Tomulo::Chickens::nearestHotspot(kind, at.x, at.z, terrain.getSeed(), maxRadius, spot)
                                                          : flock.beastHome(kind, at, maxRadius, home)) {
                            if (kind == Net::Species::Unicorn) {
                                const double hx = std::clamp(spot.x, -edge, edge), hz = std::clamp(spot.y, -edge, edge);
                                home = glm::dvec3(hx, landHeight(terrain, hx, hz), hz);
                            }
                            to = glm::dvec3(std::clamp(home.x, -edge, edge), home.y, std::clamp(home.z, -edge, edge));
                            const Tomulo::Beasts::Beast* beast = Tomulo::Beasts::of(kind);
                            what = "the nearest hotspot of the " + name + (beast != nullptr && beast->land == Tomulo::Beasts::Land::Cave ? " (its caves are below)" : "")
                                   + (beast != nullptr ? " (level " + std::to_string(beast->level) + ", it comes when a player is there)" : "");
                        } else {
                            tellPlayer(player, "No " + name + " nor a hotspot of its within " + std::to_string(static_cast<int>(maxRadius)) + " m");
                            return;
                        }
                    }
                    teleport(player, *body, to);
                    std::ostringstream out;
                    out << std::fixed << std::setprecision(1) << "Teleported to " << what << " at x " << to.x << ", y " << to.y << ", z " << to.z;
                    std::cout << "[server] admin " << player.name << ": " << out.str() << std::endl;
                    tellPlayer(player, out.str());
                    return;
                }
                if (args.size() > 1) {
                    tellPlayer(player, "No animal or monster called " + (rest.empty() ? args[0] : args[0] + " " + rest) + " (/tp beasts lists them)");
                    return;
                }
            }
            if (args.size() == 1 && !number(args[0], x)) {
                Player* target = findOnline(args[0]);
                const Tomulo::GameObject* there = target != nullptr ? scene.findById(target->id) : nullptr;
                if (there == nullptr) {
                    tellPlayer(player, "No one called " + args[0] + " is playing");
                    return;
                }
                to = there->transform.position;
            } else if (args.size() == 2 && number(args[0], x) && number(args[1], z)) {
                // On the ground there, searched from the top of the world.
                x = std::clamp(x, -edge, edge);
                z = std::clamp(z, -edge, edge);
                to = glm::dvec3(x, terrain.groundHeight(x, z, top), z);
            } else if (args.size() == 3 && number(args[0], x) && number(args[1], y) && number(args[2], z)) {
                to = glm::dvec3(std::clamp(x, -edge, edge), std::clamp(y, bottom, static_cast<double>(top)), std::clamp(z, -edge, edge));
            } else {
                tellPlayer(player, "Usage: /tp <x> <z>, /tp <x> <y> <z>, /tp <player> or /tp <animal or monster> [max radius] (/tp beasts lists them)");
                return;
            }
            teleport(player, *body, to);
            std::ostringstream out;
            out << std::fixed << std::setprecision(1) << "Teleported to x " << to.x << ", y " << to.y << ", z " << to.z;
            std::cout << "[server] admin " << player.name << ": " << out.str() << std::endl;
            tellPlayer(player, out.str());
            return;
        }
        if (command == "give" && !args.empty() && (args[0] == "parcel" || args[0] == "Parcel" || args[0] == "PARCEL")) {
            // /give parcel <radius> [player]: a land parcel for nothing, to this admin or to a player (online, or an account).
            if (args.size() < 2 || args.size() > 3) {
                tellPlayer(player, "Usage: /give parcel <radius 2-128> [player], e.g. /give parcel 32 or /give parcel 16 Ann");
                return;
            }
            if (!ledger) {
                tellPlayer(player, "No parcels on this server: " + parcelsOff);
                return;
            }
            char* end = nullptr;
            const float radius = std::strtof(args[1].c_str(), &end);
            if (end == args[1].c_str() || *end != '\0' || !(radius >= Parcels::MinRadius && radius <= Parcels::MaxRadius)) {
                tellPlayer(player, "The radius must be " + std::to_string(static_cast<int>(Parcels::MinRadius)) + " to " + std::to_string(static_cast<int>(Parcels::MaxRadius))
                                       + " metres");
                return;
            }
            std::string owner = player.name;
            if (args.size() == 3) {
                if (Player* other = findPlayerByName(args[2])) {
                    owner = other->name;
                } else if (!config.requireAccounts || !accounts.find(args[2], owner)) {
                    tellPlayer(player, "No player or account called " + args[2]);
                    return;
                }
            }
            if (ledger->owned(owner).size() >= Net::MaxOwnedParcels) {
                tellPlayer(player, owner + " already has " + std::to_string(Net::MaxOwnedParcels) + " parcels, the most there can be");
                return;
            }
            const uint32_t id = ledger->give(owner, radius, static_cast<int64_t>(std::time(nullptr)));
            std::string error;
            if (!ledger->save(error)) {
                std::cout << "[server] saving the parcels failed: " << error << std::endl;
            }
            const std::string size = std::to_string(static_cast<int>(std::lround(Parcels::area(radius)))) + " m2";
            std::cout << "[server] admin " << player.name << " gave " << owner << " parcel " << id << " (radius " << radius << " m, " << size << ")" << std::endl;
            if (Player* receiver = findPlayerByName(owner)) {
                sendOwnedParcels(*receiver);
                tellPlayer(*receiver, "A parcel of " + size + " is yours (" + (receiver == &player ? std::string("given") : "given by " + player.name)
                                          + "): place it from your parcels");
            }
            if (owner != player.name) {
                tellPlayer(player, "Gave " + owner + " a parcel of " + size);
            }
            return;
        }
        if (command == "give") {
            // /give <item name, any words> [count]: the last word is the count when it is a number and there is a name before it.
            uint32_t count = 1;
            std::vector<std::string> words = args;
            if (words.size() >= 2) {
                const std::string& last = words.back();
                char* end = nullptr;
                const unsigned long value = std::strtoul(last.c_str(), &end, 10);
                if (!last.empty() && end == last.c_str() + last.size()) {
                    if (value < 1 || value > Terrain::CarryCapacity) {
                        tellPlayer(player, "The count must be 1 to " + std::to_string(Terrain::CarryCapacity));
                        return;
                    }
                    count = static_cast<uint32_t>(value);
                    words.pop_back();
                }
            }
            std::string name;
            for (const std::string& word : words) {
                name += (name.empty() ? "" : " ") + word;
            }
            if (name.empty()) {
                tellPlayer(player, "Usage: /give <item> [count], e.g. /give iron pickaxe or /give lava 20");
                return;
            }
            Terrain::ItemKind kind = 0;
            std::vector<std::string> close;
            if (!giveableKind(name, kind, close)) {
                if (close.empty()) {
                    tellPlayer(player, "No item called \"" + name + "\"");
                } else {
                    std::string list;
                    for (size_t i = 0; i < close.size() && i < 6; i++) {
                        list += (i == 0 ? "" : ", ") + close[i];
                    }
                    tellPlayer(player, "Did you mean: " + list + (close.size() > 6 ? ", ... (" + std::to_string(close.size()) + " in all)" : std::string()));
                }
                return;
            }
            uint32_t given = 0;
            if (kind == Terrain::TableItem) {
                // There is only ever the one crafting table.
                if (player.inventory.table > 0) {
                    tellPlayer(player, "You already have a crafting table");
                    return;
                }
                if (player.inventory.freeSlots() > 0) {
                    player.inventory.table = 1;
                    given = 1;
                }
            } else {
                given = Storage::conjure(player.inventory, Terrain::CarrySlots, kind, count);
            }
            const std::string what = Crafting::kindName(kind);
            if (given == 0) {
                tellPlayer(player, "No room in your bag for " + what);
                return;
            }
            world.setInventory(player.name, player.inventory);
            sendInventory(player);
            std::cout << "[server] admin " << player.name << " gave themselves " << given << " " << what << std::endl;
            tellPlayer(player, "Gave you " + std::to_string(given) + " " + what + (given < count ? " (the bag is full)" : ""));
            return;
        }
        if (command == "level") {
            // /level <skill or all> <level> [player]: the skill (every one for "all") set to the start of that level, its xp
            // Skills::xpForLevel, up or down; for oneself, or for a player who is playing. Hitpoints never below its starting 10.
            if (args.size() < 2 || args.size() > 3) {
                tellPlayer(player, "Usage: /level <skill or all> <1 to 99> [player], e.g. /level sorcery 50");
                return;
            }
            char* end = nullptr;
            const long level = std::strtol(args[1].c_str(), &end, 10);
            if (args[1].empty() || end != args[1].c_str() + args[1].size() || level < 1 || level > Skills::MaxLevel) {
                tellPlayer(player, "The level must be 1 to " + std::to_string(Skills::MaxLevel));
                return;
            }
            Player* target = args.size() == 3 ? findOnline(args[2]) : &player;
            if (target == nullptr) {
                tellPlayer(player, "No one called " + args[2] + " is playing");
                return;
            }
            std::string which = args[0];
            std::transform(which.begin(), which.end(), which.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            std::vector<Skills::Skill> chosen;
            if (which == "all") {
                for (size_t i = 0; i < Skills::Count; i++) {
                    chosen.push_back(static_cast<Skills::Skill>(i));
                }
            } else if (Skills::Skill skill = Skills::Attack; Skills::find(args[0], skill)) {
                chosen.push_back(skill);
            } else {
                std::string names;
                for (size_t i = 0; i < Skills::Count; i++) {
                    names += (i == 0 ? "" : ", ") + std::string(Skills::name(static_cast<Skills::Skill>(i)));
                }
                tellPlayer(player, "No skill called " + args[0] + ". The skills: " + names + " (or all)");
                return;
            }
            const Skills::Experience was = target->experience;
            for (Skills::Skill skill : chosen) {
                const int set = skill == Skills::Hitpoints ? std::max(static_cast<int>(level), Skills::StartingHitpoints) : static_cast<int>(level);
                target->experience.xp[static_cast<size_t>(skill)] = Skills::xpForLevel(set);
                target->xpCarry[static_cast<size_t>(skill)] = 0.0;
                if (target->peer != nullptr) {
                    Net::ExperienceMessage message;
                    message.skill = static_cast<uint8_t>(skill);
                    message.xp = static_cast<uint32_t>(target->experience.xp[static_cast<size_t>(skill)]);
                    send(target->peer, Net::encode(message), Net::ReliableChannel, true);
                }
                if (skill == Skills::Hitpoints && target->health > 0.0f) {
                    // The health no more than the new whole (a level down takes off what is over it).
                    target->health = std::min(target->health, target->maxHealth());
                    sendVitals(*target, 0);
                    target->sentHealth = target->healthByte();
                }
            }
            world.setExperience(target->name, target->experience);
            noteProtectionLevels(*target, was);
            refreshCombatLevel(*target);
            const std::string what = chosen.size() > 1 ? std::string("every skill") : std::string(Skills::name(chosen[0]));
            std::cout << "[server] admin " << player.name << " set " << target->name << "'s " << what << " to level " << level << std::endl;
            tellPlayer(player, (target == &player ? std::string("Your ") : target->name + "'s ") + what + " is level " + std::to_string(level) + " now"
                                   + (chosen.size() > 1 && level < Skills::StartingHitpoints ? " (Hitpoints " + std::to_string(Skills::StartingHitpoints) + ")" : std::string()));
            if (target != &player) {
                tellPlayer(*target, "An admin set your " + what + " to level " + std::to_string(level));
            }
            return;
        }
        if (command == "regen") {
            // /regen [radius in meters]: the ground around you goes back to what the generator makes (also over edits), and
            // the poured water there is taken away.
            float radius = 16.0f;
            if (body == nullptr || (!args.empty() && (!number(args[0], radius) || radius < 1.0f || radius > 64.0f))) {
                tellPlayer(player, "Usage: /regen [radius 1 to 64 m]");
                return;
            }
            Terrain::Edit edit;
            const size_t changed = terrain.regenerate(body->transform.position, radius, edit);
            const size_t drained = edit.water.size();
            if (changed > 0 || drained > 0) {
                terrainDirty = true;
                broadcastTerrainEdit(edit, 0, player.id);
                fellTrees(edit);
            }
            std::cout << "[server] admin " << player.name << ": regenerated " << changed << " voxels and drained " << drained << " columns of water within " << radius
                      << " m" << std::endl;
            tellPlayer(player, "Regenerated " + std::to_string(changed) + " voxels and drained " + std::to_string(drained) + " columns of water within "
                                   + std::to_string(static_cast<int>(radius)) + " m");
            // The pad under a house is an edit. Regenerating it drops the house back into the air, so the
            // next town pass seats that ground again.
            const glm::dvec3 at = body->transform.position;
            const float reach = radius + std::max(Tomulo::Terrain::TownHalfX, Tomulo::Terrain::TownHalfZ) + 4.0f;
            const int cellX0 = static_cast<int>(std::floor((at.x - reach) / Tomulo::Terrain::TownCellSize));
            const int cellX1 = static_cast<int>(std::floor((at.x + reach) / Tomulo::Terrain::TownCellSize));
            const int cellZ0 = static_cast<int>(std::floor((at.z - reach) / Tomulo::Terrain::TownCellSize));
            const int cellZ1 = static_cast<int>(std::floor((at.z + reach) / Tomulo::Terrain::TownCellSize));
            for (int cz = cellZ0; cz <= cellZ1; cz++) {
                for (int cx = cellX0; cx <= cellX1; cx++) {
                    Tomulo::Terrain::TownSite site;
                    if (!Tomulo::Terrain::townSite(cx, cz, terrain.getSeed(), site)) {
                        continue;
                    }
                    if (glm::distance(glm::dvec2(site.x, site.z), glm::dvec2(at.x, at.z)) > reach) {
                        continue;
                    }
                    const uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(cx)) << 32) | static_cast<uint32_t>(cz);
                    townsMade.erase(key);
                }
            }
            return;
        }
        if (command == "unicorn") {
            if (body == nullptr) {
                return;
            }
            float maxRadius = 4000.0f;
            if (!args.empty() && (!number(args[0], maxRadius) || maxRadius <= 0.0f)) {
                tellPlayer(player, "Usage: /unicorn [max radius]");
                return;
            }
            const glm::dvec3 at = body->transform.position;
            glm::dvec2 found(0.0);
            if (!Tomulo::Chickens::nearestHotspot(Net::Species::Unicorn, at.x, at.z, terrain.getSeed(), maxRadius, found)) {
                tellPlayer(player, "No unicorn glade within " + std::to_string(static_cast<int>(maxRadius)) + " m");
                return;
            }
            const double edge = Tomulo::World::PlayerAreaHalfSize;
            const double x = std::clamp(found.x, -edge, edge);
            const double z = std::clamp(found.y, -edge, edge);
            const glm::dvec3 to(x, landHeight(terrain, x, z), z);
            teleport(player, *body, to);
            std::ostringstream out;
            out << std::fixed << std::setprecision(1) << "Teleported to the nearest unicorn glade at x " << to.x << ", y " << to.y << ", z " << to.z;
            std::cout << "[server] admin " << player.name << ": " << out.str() << std::endl;
            tellPlayer(player, out.str());
            return;
        }
        if (command == "town") {
            // The first village: the plot closest to the spawn pads. Where the admin stands does not pick a different one.
            if (body == nullptr) {
                return;
            }
            float maxRadius = 8000.0f;
            if (!args.empty() && (!number(args[0], maxRadius) || maxRadius <= 0.0f)) {
                tellPlayer(player, "Usage: /town [max radius]");
                return;
            }
            const float cell = Tomulo::Terrain::TownCellSize;
            const int span = static_cast<int>(std::ceil(maxRadius / cell)) + 1;
            Tomulo::Terrain::TownSite site;
            bool found = false;
            double best2 = static_cast<double>(maxRadius) * maxRadius;
            const uint32_t seed = terrain.getSeed();
            for (int ring = 0; ring <= span; ring++) {
                // A cell this many steps from the origin cell is at least (ring - 1) cells away.
                if (ring > 1) {
                    const float gap = static_cast<float>(ring - 1) * cell;
                    if (gap * gap > best2) {
                        break;
                    }
                }
                for (int dz = -ring; dz <= ring; dz++) {
                    for (int dx = -ring; dx <= ring; dx++) {
                        const int ax = dx < 0 ? -dx : dx;
                        const int az = dz < 0 ? -dz : dz;
                        if (ring > 0 && ax != ring && az != ring) {
                            continue;
                        }
                        Tomulo::Terrain::TownSite candidate;
                        if (!Tomulo::Terrain::townSite(dx, dz, seed, candidate)) {
                            continue;
                        }
                        const double distance2 = candidate.x * candidate.x + candidate.z * candidate.z;
                        if (distance2 <= best2) {
                            best2 = distance2;
                            site = candidate;
                            found = true;
                        }
                    }
                }
            }
            if (!found) {
                tellPlayer(player, "No village within " + std::to_string(static_cast<int>(maxRadius)) + " m of the spawn");
                return;
            }
            const double edge = Tomulo::World::PlayerAreaHalfSize;
            const double x = std::clamp(site.x, -edge, edge);
            const double z = std::clamp(site.z, -edge, edge);
            const glm::dvec3 to(x, landHeight(terrain, x, z), z);
            teleport(player, *body, to);
            std::ostringstream out;
            out << std::fixed << std::setprecision(1) << "Teleported to the first village at x " << to.x << ", y " << to.y << ", z " << to.z;
            std::cout << "[server] admin " << player.name << ": " << out.str() << std::endl;
            tellPlayer(player, out.str());
            return;
        }
        if (command == "kick") {
            Player* target = args.empty() ? nullptr : findOnline(args[0]);
            if (args.empty()) {
                tellPlayer(player, "Usage: /kick <player> [reason]");
            } else if (target == nullptr) {
                tellPlayer(player, "No one called " + args[0] + " is playing");
            } else if (target == &player) {
                tellPlayer(player, "You cannot kick yourself");
            } else if (target->admin) {
                tellPlayer(player, target->name + " is an admin: admins cannot be kicked");
            } else {
                std::cout << "[server] admin " << player.name << " kicked " << target->name << (rest.empty() ? "" : ": " + rest) << std::endl;
                tellPlayer(player, "Kicked " + target->name);
                kick(*target, Net::ReasonKicked, "Kicked by " + player.name + (rest.empty() ? "" : ": " + rest));
            }
            return;
        }
        if (command == "birth") {
            // /birth <player> <YYYY-MM-DD>: sets (or corrects) an account's date of birth; players can only give theirs once.
            std::string digits = args.size() == 2 ? args[1] : std::string();
            digits.erase(std::remove(digits.begin(), digits.end(), '-'), digits.end());
            std::string name;
            if (args.size() != 2 || digits.size() != 8 || digits.find_first_not_of("0123456789") != std::string::npos) {
                tellPlayer(player, "Usage: /birth <player> <YYYY-MM-DD>");
                return;
            }
            if (!accounts.find(args[0], name)) {
                tellPlayer(player, "There is no account called " + args[0]);
                return;
            }
            std::string error;
            if (!accounts.setBirth(name, static_cast<uint32_t>(std::stoul(digits)), true, error)) {
                tellPlayer(player, "That is not a date of birth (YYYY-MM-DD, not in the future, at most 120 years ago)");
                return;
            }
            std::cout << "[server] admin " << player.name << " set " << name << "'s date of birth" << std::endl;
            if (!error.empty()) std::cout << "[server] saving the accounts failed: " << error << std::endl;
            tellPlayer(player, name + "'s date of birth is set");
            sendAccount(name);
            if (Player* target = findOnline(name)) {
                sendParcelOffer(*target);
            }
            return;
        }
        if (command == "passwd") {
            // /passwd <player> [new password]: for a player who lost his password. Without one, a random password is made
            // and told to the admin only (who passes it on to the player).
            if (args.empty() || args.size() > 2) {
                tellPlayer(player, "Usage: /passwd <player> [new password] (without one a random password is made)");
                return;
            }
            std::string name;
            if (!accounts.find(args[0], name)) {
                tellPlayer(player, "There is no account called " + args[0]);
                return;
            }
            const std::string password = args.size() == 2 ? args[1] : Accounts::randomPassword();
            std::string error;
            if (!accounts.setPassword(name, password, error)) {
                tellPlayer(player, "That password is not allowed (4-64 characters, no spaces)");
                return;
            }
            std::cout << "[server] admin " << player.name << " reset " << name << "'s password" << std::endl;
            if (!error.empty()) std::cout << "[server] saving the accounts failed: " << error << std::endl;
            tellPlayer(player, name + "'s password is now: " + password);
            sendAccount(name);
            return;
        }
        if (command == "ban" || command == "unban" || command == "op") {
            if (args.empty() || (command != "ban" && args.size() != 1)) {
                tellPlayer(player, "Usage: /" + command + " <player>" + (command == "ban" ? " [reason]" : ""));
                return;
            }
            // The account's own spelling.
            std::string name;
            if (!accounts.find(args[0], name)) {
                tellPlayer(player, "There is no account called " + args[0]);
                return;
            }
            Player* target = findOnline(name);
            std::string error;
            if (command == "ban") {
                if (target == &player) {
                    tellPlayer(player, "You cannot ban yourself");
                    return;
                }
                if (accounts.isAdmin(name)) {
                    tellPlayer(player, name + " is an admin: take the admin flag off in the accounts file first");
                    return;
                }
                if (!accounts.setBanned(name, true, error)) {
                    tellPlayer(player, name + " is already banned");
                    return;
                }
                std::cout << "[server] admin " << player.name << " banned " << name << (rest.empty() ? "" : ": " + rest) << std::endl;
                tellPlayer(player, "Banned " + name);
                if (target != nullptr) {
                    kick(*target, Net::ReasonBanned, "Banned by " + player.name + (rest.empty() ? "" : ": " + rest));
                }
            } else if (command == "unban") {
                if (!accounts.setBanned(name, false, error)) {
                    tellPlayer(player, name + " is not banned");
                    return;
                }
                std::cout << "[server] admin " << player.name << " unbanned " << name << std::endl;
                tellPlayer(player, "Unbanned " + name);
            } else {
                if (accounts.isBanned(name)) {
                    tellPlayer(player, name + " is banned: /unban first");
                    return;
                }
                if (!accounts.setAdmin(name, true, error)) {
                    tellPlayer(player, name + " is already an admin");
                    return;
                }
                std::cout << "[server] admin " << player.name << " made " << name << " an admin" << std::endl;
                tellPlayer(player, name + " is an admin now");
                if (target != nullptr) {
                    target->admin = true;
                    tellPlayer(*target, "You are an admin now: /help lists the commands");
                }
            }
            if (!error.empty()) {
                std::cout << "[server] saving the accounts failed: " << error << std::endl;
                tellPlayer(player, "Done for now, but saving the accounts failed (see the server log)");
            }
            sendAccount(name);
            return;
        }
        if (command == "bans" || command == "admins") {
            const std::vector<std::string> names = command == "bans" ? accounts.banned() : accounts.admins();
            std::string line = command == "bans" ? "Banned:" : "Admins:";
            if (names.empty()) {
                line += " none";
            }
            for (const std::string& name : names) {
                if (line.size() + name.size() + 1 > Net::MaxChatLength) {
                    tellPlayer(player, line);
                    line.clear();
                }
                line += " " + name;
            }
            tellPlayer(player, line);
            return;
        }
        tellPlayer(player, "Unknown command /" + command + " (/help lists them)");
    }

    const Parcels::Parcel* Server::foreignParcel(const Player& player, const glm::dvec3& point, float reach) const {
        if (parcelMap.empty()) {
            return nullptr;
        }
        return reach > 0.0f ? parcelMap.foreignTouching(player.name, point.x, point.z, reach) : parcelMap.foreignAt(player.name, point.x, point.z);
    }

    void Server::sendParcelOffer(Player& player) {
        if (player.peer == nullptr) {
            return;
        }
        Net::ParcelOfferMessage offer;
        offer.reason = marketOff;
        if (ledger) {
            Kas::randomBytes(player.parcelChallenge.data(), player.parcelChallenge.size());
            offer.confirmations = parcelConfig.confirmations;
            offer.bindingChange = parcelConfig.bindingChange;
            offer.linked = ledger->linked(player.name);
            offer.challenge = player.parcelChallenge;
        }
        offer.market = ledger != nullptr && marketOff.empty();
        // Under 18, or not said yet: no wallet at all (and every wallet request is refused, not only hidden).
        offer.walletAge = walletAge(player);
        if (offer.walletAge != Net::WalletAllowed) {
            offer.market = false;
            offer.reason = offer.walletAge == Net::WalletUnder18 ? "The wallet is available from age 18" : "Tell your date of birth to use the wallet";
            offer.linked.clear();
        }
        send(player.peer, Net::encode(offer), Net::ReliableChannel, true);
    }

    void Server::sendOwnedParcels(const Player& player) {
        if (player.peer == nullptr || !ledger) {
            return;
        }
        Net::ParcelOwnedMessage owned;
        owned.parcels = ledger->owned(player.name);
        send(player.peer, Net::encode(owned), Net::ReliableChannel, true);
    }

    void Server::sendParcelStatus(const Player& player, const Net::ParcelStatusMessage& status) {
        if (player.peer != nullptr) {
            send(player.peer, Net::encode(status), Net::ReliableChannel, true);
        }
    }

    void Server::sendParcelStatus(const Player& player, uint8_t state, const std::string& text, uint32_t invoice) {
        Net::ParcelStatusMessage status;
        status.invoice = invoice;
        status.state = state;
        status.text = text;
        status.needed = parcelConfig.confirmations;
        sendParcelStatus(player, status);
    }

    void Server::broadcastParcels(const std::vector<Parcels::Parcel>& changed, bool full) {
        Net::ParcelsMessage message;
        message.full = full;
        message.parcels = changed;
        const std::vector<uint8_t> bytes = Net::encode(message);
        broadcast(bytes, Net::ReliableChannel, true);
        if (clustered() && worldClock()) {
            clusterBroadcast(Cluster::wrap(Cluster::Type::Parcels, bytes));
        }
    }

    bool Server::parcelRequestAllowed(Player& player) {
        const double now = steadySeconds();
        if (now - player.lastParcelRequest < 1.0) {
            return false;
        }
        player.lastParcelRequest = now;
        return true;
    }

    uint8_t Server::walletAge(const Player& player) const {
        if (!config.requireAccounts) {
            return Net::WalletAllowed;
        }
        const uint32_t birth = accounts.birthDate(player.name);
        if (birth == 0) {
            return Net::WalletNeedsBirth;
        }
        return Accounts::ageOn(birth, static_cast<int64_t>(std::time(nullptr))) >= Accounts::WalletAge ? Net::WalletAllowed : Net::WalletUnder18;
    }

    void Server::handleBirthDate(Player& player, const Net::BirthDateMessage& message) {
        if (!config.requireAccounts || !parcelRequestAllowed(player)) {
            return;
        }
        std::string unused;
        uint32_t birth = 0;
        if (accounts.birthDate(player.name) != 0) {
            // Once only: a player can't make himself older afterwards. An admin can (/birth).
            tellPlayer(player, "Your date of birth is set already. Only an admin can change it");
        } else if (peerChallenges.count(player.peer) == 0
                   || !Net::openCredentials(loginSecret, loginPublic, peerChallenges.at(player.peer), message.sealed, unused, birth)
                   || !Accounts::validBirth(birth, static_cast<int64_t>(std::time(nullptr)))) {
            tellPlayer(player, "That is not a date of birth: day, month and year");
        } else {
            std::string error;
            if (accounts.setBirth(player.name, birth, false, error)) {
                std::cout << "[server] " << player.name << " gave a date of birth (wallet " << (walletAge(player) == Net::WalletAllowed ? "on" : "off, under 18") << ")"
                          << std::endl;
                if (!error.empty()) std::cout << "[server] saving the accounts failed: " << error << std::endl;
                sendAccount(player.name);
                if (Accounts::ageOn(birth, static_cast<int64_t>(std::time(nullptr))) < Accounts::MinAge) {
                    disconnectLater(player.peer, Net::ReasonTooYoung);
                    return;
                }
            }
        }
        sendParcelOffer(player);
    }

    void Server::handleWalletLink(Player& player, const Net::WalletLinkMessage& message) {
        if (walletAge(player) != Net::WalletAllowed) {
            sendParcelStatus(player, Net::ParcelStatusMessage::LinkFailed, "The wallet is available from age 18");
            return;
        }
        if (!ledger || !marketOff.empty()) {
            sendParcelStatus(player, Net::ParcelStatusMessage::LinkFailed, marketOff.empty() ? "no wallet payments here" : marketOff);
            return;
        }
        if (!parcelRequestAllowed(player)) {
            sendParcelStatus(player, Net::ParcelStatusMessage::LinkFailed, "too fast, try again");
            return;
        }
        std::string error;
        const bool linked = ledger->link(player.name, player.parcelChallenge.data(), message, error);
        // A challenge is good for one try.
        Kas::randomBytes(player.parcelChallenge.data(), player.parcelChallenge.size());
        if (!linked) {
            std::cout << "[server] " << player.name << " could not link a wallet: " << error << std::endl;
            sendParcelStatus(player, Net::ParcelStatusMessage::LinkFailed, error);
            sendParcelOffer(player);
            return;
        }
        std::cout << "[server] " << player.name << " linked wallet " << message.receive << " (change " << message.change << ")" << std::endl;
        sendParcelStatus(player, Net::ParcelStatusMessage::Linked, message.receive);
        // A fresh challenge for linking again (another wallet, or after a restart of ours).
        sendParcelOffer(player);
    }

    void Server::handleParcelClaim(Player& player, const Net::ParcelClaimMessage& message) {
        if (walletAge(player) != Net::WalletAllowed) {
            sendParcelStatus(player, Net::ParcelStatusMessage::ClaimRefused, "The wallet is available from age 18", message.invoice);
            return;
        }
        if (!ledger || !marketOff.empty()) {
            sendParcelStatus(player, Net::ParcelStatusMessage::ClaimRefused, marketOff.empty() ? "no wallet payments here" : marketOff, message.invoice);
            return;
        }
        std::string error;
        if (!ledger->claim(player.name, message, static_cast<int64_t>(std::time(nullptr)), error)) {
            std::cout << "[server] " << player.name << "'s payment for invoice " << message.invoice << " refused: " << error << std::endl;
            sendParcelStatus(player, Net::ParcelStatusMessage::ClaimRefused, error, message.invoice);
            return;
        }
        std::cout << "[server] " << player.name << " claims payment " << Kas::hexEncode(message.txid.data(), 32) << " for invoice " << message.invoice
                  << ": accepted, the wallet sends it now" << std::endl;
        sendParcelStatus(player, Net::ParcelStatusMessage::Waiting, "accepted", message.invoice);
        std::string saveError;
        if (!ledger->save(saveError)) {
            std::cout << "[server] saving the parcels failed: " << saveError << std::endl;
        }
    }

    void Server::handleParcelActivate(Player& player, const Net::ParcelActivateMessage& message) {
        const uint8_t refused = message.into != 0 ? Net::ParcelStatusMessage::ExtendRefused : Net::ParcelStatusMessage::ActivateRefused;
        if (!ledger) {
            sendParcelStatus(player, refused, "there are no parcels here");
            return;
        }
        if (!parcelRequestAllowed(player)) {
            sendParcelStatus(player, refused, "too fast, try again");
            return;
        }
        const Tomulo::GameObject* self = scene.findById(player.id);
        if (self == nullptr || player.health <= 0.0f) {
            sendParcelStatus(player, refused, "not now");
            return;
        }
        const float x = self->transform.position.x;
        const float z = self->transform.position.z;
        const std::string name = player.name;
        auto othersBuilt = [this, &name](float cx, float cz, float radius) {
            for (const auto& entry : world.getObjects()) {
                const float dx = entry.second.position.x - cx;
                const float dz = entry.second.position.z - cz;
                const float reach = radius + Parcels::Gap;
                if (entry.second.owner != name && dx * dx + dz * dz < reach * reach) {
                    return true;
                }
            }
            return false;
        };
        Parcels::Parcel made;
        std::string error;
        if (message.into != 0) {
            if (!ledger->extend(player.name, message.parcel, message.into, x, z, parcelMap, othersBuilt, made, error)) {
                std::cout << "[server] " << player.name << " can't extend parcel " << message.into << " with " << message.parcel << ": " << error << std::endl;
                sendParcelStatus(player, Net::ParcelStatusMessage::ExtendRefused, error);
                return;
            }
            std::string saveError;
            if (!ledger->save(saveError)) {
                std::cout << "[server] saving the parcels failed: " << saveError << std::endl;
            }
            parcelMap.put(made);
            broadcastParcels({made}, false);
            sendOwnedParcels(player);
            char grownText[64];
            std::snprintf(grownText, sizeof(grownText), "radius %.1f m, %ld m2", static_cast<double>(made.radius),
                          static_cast<long>(std::lround(Parcels::area(made.radius))));
            sendParcelStatus(player, Net::ParcelStatusMessage::Extended, grownText);
            std::cout << "[server] " << player.name << " extended parcel " << made.id << " with parcel " << message.parcel << ": radius " << made.radius
                      << std::endl;
            return;
        }
        if (!ledger->activate(player.name, message.parcel, x, z, player.look.shirt, parcelMap, othersBuilt, made, error)) {
            std::cout << "[server] " << player.name << " can't activate parcel " << message.parcel << " at (" << x << ", " << z << "): " << error << std::endl;
            sendParcelStatus(player, Net::ParcelStatusMessage::ActivateRefused, error);
            return;
        }
        std::string saveError;
        if (!ledger->save(saveError)) {
            std::cout << "[server] saving the parcels failed: " << saveError << std::endl;
        }
        parcelMap.put(made);
        broadcastParcels({made}, false);
        sendOwnedParcels(player);
        sendParcelStatus(player, Net::ParcelStatusMessage::Activated, "your parcel is here now");
        std::cout << "[server] " << player.name << " activated parcel " << made.id << " (radius " << made.radius << ") at (" << x << ", " << z << ")" << std::endl;
    }

    void Server::updateParcels() {
        if (!ledger || !chainWorker) {
            return;
        }
        const double clock = steadySeconds();
        const int64_t now = static_cast<int64_t>(std::time(nullptr));
        std::vector<ParcelLedger::Notice> notices;
        for (const Chain::Worker::Result& result : chainWorker->poll()) {
            if (result.lookup.virtualDaa != 0 && result.lookup.virtualDaa >= chainDaa) {
                chainDaa = result.lookup.virtualDaa;
                chainDaaAt = clock;
            } else if (result.job.tag == 0 && !result.lookup.error.empty()) {
                std::cout << "[server] parcels: the chain did not answer: " << result.lookup.error << std::endl;
            }
            if (result.job.tag != 0) {
                if (result.lookup.answer == Chain::Answer::Error) {
                    std::cout << "[server] parcels: checking payment " << result.job.txid << " failed (" << result.lookup.error << "), trying again later" << std::endl;
                }
                ledger->answer(result.job.tag, result.lookup, clock, now, notices);
            }
        }
        // The DAA score (for invoices) while someone is here or payments are being checked.
        bool anyone = ledger->claimCount() > 0;
        for (const auto& entry : players) {
            anyone = anyone || !entry.second.bot;
        }
        if (anyone && clock >= nextDaaAsk) {
            nextDaaAsk = clock + 20.0;
            chainWorker->ask(Chain::Worker::Job{0, std::string(), std::string()});
        }
        for (const ParcelLedger::Check& check : ledger->due(clock)) {
            if (!chainWorker->ask(Chain::Worker::Job{check.invoice, check.txid, check.address})) {
                Chain::Lookup busy;
                busy.error = "busy";
                ledger->answer(check.invoice, busy, clock, now, notices);
            }
        }
        if (clock >= nextParcelExpire) {
            nextParcelExpire = clock + 5.0;
            ledger->expire(now, notices);
        }
        for (const ParcelLedger::Notice& notice : notices) {
            Player* owner = findPlayerByName(notice.owner);
            if (notice.status.state == Net::ParcelStatusMessage::Granted) {
                std::cout << "[server] parcels: " << notice.owner << " was given " << notice.status.text << " (invoice " << notice.status.invoice << ")" << std::endl;
            } else if (notice.status.state == Net::ParcelStatusMessage::Failed) {
                std::cout << "[server] parcels: " << notice.owner << "'s purchase " << notice.status.invoice << " failed: " << notice.status.text << std::endl;
            }
            if (owner != nullptr) {
                sendParcelStatus(*owner, notice.status);
            }
        }
        if (ledger->dirty()) {
            std::string error;
            if (!ledger->save(error)) {
                std::cout << "[server] saving the parcels failed: " << error << std::endl;
            }
        }
    }
}
