#pragma once
#include <memory>

#include <cstdint>
#include <deque>
#include <map>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#include "faredits.hpp"
#include "protocol.hpp"
#include "sealed.hpp"
#include "parcelprotocol.hpp"
#include "mapprotocol.hpp"

struct _ENetHost;
struct _ENetPeer;

namespace Tomulo {
    // Client side of the network protocol. No rendering code: it keeps the entities the server
    // told about and a short history of their snapshots, and gives back their transforms
    // interpolated a little behind the server (getInterpolationDelay) so motion stays smooth even
    // though snapshots arrive only every few ticks.
    class NetClient {
        public:
            // Others are drawn this far in the past, or two snapshot intervals if that is longer
            // (e.g. 0.2 s for a 20 Hz server sending every second tick).
            static constexpr double MinInterpolationDelay = 0.1;

            struct RemoteEntity {
                uint32_t id = 0;
                std::string name;
                Tomulo::Appearance::Look look;
                Tomulo::Transform spawnTransform;
                // (server time in seconds, transform), oldest first.
                std::deque<std::pair<double, Tomulo::Transform>> history;
                // Near enough to our player (Net::SnapshotRange) for the server to say where it is: in a snapshot within the
                // last Net::SnapshotForgetSeconds. Out of range it is still on the server, but nowhere to draw (sample() is false).
                bool inRange = false;
                // Server time of the newest snapshot it was in.
                double lastSeen = 0.0;
                // How far behind it is drawn (sample): the far ones are in every second or fourth snapshot only, so they are
                // drawn further back, to always have a newer state to move towards.
                double delay = MinInterpolationDelay;
                // Latest snapshot: crouched (for drawing others lower), and sitting (1) or lying (2) on a seat
                // (Building::SeatPose).
                bool crouched = false;
                uint8_t pose = 0;
                // In a roll, a leap or a slide (PlayerInput::moves), 0 for none.
                uint8_t quickMove = 0;
                // The wood of the boat it rows (Net::EntityState::Boat), -1 for none, and whether it sits in someone's boat.
                int boat = -1;
                // And the kind of that boat (World::BoatKind) and, a longship, how many of its crew pull an oar (World::packBoat).
                uint8_t boatKind = 0;
                int boatCrew = 0;
                // A ship's helmsman: at the wheel or at a cannon (World::packHelm); and how much of the ship's hull is left (255 whole).
                uint8_t helm = 0;
                uint8_t hull = 255;
                bool passenger = false;
                // The animal it rides and its coat (World::packMount), 0 on foot.
                uint8_t mount = 0;
                // A hybrid mount's head, tail and wings kinds (Breeding::NoHead: its own, the head's, its own) and its shine.
                uint8_t mountHead = 255;
                uint8_t mountTail = 255;
                uint8_t mountWings = 255;
                bool mountShiny = false;
                // The armour it wears (Combat::packWorn).
                uint32_t armour = 0;
                // The shield it wears and whether it is up (Combat::packShield).
                uint8_t shield = 0;
                // The ring and the necklace it wears (Jewellery::pack).
                uint16_t jewellery = 0;
                // What its hand shows (Net::HeldMessage's kind); a change comes as a Held event too.
                uint16_t held = 0;
            };

            // World edits from the server, in the order they happened.
            struct WorldEvent {
                enum class Type { ObjectAdded, ObjectRemoved, Rejected, TerrainEdit, Inventory, TreeFelled, Vitals, Weather, Trade, Kills, Held, Swing, Chat, Storage, Door,
                                  ParcelOffer, ParcelInvoice, ParcelStatus, ParcelOwned, Parcels, Sculpt, SculptState, Statues, StatueInfo, Fish, Notices, Skill, Arrow,
                                  Cook, Experience, Potion, HerbPlants, Farm, Npc, AreaSync, HitSplat, SpellEffect, Quests, QuestOffer, Sign, Fire, Storm, Lightning, Market, MarketSold,
                                  Whisper, Friends, CombatLevel, Hull, ShipPieces, Season };
                Type type = Type::ObjectAdded;
                Net::ObjectAddMessage object;
                Net::TerrainEditMessage terrain;
                // An area of the world, whole (its ground, water and objects as the server has them).
                Net::AreaSyncMessage area;
                Net::TreeFelledMessage trees;
                Net::VitalsMessage vitals;
                Net::WeatherMessage weather;
                Net::StormMessage storm;
                // The world's event (Game/christmas.hpp).
                Net::SeasonMessage season;
                Net::LightningMessage lightning;
                Net::TradeStateMessage trade;
                Net::KillsMessage kills;
                // Another player's combat level, for its name.
                Net::CombatLevelMessage combatLevel;
                Net::HeldMessage held;
                Net::SwingMessage swing;
                Net::ChatMessage chat;
                // A private message to us or from us (/msg, /r), and our friends and the players we blocked.
                Net::WhisperMessage whisper;
                Net::FriendsMessage friends;
                // What the chest we have open holds (chest 0: it closed).
                Net::StorageMessage storage;
                Net::DoorMessage door;
                // A sign's text (sign 0: none, should not happen - see Net::SignMessage).
                Net::SignMessage sign;
                // How our fishing goes (a bite coming, a catch, an empty hook).
                Net::FishMessage fish;
                // The notices on the board we have open (board 0: it closed).
                Net::NoticesMessage notices;
                // The market stall we have open (stall 0: it closed).
                Net::MarketMessage market;
                // One of our lots was paid for (Net::MarketSoldMessage).
                Net::MarketSoldMessage marketSold;
                // A trader or a villager (Game/npc.hpp): its trades opened, a trade made, or why it was refused.
                Net::NpcMessage npc;
                // Our quests (Game/quests.hpp), and the quest a trader offers us.
                Net::QuestsMessage quests;
                Net::QuestOfferMessage questOffer;
                // Someone used a sword skill.
                Net::SkillMessage skill;
                // An arrow shot, stuck, striking or gone (or a cannon's shot: ArrowMessage::CannonBall).
                Net::ArrowMessage arrow;
                // The hull of a boat we are aboard, or of one our shot struck.
                Net::HullMessage hull;
                // The pieces built on a ship someone sails (Net::ShipPiecesMessage).
                Net::ShipPiecesMessage shipPieces;
                // A hit landed on someone near (Net::HitSplatMessage).
                Net::HitSplatMessage splat;
                // A spell cast, bursting or arriving near (Net::SpellEffectMessage).
                Net::SpellEffectMessage spellEffect;
                // Someone's piece of meat on a campfire: cooking, done or taken off.
                Net::CookMessage cook;
                // Flames that caught and went out, and grass that burnt (Game/fire.hpp).
                Net::FireMessage fire;
                // One of our skills' total xp (Game/skills.hpp), sent for every skill after Welcome and again
                // whenever one changes.
                Net::ExperienceMessage experience;
                Net::PotionMessage potion;
                Net::HerbPlantsMessage herbPlants;
                // Seeds planted, grown or gone (Game/farming.hpp).
                Net::FarmMessage farm;
                // Cells of a sculpting table's block (whole, or what changed).
                Net::SculptMessage sculpt;
                // A sculpture's behaviours, and whether it is lit or spinning.
                Net::SculptStateMessage sculptState;
                // How many sculptures we carry.
                Net::StatuesMessage statues;
                // One of the sculptures we carry as items.
                Net::StatueInfoMessage statueInfo;
                // Land parcels (Net/parcelprotocol.hpp).
                Net::ParcelOfferMessage parcelOffer;
                Net::ParcelInvoiceMessage parcelInvoice;
                Net::ParcelStatusMessage parcelStatus;
                Net::ParcelOwnedMessage parcelOwned;
                Net::ParcelsMessage parcels;
                Tomulo::Terrain::Inventory inventory;
                // Size of the TerrainEdit or AreaSync packet.
                size_t bytes = 0;
                uint32_t objectId = 0;
                uint32_t requestId = 0;
                uint8_t result = 0;
            };

            NetClient();
            ~NetClient();
            // Connects and waits for the server's Welcome. Throws std::runtime_error on failure.
            // password: the account's; registerAccount creates the account if the name has none yet.
            // birth: the date of birth (YYYYMMDD) a new account is registered with.
            void connect(const std::string& host, uint16_t port, const std::string& name, const std::string& password, bool registerAccount, uint32_t birth = 0,
                         double timeoutSeconds = 5.0);
            // A lost password, without logging in. With no code (0) the server is asked to e-mail one to the address the account
            // keeps; with the code from the mail (8 digits) and a new password, the password is changed. Waits for the answer
            // (up to 10 seconds). True: the step worked (message says what happens next); false: it did not (message says why).
            // Does not leave a connection behind: call it on a NetClient that has not connected.
            bool resetPassword(const std::string& host, uint16_t port, const std::string& name, uint32_t code, const std::string& newPassword, std::string& message);
            // The file that remembers each server's key (host:port and the key, a line each). A server whose key is not the one
            // remembered gets no password. Empty (the tools): nothing is remembered.
            void setKnownServers(const std::string& path) { knownServers = path; }
            // Handles everything received since the last call. Call once per frame.
            void service();
            // Advances the estimated server clock by real elapsed time. Call once per frame.
            void advanceClock(double seconds);
            // Sends the input for one tick and returns its sequence number. Each packet repeats the
            // last Net::MaxInputsPerMessage inputs, so single lost packets don't matter.
            // claim: where the prediction had us after this input, on foot (Net::MoveClaim); null: the server steps it.
            uint32_t sendInput(const Tomulo::PlayerInput& input, const Net::MoveClaim* claim = nullptr);
            // Build requests, answered with an ObjectAdded/ObjectRemoved event for everyone, or a
            // Rejected event for us. Return the request id.
            uint32_t sendPlace(const std::string& asset, const glm::dvec3& position, const glm::vec3& rotation);
            uint32_t sendRemove(uint32_t objectId);
            // Dig or place terrain (see Net::TerrainRequestMessage), answered with a TerrainEdit event
            // for everyone (carrying our request id) and an Inventory event for us, or a Rejected
            // event. Returns the request id (the same sequence as build requests).
            // Chop at the tree standing at this position (Terrain::Trees::Tree xMm, zMm).
            uint32_t sendChop(int32_t xMm, int32_t zMm);
            // Tells the server (and so everyone) how our player looks (the character the player made).
            // Trading with another player (see Net::TradeRequestMessage); answered with Trade events.
            void sendTrade(uint8_t action, uint32_t partner, const std::vector<Net::TradeOffer>& offer = {});
            // Strikes a player with a weapon (Net::Weapon); the server decides whether it lands.
            void sendAttack(uint32_t target, uint8_t weapon, uint8_t style);
            // Takes what a dead chicken dropped (it must be within Net::LootReach).
            void sendLoot(uint32_t chicken);
            // Crafts what the items in the cells of the crafting grid make (see Crafting::Grid) from our bag; the server wants a
            // crafting table within reach. Answered with an Inventory event, or a Rejected one.
            void sendCraft(const Tomulo::Crafting::Grid& cells);
            // Storage chests (see Net::StorageRequestMessage): open or close one, or move items between our bag and the open chest.
            // Answered with Storage (and Inventory) events, or a Rejected one.
            void sendStorage(uint8_t action, uint32_t chest, bool toChest = false, Tomulo::Terrain::ItemKind kind = 0, uint32_t items = 0);
            // Asks the server to open or close a door (Net::DoorMessage); answered with a Door event to everyone, or Rejected.
            void sendDoor(uint32_t door, bool open);
            // Asks to write text on a sign (Net::SignMessage); answered with a Sign event to everyone, or Rejected.
            void sendSign(uint32_t sign, const std::string& text);
            // Asks to sit on (or lie in) a bench, stool or bed (Net::SeatMessage), or to get up (object 0). The snapshots tell
            // how it went (ownPose), or a Rejected event.
            void sendSeat(uint32_t object);
            // Destroys items we carry, for good (Net::DestroyMessage); the Inventory event shows what is left.
            void sendDestroy(Tomulo::Terrain::ItemKind kind, uint32_t items);
            // Puts items we carry down on the ground (Net::DropMessage), and picks up a drop (Net::PickUpMessage, its object id).
            void sendDrop(Tomulo::Terrain::ItemKind kind, uint32_t items);
            void sendPickUp(uint32_t object);
            // Puts one raw piece of that kind from our bag on a campfire within reach (Net::CookMessage); answered with Cook events
            // (to everyone: on the fire, done, or taken off), or a Rejected one.
            void sendCook(uint32_t fire, Tomulo::Terrain::ItemKind kind);
            // Takes our own piece off a campfire on purpose, before it is done (E at it while it cooks for us). A Cook event
            // (Cancelled) says it came off; the raw piece was never out of our bag, so nothing else changes.
            void sendCookCancel();
            // Sets alight what is at the point, with a torch from the bag (Game/fire.hpp); throws a bucket of water on the fire there.
            void sendIgnite(const glm::dvec3& point);
            void sendDouse(const glm::dvec3& point);
            // Eats one of a cooked food we carry (Net::EatMessage); answered with Inventory and Vitals events, or Rejected.
            void sendEat(Tomulo::Terrain::ItemKind kind);
            // Picks the wild herb plant of a cell (Net::HerbPickMessage).
            void sendHerbPick(int32_t cellX, int32_t cellZ);
            // Plants a seed from the bag on the soil at a spot (Net::FarmPlantMessage).
            void sendFarmPlant(uint16_t kind, int32_t xMm, int32_t zMm);
            // Cuts one uncut gem we carry with the chisel (Net::CutGemMessage); answered with Inventory and Experience, or Rejected.
            void sendCutGem(Tomulo::Terrain::ItemKind kind);
            // Casts the fishing rod's float to a point on the water (kind: the rod's tier, Fishing::rodTier), or reels in
            // (Net::FishMessage); answered with Fish events.
            void sendFish(uint8_t action, const glm::dvec3& point, uint8_t kind = 0);
            // Opens, closes or uses a notice board (Net::NoticeRequestMessage); answered with Notices events, or Rejected.
            void sendNotice(const Net::NoticeRequestMessage& message);
            // Opens, closes or uses a market stall (Net::MarketRequestMessage); answered with Market events, and a purchase as
            // for a parcel (ParcelInvoice, ParcelStatus).
            void sendMarket(const Net::MarketRequestMessage& message);
            // Talks to a trader or a villager (Net::NpcRequestMessage); answered with an Npc event, and an Inventory event when goods move.
            void sendNpc(const Net::NpcRequestMessage& message);
            // Asks a trader for its quest, takes or skips it, lets a quest go or tracks one (Net::QuestRequestMessage);
            // answered with a QuestOffer or a Quests event.
            void sendQuest(const Net::QuestRequestMessage& message);
            // Uses a sword skill (Net::SkillRequestMessage); answered with a Skill event when it was used.
            void sendSkill(const Net::SkillRequestMessage& message);
            // Looses an arrow (Net::ShootRequestMessage); every client near gets an Arrow event when it flies.
            void sendShoot(float draw, const glm::vec3& direction, Tomulo::Terrain::ItemKind bow);
            // Fires the cannon of the ship's seat we sit at, toward direction (World's cannons).
            void sendCannon(const glm::vec3& direction);
            // Goes to a place of a ship (Net::ShipPlaceMessage): boat a player sailing it, or a moored one's placed object.
            void sendShipPlace(uint32_t boat, bool moored, int place);
            // Casts a spell with a cut gem (its own bolt; used up) or a staff (spell: the one chosen in the spell book, -1 for
            // the staff's own bolt; kept) we carry (Net::CastRequestMessage, Game/sorcery.hpp); a bolt comes as an Arrow event,
            // and every cast as a SpellEffect.
            void sendCast(Tomulo::Terrain::ItemKind gem, const glm::vec3& direction, int spell);
            // Casts Map teleport (Sorcery::MapTeleport) with a staff we carry to the point (x, z) picked on the world map.
            void sendMapTeleport(Tomulo::Terrain::ItemKind staff, double x, double z);
            // Puts armour on or takes it off (Net::EquipMessage); the Inventory event shows what is worn.
            void sendEquip(const Net::EquipMessage& message);
            // The chisel on a sculpting table's block (Net::SculptRequestMessage); answered with a Sculpt event to everyone.
            void sendSculpt(uint32_t table, uint8_t action, int filled, int empty, uint8_t radius, uint8_t material, uint8_t shape = 0, uint8_t mirror = 0);
            // A new statue put down on the ground at position (turned yaw degrees) with the first stroke on it (Add or Fill).
            void sendSculptGround(const glm::dvec3& position, float yaw, uint8_t action, int empty, uint8_t radius, uint8_t material, uint8_t shape, uint8_t mirror);
            // Sets a behaviour slot (0 or 1) of a sculpture, and E at one (Net::SculptConfigMessage, SculptUseMessage).
            void sendSculptConfig(uint32_t table, uint8_t slot, uint8_t behavior);
            void sendSculptUse(uint32_t table);
            // Lifts the sculpture off a sculpting table, to carry it (answered with a Statues event, and Sculpt to everyone).
            void sendStatuePack(uint32_t table);
            // E at a cloning machine with the sculpture or blueprint in that place (Net::CloneMessage).
            void sendClone(uint32_t machine, uint8_t place);
            // E at a dismantler with that item kind on the hotbar (Net::DismantleMessage).
            void sendDismantle(uint32_t machine, uint16_t kind);
            // Names the sculpture we carry in that place (Terrain::StatueItemBase + place).
            void sendStatueName(uint8_t place, const std::string& name);
            // An admin's /continuum publish with the beasts we made (Client/continuummobs.hpp); answered in chat.
            void sendContinuumBeasts(const Net::ContinuumBeastsMessage& message);
            // Puts a wooden tag from the bag on an animal and names it, or renames our own tagged one (Game/breeding.hpp).
            void sendPetTag(uint32_t animal, const std::string& name);
            // What a tagged animal we have seen is called and whose it is (PetName), null if we were not told.
            const Net::PetTagMessage* petName(uint32_t animal) const;
            // The /continuum run's foes drawn as their own pictures (ContinuumLooks; null: none), and a number that changes
            // with each message.
            std::shared_ptr<const Net::ContinuumLooksMessage> continuumLooks() const { return looks; }
            uint32_t continuumLooksVersion() const { return looksVersion; }
            // Our own pose in the newest snapshot: 0 standing, 1 sitting, 2 lying (Building::SeatPose), and where the server
            // holds the body then.
            uint8_t ownPose() const;
            // The wood of the boat we row in the newest snapshot, -1 when we are in none.
            int ownBoat() const;
            // Its kind (World::BoatKind), and of a longship how many of the crew pull an oar.
            Tomulo::World::BoatKind ownBoatKind() const;
            int ownBoatCrew() const;
            // At our ship's wheel or at one of its cannons (World::packHelm), steering it.
            uint8_t ownHelm() const;
            // Whether we sit in someone else's boat as its passenger.
            bool ownPassenger() const;
            // What we ride in the newest snapshot (World::packMount), 0 on foot.
            uint8_t ownMount() const;
            // The head, tail and wings kinds of the hybrid we ride (Breeding::NoHead: none, or on foot), and its shine.
            uint8_t ownMountHead() const { return ownMountHeadState; }
            uint8_t ownMountTail() const { return ownMountTailState; }
            uint8_t ownMountWings() const { return ownMountWingsState; }
            bool ownMountShiny() const { return ownMountShinyState; }
            // Gets on a living horse or unicorn (Net::SeatMessage::MountBit); sendSeat(0) gets off again.
            void sendMount(uint32_t animal);
            const Tomulo::Transform& ownServerTransform() const;
            // Land parcels and stall payments (see Net/parcelprotocol.hpp): link our wallet, claim a signed (not yet sent) payment,
            // activate an owned parcel where we stand. Answered with ParcelStatus / ParcelInvoice / ParcelOwned events.
            void sendWalletLink(const Net::WalletLinkMessage& message);
            // The world map: ask the server for a tile; the tiles that came since the last call.
            void sendMapRequest(int level, int tx, int tz);
            std::vector<Net::MapTileMessage> takeMapTiles();
            // Our tagged animals for the world map: asks where they are; the answer once it came (true, into pets).
            // The far view's ask for what players changed in a 512 m tile (Net/faredits.hpp), and the answers that came.
            void sendFarEditsRequest(int32_t tx, int32_t tz, uint64_t stamp);
            std::vector<Net::FarEditsMessage> takeFarEdits();
            void sendMapPetsRequest();
            bool takeMapPets(std::vector<Net::MapPet>& pets);
            // An older account's date of birth (YYYYMMDD), asked once for the wallet.
            void sendBirthDate(uint32_t birth);
            void sendParcelClaim(const Net::ParcelClaimMessage& message);
            void sendParcelActivate(uint32_t parcel, uint32_t into = 0);
            // The chickens near us, as of the newest snapshot (the far ones as the last one that told of them).
            const std::vector<Net::ChickenEntry>& getChickens() const;
            // Tells the server what our hand holds (Items::Kind), which goes in the snapshots of the players near.
            void sendHeld(uint16_t kind);
            // Tells the server (and so everyone) that we swing our tool.
            void sendSwing();
            // Says something; only the players close to ours hear it (a Chat event, ours too).
            void sendChat(const std::string& text);
            void sendLook(const Tomulo::Appearance::Look& look);
            // Did the server say we have no character yet (from Welcome)?
            bool needsLook() const;
            uint32_t sendTerrain(uint8_t action, Tomulo::Terrain::Tool tool, uint8_t material, const glm::dvec3& point, const glm::vec3& normal, uint8_t dumpTenths, float level = 0.0f);
            std::vector<WorldEvent> takeWorldEvents();
            // Our player's state in the newest snapshot, once per snapshot: the sequence of the last
            // input the server applied and the resulting transform. False if nothing new arrived.
            bool takeOwnState(uint32_t& inputAck, Tomulo::Transform& transform, float& verticalSpeed, glm::vec3& push);
            // Testing aid: delays every packet (both ways, half each) by roundTripMs plus up to
            // jitterMs, and drops lossPercent of the unreliable ones (inputs and snapshots).
            void simulateNetwork(double roundTripMs, double jitterMs, double lossPercent);
            double getSimulatedLatencyMs() const;
            // False: nothing is printed (connecting, players joining and leaving), e.g. for the load test's many clients.
            void setVerbose(bool on);
            // Tells the server we leave and waits briefly for it to acknowledge.
            void disconnect();
            bool isConnected() const;
            // Why the connection ended, empty while connected.
            const std::string& getDisconnectReason() const;
            // What the last server we reached said it runs (ServerVersion): its build ("0.45.0", empty if it did not say: an older
            // server) and its protocol (0 then).
            const std::string& getServerVersion() const;
            uint16_t getServerProtocol() const;
            // Is the last server we reached newer than this client, so it can't be played on without a new Hiili (Net::DownloadUrl)?
            bool needsUpdate() const;
            // Entity id of our own player.
            uint32_t getPlayerId() const;
            double getTickRate() const;
            // Seed of the server's terrain (from Welcome).
            uint32_t getTerrainSeed() const;
            double getInterpolationDelay() const;
            const std::map<uint32_t, RemoteEntity>& getEntities() const;
            // Interpolated transform of an entity at the current render time; false if it is unknown or out of range.
            bool sample(uint32_t id, Tomulo::Transform& out) const;
            uint32_t getRoundTripMs() const;
            // Seconds since the last packet from the server (also after the connection ended).
            double secondsSinceHeard() const;
            // Snapshots received since the last call.
            uint32_t takeSnapshotCount();
            // Smoothness check: sample() calls for other entities since the last call, and how many of
            // them found no snapshot newer than the render time and had to hold the last state.
            void takeInterpolationStats(uint32_t& samples, uint32_t& holds);
        private:
            _ENetHost* host = nullptr;
            bool verbose = true;
            std::string knownServers;
            // What the server gave on connecting, for sealing (Net/sealed.hpp).
            Net::PublicKey serverKey{};
            Net::Challenge serverChallenge{};
            Net::PublicKey serverEphemeral{};
            // Everything after the Hello, both ways (Net::Session); started once the Hello is out.
            Net::Session session;
            // A reliable packet from the server did not open: nothing after it can be read, the connection is let go.
            bool sessionBroken = false;
            std::vector<uint8_t> opened;
            // Sends at once, sealed once the session has started.
            void sendNow(const uint8_t* data, size_t size, uint8_t channel, bool reliable);
            // A packet as it came, opened into out: false if it is not to be read (sessionBroken if it was a reliable one).
            bool openPacket(const uint8_t* data, size_t size, uint8_t channel, bool reliable, std::vector<uint8_t>& out);
            // After sessionBroken: the connection ends as a disconnect would.
            void breakOff();
            // False: the key is not the one remembered for this server.
            bool checkServerKey(const std::string& server) const;
            std::string serverVersion;
            uint16_t serverProtocol = 0;
            // A ServerVersion message: kept. Empty if the server speaks our protocol, else why we can't play on it.
            std::string takeServerVersion(const Net::ServerVersionMessage& message);
            // Leaves at once, before anything else is sent.
            void leaveNow();
            _ENetPeer* peer = nullptr;
            bool connected = false;
            bool welcomed = false;
            bool hasLook = true;
            std::string disconnectReason;
            double lastHeard = 0.0;
            uint32_t playerId = 0;
            double tickRate = 20.0;
            double interpolationDelay = MinInterpolationDelay;
            uint32_t inputSequence = 0;
            std::deque<Tomulo::PlayerInput> recentInputs;
            uint32_t requestSequence = 0;
            std::vector<WorldEvent> worldEvents;
            std::vector<Net::MapTileMessage> mapTiles;
            std::vector<Net::FarEditsMessage> farEdits;
            std::vector<Net::MapPet> mapPets;
            bool mapPetsFresh = false;
            uint32_t terrainSeed = Tomulo::Terrain::DefaultSeed;
            bool ownStateFresh = false;
            uint32_t ownInputAck = 0;
            float ownVerticalSpeed = 0.0f;
            glm::vec3 ownPush = glm::vec3(0.0f);
            uint8_t ownPoseState = 0;
            int ownBoatState = -1;
            uint8_t ownBoatKindState = 0;
            int ownBoatCrewState = 0;
            uint8_t ownHelmState = 0;
            bool ownPassengerState = false;
            uint8_t ownMountState = 0;
            uint8_t ownMountHeadState = 255;
            uint8_t ownMountTailState = 255;
            uint8_t ownMountWingsState = 255;
            bool ownMountShinyState = false;
            Tomulo::Transform ownTransform;
            struct DelayedPacket {
                double due = 0.0;
                std::vector<uint8_t> data;
                uint8_t channel = 0;
                bool reliable = false;
            };
            double simulatedOneWay = 0.0;
            double simulatedJitter = 0.0;
            double simulatedLoss = 0.0;
            double lastOutgoingDue = 0.0;
            double lastIncomingDue = 0.0;
            std::deque<DelayedPacket> outgoing;
            std::deque<DelayedPacket> incoming;
            std::mt19937 random{12345};
            bool simulating() const;
            double now() const;
            double delay(double& lastDue);
            void flushDelayed();
            uint32_t lastSnapshotTick = 0;
            // What the last snapshots told of the others (the next ones tell their changes from it), and the newest one
            // read whole, told to the server with the inputs.
            Net::SnapshotHistory snapshotHistory;
            uint32_t snapshotAck = 0;
            uint32_t snapshotCount = 0;
            mutable uint32_t interpolationSamples = 0;
            mutable uint32_t interpolationHolds = 0;
            double serverTime = 0.0;
            bool clockValid = false;
            std::map<uint32_t, RemoteEntity> entities;
            std::vector<Net::ChickenEntry> chickens;
            // The animals told of, by id, as last told (ChickenEntry::toldAt).
            std::unordered_map<uint32_t, Net::ChickenEntry> animals;
            std::unordered_map<uint32_t, Net::PetTagMessage> petNames;
            std::shared_ptr<const Net::ContinuumLooksMessage> looks;
            uint32_t looksVersion = 0;
            void handlePacket(const uint8_t* data, size_t size);
            void send(const std::vector<uint8_t>& bytes, uint8_t channel, bool reliable);
            void destroyHost();
    };
}
