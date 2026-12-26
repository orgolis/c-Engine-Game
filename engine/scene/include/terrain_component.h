#pragma once

#include "each.h"
#include "entity.h"
#include <glm/glm.hpp>
#include <array>
#include <climits>
#include <cstdint>
#include <string>
#include <vector>
#include <algorithm>
#include <cmath>
#include <utility>

namespace schizo::scene {

/// Number of blendable terrain texture layers (one per splatmap channel).
/// 8 since 0.9.23 (was 4). The splat keeps one byte per layer per texel
/// (`kSplatChannels`); it is saved and sent to the GPU as two RGBA maps,
/// layers 0-3 and 4-7, the second only when a layer above 3 is used.
inline constexpr int kTerrainLayers = 8;
inline constexpr int kSplatChannels = kTerrainLayers;

/// Where a texture layer belongs by itself: between two heights, between two
/// slopes, broken up by noise. Layer 0 is what shows where no rule claims the
/// ground. See terrain_brush.h, apply_terrain_layer_rules().
struct TerrainLayerRule {
    bool  enabled = false;
    float min_height = -1000.0f, max_height = 1000.0f;   // stored heights times height scale
    float height_blend = 2.0f;                           // how far outside the range it fades
    float min_slope = 0.0f, max_slope = 90.0f;           // degrees from flat
    float slope_blend = 5.0f;
    float noise = 0.0f;                                  // 0 = solid, 1 = heavily broken up
    float noise_scale = 12.0f;                           // world size of a patch
    float weight = 1.0f;                                 // against the other layers' rules

    bool operator==(const TerrainLayerRule&) const = default;
};

/// A shape pressed into the ground that stays editable (0.9.24): move it,
/// resize it, change it or delete it later and the ground under it follows,
/// while sculpting done by hand around and on top of it is kept. The terrain
/// keeps the ground without its stamps and splines ("base") and rebuilds the
/// heights from it -- see terrain_stamps.h.
struct TerrainStamp {
    enum Shape : int { Hill = 0, Mountain, Crater, Plateau, Flatten, kShapeCount };
    enum Blend : int { Add = 0, Max, Min, kBlendCount };   // how it meets the ground (Flatten ignores it)
    std::string name;
    bool  enabled  = true;
    int   shape    = Hill;
    int   blend    = Add;
    float x = 0.0f, z = 0.0f;   // centre, terrain-local metres
    float radius   = 20.0f;     // metres
    float height   = 8.0f;      // metres; for Flatten, the level the ground is brought to
    float falloff  = 0.5f;      // 0 = hard edge, 1 = edge fades from the centre
    float rotation = 0.0f;      // degrees about up
    float stretch  = 1.0f;      // >1 longer along its own x than z
    float roughness = 0.5f;     // Mountain: how broken the peaks are
    uint32_t seed  = 1;
    int   paint_layer = -1;     // texture layer painted where it stands, -1 = none

    bool operator==(const TerrainStamp&) const = default;
};

/// A path laid on the ground that stays editable (0.9.24). A Road brings the
/// ground to the path's height (each point's y) with soft shoulders; a Ridge
/// raises it by each point's y (negative y cuts a valley). Points are
/// terrain-local, stored as vec4(x, z, y, half width): y = height (Road) or
/// amount (Ridge).
struct TerrainSpline {
    enum Kind : int { Road = 0, Ridge, kKindCount };
    std::string name;
    bool  enabled  = true;
    int   kind     = Road;
    std::vector<glm::vec4> points;   // (x, z, y, half width), see above
    float shoulder = 4.0f;           // metres over which the edge fades into the ground
    int   paint_layer = -1;          // texture layer painted along it, -1 = none

    bool operator==(const TerrainSpline&) const = default;
};

/// All that stands on a terrain.
struct TerrainShapes {
    std::vector<TerrainStamp>  stamps;
    std::vector<TerrainSpline> splines;
    bool operator==(const TerrainShapes&) const = default;

    /// Those that do something, without their names. The ground is another one only when these are.
    TerrainShapes living() const {
        TerrainShapes out;
        for (const auto& s : stamps)  if (s.enabled) out.stamps.push_back(s);
        for (const auto& s : splines) if (s.enabled && !s.points.empty()) out.splines.push_back(s);
        for (auto& s : out.stamps)  s.name.clear();
        for (auto& s : out.splines) s.name.clear();
        return out;
    }
    bool none() const { return stamps.empty() && splines.empty(); }
};

/// Some cells of a grid, the last ones included.
struct CellRect {
    int x0 = INT_MAX, z0 = INT_MAX, x1 = INT_MIN, z1 = INT_MIN;
    bool none() const { return x1 < x0; }
    void add(int ax0, int az0, int ax1, int az1) {
        x0 = std::min(x0, ax0); z0 = std::min(z0, az0);
        x1 = std::max(x1, ax1); z1 = std::max(z1, az1);
    }
    void add(const CellRect& r) { add(r.x0, r.z0, r.x1, r.z1); }
    bool meets(const CellRect& r) const { return x0 <= r.x1 && r.x0 <= x1 && z0 <= r.z1 && r.z0 <= z1; }
    /// They are the caller's now, and there are none here any more. False: there were none.
    bool take(int& ax0, int& az0, int& ax1, int& az1) {
        if (none()) return false;
        ax0 = x0; az0 = z0; ax1 = x1; az1 = z1;
        *this = {};
        return true;
    }
};

/// Where a grid has changed, version by version: for whatever made something from it and knows
/// only the version it was made from (the plants).
class ChangeLog {
public:
    void add(uint64_t version, int x0, int z0, int x1, int z1) {
        last_[version % last_.size()] = {version, {x0, z0, x1, z1}};
    }
    /// All that has changed after `then`, up to `now`, the grid's version today, added to `out`.
    /// False: that is too long ago to say.
    bool since(uint64_t then, uint64_t now, CellRect& out) const {
        if (then > now || now - then > last_.size()) return false;
        for (uint64_t v = then + 1; v <= now; ++v) {
            const Change& c = last_[v % last_.size()];
            if (c.version != v) return false;
            out.add(c.where);
        }
        return true;
    }
private:
    struct Change { uint64_t version = 0; CellRect where; };
    std::array<Change, 32> last_{};
};

// ============================================================================
// Terrain Component (heightmap landscape)
// ============================================================================
//
// A square heightmap landscape centered on the entity's origin, spanning
// `size_` × `size_` world units with `resolution_` cells per side (so
// (resolution_+1)² height samples, row-major as z*(res+1)+x). `heights_` are
// in world units (the mesh y = height * height_scale_). `version_` goes up with
// every change to the ground: what draws it (the editor's TerrainMeshes) and what
// is solid look at it.

class TerrainComponent final : public Component {
public:
    /// The most cells a side, and the most dots of paint. What a scene's files have more
    /// of is fitted into that when it is loaded.
    static constexpr int kMaxResolution = 4096;
    static constexpr int kMaxSplatResolution = 2048;

    explicit TerrainComponent(int resolution = 64, float size = 100.0f) {
        Resize(resolution, size);
        ResizeSplat(256);
    }
    virtual ~TerrainComponent() = default;

    TerrainComponent(const TerrainComponent&) = delete;
    TerrainComponent& operator=(const TerrainComponent&) = delete;
    TerrainComponent(TerrainComponent&&) = default;
    TerrainComponent& operator=(TerrainComponent&&) = default;

    // ---- Dimensions ----
    int   GetResolution() const { return resolution_; }
    float GetSize() const { return size_; }
    float GetHeightScale() const { return height_scale_; }
    void  SetHeightScale(float s) { MarkChanged(); height_scale_ = s; ++version_; }
    int   VertsPerSide() const { return resolution_ + 1; }

    /// Re-allocate the heightmap to `res` cells / `size` units, cleared flat.
    /// Also clears the hole mask and marks the whole terrain dirty. Stamps and splines
    /// stay: the next rebuild_terrain_stack() puts them on the new ground. With the ground
    /// kept: refit_terrain() (terrain_stamps.h).
    void Resize(int res, float size) { MarkChanged();
        resolution_ = std::clamp(res, 1, kMaxResolution);
        size_       = (size > 0.1f) ? size : 0.1f;
        const int n = VertsPerSide();
        heights_.assign(static_cast<size_t>(n) * n, 0.0f);
        holes_.assign(static_cast<size_t>(resolution_) * resolution_, 0);
        built_.ground  = {};
        built_.by_hand = {};
        MarkAllDirty();
    }

    /// Set every height to `h` (flatten / reset).
    void Flatten(float h = 0.0f) { MarkChanged();
        std::fill(heights_.begin(), heights_.end(), h);
        MarkAllDirty();
    }

    // ---- Height access (grid coords; row-major z*(res+1)+x) ----
    const std::vector<float>& Heights() const { return heights_; }
    /// Then say where: MarkDirty() or MarkDirtyRect(). What is changed and not said is lost when
    /// a stamp or a spline there changes.
    std::vector<float>&       MutableHeights() { MarkChanged(); return heights_; }

    float HeightAt(int ix, int iz) const {
        ix = std::clamp(ix, 0, resolution_);
        iz = std::clamp(iz, 0, resolution_);
        return heights_[static_cast<size_t>(iz) * VertsPerSide() + ix];
    }
    void SetHeightAt(int ix, int iz, float h) { MarkChanged();
        if (ix < 0 || iz < 0 || ix > resolution_ || iz > resolution_) return;
        heights_[static_cast<size_t>(iz) * VertsPerSide() + ix] = h;
        built_.by_hand.add(ix, iz, ix, iz);
    }

    /// Bilinearly sample the surface height at a LOCAL position (x,z relative to
    /// the entity origin, in world units). Returns height*height_scale_.
    float SampleHeightLocal(float lx, float lz) const {
        return SampleHeights(lx, lz, size_, resolution_, height_scale_, [this](int ix, int iz) { return HeightAt(ix, iz); });
    }
    /// The same for a copy of some of the ground: `height_at(ix, iz)` is its HeightAt.
    template <class At>
    static float SampleHeights(float lx, float lz, float size, int resolution, float height_scale, const At& height_at) {
        const float half = size * 0.5f;
        // Local [-half,half] → grid [0,res].
        const float gx = (lx + half) / size * resolution;
        const float gz = (lz + half) / size * resolution;
        const int x0 = static_cast<int>(std::floor(gx));
        const int z0 = static_cast<int>(std::floor(gz));
        const float fx = gx - x0;
        const float fz = gz - z0;
        const float h00 = height_at(x0,     z0);
        const float h10 = height_at(x0 + 1, z0);
        const float h01 = height_at(x0,     z0 + 1);
        const float h11 = height_at(x0 + 1, z0 + 1);
        const float h0 = h00 + (h10 - h00) * fx;
        const float h1 = h01 + (h11 - h01) * fx;
        return (h0 + (h1 - h0) * fz) * height_scale;
    }

    /// World units per cell edge.
    float CellSize() const { return size_ / static_cast<float>(resolution_); }

    // ---- What has changed of the ground ----
    // `version_` goes up with every change, and the rectangle of cells lets what draws the
    // ground make only the pieces new that a change touches: a brush says its rectangle
    // (MarkDirtyRect), MarkDirty() is the whole terrain.
    uint64_t Version() const { return version_; }
    void     MarkDirty() { MarkChanged(); MarkAllDirty(); }
    void MarkAllDirty() { MarkChanged();
        dirty_ = {0, 0, resolution_, resolution_};
        built_.by_hand.add(dirty_);
        changes_.add(++version_, 0, 0, resolution_, resolution_);
    }
    /// Accumulate a dirty cell rect (inclusive cell coords, clamped).
    void MarkDirtyRect(int x0, int z0, int x1, int z1) { MarkChanged();
        x0 = std::clamp(x0, 0, resolution_); z0 = std::clamp(z0, 0, resolution_);
        x1 = std::clamp(x1, 0, resolution_); z1 = std::clamp(z1, 0, resolution_);
        dirty_.add(x0, z0, x1, z1);
        changes_.add(++version_, x0, z0, x1, z1);
        // A cell has a point on either side.
        built_.by_hand.add(x0, z0, std::min(x1 + 1, resolution_), std::min(z1 + 1, resolution_));
    }
    /// Which cells have changed since the ground had that version, added to `out`. False: too
    /// long ago to say.
    bool ChangedSince(uint64_t version, CellRect& out) const { return changes_.since(version, version_, out); }
    /// The same for the dots of paint.
    bool SplatChangedSince(uint64_t version, CellRect& out) const { return splat_changes_.since(version, splat_version_, out); }
    /// Read + clear the accumulated dirty rect. Returns false if nothing
    /// accumulated since the last consume. Single consumer: what draws the ground.
    bool ConsumeDirtyRect(int& x0, int& z0, int& x1, int& z1) { return dirty_.take(x0, z0, x1, z1); }

    // ---- Holes (caves): per-CELL mask; hole cells are carved out of the
    // mesh AND the collision, so caves / underwater cave entrances can be
    // built through the terrain surface. ----
    bool HasHole(int cx, int cz) const {
        if (cx < 0 || cz < 0 || cx >= resolution_ || cz >= resolution_) return false;
        return holes_[static_cast<size_t>(cz) * resolution_ + cx] != 0;
    }
    void SetHole(int cx, int cz, bool hole) { MarkChanged();
        if (cx < 0 || cz < 0 || cx >= resolution_ || cz >= resolution_) return;
        holes_[static_cast<size_t>(cz) * resolution_ + cx] = hole ? 1 : 0;
    }
    bool AnyHoles() const {
        for (uint8_t h : holes_) if (h) return true;
        return false;
    }
    const std::vector<uint8_t>& Holes() const { return holes_; }
    std::vector<uint8_t>&       MutableHoles() { MarkChanged(); return holes_; }

    // ---- Settled water (W4.6): the current a Settle water run found, baked
    // over this terrain's square (res x res, local xz from -size/2; NaN where
    // it has none). The water field takes it where there is water, so it
    // bends around rocks and through confluences; re-run Settle after the
    // water or the ground changes. Saved in a sidecar (<scene>.terrain_<n>.flow).
    bool HasSettledFlow() const { return settled_res_ > 0; }
    int  SettledFlowRes() const { return settled_res_; }
    const std::vector<glm::vec2>& SettledFlow() const { return settled_flow_; }
    void SetSettledFlow(int res, std::vector<glm::vec2> flow) {
        MarkChanged();
        if (res <= 0 || flow.size() != static_cast<size_t>(res) * res) { res = 0; flow.clear(); }
        settled_res_ = res; settled_flow_ = std::move(flow); ++settled_version_;
    }
    void ClearSettledFlow() { MarkChanged(); SetSettledFlow(0, {}); }
    uint64_t SettledFlowVersion() const { return settled_version_; }
    /// The settled current at local (x, z), nearest sample; false where none.
    bool SettledFlowAt(float lx, float lz, glm::vec2& out) const {
        if (settled_res_ <= 0) return false;
        const float u = (lx / size_ + 0.5f) * settled_res_, v = (lz / size_ + 0.5f) * settled_res_;
        if (!(u >= 0.0f && v >= 0.0f && u < settled_res_ && v < settled_res_)) return false;
        const glm::vec2 f = settled_flow_[static_cast<size_t>(v) * settled_res_ + static_cast<size_t>(u)];
        if (std::isnan(f.x)) return false;
        out = f;
        return true;
    }

    // ---- Integrated water (Unreal-style: water is part of the terrain) ----
    // One water level per terrain, covering the full terrain rect at
    // origin.y + water_level. `water_physical_` splits PHYSICAL water
    // (buoyancy + swimming volumes in Play mode) from VISUAL-only water.
    bool  IsWaterEnabled() const { return water_enabled_; }
    void  SetWaterEnabled(bool e) { MarkChanged(); water_enabled_ = e; }
    bool  IsWaterPhysical() const { return water_physical_; }
    void  SetWaterPhysical(bool p) { MarkChanged(); water_physical_ = p; }
    float GetWaterLevel() const { return water_level_; }
    void  SetWaterLevel(float l) { MarkChanged(); water_level_ = l; }
    const glm::vec3& GetWaterDeepColor() const { return water_deep_; }
    void  SetWaterDeepColor(const glm::vec3& c) { MarkChanged(); water_deep_ = c; }
    const glm::vec3& GetWaterShallowColor() const { return water_shallow_; }
    void  SetWaterShallowColor(const glm::vec3& c) { MarkChanged(); water_shallow_ = c; }
    float GetWaterWaveHeight() const { return water_wave_height_; }
    void  SetWaterWaveHeight(float h) { MarkChanged(); water_wave_height_ = std::clamp(h, 0.0f, 5.0f); }
    float GetWaterWaveSpeed() const { return water_wave_speed_; }
    void  SetWaterWaveSpeed(float s) { MarkChanged(); water_wave_speed_ = std::clamp(s, 0.0f, 10.0f); }
    float GetWaterWaveScale() const { return water_wave_scale_; }
    void  SetWaterWaveScale(float s) { MarkChanged(); water_wave_scale_ = std::clamp(s, 0.5f, 200.0f); }
    float GetWaterClarity() const { return water_clarity_; }
    void  SetWaterClarity(float c) { MarkChanged(); water_clarity_ = std::clamp(c, 0.05f, 50.0f); }
    float GetWaterReflectivity() const { return water_reflectivity_; }
    void  SetWaterReflectivity(float r) { MarkChanged(); water_reflectivity_ = std::clamp(r, 0.0f, 1.0f); }
    /// The sea goes on past the terrain's edge to the horizon (W5.3): an
    /// island in an ocean. Off: it stops at the terrain's square.
    bool  IsWaterToHorizon() const { return water_horizon_; }
    void  SetWaterToHorizon(bool h) { MarkChanged(); water_horizon_ = h; }

    // ========================================================================
    // Texture splat painting (Phase C)
    // ========================================================================
    //
    // Up to `kTerrainLayers` albedo textures (paths), blended per-texel by an
    // RGBA splatmap whose 4 channels are the per-layer weights. The terrain
    // G-buffer shader normalises the 4 weights. `tiling_[i]` is how many times
    // layer i repeats across the whole terrain. `splat_version_` says that the
    // paint has changed, and nothing else: what a layer looks like is asked for
    // in every frame.

    // ---- Layers ----
    const std::string& GetLayerPath(int i) const { return layer_paths_[clamp_layer(i)]; }
    void SetLayerPath(int i, const std::string& p) { MarkChanged(); layer_paths_[clamp_layer(i)] = p; }

    /// A layer's material asset (.mat). When set it supplies the layer's albedo,
    /// normal and metal/rough maps plus its tint and PBR factors, and the plain
    /// albedo path above is ignored — the same "an asset wins entirely" rule
    /// MeshRendererComponent follows, so a material behaves identically whether
    /// it is painted on terrain or assigned to an object.
    ///
    /// The legacy albedo path is kept rather than removed: every terrain painted
    /// before materials existed is stored that way, and dropping a single
    /// texture onto a layer is still the fastest way to block something out.
    const std::string& GetLayerMaterial(int i) const { return layer_materials_[clamp_layer(i)]; }
    void SetLayerMaterial(int i, const std::string& p) { MarkChanged(); layer_materials_[clamp_layer(i)] = p; }
    bool HasLayerMaterial(int i) const { return !layer_materials_[clamp_layer(i)].empty(); }

    /// How many times this layer repeats across the terrain.
    ///
    /// Deliberately NOT part of the material asset. The same rock has to tile
    /// perhaps 8 times across a 100 m terrain and 300 times across a 4 km one,
    /// so tiling is a property of this terrain's use of the material, not of the
    /// material — putting it in the .mat would make a shared rock unusable on
    /// two terrains of different sizes.
    float GetTiling(int i) const { return tiling_[clamp_layer(i)]; }
    void  SetTiling(int i, float t) { MarkChanged(); tiling_[clamp_layer(i)] = std::max(0.01f, t); }

    /// Per-layer surface response, used when the layer has NO material asset.
    ///
    /// Without these a layer could only be dielectric and almost fully rough,
    /// because the fallback material synthesised for a plain albedo texture hard
    /// coded metallic = 0 and roughness = 0.95. Terrain therefore could not be
    /// made to reflect anything at all unless you first authored a whole .mat
    /// file, which is a long way to go to make ground look wet.
    ///
    /// A layer WITH a material asset ignores these: an asset still wins
    /// entirely, so the same material looks identical on terrain and on an
    /// object. These are the fast path, not a competing one.
    float GetLayerMetallic(int i) const { return layer_metallic_[clamp_layer(i)]; }
    void  SetLayerMetallic(int i, float v) { MarkChanged(); layer_metallic_[clamp_layer(i)] = std::clamp(v, 0.0f, 1.0f); }

    /// Clamped to a floor rather than 0: a perfectly smooth surface is a mirror
    /// the BRDF divides by, which the material asset loader guards the same way.
    float GetLayerRoughness(int i) const { return layer_roughness_[clamp_layer(i)]; }
    void  SetLayerRoughness(int i, float v) { MarkChanged(); layer_roughness_[clamp_layer(i)] = std::clamp(v, 0.02f, 1.0f); }

    /// Triplanar projection for this terrain's layers.
    ///
    /// A heightfield is UV-mapped from directly above, so the steeper a slope
    /// the further its texture is stretched -- a cliff is a smear of the few
    /// texels the top-down projection gave it. Per terrain rather than per
    /// layer: the stretch is a property of the surface, not of the texture on
    /// it, and four independent toggles would only produce terrain where some
    /// layers smear and others do not.
    ///
    /// Off by default. It triples the texture fetches where the blend is
    /// active, and a flat terrain gains nothing from paying that.
    bool  GetTriplanar() const { return triplanar_; }
    void  SetTriplanar(bool on) { MarkChanged(); triplanar_ = on; }

    /// How sharply one projection gives way to the next. Higher keeps each
    /// dominant over more of the surface and narrows the cross-fade.
    float GetTriplanarSharpness() const { return triplanar_sharpness_; }
    void  SetTriplanarSharpness(float v) { MarkChanged(); triplanar_sharpness_ = std::clamp(v, 1.0f, 16.0f); }

    /// How much the ground textures' repeat is broken up (0.9.4): 0 the plain tiling;
    /// 1 each texture shifted differently region by region and blended, the distance
    /// sampled coarser, and a slow variation in brightness over the ground -- seen from
    /// a hill, a meadow is no longer a grid of the same square.
    float GetTilingVariation() const { return tiling_variation_; }
    void  SetTilingVariation(float v) { MarkChanged(); tiling_variation_ = std::clamp(v, 0.0f, 1.0f); }

    const TerrainLayerRule& GetLayerRule(int i) const { return layer_rules_[clamp_layer(i)]; }
    void SetLayerRule(int i, const TerrainLayerRule& r) { MarkChanged(); layer_rules_[clamp_layer(i)] = r; }

    float GetLayerNormalScale(int i) const { return layer_normal_scale_[clamp_layer(i)]; }
    void  SetLayerNormalScale(int i, float v) { MarkChanged(); layer_normal_scale_[clamp_layer(i)] = std::clamp(v, 0.0f, 4.0f); }

    // ---- Splatmap (row-major, kSplatChannels bytes per texel; channel = layer weight) ----
    int SplatResolution() const { return splat_res_; }
    const std::vector<uint8_t>& Splat() const { return splat_; }
    std::vector<uint8_t>&       MutableSplat() { MarkChanged(); return splat_; }   // then MarkSplatDirty() or MarkSplatRect()
    uint64_t SplatVersion() const { return splat_version_; }
    /// The paint has changed: all of it, or in this rectangle (the last ones included).
    void     MarkSplatDirty() { MarkChanged(); MarkSplatRect(0, 0, splat_res_ - 1, splat_res_ - 1); }
    void     MarkSplatRect(int x0, int z0, int x1, int z1) { MarkChanged();
        const int last = splat_res_ - 1;
        x0 = std::clamp(x0, 0, last); z0 = std::clamp(z0, 0, last);
        x1 = std::clamp(x1, 0, last); z1 = std::clamp(z1, 0, last);
        splat_dirty_.add(x0, z0, x1, z1);
        splat_changes_.add(++splat_version_, x0, z0, x1, z1);
        built_.by_brush.add(x0, z0, x1, z1);
    }
    /// Where it has changed since the last time this was asked. False: nowhere. For what draws it.
    bool     ConsumeSplatRect(int& x0, int& z0, int& x1, int& z1) { return splat_dirty_.take(x0, z0, x1, z1); }
    /// Whether any texel gives a layer above 3 weight (then the second RGBA
    /// map is saved and bound).
    bool UsesUpperLayers() const {
        for (size_t t = 0; t + kSplatChannels <= splat_.size(); t += kSplatChannels)
            for (int c = 4; c < kSplatChannels; ++c) if (splat_[t + c]) return true;
        return false;
    }
    /// Four layers' weights (`first` = 0 or 4) as an RGBA8 image, for saving
    /// and the GPU.
    std::vector<uint8_t> SplatRGBA(int first) const {
        const size_t n = static_cast<size_t>(splat_res_) * splat_res_;
        std::vector<uint8_t> out(n * 4, 0);
        for (size_t t = 0; t < n; ++t)
            for (int c = 0; c < 4; ++c) out[t * 4 + c] = splat_[t * kSplatChannels + first + c];
        return out;
    }
    /// Load four layers' weights from an RGBA8 image of this resolution.
    void SetSplatRGBA(int first, const std::vector<uint8_t>& rgba) {
        const size_t n = static_cast<size_t>(splat_res_) * splat_res_;
        if (rgba.size() < n * 4) return;
        MarkChanged();
        for (size_t t = 0; t < n; ++t)
            for (int c = 0; c < 4; ++c) splat_[t * kSplatChannels + first + c] = rgba[t * 4 + c];
        MarkSplatDirty();
    }

    /// Re-allocate the splatmap to `res`×`res`, reset so layer 0 has full weight
    /// (R=255, others 0) — i.e. the whole terrain shows the base layer.
    void ResizeSplat(int res) { MarkChanged();
        splat_res_ = std::clamp(res, 8, kMaxSplatResolution);
        splat_.assign(static_cast<size_t>(splat_res_) * splat_res_ * kSplatChannels, 0);
        for (size_t t = 0; t < static_cast<size_t>(splat_res_) * splat_res_; ++t)
            splat_[t * kSplatChannels + 0] = 255; // layer 0 base coat
        splat_dirty_ = {};                        // the old one's cells mean nothing in it
        built_.by_brush = {};
        if (built_.paint.size() != splat_.size()) built_.paint = {};
        MarkSplatDirty();
    }

    /// Paint `layer`'s weight at LOCAL position (lx,lz in world units relative to
    /// the entity origin) with a radial brush. `amount` in [0,1] is how strongly
    /// to push toward this layer this call (the other channels are reduced so the
    /// 4 weights stay normalised).
    void PaintSplatLocal(float lx, float lz, float radius, int layer,
                         float amount, float falloff) {
        layer = clamp_layer(layer);
        const float half = size_ * 0.5f;
        // Local [-half,half] → splat texel space [0,res).
        const float cx = (lx + half) / size_ * splat_res_;
        const float cz = (lz + half) / size_ * splat_res_;
        const float tr = radius / size_ * splat_res_;   // brush radius in texels
        if (tr <= 0.0f) return;
        const int x0 = std::max(0, static_cast<int>(std::floor(cx - tr)));
        const int x1 = std::min(splat_res_ - 1, static_cast<int>(std::ceil(cx + tr)));
        const int z0 = std::max(0, static_cast<int>(std::floor(cz - tr)));
        const int z1 = std::min(splat_res_ - 1, static_cast<int>(std::ceil(cz + tr)));
        if (x0 > x1 || z0 > z1) return;
        for (int z = z0; z <= z1; ++z) {
            for (int x = x0; x <= x1; ++x) {
                const float dx = (x + 0.5f) - cx;
                const float dz = (z + 0.5f) - cz;
                const float d = std::sqrt(dx * dx + dz * dz) / tr;
                if (d > 1.0f) continue;
                const float fall = std::pow(std::max(0.0f, 1.0f - d), 0.5f + falloff * 2.0f);
                const float k = std::clamp(amount * fall, 0.0f, 1.0f);
                if (k <= 0.0f) continue;
                uint8_t* px = &splat_[(static_cast<size_t>(z) * splat_res_ + x) * kSplatChannels];
                float w[kSplatChannels];
                float all = 0.0f;
                for (int c = 0; c < kSplatChannels; ++c) { w[c] = px[c] / 255.0f; all += w[c]; }
                // Push target layer toward 1, scale the rest down, renormalise.
                w[layer] = w[layer] + (1.0f - w[layer]) * k;
                float others = all - px[layer] / 255.0f;
                if (others > 1e-6f) {
                    const float keep = 1.0f - w[layer];
                    const float s = keep / others;
                    for (int c = 0; c < kSplatChannels; ++c) if (c != layer) w[c] *= s;
                }
                for (int c = 0; c < kSplatChannels; ++c)
                    px[c] = static_cast<uint8_t>(std::clamp(w[c], 0.0f, 1.0f) * 255.0f + 0.5f);
            }
        }
        MarkSplatRect(x0, z0, x1, z1);
    }

    // ---- Stamps and splines (0.9.24), evaluated by terrain_stamps.h --------
    const std::vector<TerrainStamp>&  Stamps()  const { return shapes_.stamps; }
    const std::vector<TerrainSpline>& Splines() const { return shapes_.splines; }
    const TerrainShapes&              Shapes()  const { return shapes_; }
    /// Change them, then rebuild_terrain_stack(): the ground follows.
    std::vector<TerrainStamp>&  MutableStamps() { MarkChanged(); return shapes_.stamps; }
    std::vector<TerrainSpline>& MutableSplines() { MarkChanged(); return shapes_.splines; }
    bool     HasStack() const { return !shapes_.stamps.empty() || !shapes_.splines.empty(); }
    /// The ground without stamps and splines, empty while there are none. The same for the
    /// paint while one of them paints.
    const std::vector<float>&   StackBaseHeights() const { return built_.ground; }
    const std::vector<uint8_t>& StackBaseSplat()   const { return built_.paint; }
    /// This lies under the shapes that stand there now, and they are in the heights and the
    /// paint already: out of a file or an undo step. What the ground differs from that was done
    /// by hand. An empty one, or one of another size, is none. `height_scale`: the one it had
    /// when they were worked in; when that is not the one it has now, rebuild afterwards.
    void SetStackBase(std::vector<float> ground, std::vector<uint8_t> paint, float height_scale) { MarkChanged();
        built_ = {std::move(ground), std::move(paint), shapes_.living(), size_, height_scale, {}, {}};
        if (built_.ground.size() != heights_.size()) built_.ground = {};
        if (built_.paint.size() != splat_.size())    built_.paint  = {};
        built_.by_hand.add(0, 0, resolution_, resolution_);
        built_.by_brush.add(0, 0, splat_res_ - 1, splat_res_ - 1);
    }

private:
    static int clamp_layer(int i) { return std::clamp(i, 0, kTerrainLayers - 1); }

    friend bool rebuild_terrain_stack(TerrainComponent& tc, const Each& each);    // terrain_stamps.h

    // The stamps and splines as they were last worked into the ground, and what is under them.
    struct Built {
        std::vector<float>   ground;
        std::vector<uint8_t> paint;
        TerrainShapes        shapes;               // living()
        float                size = 0.0f, height_scale = 0.0f;
        CellRect             by_hand, by_brush;    // the points and the dots of paint that have changed since
    };
    TerrainShapes shapes_;
    Built         built_;

    int                resolution_   = 64;
    float              size_         = 100.0f;
    float              height_scale_ = 1.0f;
    std::vector<float> heights_;
    uint64_t           version_      = 1;   // non-zero so a fresh cache (built==0) rebuilds

    CellRect           dirty_;              // since the last ConsumeDirtyRect
    ChangeLog          changes_;

    std::vector<uint8_t> holes_;            // per-cell, 1 = carved out
    int                    settled_res_ = 0;       // W4.6: 0 none
    std::vector<glm::vec2> settled_flow_;
    uint64_t               settled_version_ = 1;

    // Integrated water.
    bool      water_enabled_      = false;
    bool      water_physical_     = true;
    float     water_level_        = 0.5f;   // relative to the entity origin Y
    glm::vec3 water_deep_         = glm::vec3(0.02f, 0.12f, 0.18f);
    glm::vec3 water_shallow_      = glm::vec3(0.10f, 0.45f, 0.50f);
    float     water_wave_height_  = 0.18f;
    float     water_wave_speed_   = 1.0f;
    float     water_wave_scale_   = 14.0f;
    bool      water_horizon_      = false;   // W5.3
    float     water_clarity_      = 4.0f;
    float     water_reflectivity_ = 0.8f;

    std::array<std::string, kTerrainLayers> layer_paths_{};       // legacy albedo-only
    std::array<std::string, kTerrainLayers> layer_materials_{};   // .mat, wins over the above
    std::array<float, kTerrainLayers>       tiling_{ 16.0f, 16.0f, 16.0f, 16.0f, 16.0f, 16.0f, 16.0f, 16.0f };
    // Defaults reproduce the old hard-coded fallback exactly -- dielectric and
    // 0.95 rough -- so every terrain authored before this looks unchanged.
    std::array<float, kTerrainLayers>       layer_metallic_{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
    std::array<float, kTerrainLayers>       layer_roughness_{ 0.95f, 0.95f, 0.95f, 0.95f, 0.95f, 0.95f, 0.95f, 0.95f };
    std::array<float, kTerrainLayers>       layer_normal_scale_{ 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
    std::array<TerrainLayerRule, kTerrainLayers> layer_rules_{};
    bool                                   triplanar_ = false;
    float                                  triplanar_sharpness_ = 4.0f;
    float                                  tiling_variation_ = 1.0f;
    int                  splat_res_     = 256;
    std::vector<uint8_t> splat_;            // res*res*kSplatChannels, one byte per layer
    uint64_t             splat_version_ = 1;
    CellRect             splat_dirty_;      // since the last ConsumeSplatRect
    ChangeLog            splat_changes_;
};

} // namespace schizo::scene
