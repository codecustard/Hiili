#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "Scene/transform.hpp"
#include "Game/appearance.hpp"
#include "Game/beasts.hpp"
#include "Game/crafting.hpp"
#include "Game/fire.hpp"
#include "Game/combat.hpp"
#include "Game/market.hpp"
#include "Game/notices.hpp"
#include "Game/npc.hpp"
#include "Game/quests.hpp"
#include "Game/world.hpp"
#include "Terrain/terrain.hpp"
#include "Game/sculpt.hpp"
#include "Game/skills.hpp"

namespace Tomulo {
    // Messages between TomuloServer and the Tomulo client, sent over ENet.
    //
    // Every packet starts with a one-byte MessageType. Integers and floats (IEEE 754) are little
    // endian, strings are a one-byte length followed by the bytes. Bump ProtocolVersion on any
    // change; the server disconnects clients with another version.
    //
    //   KeyRequest     client -> server  reliable    (empty) a client's first word: what to seal a Hello to?
    //   ServerVersion  server -> client  reliable    protocol u16, version str (the server's build, "0.45.0"): sent just before ServerKey,
    //                                                so a client of another protocol can say who has to update before it sends a password.
    //                                                It reads the same in every version: new fields only ever go at the end.
    //   ServerKey      server -> client  reliable    publicKey str, challenge str, ephemeral str (this connection's own key: Net::Session): the answer, and what a Hello waits for
    //                                                Everything after the Hello, both ways, is sealed with the connection's keys (Net/sealed.hpp).
    //   ResetPassword  client -> server  reliable    name str, sealed str (empty: e-mail me a code; else the new password and the code)
    //   ResetResult    server -> client  reliable    status u8 (Net::ResetStatus)
    //   Whisper        server -> client  reliable    name str, outgoing u8, text str: a private message (/msg, /r) from that player to
    //                                                us (outgoing 0), or ours to them (1), from anywhere in the world
    //   Friends        server -> client  reliable    count u8, count x (name str, online u8); blocked count u8, count x name str: our
    //                                                friends and the players we blocked, after Welcome and whenever it changes (sent
    //                                                to us; /friend, /block and the FRIENDS menu change them with chat commands)
    //   Hello          client -> server  reliable    version u16, name str, sealed str (password and date of birth, Net/sealed.hpp),
    //                                                register u8, terms u16
    //   Welcome        server -> client  reliable    playerId u32, tickRate f32, snapshotInterval u8, terrainSeed u32,
    //                                                hasLook u8 (0: the player has not made a character yet)
    //   Spawn          server -> client  reliable    id var, look (6 x u8: skin, hair style, hair, shirt, trousers, body), name str, flags u8 (1: pitch f32 and roll f32
    //                                                follow, 2: scale vec3 follows), position 3 x i32 (millimeters), yaw f32, [pitch, roll], [scale]
    //   LookRequest    client -> server  reliable    look (the character the player made)
    //   Appearance     server -> client  reliable    id u32, look (a player's look changed)
    //   Despawn        server -> client  reliable    id u32
    //   Input          client -> server  unreliable  firstSequence u16 (its low bits: Net::nearestTo), count u8, count x (buttons u8,
    //                                                yaw u16, 65536 to the turn: Net::quantizedYaw), claim u8 (bit 0: the client's state
    //                                                after the newest input follows, bit 1: crouched in it, bits 2 to 5: the newest
    //                                                input and the three before it are a roll, a leap or a slide, PlayerInput::moves, bit 6:
    //                                                a leap, bit 7: a slide, neither: a roll), [position vec3,
    //                                                verticalSpeed f32] (Server: claims), snapshotAck u16 (the low bits of the newest
    //                                                snapshot read whole, 0: none)
    //   Snapshot       server -> client  unreliable  base u8 (ticks back to the snapshot the entries mostly are told from, 0: none),
    //                                                tick (u32 without a base, else its low 16 bits), then the receiver's own player,
    //                                                exact: id var, moving u8 (1: verticalSpeed f32 follows, 2: push x f32 and push z
    //                                                f32 follow, 4: it stands where the client claimed for inputAck, 8: where the base
    //                                                had it; both without the position), inputAck u16 (low bits), [position vec3],
    //                                                [verticalSpeed], [push], body;
    //                                                then the players near it (Net::SnapshotRange; the far ones not every time), by id: count var, count x
    //                                                (id var (the step up from the one before; the first in full), head u8, [back u8], [position], [yaw angle],
    //                                                [flags u8 (EntityState::Crouched ...)], [rest]); then the players that just went out of view: count var,
    //                                                count x id var (the same way, by id); then the animals near it (Net::ChickenRange; the far ones not
    //                                                every time), by id: count u8, count x (id - ChickenIdBase var (the same way), head u8, [back u8],
    //                                                [species u8 (Species::Chicken ...): whole only], [position], [yaw angle], [state u8 (ChickenState::Walking
    //                                                ..., BossState for the boss; ChickenState::Tagged added for a tagged animal, ChickenState::Shaped for one
    //                                                young or a hybrid, tagged or let go, ChickenState::Shiny for a shiny hybrid)], [health u8 (0 to 255 of its
    //                                                full health)], whole only: if Shaped growth u8 (0 newborn to 255 grown, Breeding::growth), head u8, tail
    //                                                u8 and wings u8 (a hybrid's head's, tail's and wings' species, Breeding::Tag: NoHead for its own, the
    //                                                head's, its own), and for one of the people (Species::Trader, Villager) cellX i16, cellZ i16 and who u8
    //                                                (Npc::Person)); then the animals that just went out of view: count u8, count x id - ChickenIdBase var
    //                                                (the same way, by id).
    //                                                head = bits 0-1: what the entry is told from (0: nothing, it is whole and has every part; 1:
    //                                                the snapshot base names; 2: the one back names, ticks back: Net::PlayerWire, SnapshotHistory), then which
    //                                                parts follow (bit 2 position, 3 yaw, 4 flags or state, 5 rest or health: the others are as in what it is
    //                                                told from), bits 6-7 how the position is given: the change in SnapshotUnit steps in an i8 each for x and z
    //                                                (y the same), in an i8 each for x, y and z, the offset from the own position (5 bytes: x and z 13 bits
    //                                                each, y 14 bits, in steps of SnapshotUnit), or whole (3 x i32 steps).
    //                                                rest = extras u8 (EntityState::HasArmour ...: which of these follow), [armour u32 (Combat::packWorn)],
    //                                                [shield u8 (Combat::packShield)], [mount u8 (World::packMount: the animal ridden and its coat)], [held var
    //                                                (as in Held)], [jewellery u16], [mount head u8, mount tail u8, mount wings u8 and mount shiny u8 (a hybrid
    //                                                mount's, Breeding::Tag)], boatWood u8, [pitch angle, roll angle], [scale vec3].
    //                                                body (the own player's) = flags u8 (EntityState::Crouched ..., EntityState::WireExtras: the extras byte
    //                                                follows), [extras u8], the extras' fields as in rest, boatWood u8 if flags has Boat, yaw f32, [pitch f32,
    //                                                roll f32], [scale vec3]. What is left out is 0 (scale 1).
    //                                                var = unsigned, 7 bits a byte, low bits first, the top bit set on all but the last;
    //                                                angle = u8, 256 to the full turn
    //   ObjectAdd      server -> client  reliable    id u32, asset str, position vec3, rotation vec3, owner str
    //   ObjectRemove   server -> client  reliable    id u32
    //   PlaceRequest   client -> server  reliable    requestId u32, asset str, position vec3, rotation vec3
    //   RemoveRequest  client -> server  reliable    requestId u32, objectId u32
    //   Rejected       server -> client  reliable    requestId u32, result u8 (Building::Result)
    //   TerrainRequest client -> server  reliable    requestId u32, action u8 (0 dig, 1 place), tool u8,
    //                                                material u8, point vec3, normal vec3, dumpTenths u8
    //   WaterFlow      server -> client  reliable    water (as in TerrainEdit): running water alone (a TerrainEdit of kind Flow)
    //   TerrainEdit    server -> client  reliable    requestId u32, playerId u32, kind u8 (Terrain::EditKind),
    //                                                material u8, center vec3, voxels, water (the voxels and the columns in order,
    //                                                each once):
    //                                                voxels = count var, count x (step var64, [fill u8, material u8]): step = the
    //                                                index's difference from the one before (the first: from 0) times 2, plus 1
    //                                                when fill and material are those of the one before (and left out);
    //                                                water = count var, count x (column step var, surface step zigzag var): the
    //                                                differences from the one before (the first: from 0)
    //   AreaSync       server -> client  reliable    area x u16, area z u16 (Terrain::AreaChunks), then all of it as it is now:
    //                                                assets count var, count x str; owners count var, count x str; objects count
    //                                                var, count x (id step var, asset var, owner var (indices into those lists),
    //                                                flags u8 (bit 0: an open door; bits 1-3: 0 = rotation vec3 follows, k = yaw
    //                                                (k - 4) x 90 degrees, no pitch or roll), position vec3, [rotation]); voxels
    //                                                as in TerrainEdit but counted in the area (x + 128 (z + 128 y), x and z from
    //                                                its corner); water as in TerrainEdit, columns x + 128 z in the area.
    //                                                The client puts the area's ground back to the generated one and takes these
    //                                                voxels, water and objects in place of what it had of the area.
    //   Weather        server -> client  reliable    rain u8, lake level f32 (meters), drained lakes: count u16, each id u32,
    //                                                drop mm u32, has region u8 [x u32, z u32, width u32, height u32,
    //                                                runs u32, run lengths u16 (bits off, on, off, ...)]
    //   Vitals         server -> client  reliable    breath u8, health u8, event u8 (1 = drowned, 2 = fell to death, 3 = hurt by a fall, 4 = hurt by ground put onto the player, 5 = crushed to death, 6 = hit by a player, 7 = killed by a player, 8 = rammed by an animal, 9 = ate, 10 = burned by lava, 11 = burned to death in lava, 12 = caught in a fire, 13 = burned to death in a fire, 14 = struck by lightning, 15 = killed by lightning)
    //   Inventory      server -> client  reliable    kinds u8, then per kind: material u8, units u32; per kind of wood (Terrain::WoodKinds) u32 (pieces);
    //                                                per loot kind u32; per tool u32; per pickaxe tier above wood u32; per axe tier above wood u32;
    //                                                per chisel tier u32; per bucket kind u32; crafting table u32; per crafted wood piece (Terrain::WoodPieceKinds) u32
    //   TradeRequest   client -> server  reliable    action u8 (TradeRequestMessage::Invite ...), partner u32, count u8, count x (kind u8, items u32)
    //   TradeState     server -> client  reliable    state u8 (0 none, 1 invited by partner, 2 invite sent, 3 open), event u8, partner u32, partner name str,
    //                                                you confirmed u8, partner confirmed u8, your offer and the partner's: count u8, count x (kind u8, items u32)
    //   AttackRequest  client -> server  reliable    target u32 (a player's id, or an animal's: ChickenIdBase and up), weapon u8 (Net::Weapon)
    //   Kills          server -> client  reliable    id u32, kills u16, victim u32 (the player just killed, 0 if none; players a player has killed since it last died; names turn red)
    //   CombatLevel    server -> client  reliable    id u32, level u8: a player's combat level (Skills::combatLevel), shown by its name; when it
    //                                                comes into view and whenever it changes (an older client skips it, and shows the name alone)
    //   Held           client -> server  reliable    id u32 (ignored), kind var (Items::Kind of the selected item in the low four bits, what
    //                                                it is in the bits above: what the hand shows to others, in their snapshots)
    //   Swing          both ways         reliable    id u32 (ignored from a client): the player swings its tool (shown by the players near it)
    //   ChopRequest    client -> server  reliable    requestId u32, tree x mm i32, tree z mm i32
    //   ChatRequest    client -> server  reliable    text str (what the player says)
    //   Chat           server -> client  reliable    id u32 (the speaker), name str, text str; sent only to the players within ChatRange of the speaker
    //   LootRequest    client -> server  reliable    target u32 (id of a dead chicken): take what it dropped
    //   CraftRequest   client -> server  reliable    9 x u8: the item kind in each cell of the 3 x 3 crafting grid (0 empty), row by row; the server makes what the
    //                                                arrangement is a recipe of from the bag (Crafting::craft), at a crafting table within reach
    //   StorageRequest client -> server  reliable    action u8 (1 open, 2 close, 3 move), chest u32 (object id), to chest u8 (1: bag to chest,
    //                                                0: chest to bag), kind u8 (item kind), items u32; see Storage::move
    //   Storage        server -> client  reliable    chest u32 (0: no chest is open for us any more), then what it holds as in Inventory
    //   Door           both ways         reliable    door u32 (object id), open u8 (1 open, 0 closed). From a client: please open or
    //                                                close it (aimed at, within reach). From the server: it is now so (to everyone,
    //                                                and to a newcomer for every open door)
    //   Sign           both ways         reliable    sign u32 (object id), text str (Building::SignTextLines lines of up to
    //                                                SignTextLineLength chars, '\n' separated). From a client: please write this
    //                                                on it (aimed at, within reach, and the parcel allows it). From the server:
    //                                                it is now so (to everyone, and to a newcomer for every sign with text)
    //   SculptRequest  client -> server  reliable    table u32 (object id), action u8 (0 carve, 1 add), filled u16, empty u16 (the aimed cell
    //                                                and the empty one before it, Sculpt::index, NoCell for none), radius u8, material u8
    //                                                (what to add). The chisel on the block over a sculpting table within reach (Sculpt::brushBox)
    //   Sculpt         server -> client  reliable    table u32, whole u8; whole 1: runs u16, runs x (count u16, material u8), the block's
    //                                                every cell (a newcomer gets every table's); whole 0: count u16, count x (cell u16, material u8)
    //   SculptConfig   client -> server  reliable    table u32, slot u8 (0 or 1), behaviour u8 (Sculpt::Behavior): set with the chisel, within reach
    //   SculptUse      client -> server  reliable    table u32: E at the sculpture (does its "on E" behaviours)
    //   SculptState    server -> client  reliable    table u32, behaviour u8 x 2, lit u8, spinning u8 (to everyone on a change, and a newcomer)
    //   StatuePack     client -> server  reliable    table u32: lift the sculpture off a sculpting table within reach, to carry it
    //   Statues        server -> client  reliable    count u16: how many sculptures we carry (put one down: PlaceRequest of Building::StatueAsset)
    //   StatueInfo     server -> client  reliable    source u8 (0 our bag, 1 the open chest, 2 the partner's trade offer), place u8 (255:
    //                                                forget that source's), present u8, name str, behaviour u8 x 2, runs u16, runs x (count u16, material u8):
    //                                                a sculpture we carry as an item (Terrain::StatueItemBase + place), to draw and name it
    //                                                blueprint u8 (1: a blueprint, Sculpt::Carried::blueprint)
    //   StatueName     client -> server  reliable    place u8, name str: names the sculpture in that place (Sculpt::cleanName)
    //   Clone          client -> server  reliable    machine u32, place u8: E at a cloning machine (Terrain::PieceCloner) with the
    //                                                sculpture or blueprint in that place: a blueprint makes a sculpture from its
    //                                                bill's materials, a sculpture draws its blueprint
    //   BirthDate      client -> server  reliable    sealed str (Net/sealed.hpp): date of birth YYYYMMDD: an older account's date of birth, once
    //   Dismantle      client -> server  reliable    machine u32, kind u16: E at a dismantler (Terrain::PieceDismantler) with that
    //                                                item kind on the hotbar: a sculpture back into its materials, a crafted
    //                                                item into its recipe's ingredients (Crafting::dismantle)
    //   Destroy        client -> server  reliable    kind u8 (item kind), items u32: destroys that many of what we carry (not the crafting table)
    //   SkillRequest   client -> server  reliable    skill u8 (Combat::Skill), weapon u8 (the sword held), yaw f32: a sword skill (F1 to F4)
    //   Skill          server -> client  reliable    id u32, skill u8: someone used one (to those near; to the user: its cooldown runs)
    //   Equip          client -> server  reliable    piece u8 (Combat::Piece, or Combat::ShieldSlot), kind u16: put on that armour or
    //                                                shield from the bag, or take the piece's off (kind 0);
    //                                                the Inventory message says how it went (it carries what is worn)
    //   ShootRequest   client -> server  reliable    draw f32 (0 to 1), direction vec3, bow u16 (its item kind): looses an arrow from the
    //                                                bow held (Combat's archery)
    //   Arrow          server -> client  reliable    id u32, shooter u32, state u8 (ArrowMessage::Flying ...), position vec3 (the tip),
    //                                                velocity vec3: an arrow shot (the client flies it the same), stuck, struck or gone
    //                                                (spell ArrowMessage::CannonBall: a cannon's shot, flying from the muzzle)
    //   CannonRequest  client -> server  reliable    direction vec3: fires the cannon of the ship's seat the player sits at (World's
    //                                                cannons), toward where it looks
    //   Hull           server -> client  reliable    rower u32, left u16, whole u16, cause u8 (HullMessage::Hit ...): how much of the hull
    //                                                of the boat that player rows is left, to its crew and to whoever's shot struck it
    //   ShipPlace      client -> server  reliable    boat u32, moored u8, place i8: go to that place of a ship (World::boatSeat; -1 its
    //                                                wheel): of the one boat (a player sailing it), or of the moored one (a placed object)
    //   ShipPieces     server -> client  reliable    rower u32, count var, each: asset str, position vec3 f32, rotation vec3 f32: the
    //                                                pieces built on the ship that player sails, to draw on it (none: it carries none)
    //   NoticeRequest  client -> server  reliable    action u8 (open, close, post, fill, cancel, collect), board u32, notice u32, want kind u16,
    //                                                want count u32, pay kind u16, pay count u32, text str (write: a note; remove: take one
    //                                                down): a notice board within reach (Game/notices.hpp)
    //   MarketRequest  client -> server  reliable    action u8 (open, close, list, take back, buy), stall u32, lot u32, kind u16, count u32,
    //                                                price u64 sompi: a market stall within reach (Game/market.hpp). Buying is answered like
    //                                                buying a parcel: ParcelInvoice (tier MarketTier, its address the seller's), ParcelClaim, ...
    //   Market         server -> client  reliable    stall u32 (0: closed), owner str, address the buyer's wallet pays str (empty: the
    //                                                owner has no wallet linked), count u8, count x (id u32, kind u16, count u32, price u64,
    //                                                held u8); to everyone with that stall open
    //   MarketSold     server -> client  reliable    kind u16, count u32, buyer str, price u64 sompi: a lot of ours was paid for and the
    //                                                KAS is in our wallet (sent with the chat line that says so)
    //   Notices        server -> client  reliable    board u32 (0: closed), count u8, count x (id u32, poster str, want kind u16, want count
    //                                                u32, pay kind u16, pay count u32, filled u8, filler str, text str: a note when not empty);
    //                                                to everyone with that board open
    //   Fish           both ways         reliable    action u8 (FishMessage::Cast ...), point vec3, seconds f32, kind u8. From a client: cast
    //                                                the float to point (kind: the rod's tier), or reel in. From the server: the cast holds and a fish bites in
    //                                                seconds; a fish of kind is hooked (the fight is on); caught it (it is in the bag); or
    //                                                reeled in empty (kind: why). From a client also: landed the hooked fish
    //   Seat           client -> server  reliable    object u32: sit on the bench or stool, or lie in the bed, aimed at (within reach); 0: get up.
    //                                                With SeatMessage::RowerBit: object is a player rowing a boat, get in as its passenger.
    //                                                With SeatMessage::MountBit too: object is a living animal that can be ridden (its id with
    //                                                MountBit set), get on and ride it (World::ride; 0 gets off again).
    //                                                The server puts the body there and says so in the snapshot (EntityState::Seated, Lying)
    //                                                (sent to everyone who has that chest open whenever it changes)
    //   Cook           both ways         reliable    state u8 (CookMessage::Start ...), fire u32 (object id), cook u32 (player id, ignored
    //                                                from a client), kind u16 (the raw item kind), seconds f32. From a client, Start: put one
    //                                                of that raw piece on the campfire (within reach); Stop: take our own piece off this fire
    //                                                on purpose (E at it; fire, kind and seconds ignored). From the server, to everyone: it is
    //                                                on the fire and cooked in seconds; done (the cook's bag has the cooked piece, see
    //                                                Inventory); or taken off uncooked (the cook walked away, asked to stop, or the fire or the
    //                                                piece is gone)
    //   Eat            client -> server  reliable    kind u16 (item kind): eat one of that cooked food from the bag; answered with an
    //                                                Inventory event and Vitals (event 9, the health it gave back), or Rejected
    //   CutGem         client -> server  reliable    kind u16 (item kind): cut one of that uncut gem from the bag with the chisel
    //                                                (Game/gems.hpp); answered with an Inventory event and Experience, or Rejected
    //   Potion         server -> client  reliable    potion u8 (Herblore::Potion), boost u8 (levels, for Attack, Strength and Defence),
    //                                                seconds f32: that potion's effect is on for this long from now (0: it ran out).
    //                                                Drinking one is an Eat of the potion's item kind (Game/herblore.hpp)
    //   HerbPick       client -> server  reliable    cellX i32, cellZ i32: pick the wild herb plant of that cell (Game/herbplants.hpp; within
    //                                                reach, not in someone else's parcel); answered with Inventory and Experience and a
    //                                                HerbPlants to everyone, or Rejected
    //   HerbPlants     server -> client  reliable    count u16, count x (cellX i32, cellZ i32, seconds u32): plants picked, and the real
    //                                                seconds until each grows back (0: it has grown back). All of them after Welcome, then
    //                                                each change
    //   FarmPlant      client -> server  reliable    kind u16 (a seed's item kind), x mm i32, z mm i32: plant one seed from the bag on the soil
    //                                                there (Game/farming.hpp; within reach, not in someone else's parcel, the Farming level
    //                                                it takes); answered with Inventory and Experience and a Farm to everyone, or Rejected
    //   Fire           server -> client  reliable    area u32, added: count var, each id var, fuel u8 (Fire::Fuel), x mm i32, z mm i32, y f32,
    //                                                height u8 (tenths of a meter), radius u8 (tenths), seconds left u8, for a piece also its size
    //                                                3 x u8 (tenths) and rotation 3 x u8 (steps of 15 degrees); gone: count var, each
    //                                                id var with doused in its lowest bit; burnt grass: count var, each square x zigzag,
    //                                                z zigzag, seconds until it grows back u16. To the players who have the area (a player
    //                                                given an area gets all of it, after AreaSync). Game/fire.hpp.
    //   Storm          server -> client  reliable    amount u8 (0 to 255: how hard the storm is, with the rain of Weather); on joining and
    //                                                when it changes. Game/storm.hpp.
    //   Season         server -> client  reliable    event u8 (SeasonMessage::None, Christmas): the world's event; on joining and when it
    //                                                changes. Game/christmas.hpp.
    //   Lightning      server -> client  reliable    at dvec3 (where the bolt ends), rise f32 (how far that is over the ground: a tree's top, a
    //                                                roof), shape u8; to the players within Storm::SeenReach
    //   Ignite         client -> server  reliable    point dvec3: set alight the grass, tree or wooden piece there, with a torch from the bag;
    //                                                answered with Fire to those near, or Rejected
    //   Douse          client -> server  reliable    point dvec3: throw a bucket of water from the bag on the fire there; answered with Fire
    //                                                and Inventory (nothing burns there: nothing happens, no water spent)
    //   NpcRequest     client -> server  reliable    action u8 (NpcRequestMessage::Open ...), person u32 (the animal id of a trader or a
    //                                                villager, Game/npc.hpp), offer u8 (which of its deals, Npc::deal)
    //   Npc            server -> client  reliable    event u8 (NpcMessage::Opened ...), person u32, offer u8; Pointed: x f64, z f64, toSanta u8;
    //                                                Gifted: gift u16 (an item kind), giftCount u32
    //   QuestRequest   client -> server  reliable    action u8 (QuestRequestMessage::Offer ...), person u32 (the trader, for Offer, Accept
    //                                                and Skip), quest u32 (the quest's id, for Abandon and Track; Track 0: none)
    //   Quests         server -> client  reliable    tracked u32, count u8, count x quest: the player's taken quests (Game/quests.hpp),
    //                                                after Welcome and after each change. quest = id u32, kind u8, skill u8, xp u32,
    //                                                x f64, z f64, radius f32, target u16, key u64, count u16, progress u16, giver cellX
    //                                                i32 and cellZ i32
    //   QuestOffer     server -> client  reliable    person u32, has u8, skips u8 (how many more times it may be skipped now, Quests::Skips),
    //                                                [quest]: the quest that trader offers the player now
    //   Farm           server -> client  reliable    count u16, count x (what u8, seed u8, x mm i32, z mm i32, ground mm i32, water liters u16,
    //                                                seconds u32): planted seeds (what Seed: seconds until it grows, 0 while it waits for
    //                                                water), what they grew into (Tree, its age in seconds; Herb) and seeds gone without
    //                                                growing (Gone). All of them after Welcome, then each change
    //   Experience     server -> client  reliable    skill u8 (Skills::Skill), xp u32: that skill's total xp, sent for every skill right
    //                                                after Welcome and again whenever one changes (Game/skills.hpp)
    //   TreeFelled     server -> client  reliable    animate u8, count u16, count x (x mm i32, z mm i32, direction f32, age seconds u32)
    //   ParcelOffer, WalletLink, ParcelInvoice, ParcelClaim, ParcelStatus, ParcelOwned, ParcelActivate, Parcels:
    //                  land parcels and paying for stall lots with KAS, see Net/parcelprotocol.hpp
    //   MapRequest, MapTile, MapPetsRequest, MapPets: the world map, see Net/mapprotocol.hpp
    //   PetTag         client -> server  reliable    animal u32, name str: put a wooden tag from the bag on that animal (within reach) and
    //                                                name it, or give our own tagged one a new name (Game/breeding.hpp; Breeding::cleanName);
    //                                                answered with Inventory, Experience and a PetName, or Rejected and a chat line why
    //   Drop           client -> server  reliable    kind u16 (item kind), items u32: put that many of what we carry down on the ground by
    //                                                our feet (Game/drops.hpp); answered with Inventory and an ObjectAdd of the drop (or
    //                                                Rejected)
    //   PickUp         client -> server  reliable    object u32: take what that drop (a placed "dropped:<kind>" object within reach)
    //                                                holds into the bag, as much as fits; answered with Inventory (and an ObjectRemove
    //                                                when nothing is left of it), or Rejected
    //   PetName        server -> client  reliable    animal u32, name str, owner str: what a tagged animal in our snapshots is called and
    //                                                whose it is (once per animal, again when it is renamed)
    //   ContinuumLooks server -> client  reliable    looks var, looks x (name str, width u8, height u8, rgba text), foes var, foes x (animal u32,
    //                                                look u8, tall u8 dm): how the /continuum run's foes with pictures of their own look
    //   ContinuumBeasts client -> server reliable    count var, count x (id str, record text, glb text): an admin's /continuum publish
    //                                                with the beasts as Continuum records and models, made by the client, which has
    //                                                the textures (Client/continuummobs.hpp); the server checks each
    //                                                (Continuum::checkMob), keeps them in continuum/mobs/ and publishes them with
    //                                                the world. text = length var, the bytes
    //
    // transform = position 3 x f64, rotation (degrees) 3 x f32, scale 3 x f32; vec3 = 3 x f32. A place in the world (the own
    // player's position, an object's, a point aimed at, an arrow's) is 3 x f64 where these say vec3: far from the middle of the
    // world a float is only good to centimeters. Offsets from one (3 x i16 cm) stay small.
    // Unreliable messages use ENet's sequenced delivery: late packets are dropped, never reordered.
    //
    // Inputs are numbered. Each Input message repeats the latest few inputs, so a lost packet costs
    // nothing; the server applies each input once, in order, one per tick. Snapshots tell every
    // player the sequence of its last applied input (inputAck), which the client needs to
    // reconcile its predicted position.
    //
    // The world: every client generates the same terrain from the seed in Welcome (the hills, and the flat
    // plots villages stand on). Of what players changed it gets only the areas around it (Terrain::AreaChunks,
    // within Net::AreaKnownRange), each whole as AreaSync, nearest first and as fast as its connection takes
    // them (Server::streamAreas); then what changes in the areas it has: TerrainEdit, ObjectAdd/Remove, Door,
    // Sculpt. An area left far behind (Net::AreaForgetRange) is no longer kept up to date, and comes whole
    // again when the player comes back. Digging, placing and slumping send the
    // changed voxels with their new absolute values; requestId tells the digging client which of
    // its predicted edits the server confirmed (0 for slumping and sync).
    namespace Net {
        constexpr uint16_t ProtocolVersion = 196;
        // The Terms of Service a new login has to accept: raise this when they change enough to ask again. The server keeps which
        // one each account accepted, and when.
        constexpr uint16_t TermsVersion = 1;
        // Where the Terms and the Privacy Policy can be read.
        constexpr const char* LegalUrl = "https://hiili.hoosat.fi/legal/";
        // Where a new Hiili can be downloaded: the client offers it when the server it meets has a newer protocol (ServerVersion).
        constexpr const char* DownloadUrl = "https://tomulo.itch.io/hiili";
        // This build's version, "0.45.0" (the project's VERSION in CMakeLists.txt).
        const char* gameVersion();
        // The Cyber Resilience Act's support period (docs/cra/): each release gets security fixes, as a newer release, this many
        // years after it came out. And where vulnerabilities are reported (SECURITY.md, published at this address).
        constexpr int SupportYears = 5;
        constexpr const char* SecurityUrl = "https://hiili.hoosat.fi/security/";
        // What --version prints: "<name> 1.10.0 (network protocol 194)", the support period and where to report.
        std::string productText(const char* name);
        constexpr uint16_t DefaultPort = 7777;
        constexpr uint8_t ReliableChannel = 0;
        constexpr uint8_t UnreliableChannel = 1;
        constexpr uint8_t ChannelCount = 2;
        constexpr size_t MaxNameLength = 16;
        // A client's snapshots hold its own player and the players near it, not everyone on the server: one comes into
        // them closer than SnapshotRange and leaves them beyond SnapshotLeaveRange (so walking along the edge does not
        // make it blink in and out), at most MaxSnapshotPlayers of them, the nearest. The others are still known
        // (Spawn, Despawn), just not where they are.
        constexpr float SnapshotRange = 150.0f;
        constexpr float SnapshotLeaveRange = 165.0f;
        constexpr size_t MaxSnapshotPlayers = 1024;
        // Those gone out of view one snapshot names at most (more go the next; one no snapshot told of goes anyway,
        // SnapshotForgetSeconds).
        constexpr size_t MaxSnapshotGone = 4096;
        // The far ones are told of less often: every second snapshot beyond SnapshotNearRange or past the nearest
        // SnapshotNearPlayers, every fourth beyond SnapshotMidRange or past the nearest SnapshotMidPlayers (the client draws
        // each player as far behind as its snapshots are apart, NetClient::sample). One coming into view is in the next
        // snapshot; one going out of it is named in the snapshot's gone list, and the client also takes a player out of
        // view when no snapshot told of it for SnapshotForgetSeconds (the snapshot that said so was lost).
        constexpr float SnapshotNearRange = 50.0f;
        constexpr float SnapshotMidRange = 100.0f;
        constexpr size_t SnapshotNearPlayers = 16;
        constexpr size_t SnapshotMidPlayers = 32;
        constexpr double SnapshotForgetSeconds = 0.6;
        // Swings and arrows (flying, stuck, striking, gone) go only to the players this close (meters) to where they are:
        // further off nobody sees them.
        constexpr float ShowRange = 200.0f;
        // Inputs in one Input message at most, and how many a client repeats (the newest and the ones before it: a lost packet
        // or two cost nothing).
        constexpr uint8_t MaxInputsPerMessage = 8;
        constexpr uint8_t InputsRepeated = 4;
        // An input's yaw as the wire has it (65536ths of a turn, -180 to 180 degrees): the client predicts with this, so it
        // steps exactly as the server does.
        float quantizedYaw(float degrees);
        // The 32-bit number nearest to reference whose low 16 bits are low (ticks and input sequences go as their low bits).
        uint32_t nearestTo(uint32_t reference, uint16_t low);
        // Voxel changes in one TerrainEdit message (2 to 7 bytes each), and water columns (2 to 8).
        constexpr uint16_t MaxTerrainChanges = 8000;
        constexpr uint16_t MaxWaterChanges = 8000;
        // A player is sent the areas (Terrain::AreaChunks) that come this close (meters, from the player to the nearest
        // point of the area): past the farthest view (TerrainView, 20 chunks of 16 m) with room to walk. Those beyond
        // AreaForgetRange are no longer kept up to date.
        constexpr float AreaKnownRange = 384.0f;
        constexpr float AreaForgetRange = 512.0f;
        // Drained lakes in one weather message.
        constexpr uint16_t MaxDrainedLakes = 256;
        // Trees in one TreeFelled message (16 bytes each).
        constexpr uint16_t MaxFelledTrees = 3000;
        // Chat is heard this far (meters) from the speaker, and a message is at most this long.
        constexpr float ChatRange = 300.0f;
        constexpr size_t MaxChatLength = 96;

        enum class MessageType : uint8_t {
            Hello = 1,
            Welcome = 2,
            Spawn = 3,
            Despawn = 4,
            Input = 5,
            Snapshot = 6,
            ObjectAdd = 7,
            ObjectRemove = 8,
            PlaceRequest = 9,
            RemoveRequest = 10,
            Rejected = 11,
            TerrainRequest = 12,
            TerrainEdit = 13,
            Inventory = 14,
            TreeFelled = 15,
            ChopRequest = 16,
            Vitals = 17,
            Weather = 18,
            LookRequest = 19,
            Appearance = 20,
            TradeRequest = 21,
            TradeState = 22,
            AttackRequest = 23,
            Kills = 24,
            Held = 25,
            Swing = 26,
            ChatRequest = 27,
            Chat = 28,
            // 29 was Chickens: the animals are in Snapshot now.
            LootRequest = 30,
            CraftRequest = 31,
            StorageRequest = 32,
            Storage = 33,
            Door = 34,
            // Land parcels and KAS payments for stall lots (Net/parcelprotocol.hpp).
            ParcelOffer = 35,
            WalletLink = 36,
            // 37 was ParcelBuy: parcels and coin packs were sold for KAS until 1.8.0.
            ParcelInvoice = 38,
            ParcelClaim = 39,
            ParcelStatus = 40,
            ParcelOwned = 41,
            ParcelActivate = 42,
            Parcels = 43,
            Seat = 44,
            SculptRequest = 45,
            Sculpt = 46,
            SculptConfig = 47,
            SculptUse = 48,
            SculptState = 49,
            StatuePack = 50,
            Statues = 51,
            StatueInfo = 52,
            StatueName = 53,
            Destroy = 54,
            Fish = 55,
            NoticeRequest = 56,
            Notices = 57,
            SkillRequest = 58,
            Skill = 59,
            Equip = 60,
            ShootRequest = 61,
            Arrow = 62,
            Cook = 63,
            Eat = 64,
            Experience = 65,
            CutGem = 66,
            Potion = 67,
            HerbPick = 68,
            HerbPlants = 69,
            FarmPlant = 70,
            Farm = 71,
            NpcRequest = 72,
            Npc = 73,
            AreaSync = 74,
            CastRequest = 75,
            HitSplat = 76,
            SpellEffect = 77,
            Clone = 78,
            Dismantle = 79,
            BirthDate = 80,
            // The world map (Net/mapprotocol.hpp).
            MapRequest = 81,
            MapTile = 82,
            // Tagged animals (Game/breeding.hpp).
            PetTag = 83,
            PetName = 84,
            // Items dropped on the ground (Game/drops.hpp).
            Drop = 85,
            PickUp = 86,
            // Quests (Game/quests.hpp).
            QuestRequest = 87,
            Quests = 88,
            QuestOffer = 89,
            // A sign's text (Terrain::PieceSign), both ways like Door.
            Sign = 90,
            // Running water: a TerrainEdit of kind Flow with only water, without the parts that say nothing for it.
            WaterFlow = 91,
            // Fire (Game/fire.hpp).
            Fire = 92,
            Ignite = 93,
            Douse = 94,
            // Storms (Game/storm.hpp).
            Storm = 95,
            Lightning = 96,
            // Market stalls (Game/market.hpp).
            MarketRequest = 97,
            Market = 98,
            // One of our lots was paid for.
            MarketSold = 99,
            ServerKey = 100,
            KeyRequest = 101,
            // A lost password (before any login): the client asks for a code to be e-mailed, then sends the code with a new password.
            ResetPassword = 102,
            ResetResult = 103,
            // Private messages and the friends list (Server/serverfriends.cpp).
            Whisper = 104,
            Friends = 105,
            CombatLevel = 106,
            ServerVersion = 107,
            // Our tagged animals on the world map (Net/mapprotocol.hpp).
            MapPetsRequest = 108,
            MapPets = 109,
            // What players changed far off, for the far view (Net/faredits.hpp).
            FarEditsRequest = 110,
            FarEdits = 111,
            CannonRequest = 112,
            Hull = 113,
            ShipPlace = 114,
            ShipPieces = 115,
            Season = 116,
            // An admin's /continuum publish with the beasts (Client/continuummobs.hpp).
            ContinuumBeasts = 117,
            // How a /continuum run's foes with pictures of their own look (Game/continuumencounter.hpp).
            ContinuumLooks = 118
        };

        // Sent as ENet disconnect data.
        enum DisconnectReason : uint32_t {
            ReasonNone = 0,
            ReasonVersionMismatch = 1,
            ReasonServerShutdown = 2,
            ReasonBadMessage = 3,
            // Accounts: no such account, wrong password, name or password not allowed, too many wrong
            // passwords lately, and the account is already playing.
            ReasonUnknownAccount = 4,
            ReasonBadPassword = 5,
            ReasonBadAccount = 6,
            ReasonLocked = 7,
            ReasonAlreadyOnline = 8,
            // An admin sent the player away (/kick), or the name is banned (/ban).
            ReasonKicked = 9,
            ReasonBanned = 10,
            // A new account was asked for without a sane date of birth.
            ReasonBirthDate = 11,
            // Under 13 (Accounts::MinAge), or the Terms of Service not accepted.
            ReasonTooYoung = 12,
            ReasonTerms = 13,
            // Away from the keyboard too long (--idle-minutes).
            ReasonIdle = 14,
            // A new account's name has a word the server's chat filter does not allow (Server/chatfilter.hpp).
            ReasonBadName = 15,
            // The account was deleted (/deleteaccount: the player's own, or an admin's), and everything kept of it.
            ReasonAccountDeleted = 16
        };
        const char* disconnectReasonText(uint32_t reason);

        struct HelloMessage {
            uint16_t version = ProtocolVersion;
            std::string name;
            // The account's password (4-64 characters) and, for a new account, the date of birth YYYYMMDD the server keeps with it:
            // sealed to the server's key on this connection (Net/sealed.hpp).
            std::string sealed;
            // Whether an account that does not exist yet should be created.
            bool registerAccount = false;
            // The Terms of Service this player accepted (TermsVersion).
            uint16_t terms = 0;
        };
        // The server's protocol and build, before its key: it reads the same in every version.
        struct ServerVersionMessage {
            uint16_t protocol = ProtocolVersion;
            std::string version;
        };
        // The server's key and this connection's challenge, for sealing (Net/sealed.hpp).
        struct ServerKeyMessage {
            std::string publicKey;
            std::string challenge;
            std::string ephemeral;
        };
        // client -> server, without a login: sealed empty asks for a code to be e-mailed to the account's address; else it is
        // sealed to the server's key like a Hello (Net/sealed.hpp) with the NEW password and the 8-digit code in the place
        // of the date of birth.
        struct ResetPasswordMessage {
            std::string name;
            std::string sealed;
        };
        enum ResetStatus : uint8_t {
            // Asked for: if the account has an address, a code is on its way (told the same either way).
            ResetCodeSent = 0,
            // This server sends no e-mail.
            ResetMailOff = 1,
            // Too many asks lately.
            ResetWait = 2,
            ResetChanged = 3,
            ResetBadCode = 4,
            ResetBadPassword = 5
        };
        struct ResetResultMessage {
            uint8_t status = 0;
        };
        struct WhisperMessage {
            // The other player.
            std::string name;
            bool outgoing = false;
            std::string text;
        };
        struct FriendsMessage {
            struct Friend {
                std::string name;
                bool online = false;
            };
            std::vector<Friend> friends;
            std::vector<std::string> blocked;
        };
        struct WelcomeMessage {
            uint32_t playerId = 0;
            float tickRate = 20.0f;
            uint8_t snapshotInterval = 2;
            uint32_t terrainSeed = Tomulo::Terrain::DefaultSeed;
            // Has the server a character for this player? If not, the client lets the player make one.
            bool hasLook = true;
        };
        struct SpawnMessage {
            uint32_t id = 0;
            Tomulo::Appearance::Look look;
            std::string name;
            Tomulo::Transform transform;
        };
        struct DespawnMessage {
            uint32_t id = 0;
        };
        // inputs[i] has sequence firstSequence + i (oldest first, so the newest is last).
        // Where the client's prediction (World::applyInput) had the player after an input: the server takes it in place of
        // stepping the input itself when it checks out (World::plausibleStep), and steps it to compare now and then.
        struct MoveClaim {
            glm::dvec3 position = glm::dvec3(0.0);
            float verticalSpeed = 0.0f;
            bool crouched = false;
        };
        struct InputMessage {
            uint32_t firstSequence = 1;
            std::vector<Tomulo::PlayerInput> inputs;
            // For the newest input (on foot only; none: the server steps it).
            bool hasClaim = false;
            MoveClaim claim;
            // The tick of the newest snapshot the client has read all of (0: none): the server tells of the others as
            // their changes since what that one, or another the client has, told (SnapshotMessage::players).
            uint32_t snapshotAck = 0;
        };
        struct EntityState {
            static constexpr uint8_t Crouched = 1 << 0;
            // On a seat (a bench or a stool), or lying in a bed: the server holds the body there (Server::handleSeat).
            static constexpr uint8_t Seated = 1 << 1;
            static constexpr uint8_t Lying = 1 << 2;
            // Rowing a boat (Seated too): the client draws the boat under the body and predicts with World::rowBoat. The
            // boat is boatWood (World::packBoat: its wood, and its kind; bits 4 to 6 of flags held the wood when there were no more than 8 kinds).
            static constexpr uint8_t Boat = 1 << 3;
            // A passenger in someone's boat (Seated too; the rower's snapshot carries the boat).
            static constexpr uint8_t Passenger = 1 << 7;
            // In a roll or a leap (PlayerInput::moves), for drawing it. Both: a slide.
            static constexpr uint8_t Rolling = 1 << 5;
            static constexpr uint8_t Leaping = 1 << 6;
            // (On the wire only, not a state: the extras byte follows flags. Left out when there are no extras.)
            static constexpr uint8_t WireExtras = 1 << 4;
            // Which of the fields after flags a snapshot carries (the others are 0, the scale 1): the extras byte.
            static constexpr uint8_t HasArmour = 1 << 0;
            static constexpr uint8_t HasShield = 1 << 1;
            static constexpr uint8_t HasMount = 1 << 2;
            static constexpr uint8_t HasHeld = 1 << 3;
            static constexpr uint8_t HasTilt = 1 << 4;
            static constexpr uint8_t HasScale = 1 << 5;
            static constexpr uint8_t HasJewellery = 1 << 6;
            // The animal ridden is a hybrid (Game/breeding.hpp): mountHead, mountTail, mountWings and mountShiny follow.
            static constexpr uint8_t HasMountHead = 1 << 7;
            uint32_t id = 0;
            // Players: sequence of the last input the server applied for this player (0 = none).
            uint32_t inputAck = 0;
            Tomulo::Transform transform;
            // Players: vertical speed (jumping, falling), the rest of the movement state.
            float verticalSpeed = 0.0f;
            // Players: the shove they are carried by (m/s, horizontal): a hit throws a player away.
            float pushX = 0.0f;
            float pushZ = 0.0f;
            // Players: Crouched and further movement flags (shared simulation).
            uint8_t flags = 0;
            // Players: the armour worn (Combat::packWorn), drawn on the body.
            uint32_t armour = 0;
            // Players: the shield worn (Combat::packShield: its kind + 1, and ShieldRaised while it blocks).
            uint8_t shield = 0;
            // Players: the animal ridden and its coat (World::packMount), 0 on foot, and a hybrid's head, tail, wings and shine
            // (Breeding::Tag).
            uint8_t mount = 0;
            uint8_t mountHead = 255;
            uint8_t mountTail = 255;
            uint8_t mountWings = 255;
            bool mountShiny = false;
            // Players rowing (Boat): the boat, its kind of wood (Terrain::woodName) and its kind (World::packBoat: a longship with its crew pulling).
            uint8_t boatWood = 0;
            // A ship's helmsman (sent after boatWood for a ship only): at its wheel or at one of its cannons (World::packHelm);
            // and how much of its hull is left (after helm, a ship only: 255 whole, 0 gone), shown over it to others.
            uint8_t helm = 0;
            uint8_t hull = 255;
            // Players: what the hand shows (as in HeldMessage).
            uint16_t held = 0;
            // Players: the ring and the necklace worn (Jewellery::pack), drawn on the body.
            uint16_t jewellery = 0;
        };

        struct ObjectAddMessage {
            uint32_t id = 0;
            std::string asset;
            glm::dvec3 position = glm::dvec3(0.0);
            // Euler angles in degrees (pitch X, yaw Y, roll Z), as in Transform.
            glm::vec3 rotation = glm::vec3(0.0f);
            std::string owner;
        };
        struct ObjectRemoveMessage {
            uint32_t id = 0;
        };
        struct PlaceRequestMessage {
            uint32_t requestId = 0;
            std::string asset;
            glm::dvec3 position = glm::dvec3(0.0);
            glm::vec3 rotation = glm::vec3(0.0f);
        };
        struct RemoveRequestMessage {
            uint32_t requestId = 0;
            uint32_t objectId = 0;
        };
        struct RejectedMessage {
            uint32_t requestId = 0;
            uint8_t result = 0;
        };
        struct TerrainRequestMessage {
            static constexpr uint8_t Dig = 0;
            static constexpr uint8_t Place = 1;
            // Puts a pile (dumpTenths) of any carried material, with either tool.
            static constexpr uint8_t Dump = 2;
            uint32_t requestId = 0;
            uint8_t action = Dig;
            uint8_t tool = static_cast<uint8_t>(Tomulo::Terrain::Tool::Shovel);
            // What to place (ignored when digging).
            uint8_t material = Tomulo::Terrain::Soil;
            glm::dvec3 point = glm::dvec3(0.0);
            glm::vec3 normal = glm::vec3(0.0f, 1.0f, 0.0f);
            // Radius of a Dump pile in tenths of a meter (MinDumpTenths to MaxDumpTenths).
            uint8_t dumpTenths = Tomulo::Terrain::DefaultDumpTenths;
            // The leveller: the height (meters) to level toward, locked when the button went down.
            float level = 0.0f;
        };
        // Trees that fell: the server sends them right when they do (animate = 1) and a late joiner gets
        // all of them at once (animate = 0), already lying gone.
        struct TreeFelledMessage {
            struct Entry {
                int32_t xMm = 0;
                int32_t zMm = 0;
                // Direction the tree falls in, degrees (atan2(z, x)).
                float direction = 0.0f;
                // Seconds since it fell (0 for a tree that just did): a new one grows from then. Under 0 for a burnt one: nothing
                // comes up until the ground there has grown back.
                int32_t age = 0;
            };
            // 0 just gone, 1 it falls over, 2 it crumbles away where it stood (burnt: Game/fire.hpp).
            uint8_t animate = 1;
            std::vector<Entry> trees;
        };
        struct TerrainEditMessage {
            uint32_t requestId = 0;
            uint32_t playerId = 0;
            uint8_t kind = static_cast<uint8_t>(Tomulo::Terrain::EditKind::Dig);
            uint8_t material = 0;
            glm::dvec3 center = glm::dvec3(0.0);
            std::vector<Tomulo::Terrain::VoxelChange> changes;
            // Poured water: the new surfaces of columns (WaterChange; running water sends only these).
            std::vector<Tomulo::Terrain::WaterChange> water;
        };
        // Chop at the tree that stands at this position (what the client aimed at).
        // One placed object of an AreaSync.
        struct AreaObject {
            uint32_t id = 0;
            std::string asset;
            glm::dvec3 position = glm::dvec3(0.0);
            glm::vec3 rotation = glm::vec3(0.0f);
            std::string owner;
            bool open = false;
            // A sign's text (empty: nothing written, or not a sign).
            std::string text;
        };
        struct AreaSyncMessage {
            uint16_t areaX = 0;
            uint16_t areaZ = 0;
            std::vector<AreaObject> objects;
            std::vector<Tomulo::Terrain::VoxelChange> changes;
            std::vector<Tomulo::Terrain::WaterChange> water;
        };
        struct ChopRequestMessage {
            uint32_t requestId = 0;
            int32_t xMm = 0;
            int32_t zMm = 0;
        };
        struct InventoryMessage {
            Tomulo::Terrain::Inventory inventory;
        };
        // How the player is doing: breath and health (0 to 255 = empty to full), sent when they change. event is 1
        // the moment the player drowned and 2 when it fell to death (the server has put it at a new place), 3 a hard landing.
        // The weather: how hard it rains (0 to 255) and the level of the lakes in meters, and the lakes that have drained
        // (Terrain::LakeRegion; one without bits keeps the extent the client has for it).
        struct WeatherMessage {
            uint8_t rain = 0;
            float lakeLevel = Tomulo::Terrain::LakeRestMm * 0.001f;
            std::vector<Tomulo::Terrain::LakeRegion> lakes;
        };
        // How hard the storm is (0 to 255).
        struct StormMessage {
            uint8_t amount = 0;
        };
        // The world's event now (Game/christmas.hpp): 0 none, 1 Christmas (the clients draw the snow).
        struct SeasonMessage {
            static constexpr uint8_t None = 0;
            static constexpr uint8_t Christmas = 1;
            uint8_t event = None;
        };
        // A bolt of lightning: where it ends, how far that is over the ground, and which of the shapes it has.
        struct LightningMessage {
            glm::dvec3 at = glm::dvec3(0.0);
            float rise = 0.0f;
            uint8_t shape = 0;
        };
        struct LookRequestMessage {
            Tomulo::Appearance::Look look;
        };
        struct AppearanceMessage {
            uint32_t id = 0;
            Tomulo::Appearance::Look look;
        };
        // Kind of an offered stack: a Terrain::Material, Terrain::woodItem(kind) for a kind of wood, or Terrain::toolItem
        // for a shovel, pickaxe or axe (the first tools). Amounts are whole items. Loot and the crafting table are not traded.
        struct TradeOffer {
            Tomulo::Terrain::ItemKind kind = 0;
            uint32_t items = 0;
        };
        // Players trade only when this close (meters).
        constexpr float TradeRange = 10.0f;
        // The materials (lava too), the woods and the first tools.
        constexpr size_t MaxTradeKinds = static_cast<size_t>(Tomulo::Terrain::MaterialCount - 1 + Tomulo::Terrain::WoodKinds + Tomulo::Terrain::ToolKinds);
        // Entries in an offer: every kind, and every sculpture (each one its own kind).
        constexpr size_t MaxTradeOffers = MaxTradeKinds + static_cast<size_t>(Tomulo::Terrain::StatueSlots);
        struct TradeRequestMessage {
            static constexpr uint8_t Invite = 1;
            // Accept the invitation of partner.
            static constexpr uint8_t Accept = 2;
            // Close the trade (or refuse the invitation).
            static constexpr uint8_t Cancel = 3;
            // Replace our offer (this resets both confirmations).
            static constexpr uint8_t Offer = 4;
            static constexpr uint8_t Confirm = 5;
            static constexpr uint8_t Unconfirm = 6;
            uint8_t action = Invite;
            uint32_t partner = 0;
            std::vector<TradeOffer> offer;
        };
        struct TradeStateMessage {
            static constexpr uint8_t None = 0;
            static constexpr uint8_t InvitedByPartner = 1;
            static constexpr uint8_t InviteSent = 2;
            static constexpr uint8_t Open = 3;
            // Why the state changed, for a message to the player.
            static constexpr uint8_t EventNone = 0;
            static constexpr uint8_t EventDone = 1;
            static constexpr uint8_t EventPartnerCancelled = 2;
            static constexpr uint8_t EventFailed = 3;
            static constexpr uint8_t EventTooFar = 4;
            static constexpr uint8_t EventBusy = 5;
            uint8_t state = None;
            uint8_t event = EventNone;
            uint32_t partner = 0;
            std::string partnerName;
            bool youConfirmed = false;
            bool partnerConfirmed = false;
            std::vector<TradeOffer> yourOffer;
            std::vector<TradeOffer> partnerOffer;
        };
        // What a player strikes with, and how much of the health (0 to 1) one hit takes. Tools are the client's, so the server
        // trusts the kind but not the pace or the reach (Server::handleAttack).
        enum class Weapon : uint8_t {
            Fist = 0,
            Shovel = 1,
            Pickaxe = 2,
            Axe = 3
            // Then the melee weapons (Game/combat.hpp): FirstSword + type * Combat::WeaponMaterials + material, so the swords
            // of the metals (copper 4 to astralite 12) keep the numbers they always had.
        };
        constexpr uint8_t FirstSword = 4;
        constexpr uint8_t WeaponCount = static_cast<uint8_t>(FirstSword + Tomulo::Combat::WeaponTypes * Tomulo::Combat::WeaponMaterials);
        inline uint8_t meleeWeapon(int type, int material) {
            return static_cast<uint8_t>(FirstSword + type * Tomulo::Combat::WeaponMaterials + material);
        }
        // The kind and the material of a melee weapon (false for a tool or the fist).
        inline bool meleeOf(uint8_t weapon, int& type, int& material) {
            if (weapon < FirstSword || weapon >= WeaponCount) {
                return false;
            }
            type = (weapon - FirstSword) / Tomulo::Combat::WeaponMaterials;
            material = (weapon - FirstSword) % Tomulo::Combat::WeaponMaterials;
            return true;
        }
        // A melee weapon's sword of the same material (a tool or the fist: itself).
        inline uint8_t swordOf(uint8_t weapon) {
            int type = 0, material = 0;
            return meleeOf(weapon, type, material) ? meleeWeapon(Tomulo::Combat::Sword, material) : weapon;
        }
        inline float weaponDamage(uint8_t weapon) {
            if (int type = 0, material = 0; meleeOf(weapon, type, material)) {
                return Tomulo::Combat::weaponDamage(type, material);
            }
            switch (static_cast<Weapon>(weapon)) {
                case Weapon::Fist: return 0.04f;
                case Weapon::Shovel: return 0.14f;
                case Weapon::Pickaxe: return 0.2f;
                case Weapon::Axe: return 0.25f;
            }
            return 0.0f;
        }
        // A sword's skill (Combat::Skill), used with the sword of this weapon, toward yaw (degrees, as PlayerInput::yaw).
        struct SkillRequestMessage {
            uint8_t skill = 0;
            uint8_t weapon = 0;
            float yaw = 0.0f;
            // The melee combat style (Combat::Style) the player has chosen: what the hit trains.
            uint8_t style = 0;
        };
        // Puts on a piece of armour from the bag (kind, into its own slot), or takes the one on a slot off (kind 0).
        struct EquipMessage {
            uint8_t piece = 0;
            Tomulo::Terrain::ItemKind kind = 0;
        };
        // Looses an arrow (the bow and an arrow in the bag), drawn this far (0 to 1), toward direction (from the eye).
        struct ShootRequestMessage {
            float draw = 0.0f;
            glm::vec3 direction{1.0f, 0.0f, 0.0f};
            // The bow held (Combat::bowItem of its tier).
            Tomulo::Terrain::ItemKind bow = 0;
        };
        // Casts a spell with the cut gem or staff held (Game/sorcery.hpp; it in the bag) toward direction (from the eye): a
        // cut gem its own bolt, and is used up by it; a staff the spell chosen in the spell book, and is kept.
        struct CastRequestMessage {
            // The cut gem's item kind, or the staff's (Sorcery::staffItem).
            Tomulo::Terrain::ItemKind gem = 0;
            glm::vec3 direction{1.0f, 0.0f, 0.0f};
            // The spell chosen in the book + 1 (Sorcery::SpellId; 0: the staff's own gem's bolt).
            uint8_t spell = 0;
            // Map teleport (Sorcery::GoToPoint): the point picked on the world map (x, z in meters); hasTarget 0 otherwise.
            uint8_t hasTarget = 0;
            double targetX = 0.0;
            double targetZ = 0.0;
        };
        // An arrow: shot (flying from position with velocity), stuck at position (velocity: how it flew in), struck someone
        // there, or gone (picked up, or its time ran out). A spell's bolt is one too (spell: Sorcery::SpellId + 1; 0 for an
        // arrow): it flies straight, never sticks, and is gone where it meets the ground (a Burst spell bursts there).
        struct ArrowMessage {
            enum State : uint8_t { Flying = 0, Stuck = 1, Struck = 2, Gone = 3 };
            // spell for a cannon's shot (World's cannons): it flies under World::CannonGravity; struck is a hit on a boat or a
            // player, gone a splash in the water or a thud on the ground.
            static constexpr uint8_t CannonBall = 255;
            uint32_t id = 0;
            uint32_t shooter = 0;
            uint8_t state = Flying;
            glm::dvec3 position{0.0};
            glm::vec3 velocity{0.0f};
            uint8_t spell = 0;
        };
        // Firing the cannon of the ship's seat the player sits at (World::boatCannon), toward direction (World::cannonAim holds
        // it to where the cannon turns).
        struct CannonRequestMessage {
            glm::vec3 direction{1.0f, 0.0f, 0.0f};
        };
        // Going to a place of a ship (World::boatSeat, -1 its wheel): of the one boat sails (boat its helmsman's id), or of a
        // moored one (moored, boat the placed object's id). Its helmsman to a cannon or back to the wheel, its crew from place to
        // place, or aboard at that place from beside it.
        struct ShipPlaceMessage {
            uint32_t boat = 0;
            bool moored = false;
            int8_t place = -1;
        };
        // The pieces built on a ship someone sails (rower; Building::fitsOnShip), to draw on it: each one's asset, where it stands
        // on the ship and how it is turned, in the ship's frame (from the middle of its box, along it as +X; Euler degrees as
        // PlacedObject::rotation, the ship's own turn taken off). None: it carries none, or sails no more. To everyone.
        struct ShipPiecesMessage {
            static constexpr size_t MostPieces = 4096;
            struct Piece {
                std::string asset;
                glm::vec3 position{0.0f};
                glm::vec3 rotation{0.0f};
            };
            uint32_t rower = 0;
            std::vector<Piece> pieces;
        };
        // The hull of the boat a player rows (rower): left of whole (World::BoatSpec::hull), and what changed it.
        struct HullMessage {
            enum Cause : uint8_t { Hit = 0, Mended = 1, Sunk = 2, Aboard = 3 };
            uint32_t rower = 0;
            uint16_t left = 0;
            uint16_t whole = 0;
            uint8_t cause = Hit;
        };
        // A blow, an arrow or a spell landed (Server::strikePlayer, strikeAnimal): what it took, in hit points (Skills::hitpoints;
        // 0 for one that took nothing), shown flying off the one struck at position, marked by what struck (kind: Melee, an
        // Arrow, or a spell: FirstSpell + its Sorcery::SpellId; its burn's ticks too). To everyone near.
        struct HitSplatMessage {
            enum Kind : uint8_t { Melee = 0, Arrow = 1, FirstSpell = 2 };
            uint32_t target = 0;
            glm::dvec3 position{0.0};
            uint16_t amount = 0;
            uint8_t kind = Melee;
        };
        // A spell seen (Game/sorcery.hpp), to everyone near: cast (at the caster: it is cast, and for the caster its
        // cooldown starts), bursting or leaping on (where it strikes; a leap from from), or a teleport arriving (where the
        // caster is now; from: where it left).
        struct SpellEffectMessage {
            enum Kind : uint8_t { Cast = 0, Burst = 1, Arrive = 2 };
            uint32_t caster = 0;
            uint8_t spell = 0;
            uint8_t kind = Cast;
            glm::dvec3 position{0.0};
            glm::dvec3 from{0.0};
        };
        // Someone used a skill (to everyone near, for the looks and sounds; to the user: the cooldown starts).
        struct SkillMessage {
            uint32_t id = 0;
            uint8_t skill = 0;
        };
        // Reach of a strike in meters (the server allows a little more), and seconds between strikes, with a tool or the
        // fist; a melee weapon has its own (weaponReach, weaponSeconds).
        constexpr float MeleeReach = 3.0f;
        // A blade's forgiving aim at an animal (ChickenView::aliveUnderRay with forgiving): the ray may pass this far beside
        // the body (at least), or, not pointed at, within MeleeConeDegrees of its middle when it is within MeleeConeReach (+
        // its body), or (a small one at the feet) MeleeUnderDegrees to the side within MeleeUnderReach; the reach grows by
        // MeleeSlack. The server allows that reach and more.
        constexpr float MeleeMinRadius = 0.5f;
        constexpr float MeleeConeDegrees = 35.0f;
        constexpr float MeleeConeReach = 1.5f;
        constexpr float MeleeUnderReach = 1.2f;
        constexpr float MeleeUnderDegrees = 50.0f;
        constexpr float MeleeSlack = 0.5f;
        constexpr double MeleeSeconds = 0.5;
        inline float weaponReach(uint8_t weapon) {
            int type = 0, material = 0;
            return meleeOf(weapon, type, material) ? Tomulo::Combat::weaponReach(type) : MeleeReach;
        }
        inline double weaponSeconds(uint8_t weapon) {
            int type = 0, material = 0;
            return meleeOf(weapon, type, material) ? Tomulo::Combat::weaponSeconds(type) : MeleeSeconds;
        }
        // How hard a strike throws (times the usual).
        inline float weaponThrow(uint8_t weapon) {
            int type = 0, material = 0;
            if (meleeOf(weapon, type, material)) {
                return Tomulo::Combat::weaponThrow(type);
            }
            // The fist hardly moves anyone; a shovel's flat and a pickaxe's point less than a sword, an axe a little more.
            switch (static_cast<Weapon>(weapon)) {
                case Weapon::Fist: return 0.4f;
                case Weapon::Shovel: return 0.8f;
                case Weapon::Pickaxe: return 0.9f;
                case Weapon::Axe: return 1.1f;
                default: return 1.0f;
            }
        }
        struct AttackRequestMessage {
            uint32_t target = 0;
            uint8_t weapon = 0;
            // The melee combat style (Combat::Style) the player has chosen: what the hit trains.
            uint8_t style = 0;
        };
        // Chickens are the server's and have ids of their own, from ChickenIdBase up (players' ids are small).
        constexpr uint32_t ChickenIdBase = 0x80000000u;
        constexpr uint8_t MaxChickensPerMessage = 96;
        // A player is told of the chickens this close (meters), and loots a dead one this close.
        constexpr float ChickenRange = 110.0f;
        // The far animals are told of less often, as the far players are: every second snapshot beyond AnimalNearRange or
        // past the nearest AnimalNearCount, every fourth beyond AnimalMidRange or past the nearest AnimalMidCount (a boss in
        // each). One coming into view is in the next snapshot; one going out of it is named in the snapshot's animals gone
        // list, and the client also drops one no snapshot told of for SnapshotForgetSeconds.
        constexpr float AnimalNearRange = 20.0f;
        constexpr float AnimalMidRange = 40.0f;
        constexpr size_t AnimalNearCount = 6;
        constexpr size_t AnimalMidCount = 12;
        // A player or an animal that has stood unchanged this many snapshots is in only every SnapshotIdleEvery-th one more
        // (a change is in the next snapshot at once, and so is the refresh the client needs not to forget it: under
        // SnapshotForgetSeconds).
        constexpr uint32_t SnapshotIdleTicks = 4;
        constexpr uint32_t SnapshotIdleEvery = 4;
        constexpr float LootReach = 3.5f;
        // A chicken has this much health (a hit takes weaponDamage of it).
        constexpr float ChickenHealth = 0.3f;
        constexpr float CowHealth = 1.2f;
        constexpr float DuckHealth = 0.3f;
        constexpr float FrogHealth = 0.1f;
        constexpr float SheepHealth = 0.5f;
        constexpr float WolfHealth = 0.8f;
        constexpr float HorseHealth = 1.4f;
        constexpr float UnicornHealth = 2.0f;
        constexpr float PigHealth = 0.6f;
        constexpr float CrocodileHealth = 1.5f;
        constexpr float DolphinHealth = 1.0f;
        constexpr float SharkHealth = 1.8f;
        constexpr float WhaleHealth = 6.0f;
        constexpr float OctopusHealth = 0.8f;
        // A crow is small: one good arrow (or a blow, when it is down on the ground) kills it.
        constexpr float CrowHealth = 0.15f;
        // An eagle takes about two good arrows.
        constexpr float EagleHealth = 0.6f;
        // An owl one or two.
        constexpr float OwlBirdHealth = 0.3f;
        // A koi in a pond (tagged, so nothing hurts it).
        constexpr float KoiHealth = 0.1f;
        // What a cow's ram, and a wolf's bite, takes of the player's health (0 to 1).
        constexpr float CowRamDamage = 0.2f;
        constexpr float WolfBiteDamage = 0.12f;
        // A crocodile's bite is worse.
        constexpr float CrocodileBiteDamage = 0.25f;
        // A shark's bite, a whale's tail slap (it knocks a player back, but seldom) and an octopus's grip (it pulls a player in).
        constexpr float SharkBiteDamage = 0.3f;
        constexpr float WhaleSlapDamage = 0.15f;
        constexpr float OctopusGripDamage = 0.12f;
        // The first boss (Game/boss.cpp): far more health than any animal.
        constexpr float KrikkenHealth = 40.0f;
        // The second (Game/owl.cpp): its toughness is in its health, not in its blows missing (its defenceLevel is OwlDefenceLevel):
        // a maxed player's blows land about 0.42 of themselves on it (a starforged sword, with the fighting potions, about 220 of
        // its hit points a blow; a Meteor about as much a cast), and it has about 98,000 hit points: about four minutes of a maxed
        // player's blade never off it, twice the first boss's.
        constexpr float OwlHealth = 300.0f;
        constexpr int OwlDefenceLevel = 250;
        // The chimera (it lives in the dark, under the ground): tougher than a wolf, and its bite is worse.
        constexpr float ChimeraHealth = 3.0f;
        constexpr float ChimeraBiteDamage = 0.2f;
        // The manticore, the second chimera: deeper down, tougher, and its tail stings hard.
        constexpr float ManticoreHealth = 4.5f;
        constexpr float ManticoreStingDamage = 0.3f;
        // Scylla, the third chimera, of deep water.
        constexpr float ScyllaHealth = 4.0f;
        constexpr float ScyllaBiteDamage = 0.25f;
        // The griffin, the fourth chimera, which flies.
        constexpr float GriffinHealth = 3.5f;
        constexpr float GriffinClawDamage = 0.22f;
        // The people (Game/npc.hpp): a trader has walked the wilds and fights back with a short blade; a villager does not.
        constexpr float TraderHealth = 2.5f;
        constexpr float TraderStabDamage = 0.12f;
        constexpr float VillagerHealth = 1.0f;
        namespace Species {
            constexpr uint8_t Chicken = 0;
            constexpr uint8_t Cow = 1;
            // A duck swims on lakes, ponds and rivers; a frog sits and hops at the shore.
            constexpr uint8_t Duck = 2;
            constexpr uint8_t Frog = 3;
            // The boss in the deepest room of a dungeon: antlers, a dragon's body, pig's hooves, a pony's tail, camel's
            // humps, eagle's wings, octopus tentacles round its neck and a snake's eyes.
            constexpr uint8_t Krikkenkakkelkookel = 4;
            // Animals that do not come everywhere and always (Game/chickens.hpp's habitats): they live in their own
            // hotspots of the world, by day or by night. A sheep runs from a blow; a wolf (mostly out at night) fights back
            // like a cow, and bites; a horse and the very rare unicorn gallop away, and a player can ride them (World::ride).
            constexpr uint8_t Sheep = 5;
            constexpr uint8_t Wolf = 6;
            constexpr uint8_t Horse = 7;
            constexpr uint8_t Unicorn = 8;
            // A pig roots about near the players like a chicken or a cow (no hotspots), runs squealing from a blow, and can
            // be ridden (as a cow can too).
            constexpr uint8_t Pig = 9;
            // A crocodile lives at the water's edge: it lies on the shore, wades the shallows and swims, and it goes for
            // any player that comes close, by day and by night (and for whoever hits it).
            constexpr uint8_t Crocodile = 10;
            // Life in deep water (Game/chickens.hpp's sea animals): dolphins swim in pods near the surface and flee from a
            // blow, leaping; a shark cruises with its fin out of the water, a whale (rare, only in big deep water) slaps
            // with its tail, and an octopus lurks on the bottom: those three go for players that come near the water.
            constexpr uint8_t Dolphin = 11;
            constexpr uint8_t Shark = 12;
            constexpr uint8_t Whale = 13;
            constexpr uint8_t Octopus = 14;
            // Crows fly in flocks: they wheel high over the land, come down to peck in the open now and then, and take
            // to the air again when a player comes near. An arrow can bring one down out of the sky; a blade reaches one
            // only while it is down on the ground.
            constexpr uint8_t Crow = 15;
            // An eagle is the big bird: alone or in twos it soars high in wide slow circles, hardly beating its wings, and
            // comes down seldom (and is warier of people than a crow).
            constexpr uint8_t Eagle = 16;
            // The first chimera: a lion's body, a goat's head on its back, a snake for a tail and small wings. It lives where there
            // is no light (under a roof, in caves and dungeons), at any hour, hunts players and also other animals.
            constexpr uint8_t Chimera = 17;
            // The second chimera, the manticore: a bull's body, a bearded man's face, bat wings and a scorpion's tail. It lives
            // deep under the ground (far below the surface), by itself.
            constexpr uint8_t Manticore = 18;
            // The third chimera, Scylla: a sea serpent's long body with three snarling dogs' heads and a ring of tentacles. It
            // lurks in deep water, rarely, and goes for players near the water and for dolphins and ducks.
            constexpr uint8_t Scylla = 19;
            // The fourth chimera, the griffin: an eagle's head, wings and forelegs on a lion's body. It soars over the high
            // ground (mountains), dives on players and on small animals, strikes and climbs away again.
            constexpr uint8_t Griffin = 20;
            // Then the beasts of the land (Game/beasts.hpp), from Beasts::FirstSpecies (21) on: real animals and chimeras of
            // every level, each in hotspots of its own.
            // Then the people (Game/npc.hpp): a wandering trader (it fights back) and a villager (it runs).
            constexpr uint8_t Trader = Tomulo::Npc::TraderSpecies;
            constexpr uint8_t Villager = Tomulo::Npc::VillagerSpecies;
            // The second boss, the sky raid's (Game/owl.cpp): the Majestic Owl, a great horned owl of gold and bronze 4 m tall with
            // wings 13 m across, on the roost islands (Terrain::SkyIsland::roost). After the people, so no number before it moved.
            constexpr uint8_t MajesticOwl = Villager + 1;
            // The third bird, after the crow and the eagle: an owl (a tawny one, half a meter tall), out only at night, alone, gliding
            // low over the woods and perching in the trees, where it sits out the day (Game/chickens.cpp's birds).
            constexpr uint8_t Owl = MajesticOwl + 1;
            // A koi: a fish a player caught and put back in a pond (Game/fishing.hpp's Koi, Server::releaseKoi). It swims just under
            // the water's top, is always a tagged pet of the one who let it go (saved in the world file, nothing can hurt it) and
            // takes no tag of its own and does not breed (Breeding::levelFor is 0).
            constexpr uint8_t Koi = Owl + 1;
            // Christmas's people (Game/christmas.hpp): an elf, who points the way, and Santa Claus. Nothing hurts them.
            constexpr uint8_t Elf = Koi + 1;
            constexpr uint8_t Santa = Elf + 1;
            constexpr uint8_t Count = Santa + 1;
            static_assert(Koi == Tomulo::Npc::VillagerSpecies + 3, "Chickens::koi counts the same");
            static_assert(Elf == Tomulo::Npc::ElfSpecies && Santa == Tomulo::Npc::SantaSpecies, "Npc counts the same");
            static_assert(Tomulo::Beasts::FirstSpecies == 21 && Tomulo::Beasts::FirstSpecies + Tomulo::Beasts::Count + 6 < 256, "the beasts follow the griffin, the people the beasts, the owls the people");
        }
        // The bosses: they fight by moves (Net::BossState) and are a raid's.
        inline bool isBoss(uint8_t species) { return species == Species::Krikkenkakkelkookel || species == Species::MajesticOwl; }
        inline int combatLevel(uint8_t species);
        // An animal's health as it was tuned before Hitpoints (baseHealth), and as it is: more by its level (Skills::combatScale
        // of its effective level), as the players' blows grew with theirs.
        inline float baseHealth(uint8_t species) {
            switch (species) {
                case Species::Cow: return CowHealth;
                case Species::Duck: return DuckHealth;
                case Species::Frog: return FrogHealth;
                case Species::Krikkenkakkelkookel: return KrikkenHealth;
                case Species::MajesticOwl: return OwlHealth;
                case Species::Sheep: return SheepHealth;
                case Species::Wolf: return WolfHealth;
                case Species::Horse: return HorseHealth;
                case Species::Unicorn: return UnicornHealth;
                case Species::Pig: return PigHealth;
                case Species::Crocodile: return CrocodileHealth;
                case Species::Dolphin: return DolphinHealth;
                case Species::Shark: return SharkHealth;
                case Species::Whale: return WhaleHealth;
                case Species::Octopus: return OctopusHealth;
                case Species::Crow: return CrowHealth;
                case Species::Eagle: return EagleHealth;
                case Species::Owl: return OwlBirdHealth;
                case Species::Koi: return KoiHealth;
                case Species::Chimera: return ChimeraHealth;
                case Species::Manticore: return ManticoreHealth;
                case Species::Scylla: return ScyllaHealth;
                case Species::Griffin: return GriffinHealth;
                case Species::Trader: return TraderHealth;
                case Species::Villager: return VillagerHealth;
                default: {
                    const Tomulo::Beasts::Beast* beast = Tomulo::Beasts::of(species);
                    return beast != nullptr ? beast->health : ChickenHealth;
                }
            }
        }
        inline float maxHealth(uint8_t species) {
            return baseHealth(species) * Tomulo::Skills::combatScale(Tomulo::Skills::effectiveLevel(combatLevel(species), 1));
        }
        // An animal's level, as an OSRS monster's attack and defence levels (Skills::hitShare): its blows land as tuned on a
        // player of its own Defence, harder on one below and less on one above, and a player's Attack below it lands less
        // of every blow on it. The farm animals and the birds are level 1, the boss 1000.
        inline int combatLevel(uint8_t species) {
            switch (species) {
                case Species::Cow: return 2;
                case Species::Pig: return 2;
                case Species::Horse: return 5;
                case Species::Dolphin: return 8;
                case Species::Eagle: return 10;
                case Species::Owl: return 6;
                case Species::Wolf: return 12;
                case Species::Octopus: return 15;
                case Species::Unicorn: return 18;
                case Species::Crocodile: return 20;
                case Species::Shark: return 25;
                case Species::Whale: return 30;
                case Species::Chimera: return 40;
                case Species::Griffin: return 50;
                case Species::Scylla: return 55;
                case Species::Manticore: return 65;
                case Species::Villager: return 3;
                case Species::Trader: return 20;
                // The boss is far past any player (Skills::monsterDamageFactor softens its blows past 100, and boss.cpp's
                // KrikkenStrikeShare): a fight for a group of the highest levels.
                case Species::Krikkenkakkelkookel: return 1000;
                // The sky raid's owl, twice that: a maxed player's blows land about half as much on it.
                case Species::MajesticOwl: return 2000;
                default: {
                    const Tomulo::Beasts::Beast* beast = Tomulo::Beasts::of(species);
                    return beast != nullptr ? beast->level : 1;
                }
            }
        }
        // The level a blow at an animal is aimed against (Skills::hitShare's defence): its combat level, but the owl's 250. At its
        // own 2000 a maxed player's blows landed a twentieth of themselves (a Meteor 10 to 20 of its hit points): past a few
        // hundred the share falls to nothing, and its health makes it the long fight instead (OwlHealth).
        inline int defenceLevel(uint8_t species) {
            return species == Species::MajesticOwl ? OwlDefenceLevel : combatLevel(species);
        }
        namespace ChickenState {
            constexpr uint8_t Walking = 0;
            // A chicken, a sheep, a pig or a horse running away, or a cow, a wolf or a crocodile charging.
            constexpr uint8_t Running = 1;
            constexpr uint8_t Dead = 2;
            // A bird in the air (Chickens::flying): no blade reaches it there.
            constexpr uint8_t Flying = 3;
            // Added to the state on the wire: a tagged animal (ChickenEntry::pet), one whose growth, head, tail and wings bytes
            // follow (young or a hybrid, tagged or let go again: Breeding::Tag::born, head, tail, wings), and a shiny one
            // (Tag::shiny).
            constexpr uint8_t Tagged = 0x80;
            constexpr uint8_t Shaped = 0x40;
            constexpr uint8_t Shiny = 0x20;
        }
        // What the boss is doing (its ChickenEntry::state; Walking and Dead as for the animals). Each attack has a wind-up
        // the players can see coming, then the strike.
        namespace BossState {
            constexpr uint8_t Walking = ChickenState::Walking;
            constexpr uint8_t Dead = ChickenState::Dead;
            // Curled up asleep in its lair until someone comes in; then it rears and roars (and again when enraged).
            constexpr uint8_t Asleep = 3;
            constexpr uint8_t Roar = 4;
            // Antlers: paws the floor with a hoof, head down, then charges in a straight line. Into a wall or a pillar: dazed.
            constexpr uint8_t Scrape = 5;
            constexpr uint8_t Charge = 6;
            constexpr uint8_t Dazed = 7;
            // Pig's hooves: rears up on its hind legs, then stamps a quake through the floor (jump to get over it).
            constexpr uint8_t Rear = 8;
            constexpr uint8_t Stomp = 9;
            // Octopus tentacles: they spread round its neck, then lash everyone close all around.
            constexpr uint8_t Coil = 10;
            constexpr uint8_t Lash = 11;
            // Eagle's wings: raised high, then one great beat that blows everyone in front away.
            constexpr uint8_t Spread = 12;
            constexpr uint8_t Gust = 13;
            // Snake's eyes: a stare that hurts whoever looks into them (look away).
            constexpr uint8_t Gaze = 14;
            // Enraged: crouches, flies up on its wings and crashes down where its prey stood.
            constexpr uint8_t Crouch = 15;
            constexpr uint8_t Leap = 16;
            // Pony's tail: a swish at whoever is behind it.
            constexpr uint8_t Swish = 17;
            constexpr uint8_t Last = 17;
        }
        struct ChickenEntry {
            uint32_t id = 0;
            uint8_t species = Species::Chicken;
            glm::dvec3 position = glm::dvec3(0.0);
            // Degrees, the way the chicken faces (as Transform's yaw).
            float yaw = 0.0f;
            uint8_t state = ChickenState::Walking;
            // How much of its full health is left: 0 to 255.
            uint8_t health = 255;
            // Tagged with a wooden tag (Game/breeding.hpp; its name comes in a PetName), and how far it has grown (0 newborn to
            // 255 grown; a young one let go keeps growing).
            bool pet = false;
            uint8_t growth = 255;
            // A hybrid's head's, tail's and wings' kinds (Breeding::Tag: NoHead for its own, the head's, its own), and whether
            // it is shiny.
            uint8_t head = 255;
            uint8_t tail = 255;
            uint8_t wings = 255;
            bool shiny = false;
            // One of the people (Species::Trader, Villager): who it is.
            Tomulo::Npc::Person person;
            // (The client's, not sent: the server time, seconds, of the snapshot that last told of it. The far ones are not in
            // every snapshot.)
            double toldAt = 0.0;
        };
        // ---- Delta snapshots: another player or an animal as a snapshot tells of it, in the wire's steps (positions in
        // SnapshotUnit steps in the world, angles in 256ths of a turn). The server tells of each as its change from what a
        // snapshot the client has (it says which: InputMessage::snapshotAck) told of it, the whole of it only when there is
        // none in the last SnapshotBaseTicks; the client keeps what the snapshots told (SnapshotHistory) for that. A
        // walking player costs a few bytes, one standing still two. ----
        constexpr double SnapshotUnit = 0.05;
        constexpr uint32_t SnapshotBaseTicks = 32;
        struct PlayerWire {
            uint32_t id = 0;
            int32_t x = 0, y = 0, z = 0;
            uint8_t yaw = 0;
            // EntityState::Crouched ...
            uint8_t flags = 0;
            // The rest (as EntityState has them; pitch and roll in 256ths of a turn).
            uint32_t armour = 0;
            uint16_t held = 0;
            uint16_t jewellery = 0;
            uint8_t shield = 0;
            uint8_t mount = 0;
            uint8_t mountHead = 255;
            uint8_t mountTail = 255;
            uint8_t mountWings = 255;
            bool mountShiny = false;
            uint8_t boatWood = 0;
            uint8_t helm = 0;
            uint8_t hull = 255;
            uint8_t pitch = 0;
            uint8_t roll = 0;
            glm::vec3 scale = glm::vec3(1.0f);
            // The server's, not sent: the same as long as the rest is (0 for none of it; sameRest).
            uint32_t restStamp = 0;
        };
        // What the server keeps of a player as told, to tell the next change from: the rest only as its stamp (half the
        // size: with a thousand in each client's view, what the clients have was most of the snapshots' memory traffic).
        struct PlayerBase {
            uint32_t id = 0;
            int32_t x = 0, y = 0, z = 0;
            uint8_t yaw = 0;
            uint8_t flags = 0;
            uint32_t restStamp = 0;
        };
        PlayerBase baseOf(const PlayerWire& wire);
        // The rest the same (armour, held, mount ... scale).
        bool sameRest(const PlayerWire& a, const PlayerWire& b);
        struct AnimalWire {
            uint32_t id = 0;
            int32_t x = 0, y = 0, z = 0;
            uint8_t yaw = 0;
            uint8_t species = 0;
            // ChickenState (or BossState) with ChickenState::Tagged, Shaped and Shiny.
            uint8_t state = 0;
            uint8_t health = 255;
            uint8_t growth = 255;
            uint8_t head = 255;
            uint8_t tail = 255;
            uint8_t wings = 255;
            Tomulo::Npc::Person person;
        };
        PlayerWire wireOf(const EntityState& state);
        EntityState entityOf(const PlayerWire& wire);
        AnimalWire wireOf(const ChickenEntry& chicken);
        ChickenEntry entryOf(const AnimalWire& wire);
        // entities[0] is the receiver's own player, exact. The others' positions are within SnapshotUnit, their angles
        // within 1.4 degrees, and inputAck, verticalSpeed and push are 0 (only the own player's are sent).
        struct SnapshotMessage {
            uint32_t tick = 0;
            std::vector<EntityState> entities;
            // The players in the previous snapshot's view that are out of it now.
            std::vector<uint32_t> gone;
            std::vector<ChickenEntry> chickens;
            // The same for the animals (ids from ChickenIdBase up).
            std::vector<uint32_t> chickensGone;
            // The others and the animals as the wire has them, by id: the server's to encode (entities then holds only the
            // receiver's own player), and what decode read (for SnapshotHistory). For encode, what the client has of each
            // (null: nothing: sent whole) and the tick of the snapshot that told it that, and the newest snapshot the client
            // said it has (0: none).
            std::vector<PlayerWire> players;
            std::vector<const PlayerBase*> playerBases;
            std::vector<uint32_t> playerBaseTicks;
            std::vector<AnimalWire> animals;
            std::vector<const AnimalWire*> animalBases;
            std::vector<uint32_t> animalBaseTicks;
            uint32_t baseTick = 0;
            // (decode) Told as a change from a snapshot the client does not have (left out; the client then does not ack it).
            uint32_t missingBases = 0;
            // The receiver's own player stands where its client claimed for inputAck (MoveClaim), or where the base snapshot
            // had it: its position is left out (the client has it).
            bool ownAsClaimed = false;
            bool ownAsBase = false;
        };
        // The client's: what the last snapshots told of the others, the animals and its own player (by tick,
        // SnapshotBaseTicks and more), and the inputs it sent lately with where it claimed each took it.
        class SnapshotHistory {
            public:
                static constexpr uint32_t Slots = 2 * SnapshotBaseTicks;
                const PlayerWire* player(uint32_t tick, uint32_t id) const;
                const AnimalWire* animal(uint32_t tick, uint32_t id) const;
                const glm::dvec3* own(uint32_t tick) const;
                // (Both by id.)
                void store(uint32_t tick, const std::vector<PlayerWire>& players, const std::vector<AnimalWire>& animals, const glm::dvec3& own);
                uint32_t newestTick() const { return newest; }
                // An input sent (claim: where it took the player, or null).
                void sent(uint32_t sequence, const glm::dvec3* claim);
                const glm::dvec3* claim(uint32_t sequence) const;
                uint32_t newestSequence() const { return newestSent; }
            private:
                struct Slot {
                    uint32_t tick = 0;
                    std::vector<PlayerWire> players;
                    std::vector<AnimalWire> animals;
                    glm::dvec3 own = glm::dvec3(0.0);
                };
                std::array<Slot, Slots> slots;
                uint32_t newest = 0;
                struct Claim {
                    uint32_t sequence = 0;
                    bool claimed = false;
                    glm::dvec3 position = glm::dvec3(0.0);
                };
                std::array<Claim, 128> claims;
                uint32_t newestSent = 0;
        };
        struct LootRequestMessage {
            uint32_t target = 0;
        };
        struct CraftRequestMessage {
            Tomulo::Crafting::Grid cells{};
        };
        struct StorageRequestMessage {
            static constexpr uint8_t Open = 1;
            static constexpr uint8_t Close = 2;
            static constexpr uint8_t Move = 3;
            uint8_t action = Open;
            uint32_t chest = 0;
            bool toChest = false;
            Tomulo::Terrain::ItemKind kind = 0;
            uint32_t items = 0;
        };
        struct StorageMessage {
            uint32_t chest = 0;
            Tomulo::Terrain::Inventory contents;
        };
        struct DoorMessage {
            uint32_t door = 0;
            bool open = false;
        };
        struct SignMessage {
            uint32_t sign = 0;
            std::string text;
        };
        struct SculptRequestMessage {
            static constexpr uint8_t Carve = 0;
            static constexpr uint8_t Add = 1;
            // The whole block with the material, layer by layer from the table's top (Sculpt::fillBox); filled, empty and
            // radius are not used.
            static constexpr uint8_t Fill = 2;
            // Carves the whole block, all of it back to the bag (or nothing, when it does not fit); filled, empty, radius
            // and material are not used.
            static constexpr uint8_t Clear = 3;
            // The surface cells under the brush take the material (their old one back to the bag: Sculpt::Paint).
            static constexpr uint8_t Paint = 4;
            // Cells sticking out under the brush are carved, pits filled (Sculpt::Smooth); material is not used.
            static constexpr uint8_t Smooth = 5;
            // Undoes this player's last stroke at the table (the server keeps a few, Server::SculptUndoDepth), paid for
            // and given back like any stroke; only the table is used.
            static constexpr uint8_t Undo = 6;
            static constexpr uint16_t NoCell = 0xFFFF;
            uint32_t table = 0;
            uint8_t action = Carve;
            uint16_t filled = NoCell;
            uint16_t empty = NoCell;
            uint8_t radius = 1;
            uint8_t material = Tomulo::Terrain::Soil;
            // The brush's Sculpt::Shape and mirroring (Sculpt::MirrorX, MirrorZ).
            uint8_t shape = 0;
            uint8_t mirror = 0;
            // table 0: a new statue's block put down on the ground here (its base's middle, turned groundYaw degrees round
            // the vertical), and the stroke (Add or Fill only) made on it at once (Sculpt::FreeChiselLevel).
            glm::dvec3 ground = glm::dvec3(0.0);
            float groundYaw = 0.0f;
        };
        struct SculptMessage {
            uint32_t table = 0;
            bool whole = false;
            std::vector<std::pair<uint16_t, uint8_t>> runs;
            std::vector<std::pair<uint16_t, uint8_t>> changes;
        };
        struct SculptConfigMessage {
            uint32_t table = 0;
            uint8_t slot = 0;
            uint8_t behavior = 0;
        };
        struct SculptUseMessage {
            uint32_t table = 0;
        };
        struct SculptStateMessage {
            uint32_t table = 0;
            Tomulo::Sculpt::State state;
        };
        struct StatuePackMessage {
            uint32_t table = 0;
        };
        struct StatuesMessage {
            uint16_t count = 0;
        };
        struct StatueInfoMessage {
            // Where it is: in our bag, in the chest we have open, or in our trade partner's offer.
            static constexpr uint8_t InBag = 0;
            static constexpr uint8_t InChest = 1;
            static constexpr uint8_t InPartnerOffer = 2;
            // place ClearAll: forget every sculpture of that source (the full list follows).
            static constexpr uint8_t ClearAll = 255;
            uint8_t source = InBag;
            uint8_t place = 0;
            bool present = false;
            std::string name;
            uint8_t behaviors[2] = {0, 0};
            std::vector<std::pair<uint16_t, uint8_t>> runs;
            bool blueprint = false;
        };
        struct DismantleMessage {
            uint32_t machine = 0;
            uint16_t kind = 0;
        };
        // client -> server: the date of birth (YYYYMMDD) of an account that has none yet (made before it was asked). Once:
        // the server refuses a second one (only an admin changes it, /birth). The answer is a new ParcelOffer (walletAge).
        struct BirthDateMessage {
            // YYYYMMDD, sealed to the server's key on this connection (Net/sealed.hpp).
            std::string sealed;
        };
        struct CloneMessage {
            uint32_t machine = 0;
            uint8_t place = 0;
        };
        struct StatueNameMessage {
            uint8_t place = 0;
            std::string name;
        };
        // An admin's /continuum publish, with every beast as a Continuum record and its model (Client/continuummobs.hpp).
        struct ContinuumBeastsMessage {
            // At most this many (there are 126 beasts), each at most Continuum::MaxMobRecord and MaxMobGlb when checked.
            static constexpr size_t MaxBeasts = 255;
            struct Beast {
                std::string id;
                std::string record;
                std::string glb;
            };
            std::vector<Beast> beasts;
        };
        // The foes of the /continuum run on that have pictures of their own (Continuum::Look): the pictures, and which foe
        // (an animal id in the snapshots) wears which, how tall. Sent to every player when a wave comes; empty when the run
        // ends. The client draws those animals as their picture, a flat figure of voxels (Client/chickenview.cpp).
        struct ContinuumLooksMessage {
            static constexpr size_t MaxLooks = 32, MaxFoes = 1024;
            static constexpr int MaxSide = 40;
            struct Look {
                // What it is called ("Raider"), shown over it instead of its animal's name.
                std::string name;
                uint8_t width = 0, height = 0;
                // width x height RGBA, a row at a time from the top; alpha 0 or 255.
                std::string rgba;
            };
            struct Foe {
                uint32_t animal = 0;
                uint8_t look = 0;
                // Its height, decimetres.
                uint8_t tall = 12;
            };
            std::vector<Look> looks;
            std::vector<Foe> foes;
        };
        struct FishMessage {
            // Client: cast the float onto the water at point (Game/fishing.hpp) with the rod of tier kind (Fishing::rodTier),
            // or reel in. Server: the float is out and a
            // fish bites in seconds; a fish of kind (0 roach, 1 carp, 2 pike) was caught; the hook came back empty.
            static constexpr uint8_t Cast = 0;
            static constexpr uint8_t Reel = 1;
            static constexpr uint8_t Caught = 2;
            static constexpr uint8_t Missed = 3;
            // Server: a fish of kind is on the hook, the fight is on (Fishing::Fight). Client: it is landed (the fight won);
            // a Reel while one is hooked lets it go (the line snapped, or it shook the hook).
            static constexpr uint8_t Hooked = 4;
            static constexpr uint8_t Land = 5;
            // Client: put the koi in hand (kind Koi) back into the water at point; the server makes it a pet there (Server::releaseKoi).
            static constexpr uint8_t Release = 6;
            // Why a Missed: reeled in before the bite, after the fish let go, no room in the bag, or nothing was cast.
            static constexpr uint8_t TooEarly = 0;
            static constexpr uint8_t TooLate = 1;
            static constexpr uint8_t BagFull = 2;
            static constexpr uint8_t NoCast = 3;
            static constexpr uint8_t Lost = 4;
            uint8_t action = Cast;
            glm::dvec3 point = glm::dvec3(0.0);
            float seconds = 0.0f;
            uint8_t kind = 0;
        };
        // Notice boards (Game/notices.hpp).
        struct NoticeRequestMessage {
            static constexpr uint8_t Open = 0;
            static constexpr uint8_t Close = 1;
            static constexpr uint8_t Post = 2;
            static constexpr uint8_t Fill = 3;
            static constexpr uint8_t Cancel = 4;
            static constexpr uint8_t Collect = 5;
            // A written note: pin one (text), or take one down (notice; its writer or the board's owner).
            static constexpr uint8_t Write = 6;
            static constexpr uint8_t Remove = 7;
            uint8_t action = Open;
            uint32_t board = 0;
            uint32_t notice = 0;
            Tomulo::Terrain::ItemKind wantKind = 0;
            uint32_t wantCount = 0;
            Tomulo::Terrain::ItemKind payKind = 0;
            uint32_t payCount = 0;
            std::string text;
        };
        // Market stalls (Game/market.hpp).
        struct MarketRequestMessage {
            static constexpr uint8_t Open = 1;
            static constexpr uint8_t Close = 2;
            // Puts a lot up (kind, count, price), out of the owner's bag.
            static constexpr uint8_t List = 3;
            // The owner takes a lot back.
            static constexpr uint8_t TakeBack = 4;
            // Asks to buy a lot at this price.
            static constexpr uint8_t Buy = 5;
            uint8_t action = Open;
            uint32_t stall = 0;
            uint32_t lot = 0;
            Tomulo::Terrain::ItemKind kind = 0;
            uint32_t count = 0;
            uint64_t price = 0;
        };
        struct MarketMessage {
            uint32_t stall = 0;
            std::string owner;
            std::string payTo;
            std::vector<Tomulo::Market::Lot> lots;
        };
        struct MarketSoldMessage {
            Tomulo::Terrain::ItemKind kind = 0;
            uint32_t count = 0;
            std::string buyer;
            uint64_t price = 0;
        };
        struct NoticesMessage {
            // 0: the board we had open is closed (gone, or out of reach).
            uint32_t board = 0;
            std::vector<Tomulo::Notices::Notice> notices;
        };
        struct DestroyMessage {
            Tomulo::Terrain::ItemKind kind = 0;
            uint32_t items = 0;
        };
        struct DropMessage {
            Tomulo::Terrain::ItemKind kind = 0;
            uint32_t items = 0;
        };
        struct PickUpMessage {
            uint32_t object = 0;
        };
        // Flames in one message at most (added and gone each, burnt squares too; more go in the next).
        constexpr uint16_t MaxFireEntries = 2000;
        struct FireMessage {
            struct Added {
                uint32_t id = 0;
                uint8_t fuel = 0;
                glm::dvec3 at = glm::dvec3(0.0);
                float height = 1.0f;
                float radius = 1.0f;
                // How long it has left, for a client it was never told the end of (out of its areas by then).
                float seconds = 0.0f;
                // A piece: Fire::Flame's.
                glm::vec3 size = glm::vec3(0.0f);
                glm::vec3 rotation = glm::vec3(0.0f);
            };
            struct Gone {
                uint32_t id = 0;
                // Put out (steam and a hiss), not burnt out.
                bool doused = false;
            };
            struct Burnt {
                int32_t x = 0;
                int32_t z = 0;
                uint16_t seconds = 0;
            };
            uint32_t area = 0;
            std::vector<Added> added;
            std::vector<Gone> gone;
            std::vector<Burnt> burnt;
        };
        // Set alight what is at the point, with a torch from the bag (or, between servers, already checked on the sender).
        struct IgniteMessage {
            glm::dvec3 point = glm::dvec3(0.0);
        };
        // Throw a bucket of water at the fire at the point.
        struct DouseMessage {
            glm::dvec3 point = glm::dvec3(0.0);
        };
        struct CookMessage {
            static constexpr uint8_t Start = 0;
            static constexpr uint8_t Cooking = 1;
            static constexpr uint8_t Done = 2;
            static constexpr uint8_t Cancelled = 3;
            // Client -> server only: take our own piece off the fire on purpose.
            static constexpr uint8_t Stop = 4;
            // Server -> client: the piece burned (Cooking::burnChance); it is gone.
            static constexpr uint8_t Burned = 5;
            uint8_t state = Start;
            // The campfire (placed object id), the player cooking, and the raw piece on the fire (Terrain::lootItem).
            uint32_t fire = 0;
            uint32_t cook = 0;
            Tomulo::Terrain::ItemKind kind = 0;
            // Cooking: how long until it is done.
            float seconds = 0.0f;
        };
        struct EatMessage {
            Tomulo::Terrain::ItemKind kind = 0;
        };
        // The uncut gem to cut (Terrain::lootItem of a Gems::uncutLoot).
        struct CutGemMessage {
            Tomulo::Terrain::ItemKind kind = 0;
        };
        // One skill's total xp (Game/skills.hpp): sent for every skill right after Welcome, and again whenever one
        // changes. The client works the level out of the xp itself (Skills::levelForXp); the server never sends it.
        // A potion's effect (Game/herblore.hpp) started (seconds left) or ended (0). Only the server times effects.
        struct PotionMessage {
            uint8_t potion = 0;
            // The levels a boost adds, an effect's tier, or the hit points a healing potion gave back (up to the whole 990).
            uint16_t boost = 0;
            float seconds = 0.0f;
        };
        struct HerbPickMessage {
            int32_t cellX = 0;
            int32_t cellZ = 0;
        };
        constexpr uint16_t MaxHerbPlants = 4000;
        struct HerbPlantsMessage {
            struct Entry {
                int32_t cellX = 0;
                int32_t cellZ = 0;
                uint32_t seconds = 0;
            };
            std::vector<Entry> plants;
        };
        struct FarmPlantMessage {
            uint16_t kind = 0;
            int32_t xMm = 0;
            int32_t zMm = 0;
        };
        constexpr uint16_t MaxFarmEntries = 2000;
        struct FarmMessage {
            enum What : uint8_t { Seed = 0, Tree = 1, Herb = 2, Gone = 3 };
            struct Entry {
                uint8_t what = Seed;
                // Farming's seed number (Game/farming.hpp).
                uint8_t seed = 0;
                int32_t xMm = 0;
                int32_t zMm = 0;
                int32_t groundMm = 0;
                uint16_t waterLiters = 0;
                uint32_t seconds = 0;
            };
            std::vector<Entry> entries;
        };
        // Talking to one of the people (Game/npc.hpp): a wandering trader or a villager, by its animal id.
        struct NpcRequestMessage {
            static constexpr uint8_t Open = 0;
            static constexpr uint8_t Close = 1;
            static constexpr uint8_t Trade = 2;
            uint8_t action = Open;
            uint32_t person = 0;
            // Which of its deals (Trade; Npc::deal's slot).
            uint8_t offer = 0;
        };
        // Its answer. Afraid: it is fighting or running from someone, and trades with nobody now. Christmas's (Game/christmas.hpp),
        // answering Open: an elf points the way (Pointed: x, z, and whether that is Santa or the next elf); Santa gives his
        // presents (Gifted: the Santa hat and gift of giftCount), or has given them this December already (GiftedBefore), or
        // the bag has no room for them (BagFull).
        struct NpcMessage {
            static constexpr uint8_t Opened = 0;
            static constexpr uint8_t Traded = 1;
            static constexpr uint8_t NeedItems = 2;
            static constexpr uint8_t BagFull = 3;
            static constexpr uint8_t TooFar = 4;
            static constexpr uint8_t Afraid = 5;
            static constexpr uint8_t Pointed = 6;
            static constexpr uint8_t Gifted = 7;
            static constexpr uint8_t GiftedBefore = 8;
            static constexpr uint8_t Last = GiftedBefore;
            uint8_t event = Opened;
            uint32_t person = 0;
            uint8_t offer = 0;
            double x = 0.0;
            double z = 0.0;
            bool toSanta = false;
            uint16_t gift = 0;
            uint32_t giftCount = 0;
        };
        struct ExperienceMessage {
            uint8_t skill = 0;
            uint32_t xp = 0;
        };
        // Quests (Game/quests.hpp): the trader's offer asked for (Offer: answered with a QuestOffer), taken, or skipped (a new
        // one is offered); a taken quest let go, or the one tracked.
        struct QuestRequestMessage {
            static constexpr uint8_t Offer = 0;
            static constexpr uint8_t Accept = 1;
            static constexpr uint8_t Skip = 2;
            static constexpr uint8_t Abandon = 3;
            static constexpr uint8_t Track = 4;
            uint8_t action = Offer;
            uint32_t person = 0;
            uint32_t quest = 0;
        };
        struct QuestsMessage {
            uint32_t tracked = 0;
            std::vector<Tomulo::Quests::Quest> quests;
        };
        struct QuestOfferMessage {
            uint32_t person = 0;
            bool has = false;
            uint8_t skips = 0;
            Tomulo::Quests::Quest quest;
        };
        struct SeatMessage {
            // With this bit, object is a player rowing a boat: get in as its passenger.
            static constexpr uint32_t RowerBit = 1u << 31;
            // With RowerBit and this bit, object is an animal to get on (its id | MountBit: Chickens::rideable). Animal ids are
            // ChickenIdBase (RowerBit) plus less than 2^30, players' ids are small: neither has this bit.
            static constexpr uint32_t MountBit = 1u << 30;
            // The placed object (a bench, a stool or a bed), 0 to get up.
            uint32_t object = 0;
        };
        struct SwingMessage {
            uint32_t id = 0;
        };
        // ChatRequest (client to server) and Chat (server to client) share this; id and name are the server's to fill.
        struct ChatMessage {
            uint32_t id = 0;
            std::string name;
            std::string text;
        };
        // A wooden tag put on an animal with its name (MessageType::PetTag, owner unused), or what a tagged one is called and
        // whose it is (MessageType::PetName).
        struct PetTagMessage {
            uint32_t animal = 0;
            std::string name;
            std::string owner;
        };
        // What a player's hand shows: Items::Kind in bits 0 to 3; above them a sword's metal + 1, a bow's draw (steps, bits 4
        // to 6) and its tier (Combat::bowTier, bits 8 to 11), a fishing rod's tier (Fishing::rodTier, bits 8 to 11), or a
        // bucket's iron (bit 4) and what it holds (bits 5 and 6).
        // Sent as a var, so what fits in seven bits takes a byte.
        struct HeldMessage {
            uint32_t id = 0;
            uint16_t kind = 0;
        };
        struct KillsMessage {
            uint32_t id = 0;
            uint16_t kills = 0;
            // The player this one just killed (0: the count only changed, e.g. it died).
            uint32_t victim = 0;
        };
        struct CombatLevelMessage {
            uint32_t id = 0;
            uint8_t level = 0;
        };
        struct VitalsMessage {
            uint8_t breath = 255;
            uint8_t health = 255;
            uint8_t event = 0;
            // For Sorcery's spells (Game/sorcery.hpp).
            uint8_t mana = 255;
            // The Hitpoints level, which sets the whole health (Skills::maxHitpoints); health is a share of it.
            uint8_t maxHitpoints = 10;
        };

        class Writer {
            public:
                void u8(uint8_t value);
                void u16(uint16_t value);
                void u32(uint32_t value);
                void u64(uint64_t value);
                // Unsigned, 7 bits a byte (1 byte below 128, 2 below 16384).
                void var(uint32_t value);
                void var64(uint64_t value);
                // Signed as a var: 0, -1, 1, -2, 2 ... take 0, 1, 2, 3, 4 ...
                void zigzag(int32_t value);
                void f32(float value);
                void f64(double value);
                void str(const std::string& value);
                // Any length (the length a var first).
                void text(const std::string& value);
                // Bytes as they are (fixed length fields: hashes, keys, signatures).
                void raw(const uint8_t* bytes, size_t count);
                void vec3(const glm::vec3& value);
                // A place in the world: 3 x f64.
                void dvec3(const glm::dvec3& value);
                void transform(const Tomulo::Transform& value);
                const std::vector<uint8_t>& data() const;
                // The bytes, moved out (the writer is empty after): a message is not copied on its way out.
                std::vector<uint8_t> take() { return std::move(bytes); }
                void reserve(size_t count) { bytes.reserve(count); }
            private:
                std::vector<uint8_t> bytes;
        };

        // Reads from a received packet. Reading past the end sets a failure flag and returns
        // zeros, so decoders check ok() once at the end.
        class Reader {
            public:
                Reader(const uint8_t* data, size_t size);
                uint8_t u8();
                uint16_t u16();
                uint32_t u32();
                uint64_t u64();
                uint32_t var();
                uint64_t var64();
                int32_t zigzag();
                // Bytes not read yet (a count bigger than this cannot be: every entry takes at least one).
                size_t left() const;
                float f32();
                double f64();
                std::string str();
                std::string text();
                // count bytes as they are; false (and zeros) past the end.
                bool raw(uint8_t* bytes, size_t count);
                glm::vec3 vec3();
                glm::dvec3 dvec3();
                Tomulo::Transform transform();
                bool ok() const;
                bool atEnd() const;
            private:
                const uint8_t* data;
                size_t size;
                size_t position = 0;
                bool failed = false;
                bool take(size_t count);
        };

        // The body of a player as a snapshot has it (flags, what it wears, holds and rides, its angles: exact as f32, or in
        // 65536ths of a turn), for other messages about players (the servers of a cluster, Server/cluster.hpp).
        void writeBody(Writer& w, const EntityState& state, bool exact);
        void readBody(Reader& r, EntityState& state, bool exact);
        std::vector<uint8_t> encode(const HelloMessage& message);
        std::vector<uint8_t> encode(const WelcomeMessage& message);
        std::vector<uint8_t> encode(const SpawnMessage& message);
        std::vector<uint8_t> encode(const DespawnMessage& message);
        std::vector<uint8_t> encode(const InputMessage& message);
        std::vector<uint8_t> encode(const SnapshotMessage& message);
        std::vector<uint8_t> encode(const ObjectAddMessage& message);
        std::vector<uint8_t> encode(const ObjectRemoveMessage& message);
        std::vector<uint8_t> encode(const PlaceRequestMessage& message);
        std::vector<uint8_t> encode(const RemoveRequestMessage& message);
        std::vector<uint8_t> encode(const RejectedMessage& message);
        std::vector<uint8_t> encode(const TerrainRequestMessage& message);
        std::vector<uint8_t> encode(const TerrainEditMessage& message);
        // A TerrainEdit with only water (running water) as WaterFlow; decoded back as kind Flow, material Water.
        std::vector<uint8_t> encodeWaterFlow(const TerrainEditMessage& message);
        std::vector<uint8_t> encode(const AreaSyncMessage& message);
        std::vector<uint8_t> encode(const InventoryMessage& message);
        std::vector<uint8_t> encode(const TreeFelledMessage& message);
        std::vector<uint8_t> encode(const ChopRequestMessage& message);
        std::vector<uint8_t> encode(const VitalsMessage& message);
        std::vector<uint8_t> encode(const WeatherMessage& message);
        std::vector<uint8_t> encode(const StormMessage& message);
        std::vector<uint8_t> encode(const SeasonMessage& message);
        std::vector<uint8_t> encode(const LightningMessage& message);
        std::vector<uint8_t> encode(const LookRequestMessage& message);
        std::vector<uint8_t> encode(const AppearanceMessage& message);
        std::vector<uint8_t> encode(const TradeRequestMessage& message);
        std::vector<uint8_t> encode(const TradeStateMessage& message);
        std::vector<uint8_t> encode(const AttackRequestMessage& message);
        std::vector<uint8_t> encode(const KillsMessage& message);
        std::vector<uint8_t> encode(const CombatLevelMessage& message);
        std::vector<uint8_t> encode(const HeldMessage& message);
        std::vector<uint8_t> encode(const SwingMessage& message);
        std::vector<uint8_t> encode(const LootRequestMessage& message);
        std::vector<uint8_t> encode(const CraftRequestMessage& message);
        std::vector<uint8_t> encode(const StorageRequestMessage& message);
        std::vector<uint8_t> encode(const StorageMessage& message);
        std::vector<uint8_t> encode(const DoorMessage& message);
        std::vector<uint8_t> encode(const SignMessage& message);
        std::vector<uint8_t> encode(const SeatMessage& message);
        std::vector<uint8_t> encode(const DestroyMessage& message);
        std::vector<uint8_t> encode(const DropMessage& message);
        std::vector<uint8_t> encode(const PickUpMessage& message);
        std::vector<uint8_t> encode(const FireMessage& message);
        std::vector<uint8_t> encode(const IgniteMessage& message);
        std::vector<uint8_t> encode(const DouseMessage& message);
        std::vector<uint8_t> encode(const CookMessage& message);
        std::vector<uint8_t> encode(const EatMessage& message);
        std::vector<uint8_t> encode(const CutGemMessage& message);
        std::vector<uint8_t> encode(const ExperienceMessage& message);
        std::vector<uint8_t> encode(const PotionMessage& message);
        std::vector<uint8_t> encode(const HerbPickMessage& message);
        std::vector<uint8_t> encode(const HerbPlantsMessage& message);
        std::vector<uint8_t> encode(const FarmPlantMessage& message);
        std::vector<uint8_t> encode(const FarmMessage& message);
        std::vector<uint8_t> encode(const NpcRequestMessage& message);
        std::vector<uint8_t> encode(const NpcMessage& message);
        std::vector<uint8_t> encode(const QuestRequestMessage& message);
        std::vector<uint8_t> encode(const QuestsMessage& message);
        std::vector<uint8_t> encode(const QuestOfferMessage& message);
        std::vector<uint8_t> encode(const FishMessage& message);
        std::vector<uint8_t> encode(const NoticeRequestMessage& message);
        std::vector<uint8_t> encode(const NoticesMessage& message);
        std::vector<uint8_t> encode(const MarketRequestMessage& message);
        std::vector<uint8_t> encode(const MarketMessage& message);
        std::vector<uint8_t> encode(const MarketSoldMessage& message);
        std::vector<uint8_t> encode(const SkillRequestMessage& message);
        std::vector<uint8_t> encode(const SkillMessage& message);
        std::vector<uint8_t> encode(const EquipMessage& message);
        std::vector<uint8_t> encode(const ShootRequestMessage& message);
        std::vector<uint8_t> encode(const CastRequestMessage& message);
        std::vector<uint8_t> encode(const HitSplatMessage& message);
        std::vector<uint8_t> encode(const SpellEffectMessage& message);
        std::vector<uint8_t> encode(const ArrowMessage& message);
        std::vector<uint8_t> encode(const CannonRequestMessage& message);
        std::vector<uint8_t> encode(const ShipPlaceMessage& message);
        std::vector<uint8_t> encode(const HullMessage& message);
        std::vector<uint8_t> encode(const ShipPiecesMessage& message);
        std::vector<uint8_t> encode(const StatueInfoMessage& message);
        std::vector<uint8_t> encode(const StatueNameMessage& message);
        std::vector<uint8_t> encode(const ContinuumBeastsMessage& message);
        std::vector<uint8_t> encode(const ContinuumLooksMessage& message);
        std::vector<uint8_t> encode(const StatuePackMessage& message);
        std::vector<uint8_t> encode(const CloneMessage& message);
        std::vector<uint8_t> encode(const DismantleMessage& message);
        std::vector<uint8_t> encode(const BirthDateMessage& message);
        std::vector<uint8_t> encode(const StatuesMessage& message);
        std::vector<uint8_t> encode(const SculptConfigMessage& message);
        std::vector<uint8_t> encode(const SculptUseMessage& message);
        std::vector<uint8_t> encode(const SculptStateMessage& message);
        std::vector<uint8_t> encode(const SculptRequestMessage& message);
        std::vector<uint8_t> encode(const SculptMessage& message);
        // Both chat types use ChatMessage; the type says which one is built or expected.
        std::vector<uint8_t> encode(const ChatMessage& message, MessageType type);
        std::vector<uint8_t> encode(const PetTagMessage& message, MessageType type);

        // Each decode reads the type byte too and fails on the wrong type, truncated or
        // trailing data, or values that make no sense (e.g. non-finite floats).
        bool decode(const uint8_t* data, size_t size, HelloMessage& message);
        bool decode(const uint8_t* data, size_t size, WelcomeMessage& message);
        bool decode(const uint8_t* data, size_t size, SpawnMessage& message);
        bool decode(const uint8_t* data, size_t size, DespawnMessage& message);
        // (The sequence and the ack go as their low bits: taken as the nearest to the server's newest sequence of that client
        // and its tick.)
        bool decode(const uint8_t* data, size_t size, InputMessage& message, uint32_t sequenceNear = 0, uint32_t tickNear = 0);
        // The others and the animals told as changes are read from history's (without it, or what it lacks, they are left out
        // and counted in missingBases).
        bool decode(const uint8_t* data, size_t size, SnapshotMessage& message, const SnapshotHistory* history = nullptr);
        bool decode(const uint8_t* data, size_t size, ObjectAddMessage& message);
        bool decode(const uint8_t* data, size_t size, ObjectRemoveMessage& message);
        bool decode(const uint8_t* data, size_t size, PlaceRequestMessage& message);
        bool decode(const uint8_t* data, size_t size, RemoveRequestMessage& message);
        bool decode(const uint8_t* data, size_t size, RejectedMessage& message);
        bool decode(const uint8_t* data, size_t size, TerrainRequestMessage& message);
        bool decode(const uint8_t* data, size_t size, TerrainEditMessage& message);
        bool decodeWaterFlow(const uint8_t* data, size_t size, TerrainEditMessage& message);
        bool decode(const uint8_t* data, size_t size, AreaSyncMessage& message);
        bool decode(const uint8_t* data, size_t size, InventoryMessage& message);
        bool decode(const uint8_t* data, size_t size, TreeFelledMessage& message);
        bool decode(const uint8_t* data, size_t size, ChopRequestMessage& message);
        bool decode(const uint8_t* data, size_t size, VitalsMessage& message);
        bool decode(const uint8_t* data, size_t size, WeatherMessage& message);
        bool decode(const uint8_t* data, size_t size, StormMessage& message);
        bool decode(const uint8_t* data, size_t size, SeasonMessage& message);
        bool decode(const uint8_t* data, size_t size, LightningMessage& message);
        bool decode(const uint8_t* data, size_t size, LookRequestMessage& message);
        bool decode(const uint8_t* data, size_t size, AppearanceMessage& message);
        bool decode(const uint8_t* data, size_t size, TradeRequestMessage& message);
        bool decode(const uint8_t* data, size_t size, TradeStateMessage& message);
        bool decode(const uint8_t* data, size_t size, AttackRequestMessage& message);
        bool decode(const uint8_t* data, size_t size, KillsMessage& message);
        bool decode(const uint8_t* data, size_t size, CombatLevelMessage& message);
        bool decode(const uint8_t* data, size_t size, HeldMessage& message);
        bool decode(const uint8_t* data, size_t size, SwingMessage& message);
        bool decode(const uint8_t* data, size_t size, LootRequestMessage& message);
        bool decode(const uint8_t* data, size_t size, CraftRequestMessage& message);
        bool decode(const uint8_t* data, size_t size, StorageRequestMessage& message);
        bool decode(const uint8_t* data, size_t size, StorageMessage& message);
        bool decode(const uint8_t* data, size_t size, DoorMessage& message);
        bool decode(const uint8_t* data, size_t size, SignMessage& message);
        bool decode(const uint8_t* data, size_t size, SeatMessage& message);
        bool decode(const uint8_t* data, size_t size, DestroyMessage& message);
        bool decode(const uint8_t* data, size_t size, DropMessage& message);
        bool decode(const uint8_t* data, size_t size, PickUpMessage& message);
        bool decode(const uint8_t* data, size_t size, FireMessage& message);
        bool decode(const uint8_t* data, size_t size, IgniteMessage& message);
        bool decode(const uint8_t* data, size_t size, DouseMessage& message);
        bool decode(const uint8_t* data, size_t size, CookMessage& message);
        bool decode(const uint8_t* data, size_t size, EatMessage& message);
        bool decode(const uint8_t* data, size_t size, CutGemMessage& message);
        bool decode(const uint8_t* data, size_t size, ExperienceMessage& message);
        bool decode(const uint8_t* data, size_t size, PotionMessage& message);
        bool decode(const uint8_t* data, size_t size, HerbPickMessage& message);
        bool decode(const uint8_t* data, size_t size, HerbPlantsMessage& message);
        bool decode(const uint8_t* data, size_t size, FarmPlantMessage& message);
        bool decode(const uint8_t* data, size_t size, FarmMessage& message);
        bool decode(const uint8_t* data, size_t size, NpcRequestMessage& message);
        bool decode(const uint8_t* data, size_t size, NpcMessage& message);
        bool decode(const uint8_t* data, size_t size, QuestRequestMessage& message);
        bool decode(const uint8_t* data, size_t size, QuestsMessage& message);
        bool decode(const uint8_t* data, size_t size, QuestOfferMessage& message);
        bool decode(const uint8_t* data, size_t size, FishMessage& message);
        bool decode(const uint8_t* data, size_t size, NoticeRequestMessage& message);
        bool decode(const uint8_t* data, size_t size, NoticesMessage& message);
        bool decode(const uint8_t* data, size_t size, MarketRequestMessage& message);
        bool decode(const uint8_t* data, size_t size, MarketMessage& message);
        bool decode(const uint8_t* data, size_t size, MarketSoldMessage& message);
        bool decode(const uint8_t* data, size_t size, SkillRequestMessage& message);
        bool decode(const uint8_t* data, size_t size, SkillMessage& message);
        bool decode(const uint8_t* data, size_t size, EquipMessage& message);
        bool decode(const uint8_t* data, size_t size, ShootRequestMessage& message);
        bool decode(const uint8_t* data, size_t size, CastRequestMessage& message);
        bool decode(const uint8_t* data, size_t size, HitSplatMessage& message);
        bool decode(const uint8_t* data, size_t size, SpellEffectMessage& message);
        bool decode(const uint8_t* data, size_t size, ArrowMessage& message);
        bool decode(const uint8_t* data, size_t size, CannonRequestMessage& message);
        bool decode(const uint8_t* data, size_t size, ShipPlaceMessage& message);
        bool decode(const uint8_t* data, size_t size, HullMessage& message);
        bool decode(const uint8_t* data, size_t size, ShipPiecesMessage& message);
        bool decode(const uint8_t* data, size_t size, StatueInfoMessage& message);
        bool decode(const uint8_t* data, size_t size, StatueNameMessage& message);
        bool decode(const uint8_t* data, size_t size, ContinuumBeastsMessage& message);
        bool decode(const uint8_t* data, size_t size, ContinuumLooksMessage& message);
        bool decode(const uint8_t* data, size_t size, StatuePackMessage& message);
        bool decode(const uint8_t* data, size_t size, CloneMessage& message);
        bool decode(const uint8_t* data, size_t size, DismantleMessage& message);
        bool decode(const uint8_t* data, size_t size, BirthDateMessage& message);
        bool decode(const uint8_t* data, size_t size, StatuesMessage& message);
        bool decode(const uint8_t* data, size_t size, SculptConfigMessage& message);
        bool decode(const uint8_t* data, size_t size, SculptUseMessage& message);
        bool decode(const uint8_t* data, size_t size, SculptStateMessage& message);
        bool decode(const uint8_t* data, size_t size, SculptRequestMessage& message);
        bool decode(const uint8_t* data, size_t size, SculptMessage& message);
        bool decode(const uint8_t* data, size_t size, ChatMessage& message, MessageType type);
        bool decode(const uint8_t* data, size_t size, PetTagMessage& message, MessageType type);

        // Type byte of a packet, or 0 for an empty packet.
        std::vector<uint8_t> encodeKeyRequest();
        std::vector<uint8_t> encode(const ResetPasswordMessage& message);
        bool decode(const uint8_t* data, size_t size, ResetPasswordMessage& message);
        std::vector<uint8_t> encode(const ResetResultMessage& message);
        bool decode(const uint8_t* data, size_t size, ResetResultMessage& message);
        std::vector<uint8_t> encode(const ServerVersionMessage& message);
        bool decode(const uint8_t* data, size_t size, ServerVersionMessage& message);
        std::vector<uint8_t> encode(const WhisperMessage& message);
        bool decode(const uint8_t* data, size_t size, WhisperMessage& message);
        std::vector<uint8_t> encode(const FriendsMessage& message);
        bool decode(const uint8_t* data, size_t size, FriendsMessage& message);
        std::vector<uint8_t> encode(const ServerKeyMessage& message);
        bool decode(const uint8_t* data, size_t size, ServerKeyMessage& message);
        uint8_t peekType(const uint8_t* data, size_t size);
        // Printable ASCII and the Latin-1 letters Å Ä Ö å ä ö (one byte each), at most MaxChatLength characters, no spaces at the ends; empty if nothing is left.
        std::string sanitizeChat(const std::string& text);
        // Printable ASCII only, at most MaxNameLength characters, "player" if nothing is left.
        std::string sanitizeName(const std::string& name);
        // "host:port" or "host" (DefaultPort). Returns false on a malformed port.
        bool parseHostPort(const std::string& text, std::string& host, uint16_t& port);

        // Reference counted enet_initialize / enet_deinitialize.
        void initialize();
        void shutdown();
    }
}
