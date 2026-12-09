#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace Tomulo {
    // A shared place (Continuum's draft 0010, server mode for the relay, github.com/codecustard/continuum docs/mmo.md): this
    // server joins one place on a shared relay and speaks for its players there; players of other games' servers come back
    // as visitors (Server/servershared.cpp shows them). This is only the line to the relay: a WebSocket (ws://, no TLS) on
    // its own thread, and every message signed with the server's Ed25519 key. Nothing is stored, nothing goes on a chain.
    namespace SharedPlace {
        // Ed25519 (RFC 8032) with Monocypher's EdDSA arithmetic and the wallet's SHA-512 (Wallet/hash.hpp): no new library.
        // seed: the private key's 32 bytes; publicKey: its 32-byte public half.
        void publicKey(const uint8_t seed[32], uint8_t out[32]);
        void sign(const uint8_t seed[32], const uint8_t* message, size_t length, uint8_t signature[64]);
        bool verify(const uint8_t publicKey[32], const uint8_t* message, size_t length, const uint8_t signature[64]);
        // base64url without padding, as the place list and signatures are written.
        std::string base64url(const uint8_t* data, size_t length);
        bool fromBase64url(const std::string& text, std::string& out);

        // The text a server signs (Continuum's serverMessage): these lines joined by '\n', the body last as sent.
        std::string serverMessage(const std::string& place, const std::string& from, uint64_t n, const std::string& at, const std::string& body);
        // One signed envelope (continuum.server/0) around a body (a message as JSON text).
        std::string envelope(const uint8_t seed[32], const std::string& place, const std::string& from, uint64_t n, const std::string& at,
                             const std::string& body);

        // The line to the relay. start() connects (and reconnects every few seconds while it is down); send() queues a text
        // frame; poll() hands over what came in, oldest first. Thread-safe; the server's tick calls send and poll.
        class Link {
            public:
                ~Link();
                // url: ws://host[:port][/path]. False (with why) for another kind of address.
                bool start(const std::string& url, std::string& error);
                void stop();
                bool running() const { return thread.joinable(); }
                bool connected() const { return up.load(); }
                // How many times the line came up (the server sends its join again after each).
                uint32_t connections() const { return ups.load(); }
                void send(const std::string& text);
                bool poll(std::string& text);
            private:
                void run();
                std::string host, path;
                uint16_t port = 80;
                std::thread thread;
                std::atomic<bool> quit{false}, up{false};
                std::atomic<uint32_t> ups{0};
                std::mutex lock;
                std::deque<std::string> outgoing, incoming;
        };
    }
}
