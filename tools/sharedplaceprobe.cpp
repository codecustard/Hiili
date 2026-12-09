// hiili_sharedplaceprobe: the shared place's line to a relay (Server/continuumbridge.hpp) with no server and no network.
// Ed25519 against the conformance kit's ed25519 cases (RFC 8032) and its own signatures; the text a server signs, and the
// signatures of the kit's server-relay envelopes (vendored in tools/continuum/cases, from github.com/codecustard/continuum,
// MIT). Exits non-zero on any failure.
//
//   hiili_sharedplaceprobe [--kit DIR]   (default tools/continuum, run from the repo's root)
#include "Server/continuumbridge.hpp"

#include "tinygltf/json.hpp"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

using namespace Tomulo;
using Json = nlohmann::json;

namespace {
    int failures = 0;
    void check(bool ok, const std::string& what) {
        std::printf("  %-72s %s\n", what.c_str(), ok ? "ok" : "FAILED");
        if (!ok) failures++;
    }
    Json read(const std::string& path) {
        std::ifstream in(path);
        std::stringstream text;
        text << in.rdbuf();
        return Json::parse(text.str(), nullptr, false);
    }
    std::string hex(const std::string& h) {
        std::string out;
        for (size_t i = 0; i + 1 < h.size(); i += 2) out += static_cast<char>(std::stoi(h.substr(i, 2), nullptr, 16));
        return out;
    }
    const uint8_t* bytes(const std::string& s) { return reinterpret_cast<const uint8_t*>(s.data()); }
}

int main(int argc, char** argv) {
    std::string kit = "tools/continuum";
    for (int i = 1; i + 1 < argc; i++) {
        if (std::string(argv[i]) == "--kit") kit = argv[i + 1];
    }

    const Json ed = read(kit + "/cases/ed25519.json");
    check(ed.is_object(), "reads cases/ed25519.json");
    int passed = 0, total = 0;
    for (const Json& c : ed.value("cases", Json::array())) {
        const std::string pub = hex(c["input"]["pub"]), msg = hex(c["input"]["msg"]), sig = hex(c["input"]["sig"]);
        const bool ok = pub.size() == 32 && sig.size() == 64 && SharedPlace::verify(bytes(pub), bytes(msg), msg.size(), bytes(sig));
        passed += ok == c["expect"].get<bool>(), total++;
    }
    check(total > 0 && passed == total, "ed25519: " + std::to_string(passed) + "/" + std::to_string(total));

    // RFC 8032's first test: this seed's public key and its signature of the empty message.
    const std::string seed = hex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60");
    uint8_t pub[32], sig[64];
    SharedPlace::publicKey(bytes(seed), pub);
    SharedPlace::sign(bytes(seed), nullptr, 0, sig);
    check(std::string(reinterpret_cast<char*>(pub), 32) == hex("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a"), "the seed's public key is RFC 8032's");
    check(std::string(reinterpret_cast<char*>(sig), 64) == hex("e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"),
          "its signature is RFC 8032's");
    const std::string hello = "continuum.server/0\nhello";
    SharedPlace::sign(bytes(seed), bytes(hello), hello.size(), sig);
    check(SharedPlace::verify(pub, bytes(hello), hello.size(), sig), "a signature of ours verifies");
    sig[10] ^= 1;
    check(!SharedPlace::verify(pub, bytes(hello), hello.size(), sig), "and not once changed");

    const Json relay = read(kit + "/cases/server-relay.json");
    check(relay.is_object(), "reads cases/server-relay.json");
    int messages = 0, messagesOk = 0, signatures = 0, signaturesOk = 0;
    for (const Json& c : relay.value("cases", Json::array())) {
        if (c["group"] == "message") {
            const Json& in = c["input"];
            messagesOk += SharedPlace::serverMessage(in["place"], in["from"], in["n"].get<uint64_t>(), in["at"], in["body"]) == c["expect"].get<std::string>(), messages++;
        }
        // The envelopes whose answer turns on the signature: a listed server's key must verify exactly the good ones.
        if (c["group"] == "envelope" && c["input"]["envelope"].contains("sig")) {
            const Json& e = c["input"]["envelope"];
            std::string key, signature;
            for (const Json& s : relay["place"]["servers"]) {
                if (s["name"] == e["from"]) SharedPlace::fromBase64url(s["key"], key);
            }
            // (Not the ones refused before the signature is looked at.)
            const std::string error = c["expect"].value("error", std::string());
            if (key.size() != 32 || e["place"] != relay["place"]["place"] || error == "malformed" || error == "unsigned") continue;
            SharedPlace::fromBase64url(e["sig"], signature);
            const std::string text = SharedPlace::serverMessage(e["place"], e["from"], e["n"].get<uint64_t>(), e["at"], e["body"]);
            const bool good = signature.size() == 64 && SharedPlace::verify(bytes(key), bytes(text), text.size(), bytes(signature));
            const bool want = error != "bad-signature";
            signaturesOk += good == want, signatures++;
        }
    }
    check(messages > 0 && messagesOk == messages, "server-relay, the text a server signs: " + std::to_string(messagesOk) + "/" + std::to_string(messages));
    check(signatures > 0 && signaturesOk == signatures, "server-relay, envelope signatures: " + std::to_string(signaturesOk) + "/" + std::to_string(signatures));

    // An envelope of ours reads back as the relay reads it: the same text, signed by our key.
    const Json mine = Json::parse(SharedPlace::envelope(bytes(seed), "suikoi/world:the-pond", "hiili", 7, "2026-12-08T20:00:00Z", "{\"t\":\"join\",\"visitors\":[\"wave\"]}"));
    std::string mySig;
    SharedPlace::fromBase64url(mine["sig"], mySig);
    const std::string myText = SharedPlace::serverMessage(mine["place"], mine["from"], mine["n"].get<uint64_t>(), mine["at"], mine["body"]);
    check(mine["v"] == "continuum.server/0" && mySig.size() == 64 && SharedPlace::verify(pub, bytes(myText), myText.size(), bytes(mySig)), "our envelope is signed as the relay checks it");

    std::printf(failures ? "%d FAILED\n" : "ALL OK\n", failures);
    return failures ? 1 : 0;
}
