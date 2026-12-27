#include "shape_cache.h"

namespace schizo::physics {

ShapeCache& collider_cache() {
    static ShapeCache* c = new ShapeCache("GWSSHAP1", ".shape", "collision shape");   // never destroyed: a thread may still be writing when the program ends
    return *c;
}

}  // namespace schizo::physics
