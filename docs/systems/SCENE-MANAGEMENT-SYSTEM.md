# Scene Management System

## Overview

The Scene Management System provides a complete solution for organizing, updating, and querying game objects (entities) in a 3D world. It includes hierarchical transforms, component-based architecture, and spatial partitioning for efficient spatial queries.

## Architecture

### Core Components

```
Scene
  ├── Entity A
  │   ├── Transform (position, rotation, scale)
  │   ├── MeshRenderer (component)
  │   ├── RigidBody (component)
  │   └── Child Entity A1
  │       ├── Transform
  │       └── Light (component)
  │
  └── Entity B
      ├── Transform
      ├── Camera (component)
      └── AudioListener (component)

Spatial Partitioning (Octree)
  └── Accelerates spatial queries (AABB, Sphere)
```

### Transform Hierarchy

Entities have **local transforms** (relative to parent) and **world transforms** (absolute in world space):

```cpp
Entity root{"Root"};
Entity child{"Child"};

child.SetParent(root.shared_from_this());
child.GetTransform()->SetLocalPosition({1, 0, 0});

// World position = parent world + local offset
auto world_pos = child.GetTransform()->GetWorldPosition();
```

## Core Classes

### 1. Transform

3D transform with position, rotation, and scale:

```cpp
class Transform {
    // Local (relative to parent)
    void SetLocalPosition(const glm::vec3& position);
    void SetLocalRotation(const glm::quat& rotation);
    void SetLocalScale(const glm::vec3& scale);
    
    // World (absolute)
    glm::vec3 GetWorldPosition() const;
    glm::quat GetWorldRotation() const;
    glm::vec3 GetWorldScale() const;
    
    // Matrices
    glm::mat4 GetLocalMatrix() const;
    glm::mat4 GetWorldMatrix() const;
    
    // Direction vectors
    glm::vec3 GetForward() const;    // -Z axis
    glm::vec3 GetRight() const;      // +X axis
    glm::vec3 GetUp() const;         // +Y axis
    
    // Hierarchy
    void SetParent(Transform* parent);
    
    // Utilities
    void Translate(const glm::vec3& translation);
    void Rotate(const glm::vec3& axis, float angle);
    void LookAt(const glm::vec3& target, const glm::vec3& up);
};
```

### 2. Component

Base class for all entity behaviors:

```cpp
class Component {
    virtual void OnAttach() {}      // When added to entity
    virtual void OnDetach() {}      // When removed from entity
    virtual void OnEnable() {}      // When entity becomes active
    virtual void OnDisable() {}     // When entity becomes inactive
    virtual void OnFixedUpdate(float dt) {}  // Physics timestep
    virtual void OnUpdate(float dt) {}       // Variable timestep
    virtual void OnLateUpdate(float dt) {}   // Late phase
    
    class Entity* GetEntity() const;
};
```

Example custom component:

```cpp
class MyComponent : public Component {
public:
    void OnUpdate(float delta_time) override {
        auto entity = GetEntity();
        auto transform = entity->GetTransform();
        transform->Rotate({0, 1, 0}, 45.0f * delta_time);
    }
};
```

### 3. Entity

Game object with transform, components, and hierarchy:

```cpp
class Entity {
    // Identification
    uint32_t GetId() const;             // counted anew in each run of the program
    uint64_t GetPermanentId() const;    // the one in the scene file; 0 until it is saved
    const std::string& GetName() const;
    const std::string& GetTag() const;
    
    // Transform
    Transform* GetTransform();
    
    // Hierarchy
    bool SetParent(std::shared_ptr<Entity> parent);   // false: it is below this one already
    void AddChild(std::shared_ptr<Entity> child);
    const std::vector<std::shared_ptr<Entity>>& GetChildren() const;
    std::shared_ptr<Entity> FindChild(const std::string& name);
    
    // Components
    template<typename T, typename... Args>
    std::shared_ptr<T> AddComponent(Args&&... args);
    
    template<typename T>
    std::shared_ptr<T> GetComponent();
    
    template<typename T>
    std::vector<std::shared_ptr<T>> GetComponents();
    
    void RemoveComponent(std::shared_ptr<Component> component);
    
    // Lifecycle
    bool IsActive() const;               // its own switch
    void SetActive(bool active);
    bool IsActiveInHierarchy() const;    // its own and those of everything above it
    
    void Destroy();
};
```

### 4. Scene

Manages all entities with update coordination and spatial queries:

```cpp
class Scene {
    // Creation
    static std::shared_ptr<Scene> Create(const SceneConfig& config);
    
    // Entity management
    std::shared_ptr<Entity> CreateEntity(const std::string& name);
    void AddEntity(std::shared_ptr<Entity> entity);
    void RemoveEntity(std::shared_ptr<Entity> entity);   // with everything below it
    Removed RemoveEntities(const std::vector<std::shared_ptr<Entity>>& entities);
    void PutBack(const Removed& removed);                // each one where it was
    
    std::shared_ptr<Entity> GetEntityById(uint32_t id);
    std::shared_ptr<Entity> GetEntityByName(const std::string& name);
    
    // Spatial queries
    std::vector<std::shared_ptr<Entity>> QueryAABB(const glm::vec3& min, const glm::vec3& max);
    std::vector<std::shared_ptr<Entity>> QuerySphere(const glm::vec3& center, float radius);
    
    // Lifecycle
    void Initialize();
    void Update(float delta_time);
    void Shutdown();
    void Clear();
    
    // Statistics
    Stats GetStats() const;
};
```

### 5. Octree

Spatial partitioning for efficient spatial queries:

```cpp
class Octree {
    void Insert(std::shared_ptr<Entity> entity);
    void Remove(std::shared_ptr<Entity> entity);
    
    std::vector<std::shared_ptr<Entity>> QueryAABB(const glm::vec3& min, const glm::vec3& max);
    std::vector<std::shared_ptr<Entity>> QuerySphere(const glm::vec3& center, float radius);
    
    Stats GetStats() const;
};
```

## Usage Examples

### Creating a Scene

```cpp
using namespace schizo::scene;

SceneConfig config;
config.name = "MainScene";
config.world_bounds_min = {-1000, -100, -1000};
config.world_bounds_max = {1000, 500, 1000};
config.gravity = {0, -9.81f, 0};

auto scene = Scene::Create(config);
scene->Initialize();
```

### Creating Entities and Hierarchy

```cpp
// Create root entity
auto player = scene->CreateEntity("Player");
player->SetTag("player");
player->GetTransform()->SetLocalPosition({0, 1, 0});

// Create child (weapon attached to player)
auto weapon = scene->CreateEntity("Weapon");
weapon->SetParent(player);
weapon->GetTransform()->SetLocalPosition({1, 0, 0});  // 1 unit to the right

// Find entity
auto found_player = scene->GetEntityByName("Player");
```

### Adding Components

```cpp
// Add custom component
class MovementComponent : public Component {
public:
    void OnUpdate(float dt) override {
        auto entity = GetEntity();
        entity->GetTransform()->Translate({1, 0, 0} * dt);
    }
};

auto movement = player->AddComponent<MovementComponent>();
auto movement2 = player->GetComponent<MovementComponent>();
```

### Updating Scene

```cpp
// In main game loop
float delta_time = 0.016f;  // 60 FPS

// Preferred way: scene handles all updates
scene->Update(delta_time);  // Updates all entities and components

// Or manually (not typical)
for (const auto& entity : scene->GetEntities()) {
    entity->Update(delta_time);
}
```

### Spatial Queries

```cpp
// Find entities in box
auto aabb_results = scene->QueryAABB({-50, 0, -50}, {50, 10, 50});

// Find entities in sphere
auto sphere_results = scene->QuerySphere({0, 5, 0}, 25.0f);

// Use with octree for culling
for (const auto& entity : sphere_results) {
    // Keep only active entities
    if (entity->IsActiveInHierarchy()) {
        // Process entity
    }
}
```

### Entity Lifecycle

```cpp
// Switch it off, and with it everything below it
player->SetActive(false);

// On again. A child that was switched off by itself stays off
player->SetActive(true);

// Destroy (removed at end of frame)
player->Destroy();

// Check status
if (player->IsActiveInHierarchy()) {
    // Entity is active and all parents are active
}
```

Every object has a switch of its own (**Active** in the Inspector, **Deactivate** in the
hierarchy's menu), and that is what the scene file keeps. It is drawn, heard and simulated only
when everything above it is on too: that is what `IsActiveInHierarchy` says, and what new code
almost always wants to ask. In the hierarchy, an object that is off for either reason is grey,
and `[inactive]` stands behind one that is off by its own switch. `OnEnable` and `OnDisable`
are called when the object really goes on or off, also because of its parent.

Up to v0.9.48, switching an object off or on wrote the same into everything below it. So in a
scene or prefab saved by one of those, what is below a switched-off object counts as off
because of that object, and comes on with it.

A switched-off object keeps its gameplay components (health, inventory, running
effects). Nothing ticks them meanwhile, and they go on where they stopped when it is
switched on again. The Inspector shows them and they can be edited, and the scene is
saved with them.

### Deleting

An object is deleted with everything below it, in the editor and in a running game, by a
script as well. During Play their physics bodies go with them. Until v0.9.49 only the object itself was
deleted. What was below it stayed: still drawn, missing in the hierarchy, and saved with a
parent that is not in the file.

### Undo for what is changed on an object

Whatever the Inspector changes on an object can be undone, and so can the scene's own sky, fog
and wind (0.9.53): a typed position, a colour, a component that is added or removed. A drag is
one step from its beginning to its end, and a text field from the first letter to the last. In
a prefab that is open in the Inspector, undo changes the prefab.

A field in the Inspector needs nothing for that. The Inspector compares the text of the object
before and after it is drawn (`UndoScope`, `editor/include/undo_commands.h`), and a step holds
the lines that are different. So what is saved in the scene is also undone, and what has
happened to the other fields since then stays as it is.

Code in other places of the editor says that it changes an object:

```cpp
EditObject(editor_state, lamp, [&] { lamp->GetComponent<LightComponent>()->SetIntensity(5.0f); });
```

`EditScene` is the same for the scene's own settings. What is not in the object's text makes a
step of its own, with `EditValue` or `PushObjectStep`: the ground of a terrain, its stamps, its
plants and biomes, the path of a river. A `.mat` file does so with `EditMaterial`.

### Undo for objects that are made or deleted

One undo step holds the objects themselves (`editor/include/objects_step.h`). Undo takes them
out of the scene and redo puts the same ones back, with everything that was done to them
since, each at its old place in the list and under its parent. So a scene that is saved after
**Delete** and Ctrl+Z is the same file, byte for byte.

Whatever makes objects in the editor goes through one function, and so does whatever deletes
them (`editor/include/undo_commands.h`):

```cpp
AddObjects(editor_state, scene, "Create Lamp post", [&] {
    // Everything this adds to the scene is the step: one object or a hundred.
    auto post = EntityFactory::CreateCylinder(scene);
    EntityFactory::CreateLight(scene, LightType::Point)->SetParent(post);
});
DeleteObjects(editor_state, scene, {post});
```

They also select the new object, put the star behind the scene's name, and give the objects
their bodies when they are made while the game runs.

While the game runs, undo goes back to where Play began and no further. What was done before
Play can be undone again after **Stop**. Stop puts the objects back as they were, so the steps
that made, deleted or moved objects during Play are gone with it. What Stop leaves as it is
keeps its step: a sculpted terrain, a river, the logic graph. A command of your own says which
of the two it is (`EditorCommand::StopTakesItBack`, `editor/include/undo_redo_manager.h`).

### Scene Statistics

```cpp
auto stats = scene->GetStats();

std::cout << "Entities: " << stats.entity_count << std::endl;
std::cout << "Active: " << stats.active_entity_count << std::endl;
std::cout << "Components: " << stats.component_count << std::endl;
std::cout << "Octree nodes: " << stats.octree_nodes << std::endl;
std::cout << "Octree depth: " << stats.octree_depth << std::endl;
```

## Performance Optimization

### Spatial Partitioning

The octree automatically partitions entities for efficient spatial queries:

```cpp
// Configure octree
SceneConfig config;
config.use_spatial_partitioning = true;
config.octree_max_depth = 8;           // Max 2^8 = 256 subdivisions
config.octree_objects_per_node = 8;    // Split when > 8 objects
```

### Per-Object Culling

Use spatial queries to cull objects:

```cpp
// Query camera frustum
auto visible = scene->QueryFrustum(view_proj_matrix);

// Or use bounding sphere
auto player_pos = player->GetTransform()->GetWorldPosition();
auto nearby = scene->QuerySphere(player_pos, 100.0f);

for (const auto& entity : nearby) {
    // Only render nearby entities
}
```

### Lazy Updates

Mark entities as needing update only when necessary:

```cpp
// Most entities don't move - don't update every frame
if (entity_moved) {
    entity->GetTransform()->SetWorldPosition(new_pos);
}
```

## Update Phases

Scene updates happen in strict phases each frame:

1. **Fixed Update** — Physics simulation (fixed timestep, repeats if needed)
2. **Update** — Variable timestep (normal game logic)
3. **Late Update** — Post-processing, camera positioning
4. **Spatial Partitioning** — Rebuild octree for spatial queries
5. **Destruction** — Remove entities marked for destruction

```cpp
// Component lifecycle per frame
component->OnFixedUpdate(0.02f);   // May be called multiple times
component->OnUpdate(0.016f);        // Variable timestep
component->OnLateUpdate(0.016f);    // After all updates
```

## Best Practices

1. **Use Tags for Categories** — Group entities logically
   ```cpp
   entity->SetTag("enemy");
   if (other->GetTag() == "enemy") { ... }
   ```

2. **Parent Expensive Queries** — Cache results when possible
   ```cpp
   auto nearby_objects = scene->QuerySphere(center, radius);
   // Reuse for multiple frames if objects aren't moving
   ```

3. **Organize Hierarchy** — Use parent-child relationships
   ```cpp
   // Weapon attached to player
   weapon->SetParent(player);
   // Rotating player also rotates weapon
   ```

4. **Active/Inactive for Optimization** — Disable when off-screen
   ```cpp
   entity->SetActive(false);  // Skips all updates
   ```

5. **Use Find/Query Methods** — Avoid manual loops
   ```cpp
   // Good: O(1) lookup
   auto entity = scene->GetEntityById(id);
   
   // OK: O(n) linear search
   auto entity = scene->GetEntityByName("Player");
   
   // Bad: Manual iteration
   // for (const auto& e : scene->GetEntities()) { ... }
   ```

6. **Component Composition** — Use multiple components
   ```cpp
   player->AddComponent<MeshRenderer>();
   player->AddComponent<CollisionBox>();
   player->AddComponent<PlayerController>();
   ```

## Memory Considerations

- **Entity ID**: 4 bytes (uint32_t)
- **Transform**: ~100 bytes (with caching)
- **Component**: 8-16 bytes (pointer overhead) + data
- **Octree Node**: ~50-100 bytes each

For a scene with 10,000 entities:
- Base overhead: ~1-2 MB
- Per-component: varies (10-100 bytes average)
- Octree: ~10-20 MB

A parent holds its children, and a child only knows its parent. So whoever keeps an object
keeps everything below it, and not what it hangs on. A closed scene is freed when nobody holds
its objects any more. Until v0.9.49 a child held its parent as well, and all that hung on each
other stayed in memory with every scene that was closed.

## Debugging

### Print Scene Hierarchy

```cpp
scene->PrintHierarchy();

// Output:
// [1] Player (Active: 1)
//   [2] Weapon (Active: 1)
//   [3] Camera (Active: 1)
// [4] Enemy_1 (Active: 1)
//   [5] Healthbar (Active: 1)
```

### Get Entity Information

```cpp
auto entity = scene->GetEntityByName("Player");

std::cout << "Name: " << entity->GetName() << std::endl;
std::cout << "ID: " << entity->GetId() << std::endl;
std::cout << "Tag: " << entity->GetTag() << std::endl;
std::cout << "Position: " << entity->GetTransform()->GetWorldPosition() << std::endl;
std::cout << "Children: " << entity->GetChildren().size() << std::endl;
std::cout << "Components: " << entity->GetComponents().size() << std::endl;
```

## World Streaming

**Tools > World Streaming** puts away what is far from the camera: it is not drawn, heard or
simulated until the camera comes near (`editor/include/world_streaming.h`). The world is
divided into cells of 64 m. A cell comes in at 160 m and goes at 240 m. While the game runs,
the game's camera counts. It is off by default, and everything stays in memory.

- Being put away is a state of its own (`Entity::SetStreamedOut`). `IsActiveInHierarchy` takes
  it into account; the object's switch and the scene file know nothing of it. `IsSwitchedOn`
  asks the switches alone, wherever the camera is. The scene's files, the navmesh and what
  other players are told use that one.
- Once the camera of a running game is more than 1,024 m from the origin, the whole world is
  moved back under it, so that positions stay exact. Stop puts it back. A scene that is being
  edited is never moved. What has to outlast the game, such as a saved game, notes positions
  without the move (`ScenePlaybackManager::OriginShift`).
- An object goes by its own position. So the sun or a terrain is put away too when it stands
  far from the camera.

## Duplicate, Copy and Paste

They are in the **Edit** menu and in the menu of an object in the hierarchy (right-click its
row). The keys work after a click into the view or the hierarchy:

- **Duplicate** (Ctrl+D) makes a copy right after the object, with all its components and
  everything below it. The copy of "Crate" is called "Crate 2".
- **Copy** (Ctrl+C) keeps the object as it is at that moment, and **Cut** (Ctrl+X) also takes it
  out of the scene.
- **Paste** (Ctrl+V) makes a new one of it, in the same place in the world, and **Paste as
  Child** hangs it below the object whose menu it is. You can paste as often as you like.

What is copied goes to the computer's clipboard, as text (`editor/include/object_clipboard.h`).
So it can be pasted into another scene, into a second editor that is open, or into a message
to somebody. The text names models and textures by their path in the project, so another
project needs these files too. The ground of a terrain above 16 MB stays out of it: pasted in
another editor, that terrain is flat. A prefab has all of it.

The **Level Tools** (menu **View**) make the same full copies for an array, a scatter or a
row along a spline. Undo takes back all copies of one action at once.

A copy is made from the lines that the object would have in a scene file, kept in memory
(`editor/include/object_text.h` and `object_copies.h`). So whatever is saved is copied too.
`objecttext_check` tries every setting of every component, and fails when a new one is
missing in the file.

- The copy of a terrain has a ground of its own: sculpting one leaves the other alone.
- Each copy gets its own permanent ID when the scene is saved, and its own Save Id at once.
  A copy made while the game runs has no Save Id, because loading a saved game cannot make
  that object again.

## Saving and prefabs

Scenes are text files (`editor/src/scene_serializer.cpp`). What does not fit in there is
in files next to the scene that carry its name:

| File | Holds |
|---|---|
| `north.scene` | the objects and their components |
| `north.scene.gameplay` | the gameplay components: health, weapons, quests |
| `north.scene.logic` | the scene's logic graph, when it has one |
| `north.scene.terrain_0.r32`, `.splat`, `.holes` and others | the ground of the first terrain |
| `north.scene.biome_0_1.paint`, `north.scene.foliage_0_1.mask` | what was painted on it |

The scene names its data files, so scenes with other names for them still open.

In the asset browser they stay together. Renaming, duplicating, cutting, pasting and deleting
a scene takes all of its files along, and the scene names them by their new names
(`editor/include/scene_file_ops.h`). A ground file that another scene in the folder names as
well is copied, not moved. The scene that is open goes on under its new name, and the
project's default scene is found there too. Outside the editor, copy or move them together.

Paths are UTF-8, in the files and in the programs: on Windows a manifest says so
(`cmake/windows/program.manifest`), so a project can be in a folder such as `Übung ä`. Files
from before v0.9.49 can have paths in the code page of the system. They open as well.

Numbers are written with the fewest digits that read back exactly
(`engine/core/assets/exact_numbers.h`), so nothing moves when a scene is saved and opened,
however far from the origin it is. The same goes for prefabs, materials, effects, sequences and
the two kinds of graph. Before v0.9.49 they had six digits: an object 12 km out came back
22 mm off.

**File > Save Scene** (Ctrl+S) writes all of these files or none
(`engine/scene/include/save_files.h`). Each one is written under a temporary name first, and
they replace the old ones once all are complete. When one is write-protected or open in
another program, a window says which one, the old files stay as they were, and the scene
keeps the star behind its name. While the game runs nothing is saved: Stop first.

**New Scene** (Ctrl+N), **Open Scene** (Ctrl+O), **Close Project** and closing the editor ask
first when a change would be lost: **Save**, **Don't save** or **Cancel**
(`editor/include/unsaved_question.h`). The last two also ask about an open prefab, material,
state machine, item list, sequence, effect or logic script. When a save fails, everything
stays open.

### Autosave, and what is left after a crash

Two minutes after a change the editor makes a copy of everything that is not saved, and one
more right before Play: the scene with all of its files, and the material, state machine, item
list, sequence, effect and logic scripts that are open. The copy goes to `.autosave/` in the
project. Your own files are only written when you save. When everything is saved, or the
project is closed, there is no copy.

When the editor goes down, the next start of the project asks before it opens anything:

- **Open the copy** brings back what was not saved. It still is not saved: save what you want
  to keep.
- **Open what was saved** leaves the copy where it is. It is offered again at the next start.
- **Open an empty scene** is for a scene that brings the editor down.
- **Without scripts and editor extensions** is the *safe start*. Play runs no scripts, and
  nothing in `editor_scripts/` is loaded, until you choose **Tools > Load Scripts and
  Extensions**. The box is already ticked when the editor stopped while it was opening the
  project. The launcher has the same box, and so has the command line:
  `editor --project <project.schizo> --safe-start`.

**File > Autosave** sets the minutes, or switches the copies off, and shows when the last one
was made. What it cannot do:

- What you did after the last copy is gone. In Play none are made, so there it is the one from
  before Play.
- A power cut can take the copy with it: the system may still have it in memory.

Every editor that has the project open has a folder of its own in `.autosave/`. Exported games,
git and the asset browser leave that folder out.

`editor/include/autosave.h` decides when a copy is made, `autosave_folder.h` has the files,
`project_question.h` asks, and `open_project.h` opens the project. `autosave_check` ends real
processes in the middle of their work and looks at what the next one finds.

### Prefabs

A prefab is an object with all it has and everything below it, as a file of its own: meshes,
colliders, lights, scripts, and since v0.9.50 the gameplay components as well. An enemy placed
from one has its health, its side, its weapon and its loot.

- **Save** an object with **Save as Prefab**, in the menu of its row in the hierarchy or at
  the bottom of the Inspector. The file goes to `assets/prefabs`. For another folder, drag the
  row there in the Asset Browser. No file is written over: the second Guard becomes
  `Guard (2).prefab`.
- **Place** it with **+ Add Entity > From Prefab**, which lists every prefab in `assets`, or
  drag the file into the viewport or the hierarchy. It stands where it was saved. Dropped on an
  object in the hierarchy, it hangs below that one.
- **Edit** it with a click on the file in the Asset Browser. The Inspector shows it like any
  object, gameplay components included, and writes the file when you let go of a control. The
  3D view does not show it.
- What is placed is a copy, and does not follow later changes to the file.
- An ability can place one while the game runs: [ABILITIES.md](ABILITIES.md#physical-ability-objects).

The code is in `editor/src/prefabs.cpp`. `prefab_check` saves an enemy, places it in another
scene and compares two fights frame by frame.

### What a scene file looks like

```
SCENE_VERSION=2
SCENE_NAME=north
SKY_HDR=
SKY_INTENSITY=1
ENTITY_COUNT=

[ENTITY_x4556123987123409812]
NAME=Door
ID=x4556123987123409812
ACTIVE=1
PARENT_ID=x1290331118723344710
TRANSFORM_POS=2,0,-4.5
...
```

- **Every object has a permanent ID**: 64 random bits, given when the object is saved for
  the first time and never changed. Two people who each add an object to the same scene do
  not get the same ID, and deleting an object changes no line but its own. The gameplay file
  (`OBJECT x4556123987123409812`) and the tracks of a sequence name objects by it. Copies and
  placed prefabs get IDs of their own.
- `SCENE_VERSION=3` is written when a terrain has more than 2,048 cells a side, and only
  then. An editor before v0.9.55 does not open such a file: it would cut the ground off.
- `ENTITY_COUNT=` only ends the header. It carries no number, because two branches that each
  add an object would both change that line.
- **Lines the editor does not know are kept**, in the scene, in prefabs and in the gameplay
  file: they come from a newer version, and saving must not lose them. In files of version 1
  they are leftovers, and are dropped.
- A file with a higher version than the editor knows is not opened, and nothing is saved over
  it. The version goes up only when a line changes its meaning, not when lines are added.
  A file with the marks of an unfinished merge (`<<<<<<<`) is not opened either. In both cases
  a window says why, and the scene that was open stays.
- When a block was copied in a text editor, the first object keeps the ID and the copy gets
  one of its own.
- **A prefab** has the same blocks under a header of its own (`PREFAB_NAME=`). It is one file,
  so the gameplay components stand in the block of their object:
  `COMPONENT=Attributes<tab><its bytes>`. Prefabs of older versions open too: those without
  gameplay components, and those that the button in the Inspector wrote up to v0.9.49, with
  nothing but gameplay components (they are still a cube that has them). Saved again, both
  become a prefab of today.

Files from before v0.9.49 have no version line. They open as before, and their objects keep the
small numbers that are in them (`ID=12` becomes `ID=x12`). **Versions up to v0.9.48 cannot open
a scene that a newer one has saved.** They say so and keep the scene they have open; everybody
who works on a project has to update together.

### From the command line

`gws project` reads and changes the gameplay file without the editor. Only the line it is about
changes:

```
gws project list --load scenes/north.scene.gameplay
gws project set --load scenes/north.scene.gameplay --save scenes/north.scene.gameplay \
                --entity "Town guard" --component Health --field current --value 40
```

An object goes by its ID (`x4556123987123409812`), or by its name when no other object has it.
`add` and `remove` take every component, `set` those with plain fields (Health, Ability
State). In a saved game, an entry goes by its Save Id.

`gws run --headless --project <folder>` runs the gameplay rules without a window, on the scene
the project starts with. What is switched off takes no part. `--save-to <file>` writes what the
run has made of it.

`gws screenshot` takes a picture of a scene as it is in the editor, not playing. It has only the
3D picture, no panels:

```
gws screenshot scenes/north.scene --out north.png --size 1920x1080 \
               --camera 12,4,30,0,1,0
```

`--camera` is where the camera stands and the point it looks at. Without it the picture has the
editor's first view. The project is the nearest folder above the scene that has a
`project.schizo`, or the one named with `--project`. The picture is taken once everything has
loaded and light and exposure have settled, after four minutes at the latest. It needs a graphics
card with Vulkan. Without one it says so, and the exit code is 1.

What is open is in the
[plan](../ENGINE_PLAN.md#editor).
