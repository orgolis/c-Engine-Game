// The sun's shadow maps as a pass is told of them (SunMapSet, sun_maps.h).
#ifndef SUN_MAPS_GLSL
#define SUN_MAPS_GLSL
struct SunMaps {
    vec4 rows[9];   // map i: a place to across, down and deep in it, each 0..1
    vec4 about;     // maps (0: the sun throws no shadow), metres they are deep, texels across
};
#endif
