#pragma once

#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Game/continuum.hpp"
#include "Game/continuumencounter.hpp"

namespace Tomulo {
    // Reads a world made by another game for the admins' /continuum pond|load, and an encounter for /continuum run (Server/servercontinuum.cpp), on a thread of
    // its own so the game never waits for the network: the record (built in, from the server's continuum folder, or from
    // Walrus by its blob id), checked; the chunks it declares on Walrus, each checked against it; the plan of it in Hiili
    // (Game/continuum.hpp); and the .vox of every Hiili sculpture in it, carved into its statue. The server builds the plan
    // once it is ready.
    class ContinuumLoader {
        public:
            // The most chunks and .vox files one world may have fetched.
            static constexpr size_t MaxChunks = 64;
            static constexpr size_t MaxModels = 512;

            ContinuumLoader() = default;
            ~ContinuumLoader();
            ContinuumLoader(const ContinuumLoader&) = delete;
            ContinuumLoader& operator=(const ContinuumLoader&) = delete;

            struct Job {
                std::string admin;
                // The record's text (the pond, a file), or empty and a blob id to fetch from the aggregator.
                std::string text;
                std::string blob;
                std::string aggregator;
                // An encounter (/continuum run): only read, not planned (Done::isEncounter).
                bool encounter = false;
                // A record read from the server's folder: its assets that are file names are read from this folder too.
                std::string folder;
            };
            struct Done {
                std::string admin;
                bool ok = false;
                std::string error;
                std::shared_ptr<const Continuum::Record> record;
                Continuum::Plan plan;
                // Chunks read (of those declared), .vox carved (of those wanted), and how long the reading took.
                int chunks = 0, chunksDeclared = 0;
                int models = 0, modelsWanted = 0;
                double seconds = 0.0;
                // A job for an encounter: what was read of it (encounter set).
                bool isEncounter = false;
                Continuum::Encounter encounter;
            };
            // False: one is still being read.
            bool load(Job job);
            bool busy() const;
            std::vector<Done> take();
        private:
            std::thread thread;
            mutable std::mutex mutex;
            std::condition_variable wake;
            bool waiting = false;
            bool running = false;
            bool stopping = false;
            Job pending;
            std::vector<Done> done;
            void loop();
            static Done run(const Job& job);
    };
}
