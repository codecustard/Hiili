#include "chickenview.hpp"
#include "animallooks.hpp"

#include <algorithm>
#include <cmath>
#include <string>

#include <glm/gtc/matrix_transform.hpp>

namespace Tomulo {
    namespace {
        // How much farther than a player's reach the middle of a big animal may be when a blow lands on its side.
        float bulkOf(uint8_t species) {
            switch (species) {
                case Net::Species::Cow:
                case Net::Species::Horse:
                case Net::Species::Unicorn: return 0.8f;
                case Net::Species::Krikkenkakkelkookel: return 1.3f;
                case Net::Species::MajesticOwl: return 1.4f;
                case Net::Species::Sheep:
                case Net::Species::Pig: return 0.3f;
                case Net::Species::Crocodile: return 0.9f;
                case Net::Species::Dolphin: return 0.5f;
                case Net::Species::Shark: return 0.6f;
                case Net::Species::Whale: return 2.0f;
                case Net::Species::Scylla: return 0.8f;
                case Net::Species::Griffin: return 0.6f;
                case Net::Species::Octopus: return 0.4f;
                case Net::Species::Wolf: return 0.2f;
                case Net::Species::Chimera: return 0.5f;
                case Net::Species::Manticore: return 0.6f;
                default: return Tomulo::Beasts::of(species) != nullptr ? std::max(0.0f, Tomulo::Beasts::of(species)->radius - 0.3f) : 0.0f;
            }
        }
        constexpr float Pi = 3.14159265f;
        // An animal goes on at its last told speed this long after it was told of (the far ones are told of every fourth
        // snapshot, Net::AnimalMidRange), and only tells this far apart give it a speed (more were lost in between).
        constexpr double GoOnSeconds = 0.3;
        // On in its step by the way it went: a walker by its gait's step (so its feet keep still on the ground), running
        // (told so, or going half again its walking pace) eased in and out; the rest by the length of a step of its look.
        template <class V>
        void advance(V& view, float dt, bool told) {
            const SpeciesLook& look = lookFor(view.species, view.head, view.tail, view.wings);
            const Tomulo::Gait::Rig* rig = Net::isBoss(view.species) ? nullptr : &rigFor(view.species, view.head, view.tail, view.wings);
            const float running = told || view.speed > 1.5f * look.walkSpeed ? 1.0f : 0.0f;
            view.run += (running - view.run) * std::min(1.0f, dt * 3.0f);
            // Running and charging it steps a little slower than its feet would keep still for: at full pace the legs would blur. (A
            // crocodile's short legs do at a walk too.)
            const float cadence = view.species == Net::Species::Crocodile ? 0.75f : 1.0f - 0.22f * view.run;
            if (rig != nullptr && rig->walks) {
                Tomulo::Gait::Motion motion;
                motion.moving = std::clamp(view.speed / look.walkSpeed, 0.0f, 1.0f);
                motion.run = view.run;
                view.phase += cadence * dt * view.speed * 2.0f * Pi / Tomulo::Gait::stepLength(*rig, motion);
            } else {
                view.phase += cadence * dt * view.speed * (2.0f * Pi / look.stepLength) * 0.5f;
            }
        }
        glm::mat4 rotX(float degrees) { return glm::rotate(glm::mat4(1.0f), glm::radians(degrees), glm::vec3(1.0f, 0.0f, 0.0f)); }
        glm::mat4 rotY(float degrees) { return glm::rotate(glm::mat4(1.0f), glm::radians(degrees), glm::vec3(0.0f, 1.0f, 0.0f)); }
        glm::mat4 rotZ(float degrees) { return glm::rotate(glm::mat4(1.0f), glm::radians(degrees), glm::vec3(0.0f, 0.0f, 1.0f)); }
        glm::mat4 shift(const glm::vec3& by) { return glm::translate(glm::mat4(1.0f), by); }
        // A turn about a joint.
        glm::mat4 about(const glm::vec3& joint, const glm::mat4& turn) { return shift(joint) * turn * shift(-joint); }
        // Euler angles (degrees, Transform's order: yaw Y, pitch X, roll Z) of a turn.
        glm::vec3 eulerYXZ(const glm::mat3& m) {
            const float pitch = std::asin(std::clamp(-m[2][1], -1.0f, 1.0f));
            const float yaw = std::atan2(m[2][0], m[2][2]);
            const float roll = std::atan2(m[0][1], m[1][1]);
            return glm::degrees(glm::vec3(pitch, yaw, roll));
        }
    }

    ChickenView::ChickenView(Tomulo::Assets* assets, Tomulo::Scene* scene) : assets{assets}, scene{scene} {
    }

    ChickenView::~ChickenView() {
        for (auto& entry : chickens) {
            remove(entry.second);
        }
        for (auto& entry : ridden) {
            remove(entry.second);
        }
    }

    void ChickenView::setLooks(std::shared_ptr<const Net::ContinuumLooksMessage> told, uint32_t version) {
        if (version == looksVersion) {
            return;
        }
        looksVersion = version;
        looks = std::move(told);
        cutoutOf.clear();
        if (looks != nullptr) {
            for (const Net::ContinuumLooksMessage::Foe& foe : looks->foes) {
                cutoutOf[foe.animal] = {foe.look, foe.tall};
            }
        }
        // The ones we see already: made again as they now look.
        for (auto& entry : chickens) {
            wantCutout(entry.first, entry.second);
        }
    }

    const std::string* ChickenView::cutoutName(uint32_t id) const {
        const auto found = cutoutOf.find(id);
        if (found == cutoutOf.end() || looks == nullptr || found->second.first >= looks->looks.size() || looks->looks[found->second.first].name.empty()) {
            return nullptr;
        }
        return &looks->looks[found->second.first].name;
    }

    void ChickenView::wantCutout(uint32_t id, View& view) {
        const auto found = cutoutOf.find(id);
        const int cutout = found != cutoutOf.end() ? static_cast<int>(found->second.first) : -1;
        const float tall = found != cutoutOf.end() ? static_cast<float>(found->second.second) * 0.1f : view.tall;
        if (cutout == view.cutout && tall == view.tall) {
            return;
        }
        remove(view);
        view.cutout = cutout;
        view.tall = tall;
        createParts(view);
    }

    void ChickenView::createCutout(View& view) {
        // One model a picture (for this message): a cell of voxels for every solid pixel, two deep, the picture standing
        // up along the way it faces (+X, its left edge in front), its feet at 0 and its middle on the axis. Only the faces
        // that show are made.
        const Net::ContinuumLooksMessage::Look& look = looks->looks[static_cast<size_t>(view.cutout)];
        const std::string name = "continuum:look:" + std::to_string(looksVersion) + ":" + std::to_string(view.cutout);
        Tomulo::Model* model = assets->findModel(name);
        if (model == nullptr) {
            const int w = look.width, h = look.height;
            auto solid = [&](int x, int y) {
                return x >= 0 && y >= 0 && x < w && y < h && static_cast<uint8_t>(look.rgba[static_cast<size_t>((y * w + x) * 4 + 3)]) >= 128;
            };
            std::vector<Tomulo::Vertex> vertices;
            std::vector<uint32_t> indices;
            auto quad = [&](const glm::vec3& a, const glm::vec3& b, const glm::vec3& c, const glm::vec3& d, const glm::vec3& normal, const glm::vec3& colour) {
                const uint32_t base = static_cast<uint32_t>(vertices.size());
                for (const glm::vec3& p : {a, b, c, d}) {
                    Tomulo::Vertex v{};
                    v.pos = p;
                    v.color = colour;
                    v.texCoord = glm::vec2(0.5f);
                    v.normal = normal;
                    vertices.push_back(v);
                }
                for (uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) indices.push_back(base + i);
            };
            const float depth = 1.0f;
            for (int y = 0; y < h; y++) {
                for (int x = 0; x < w; x++) {
                    if (!solid(x, y)) continue;
                    const uint8_t* p = reinterpret_cast<const uint8_t*>(&look.rgba[static_cast<size_t>((y * w + x) * 4)]);
                    const glm::vec3 colour(p[0] / 255.0f, p[1] / 255.0f, p[2] / 255.0f);
                    // Picture x to -X (its left in front), picture y down from the top to Y up from the feet.
                    const float x0 = static_cast<float>(w) * 0.5f - static_cast<float>(x + 1), x1 = x0 + 1.0f;
                    const float y0 = static_cast<float>(h - 1 - y), y1 = y0 + 1.0f;
                    const float z0 = -depth, z1 = depth;
                    quad({x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}, {0, 0, 1}, colour);
                    quad({x1, y0, z0}, {x0, y0, z0}, {x0, y1, z0}, {x1, y1, z0}, {0, 0, -1}, colour);
                    if (!solid(x, y - 1)) quad({x0, y1, z1}, {x1, y1, z1}, {x1, y1, z0}, {x0, y1, z0}, {0, 1, 0}, colour);
                    if (!solid(x, y + 1)) quad({x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1}, {0, -1, 0}, colour * 0.8f);
                    if (!solid(x - 1, y)) quad({x1, y0, z1}, {x1, y0, z0}, {x1, y1, z0}, {x1, y1, z1}, {1, 0, 0}, colour * 0.9f);
                    if (!solid(x + 1, y)) quad({x0, y0, z0}, {x0, y0, z1}, {x0, y1, z1}, {x0, y1, z0}, {-1, 0, 0}, colour * 0.9f);
                }
            }
            if (vertices.empty()) {
                return;
            }
            model = assets->createModel(name, vertices, indices);
        }
        Tomulo::GameObject& object = scene->addObject("animal", model, assets->loadMaterial("textures/beast_white.png"));
        object.solid = false;
        view.parts.push_back(object.id);
    }

    void ChickenView::placeCutout(View& view) {
        if (view.parts.empty() || looks == nullptr) {
            return;
        }
        Tomulo::GameObject* object = scene->findById(view.parts[0]);
        if (object == nullptr) {
            return;
        }
        // A cell's size so it stands its height; walking it bobs and rocks a little; dead it lies on its side.
        const Net::ContinuumLooksMessage::Look& look = looks->looks[static_cast<size_t>(view.cutout)];
        const float cell = view.tall / static_cast<float>(std::max<uint8_t>(1, look.height));
        const float alive = 1.0f - std::clamp(view.lying * 2.0f, 0.0f, 1.0f);
        const float moving = std::clamp(view.speed / 1.5f, 0.0f, 1.0f) * alive;
        const float bob = moving * 0.06f * view.tall * std::fabs(std::sin(view.phase));
        const float rock = moving * 5.0f * std::sin(view.phase);
        object->transform = Tomulo::Transform(view.position + glm::dvec3(0.0, bob, 0.0), glm::vec3(rock, view.yaw, 90.0f * view.lying), glm::vec3(cell));
        object->previous = object->transform;
        object->visible = true;
    }

    void ChickenView::createParts(View& view) {
        if (view.cutout >= 0 && looks != nullptr && static_cast<size_t>(view.cutout) < looks->looks.size()) {
            createCutout(view);
            return;
        }
        if (view.species == Net::Species::Krikkenkakkelkookel) {
            createBossParts(view);
            return;
        }
        if (view.species == Net::Species::MajesticOwl) {
            createOwlParts(view);
            return;
        }
        const SpeciesLook& look = lookFor(view.species, view.head, view.tail, view.wings);
        for (size_t i = 0; i < look.count; i++) {
            // Each part drawn in the shape that suits it (BeastShapes::shapeFor): rounded bodies and heads, tapered legs,
            // horns and tails swelling to a point, eyes with a glint.
            const Part& part = look.parts[i];
            const std::string texture = partTexture(part, view.coat, view.black);
            // (The saddle's straps and flaps stay flat boxes, and never shine.)
            Tomulo::Model* model = beastShapeModel(assets, part.saddle ? BeastShapes::Box : BeastShapes::shapeFor(part.size, part.leg != 0, part.texture != nullptr ? part.texture : "", part.segment),
                                                   view.shiny && !part.saddle);
            Tomulo::GameObject& object = scene->addObject("animal", model, assets->loadMaterial(texture));
            // Things the player aims at are found through ChickenView, not the scene's raycast.
            object.solid = false;
            view.parts.push_back(object.id);
        }
    }

    void ChickenView::remove(View& view) {
        for (uint32_t id : view.parts) {
            scene->removeObject(id);
        }
        view.parts.clear();
    }

    void ChickenView::placeBird(View& view) {
        const SpeciesLook& look = lookFor(view.species, view.head, view.tail, view.wings);
        // On the ground it hops and pecks; in the air (view.air) its wings spread and beat, its legs tuck up and its tail
        // fans, it banks into its turns and tips its beak up as it climbs. It beats its wings hard going up and glides
        // now and then on the level or coming down (an eagle glides nearly all the time, and beats them slowly). A dead
        // one lies on its side, wings half open. The numbers are a crow's; a bigger bird is the same shape, k times the
        // size.
        const float k = look.pivot / 0.17f;
        const float beatsPerSecond = view.species == Net::Species::Eagle ? 1.7f : view.species == Net::Species::Owl ? 2.4f : 3.4f;
        const float alive = 1.0f - std::clamp(view.lying * 2.0f, 0.0f, 1.0f);
        const float air = view.air;
        const float ground = 1.0f - air;
        const float moving = std::clamp(view.speed / look.walkSpeed, 0.0f, 1.0f) * alive * ground;
        // (An owl on its branch does not peck: it sits, turning its head.)
        const float peck = view.species == Net::Species::Owl ? 0.0f : (1.0f - moving) * alive * ground * Tomulo::Gait::dip(Tomulo::Gait::Peck, view.time);
        const float hop = moving * 0.05f * k * std::fabs(std::sin(view.phase));
        const float beat = std::sin(view.time * 2.0f * Pi * beatsPerSecond);
        const float beatAmplitude = 42.0f * (1.0f - 0.85f * view.glide) * alive;
        const float raise = 12.0f + beatAmplitude * beat;
        const float tipRaise = 0.5f * beatAmplitude * std::sin(view.time * 2.0f * Pi * beatsPerSecond - 0.8f);
        const float pitch = std::clamp(view.climb * 6.0f, -25.0f, 30.0f) * air * alive;
        const float bank = std::clamp(-view.turnRate * 0.35f, -40.0f, 40.0f) * air * alive;

        const glm::vec3 middle(0.0f, look.pivot, 0.0f);
        const glm::mat4 lie = shift(glm::vec3(0.0f, (look.half - look.pivot) * view.lying, 0.0f)) * about(middle, rotX(90.0f * view.lying));
        // (Around the bird: its place in the world is added to each part's, in double.)
        const glm::mat4 standing = shift(glm::vec3(0.0f, hop, 0.0f)) * rotY(view.yaw) * lie * about(middle, rotZ(pitch) * rotX(bank));
        // (Pecking it tips forward over its legs, and the head goes on down from the neck.)
        const glm::mat4 body = standing * about(middle, rotZ(-24.0f * peck));
        size_t index = 0;
        auto put = [&](const glm::mat4& frame, const glm::vec3& offset, const glm::vec3& size) {
            Tomulo::GameObject* object = index < view.parts.size() ? scene->findById(view.parts[index]) : nullptr;
            index++;
            if (object == nullptr) {
                return;
            }
            const glm::mat4 m = frame * shift(offset);
            object->transform = Tomulo::Transform(view.position + glm::dvec3(glm::vec3(m[3])), eulerYXZ(glm::mat3(m)), size);
            object->previous = object->transform;
            object->visible = true;
        };
        auto mix = [&](const glm::vec3& folded, const glm::vec3& spread) { return glm::mix(folded, spread, air); };
        // (In CrowParts' order.)
        const Part* parts = look.parts;
        put(body, parts[0].offset, parts[0].size);
        put(body, parts[1].offset, mix(parts[1].size, glm::vec3(0.15f, 0.02f, 0.17f) * k));
        // Its head turns at the back of the skull: down to peck, and from side to side while it stands with it up.
        float lookYaw = 0.0f, lookPitch = 0.0f;
        Tomulo::Gait::glance(view.time, lookYaw, lookPitch);
        const float looking = (1.0f - moving) * alive * ground * (1.0f - peck);
        const glm::vec3 neck(parts[2].offset.x - 0.5f * parts[2].size.x, parts[2].offset.y - 0.3f * parts[2].size.y, 0.0f);
        const glm::mat4 head = body * about(neck, rotY(glm::degrees(lookYaw) * looking) * rotZ(-62.0f * peck + glm::degrees(lookPitch) * looking));
        for (size_t i = 2; i <= 5; i++) {
            put(head, parts[i].offset, parts[i].size);
        }
        for (int side = 0; side < 2; side++) {
            // Left (-z) and right (+z): the same turn raises the one and lowers the other.
            const float s = side == 0 ? -1.0f : 1.0f;
            const glm::vec3 shoulder = glm::vec3(0.02f, 0.21f, 0.06f * s) * k, elbow = glm::vec3(0.02f, 0.21f, 0.32f * s) * k;
            const glm::mat4 inner = body * about(shoulder, rotX(-s * raise * air));
            const glm::mat4 outer = inner * about(elbow, rotX(-s * tipRaise * air));
            const Part& wing = parts[6 + side];
            const Part& tip = parts[8 + side];
            put(inner, mix(wing.offset, glm::vec3(0.02f, 0.21f, 0.19f * s) * k), mix(wing.size, glm::vec3(0.15f, 0.02f, 0.26f) * k));
            put(outer, mix(tip.offset, glm::vec3(0.0f, 0.21f, 0.43f * s) * k), mix(tip.size, glm::vec3(0.12f, 0.015f, 0.22f) * k));
        }
        for (int side = 0; side < 2; side++) {
            const Part& leg = parts[10 + side];
            // (Walking, each leg swings about its hip by turns, the foot lifted forward and set down behind.)
            float swing, lift;
            Tomulo::Gait::step(view.phase / (2.0f * Pi) + (leg.leg > 0 ? 0.0f : 0.5f), 0.55f, swing, lift);
            const glm::vec3 hip = leg.offset + glm::vec3(0.0f, 0.5f * leg.size.y, 0.0f);
            const glm::mat4 stepping = about(hip, rotZ(28.0f * moving * swing)) * shift(glm::vec3(0.0f, 0.15f * leg.size.y * lift * moving, 0.0f));
            put(standing * stepping, mix(leg.offset, glm::vec3(-0.08f * k, 0.12f * k, leg.offset.z)), mix(leg.size, glm::vec3(0.025f, 0.05f, 0.025f) * k));
        }
        // (A look's parts past a crow's twelve: on its head or its body, as they are marked.)
        for (size_t i = 12; i < look.count; i++) {
            put(parts[i].head ? head : body, parts[i].offset, parts[i].size);
        }
    }

    void ChickenView::place(View& view) {
        if (view.cutout >= 0) {
            placeCutout(view);
            return;
        }
        if (Tomulo::Chickens::bird(view.species)) {
            placeBird(view);
            return;
        }
        const SpeciesLook& look = lookFor(view.species, view.head, view.tail, view.wings);
        const float yawRadians = glm::radians(view.yaw);
        const float c = std::cos(yawRadians), s = std::sin(yawRadians);
        const bool running = view.state == Net::ChickenState::Running;
        // Standing still it grazes, sniffs or pecks and looks about; walking it nods in step and swings its legs.
        // (A dead one lies still: no pecking, no stride.)
        const float alive = 1.0f - std::clamp(view.lying * 2.0f, 0.0f, 1.0f);
        const float moving = std::clamp(view.speed / look.walkSpeed, 0.0f, 1.0f) * alive;
        // A charging cow (and a wolf) keeps its head low.
        const float lowered = (view.species == Net::Species::Cow || view.species == Net::Species::Wolf) && view.lying < 0.5f ? view.run * alive : 0.0f;
        // A crocodile does not graze: its jaws snap open now and then instead (the head tips up), wide while it charges.
        const bool croc = view.species == Net::Species::Crocodile;
        const float snap = croc ? alive * std::max(Tomulo::Gait::snapAt(view.time), running && view.lying < 0.5f ? std::fabs(std::sin(view.time * 6.5f)) : 0.0f) : 0.0f;
        float lookYaw = 0.0f, lookPitch = 0.0f;
        Tomulo::Gait::glance(view.time, lookYaw, lookPitch);
        // A frog moves in hops: the whole body leaps with each stride.
        // (A koi does not bob: it stays at the top of the water.)
        const float bob = view.species == Net::Species::Frog ? moving * 0.08f * std::fabs(std::sin(view.phase)) : Tomulo::Chickens::koi(view.species) ? 0.0f : moving * 0.02f * std::sin(view.phase * 2.0f);
        const bool frog = view.species == Net::Species::Frog;
        // Swimmers rise and fall a little with the water; a fleeing dolphin leaps clear of it, again and again.
        const bool swimmer = Tomulo::Chickens::seaAnimal(view.species) && view.species != Net::Species::Octopus;
        const float rise = (swimmer ? 0.04f * std::sin(view.time * 1.5f) * alive : 0.0f)
                           + (view.species == Net::Species::Dolphin && running && alive > 0.5f ? 0.8f * std::max(0.0f, std::sin(view.time * 3.2f)) : 0.0f);
        const Tomulo::Gait::Rig& rig = rigFor(view.species, view.head, view.tail, view.wings);
        if (rig.walks) {
            // A walker (gait.hpp): its legs swing about the hips and bend at the knees, trotting or galloping, its body
            // rides on them and sways, and standing it breathes. Its head turns on its neck (Gait::pose). One with a saddle on
            // does not put its head down, and looks about less.
            // Lying on its side: a turn of 90 degrees about the way it faces.
            Tomulo::Gait::Motion motion;
            motion.phase = view.phase;
            motion.moving = moving;
            motion.run = view.run;
            motion.time = view.time;
            motion.alive = alive;
            const float still = (1.0f - moving) * alive;
            const float down = view.saddled ? 0.0f : still * Tomulo::Gait::dip(rig.idle, view.time);
            motion.graze = down;
            motion.lowered = lowered;
            motion.snap = glm::radians(30.0f) * snap;
            const float looking = still * (1.0f - std::min(1.0f, 1.6f * down)) * (view.saddled ? 0.4f : 1.0f);
            motion.lookYaw = lookYaw * looking;
            motion.lookPitch = lookPitch * looking;
            glm::vec3 breathe;
            float rodLength = 0.0f;
            Tomulo::Gait::pose(rig, motion, view.bones, breathe, rodLength);
            const glm::vec3 middle(0.0f, look.pivot, 0.0f);
            const glm::mat4 world = rotY(view.yaw) * shift(glm::vec3(0.0f, (look.half - look.pivot) * view.lying, 0.0f)) * about(middle, rotX(-90.0f * view.lying));
            static const std::vector<char> noWings;
            const std::vector<char>& wings = view.open > 0.01f ? wingParts(look, rig) : noWings;
            for (size_t i = 0; i < look.count && i < view.parts.size(); i++) {
                Tomulo::GameObject* object = scene->findById(view.parts[i]);
                if (object == nullptr) {
                    continue;
                }
                const Part& part = look.parts[i];
                const glm::vec3 offset = part.offset;
                // Flying, the wings open and beat (wingBeat).
                glm::mat4 beat(1.0f);
                if (view.open > 0.01f && i < wings.size() && wings[i]) {
                    beat = wingBeat(part, view.open, view.flapClock);
                }
                const glm::mat4 m = world * view.bones[i] * beat * shift(offset);
                const glm::vec3 size = static_cast<int>(i) == rig.torso ? part.size * breathe : Tomulo::Gait::neckSized(rig, i, part.size, rodLength);
                // (A young one is the same, smaller.)
                object->transform = Tomulo::Transform(view.position + glm::dvec3(glm::vec3(m[3]) * view.size), eulerYXZ(glm::mat3(m)), size * view.size);
                object->previous = object->transform;
                object->visible = part.saddle ? view.saddled : !(part.bare && view.saddled);
            }
            return;
        }
        const float stride = std::sin(view.phase);
        // No walker (a frog, a duck, a snake, a worm): its head turns at the neck all the same, as far as it is told here. A
        // duck dabbles: it tips right over, tail up, its head under. Sea animals only sway theirs forward as they swim.
        const bool duck = view.species == Net::Species::Duck;
        const bool sea = Tomulo::Chickens::seaAnimal(view.species);
        const float still = (1.0f - moving) * alive;
        const float down = still * Tomulo::Gait::dip(frog ? Tomulo::Gait::Sniff : Tomulo::Gait::Graze, view.time);
        const glm::vec3 joint = frog ? glm::vec3(0.05f, 0.06f, 0.0f) : duck ? glm::vec3(0.12f, 0.17f, 0.0f) : rig.neck.poll;
        const bool turnsHead = frog || duck || (!sea && rig.neck.has);
        const float headPitch = turnsHead ? (frog ? 22.0f * down : duck ? -35.0f * down : std::max(-25.0f, glm::degrees(rig.neck.headTurn + rig.neck.neckTurn)) * down) + glm::degrees(lookPitch) * still * (1.0f - down) : 0.0f;
        const float headYaw = turnsHead ? glm::degrees(lookYaw) * still * (1.0f - down) + 6.0f * moving * std::sin(view.phase * 2.0f) : 0.0f;
        const glm::mat4 tip = duck ? about(glm::vec3(0.0f, 0.03f, 0.0f), rotZ(-55.0f * down)) : glm::mat4(1.0f);
        for (size_t i = 0; i < look.count && i < view.parts.size(); i++) {
            Tomulo::GameObject* object = scene->findById(view.parts[i]);
            if (object == nullptr) {
                continue;
            }
            const Part& part = look.parts[i];
            glm::vec3 offset = part.offset;
            glm::vec3 size = part.size;
            const glm::mat4 turned = part.head ? tip * about(joint, rotY(headYaw) * rotZ(headPitch)) : tip;
            const bool isTurned = duck ? down > 0.0f || (part.head && (headYaw != 0.0f || headPitch != 0.0f)) : part.head && (headYaw != 0.0f || headPitch != 0.0f);
            if (isTurned) {
                offset = glm::vec3(turned * glm::vec4(offset, 1.0f));
            }
            if (part.head) {
                if (sea) {
                    offset.x += 0.03f * moving * std::sin(view.phase * 2.0f);
                }
            } else if (part.leg != 0) {
                offset.x += look.swing * 0.25f * moving * static_cast<float>(part.leg) * stride;
            } else {
                offset.y += bob;
            }
            offset.y += rise;
            if (frog && (part.head || part.leg != 0)) {
                offset.y += bob;
            }
            // Lying on its side: a turn of 90 degrees about the way it faces.
            const glm::vec3 lyingOffset(offset.x, look.half + offset.z, -(offset.y - look.pivot));
            const glm::vec3 lyingSize(size.x, size.z, size.y);
            offset = glm::mix(offset, lyingOffset, view.lying);
            size = glm::mix(size, lyingSize, view.lying);
            // Turned by the yaw (forward (1, 0, 0) becomes (cos, 0, -sin)).
            const glm::vec3 world(offset.x * c + offset.z * s, offset.y, -offset.x * s + offset.z * c);
            const glm::vec3 angles = isTurned ? eulerYXZ(glm::mat3(rotY(view.yaw) * turned)) : glm::vec3(0.0f, view.yaw, 0.0f);
            object->transform = Tomulo::Transform(view.position + glm::dvec3(world * view.size), angles, size * view.size);
            object->previous = object->transform;
            object->visible = part.saddle ? view.saddled : !(part.bare && view.saddled);
        }
    }

    void ChickenView::update(const std::vector<Net::ChickenEntry>& told, float deltaTime) {
        const float dt = std::clamp(deltaTime, 0.0001f, 0.1f);
        // The ones the server no longer tells about are gone (far away, or looted).
        for (auto it = chickens.begin(); it != chickens.end();) {
            const bool still = std::any_of(told.begin(), told.end(), [&](const Net::ChickenEntry& entry) { return entry.id == it->first; });
            if (!still) {
                remove(it->second);
                it = chickens.erase(it);
            } else {
                ++it;
            }
        }
        for (const Net::ChickenEntry& entry : told) {
            auto found = chickens.find(entry.id);
            if (found == chickens.end()) {
                View view;
                view.species = entry.species;
                view.position = view.target = entry.position;
                view.yaw = view.targetYaw = entry.yaw;
                view.state = entry.state;
                view.time = static_cast<float>(entry.id % 97);
                view.callIn = 2.0f + static_cast<float>((entry.id * 7919u) % 100u) * (entry.species == Net::Species::Cow ? 0.2f : 0.1f);
                view.lying = entry.state == Net::ChickenState::Dead ? 1.0f : 0.0f;
                view.health = entry.health;
                view.coat = Tomulo::Chickens::koi(entry.species) ? entry.growth & 15 : Tomulo::Chickens::coatOf(entry.id);
                view.black = entry.species == Net::Species::Sheep && Tomulo::Chickens::blackSheep(entry.id);
                view.air = entry.state == Net::ChickenState::Flying ? 1.0f : 0.0f;
                view.head = entry.head;
                view.tail = entry.tail;
                view.wings = entry.wings;
                view.shiny = entry.shiny;
                view.person = entry.person;
                if (const auto look = cutoutOf.find(entry.id); look != cutoutOf.end()) {
                    view.cutout = look->second.first;
                    view.tall = static_cast<float>(look->second.second) * 0.1f;
                }
                createParts(view);
                found = chickens.emplace(entry.id, view).first;
            }
            View& view = found->second;
            // (A hybrid's head, tail, wings or shine told late, or changed: its parts made again.)
            if (view.cutout < 0 && (view.head != entry.head || view.tail != entry.tail || view.wings != entry.wings || view.shiny != entry.shiny)) {
                remove(view);
                view.head = entry.head;
                view.tail = entry.tail;
                view.wings = entry.wings;
                view.shiny = entry.shiny;
                createParts(view);
            }
            // (A bird shot in the air thuds when it lands, not up there.)
            if (view.state != Net::ChickenState::Dead && entry.state == Net::ChickenState::Dead) {
                if (view.state == Net::ChickenState::Flying) {
                    view.falling = 0.0f;
                } else {
                    deaths.push_back(entry.position);
                }
            }
            // Hit and running (a chicken) or charging (a cow): it cries out.
            if (view.state == Net::ChickenState::Walking && entry.state == Net::ChickenState::Running) {
                calls.push_back({Call::Kind::Hurt, view.species, entry.position, 0.88f + 0.26f * static_cast<float>((entry.id * 31u) % 10u) / 9.0f});
            }
            if (Tomulo::Chickens::bird(view.species)) {
                // A bird does not run: hurt it cries out (and the flock flies off); taking off, its wings clap.
                if (entry.health < view.health && entry.state != Net::ChickenState::Dead) {
                    calls.push_back({Call::Kind::Hurt, view.species, entry.position, 0.88f + 0.26f * static_cast<float>((entry.id * 31u) % 10u) / 9.0f});
                }
                if (view.state != Net::ChickenState::Flying && view.state != Net::ChickenState::Dead && entry.state == Net::ChickenState::Flying) {
                    calls.push_back({Call::Kind::Gust, view.species, entry.position, 0.88f + 0.26f * static_cast<float>((entry.id * 31u) % 10u) / 9.0f});
                }
            }
            if (Net::isBoss(view.species)) {
                // (Hurt: a grunt, at most every so often, as the blows rain on it.)
                if (entry.health + 2 < view.health && view.hurtQuiet <= 0.0f && entry.state != Net::BossState::Dead) {
                    view.hurtQuiet = 0.45f;
                    calls.push_back({Call::Kind::Hurt, view.species, entry.position, 1.0f});
                }
                if (entry.state != view.state) {
                    const uint8_t from = view.state;
                    view.state = entry.state;
                    view.stateTime = 0.0f;
                    if (view.species == Net::Species::MajesticOwl) {
                        owlStateChanged(view, from, entry.id);
                    } else {
                        bossStateChanged(view, from, entry.id);
                    }
                }
            }
            view.health = entry.health;
            view.state = entry.state;
            view.pet = entry.pet;
            view.person = entry.person;
            view.size = Tomulo::Breeding::sizeFor(static_cast<float>(entry.growth) / 255.0f);
            if (entry.toldAt != view.toldAt) {
                // (Not told of for a while before, a snapshot or two lost: no speed from that.)
                const double apart = entry.toldAt - view.toldAt;
                view.velocity = view.toldAt > 0.0 && apart > 0.0 && apart <= GoOnSeconds && glm::distance(entry.position, view.target) < 8.0
                                    ? glm::vec3((entry.position - view.target) / apart) : glm::vec3(0.0f);
                view.toldAt = entry.toldAt;
                view.sinceTold = 0.0f;
            }
            view.target = entry.position;
            view.targetYaw = entry.yaw;
        }
        for (auto& entry : chickens) {
            View& view = entry.second;
            const glm::dvec3 before = view.position;
            view.sinceTold += dt;
            const glm::dvec3 goal = view.target + glm::dvec3(view.velocity * std::min(view.sinceTold, static_cast<float>(GoOnSeconds)));
            if (glm::distance(view.position, goal) > 8.0) {
                view.position = goal;
            } else {
                view.position += (goal - view.position) * static_cast<double>(std::min(1.0f, dt * 9.0f));
            }
            const float turn = std::fmod(view.targetYaw - view.yaw + 540.0f, 360.0f) - 180.0f;
            // (Eased gently: a body turning to face what it fights does not whip round.)
            view.yaw += turn * std::min(1.0f, dt * 6.0f);
            const float travelled = static_cast<float>(glm::length(glm::dvec2(view.position.x - before.x, view.position.z - before.z))) / dt;
            view.speed += (travelled - view.speed) * std::min(1.0f, dt * 8.0f);
            // How fast it climbs and turns (a bird tips and banks by them), and how far its wings are spread: in the air,
            // half open on a dead one.
            view.climb += (static_cast<float>(view.position.y - before.y) / dt - view.climb) * std::min(1.0f, dt * 4.0f);
            view.turnRate += (turn * std::min(1.0f, dt * 12.0f) / dt - view.turnRate) * std::min(1.0f, dt * 4.0f);
            const float spread = view.state == Net::ChickenState::Flying ? 1.0f : view.state == Net::ChickenState::Dead ? 0.45f : 0.0f;
            view.air += (spread - view.air) * std::min(1.0f, dt * 6.0f);
            // A griffin in the wild is always on the wing, circling and diving (Flock::stepGriffin; only a tagged one comes down, and the
            // server tells only birds as flying): its wings beat as a ridden flyer's do.
            const bool onTheWing = view.species == Net::Species::Griffin && !view.pet && view.state != Net::ChickenState::Dead;
            view.open += ((onTheWing ? 1.0f : 0.0f) - view.open) * std::min(1.0f, dt * 6.0f);
            if (view.open > 0.01f) {
                view.flapClock = std::fmod(view.flapClock + dt * 2.5f * 2.0f * Pi, 2.0f * Pi);
            }
            // (An eagle glides unless it climbs hard, with a few slow beats now and then.)
            const float gliding = view.species == Net::Species::Eagle
                                      ? (view.climb < 0.8f && std::sin(view.time * 0.3f + static_cast<float>(entry.first % 7u)) < 0.8f ? 1.0f : 0.0f)
                                      : std::clamp(std::sin(view.time * 0.45f + static_cast<float>(entry.first % 7u)) * 3.0f - 0.6f, 0.0f, 1.0f) * (view.climb < 0.3f ? 1.0f : 0.0f);
            view.glide += (gliding - view.glide) * std::min(1.0f, dt * 3.0f);
            if (view.falling >= 0.0f) {
                view.falling += dt;
                if (view.falling > 0.4f && view.climb > -0.5f) {
                    deaths.push_back(view.position);
                    view.falling = -1.0f;
                }
            }
            view.time += dt;
            view.stateTime += dt;
            view.hurtQuiet -= dt;
            view.callIn -= dt;
            if (view.callIn <= 0.0f) {
                // The next call: cows are slower to speak than chickens (and the boss growls, or snores in its sleep);
                // a horse now and then, a wolf howls seldom.
                const bool cow = view.species == Net::Species::Cow || Net::isBoss(view.species) || view.species == Net::Species::Horse
                                 || view.species == Net::Species::Unicorn || view.species == Net::Species::Sheep || view.species == Net::Species::Pig
                                 || view.species == Net::Species::Crocodile || view.species == Net::Species::Dolphin || view.species == Net::Species::Shark
                                 || view.species == Net::Species::Octopus || view.species == Net::Species::Crow;
                // (A wolf howls seldom, a whale sings seldom, and an eagle seldom cries.)
                const bool wolf = view.species == Net::Species::Wolf || view.species == Net::Species::Whale || view.species == Net::Species::Eagle
                                  || view.species == Net::Species::Owl;
                view.callIn = (wolf ? 25.0f : cow ? 9.0f : 4.0f) + std::fmod(view.time * 7.31f, 1.0f) * (wolf ? 40.0f : cow ? 18.0f : 11.0f);
                // (The people say nothing on their own.)
                if (view.state != Net::ChickenState::Dead && !Tomulo::Npc::person(view.species)) {
                    calls.push_back({Call::Kind::Idle, view.species, view.position, 0.88f + 0.26f * static_cast<float>((entry.first * 31u) % 10u) / 9.0f});
                }
            }
            // Small steps, quicker the faster it goes (a walker's feet keep still on the ground: gait.hpp).
            advance(view, dt, view.state == Net::ChickenState::Running);
            if (view.phase > 2000.0f * Pi) {
                view.phase = std::fmod(view.phase, 2.0f * Pi);
            }
            const float lyingTarget = view.state == Net::ChickenState::Dead ? 1.0f : 0.0f;
            if (view.species == Net::Species::Krikkenkakkelkookel) {
                // The boss falls slowly, and has a skeleton of its own.
                view.lying += (lyingTarget - view.lying) * std::min(1.0f, dt * 2.5f);
                placeBoss(view, dt);
                continue;
            }
            if (view.species == Net::Species::MajesticOwl) {
                view.lying += (lyingTarget - view.lying) * std::min(1.0f, dt * 2.5f);
                placeOwl(view, dt);
                continue;
            }
            view.lying += (lyingTarget - view.lying) * std::min(1.0f, dt * 10.0f);
            place(view);
        }
    }

    uint32_t ChickenView::aliveUnderRay(const glm::dvec3& origin, const glm::vec3& direction, const glm::dvec3& from, float blockedAt, float meleeReach, bool flying,
                                        bool forgiving) const {
        uint32_t best = 0;
        float bestScore = 1.0e9f;
        const float coneCos = std::cos(glm::radians(Net::MeleeConeDegrees));
        const float underCos = std::cos(glm::radians(Net::MeleeUnderDegrees));
        glm::vec2 flat(direction.x, direction.z);
        flat = glm::length(flat) > 1.0e-4f ? glm::normalize(flat) : glm::vec2(0.0f);
        for (const auto& entry : chickens) {
            const View& view = entry.second;
            const SpeciesLook& look = lookFor(view.species, view.head, view.tail, view.wings);
            // (A cow is big: its middle is further from the player when they touch. The boss is bigger still.)
            const float reach = meleeReach + bulkOf(view.species) + (forgiving ? Net::MeleeSlack : 0.0f);
            const float away = static_cast<float>(glm::distance(view.position, from));
            if (view.state == Net::ChickenState::Dead || (view.state == Net::ChickenState::Flying && !flying) || away > reach) {
                continue;
            }
            // (From the ray's origin. The owl has no look of the animals': its middle and girth are its own.)
            const bool owl = view.species == Net::Species::MajesticOwl;
            const float aimHeight = owl ? 2.2f : look.aimHeight * view.size, aimRadius = owl ? 1.7f : look.aimRadius * view.size;
            const glm::vec3 center(view.position + glm::dvec3(0.0, aimHeight, 0.0) - origin);
            const float along = glm::dot(center, direction);
            if (!forgiving) {
                if (along < 0.0f || along >= blockedAt + 0.5f || along >= bestScore) {
                    continue;
                }
                if (glm::length(direction * along - center) <= aimRadius) {
                    bestScore = along;
                    best = entry.first;
                }
                continue;
            }
            // A blow: on the ray's line (a body at least MeleeMinRadius wide), in the cone when close, or close by at the feet
            // a little to the side; not behind a wall. The nearest to the player wins.
            if (along >= blockedAt + 0.5f) {
                continue;
            }
            const float length = glm::length(center);
            const bool onLine = along > 0.0f && glm::length(direction * along - center) <= std::max(aimRadius, Net::MeleeMinRadius);
            const bool inCone = away <= Net::MeleeConeReach + bulkOf(view.species) && length > 1.0e-4f && glm::dot(center / length, direction) >= coneCos;
            glm::vec2 toward(static_cast<float>(view.position.x - from.x), static_cast<float>(view.position.z - from.z));
            const float flatAway = glm::length(toward);
            const bool atFeet = flatAway <= Net::MeleeUnderReach && (flatAway < 0.3f || glm::dot(toward / std::max(flatAway, 1.0e-4f), flat) >= underCos);
            if ((onLine || inCone || atFeet) && away < bestScore) {
                bestScore = away;
                best = entry.first;
            }
        }
        return best;
    }

    bool ChickenView::aimPoint(uint32_t id, glm::dvec3& point) const {
        auto found = chickens.find(id);
        if (found == chickens.end() || found->second.state == Net::ChickenState::Dead) {
            return false;
        }
        point = found->second.position + glm::dvec3(0.0, found->second.species == Net::Species::MajesticOwl ? 2.2f
                                                         : lookFor(found->second.species, found->second.head, found->second.tail, found->second.wings).aimHeight * found->second.size, 0.0);
        return true;
    }

    std::vector<ChickenView::Living> ChickenView::living() const {
        std::vector<Living> found;
        found.reserve(chickens.size());
        for (const auto& entry : chickens) {
            if (entry.second.state != Net::ChickenState::Dead) {
                found.push_back({entry.first, entry.second.species, entry.second.position, entry.second.health, entry.second.pet, entry.second.size, entry.second.head,
                                 entry.second.tail, entry.second.wings, entry.second.shiny, entry.second.person, entry.second.coat});
            }
        }
        return found;
    }

    void ChickenView::people(std::vector<Figure>& out) const {
        out.clear();
        for (const auto& entry : chickens) {
            const View& view = entry.second;
            if (Tomulo::Npc::person(view.species)) {
                out.push_back({entry.first, view.species, view.person, view.position, view.yaw, view.speed, view.state == Net::ChickenState::Running, view.lying});
            }
        }
    }

    uint32_t ChickenView::personNear(const glm::dvec3& from, float reach, float vertical) const {
        uint32_t best = 0;
        double bestDistance = reach;
        for (const auto& entry : chickens) {
            const View& view = entry.second;
            const double across = glm::length(glm::dvec2(view.position.x - from.x, view.position.z - from.z));
            if (Tomulo::Npc::person(view.species) && view.state != Net::ChickenState::Dead && across <= bestDistance && std::fabs(view.position.y - from.y) <= vertical) {
                bestDistance = across;
                best = entry.first;
            }
        }
        return best;
    }

    bool ChickenView::personOf(uint32_t id, uint8_t& species, Tomulo::Npc::Person& person, glm::dvec3& position) const {
        auto found = chickens.find(id);
        if (found == chickens.end() || found->second.state == Net::ChickenState::Dead || !Tomulo::Npc::person(found->second.species)) {
            return false;
        }
        species = found->second.species;
        person = found->second.person;
        position = found->second.position;
        return true;
    }

    std::vector<ChickenView::Burning> ChickenView::burning(const Tomulo::Terrain::Field& terrain, const Tomulo::Fire::Flames& flames) const {
        std::vector<Burning> found;
        for (const auto& entry : chickens) {
            const View& view = entry.second;
            if (view.state == Net::ChickenState::Dead || view.state == Net::ChickenState::Flying || Net::isBoss(view.species)
                || Tomulo::Chickens::seaAnimal(view.species)) {
                continue;
            }
            // Where the server has it (the drawn spot trails it a little).
            if (terrain.lavaAt(view.target) || flames.burningAt(view.target)) {
                found.push_back({entry.first, view.position, Tomulo::Chickens::bodyHeight(view.species), Tomulo::Chickens::bodyRadius(view.species)});
            }
        }
        return found;
    }

    uint32_t ChickenView::deadNear(const glm::dvec3& position) const {
        uint32_t best = 0;
        float bestDistance = Net::LootReach;
        for (const auto& entry : chickens) {
            const float distance = glm::distance(entry.second.position, position);
            if (entry.second.state == Net::ChickenState::Dead && distance <= bestDistance) {
                bestDistance = distance;
                best = entry.first;
            }
        }
        return best;
    }

    bool ChickenView::alive(uint32_t id) const {
        auto found = chickens.find(id);
        return found != chickens.end() && found->second.state != Net::ChickenState::Dead;
    }

    uint8_t ChickenView::speciesSeen(uint32_t id) const {
        auto found = chickens.find(id);
        return found != chickens.end() ? found->second.species : Net::Species::Count;
    }

    uint8_t ChickenView::speciesOf(uint32_t id) const {
        auto found = chickens.find(id);
        return found != chickens.end() && found->second.state != Net::ChickenState::Dead ? found->second.species : Net::Species::Count;
    }

    uint8_t ChickenView::attackerNear(const glm::dvec3& position, float range) const {
        uint8_t best = Net::Species::Count;
        float bestDistance = range;
        for (const auto& entry : chickens) {
            const View& view = entry.second;
            const bool fights = view.species == Net::Species::Cow || view.species == Net::Species::Wolf || view.species == Net::Species::Griffin || view.species == Net::Species::Scylla || view.species == Net::Species::Chimera || view.species == Net::Species::Manticore || Net::isBoss(view.species)
                                || view.species == Net::Species::Crocodile || view.species == Net::Species::Shark || view.species == Net::Species::Whale
                                || view.species == Net::Species::Octopus || view.species == Net::Species::Trader
                                || (Tomulo::Beasts::of(view.species) != nullptr && Tomulo::Beasts::of(view.species)->temper != Tomulo::Beasts::Temper::Skittish);
            const float distance = glm::distance(view.position, position) - Tomulo::Chickens::bodyRadius(view.species);
            if (fights && view.state != Net::ChickenState::Dead && distance <= bestDistance) {
                bestDistance = distance;
                best = view.species;
            }
        }
        return best;
    }

    void ChickenView::updateRidden(const std::vector<Ridden>& told, float deltaTime) {
        const float dt = std::clamp(deltaTime, 0.0001f, 0.1f);
        for (auto it = ridden.begin(); it != ridden.end();) {
            const bool still = std::any_of(told.begin(), told.end(), [&](const Ridden& entry) {
                return entry.rider == it->first && entry.species == it->second.species && entry.coat == it->second.coat && entry.head == it->second.head
                       && entry.tail == it->second.tail && entry.wings == it->second.wings && entry.shiny == it->second.shiny && entry.saddled == it->second.saddled;
            });
            if (!still) {
                remove(it->second);
                it = ridden.erase(it);
            } else {
                ++it;
            }
        }
        for (const Ridden& entry : told) {
            auto found = ridden.find(entry.rider);
            if (found == ridden.end()) {
                View view;
                view.species = entry.species;
                view.coat = entry.coat;
                view.head = entry.head;
                view.tail = entry.tail;
                view.wings = entry.wings;
                view.shiny = entry.shiny;
                view.saddled = entry.saddled;
                view.position = view.target = entry.position;
                view.yaw = view.targetYaw = entry.yaw;
                view.time = static_cast<float>(entry.rider % 97);
                createParts(view);
                found = ridden.emplace(entry.rider, view).first;
            }
            // Right under its rider, where the rider is drawn (no easing: the two must not drift apart).
            View& view = found->second;
            const glm::dvec3 before = view.position;
            view.position = view.target = entry.position;
            view.yaw = view.targetYaw = entry.yaw;
            const float travelled = static_cast<float>(glm::length(glm::dvec2(view.position.x - before.x, view.position.z - before.z))) / dt;
            view.speed += (std::min(travelled, 20.0f) - view.speed) * std::min(1.0f, dt * 8.0f);
            view.time += dt;
            // On the wing the wings open and beat (about 2.5 times a second); landed, they fold.
            view.open += ((entry.flying ? 1.0f : 0.0f) - view.open) * std::min(1.0f, dt * 6.0f);
            if (view.open > 0.01f) {
                view.flapClock = std::fmod(view.flapClock + dt * 2.5f * 2.0f * Pi, 2.0f * Pi);
            }
            advance(view, dt, false);
            if (view.phase > 2000.0f * Pi) {
                view.phase = std::fmod(view.phase, 2.0f * Pi);
            }
            place(view);
        }
    }

    std::vector<Tomulo::World::Body> ChickenView::solidBodies() const {
        std::vector<Tomulo::World::Body> bodies;
        for (const auto& entry : chickens) {
            if (entry.second.state != Net::ChickenState::Dead && entry.second.state != Net::ChickenState::Flying) {
                bodies.push_back({entry.second.target, Tomulo::Chickens::bodyRadius(entry.second.species) * entry.second.size,
                                  Tomulo::Chickens::bodyHeight(entry.second.species) * entry.second.size});
            }
        }
        return bodies;
    }

    std::vector<ChickenView::Call> ChickenView::takeCalls() {
        std::vector<Call> taken;
        taken.swap(calls);
        return taken;
    }

    std::vector<ChickenView::Quake> ChickenView::takeQuakes() {
        std::vector<Quake> taken;
        taken.swap(quakes);
        return taken;
    }

    bool ChickenView::nearestBoss(const glm::dvec3& from, float range, float& health, uint8_t& state, uint8_t& species) const {
        float best = range;
        bool found = false;
        for (const auto& entry : chickens) {
            const View& view = entry.second;
            const float distance = glm::distance(view.position, from);
            if (!Net::isBoss(view.species) || view.state == Net::BossState::Dead || view.state == Net::BossState::Asleep || distance > best) {
                continue;
            }
            best = distance;
            health = static_cast<float>(view.health) / 255.0f;
            state = view.state;
            species = view.species;
            found = true;
        }
        return found;
    }

    std::vector<glm::dvec3> ChickenView::takeDeaths() {
        std::vector<glm::dvec3> taken;
        taken.swap(deaths);
        return taken;
    }
}
