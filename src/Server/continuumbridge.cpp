#include "continuumbridge.hpp"

#include <enet/enet.h>

#include <chrono>
#include <cstring>
#include <vector>

#include "monocypher.h"
#include "tinygltf/json.hpp"
#include "Wallet/hash.hpp"

namespace Tomulo {
    namespace SharedPlace {
        namespace {
            // SHA-512 of parts laid end to end (RFC 8032 hashes prefix || message, R || A || message).
            void sha512Of(std::initializer_list<std::pair<const uint8_t*, size_t>> parts, uint8_t out[64]) {
                std::vector<uint8_t> all;
                for (const auto& part : parts) all.insert(all.end(), part.first, part.first + part.second);
                Kas::sha512(all.data(), all.size(), out);
            }
            // The seed's expanded key: the trimmed scalar a, and the prefix that makes each signature's nonce.
            void expand(const uint8_t seed[32], uint8_t scalar[32], uint8_t prefix[32]) {
                uint8_t h[64];
                Kas::sha512(seed, 32, h);
                crypto_eddsa_trim_scalar(scalar, h);
                std::memcpy(prefix, h + 32, 32);
                crypto_wipe(h, sizeof h);
            }
        }

        void publicKey(const uint8_t seed[32], uint8_t out[32]) {
            uint8_t a[32], prefix[32];
            expand(seed, a, prefix);
            crypto_eddsa_scalarbase(out, a);
            crypto_wipe(a, sizeof a);
            crypto_wipe(prefix, sizeof prefix);
        }

        void sign(const uint8_t seed[32], const uint8_t* message, size_t length, uint8_t signature[64]) {
            uint8_t a[32], prefix[32], pub[32], h[64], r[32], k[32];
            expand(seed, a, prefix);
            crypto_eddsa_scalarbase(pub, a);
            sha512Of({{prefix, 32}, {message, length}}, h);
            crypto_eddsa_reduce(r, h);
            crypto_eddsa_scalarbase(signature, r);
            sha512Of({{signature, 32}, {pub, 32}, {message, length}}, h);
            crypto_eddsa_reduce(k, h);
            crypto_eddsa_mul_add(signature + 32, k, a, r);
            crypto_wipe(a, sizeof a);
            crypto_wipe(prefix, sizeof prefix);
            crypto_wipe(r, sizeof r);
        }

        bool verify(const uint8_t key[32], const uint8_t* message, size_t length, const uint8_t signature[64]) {
            uint8_t h[64], k[32];
            sha512Of({{signature, 32}, {key, 32}, {message, length}}, h);
            crypto_eddsa_reduce(k, h);
            return crypto_eddsa_check_equation(signature, key, k) == 0;
        }

        std::string base64url(const uint8_t* data, size_t length) {
            static const char* digits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
            std::string out;
            uint32_t bits = 0;
            int have = 0;
            for (size_t i = 0; i < length; i++) {
                bits = (bits << 8) | data[i];
                have += 8;
                while (have >= 6) out += digits[(bits >> (have -= 6)) & 63];
            }
            if (have > 0) out += digits[(bits << (6 - have)) & 63];
            return out;
        }
        bool fromBase64url(const std::string& text, std::string& out) {
            out.clear();
            uint32_t bits = 0;
            int have = 0;
            for (char c : text) {
                int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
                      : c == '-' || c == '+' ? 62 : c == '_' || c == '/' ? 63 : c == '=' ? -2 : -1;
                if (v == -2) break;
                if (v < 0) return false;
                bits = (bits << 6) | static_cast<uint32_t>(v);
                have += 6;
                if (have >= 8) out += static_cast<char>((bits >> (have -= 8)) & 0xff);
            }
            return true;
        }

        std::string serverMessage(const std::string& place, const std::string& from, uint64_t n, const std::string& at, const std::string& body) {
            return "continuum.server/0\n" + place + "\n" + from + "\n" + std::to_string(n) + "\n" + at + "\n" + body;
        }

        std::string envelope(const uint8_t seed[32], const std::string& place, const std::string& from, uint64_t n, const std::string& at,
                             const std::string& body) {
            const std::string text = serverMessage(place, from, n, at, body);
            uint8_t signature[64];
            sign(seed, reinterpret_cast<const uint8_t*>(text.data()), text.size(), signature);
            nlohmann::json e;
            e["v"] = "continuum.server/0";
            e["place"] = place;
            e["from"] = from;
            e["n"] = n;
            e["at"] = at;
            e["body"] = body;
            e["sig"] = base64url(signature, sizeof signature);
            return e.dump();
        }

        // ---- The WebSocket (RFC 6455): a client's frames are masked, the relay's are not; text frames only. ----
        Link::~Link() { stop(); }

        bool Link::start(const std::string& url, std::string& error) {
            if (url.compare(0, 5, "ws://") != 0) {
                error = "a shared relay is a ws:// address (wss:// is not supported yet: put a TLS proxy in front, or run it on the same machine)";
                return false;
            }
            std::string rest = url.substr(5);
            const size_t slash = rest.find('/');
            path = slash == std::string::npos ? "/" : rest.substr(slash);
            rest = rest.substr(0, slash);
            const size_t colon = rest.rfind(':');
            host = rest.substr(0, colon);
            port = 80;
            if (colon != std::string::npos) {
                const int p = std::atoi(rest.c_str() + colon + 1);
                if (p <= 0 || p > 65535) {
                    error = "the relay's port is not a number";
                    return false;
                }
                port = static_cast<uint16_t>(p);
            }
            if (host.empty()) {
                error = "the relay's address has no host";
                return false;
            }
            stop();
            quit = false;
            thread = std::thread([this] { run(); });
            return true;
        }

        void Link::stop() {
            quit = true;
            if (thread.joinable()) thread.join();
            up = false;
        }

        void Link::send(const std::string& text) {
            std::lock_guard<std::mutex> hold(lock);
            if (outgoing.size() < 4096) outgoing.push_back(text);
        }

        bool Link::poll(std::string& text) {
            std::lock_guard<std::mutex> hold(lock);
            if (incoming.empty()) return false;
            text = std::move(incoming.front());
            incoming.pop_front();
            return true;
        }

        void Link::run() {
            auto sendAll = [](ENetSocket socket, const std::string& bytes) {
                size_t sent = 0;
                while (sent < bytes.size()) {
                    ENetBuffer buffer;
                    buffer.data = const_cast<char*>(bytes.data() + sent);
                    buffer.dataLength = bytes.size() - sent;
                    const int n = enet_socket_send(socket, nullptr, &buffer, 1);
                    if (n < 0) return false;
                    if (n == 0) {
                        enet_uint32 wait = ENET_SOCKET_WAIT_SEND;
                        if (enet_socket_wait(socket, &wait, 100) < 0) return false;
                    }
                    sent += static_cast<size_t>(n);
                }
                return true;
            };
            auto frame = [](uint8_t opcode, const std::string& payload) {
                std::string f;
                f += static_cast<char>(0x80 | opcode);
                const size_t n = payload.size();
                if (n < 126) {
                    f += static_cast<char>(0x80 | n);
                } else if (n < 65536) {
                    f += static_cast<char>(0x80 | 126);
                    f += static_cast<char>(n >> 8), f += static_cast<char>(n & 0xff);
                } else {
                    f += static_cast<char>(0x80 | 127);
                    for (int i = 7; i >= 0; i--) f += static_cast<char>((static_cast<uint64_t>(n) >> (8 * i)) & 0xff);
                }
                uint8_t mask[4];
                Kas::randomBytes(mask, 4);
                f.append(reinterpret_cast<char*>(mask), 4);
                for (size_t i = 0; i < n; i++) f += static_cast<char>(payload[i] ^ mask[i % 4]);
                return f;
            };
            while (!quit) {
                ENetAddress address;
                address.port = port;
                ENetSocket socket = ENET_SOCKET_NULL;
                if (enet_address_set_host(&address, host.c_str()) == 0) socket = enet_socket_create(ENET_SOCKET_TYPE_STREAM);
                bool ok = socket != ENET_SOCKET_NULL && enet_socket_connect(socket, &address) == 0;
                if (ok) {
                    enet_socket_set_option(socket, ENET_SOCKOPT_NODELAY, 1);
                    uint8_t nonce[16];
                    Kas::randomBytes(nonce, sizeof nonce);
                    std::string key = base64url(nonce, sizeof nonce);  // the key is plain base64 (22 digits and "==")
                    for (char& c : key) c = c == '-' ? '+' : c == '_' ? '/' : c;
                    ok = sendAll(socket, "GET " + path + " HTTP/1.1\r\nHost: " + host + ":" + std::to_string(port) + "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                                         "Sec-WebSocket-Key: " + key + "==\r\nSec-WebSocket-Version: 13\r\n\r\n");
                }
                std::string in, message;
                bool handshake = false;
                const auto started = std::chrono::steady_clock::now();
                while (ok && !quit) {
                    // What is queued goes out first; then up to a tenth of a second waiting for what comes in.
                    if (handshake) {
                        std::deque<std::string> out;
                        {
                            std::lock_guard<std::mutex> hold(lock);
                            out.swap(outgoing);
                        }
                        for (const std::string& text : out) ok = ok && sendAll(socket, frame(0x1, text));
                    } else if (std::chrono::steady_clock::now() - started > std::chrono::seconds(5)) {
                        ok = false;
                    }
                    enet_uint32 wait = ENET_SOCKET_WAIT_RECEIVE;
                    if (!ok || enet_socket_wait(socket, &wait, 100) < 0) {
                        ok = false;
                        break;
                    }
                    if ((wait & ENET_SOCKET_WAIT_RECEIVE) == 0) continue;
                    char chunk[16384];
                    ENetBuffer buffer;
                    buffer.data = chunk;
                    buffer.dataLength = sizeof chunk;
                    const int n = enet_socket_receive(socket, nullptr, &buffer, 1);
                    if (n <= 0) {
                        ok = false;
                        break;
                    }
                    in.append(chunk, static_cast<size_t>(n));
                    if (!handshake) {
                        const size_t end = in.find("\r\n\r\n");
                        if (end == std::string::npos) continue;
                        if (in.compare(0, 12, "HTTP/1.1 101") != 0) {
                            ok = false;
                            break;
                        }
                        in.erase(0, end + 4);
                        handshake = true;
                        up = true;
                        ups++;
                    }
                    // Whole frames: text (or its continuation) to the tick, a ping answered, a close ends the line.
                    while (in.size() >= 2) {
                        const uint8_t b0 = static_cast<uint8_t>(in[0]), b1 = static_cast<uint8_t>(in[1]);
                        size_t length = b1 & 0x7f, at = 2;
                        if (length == 126) {
                            if (in.size() < 4) break;
                            length = (static_cast<size_t>(static_cast<uint8_t>(in[2])) << 8) | static_cast<uint8_t>(in[3]);
                            at = 4;
                        } else if (length == 127) {
                            if (in.size() < 10) break;
                            length = 0;
                            for (int i = 0; i < 8; i++) length = (length << 8) | static_cast<uint8_t>(in[2 + i]);
                            at = 10;
                        }
                        if ((b1 & 0x80) != 0 || length > (1u << 20)) {
                            ok = false;  // the relay never masks, and never sends a megabyte
                            break;
                        }
                        if (in.size() < at + length) break;
                        const std::string payload = in.substr(at, length);
                        in.erase(0, at + length);
                        const uint8_t opcode = b0 & 0x0f;
                        if (opcode == 0x1 || opcode == 0x0) {
                            message += payload;
                            if ((b0 & 0x80) != 0) {
                                std::lock_guard<std::mutex> hold(lock);
                                if (incoming.size() < 4096) incoming.push_back(message);
                                message.clear();
                            }
                        } else if (opcode == 0x9) {
                            ok = sendAll(socket, frame(0xA, payload));
                        } else if (opcode == 0x8) {
                            ok = false;
                            break;
                        }
                    }
                }
                if (socket != ENET_SOCKET_NULL) enet_socket_destroy(socket);
                up = false;
                // Down: what was queued for the old line is dropped (the server joins again on the next); try again in 3 s.
                {
                    std::lock_guard<std::mutex> hold(lock);
                    outgoing.clear();
                }
                for (int i = 0; i < 30 && !quit; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
    }
}
