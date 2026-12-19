#include "continuumloader.hpp"

#include <algorithm>
#include <chrono>
#include <map>

#include "Game/continuumshapes.hpp"
#include "Net/http.hpp"

#include <fstream>


namespace Tomulo {
    namespace {
        bool fetch(const std::string& aggregator, const std::string& blob, std::string& bytes, std::string& error) {
            int status = 0;
            if (!Net::httpRequest("GET", aggregator + "/v1/blobs/" + blob, nullptr, 30, status, bytes, error)) {
                error = "the aggregator did not answer (" + error + ")";
                return false;
            }
            if (status != 200) {
                error = status == 404 ? "no such blob on Walrus (or it expired)" : "the aggregator said HTTP " + std::to_string(status);
                return false;
            }
            return true;
        }

        // The foes' pictures of an encounter: each asset fetched once (a Walrus blob id from the aggregator, a file name
        // from the folder the record came from), read, and given to the foes that use it. What can't be read is said, and
        // those foes are drawn as their Hiili animal.
        void readLooks(const ContinuumLoader::Job& job, Continuum::Encounter& encounter) {
            std::map<std::string, int> byArt;
            for (Continuum::Wave& wave : encounter.waves) {
                for (Continuum::Foe& foe : wave.foes) {
                    if (foe.art.empty()) continue;
                    auto known = byArt.find(foe.art);
                    if (known == byArt.end()) {
                        int index = -1;
                        std::string value;
                        for (const auto& asset : encounter.assets) {
                            if (asset.first == foe.art) value = asset.second;
                        }
                        if (value.compare(0, 7, "walrus:") == 0) value = value.substr(7);
                        bool blobId = value.size() >= 40 && value.size() <= 64;
                        for (char c : value) blobId = blobId && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_');
                        bool fileName = !job.folder.empty() && !value.empty() && value.size() <= 128 && value.find("..") == std::string::npos && value.front() != '/';
                        for (char c : value) fileName = fileName && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '/');
                        std::string bytes, error;
                        bool got = false;
                        if (blobId) {
                            got = fetch(job.aggregator, value, bytes, error);
                        } else if (fileName) {
                            std::ifstream in(job.folder + "/" + value, std::ios::binary);
                            bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
                            got = in.good() || !bytes.empty();
                        }
                        Continuum::Look look;
                        look.art = foe.art;
                        look.name = foe.like;
                        if (got && encounter.looks.size() < 32 && Continuum::readLook(bytes, look)) {
                            index = static_cast<int>(encounter.looks.size());
                            encounter.looks.push_back(std::move(look));
                        } else {
                            encounter.notes.push_back(foe.art + (got ? " is no PNG or JPG Hiili reads" : " wasn't found") + ": its foes are drawn as Hiili animals");
                        }
                        known = byArt.emplace(foe.art, index).first;
                    }
                    foe.look = known->second;
                }
            }
            if (!encounter.looks.empty()) encounter.notes.push_back(std::to_string(encounter.looks.size()) + " of its foes drawn as their own pictures");
        }
    }

    ContinuumLoader::~ContinuumLoader() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
        }
        wake.notify_all();
        if (thread.joinable()) {
            thread.join();
        }
    }
    bool ContinuumLoader::load(Job job) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (waiting || running) {
                return false;
            }
            pending = std::move(job);
            waiting = true;
            if (!thread.joinable()) {
                thread = std::thread([this] { loop(); });
            }
        }
        wake.notify_one();
        return true;
    }
    bool ContinuumLoader::busy() const {
        std::lock_guard<std::mutex> lock(mutex);
        return waiting || running;
    }
    std::vector<ContinuumLoader::Done> ContinuumLoader::take() {
        std::lock_guard<std::mutex> lock(mutex);
        std::vector<Done> out;
        out.swap(done);
        return out;
    }
    void ContinuumLoader::loop() {
        for (;;) {
            Job job;
            {
                std::unique_lock<std::mutex> lock(mutex);
                wake.wait(lock, [this] { return stopping || waiting; });
                if (stopping) {
                    return;
                }
                job = std::move(pending);
                waiting = false;
                running = true;
            }
            Done result = run(job);
            std::lock_guard<std::mutex> lock(mutex);
            running = false;
            done.push_back(std::move(result));
        }
    }

    ContinuumLoader::Done ContinuumLoader::run(const Job& job) {
        const auto started = std::chrono::steady_clock::now();
        Done result;
        result.admin = job.admin;
        std::string text = job.text;
        if (text.empty() && !fetch(job.aggregator, job.blob, text, result.error)) {
            return result;
        }
        if (job.encounter) {
            result.isEncounter = true;
            result.ok = Continuum::readEncounter(text, result.encounter, result.error);
            if (result.ok) readLooks(job, result.encounter);
            result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
            return result;
        }
        std::shared_ptr<const Continuum::Record> record;
        const Continuum::Validation check = Continuum::validate(text, &record);
        if (!check.ok) {
            // An encounter (waves of creatures, a boss) is no world to build: it is fought (/continuum run).
            Continuum::Encounter encounter;
            std::string notEncounter;
            if (Continuum::readEncounter(text, encounter, notEncounter)) {
                result.error = "\"" + encounter.name + "\" is an encounter (" + std::to_string(encounter.waves.size()) + " waves" + (encounter.bossName.empty() ? "" : ", then " + encounter.bossName)
                               + "), not a world: /continuum run " + (job.blob.empty() ? std::string("<name>") : "walrus:" + job.blob) + " fights it here";
                return result;
            }
            result.error = "not a world Hiili can read (" + std::to_string(check.errors.size()) + " errors): " + check.errors.front().path + " " + check.errors.front().message;
            return result;
        }
        result.record = record;
        // Its chunks on Walrus, each checked against it.
        std::vector<std::shared_ptr<const Continuum::Record>> chunks;
        std::vector<std::string> notes;
        const std::vector<std::pair<std::string, std::string>> declared = Continuum::walrusChunks(*record);
        result.chunksDeclared = static_cast<int>(declared.size());
        for (size_t i = 0; i < declared.size() && i < MaxChunks; i++) {
            std::string chunkText, error;
            if (!fetch(job.aggregator, declared[i].second, chunkText, error)) {
                notes.push_back("chunk " + declared[i].first + " wasn't read: " + error);
                continue;
            }
            std::shared_ptr<const Continuum::Record> chunk;
            const Continuum::Validation chunkCheck = Continuum::validateChunk(chunkText, *record, &chunk);
            if (!chunkCheck.ok) {
                notes.push_back("chunk " + declared[i].first + " didn't pass Continuum's checks: " + chunkCheck.errors.front().path + " " + chunkCheck.errors.front().message);
                continue;
            }
            chunks.push_back(chunk);
            result.chunks++;
        }
        result.plan = Continuum::plan(*record, chunks);
        // The Hiili sculptures' exact cells.
        for (Continuum::Piece& piece : result.plan.pieces) {
            if (piece.voxBlob.empty() || piece.sculpture == nullptr) continue;
            result.modelsWanted++;
            if (result.modelsWanted > static_cast<int>(MaxModels)) continue;
            std::string bytes, error;
            Sculpt::Block block;
            if (fetch(job.aggregator, piece.voxBlob, bytes, error) && Continuum::blockFromVox(bytes, piece.voxMaterials, block, error)) {
                piece.sculpture->block = block;
                result.models++;
            }
        }
        if (result.modelsWanted > result.models) {
            notes.push_back(std::to_string(result.modelsWanted - result.models) + " sculptures' voxels weren't read: they stand as plinths");
        }
        // Things' own models (a glTF or a .vox their hints point to), each voxelized; one that can't be read keeps the
        // object carved from its words.
        int ownWanted = 0, own = 0;
        std::string firstError;
        for (Continuum::Piece& piece : result.plan.pieces) {
            if (piece.modelBlobs.empty() || piece.model == nullptr) continue;
            ownWanted++;
            if (result.modelsWanted + ownWanted > static_cast<int>(MaxModels)) continue;
            for (const std::string& blob : piece.modelBlobs) {
                std::string bytes, error;
                Continuum::Model model;
                if (fetch(job.aggregator, blob, bytes, error) && Continuum::modelFromFile(bytes, {}, piece.modelCells, model, error)) {
                    *piece.model = model;
                    piece.quarterTurns = 0;
                    own++;
                    break;
                }
                if (firstError.empty()) firstError = piece.what + ": " + error;
            }
        }
        result.modelsWanted += ownWanted;
        result.models += own;
        if (ownWanted > own) {
            notes.push_back(std::to_string(ownWanted - own) + " things' own models weren't read (" + firstError + "): they are carved from their words");
        }
        Continuum::tileModels(result.plan);
        result.plan.notes.insert(result.plan.notes.begin(), notes.begin(), notes.end());
        result.ok = true;
        result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        return result;
    }
}
