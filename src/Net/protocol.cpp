#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif
#include <enet/enet.h>

#include "protocol.hpp"
#include "Game/herblore.hpp"
#include "Game/sorcery.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <stdexcept>

#ifndef HIILI_VERSION
#define HIILI_VERSION "?"
#endif

namespace Tomulo {
    namespace Net {
        const char* gameVersion() {
            return HIILI_VERSION;
        }
        std::string productText(const char* name) {
            return std::string(name) + " " + HIILI_VERSION + " (network protocol " + std::to_string(ProtocolVersion) + ")\n" +
                   "Security updates for " + std::to_string(SupportYears) + " years after each release. Report vulnerabilities: " + SecurityUrl;
        }
        const char* disconnectReasonText(uint32_t reason) {
            switch (reason) {
                case ReasonNone: return "disconnected";
                case ReasonVersionMismatch: return "the server runs another version of Hiili";
                case ReasonServerShutdown: return "server shut down";
                case ReasonBadMessage: return "malformed message";
                case ReasonUnknownAccount: return "no such account (register it with --register)";
                case ReasonBadPassword: return "wrong password";
                case ReasonBadAccount: return "name or password not allowed (the password needs 4-64 characters)";
                case ReasonLocked: return "too many wrong passwords, wait a little";
                case ReasonAlreadyOnline: return "this account is already playing";
                case ReasonKicked: return "kicked by an admin";
                case ReasonBanned: return "banned from this server";
                case ReasonBirthDate: return "a new account needs your date of birth (day, month, year)";
                case ReasonTooYoung: return "you must be 13 or older to play";
                case ReasonIdle: return "you were away from the keyboard too long";
                case ReasonBadName: return "that name is not allowed on this server: choose another";
                case ReasonAccountDeleted: return "your account was deleted, and everything kept of it";
                case ReasonTerms: return "you have to accept the Terms of Service (is the game up to date?)";
                default: return "unknown reason";
            }
        }

        void Writer::u8(uint8_t value) {
            bytes.push_back(value);
        }
        void Writer::u16(uint16_t value) {
            bytes.push_back(static_cast<uint8_t>(value & 0xFF));
            bytes.push_back(static_cast<uint8_t>(value >> 8));
        }
        void Writer::u32(uint32_t value) {
            for (int i = 0; i < 4; i++) {
                bytes.push_back(static_cast<uint8_t>((value >> (8 * i)) & 0xFF));
            }
        }
        void Writer::u64(uint64_t value) {
            u32(static_cast<uint32_t>(value & 0xFFFFFFFFu));
            u32(static_cast<uint32_t>(value >> 32));
        }
        void Writer::var(uint32_t value) {
            while (value >= 0x80) {
                bytes.push_back(static_cast<uint8_t>(value | 0x80));
                value >>= 7;
            }
            bytes.push_back(static_cast<uint8_t>(value));
        }
        void Writer::var64(uint64_t value) {
            while (value >= 0x80) {
                bytes.push_back(static_cast<uint8_t>(value | 0x80));
                value >>= 7;
            }
            bytes.push_back(static_cast<uint8_t>(value));
        }
        void Writer::zigzag(int32_t value) {
            var((static_cast<uint32_t>(value) << 1) ^ static_cast<uint32_t>(value >> 31));
        }
        void Writer::f32(float value) {
            uint32_t bits;
            std::memcpy(&bits, &value, sizeof(bits));
            u32(bits);
        }
        void Writer::str(const std::string& value) {
            size_t length = value.size() > 255 ? 255 : value.size();
            u8(static_cast<uint8_t>(length));
            bytes.insert(bytes.end(), value.begin(), value.begin() + static_cast<std::ptrdiff_t>(length));
        }
        void Writer::text(const std::string& value) {
            var(static_cast<uint32_t>(value.size()));
            bytes.insert(bytes.end(), value.begin(), value.end());
        }
        void Writer::raw(const uint8_t* data, size_t count) {
            bytes.insert(bytes.end(), data, data + count);
        }
        void Writer::f64(double value) {
            uint64_t bits;
            std::memcpy(&bits, &value, sizeof(bits));
            u64(bits);
        }
        void Writer::vec3(const glm::vec3& value) {
            f32(value.x);
            f32(value.y);
            f32(value.z);
        }
        void Writer::dvec3(const glm::dvec3& value) {
            f64(value.x);
            f64(value.y);
            f64(value.z);
        }
        void Writer::transform(const Tomulo::Transform& value) {
            dvec3(value.position);
            vec3(value.rotation);
            vec3(value.scale);
        }
        const std::vector<uint8_t>& Writer::data() const {
            return bytes;
        }

        Reader::Reader(const uint8_t* data, size_t size) : data{data}, size{size} {
        }
        bool Reader::take(size_t count) {
            if (failed || size - position < count) {
                failed = true;
                return false;
            }
            return true;
        }
        uint8_t Reader::u8() {
            if (!take(1)) return 0;
            return data[position++];
        }
        uint16_t Reader::u16() {
            if (!take(2)) return 0;
            uint16_t value = static_cast<uint16_t>(data[position] | (data[position + 1] << 8));
            position += 2;
            return value;
        }
        uint64_t Reader::u64() {
            uint64_t low = u32();
            uint64_t high = u32();
            return low | (high << 32);
        }
        uint32_t Reader::u32() {
            if (!take(4)) return 0;
            uint32_t value = 0;
            for (int i = 0; i < 4; i++) {
                value |= static_cast<uint32_t>(data[position + i]) << (8 * i);
            }
            position += 4;
            return value;
        }
        uint32_t Reader::var() {
            uint32_t value = 0;
            for (int shift = 0; shift < 35; shift += 7) {
                const uint8_t byte = u8();
                value |= static_cast<uint32_t>(byte & 0x7F) << shift;
                if ((byte & 0x80) == 0) {
                    return value;
                }
            }
            failed = true;
            return 0;
        }
        uint64_t Reader::var64() {
            uint64_t value = 0;
            for (int shift = 0; shift < 64; shift += 7) {
                const uint8_t byte = u8();
                value |= static_cast<uint64_t>(byte & 0x7F) << shift;
                if ((byte & 0x80) == 0) {
                    return value;
                }
            }
            failed = true;
            return 0;
        }
        int32_t Reader::zigzag() {
            const uint32_t value = var();
            return static_cast<int32_t>(value >> 1) ^ -static_cast<int32_t>(value & 1);
        }
        size_t Reader::left() const {
            return failed ? 0 : size - position;
        }
        float Reader::f32() {
            uint32_t bits = u32();
            float value;
            std::memcpy(&value, &bits, sizeof(value));
            if (!std::isfinite(value)) {
                failed = true;
                return 0.0f;
            }
            return value;
        }
        std::string Reader::str() {
            uint8_t length = u8();
            if (!take(length)) return std::string();
            std::string value(reinterpret_cast<const char*>(data + position), length);
            position += length;
            return value;
        }
        std::string Reader::text() {
            const uint32_t length = var();
            if (!take(length)) return std::string();
            std::string value(reinterpret_cast<const char*>(data + position), length);
            position += length;
            return value;
        }
        bool Reader::raw(uint8_t* bytes, size_t count) {
            // (Nothing to copy: an empty vector's data() may be null, and memcpy or memset with a null pointer is undefined
            // even for no bytes. Found by tools/fuzz.)
            if (count == 0) return take(0);
            if (!take(count)) {
                std::memset(bytes, 0, count);
                return false;
            }
            std::memcpy(bytes, data + position, count);
            position += count;
            return true;
        }
        double Reader::f64() {
            const uint64_t bits = u64();
            double value;
            std::memcpy(&value, &bits, sizeof(value));
            if (!std::isfinite(value)) {
                failed = true;
                return 0.0;
            }
            return value;
        }
        glm::vec3 Reader::vec3() {
            float x = f32();
            float y = f32();
            float z = f32();
            return glm::vec3(x, y, z);
        }
        glm::dvec3 Reader::dvec3() {
            const double x = f64();
            const double y = f64();
            const double z = f64();
            return glm::dvec3(x, y, z);
        }
        Tomulo::Transform Reader::transform() {
            glm::dvec3 position = dvec3();
            glm::vec3 rotation = vec3();
            glm::vec3 scale = vec3();
            return Tomulo::Transform(position, rotation, scale);
        }
        bool Reader::ok() const {
            return !failed;
        }
        bool Reader::atEnd() const {
            return position == size;
        }

        static Writer begin(MessageType type) {
            Writer writer;
            writer.u8(static_cast<uint8_t>(type));
            return writer;
        }
        static bool expect(Reader& r, MessageType type) {
            return r.u8() == static_cast<uint8_t>(type);
        }
        static bool finish(const Reader& r) {
            return r.ok() && r.atEnd();
        }
        std::vector<uint8_t> encode(const HelloMessage& message) {
            Writer w = begin(MessageType::Hello);
            w.u16(message.version);
            w.str(message.name);
            w.str(message.sealed);
            w.u8(message.registerAccount ? 1 : 0);
            w.u16(message.terms);
            return w.take();
        }
        std::vector<uint8_t> encodeKeyRequest() {
            Writer w = begin(MessageType::KeyRequest);
            return w.take();
        }
        std::vector<uint8_t> encode(const ResetPasswordMessage& message) {
            Writer w = begin(MessageType::ResetPassword);
            w.str(message.name);
            w.str(message.sealed);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, ResetPasswordMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::ResetPassword)) return false;
            message.name = r.str();
            message.sealed = r.str();
            return finish(r);
        }
        std::vector<uint8_t> encode(const ResetResultMessage& message) {
            Writer w = begin(MessageType::ResetResult);
            w.u8(message.status);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, ResetResultMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::ResetResult)) return false;
            message.status = r.u8();
            return finish(r);
        }
        std::vector<uint8_t> encode(const WhisperMessage& message) {
            Writer w = begin(MessageType::Whisper);
            w.str(message.name);
            w.u8(message.outgoing ? 1 : 0);
            w.str(message.text);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, WhisperMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Whisper)) return false;
            message.name = r.str();
            message.outgoing = r.u8() != 0;
            message.text = r.str();
            return finish(r) && !message.name.empty();
        }
        std::vector<uint8_t> encode(const FriendsMessage& message) {
            Writer w = begin(MessageType::Friends);
            const size_t friends = std::min<size_t>(message.friends.size(), 255);
            w.u8(static_cast<uint8_t>(friends));
            for (size_t i = 0; i < friends; i++) {
                w.str(message.friends[i].name);
                w.u8(message.friends[i].online ? 1 : 0);
            }
            const size_t blocked = std::min<size_t>(message.blocked.size(), 255);
            w.u8(static_cast<uint8_t>(blocked));
            for (size_t i = 0; i < blocked; i++) {
                w.str(message.blocked[i]);
            }
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, FriendsMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Friends)) return false;
            message.friends.resize(r.u8());
            for (FriendsMessage::Friend& entry : message.friends) {
                entry.name = r.str();
                entry.online = r.u8() != 0;
            }
            message.blocked.resize(r.u8());
            for (std::string& name : message.blocked) {
                name = r.str();
            }
            return finish(r);
        }
        std::vector<uint8_t> encode(const ServerVersionMessage& message) {
            Writer w = begin(MessageType::ServerVersion);
            w.u16(message.protocol);
            w.str(message.version);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, ServerVersionMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::ServerVersion)) return false;
            message.protocol = r.u16();
            message.version = r.str();
            // (Not finish: a later version may say more after these.)
            return r.ok();
        }
        std::vector<uint8_t> encode(const ServerKeyMessage& message) {
            Writer w = begin(MessageType::ServerKey);
            w.str(message.publicKey);
            w.str(message.challenge);
            w.str(message.ephemeral);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, ServerKeyMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::ServerKey)) return false;
            message.publicKey = r.str();
            message.challenge = r.str();
            message.ephemeral = r.str();
            return finish(r) && message.publicKey.size() == 32 && message.challenge.size() == 16 && message.ephemeral.size() == 32;
        }
        std::vector<uint8_t> encode(const WelcomeMessage& message) {
            Writer w = begin(MessageType::Welcome);
            w.u32(message.playerId);
            w.f32(message.tickRate);
            w.u8(message.snapshotInterval);
            w.u32(message.terrainSeed);
            w.u8(message.hasLook ? 1 : 0);
            return w.take();
        }
        static void writeLook(Writer& w, const Tomulo::Appearance::Look& look) {
            w.u8(look.skin);
            w.u8(look.hairStyle);
            w.u8(look.hair);
            w.u8(look.shirt);
            w.u8(look.trousers);
            w.u8(look.body);
        }
        static bool readLook(Reader& r, Tomulo::Appearance::Look& look) {
            look.skin = r.u8();
            look.hairStyle = r.u8();
            look.hair = r.u8();
            look.shirt = r.u8();
            look.trousers = r.u8();
            look.body = r.u8();
            return Tomulo::Appearance::valid(look);
        }
        std::vector<uint8_t> encode(const SpawnMessage& message) {
            Writer w = begin(MessageType::Spawn);
            w.var(message.id);
            writeLook(w, message.look);
            w.str(message.name);
            // Where it stands in millimeters, how it faces, and a tilt or a scale only when it has one.
            const Tomulo::Transform& transform = message.transform;
            const bool tilted = transform.rotation.x != 0.0f || transform.rotation.z != 0.0f;
            const bool scaled = transform.scale != glm::vec3(1.0f);
            w.u8(static_cast<uint8_t>((tilted ? 1 : 0) | (scaled ? 2 : 0)));
            for (int axis = 0; axis < 3; axis++) {
                w.u32(static_cast<uint32_t>(static_cast<int32_t>(std::clamp(std::llround(transform.position[axis] * 1000.0), -2147483647LL, 2147483647LL))));
            }
            w.f32(transform.rotation.y);
            if (tilted) {
                w.f32(transform.rotation.x);
                w.f32(transform.rotation.z);
            }
            if (scaled) {
                w.vec3(transform.scale);
            }
            return w.take();
        }
        std::vector<uint8_t> encode(const DespawnMessage& message) {
            Writer w = begin(MessageType::Despawn);
            w.u32(message.id);
            return w.take();
        }
        static uint16_t packYaw(float degrees) {
            float turn = std::fmod(degrees, 360.0f);
            if (turn < 0.0f) {
                turn += 360.0f;
            }
            return static_cast<uint16_t>(static_cast<uint32_t>(std::lround(turn * (65536.0f / 360.0f))) & 0xFFFFu);
        }
        static float unpackYaw(uint16_t packed) {
            const float degrees = packed * (360.0f / 65536.0f);
            return degrees > 180.0f ? degrees - 360.0f : degrees;
        }
        float quantizedYaw(float degrees) {
            return unpackYaw(packYaw(degrees));
        }
        uint32_t nearestTo(uint32_t reference, uint16_t low) {
            const int64_t closest = static_cast<int64_t>(reference) + static_cast<int16_t>(static_cast<uint16_t>(low - static_cast<uint16_t>(reference)));
            return static_cast<uint32_t>(closest < 0 ? closest + 65536 : closest);
        }
        std::vector<uint8_t> encode(const InputMessage& message) {
            Writer w = begin(MessageType::Input);
            size_t count = std::min<size_t>(message.inputs.size(), MaxInputsPerMessage);
            // Keep the newest inputs if there are too many.
            size_t skip = message.inputs.size() - count;
            w.u16(static_cast<uint16_t>(message.firstSequence + static_cast<uint32_t>(skip)));
            w.u8(static_cast<uint8_t>(count));
            for (size_t i = skip; i < message.inputs.size(); i++) {
                w.u8(message.inputs[i].buttons);
                w.u16(packYaw(message.inputs[i].yaw));
            }
            // (The moves go with the inputs' repeats, so a lost packet does not lose the start of a roll. Only one is under way in
            // any four inputs: QuickMoveCooldown.)
            uint8_t moves = 0;
            for (size_t back = 0; back < 4 && back < count; back++) {
                const uint8_t move = message.inputs[message.inputs.size() - 1 - back].moves;
                if (move != 0) {
                    // (The newest's kind: a leap can follow a slide's first steps.)
                    const uint8_t kind = moves != 0 ? 0u : move == Tomulo::PlayerInput::Leap ? 64u : move == Tomulo::PlayerInput::Slide ? 128u : 0u;
                    moves = static_cast<uint8_t>(moves | (4u << back) | kind);
                }
            }
            w.u8(static_cast<uint8_t>((message.hasClaim ? 1 : 0) | (message.hasClaim && message.claim.crouched ? 2 : 0) | moves));
            if (message.hasClaim) {
                w.dvec3(message.claim.position);
                w.f32(message.claim.verticalSpeed);
            }
            w.u16(static_cast<uint16_t>(message.snapshotAck));
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, HelloMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Hello)) return false;
            message.version = r.u16();
            // Another version says something else after this, and is only told so. (An older client's password is not read.)
            if (r.ok() && message.version != ProtocolVersion) return true;
            message.name = r.str();
            message.sealed = r.str();
            message.registerAccount = r.u8() != 0;
            message.terms = r.u16();
            return finish(r);
        }
        bool decode(const uint8_t* data, size_t size, WelcomeMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Welcome)) return false;
            message.playerId = r.u32();
            message.tickRate = r.f32();
            message.snapshotInterval = r.u8();
            message.terrainSeed = r.u32();
            message.hasLook = r.u8() != 0;
            return finish(r) && message.tickRate > 0.0f && message.snapshotInterval > 0;
        }
        bool decode(const uint8_t* data, size_t size, SpawnMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Spawn)) return false;
            message.id = r.var();
            const bool lookOk = readLook(r, message.look);
            message.name = r.str();
            const uint8_t shape = r.u8();
            glm::dvec3 position;
            for (int axis = 0; axis < 3; axis++) {
                position[axis] = static_cast<int32_t>(r.u32()) * 0.001;
            }
            glm::vec3 rotation(0.0f, r.f32(), 0.0f);
            if ((shape & 1) != 0) {
                rotation.x = r.f32();
                rotation.z = r.f32();
            }
            const glm::vec3 scale = (shape & 2) != 0 ? r.vec3() : glm::vec3(1.0f);
            message.transform = Tomulo::Transform(position, rotation, scale);
            return finish(r) && lookOk;
        }
        bool decode(const uint8_t* data, size_t size, DespawnMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Despawn)) return false;
            message.id = r.u32();
            return finish(r);
        }
        bool decode(const uint8_t* data, size_t size, InputMessage& message, uint32_t sequenceNear, uint32_t tickNear) {
            Reader r(data, size);
            if (!expect(r, MessageType::Input)) return false;
            message.firstSequence = nearestTo(sequenceNear, r.u16());
            uint8_t count = r.u8();
            if (!r.ok() || count == 0 || count > MaxInputsPerMessage) return false;
            message.inputs.clear();
            for (uint8_t i = 0; i < count && r.ok(); i++) {
                Tomulo::PlayerInput input;
                input.buttons = r.u8();
                input.yaw = unpackYaw(r.u16());
                message.inputs.push_back(input);
            }
            const uint8_t claim = r.u8();
            for (size_t back = 0; back < 4 && back < message.inputs.size(); back++) {
                if ((claim & (4u << back)) != 0) {
                    message.inputs[message.inputs.size() - 1 - back].moves = (claim & 128u) != 0 ? Tomulo::PlayerInput::Slide : (claim & 64u) != 0 ? Tomulo::PlayerInput::Leap : Tomulo::PlayerInput::Roll;
                }
            }
            message.hasClaim = (claim & 1) != 0;
            message.claim = Net::MoveClaim();
            if (message.hasClaim) {
                message.claim.position = r.dvec3();
                message.claim.verticalSpeed = r.f32();
                message.claim.crouched = (claim & 2) != 0;
                if (!std::isfinite(message.claim.position.x) || !std::isfinite(message.claim.position.y) || !std::isfinite(message.claim.position.z)
                    || !std::isfinite(message.claim.verticalSpeed)) {
                    return false;
                }
            }
            const uint16_t ack = r.u16();
            message.snapshotAck = ack == 0 ? 0 : nearestTo(tickNear, ack);
            return finish(r) && message.firstSequence > 0;
        }
        // Snapshots: the own player exact, the others and the animals in steps of SnapshotUnit and their angles in 256ths of a
        // turn (see the table at the top of protocol.hpp).
        static uint8_t packAngle(float degrees) {
            float turn = std::fmod(degrees, 360.0f);
            if (turn < 0.0f) {
                turn += 360.0f;
            }
            return static_cast<uint8_t>(static_cast<uint32_t>(std::lround(turn * (256.0f / 360.0f))) & 0xFFu);
        }
        static float unpackAngle(uint8_t angle) {
            return angle * (360.0f / 256.0f);
        }
        void writeBody(Writer& w, const EntityState& state, bool exact) {
            const glm::vec3& rotation = state.transform.rotation;
            const bool tilted = rotation.x != 0.0f || rotation.z != 0.0f;
            const bool scaled = state.transform.scale != glm::vec3(1.0f);
            const uint8_t extras = (state.armour != 0 ? EntityState::HasArmour : 0) | (state.shield != 0 ? EntityState::HasShield : 0)
                                   | (state.mount != 0 ? EntityState::HasMount : 0) | (state.held != 0 ? EntityState::HasHeld : 0)
                                   | (tilted ? EntityState::HasTilt : 0) | (scaled ? EntityState::HasScale : 0)
                                   | (state.jewellery != 0 ? EntityState::HasJewellery : 0)
                                   | (state.mount != 0 && (state.mountHead != 255 || state.mountTail != 255 || state.mountWings != 255 || state.mountShiny) ? EntityState::HasMountHead : 0);
            // (The extras byte only when there are any: most players wear nothing the others need told.)
            w.u8(static_cast<uint8_t>(state.flags | (extras != 0 ? EntityState::WireExtras : 0)));
            if (extras != 0) w.u8(extras);
            if ((extras & EntityState::HasArmour) != 0) w.u32(state.armour);
            if ((extras & EntityState::HasShield) != 0) w.u8(state.shield);
            if ((extras & EntityState::HasMount) != 0) w.u8(state.mount);
            if ((extras & EntityState::HasHeld) != 0) w.var(state.held);
            if ((extras & EntityState::HasJewellery) != 0) w.u16(state.jewellery);
            if ((extras & EntityState::HasMountHead) != 0) {
                w.u8(state.mountHead);
                w.u8(state.mountTail);
                w.u8(state.mountWings);
                w.u8(state.mountShiny ? 1 : 0);
            }
            if ((state.flags & EntityState::Boat) != 0) {
                w.u8(state.boatWood);
                if (Tomulo::World::isShipPacked(state.boatWood)) {
                    w.u8(state.helm);
                    w.u8(state.hull);
                }
            }
            auto angle = [&](float degrees) {
                if (exact) {
                    w.f32(degrees);
                } else {
                    w.u8(packAngle(degrees));
                }
            };
            angle(rotation.y);
            if (tilted) {
                angle(rotation.x);
                angle(rotation.z);
            }
            if (scaled) {
                w.vec3(state.transform.scale);
            }
        }
        void readBody(Reader& r, EntityState& state, bool exact) {
            const uint8_t flags = r.u8();
            state.flags = static_cast<uint8_t>(flags & ~EntityState::WireExtras);
            const uint8_t extras = (flags & EntityState::WireExtras) != 0 ? r.u8() : 0;
            state.armour = (extras & EntityState::HasArmour) != 0 ? r.u32() : 0;
            state.shield = (extras & EntityState::HasShield) != 0 ? r.u8() : 0;
            state.mount = (extras & EntityState::HasMount) != 0 ? r.u8() : 0;
            state.held = (extras & EntityState::HasHeld) != 0 ? static_cast<uint16_t>(r.var()) : 0;
            state.jewellery = (extras & EntityState::HasJewellery) != 0 ? r.u16() : 0;
            const bool hybrid = (extras & EntityState::HasMountHead) != 0;
            state.mountHead = hybrid ? r.u8() : 255;
            state.mountTail = hybrid ? r.u8() : 255;
            state.mountWings = hybrid ? r.u8() : 255;
            state.mountShiny = hybrid && r.u8() != 0;
            state.boatWood = (state.flags & EntityState::Boat) != 0 ? r.u8() : 0;
            const bool ship = (state.flags & EntityState::Boat) != 0 && Tomulo::World::isShipPacked(state.boatWood);
            state.helm = ship ? r.u8() : 0;
            state.hull = ship ? r.u8() : 255;
            auto angle = [&]() {
                return exact ? r.f32() : unpackAngle(r.u8());
            };
            glm::vec3& rotation = state.transform.rotation;
            rotation = glm::vec3(0.0f, angle(), 0.0f);
            if ((extras & EntityState::HasTilt) != 0) {
                rotation.x = angle();
                rotation.z = angle();
            }
            state.transform.scale = (extras & EntityState::HasScale) != 0 ? r.vec3() : glm::vec3(1.0f);
        }
        // ---- Delta snapshots (PlayerWire, SnapshotHistory) ----
        static int32_t unitsOf(double meters) {
            return static_cast<int32_t>(std::clamp<long long>(std::llround(meters / SnapshotUnit), -2147483647LL, 2147483647LL));
        }
        PlayerWire wireOf(const EntityState& state) {
            PlayerWire wire;
            wire.id = state.id;
            wire.x = unitsOf(state.transform.position.x);
            wire.y = unitsOf(state.transform.position.y);
            wire.z = unitsOf(state.transform.position.z);
            wire.yaw = packAngle(state.transform.rotation.y);
            wire.flags = static_cast<uint8_t>(state.flags & ~EntityState::WireExtras);
            wire.armour = state.armour;
            wire.held = state.held;
            wire.jewellery = state.jewellery;
            wire.shield = state.shield;
            wire.mount = state.mount;
            wire.mountHead = state.mountHead;
            wire.mountTail = state.mountTail;
            wire.mountWings = state.mountWings;
            wire.mountShiny = state.mountShiny;
            wire.boatWood = state.boatWood;
            wire.helm = state.helm;
            wire.hull = state.hull;
            wire.pitch = state.transform.rotation.x != 0.0f ? packAngle(state.transform.rotation.x) : 0;
            wire.roll = state.transform.rotation.z != 0.0f ? packAngle(state.transform.rotation.z) : 0;
            wire.scale = state.transform.scale;
            return wire;
        }
        EntityState entityOf(const PlayerWire& wire) {
            EntityState state;
            state.id = wire.id;
            state.transform.position = glm::dvec3(wire.x, wire.y, wire.z) * SnapshotUnit;
            state.transform.rotation = glm::vec3(unpackAngle(wire.pitch), unpackAngle(wire.yaw), unpackAngle(wire.roll));
            state.transform.scale = wire.scale;
            state.flags = wire.flags;
            state.armour = wire.armour;
            state.held = wire.held;
            state.jewellery = wire.jewellery;
            state.shield = wire.shield;
            state.mount = wire.mount;
            state.mountHead = wire.mountHead;
            state.mountTail = wire.mountTail;
            state.mountWings = wire.mountWings;
            state.mountShiny = wire.mountShiny;
            state.boatWood = wire.boatWood;
            state.helm = wire.helm;
            state.hull = wire.hull;
            return state;
        }
        AnimalWire wireOf(const ChickenEntry& chicken) {
            AnimalWire wire;
            wire.id = chicken.id;
            wire.x = unitsOf(chicken.position.x);
            wire.y = unitsOf(chicken.position.y);
            wire.z = unitsOf(chicken.position.z);
            wire.yaw = packAngle(chicken.yaw);
            wire.species = chicken.species;
            const bool shaped = chicken.growth != 255 || chicken.head != 255 || chicken.tail != 255 || chicken.wings != 255;
            wire.state = static_cast<uint8_t>(chicken.state | (chicken.pet ? ChickenState::Tagged : 0) | (shaped ? ChickenState::Shaped : 0)
                                              | (chicken.shiny ? ChickenState::Shiny : 0));
            wire.health = chicken.health;
            wire.growth = chicken.growth;
            wire.head = chicken.head;
            wire.tail = chicken.tail;
            wire.wings = chicken.wings;
            wire.person = chicken.person;
            return wire;
        }
        ChickenEntry entryOf(const AnimalWire& wire) {
            ChickenEntry chicken;
            chicken.id = wire.id;
            chicken.species = wire.species;
            chicken.position = glm::dvec3(wire.x, wire.y, wire.z) * SnapshotUnit;
            chicken.yaw = unpackAngle(wire.yaw);
            chicken.pet = (wire.state & ChickenState::Tagged) != 0;
            chicken.shiny = (wire.state & ChickenState::Shiny) != 0;
            chicken.state = static_cast<uint8_t>(wire.state & ~(ChickenState::Tagged | ChickenState::Shaped | ChickenState::Shiny));
            chicken.health = wire.health;
            chicken.growth = wire.growth;
            chicken.head = wire.head;
            chicken.tail = wire.tail;
            chicken.wings = wire.wings;
            chicken.person = wire.person;
            return chicken;
        }
        const PlayerWire* SnapshotHistory::player(uint32_t tick, uint32_t id) const {
            const Slot& slot = slots[tick % Slots];
            if (tick == 0 || slot.tick != tick) {
                return nullptr;
            }
            auto found = std::lower_bound(slot.players.begin(), slot.players.end(), id, [](const PlayerWire& wire, uint32_t value) { return wire.id < value; });
            return found != slot.players.end() && found->id == id ? &*found : nullptr;
        }
        const AnimalWire* SnapshotHistory::animal(uint32_t tick, uint32_t id) const {
            const Slot& slot = slots[tick % Slots];
            if (tick == 0 || slot.tick != tick) {
                return nullptr;
            }
            auto found = std::lower_bound(slot.animals.begin(), slot.animals.end(), id, [](const AnimalWire& wire, uint32_t value) { return wire.id < value; });
            return found != slot.animals.end() && found->id == id ? &*found : nullptr;
        }
        const glm::dvec3* SnapshotHistory::own(uint32_t tick) const {
            const Slot& slot = slots[tick % Slots];
            return tick != 0 && slot.tick == tick ? &slot.own : nullptr;
        }
        void SnapshotHistory::store(uint32_t tick, const std::vector<PlayerWire>& players, const std::vector<AnimalWire>& animals, const glm::dvec3& own) {
            Slot& slot = slots[tick % Slots];
            slot.tick = tick;
            slot.players.assign(players.begin(), players.end());
            slot.animals.assign(animals.begin(), animals.end());
            slot.own = own;
            newest = std::max(newest, tick);
        }
        void SnapshotHistory::sent(uint32_t sequence, const glm::dvec3* claim) {
            Claim& entry = claims[sequence % claims.size()];
            entry.sequence = sequence;
            entry.claimed = claim != nullptr;
            entry.position = claim != nullptr ? *claim : glm::dvec3(0.0);
            newestSent = std::max(newestSent, sequence);
        }
        const glm::dvec3* SnapshotHistory::claim(uint32_t sequence) const {
            const Claim& entry = claims[sequence % claims.size()];
            return sequence != 0 && entry.sequence == sequence && entry.claimed ? &entry.position : nullptr;
        }
        namespace {
            // An entry's head byte: bits 0 and 1 what it is told from (EntryWhole: nothing, the whole of it; EntryFromBase:
            // the snapshot the header names; EntryFromBack: the one a byte after the head names, ticks back), then which parts
            // follow (the rest are as before), and in bits 6 and 7 how the position is given (PositionForm).
            constexpr uint8_t EntryWhole = 0;
            constexpr uint8_t EntryFromBase = 1;
            constexpr uint8_t EntryFromBack = 2;
            constexpr uint8_t EntryPosition = 1 << 2;
            constexpr uint8_t EntryYaw = 1 << 3;
            // Players: flags, and the rest (extras u8 as EntityState::HasArmour ..., those fields, boatWood u8, [pitch, roll],
            // [scale]); animals: state u8 and health u8.
            constexpr uint8_t EntryFlags = 1 << 4;
            constexpr uint8_t EntryRest = 1 << 5;
            constexpr uint8_t EntryState = 1 << 4;
            constexpr uint8_t EntryHealth = 1 << 5;
            // The position: the change from what it is told from in an i8 each for x and z (y the same), in an i8 each for
            // x, y and z, the offset from the receiver's own position (5 bytes: x and z 13 bits each, y 14 bits), or whole
            // (3 x i32).
            constexpr uint8_t SmallFlat = 0;
            constexpr uint8_t Small = 1;
            constexpr uint8_t NearOwn = 2;
            constexpr uint8_t Whole = 3;
            bool fitsByte(int64_t value) {
                return value >= -127 && value <= 127;
            }
            uint8_t positionForm(const int32_t at[3], const int32_t* from, const int32_t own[3]) {
                if (from != nullptr) {
                    const int64_t dx = static_cast<int64_t>(at[0]) - from[0], dy = static_cast<int64_t>(at[1]) - from[1], dz = static_cast<int64_t>(at[2]) - from[2];
                    if (dy == 0 && fitsByte(dx) && fitsByte(dz)) return SmallFlat;
                    if (fitsByte(dx) && fitsByte(dy) && fitsByte(dz)) return Small;
                }
                const int64_t ox = static_cast<int64_t>(at[0]) - own[0], oy = static_cast<int64_t>(at[1]) - own[1], oz = static_cast<int64_t>(at[2]) - own[2];
                if (ox >= -4095 && ox <= 4095 && oz >= -4095 && oz <= 4095 && oy >= -8191 && oy <= 8191) return NearOwn;
                return Whole;
            }
            void writePosition(Writer& w, uint8_t form, const int32_t at[3], const int32_t* from, const int32_t own[3]) {
                if (form == SmallFlat) {
                    w.u8(static_cast<uint8_t>(static_cast<int8_t>(at[0] - from[0])));
                    w.u8(static_cast<uint8_t>(static_cast<int8_t>(at[2] - from[2])));
                } else if (form == Small) {
                    for (int axis = 0; axis < 3; axis++) {
                        w.u8(static_cast<uint8_t>(static_cast<int8_t>(at[axis] - from[axis])));
                    }
                } else if (form == NearOwn) {
                    const uint64_t x = static_cast<uint64_t>(at[0] - own[0] + 4096);
                    const uint64_t y = static_cast<uint64_t>(at[1] - own[1] + 8192);
                    const uint64_t z = static_cast<uint64_t>(at[2] - own[2] + 4096);
                    const uint64_t packed = (x << 27) | (z << 14) | y;
                    for (int shift = 32; shift >= 0; shift -= 8) {
                        w.u8(static_cast<uint8_t>((packed >> shift) & 0xFFu));
                    }
                } else {
                    for (int axis = 0; axis < 3; axis++) {
                        w.u32(static_cast<uint32_t>(at[axis]));
                    }
                }
            }
            // a + b wrapping around (a signed overflow is undefined): a position near the ends of the range, with an offset that
            // takes it past them, from a malformed snapshot. Found by tools/fuzz.
            int32_t wrapAdd(int32_t a, int32_t b) {
                return static_cast<int32_t>(static_cast<uint32_t>(a) + static_cast<uint32_t>(b));
            }
            // (from may be null when what it was told from is missing: the bytes are read all the same.)
            void readPosition(Reader& r, uint8_t form, int32_t at[3], const int32_t* from, const int32_t own[3]) {
                static const int32_t zero[3] = {0, 0, 0};
                const int32_t* f = from != nullptr ? from : zero;
                if (form == SmallFlat) {
                    at[0] = wrapAdd(f[0], static_cast<int8_t>(r.u8()));
                    at[1] = f[1];
                    at[2] = wrapAdd(f[2], static_cast<int8_t>(r.u8()));
                } else if (form == Small) {
                    for (int axis = 0; axis < 3; axis++) {
                        at[axis] = wrapAdd(f[axis], static_cast<int8_t>(r.u8()));
                    }
                } else if (form == NearOwn) {
                    uint64_t packed = 0;
                    for (int i = 0; i < 5; i++) {
                        packed = (packed << 8) | r.u8();
                    }
                    at[0] = wrapAdd(own[0], static_cast<int32_t>((packed >> 27) & 0x1FFFu) - 4096);
                    at[1] = wrapAdd(own[1], static_cast<int32_t>(packed & 0x3FFFu) - 8192);
                    at[2] = wrapAdd(own[2], static_cast<int32_t>((packed >> 14) & 0x1FFFu) - 4096);
                } else {
                    for (int axis = 0; axis < 3; axis++) {
                        at[axis] = static_cast<int32_t>(r.u32());
                    }
                }
            }
            void writeRest(Writer& w, const PlayerWire& wire) {
                const bool tilted = wire.pitch != 0 || wire.roll != 0;
                const bool scaled = wire.scale != glm::vec3(1.0f);
                const bool hybrid = wire.mount != 0 && (wire.mountHead != 255 || wire.mountTail != 255 || wire.mountWings != 255 || wire.mountShiny);
                const uint8_t extras = (wire.armour != 0 ? EntityState::HasArmour : 0) | (wire.shield != 0 ? EntityState::HasShield : 0)
                                       | (wire.mount != 0 ? EntityState::HasMount : 0) | (wire.held != 0 ? EntityState::HasHeld : 0)
                                       | (tilted ? EntityState::HasTilt : 0) | (scaled ? EntityState::HasScale : 0)
                                       | (wire.jewellery != 0 ? EntityState::HasJewellery : 0) | (hybrid ? EntityState::HasMountHead : 0);
                w.u8(extras);
                if ((extras & EntityState::HasArmour) != 0) w.u32(wire.armour);
                if ((extras & EntityState::HasShield) != 0) w.u8(wire.shield);
                if ((extras & EntityState::HasMount) != 0) w.u8(wire.mount);
                if ((extras & EntityState::HasHeld) != 0) w.var(wire.held);
                if ((extras & EntityState::HasJewellery) != 0) w.u16(wire.jewellery);
                if (hybrid) {
                    w.u8(wire.mountHead);
                    w.u8(wire.mountTail);
                    w.u8(wire.mountWings);
                    w.u8(wire.mountShiny ? 1 : 0);
                }
                w.u8(wire.boatWood);
                if (Tomulo::World::isShipPacked(wire.boatWood)) {
                    w.u8(wire.helm);
                    w.u8(wire.hull);
                }
                if (tilted) {
                    w.u8(wire.pitch);
                    w.u8(wire.roll);
                }
                if (scaled) {
                    w.vec3(wire.scale);
                }
            }
            void readRest(Reader& r, PlayerWire& wire) {
                const uint8_t extras = r.u8();
                wire.armour = (extras & EntityState::HasArmour) != 0 ? r.u32() : 0;
                wire.shield = (extras & EntityState::HasShield) != 0 ? r.u8() : 0;
                wire.mount = (extras & EntityState::HasMount) != 0 ? r.u8() : 0;
                wire.held = (extras & EntityState::HasHeld) != 0 ? static_cast<uint16_t>(r.var()) : 0;
                wire.jewellery = (extras & EntityState::HasJewellery) != 0 ? r.u16() : 0;
                const bool hybrid = (extras & EntityState::HasMountHead) != 0;
                wire.mountHead = hybrid ? r.u8() : 255;
                wire.mountTail = hybrid ? r.u8() : 255;
                wire.mountWings = hybrid ? r.u8() : 255;
                wire.mountShiny = hybrid && r.u8() != 0;
                wire.boatWood = r.u8();
                const bool ship = Tomulo::World::isShipPacked(wire.boatWood);
                wire.helm = ship ? r.u8() : 0;
                wire.hull = ship ? r.u8() : 255;
                const bool tilted = (extras & EntityState::HasTilt) != 0;
                wire.pitch = tilted ? r.u8() : 0;
                wire.roll = tilted ? r.u8() : 0;
                wire.scale = (extras & EntityState::HasScale) != 0 ? r.vec3() : glm::vec3(1.0f);
            }
            // What an animal's change cannot carry: anything else goes whole.
            bool sameLasting(const AnimalWire& a, const AnimalWire& b) {
                constexpr uint8_t Marks = ChickenState::Tagged | ChickenState::Shaped | ChickenState::Shiny;
                return a.species == b.species && (a.state & Marks) == (b.state & Marks) && a.growth == b.growth && a.head == b.head && a.tail == b.tail
                       && a.wings == b.wings && a.person == b.person;
            }
            // What an entry is told from: EntryWhole and null, or the mode and the ticks back.
            uint8_t entryMode(uint32_t tick, uint32_t baseBack, const void*& base, uint32_t baseTick, uint32_t& back) {
                if (base == nullptr || baseTick == 0 || baseTick >= tick || tick - baseTick > 255) {
                    base = nullptr;
                    return EntryWhole;
                }
                back = tick - baseTick;
                return baseBack != 0 && back == baseBack ? EntryFromBase : EntryFromBack;
            }
        }
        bool sameRest(const PlayerWire& a, const PlayerWire& b) {
            return a.armour == b.armour && a.held == b.held && a.jewellery == b.jewellery && a.shield == b.shield && a.mount == b.mount
                   && a.mountHead == b.mountHead && a.mountTail == b.mountTail && a.mountWings == b.mountWings && a.mountShiny == b.mountShiny
                   && a.boatWood == b.boatWood && a.helm == b.helm && a.hull == b.hull && a.pitch == b.pitch && a.roll == b.roll && a.scale == b.scale;
        }
        PlayerBase baseOf(const PlayerWire& wire) {
            PlayerBase base;
            base.id = wire.id;
            base.x = wire.x;
            base.y = wire.y;
            base.z = wire.z;
            base.yaw = wire.yaw;
            base.flags = wire.flags;
            base.restStamp = wire.restStamp;
            return base;
        }
        std::vector<uint8_t> encode(const SnapshotMessage& message) {
            Writer w = begin(MessageType::Snapshot);
            // (Room for all of it at once: grown a byte at a time it was allocated again and again.)
            w.reserve(64 + 10 * (message.players.size() + message.animals.size()));
            // The tick whole only until the client has acked one (then it knows the tick near enough for the low 16 bits).
            const uint32_t baseBack = message.baseTick != 0 && message.baseTick < message.tick && message.tick - message.baseTick <= 255 ? message.tick - message.baseTick : 0;
            w.u8(static_cast<uint8_t>(baseBack));
            if (baseBack == 0) {
                w.u32(message.tick);
            } else {
                w.u16(static_cast<uint16_t>(message.tick));
            }
            // The receiver's own player, exact (its position left out where the client has it).
            const EntityState own = message.entities.empty() ? EntityState() : message.entities[0];
            {
                w.var(own.id);
                const bool falling = own.verticalSpeed != 0.0f;
                const bool pushed = own.pushX != 0.0f || own.pushZ != 0.0f;
                const bool asClaimed = message.ownAsClaimed;
                const bool asBase = !asClaimed && message.ownAsBase && baseBack != 0;
                w.u8(static_cast<uint8_t>((falling ? 1 : 0) | (pushed ? 2 : 0) | (asClaimed ? 4 : 0) | (asBase ? 8 : 0)));
                w.u16(static_cast<uint16_t>(own.inputAck));
                if (!asClaimed && !asBase) {
                    w.dvec3(own.transform.position);
                }
                if (falling) {
                    w.f32(own.verticalSpeed);
                }
                if (pushed) {
                    w.f32(own.pushX);
                    w.f32(own.pushZ);
                }
                writeBody(w, own, true);
            }
            const int32_t ownUnits[3] = {unitsOf(own.transform.position.x), unitsOf(own.transform.position.y), unitsOf(own.transform.position.z)};
            // The others by id, each id as the step up from the one before (a crowd is a few hundred ids wide: a byte or two
            // each, not three).
            const size_t count = std::min(message.players.size(), MaxSnapshotPlayers);
            w.var(static_cast<uint32_t>(count));
            // (By id with the index beside it: sorting indices that looked up the ids went all over the entries.)
            thread_local std::vector<std::pair<uint32_t, uint32_t>> order;
            order.resize(count);
            for (size_t i = 0; i < count; i++) {
                order[i] = {message.players[i].id, static_cast<uint32_t>(i)};
            }
            // (The server's come in order already.)
            if (!std::is_sorted(order.begin(), order.end())) {
                std::sort(order.begin(), order.end());
            }
            uint32_t previous = 0;
            for (const auto& [orderId, i] : order) {
                const PlayerWire& now = message.players[i];
                const void* basePointer = i < message.playerBases.size() ? message.playerBases[i] : nullptr;
                uint32_t back = 0;
                const uint8_t mode = entryMode(message.tick, baseBack, basePointer, i < message.playerBaseTicks.size() ? message.playerBaseTicks[i] : 0, back);
                const PlayerBase* base = static_cast<const PlayerBase*>(basePointer);
                const int32_t at[3] = {now.x, now.y, now.z};
                const int32_t from[3] = {base != nullptr ? base->x : 0, base != nullptr ? base->y : 0, base != nullptr ? base->z : 0};
                const bool moved = base == nullptr || at[0] != from[0] || at[1] != from[1] || at[2] != from[2];
                const uint8_t form = moved ? positionForm(at, base != nullptr ? from : nullptr, ownUnits) : SmallFlat;
                uint8_t head = static_cast<uint8_t>(mode | (form << 6));
                if (moved) head |= EntryPosition;
                if (base == nullptr || now.yaw != base->yaw) head |= EntryYaw;
                if (base == nullptr || now.flags != base->flags) head |= EntryFlags;
                if (base == nullptr || now.restStamp != base->restStamp) head |= EntryRest;
                w.var(now.id - previous);
                previous = now.id;
                w.u8(head);
                if (mode == EntryFromBack) w.u8(static_cast<uint8_t>(back));
                if ((head & EntryPosition) != 0) writePosition(w, form, at, from, ownUnits);
                if ((head & EntryYaw) != 0) w.u8(now.yaw);
                if ((head & EntryFlags) != 0) w.u8(now.flags);
                if ((head & EntryRest) != 0) writeRest(w, now);
            }
            const size_t gone = std::min(message.gone.size(), MaxSnapshotGone);
            w.var(static_cast<uint32_t>(gone));
            // (In order, each the step up from the one before.)
            std::vector<uint32_t> goneSorted(message.gone.begin(), message.gone.begin() + static_cast<std::ptrdiff_t>(gone));
            std::sort(goneSorted.begin(), goneSorted.end());
            previous = 0;
            for (uint32_t id : goneSorted) {
                w.var(id - previous);
                previous = id;
            }
            const size_t animals = std::min<size_t>(message.animals.size(), MaxChickensPerMessage);
            w.u8(static_cast<uint8_t>(animals));
            thread_local std::vector<std::pair<uint32_t, uint32_t>> animalOrder;
            animalOrder.resize(animals);
            for (size_t i = 0; i < animals; i++) {
                animalOrder[i] = {message.animals[i].id, static_cast<uint32_t>(i)};
            }
            std::sort(animalOrder.begin(), animalOrder.end());
            previous = 0;
            for (const auto& [orderId, i] : animalOrder) {
                const AnimalWire& now = message.animals[i];
                const void* basePointer = i < message.animalBases.size() ? message.animalBases[i] : nullptr;
                if (basePointer != nullptr && !sameLasting(now, *static_cast<const AnimalWire*>(basePointer))) {
                    basePointer = nullptr;
                }
                uint32_t back = 0;
                const uint8_t mode = entryMode(message.tick, baseBack, basePointer, i < message.animalBaseTicks.size() ? message.animalBaseTicks[i] : 0, back);
                const AnimalWire* base = static_cast<const AnimalWire*>(basePointer);
                const int32_t at[3] = {now.x, now.y, now.z};
                const int32_t from[3] = {base != nullptr ? base->x : 0, base != nullptr ? base->y : 0, base != nullptr ? base->z : 0};
                const bool moved = base == nullptr || at[0] != from[0] || at[1] != from[1] || at[2] != from[2];
                const uint8_t form = moved ? positionForm(at, base != nullptr ? from : nullptr, ownUnits) : SmallFlat;
                uint8_t head = static_cast<uint8_t>(mode | (form << 6));
                if (moved) head |= EntryPosition;
                if (base == nullptr || now.yaw != base->yaw) head |= EntryYaw;
                if (base == nullptr || now.state != base->state) head |= EntryState;
                if (base == nullptr || now.health != base->health) head |= EntryHealth;
                const uint32_t number = now.id - ChickenIdBase;
                w.var(number - previous);
                previous = number;
                w.u8(head);
                if (mode == EntryFromBack) w.u8(static_cast<uint8_t>(back));
                if (base == nullptr) w.u8(now.species);
                if ((head & EntryPosition) != 0) writePosition(w, form, at, from, ownUnits);
                if ((head & EntryYaw) != 0) w.u8(now.yaw);
                if ((head & EntryState) != 0) w.u8(now.state);
                if ((head & EntryHealth) != 0) w.u8(now.health);
                if (base == nullptr) {
                    if ((now.state & ChickenState::Shaped) != 0) {
                        w.u8(now.growth);
                        w.u8(now.head);
                        w.u8(now.tail);
                        w.u8(now.wings);
                    }
                    if (Tomulo::Npc::person(now.species)) {
                        w.u16(static_cast<uint16_t>(static_cast<int16_t>(std::clamp(now.person.cellX, -32768, 32767))));
                        w.u16(static_cast<uint16_t>(static_cast<int16_t>(std::clamp(now.person.cellZ, -32768, 32767))));
                        w.u8(now.person.who);
                    }
                }
            }
            const size_t chickensGone = std::min<size_t>(message.chickensGone.size(), 255);
            w.u8(static_cast<uint8_t>(chickensGone));
            std::vector<uint32_t> chickensGoneSorted(message.chickensGone.begin(), message.chickensGone.begin() + static_cast<std::ptrdiff_t>(chickensGone));
            std::sort(chickensGoneSorted.begin(), chickensGoneSorted.end());
            previous = 0;
            for (uint32_t id : chickensGoneSorted) {
                w.var(id - ChickenIdBase - previous);
                previous = id - ChickenIdBase;
            }
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, SnapshotMessage& message, const SnapshotHistory* history) {
            Reader r(data, size);
            if (!expect(r, MessageType::Snapshot)) return false;
            const uint32_t baseBack = r.u8();
            if (baseBack == 0) {
                message.tick = r.u32();
            } else {
                // (Only with an ack, so the client has had a snapshot near this one.)
                if (history == nullptr || history->newestTick() == 0) return false;
                message.tick = nearestTo(history->newestTick(), r.u16());
            }
            message.entities.clear();
            message.players.clear();
            message.animals.clear();
            message.chickens.clear();
            message.missingBases = 0;
            EntityState own;
            own.id = r.var();
            const uint8_t moving = r.u8();
            own.inputAck = nearestTo(history != nullptr ? history->newestSequence() : 0, r.u16());
            message.ownAsClaimed = (moving & 4) != 0;
            message.ownAsBase = (moving & 8) != 0;
            if (message.ownAsClaimed || message.ownAsBase) {
                const glm::dvec3* known = history == nullptr ? nullptr : message.ownAsClaimed ? history->claim(own.inputAck) : history->own(message.tick - baseBack);
                if (known == nullptr || (message.ownAsBase && baseBack == 0)) return false;
                own.transform.position = *known;
            } else {
                own.transform.position = r.dvec3();
            }
            if ((moving & 1) != 0) {
                own.verticalSpeed = r.f32();
            }
            if ((moving & 2) != 0) {
                own.pushX = r.f32();
                own.pushZ = r.f32();
            }
            readBody(r, own, true);
            if (!r.ok()) return false;
            message.entities.push_back(own);
            const int32_t ownUnits[3] = {unitsOf(own.transform.position.x), unitsOf(own.transform.position.y), unitsOf(own.transform.position.z)};
            // What an entry is told from: the ticks back (0: whole), or false for a head that makes no sense.
            auto backOf = [&](uint8_t head, uint32_t& back) {
                const uint8_t mode = head & 3;
                back = mode == EntryFromBase ? baseBack : mode == EntryFromBack ? r.u8() : 0;
                return mode != 3 && (mode == EntryWhole || back != 0) && back <= message.tick;
            };
            const uint32_t count = r.var();
            if (count > MaxSnapshotPlayers) return false;
            uint32_t previous = 0;
            for (uint32_t i = 0; i < count && r.ok(); i++) {
                const uint32_t step = r.var();
                if (step == 0 && i > 0) return false;
                const uint32_t id = previous + step;
                previous = id;
                const uint8_t head = r.u8();
                uint32_t back = 0;
                if (!backOf(head, back)) return false;
                const uint8_t form = static_cast<uint8_t>(head >> 6);
                const PlayerWire* base = back != 0 && history != nullptr ? history->player(message.tick - back, id) : nullptr;
                if (back == 0 && ((head & (EntryPosition | EntryYaw | EntryFlags | EntryRest)) != (EntryPosition | EntryYaw | EntryFlags | EntryRest) || form < NearOwn)) {
                    return false;
                }
                PlayerWire wire = base != nullptr ? *base : PlayerWire();
                wire.id = id;
                if ((head & EntryPosition) != 0) {
                    const int32_t from[3] = {wire.x, wire.y, wire.z};
                    int32_t at[3];
                    readPosition(r, form, at, base != nullptr ? from : nullptr, ownUnits);
                    wire.x = at[0];
                    wire.y = at[1];
                    wire.z = at[2];
                }
                if ((head & EntryYaw) != 0) wire.yaw = r.u8();
                if ((head & EntryFlags) != 0) wire.flags = r.u8();
                if ((head & EntryRest) != 0) readRest(r, wire);
                if (back != 0 && base == nullptr) {
                    message.missingBases++;
                    continue;
                }
                message.players.push_back(wire);
                message.entities.push_back(entityOf(wire));
            }
            const uint32_t gone = r.var();
            if (gone > MaxSnapshotGone) return false;
            message.gone.clear();
            previous = 0;
            for (uint32_t i = 0; i < gone && r.ok(); i++) {
                previous += r.var();
                message.gone.push_back(previous);
            }
            const uint8_t animals = r.u8();
            if (!r.ok() || animals > MaxChickensPerMessage) return false;
            previous = 0;
            for (uint8_t i = 0; i < animals && r.ok(); i++) {
                const uint32_t number = previous + r.var();
                previous = number;
                if (number >= ChickenIdBase) return false;
                const uint32_t id = ChickenIdBase + number;
                const uint8_t head = r.u8();
                uint32_t back = 0;
                if (!backOf(head, back)) return false;
                const uint8_t form = static_cast<uint8_t>(head >> 6);
                const AnimalWire* base = back != 0 && history != nullptr ? history->animal(message.tick - back, id) : nullptr;
                if (back == 0 && ((head & (EntryPosition | EntryYaw | EntryState | EntryHealth)) != (EntryPosition | EntryYaw | EntryState | EntryHealth) || form < NearOwn)) {
                    return false;
                }
                AnimalWire wire = base != nullptr ? *base : AnimalWire();
                wire.id = id;
                if (back == 0) wire.species = r.u8();
                if ((head & EntryPosition) != 0) {
                    const int32_t from[3] = {wire.x, wire.y, wire.z};
                    int32_t at[3];
                    readPosition(r, form, at, base != nullptr ? from : nullptr, ownUnits);
                    wire.x = at[0];
                    wire.y = at[1];
                    wire.z = at[2];
                }
                if ((head & EntryYaw) != 0) wire.yaw = r.u8();
                if ((head & EntryState) != 0) wire.state = r.u8();
                if ((head & EntryHealth) != 0) wire.health = r.u8();
                if (back == 0) {
                    const bool shaped = (wire.state & ChickenState::Shaped) != 0;
                    wire.growth = shaped ? r.u8() : 255;
                    wire.head = shaped ? r.u8() : 255;
                    wire.tail = shaped ? r.u8() : 255;
                    wire.wings = shaped ? r.u8() : 255;
                    if (Tomulo::Npc::person(wire.species)) {
                        wire.person.cellX = static_cast<int16_t>(r.u16());
                        wire.person.cellZ = static_cast<int16_t>(r.u16());
                        wire.person.who = r.u8();
                    } else {
                        wire.person = Tomulo::Npc::Person();
                    }
                }
                if (back != 0 && base == nullptr) {
                    message.missingBases++;
                    continue;
                }
                const ChickenEntry chicken = entryOf(wire);
                const bool boss = isBoss(chicken.species);
                if (chicken.species >= Species::Count || (chicken.head != 255 && chicken.head >= Species::Count) || (chicken.tail != 255 && chicken.tail >= Species::Count) || (chicken.wings != 255 && chicken.wings >= Species::Count) || chicken.state > (boss ? BossState::Last : (chicken.species == Species::Crow || chicken.species == Species::Eagle || chicken.species == Species::Owl) ? ChickenState::Flying : ChickenState::Dead)) return false;
                message.animals.push_back(wire);
                message.chickens.push_back(chicken);
            }
            const uint8_t chickensGone = r.u8();
            message.chickensGone.clear();
            previous = 0;
            for (uint8_t i = 0; i < chickensGone && r.ok(); i++) {
                const uint32_t number = previous + r.var();
                previous = number;
                if (number >= ChickenIdBase) return false;
                message.chickensGone.push_back(ChickenIdBase + number);
            }
            return finish(r);
        }

        std::vector<uint8_t> encode(const ObjectAddMessage& message) {
            Writer w = begin(MessageType::ObjectAdd);
            w.u32(message.id);
            w.str(message.asset);
            w.dvec3(message.position);
            w.vec3(message.rotation);
            w.str(message.owner);
            return w.take();
        }
        std::vector<uint8_t> encode(const ObjectRemoveMessage& message) {
            Writer w = begin(MessageType::ObjectRemove);
            w.u32(message.id);
            return w.take();
        }
        std::vector<uint8_t> encode(const PlaceRequestMessage& message) {
            Writer w = begin(MessageType::PlaceRequest);
            w.u32(message.requestId);
            w.str(message.asset);
            w.dvec3(message.position);
            w.vec3(message.rotation);
            return w.take();
        }
        std::vector<uint8_t> encode(const RemoveRequestMessage& message) {
            Writer w = begin(MessageType::RemoveRequest);
            w.u32(message.requestId);
            w.u32(message.objectId);
            return w.take();
        }
        std::vector<uint8_t> encode(const RejectedMessage& message) {
            Writer w = begin(MessageType::Rejected);
            w.u32(message.requestId);
            w.u8(message.result);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, ObjectAddMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::ObjectAdd)) return false;
            message.id = r.u32();
            message.asset = r.str();
            message.position = r.dvec3();
            message.rotation = r.vec3();
            message.owner = r.str();
            return finish(r) && message.id != 0;
        }
        bool decode(const uint8_t* data, size_t size, ObjectRemoveMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::ObjectRemove)) return false;
            message.id = r.u32();
            return finish(r);
        }
        bool decode(const uint8_t* data, size_t size, PlaceRequestMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::PlaceRequest)) return false;
            message.requestId = r.u32();
            message.asset = r.str();
            message.position = r.dvec3();
            message.rotation = r.vec3();
            return finish(r);
        }
        bool decode(const uint8_t* data, size_t size, RemoveRequestMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::RemoveRequest)) return false;
            message.requestId = r.u32();
            message.objectId = r.u32();
            return finish(r);
        }
        bool decode(const uint8_t* data, size_t size, RejectedMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Rejected)) return false;
            message.requestId = r.u32();
            message.result = r.u8();
            return finish(r);
        }

        std::vector<uint8_t> encode(const TerrainRequestMessage& message) {
            Writer w = begin(MessageType::TerrainRequest);
            w.u32(message.requestId);
            w.u8(message.action);
            w.u8(message.tool);
            w.u8(message.material);
            w.dvec3(message.point);
            w.vec3(message.normal);
            w.u8(message.dumpTenths);
            w.f32(message.level);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, TerrainRequestMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::TerrainRequest)) return false;
            message.requestId = r.u32();
            message.action = r.u8();
            message.tool = r.u8();
            message.material = r.u8();
            message.point = r.dvec3();
            message.normal = r.vec3();
            message.dumpTenths = r.u8();
            message.level = r.f32();
            return finish(r) && message.action <= TerrainRequestMessage::Dump && message.material < Tomulo::Terrain::MaterialCount
                && message.dumpTenths >= Tomulo::Terrain::MinDumpTenths && message.dumpTenths <= Tomulo::Terrain::MaxDumpTenths;
        }
        namespace {
            // The voxels of a TerrainEdit or an AreaSync in order of index, each once (the last of one given twice), and
            // the water by column: each is sent as its difference from the one before.
            void writeVoxels(Writer& w, const std::vector<Tomulo::Terrain::VoxelChange>& given) {
                std::vector<Tomulo::Terrain::VoxelChange> changes = given;
                std::stable_sort(changes.begin(), changes.end(), [](const Tomulo::Terrain::VoxelChange& a, const Tomulo::Terrain::VoxelChange& b) { return a.index < b.index; });
                size_t kept = 0;
                for (size_t i = 0; i < changes.size(); i++) {
                    if (i + 1 < changes.size() && changes[i + 1].index == changes[i].index) {
                        continue;
                    }
                    changes[kept++] = changes[i];
                }
                changes.resize(kept);
                w.var(static_cast<uint32_t>(changes.size()));
                uint64_t last = 0;
                uint8_t fill = 0, material = 0;
                for (size_t i = 0; i < changes.size(); i++) {
                    const Tomulo::Terrain::VoxelChange& change = changes[i];
                    const bool same = i > 0 && change.fill == fill && change.material == material;
                    w.var64(((change.index - last) << 1) | (same ? 1u : 0u));
                    if (!same) {
                        w.u8(change.fill);
                        w.u8(change.material);
                    }
                    last = change.index;
                    fill = change.fill;
                    material = change.material;
                }
            }
            bool readVoxels(Reader& r, uint64_t limit, std::vector<Tomulo::Terrain::VoxelChange>& changes) {
                const uint32_t count = r.var();
                if (!r.ok() || count > r.left()) return false;
                changes.resize(count);
                uint64_t last = 0;
                uint8_t fill = 0, material = 0;
                for (uint32_t i = 0; i < count; i++) {
                    const uint64_t step = r.var64();
                    last += step >> 1;
                    if ((step & 1) == 0) {
                        fill = r.u8();
                        material = r.u8();
                    } else if (i == 0) {
                        return false;
                    }
                    changes[i] = {last, fill, material};
                    if (!r.ok() || last >= limit || material >= Tomulo::Terrain::MaterialCount || (i > 0 && step >> 1 == 0)) return false;
                }
                return true;
            }
            void writeWater(Writer& w, const std::vector<Tomulo::Terrain::WaterChange>& given) {
                std::vector<Tomulo::Terrain::WaterChange> water = given;
                std::stable_sort(water.begin(), water.end(), [](const Tomulo::Terrain::WaterChange& a, const Tomulo::Terrain::WaterChange& b) { return a.column < b.column; });
                size_t kept = 0;
                for (size_t i = 0; i < water.size(); i++) {
                    if (i + 1 < water.size() && water[i + 1].column == water[i].column) {
                        continue;
                    }
                    water[kept++] = water[i];
                }
                water.resize(kept);
                // Each column: its gap from the one before, how many layers, and each layer's floor (from the floor before
                // it, the last column's lowest for the first) and depth.
                w.var(static_cast<uint32_t>(water.size()));
                Tomulo::Terrain::ColumnIndex column = 0;
                uint32_t floor = 0;
                for (const Tomulo::Terrain::WaterChange& change : water) {
                    w.var64(change.column - column);
                    w.u8(change.stack.count);
                    uint32_t previous = floor;
                    for (int i = 0; i < change.stack.count; i++) {
                        const Tomulo::Terrain::WaterLayer& layer = change.stack.layers[static_cast<size_t>(i)];
                        w.zigzag(static_cast<int32_t>(layer.floor - previous));
                        w.var(layer.depth());
                        previous = layer.floor;
                        if (i == 0) {
                            floor = layer.floor;
                        }
                    }
                    column = change.column;
                }
            }
            bool readWater(Reader& r, uint64_t limit, std::vector<Tomulo::Terrain::WaterChange>& water) {
                const uint32_t count = r.var();
                if (!r.ok() || count > r.left()) return false;
                water.resize(count);
                Tomulo::Terrain::ColumnIndex column = 0;
                uint32_t floor = 0;
                for (uint32_t i = 0; i < count; i++) {
                    const uint64_t step = r.var64();
                    column += step;
                    Tomulo::Terrain::WaterChange change;
                    change.column = column;
                    const uint8_t layers = r.u8();
                    if (!r.ok() || layers > Tomulo::Terrain::MaxWaterLayers) return false;
                    change.stack.count = layers;
                    uint32_t previous = floor;
                    for (int k = 0; k < layers; k++) {
                        const uint32_t at = previous + static_cast<uint32_t>(r.zigzag());
                        const uint32_t depth = r.var();
                        change.stack.layers[static_cast<size_t>(k)] = {at, at + depth};
                        previous = at;
                        if (k == 0) {
                            floor = at;
                        }
                    }
                    water[i] = change;
                    if (!r.ok() || column >= limit || (i > 0 && step == 0)) return false;
                }
                return true;
            }
        }
        std::vector<uint8_t> encode(const TerrainEditMessage& message) {
            Writer w = begin(MessageType::TerrainEdit);
            w.u32(message.requestId);
            w.u32(message.playerId);
            w.u8(message.kind);
            w.u8(message.material);
            w.dvec3(message.center);
            writeVoxels(w, message.changes);
            writeWater(w, message.water);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, TerrainEditMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::TerrainEdit)) return false;
            message.requestId = r.u32();
            message.playerId = r.u32();
            message.kind = r.u8();
            message.material = r.u8();
            message.center = r.dvec3();
            if (!readVoxels(r, Tomulo::Terrain::VoxelCount, message.changes)) return false;
            if (!readWater(r, static_cast<uint64_t>(Tomulo::Terrain::SizeX) * static_cast<uint64_t>(Tomulo::Terrain::SizeZ), message.water)) return false;
            return finish(r) && message.kind <= static_cast<uint8_t>(Tomulo::Terrain::EditKind::Flow);
        }
        std::vector<uint8_t> encodeWaterFlow(const TerrainEditMessage& message) {
            Writer w = begin(MessageType::WaterFlow);
            writeWater(w, message.water);
            return w.take();
        }
        bool decodeWaterFlow(const uint8_t* data, size_t size, TerrainEditMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::WaterFlow)) return false;
            message = TerrainEditMessage();
            message.kind = static_cast<uint8_t>(Tomulo::Terrain::EditKind::Flow);
            message.material = Tomulo::Terrain::Water;
            if (!readWater(r, static_cast<uint64_t>(Tomulo::Terrain::SizeX) * static_cast<uint64_t>(Tomulo::Terrain::SizeZ), message.water)) return false;
            return finish(r);
        }
        namespace {
            // An area's voxels by their index in it (x + AreaVoxels (z + AreaVoxels y), x and z from its corner), and back.
            uint64_t inArea(Tomulo::Terrain::VoxelIndex index, int areaX, int areaZ) {
                int x, y, z;
                Tomulo::Terrain::Field::coords(index, x, y, z);
                const uint64_t side = Tomulo::Terrain::AreaVoxels;
                return static_cast<uint64_t>(x - areaX * Tomulo::Terrain::AreaVoxels)
                       + side * (static_cast<uint64_t>(z - areaZ * Tomulo::Terrain::AreaVoxels) + side * static_cast<uint64_t>(y));
            }
            Tomulo::Terrain::VoxelIndex fromArea(uint64_t local, int areaX, int areaZ) {
                const uint64_t side = Tomulo::Terrain::AreaVoxels;
                const int x = static_cast<int>(local % side) + areaX * Tomulo::Terrain::AreaVoxels;
                const int z = static_cast<int>((local / side) % side) + areaZ * Tomulo::Terrain::AreaVoxels;
                const int y = static_cast<int>(local / (side * side));
                return Tomulo::Terrain::Field::index(x, y, z);
            }
            // The rotation code of an AreaObject: a yaw of (k - 4) x 90 degrees alone is k (1 to 7), anything else 0.
            uint8_t rotationCode(const glm::vec3& rotation) {
                if (rotation.x != 0.0f || rotation.z != 0.0f) {
                    return 0;
                }
                for (int k = 1; k <= 7; k++) {
                    if (rotation.y == static_cast<float>((k - 4) * 90)) {
                        return static_cast<uint8_t>(k);
                    }
                }
                return 0;
            }
        }
        std::vector<uint8_t> encode(const AreaSyncMessage& message) {
            Writer w = begin(MessageType::AreaSync);
            w.u16(message.areaX);
            w.u16(message.areaZ);
            // The assets and the owners once each, the objects by id.
            std::vector<const AreaObject*> objects;
            for (const AreaObject& object : message.objects) {
                objects.push_back(&object);
            }
            std::sort(objects.begin(), objects.end(), [](const AreaObject* a, const AreaObject* b) { return a->id < b->id; });
            std::map<std::string, uint32_t> assets, owners;
            std::vector<const std::string*> assetList, ownerList;
            for (const AreaObject* object : objects) {
                if (assets.emplace(object->asset, static_cast<uint32_t>(assetList.size())).second) assetList.push_back(&object->asset);
                if (owners.emplace(object->owner, static_cast<uint32_t>(ownerList.size())).second) ownerList.push_back(&object->owner);
            }
            w.var(static_cast<uint32_t>(assetList.size()));
            for (const std::string* asset : assetList) w.str(*asset);
            w.var(static_cast<uint32_t>(ownerList.size()));
            for (const std::string* owner : ownerList) w.str(*owner);
            w.var(static_cast<uint32_t>(objects.size()));
            uint32_t lastId = 0;
            for (const AreaObject* object : objects) {
                w.var(object->id - lastId);
                lastId = object->id;
                w.var(assets[object->asset]);
                w.var(owners[object->owner]);
                const uint8_t rotation = rotationCode(object->rotation);
                const bool hasText = !object->text.empty();
                w.u8(static_cast<uint8_t>((object->open ? 1 : 0) | (rotation << 1) | (hasText ? 0x10 : 0)));
                w.dvec3(object->position);
                if (rotation == 0) {
                    w.vec3(object->rotation);
                }
                if (hasText) {
                    w.str(object->text);
                }
            }
            std::vector<Tomulo::Terrain::VoxelChange> changes = message.changes;
            for (Tomulo::Terrain::VoxelChange& change : changes) {
                change.index = inArea(change.index, message.areaX, message.areaZ);
            }
            writeVoxels(w, changes);
            std::vector<Tomulo::Terrain::WaterChange> water = message.water;
            for (Tomulo::Terrain::WaterChange& change : water) {
                const uint32_t x = static_cast<uint32_t>(change.column % Tomulo::Terrain::SizeX) - static_cast<uint32_t>(message.areaX * Tomulo::Terrain::AreaVoxels);
                const uint32_t z = static_cast<uint32_t>(change.column / Tomulo::Terrain::SizeX) - static_cast<uint32_t>(message.areaZ * Tomulo::Terrain::AreaVoxels);
                change.column = x + static_cast<uint32_t>(Tomulo::Terrain::AreaVoxels) * z;
            }
            writeWater(w, water);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, AreaSyncMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::AreaSync)) return false;
            message.areaX = r.u16();
            message.areaZ = r.u16();
            if (!r.ok() || message.areaX >= Tomulo::Terrain::AreasX || message.areaZ >= Tomulo::Terrain::AreasZ) return false;
            std::vector<std::string> assets, owners;
            uint32_t count = r.var();
            if (count > r.left()) return false;
            for (uint32_t i = 0; i < count; i++) assets.push_back(r.str());
            count = r.var();
            if (count > r.left()) return false;
            for (uint32_t i = 0; i < count; i++) owners.push_back(r.str());
            count = r.var();
            if (count > r.left()) return false;
            message.objects.resize(count);
            uint32_t lastId = 0;
            for (AreaObject& object : message.objects) {
                object.id = lastId + r.var();
                lastId = object.id;
                const uint32_t asset = r.var();
                const uint32_t owner = r.var();
                const uint8_t flags = r.u8();
                object.position = r.dvec3();
                const uint8_t rotation = static_cast<uint8_t>((flags >> 1) & 0x7);
                object.rotation = rotation == 0 ? r.vec3() : glm::vec3(0.0f, static_cast<float>((rotation - 4) * 90), 0.0f);
                object.open = (flags & 1) != 0;
                if ((flags & 0x10) != 0) {
                    object.text = r.str();
                }
                if (!r.ok() || object.id == 0 || asset >= assets.size() || owner >= owners.size() || rotation > 7
                    || !std::isfinite(object.position.x) || !std::isfinite(object.position.y) || !std::isfinite(object.position.z)
                    || !std::isfinite(object.rotation.x) || !std::isfinite(object.rotation.y) || !std::isfinite(object.rotation.z)) {
                    return false;
                }
                object.asset = assets[asset];
                object.owner = owners[owner];
            }
            const uint64_t side = Tomulo::Terrain::AreaVoxels;
            if (!readVoxels(r, side * side * static_cast<uint64_t>(Tomulo::Terrain::SizeY), message.changes)) return false;
            for (Tomulo::Terrain::VoxelChange& change : message.changes) {
                change.index = fromArea(change.index, message.areaX, message.areaZ);
            }
            if (!readWater(r, side * side, message.water)) return false;
            for (Tomulo::Terrain::WaterChange& change : message.water) {
                const uint32_t x = static_cast<uint32_t>(change.column % side) + static_cast<uint32_t>(message.areaX * Tomulo::Terrain::AreaVoxels);
                const uint32_t z = static_cast<uint32_t>(change.column / side) + static_cast<uint32_t>(message.areaZ * Tomulo::Terrain::AreaVoxels);
                change.column = static_cast<Tomulo::Terrain::ColumnIndex>(z) * Tomulo::Terrain::SizeX + x;
            }
            return finish(r);
        }
        std::vector<uint8_t> encode(const ChopRequestMessage& message) {
            Writer w = begin(MessageType::ChopRequest);
            w.u32(message.requestId);
            w.u32(static_cast<uint32_t>(message.xMm));
            w.u32(static_cast<uint32_t>(message.zMm));
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, ChopRequestMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::ChopRequest)) return false;
            message.requestId = r.u32();
            message.xMm = static_cast<int32_t>(r.u32());
            message.zMm = static_cast<int32_t>(r.u32());
            return finish(r);
        }
        std::vector<uint8_t> encode(const TreeFelledMessage& message) {
            Writer w = begin(MessageType::TreeFelled);
            w.u8(message.animate);
            uint16_t count = static_cast<uint16_t>(std::min<size_t>(message.trees.size(), MaxFelledTrees));
            w.u16(count);
            for (uint16_t i = 0; i < count; i++) {
                w.u32(static_cast<uint32_t>(message.trees[i].xMm));
                w.u32(static_cast<uint32_t>(message.trees[i].zMm));
                w.f32(message.trees[i].direction);
                w.u32(static_cast<uint32_t>(message.trees[i].age));
            }
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, TreeFelledMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::TreeFelled)) return false;
            message.animate = r.u8();
            uint16_t count = r.u16();
            if (!r.ok() || count > MaxFelledTrees) return false;
            message.trees.resize(count);
            for (auto& entry : message.trees) {
                entry.xMm = static_cast<int32_t>(r.u32());
                entry.zMm = static_cast<int32_t>(r.u32());
                entry.direction = r.f32();
                entry.age = static_cast<int32_t>(r.u32());
            }
            return finish(r) && message.animate <= 2;
        }
        static void writeInventory(Writer& w, const Tomulo::Terrain::Inventory& inventory) {
            uint8_t kinds = 0;
            for (int m = 1; m < Tomulo::Terrain::MaterialCount; m++) {
                kinds += inventory.units[static_cast<size_t>(m)] > 0 ? 1 : 0;
            }
            w.u8(kinds);
            for (int m = 1; m < Tomulo::Terrain::MaterialCount; m++) {
                if (inventory.units[static_cast<size_t>(m)] > 0) {
                    w.u8(static_cast<uint8_t>(m));
                    w.u32(inventory.units[static_cast<size_t>(m)]);
                }
            }
            for (uint32_t pieces : inventory.woods) {
                w.u32(pieces);
            }
            for (uint32_t pieces : inventory.loot) {
                w.u32(pieces);
            }
            for (uint32_t count : inventory.tools) {
                w.u32(count);
            }
            for (uint32_t count : inventory.pickaxeTiers) {
                w.u32(count);
            }
            for (uint32_t count : inventory.axeTiers) {
                w.u32(count);
            }
            for (uint32_t count : inventory.chisels) {
                w.u32(count);
            }
            for (uint32_t count : inventory.buckets) {
                w.u32(count);
            }
            w.u32(inventory.levellers);
            w.u32(inventory.table > 0 ? 1u : 0u);
            for (uint32_t pieces : inventory.built) {
                w.u32(pieces);
            }
            // The sculptures: one bit per place.
            uint32_t statues = 0;
            for (size_t i = 0; i < inventory.statues.size(); i++) {
                statues |= inventory.statues[i] > 0 ? (1u << i) : 0u;
            }
            w.u32(statues);
            // The armour worn: the kind on each piece, and a u16 that held the hits it still took when armour wore out
            // (always 0 now; kept so older clients still read the message).
            for (size_t i = 0; i < inventory.worn.size(); i++) {
                w.u16(inventory.worn[i]);
                w.u16(0);
            }
            w.u16(inventory.shield);
            w.u16(inventory.shieldLeft);
            // The jewellery worn: the ring's kind and the necklace's.
            for (Tomulo::Terrain::ItemKind kind : inventory.jewellery) {
                w.u16(kind);
            }
        }
        static bool readInventory(Reader& r, Tomulo::Terrain::Inventory& inventory) {
            inventory = Tomulo::Terrain::Inventory();
            const uint8_t kinds = r.u8();
            for (uint8_t i = 0; i < kinds && r.ok(); i++) {
                const uint8_t material = r.u8();
                const uint32_t units = r.u32();
                if (material == 0 || material >= Tomulo::Terrain::MaterialCount) return false;
                inventory.units[material] = units;
            }
            for (uint32_t& pieces : inventory.woods) {
                pieces = r.u32();
            }
            for (uint32_t& pieces : inventory.loot) {
                pieces = r.u32();
            }
            for (uint32_t& count : inventory.tools) {
                count = r.u32();
            }
            for (uint32_t& count : inventory.pickaxeTiers) {
                count = r.u32();
            }
            for (uint32_t& count : inventory.axeTiers) {
                count = r.u32();
            }
            for (uint32_t& count : inventory.chisels) {
                count = r.u32();
            }
            for (uint32_t& count : inventory.buckets) {
                count = r.u32();
            }
            inventory.levellers = r.u32();
            inventory.table = r.u32() > 0 ? 1u : 0u;
            for (uint32_t& pieces : inventory.built) {
                pieces = r.u32();
            }
            const uint32_t statues = r.u32();
            for (size_t i = 0; i < inventory.statues.size(); i++) {
                inventory.statues[i] = (statues >> i) & 1u;
            }
            for (size_t i = 0; i < inventory.worn.size(); i++) {
                inventory.worn[i] = r.u16();
                r.u16();
            }
            inventory.shield = r.u16();
            inventory.shieldLeft = r.u16();
            for (Tomulo::Terrain::ItemKind& kind : inventory.jewellery) {
                kind = r.u16();
            }
            return true;
        }
        std::vector<uint8_t> encode(const InventoryMessage& message) {
            Writer w = begin(MessageType::Inventory);
            writeInventory(w, message.inventory);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, InventoryMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Inventory)) return false;
            if (!readInventory(r, message.inventory)) return false;
            return finish(r);
        }
        std::vector<uint8_t> encode(const StorageRequestMessage& message) {
            Writer w = begin(MessageType::StorageRequest);
            w.u8(message.action);
            w.u32(message.chest);
            w.u8(message.toChest ? 1 : 0);
            w.u16(message.kind);
            w.u32(message.items);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, StorageRequestMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::StorageRequest)) return false;
            message.action = r.u8();
            message.chest = r.u32();
            const uint8_t toChest = r.u8();
            message.kind = r.u16();
            message.items = r.u32();
            if (message.action < StorageRequestMessage::Open || message.action > StorageRequestMessage::Move || toChest > 1) return false;
            message.toChest = toChest == 1;
            return finish(r);
        }
        std::vector<uint8_t> encode(const StorageMessage& message) {
            Writer w = begin(MessageType::Storage);
            w.u32(message.chest);
            writeInventory(w, message.contents);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, StorageMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Storage)) return false;
            message.chest = r.u32();
            if (!readInventory(r, message.contents)) return false;
            return finish(r);
        }
        std::vector<uint8_t> encode(const DoorMessage& message) {
            Writer w = begin(MessageType::Door);
            w.u32(message.door);
            w.u8(message.open ? 1 : 0);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, DoorMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Door)) return false;
            message.door = r.u32();
            const uint8_t open = r.u8();
            if (open > 1) return false;
            message.open = open == 1;
            return finish(r);
        }
        std::vector<uint8_t> encode(const SignMessage& message) {
            Writer w = begin(MessageType::Sign);
            w.u32(message.sign);
            w.str(message.text);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, SignMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Sign)) return false;
            message.sign = r.u32();
            message.text = r.str();
            return finish(r);
        }
        std::vector<uint8_t> encode(const SeatMessage& message) {
            Writer w = begin(MessageType::Seat);
            w.u32(message.object);
            return w.take();
        }
        std::vector<uint8_t> encode(const SculptRequestMessage& message) {
            Writer w = begin(MessageType::SculptRequest);
            w.u32(message.table);
            w.u8(message.action);
            w.u16(message.filled);
            w.u16(message.empty);
            w.u8(message.radius);
            w.u8(message.material);
            w.u8(message.shape);
            w.u8(message.mirror);
            w.dvec3(message.ground);
            w.f32(message.groundYaw);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, SculptRequestMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::SculptRequest)) return false;
            message.table = r.u32();
            message.action = r.u8();
            message.filled = r.u16();
            message.empty = r.u16();
            message.radius = r.u8();
            message.material = r.u8();
            message.shape = r.u8();
            message.mirror = r.u8();
            message.ground = r.dvec3();
            message.groundYaw = r.f32();
            return finish(r) && message.action <= SculptRequestMessage::Undo && message.shape < Tomulo::Sculpt::ShapeCount
                && (message.mirror & ~Tomulo::Sculpt::MirrorBoth) == 0 && std::isfinite(message.ground.x) && std::isfinite(message.ground.y)
                && std::isfinite(message.ground.z) && std::isfinite(message.groundYaw);
        }
        std::vector<uint8_t> encode(const SculptMessage& message) {
            Writer w = begin(MessageType::Sculpt);
            w.u32(message.table);
            w.u8(message.whole ? 1 : 0);
            const auto& list = message.whole ? message.runs : message.changes;
            w.u16(static_cast<uint16_t>(std::min<size_t>(list.size(), 65535)));
            for (size_t i = 0; i < list.size() && i < 65535; i++) {
                w.u16(list[i].first);
                w.u8(list[i].second);
            }
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, SculptMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Sculpt)) return false;
            message.table = r.u32();
            const uint8_t whole = r.u8();
            if (whole > 1) return false;
            message.whole = whole == 1;
            const uint16_t count = r.u16();
            auto& list = message.whole ? message.runs : message.changes;
            list.clear();
            for (uint16_t i = 0; i < count; i++) {
                const uint16_t first = r.u16();
                const uint8_t second = r.u8();
                list.push_back({first, second});
            }
            return finish(r);
        }
        std::vector<uint8_t> encode(const SculptConfigMessage& message) {
            Writer w = begin(MessageType::SculptConfig);
            w.u32(message.table);
            w.u8(message.slot);
            w.u8(message.behavior);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, SculptConfigMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::SculptConfig)) return false;
            message.table = r.u32();
            message.slot = r.u8();
            message.behavior = r.u8();
            return finish(r) && message.slot <= 1 && message.behavior < Tomulo::Sculpt::BehaviorCount;
        }
        std::vector<uint8_t> encode(const SculptUseMessage& message) {
            Writer w = begin(MessageType::SculptUse);
            w.u32(message.table);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, SculptUseMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::SculptUse)) return false;
            message.table = r.u32();
            return finish(r);
        }
        std::vector<uint8_t> encode(const SculptStateMessage& message) {
            Writer w = begin(MessageType::SculptState);
            w.u32(message.table);
            w.u8(message.state.behaviors[0]);
            w.u8(message.state.behaviors[1]);
            w.u8(message.state.lit ? 1 : 0);
            w.u8(message.state.spinning ? 1 : 0);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, SculptStateMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::SculptState)) return false;
            message.table = r.u32();
            message.state.behaviors[0] = r.u8();
            message.state.behaviors[1] = r.u8();
            message.state.lit = r.u8() != 0;
            message.state.spinning = r.u8() != 0;
            return finish(r) && message.state.behaviors[0] < Tomulo::Sculpt::BehaviorCount && message.state.behaviors[1] < Tomulo::Sculpt::BehaviorCount;
        }
        std::vector<uint8_t> encode(const StatuePackMessage& message) {
            Writer w = begin(MessageType::StatuePack);
            w.u32(message.table);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, StatuePackMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::StatuePack)) return false;
            message.table = r.u32();
            return finish(r);
        }
        std::vector<uint8_t> encode(const CloneMessage& message) {
            Writer w = begin(MessageType::Clone);
            w.u32(message.machine);
            w.u8(message.place);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, CloneMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Clone)) return false;
            message.machine = r.u32();
            message.place = r.u8();
            return finish(r) && message.place < Tomulo::Terrain::StatueSlots;
        }
        std::vector<uint8_t> encode(const BirthDateMessage& message) {
            Writer w = begin(MessageType::BirthDate);
            w.str(message.sealed);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, BirthDateMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::BirthDate)) return false;
            message.sealed = r.str();
            return finish(r);
        }
        std::vector<uint8_t> encode(const DismantleMessage& message) {
            Writer w = begin(MessageType::Dismantle);
            w.u32(message.machine);
            w.u16(message.kind);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, DismantleMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Dismantle)) return false;
            message.machine = r.u32();
            message.kind = r.u16();
            return finish(r) && message.kind != 0;
        }
        std::vector<uint8_t> encode(const StatuesMessage& message) {
            Writer w = begin(MessageType::Statues);
            w.u16(message.count);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, StatuesMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Statues)) return false;
            message.count = r.u16();
            return finish(r);
        }
        std::vector<uint8_t> encode(const StatueInfoMessage& message) {
            Writer w = begin(MessageType::StatueInfo);
            w.u8(message.source);
            w.u8(message.place);
            w.u8(message.present ? 1 : 0);
            w.str(message.name);
            w.u8(message.behaviors[0]);
            w.u8(message.behaviors[1]);
            w.u16(static_cast<uint16_t>(std::min<size_t>(message.runs.size(), 65535)));
            for (size_t i = 0; i < message.runs.size() && i < 65535; i++) {
                w.u16(message.runs[i].first);
                w.u8(message.runs[i].second);
            }
            w.u8(message.blueprint ? 1 : 0);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, StatueInfoMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::StatueInfo)) return false;
            message.source = r.u8();
            message.place = r.u8();
            message.present = r.u8() != 0;
            message.name = r.str();
            message.behaviors[0] = r.u8();
            message.behaviors[1] = r.u8();
            const uint16_t count = r.u16();
            message.runs.clear();
            for (uint16_t i = 0; i < count && r.ok(); i++) {
                const uint16_t first = r.u16();
                const uint8_t second = r.u8();
                message.runs.push_back({first, second});
            }
            message.blueprint = r.u8() != 0;
            return finish(r) && message.source <= StatueInfoMessage::InPartnerOffer
                && (message.place < Tomulo::Terrain::StatueSlots || message.place == StatueInfoMessage::ClearAll);
        }
        std::vector<uint8_t> encode(const StatueNameMessage& message) {
            Writer w = begin(MessageType::StatueName);
            w.u8(message.place);
            w.str(message.name);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, StatueNameMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::StatueName)) return false;
            message.place = r.u8();
            message.name = r.str();
            return finish(r) && message.place < Tomulo::Terrain::StatueSlots;
        }
        std::vector<uint8_t> encode(const ContinuumBeastsMessage& message) {
            Writer w = begin(MessageType::ContinuumBeasts);
            const size_t count = std::min(message.beasts.size(), ContinuumBeastsMessage::MaxBeasts);
            w.var(static_cast<uint32_t>(count));
            for (size_t i = 0; i < count; i++) {
                w.str(message.beasts[i].id);
                w.text(message.beasts[i].record);
                w.text(message.beasts[i].glb);
            }
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, ContinuumBeastsMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::ContinuumBeasts)) return false;
            const uint32_t count = r.var();
            if (count > ContinuumBeastsMessage::MaxBeasts) return false;
            message.beasts.clear();
            for (uint32_t i = 0; i < count && r.ok(); i++) {
                ContinuumBeastsMessage::Beast beast;
                beast.id = r.str();
                beast.record = r.text();
                beast.glb = r.text();
                message.beasts.push_back(std::move(beast));
            }
            return finish(r);
        }
        std::vector<uint8_t> encode(const ContinuumLooksMessage& message) {
            Writer w = begin(MessageType::ContinuumLooks);
            const size_t looks = std::min(message.looks.size(), ContinuumLooksMessage::MaxLooks);
            w.var(static_cast<uint32_t>(looks));
            for (size_t i = 0; i < looks; i++) {
                w.str(message.looks[i].name);
                w.u8(message.looks[i].width);
                w.u8(message.looks[i].height);
                w.text(message.looks[i].rgba);
            }
            const size_t foes = std::min(message.foes.size(), ContinuumLooksMessage::MaxFoes);
            w.var(static_cast<uint32_t>(foes));
            for (size_t i = 0; i < foes; i++) {
                w.u32(message.foes[i].animal);
                w.u8(message.foes[i].look);
                w.u8(message.foes[i].tall);
            }
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, ContinuumLooksMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::ContinuumLooks)) return false;
            message = ContinuumLooksMessage();
            const uint32_t looks = r.var();
            if (looks > ContinuumLooksMessage::MaxLooks) return false;
            for (uint32_t i = 0; i < looks && r.ok(); i++) {
                ContinuumLooksMessage::Look look;
                look.name = r.str();
                look.width = r.u8();
                look.height = r.u8();
                look.rgba = r.text();
                if (look.width == 0 || look.height == 0 || look.width > ContinuumLooksMessage::MaxSide || look.height > ContinuumLooksMessage::MaxSide
                    || look.rgba.size() != static_cast<size_t>(look.width) * look.height * 4) return false;
                message.looks.push_back(std::move(look));
            }
            const uint32_t foes = r.var();
            if (foes > ContinuumLooksMessage::MaxFoes) return false;
            for (uint32_t i = 0; i < foes && r.ok(); i++) {
                ContinuumLooksMessage::Foe foe;
                foe.animal = r.u32();
                foe.look = r.u8();
                foe.tall = r.u8();
                if (foe.look >= message.looks.size() || foe.tall == 0) return false;
                message.foes.push_back(foe);
            }
            return finish(r);
        }
        std::vector<uint8_t> encode(const DestroyMessage& message) {
            Writer w = begin(MessageType::Destroy);
            w.u16(message.kind);
            w.u32(message.items);
            return w.take();
        }
        std::vector<uint8_t> encode(const FishMessage& message) {
            Writer w = begin(MessageType::Fish);
            w.u8(message.action);
            w.dvec3(message.point);
            w.f32(message.seconds);
            w.u8(message.kind);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, FishMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Fish)) return false;
            message.action = r.u8();
            message.point = r.dvec3();
            message.seconds = r.f32();
            message.kind = r.u8();
            return finish(r) && message.action <= FishMessage::Release && std::isfinite(message.point.x) && std::isfinite(message.point.y)
                   && std::isfinite(message.point.z) && std::isfinite(message.seconds);
        }
        std::vector<uint8_t> encode(const NoticeRequestMessage& message) {
            Writer w = begin(MessageType::NoticeRequest);
            w.u8(message.action);
            w.u32(message.board);
            w.u32(message.notice);
            w.u16(message.wantKind);
            w.u32(message.wantCount);
            w.u16(message.payKind);
            w.u32(message.payCount);
            w.str(message.text);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, NoticeRequestMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::NoticeRequest)) return false;
            message.action = r.u8();
            message.board = r.u32();
            message.notice = r.u32();
            message.wantKind = r.u16();
            message.wantCount = r.u32();
            message.payKind = r.u16();
            message.payCount = r.u32();
            message.text = r.str();
            return finish(r) && message.action <= NoticeRequestMessage::Remove;
        }
        std::vector<uint8_t> encode(const MarketRequestMessage& message) {
            Writer w = begin(MessageType::MarketRequest);
            w.u8(message.action);
            w.u32(message.stall);
            w.u32(message.lot);
            w.u16(message.kind);
            w.u32(message.count);
            w.u64(message.price);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, MarketRequestMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::MarketRequest)) return false;
            message.action = r.u8();
            message.stall = r.u32();
            message.lot = r.u32();
            message.kind = r.u16();
            message.count = r.u32();
            message.price = r.u64();
            return finish(r) && message.action >= MarketRequestMessage::Open && message.action <= MarketRequestMessage::Buy;
        }
        std::vector<uint8_t> encode(const MarketMessage& message) {
            Writer w = begin(MessageType::Market);
            w.u32(message.stall);
            w.str(message.owner);
            w.str(message.payTo);
            const size_t count = std::min(message.lots.size(), Tomulo::Market::Slots);
            w.u8(static_cast<uint8_t>(count));
            for (size_t i = 0; i < count; i++) {
                const Tomulo::Market::Lot& lot = message.lots[i];
                w.u32(lot.id);
                w.u16(lot.kind);
                w.u32(lot.count);
                w.u64(lot.price);
                w.u8(lot.held != 0 ? 1 : 0);
            }
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, MarketMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Market)) return false;
            message.stall = r.u32();
            message.owner = r.str();
            message.payTo = r.str();
            const uint8_t count = r.u8();
            if (count > Tomulo::Market::Slots) return false;
            message.lots.clear();
            for (uint8_t i = 0; i < count; i++) {
                Tomulo::Market::Lot lot;
                lot.id = r.u32();
                lot.kind = r.u16();
                lot.count = r.u32();
                lot.price = r.u64();
                lot.held = r.u8();
                message.lots.push_back(lot);
            }
            return finish(r);
        }
        std::vector<uint8_t> encode(const MarketSoldMessage& message) {
            Writer w = begin(MessageType::MarketSold);
            w.u16(message.kind);
            w.u32(message.count);
            w.str(message.buyer);
            w.u64(message.price);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, MarketSoldMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::MarketSold)) return false;
            message.kind = r.u16();
            message.count = r.u32();
            message.buyer = r.str();
            message.price = r.u64();
            return finish(r);
        }
        std::vector<uint8_t> encode(const NoticesMessage& message) {
            Writer w = begin(MessageType::Notices);
            w.u32(message.board);
            const size_t count = std::min<size_t>(message.notices.size(), 255);
            w.u8(static_cast<uint8_t>(count));
            for (size_t i = 0; i < count; i++) {
                const Tomulo::Notices::Notice& notice = message.notices[i];
                w.u32(notice.id);
                w.str(notice.poster);
                w.u16(notice.wantKind);
                w.u32(notice.wantCount);
                w.u16(notice.payKind);
                w.u32(notice.payCount);
                w.u8(notice.filled ? 1 : 0);
                w.str(notice.filler);
                w.str(notice.text);
            }
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, NoticesMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Notices)) return false;
            message.board = r.u32();
            const uint8_t count = r.u8();
            message.notices.clear();
            for (uint8_t i = 0; i < count && r.ok(); i++) {
                Tomulo::Notices::Notice notice;
                notice.id = r.u32();
                notice.poster = r.str();
                notice.wantKind = r.u16();
                notice.wantCount = r.u32();
                notice.payKind = r.u16();
                notice.payCount = r.u32();
                notice.filled = r.u8() != 0;
                notice.filler = r.str();
                notice.text = r.str();
                message.notices.push_back(notice);
            }
            return finish(r);
        }
        std::vector<uint8_t> encode(const SkillRequestMessage& message) {
            Writer w = begin(MessageType::SkillRequest);
            w.u8(message.skill);
            w.u8(message.weapon);
            w.f32(message.yaw);
            w.u8(message.style);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, SkillRequestMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::SkillRequest)) return false;
            message.skill = r.u8();
            message.weapon = r.u8();
            message.yaw = r.f32();
            message.style = r.u8();
            return finish(r) && message.skill < Tomulo::Combat::SkillCount && std::isfinite(message.yaw) && message.style < Tomulo::Combat::StyleCount;
        }
        std::vector<uint8_t> encode(const SkillMessage& message) {
            Writer w = begin(MessageType::Skill);
            w.u32(message.id);
            w.u8(message.skill);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, SkillMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Skill)) return false;
            message.id = r.u32();
            message.skill = r.u8();
            return finish(r) && message.skill < Tomulo::Combat::SkillCount;
        }
        std::vector<uint8_t> encode(const EquipMessage& message) {
            Writer w = begin(MessageType::Equip);
            w.u8(message.piece);
            w.u16(message.kind);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, EquipMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Equip)) return false;
            message.piece = r.u8();
            message.kind = r.u16();
            return finish(r) && message.piece <= Tomulo::Combat::ShieldSlot;
        }
        std::vector<uint8_t> encode(const ShootRequestMessage& message) {
            Writer w = begin(MessageType::ShootRequest);
            w.f32(message.draw);
            w.vec3(message.direction);
            w.u16(message.bow);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, ShootRequestMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::ShootRequest)) return false;
            message.draw = r.f32();
            message.direction = r.vec3();
            message.bow = r.u16();
            return finish(r) && std::isfinite(message.draw) && std::isfinite(message.direction.x) && std::isfinite(message.direction.y)
                   && std::isfinite(message.direction.z) && glm::length(message.direction) > 0.5f;
        }
        std::vector<uint8_t> encode(const CastRequestMessage& message) {
            Writer w = begin(MessageType::CastRequest);
            w.u16(message.gem);
            w.vec3(message.direction);
            w.u8(message.spell);
            w.u8(message.hasTarget);
            w.f64(message.targetX);
            w.f64(message.targetZ);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, CastRequestMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::CastRequest)) return false;
            message.gem = r.u16();
            message.direction = r.vec3();
            message.spell = r.u8();
            message.hasTarget = r.u8();
            message.targetX = r.f64();
            message.targetZ = r.f64();
            return finish(r) && message.hasTarget <= 1 && std::isfinite(message.targetX) && std::isfinite(message.targetZ) && std::isfinite(message.direction.x) && std::isfinite(message.direction.y) && std::isfinite(message.direction.z)
                   && glm::length(message.direction) > 0.5f && message.spell <= Tomulo::Sorcery::SpellCount;
        }
        std::vector<uint8_t> encode(const SpellEffectMessage& message) {
            Writer w = begin(MessageType::SpellEffect);
            w.u32(message.caster);
            w.u8(message.spell);
            w.u8(message.kind);
            w.dvec3(message.position);
            w.dvec3(message.from);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, SpellEffectMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::SpellEffect)) return false;
            message.caster = r.u32();
            message.spell = r.u8();
            message.kind = r.u8();
            message.position = r.dvec3();
            message.from = r.dvec3();
            return finish(r) && message.spell < Tomulo::Sorcery::SpellCount && message.kind <= SpellEffectMessage::Arrive && std::isfinite(message.position.x)
                   && std::isfinite(message.position.y) && std::isfinite(message.position.z) && std::isfinite(message.from.x) && std::isfinite(message.from.y)
                   && std::isfinite(message.from.z);
        }
        std::vector<uint8_t> encode(const HitSplatMessage& message) {
            Writer w = begin(MessageType::HitSplat);
            w.var(message.target);
            w.dvec3(message.position);
            w.var(message.amount);
            w.u8(message.kind);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, HitSplatMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::HitSplat)) return false;
            message.target = r.var();
            message.position = r.dvec3();
            const uint32_t amount = r.var();
            message.amount = static_cast<uint16_t>(std::min<uint32_t>(amount, 65535));
            message.kind = r.u8();
            return finish(r) && std::isfinite(message.position.x) && std::isfinite(message.position.y) && std::isfinite(message.position.z)
                   && message.kind < HitSplatMessage::FirstSpell + Tomulo::Sorcery::SpellCount;
        }
        std::vector<uint8_t> encode(const ArrowMessage& message) {
            Writer w = begin(MessageType::Arrow);
            w.u32(message.id);
            w.u32(message.shooter);
            w.u8(message.state);
            w.dvec3(message.position);
            w.vec3(message.velocity);
            w.u8(message.spell);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, ArrowMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Arrow)) return false;
            message.id = r.u32();
            message.shooter = r.u32();
            message.state = r.u8();
            message.position = r.dvec3();
            message.velocity = r.vec3();
            message.spell = r.u8();
            return finish(r) && message.state <= ArrowMessage::Gone && (message.spell <= Tomulo::Sorcery::SpellCount || message.spell == ArrowMessage::CannonBall);
        }
        std::vector<uint8_t> encode(const CannonRequestMessage& message) {
            Writer w = begin(MessageType::CannonRequest);
            w.vec3(message.direction);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, CannonRequestMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::CannonRequest)) return false;
            message.direction = r.vec3();
            return finish(r) && std::isfinite(message.direction.x) && std::isfinite(message.direction.y) && std::isfinite(message.direction.z)
                   && glm::length(message.direction) > 1e-3f;
        }
        std::vector<uint8_t> encode(const ShipPlaceMessage& message) {
            Writer w = begin(MessageType::ShipPlace);
            w.u32(message.boat);
            w.u8(message.moored ? 1 : 0);
            w.u8(static_cast<uint8_t>(message.place));
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, ShipPlaceMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::ShipPlace)) return false;
            message.boat = r.u32();
            message.moored = r.u8() != 0;
            message.place = static_cast<int8_t>(r.u8());
            return finish(r) && message.place >= -1 && message.place < 30;
        }
        std::vector<uint8_t> encode(const HullMessage& message) {
            Writer w = begin(MessageType::Hull);
            w.u32(message.rower);
            w.u16(message.left);
            w.u16(message.whole);
            w.u8(message.cause);
            return w.take();
        }
        std::vector<uint8_t> encode(const ShipPiecesMessage& message) {
            Writer w = begin(MessageType::ShipPieces);
            w.u32(message.rower);
            const size_t count = std::min(message.pieces.size(), ShipPiecesMessage::MostPieces);
            w.var(static_cast<uint32_t>(count));
            for (size_t i = 0; i < count; i++) {
                const ShipPiecesMessage::Piece& piece = message.pieces[i];
                w.str(piece.asset);
                for (int axis = 0; axis < 3; axis++) w.f32(piece.position[axis]);
                for (int axis = 0; axis < 3; axis++) w.f32(piece.rotation[axis]);
            }
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, ShipPiecesMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::ShipPieces)) return false;
            message.rower = r.u32();
            const uint32_t count = r.var();
            if (count > ShipPiecesMessage::MostPieces) return false;
            message.pieces.clear();
            message.pieces.reserve(count);
            for (uint32_t i = 0; i < count; i++) {
                ShipPiecesMessage::Piece piece;
                piece.asset = r.str();
                for (int axis = 0; axis < 3; axis++) piece.position[axis] = r.f32();
                for (int axis = 0; axis < 3; axis++) piece.rotation[axis] = r.f32();
                if (!std::isfinite(piece.position.x) || !std::isfinite(piece.position.y) || !std::isfinite(piece.position.z)
                    || std::fabs(piece.position.x) > 100.0f || std::fabs(piece.position.y) > 100.0f || std::fabs(piece.position.z) > 100.0f) {
                    return false;
                }
                message.pieces.push_back(std::move(piece));
            }
            return finish(r);
        }
        bool decode(const uint8_t* data, size_t size, HullMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Hull)) return false;
            message.rower = r.u32();
            message.left = r.u16();
            message.whole = r.u16();
            message.cause = r.u8();
            return finish(r) && message.cause <= HullMessage::Aboard && message.left <= message.whole;
        }
        bool decode(const uint8_t* data, size_t size, DestroyMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Destroy)) return false;
            message.kind = r.u16();
            message.items = r.u32();
            return finish(r);
        }
        std::vector<uint8_t> encode(const DropMessage& message) {
            Writer w = begin(MessageType::Drop);
            w.u16(message.kind);
            w.u32(message.items);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, DropMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Drop)) return false;
            message.kind = r.u16();
            message.items = r.u32();
            return finish(r) && message.kind > 0 && message.kind < Tomulo::Terrain::ItemKindEnd && message.items > 0;
        }
        std::vector<uint8_t> encode(const FireMessage& message) {
            Writer w = begin(MessageType::Fire);
            w.reserve(16 + message.added.size() * 22 + message.gone.size() * 4 + message.burnt.size() * 8);
            w.u32(message.area);
            w.var(static_cast<uint32_t>(message.added.size()));
            for (const FireMessage::Added& flame : message.added) {
                w.var(flame.id);
                w.u8(flame.fuel);
                w.u32(static_cast<uint32_t>(static_cast<int32_t>(std::llround(flame.at.x * 1000.0))));
                w.u32(static_cast<uint32_t>(static_cast<int32_t>(std::llround(flame.at.z * 1000.0))));
                w.f32(static_cast<float>(flame.at.y));
                w.u8(static_cast<uint8_t>(std::clamp(std::lround(flame.height * 10.0f), 0L, 255L)));
                w.u8(static_cast<uint8_t>(std::clamp(std::lround(flame.radius * 10.0f), 0L, 255L)));
                w.u8(static_cast<uint8_t>(std::clamp(std::lround(std::ceil(flame.seconds)), 0L, 255L)));
                if (flame.fuel == static_cast<uint8_t>(Tomulo::Fire::Fuel::Piece)) {
                    for (int axis = 0; axis < 3; axis++) {
                        w.u8(static_cast<uint8_t>(std::clamp(std::lround(flame.size[axis] * 10.0f), 1L, 255L)));
                    }
                    for (int axis = 0; axis < 3; axis++) {
                        w.u8(static_cast<uint8_t>(std::lround(flame.rotation[axis] / 15.0f) % 24L));
                    }
                }
            }
            w.var(static_cast<uint32_t>(message.gone.size()));
            for (const FireMessage::Gone& gone : message.gone) {
                w.var64((static_cast<uint64_t>(gone.id) << 1) | (gone.doused ? 1u : 0u));
            }
            w.var(static_cast<uint32_t>(message.burnt.size()));
            for (const FireMessage::Burnt& burnt : message.burnt) {
                w.zigzag(burnt.x);
                w.zigzag(burnt.z);
                w.u16(burnt.seconds);
            }
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, FireMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Fire)) return false;
            message.area = r.u32();
            const uint32_t added = r.var();
            if (added > MaxFireEntries || added > r.left()) return false;
            message.added.resize(added);
            for (FireMessage::Added& flame : message.added) {
                flame.id = r.var();
                flame.fuel = r.u8();
                const int32_t x = static_cast<int32_t>(r.u32());
                const int32_t z = static_cast<int32_t>(r.u32());
                const float y = r.f32();
                flame.at = glm::dvec3(x * 0.001, y, z * 0.001);
                flame.height = r.u8() * 0.1f;
                flame.radius = r.u8() * 0.1f;
                flame.seconds = r.u8();
                if (flame.fuel >= Tomulo::Fire::FuelCount || !std::isfinite(y)) return false;
                if (flame.fuel == static_cast<uint8_t>(Tomulo::Fire::Fuel::Piece)) {
                    for (int axis = 0; axis < 3; axis++) {
                        flame.size[axis] = r.u8() * 0.1f;
                    }
                    for (int axis = 0; axis < 3; axis++) {
                        flame.rotation[axis] = r.u8() * 15.0f;
                    }
                }
            }
            const uint32_t gone = r.var();
            if (gone > MaxFireEntries || gone > r.left()) return false;
            message.gone.resize(gone);
            for (FireMessage::Gone& each : message.gone) {
                const uint64_t word = r.var64();
                each.id = static_cast<uint32_t>(word >> 1);
                each.doused = (word & 1u) != 0;
            }
            const uint32_t burnt = r.var();
            if (burnt > MaxFireEntries || burnt > r.left()) return false;
            message.burnt.resize(burnt);
            for (FireMessage::Burnt& each : message.burnt) {
                each.x = r.zigzag();
                each.z = r.zigzag();
                each.seconds = r.u16();
            }
            return finish(r);
        }
        std::vector<uint8_t> encode(const IgniteMessage& message) {
            Writer w = begin(MessageType::Ignite);
            w.dvec3(message.point);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, IgniteMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Ignite)) return false;
            message.point = r.dvec3();
            return finish(r) && std::isfinite(message.point.x) && std::isfinite(message.point.y) && std::isfinite(message.point.z);
        }
        std::vector<uint8_t> encode(const DouseMessage& message) {
            Writer w = begin(MessageType::Douse);
            w.dvec3(message.point);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, DouseMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Douse)) return false;
            message.point = r.dvec3();
            return finish(r) && std::isfinite(message.point.x) && std::isfinite(message.point.y) && std::isfinite(message.point.z);
        }
        std::vector<uint8_t> encode(const PickUpMessage& message) {
            Writer w = begin(MessageType::PickUp);
            w.u32(message.object);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, PickUpMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::PickUp)) return false;
            message.object = r.u32();
            return finish(r) && message.object != 0;
        }
        std::vector<uint8_t> encode(const CookMessage& message) {
            Writer w = begin(MessageType::Cook);
            w.u8(message.state);
            w.u32(message.fire);
            w.u32(message.cook);
            w.u16(message.kind);
            w.f32(message.seconds);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, CookMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Cook)) return false;
            message.state = r.u8();
            message.fire = r.u32();
            message.cook = r.u32();
            message.kind = r.u16();
            message.seconds = r.f32();
            return finish(r) && message.state <= CookMessage::Burned && std::isfinite(message.seconds) && message.seconds >= 0.0f
                   && message.seconds < 3600.0f;
        }
        std::vector<uint8_t> encode(const EatMessage& message) {
            Writer w = begin(MessageType::Eat);
            w.u16(message.kind);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, EatMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Eat)) return false;
            message.kind = r.u16();
            return finish(r);
        }
        std::vector<uint8_t> encode(const CutGemMessage& message) {
            Writer w = begin(MessageType::CutGem);
            w.u16(message.kind);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, CutGemMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::CutGem)) return false;
            message.kind = r.u16();
            return finish(r);
        }
        std::vector<uint8_t> encode(const PotionMessage& message) {
            Writer w = begin(MessageType::Potion);
            w.u8(message.potion);
            w.var(message.boost);
            w.f32(message.seconds);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, PotionMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Potion)) return false;
            message.potion = r.u8();
            message.boost = static_cast<uint16_t>(std::min<uint32_t>(r.var(), 65535));
            message.seconds = r.f32();
            return finish(r) && message.potion < Tomulo::Herblore::EffectKinds && message.seconds >= 0.0f && message.seconds <= 3600.0f;
        }
        std::vector<uint8_t> encode(const HerbPickMessage& message) {
            Writer w = begin(MessageType::HerbPick);
            w.u32(static_cast<uint32_t>(message.cellX));
            w.u32(static_cast<uint32_t>(message.cellZ));
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, HerbPickMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::HerbPick)) return false;
            message.cellX = static_cast<int32_t>(r.u32());
            message.cellZ = static_cast<int32_t>(r.u32());
            return finish(r);
        }
        std::vector<uint8_t> encode(const HerbPlantsMessage& message) {
            Writer w = begin(MessageType::HerbPlants);
            const size_t count = std::min<size_t>(message.plants.size(), MaxHerbPlants);
            w.u16(static_cast<uint16_t>(count));
            for (size_t i = 0; i < count; i++) {
                w.u32(static_cast<uint32_t>(message.plants[i].cellX));
                w.u32(static_cast<uint32_t>(message.plants[i].cellZ));
                w.u32(message.plants[i].seconds);
            }
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, HerbPlantsMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::HerbPlants)) return false;
            const uint16_t count = r.u16();
            if (count > MaxHerbPlants) return false;
            message.plants.resize(count);
            for (auto& entry : message.plants) {
                entry.cellX = static_cast<int32_t>(r.u32());
                entry.cellZ = static_cast<int32_t>(r.u32());
                entry.seconds = r.u32();
            }
            return finish(r);
        }
        std::vector<uint8_t> encode(const FarmPlantMessage& message) {
            Writer w = begin(MessageType::FarmPlant);
            w.u16(message.kind);
            w.u32(static_cast<uint32_t>(message.xMm));
            w.u32(static_cast<uint32_t>(message.zMm));
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, FarmPlantMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::FarmPlant)) return false;
            message.kind = r.u16();
            message.xMm = static_cast<int32_t>(r.u32());
            message.zMm = static_cast<int32_t>(r.u32());
            return finish(r);
        }
        std::vector<uint8_t> encode(const FarmMessage& message) {
            Writer w = begin(MessageType::Farm);
            const size_t count = std::min<size_t>(message.entries.size(), MaxFarmEntries);
            w.u16(static_cast<uint16_t>(count));
            for (size_t i = 0; i < count; i++) {
                const FarmMessage::Entry& entry = message.entries[i];
                w.u8(entry.what);
                w.u8(entry.seed);
                w.u32(static_cast<uint32_t>(entry.xMm));
                w.u32(static_cast<uint32_t>(entry.zMm));
                w.u32(static_cast<uint32_t>(entry.groundMm));
                w.u16(entry.waterLiters);
                w.u32(entry.seconds);
            }
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, FarmMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Farm)) return false;
            const uint16_t count = r.u16();
            if (count > MaxFarmEntries) return false;
            message.entries.resize(count);
            for (auto& entry : message.entries) {
                entry.what = r.u8();
                entry.seed = r.u8();
                entry.xMm = static_cast<int32_t>(r.u32());
                entry.zMm = static_cast<int32_t>(r.u32());
                entry.groundMm = static_cast<int32_t>(r.u32());
                entry.waterLiters = r.u16();
                entry.seconds = r.u32();
                if (entry.what > FarmMessage::Gone) return false;
            }
            return finish(r);
        }
        std::vector<uint8_t> encode(const NpcRequestMessage& message) {
            Writer w = begin(MessageType::NpcRequest);
            w.u8(message.action);
            w.u32(message.person);
            w.u8(message.offer);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, NpcRequestMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::NpcRequest)) return false;
            message.action = r.u8();
            message.person = r.u32();
            message.offer = r.u8();
            return finish(r) && message.action <= NpcRequestMessage::Trade;
        }
        std::vector<uint8_t> encode(const NpcMessage& message) {
            Writer w = begin(MessageType::Npc);
            w.u8(message.event);
            w.u32(message.person);
            w.u8(message.offer);
            if (message.event == NpcMessage::Pointed) {
                w.f64(message.x);
                w.f64(message.z);
                w.u8(message.toSanta ? 1 : 0);
            } else if (message.event == NpcMessage::Gifted) {
                w.u16(message.gift);
                w.u32(message.giftCount);
            }
            return w.take();
        }
        namespace {
            void writeQuest(Writer& w, const Tomulo::Quests::Quest& q) {
                w.u32(q.id);
                w.u8(static_cast<uint8_t>(q.kind));
                w.u8(q.skill);
                w.u32(q.xp);
                w.f64(q.x);
                w.f64(q.z);
                w.f32(q.radius);
                w.u16(q.target);
                w.u64(q.key);
                w.u16(q.count);
                w.u16(q.progress);
                w.u32(static_cast<uint32_t>(q.giver.cellX));
                w.u32(static_cast<uint32_t>(q.giver.cellZ));
            }
            bool readQuest(Reader& r, Tomulo::Quests::Quest& q) {
                q.id = r.u32();
                const uint8_t kind = r.u8();
                q.skill = r.u8();
                q.xp = r.u32();
                q.x = r.f64();
                q.z = r.f64();
                q.radius = r.f32();
                q.target = r.u16();
                q.key = r.u64();
                q.count = r.u16();
                q.progress = r.u16();
                q.giver.cellX = static_cast<int32_t>(r.u32());
                q.giver.cellZ = static_cast<int32_t>(r.u32());
                q.kind = static_cast<Tomulo::Quests::Kind>(kind);
                return kind < static_cast<uint8_t>(Tomulo::Quests::Kind::Count) && q.skill < Tomulo::Skills::Count && std::isfinite(q.x) && std::isfinite(q.z)
                       && std::isfinite(q.radius) && q.count > 0;
            }
        }
        std::vector<uint8_t> encode(const QuestRequestMessage& message) {
            Writer w = begin(MessageType::QuestRequest);
            w.u8(message.action);
            w.u32(message.person);
            w.u32(message.quest);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, QuestRequestMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::QuestRequest)) return false;
            message.action = r.u8();
            message.person = r.u32();
            message.quest = r.u32();
            return finish(r) && message.action <= QuestRequestMessage::Track;
        }
        std::vector<uint8_t> encode(const QuestsMessage& message) {
            Writer w = begin(MessageType::Quests);
            w.u32(message.tracked);
            const size_t count = std::min<size_t>(message.quests.size(), 255);
            w.u8(static_cast<uint8_t>(count));
            for (size_t i = 0; i < count; i++) {
                writeQuest(w, message.quests[i]);
            }
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, QuestsMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Quests)) return false;
            message.tracked = r.u32();
            const uint8_t count = r.u8();
            message.quests.clear();
            for (uint8_t i = 0; i < count && r.ok(); i++) {
                Tomulo::Quests::Quest quest;
                if (!readQuest(r, quest)) return false;
                message.quests.push_back(quest);
            }
            return finish(r);
        }
        std::vector<uint8_t> encode(const QuestOfferMessage& message) {
            Writer w = begin(MessageType::QuestOffer);
            w.u32(message.person);
            w.u8(message.has ? 1 : 0);
            w.u8(message.skips);
            if (message.has) {
                writeQuest(w, message.quest);
            }
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, QuestOfferMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::QuestOffer)) return false;
            message.person = r.u32();
            message.has = r.u8() != 0;
            message.skips = r.u8();
            if (message.has && !readQuest(r, message.quest)) return false;
            return finish(r);
        }
        bool decode(const uint8_t* data, size_t size, NpcMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Npc)) return false;
            message.event = r.u8();
            message.person = r.u32();
            message.offer = r.u8();
            if (message.event == NpcMessage::Pointed) {
                message.x = r.f64();
                message.z = r.f64();
                message.toSanta = r.u8() != 0;
            } else if (message.event == NpcMessage::Gifted) {
                message.gift = r.u16();
                message.giftCount = r.u32();
            }
            return finish(r) && message.event <= NpcMessage::Last && std::isfinite(message.x) && std::isfinite(message.z);
        }
        std::vector<uint8_t> encode(const ExperienceMessage& message) {
            Writer w = begin(MessageType::Experience);
            w.u8(message.skill);
            w.u32(message.xp);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, ExperienceMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Experience)) return false;
            message.skill = r.u8();
            message.xp = r.u32();
            return finish(r) && message.skill < Tomulo::Skills::Count && message.xp <= Tomulo::Skills::MaxXp;
        }
        bool decode(const uint8_t* data, size_t size, SeatMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Seat)) return false;
            message.object = r.u32();
            return finish(r);
        }


        static void writeOffer(Writer& w, const std::vector<TradeOffer>& offer) {
            const size_t count = std::min(offer.size(), MaxTradeOffers);
            w.u8(static_cast<uint8_t>(count));
            for (size_t i = 0; i < count; i++) {
                w.u16(offer[i].kind);
                w.u32(offer[i].items);
            }
        }
        static bool readOffer(Reader& r, std::vector<TradeOffer>& offer) {
            offer.clear();
            const uint8_t count = r.u8();
            if (count > MaxTradeOffers) return false;
            for (uint8_t i = 0; i < count && r.ok(); i++) {
                TradeOffer entry;
                entry.kind = r.u16();
                entry.items = r.u32();
                if (!Tomulo::Terrain::tradeable(entry.kind)) return false;
                offer.push_back(entry);
            }
            return true;
        }
        std::vector<uint8_t> encode(const TradeRequestMessage& message) {
            Writer w = begin(MessageType::TradeRequest);
            w.u8(message.action);
            w.u32(message.partner);
            writeOffer(w, message.offer);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, TradeRequestMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::TradeRequest)) return false;
            message.action = r.u8();
            message.partner = r.u32();
            if (!readOffer(r, message.offer)) return false;
            return finish(r) && message.action >= TradeRequestMessage::Invite && message.action <= TradeRequestMessage::Unconfirm;
        }
        std::vector<uint8_t> encode(const TradeStateMessage& message) {
            Writer w = begin(MessageType::TradeState);
            w.u8(message.state);
            w.u8(message.event);
            w.u32(message.partner);
            w.str(message.partnerName);
            w.u8(message.youConfirmed ? 1 : 0);
            w.u8(message.partnerConfirmed ? 1 : 0);
            writeOffer(w, message.yourOffer);
            writeOffer(w, message.partnerOffer);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, TradeStateMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::TradeState)) return false;
            message.state = r.u8();
            message.event = r.u8();
            message.partner = r.u32();
            message.partnerName = r.str();
            message.youConfirmed = r.u8() != 0;
            message.partnerConfirmed = r.u8() != 0;
            if (!readOffer(r, message.yourOffer) || !readOffer(r, message.partnerOffer)) return false;
            return finish(r) && message.state <= TradeStateMessage::Open && message.event <= TradeStateMessage::EventBusy;
        }

        std::vector<uint8_t> encode(const AttackRequestMessage& message) {
            Writer w = begin(MessageType::AttackRequest);
            w.u32(message.target);
            w.u8(message.weapon);
            w.u8(message.style);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, AttackRequestMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::AttackRequest)) return false;
            message.target = r.u32();
            message.weapon = r.u8();
            message.style = r.u8();
            return finish(r) && message.weapon < WeaponCount && message.style < Tomulo::Combat::StyleCount;
        }

        std::vector<uint8_t> encode(const LootRequestMessage& message) {
            Writer w = begin(MessageType::LootRequest);
            w.u32(message.target);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, LootRequestMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::LootRequest)) return false;
            message.target = r.u32();
            return finish(r) && message.target >= ChickenIdBase;
        }

        std::vector<uint8_t> encode(const CraftRequestMessage& message) {
            Writer w = begin(MessageType::CraftRequest);
            for (Tomulo::Terrain::ItemKind kind : message.cells) {
                w.u16(kind);
            }
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, CraftRequestMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::CraftRequest)) return false;
            for (Tomulo::Terrain::ItemKind& kind : message.cells) {
                kind = r.u16();
                if (kind != 0 && !Tomulo::Crafting::validKind(kind)) return false;
            }
            return finish(r);
        }

        std::vector<uint8_t> encode(const SwingMessage& message) {
            Writer w = begin(MessageType::Swing);
            w.u32(message.id);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, SwingMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Swing)) return false;
            message.id = r.u32();
            return finish(r);
        }
        std::vector<uint8_t> encode(const ChatMessage& message, MessageType type) {
            Writer w = begin(type);
            if (type == MessageType::Chat) {
                w.u32(message.id);
                w.str(message.name);
            }
            w.str(message.text);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, ChatMessage& message, MessageType type) {
            Reader r(data, size);
            if (!expect(r, type)) return false;
            if (type == MessageType::Chat) {
                message.id = r.u32();
                message.name = r.str();
            }
            message.text = r.str();
            return finish(r);
        }
        std::vector<uint8_t> encode(const PetTagMessage& message, MessageType type) {
            Writer w = begin(type);
            w.u32(message.animal);
            w.str(message.name);
            if (type == MessageType::PetName) {
                w.str(message.owner);
            }
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, PetTagMessage& message, MessageType type) {
            Reader r(data, size);
            if (!expect(r, type)) return false;
            message.animal = r.u32();
            message.name = r.str();
            if (type == MessageType::PetName) {
                message.owner = r.str();
            }
            return finish(r);
        }
        std::vector<uint8_t> encode(const HeldMessage& message) {
            Writer w = begin(MessageType::Held);
            w.u32(message.id);
            w.var(message.kind);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, HeldMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Held)) return false;
            message.id = r.u32();
            message.kind = static_cast<uint16_t>(r.var());
            return finish(r);
        }
        std::vector<uint8_t> encode(const KillsMessage& message) {
            Writer w = begin(MessageType::Kills);
            w.u32(message.id);
            w.u16(message.kills);
            w.u32(message.victim);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, KillsMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Kills)) return false;
            message.id = r.u32();
            message.kills = r.u16();
            message.victim = r.u32();
            return finish(r);
        }
        std::vector<uint8_t> encode(const CombatLevelMessage& message) {
            Writer w = begin(MessageType::CombatLevel);
            w.u32(message.id);
            w.u8(message.level);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, CombatLevelMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::CombatLevel)) return false;
            message.id = r.u32();
            message.level = r.u8();
            return finish(r);
        }

        std::vector<uint8_t> encode(const VitalsMessage& message) {
            Writer w = begin(MessageType::Vitals);
            w.u8(message.breath);
            w.u8(message.health);
            w.u8(message.event);
            w.u8(message.mana);
            w.u8(message.maxHitpoints);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, VitalsMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Vitals)) return false;
            message.breath = r.u8();
            message.health = r.u8();
            message.event = r.u8();
            message.mana = r.u8();
            message.maxHitpoints = r.u8();
            return finish(r) && message.event <= 15 && message.maxHitpoints >= 1;
        }

        std::vector<uint8_t> encode(const StormMessage& message) {
            Writer w = begin(MessageType::Storm);
            w.u8(message.amount);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, StormMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Storm)) return false;
            message.amount = r.u8();
            return finish(r);
        }
        std::vector<uint8_t> encode(const SeasonMessage& message) {
            Writer w = begin(MessageType::Season);
            w.u8(message.event);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, SeasonMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Season)) return false;
            message.event = r.u8();
            return finish(r) && message.event <= SeasonMessage::Christmas;
        }
        std::vector<uint8_t> encode(const LightningMessage& message) {
            Writer w = begin(MessageType::Lightning);
            w.dvec3(message.at);
            w.f32(message.rise);
            w.u8(message.shape);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, LightningMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Lightning)) return false;
            message.at = r.dvec3();
            message.rise = r.f32();
            message.shape = r.u8();
            return finish(r) && std::isfinite(message.at.x) && std::isfinite(message.at.y) && std::isfinite(message.at.z) && std::isfinite(message.rise) && message.rise >= 0.0f;
        }
        std::vector<uint8_t> encode(const WeatherMessage& message) {
            Writer w = begin(MessageType::Weather);
            w.u8(message.rain);
            w.f32(message.lakeLevel);
            const size_t count = std::min<size_t>(message.lakes.size(), MaxDrainedLakes);
            w.u16(static_cast<uint16_t>(count));
            for (size_t i = 0; i < count; i++) {
                const Tomulo::Terrain::LakeRegion& lake = message.lakes[i];
                w.u32(lake.id);
                w.u32(static_cast<uint32_t>(lake.dropMm));
                w.u8(lake.bits.empty() ? 0 : 1);
                if (lake.bits.empty()) {
                    continue;
                }
                w.u32(static_cast<uint32_t>(lake.squareX));
                w.u32(static_cast<uint32_t>(lake.squareZ));
                w.u32(static_cast<uint32_t>(lake.width));
                w.u32(static_cast<uint32_t>(lake.height));
                // Runs of the bits, off first (a run longer than a u16 goes on after a run of none of the other).
                std::vector<uint16_t> runs;
                const size_t total = static_cast<size_t>(lake.width) * static_cast<size_t>(lake.height);
                bool value = false;
                size_t run = 0;
                auto put = [&](size_t length) {
                    while (length > 0xFFFF) {
                        runs.push_back(0xFFFF);
                        runs.push_back(0);
                        length -= 0xFFFF;
                    }
                    runs.push_back(static_cast<uint16_t>(length));
                };
                for (size_t bit = 0; bit < total; bit++) {
                    const bool on = (lake.bits[bit / 8] >> (bit % 8) & 1) != 0;
                    if (on != value) {
                        put(run);
                        run = 0;
                        value = on;
                    }
                    run++;
                }
                put(run);
                w.u32(static_cast<uint32_t>(runs.size()));
                for (uint16_t length : runs) {
                    w.u16(length);
                }
            }
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, WeatherMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Weather)) return false;
            message.rain = r.u8();
            message.lakeLevel = r.f32();
            const uint16_t count = r.u16();
            if (!r.ok() || count > MaxDrainedLakes) return false;
            message.lakes.resize(count);
            for (Tomulo::Terrain::LakeRegion& lake : message.lakes) {
                lake.id = r.u32();
                lake.dropMm = static_cast<int32_t>(r.u32());
                if (r.u8() == 0) {
                    continue;
                }
                lake.squareX = static_cast<int32_t>(r.u32());
                lake.squareZ = static_cast<int32_t>(r.u32());
                lake.width = static_cast<int32_t>(r.u32());
                lake.height = static_cast<int32_t>(r.u32());
                const uint32_t runCount = r.u32();
                if (!r.ok() || lake.width <= 0 || lake.height <= 0 || lake.width > 65536 || lake.height > 65536 || runCount > size) return false;
                const size_t total = static_cast<size_t>(lake.width) * static_cast<size_t>(lake.height);
                if (total > static_cast<size_t>(Tomulo::Terrain::LakeMaxSquares) * 16) return false;
                lake.bits.assign((total + 7) / 8, 0);
                size_t bit = 0;
                bool value = false;
                for (uint32_t n = 0; n < runCount; n++, value = !value) {
                    const size_t length = r.u16();
                    if (bit + length > total) return false;
                    if (value) {
                        for (size_t b = bit; b < bit + length; b++) {
                            lake.bits[b / 8] = static_cast<uint8_t>(lake.bits[b / 8] | (1u << (b % 8)));
                        }
                    }
                    bit += length;
                }
                if (!r.ok() || bit != total) return false;
            }
            return finish(r) && message.lakeLevel > -100.0f && message.lakeLevel < 100.0f;
        }

        std::vector<uint8_t> encode(const LookRequestMessage& message) {
            Writer w = begin(MessageType::LookRequest);
            writeLook(w, message.look);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, LookRequestMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::LookRequest)) return false;
            const bool lookOk = readLook(r, message.look);
            return finish(r) && lookOk;
        }
        std::vector<uint8_t> encode(const AppearanceMessage& message) {
            Writer w = begin(MessageType::Appearance);
            w.u32(message.id);
            writeLook(w, message.look);
            return w.take();
        }
        bool decode(const uint8_t* data, size_t size, AppearanceMessage& message) {
            Reader r(data, size);
            if (!expect(r, MessageType::Appearance)) return false;
            message.id = r.u32();
            const bool lookOk = readLook(r, message.look);
            return finish(r) && lookOk;
        }

        uint8_t peekType(const uint8_t* data, size_t size) {
            return size > 0 ? data[0] : 0;
        }
        std::string sanitizeChat(const std::string& text) {
            std::string clean;
            for (char c : text) {
                const unsigned char u = static_cast<unsigned char>(c);
                const bool finnish = u == 0xC4 || u == 0xC5 || u == 0xD6 || u == 0xE4 || u == 0xE5 || u == 0xF6;
                if (((u >= 0x20 && u <= 0x7E) || finnish) && clean.size() < MaxChatLength) {
                    clean += c;
                }
            }
            const size_t first = clean.find_first_not_of(' ');
            if (first == std::string::npos) {
                return std::string();
            }
            return clean.substr(first, clean.find_last_not_of(' ') - first + 1);
        }
        std::string sanitizeName(const std::string& name) {
            std::string clean;
            for (char c : name) {
                if (c >= 0x21 && c <= 0x7E && clean.size() < MaxNameLength) {
                    clean += c;
                }
            }
            return clean.empty() ? std::string("player") : clean;
        }
        bool parseHostPort(const std::string& text, std::string& host, uint16_t& port) {
            size_t colon = text.rfind(':');
            if (colon == std::string::npos) {
                host = text;
                port = DefaultPort;
                return !host.empty();
            }
            host = text.substr(0, colon);
            std::string portText = text.substr(colon + 1);
            if (host.empty() || portText.empty() || portText.size() > 5) return false;
            unsigned long value = 0;
            for (char c : portText) {
                if (c < '0' || c > '9') return false;
                value = value * 10 + static_cast<unsigned long>(c - '0');
            }
            if (value == 0 || value > 65535) return false;
            port = static_cast<uint16_t>(value);
            return true;
        }

        static int initCount = 0;
        void initialize() {
            if (initCount == 0 && enet_initialize() != 0) {
                throw std::runtime_error("Failed to initialize ENet!");
            }
            initCount++;
        }
        void shutdown() {
            if (initCount > 0 && --initCount == 0) {
                enet_deinitialize();
            }
        }
    }
}
