#pragma once
#include <unordered_map>
#include <memory>

#include <cstdint>
#include <map>
#include <vector>
#include <glm/glm.hpp>

#include "Game/chickens.hpp"
#include "Game/world.hpp"
#include "Net/protocol.hpp"
#include "Renderer/assets.hpp"
#include "Client/beastshapes.hpp"
#include "Scene/scene.hpp"

namespace Tomulo {
    // The model of a BeastShapes shape (made once, then shared by every animal's parts). A shiny one's (a shiny hybrid,
    // Game/breeding.hpp) marks its texture coordinate u ShinyU over the texture's (between 2048 and 4096, which nothing
    // else uses): shader.frag takes it off and makes the part shimmer.
    constexpr float ShinyU = 3072.0f;
    inline Tomulo::Model* beastShapeModel(Tomulo::Assets* assets, int shape, bool shiny = false) {
        if (shape == BeastShapes::Box && !shiny) return assets->loadModel("models/cube.obj");
        const BeastShapes::Mesh mesh = BeastShapes::build(shape);
        std::vector<Vertex> vertices(mesh.positions.size());
        for (size_t i = 0; i < vertices.size(); i++) {
            vertices[i].pos = mesh.positions[i];
            vertices[i].color = mesh.colors[i];
            vertices[i].texCoord = mesh.uvs[i] + glm::vec2(shiny ? ShinyU : 0.0f, 0.0f);
            vertices[i].normal = mesh.normals[i];
        }
        return assets->createModel(std::string(BeastShapes::modelName(shape)) + (shiny ? ":shiny" : ""), vertices, mesh.indices);
    }
}

namespace Tomulo {
    // Draws the animals (chickens, cows, ducks and frogs, sheep, wolves, horses and unicorns) the server tells about
    // (Net::ChickensMessage) as figures made of cubes: they walk, peck or graze while standing and lie on their side when dead.
    // Client only; the server decides everything. A horse or a unicorn a player rides is not in the server's list (it is
    // the rider's mount, World::ride): it is drawn under its rider, saddled (updateRidden).
    // The boss Krikkenkakkelkookel is drawn the same way, with a skeleton of its own (bossview.cpp): wings that fold and beat,
    // tentacles that hang and lash, a swishing tail, a jaw and a tongue, and eyes that light the dark room it lives in.
    // The birds, a crow and an eagle, fly (placeBird): their wings spread and beat, they bank into their turns, and fold
    // them when they come down.
    // The people (Game/npc.hpp: the traders and the villagers) are followed here too (aimed at, struck, looted, labelled),
    // but drawn by the application as the players are (people()).
    class ChickenView {
        public:
            ChickenView(Tomulo::Assets* assets, Tomulo::Scene* scene);
            ~ChickenView();
            // Follows the latest list from the server, by real frame time (positions are eased towards the told ones).
            void update(const std::vector<Net::ChickenEntry>& told, float deltaTime);
            // The /continuum run's foes drawn as their own pictures (Net::ContinuumLooksMessage, null: none), and a number
            // that changes with each new message: those animals are drawn as a flat figure of voxels of their picture
            // (createCutout, placeCutout) instead of their animal's parts, and walk and fall as it does.
            void setLooks(std::shared_ptr<const Net::ContinuumLooksMessage> looks, uint32_t version);
            // What a foe drawn as its picture is called (null: it is not one).
            const std::string* cutoutName(uint32_t id) const;
            // The living chicken a ray passes closest to (within Net::MeleeReach of the player at from), 0 if none. A bird in the
            // air only with flying (a spell reaches it, a blade does not). forgiving (a melee blow): a wider aim (Net::MeleeMinRadius,
            // MeleeConeDegrees, and a small one close by at the feet), and of all it takes the nearest to the player.
            uint32_t aliveUnderRay(const glm::dvec3& origin, const glm::vec3& direction, const glm::dvec3& from, float blockedAt, float reach = Net::MeleeReach,
                                   bool flying = false, bool forgiving = false) const;
            // The middle of a living animal's body, where a ray aims at it (false if there is none by that id).
            bool aimPoint(uint32_t id, glm::dvec3& point) const;
            // The living animals as they are drawn this frame (the feet; a sea animal's the bottom of its body), with what is
            // left of their health (0 to 255): for the names and health bars over them.
            struct Living {
                uint32_t id = 0;
                uint8_t species = Net::Species::Chicken;
                glm::dvec3 position = glm::dvec3(0.0);
                uint8_t health = 255;
                // Tagged (Game/breeding.hpp), and how big it is drawn (a young one smaller: Breeding::sizeFor).
                bool pet = false;
                float size = 1.0f;
                // A hybrid's head, tail and wings kinds (Breeding::Tag) and its shine.
                uint8_t head = Tomulo::Breeding::NoHead;
                uint8_t tail = Tomulo::Breeding::NoHead;
                uint8_t wings = Tomulo::Breeding::NoHead;
                bool shiny = false;
                // One of the people: who it is.
                Tomulo::Npc::Person person;
                // A koi's kind (Chickens::koiKindName).
                int coat = 0;
            };
            std::vector<Living> living() const;
            // The people as they are this frame, dead ones too (lying: 0 standing to 1 down), to draw.
            struct Figure {
                uint32_t id = 0;
                uint8_t species = Net::Species::Trader;
                Tomulo::Npc::Person person;
                glm::dvec3 position = glm::dvec3(0.0);
                float yaw = 0.0f;
                // m/s, smoothed; running away or after someone.
                float speed = 0.0f;
                bool running = false;
                float lying = 0.0f;
            };
            void people(std::vector<Figure>& out) const;
            // The living one of the people nearest a point, within reach across and vertical up or down (0 if none).
            uint32_t personNear(const glm::dvec3& from, float reach, float vertical) const;
            // Who a living one of the people is (false if there is none by that id, or it is no person).
            bool personOf(uint32_t id, uint8_t& species, Tomulo::Npc::Person& person, glm::dvec3& position) const;
            // The nearest dead chicken within Net::LootReach of the position, 0 if none.
            uint32_t deadNear(const glm::dvec3& position) const;
            // Where chickens that were seen alive and are dead now lay down since the last call.
            std::vector<glm::dvec3> takeDeaths();
            bool alive(uint32_t id) const;
            // The species of a living animal we see (Net::Species), Net::Species::Count if there is none by that id.
            uint8_t speciesOf(uint32_t id) const;
            // The same of one living or dead (a killing blow's splat is over a body that just fell).
            uint8_t speciesSeen(uint32_t id) const;
            // The nearest living animal that fights (a cow, a wolf, the boss) within range of a point, Net::Species::Count
            // if there is none: who just rammed or bit us.
            uint8_t attackerNear(const glm::dvec3& position, float range) const;
            // The horses and unicorns players ride, drawn under them: the rider's id, the species, its coat (World::coatOf), the
            // rider's feet (as the rider is drawn this frame) and the way it faces. The ones left out are gone.
            struct Ridden {
                uint32_t rider = 0;
                uint8_t species = Net::Species::Horse;
                int coat = 0;
                glm::dvec3 position = glm::dvec3(0.0);
                float yaw = 0.0f;
                // A hybrid's head, tail and wings kinds (Breeding::NoHead: its own, the head's, its own) and its shine.
                uint8_t head = Tomulo::Breeding::NoHead;
                uint8_t tail = Tomulo::Breeding::NoHead;
                uint8_t wings = Tomulo::Breeding::NoHead;
                bool shiny = false;
                // It is on the wing (World::ride's flying, off the ground): its wings open and beat.
                bool flying = false;
                // Under a saddle (a mount). Without one it stands as a wild one does, grazing and looking about: Santa's
                // reindeer by his sled (Application::updateSantaSled), drawn here by the client alone, under ids no player has.
                bool saddled = true;
            };
            void updateRidden(const std::vector<Ridden>& ridden, float deltaTime);
            // A noise an animal makes: now and then on its own, when it is hurt (a chicken squawks, a cow bellows). The boss
            // makes one for each of its moves too.
            struct Call {
                enum class Kind { Idle, Hurt, Roar, Charge, Stomp, Lash, Gust, Hiss, Swish };
                Kind kind = Kind::Idle;
                uint8_t species = Net::Species::Chicken;
                glm::dvec3 position = glm::dvec3(0.0);
                // Every animal has a voice of its own: 0.88 to 1.14, to multiply the pitch with.
                float voice = 1.0f;
            };
            std::vector<Call> takeCalls();
            // The living animals as solid bodies (where the server last told they are), for the player's own movement.
            std::vector<Tomulo::World::Body> solidBodies() const;
            // Where the boss's hooves (or its landing) shook the floor since the last call.
            struct Quake {
                glm::dvec3 position = glm::dvec3(0.0);
                float strength = 1.0f;
            };
            std::vector<Quake> takeQuakes();
            // The nearest living boss within range of a point that is awake: its health (0 to 1), what it does
            // (Net::BossState) and which it is. False if there is none.
            bool nearestBoss(const glm::dvec3& from, float range, float& health, uint8_t& state, uint8_t& species) const;
            // The living animals standing in lava (the server burns them there, Chickens::Flock::burnInLava): where each is
            // drawn, and how tall and wide it is, for its flames.
            struct Burning {
                uint32_t id = 0;
                glm::dvec3 position = glm::dvec3(0.0);
                float height = 0.0f;
                float radius = 0.0f;
            };
            std::vector<Burning> burning(const Tomulo::Terrain::Field& terrain, const Tomulo::Fire::Flames& flames) const;
        private:
            struct View {
                glm::dvec3 position = glm::dvec3(0.0);
                glm::dvec3 target = glm::dvec3(0.0);
                // When it was last told of (ChickenEntry::toldAt), how fast it moved since the time before (m/s), and seconds
                // since: the far ones are told of only every few snapshots, so in between it goes on that way rather than
                // stopping at each told position.
                double toldAt = 0.0;
                glm::vec3 velocity = glm::vec3(0.0f);
                float sinceTold = 0.0f;
                float yaw = 0.0f;
                float targetYaw = 0.0f;
                uint8_t species = Net::Species::Chicken;
                uint8_t state = Net::ChickenState::Walking;
                // How fast it moves (m/s, smoothed), the turn of its stride, and its own clock (so they do not peck in step).
                float speed = 0.0f;
                float phase = 0.0f;
                // How much it runs (0..1, eased: a gallop), and its parts' bones this frame (gait.hpp; kept to spare the allocation).
                float run = 0.0f;
                std::vector<glm::mat4> bones;
                float time = 0.0f;
                // 0 standing to 1 lying on its side.
                float lying = 0.0f;
                // Seconds until it calls on its own.
                float callIn = 5.0f;
                std::vector<uint32_t> parts;
                // What is left of its health (0 to 255), and seconds since its state last changed.
                uint8_t health = 255;
                float stateTime = 0.0f;
                // Seconds before it grunts at a blow again.
                float hurtQuiet = 0.0f;
                // The boss's pose, eased toward what its move wants (bossview.cpp), and how far its tentacles have whirled.
                std::vector<float> pose;
                float spin = 0.0f;
                // Tagged, how big it is drawn (a young one is smaller, Breeding::sizeFor its growth), a hybrid's head, tail
                // and wings kinds (Breeding::NoHead: its own, the head's, its own; its look is made of the kinds', hybridLookOf),
                // and shiny (its parts shimmer: beastShapeModel).
                bool pet = false;
                float size = 1.0f;
                uint8_t head = Tomulo::Breeding::NoHead;
                uint8_t tail = Tomulo::Breeding::NoHead;
                uint8_t wings = Tomulo::Breeding::NoHead;
                bool shiny = false;
                // Its coat (Chickens::coatOf), a black sheep, and a saddle on its back (ridden).
                int coat = 0;
                bool black = false;
                bool saddled = false;
                // One of the people: who it is.
                Tomulo::Npc::Person person;
                // A bird: how far its wings are spread (0 folded on the ground, 1 in the air), how fast it climbs (m/s) and
                // turns (degrees a second), both smoothed, and how much it glides rather than beats its wings.
                float air = 0.0f;
                float climb = 0.0f;
                float turnRate = 0.0f;
                float glide = 0.0f;
                // Seconds a bird shot in the air has been falling (-1: it is not).
                float falling = -1.0f;
                // A ridden flyer: how far its wings are open (0 folded to 1 beating) and where in the beat they are.
                float open = 0.0f;
                float flapClock = 0.0f;
                // Drawn as a picture of the /continuum run (setLooks): its look and height (m); -1 none.
                int cutout = -1;
                float tall = 1.4f;
            };
            std::shared_ptr<const Net::ContinuumLooksMessage> looks;
            uint32_t looksVersion = 0;
            // Animal id -> (look, height in decimetres), from looks.
            std::unordered_map<uint32_t, std::pair<uint8_t, uint8_t>> cutoutOf;
            void wantCutout(uint32_t id, View& view);
            void createCutout(View& view);
            void placeCutout(View& view);
            Tomulo::Assets* assets;
            Tomulo::Scene* scene;
            std::map<uint32_t, View> chickens;
            // The ridden animals, by rider.
            std::map<uint32_t, View> ridden;
            std::vector<glm::dvec3> deaths;
            std::vector<Call> calls;
            std::vector<Quake> quakes;
            void createParts(View& view);
            void place(View& view);
            void placeBird(View& view);
            void remove(View& view);
            // The boss (bossview.cpp): its parts, where they are this frame (by real time), and the noises of a new state.
            void createBossParts(View& view);
            void placeBoss(View& view, float deltaTime);
            void bossStateChanged(View& view, uint8_t from, uint32_t id);
            // The Majestic Owl (owlview.cpp, its look owllook.hpp), the same way.
            void createOwlParts(View& view);
            void placeOwl(View& view, float deltaTime);
            void owlStateChanged(View& view, uint8_t from, uint32_t id);
    };
}
