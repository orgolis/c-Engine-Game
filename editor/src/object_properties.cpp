#include "object_properties.h"

#include "audio_components.h"
#include "camera_component.h"
#include "ecs/authorable_components.h"
#include "ecs/register_all.h"
#include "entity.h"
#include "fog_volume_component.h"
#include "light_component.h"
#include "mesh_renderer_component.h"
#include "scene_component_reflect.h"
#include "water_component.h"

#include <glm/glm.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace schizo::editor {
namespace {

using Kind = PropertyKind;

// ---- one value, in and out ----
void put(PropertyValue& o, float x) { o.kind = Kind::Number; o.v[0] = x; }
void put(PropertyValue& o, bool x) { o.kind = Kind::YesNo; o.v[0] = x ? 1.0f : 0.0f; }
void put(PropertyValue& o, const std::string& x) { o.kind = Kind::Text; o.text = x; }
void put(PropertyValue& o, const glm::vec3& x) { o.kind = Kind::Vector; o.v[0] = x.x; o.v[1] = x.y; o.v[2] = x.z; }
void put(PropertyValue& o, const glm::vec4& x) { o.kind = Kind::Color; o.v[0] = x.r; o.v[1] = x.g; o.v[2] = x.b; o.v[3] = x.a; }
template <class T> T taken(const PropertyValue& i) {
    if constexpr (std::is_same_v<T, bool>)             return i.v[0] != 0.0f;
    else if constexpr (std::is_same_v<T, std::string>) return i.text;
    else if constexpr (std::is_same_v<T, glm::vec3>)   return {i.v[0], i.v[1], i.v[2]};
    else if constexpr (std::is_same_v<T, glm::vec4>)   return {i.v[0], i.v[1], i.v[2], i.v[3]};
    else                                               return static_cast<T>(i.v[0]);
}
bool finite(const PropertyValue& i) { return std::isfinite(i.v[0]) && std::isfinite(i.v[1]) && std::isfinite(i.v[2]) && std::isfinite(i.v[3]); }

struct Entry {
    ObjectProperty property;
    std::function<bool(const scene::Entity&, ecs::World*, unsigned, PropertyValue&)> get;
    std::function<bool(scene::Entity&, ecs::World*, unsigned, const PropertyValue&)> set;
};

/// A setting behind a getter and a setter.
template <class C, class T, class Get, class Set>
Entry by_hand(const char* name, Kind kind, Get get, Set set) {
    return {{name, kind},
            [get, kind](const scene::Entity& o, ecs::World*, unsigned, PropertyValue& out) {
                const auto c = o.GetComponent<C>();
                if (!c) return false;
                put(out, T(get(*c)));
                out.kind = kind;
                return true;
            },
            [set](scene::Entity& o, ecs::World*, unsigned, const PropertyValue& in) {
                const auto c = o.GetComponent<C>();
                if (!c) return false;
                set(*c, taken<T>(in));
                return true;
            }};
}

/// What kind a reflected field is; None for what no script can use (a list, a matrix, an id).
Kind kind_of(const gws::reflect::FieldInfo& f) {
    using gws::reflect::type_id_of;
    if (f.type_id == type_id_of<bool>()) return Kind::YesNo;
    if (f.type_id == type_id_of<float>() || f.type_id == type_id_of<int32_t>() || f.type_id == type_id_of<uint32_t>()) return Kind::Number;
    if (f.type_id == type_id_of<glm::vec3>()) return Kind::Vector;
    if (f.type_id == type_id_of<glm::vec4>()) return Kind::Color;
    if (f.type_id == type_id_of<std::string>()) return Kind::Text;
    return Kind::None;
}
void read_field(const gws::reflect::FieldInfo& f, const void* component, PropertyValue& out) {
    using gws::reflect::type_id_of;
    const void* p = static_cast<const char*>(component) + f.offset;
    if (f.type_id == type_id_of<bool>())           put(out, *static_cast<const bool*>(p));
    else if (f.type_id == type_id_of<float>())     put(out, *static_cast<const float*>(p));
    else if (f.type_id == type_id_of<int32_t>())   put(out, static_cast<float>(*static_cast<const int32_t*>(p)));
    else if (f.type_id == type_id_of<uint32_t>())  put(out, static_cast<float>(*static_cast<const uint32_t*>(p)));
    else if (f.type_id == type_id_of<glm::vec3>()) put(out, *static_cast<const glm::vec3*>(p));
    else if (f.type_id == type_id_of<glm::vec4>()) put(out, *static_cast<const glm::vec4*>(p));
    else if (f.type_id == type_id_of<std::string>()) put(out, *static_cast<const std::string*>(p));
}
void write_field(const gws::reflect::FieldInfo& f, void* component, const PropertyValue& in) {
    using gws::reflect::type_id_of;
    void* p = static_cast<char*>(component) + f.offset;
    if (f.type_id == type_id_of<bool>())           *static_cast<bool*>(p) = taken<bool>(in);
    else if (f.type_id == type_id_of<float>())     *static_cast<float*>(p) = taken<float>(in);
    else if (f.type_id == type_id_of<int32_t>())   *static_cast<int32_t*>(p) = static_cast<int32_t>(std::lround(in.v[0]));
    else if (f.type_id == type_id_of<uint32_t>())  *static_cast<uint32_t*>(p) = static_cast<uint32_t>(std::max(0L, std::lround(in.v[0])));
    else if (f.type_id == type_id_of<glm::vec3>()) *static_cast<glm::vec3*>(p) = taken<glm::vec3>(in);
    else if (f.type_id == type_id_of<glm::vec4>()) *static_cast<glm::vec4*>(p) = taken<glm::vec4>(in);
    else if (f.type_id == type_id_of<std::string>()) *static_cast<std::string*>(p) = in.text;
}

/// Every field of a component that is a plain struct; `of` gives the object's (null: it has none).
template <class C, class ReadOf, class WriteOf>
void reflected(std::vector<Entry>& to, const std::string& component, ReadOf read_of, WriteOf write_of) {
    for (const auto& f : gws::reflect::reflect<C>()->fields) {
        if (kind_of(f) == Kind::None) continue;
        to.push_back({{component + "." + f.name, kind_of(f)},
                      [f, read_of](const scene::Entity& o, ecs::World*, unsigned, PropertyValue& out) {
                          const auto c = read_of(o);
                          if (!c) return false;
                          read_field(f, &*c, out);
                          return true;
                      },
                      [f, write_of](scene::Entity& o, ecs::World*, unsigned, const PropertyValue& in) {
                          const auto c = write_of(o);
                          if (!c) return false;
                          write_field(f, &*c, in);
                          return true;
                      }});
    }
}

std::vector<Entry> all_entries() {
    using namespace scene;
    std::vector<Entry> all;
    const auto add = [&](Entry e) { all.push_back(std::move(e)); };

    using L = LightComponent;
    add(by_hand<L, bool>("Light.Enabled", Kind::YesNo, [](const L& c) { return c.IsEnabled(); }, [](L& c, bool v) { c.SetEnabled(v); }));
    add(by_hand<L, float>("Light.Intensity", Kind::Number, [](const L& c) { return c.GetIntensity(); }, [](L& c, float v) { c.SetIntensity(v); }));
    add(by_hand<L, glm::vec3>("Light.Color", Kind::Color, [](const L& c) { return c.GetColor(); }, [](L& c, const glm::vec3& v) { c.SetColor(v); }));
    add(by_hand<L, float>("Light.Temperature", Kind::Number, [](const L& c) { return c.GetTemperature(); }, [](L& c, float v) { c.SetTemperature(v); }));
    add(by_hand<L, float>("Light.Range", Kind::Number, [](const L& c) { return c.GetRange(); }, [](L& c, float v) { c.SetRange(v); }));
    add(by_hand<L, float>("Light.Inner Angle", Kind::Number, [](const L& c) { return c.GetSpotAngles().x; }, [](L& c, float v) { c.SetSpotAngles(v, c.GetSpotAngles().y); }));
    add(by_hand<L, float>("Light.Outer Angle", Kind::Number, [](const L& c) { return c.GetSpotAngles().y; }, [](L& c, float v) { c.SetSpotAngles(c.GetSpotAngles().x, v); }));
    add(by_hand<L, bool>("Light.Casts Shadow", Kind::YesNo, [](const L& c) { return c.GetCastShadow(); }, [](L& c, bool v) { c.SetCastShadow(v); }));
    add(by_hand<L, float>("Light.Shadow Softness", Kind::Number, [](const L& c) { return c.GetShadowFilterRadius(); }, [](L& c, float v) { c.SetShadowFilterRadius(v); }));
    add(by_hand<L, float>("Light.Volumetric", Kind::Number, [](const L& c) { return c.GetVolumetricIntensity(); }, [](L& c, float v) { c.SetVolumetricIntensity(v); }));

    using M = MeshRendererComponent;
    add(by_hand<M, glm::vec4>("Mesh.Color", Kind::Color, [](const M& c) { return c.GetColor(); }, [](M& c, const glm::vec4& v) { c.SetColor(v); }));
    add(by_hand<M, float>("Mesh.Metallic", Kind::Number, [](const M& c) { return c.GetMetallic(); }, [](M& c, float v) { c.SetMetallic(v); }));
    add(by_hand<M, float>("Mesh.Roughness", Kind::Number, [](const M& c) { return c.GetRoughness(); }, [](M& c, float v) { c.SetRoughness(v); }));
    add(by_hand<M, glm::vec3>("Mesh.Emissive", Kind::Color, [](const M& c) { return c.GetEmissive(); }, [](M& c, const glm::vec3& v) { c.SetEmissive(v); }));
    add(by_hand<M, float>("Mesh.Emissive Strength", Kind::Number, [](const M& c) { return c.GetEmissiveIntensity(); }, [](M& c, float v) { c.SetEmissiveIntensity(v); }));
    add(by_hand<M, float>("Mesh.Seen Up To", Kind::Number, [](const M& c) { return c.GetMaxViewDistance(); }, [](M& c, float v) { c.SetMaxViewDistance(v); }));
    add(by_hand<M, std::string>("Mesh.Material", Kind::Text, [](const M& c) { return c.GetMaterialPath(); }, [](M& c, const std::string& v) { c.SetMaterialPath(v); }));

    using S = AudioSourceComponent;
    add(by_hand<S, bool>("Sound.Playing", Kind::YesNo, [](const S& c) { return c.IsPlaying(); }, [](S& c, bool v) { c.SetPlaying(v); }));
    add(by_hand<S, float>("Sound.Volume", Kind::Number, [](const S& c) { return c.GetVolume(); }, [](S& c, float v) { c.SetVolume(v); }));
    add(by_hand<S, float>("Sound.Pitch", Kind::Number, [](const S& c) { return c.GetPitch(); }, [](S& c, float v) { c.SetPitch(v); }));
    add(by_hand<S, float>("Sound.Radius", Kind::Number, [](const S& c) { return c.GetRadius(); }, [](S& c, float v) { c.SetRadius(v); }));
    add(by_hand<S, bool>("Sound.Loops", Kind::YesNo, [](const S& c) { return c.IsLooping(); }, [](S& c, bool v) { c.SetLooping(v); }));

    using C = CameraComponent;
    add(by_hand<C, float>("Camera.Field of View", Kind::Number, [](const C& c) { return c.GetFOV(); }, [](C& c, float v) { c.SetFOV(v); }));
    add(by_hand<C, float>("Camera.Far Plane", Kind::Number, [](const C& c) { return c.GetFarPlane(); }, [](C& c, float v) { c.SetFarPlane(v); }));

    using F = FogVolumeComponent;
    add(by_hand<F, glm::vec3>("Fog.Size", Kind::Vector, [](const F& c) { return c.GetSize(); }, [](F& c, const glm::vec3& v) { c.SetSize(v); }));
    add(by_hand<F, glm::vec3>("Fog.Color", Kind::Color, [](const F& c) { return c.GetColor(); }, [](F& c, const glm::vec3& v) { c.SetColor(v); }));
    add(by_hand<F, float>("Fog.Density", Kind::Number, [](const F& c) { return c.GetDensity(); }, [](F& c, float v) { c.SetDensity(v); }));
    add(by_hand<F, glm::vec3>("Fog.Glow", Kind::Color, [](const F& c) { return c.GetGlow(); }, [](F& c, const glm::vec3& v) { c.SetGlow(v); }));
    add(by_hand<F, float>("Fog.Edge", Kind::Number, [](const F& c) { return c.GetEdge(); }, [](F& c, float v) { c.SetEdge(v); }));

    using W = WaterComponent;
    add(by_hand<W, glm::vec3>("Water.Deep Color", Kind::Color, [](const W& c) { return c.GetDeepColor(); }, [](W& c, const glm::vec3& v) { c.SetDeepColor(v); }));
    add(by_hand<W, glm::vec3>("Water.Shallow Color", Kind::Color, [](const W& c) { return c.GetShallowColor(); }, [](W& c, const glm::vec3& v) { c.SetShallowColor(v); }));
    add(by_hand<W, float>("Water.Wave Height", Kind::Number, [](const W& c) { return c.GetWaveHeight(); }, [](W& c, float v) { c.SetWaveHeight(v); }));
    add(by_hand<W, float>("Water.Wave Speed", Kind::Number, [](const W& c) { return c.GetWaveSpeed(); }, [](W& c, float v) { c.SetWaveSpeed(v); }));
    add(by_hand<W, float>("Water.Clarity", Kind::Number, [](const W& c) { return c.GetClarity(); }, [](W& c, float v) { c.SetClarity(v); }));

    reflected<ParticleEmitterComponent>(all, "Particles", [](const Entity& o) { return o.GetParticleEmitterComponent(); },
                                        [](Entity& o) { return o.GetParticleEmitterComponent(); });
    reflected<SkinnedMeshComponent>(all, "Character", [](const Entity& o) { return o.GetSkinnedMeshComponent(); },
                                    [](Entity& o) { return o.GetSkinnedMeshComponent(); });
    reflected<NpcAgentComponent>(all, "Agent", [](const Entity& o) { return o.GetNpcAgentComponent(); },
                                 [](Entity& o) { return o.GetNpcAgentComponent(); });

    // The gameplay components.
    ecs::register_all_components();
    for (const ecs::AuthorableComponent& c : ecs::authorable_components()) {
        const auto* fields = c.type ? c.type : c.named;
        if (!fields) continue;
        for (const auto& f : fields->fields) {
            if (kind_of(f) == Kind::None) continue;
            const auto of = c.get;
            add({{std::string(c.name) + "." + f.name, kind_of(f)},
                 [f, of](const scene::Entity&, ecs::World* w, unsigned e, PropertyValue& out) {
                     const void* p = w ? of(*w, static_cast<ecs::Entity>(e)) : nullptr;
                     if (p) read_field(f, p, out);
                     return p != nullptr;
                 },
                 [f, of](scene::Entity&, ecs::World* w, unsigned e, const PropertyValue& in) {
                     void* p = w ? of(*w, static_cast<ecs::Entity>(e)) : nullptr;
                     if (p) write_field(f, p, in);
                     return p != nullptr;
                 }});
        }
    }
    return all;
}

const std::vector<Entry>& entries() { static const std::vector<Entry> all = all_entries(); return all; }

const Entry* find(const std::string& name) {
    static const std::unordered_map<std::string, const Entry*> by_name = [] {
        std::unordered_map<std::string, const Entry*> m;
        for (const Entry& e : entries()) m.emplace(e.property.name, &e);
        return m;
    }();
    const auto it = by_name.find(name);
    return it != by_name.end() ? it->second : nullptr;
}

}  // namespace

const std::vector<ObjectProperty>& object_properties() {
    static const std::vector<ObjectProperty> all = [] {
        std::vector<ObjectProperty> v;
        for (const Entry& e : entries()) v.push_back(e.property);
        return v;
    }();
    return all;
}

PropertyKind property_kind(const std::string& name) {
    const Entry* e = find(name);
    return e ? e->property.kind : PropertyKind::None;
}

bool get_property(const scene::Entity& object, ecs::World* world, unsigned entity, const std::string& name, PropertyValue& out) {
    const Entry* e = find(name);
    return e && e->get(object, world, entity, out);
}

bool set_property(scene::Entity& object, ecs::World* world, unsigned entity, const std::string& name, const PropertyValue& value) {
    const Entry* e = find(name);
    return e && finite(value) && e->set(object, world, entity, value);
}

}  // namespace schizo::editor
