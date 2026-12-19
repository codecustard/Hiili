# Continuum

[← Docs](README.md)

Continuum is an open standard for games that load each other's worlds. A world, an object or a fight is written down as one **record**: a small JSON file every game can read, then draw its own way. Hiili writes records of its own world, its statues and its beasts, and builds and fights records made by other games.

This page says, for each `/continuum` command, what data goes where and in what form. Nothing here involves a wallet, a key or a payment.

## The short version

| Command | Who | Reads | Makes | Goes to |
| --- | --- | --- | --- | --- |
| `/continuum world` | anyone | nothing | nothing | tells you where Hiili's world record is |
| `/continuum publish` | admin | every item kind, every statue standing in the world, the beasts your game makes and sends | a **world** record, **gallery** records, a **thing** record per statue, a `.glb` and `.vox` per statue, a **thing** record and a `.glb` per beast | `continuum/world/` on the server, and Walrus testnet |
| `/continuum pond` | admin | the test pond built into the game | Hiili pieces, statues, a dug pond with koi | the world, north of you |
| `/continuum load <source>` | admin | another game's world record (and its chunks and models) | Hiili pieces and statues | the world, north of you |
| `/continuum run <source>` | admin | another game's **encounter** (or **run**) record | waves of Hiili animals | around you, for the fight |
| `/continuum roll [table] [seed]` | admin | the world last built | a roll, told in chat | nowhere (practice) |
| `/continuum ponds` | admin | the ponds built | a line on their water | chat |
| `/continuum clear` | admin | what the commands above built | nothing | takes it all down, puts the ground back |
| `hiili_continuummobs <folder>` | anyone with the code | the beasts' stats and looks | a **thing** record and a `.glb` per beast | files in that folder (`continuum/mobs/` for a server whose beasts no game sends) |

## What a record looks like

Every record has the same envelope, whatever it holds:

| Field | What it is | In Hiili's records |
| --- | --- | --- |
| `schema` | always `continuum.content/0` | |
| `game` | which game made it | `hiili` |
| `kind` | what it holds: `world`, `thing`, `encounter`, `run`, ... | `world` or `thing` |
| `id` | its name within the game | `hiili`, `hiili#gallery-1`, `statue-3`, `mob-dire-wolf` |
| `name` | for people | `Hiili`, the statue's name, the beast's name |
| `origin` | who made it, and what it was made from | `author`: a statue's owner as a handle like `p-32b7ac0c36be` (see [Privacy](#privacy)); `supersedes`: the version before |
| `published` | when (UTC) | |
| `license` | what others may do with it | `CC0-1.0`: anyone may reuse and remix it |
| `assets` | the files it uses: name → where | `sculptures/statue-3.glb` → a Walrus blob id once stored |
| `body` | the content, by kind | |

Inside a body, every object is a **thing** with two words: `is` (exactly what it is, in the game's own words, like `hiili/sculpture`) and `like` (the closest of a few shared words every game knows, like `structure`, `creature`, `ground`, `water`). A game that doesn't know `hiili/sculpture` still knows `structure`.

## /continuum publish

Writes Hiili's whole world as records, and stores them on Walrus testnet.

**Reads from the game:** every item kind a bag can hold (875 of them), and every statue standing in the world: its cells, name, behaviours and owner. Nothing about players beyond a statue's owner (as a handle).

**Reads from your game:** the beasts. The server has no textures and doesn't draw, so typed in the game, `/continuum publish` makes every beast's record and model there (as [the mobs tool](#the-mobs-tool) does) and sends them to the server with the command, about 4.5 MB. Nothing to export or copy: any admin on any server updates everything with one `/continuum publish`.

The server checks each beast before it keeps any: its id must be one of its beasts, its record exactly the one it makes itself from the height and palette the record names (so every number is the server's: a game of another version, or a changed one, is refused), and its model a glTF binary of at most 256 KB. If one fails, the admin is told why and nothing is published. If they pass, they replace what was in the server's `continuum/mobs/` (a beast that is gone is published no more), and the update starts. A player who isn't an admin is told where the world is, as `/continuum world` does.

**Reads from the server's folder:** the beasts kept in `continuum/mobs/` (each `mob-<name>/record.json` and `mob.glb`): the ones an admin's game sent last. A `/continuum publish` that brings none (the server's own updates with `--continuum-update-minutes`, a probe's chat) publishes those. Without a game, [the mobs tool](#the-mobs-tool) writes the same folder, from the repository's root, with the server's folder (`server-data/` by default) as the target:

```
build-server/hiili_continuummobs server-data/continuum/mobs
```

Without that folder, no beasts are published (and ones published before are taken out of `continuum/world/mobs/`).

**Makes:**

| Record | Kind | Holds | File |
| --- | --- | --- | --- |
| The world | `world`, id `hiili` | An entrance, item halls (each item kind a thing: `is` `hiili/clay`, `like` `ground`, its colour) and the gallery's hall. Names its gallery chunks | `continuum/world/world.json` (about 300 KB) |
| A gallery | `world` chunk, id `hiili#gallery-1`, ... | Up to 32 statues each, as things with their models | `continuum/world/chunks/gallery-1.json` |
| A statue | `thing`, id `statue-<uid>` | One statue on its own, credited to its owner | `continuum/world/things/statue-3.json` |
| A statue's shape | files | `statue-<uid>.glb` (a 3D model, metres) and `statue-<uid>.vox` (the 32 × 32 × 32 cells, MagicaVoxel) | `continuum/world/sculptures/` |
| A beast | `thing`, id `mob-<name>` | One beast, as the admin's game (or [the mobs tool](#the-mobs-tool)) made it, checked again; `published` and `origin.supersedes` set as for a statue | `continuum/world/mobs/mob-dire-wolf/record.json` and `mob.glb` |

The beasts are records of their own: the world record doesn't name them. A feed over `continuum/world/` (Continuum's `write-feed`) lists them with the world, its galleries and the statues.

A statue's record, trimmed (a 1 m block of clay):

```json
{
  "schema": "continuum.content/0",
  "game": "hiili",
  "kind": "thing",
  "id": "statue-3",
  "name": "Sculpture",
  "origin": { "author": "p-32b7ac0c36be", "parent": null, "game": "hiili" },
  "published": "2026-12-10T00:10:27Z",
  "license": "CC0-1.0",
  "assets": {
    "sculptures/statue-3.glb": "sculptures/statue-3.glb",
    "sculptures/statue-3.vox": "sculptures/statue-3.vox"
  },
  "body": {
    "thing": {
      "is": "hiili/sculpture",
      "like": "structure",
      "name": "Sculpture",
      "description": "Sculpture, a sculpture carved by a player in Hiili out of clay, 100 cm tall, ...",
      "components": {
        "model": { "glb": "sculptures/statue-3.glb", "vox": "sculptures/statue-3.vox", "cell_m": 0.03125, "up": "z" },
        "size": { "value": 100, "unit": "cm" },
        "hiili/sculpture": { "grid": 32, "materials": [{ "name": "clay", "cells": 32768, "color": "#e5b695" }], "behaviors": [] }
      }
    }
  }
}
```

Before storing, `assets` point at the files by name. Once stored, each points at its Walrus blob instead.

An item kind in the world record, as one line:

```json
{ "id": "item-soil", "is": "hiili/soil", "like": "ground", "name": "Soil", "hints": { "palette": ["#bfa486"] }, "components": { "holdable": {}, "hiili/item": { "kind": 1, "hall": "materials" } } }
```

**Goes to:**

| Where | What | How long |
| --- | --- | --- |
| `continuum/world/` in the server's folder | every file above, plus `state.json` (what was stored, so the same file isn't stored twice) and `latest.txt` (the newest world's blob id) | until you delete it |
| Walrus testnet, through its public publisher (`--continuum-publisher`, default `https://walrus-testnet-publisher.nodes.guru`) | the same files, each a blob with an id | 53 epochs, about 53 days. An update re-stores anything older than 40 days. Testnet may be reset, so treat it as a demo |

Each update stores only what changed: a beast's model once, and its record again only when what it says changed. A new version of a record names the one before in `origin.supersedes`. `--continuum-publisher off` writes the files and stores nothing. The server publishes nothing by itself unless `--continuum-update-minutes N` is given.

**How to look at it:** `/continuum world` gives the world's `walrus:<blob id>` and a direct link to the raw JSON. To see it drawn, put that reference in Continuum's record page:

`https://codecustard.github.io/continuum/hub/record.html?ref=walrus:<blob id>`

The page checks the record, shows its places and things, draws a statue's 3D model, and lists the license and versions. A file you haven't stored yet can be dropped on the same page.

**What another game does with it:** it loads `walrus:<blob id>` and shows the entrance, the halls and the gallery its own way: a Godot game can draw a statue's `.glb` as is, a voxel game can rebuild it cell for cell from the `.vox`, a 2D game draws a "structure" sprite. It can also take one statue's own record and keep or remix it, credited to the handle in `origin.author`.

## /continuum world

Anyone may ask. It reads nothing and makes nothing: it tells the newest stored world's `walrus:<blob id>`, when it was published, and the raw link (`https://aggregator.walrus-testnet.walrus.space/v1/blobs/<blob id>`). If nothing is stored, it says so.

## /continuum pond and /continuum load

Builds another game's world in Hiili, just north of you.

**Reads:** a world record, from one of:

| Source | Where it comes from |
| --- | --- |
| `pond` | the test pond, a world made by the game Suikoi, built into Hiili (`tools/continuum/worlds/pond.world.json`) |
| `walrus:<blob id>` | Walrus testnet, with the chunks it names and its things' models |
| `hiili` | this server's own newest stored world |
| `<name>` | `continuum/<name>.world.json` in the server's folder (a-z, 0-9 and `-`) |

The record is checked first (Continuum's rules, size caps) and refused if it fails.

**Makes, in the world:** each of the record's places becomes a plot laid out round you, with its exits as paths and doors. Each thing becomes:

| The thing has | Hiili builds |
| --- | --- |
| a Hiili piece for its words (a bench, a sign, a lantern) | that piece |
| its own model (`.glb` or `.vox`) | the model as statues, voxelized in its colours, up to 4 m |
| only words (a koi, a well, a straw hat) | a shape carved from its words |
| nothing Hiili can name | a plinth with something in its colours |

Water becomes a dug pond deep enough to fish, with its creatures in it. Signs get the record's text. Nothing is written to a file and nothing is stored.

**How to look at it:** walk to it. `/continuum ponds` tells how deep its water stands. To see the record itself, open its `walrus:` reference on the record page above.

**What another game does with it:** nothing. This is Hiili reading, not writing. The other game's record stays where it was.

## /continuum run

Fights another game's fight in Hiili, round you, wave by wave, the boss last.

**Reads:** an `encounter` (or a `run`) record, from `walrus:<blob id>` or `continuum/<name>.run.json`. Each wave lists creatures with a count, an `is`, a `like` and a name. Trimmed:

```json
{
  "kind": "encounter",
  "id": "sugar-vs-ants",
  "name": "Sugar vs. Ants",
  "body": {
    "waves": [
      { "name": "30 raiders", "creatures": [{ "is": "eoc/sva-raider", "like": "creature", "name": "Raider", "count": 30 }] },
      { "name": "100 sugar ants", "creatures": [{ "is": "eoc/sva-sugarant", "like": "creature", "name": "Sugar ant", "count": 100 }] }
    ]
  }
}
```

**Makes:** each creature becomes the Hiili animal closest to its name, then its `is`, then its `like` (a stand-in when none fits, a big one for a boss). A wave too big is scaled down. The game's own numbers (health, speed) are read but not used, and listed for the admin. `/continuum run next` sends a wave off, `/continuum run stop` ends it.

A foe with a picture of its own (a run's `body.file.foes[].art`, a path in the record's `assets`: a Walrus blob id, or for `continuum/<name>.run.json` a file next to it) is drawn as that picture: a flat figure of voxels, at most 40 on a side, that walks and falls as its animal does, with its own name over it. PNG and JPG are read; a WebP isn't (those foes stay their animal). The pictures go to every player with each wave (message `ContinuumLooks`) and are dropped when the run ends. A run's foes are matched to an animal by their name in `body.file.foes[]` ("Komodo dragon"), not their id.

**Goes to:** nowhere. Nothing is written or stored.

## /continuum roll

`/continuum roll [table] [seed]` rolls one of the last-built world's tables the way Continuum defines it, so every game gets the same answer for the same table and seed. Practice only: nothing is given or kept.

## /continuum clear

Takes down everything `/continuum pond`, `load` and `run` built (pieces, statues, koi, the fight) and puts the ground back. Hiili's own published files are not touched.

## The mobs tool

`hiili_continuummobs <folder> [beast name]` (built with the server; run from the repository's root or the build folder) writes each beast as a record that another game can show or use as an enemy. It doesn't touch a server and stores nothing. The game makes exactly the same files (`src/Client/continuummobs.cpp`) for `/continuum publish`, so a server needs the tool only when no admin publishes from the game.

**Reads:** each beast's stats (`src/Game/beasts.hpp`) and the boxes the client draws it with (`src/Client/animallooks.hpp`), each box in its texture's average colour.

**Makes,** for each beast, `<folder>/mob-<name>/record.json` and `mob.glb`. A record, trimmed:

```json
{
  "game": "hiili",
  "kind": "thing",
  "id": "mob-dire-wolf",
  "name": "Dire wolf",
  "license": "CC0-1.0",
  "assets": { "mob.glb": "mob.glb" },
  "body": {
    "thing": {
      "is": "hiili/mob",
      "like": "creature",
      "verbs": ["look", "fight"],
      "description": "A beast of Hiili's land, level 33, aggressive, 116 cm tall.",
      "components": {
        "model": { "glb": "mob.glb" },
        "size": { "value": 116, "unit": "cm" },
        "hiili/mob": { "level": 33, "health": 2.61, "damage": 0.164, "temper": "aggressive", "walk_mps": 0.9, "run_mps": 6.0, "herd": [2, 4], "land": "any",
                       "drops": [{ "item": "raw meat", "low": 1, "high": 2, "percent": 100 }] }
      }
    }
  }
}
```

**Goes to:** the folder you give, only. Exported to the server's `continuum/mobs/`, a `/continuum publish` that brings no beasts of its own stores them on Walrus with the world (see [/continuum publish](#continuum-publish)).

**How to look at it:** drop `record.json` on the record page. The `.glb` opens in any glTF viewer.

**What another game does with it:** shows a creature from `like` (and the model, if it draws glTF), and can read `hiili/mob` for its own enemy numbers. A fight made of several is an `encounter`, as `/continuum run` reads.

Not included yet: bosses, the animals before the beasts (chickens, wolves, koi...), animation, and the necks and other shaped parts (boxes only).

## Privacy

- A statue's author is written as `p-` and 12 hex digits: a keyed hash of the owner's name with the server's own secret. The name itself never goes in a record, because records are public and stay.
- Records hold no positions of players, no bags, no chat.
- Everything is `CC0-1.0`: once stored, anyone may copy it.

## See also

- [Sculpting](playing/sculpting.md): making the statues that get published
- [Running a server](server/running-a-server.md): starting a server (the `--continuum-publisher` and `--continuum-update-minutes` options are described above)
- Continuum's own docs: [start here](https://github.com/codecustard/continuum/blob/main/docs/start.md)
