#pragma once

// ====================
// The same plate in every model format
// ====================
//
// For modelimport_check (what the importers read) and model_check (what the
// editor draws): one face with a picture on it, written as OBJ, glTF, FBX, USD
// and USDZ. 1 m wide, 2 m high, standing, its front towards +Z. The picture shows
// what is up and left: red above, blue below, a white square at the top left.

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace testmodels {

inline const std::vector<uint8_t> kPicture = {   // a PNG of 64 x 128
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x40,
    0x00, 0x00, 0x00, 0x80, 0x08, 0x02, 0x00, 0x00, 0x00, 0x34, 0xe3, 0xf8, 0x3d, 0x00, 0x00, 0x00, 0xeb, 0x49, 0x44, 0x41,
    0x54, 0x78, 0x9c, 0xd5, 0xce, 0x41, 0x11, 0x80, 0x30, 0x00, 0xc0, 0xb0, 0xae, 0x42, 0x36, 0x23, 0xf8, 0x3f, 0x50, 0x35,
    0x3c, 0xc0, 0x63, 0xd7, 0x28, 0xc8, 0xd8, 0x7b, 0xf3, 0xd5, 0xb3, 0x16, 0xa7, 0x49, 0x9c, 0xc4, 0x49, 0x9c, 0xc4, 0x49,
    0x9c, 0xc4, 0x49, 0x9c, 0xc4, 0x49, 0x9c, 0xc4, 0x49, 0x9c, 0xc4, 0x49, 0x9c, 0xc4, 0x49, 0x9c, 0xc4, 0x49, 0x9c, 0xc4,
    0x49, 0xdc, 0xb8, 0xe7, 0xa4, 0x4c, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24,
    0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2,
    0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e,
    0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0xc6, 0xbc, 0x6e, 0xca, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2,
    0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e,
    0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24,
    0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2,
    0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e,
    0xe2, 0x24, 0x4e, 0xe2, 0x24, 0x4e, 0xe2, 0x3c, 0x1d, 0xf8, 0xeb, 0x05, 0xd3, 0x3a, 0x07, 0x28, 0x94, 0x2b, 0xb2, 0xb4,
    0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};

struct V3 { double x, y, z; };

struct Face { V3 corner[4]; V3 normal; };        // metres, Y up; counter-clockwise seen from the front
inline const Face kPlate   = {{{-0.5, 0, 0}, {0.5, 0, 0}, {0.5, 2, 0}, {-0.5, 2, 0}}, {0, 0, 1}};
inline const Face kSlanted = {{{-0.5, 0, 0}, {0.5, 0, 0}, {0.5, 2, 1}, {-0.5, 2, 1}}, {0, -0.4472135955, 0.8944271910}};

/// What the file says.
struct How {
    const Face* face = &kPlate;
    bool        z_up = false;                    // the file has Z up, not Y
    double      unit = 1.0;                      // metres in one of its units
    bool        says_unit = true;                // USD: false leaves it out
    std::string picture = "updown.png";          // the name in the file; empty = none
    bool        inside = false;                  // FBX: the picture is in the file
    std::string colour;                          // "0.2,0.4,0.6"; empty = not written
    bool        placed = false;                  // on a node moved by 1, 2, 3, turned 90 degrees about Y, scaled by -2, 1, 0.5
    bool        left_handed = false;             // USD: the front is clockwise
    bool        normals = true;                  // USD: false leaves them out
    std::string more;                            // USD: written into the mesh as it is
};

inline std::string num(double v) { char b[32]; std::snprintf(b, sizeof b, "%.9g", v); return b; }

inline std::string base64(const std::vector<uint8_t>& d) {
    static const char* k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string s;
    for (size_t i = 0; i < d.size(); i += 3) {
        const uint32_t v = uint32_t(d[i]) << 16 | (i + 1 < d.size() ? uint32_t(d[i + 1]) << 8 : 0u) | (i + 2 < d.size() ? uint32_t(d[i + 2]) : 0u);
        s += k[v >> 18]; s += k[v >> 12 & 63];
        s += i + 1 < d.size() ? k[v >> 6 & 63] : '=';
        s += i + 2 < d.size() ? k[v & 63] : '=';
    }
    return s;
}

inline std::string unbase64(const std::string& s) {
    static const std::string k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    uint32_t bits = 0;
    int have = 0;
    for (const char c : s) {
        const size_t v = k.find(c);
        if (v == std::string::npos) continue;
        bits = bits << 6 | static_cast<uint32_t>(v);
        have += 6;
        if (have >= 8) { have -= 8; out += static_cast<char>(bits >> have & 0xff); }
    }
    return out;
}

/// A point or a direction of the face as the file has it.
inline V3 in_file(V3 p, const How& h, bool direction) {
    const double k = direction ? 1.0 : 1.0 / h.unit;
    return h.z_up ? V3{p.x * k, -p.z * k, p.y * k} : V3{p.x * k, p.y * k, p.z * k};
}

// v = 0 is the bottom of the picture in OBJ, FBX and USD.
inline std::string obj(const How& h, const std::string& mtl_name) {
    std::string s = "mtllib " + mtl_name + "\n";
    for (const V3& c : h.face->corner) s += "v " + num(c.x) + " " + num(c.y) + " " + num(c.z) + "\n";
    s += "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nvn " + num(h.face->normal.x) + " " + num(h.face->normal.y) + " " + num(h.face->normal.z);
    return s + "\nusemtl The paint\nf 1/1/1 2/2/1 3/3/1 4/4/1\n";
}
inline std::string mtl(const How& h) {
    return "newmtl The paint\nKd 1 1 1\n" + (h.picture.empty() ? std::string() : "map_Kd " + h.picture + "\n");
}

// glTF has v = 0 at the top.
/// How a glTF keeps the numbers of the plate.
struct Kept {
    int              mode = 4;                       // 4 = a list of triangles, 5 = a strip, 6 = a fan
    std::vector<int> order = {0, 1, 2, 0, 2, 3};     // its corners
    int              index_bytes = 2;                // 1, 2 or 4; 0 = no list of indices, the points lie in that order
    bool             mixed = false;                  // everything about one point side by side
};

inline std::string gltf(const How& h, const Kept& k = {}) {
    static const double uv[4][2] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};
    const std::vector<int> points = k.index_bytes ? std::vector<int>{0, 1, 2, 3} : k.order;
    const size_t n = points.size();
    std::vector<uint8_t> b;
    auto put = [&](const void* p, size_t size) { const uint8_t* c = static_cast<const uint8_t*>(p); b.insert(b.end(), c, c + size); };
    auto f = [&](std::initializer_list<double> v) { for (const double d : v) { const float x = static_cast<float>(d); put(&x, 4); } };
    auto kind = [&](int c, int i) {
        const V3 v = i == 0 ? h.face->corner[c] : h.face->normal;
        i == 2 ? f({uv[c][0], uv[c][1]}) : f({v.x, v.y, v.z});
    };
    if (k.mixed) { for (const int c : points) for (int i = 0; i < 3; ++i) kind(c, i); }
    else         { for (int i = 0; i < 3; ++i) for (const int c : points) kind(c, i); }
    if (k.index_bytes) for (const int c : k.order) put(&c, static_cast<size_t>(k.index_bytes));
    auto s = [](size_t v) { return std::to_string(v); };
    const size_t at[3] = {0, 12, 24}, size[3] = {12, 12, 8};
    std::string views, lists;
    for (size_t i = 0; i < 3; ++i) {
        if (!k.mixed)    views += (i ? "," : "") + (R"({"buffer":0,"byteOffset":)" + s(at[i] * n)) + R"(,"byteLength":)" + s(size[i] * n) + "}";
        else if (i == 0) views = R"({"buffer":0,"byteLength":)" + s(32 * n) + R"(,"byteStride":32})";
        lists += (i ? "," : "") + (R"({"bufferView":)" + s(k.mixed ? 0 : i)) + R"(,"byteOffset":)" + s(k.mixed ? at[i] : 0) + R"(,"componentType":5126,"count":)" + s(n)
               + (i == 0 ? R"(,"min":[-0.5,0,0],"max":[0.5,2,1])" : "") + R"(,"type":")" + (i == 2 ? "VEC2" : "VEC3") + "\"}";
    }
    if (k.index_bytes) {
        views += R"(,{"buffer":0,"byteOffset":)" + s(32 * n) + R"(,"byteLength":)" + s(k.order.size() * static_cast<size_t>(k.index_bytes)) + "}";
        lists += R"(,{"bufferView":)" + s(k.mixed ? 1 : 3) + R"(,"componentType":)" + (k.index_bytes == 1 ? "5121" : k.index_bytes == 2 ? "5123" : "5125") + R"(,"count":)" + s(k.order.size()) + R"(,"type":"SCALAR"})";
    }
    return R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],
"meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1,"TEXCOORD_0":2},"mode":)" + s(static_cast<size_t>(k.mode)) + (k.index_bytes ? R"(,"indices":3)" : "") + R"(,"material":0}]}],
"materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0},"metallicFactor":0,"roughnessFactor":1}}],
"textures":[{"source":0}],"images":[{"uri":")" + h.picture + R"("}],
"bufferViews":[)" + views + R"(],
"accessors":[)" + lists + R"(],
"buffers":[{"byteLength":)" + s(b.size()) + R"(,"uri":"data:application/octet-stream;base64,)" + base64(b) + "\"}]}";
}

/// Takes the numbers out of a glTF that has them as text, and puts `uri` there: the name of
/// the file for them, or nothing.
inline std::string take_numbers(std::string& s, const std::string& uri) {
    const std::string head = R"(,"uri":"data:application/octet-stream;base64,)";
    const size_t from = s.find(head), to = s.find('"', from + head.size());
    const std::string numbers = unbase64(s.substr(from + head.size(), to - from - head.size()));
    s.replace(from, to + 1 - from, uri.empty() ? "" : R"(,"uri":")" + uri + "\"");
    return numbers;
}

/// The same as one binary file.
inline std::string glb(std::string s) {
    std::string numbers = take_numbers(s, "");
    while (s.size() % 4) s += ' ';
    while (numbers.size() % 4) numbers += '\0';
    auto u32 = [](size_t v) { const uint32_t x = static_cast<uint32_t>(v); return std::string(reinterpret_cast<const char*>(&x), 4); };
    return "glTF" + u32(2) + u32(28 + s.size() + numbers.size()) + u32(s.size()) + "JSON" + s + u32(numbers.size()) + std::string("BIN\0", 4) + numbers;
}

// FBX as text (7.4). The absolute name is one of another computer, as always.
inline std::string fbx(const How& h) {
    std::string points, normals;
    for (int i = 0; i < 4; ++i) {
        const V3 p = in_file(h.face->corner[i], h, false), n = in_file(h.face->normal, h, true);
        points  += (i ? "," : "") + num(p.x) + "," + num(p.y) + "," + num(p.z);
        normals += (i ? "," : "") + num(n.x) + "," + num(n.y) + "," + num(n.z);
    }
    auto prop = [](const char* name, const std::string& v) { return std::string("\t\tP: \"") + name + "\", \"int\", \"Integer\", \"\"," + v + "\n"; };
    std::string s = "; FBX 7.4.0 project file\nFBXHeaderExtension:  {\n\tFBXHeaderVersion: 1003\n\tFBXVersion: 7400\n}\nGlobalSettings:  {\n\tVersion: 1000\n\tProperties70:  {\n";
    s += prop("UpAxis", h.z_up ? "2" : "1") + prop("UpAxisSign", "1") + prop("FrontAxis", h.z_up ? "1" : "2") + prop("FrontAxisSign", h.z_up ? "-1" : "1")
       + prop("CoordAxis", "0") + prop("CoordAxisSign", "1");
    s += "\t\tP: \"UnitScaleFactor\", \"double\", \"Number\", \"\"," + num(h.unit * 100.0) + "\n\t}\n}\nObjects:  {\n"
         "\tGeometry: 100, \"Geometry::Plate\", \"Mesh\" {\n\t\tVertices: *12 {\n\t\t\ta: " + points + "\n\t\t}\n\t\tPolygonVertexIndex: *4 {\n\t\t\ta: 0,1,2,-4\n\t\t}\n\t\tGeometryVersion: 124\n"
         "\t\tLayerElementNormal: 0 {\n\t\t\tVersion: 101\n\t\t\tName: \"\"\n\t\t\tMappingInformationType: \"ByPolygonVertex\"\n\t\t\tReferenceInformationType: \"Direct\"\n\t\t\tNormals: *12 {\n\t\t\t\ta: " + normals + "\n\t\t\t}\n\t\t}\n"
         "\t\tLayerElementUV: 0 {\n\t\t\tVersion: 101\n\t\t\tName: \"map1\"\n\t\t\tMappingInformationType: \"ByPolygonVertex\"\n\t\t\tReferenceInformationType: \"IndexToDirect\"\n\t\t\tUV: *8 {\n\t\t\t\ta: 0,0,1,0,1,1,0,1\n\t\t\t}\n\t\t\tUVIndex: *4 {\n\t\t\t\ta: 0,1,2,3\n\t\t\t}\n\t\t}\n"
         "\t\tLayerElementMaterial: 0 {\n\t\t\tVersion: 101\n\t\t\tName: \"\"\n\t\t\tMappingInformationType: \"AllSame\"\n\t\t\tReferenceInformationType: \"IndexToDirect\"\n\t\t\tMaterials: *1 {\n\t\t\t\ta: 0\n\t\t\t}\n\t\t}\n"
         "\t\tLayer: 0 {\n\t\t\tVersion: 100\n";
    for (const char* t : {"LayerElementNormal", "LayerElementMaterial", "LayerElementUV"}) s += std::string("\t\t\tLayerElement:  {\n\t\t\t\tType: \"") + t + "\"\n\t\t\t\tTypedIndex: 0\n\t\t\t}\n";
    s += "\t\t}\n\t}\n\tModel: 200, \"Model::Plate\", \"Mesh\" {\n\t\tVersion: 232\n";
    if (h.placed)
        s += "\t\tProperties70:  {\n\t\t\tP: \"Lcl Translation\", \"Lcl Translation\", \"\", \"A\"," + num(1 / h.unit) + "," + num(2 / h.unit) + "," + num(3 / h.unit) +
             "\n\t\t\tP: \"Lcl Rotation\", \"Lcl Rotation\", \"\", \"A\",0,90,0\n\t\t\tP: \"Lcl Scaling\", \"Lcl Scaling\", \"\", \"A\",-2,1,0.5\n\t\t}\n";
    s += "\t\tShading: T\n\t\tCulling: \"CullingOff\"\n\t}\n\tMaterial: 300, \"Material::Plate\", \"\" {\n\t\tVersion: 102\n\t\tShadingModel: \"phong\"\n\t\tMultiLayer: 0\n\t\tProperties70:  {\n";
    if (!h.colour.empty()) s += "\t\t\tP: \"DiffuseColor\", \"Color\", \"\", \"A\"," + h.colour + "\n";
    s += "\t\t}\n\t}\n";
    if (!h.picture.empty()) {
        s += "\tVideo: 500, \"Video::Picture\", \"Clip\" {\n\t\tType: \"Clip\"\n\t\tUseMipMap: 0\n\t\tFilename: \"C:\\elsewhere\\picture.png\"\n\t\tRelativeFilename: \"" + h.picture + "\"\n";
        if (h.inside) s += "\t\tContent: ,\n\t\t\t\"" + base64(kPicture) + "\"\n";
        s += "\t}\n\tTexture: 400, \"Texture::Picture\", \"\" {\n\t\tType: \"TextureVideoClip\"\n\t\tVersion: 202\n\t\tTextureName: \"Texture::Picture\"\n\t\tMedia: \"Video::Picture\"\n\t\tFileName: \"C:\\elsewhere\\picture.png\"\n\t\tRelativeFilename: \"" + h.picture + "\"\n\t}\n";
    }
    s += "}\nConnections:  {\n\tC: \"OO\",200,0\n\tC: \"OO\",100,200\n\tC: \"OO\",300,200\n";
    if (!h.picture.empty()) s += "\tC: \"OP\",400,300, \"DiffuseColor\"\n\tC: \"OO\",500,400\n";
    return s + "}\n";
}

inline std::string usda(const How& h) {
    std::string points, normals;
    for (int i = 0; i < 4; ++i) {
        const V3 p = in_file(h.face->corner[i], h, false), n = in_file(h.face->normal, h, true);
        const std::string comma = i ? ", " : "";
        points  += comma + "(" + num(p.x) + ", " + num(p.y) + ", " + num(p.z) + ")";
        normals += comma + "(" + num(n.x) + ", " + num(n.y) + ", " + num(n.z) + ")";
    }
    std::string s = "#usda 1.0\n(\n    defaultPrim = \"root\"\n";
    if (h.says_unit) s += "    metersPerUnit = " + num(h.unit) + "\n";
    s += std::string("    upAxis = \"") + (h.z_up ? "Z" : "Y") + "\"\n)\ndef Xform \"root\"\n{\n    def Mesh \"plate\"\n    {\n";
    if (h.placed)
        s += "        double3 xformOp:translate = (" + num(1 / h.unit) + ", " + num(2 / h.unit) + ", " + num(3 / h.unit) + ")\n        float3 xformOp:rotateXYZ = (0, 90, 0)\n        float3 xformOp:scale = (-2, 1, 0.5)\n"
             "        uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateXYZ\", \"xformOp:scale\"]\n";
    if (h.left_handed) s += "        uniform token orientation = \"leftHanded\"\n";
    s += std::string("        int[] faceVertexCounts = [4]\n        int[] faceVertexIndices = ") + (h.left_handed ? "[0, 3, 2, 1]" : "[0, 1, 2, 3]") + "\n        point3f[] points = [" + points + "]\n";
    if (h.normals) s += "        normal3f[] normals = [" + normals + "] ( interpolation = \"vertex\" )\n";
    s += "        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] ( interpolation = \"vertex\" )\n        rel material:binding = </root/paint>\n" + h.more + "    }\n"
         "    def Material \"paint\"\n    {\n        token outputs:surface.connect = </root/paint/surface.outputs:surface>\n        def Shader \"surface\"\n        {\n            uniform token info:id = \"UsdPreviewSurface\"\n";
    if (!h.picture.empty())     s += "            color3f inputs:diffuseColor.connect = </root/paint/picture.outputs:rgb>\n";
    else if (!h.colour.empty()) s += "            color3f inputs:diffuseColor = (" + h.colour + ")\n";
    s += "            token outputs:surface\n        }\n";
    if (!h.picture.empty())
        s += "        def Shader \"picture\"\n        {\n            uniform token info:id = \"UsdUVTexture\"\n            asset inputs:file = @" + h.picture + "@\n            float2 inputs:st.connect = </root/paint/st.outputs:result>\n            float3 outputs:rgb\n        }\n"
             "        def Shader \"st\"\n        {\n            uniform token info:id = \"UsdPrimvarReader_float2\"\n            string inputs:varname = \"st\"\n            float2 outputs:result\n        }\n";
    return s + "    }\n    def Material \"other\"\n    {\n        token outputs:surface.connect = </root/other/surface.outputs:surface>\n        def Shader \"surface\"\n        {\n            uniform token info:id = \"UsdPreviewSurface\"\n            color3f inputs:diffuseColor = (0.1, 0.9, 0.1)\n            token outputs:surface\n        }\n    }\n}\n";
}

/// A zip without compression whose files begin at multiples of 64, which is what a USDZ is.
inline std::string usdz(const std::vector<std::pair<std::string, std::string>>& files) {
    auto le = [](std::string& s, uint32_t v, int bytes) { for (int i = 0; i < bytes; ++i) s += static_cast<char>(v >> (8 * i) & 0xff); };
    std::string data, central;
    for (const auto& [name, body] : files) {
        uint32_t crc = ~0u;
        for (const char c : body) { crc ^= static_cast<uint8_t>(c); for (int k = 0; k < 8; ++k) crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320u : 0u); }
        const uint32_t pad = static_cast<uint32_t>(64 - (data.size() + 30 + name.size() + 4) % 64) % 64;
        std::string extra; le(extra, 0x1986, 2); le(extra, pad, 2); extra.append(pad, '\0');
        std::string head; le(head, 20, 2); le(head, 0, 4); le(head, 0, 4); le(head, ~crc, 4);
        const uint32_t size = static_cast<uint32_t>(body.size());
        le(head, size, 4); le(head, size, 4); le(head, static_cast<uint32_t>(name.size()), 2); le(head, static_cast<uint32_t>(extra.size()), 2);
        central += "PK\1\2"; le(central, 20, 2); central += head; le(central, 0, 2); le(central, 0, 2); le(central, 0, 2); le(central, 0, 4);
        le(central, static_cast<uint32_t>(data.size()), 4); central += name + extra;
        data += "PK\3\4" + head + name + extra + body;
    }
    std::string end = "PK\5\6"; le(end, 0, 4); le(end, static_cast<uint32_t>(files.size()), 2); le(end, static_cast<uint32_t>(files.size()), 2);
    le(end, static_cast<uint32_t>(central.size()), 4); le(end, static_cast<uint32_t>(data.size()), 4); le(end, 0, 2);
    return data + central + end;
}
inline std::string picture_text() { return std::string(kPicture.begin(), kPicture.end()); }

inline void write(const std::filesystem::path& p, const std::string& s) {
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    std::ofstream(p, std::ios::binary).write(s.data(), static_cast<std::streamsize>(s.size()));
}

inline std::string utf8_name(const std::filesystem::path& p) { const std::u8string s = p.generic_u8string(); return std::string(s.begin(), s.end()); }

/// The plate in the ways a glTF can be kept, the numbers and the picture as files with a
/// space in their names first.
inline std::vector<std::string> write_gltf_ways(const std::filesystem::path& folder) {
    How beside, text;
    beside.picture = "My%20picture.png";
    text.picture = "data:image/png;base64," + base64(kPicture);
    std::string s = gltf(beside);
    write(folder / "My numbers.bin", take_numbers(s, "My%20numbers.bin"));
    write(folder / "My picture.png", picture_text());
    write(folder / "beside.gltf", s);
    write(folder / "text.gltf", gltf(text));
    write(folder / "binary.glb", glb(gltf(text)));
    write(folder / "no_list.gltf", gltf(beside, {4, {0, 1, 2, 0, 2, 3}, 0, false}));
    write(folder / "strip.gltf", gltf(beside, {5, {1, 2, 0, 3}, 4, false}));
    write(folder / "fan.gltf", gltf(beside, {6, {0, 1, 2, 3}, 0, false}));
    write(folder / "mixed.gltf", gltf(beside, {4, {0, 1, 2, 0, 2, 3}, 1, true}));
    // A mesh of points before the plate, on a node after it and somewhere else.
    s = gltf(beside);
    auto swap = [&](const std::string& a, const std::string& b) { s.replace(s.find(a), a.size(), b); };
    swap(R"("scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}])", R"("scenes":[{"nodes":[0,1]}],"nodes":[{"mesh":1},{"mesh":0,"translation":[10,0,0]}])");
    swap(R"("meshes":[)", R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"mode":0}]},)");
    write(folder / "points.gltf", s);
    std::vector<std::string> names;
    for (const char* n : {"beside.gltf", "text.gltf", "binary.glb", "no_list.gltf", "strip.gltf", "fan.gltf", "mixed.gltf", "points.gltf"})
        names.push_back(utf8_name(folder / n));
    return names;
}

/// Files that have less than they say: the numbers are not there, cut off, or fewer.
inline std::vector<std::string> write_gltf_broken(const std::filesystem::path& folder) {
    std::string s = gltf(How{});
    const std::string numbers = take_numbers(s, "not here.bin");
    write(folder / "no_numbers.gltf", s);
    s = gltf(How{});
    take_numbers(s, "short.bin");
    write(folder / "short.bin", numbers.substr(0, 100));
    write(folder / "short_numbers.gltf", s);
    s = gltf(How{});
    const std::string count = R"("count":4)";
    for (size_t i = s.find(count); i != std::string::npos; i = s.find(count, i + 1)) s.insert(i + count.size(), "0000000");
    write(folder / "fewer_numbers.gltf", s);
    s = glb(gltf(How{}));
    write(folder / "short.glb", s.substr(0, s.size() - 40));
    s = gltf(How{});
    take_numbers(s, "Stra\xDF" "e.bin");                // a name as Windows wrote it long ago, not UTF-8
    write(folder / "old_name.gltf", s);
    std::vector<std::string> names;
    for (const char* n : {"no_numbers.gltf", "short_numbers.gltf", "fewer_numbers.gltf", "short.glb", "old_name.gltf"}) names.push_back(utf8_name(folder / n));
    return names;
}

/// The plate in every format, in `folder`; returns the files, the glTF first.
inline std::vector<std::string> write_plates(const std::filesystem::path& folder) {
    How h, cm, z_cm, z_inside, in_zip;
    cm.unit = z_cm.unit = z_inside.unit = 0.01;
    z_cm.z_up = z_inside.z_up = z_inside.inside = true;
    in_zip.picture = "textures/inside.png";
    write(folder / "updown.png", picture_text());
    write(folder / "plate.gltf", gltf(h));
    write(folder / "plate.obj", obj(h, "plate.mtl"));
    write(folder / "plate.mtl", mtl(h));
    write(folder / "plate.fbx", fbx(cm));
    write(folder / "plate_z_inside.fbx", fbx(z_inside));
    write(folder / "plate.usda", usda(h));
    write(folder / "plate_z_cm.usda", usda(z_cm));
    write(folder / "plate.usdz", usdz({{"plate.usda", usda(in_zip)}, {"textures/inside.png", picture_text()}}));
    std::vector<std::string> names;
    for (const char* n : {"plate.gltf", "plate.obj", "plate.fbx", "plate_z_inside.fbx", "plate.usda", "plate_z_cm.usda", "plate.usdz"})
        names.push_back(utf8_name(folder / n));
    return names;
}

}  // namespace testmodels
