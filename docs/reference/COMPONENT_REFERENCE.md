# Component reference

**Generated** by `gws docs` from the authorable component registry — do not edit by hand.

Every component below self-registers with one `make_authorable<T>("Name")` line, which is what
gives it inspector UI, `.gameplay` sidecar persistence and replication at the same time. This page is
derived from that same registration, so it cannot describe a component the engine does not have,
and it cannot miss one the engine does.

**64 components** are registered.

## Contents

- [Health](#health)
- [Ability State](#ability-state)
- [Attributes](#attributes)
- [Tags](#tags)
- [Trigger Volume](#trigger-volume)
- [Trigger Actor](#trigger-actor)
- [Contact Events](#contact-events)
- [Mover](#mover)
- [Joint](#joint)
- [Camera Area](#camera-area)
- [State Machine](#state-machine)
- [Combat Actor](#combat-actor)
- [Hit Parts](#hit-parts)
- [Derived Stats](#derived-stats)
- [Regeneration](#regeneration)
- [Progression](#progression)
- [Skill Tree](#skill-tree)
- [Unlocked Skills](#unlocked-skills)
- [Inventory](#inventory)
- [Equipment](#equipment)
- [Vendor](#vendor)
- [Crafting Station](#crafting-station)
- [Harvest Node](#harvest-node)
- [Quest Log](#quest-log)
- [Quest Giver](#quest-giver)
- [Interactable](#interactable)
- [Pickup](#pickup)
- [Faction](#faction)
- [Aggro](#aggro)
- [Spawner](#spawner)
- [Save Id](#save-id)
- [World Flags](#world-flags)
- [Weapon](#weapon)
- [Movement](#movement)
- [Move Animation](#move-animation)
- [Camera Rig](#camera-rig)
- [Ability Bar](#ability-bar)
- [Melee Fighter](#melee-fighter)
- [Perks](#perks)
- [Weapon Loadout](#weapon-loadout)
- [Mortal](#mortal)
- [World Map](#world-map)
- [Map Marker](#map-marker)
- [Game HUD](#game-hud)
- [Vehicle](#vehicle)
- [Race Progress](#race-progress)
- [Race Gate](#race-gate)
- [Talker](#talker)
- [Building](#building)
- [Extractor](#extractor)
- [Machine](#machine)
- [Generator](#generator)
- [Conveyor](#conveyor)
- [Storage](#storage)
- [Guild Member](#guild-member)
- [Needs](#needs)
- [Sanity](#sanity)
- [Flashlight](#flashlight)
- [Light Source](#light-source)
- [Fear Source](#fear-source)
- [Vision Cone](#vision-cone)
- [Awareness](#awareness)
- [Stealth](#stealth)
- [Hearing](#hearing)

---

## Health

`schizo::ecs::Health` — 12 bytes, alignment 4, version 1

| field | type | offset | size |
|---|---|---|---|
| `current` | float | 0 | 4 |
| `max` | float | 4 | 4 |
| `regen` | float | 8 | 4 |

## Ability State

`schizo::ecs::AbilityState` — 16 bytes, alignment 4, version 1

| field | type | offset | size |
|---|---|---|---|
| `ability` | int | 0 | 4 |
| `cooldown` | float | 4 | 4 |
| `charges` | unsigned | 8 | 4 |
| `flags` | unsigned | 12 | 4 |

## Attributes

`schizo::ecs::AttributeSet` — 24 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Tags

`schizo::ecs::GameplayTags` — 24 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Trigger Volume

`schizo::ecs::TriggerVolume` — 128 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Trigger Actor

`schizo::ecs::TriggerActor` — 1 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Contact Events

`schizo::ecs::ContactEvents` — 4 bytes, alignment 4, version 1

| field | type | offset | size |
|---|---|---|---|
| `least_speed` | float | 0 | 4 |

## Mover

`schizo::ecs::Mover` — 256 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Joint

`schizo::ecs::ObjectJoint` — 168 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Camera Area

`schizo::ecs::CameraArea` — 104 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## State Machine

`schizo::ecs::StateMachine` — 120 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Combat Actor

`schizo::ecs::CombatActor` — 168 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Hit Parts

`schizo::ecs::HitParts` — 112 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Derived Stats

`schizo::ecs::DerivedStats` — 24 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Regeneration

`schizo::ecs::Regeneration` — 24 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Progression

`schizo::ecs::Progression` — 56 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Skill Tree

`schizo::ecs::SkillTree` — 56 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Unlocked Skills

`schizo::ecs::UnlockedSkills` — 24 bytes

_Set by the running game: the editor shows it, but does not offer it._

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Inventory

`schizo::ecs::Inventory` — 32 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Equipment

`schizo::ecs::Equipment` — 104 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Vendor

`schizo::ecs::Vendor` — 96 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Crafting Station

`schizo::ecs::CraftingStation` — 32 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Harvest Node

`schizo::ecs::HarvestNode` — 56 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Quest Log

`schizo::ecs::QuestLog` — 72 bytes

_Set by the running game: the editor shows it, but does not offer it._

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Quest Giver

`schizo::ecs::QuestGiver` — 32 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Interactable

`schizo::ecs::Interactable` — 72 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Pickup

`schizo::ecs::Pickup` — 64 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Faction

`schizo::ecs::Faction` — 32 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Aggro

`schizo::ecs::Aggro` — 40 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Spawner

`schizo::ecs::Spawner` — 64 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Save Id

`schizo::ecs::SaveId` — 8 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## World Flags

`schizo::ecs::WorldFlags` — 24 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Weapon

`schizo::ecs::WeaponState` — 112 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Movement

`schizo::ecs::Movement` — 292 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Move Animation

`schizo::ecs::MoveAnimation` — 44 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Camera Rig

`schizo::ecs::CameraRig` — 60 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Ability Bar

`schizo::ecs::AbilityBar` — 192 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Melee Fighter

`schizo::ecs::MeleeFighter` — 328 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Perks

`schizo::ecs::Perks` — 128 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Weapon Loadout

`schizo::ecs::WeaponLoadout` — 40 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Mortal

`schizo::ecs::Mortal` — 144 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## World Map

`schizo::ecs::WorldMap` — 56 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Map Marker

`schizo::ecs::MapMarker` — 88 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Game HUD

`schizo::ecs::GameHud` — 8 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Vehicle

`schizo::ecs::Vehicle` — 80 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Race Progress

`schizo::ecs::RaceProgress` — 80 bytes

_Set by the running game: the editor shows it, but does not offer it._

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Race Gate

`schizo::ecs::RaceGate` — 40 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Talker

`schizo::ecs::Talker` — 32 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Building

`schizo::ecs::Building` — 40 bytes

_Set by the running game: the editor shows it, but does not offer it._

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Extractor

`schizo::ecs::Extractor` — 40 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Machine

`schizo::ecs::Machine` — 48 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Generator

`schizo::ecs::Generator` — 4 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Conveyor

`schizo::ecs::Conveyor` — 64 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Storage

`schizo::ecs::Storage` — 4 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Guild Member

`schizo::ecs::GuildMember` — 40 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Needs

`schizo::ecs::Needs` — 24 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Sanity

`schizo::ecs::Sanity` — 20 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Flashlight

`schizo::ecs::Flashlight` — 20 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Light Source

`schizo::ecs::LightSource` — 4 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Fear Source

`schizo::ecs::FearSource` — 8 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Vision Cone

`schizo::ecs::VisionCone` — 8 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Awareness

`schizo::ecs::Awareness` — 20 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Stealth

`schizo::ecs::Stealth` — 4 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

## Hearing

`schizo::ecs::Hearing` — 4 bytes

_Custom serialization._ Holds dynamic contents rather than a fixed set of reflected fields,
so its layout is defined by its own serializer. Field-level documentation for these needs
reflection support for containers.

---

_3 components document their fields through reflection; 61 use custom serialization._
