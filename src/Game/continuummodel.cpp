// Models of other games' things as Hiili cells (Game/continuumshapes.hpp): a .vox read cell for cell (or scaled), a glTF's
// triangles sampled into cells. The files are strangers': every count, offset and size is checked before it is used, and
// what is too big is refused.
#include "Game/continuumshapes.hpp"

#include "Game/continuumsculpt.hpp"

#include "Game/continuumencounter.hpp"
#include "tinygltf/json.hpp"

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_MAX_DIMENSIONS 4096
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "stb/stb_image.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <unordered_map>

namespace Tomulo {
    namespace Continuum {
        namespace {
            using Json = nlohmann::json;
            constexpr int S = Sculpt::Side;

            uint32_t u32(const std::string& b, size_t at) {
                uint32_t v = 0;
                for (int i = 0; i < 4; i++) v |= static_cast<uint32_t>(static_cast<unsigned char>(b[at + static_cast<size_t>(i)])) << (8 * i);
                return v;
            }
            // Hiili's cells by the name a sculpture's record gives them (Sculpt::cellName).
            const std::map<std::string, uint8_t>& cellsByName() {
                static const std::map<std::string, uint8_t> names = [] {
                    std::map<std::string, uint8_t> out;
                    for (int m = 1; m < Terrain::MaterialCount; m++) {
                        if (m != Terrain::Water) out[Sculpt::cellName(static_cast<uint8_t>(m))] = static_cast<uint8_t>(m);
                    }
                    for (int s = 0; s < Sculpt::WoolShades; s++) out[Sculpt::cellName(Sculpt::woolCell(s))] = Sculpt::woolCell(s);
                    return out;
                }();
                return names;
            }
            float srgbToLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
            int linearToSrgbByte(float c) {
                c = std::clamp(c, 0.0f, 1.0f);
                const float s = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
                return static_cast<int>(std::lround(s * 255.0f));
            }
            // The nearest cell of an sRGB colour, remembered by its 5 bits a channel.
            struct Nearest {
                std::unordered_map<uint32_t, uint8_t> known;
                uint8_t operator()(int r, int g, int b) {
                    const uint32_t key = static_cast<uint32_t>(r >> 3) << 10 | static_cast<uint32_t>(g >> 3) << 5 | static_cast<uint32_t>(b >> 3);
                    const auto found = known.find(key);
                    if (found != known.end()) return found->second;
                    const uint8_t cell = nearestCell(r, g, b);
                    known[key] = cell;
                    return cell;
                }
            };

            // ---- .vox ----
            struct Voxels {
                int size[3] = {0, 0, 0};
                std::vector<uint32_t> xyzi;
                std::vector<uint32_t> rgba;
            };
            bool readVoxels(const std::string& bytes, int most, Voxels& v, std::string& error) {
                if (bytes.size() < 20 || bytes.compare(0, 4, "VOX ") != 0 || bytes.compare(8, 4, "MAIN") != 0) {
                    error = "not a .vox file";
                    return false;
                }
                for (size_t at = 20; at + 12 <= bytes.size();) {
                    const std::string id = bytes.substr(at, 4);
                    const uint32_t content = u32(bytes, at + 4);
                    const size_t body = at + 12;
                    if (content > bytes.size() || body + content > bytes.size()) {
                        error = "chunk " + id + " runs past the end";
                        return false;
                    }
                    if (id == "SIZE" && content >= 12 && v.size[0] == 0) {
                        for (int a = 0; a < 3; a++) v.size[a] = static_cast<int>(std::min<uint32_t>(u32(bytes, body + 4 * static_cast<size_t>(a)), 100000u));
                        if (v.size[0] < 1 || v.size[1] < 1 || v.size[2] < 1 || v.size[0] > most || v.size[1] > most || v.size[2] > most) {
                            error = "bigger than " + std::to_string(most) + " on a side";
                            return false;
                        }
                    } else if (id == "XYZI" && v.xyzi.empty() && content >= 4) {
                        const uint32_t count = u32(bytes, body);
                        if (4 + static_cast<size_t>(count) * 4 > content) {
                            error = "bad XYZI chunk";
                            return false;
                        }
                        v.xyzi.reserve(count);
                        for (uint32_t i = 0; i < count; i++) v.xyzi.push_back(u32(bytes, body + 4 + static_cast<size_t>(i) * 4));
                    } else if (id == "RGBA") {
                        for (uint32_t i = 0; i + 4 <= content && i < 1024; i += 4) v.rgba.push_back(u32(bytes, body + i));
                    }
                    at = body + content;
                }
                if (v.size[0] == 0 || v.xyzi.empty()) {
                    error = "no voxels";
                    return false;
                }
                return true;
            }
            // Each palette index's cell: the named material, else the nearest colour (no palette: stone).
            struct VoxCells {
                const std::vector<std::string>& names;
                const std::vector<uint32_t>& rgba;
                std::map<uint8_t, uint8_t> cellOf;
                uint8_t operator()(uint8_t index) {
                    const auto known = cellOf.find(index);
                    if (known != cellOf.end()) return known->second;
                    uint8_t cell = Terrain::Rock;
                    const auto named = index >= 1 && index <= names.size() ? cellsByName().find(names[index - 1u]) : cellsByName().end();
                    if (named != cellsByName().end()) {
                        cell = named->second;
                    } else if (index >= 1 && index <= rgba.size()) {
                        const uint32_t c = rgba[index - 1u];
                        cell = nearestCell(static_cast<int>(c & 0xFF), static_cast<int>((c >> 8) & 0xFF), static_cast<int>((c >> 16) & 0xFF));
                    }
                    cellOf[index] = cell;
                    return cell;
                }
            };

            // ---- glTF ----
            struct Image {
                int w = 0, h = 0;
                std::vector<unsigned char> rgba;
            };
            struct Material {
                glm::vec4 factor = glm::vec4(1.0f);
                int image = -1;
                int texCoord = 0;
                // 0 opaque, 1 mask (cutoff), 2 blend.
                int alphaMode = 0;
                float cutoff = 0.5f;
            };
            struct Triangle {
                glm::vec3 p[3];
                glm::vec2 uv[3];
                glm::vec4 colour[3];
                int material = -1;
            };
            constexpr size_t MostTriangles = 1500000;

            bool decodeBase64(const std::string& text, size_t from, std::string& out) {
                static const std::string alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
                int table[256];
                std::fill(std::begin(table), std::end(table), -1);
                for (size_t i = 0; i < alphabet.size(); i++) table[static_cast<unsigned char>(alphabet[i])] = static_cast<int>(i);
                out.clear();
                out.reserve((text.size() - from) * 3 / 4);
                uint32_t acc = 0;
                int bits = 0;
                for (size_t i = from; i < text.size(); i++) {
                    const unsigned char c = static_cast<unsigned char>(text[i]);
                    if (c == '=') break;
                    if (table[c] < 0) {
                        if (c == '\n' || c == '\r' || c == ' ') continue;
                        return false;
                    }
                    acc = (acc << 6) | static_cast<uint32_t>(table[c]);
                    bits += 6;
                    if (bits >= 8) {
                        bits -= 8;
                        out += static_cast<char>((acc >> bits) & 0xFF);
                    }
                }
                return true;
            }
            // A data: URI's bytes (the only URIs read: nothing is fetched from where a stranger's file points).
            bool dataUri(const std::string& uri, std::string& out) {
                if (uri.compare(0, 5, "data:") != 0) return false;
                const size_t comma = uri.find(',');
                if (comma == std::string::npos || uri.substr(0, comma).find(";base64") == std::string::npos) return false;
                return decodeBase64(uri, comma + 1, out);
            }

            struct Gltf {
                Json json;
                std::vector<std::string> buffers;
                std::vector<Image> images;
                std::vector<Material> materials;
                std::vector<Triangle> triangles;
                std::string error;

                const Json* at(const Json& j, const char* key) const {
                    if (!j.is_object()) return nullptr;
                    const auto it = j.find(key);
                    return it == j.end() ? nullptr : &*it;
                }
                const Json* item(const char* list, int64_t index) const {
                    const Json* all = at(json, list);
                    if (all == nullptr || !all->is_array() || index < 0 || static_cast<size_t>(index) >= all->size()) return nullptr;
                    return &(*all)[static_cast<size_t>(index)];
                }
                static int64_t integer(const Json* j, int64_t fallback) { return j != nullptr && j->is_number_integer() ? j->get<int64_t>() : fallback; }
                static double number(const Json* j, double fallback) { return j != nullptr && j->is_number() ? j->get<double>() : fallback; }

                // A buffer view's bytes: where they start in their buffer, and how many.
                bool view(int64_t index, const std::string*& buffer, size_t& offset, size_t& length, size_t& stride) const {
                    const Json* v = item("bufferViews", index);
                    if (v == nullptr) return false;
                    const int64_t b = integer(at(*v, "buffer"), -1);
                    if (b < 0 || static_cast<size_t>(b) >= buffers.size()) return false;
                    buffer = &buffers[static_cast<size_t>(b)];
                    const int64_t o = integer(at(*v, "byteOffset"), 0), l = integer(at(*v, "byteLength"), -1), s = integer(at(*v, "byteStride"), 0);
                    if (o < 0 || l < 0 || s < 0 || s > 252 || static_cast<uint64_t>(o) + static_cast<uint64_t>(l) > buffer->size()) return false;
                    offset = static_cast<size_t>(o);
                    length = static_cast<size_t>(l);
                    stride = static_cast<size_t>(s);
                    return true;
                }
                // An accessor's values as floats (normalized integers as 0-1), `components` to an element.
                bool accessor(int64_t index, std::vector<float>& out, int& components, size_t mostCount) const {
                    const Json* a = item("accessors", index);
                    if (a == nullptr) return false;
                    const std::string type = at(*a, "type") != nullptr && at(*a, "type")->is_string() ? at(*a, "type")->get<std::string>() : "";
                    components = type == "SCALAR" ? 1 : type == "VEC2" ? 2 : type == "VEC3" ? 3 : type == "VEC4" ? 4 : 0;
                    const int64_t kind = integer(at(*a, "componentType"), 0), count = integer(at(*a, "count"), -1);
                    const size_t size = kind == 5126 || kind == 5125 ? 4 : kind == 5123 || kind == 5122 ? 2 : kind == 5121 || kind == 5120 ? 1 : 0;
                    if (components == 0 || size == 0 || count < 0 || static_cast<size_t>(count) > mostCount) return false;
                    const bool normalized = at(*a, "normalized") != nullptr && at(*a, "normalized")->is_boolean() && at(*a, "normalized")->get<bool>();
                    out.assign(static_cast<size_t>(count) * static_cast<size_t>(components), 0.0f);
                    if (at(*a, "bufferView") == nullptr) return true;
                    const std::string* buffer = nullptr;
                    size_t offset = 0, length = 0, stride = 0;
                    if (!view(integer(at(*a, "bufferView"), -1), buffer, offset, length, stride)) return false;
                    const int64_t extra = integer(at(*a, "byteOffset"), 0);
                    if (extra < 0) return false;
                    const size_t element = size * static_cast<size_t>(components);
                    if (stride == 0) stride = element;
                    if (count > 0 && static_cast<uint64_t>(extra) + static_cast<uint64_t>(stride) * static_cast<uint64_t>(count - 1) + element > length) return false;
                    const unsigned char* base = reinterpret_cast<const unsigned char*>(buffer->data()) + offset + static_cast<size_t>(extra);
                    for (int64_t i = 0; i < count; i++) {
                        const unsigned char* e = base + static_cast<size_t>(i) * stride;
                        for (int c = 0; c < components; c++) {
                            const unsigned char* p = e + static_cast<size_t>(c) * size;
                            float value = 0.0f;
                            switch (kind) {
                                case 5126: std::memcpy(&value, p, 4); break;
                                case 5125: {
                                    uint32_t u;
                                    std::memcpy(&u, p, 4);
                                    value = static_cast<float>(u);
                                    break;
                                }
                                case 5123: {
                                    uint16_t u;
                                    std::memcpy(&u, p, 2);
                                    value = normalized ? u / 65535.0f : static_cast<float>(u);
                                    break;
                                }
                                case 5122: {
                                    int16_t s;
                                    std::memcpy(&s, p, 2);
                                    value = normalized ? std::max(-1.0f, s / 32767.0f) : static_cast<float>(s);
                                    break;
                                }
                                case 5121: value = normalized ? *p / 255.0f : static_cast<float>(*p); break;
                                default: value = normalized ? std::max(-1.0f, static_cast<int8_t>(*p) / 127.0f) : static_cast<float>(static_cast<int8_t>(*p)); break;
                            }
                            if (!std::isfinite(value)) value = 0.0f;
                            out[static_cast<size_t>(i) * static_cast<size_t>(components) + static_cast<size_t>(c)] = value;
                        }
                    }
                    return true;
                }

                void loadImages() {
                    const Json* all = at(json, "images");
                    if (all == nullptr || !all->is_array()) return;
                    for (size_t i = 0; i < all->size() && i < 64; i++) {
                        Image image;
                        const Json& j = (*all)[i];
                        std::string bytes;
                        if (const Json* v = at(j, "bufferView")) {
                            const std::string* buffer = nullptr;
                            size_t offset = 0, length = 0, stride = 0;
                            if (view(integer(v, -1), buffer, offset, length, stride)) bytes = buffer->substr(offset, length);
                        } else if (const Json* uri = at(j, "uri")) {
                            if (uri->is_string()) dataUri(uri->get<std::string>(), bytes);
                        }
                        int w = 0, h = 0, n = 0;
                        if (!bytes.empty() && bytes.size() < (64u << 20)
                            && stbi_info_from_memory(reinterpret_cast<const stbi_uc*>(bytes.data()), static_cast<int>(bytes.size()), &w, &h, &n) && w > 0 && h > 0 && w <= 2048 && h <= 2048) {
                            stbi_uc* pixels = stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(bytes.data()), static_cast<int>(bytes.size()), &w, &h, &n, 4);
                            if (pixels != nullptr) {
                                image.w = w;
                                image.h = h;
                                image.rgba.assign(pixels, pixels + static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
                                stbi_image_free(pixels);
                            }
                        }
                        images.push_back(std::move(image));
                    }
                }
                void loadMaterials() {
                    const Json* all = at(json, "materials");
                    if (all == nullptr || !all->is_array()) return;
                    for (size_t i = 0; i < all->size() && i < 4096; i++) {
                        const Json& j = (*all)[i];
                        Material m;
                        if (const Json* pbr = at(j, "pbrMetallicRoughness")) {
                            if (const Json* f = at(*pbr, "baseColorFactor")) {
                                if (f->is_array() && f->size() == 4) {
                                    for (int c = 0; c < 4; c++) m.factor[c] = static_cast<float>(std::clamp(number(&(*f)[static_cast<size_t>(c)], 1.0), 0.0, 1.0));
                                }
                            }
                            if (const Json* t = at(*pbr, "baseColorTexture")) {
                                const Json* texture = item("textures", integer(at(*t, "index"), -1));
                                if (texture != nullptr) m.image = static_cast<int>(integer(at(*texture, "source"), -1));
                                m.texCoord = static_cast<int>(integer(at(*t, "texCoord"), 0));
                            }
                        }
                        if (const Json* mode = at(j, "alphaMode")) {
                            if (mode->is_string()) m.alphaMode = mode->get<std::string>() == "MASK" ? 1 : mode->get<std::string>() == "BLEND" ? 2 : 0;
                        }
                        m.cutoff = static_cast<float>(number(at(j, "alphaCutoff"), 0.5));
                        materials.push_back(m);
                    }
                }
                // A mesh's triangles, moved by a node's matrix.
                bool addMesh(int64_t meshIndex, const glm::mat4& matrix) {
                    const Json* mesh = item("meshes", meshIndex);
                    const Json* primitives = mesh != nullptr ? at(*mesh, "primitives") : nullptr;
                    if (primitives == nullptr || !primitives->is_array()) return true;
                    for (const Json& prim : *primitives) {
                        const int64_t mode = integer(at(prim, "mode"), 4);
                        if (mode != 4 && mode != 5 && mode != 6) continue;
                        const Json* attributes = at(prim, "attributes");
                        if (attributes == nullptr || at(*attributes, "POSITION") == nullptr) continue;
                        if (at(prim, "extensions") != nullptr && at(*at(prim, "extensions"), "KHR_draco_mesh_compression") != nullptr) {
                            error = "its meshes are Draco-compressed (not read)";
                            return false;
                        }
                        std::vector<float> positions, uvs, colours;
                        int pc = 0, uc = 0, cc = 0;
                        if (!accessor(integer(at(*attributes, "POSITION"), -1), positions, pc, 4u << 20) || pc != 3) {
                            error = "a mesh's positions can't be read";
                            return false;
                        }
                        const size_t vertices = positions.size() / 3;
                        const int material = static_cast<int>(integer(at(prim, "material"), -1));
                        const int set = material >= 0 && static_cast<size_t>(material) < materials.size() ? materials[static_cast<size_t>(material)].texCoord : 0;
                        const std::string uvName = "TEXCOORD_" + std::to_string(std::clamp(set, 0, 7));
                        if (at(*attributes, uvName.c_str()) != nullptr && (!accessor(integer(at(*attributes, uvName.c_str()), -1), uvs, uc, 4u << 20) || uc != 2 || uvs.size() / 2 != vertices)) uvs.clear();
                        if (at(*attributes, "COLOR_0") != nullptr && (!accessor(integer(at(*attributes, "COLOR_0"), -1), colours, cc, 4u << 20) || cc < 3 || colours.size() / static_cast<size_t>(cc) != vertices)) colours.clear();
                        std::vector<uint32_t> order;
                        if (const Json* idx = at(prim, "indices")) {
                            std::vector<float> raw;
                            int ic = 0;
                            if (!accessor(integer(idx, -1), raw, ic, 12u << 20) || ic != 1) {
                                error = "a mesh's indices can't be read";
                                return false;
                            }
                            order.reserve(raw.size());
                            for (float f : raw) order.push_back(static_cast<uint32_t>(f));
                        } else {
                            for (size_t i = 0; i < vertices; i++) order.push_back(static_cast<uint32_t>(i));
                        }
                        auto corner = [&](uint32_t v, Triangle& t, int k) {
                            if (v >= vertices) return false;
                            const glm::vec4 p = matrix * glm::vec4(positions[v * 3], positions[v * 3 + 1], positions[v * 3 + 2], 1.0f);
                            t.p[k] = glm::vec3(p);
                            t.uv[k] = uvs.empty() ? glm::vec2(0.0f) : glm::vec2(uvs[v * 2], uvs[v * 2 + 1]);
                            t.colour[k] = colours.empty() ? glm::vec4(1.0f)
                                                          : glm::vec4(colours[v * static_cast<size_t>(cc)], colours[v * static_cast<size_t>(cc) + 1], colours[v * static_cast<size_t>(cc) + 2],
                                                                      cc == 4 ? colours[v * 4 + 3] : 1.0f);
                            return std::isfinite(t.p[k].x) && std::isfinite(t.p[k].y) && std::isfinite(t.p[k].z);
                        };
                        const size_t count = mode == 4 ? order.size() / 3 : order.size() >= 3 ? order.size() - 2 : 0;
                        for (size_t i = 0; i < count; i++) {
                            if (triangles.size() >= MostTriangles) {
                                error = "more than " + std::to_string(MostTriangles) + " triangles";
                                return false;
                            }
                            uint32_t a, b, c;
                            if (mode == 4) a = order[i * 3], b = order[i * 3 + 1], c = order[i * 3 + 2];
                            else if (mode == 5) a = order[i], b = order[i + 1], c = order[i + 2];
                            else a = order[0], b = order[i + 1], c = order[i + 2];
                            Triangle t;
                            t.material = material;
                            if (corner(a, t, 0) && corner(b, t, 1) && corner(c, t, 2)) triangles.push_back(t);
                        }
                    }
                    return true;
                }
                glm::mat4 nodeMatrix(const Json& node) const {
                    if (const Json* m = at(node, "matrix")) {
                        if (m->is_array() && m->size() == 16) {
                            glm::mat4 out(1.0f);
                            for (int i = 0; i < 16; i++) out[i / 4][i % 4] = static_cast<float>(number(&(*m)[static_cast<size_t>(i)], i % 5 == 0 ? 1.0 : 0.0));
                            return out;
                        }
                    }
                    glm::vec3 t(0.0f), s(1.0f);
                    glm::quat r(1.0f, 0.0f, 0.0f, 0.0f);
                    if (const Json* v = at(node, "translation")) {
                        if (v->is_array() && v->size() == 3) t = glm::vec3(number(&(*v)[0], 0), number(&(*v)[1], 0), number(&(*v)[2], 0));
                    }
                    if (const Json* v = at(node, "rotation")) {
                        if (v->is_array() && v->size() == 4) r = glm::quat(static_cast<float>(number(&(*v)[3], 1)), static_cast<float>(number(&(*v)[0], 0)), static_cast<float>(number(&(*v)[1], 0)), static_cast<float>(number(&(*v)[2], 0)));
                    }
                    if (const Json* v = at(node, "scale")) {
                        if (v->is_array() && v->size() == 3) s = glm::vec3(number(&(*v)[0], 1), number(&(*v)[1], 1), number(&(*v)[2], 1));
                    }
                    return glm::translate(glm::mat4(1.0f), t) * glm::mat4_cast(glm::normalize(r)) * glm::scale(glm::mat4(1.0f), s);
                }
                bool addNode(int64_t index, const glm::mat4& parent, int depth, int& visited) {
                    const Json* node = item("nodes", index);
                    if (node == nullptr || depth > 32 || ++visited > 20000) return true;
                    const glm::mat4 matrix = parent * nodeMatrix(*node);
                    if (const Json* mesh = at(*node, "mesh")) {
                        if (!addMesh(integer(mesh, -1), matrix)) return false;
                    }
                    if (const Json* children = at(*node, "children")) {
                        if (children->is_array()) {
                            for (const Json& child : *children) {
                                if (!addNode(integer(&child, -1), matrix, depth + 1, visited)) return false;
                            }
                        }
                    }
                    return true;
                }
                bool load(const std::string& bytes) {
                    std::string jsonText;
                    std::string bin;
                    if (bytes.size() >= 12 && bytes.compare(0, 4, "glTF") == 0) {
                        if (u32(bytes, 4) != 2) {
                            error = "a GLB of glTF version " + std::to_string(u32(bytes, 4)) + " (only 2 is read)";
                            return false;
                        }
                        for (size_t at = 12; at + 8 <= bytes.size();) {
                            const uint32_t length = u32(bytes, at), type = u32(bytes, at + 4);
                            if (length > bytes.size() || at + 8 + length > bytes.size()) {
                                error = "a GLB chunk runs past the end";
                                return false;
                            }
                            if (type == 0x4E4F534Au && jsonText.empty()) jsonText = bytes.substr(at + 8, length);
                            else if (type == 0x004E4942u && bin.empty()) bin = bytes.substr(at + 8, length);
                            at += 8 + ((length + 3u) & ~3u);
                        }
                    } else {
                        jsonText = bytes;
                    }
                    json = Json::parse(jsonText, nullptr, false);
                    if (json.is_discarded() || !json.is_object()) {
                        error = "not a glTF (its JSON doesn't read)";
                        return false;
                    }
                    if (const Json* required = at(json, "extensionsRequired")) {
                        if (required->is_array()) {
                            for (const Json& e : *required) {
                                if (e.is_string() && (e.get<std::string>() == "KHR_draco_mesh_compression" || e.get<std::string>() == "EXT_meshopt_compression" || e.get<std::string>() == "KHR_mesh_quantization")) {
                                    error = "it needs " + e.get<std::string>() + " (not read)";
                                    return false;
                                }
                            }
                        }
                    }
                    if (const Json* all = at(json, "buffers")) {
                        if (all->is_array()) {
                            for (size_t i = 0; i < all->size() && i < 64; i++) {
                                const Json& b = (*all)[i];
                                std::string data;
                                const Json* uri = at(b, "uri");
                                if (uri == nullptr && i == 0) data = bin;
                                else if (uri != nullptr && uri->is_string() && !dataUri(uri->get<std::string>(), data)) {
                                    error = "a buffer lives outside the file (only GLB and data: URIs are read)";
                                    return false;
                                }
                                buffers.push_back(std::move(data));
                            }
                        }
                    }
                    loadImages();
                    loadMaterials();
                    int visited = 0;
                    const Json* scenes = at(json, "scenes");
                    if (scenes != nullptr && scenes->is_array() && !scenes->empty()) {
                        const Json* scene = item("scenes", integer(at(json, "scene"), 0));
                        if (scene == nullptr) scene = &(*scenes)[0];
                        if (const Json* roots = at(*scene, "nodes")) {
                            if (roots->is_array()) {
                                for (const Json& root : *roots) {
                                    if (!addNode(integer(&root, -1), glm::mat4(1.0f), 0, visited)) return false;
                                }
                            }
                        }
                    } else if (const Json* meshes = at(json, "meshes")) {
                        for (size_t i = 0; meshes->is_array() && i < meshes->size(); i++) {
                            if (!addMesh(static_cast<int64_t>(i), glm::mat4(1.0f))) return false;
                        }
                    }
                    if (triangles.empty()) {
                        error = "no triangles in it";
                        return false;
                    }
                    return true;
                }
                // The colour (linear) and alpha at a point of a triangle, or false where it is see-through.
                bool colourAt(const Triangle& t, float a, float b, float c, glm::vec3& out) const {
                    glm::vec4 colour = t.colour[0] * a + t.colour[1] * b + t.colour[2] * c;
                    const Material* m = t.material >= 0 && static_cast<size_t>(t.material) < materials.size() ? &materials[static_cast<size_t>(t.material)] : nullptr;
                    if (m != nullptr) {
                        colour *= m->factor;
                        if (m->image >= 0 && static_cast<size_t>(m->image) < images.size() && !images[static_cast<size_t>(m->image)].rgba.empty()) {
                            const Image& image = images[static_cast<size_t>(m->image)];
                            const glm::vec2 uv = t.uv[0] * a + t.uv[1] * b + t.uv[2] * c;
                            const float u = uv.x - std::floor(uv.x), v = uv.y - std::floor(uv.y);
                            const int px = std::clamp(static_cast<int>(u * image.w), 0, image.w - 1), py = std::clamp(static_cast<int>(v * image.h), 0, image.h - 1);
                            const unsigned char* p = &image.rgba[(static_cast<size_t>(py) * static_cast<size_t>(image.w) + static_cast<size_t>(px)) * 4];
                            colour *= glm::vec4(srgbToLinear(p[0] / 255.0f), srgbToLinear(p[1] / 255.0f), srgbToLinear(p[2] / 255.0f), p[3] / 255.0f);
                        }
                        if ((m->alphaMode == 1 && colour.a < m->cutoff) || (m->alphaMode == 2 && colour.a < 0.1f)) return false;
                    }
                    out = glm::vec3(colour);
                    return true;
                }
            };

            // Cells from triangles: each sampled every half cell, a cell the average colour of what fell in it; then the
            // inside of what is closed filled.
            bool voxelize(const Gltf& g, int sizeCells, Model& model, std::string& error) {
                glm::vec3 lo(1e30f), hi(-1e30f);
                for (const Triangle& t : g.triangles) {
                    for (const glm::vec3& p : t.p) {
                        lo = glm::min(lo, p);
                        hi = glm::max(hi, p);
                    }
                }
                const glm::vec3 extent = hi - lo;
                const float biggest = std::max({extent.x, extent.y, extent.z});
                if (!(biggest > 0.0f) || !std::isfinite(biggest)) {
                    error = "it has no size";
                    return false;
                }
                // Its own size: glTF is in meters (32 cells each), within 8 cells and 4 m.
                const int cells = sizeCells > 0 ? std::clamp(sizeCells, 8, MaxModelCells) : std::clamp(static_cast<int>(std::lround(biggest * S)), 8, MaxModelCells);
                const float scale = cells / biggest;
                const int w = std::max(1, static_cast<int>(std::ceil(extent.x * scale))) + 2, h = std::max(1, static_cast<int>(std::ceil(extent.y * scale))) + 2,
                          d = std::max(1, static_cast<int>(std::ceil(extent.z * scale))) + 2;
                struct Sum {
                    glm::vec3 colour = glm::vec3(0.0f);
                    float n = 0.0f;
                };
                std::unordered_map<uint32_t, Sum> sums;
                size_t samples = 0;
                for (const Triangle& t : g.triangles) {
                    glm::vec3 q[3];
                    for (int k = 0; k < 3; k++) q[k] = (t.p[k] - lo) * scale + glm::vec3(1.0f);
                    // (Sampled a little inside its face, so a face on a cell's side falls in the cell it covers, not the air
                    // beyond it.)
                    const glm::vec3 across = glm::cross(q[1] - q[0], q[2] - q[0]);
                    const float twice = glm::length(across);
                    const glm::vec3 inward = twice > 1e-6f ? across / twice * -0.3f : glm::vec3(0.0f);
                    const float edge = std::max({glm::length(q[1] - q[0]), glm::length(q[2] - q[1]), glm::length(q[0] - q[2])});
                    const int n = std::clamp(static_cast<int>(std::ceil(edge / 0.5f)), 1, 400);
                    // (Each of the n x n small triangles it splits into sampled in its middle, never on an edge: an edge on a
                    // cell's side would mark the cell beyond it.)
                    for (int s = 0; s < n * n; s++) {
                        const int i = s / n, j = s % n;
                        for (int up = 0; up < 2; up++) {
                            if (up == 0 ? i + j >= n : i + j >= n - 1) continue;
                            if (++samples > 80000000u) {
                                error = "too detailed to sample";
                                return false;
                            }
                            const float shift = up == 0 ? 1.0f / 3.0f : 2.0f / 3.0f;
                            const float b = (i + shift) / n, c = (j + shift) / n, a = 1.0f - b - c;
                            const glm::vec3 p = q[0] * a + q[1] * b + q[2] * c + inward;
                            const int x = std::clamp(static_cast<int>(p.x), 0, w - 1), y = std::clamp(static_cast<int>(p.y), 0, h - 1), z = std::clamp(static_cast<int>(p.z), 0, d - 1);
                            glm::vec3 colour;
                            if (!g.colourAt(t, a, b, c, colour)) continue;
                            Sum& s = sums[static_cast<uint32_t>((y * d + z) * w + x)];
                            s.colour += colour;
                            s.n += 1.0f;
                        }
                    }
                }
                if (sums.empty()) {
                    error = "nothing of it is solid";
                    return false;
                }
                Model grid(w, h, d);
                Nearest nearest;
                for (const auto& cell : sums) {
                    const glm::vec3 c = cell.second.colour / cell.second.n;
                    grid.cells[cell.first] = nearest(linearToSrgbByte(c.r), linearToSrgbByte(c.g), linearToSrgbByte(c.b));
                }
                // The outside: every empty cell an empty cell at the edge reaches. What else is empty is inside it.
                std::vector<uint8_t> outside(grid.cells.size(), 0);
                std::vector<uint32_t> queue;
                auto reach = [&](int x, int y, int z) {
                    if (!grid.inside(x, y, z)) return;
                    const size_t i = grid.index(x, y, z);
                    if (outside[i] || grid.cells[i] != 0) return;
                    outside[i] = 1;
                    queue.push_back(static_cast<uint32_t>(i));
                };
                for (int y = 0; y < h; y++) {
                    for (int z = 0; z < d; z++) {
                        for (int x = 0; x < w; x++) {
                            if (x == 0 || y == 0 || z == 0 || x == w - 1 || y == h - 1 || z == d - 1) reach(x, y, z);
                        }
                    }
                }
                for (size_t q = 0; q < queue.size(); q++) {
                    const int i = static_cast<int>(queue[q]);
                    const int x = i % w, z = (i / w) % d, y = i / (w * d);
                    reach(x + 1, y, z), reach(x - 1, y, z), reach(x, y + 1, z), reach(x, y - 1, z), reach(x, y, z + 1), reach(x, y, z - 1);
                }
                for (int y = 0; y < h; y++) {
                    for (int z = 0; z < d; z++) {
                        uint8_t last = 0;
                        for (int x = 0; x < w; x++) {
                            const size_t i = grid.index(x, y, z);
                            if (grid.cells[i] != 0) last = grid.cells[i];
                            else if (!outside[i] && last != 0) grid.cells[i] = last;
                        }
                    }
                }
                // (Off the padding under it: its lowest point is its bottom.)
                Model standing(w, h - 1, d);
                std::copy(grid.cells.begin() + static_cast<std::ptrdiff_t>(static_cast<size_t>(w) * static_cast<size_t>(d)), grid.cells.end(), standing.cells.begin());
                model = compact(standing);
                return true;
            }
        }

        bool blockFromVox(const std::string& bytes, const std::vector<std::string>& materialNames, Sculpt::Block& block, std::string& error) {
            block = Sculpt::Block();
            Voxels v;
            if (!readVoxels(bytes, S, v, error)) return false;
            VoxCells cellFor{materialNames, v.rgba, {}};
            const int offX = (S - v.size[0]) / 2, offZ = (S - v.size[1]) / 2;
            for (uint32_t voxel : v.xyzi) {
                const int x = static_cast<int>(voxel & 0xFF), y = static_cast<int>((voxel >> 8) & 0xFF), z = static_cast<int>((voxel >> 16) & 0xFF);
                const uint8_t index = static_cast<uint8_t>(voxel >> 24);
                if (index == 0 || x >= v.size[0] || y >= v.size[1] || z >= v.size[2]) continue;
                // Z is up in .vox, and its Y runs the other way to ours.
                const int hx = offX + x, hy = z, hz = offZ + (v.size[1] - 1 - y);
                if (Sculpt::inside(hx, hy, hz)) block.cells[static_cast<size_t>(Sculpt::index(hx, hy, hz))] = cellFor(index);
            }
            if (block.empty()) {
                error = "no voxels";
                return false;
            }
            return true;
        }

        bool modelFromFile(const std::string& bytes, const std::vector<std::string>& materialNames, int sizeCells, Model& model, std::string& error) {
            if (bytes.size() > (48u << 20)) {
                error = "bigger than 48 MB";
                return false;
            }
            if (bytes.size() >= 4 && bytes.compare(0, 4, "VOX ") == 0) {
                Voxels v;
                if (!readVoxels(bytes, 256, v, error)) return false;
                VoxCells cellFor{materialNames, v.rgba, {}};
                // Ours: x east, y up (its z), z south (its y the other way).
                const int sw = v.size[0], sh = v.size[2], sd = v.size[1];
                Model source(sw, sh, sd);
                for (uint32_t voxel : v.xyzi) {
                    const int x = static_cast<int>(voxel & 0xFF), y = static_cast<int>((voxel >> 8) & 0xFF), z = static_cast<int>((voxel >> 16) & 0xFF);
                    const uint8_t index = static_cast<uint8_t>(voxel >> 24);
                    if (index == 0 || x >= v.size[0] || y >= v.size[1] || z >= v.size[2]) continue;
                    source.set(x, z, sd - 1 - y, cellFor(index));
                }
                // Scaled to its size: whole times bigger, or each cell the most of the cells it stands for.
                const int biggest = std::max({sw, sh, sd});
                const int want = sizeCells > 0 ? std::clamp(sizeCells, 8, MaxModelCells) : std::min(biggest, MaxModelCells);
                if (want >= biggest) {
                    const int k = std::max(1, want / biggest);
                    Model out(sw * k, sh * k, sd * k);
                    for (int y = 0; y < out.h; y++) {
                        for (int z = 0; z < out.d; z++) {
                            for (int x = 0; x < out.w; x++) out.set(x, y, z, source.at(x / k, y / k, z / k));
                        }
                    }
                    model = compact(out);
                } else {
                    const int f = (biggest + want - 1) / want;
                    Model out((sw + f - 1) / f, (sh + f - 1) / f, (sd + f - 1) / f);
                    for (int y = 0; y < out.h; y++) {
                        for (int z = 0; z < out.d; z++) {
                            for (int x = 0; x < out.w; x++) {
                                std::map<uint8_t, int> counts;
                                int filled = 0;
                                for (int dy = 0; dy < f; dy++) {
                                    for (int dz = 0; dz < f; dz++) {
                                        for (int dx = 0; dx < f; dx++) {
                                            const uint8_t c = source.at(x * f + dx, y * f + dy, z * f + dz);
                                            if (c != 0) counts[c]++, filled++;
                                        }
                                    }
                                }
                                if (filled * 4 < f * f * f) continue;
                                out.set(x, y, z, std::max_element(counts.begin(), counts.end(), [](const auto& a, const auto& b) { return a.second < b.second; })->first);
                            }
                        }
                    }
                    model = compact(out);
                }
                if (model.empty()) {
                    error = "no voxels";
                    return false;
                }
                return true;
            }
            const size_t first = bytes.find_first_not_of(" \t\r\n");
            if ((bytes.size() >= 4 && bytes.compare(0, 4, "glTF") == 0) || (first != std::string::npos && bytes[first] == '{')) {
                auto g = std::make_unique<Gltf>();
                if (!g->load(bytes)) {
                    error = g->error;
                    return false;
                }
                return voxelize(*g, sizeCells, model, error);
            }
            error = bytes.size() >= 8 && (bytes.compare(1, 3, "PNG") == 0 || bytes.compare(0, 2, "\xFF\xD8") == 0) ? "a picture, not a model" : "not a model Hiili reads (GLB, glTF or .vox)";
            return false;
        }
    }

    namespace Continuum {
        // A foe's picture (Continuum::Look) from its bytes: PNG or JPG (stb_image; a WebP is not read), cut to what is not
        // see-through and box-shrunk to at most LookSide on a side. False: not a picture Hiili reads.
        bool readLook(const std::string& bytes, Continuum::Look& look) {
            int w = 0, h = 0, n = 0;
            if (bytes.empty() || bytes.size() > 4 * 1024 * 1024) return false;
            if (!stbi_info_from_memory(reinterpret_cast<const stbi_uc*>(bytes.data()), static_cast<int>(bytes.size()), &w, &h, &n) || w <= 0 || h <= 0 || w > 4096 || h > 4096) return false;
            stbi_uc* pixels = stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(bytes.data()), static_cast<int>(bytes.size()), &w, &h, &n, 4);
            if (pixels == nullptr) return false;
            int x0 = w, y0 = h, x1 = -1, y1 = -1;
            for (int y = 0; y < h; y++) {
                for (int x = 0; x < w; x++) {
                    if (pixels[(y * w + x) * 4 + 3] >= 128) {
                        x0 = std::min(x0, x); x1 = std::max(x1, x);
                        y0 = std::min(y0, y); y1 = std::max(y1, y);
                    }
                }
            }
            if (x1 < 0) {
                stbi_image_free(pixels);
                return false;
            }
            const int cw = x1 - x0 + 1, ch = y1 - y0 + 1;
            const int step = std::max(1, (std::max(cw, ch) + LookSide - 1) / LookSide);
            look.width = (cw + step - 1) / step;
            look.height = (ch + step - 1) / step;
            look.rgba.assign(static_cast<size_t>(look.width * look.height * 4), 0);
            for (int ly = 0; ly < look.height; ly++) {
                for (int lx = 0; lx < look.width; lx++) {
                    // The cell's average colour over its solid pixels; solid when half of it is.
                    double r = 0, g = 0, b = 0;
                    int solid = 0, all = 0;
                    for (int y = y0 + ly * step; y < std::min(y1 + 1, y0 + (ly + 1) * step); y++) {
                        for (int x = x0 + lx * step; x < std::min(x1 + 1, x0 + (lx + 1) * step); x++) {
                            const stbi_uc* p = pixels + (y * w + x) * 4;
                            all++;
                            if (p[3] >= 128) {
                                solid++;
                                r += p[0]; g += p[1]; b += p[2];
                            }
                        }
                    }
                    if (all == 0 || solid * 2 < all) continue;
                    uint8_t* o = &look.rgba[static_cast<size_t>((ly * look.width + lx) * 4)];
                    o[0] = static_cast<uint8_t>(r / solid);
                    o[1] = static_cast<uint8_t>(g / solid);
                    o[2] = static_cast<uint8_t>(b / solid);
                    o[3] = 255;
                }
            }
            stbi_image_free(pixels);
            return true;
        }
    }
}
