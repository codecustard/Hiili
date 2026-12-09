#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <unordered_set>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <queue>
#include <random>
#include <vector>

#include "Scene/scene.hpp"
#include "Simulation/simulation.hpp"
#include "Net/faredits.hpp"
#include "Game/world.hpp"
#include "Game/building.hpp"
#include "Game/chickens.hpp"
#include "Game/herblore.hpp"
#include "Game/jewellery.hpp"
#include "Game/sorcery.hpp"
#include "Game/storm.hpp"
#include "accounts.hpp"
#include "chatfilter.hpp"
#include "continuumbridge.hpp"
#include "continuumloader.hpp"
#include "continuumpublisher.hpp"
#include "mailer.hpp"
#include "Net/sealed.hpp"
#include "parcelledger.hpp"
#include "mapservice.hpp"
#include "workers.hpp"
#include "Net/protocol.hpp"
#include "Net/parcelprotocol.hpp"
#include "Terrain/terrain.hpp"
#include "Terrain/trees.hpp"
#include "cluster.hpp"

struct _ENetHost;
struct _ENetPeer;

namespace Tomulo {
    struct ServerConfig {
        // Address to listen on, empty = all interfaces. Use 127.0.0.1 for local tests.
        std::string bindAddress;
        uint16_t port = Net::DefaultPort;
        // Simulation rate. 20 Hz is the design target (docs/HIILI_DESIGN.md); --tick-rate changes it.
        double tickRate = 20.0;
        // A snapshot goes out every this many ticks. 0 = automatic: about 30 snapshots per second at
        // most, at least one per tick (every tick at 20 Hz, every second tick at 60 Hz).
        uint8_t snapshotInterval = 0;
        // Connections at once; by default as many as ENet can number (ENET_PROTOCOL_MAXIMUM_PEER_ID).
        size_t maxClients = 4095;
        // Server controlled players walking in circles, for testing.
        int bots = 0;
        // Stop after this many seconds, 0 = run until Ctrl+C.
        double duration = 0.0;
        bool printStats = false;
        // Bytes a second (all players together) for sending the world's areas (Server::streamAreas, --area-rate in kB/s):
        // what players joining or walking into new ground take, besides the snapshots and the edits.
        size_t areaRate = 6000 * 1024;
        // ENet hosts, each a socket on the port and a thread of its own (--network-threads; 0: one for every 20 of the
        // machine's threads, at most 16). Several only on Linux (SO_REUSEPORT: the kernel keeps each client on one).
        int networkThreads = 0;
        // Running water is told to the players when a column's surface has moved this much (cm, --water-step) since they
        // were last told of it (wetting and drying at once, and where it comes to rest exactly): smaller waves than that
        // are not sent while it runs. Twice this stays under Terrain::FallDrop (no falls seen that are not there).
        double waterStepCm = 20.0;
        // Threads that move the players besides the tick's own (--threads), -1: all the machine's other threads.
        int threads = -1;
        // World file with the objects players placed: loaded at start, saved after changes (at most
        // every SaveIntervalSeconds) and at shutdown. "none" = keep the world in memory only.
        std::string worldPath = "world.txt";
        // How often the terrain is saved (--terrain-save-minutes): the regions changed since the last save (Field::save).
        // Shutting down and the last player leaving save it at once; a crash loses at most this much of the digging.
        double terrainSaveMinutes = 2.0;
        size_t maxObjects = Building::DefaultMaxObjects;
        // Seed for the terrain of a new world, 0 = Terrain::DefaultSeed. An existing terrain file
        // keeps its own seed.
        uint32_t terrainSeed = 0;
        // A player who has not been here before starts at a random place in the world; false: at the
        // spawn points in the flat area (--fixed-spawn).
        bool randomSpawn = true;
        // Players need an account (name and password, see Accounts). Accounts live in this file;
        // --no-accounts lets anyone join under any name (for tests and a trusted network).
        bool requireAccounts = true;
        std::string accountsPath = "accounts.txt";
        // Moderation (Server/servermoderation.cpp): the words the chat and new names may not have (--chat-filter), and where the
        // players' reports are written (--reports). Empty: chatfilter.txt and reports.txt next to the accounts file.
        std::string chatFilterPath;
        std::string reportsPath;
        // Where mail is handed to (Server/mailer.hpp): lets a player whose account has an e-mail address reset a lost password
        // (--mail-webhook). Empty: no mail is sent, and a lost password is an admin's /passwd.
        std::string mailWebhook;
        // Hiili's Continuum world (every item kind and every statue standing in the world; Server/continuumpublisher.hpp) is
        // stored through a Walrus publisher (--continuum-publisher URL|off): Walrus testnet's public one by default, which
        // pays, nothing is signed. Empty (off): the world's files are only written to the continuum/world folder.
        std::string continuumPublisher = "https://walrus-testnet-publisher.nodes.guru";
        // Minutes between the server's own updates of it (--continuum-update-minutes, at most a week). 0 (the default): none,
        // only when an admin asks (/continuum publish), as every version stored is paid for on mainnet. Counted from the
        // last version stored, so a restart does not start the wait again; the first update is a few minutes after the
        // start when one is due. Servers with bots, and a cluster's servers but the first, make none.
        double continuumUpdateMinutes = 0.0;
        // A shared place (Continuum's draft 0010; Server/servershared.cpp): the Continuum world an admin last built here
        // (/continuum pond) is also joined on this shared relay (--continuum-shared-relay ws://HOST:PORT), so players of other
        // games' servers show up there as visitors (moving and waving only) and this server's players there show up in
        // theirs (name, place and movement only). Empty (the default): off. --continuum-shared-name: this server's name in
        // the place (its key is made beside the world file the first time, and the log gives the relay's place-list entry).
        std::string sharedRelay;
        std::string sharedName = "hiili";
        // Look for a newer Hiili server when starting and once a day after, and say so in the log (Net::UpdateCheck, read in
        // main.cpp). Off with --no-update-check.
        bool updateCheck = true;
        // Minutes a player may do nothing (no keys, no turning of the camera, no chat or any other action) before the server
        // sends them away (--idle-minutes). 0: never.
        double idleMinutes = 15.0;
        // Land parcels and market stall payments (Server/parcelledger.hpp): the settings file, empty = parcels.cfg next to the
        // world file (written with the defaults if it is missing). The parcels and payments are kept next to the world
        // (<world>.parcels).
        std::string parcelConfigPath;
        // The world map's fog of war (--map-fog 1): players see on the map only where they have been. Off: all of it.
        bool mapFog = false;
        // A cluster of servers playing one world (Server/cluster.hpp): every server's address (host:port, in node order,
        // this one's too), this one's node (0: the first, which runs the world's clock and sells the parcels) and the key
        // they share. No addresses: a server on its own.
        std::vector<std::string> clusterAddresses;
        int clusterNode = -1;
        std::string clusterKey;
    };

    // Headless authoritative server: runs the shared world simulation, applies player input,
    // validates world edits and sends snapshots. No Vulkan or window.
    class Server {
        public:
            // The placed objects and the players (Shutting down and the last player leaving save at once; this is what a crash
            // can lose of them). The terrain goes every ServerConfig::terrainSaveMinutes.
            static constexpr double SaveIntervalSeconds = 30.0;
            // How often the positions of players who moved are stored for saving.
            static constexpr double PositionIntervalSeconds = 5.0;
            // Build requests (place or remove) per player: a burst of BuildBurst, then BuildRate per second.
            static constexpr double BuildBurst = 8.0;
            static constexpr double BuildRate = 4.0;
            // Terrain requests (dig or place) per player: see the digging tuning in terrain.hpp.
            // Milliseconds a step may spend finding again what the latest edits changed (Field::warmModified).
            static constexpr double TerrainWarmMs = 2.0;
            static constexpr double DigBurst = Terrain::RequestBurst;
            static constexpr double DigRate = Terrain::RequestsPerSecond;
            // Columns checked for slumping per tick.
            static constexpr size_t SlumpBudget = Terrain::SlumpBudget;
            // The terrain tiles (16 m, about 32 KB each) made ready round each player (not a bot) by the preparing threads:
            // out to where its animals are awake and new ones come (Chickens::Flock::SleepRadius, and the spawns 35 to 75 m
            // out), and as many kept for each (11 x 11 tiles; a bot 12, its own few).
            static constexpr float AnimalTilesRadius = Tomulo::Chickens::Flock::GroundReadyRadius;
            static constexpr size_t AnimalTiles = 121;
            static constexpr double PrepareAgainSeconds = 2.0;
            // Inputs waiting to be applied. More than CatchUpThreshold: apply two per tick until the
            // queue is short again (e.g. after a network hiccup delivered a burst). Above
            // MaxQueuedInputs the oldest are dropped.
            static constexpr size_t CatchUpThreshold = 3;
            static constexpr size_t MaxQueuedInputs = 30;

            std::thread saveThread;
            // The players' movement, spread over these threads each tick (step).
            std::unique_ptr<Workers> movers;
            // Every box of the collider grid below in one list (the flock's obstacles, where a teleport or an arrow lands),
            // kept up to date with the grid an object at a time. Made again from every object of the world whenever one
            // changed (a loot chest, several times a second with many players about), it was a pass over tens of
            // thousands of objects each time. colliderRevision is the world's revision it was last asked at (the flock
            // keeps a copy of its own, made again when that changes).
            std::vector<Tomulo::World::Box> colliderFlat;
            // Whose box each one of colliderFlat is: an object's boxes are taken out by moving the last ones into their
            // places, and the places of the object moved are set right (ColliderPlaces).
            std::vector<uint32_t> colliderFlatOwner;
            uint64_t colliderRevision = ~0ull;
            const std::vector<Tomulo::World::Box>& currentColliders();
            // The same boxes by where a player may stand when one matters to its step (World::stepBody looks at a box only
            // within its reach: the box's size, the body and a margin), in squares of ColliderCell meters: each square
            // lists every box that can matter to a player in it (with ColliderSlack for a tick's two steps). A player's step
            // looks through those, not through every box in the world. Kept up to date one object at a time
            // (updateColliderGrid, from PlacedObjects::takeChangedBoxes): with many players about, objects come and go
            // several times a second (a loot chest each time), and making every box again each time was a good part of a
            // busy tick.
            static constexpr float ColliderCell = 8.0f;
            static constexpr float ColliderSlack = 2.0f;
            struct ColliderEntry {
                uint32_t sceneId = 0;
                Tomulo::World::Box box;
            };
            std::unordered_map<int64_t, std::vector<ColliderEntry>> colliderCells;
            // The squares each scene object's boxes are in, and the boxes' places in colliderFlat.
            struct ColliderPlaces {
                std::vector<int64_t> cells;
                std::vector<uint32_t> flat;
            };
            std::unordered_map<uint32_t, ColliderPlaces> colliderCellsOf;
            bool colliderGridMade = false;
            void updateColliderGrid();
            void addColliderObject(const Tomulo::GameObject& object);
            void removeColliderObject(uint32_t sceneId);
            // The boxes that can matter to a player at this position.
            void nearColliders(const glm::dvec3& at, std::vector<Tomulo::World::Box>& out) const;
            std::atomic<bool> saveRunning{false};
            // The save thread could not write the terrain: the next save writes all of it.
            std::atomic<bool> terrainSaveFailed{false};
            void retryFailedTerrainSave();

            // Networking (ENet) runs on its own thread so a tick of game logic is never held up waiting on
            // sockets, and vice versa: a slow tick (many players, a big snapshot) does not delay receiving or
            // acknowledging packets. ENet itself is not thread-safe, so every call that touches the host or a
            // peer (service, send, flush, disconnect...) is made only while holding enetMutex, by whichever
            // thread is doing it; see networkLoop() and Server::send/broadcast/run.
            std::mutex enetMutex;
            std::atomic<bool> networkRunning{false};
            // Logins: a password's hash takes a while on purpose (Accounts::stretch), so it is made on these threads, not
            // the tick's; the tick takes the answers (finishLogins) and lets the players in (joinPlayer).
            struct LoginJob {
                _ENetPeer* peer = nullptr;
                uint32_t connectID = 0;
                std::string name;
                // The password and date of birth as they came (opened on the login thread), and the connection's challenge.
                std::string sealed;
                Net::Challenge challenge{};
                bool registerAccount = false;
                Accounts::Result result = Accounts::Result::BadFormat;
                std::string canonical;
                std::string error;
            };
            std::vector<std::thread> loginThreads;
            std::mutex loginMutex;
            std::condition_variable loginWake;
            std::deque<LoginJob> loginJobs;
            std::vector<LoginJob> loginsDone;
            bool loginStopping = false;
            // Connections whose login is being checked (a second Hello meanwhile is let be).
            std::set<_ENetPeer*> loggingIn;
            void loginLoop();
            void stopLogins();
            void finishLogins();
            // Lets a player in (its account, if the server keeps them, checked): Welcome and all that follows it.
            void joinPlayer(_ENetPeer* peer, const std::string& playerName);
            struct QueuedNetEvent {
                int type = 0;
                _ENetPeer* peer = nullptr;
                // (Connect: the connection's id, to tell it from a later one in the same peer slot.)
                uint32_t connectID = 0;
                std::vector<uint8_t> data;
                // (Connect: this connection's challenge and its own key, made by the network thread, which keeps the secret
                // half: NetHost::crypto. ready false: the random source failed.)
                Net::Challenge challenge{};
                Net::PublicKey ephemeral{};
                bool ready = false;
            };
            // What the tick sends goes in its outbox, and at the end of the tick to the network thread (handed), which
            // alone gives it to ENet. The tick used to take enetMutex for every message, thousands a tick, and the network
            // thread holds it while it services the host (sending everything queued for every peer): with a thousand
            // players the tick spent a quarter of its time waiting for it.
            struct Outgoing {
                // The peers, each with the connection it was meant for (0: whichever is there): one shared packet for all.
                std::vector<std::pair<_ENetPeer*, uint32_t>> peers;
                std::vector<uint8_t> bytes;
                uint8_t channel = 0;
                bool reliable = true;
                // Not ~0: enet_peer_disconnect_later with this reason, no packet.
                uint32_t disconnect = ~0u;
            };
            std::vector<Outgoing> outbox;
            // The ENet hosts (sockets on the port) and the threads that service them, each with its share of the clients
            // (ServerConfig::networkThreads): netHosts[0]'s is host, its lock enetMutex (the cluster's links are made on
            // it). Each gets the outbox's packets for its own peers (handOutbox).
            // Each connection's encryption (Net::Session), by peer slot: made on connecting, started by its Hello. Only the
            // host's network thread (or the tick once those have stopped) touches it, with the host's mutex held: it opens
            // what comes in before the tick sees it and seals what deliver sends.
            struct PeerCrypto {
                Net::Challenge challenge{};
                Net::SecretKey ephemeralSecret{};
                Net::PublicKey ephemeral{};
                bool ready = false;
                Net::Session session;
            };
            struct NetHost {
                _ENetHost* host = nullptr;
                std::vector<PeerCrypto> crypto;
                std::mutex ownMutex;
                std::mutex* mutex = nullptr;
                std::mutex handedMutex;
                std::vector<Outgoing> handed;
                // Which of its peers still have reliable data waiting to go out (by slot): area streaming gives a player
                // more only once it has sent what it had.
                std::unique_ptr<std::atomic<uint8_t>[]> backlog;
                std::chrono::steady_clock::time_point lastPeerScan;
                // As of its last look: its connected peers ENet has throttled to (almost) no unreliable data, not heard
                // from for a second, and with reliable data unacknowledged for a second.
                std::atomic<uint32_t> throttled{0};
                std::atomic<uint32_t> silent{0};
                std::atomic<uint32_t> unacked{0};
                std::thread thread;
            };
            std::vector<std::unique_ptr<NetHost>> netHosts;
            size_t netHostIndex(_ENetPeer* peer) const;
            NetHost& netHostOf(_ENetPeer* peer) const;
            // The hosts' traffic added up (ENetHost's totalSentData, totalReceivedData, totalSentPackets, totalReceivedPackets).
            enum NetTotal { TotalSentData, TotalReceivedData, TotalSentPackets, TotalReceivedPackets };
            uint32_t netTotal(NetTotal which) const;
            void handOutbox();
            // (A host's network thread, or the tick once they have stopped: the host's mutex held.)
            void deliver(NetHost& net, std::vector<Outgoing>& items);
            // (The network thread, the host's mutex held.) A new connection's keys; and a packet as it came, opened (or the
            // Hello that starts the encryption, as it is): false if it is not for the tick.
            void startCrypto(NetHost& net, _ENetPeer* peer, QueuedNetEvent& queued);
            bool openIncoming(NetHost& net, _ENetPeer* peer, uint8_t channel, const uint8_t* data, size_t size, bool reliable, std::vector<uint8_t>& out);
            // Packets refused for not being sealed right (--stats).
            std::atomic<uint32_t> refusedPackets{0};
            // The connection in each peer slot, as the tick knows it (from the connect and disconnect events).
            std::unordered_map<_ENetPeer*, uint32_t> peerConnections;
            // The server's key for sealed logins (Net/sealed.hpp), kept next to the accounts, and each connection's challenge.
            Net::SecretKey loginSecret{};
            Net::PublicKey loginPublic{};
            std::unordered_map<_ENetPeer*, Net::Challenge> peerChallenges;
            // What each connection was given on connecting (QueuedNetEvent): its challenge and ephemeral key, said in ServerKey
            // (peerChallenges once it has asked).
            struct PeerKey {
                Net::Challenge challenge{};
                Net::PublicKey ephemeral{};
            };
            std::unordered_map<_ENetPeer*, PeerKey> peerKeys;
            // Lost passwords (handleResetPassword): the code e-mailed to each name (lower case), when each name was last asked
            // about, and how many asks a connection has made.
            struct ResetCode {
                std::string code;
                double expires = 0.0;
                int tries = 0;
            };
            Mailer mailer;
            std::unordered_map<std::string, ResetCode> resetCodes;
            std::unordered_map<std::string, double> resetAsked;
            std::unordered_map<_ENetPeer*, int> resetAsks;
            void handleResetPassword(_ENetPeer* peer, const Net::ResetPasswordMessage& message);
            // Sends away the players who have done nothing for config.idleMinutes (checked once a second).
            void sendAwayIdle(double nowSeconds);
            double nextIdleCheck = 0.0;
            std::pair<_ENetPeer*, uint32_t> target(_ENetPeer* peer) const;
            bool backlogged(_ENetPeer* peer) const;
            // The network threads' own numbers for --stats ("network:", all of them together): time they spent working (not
            // waiting for the socket) and turns that still had a full load to read after every pass, since the last stats
            // line (their peers' state: NetHost).
            std::atomic<uint64_t> networkBusyMicros{0};
            // Where the network thread's time goes (--stats, microseconds): handing the packets to ENet (enet_peer_send),
            // ENet putting them in datagrams and sending those (enet_host_flush), receiving (enet_host_service: reading the
            // socket, the acks and resends, and the events copied out), looking over the peers, and handing the events to
            // the tick; and how many packets it handed ENet.
            enum NetworkPart { NetQueue, NetFlush, NetService, NetPeers, NetEvents, NetworkPartCount };
            std::array<std::atomic<uint64_t>, NetworkPartCount> networkPartMicros{};
            std::atomic<uint64_t> networkSends{0};
            uint32_t statsSentPackets = 0;
            uint32_t statsReceivedPackets = 0;
            std::atomic<uint32_t> networkBehind{0};
            std::mutex eventQueueMutex;
            std::deque<QueuedNetEvent> eventQueue;
            void networkLoop(size_t index);

            Server(const ServerConfig& config);
            ~Server();
            // Runs until stop() is called (e.g. from a signal handler) or the duration has passed.
            void run();
            static void stop();
        private:
            // Every blow's damage roll (Combat::damageRoll).
            std::mt19937 damageRandom{std::random_device{}()};
            // A chat line a player said (or tried to: muted, or blocked by the filter), kept for a report on them.
            struct SaidLine {
                int64_t when = 0;
                std::string text;
                // "" sent as it was, "masked", "blocked" or "muted".
                const char* how = "";
            };
            static constexpr size_t RecentChatLines = 10;
            // A stroke of the chisel as undo sees it (handleSculpt): the table's uid and each cell it changed, before and after.
            // A player's last SculptUndoDepth strokes are kept (only while they are on, and at most SculptUndoCells cells in
            // all: a whole block cleared is 32768).
            struct SculptStroke {
                uint64_t table = 0;
                struct Cell {
                    uint16_t cell = 0;
                    uint8_t before = 0;
                    uint8_t after = 0;
                };
                std::vector<Cell> cells;
            };
            static constexpr size_t SculptUndoDepth = Sculpt::UndoDepth;
            static constexpr size_t SculptUndoCells = 4 * Sculpt::Cells;
            // Player names as registered, in the order given, and the same in lower case, sorted, to look one up (has).
            struct NameList {
                std::vector<std::string> names;
                std::vector<std::string> keys;
                void assign(std::vector<std::string> list);
                bool has(const std::string& key) const { return std::binary_search(keys.begin(), keys.end(), key); }
            };
            struct Player {
                uint32_t id = 0;
                std::string name;
                int colorIndex = 0;
                // The character (what the player made, or a default until then).
                Tomulo::Appearance::Look look;
                int spawnSlot = 0;
                _ENetPeer* peer = nullptr;
                bool bot = false;
                // The tile (16 m) whose ground round it was last asked of the preparing threads, and when (the server's
                // clock): asked again when it walks into another, or after a while (a tile may have been dropped).
                int64_t preparedTile = -1;
                double preparedAt = -1.0e9;
                // Received but not yet applied inputs, oldest first, with their sequence numbers (and, for the newest of a
                // message, where the client's prediction had it after: Net::MoveClaim).
                struct QueuedInput {
                    uint32_t sequence = 0;
                    Tomulo::PlayerInput input;
                    bool hasClaim = false;
                    Net::MoveClaim claim;
                };
                std::deque<QueuedInput> inputQueue;
                // Walking (step): the last step on foot left the player where it was, standing (and what was around then,
                // restKey): the next ones with no movement keys leave it there too, until something near it changes.
                bool atRest = false;
                uint64_t restKey = 0;
                // Claims (Net::MoveClaim): taken ones counted (every ClaimCheckEvery-th is stepped and compared), claims
                // that the step did not bear out lately, and until when this player's are not taken (steady seconds).
                uint32_t claimTurn = 0;
                // The input whose claim was taken last and where it put the player: the snapshot then leaves the own
                // position out (SnapshotMessage::ownAsClaimed).
                uint32_t claimTakenSequence = 0;
                glm::dvec3 claimTakenPosition = glm::dvec3(0.0);
                int claimStrikes = 0;
                double lastClaimStrike = -1.0e9;
                double distrustUntil = -1.0e9;
                uint32_t lastReceivedSequence = 0;
                // Sent back in snapshots so the client can reconcile its prediction.
                uint32_t lastAppliedSequence = 0;
                // The other players in this player's last snapshot (sorted ids): they stay in it out to Net::SnapshotLeaveRange.
                std::vector<uint32_t> inSnapshot;
                // How far (squared, as the choice weighs it) the snapshot before took the nearest ones to, a little more: in a
                // crowd only those within it are looked at for the next (all of them again if that left too few).
                float chooseCutoff = std::numeric_limits<float>::infinity();
                // The same of the animals.
                float animalCutoff = std::numeric_limits<float>::infinity();
                // And of the tiers' last edge (Net::SnapshotMidPlayers): only those within it are ranked for the next.
                float tierCutoff = std::numeric_limits<float>::infinity();
                // And the animals in it (sorted ids).
                std::vector<uint32_t> animalsInSnapshot;
                // What the others are told of this player (as of the last snapshot) and for how many snapshots it has stood
                // unchanged (Net::SnapshotIdleTicks).
                Net::EntityState lastState;
                uint32_t stillTicks = 0;
                // Its rest (armour, held, mount ...) as last told, and that rest's stamp (Net::PlayerWire::restStamp: a new
                // one from restStamps each time it changes).
                Net::PlayerWire restWire;
                uint32_t restStamp = 0;
                // Delta snapshots (Net::PlayerWire): what the last snapshots to this client told of the others and the
                // animals (by tick % Net::SnapshotBaseTicks), what the client has of each (from the newest snapshot it said
                // it has that told of it), and the acks come in since the last snapshot.
                struct SentSnapshot {
                    uint32_t tick = 0;
                    std::vector<Net::PlayerBase> players;
                    std::vector<Net::AnimalWire> animals;
                    glm::dvec3 own = glm::dvec3(0.0);
                    Net::EntityState ownState;
                };
                std::array<SentSnapshot, Net::SnapshotBaseTicks> sentSnapshots;
                // (By id in order, the ids, ticks and wires in arrays of their own: a snapshot's entries go in id order, so its
                // lookups and an ack's updates go along the arrays. A hash table by id was a cache miss an entry.)
                template <typename Wire>
                struct HasTable {
                    // The id, the tick of the snapshot it is from, and what the client has.
                    std::vector<uint32_t> ids;
                    std::vector<uint32_t> ticks;
                    std::vector<Wire> wires;
                    // What a snapshot of tick told (in id order, each once): it replaces what is from an older one.
                    void take(const std::vector<Wire>& told, uint32_t tick) {
                        thread_local std::vector<uint32_t> reusedNew;
                        std::vector<uint32_t>& fresh = reusedNew;
                        fresh.clear();
                        size_t at = 0;
                        for (size_t t = 0; t < told.size(); t++) {
                            const uint32_t id = told[t].id;
                            while (at < ids.size() && ids[at] < id) {
                                at++;
                            }
                            if (at < ids.size() && ids[at] == id) {
                                if (ticks[at] < tick) {
                                    ticks[at] = tick;
                                    wires[at] = told[t];
                                }
                            } else {
                                fresh.push_back(static_cast<uint32_t>(t));
                            }
                        }
                        if (fresh.empty()) {
                            return;
                        }
                        // The new ones merged in from the end.
                        size_t from = ids.size();
                        size_t to = from + fresh.size();
                        ids.resize(to);
                        ticks.resize(to);
                        wires.resize(to);
                        for (size_t f = fresh.size(); f-- > 0;) {
                            const Wire& wire = told[fresh[f]];
                            while (from > 0 && ids[from - 1] > wire.id) {
                                to--;
                                from--;
                                ids[to] = ids[from];
                                ticks[to] = ticks[from];
                                wires[to] = wires[from];
                            }
                            to--;
                            ids[to] = wire.id;
                            ticks[to] = tick;
                            wires[to] = wire;
                        }
                    }
                    // What it has of id and from which tick, looked for from at on (lookups in id order pass at along).
                    const Wire* find(uint32_t id, uint32_t& tick, size_t& at) const {
                        while (at < ids.size() && ids[at] < id) {
                            at++;
                        }
                        if (at < ids.size() && ids[at] == id) {
                            tick = ticks[at];
                            return &wires[at];
                        }
                        return nullptr;
                    }
                    const Wire* find(uint32_t id, uint32_t& tick) const {
                        size_t at = static_cast<size_t>(std::lower_bound(ids.begin(), ids.end(), id) - ids.begin());
                        return find(id, tick, at);
                    }
                    // Keeps only those whose tick keep(tick) is true of.
                    template <typename Keep>
                    void keepOnly(Keep&& keep) {
                        size_t kept = 0;
                        for (size_t i = 0; i < ids.size(); i++) {
                            if (keep(ticks[i])) {
                                ids[kept] = ids[i];
                                ticks[kept] = ticks[i];
                                wires[kept] = wires[i];
                                kept++;
                            }
                        }
                        ids.resize(kept);
                        ticks.resize(kept);
                        wires.resize(kept);
                    }
                };
                HasTable<Net::PlayerBase> hasPlayers;
                HasTable<Net::AnimalWire> hasAnimals;
                uint32_t newestAck = 0;
                std::vector<uint32_t> acks;
                // The areas of the world (Terrain::AreaChunks) this player was sent whole and is kept up to date on, the ones
                // near it still to send (the nearest last), and the area it stood in when those were last looked for
                // (Server::streamAreas).
                std::unordered_set<uint32_t> knownAreas;
                // Those it was let go of in refreshAreas (on the movers), for the tick to count off areaWatchers.
                std::vector<uint32_t> forgottenAreas;
                std::vector<uint32_t> areaQueue;
                uint32_t areaHere = ~0u;
                // The tick it was last given areas (the network thread's word on its backlog comes a tick later).
                uint64_t areaTurnTick = 0;
                // The players this one's client was told of (Spawn): itself at once, the others when they first come into
                // its snapshots (introduce). A join tells nobody else, and the newcomer of nobody else: with thousands on
                // the server, a join was thousands of messages each way.
                std::unordered_set<uint32_t> knownPlayers;
                // The tagged animals (Game/breeding.hpp) whose names this one's client was sent (PetName), by animal id, and
                // when it was last told it may not hurt someone else's.
                std::unordered_set<uint32_t> petNamesSent;
                double lastPetWarning = -1.0e9;
                double buildTokens = BuildBurst;
                double digTokens = DigBurst;
                // The chisel's last strokes, newest last (SculptStroke).
                std::deque<SculptStroke> sculptUndo;
                Terrain::Inventory inventory;
                // Movement state besides the position (World::applyInput).
                float verticalSpeed = 0.0f;
                bool crouched = false;
                // The shove a hit gave (horizontal, m/s), fading (World::applyInput).
                glm::vec3 push = glm::vec3(0.0f);
                // A roll, a leap or a slide (PlayerInput::moves): the one this step, its inputs so far, when the next may begin.
                uint8_t quickMove = 0;
                int quickMoveSteps = 0;
                double quickMoveReadyAt = 0.0;
                // The fastest fall (m/s) since the feet left the ground, for the damage when they land.
                float fallSpeed = 0.0f;
                // Ground put onto the player (dirt, stone) pushes it out and hurts: set when it happens, taken by updateVitals.
                bool buried = false;
                float crushDamage = 0.0f;
                // Damage from other players' strikes, taken by updateVitals, and who struck last (for the log).
                float hitDamage = 0.0f;
                std::string hitBy;
                // The last strike was an animal's (a cow's ram), not a player's: nobody gets the kill.
                bool hitByAnimal = false;
                // Players this one has killed since it last died: the name turns red.
                uint16_t kills = 0;
                // Its combat level (Skills::combatLevel), shown by its name: worked out from the experience for one of this
                // server's, told by its own server for another's (0: not told, by a server from before it).
                uint8_t combatLevel = 0;
                // What the player holds (Net::HeldMessage's kind), shown to the others.
                uint16_t held = 0;
                // steady clock seconds of the last swing that was passed on.
                double lastSwing = 0.0;
                // steady clock seconds of the last chat message.
                double lastChat = 0.0;
                // The player's last RecentChatLines chat lines, oldest first (for reports).
                std::deque<SaidLine> recentChat;
                // Friends and blocked players (Server/serverfriends.cpp): the account's lists, read when the player joins (only
                // the player changes them, and only on the server it plays on), and whom /r answers.
                NameList friends;
                NameList blocked;
                std::string replyTo;
                // steady clock seconds of the last strike this player made.
                double lastStrike = 0.0;
                // Steady clock seconds of the last arrow shot.
                double lastShot = 0.0;
                // The shield up (PlayerInput::Block with one worn, on foot), and where the player looked (degrees, the last
                // input's yaw): a hit from in front is blocked.
                bool blocking = false;
                float yaw = 0.0f;
                // Breath (the head under water uses it up) and health (0 to 1). Without breath the player drowns.
                float breath = 1.0f;
                float health = 1.0f;
                // Mana (0 to 1): a spell takes some (Game/sorcery.hpp), and it comes back on its own. Steady clock seconds of
                // the last cast, and when each spell can be cast again (Sorcery::Spell::cooldown).
                float mana = 1.0f;
                double lastCast = 0.0;
                std::array<double, Tomulo::Sorcery::SpellCount> spellReady{};
                // Steady clock seconds this player was last struck by a player or an animal (a teleport waits a while
                // after: Sorcery::TeleportCombatSeconds).
                double lastHurt = -1.0e9;
                // The share of a whole xp each skill was given but not yet counted (Server::grantXp): a weak blow's third for
                // Hitpoints is under one, and many of them add up.
                std::array<double, Tomulo::Skills::Count> xpCarry{};
                // All the health it can have: its Hitpoints level in hit points (Skills::maxHealth).
                float maxHealth() const { return Tomulo::Skills::maxHealth(experience.level(Tomulo::Skills::Hitpoints)); }
                // Its health as the client is told it: a share of its whole health, 0 to 255.
                int healthByte() const { return std::clamp(static_cast<int>(std::lround(health / maxHealth() * 255.0f)), 0, 255); }
                // Standing in lava (Terrain::Field::lavaAt) the last vitals update: the player is told when it starts.
                bool burning = false;
                // What the client was last told (0 to 255).
                int sentBreath = 255;
                int sentHealth = 255;
                int sentMana = 255;
                // The storage chest this player has open (object id), 0 for none.
                uint32_t openChest = 0;
                // In a fire (Game/fire.hpp) the last vitals update: the player is told when it starts.
                bool inFire = false;
                // The share of its whole health the bolts of this tick took, until updateVitals takes it (serverstorm.cpp).
                float boltDamage = 0.0f;
                // A raw piece on a campfire (Game/cooking.hpp): the fire (object id, 0 for none), the raw item kind, and when it
                // is cooked (steady clock seconds). The piece stays in the bag until then (updateCooking).
                uint32_t cookFire = 0;
                Terrain::ItemKind cookKind = 0;
                double cookDoneAt = 0.0;
                // Steady clock seconds of the last piece eaten (one per Cooking::EatSeconds of holding the button).
                double lastEat = -1.0e9;
                double lastHerbPick = -1.0e9;
                double lastFarmPlant = -1.0e9;
                // Steady clock seconds of the last gem cut with the chisel (handleCutGem).
                double lastCut = -1.0e9;
                // Mining xp earned but not yet granted: a pickaxe hit is worth a fraction of an xp to a few, and xp is
                // granted whole, so what is left over carries to the next hit.
                double miningXpCarry = 0.0;
                // The notice board this player has open (object id), 0 for none.
                uint32_t openBoard = 0;
                // The market stall this player has open (0: none), and when it was last told its bought goods don't fit.
                uint32_t openStall = 0;
                double mailToldAt = -1.0e9;
                // The bench, stool or bed the player is on (object id), 0 for none; which place, the side faced and the pose.
                // While on it, the body is held there; a fresh press of a walking key or jump gets up (handleSeat).
                uint32_t seat = 0;
                int seatPlace = 0;
                float seatFacing = 1.0f;
                Building::SeatPose seatPose = Building::SeatPose::None;
                // Rowing a boat (Server::boardBoat): its wood (-1: in none) and who placed it (it goes back to the world under
                // that name when the rower gets out).
                int boatWood = -1;
                // The kind of boat it is (World::BoatKind), and of a longship how many of its crew pulled an oar in the last input
                // (passengers holding Forward: Server::carryPassengers counts them).
                uint8_t boatKind = 0;
                int boatCrew = 0;
                std::string boatOwner;
                // How much of its hull the boat rowed has lost (World::BoatSpec::hull sinks it; kept in the placed boat's text
                // while it lies moored: Server::boatDamageOf), when it was last hit (steady seconds: a hull mends only after
                // World::HullMendAfter), the mending not paid for in wood yet, and when the crew were last told how it mends.
                float boatDamage = 0.0f;
                double boatHitAt = 0.0;
                // What the chest of the ship rowed holds (Building::shipChest; in the placed ship while it lies moored).
                Terrain::Inventory boatChest;
                // What is built on the ship rowed (Building::fitsOnShip), each piece as it stood on it in the ship's frame (from
                // the middle of its box; its turn less the ship's), whose it is, a sign's text and what a chest held; put back on
                // it when it is moored (Server::takeShipPieces, putShipPieces).
                struct ShipPiece {
                    std::string asset;
                    glm::vec3 position{0.0f};
                    glm::vec3 rotation{0.0f};
                    std::string owner;
                    std::string text;
                    Terrain::Inventory contents;
                };
                std::vector<ShipPiece> shipPieces;
                // A ship's helmsman away from the wheel: at that place of it (a cannon, World::boatSeat; -1 at the wheel), and
                // whether it was under way when they left the wheel (World::helmInput holds its course).
                int helmPlace = -1;
                bool helmUnderWay = false;
                float mendOwed = 0.0f;
                double mendToldAt = 0.0;
                // A gunner (a passenger at a ship's cannon): when it may fire again (steady seconds), and when it was last told
                // it has no shot.
                double cannonReady = 0.0;
                double cannonNoticeAt = 0.0;
                // Sword skills (Game/combat.hpp): steady clock seconds when each can be used again, and until when the
                // player guards.
                double skillReady[Combat::SkillCount] = {0.0, 0.0, 0.0, 0.0};
                // The melee combat style (Combat::Style) of the last hit asked for: what melee xp trains.
                uint8_t combatStyle = 0;
                // An effective combat level (Skills::effectiveLevel): Attack, Strength or Defence with the bonus of the
                // combat style, Ranged and Magic as they are.
                // A potion's boost counts on top of the level (Game/herblore.hpp).
                // A gem's ring worn lifts the Melee and Toughness ones (Jewellery::liftLevel; Archery's in attackLevel).
                int effectiveLevel(Tomulo::Skills::Skill skill) const {
                    const int level = Tomulo::Skills::effectiveLevel(experience.level(skill) + potionBoost(skill),
                                                                     skill == Tomulo::Skills::Ranged || skill == Tomulo::Skills::Magic ? 0 : Combat::styleBonus(combatStyle, skill));
                    return skill == Tomulo::Skills::Attack || skill == Tomulo::Skills::Defence ? Tomulo::Jewellery::liftLevel(inventory, level) : level;
                }
                // The effective level a shot (Ranged) or a spell (Magic) lands with: the archer's or the mage's armour worn
                // adds to it (Combat::gearAccuracy); for the rest effectiveLevel.
                int attackLevel(Tomulo::Skills::Skill skill) const {
                    const int gear = skill == Tomulo::Skills::Ranged ? Combat::gearAccuracy(Combat::wornArmour(inventory), Combat::ArcherGear)
                                   : skill == Tomulo::Skills::Magic ? Combat::gearAccuracy(Combat::wornArmour(inventory), Combat::MageGear) : 0;
                    const int level = effectiveLevel(skill);
                    return (skill == Tomulo::Skills::Ranged ? Tomulo::Jewellery::liftLevel(inventory, level) : level) + gear;
                }
                // Potions drunk (Game/herblore.hpp), and the effects of spells (Herblore::Chilled): steady clock seconds
                // until each one's effect ends (0: not on), and the levels the Attack, Strength and Defence ones add while
                // on (the others' tier). Server::updateVitals ends them.
                std::array<double, Tomulo::Herblore::EffectKinds> potionUntil{};
                std::array<int, Tomulo::Herblore::EffectKinds> potionLevels{};
                bool potionOn(int potion) const { return potionUntil[static_cast<size_t>(potion)] > 0.0; }
                int potionBoost(Tomulo::Skills::Skill skill) const {
                    const int potion = skill == Tomulo::Skills::Attack ? Tomulo::Herblore::AttackPotion
                                     : skill == Tomulo::Skills::Strength ? Tomulo::Herblore::StrengthPotion
                                     : skill == Tomulo::Skills::Defence ? Tomulo::Herblore::DefencePotion
                                     : skill == Tomulo::Skills::Ranged ? Tomulo::Herblore::ArcheryPotion : -1;
                    return potion >= 0 && potionOn(potion) ? potionLevels[static_cast<size_t>(potion)] : 0;
                }
                // Steady clock seconds before the next "you need level" notice about a sword.
                double levelNoticeAt = 0.0;
                double guardUntil = 0.0;
                // Sitting in the boat of the player with this id as its passenger (0: in none): carried along with it.
                uint32_t passengerOf = 0;
                // Which of its seats (World::boatSeat).
                int passengerSeat = 0;
                // The buttons of the last input applied, to tell a fresh press from a held key.
                uint8_t lastButtons = 0;
                // Parcels: the one-time challenge this connection's wallet signs to link itself, the last parcel request
                // (steady clock seconds) and the parcel the player stands in (for the log).
                std::array<uint8_t, 32> parcelChallenge{};
                double lastParcelRequest = -1.0e9;
                // Fishing (Game/fishing.hpp): the float is out at bobber, a fish bites at biteAt (steady clock seconds)
                // and lets go BiteSeconds later; and which fish it is.
                bool fishing = false;
                glm::dvec3 bobber = glm::dvec3(0.0);
                double biteAt = 0.0;
                int fishKind = 0;
                // The fish is on the hook since hookedAt: landing it takes at least Fishing::minFightSeconds.
                bool hooked = false;
                double hookedAt = 0.0;
                // An admin (kicks, bans, teleports): the account is flagged admin in the accounts file.
                bool admin = false;
                // The account was deleted (Server::deleteAccount) and the player is being sent away: when it goes, nothing of it
                // is kept (removePlayer forgets it again instead of saving it).
                bool forgotten = false;
                // Experience in every skill (Game/skills.hpp), loaded with the rest of the player's saved state.
                Tomulo::Skills::Experience experience;
                // The quests taken (Game/quests.hpp; saved as the world's quest log) and the one tracked (0: none).
                std::vector<Tomulo::Quests::Quest> quests;
                uint32_t trackedQuest = 0;
                // The one-time hints shown to the account (Server/serverhints.cpp: bit i, Hints::Hint i; the world keeps
                // them), when the last one came (steady seconds), and whether the player stood on a parcel at the last look.
                uint32_t hints = 0;
                double hintAt = 0.0;
                bool hintOnParcel = false;
                // Steady seconds the player was last told a blow at a protected new player came to nothing (tellProtected).
                double protectedToldAt = -1.0e9;
                // Deep water and lava (near, or under the feet) met since the last updateHints (noteHintProbe).
                bool hintDeep = false;
                bool hintLava = false;
                // Steady clock seconds Sailing xp was last granted (it comes once a second while actually rowing).
                double lastSailXp = -1.0e9;
                // Riding a horse or a unicorn (Server::mountAnimal): the animal, taken out of the flock while it carries the
                // player (World::ride), and put back where the rider gets off.
                bool riding = false;
                Tomulo::Chickens::Chicken mount;
                // When the world map last asked for the tagged animals (steadySeconds): answered once a second at most.
                double mapPetsAt = -1.0e9;
                // The far view's asks for what players changed far off (Net::FarEditsRequest) waiting to be answered.
                uint32_t farEditsPending = 0;
                // A player of another server of the cluster, shown here (a proxy, Server/servercluster.cpp): that server's
                // node and the player's id there (-1: one of this server's own). Its body goes where that server says
                // (remoteState); this one never moves it, saves it or changes what it carries.
                int node = -1;
                // When the player last did something (the server's steady clock, seconds), and the yaw of their last input.
                double lastActive = 0.0;
                float lastYaw = -90.0f;
                uint32_t originId = 0;
                Net::EntityState remoteState;
                bool remote() const { return node >= 0; }
            };
            // Seconds a player can stay under water, and how long drowning takes once the breath is gone.
            static constexpr float BreathSeconds = 30.0f;
            static constexpr float DrownSeconds = 6.0f;
            // Landing faster than FallSafeSpeed hurts (11 m/s is a fall of about 3 m), at FallDeadlySpeed (about 14 m) it kills.
            static constexpr float FallSafeSpeed = 11.0f;
            static constexpr float FallDeadlySpeed = 24.0f;
            // What the vitals need to know of the ground around a player: water over its eyes and around its feet, lava
            // under it. Only reads the terrain, so the players' are found on the movers' threads at once.
            struct VitalsProbe {
                bool headUnder = false;
                bool feetWet = false;
                bool lava = false;
                bool fire = false;
                // The water's surface over the feet (-1e9: dry), and lava within a few meters (looked for once a second, only
                // for a player that has not had the lava hint: lavaNearFeet).
                float waterTop = -1.0e9f;
                bool lavaNear = false;
                // On a ladder or a rope (World::climbing): a fall stops there and does not hurt.
                bool climbing = false;
            };
            VitalsProbe probeVitals(const Player& player, const Tomulo::GameObject& object) const;
            void updateVitals(Player& player, Tomulo::GameObject& object, float deltaTime, const VitalsProbe& probe);
            void sendVitals(const Player& player, uint8_t event);
            ServerConfig config;
            Tomulo::Scene scene;
            Tomulo::Simulation simulation;
            _ENetHost* host = nullptr;
            std::map<uint32_t, Player> players;
            Building::PlacedObjects world;
            Accounts accounts;
            Terrain::Field terrain;
            // The chickens wandering near the players (only the server knows them; the clients are told in snapshots).
            Tomulo::Chickens::Flock flock{terrain};
            std::string terrainPath;
            bool terrainDirty = false;
            // The weather: it rains for a while now and then. The lakes fall slowly in the sun by day and rise in the rain.
            float rain = 0.0f;
            bool raining = false;
            float weatherTimer = 900.0f;
            // A storm (Game/storm.hpp, serverstorm.cpp): how hard it is, and whether this spell of rain is one.
            float storm = 0.0f;
            bool storming = false;
            int sentStorm = 0;
            // The squares of land with players on them while it storms, by Fire::squareKey: when the next bolt falls (seconds of a
            // full storm), and who it is picked for, one of those seen there in the last round.
            struct StormCell {
                float due = 0.0f;
                uint32_t player = 0;
                uint32_t round = 0;
                uint32_t seen = 0;
            };
            std::unordered_map<uint64_t, StormCell> stormCells;
            uint32_t stormRound = 0;
            float stormRoundClock = 0.0f;
            std::mt19937 stormRandom{std::random_device{}()};
            void updateLightning(float deltaTime);
            // A bolt for this player: mostly somewhere around them, now and then at them.
            void boltNear(uint32_t playerId);
            // Lets a bolt fall at a point: to what stands tallest within seek meters. It goes to every server's players.
            Net::LightningMessage boltAt(double x, double z, float seek);
            // What a bolt does here: who it tells and hurts, and on the first server what it burns.
            void boltFell(const Net::LightningMessage& bolt);
            void boltBurns(const Net::LightningMessage& bolt);
            // Is someone with their feet here under the ground, or under something built? Lightning finds them only if not.
            bool underCover(const glm::dvec3& feet) const;
            // The water flow takes a step a few times a second only.
            float flowClock = 0.0f;
            float seededLake = -2.0f;
            int sentRain = 0;
            float sentLake = -2.0f;
            // Drained lakes to tell the players of (their levels; regions: their extent too), and the time since last.
            bool lakesToSend = false;
            bool lakeRegionsToSend = false;
            float lakeSendClock = 0.0f;
            void updateWeather(float deltaTime);
            void sendWeather(_ENetPeer* peer, bool regions = false);
            // Christmas (Game/christmas.hpp): on all December by the UTC calendar, or as an admin says (/christmas on, off, or auto
            // for the calendar: christmasMode 1, -1, 0; this server's, not kept). The flock is told each tick, and the players
            // (Net::SeasonMessage) on joining and when it changes.
            int christmasMode = 0;
            bool christmasSent = false;
            bool christmasOn() const;
            void updateSeason();
            void sendSeason(_ENetPeer* peer);
            // Santa's presents for a player who found him (Server::handleNpc): the Santa hat and one from his sack, once a December.
            void santaGives(Player& player, Net::NpcMessage& reply);
            // An elf or Santa talked to (opened): the way pointed, or the presents; answered to the player.
            void christmasTalk(Player& player, uint8_t species, const Npc::Person& person, const glm::dvec3& where, Net::NpcMessage& reply);
            // Terrain traffic: edits and bytes broadcast (per player sent to), for --stats.
            uint32_t terrainEdits = 0;
            uint32_t slumpEdits = 0;
            // Where the last slump was (--stats: ground that keeps sliding is worth a look).
            glm::dvec3 lastSlumpAt = glm::dvec3(0.0);
            uint64_t terrainBytes = 0;
            // The voxels and water columns in those edits (once each, not per player), for --stats.
            uint64_t terrainVoxels = 0;
            uint64_t terrainWater = 0;
            double lastSaveTime = 0.0;
            double lastTerrainSaveTime = 0.0;
            double lastPositionTime = 0.0;
            uint64_t lastSnapshotTick = 0;
            uint32_t snapshotsSent = 0;
            // The animals as the last snapshot had them, and for how many snapshots each has stood unchanged (Net::SnapshotIdleTicks);
            // the stamp counts the snapshots (what was not in the last one goes now and then).
            struct AnimalRest {
                Net::AnimalWire last;
                uint32_t still = 0;
                uint32_t seen = 0;
            };
            std::unordered_map<uint32_t, AnimalRest> animalRest;
            uint32_t animalStamp = 0;
            // The snapshots' grids of players and of animals (cell -> indexes), kept from one to the next so their lists
            // keep their room (made anew each time, they were thousands of allocations a tick), and the animal cells next to
            // a client's (only the animals in those can be in a snapshot).
            std::unordered_map<int64_t, std::vector<uint32_t>> snapshotPlayerGrid;
            std::unordered_map<int64_t, std::vector<uint32_t>> snapshotAnimalGrid;
            std::unordered_set<int64_t> snapshotAnimalCells;
            // Each player id's body in this snapshot (snapshot number + 1 it was set in, index), for marking a client's last view.
            std::vector<std::pair<uint32_t, uint32_t>> snapshotBodySlots;
            // The grids the players' moving finds the others and the animals near each in (Server::step), kept from tick to
            // tick with their cells emptied (made anew, their thousands of lists were allocated again each tick).
            std::unordered_map<int64_t, std::vector<std::pair<uint32_t, glm::dvec3>>> movePlayerGrid;
            std::unordered_map<int64_t, std::vector<uint32_t>> moveAnimalGrid;
            // The players' rests' stamps, each new one the next (Player::restStamp).
            std::atomic<uint32_t> restStamps{0};
            // The bodies of each cell of snapshotPlayerGrid side by side (from, to in the arrays below), where they are from
            // the cell's corner, for the searches to run down without going through the bodies.
            std::unordered_map<int64_t, std::pair<uint32_t, uint32_t>> snapshotCellSpans;
            std::vector<float> snapshotCellX, snapshotCellY, snapshotCellZ;
            std::vector<uint32_t> snapshotCellBody;
            // The same of the animals' cells (snapshotAnimalGrid).
            std::unordered_map<int64_t, std::pair<uint32_t, uint32_t>> snapshotAnimalSpans;
            std::vector<float> snapshotAnimalX, snapshotAnimalY, snapshotAnimalZ;
            std::vector<uint32_t> snapshotAnimalIndex;
            // Where the snapshots' time goes (--stats, seconds since the last line): the players' states and grid, the animals'
            // (those near a client), the clients' snapshots made (on the movers), and the rest (introductions, pet names, the
            // outbox).
            enum SnapshotPart { SnapPlayers, SnapAnimals, SnapBuild, SnapAfter, SnapshotPartCount };
            std::array<double, SnapshotPartCount> snapshotSplit{};
            // The players' moving by part (seconds): what is made for it first (the grids of the players, animals and
            // colliders, the walkers), the walkers on the movers' threads, and the others one by one after.
            std::array<double, 3> moveSplit{};
            // And the walkers' own time on the threads, all together (seconds).
            double walkSeconds = 0.0;
            // The build's own parts (seconds of all the movers' time together): looking for the bodies near the client,
            // choosing the nearest when there are too many (and putting them in order), taking in its acks, the players near
            // it, the animals, and encoding (with what is kept of it for the acks).
            enum BuildPart { BuildSearch, BuildChoose, BuildAcks, BuildPlayers, BuildAnimals, BuildEncode, BuildPartCount };
            std::array<double, BuildPartCount> buildSplit{};
            // The water of the flow steps not yet sent (every FlowSendEvery-th step goes, all together).
            Terrain::Edit pendingFlow;
            uint32_t pendingFlowSteps = 0;
            static constexpr uint32_t FlowSendEvery = 2;
            // Snapshot packets to clients since the last stats line, their bytes, and the other players and animals in them.
            uint64_t snapshotPackets = 0;
            uint64_t snapshotBytes = 0;
            uint64_t snapshotPlayers = 0;
            uint64_t snapshotAnimals = 0;
            // Snapshots not sent for having nothing to tell (Net::SnapshotIdleEvery).
            uint64_t snapshotsQuiet = 0;
            // Steps on foot since the last stats line: taken from the client's claim, skipped standing still, stepped here,
            // claims that did not check out (stepped instead), and taken claims a check stepped differently.
            std::atomic<uint32_t> movesClaimed{0};
            std::atomic<uint32_t> movesIdle{0};
            std::atomic<uint32_t> movesStepped{0};
            std::atomic<uint32_t> claimsRefused{0};
            std::atomic<uint32_t> claimsWrong{0};
            // A taken claim is stepped and compared one time in this many; a player whose claims were wrong this many
            // times in a minute has its claims stepped for ClaimDistrustSeconds.
            static constexpr uint32_t ClaimCheckEvery = 10;
            static constexpr int ClaimStrikes = 3;
            static constexpr double ClaimDistrustSeconds = 30.0;
            // With others or animals close by (the client sees them where it draws them, a snapshot or two late, and pushes
            // its body out of them there): a claim may go this much farther sideways than the keys take it, and stand this
            // deep inside a body where it really is, and is taken (not stepped, which would pull the player back).
            static constexpr float CrowdShove = 0.35f;
            static constexpr float CrowdOverlap = 0.45f;
            // For --stats: the tick thread's time on each part of its work since the last stats line (seconds), shown as
            // milliseconds a second (1000: a whole core).
            // (PartColliders: making the collider boxes again after the objects changed; also counted in the part it fell in.)
            // (PartEnetWait: the tick waiting for enetMutex while the network thread has it; also counted in the part.)
            enum Part { PartReceive, PartMove, PartPlayers, PartAnimals, PartLoot, PartTowns, PartGround, PartSnapshots, PartAreas, PartTiles, PartColliders, PartEnetWait, PartCount };
            std::array<double, PartCount> partSeconds{};
            // The animals' part split (seconds since the last stats line): the players handed to them, their obstacles,
            // their lights, the flock's update, the raids, the pets.
            std::array<double, 6> animalSplit{};
            // A wake-up of the tick thread longer than this is told on the log part by part (Server::run).
            static constexpr double SlowTickSeconds = 0.1;
            // enetMutex on the tick thread: how long it waited for it is counted (PartEnetWait).
            struct EnetLock {
                // (The lock of the host the peer is on; without one, the first host's.)
                explicit EnetLock(Server& server, _ENetPeer* peer = nullptr) : lock(peer != nullptr ? *server.netHostOf(peer).mutex : server.enetMutex, std::defer_lock) {
                    if (!lock.try_lock()) {
                        const auto start = std::chrono::steady_clock::now();
                        lock.lock();
                        server.partSeconds[PartEnetWait] += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
                    }
                }
                std::unique_lock<std::mutex> lock;
            };
            struct PartTimer {
                PartTimer(Server& server, Part part) : server(server), part(part), start(std::chrono::steady_clock::now()) {}
                ~PartTimer() { server.partSeconds[part] += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); }
                Server& server;
                Part part;
                std::chrono::steady_clock::time_point start;
            };
            void handleConnect(_ENetPeer* peer);
            void handleReceive(_ENetPeer* peer, const uint8_t* data, size_t size);
            void handleDisconnect(_ENetPeer* peer);
            // enet_peer_disconnect_later needs enetMutex like every other ENet call made off networkLoop.
            void disconnectLater(_ENetPeer* peer, uint32_t reason);
            Player& addPlayer(const std::string& name, _ENetPeer* peer, bool bot);
            void removePlayer(uint32_t id);
            void step(float deltaTime);
            void handlePlace(Player& player, const Net::PlaceRequestMessage& request);
            void handleRemove(Player& player, const Net::RemoveRequestMessage& request);
            void handleTerrain(Player& player, const Net::TerrainRequestMessage& request);
            // Sends a terrain edit to the players that have its areas (and to the player who asked for it); returns the bytes
            // per player.
            // running: the flow's step, whose water columns go only when they have wet, dried or moved waterToldStep since
            // the players were last told of them (running water stirs its surface a few fine units every step, and a
            // stream by the spawn sent all of that to everyone there).
            size_t broadcastTerrainEdit(const Terrain::Edit& edit, uint32_t requestId, uint32_t playerId, bool running = false);
            // config.waterStepCm in fine water units (Terrain::WaterFine; 82 are about 1 cm).
            uint32_t waterToldStep = 1632;
            // The running columns whose last change was not told (under waterToldStep): told exactly once they come to rest.
            std::unordered_set<Terrain::ColumnIndex> waterUntold;
            // The water of each wet column as the players were last told it (TerrainEdit; a newcomer's AreaSync has it as it
            // is), for running.
            std::unordered_map<Terrain::ColumnIndex, Terrain::WaterStack> waterTold;
            // How many players have each area (Player::knownAreas): running water sleeps in the areas nobody has
            // (Field::flow's watched) and wakes when someone gets the area.
            std::unordered_map<uint32_t, uint32_t> areaWatchers;
            void watchArea(uint32_t area);
            void unwatchArea(uint32_t area);
            // ---- The world in areas (Terrain::AreaChunks, Server/serverareas.cpp): each player is sent the ones around it
            // whole (AreaSync), nearest first, as fast as its connection takes them and within config.areaRate for all; then
            // what changes in the ones it has. ----
            struct AreaCache {
                uint64_t terrainStamp = ~0ull;
                uint64_t objectStamp = ~0ull;
                std::vector<uint8_t> bytes;
            };
            // The AreaSync of each area sent so far, kept until the area changes (made once for every player who needs it).
            std::unordered_map<uint32_t, AreaCache> areaCache;
            // What may still be sent this tick (bytes), and the player who goes first next tick (they take turns).
            double areaBudget = 0.0;
            size_t areaTurn = 0;
            // For --stats: areas and bytes sent since the last stats line, and how many areas were waiting then.
            uint32_t areasSent = 0;
            uint64_t areaBytes = 0;
            void streamAreas(double seconds);
            // ---- What players changed beyond the areas a player is sent (Server/serverfaredits.cpp): for the far view, one
            // tile (8 x 8 areas) at a time, a few answers a tick. ----
            struct FarEditsAsk {
                uint32_t player = 0;
                int32_t tx = 0;
                int32_t tz = 0;
                uint64_t stamp = ~0ull;
            };
            struct FarEditsCache {
                uint64_t stamp = ~0ull;
                std::vector<uint8_t> bytes;
            };
            // What the ground of an edited area was over the generated one (Terrain::farDeltas), kept while the area's stamp is.
            struct FarAreaCache {
                uint64_t stamp = ~0ull;
                bool any = false;
                std::array<int16_t, 64> deltas{};
            };
            std::unordered_map<uint32_t, FarAreaCache> farAreaCache;
            std::deque<FarEditsAsk> farEditsAsks;
            std::unordered_map<uint64_t, FarEditsCache> farEditsCache;
            void askFarEdits(Player& player, const Net::FarEditsRequestMessage& ask);
            void serveFarEdits();
            // Looks again at which areas the player should have: forgets the far ones, queues the near ones it lacks.
            void refreshAreas(Player& player, const glm::dvec3& position);
            const std::vector<uint8_t>& areaMessage(uint32_t area);
            // Sends one area whole (and the sculptures in it); the player has it from now on. Returns the bytes.
            size_t sendArea(Player& player, uint32_t area);
            // Reliably to this server's players that have the area (of a position).
            void sendToArea(uint32_t area, const std::vector<uint8_t>& bytes);
            void sendAt(const glm::dvec3& at, const std::vector<uint8_t>& bytes);
            // A terrain edit message to the players that have any of the areas it touches, and to the player who asked for
            // it (playerId; 0: none). Returns how many it went to.
            size_t sendTerrainMessage(const Net::TerrainEditMessage& message, const std::vector<uint8_t>& bytes, uint32_t playerId);
            // An object that was at this position is gone.
            void sendObjectRemoved(uint32_t id, const glm::dvec3& at);
            void sendInventory(const Player& player);
            // Sends a player's experience in every skill (right after Welcome: the client starts at 0 in each until told).
            void sendExperience(const Player& player);
            // Adds xp to a skill (Game/skills.hpp), saves it, tells the player its new total, and on a level up tells
            // them so (a line from "Skills", like a level-up banner).
            void grantXp(Player& player, Tomulo::Skills::Skill skill, double amount);
            // The xp of a landed melee hit, paid to the skill(s) of the player's combat style.
            void grantMeleeXp(Player& player, double amount);
            // How hard a melee blow with this weapon is before it meets anyone: the weapon's damage, times Strength.
            float meleeBlow(const Player& player, uint8_t weapon) const;
            // How hard a melee blow of the player's with this weapon throws the one struck (meters a second): a player, or an
            // animal (strikeAnimal's throwSpeed, Flock::shove).
            float meleeThrow(const Player& player, uint8_t weapon) const;
            // The weapon a request names, or the fist when the player has none of it or lacks the Attack level for the sword.
            uint8_t wieldedWeapon(Player& player, uint8_t weapon);
            // Trading: two players put items from their bags into offers and both confirm; the server then moves
            // everything at once, after checking both bags again (nothing is locked, so nothing can be offered twice).
            struct Trade {
                uint32_t a = 0;
                uint32_t b = 0;
                // false until b accepted the invitation from a.
                bool open = false;
                // Offered items per kind (Terrain::ItemKind: a material, a wood, a tool), for a and for b.
                std::map<Terrain::ItemKind, uint32_t> offer[2];
                bool confirmed[2] = {false, false};
            };
            // Players trade only when this close (meters).
            static constexpr float TradeRange = Net::TradeRange;
            std::vector<Trade> trades;
            Trade* findTrade(uint32_t playerId);
            void sendKills(const Player& player, uint32_t victim = 0);
            // After the experience changed: a new combat level is sent to the players who know this one, and to the cluster.
            void refreshCombatLevel(Player& player);
            // Tells the players within Net::ChatRange of the speaker (the speaker too) what it says.
            void handleChat(Player& player, const std::string& text);
            void handleAttack(Player& player, const Net::AttackRequestMessage& request);
            // A sword skill (Game/combat.hpp), and a hit on a player: their armour and guard take their share, and they are
            // thrown away from where the hit came from (a guarding one throws the striker back instead). False: nothing landed
            // (a parcel keeps the peace).
            void handleSkill(Player& player, const Net::SkillRequestMessage& request);
            // Puts armour on or takes it off (the inventory's armour slots).
            void handleEquip(Player& player, const Net::EquipMessage& request);
            // Archery (Game/combat.hpp): an arrow loosed from the bow held, the arrows' flight (step), and the stuck ones
            // picked up by walking over them.
            void handleShoot(Player& player, const Net::ShootRequestMessage& request);
            // Sorcery (Game/sorcery.hpp): the bolt of the cut gem held, or the spell chosen in the book cast with a staff, for
            // its mana. A bolt flies as a FlyingArrow with spell set (straight, and gone where it meets the ground); a nova
            // strikes around the caster at once, and the others work on the caster.
            void handleCast(Player& player, const Net::CastRequestMessage& request);
            // A spell that works on the caster (a heal, a ward, a teleport): false when it cannot be cast now (the player is
            // told why), and nothing was taken for it.
            // target: Map teleport's point (x, z), from the world map; null for the others.
            bool castOnSelf(Player& player, Tomulo::GameObject& body, int spell, const glm::vec3& direction, const glm::dvec2* target = nullptr);
            // A spell's strike, landed on a player of this server or an animal (what a bolt met, a burst's or a nova's or
            // a leap's): the hit, its chill and its burn. took: what it took, for the xp. False when it did not land.
            bool spellHit(Player& caster, int spell, float damage, const glm::dvec3& from, uint32_t target, float* took);
            // Everyone within a Burst's or a Nova's reach of at, but the caster and skip (struck already), less toward the
            // edge; the xp to the caster. peaceful: cast from inside a parcel, it strikes no player.
            void spellArea(Player& caster, int spell, float damage, const glm::dvec3& at, uint32_t skip, bool peaceful);
            // A Chain spell's leaps from the one struck at at: on to the nearest not struck yet, each ChainShare of the one
            // before.
            void spellChain(Player& caster, int spell, float damage, glm::dvec3 at, uint32_t first, bool peaceful);
            // Why a spell was not cast, in the chat (at most every couple of seconds).
            void sorceryNotice(Player& player, const std::string& text);
            // Tells everyone near a spell was cast, burst or arrived (Net::SpellEffectMessage; from: where a leap or a
            // teleport came from).
            void sendSpellEffect(uint32_t caster, int spell, uint8_t kind, const glm::dvec3& at, const glm::dvec3& from);
            void sendSpellEffect(uint32_t caster, int spell, uint8_t kind, const glm::dvec3& at) { sendSpellEffect(caster, spell, kind, at, at); }
            // An effect on a player for a while (Herblore's: a ward, a chill), told to its client: tier as its number (a
            // stronger one on already is not weakened).
            void startEffect(Player& player, int effect, int tier, float seconds);
            // Burning from a spell (Sorcery::Spell::burnSeconds): a tick of its damage every Sorcery::BurnTickSeconds.
            struct Burn {
                uint32_t target = 0;
                uint32_t caster = 0;
                int spell = 0;
                int attack = 1;
                float perTick = 0.0f;
                int ticks = 0;
                double next = 0.0;
            };
            std::vector<Burn> burns;
            void stepBurns();
            void stepArrows(float deltaTime);
            struct FlyingArrow {
                uint32_t id = 0;
                uint32_t shooter = 0;
                glm::dvec3 position{0.0};
                glm::vec3 velocity{0.0f};
                float damage = 0.0f;
                float throwSpeed = 0.0f;
                float age = 0.0f;
                // Shot from inside a parcel: it hurts no player (nobody fights in a parcel).
                bool peaceful = false;
                // A spell's bolt: its Sorcery::SpellId + 1 (0: an arrow).
                uint8_t spell = 0;
                // An arrow's tier (Combat::arrowItem): picked up again as the same.
                uint8_t arrowTier = 0;
                bool stuck = false;
                double stuckUntil = 0.0;
            };
            std::vector<FlyingArrow> arrows;
            uint32_t nextArrowId = 1;
            Net::ArrowMessage arrowMessage(const FlyingArrow& arrow, uint8_t state) const;
            // Tells the players near that a hit took this much health (Net::HitSplatMessage), over target at position.
            void sendSplat(uint32_t target, const glm::dvec3& position, float health, uint8_t kind);
            // A blow (an arrow or not) of damage from a striker of this effective attack level (Skills::hitShare against the
            // victim's Defence); took: the health it took off the victim (what the striker earns xp for; for a player of
            // another server, the blow before that server's Defence and armour). False when nobody may fight there.
            bool strikePlayer(Player& striker, const glm::dvec3& from, Player& victim, Tomulo::GameObject& body, float damage, float throwSpeed, int attack,
                              bool arrow = false, float* took = nullptr, uint8_t spell = 0);
            // A blow at one of this server's animals: the share of it that lands (Skills::hitShare of the attack against the
            // animal's level), and the health it took (nothing past what it had left; the boss's own rules counted), as the
            // xp for it is priced (Skills::combatScale of the animal's level divided out).
            // (spell: a spell's Sorcery::SpellId + 1, for the hit's splat; 0 for a blow or an arrow.)
            float strikeAnimal(Tomulo::Chickens::Chicken& animal, float damage, int attack, const Tomulo::Chickens::Target& by, bool arrow = false, bool* killed = nullptr,
                               uint8_t spell = 0, float throwSpeed = 0.0f);
            // The share of a hit from from that the victim's raised shield takes (an arrow: all), wearing it down; 0 when it
            // is not up or the hit came from behind.
            float shieldTakes(Player& victim, const Tomulo::GameObject& body, const glm::dvec3& from, bool arrow);
            // A strike at a chicken (the target is a Net::ChickenIdBase id), and taking what a dead one dropped.
            void handleChickenStrike(Player& player, const Net::AttackRequestMessage& request);
            void handleLoot(Player& player, const Net::LootRequestMessage& request);
            // A looted monster or boss seldom drops a land parcel (Chickens::parcelDrop): given to the player, unplaced, like /give
            // parcel. Only on the server that keeps the parcels (on a cluster: the first one).
            void dropParcel(Player& player, uint8_t species);
            // Makes what the items in the crafting grid are a recipe of from the player's bag, if a crafting table is within reach.
            void handleCraft(Player& player, const Net::CraftRequestMessage& request);
            // Storage chests: open, close, and moving items between the bag and the chest that is open (Storage::move).
            void handleStorage(Player& player, const Net::StorageRequestMessage& request);
            // Sends what a chest holds to everyone who has it open (chest 0 / closed when it is gone).
            void sendChest(uint32_t chestId);
            // Notice boards (Game/notices.hpp): the requests, and the notices of a board to everyone who has it open.
            void handleNotice(Player& player, const Net::NoticeRequestMessage& request);
            void sendNotices(uint32_t boardId);
            // Market stalls (Game/market.hpp, servermarket.cpp): the requests, the lots of a stall to everyone who has it open,
            // and what follows a payment: the goods handed over, holds that ended let go, bought goods into bags.
            void handleMarket(Player& player, const Net::MarketRequestMessage& request);
            void sendStall(uint32_t stallId);
            Net::MarketMessage stallMessage(const Building::PlacedObject& stall) const;
            void updateMarket();
            void deliverMail(Player& player);
            void marketSay(const Player& player, const std::string& text);
            // The people (Game/npc.hpp): a trader's or a villager's trades opened, or one of them made.
            void handleNpc(Player& player, const Net::NpcRequestMessage& request);
            // ---- Quests (Server/serverquests.cpp, Game/quests.hpp): a trader offers a player one quest about one of the sights
            // of its square (traderSights), taken or skipped; what the player does counts toward the taken ones where they
            // are, and a done one pays its xp. ----
            void handleQuest(Player& player, const Net::QuestRequestMessage& request);
            // The player's quests to its client, and into the world file.
            void sendQuests(const Player& player);
            void saveQuests(Player& player);
            // What a player did, there (amount of it: a kill, a tree, units of ore, ...; target: the beast or the ore), toward
            // its quests of that kind.
            void questDeed(Player& player, Tomulo::Quests::Kind kind, const glm::dvec3& at, uint16_t target, uint32_t amount);
            void questKilled(uint32_t playerId, uint8_t species, const glm::dvec3& at);
            void questCleared(Player& player, uint64_t key);
            // The quests that are going somewhere (Visit, Dungeon), looked at once a second.
            void updateQuests(float deltaTime);
            // ---- The first steps (Game/quests.hpp: Quests::FirstStep): given at a first login to an account with no levels
            // (startFirstSteps), a step at a time in the quest log. ----
            void startFirstSteps(Player& player);
            // The player did a step's deed (amount of it: units of ore for StepOre, target its material): if that is the step
            // the player is on, it counts, and a done step pays and gives way to the next (advanceFirstSteps).
            void firstStepDeed(Player& player, Tomulo::Quests::FirstStep step, uint16_t target = 0, uint32_t amount = 1);
            // The step at index is done: its xp and what the next step needs, then the next step under the same id (a step done
            // already, as a bed lain in before, passes at once), or the end of the chain. Saves and sends the log.
            void advanceFirstSteps(Player& player, size_t index);
            // Puts the wanderer's and the village's steps where they are from the player (false: none near enough).
            bool placeFirstStep(Player& player, Tomulo::Quests::Quest& quest);
            // A step that the player has done already: a table of one's own standing, a stone pickaxe in the bag, a bed lain in.
            bool firstStepDoneAlready(const Player& player, int step) const;
            // The step in the chat: what it is and how it is done (at a login, and when it comes).
            void tellFirstStep(const Player& player, const Tomulo::Quests::Quest& quest);
            // ---- The one-time hints (Server/serverhints.cpp): said once to an account when it first meets the night, an
            // animal that hunts it, deep water, lava, and the end of a parcel's safety (leaving one, or another player near
            // outside the parcels). ----
            // Once a second: the players that have hints left to see.
            void updateHints();
            // What the vitals' look round a player (on the movers' threads) found for the hints: deep water, lava near or under
            // the feet. Kept on the player until updateHints.
            void noteHintProbe(Player& player, const Tomulo::GameObject& body, const VitalsProbe& probe);
            // Whether the vitals' look should look for lava round this player this tick (once a second, spread over the
            // ticks, and only while the lava hint is to come), and the look itself (a few columns round the feet).
            bool wantsLavaLook(const Player& player) const;
            bool lavaNearFeet(const glm::dvec3& feet) const;
            // The hint, as a "Hint" chat line (the client shows its first sentence over the hotbar too), kept on the account.
            void giveHint(Player& player, int hint, const std::string& text);
            // At the first login of an account that has levels already (one from before the hints): all but the parcel's
            // hint count as seen.
            void passHints(Player& player);
            // ---- New-player protection (Server/serverhints.cpp): no other player can hurt an account below combat level 10 and
            // total level 200 (Skills::ProtectedBelowCombat, ProtectedBelowTotal) until it attacks a player itself; kept on the
            // account as a bit of its hints (Hints::ProtectionGivenUp). Decided by the victim's own server (strikePlayer). ----
            bool newPlayerProtected(const Player& player) const;
            // The player attacked another outside the parcels: the protection is over for good, and the player is told.
            void giveUpProtection(Player& player);
            // A blow at a protected player came to nothing: the striker is told why (no more often than every 10 s).
            void tellProtected(Player& striker, const Player& victim);
            // After a level up (experience as it was before): the protection's end at the levels is told.
            void noteProtectionLevels(Player& player, const Tomulo::Skills::Experience& before);
            // (updateHints' lists, kept from one look to the next: the players with hints left and their bodies, the player ids
            // the hunting animals are after with the animals' species, the players outside the parcels.)
            std::vector<std::pair<Player*, Tomulo::GameObject*>> hintsWaiting;
            std::vector<std::pair<uint32_t, uint8_t>> huntedBy;
            // (By cell of 64 m: cell -> ids and places.)
            std::unordered_map<int64_t, std::vector<std::pair<uint32_t, glm::dvec2>>> hintOthers;
            // What a trader knows of its square: worked out from the seed once, kept.
            const std::vector<Tomulo::Quests::Sight>& traderSights(int cellX, int cellZ);
            // A new quest from that trader for that player (avoid: a kind not to give again now, Kind::Count for none). False
            // if its square has nothing to give.
            bool rollQuest(const Player& player, const Tomulo::Npc::Person& trader, Tomulo::Quests::Kind avoid, Tomulo::Quests::Quest& quest);
            // The trader by that animal id near enough to the player to talk to (here or another server's).
            bool traderInReach(const Player& player, uint32_t person, Tomulo::Npc::Person& trader);
            void finishQuest(Player& player, size_t index);
            std::unordered_map<uint64_t, std::vector<Tomulo::Quests::Sight>> questSights;
            // What each trader offers each player now (by the player's name and the trader's Npc::key), and how often the player
            // skipped its offers since when (Quests::Skips).
            struct QuestOffer {
                bool has = false;
                Tomulo::Quests::Quest quest;
                int skips = 0;
                double skipsFrom = 0.0;
            };
            std::map<std::pair<std::string, uint64_t>, QuestOffer> questOffers;
            float questClock = 0.0f;
            // Opens or closes a door for a player (within reach; it does not close onto anyone) and tells everyone.
            void handleDoor(Player& player, const Net::DoorMessage& request);
            // Writes (or clears) a sign's text for a player (within reach, the parcel allows it) and tells everyone.
            void handleSign(Player& player, const Net::SignMessage& request);
            // Sits down on (or lies down in) the piece asked for, or gets up (object 0).
            void handleSeat(Player& player, const Net::SeatMessage& request);
            // The chisel on the block over a sculpting table: carves or adds cells, and tells everyone what changed.
            void handleSculpt(Player& player, const Net::SculptRequestMessage& request);
            // The chisel sets a behaviour of a sculpture (J, K); E at one does its "on E" behaviours. Both tell everyone.
            void handleSculptConfig(Player& player, const Net::SculptConfigMessage& request);
            void handleSculptUse(Player& player, const Net::SculptUseMessage& request);
            // Does a sculpture's "on E" behaviours (a table's or a statue's, by object id); one that passes E on wakes the
            // ones next to it a moment later (pendingPasses). visited: those this chain has woken, so it never loops.
            void activateSculpture(uint32_t objectId, const std::shared_ptr<std::set<uint32_t>>& visited);
            // Sculpt::PushOnE / PullOnE: moves the statue ahead of this sculpture a step (checked, saved and sent).
            void slideNextStatue(const Building::PlacedObject& pusher, bool pull);
            // Sculpt::SitOnE: the player sits on the top of the statue.
            void sitOnStatue(Player& player, const Building::PlacedObject& statue);
            struct PendingPass {
                uint32_t object = 0;
                double at = 0.0;
                std::shared_ptr<std::set<uint32_t>> visited;
            };
            std::vector<PendingPass> pendingPasses;
            // Seconds of simulation, for the chains.
            double chainClock = 0.0;
            // The sculpting table the player asks about, if it is one within reach and not in someone else's parcel (else
            // rejected and null).
            const Building::PlacedObject* sculptTableFor(Player& player, uint32_t table, bool statueToo = false, bool anyParcel = false);
            // A sculpting table, or a statue when the player's Sculpting reaches Sculpt::FreeChiselLevel (else told what it
            // takes, and what to do instead, and rejected).
            bool freeChiselFor(Player& player, const Building::PlacedObject& table, const char* doing, const char* instead);
            // Whether the piece is another player's (else rejected with Building::Result::NotYours): writing on it, chiselling it,
            // setting what it does or taking it up are for whoever placed it. The world's own (a town's, a dungeon's, a loot chest's)
            // are anyone's. Using it (E: a door, a statue's behaviours) and a pickaxe taking it down are not changing it.
            bool othersPiece(Player& player, const Building::PlacedObject& piece);
            // Lifts a finished sculpture off its table: the player carries it (Building::PlacedObjects::carryStatue).
            void handleStatuePack(Player& player, const Net::StatuePackMessage& request);
            // E at a cloning machine: a blueprint and the materials of its bill make a sculpture; a sculpture draws its blueprint.
            void handleClone(Player& player, const Net::CloneMessage& request);
            // E at a dismantler: a sculpture back into its materials, a crafted item into its recipe's ingredients.
            void handleDismantle(Player& player, const Net::DismantleMessage& request);
            // Tells the player how many sculptures it carries.
            void sendStatues(const Player& player);
            // Tells the player what is in a place of its sculptures (or that it is empty now).
            void sendStatueInfo(const Player& player, int place);
            // All of a player's sculptures again (after a trade).
            void sendAllStatues(const Player& player);
            // What a sculpture is, for a player to draw and name: from a bag, a chest or a trade offer (StatueInfoMessage source).
            void sendStatueTo(const Player& player, uint8_t source, int place, const Sculpt::Carried* statue);
            // Moves a sculpture between the bag and an open chest (it takes a free place where it goes).
            void moveChestStatue(Player& player, const Building::PlacedObject& chest, bool toChest, Terrain::ItemKind kind);
            void handleStatueName(Player& player, const Net::StatueNameMessage& request);
            // Tagged animals (serverpets.cpp, Game/breeding.hpp): a wooden tag put on an animal and named, the flock's tagged ones
            // kept in the world (syncPets), their deaths told and their breeding when a night ends (updatePets, every tick), a
            // chat line from Breeding, and xp for a player who may not be online (in the world file then).
            void handlePetTag(Player& player, const Net::PetTagMessage& request);
            // The world map asks where the player's tagged animals are (Net::MapPets): from the world's list of them.
            void handleMapPets(Player& player, double now);
            // "/follow [name]": the player's tagged animals near it (or the one called name) walk after it; "/stay": they stop
            // there, which is their home from then on (Flock::lead, stay); "/release <name>": that one is wild again (Flock::release).
            void handlePetCommand(Player& player, const std::string& command, const std::string& name);
            // The admins' "/breed [shiny] <body kind> [head kind] [tail kind] [wings kind]": a grown animal of that body with that
            // head, tail and wings (a hybrid; the tail and wings the head's kind if none is given, the same kind or none: a plain
            // one), shiny if asked and a hybrid, tagged as the admin's, put down in front of them at once.
            void adminBreed(Player& player, const std::vector<std::string>& args);
            // The admins' "/fly [body] [wings]": put on a fresh griffin, or on a rideable animal with the wings of a flyer (/fly
            // horse griffin), at once, to try flying.
            void adminFly(Player& player, const std::vector<std::string>& args);
            void updatePets(float deltaTime);
            void syncPets();
            void petChat(const Player& player, const std::string& text);
            void grantXpByName(const std::string& name, Tomulo::Skills::Skill skill, double amount);
            double petClock = 0.0;
            bool petNight = false;
            bool petNightKnown = false;
            // Destroys items the player carries, for good (not the crafting table).
            void handleDestroy(Player& player, const Net::DestroyMessage& request);
            // Items dropped on the ground (Game/drops.hpp): put down from the bag by the feet (into a drop of the same kind
            // there if there is one), and picked up into the bag.
            void handleDrop(Player& player, const Net::DropMessage& request);
            void handlePickUp(Player& player, const Net::PickUpMessage& request);
            // When each drop goes (steady seconds, by uid): from when it was dropped or last added to, a drop of another server
            // of the cluster from when its record came, and one of the world file from the start. Only the world's clock
            // server takes them away (updateDrops), and its records tell the others.
            std::unordered_map<uint64_t, double> dropExpiry;
            void noteDrop(uint64_t uid);
            // What a ship's chest held, floating off where it went down (or could not be moored): a drop on the water there,
            // for anyone to pick up (nothing if it held nothing).
            void spillChest(const Terrain::Inventory& contents, const glm::dvec3& at, const std::string& owner);
            // The pieces built on a moored ship (PlacedObjects::piecesOn) taken off it as someone takes it out (into
            // Player::shipPieces, everyone told: Net::ShipPiecesMessage), and put back on it moored again.
            void takeShipPieces(Player& rower, const Building::PlacedObject& ship);
            void putShipPieces(Player& rower, const Building::PlacedObject& ship);
            // What a piece is worth taken down (as Server::handleRemove gives it back) and what it held, added to `into`; and
            // the pieces of a ship lost (sunk, or not moored) gone into it so.
            void addPieceLoot(Terrain::Inventory& into, const std::string& asset, const Terrain::Inventory& contents);
            void loseShipPieces(Player& rower, Terrain::Inventory& into);
            // Tells one player (or everyone: null) what a rower's ship carries.
            void sendShipPieces(const Player& rower, Player* to);
            void updateDrops();
            // Fire (Game/fire.hpp, serverfire.cpp). The first server of a cluster runs it; the others keep the same flames, to
            // burn their players by and to tell them.
            struct FlameFuel {
                // What it lives on: its square of grass (Fire::squareKey), tree (Trees::keyOf) or piece (the object's id).
                uint64_t key = 0;
                uint32_t area = 0;
                // Its parcel's area (Parcels::group; 0: nobody's): it catches nothing in anyone else's.
                uint32_t parcel = 0;
                double lastLook = 0.0;
                // Seconds of rain on it so far.
                float wet = 0.0f;
                // How much further it may go (Fire::TorchReach): what it sets alight gets one less.
                int reach = 0;
                // A tree someone planted: felled, it is not among the felled ones.
                bool planted = false;
            };
            Fire::Flames flames;
            std::unordered_map<uint32_t, FlameFuel> flameFuels;
            // The flame on each square, tree and piece, by Fire::Fuel.
            std::array<std::unordered_map<uint64_t, uint32_t>, Fire::FuelCount> burningNow;
            // What water put out lately, until when it is too wet to catch.
            std::array<std::unordered_map<uint64_t, double>, Fire::FuelCount> wetUntil;
            // Burnt squares of grass: until when on the healing clock (it runs faster in the rain, Fire::RainHeal), by area (for a
            // player given the area), and in the order they heal (soonest on top; an entry whose time has changed is passed over).
            double healClock = 0.0;
            std::unordered_map<uint64_t, double> burntGrass;
            // Squares that came or went since the field was last told, at most once a second (what burnt away is no longer
            // bumped into: Clutter::solidsAround, as on the clients).
            std::vector<uint64_t> burntToField;
            float burntToFieldClock = 0.0f;
            void burntIntoField();
            std::unordered_map<uint32_t, std::vector<uint64_t>> burntByArea;
            std::priority_queue<std::pair<double, uint64_t>, std::vector<std::pair<double, uint64_t>>, std::greater<std::pair<double, uint64_t>>> burntOrder;
            // What goes out on the next flush, by area.
            std::unordered_map<uint32_t, Net::FireMessage> fireOut;
            uint32_t nextFlameId = 1;
            size_t flameCursor = 0;
            float fireFlushClock = 0.0f;
            std::mt19937 fireRandom{std::random_device{}()};
            void updateFire(float deltaTime);
            void lookAtFlame(size_t place, double now);
            void flameSpreads(const Fire::Flame& flame, const FlameFuel& fuel, float seconds);
            void flameBurntOut(const Fire::Flame& flame, const FlameFuel& fuel);
            // Takes a flame out of everything, and tells it.
            void endFlame(uint32_t id, bool doused);
            void addFlame(Fire::Fuel kind, uint64_t key, const glm::dvec3& at, float height, float radius, float seconds, uint32_t parcel, int reach, bool planted = false,
                          const glm::vec3& size = glm::vec3(0.0f), const glm::vec3& rotation = glm::vec3(0.0f));
            // True if it caught, or was burning already.
            bool canCatch(Fire::Fuel kind, uint64_t key, double now);
            bool igniteSquare(int32_t x, int32_t z, double nearY, uint32_t parcel, int reach);
            bool igniteTree(const Terrain::Trees::Tree& tree, uint32_t parcel, int reach);
            bool ignitePiece(const Building::PlacedObject& piece, uint32_t parcel, int reach);
            // Would fire take this piece? What an axe cannot take down it does not burn (a chest with something in it, a board
            // with notices, a table with a sculpture), nor a village's or a dungeon's own.
            bool pieceBurns(const Building::PlacedObject& piece) const;
            // Sets alight what is at a point: a piece, a tree or the grass, to go reach hops from there (what burns there already
            // gets that reach back). False if nothing there burns.
            bool setAlight(const glm::dvec3& point, int reach);
            // Puts out the flames round a point (within radius along the ground, height above it); how many.
            size_t douseAround(const glm::dvec3& at, float radius, float height);
            void burnGrass(uint64_t square, double until);
            // The herb plants on a square of grass that burnt: a wild one comes back when the grass does, a planted one is gone.
            void burnHerbs(int32_t squareX, int32_t squareZ);
            // Water landing here heals the burnt ground round it (Fire::healedByWater).
            void waterOnBurnt(const glm::dvec3& at);
            // Lava that came down sets alight what it touches.
            void fireFromLava(const Terrain::Edit& edit);
            // A fire spell landing (the shooter's parcels are its to burn), a frost spell landing.
            void spellFire(const Player& shooter, int spell, const glm::dvec3& at);
            void handleIgnite(Player& player, const Net::IgniteMessage& request);
            void handleDouse(Player& player, const Net::DouseMessage& request);
            // A flame's parcel: the area of the parcel at a point, 0 for none.
            uint32_t fireParcel(double x, double z) const;
            // Everything burning in an area, to a player just given it.
            size_t sendFireOf(Player& player, uint32_t area);
            void flushFire();
            // What another server of the cluster says of the fire (Cluster::Type::Fire on the others, FireRequest on the first).
            void applyFire(const Net::FireMessage& message);
            void applyFireRequest(const std::vector<uint8_t>& bytes);
            // Cooking on a campfire and eating (Game/cooking.hpp).
            void handleCook(Player& player, const Net::CookMessage& request);
            void handleEat(Player& player, const Net::EatMessage& request);
            // Ends a potion's effect now (and tells the client).
            void endPotion(Player& player, int potion);
            void drinkPotion(Player& player, Tomulo::Terrain::ItemKind kind);
            void handleHerbPick(Player& player, const Net::HerbPickMessage& request);
            // Every picked herb plant to one client (peer), or one change to everyone (peer null).
            void sendHerbPlants(_ENetPeer* peer);
            void broadcastHerbPlant(int32_t cellX, int32_t cellZ, uint32_t seconds);
            // Plants whose time is up grow back (a few times a minute).
            void regrowHerbs();
            // Farming (Game/farming.hpp): planting a seed from the bag, the planted seeds and what they grew into for a
            // client (after Welcome) or everyone (a change), the bucket's water reaching seeds, the seeds growing (once a
            // second), and a seed a tree or a herb dropped going into the bag.
            void handleFarmPlant(Player& player, const Net::FarmPlantMessage& request);
            void sendFarm(_ENetPeer* peer);
            void broadcastFarm(const Net::FarmMessage::Entry& entry);
            void updateFarm();
            void dropSeed(Player& player, int seed);
            void farmChat(Player& player, const std::string& text);
            double farmCheck = 0.0;
            double herbRegrowCheck = 0.0;
            // Cuts one uncut gem from the bag with the chisel (Game/gems.hpp).
            void handleCutGem(Player& player, const Net::CutGemMessage& request);
            // Each tick: a piece on the fire is cooked when its time is up, or taken off when the cook walked away, the fire is
            // gone or the piece left the bag. Every change is told to everyone (a Cook message, state Cooking, Done or Cancelled).
            void updateCooking(Player& player, const Tomulo::GameObject& object);
            void endCooking(Player& player, uint8_t state);
            Net::CookMessage cookMessage(const Player& player, uint8_t state) const;
            // Casts the fishing rod's float, or reels in (a fish in the bag if it was biting).
            void handleFish(Player& player, const Net::FishMessage& request);
            // A koi in hand put back in the water at point: it becomes a pet that swims there (Net::Species::Koi).
            void releaseKoi(Player& player, const glm::dvec3& point);
            // Tells everyone the cells and behaviours of a table's or statue's block (object id) as they are now.
            void broadcastSculpt(const Building::PlacedObject& object);
            // Gets the player off its seat onto a free spot beside it (where it came from first). Nothing if it is on none.
            void standUp(Player& player, Tomulo::GameObject& body);
            // Free standing space next to the player's spawn bed (false, and the bed forgotten, when it is gone or blocked).
            bool bedSpawn(Player& player, glm::dvec3& feet);
            // Boats: getting in takes the placed boat out of the world (everyone is told) and sits the player in it; getting out
            // puts it back where it floats now and the player on the shore near it (or in the water beside it when there is
            // none). A boat that cannot be put back goes into the player's bag.
            void boardBoat(Player& player, Tomulo::GameObject& body, const Building::PlacedObject& boat, int helmPlace = -1);
            void leaveBoat(Player& player, Tomulo::GameObject& body);
            // Ships at war (servership.cpp): a gunner firing its cannon (World's cannons), the balls' flight and where they
            // land (a boat's hull, a moored boat's, a player, the water or the ground), the hull's damage and its mending, and
            // a boat sinking (its crew in the water, the boat gone for good).
            struct CannonBall {
                uint32_t id = 0;
                uint32_t shooter = 0;
                // The rower of the ship it was fired from (its own hull is not struck).
                uint32_t ship = 0;
                glm::dvec3 position{0.0};
                glm::vec3 velocity{0.0f};
                float damage = 0.0f;
                int attack = 1;
                float age = 0.0f;
                // Fired from inside a parcel: it harms nothing.
                bool peaceful = false;
            };
            std::vector<CannonBall> cannonBalls;
            void handleCannon(Player& player, const Net::CannonRequestMessage& request);
            void stepCannonBalls(float deltaTime);
            // A shot on a boat being rowed (by rower), or on one lying moored (the object): its hull takes damage (and sinks when
            // it has taken all of it); the gunner is told, and so are the crew.
            void hitRowedHull(Player& rower, Player* gunner, float damage);
            void hitMooredHull(const Building::PlacedObject& boat, Player* gunner, float damage);
            // The shot's splinters among those near where it struck (not the one struck straight on: skip).
            void cannonSplash(Player& gunner, const glm::dvec3& at, float damage, int attack, uint32_t skip);
            void sinkBoat(Player& rower, Tomulo::GameObject& body);
            // Hulls mending (World::HullMendAfter): every tick for the boats being rowed.
            void mendHulls(float deltaTime);
            // How much of its hull a moored boat has lost (its text) and setting it; and telling a rower's crew (and the gunner
            // who struck it) how much is left.
            static float boatDamageOf(const Building::PlacedObject& boat);
            void setBoatDamage(uint32_t object, float damage);
            void sendHull(const Player& rower, uint8_t cause, const Player* gunner = nullptr);
            // Moves a passenger to the next free seat of its boat (a ship's: from deck to cannon and on), or tells it there is none.
            void nextSeat(Player& player);
            // Which places of a rower's boat are taken (by its passengers, and a ship's helmsman away from the wheel at one).
            std::vector<bool> takenSeats(const Player& rower) const;
            // Going to a chosen place of a ship (Net::ShipPlaceMessage): its helmsman to a cannon or back to the wheel, its crew
            // to another place, anyone else aboard at that place (of a ship sailing or lying moored).
            void handleShipPlace(Player& player, const Net::ShipPlaceMessage& request);
            // A ship's helmsman going to place (-1 the wheel); false (and told why) when they cannot.
            bool moveHelm(Player& player, int place);
            // Where a boat being rowed is (its own point, where its helmsman sits at the wheel), from its rower's body: the body
            // itself, but for a ship's helmsman gone to a cannon, whose body is there (to be struck there, and to strike from
            // there: Player::helmPlace). The snapshots tell this point (the client draws the helmsman at the cannon).
            glm::dvec3 boatOrigin(const Player& rower, const Tomulo::GameObject& body) const;
            // The hulls of the other boats near the one this player rows (rowed by others and moored: World::rowBoat runs into
            // them), into hulls.
            void boatHullsNear(const Player& rower, const glm::dvec3& origin, std::vector<Tomulo::World::BoatHull>& hulls);
            // A passenger (Player::passengerOf): getting in beside a rower (on the first free seat: World::boatSeat), getting off
            // (onto the shore, as the rower does), and being carried on the seat each tick (counting a longship's crew who pull
            // an oar: Player::boatCrew).
            void boardAsPassenger(Player& player, Tomulo::GameObject& body, Player& rower, int wanted = -1);
            void leavePassenger(Player& player, Tomulo::GameObject& body);
            void carryPassengers();
            // The wind a sloop's sail takes (World::wind), from the storm the players were told of (sentStorm), so that their
            // own boats' prediction has the same.
            glm::vec2 boatWind() const;
            // Off a boat floating with its middle there: onto the nearest dry ground, else shallow water, else the water. Off a
            // flying ship that is not on the water (overSide: how far out from its middle its side is, 0 for any other boat): over
            // its side there at the height of its deck, falling from there.
            void stepOffBoat(Player& player, Tomulo::GameObject& body, const glm::dvec3& middle, float surface, float yaw, float overSide = 0.0f);
            // How far out of its middle one steps off a boat of this kind to go over a flying ship's side (stepOffBoat; 0 for
            // the others), and where what falls from it comes to lie under from: the ground, or the water over it.
            static float overSideOf(Tomulo::World::BoatKind kind);
            float dropLevel(double x, double z, float from) const;
            // Horseback (or on a cow or a pig): getting on one within reach (it leaves the flock and the player sits on its back,
            // its feet where the animal stood), and getting off (it goes back to the flock where it is now, the player
            // down beside it). Nothing if the player rides none.
            void mountAnimal(Player& player, Tomulo::GameObject& body, uint32_t animal);
            // where: off right where the rider is (E), not set down on the ground below a flying mount first.
            void dismount(Player& player, Tomulo::GameObject& body, bool where = false);
            // The World::Mount of what the player rides (Mount::None on foot).
            static Tomulo::World::Mount mountKind(const Player& player);
            void handleTrade(Player& player, const Net::TradeRequestMessage& request);
            void sendTradeState(const Trade& trade, uint32_t playerId, uint8_t event);
            // Ends the trade (the other player is told why), and tells both players.
            void endTrade(uint32_t playerId, uint8_t eventForOther, uint8_t eventForPlayer);
            // Moves the offers if both bags still hold them and have room; false (nothing moved) if not.
            bool executeTrade(Trade& trade);
            bool takeBuildToken(Player& player, double cost = 1.0);
            void reject(Player& player, uint32_t requestId, Building::Result result);
            Net::ObjectAddMessage objectAddMessage(const Building::PlacedObject& object);
            void saveWorld();
            // Everything that changed (world, terrain, parcels), at once: at a stop.
            void saveAll();
            // Saves on another thread what changed: the world, and the terrain if withTerrain. False: not started (the
            // previous one still writes).
            bool startSave(bool withTerrain);
            void joinSave();
            static bool writeAtomic(const std::string& path, const std::string& bytes, std::string& error);
            // A random place on gentle ground for a new player; false if none was found (then the spawn points are used).
            bool randomStart(glm::dvec3& start);
            // A random spot that may do for a start, by the generated columns alone (cheap), and whether one does (the ground
            // read: its tile made). The spots made ready ahead for newcomers (randomStart), kept StartSpotsAhead of them,
            // their tiles asked of the preparing threads.
            bool startCandidate(double& x, double& z);
            bool startFits(double x, double z, glm::dvec3& start);
            void prepareStarts();
            static constexpr size_t StartSpotsAhead = 128;
            std::deque<glm::dvec2> startSpots;
            // An axe hit on a tree: wood for the hit, and the tree falls with the last one.
            void handleChop(Player& player, const Net::ChopRequestMessage& request);
            std::unordered_map<uint64_t, int> chopHits;
            // Axe hits already landed on someone else's wooden piece. Dropped when that piece comes down.
            std::unordered_map<uint32_t, int> woodHits;
            // Wood pieces each player has taken down and not yet put up again, by name and Terrain::pieceSlot: putting one up
            // again gives no Construction xp (else taking a piece down and putting it back up was xp for nothing).
            std::unordered_map<std::string, std::vector<uint32_t>> piecesTakenDown;
            // Trees that lost their ground in an edit fall (sent to everyone, saved with the terrain).
            void fellTrees(const Terrain::Edit& edit);
            // Torches whose floor or wall is gone come down, and the torch goes back to whoever placed it.
            void reclaimLooseTorches(const glm::dvec3* around = nullptr, float radius = 0.0f);
            // Loot chests (owner LootChestOwner) turn up near players, hold random loot, and are cleared away once empty and left behind.
            void updateLootChests(float deltaTime);
            // The generated sites (Terrain::lootChestSite, by cell) already given their chest this run.
            std::unordered_set<uint64_t> lootChestsMade;
            // The same for the chests of the sky islands (by Terrain::SkyIsland::key).
            std::unordered_set<uint64_t> skyChestsMade;
            // The dungeon raids (Chickens::Flock::raidStates): the walls shutting each lair's doorways (object ids, while
            // shut), the dungeons furnished this run (torches, braziers, crates, barrels, chests: owner DungeonOwner, which
            // nobody takes down), and their chests (object ids, filled again with each new raid).
            void updateRaids();
            std::unordered_map<uint64_t, std::vector<uint32_t>> raidGates;
            std::unordered_set<uint64_t> raidFurnished;
            std::unordered_map<uint64_t, std::vector<uint32_t>> raidChests;
            // Each lair's raid chest (Building::RaidChestAsset, by the lair's key), and what each player has waiting in one
            // (by the chest's id and the player's name; not saved: a restart loses what was not taken).
            std::unordered_map<uint64_t, uint32_t> raidRewardChest;
            // The Majestic Owl slain: its raid chest at its arena's edge, found or put there (the rewards wait in it).
            void skyRaidChest(const Tomulo::Chickens::Flock::RaidCleared& cleared);
        // Which dungeon's entrance room each player (by id) was last told of (0: none), and since when it stood outside all.
        std::unordered_map<uint32_t, uint64_t> dungeonToldAt;
            std::map<std::pair<uint32_t, std::string>, Terrain::Inventory> raidRewards;
            // A dungeon's furnishing is worked out a room at a time and put down a piece at a time, FurnishSeconds of each
            // tick (furnishing): all at once, the rock behind every wall looked at and three hundred pieces put down, held
            // the tick a tenth of a second. Its beasts step off what was put down once it is all down.
            struct FurnishPiece {
                size_t room = 0;
                Tomulo::Chickens::DungeonDecor decor;
                const Building::Asset* asset = nullptr;
                bool fits = false;
                float ground = 0.0f;
            };
            struct Furnishing {
                uint64_t key = 0;
                std::vector<Terrain::DungeonRoom> rooms;
                size_t nextRoom = 0;
                std::vector<FurnishPiece> pieces;
                size_t nextPiece = 0;
                int placed = 0;
                double lookedMs = 0.0, putMs = 0.0;
            };
            std::deque<Furnishing> furnishing;
            static constexpr double FurnishSeconds = 0.004;
            void furnishDungeon(uint64_t key);
            void furnishRoom(Furnishing& job);
            void updateFurnishing();
            // Villages (Game/town.hpp) turn up near players, on the plots Terrain::townSite picked. One hamlet per plot.
            void updateTowns(float deltaTime);
            std::unordered_set<uint64_t> townsMade;
            // A new village's pieces go up TownPlaceSeconds of each tick (two thousand at once held the tick up half a second):
            // where each goes, worked out when the village was planned.
            struct TownPiece {
                std::string asset;
                glm::dvec3 position = glm::dvec3(0.0);
                glm::vec3 rotation = glm::vec3(0.0f);
            };
            struct PendingTown {
                std::vector<TownPiece> pieces;
                size_t next = 0;
                int placed = 0;
                int removed = 0;
                glm::dvec3 at = glm::dvec3(0.0);
                std::chrono::steady_clock::time_point started;
                // The tick's time on it: laying it out (the ground levelled), and putting its pieces up (seconds).
                double planSeconds = 0.0;
                double placeSeconds = 0.0;
            };
            static constexpr double TownPlaceSeconds = 0.003;
            std::deque<PendingTown> pendingTowns;
            void sendTreesSync(_ENetPeer* peer);
            // Stores where a player stands in the world (saved with it), so they continue there.
            void rememberPosition(const Player& player, bool markDirty);
            // The health of players who left hurt, by name, so leaving and coming back does not heal (health only comes back by
            // eating). Kept while the server runs.
            std::map<std::string, float> leftHealth;
            void broadcastSnapshot();
            // A player as a snapshot shows it (one of another server's: as its server told).
            Net::EntityState stateOf(const Player& player, const Tomulo::GameObject& object) const;
            Net::ChickenEntry animalEntry(const Tomulo::Chickens::Chicken& chicken) const;
            Net::SpawnMessage spawnMessage(const Player& player);
            // Tells a client of another player (its Spawn, and its kills and cooking if any), once.
            void introduce(Player& viewer, const Player& other);
            void send(_ENetPeer* peer, const std::vector<uint8_t>& bytes, uint8_t channel, bool reliable);
            // One message to many: one packet that they all share (as enet_host_broadcast does), under one lock. With a
            // thousand players a message to everyone was a thousand packets and a thousand times the lock.
            void sendToPeers(const std::vector<_ENetPeer*>& peers, const std::vector<uint8_t>& bytes, uint8_t channel, bool reliable);
            // Many messages to one, under one lock.
            void sendBatch(_ENetPeer* peer, const std::vector<std::vector<uint8_t>>& messages, uint8_t channel, bool reliable);
            void broadcast(const std::vector<uint8_t>& bytes, uint8_t channel, bool reliable);
            // Reliably to the players within Net::ShowRange of a place (what only those who can see it need).
            void sendNear(const glm::dvec3& at, const std::vector<uint8_t>& bytes);
            // To this server's players within range of a point; showNear also to those of the other servers of the cluster.
            void sendWithin(const glm::dvec3& at, float range, const std::vector<uint8_t>& bytes);
            void showNear(const glm::dvec3& at, float range, const std::vector<uint8_t>& bytes);
            void shutdownClients();

            // ---- The cluster (Server/cluster.hpp, servercluster.cpp). ----
            struct ClusterLink {
                int node = -1;
                _ENetPeer* peer = nullptr;
                // This server connects to the ones before it (lower nodes); the later ones connect to it.
                bool outgoing = false;
                // Both sides proved the key.
                bool ready = false;
                Cluster::Nonce nonce{};
                double nextAttempt = 0.0;
                // Its players shown here: their id there -> the proxy's id here.
                std::unordered_map<uint32_t, uint32_t> proxies;
                // Its animals as it last told (Cluster::AnimalsMessage), and as animals for the flock's count.
                std::vector<Net::ChickenEntry> animals;
                std::vector<Tomulo::Chickens::Chicken> animalBodies;
                // The whole world coming from the first server (SyncBegin .. SyncEnd): the uids, voxels and water columns it
                // told of, and the modified voxels and water there were here before.
                bool syncing = false;
                std::unordered_set<uint64_t> syncUids;
                std::unordered_set<Terrain::VoxelIndex> syncVoxels;
                std::unordered_set<Tomulo::Terrain::ColumnIndex> syncWater;
                std::vector<Terrain::VoxelChange> voxelsBefore;
                std::vector<Terrain::WaterChange> waterBefore;
                // Players whose records changed here and are still to be told to it.
                std::set<std::string> pendingNames;
            };
            std::vector<ClusterLink> links;
            std::unordered_map<_ENetPeer*, int> clusterPeers;
            // The first server sent the whole world since this one connected to it (always true on the first server).
            bool worldSynced = false;
            double nextPlayerRecords = 0.0;
            double lastWorldAwayNotice = -1.0e9;
            // Applying what another server sent: not sent on again.
            bool applyingRemote = false;
            bool clustered() const { return !config.clusterAddresses.empty(); }
            // The first server of a cluster, or a server on its own: it runs the world's clock.
            bool worldClock() const { return !clustered() || config.clusterNode == 0; }
            // May this server's players change the world (in touch with the first server, which sent the world)?
            bool worldOpen() const;
            void setupCluster();
            // Each pass of the main loop: links made and kept, and the records of what changed sent.
            void updateCluster(double now);
            void flushJournal(double now, bool allPlayers);
            // With each snapshot: where this server's players and animals are.
            void sendClusterStates();
            void clusterSend(int node, const std::vector<uint8_t>& bytes, bool reliable = true);
            // To every linked server (but one, -1: none).
            void clusterBroadcast(const std::vector<uint8_t>& bytes, bool reliable = true, int except = -1);
            bool handleClusterConnect(_ENetPeer* peer);
            bool handleClusterReceive(_ENetPeer* peer, const uint8_t* data, size_t size);
            bool handleClusterDisconnect(_ENetPeer* peer);
            void clusterLinkUp(ClusterLink& link);
            void clusterLinkDown(ClusterLink& link);
            void handleClusterMessage(ClusterLink& link, const uint8_t* data, size_t size);
            void sendWorld(ClusterLink& link);
            void finishSync(ClusterLink& link);
            Player& addProxy(ClusterLink& link, const Cluster::JoinMessage& join);
            void removeProxy(uint32_t id);
            // The id here of a player of a node (this one's: its own id), 0 if unknown; and the other way round.
            uint32_t localPlayer(int node, uint32_t id) const;
            std::pair<int, uint32_t> globalPlayer(uint32_t id) const;
            // A client message from another server with its players' ids put into this one's (0 for one not known).
            bool remapPlayerIds(int node, std::vector<uint8_t>& bytes) const;
            void applyObjectRecord(uint64_t uid, const std::string& text);
            void applyRemoteTerrain(ClusterLink& link, const std::vector<uint8_t>& bytes);
            // A blow at a player of another server: sent to it (true: sent).
            void sendHit(const Player& victim, const Player* striker, const std::string& by, const glm::dvec3& from, float damage, float throwSpeed, float lift,
                         uint8_t flags, int attack);
            // A ram (or another blow from an animal of this effective attack level) at a player of this server.
            void takeRam(Player& victim, Tomulo::GameObject& body, float damage, const glm::dvec3& from, float throwSpeed, float lift, const std::string& by, int attack);
            // The animals of the other servers (Net::ChickenEntry, as told), and the one with this id (null if none).
            const Net::ChickenEntry* remoteAnimal(uint32_t id, int* node = nullptr) const;
            // A blow at another server's animal, sent to it with the share that lands (as strikeAnimal); the health it takes
            // (nothing past what the animal had left, as last told).
            float hitRemoteAnimal(Player& player, uint32_t animal, const glm::dvec3& from, float damage, int attack, bool arrow);
            void sendAccount(const std::string& name);
            // That the account was deleted: an Account message with the name and no line.
            void sendAccountDeleted(const std::string& name);
            // A world change from a player of a server out of touch with the first one: refused (told why now and then).
            bool refuseWorldChange(Player& player, uint32_t requestId);

            // Land parcels (Game/parcels.hpp, Server/parcelledger.hpp).
            ParcelConfig parcelConfig;
            std::unique_ptr<ParcelLedger> ledger;
            // The world map (Server/mapservice.hpp), made at its first use (the terrain's seed is known by then).
            std::unique_ptr<MapService> maps;
            MapService& mapService();
            std::unique_ptr<Chain::Worker> chainWorker;
            Parcels::Map parcelMap;
            // Why this server keeps no parcels (empty: it does; monsters drop them, and admins give them with /give parcel).
            std::string parcelsOff;
            // Why lots on market stalls can't be bought here (empty: they can).
            std::string marketOff;
            // Sales in the ledger looked at so far, and when to do it all again (steady seconds).
            size_t salesApplied = 0;
            double nextMarketPass = 0.0;
            // The last virtual DAA score the chain told, and when (steady seconds).
            uint64_t chainDaa = 0;
            double chainDaaAt = -1.0e9;
            double nextDaaAsk = 0.0;
            double nextParcelExpire = 0.0;
            // Coins bought in the wallet while they were sold (ParcelLedger::coinGrants, 1.8.0 and before) go into the buyer's
            // purse once (it always has room) when they join; the world file remembers which payments' coins were given
            // (PlacedObjects::coinsDelivered), with the bag.
            void deliverCoins(Player& player);
            void setupParcels();
            void sendParcelOffer(Player& player);
            void sendOwnedParcels(const Player& player);
            void sendParcelStatus(const Player& player, const Net::ParcelStatusMessage& status);
            void sendParcelStatus(const Player& player, uint8_t state, const std::string& text, uint32_t invoice = 0);
            void broadcastParcels(const std::vector<Parcels::Parcel>& changed, bool full);
            // Parcel requests at most once a second per player.
            bool parcelRequestAllowed(Player& player);
            void handleWalletLink(Player& player, const Net::WalletLinkMessage& message);
            // The KAS wallet by age (Net::WalletAllowed, WalletNeedsBirth, WalletUnder18), from the account's date of birth and
            // today: every wallet request (link, buy, claim) is refused unless allowed. Without accounts: allowed (no dates).
            uint8_t walletAge(const Player& player) const;
            void handleBirthDate(Player& player, const Net::BirthDateMessage& message);
            void handleKeyRequest(_ENetPeer* peer);
            void handleParcelClaim(Player& player, const Net::ParcelClaimMessage& message);
            void handleParcelActivate(Player& player, const Net::ParcelActivateMessage& message);
            // Chain answers in, questions out, players told; called from the main loop.
            void updateParcels();
            Player* findPlayerByName(const std::string& name);

            // Admin commands: chat lines starting with '/' (never passed on to anyone), for accounts flagged admin.
            void handleCommand(Player& player, const std::string& text);
            // A line only this player sees, from "Server".
            void tellPlayer(const Player& player, const std::string& text);
            // A connected player by name, any capitals (not a bot), or null.
            Player* findOnline(const std::string& name);

            // Moderation (Server/servermoderation.cpp): mutes (kept on the account), reports (reports.txt) and the chat filter.
            // Players may report someone once in ReportSeconds, at most ReportsPerHour times an hour, and the same player once
            // in ReportSameSeconds.
            static constexpr double ReportSeconds = 60.0;
            static constexpr int ReportsPerHour = 6;
            static constexpr double ReportSameSeconds = 600.0;
            // What a player said is kept this long after they leave, for a report on them.
            static constexpr double LeftChatSeconds = 1800.0;
            ChatFilter chatFilter;
            std::string reportsPath;
            // The last report's number (0: not read from the file yet, -1: the file has none).
            long reportNumber = 0;
            struct LeftChatter {
                double leftAt = 0.0;
                std::string name;
                glm::dvec3 position = glm::dvec3(0.0);
                std::deque<SaidLine> lines;
            };
            // Players who left lately, by lower-case name.
            std::map<std::string, LeftChatter> leftChat;
            // By the reporter's lower-case name: the steady clock seconds of their reports in the last hour, and of their last
            // report on each player.
            std::map<std::string, std::deque<double>> reportTimes;
            std::map<std::pair<std::string, std::string>, double> reportedPairs;
            void loadModeration();
            // Reads the filter's file again if it changed.
            void updateModeration();
            // A chat line before it goes out: false if it does not (muted, or blocked; the player is told), else text may come back
            // masked. Remembers it for reports either way.
            bool moderateChat(Player& player, std::string& text);
            void rememberChat(Player& player, const std::string& text, const char* how);
            // A leaving player's lines are kept a while, and are theirs again if they come back meanwhile.
            void keepLeftChat(const Player& player);
            void takeLeftChat(Player& player);
            // /report (everyone's) and /mute, /unmute, /mutes, /reports, /filter (admins'): true if the command was one of them.
            bool handleModerationCommand(Player& player, const std::string& command, const std::vector<std::string>& args);
            void handleReport(Player& player, const std::vector<std::string>& args);
            void listReports(Player& player, const std::vector<std::string>& args);
            void handleFilterCommand(Player& player, const std::vector<std::string>& args);
            // A name for a new account that the filter allows (logged if not).
            bool nameAllowed(const std::string& name);

            // Deleting an account and everything kept of it (Server/servermoderation.cpp): the player's own /deleteaccount, or an
            // admin's /deleteaccount <player>. deleteAccount does it on this server: the account (Accounts::remove, which takes the
            // name off everyone's friends and blocked lists too), the player sent away if on here, the world's record of them and
            // their pieces made nobody's (PlacedObjects::forgetPlayer), their tagged animals let go, their explored map, their land
            // parcels, linked wallet addresses and payments being checked (ParcelLedger::forget, on the server that keeps them), the
            // reports they made (their name and place in them; reports others made about them stay, the admins' record), and what
            // is held of them while the server runs. tellCluster: the other servers do the same (an Account message with no line).
            // What stays: the server's log for its days (HIILI_LOG_DAYS), and versions of the Continuum world already stored on
            // Walrus (the next one no longer names them).
            void deleteAccount(const std::string& name, bool tellCluster);
            void handleDeleteAccount(Player& player, const std::vector<std::string>& args);
            // In the reports file: the reports name made have their name and place replaced (the report itself stays).
            void forgetReporter(const std::string& name);

            // Friends, blocks and private messages (Server/serverfriends.cpp). The lists are kept on the account (so they go to
            // the other servers of a cluster with its line); a private message goes to the player wherever in the world, on
            // whichever server, and through the chat filter first. A blocked player's private messages, chat, and making one a
            // friend do not reach the one who blocked them, and to them that one is not online.
            // Every player of the world on this server and those of the others (not bots), by lower-case name: their id here.
            std::unordered_map<std::string, uint32_t> onlineByName;
            // Who was told who made them a friend lately (lower-case "from to"), the steady clock seconds then: told again
            // only after FriendNoticeSeconds, so adding and removing someone over and over does not spam them.
            static constexpr double FriendNoticeSeconds = 600.0;
            std::unordered_map<std::string, double> friendNotices;
            // /friend, /friends, /block, /unblock, /blocked, /msg (/w, /tell) and /r: true if the command was one of them.
            bool handleFriendCommand(Player& player, const std::string& command, const std::vector<std::string>& args);

            // Continuum (Server/servercontinuum.cpp, Game/continuum.hpp): the admins' /continuum pond|load|roll|clear builds a
            // world made by another game here with Hiili's pieces. The text of the world last built (for /continuum roll; not saved).
            std::string continuumText;
            void handleContinuumCommand(Player& player, const std::vector<std::string>& args);
            // The admins' /continuum pond|load: the world read on the loader's thread, then built here (buildContinuum); the
            // ground it changed (ponds, boulders), kept to put back with /continuum clear (not saved: after a restart the ground
            // stays as it is).
            ContinuumLoader continuumLoader;
            std::vector<Terrain::Edit> continuumEarth;
            // Each water built (a pond, or ponds joined): where (its plan's earthworks round ox, oz) and its level, for
            // /continuum ponds (how deep it stands) and /continuum clear (its water taken away before the ground goes back).
            struct ContinuumWater {
                double ox = 0.0, oz = 0.0;
                Continuum::Plan shape;
                std::vector<size_t> water;
                float level = 0.0f;
            };
            std::vector<ContinuumWater> continuumWaters;
            void buildContinuum(const ContinuumLoader::Done& done);
            // The admins' /continuum run: an encounter (Game/continuumencounter.hpp) fought round where the admin stood, one
            // wave at a time (at most RunWaveFoes of it at once, scaled), the next RunPauseSeconds after the last is dead,
            // the boss last (stragglers brought round: RunStraySeconds). A wave not beaten in RunWaveSeconds runs off and the next comes; with nobody alive within
            // RunReach for RunLostSeconds the run is lost. One at a time; not saved.
            struct ContinuumRun {
                bool on = false;
                // Its foes' number (Chicken::encounter), new for every run.
                uint32_t key = 0;
                Continuum::Encounter encounter;
                std::string admin;
                glm::dvec3 at = glm::dvec3(0.0);
                // The wave on (or next), its foes, when it came, when the next one comes (steady seconds; 0: none waiting),
                // since when nobody has been there (negative: someone is), and when it was last looked at.
                size_t wave = 0;
                std::vector<uint32_t> foes;
                double waveStarted = 0.0, nextWaveAt = 0.0, emptySince = -1.0, lastLook = 0.0;
                // When each foe was last within RunNear of a living player (steady seconds).
                std::map<uint32_t, double> lastNear;
            };
            static constexpr int RunWaveFoes = 40;
            static constexpr double RunPauseSeconds = 6.0;
            static constexpr double RunWaveSeconds = 300.0;
            static constexpr double RunReach = 90.0;
            static constexpr double RunLostSeconds = 30.0;
            // A foe that has not come within RunNear of anyone alive there for RunStraySeconds (stuck behind something, lost)
            // is brought round to RunNear of the nearest one, so a wave never waits on it.
            static constexpr double RunNear = 10.0;
            static constexpr double RunStraySeconds = 20.0;
            ContinuumRun continuumRun;
            // The shared place (servershared.cpp): the line to the relay, the place joined, the counter of what was sent, this
            // server's key, the visitors shown here (address -> their stand-in, a player of no server of the cluster:
            // SharedVisitorNode), and where this server's players there were last said to be (player id -> place and spot).
            static constexpr int SharedVisitorNode = 1000;
            struct SharedVisitor {
                uint32_t id = 0;
                glm::dvec3 target = glm::dvec3(0.0);
                double hopUntil = 0.0;
            };
            struct SharedMine {
                std::string place;
                double x = 0.0, y = 0.0, sentAt = 0.0;
            };
            SharedPlace::Link sharedLink;
            std::string sharedRef;
            uint64_t sharedN = 0;
            uint32_t sharedUps = 0;
            std::string sharedSeed;
            std::map<std::string, SharedVisitor> sharedVisitors;
            std::map<uint32_t, SharedMine> sharedMine;
            void stepSharedPlace(float deltaTime);
            void sharedSend(const std::string& body);
            void sharedEnd();
            uint32_t continuumRuns = 0;
            void startContinuumRun(const ContinuumLoader::Done& done);
            void stepContinuumRun();
            void continuumWave();
            void endContinuumRun(const std::string& said);
            void tellContinuumRun(const std::string& text);
            // Hiili as one Continuum world (Game/continuumworld.hpp): every item kind and every statue standing in the world,
            // stored on Walrus (testnet) by the publisher's thread when an admin asks (/continuum publish), or every
            // continuumUpdateMinutes when that is set (stepContinuum); who asked is told how it went; everyone's
            // /continuum world tells the latest walrus: reference.
            ContinuumPublisher continuumPublisher;
            double continuumNextUpdate = 0.0;
            // The key of statue owners' pseudonymous handles (continuum.secret next to the world file, made on first use).
            std::string continuumSecret;
            const std::string& continuumKey();
            void startContinuumUpdate(const std::string& askedBy);
            void handleContinuumWorld(Player& player, const std::vector<std::string>& args);
            void stepContinuum();
            // A player came to this server, or one of another server's is shown here (proxy); one left. Their friends here are
            // told (their lists show who is online), and one of this server's gets its lists.
            void friendJoined(Player& player);
            void friendLeft(const Player& player);
            // Sends the player its friends (who of them is online) and the players it blocked.
            void sendFriends(const Player& player);
            // Sends the lists again to this server's players that have name as a friend (it came, went, or blocked someone).
            void refreshFriendsOf(const std::string& name);
            // A player of the world by name (any capitals; here or on another server), or null.
            const Player* worldPlayer(const std::string& name) const;
            // Has name blocked other? From the player's own lists if it plays here, else from the account.
            bool hasBlocked(const std::string& name, const std::string& other) const;
            void sendWhisper(Player& from, const std::string& to, std::string text);
            // A Tell from another server for a player of this one's.
            void handleTell(const Cluster::TellMessage& tell);
            // A chat line said near a point on another server (a Near): to the players near it here who have not blocked the speaker.
            void sendChatWithin(const glm::dvec3& at, float range, const std::vector<uint8_t>& bytes);
            // Moves a player there at once (off any seat or boat); the client jumps there with the next snapshot.
            void teleport(Player& player, Tomulo::GameObject& body, const glm::dvec3& to);
            // Tells the player why and disconnects it.
            void kick(Player& player, uint32_t reason, const std::string& why);
            // The parcel of someone other than the player that a point (with some reach) is in, or null.
            const Parcels::Parcel* foreignParcel(const Player& player, const glm::dvec3& point, float reach = 0.0f) const;
    };
}
