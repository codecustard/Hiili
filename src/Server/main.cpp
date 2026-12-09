#include <atomic>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#ifndef _WIN32
#include <sys/stat.h>
#endif

#include "server.hpp"
#include "Net/updatecheck.hpp"

// HiiliServer: headless game server.
// Options: --bind ADDRESS (default all interfaces), --port N (default 7777), --tick-rate N (Hz, default 20),
//          --snapshot-interval N (ticks, default automatic), --max-clients N (default 4095; at most 4095 a network thread, ENet's most for one host),
//          --area-rate KB (kB/s for sending players the world around them, all together, default 6000),
//          --network-threads N (ENet hosts on the port, each with a thread: Linux only, default one per 20 threads of the machine),
//          --water-step CM (running water is sent when a column's surface moved this much, default 20), --threads N (movement threads), --bots N, --duration SECONDS, --stats,
//          --world PATH (placed objects and inventories, default world.txt, "none" = don't save; the
//          terrain goes next to it, e.g. world.terrain), --max-objects N (0, the default: no limit), --seed N (terrain of a new world),
//          --parcel-config PATH (land parcels and market stall payments, default parcels.cfg next to the world file),
//          --map-fog 0|1 (the world map's fog of war: 1 shows each player only where they have been, default 0: everything),
//          --chat-filter PATH (the words the chat and new names may not have, default chatfilter.txt next to the accounts),
//          --reports PATH (where the players' reports are written, default reports.txt next to the accounts),
//          --terrain-save-minutes N (how often the terrain's changed regions are saved, default 2; the placed objects and
//          the players every 30 s),
//          --cluster HOST:PORT,HOST:PORT,... --node N --cluster-key KEY (several servers playing one world: every server's
//          address in the same order on each, this one's place in it, and a key they share; see Server/cluster.hpp),
//          --no-update-check (do not look for a newer Hiili server, see Net/updatecheck.hpp), --version (print it and quit)
static Tomulo::ServerConfig parseArguments(int argc, char* argv[]) {
    Tomulo::ServerConfig config;
    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        bool hasValue = i + 1 < argc;
        if (arg == "--stats") {
            config.printStats = true;
        } else if (arg == "--bind" && hasValue) {
            config.bindAddress = argv[++i];
        } else if (arg == "--port" && hasValue) {
            int port = std::stoi(argv[++i]);
            if (port < 1 || port > 65535) throw std::invalid_argument("--port must be 1-65535");
            config.port = static_cast<uint16_t>(port);
        } else if (arg == "--tick-rate" && hasValue) {
            config.tickRate = std::stod(argv[++i]);
            if (config.tickRate <= 0.0 || config.tickRate > 1000.0) throw std::invalid_argument("--tick-rate must be between 0 and 1000");
        } else if (arg == "--snapshot-interval" && hasValue) {
            int interval = std::stoi(argv[++i]);
            if (interval < 0 || interval > 255) throw std::invalid_argument("--snapshot-interval must be 0-255 (0 = automatic)");
            config.snapshotInterval = static_cast<uint8_t>(interval);
        } else if (arg == "--max-clients" && hasValue) {
            int maxClients = std::stoi(argv[++i]);
            // ENet numbers a host's peers with 12 bits (ENET_PROTOCOL_MAXIMUM_PEER_ID): 4095 for each of the network threads'
            // hosts at most (checked once their number is known, Server::Server).
            if (maxClients < 1 || maxClients > 4095 * 64) throw std::invalid_argument("--max-clients must be 1-262080 (4095 a network thread)");
            config.maxClients = static_cast<size_t>(maxClients);
        } else if (arg == "--area-rate" && hasValue) {
            int rate = std::stoi(argv[++i]);
            if (rate < 64 || rate > 1000000) throw std::invalid_argument("--area-rate must be 64-1000000 (kB/s)");
            config.areaRate = static_cast<size_t>(rate) * 1024;
        } else if (arg == "--network-threads" && hasValue) {
            config.networkThreads = std::stoi(argv[++i]);
            if (config.networkThreads < 0 || config.networkThreads > 64) throw std::invalid_argument("--network-threads must be 0-64");
        } else if (arg == "--water-step" && hasValue) {
            config.waterStepCm = std::stod(argv[++i]);
            if (!(config.waterStepCm >= 0.0 && config.waterStepCm <= 100.0)) throw std::invalid_argument("--water-step must be 0-100 (cm)");
        } else if (arg == "--threads" && hasValue) {
            config.threads = std::stoi(argv[++i]);
            if (config.threads < 0 || config.threads > 255) throw std::invalid_argument("--threads must be 0-255");
        } else if (arg == "--bots" && hasValue) {
            config.bots = std::stoi(argv[++i]);
            if (config.bots < 0) throw std::invalid_argument("--bots must be 0 or more");
        } else if (arg == "--duration" && hasValue) {
            config.duration = std::stod(argv[++i]);
        } else if (arg == "--world" && hasValue) {
            config.worldPath = argv[++i];
            if (config.worldPath.empty()) throw std::invalid_argument("--world needs a path (or none)");
        } else if (arg == "--max-objects" && hasValue) {
            int maxObjects = std::stoi(argv[++i]);
            if (maxObjects < 0) throw std::invalid_argument("--max-objects must be 0 (no limit) or more");
            config.maxObjects = static_cast<size_t>(maxObjects);
        } else if (arg == "--accounts" && hasValue) {
            config.accountsPath = argv[++i];
        } else if (arg == "--chat-filter" && hasValue) {
            config.chatFilterPath = argv[++i];
        } else if (arg == "--reports" && hasValue) {
            config.reportsPath = argv[++i];
        } else if (arg == "--mail-webhook" && hasValue) {
            config.mailWebhook = argv[++i];
            if (config.mailWebhook.compare(0, 7, "http://") != 0 && config.mailWebhook.compare(0, 8, "https://") != 0) throw std::invalid_argument("--mail-webhook is an http:// or https:// address");
        } else if (arg == "--continuum-publisher" && hasValue) {
            config.continuumPublisher = argv[++i];
            if (config.continuumPublisher == "off") config.continuumPublisher.clear();
            else if (config.continuumPublisher.compare(0, 7, "http://") != 0 && config.continuumPublisher.compare(0, 8, "https://") != 0) throw std::invalid_argument("--continuum-publisher is an http:// or https:// address of a Walrus publisher, or off");
        } else if (arg == "--continuum-shared-relay" && hasValue) {
            config.sharedRelay = argv[++i];
            if (config.sharedRelay.compare(0, 5, "ws://") != 0) throw std::invalid_argument("--continuum-shared-relay is a ws:// address of a shared relay");
        } else if (arg == "--continuum-shared-name" && hasValue) {
            config.sharedName = argv[++i];
        } else if (arg == "--continuum-update-minutes" && hasValue) {
            config.continuumUpdateMinutes = std::stod(argv[++i]);
            if (!(config.continuumUpdateMinutes >= 0.0 && config.continuumUpdateMinutes <= 10080.0)) throw std::invalid_argument("--continuum-update-minutes must be 0 (only /continuum publish) to 10080");
        } else if (arg == "--idle-minutes" && hasValue) {
            config.idleMinutes = std::stod(argv[++i]);
            if (!(config.idleMinutes >= 0.0 && config.idleMinutes <= 1440.0)) throw std::invalid_argument("--idle-minutes must be 0 (never) to 1440");
        } else if (arg == "--no-accounts") {
            config.requireAccounts = false;
        } else if (arg == "--parcel-config" && hasValue) {
            config.parcelConfigPath = argv[++i];
        } else if (arg == "--follow-price" && hasValue) {
            // How parcels were priced while they were sold (1.8.0 and before): read past, so a start script that still has
            // it starts the server.
            ++i;
            std::cout << "[server] --follow-price is ignored: parcels are not sold any more" << std::endl;
        } else if (arg == "--terrain-save-minutes" && hasValue) {
            config.terrainSaveMinutes = std::stod(argv[++i]);
            if (!(config.terrainSaveMinutes > 0.0)) throw std::invalid_argument("--terrain-save-minutes must be more than 0");
        } else if (arg == "--map-fog" && hasValue) {
            const std::string value = argv[++i];
            if (value != "0" && value != "1") throw std::invalid_argument("--map-fog must be 0 or 1");
            config.mapFog = value == "1";
        } else if (arg == "--cluster" && hasValue) {
            std::string list = argv[++i];
            config.clusterAddresses.clear();
            for (size_t start = 0; start <= list.size();) {
                const size_t comma = list.find(',', start);
                const std::string item = list.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
                if (!item.empty()) {
                    config.clusterAddresses.push_back(item);
                }
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
            if (config.clusterAddresses.size() < 2) throw std::invalid_argument("--cluster needs the addresses of two servers or more (host:port,host:port)");
        } else if (arg == "--node" && hasValue) {
            config.clusterNode = std::stoi(argv[++i]);
        } else if (arg == "--cluster-key" && hasValue) {
            config.clusterKey = argv[++i];
        } else if (arg == "--fixed-spawn") {
            config.randomSpawn = false;
        } else if (arg == "--no-update-check") {
            config.updateCheck = false;
        } else if (arg == "--seed" && hasValue) {
            long long seed = std::stoll(argv[++i]);
            if (seed < 1 || seed > 2147483647LL) throw std::invalid_argument("--seed must be 1-2147483647");
            // New worlds use the hotspot generator (Terrain::HotspotSeedBit).
            config.terrainSeed = static_cast<uint32_t>(seed) | Tomulo::Terrain::HotspotSeedBit;
        } else {
            throw std::invalid_argument("Unknown argument: " + arg + " (options: --bind ADDRESS, --port N, --tick-rate N, --snapshot-interval N, --max-clients N, --area-rate KB, --network-threads N, --water-step CM, --threads N, --bots N, --duration SECONDS, --stats, --world PATH, --max-objects N, --seed N, --fixed-spawn, --accounts PATH, --no-accounts, --chat-filter PATH, --reports PATH, --mail-webhook URL, --continuum-publisher URL|off, --continuum-update-minutes N, --continuum-shared-relay ws://HOST:PORT, --continuum-shared-name NAME, --idle-minutes N, --parcel-config PATH, --map-fog 0|1, --terrain-save-minutes N, --cluster HOST:PORT,..., --node N, --cluster-key KEY, --no-update-check, --version)");
        }
    }
    if (!config.clusterAddresses.empty() && config.clusterNode < 0) {
        throw std::invalid_argument("--cluster needs --node N: this server's place in the list (0 = the first)");
    }
    if (config.clusterAddresses.empty() && config.clusterNode >= 0) {
        throw std::invalid_argument("--node needs --cluster: every server's address");
    }
    if (config.clusterKey.empty()) {
        if (const char* key = std::getenv("HIILI_CLUSTER_KEY")) {
            config.clusterKey = key;
        }
    }
    return config;
}

// The server has stopped and saved (or never started).
static std::atomic<bool> finished{false};

static void onSignal(int) {
    Tomulo::Server::stop();
}

#ifdef _WIN32
// The console window closed, the user logging off or Windows shutting down: the program ends when this returns (after
// a close, 5 s at the most anyway), so it stops the server and waits until it has saved. Ctrl+C and Ctrl+Break only stop it.
static BOOL WINAPI onConsoleEvent(DWORD event) {
    Tomulo::Server::stop();
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT) {
        while (!finished.load()) {
            Sleep(20);
        }
    }
    return TRUE;
}
#endif

int main(int argc, char* argv[]) {
    int status = EXIT_SUCCESS;
#ifndef _WIN32
    // Everything the server makes (accounts, reports, the parcel ledger, keys, logs) is readable by its owner only: they hold
    // personal data and secrets (the Cyber Resilience Act's confidentiality requirement, docs/cra/ G4). A file written whole to
    // a temporary name and renamed (accounts.txt) is closed up at its next save; one only added to (reports.txt, the purchase
    // log) keeps the permissions an older version gave it, which is why the Linux scripts also chmod the data folder. On
    // Windows the data folder's permissions apply (a folder in the user's profile is the user's alone).
    umask(077);
#endif
    for (int i = 1; i < argc; i++) {
        if (std::string(argv[i]) == "--version") {
            std::cout << Tomulo::Net::productText("Hiili server") << std::endl;
            return status;
        }
    }
    try {
        Tomulo::ServerConfig config = parseArguments(argc, argv);
        std::signal(SIGINT, onSignal);
        std::signal(SIGTERM, onSignal);
#ifdef _WIN32
        SetConsoleCtrlHandler(onConsoleEvent, TRUE);
#else
        // The terminal it ran in closed.
        std::signal(SIGHUP, onSignal);
#endif
        // The sky islands' cells each thread remembers: the flock asks the 9 round every player each second (the owls'
        // roosts, the griffins' nests), tens of thousands with players all over the world (Terrain::setSkyCacheSlots).
        Tomulo::Terrain::setSkyCacheSlots(32768);
        // A newer server out (security fixes above all): said in the log now and then, as the server runs for weeks.
        Tomulo::Net::UpdateCheck updates;
        if (config.updateCheck) {
            updates.start("server", Tomulo::Net::gameVersion(), 24, [](const Tomulo::Net::UpdateInfo& update) {
                std::cout << "[server] Hiili server " << update.version << " is out (this is " << Tomulo::Net::gameVersion() << ")"
                          << (update.security ? ", with a SECURITY FIX: update soon" : "") << ". Download: " << Tomulo::Net::DownloadUrl
                          << (update.notes.empty() ? std::string() : " (" + update.notes + ")") << std::endl;
            });
        }
        // (An exception out of run saves in ~Server.)
        Tomulo::Server server(config);
        server.run();
    } catch (const std::exception& e) {
        std::cerr << e.what() << std::endl;
        status = EXIT_FAILURE;
    }
    finished = true;
    return status;
}
