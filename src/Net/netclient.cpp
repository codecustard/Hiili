#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif
#include <fstream>
#include <enet/enet.h>

#include "netclient.hpp"
#include "Game/sorcery.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace Tomulo {
    namespace {
        // Sitting (1) or lying (2) from a snapshot's flags (Building::SeatPose), 0 standing.
        uint8_t poseOf(uint8_t flags) {
            return (flags & Net::EntityState::Lying) != 0 ? 2 : (flags & Net::EntityState::Seated) != 0 ? 1 : 0;
        }
        // The wood of the boat being rowed, -1 for none.
        int boatOf(const Net::EntityState& state) {
            return (state.flags & Net::EntityState::Boat) != 0 ? Tomulo::World::boatWoodOf(state.boatWood) : -1;
        }
        // Its kind and its crew pulling (World::packBoat), 0 for none.
        uint8_t boatKindOf(const Net::EntityState& state) {
            return (state.flags & Net::EntityState::Boat) != 0 ? static_cast<uint8_t>(Tomulo::World::boatKindOfPacked(state.boatWood)) : 0;
        }
        int boatCrewOf(const Net::EntityState& state) {
            return (state.flags & Net::EntityState::Boat) != 0 ? Tomulo::World::boatCrewOf(state.boatWood) : 0;
        }
    }
    NetClient::NetClient() {
        Net::initialize();
    }
    NetClient::~NetClient() {
        disconnect();
        destroyHost();
        Net::shutdown();
    }
    void NetClient::destroyHost() {
        session.stop();
        sessionBroken = false;
        if (host != nullptr) {
            enet_host_destroy(host);
            host = nullptr;
            peer = nullptr;
        }
    }
    void NetClient::sendNow(const uint8_t* data, size_t size, uint8_t channel, bool reliable) {
        // (Unreliable ones too big for a datagram go in unreliable pieces: ENet would send them reliably, and the server would
        // open them as reliable ones.)
        const uint32_t flags = reliable ? ENET_PACKET_FLAG_RELIABLE : ENET_PACKET_FLAG_UNRELIABLE_FRAGMENT;
        ENetPacket* packet;
        if (session.active()) {
            packet = enet_packet_create(nullptr, Net::Session::sealedSize(size, reliable), flags);
            if (packet == nullptr) {
                return;
            }
            if (!session.seal(data, size, channel, reliable, packet->data)) {
                enet_packet_destroy(packet);
                return;
            }
        } else {
            packet = enet_packet_create(data, size, flags);
        }
        if (enet_peer_send(peer, channel, packet) != 0) {
            enet_packet_destroy(packet);
        }
    }
    bool NetClient::openPacket(const uint8_t* data, size_t size, uint8_t channel, bool reliable, std::vector<uint8_t>& out) {
        if (session.active()) {
            if (session.open(data, size, channel, reliable, out)) {
                return true;
            }
            sessionBroken = sessionBroken || reliable;
            return false;
        }
        out.assign(data, data + size);
        return true;
    }
    void NetClient::breakOff() {
        disconnectReason = "a message from the server was changed on the way";
        if (verbose) std::cout << "Disconnected from server: " << disconnectReason << std::endl;
        entities.clear();
        incoming.clear();
        outgoing.clear();
        leaveNow();
    }
    bool NetClient::checkServerKey(const std::string& server) const {
        if (knownServers.empty()) {
            return true;
        }
        const std::string hex = Net::keyToHex(serverKey);
        std::ifstream in(knownServers);
        std::string address, remembered;
        while (in >> address >> remembered) {
            if (address == server) {
                return remembered == hex;
            }
        }
        in.close();
        // The first visit: from now on it has to be this key.
        std::ofstream out(knownServers, std::ios::app);
        out << server << " " << hex << "\n";
        return true;
    }
    std::string NetClient::takeServerVersion(const Net::ServerVersionMessage& message) {
        serverProtocol = message.protocol;
        serverVersion = message.version.empty() ? std::string("?") : message.version;
        if (message.protocol == Net::ProtocolVersion) {
            return std::string();
        }
        // (No ": " in these: the login screen shows what comes after the last one.)
        const std::string ours = Net::gameVersion();
        if (message.protocol > Net::ProtocolVersion) {
            return "Your Hiili " + ours + " is out of date, the server runs " + serverVersion + ". Download the new one from " + Net::DownloadUrl;
        }
        // (Two lines of the login screen at most.)
        return "The server runs an older Hiili " + serverVersion + " and has to be updated";
    }
    void NetClient::leaveNow() {
        if (peer != nullptr && host != nullptr) {
            enet_peer_disconnect_now(peer, 0);
            enet_host_flush(host);
        }
        destroyHost();
        connected = false;
    }
    const std::string& NetClient::getServerVersion() const {
        return serverVersion;
    }
    uint16_t NetClient::getServerProtocol() const {
        return serverProtocol;
    }
    bool NetClient::needsUpdate() const {
        return serverProtocol > Net::ProtocolVersion;
    }
    void NetClient::connect(const std::string& hostName, uint16_t port, const std::string& name, const std::string& password, bool registerAccount, uint32_t birth,
                            double timeoutSeconds) {
        serverVersion.clear();
        serverProtocol = 0;
        ENetAddress serverAddress;
        if (enet_address_set_host(&serverAddress, hostName.c_str()) != 0) {
            throw std::runtime_error("Unknown server host: " + hostName);
        }
        serverAddress.port = port;

        // For a server on this machine bind the client socket to loopback too: nothing listens on
        // the network interfaces, so no firewall prompt.
        const uint8_t* octets = reinterpret_cast<const uint8_t*>(&serverAddress.host);
        ENetAddress localAddress;
        ENetAddress* bindAddress = nullptr;
        if (octets[0] == 127) {
            localAddress.host = serverAddress.host;
            localAddress.port = 0;
            bindAddress = &localAddress;
        }
        host = enet_host_create(bindAddress, 1, Net::ChannelCount, 0, 0);
        if (host == nullptr) {
            throw std::runtime_error("Failed to create the network client!");
        }
        peer = enet_host_connect(host, &serverAddress, Net::ChannelCount, 0);
        if (peer == nullptr) {
            destroyHost();
            throw std::runtime_error("No free peer for the connection!");
        }

        if (verbose) std::cout << "Connecting to " << hostName << ":" << port << " as " << name << "..." << std::endl;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(timeoutSeconds);
        bool helloSent = false;
        while (!welcomed && std::chrono::steady_clock::now() < deadline) {
            ENetEvent event;
            if (enet_host_service(host, &event, 50) <= 0) {
                continue;
            }
            if (event.type == ENET_EVENT_TYPE_CONNECT) {
                connected = true;
                send(Net::encodeKeyRequest(), Net::ReliableChannel, true);
            } else if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                // What the server runs comes before its key: of another protocol, it is told nothing (an older server says nothing).
                Net::ServerVersionMessage version;
                if (!helloSent && Net::decode(event.packet->data, event.packet->dataLength, version)) {
                    enet_packet_destroy(event.packet);
                    const std::string refusal = takeServerVersion(version);
                    if (!refusal.empty()) {
                        leaveNow();
                        throw std::runtime_error(refusal);
                    }
                    continue;
                }
                // The hello waits for the server's key: nothing secret goes out before it can be sealed.
                Net::ServerKeyMessage key;
                if (!helloSent && Net::decode(event.packet->data, event.packet->dataLength, key)) {
                    enet_packet_destroy(event.packet);
                    std::copy(key.publicKey.begin(), key.publicKey.end(), serverKey.begin());
                    std::copy(key.challenge.begin(), key.challenge.end(), serverChallenge.begin());
                    std::copy(key.ephemeral.begin(), key.ephemeral.end(), serverEphemeral.begin());
                    if (!checkServerKey(hostName + ":" + std::to_string(port))) {
                        enet_peer_reset(peer);
                        destroyHost();
                        connected = false;
                        throw std::runtime_error("Server key changed, password not sent. See " + knownServers);
                    }
                    Net::HelloMessage hello;
                    hello.name = name;
                    Net::SessionKeys keys;
                    hello.sealed = Net::sealHello(serverKey, serverEphemeral, serverChallenge, password, registerAccount ? birth : 0, keys);
                    hello.registerAccount = registerAccount;
                    hello.terms = Net::TermsVersion;
                    if (hello.sealed.empty()) {
                        enet_peer_reset(peer);
                        destroyHost();
                        connected = false;
                        throw std::runtime_error("Could not protect the password on this computer");
                    }
                    // The Hello itself goes as it is (the server makes the keys from it), all after it sealed.
                    send(Net::encode(hello), Net::ReliableChannel, true);
                    session.start(keys, false);
                    keys = Net::SessionKeys();
                    helloSent = true;
                    continue;
                }
                const bool good = openPacket(event.packet->data, event.packet->dataLength, event.channelID, (event.packet->flags & ENET_PACKET_FLAG_RELIABLE) != 0, opened);
                enet_packet_destroy(event.packet);
                if (sessionBroken) {
                    breakOff();
                    throw std::runtime_error("Could not connect: " + disconnectReason);
                }
                if (good) {
                    handlePacket(opened.data(), opened.size());
                }
            } else if (event.type == ENET_EVENT_TYPE_DISCONNECT) {
                connected = false;
                std::string reason = Net::disconnectReasonText(event.data);
                destroyHost();
                throw std::runtime_error("Server refused the connection: " + reason);
            }
        }
        if (!welcomed) {
            enet_peer_reset(peer);
            destroyHost();
            connected = false;
            throw std::runtime_error("Could not connect to " + hostName + ":" + std::to_string(port) + " (timed out)");
        }
        if (verbose) std::cout << "Connected, player id " << playerId << ", server tick rate " << tickRate << " Hz, others drawn "
                  << static_cast<int>(interpolationDelay * 1000.0 + 0.5) << " ms behind" << std::endl;
    }
    bool NetClient::resetPassword(const std::string& hostName, uint16_t port, const std::string& name, uint32_t code, const std::string& newPassword,
                                  std::string& message) {
        serverVersion.clear();
        serverProtocol = 0;
        ENetAddress serverAddress;
        if (enet_address_set_host(&serverAddress, hostName.c_str()) != 0) {
            message = "Unknown server host: " + hostName;
            return false;
        }
        serverAddress.port = port;
        const uint8_t* octets = reinterpret_cast<const uint8_t*>(&serverAddress.host);
        ENetAddress localAddress;
        ENetAddress* bindAddress = nullptr;
        if (octets[0] == 127) {
            localAddress.host = serverAddress.host;
            localAddress.port = 0;
            bindAddress = &localAddress;
        }
        host = enet_host_create(bindAddress, 1, Net::ChannelCount, 0, 0);
        if (host == nullptr) {
            message = "Failed to create the network client";
            return false;
        }
        peer = enet_host_connect(host, &serverAddress, Net::ChannelCount, 0);
        if (peer == nullptr) {
            destroyHost();
            message = "No free peer for the connection";
            return false;
        }
        bool asked = false;
        bool ok = false;
        message = "Could not reach " + hostName + ":" + std::to_string(port);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < deadline) {
            ENetEvent event;
            if (enet_host_service(host, &event, 50) <= 0) {
                continue;
            }
            if (event.type == ENET_EVENT_TYPE_CONNECT) {
                connected = true;
                send(Net::encodeKeyRequest(), Net::ReliableChannel, true);
            } else if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                Net::ServerKeyMessage key;
                Net::ResetResultMessage result;
                Net::ServerVersionMessage version;
                if (!asked && Net::decode(event.packet->data, event.packet->dataLength, version)) {
                    const std::string refusal = takeServerVersion(version);
                    enet_packet_destroy(event.packet);
                    if (!refusal.empty()) {
                        message = refusal;
                        break;
                    }
                    continue;
                }
                if (!asked && Net::decode(event.packet->data, event.packet->dataLength, key)) {
                    std::copy(key.publicKey.begin(), key.publicKey.end(), serverKey.begin());
                    std::copy(key.challenge.begin(), key.challenge.end(), serverChallenge.begin());
                    if (!checkServerKey(hostName + ":" + std::to_string(port))) {
                        message = "Server key changed, nothing sent. See " + knownServers;
                        enet_packet_destroy(event.packet);
                        break;
                    }
                    Net::ResetPasswordMessage ask;
                    ask.name = name;
                    if (code != 0 || !newPassword.empty()) {
                        ask.sealed = Net::sealCredentials(serverKey, serverChallenge, newPassword, code);
                        if (ask.sealed.empty()) {
                            message = "Could not protect the password on this computer";
                            enet_packet_destroy(event.packet);
                            break;
                        }
                    }
                    send(Net::encode(ask), Net::ReliableChannel, true);
                    asked = true;
                } else if (asked && Net::decode(event.packet->data, event.packet->dataLength, result)) {
                    switch (result.status) {
                        case Net::ResetCodeSent:
                            message = "If that account has an e-mail address, a code was sent to it. Type the code and a new password";
                            ok = true;
                            break;
                        case Net::ResetMailOff:
                            message = "This server sends no e-mail: ask an admin to reset it (/passwd)";
                            break;
                        case Net::ResetWait:
                            message = "Too many tries: wait a minute";
                            break;
                        case Net::ResetChanged:
                            message = "Password changed. Log in with it";
                            ok = true;
                            break;
                        case Net::ResetBadCode:
                            message = "That code is wrong or has expired";
                            break;
                        case Net::ResetBadPassword:
                            message = "Password: 4 or more characters";
                            break;
                        default:
                            message = "Unknown answer from the server";
                    }
                    enet_packet_destroy(event.packet);
                    break;
                }
                enet_packet_destroy(event.packet);
            } else if (event.type == ENET_EVENT_TYPE_DISCONNECT) {
                connected = false;
                message = std::string("Server refused: ") + Net::disconnectReasonText(event.data);
                break;
            }
        }
        if (peer != nullptr && host != nullptr) {
            enet_peer_disconnect_now(peer, 0);
            enet_host_flush(host);
        }
        destroyHost();
        connected = false;
        return ok;
    }
    void NetClient::service() {
        if (host == nullptr) {
            return;
        }
        flushDelayed();
        ENetEvent event;
        while (host != nullptr && enet_host_service(host, &event, 0) > 0) {
            if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                const bool reliable = (event.packet->flags & ENET_PACKET_FLAG_RELIABLE) != 0;
                const bool good = openPacket(event.packet->data, event.packet->dataLength, event.channelID, reliable, opened);
                enet_packet_destroy(event.packet);
                if (sessionBroken) {
                    breakOff();
                    break;
                }
                if (!good) {
                    continue;
                }
                lastHeard = now();
                if (simulating()) {
                    std::uniform_real_distribution<double> percent(0.0, 100.0);
                    if (reliable || percent(random) >= simulatedLoss) {
                        DelayedPacket packet;
                        packet.due = delay(lastIncomingDue);
                        packet.data = opened;
                        incoming.push_back(std::move(packet));
                    }
                } else {
                    handlePacket(opened.data(), opened.size());
                }
            } else if (event.type == ENET_EVENT_TYPE_DISCONNECT) {
                connected = false;
                disconnectReason = Net::disconnectReasonText(event.data);
                if (verbose) std::cout << "Disconnected from server: " << disconnectReason << std::endl;
                entities.clear();
                incoming.clear();
                outgoing.clear();
                destroyHost();
            }
        }
        flushDelayed();
    }
    bool NetClient::simulating() const {
        return welcomed && (simulatedOneWay > 0.0 || simulatedJitter > 0.0 || simulatedLoss > 0.0);
    }
    double NetClient::now() const {
        static const auto start = std::chrono::steady_clock::now();
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    }
    double NetClient::delay(double& lastDue) {
        // Never earlier than the previous packet in the same direction, so jitter can't reorder.
        std::uniform_real_distribution<double> jitter(0.0, simulatedJitter);
        double due = std::max(lastDue, now() + simulatedOneWay + jitter(random));
        lastDue = due;
        return due;
    }
    void NetClient::flushDelayed() {
        double time = now();
        bool sent = false;
        while (!outgoing.empty() && outgoing.front().due <= time && peer != nullptr) {
            DelayedPacket& packet = outgoing.front();
            sendNow(packet.data.data(), packet.data.size(), packet.channel, packet.reliable);
            outgoing.pop_front();
            sent = true;
        }
        if (sent && host != nullptr) {
            enet_host_flush(host);
        }
        while (!incoming.empty() && incoming.front().due <= time && host != nullptr) {
            DelayedPacket packet = std::move(incoming.front());
            incoming.pop_front();
            handlePacket(packet.data.data(), packet.data.size());
        }
    }
    void NetClient::simulateNetwork(double roundTripMs, double jitterMs, double lossPercent) {
        simulatedOneWay = std::max(0.0, roundTripMs) / 2000.0;
        simulatedJitter = std::max(0.0, jitterMs) / 1000.0;
        simulatedLoss = std::min(100.0, std::max(0.0, lossPercent));
    }
    void NetClient::setVerbose(bool on) {
        verbose = on;
    }
    double NetClient::getSimulatedLatencyMs() const {
        return simulatedOneWay * 2000.0;
    }
    void NetClient::handlePacket(const uint8_t* data, size_t size) {
        switch (static_cast<Net::MessageType>(Net::peekType(data, size))) {
            case Net::MessageType::Welcome: {
                Net::WelcomeMessage message;
                if (Net::decode(data, size, message)) {
                    playerId = message.playerId;
                    tickRate = message.tickRate;
                    terrainSeed = message.terrainSeed;
                    hasLook = message.hasLook;
                    interpolationDelay = std::max(MinInterpolationDelay, 2.0 * message.snapshotInterval / tickRate);
                    welcomed = true;
                    lastHeard = now();
                }
                break;
            }
            case Net::MessageType::Spawn: {
                Net::SpawnMessage message;
                if (Net::decode(data, size, message)) {
                    RemoteEntity& entity = entities[message.id];
                    entity.id = message.id;
                    entity.name = message.name;
                    entity.look = message.look;
                    entity.spawnTransform = message.transform;
                    entity.history.clear();
                    if (verbose) std::cout << "Player joined: " << message.name << " (id " << message.id << ")" << (message.id == playerId ? ", that's us" : "") << std::endl;
                }
                break;
            }
            case Net::MessageType::Appearance: {
                Net::AppearanceMessage message;
                if (Net::decode(data, size, message)) {
                    auto it = entities.find(message.id);
                    if (it != entities.end()) {
                        it->second.look = message.look;
                    }
                }
                break;
            }
            case Net::MessageType::Despawn: {
                Net::DespawnMessage message;
                if (Net::decode(data, size, message)) {
                    auto it = entities.find(message.id);
                    if (it != entities.end()) {
                        if (verbose) std::cout << "Player left: " << it->second.name << " (id " << message.id << ")" << std::endl;
                        entities.erase(it);
                    }
                }
                break;
            }
            case Net::MessageType::Snapshot: {
                Net::SnapshotMessage message;
                if (!Net::decode(data, size, message, &snapshotHistory) || (lastSnapshotTick != 0 && message.tick <= lastSnapshotTick)) {
                    break;
                }
                lastSnapshotTick = message.tick;
                // What it told of the others, for the changes the next ones tell; acked only when all of it was read (one
                // told from what this client lacks waits for the server to give up that base and send it whole).
                snapshotHistory.store(message.tick, message.players, message.animals, message.entities[0].transform.position);
                if (message.missingBases == 0) {
                    snapshotAck = message.tick;
                }
                snapshotCount++;
                double time = message.tick / tickRate;
                // Follow the server clock: jump on big differences, otherwise ease towards it.
                if (!clockValid || std::fabs(time - serverTime) > 0.25) {
                    serverTime = time;
                    clockValid = true;
                } else {
                    serverTime += (time - serverTime) * 0.05;
                }
                for (const Net::EntityState& state : message.entities) {
                    if (state.id == playerId) {
                        ownStateFresh = true;
                        ownInputAck = state.inputAck;
                        ownTransform = state.transform;
                        ownVerticalSpeed = state.verticalSpeed;
                        ownPush = glm::vec3(state.pushX, 0.0f, state.pushZ);
                        ownPoseState = poseOf(state.flags);
                        ownBoatState = boatOf(state);
                        ownBoatKindState = boatKindOf(state);
                        ownBoatCrewState = boatCrewOf(state);
                        ownHelmState = (state.flags & Net::EntityState::Boat) != 0 ? state.helm : 0;
                        ownPassengerState = (state.flags & Net::EntityState::Passenger) != 0;
                        ownMountState = state.mount;
                        ownMountHeadState = state.mountHead;
                        ownMountTailState = state.mountTail;
                        ownMountWingsState = state.mountWings;
                        ownMountShinyState = state.mountShiny;
                    }
                    auto it = entities.find(state.id);
                    if (it == entities.end()) {
                        continue;
                    }
                    RemoteEntity& entity = it->second;
                    // Drawn as far behind as its snapshots come apart (the far ones less often), and a little more; easing
                    // towards that, quickly when it has to go further back.
                    if (entity.inRange && !entity.history.empty()) {
                        // (An idle one is told of every few snapshots; the gap after standing still is no sign of slow snapshots, and
                        // would keep it drawn late when it sets off.)
                        const bool wasIdle = entity.history.size() >= 2 && entity.history.back().second.position == entity.history[entity.history.size() - 2].second.position;
                        const double gap = wasIdle ? 0.0 : time - entity.history.back().first;
                        const double wanted = std::max(interpolationDelay, gap + 0.5 * interpolationDelay);
                        entity.delay += (wanted - entity.delay) * (wanted > entity.delay ? 0.5 : 0.05);
                    } else {
                        entity.delay = interpolationDelay;
                    }
                    entity.inRange = true;
                    entity.lastSeen = time;
                    if (state.held != entity.held && state.id != playerId) {
                        WorldEvent event;
                        event.type = WorldEvent::Type::Held;
                        event.held.id = state.id;
                        event.held.kind = state.held;
                        worldEvents.push_back(event);
                    }
                    entity.held = state.held;
                    it->second.crouched = (state.flags & Net::EntityState::Crouched) != 0;
                    {
                        const bool rolling = (state.flags & Net::EntityState::Rolling) != 0, leaping = (state.flags & Net::EntityState::Leaping) != 0;
                        it->second.quickMove = rolling && leaping ? Tomulo::PlayerInput::Slide : rolling ? Tomulo::PlayerInput::Roll : leaping ? Tomulo::PlayerInput::Leap : 0;
                    }
                    it->second.pose = poseOf(state.flags);
                    it->second.boat = boatOf(state);
                    it->second.boatKind = boatKindOf(state);
                    it->second.boatCrew = boatCrewOf(state);
                    it->second.helm = (state.flags & Net::EntityState::Boat) != 0 ? state.helm : 0;
                    it->second.hull = state.hull;
                    it->second.passenger = (state.flags & Net::EntityState::Passenger) != 0;
                    it->second.mount = state.mount;
                    it->second.mountHead = state.mountHead;
                    it->second.mountTail = state.mountTail;
                    it->second.mountWings = state.mountWings;
                    it->second.mountShiny = state.mountShiny;
                    it->second.armour = state.armour;
                    it->second.shield = state.shield;
                    it->second.jewellery = state.jewellery;
                    auto& history = it->second.history;
                    history.emplace_back(time, state.transform);
                    // Keep about a second, which is plenty for the interpolation delay.
                    while (history.size() > 2 && history.front().first < time - 1.0) {
                        history.pop_front();
                    }
                }
                // The players near ours are in it (Net::SnapshotRange), the far ones not every time: one it says is gone, or
                // not told of for a while, went out of range. Its history goes, so coming back it appears where it is instead
                // of sliding over from where it left, and so does what its hand shows (the application forgets it with the
                // body): coming back holding something is a Held event again.
                for (uint32_t id : message.gone) {
                    auto it = entities.find(id);
                    if (it != entities.end()) {
                        it->second.lastSeen = -1e9;
                    }
                }
                for (auto& entry : entities) {
                    if (entry.second.inRange && time - entry.second.lastSeen > Net::SnapshotForgetSeconds) {
                        entry.second.inRange = false;
                        entry.second.history.clear();
                        entry.second.held = 0;
                    }
                }
                // The animals the same way: the far ones are not in every snapshot, so each stays as last told until it
                // is said to be gone or not told of for a while.
                for (Net::ChickenEntry& chicken : message.chickens) {
                    chicken.toldAt = time;
                    animals[chicken.id] = chicken;
                }
                for (uint32_t id : message.chickensGone) {
                    animals.erase(id);
                }
                chickens.clear();
                for (auto it = animals.begin(); it != animals.end();) {
                    if (time - it->second.toldAt > Net::SnapshotForgetSeconds) {
                        it = animals.erase(it);
                    } else {
                        chickens.push_back(it->second);
                        ++it;
                    }
                }
                break;
            }
            case Net::MessageType::ObjectAdd: {
                WorldEvent event;
                if (Net::decode(data, size, event.object)) {
                    event.type = WorldEvent::Type::ObjectAdded;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::ObjectRemove: {
                Net::ObjectRemoveMessage message;
                if (Net::decode(data, size, message)) {
                    WorldEvent event;
                    event.type = WorldEvent::Type::ObjectRemoved;
                    event.objectId = message.id;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::TerrainEdit: {
                WorldEvent event;
                if (Net::decode(data, size, event.terrain)) {
                    event.type = WorldEvent::Type::TerrainEdit;
                    event.bytes = size;
                    worldEvents.push_back(std::move(event));
                }
                break;
            }
            case Net::MessageType::WaterFlow: {
                WorldEvent event;
                if (Net::decodeWaterFlow(data, size, event.terrain)) {
                    event.type = WorldEvent::Type::TerrainEdit;
                    event.bytes = size;
                    worldEvents.push_back(std::move(event));
                }
                break;
            }
            case Net::MessageType::AreaSync: {
                WorldEvent event;
                if (Net::decode(data, size, event.area)) {
                    event.type = WorldEvent::Type::AreaSync;
                    event.bytes = size;
                    worldEvents.push_back(std::move(event));
                }
                break;
            }
            case Net::MessageType::TreeFelled: {
                WorldEvent event;
                if (Net::decode(data, size, event.trees)) {
                    event.type = WorldEvent::Type::TreeFelled;
                    worldEvents.push_back(std::move(event));
                }
                break;
            }
            case Net::MessageType::Weather: {
                WorldEvent event;
                if (Net::decode(data, size, event.weather)) {
                    event.type = WorldEvent::Type::Weather;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Storm: {
                WorldEvent event;
                if (Net::decode(data, size, event.storm)) {
                    event.type = WorldEvent::Type::Storm;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Season: {
                WorldEvent event;
                if (Net::decode(data, size, event.season)) {
                    event.type = WorldEvent::Type::Season;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Lightning: {
                WorldEvent event;
                if (Net::decode(data, size, event.lightning)) {
                    event.type = WorldEvent::Type::Lightning;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Vitals: {
                WorldEvent event;
                if (Net::decode(data, size, event.vitals)) {
                    event.type = WorldEvent::Type::Vitals;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Inventory: {
                Net::InventoryMessage message;
                if (Net::decode(data, size, message)) {
                    WorldEvent event;
                    event.type = WorldEvent::Type::Inventory;
                    event.inventory = message.inventory;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Swing: {
                WorldEvent event;
                if (Net::decode(data, size, event.swing)) {
                    event.type = WorldEvent::Type::Swing;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Chat: {
                WorldEvent event;
                if (Net::decode(data, size, event.chat, Net::MessageType::Chat)) {
                    event.type = WorldEvent::Type::Chat;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Held: {
                WorldEvent event;
                if (Net::decode(data, size, event.held)) {
                    event.type = WorldEvent::Type::Held;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Kills: {
                WorldEvent event;
                if (Net::decode(data, size, event.kills)) {
                    event.type = WorldEvent::Type::Kills;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::CombatLevel: {
                WorldEvent event;
                if (Net::decode(data, size, event.combatLevel)) {
                    event.type = WorldEvent::Type::CombatLevel;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::StatueInfo: {
                WorldEvent event;
                if (Net::decode(data, size, event.statueInfo)) {
                    event.type = WorldEvent::Type::StatueInfo;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Statues: {
                WorldEvent event;
                if (Net::decode(data, size, event.statues)) {
                    event.type = WorldEvent::Type::Statues;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::SculptState: {
                WorldEvent event;
                if (Net::decode(data, size, event.sculptState)) {
                    event.type = WorldEvent::Type::SculptState;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Sculpt: {
                WorldEvent event;
                if (Net::decode(data, size, event.sculpt)) {
                    event.type = WorldEvent::Type::Sculpt;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Skill: {
                WorldEvent event;
                if (Net::decode(data, size, event.skill)) {
                    event.type = WorldEvent::Type::Skill;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Arrow: {
                WorldEvent event;
                if (Net::decode(data, size, event.arrow)) {
                    event.type = WorldEvent::Type::Arrow;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Hull: {
                WorldEvent event;
                if (Net::decode(data, size, event.hull)) {
                    event.type = WorldEvent::Type::Hull;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::ShipPieces: {
                WorldEvent event;
                if (Net::decode(data, size, event.shipPieces)) {
                    event.type = WorldEvent::Type::ShipPieces;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::HitSplat: {
                WorldEvent event;
                if (Net::decode(data, size, event.splat)) {
                    event.type = WorldEvent::Type::HitSplat;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::SpellEffect: {
                WorldEvent event;
                if (Net::decode(data, size, event.spellEffect)) {
                    event.type = WorldEvent::Type::SpellEffect;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Fire: {
                WorldEvent event;
                if (Net::decode(data, size, event.fire)) {
                    event.type = WorldEvent::Type::Fire;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Cook: {
                WorldEvent event;
                if (Net::decode(data, size, event.cook)) {
                    event.type = WorldEvent::Type::Cook;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Farm: {
                WorldEvent event;
                if (Net::decode(data, size, event.farm)) {
                    event.type = WorldEvent::Type::Farm;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::HerbPlants: {
                WorldEvent event;
                if (Net::decode(data, size, event.herbPlants)) {
                    event.type = WorldEvent::Type::HerbPlants;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Potion: {
                WorldEvent event;
                if (Net::decode(data, size, event.potion)) {
                    event.type = WorldEvent::Type::Potion;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Experience: {
                WorldEvent event;
                if (Net::decode(data, size, event.experience)) {
                    event.type = WorldEvent::Type::Experience;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Market: {
                WorldEvent event;
                if (Net::decode(data, size, event.market)) {
                    event.type = WorldEvent::Type::Market;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::MarketSold: {
                WorldEvent event;
                if (Net::decode(data, size, event.marketSold)) {
                    event.type = WorldEvent::Type::MarketSold;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Whisper: {
                WorldEvent event;
                if (Net::decode(data, size, event.whisper)) {
                    event.type = WorldEvent::Type::Whisper;
                    worldEvents.push_back(std::move(event));
                }
                break;
            }
            case Net::MessageType::Friends: {
                WorldEvent event;
                if (Net::decode(data, size, event.friends)) {
                    event.type = WorldEvent::Type::Friends;
                    worldEvents.push_back(std::move(event));
                }
                break;
            }
            case Net::MessageType::Notices: {
                WorldEvent event;
                if (Net::decode(data, size, event.notices)) {
                    event.type = WorldEvent::Type::Notices;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Npc: {
                WorldEvent event;
                if (Net::decode(data, size, event.npc)) {
                    event.type = WorldEvent::Type::Npc;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Quests: {
                WorldEvent event;
                if (Net::decode(data, size, event.quests)) {
                    event.type = WorldEvent::Type::Quests;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::QuestOffer: {
                WorldEvent event;
                if (Net::decode(data, size, event.questOffer)) {
                    event.type = WorldEvent::Type::QuestOffer;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Fish: {
                WorldEvent event;
                if (Net::decode(data, size, event.fish)) {
                    event.type = WorldEvent::Type::Fish;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Door: {
                WorldEvent event;
                if (Net::decode(data, size, event.door)) {
                    event.type = WorldEvent::Type::Door;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Sign: {
                WorldEvent event;
                if (Net::decode(data, size, event.sign)) {
                    event.type = WorldEvent::Type::Sign;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::ContinuumLooks: {
                auto told = std::make_shared<Net::ContinuumLooksMessage>();
                if (Net::decode(data, size, *told)) {
                    looks = told->looks.empty() ? nullptr : std::move(told);
                    looksVersion++;
                }
                break;
            }
            case Net::MessageType::PetName: {
                Net::PetTagMessage name;
                if (Net::decode(data, size, name, Net::MessageType::PetName)) {
                    petNames[name.animal] = std::move(name);
                }
                break;
            }
            case Net::MessageType::MapTile: {
                Net::MapTileMessage tile;
                if (Net::decode(data, size, tile)) {
                    mapTiles.push_back(std::move(tile));
                }
                break;
            }
            case Net::MessageType::FarEdits: {
                Net::FarEditsMessage tile;
                if (Net::decode(data, size, tile)) {
                    farEdits.push_back(std::move(tile));
                }
                break;
            }
            case Net::MessageType::MapPets: {
                Net::MapPetsMessage list;
                if (Net::decode(data, size, list)) {
                    mapPets = std::move(list.pets);
                    mapPetsFresh = true;
                }
                break;
            }
            case Net::MessageType::ParcelOffer: {
                WorldEvent event;
                if (Net::decode(data, size, event.parcelOffer)) {
                    event.type = WorldEvent::Type::ParcelOffer;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::ParcelInvoice: {
                WorldEvent event;
                if (Net::decode(data, size, event.parcelInvoice)) {
                    event.type = WorldEvent::Type::ParcelInvoice;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::ParcelStatus: {
                WorldEvent event;
                if (Net::decode(data, size, event.parcelStatus)) {
                    event.type = WorldEvent::Type::ParcelStatus;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::ParcelOwned: {
                WorldEvent event;
                if (Net::decode(data, size, event.parcelOwned)) {
                    event.type = WorldEvent::Type::ParcelOwned;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Parcels: {
                WorldEvent event;
                if (Net::decode(data, size, event.parcels)) {
                    event.type = WorldEvent::Type::Parcels;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Storage: {
                WorldEvent event;
                if (Net::decode(data, size, event.storage)) {
                    event.type = WorldEvent::Type::Storage;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::TradeState: {
                WorldEvent event;
                if (Net::decode(data, size, event.trade)) {
                    event.type = WorldEvent::Type::Trade;
                    worldEvents.push_back(event);
                }
                break;
            }
            case Net::MessageType::Rejected: {
                Net::RejectedMessage message;
                if (Net::decode(data, size, message)) {
                    WorldEvent event;
                    event.type = WorldEvent::Type::Rejected;
                    event.requestId = message.requestId;
                    event.result = message.result;
                    worldEvents.push_back(event);
                }
                break;
            }
            default:
                break;
        }
    }
    void NetClient::advanceClock(double seconds) {
        if (clockValid) {
            serverTime += seconds;
        }
    }
    bool NetClient::sample(uint32_t id, Tomulo::Transform& out) const {
        auto it = entities.find(id);
        if (it == entities.end() || !it->second.inRange) {
            return false;
        }
        const auto& history = it->second.history;
        if (history.empty()) {
            out = it->second.spawnTransform;
            return true;
        }
        double renderTime = serverTime - it->second.delay;
        interpolationSamples++;
        if (renderTime <= history.front().first) {
            out = history.front().second;
            return true;
        }
        if (renderTime >= history.back().first) {
            // No newer data: hold the last known state rather than guessing.
            interpolationHolds++;
            out = history.back().second;
            return true;
        }
        for (size_t i = 0; i + 1 < history.size(); i++) {
            if (renderTime < history[i + 1].first) {
                double span = history[i + 1].first - history[i].first;
                float alpha = span > 0.0 ? static_cast<float>((renderTime - history[i].first) / span) : 1.0f;
                out = Tomulo::Transform::lerp(history[i].second, history[i + 1].second, alpha);
                return true;
            }
        }
        out = history.back().second;
        return true;
    }
    void NetClient::send(const std::vector<uint8_t>& bytes, uint8_t channel, bool reliable) {
        if (peer == nullptr || !connected) {
            return;
        }
        if (simulating()) {
            std::uniform_real_distribution<double> percent(0.0, 100.0);
            if (!reliable && percent(random) < simulatedLoss) {
                return;
            }
            DelayedPacket delayed;
            delayed.due = delay(lastOutgoingDue);
            delayed.data = bytes;
            delayed.channel = channel;
            delayed.reliable = reliable;
            outgoing.push_back(std::move(delayed));
            return;
        }
        sendNow(bytes.data(), bytes.size(), channel, reliable);
    }
    uint32_t NetClient::sendInput(const Tomulo::PlayerInput& input, const Net::MoveClaim* claim) {
        uint32_t sequence = ++inputSequence;
        recentInputs.push_back(input);
        while (recentInputs.size() > Net::InputsRepeated) {
            recentInputs.pop_front();
        }
        // (Where this input took us, for the snapshot that says the server put us there.)
        snapshotHistory.sent(sequence, claim != nullptr ? &claim->position : nullptr);
        Net::InputMessage message;
        message.firstSequence = sequence - static_cast<uint32_t>(recentInputs.size()) + 1;
        message.inputs.assign(recentInputs.begin(), recentInputs.end());
        if (claim != nullptr) {
            message.hasClaim = true;
            message.claim = *claim;
        }
        message.snapshotAck = snapshotAck;
        send(Net::encode(message), Net::UnreliableChannel, false);
        flushDelayed();
        if (host != nullptr) {
            enet_host_flush(host);
        }
        return sequence;
    }
    uint32_t NetClient::sendPlace(const std::string& asset, const glm::dvec3& position, const glm::vec3& rotation) {
        Net::PlaceRequestMessage message;
        message.requestId = ++requestSequence;
        message.asset = asset;
        message.position = position;
        message.rotation = rotation;
        send(Net::encode(message), Net::ReliableChannel, true);
        return message.requestId;
    }
    uint32_t NetClient::sendChop(int32_t xMm, int32_t zMm) {
        Net::ChopRequestMessage message;
        message.requestId = ++requestSequence;
        message.xMm = xMm;
        message.zMm = zMm;
        send(Net::encode(message), Net::ReliableChannel, true);
        return message.requestId;
    }
    void NetClient::sendTrade(uint8_t action, uint32_t partner, const std::vector<Net::TradeOffer>& offer) {
        Net::TradeRequestMessage message;
        message.action = action;
        message.partner = partner;
        message.offer = offer;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendAttack(uint32_t target, uint8_t weapon, uint8_t style) {
        Net::AttackRequestMessage message;
        message.target = target;
        message.weapon = weapon;
        message.style = style;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendLoot(uint32_t chicken) {
        Net::LootRequestMessage message;
        message.target = chicken;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendCraft(const Tomulo::Crafting::Grid& cells) {
        Net::CraftRequestMessage message;
        message.cells = cells;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendStorage(uint8_t action, uint32_t chest, bool toChest, Tomulo::Terrain::ItemKind kind, uint32_t items) {
        Net::StorageRequestMessage message;
        message.action = action;
        message.chest = chest;
        message.toChest = toChest;
        message.kind = kind;
        message.items = items;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendSculpt(uint32_t table, uint8_t action, int filled, int empty, uint8_t radius, uint8_t material, uint8_t shape, uint8_t mirror) {
        Net::SculptRequestMessage message;
        message.table = table;
        message.action = action;
        message.filled = filled >= 0 ? static_cast<uint16_t>(filled) : Net::SculptRequestMessage::NoCell;
        message.empty = empty >= 0 ? static_cast<uint16_t>(empty) : Net::SculptRequestMessage::NoCell;
        message.radius = radius;
        message.material = material;
        message.shape = shape;
        message.mirror = mirror;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendSculptGround(const glm::dvec3& position, float yaw, uint8_t action, int empty, uint8_t radius, uint8_t material, uint8_t shape, uint8_t mirror) {
        Net::SculptRequestMessage message;
        message.table = 0;
        message.action = action;
        message.empty = empty >= 0 ? static_cast<uint16_t>(empty) : Net::SculptRequestMessage::NoCell;
        message.radius = radius;
        message.material = material;
        message.shape = shape;
        message.mirror = mirror;
        message.ground = position;
        message.groundYaw = yaw;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendSculptConfig(uint32_t table, uint8_t slot, uint8_t behavior) {
        Net::SculptConfigMessage message;
        message.table = table;
        message.slot = slot;
        message.behavior = behavior;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendStatuePack(uint32_t table) {
        Net::StatuePackMessage message;
        message.table = table;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendDismantle(uint32_t machine, uint16_t kind) {
        Net::DismantleMessage message;
        message.machine = machine;
        message.kind = kind;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendClone(uint32_t machine, uint8_t place) {
        Net::CloneMessage message;
        message.machine = machine;
        message.place = place;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendStatueName(uint8_t place, const std::string& name) {
        Net::StatueNameMessage message;
        message.place = place;
        message.name = name;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendContinuumBeasts(const Net::ContinuumBeastsMessage& message) {
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendPetTag(uint32_t animal, const std::string& name) {
        Net::PetTagMessage message;
        message.animal = animal;
        message.name = name;
        send(Net::encode(message, Net::MessageType::PetTag), Net::ReliableChannel, true);
    }
    const Net::PetTagMessage* NetClient::petName(uint32_t animal) const {
        auto found = petNames.find(animal);
        return found != petNames.end() ? &found->second : nullptr;
    }
    void NetClient::sendSculptUse(uint32_t table) {
        Net::SculptUseMessage message;
        message.table = table;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendEquip(const Net::EquipMessage& message) {
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendSkill(const Net::SkillRequestMessage& message) {
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendShoot(float draw, const glm::vec3& direction, Tomulo::Terrain::ItemKind bow) {
        Net::ShootRequestMessage message;
        message.draw = draw;
        message.direction = direction;
        message.bow = bow;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendCannon(const glm::vec3& direction) {
        Net::CannonRequestMessage message;
        message.direction = direction;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendShipPlace(uint32_t boat, bool moored, int place) {
        Net::ShipPlaceMessage message;
        message.boat = boat;
        message.moored = moored;
        message.place = static_cast<int8_t>(std::clamp(place, -1, 29));
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendCast(Tomulo::Terrain::ItemKind gem, const glm::vec3& direction, int spell) {
        Net::CastRequestMessage message;
        message.gem = gem;
        message.direction = direction;
        message.spell = static_cast<uint8_t>(spell >= 0 ? spell + 1 : 0);
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendMapTeleport(Tomulo::Terrain::ItemKind staff, double x, double z) {
        Net::CastRequestMessage message;
        message.gem = staff;
        message.direction = glm::vec3(1.0f, 0.0f, 0.0f);
        message.spell = static_cast<uint8_t>(Tomulo::Sorcery::MapTeleport + 1);
        message.hasTarget = 1;
        message.targetX = x;
        message.targetZ = z;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendNotice(const Net::NoticeRequestMessage& message) {
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendMarket(const Net::MarketRequestMessage& message) {
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendNpc(const Net::NpcRequestMessage& message) {
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendQuest(const Net::QuestRequestMessage& message) {
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendFish(uint8_t action, const glm::dvec3& point, uint8_t kind) {
        Net::FishMessage message;
        message.action = action;
        message.point = point;
        message.kind = kind;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendDestroy(Tomulo::Terrain::ItemKind kind, uint32_t items) {
        Net::DestroyMessage message;
        message.kind = kind;
        message.items = items;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendDrop(Tomulo::Terrain::ItemKind kind, uint32_t items) {
        Net::DropMessage message;
        message.kind = kind;
        message.items = items;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendPickUp(uint32_t object) {
        Net::PickUpMessage message;
        message.object = object;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendFarmPlant(uint16_t kind, int32_t xMm, int32_t zMm) {
        Net::FarmPlantMessage message;
        message.kind = kind;
        message.xMm = xMm;
        message.zMm = zMm;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendHerbPick(int32_t cellX, int32_t cellZ) {
        Net::HerbPickMessage message;
        message.cellX = cellX;
        message.cellZ = cellZ;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendCook(uint32_t fire, Tomulo::Terrain::ItemKind kind) {
        Net::CookMessage message;
        message.state = Net::CookMessage::Start;
        message.fire = fire;
        message.kind = kind;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendIgnite(const glm::dvec3& point) {
        Net::IgniteMessage message;
        message.point = point;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendDouse(const glm::dvec3& point) {
        Net::DouseMessage message;
        message.point = point;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendCookCancel() {
        Net::CookMessage message;
        message.state = Net::CookMessage::Stop;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendEat(Tomulo::Terrain::ItemKind kind) {
        Net::EatMessage message;
        message.kind = kind;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendCutGem(Tomulo::Terrain::ItemKind kind) {
        Net::CutGemMessage message;
        message.kind = kind;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendSeat(uint32_t object) {
        Net::SeatMessage message;
        message.object = object;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    uint8_t NetClient::ownPose() const {
        return ownPoseState;
    }
    int NetClient::ownBoat() const {
        return ownBoatState;
    }
    Tomulo::World::BoatKind NetClient::ownBoatKind() const {
        return static_cast<Tomulo::World::BoatKind>(ownBoatKindState);
    }
    int NetClient::ownBoatCrew() const {
        return ownBoatCrewState;
    }
    uint8_t NetClient::ownHelm() const {
        return ownHelmState;
    }
    bool NetClient::ownPassenger() const {
        return ownPassengerState;
    }
    uint8_t NetClient::ownMount() const {
        return ownMountState;
    }
    void NetClient::sendMount(uint32_t animal) {
        sendSeat(animal | Net::SeatMessage::RowerBit | Net::SeatMessage::MountBit);
    }
    const Tomulo::Transform& NetClient::ownServerTransform() const {
        return ownTransform;
    }
    void NetClient::sendDoor(uint32_t door, bool open) {
        Net::DoorMessage message;
        message.door = door;
        message.open = open;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendSign(uint32_t sign, const std::string& text) {
        Net::SignMessage message;
        message.sign = sign;
        message.text = text;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendWalletLink(const Net::WalletLinkMessage& message) {
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendBirthDate(uint32_t birth) {
        Net::BirthDateMessage message;
        message.sealed = Net::sealCredentials(serverKey, serverChallenge, std::string(), birth);
        if (!message.sealed.empty()) {
            send(Net::encode(message), Net::ReliableChannel, true);
        }
    }
    void NetClient::sendMapRequest(int level, int tx, int tz) {
        if (!Net::validTile(level, tx, tz)) return;
        Net::MapRequestMessage message;
        message.level = static_cast<uint8_t>(level);
        message.tx = static_cast<uint16_t>(tx);
        message.tz = static_cast<uint16_t>(tz);
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    std::vector<Net::MapTileMessage> NetClient::takeMapTiles() {
        std::vector<Net::MapTileMessage> tiles;
        tiles.swap(mapTiles);
        return tiles;
    }
    void NetClient::sendFarEditsRequest(int32_t tx, int32_t tz, uint64_t stamp) {
        Net::FarEditsRequestMessage message;
        message.tx = tx;
        message.tz = tz;
        message.stamp = stamp;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    std::vector<Net::FarEditsMessage> NetClient::takeFarEdits() {
        std::vector<Net::FarEditsMessage> tiles;
        tiles.swap(farEdits);
        return tiles;
    }
    void NetClient::sendMapPetsRequest() {
        send(Net::encodeMapPetsRequest(), Net::ReliableChannel, true);
    }
    bool NetClient::takeMapPets(std::vector<Net::MapPet>& pets) {
        if (!mapPetsFresh) return false;
        mapPetsFresh = false;
        pets = mapPets;
        return true;
    }
    void NetClient::sendParcelClaim(const Net::ParcelClaimMessage& message) {
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendParcelActivate(uint32_t parcel, uint32_t into) {
        Net::ParcelActivateMessage message;
        message.parcel = parcel;
        message.into = into;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    const std::vector<Net::ChickenEntry>& NetClient::getChickens() const {
        return chickens;
    }
    void NetClient::sendSwing() {
        Net::SwingMessage message;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendChat(const std::string& text) {
        Net::ChatMessage message;
        message.text = text;
        send(Net::encode(message, Net::MessageType::ChatRequest), Net::ReliableChannel, true);
    }
    void NetClient::sendHeld(uint16_t kind) {
        Net::HeldMessage message;
        message.kind = kind;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    void NetClient::sendLook(const Tomulo::Appearance::Look& look) {
        Net::LookRequestMessage message;
        message.look = look;
        send(Net::encode(message), Net::ReliableChannel, true);
    }
    bool NetClient::needsLook() const {
        return !hasLook;
    }
    uint32_t NetClient::sendRemove(uint32_t objectId) {
        Net::RemoveRequestMessage message;
        message.requestId = ++requestSequence;
        message.objectId = objectId;
        send(Net::encode(message), Net::ReliableChannel, true);
        return message.requestId;
    }
    uint32_t NetClient::sendTerrain(uint8_t action, Tomulo::Terrain::Tool tool, uint8_t material, const glm::dvec3& point, const glm::vec3& normal, uint8_t dumpTenths, float level) {
        Net::TerrainRequestMessage message;
        message.level = level;
        message.requestId = ++requestSequence;
        message.action = action;
        message.tool = static_cast<uint8_t>(tool);
        message.material = material;
        message.point = point;
        message.normal = normal;
        message.dumpTenths = dumpTenths;
        send(Net::encode(message), Net::ReliableChannel, true);
        return message.requestId;
    }
    std::vector<NetClient::WorldEvent> NetClient::takeWorldEvents() {
        std::vector<WorldEvent> events;
        events.swap(worldEvents);
        return events;
    }
    bool NetClient::takeOwnState(uint32_t& inputAck, Tomulo::Transform& transform, float& verticalSpeed, glm::vec3& push) {
        if (!ownStateFresh) {
            return false;
        }
        ownStateFresh = false;
        inputAck = ownInputAck;
        transform = ownTransform;
        verticalSpeed = ownVerticalSpeed;
        push = ownPush;
        return true;
    }
    void NetClient::disconnect() {
        if (host == nullptr || peer == nullptr || !connected) {
            return;
        }
        // Send what is still held back by the simulated latency, then leave.
        simulatedOneWay = simulatedJitter = simulatedLoss = 0.0;
        for (DelayedPacket& packet : outgoing) {
            packet.due = 0.0;
        }
        flushDelayed();
        incoming.clear();
        enet_peer_disconnect(peer, Net::ReasonNone);
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);
        ENetEvent event;
        bool acknowledged = false;
        while (!acknowledged && std::chrono::steady_clock::now() < deadline && enet_host_service(host, &event, 50) >= 0) {
            if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                enet_packet_destroy(event.packet);
            } else if (event.type == ENET_EVENT_TYPE_DISCONNECT) {
                acknowledged = true;
            }
        }
        if (!acknowledged) {
            enet_peer_reset(peer);
        }
        connected = false;
        disconnectReason = "left";
        if (verbose) std::cout << "Disconnected from server" << (acknowledged ? "" : " (no acknowledgement)") << std::endl;
        destroyHost();
    }
    bool NetClient::isConnected() const {
        return connected;
    }
    const std::string& NetClient::getDisconnectReason() const {
        return disconnectReason;
    }
    uint32_t NetClient::getPlayerId() const {
        return playerId;
    }
    uint32_t NetClient::getTerrainSeed() const {
        return terrainSeed;
    }
    double NetClient::getTickRate() const {
        return tickRate;
    }
    double NetClient::getInterpolationDelay() const {
        return interpolationDelay;
    }
    const std::map<uint32_t, NetClient::RemoteEntity>& NetClient::getEntities() const {
        return entities;
    }
    double NetClient::secondsSinceHeard() const {
        return now() - lastHeard;
    }
    uint32_t NetClient::getRoundTripMs() const {
        return peer != nullptr ? peer->roundTripTime : 0;
    }
    void NetClient::takeInterpolationStats(uint32_t& samples, uint32_t& holds) {
        samples = interpolationSamples;
        holds = interpolationHolds;
        interpolationSamples = 0;
        interpolationHolds = 0;
    }
    uint32_t NetClient::takeSnapshotCount() {
        uint32_t count = snapshotCount;
        snapshotCount = 0;
        return count;
    }
}
