# Vehicles and races

Anything with a collider can be driven, and a race is a file and some gates in the scene. No
script is needed.

1. **New > Gameplay > Vehicle** in the Asset Browser: how fast it is, how it turns.
2. Give an object a **Vehicle** component and pick the file. It needs a **Collider**, as a box
   round the body, and its front is its blue arrow (+Z). A mesh collider works as well.
3. Play, walk up to it and use it.

## A vehicle

```
vehicle hatchback
  name Hatchback
  speed 45
  accelerates 16
  brakes 25
  turns 100
  boost 1.6
  seat 0.4 0.3 0.1
  closed
  camera 7
end
```

| Line | What it says |
|---|---|
| `speed`, `backwards` | top speed, in metres a second |
| `accelerates`, `brakes`, `rolls_out` | how fast it gets faster and slower |
| `turns` | degrees a second; below 5 m/s less |
| `boost`, `boost_accelerates` | top speed times so much, and more acceleration, while the player boosts. `boost 1`: it has none |
| `boost_lasts`, `boost_fills` | seconds from full to empty, and back |
| `seat`, `door` | where the driver sits and gets out, from the middle of the vehicle: to its left, up, forward |
| `closed` | for a car with a roof: who sits in it is not drawn |
| `camera`, `camera_height` | metres behind and above |

The files lie in `assets/gameplay/vehicles/`.

## Driving

| Key | Action in the controls | |
|---|---|---|
| W, S, or a stick | `move_forward`, `move_back` | faster, slower and backwards |
| A, D | `move_left`, `move_right` | steer |
| Space | `jump` | brakes |
| Shift | `sprint` | boost |
| E | `interact` | gets out |

- The camera turns along, and comes back behind the vehicle when nobody has turned it for a
  moment.
- It stands on the ground with four corners, drives up slopes and steps that are lower than
  half of it, and falls where there is nothing under it.
- Walls stop it, or turn it along them. `vehicle.crash` tells how hard it hit. What the physics
  moves is pushed out of the way.
- Weapons and tools rest while driving. Who dies falls out of the seat.

This is a car as games of this kind have it, without springs, tyres and gears.

## A race

```
race_track harbour
  name Round the Harbour
  laps 3
end
```

The files lie in `assets/gameplay/tracks/`. Where it goes, objects with a **Race Gate** say:
the track, a number for the order, and a radius. Gate 1 is start and finish.

**Driving through gate 1 begins the race.** From then on the next gate glows, the clock runs,
and at the end there is the time. The best lap and the best race of a player are kept with the
saved game.

## The screens

`ui/vehicle_hud.ui` and `ui/race_hud.ui` of a project take the place of the engine's.

| Source | What it is |
|---|---|
| `{vehicle.speed}` | km/h |
| `{vehicle.boost}`, `{vehicle.name}`, `{vehicle.keys}` | what is left of it in percent, the vehicle, the keys |
| `{race.name}`, `{race.lap}`, `{race.time}`, `{race.lap_time}` | the race, "2 / 3", the clock |
| `{race.best}`, `{race.record}` | the player's best lap and best race on this track |
| `{race.rank}` | "1 / 4", when several are in it |
| `{race.state}` | the time, once it is over |

`vehicle.speed` and `vehicle.boost` can fill a `bar`.

## Nodes and script functions

| Node | Python, C++ | |
|---|---|---|
| Drive Vehicle | `drive` | the pedals, for something that drives itself. It counts for a quarter of a second, so call it every frame |
| Enter Vehicle | `enter_vehicle` | sits down; without a vehicle: gets out |
| Get Vehicle Speed | `vehicle_speed` | m/s |
| Start Race | `start_race` | as gate 1 does; without a track: gives up |
| Get Race | `race_state` | whether it runs, lap, next gate, time |

Events: `vehicle.entered`, `vehicle.left`, `vehicle.crash`, `race.start`, `race.checkpoint`,
`race.lap` (value: seconds), `race.finish` (value: seconds), `race.stop`. A quest can count them.
A C++ script asks `get_setting("engine.vehicles")` first.

## In an online game

The host moves all vehicles and keeps the races; a guest sends what they do with the pedals, so
steering answers after the way to the host and back.

## Where it is

`engine/core/ecs/gameplay_vehicles.h` (the file types, how it answers to the pedals, races),
`editor/src/play_vehicles.cpp` (ground, walls, seat, camera, the next gate),
`ScenePlaybackManager::SetSeat`. Checked by `gameplay_check` and `vehiclemove_check`.
