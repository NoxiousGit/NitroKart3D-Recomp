#include "hd_model_runtime.h"
#include "hd_vehicle_lod.h"
#include "ifuse_race_profile.h"
#include "hd_skin_retarget.hpp"
#include "model_visual_override.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <memory>
#include <string_view>
#include <utility>

#ifdef __ANDROID__
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace fuse_override;

namespace {

constexpr uint32_t maxSourceVertices = 8192, maxSourceIndices = 65535, maxBones = 128;
constexpr size_t headerSize = 24, maxSourceBytes = headerSize + maxSourceVertices * 20 + maxSourceIndices * 2;

struct Atlas {
    uint32_t width, height;
    unsigned atc_format = 0;
#ifdef __ANDROID__
    const uint8_t *mapping = nullptr;
    const uint8_t *atc = nullptr;
    size_t bytes = 0;

    ~Atlas() {
        if (mapping) munmap(const_cast<uint8_t *>(mapping), bytes);
        if (atc) munmap(const_cast<uint8_t *>(atc), compressedBytes());
    }

    const uint8_t *pixels() const { return mapping; }
    const uint8_t *compressed() const { return atc; }
    size_t compressedBytes() const {
        return size_t((width + 3) / 4) * ((height + 3) / 4) * (atc_format == 0x8c92 ? 8 : 16);
    }
#else
    std::vector<uint8_t> rgba;

    const uint8_t *pixels() const { return rgba.data(); }
    const uint8_t *compressed() const { return nullptr; }
#endif
};

struct Detail {
    ModelVisualOverride model;
    std::shared_ptr<Atlas> atlas;
    HdReplacementDraw rigid{};
    std::vector<SkinMatrix> last_pose;
    const VisualMesh *last_visual = nullptr;
    uint64_t vertex_revision = 0;
    bool last_used_normals = true;
    std::unique_ptr<std::array<HdReplacementDraw, 2>> distant_wheels;
};

struct Entry {
    std::vector<uint8_t> key;
    SourceVisual source;
    ModelVisualOverride model;
    std::shared_ptr<Atlas> atlas;
    HdReplacementDraw rigid{};
    std::unique_ptr<retarget::Rig> rig;
    std::unique_ptr<retarget::DrivenRig> driven;
    std::vector<SkinMatrix> last_pose;
    const VisualMesh *last_visual = nullptr;
    uint64_t vertex_revision = 0;
    bool last_used_normals = true;
    unsigned last_podium_pose = 0, pilot = 0;
    float pilotFactor = 1.f;
    std::unique_ptr<std::array<HdExhaustOutlet, 2>> exhaust;
    std::array<uint8_t, 32> chassis{};
    std::array<uint8_t, 32> suppressed_by{};
    std::array<uint8_t, 32> distant_wheel_identity{};
    std::unique_ptr<std::array<HdReplacementDraw, 2>> distant_wheels;
    std::array<std::unique_ptr<Detail>, 3> detail;
    Bounds bounds{};
    unsigned wheel_side = 0;
    bool has_scoped_wheels = false;
    bool needs_distant_wheels = false;
    unsigned axle_layout = HD_AXLE_ORIGINAL;
    bool alpha_cutout = false;
    bool suppressed = false;
};

struct Pose {
    uint32_t mesh = 0;
    std::array<int32_t, maxBones * 12> source;
    std::vector<SkinMatrix> matrices;
};

uint32_t get32(const uint8_t *data) {
    return uint32_t(data[0]) | uint32_t(data[1]) << 8 | uint32_t(data[2]) << 16 | uint32_t(data[3]) << 24;
}

std::array<uint8_t, headerSize> header(const HdSourceDraw& source) {
    std::array<uint8_t, headerSize> output{'N','R','S','1'};
    const uint32_t fields[] = {source.bones, source.vertices, source.indices, source.index_width, source.material};
    for (size_t i = 0; i < 5; ++i)
        for (size_t j = 0; j < 4; ++j) output[4 + i * 4 + j] = uint8_t(fields[i] >> (8 * j));
    return output;
}

size_t keySize(uint32_t bones, uint32_t vertices, uint32_t indices, uint32_t width) {
    if (bones > maxBones || !vertices || vertices > maxSourceVertices || !indices ||
        indices > maxSourceIndices || indices % 3 || (width != 1 && width != 2)) return 0;
    return headerSize + vertices * 20 + indices * width;
}

bool matches(const Entry& entry, const HdSourceDraw& source, size_t bytes) {
    if (entry.key.size() != bytes) return false;
    const auto prefix = header(source);
    const auto *data = entry.key.data();
    return !std::memcmp(data, prefix.data(), prefix.size()) &&
        !std::memcmp(data + headerSize, source.bind_positions, source.vertices * 12) &&
        !std::memcmp(data + headerSize + source.vertices * 12, source.uv, source.vertices * 8) &&
        !std::memcmp(data + headerSize + source.vertices * 20, source.index_data, source.indices * source.index_width);
}

int hex(char character) {
    if (character >= '0' && character <= '9') return character - '0';
    if (character >= 'a' && character <= 'f') return character - 'a' + 10;
    return -1;
}

bool readIdentity(std::string_view stem, std::array<uint8_t, 32>& identity) {
    if (stem.size() != 64) return false;
    for (size_t i = 0; i < 32; ++i) {
        const int high = hex(stem[2*i]), low = hex(stem[2*i+1]);
        if (high < 0 || low < 0) return false;
        identity[i] = uint8_t(high * 16 + low);
    }
    return true;
}

bool openEntry(const std::filesystem::path& path, Entry& entry) {
    const std::string stem = path.stem().string();
    if (!readIdentity(std::string_view(stem).substr(0, 64), entry.source.identity)) return false;
    if (stem.size() != 64) {
        if (stem.size() != 131 || stem[64] != '.' || stem[129] != '.' ||
            (stem[130] != 'l' && stem[130] != 'r') ||
            !readIdentity(std::string_view(stem).substr(65, 64), entry.chassis)) return false;
        entry.wheel_side = stem[130] == 'l' ? 1u : 2u;
    }
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return false;
    const auto size = file.tellg();
    if (size < std::streamoff(headerSize) || size > std::streamoff(maxSourceBytes)) return false;
    entry.key.resize(size_t(size));
    if (!file.seekg(0).read(reinterpret_cast<char *>(entry.key.data()), size)) return false;
    const auto *data = entry.key.data();
    const uint32_t bones = get32(data + 4);
    if (std::memcmp(data, "NRS1", 4) || (bones && entry.wheel_side) ||
        entry.key.size() != keySize(bones, get32(data + 8), get32(data + 12), get32(data + 16))) return false;
    entry.source.bones = uint16_t(bones);
    entry.source.materials = 1;
    if (!bones && !entry.wheel_side) {
        auto suppression = path;
        suppression.replace_extension(".nsh");
        if (std::filesystem::exists(suppression)) {
            std::ifstream metadata(suppression, std::ios::binary);
            char marker[4];
            entry.suppressed = metadata.read(marker, sizeof marker) && !std::memcmp(marker, "NSH1", 4) &&
                metadata.read(reinterpret_cast<char *>(entry.suppressed_by.data()), entry.suppressed_by.size()) &&
                metadata.peek() == EOF;
            return entry.suppressed;
        }
    }
    auto asset = path;
    asset.replace_extension(".nrv");
    if (!entry.model.load(asset, entry.source)) return false;
    if (bones) {
        entry.last_pose.reserve(bones);
        return true;
    }
    Bounds& bounds = entry.bounds;
    for (unsigned i = 0; i < get32(data + 8); ++i) {
        for (unsigned axis = 0; axis < 3; ++axis) {
            const float value = int32_t(get32(data + headerSize + i * 12 + axis * 4)) / 65536.f;
            if (!i) bounds.minimum[axis] = bounds.maximum[axis] = value;
            else {
                bounds.minimum[axis] = std::min(bounds.minimum[axis], value);
                bounds.maximum[axis] = std::max(bounds.maximum[axis], value);
            }
        }
    }
    static const uint8_t polar_fit[][32] = {
        {0x3b,0xe1,0xff,0x43,0x64,0x58,0xfc,0x10,0xa2,0x0d,0x24,0xba,0x98,0x12,0xdc,0xb8,0x5a,0x85,0x64,0xd5,0x63,0x52,0x0d,0xb6,0xe4,0x3a,0x70,0xfc,0x5c,0x28,0x51,0x09},
        {0x2e,0xec,0xd4,0x23,0xce,0x1b,0x44,0xa6,0xbf,0x02,0x3e,0x26,0xda,0xe3,0x7b,0xc5,0x7d,0xc1,0x03,0x0b,0xf0,0x02,0xd9,0xbc,0x50,0x06,0x02,0xc1,0x57,0x0d,0xe1,0xea},
        {0x5c,0x96,0xdc,0x54,0x58,0xd1,0x6a,0xd7,0x02,0x70,0x93,0x5c,0xc8,0x6c,0x5c,0x26,0xa6,0x5f,0x0a,0x2c,0x30,0xe5,0x59,0x7a,0xed,0xa9,0xa9,0xc7,0xfb,0x18,0x9c,0x9e}
    };
    bool polar_scope = false;
    for (const auto& identity : polar_fit) {
        const auto& scope = entry.wheel_side ? entry.chassis : entry.source.identity;
        if (std::memcmp(identity, scope.data(), sizeof identity)) continue;
        polar_scope = true;
        if (entry.wheel_side) {
            for (unsigned axis = 0; axis < 3; ++axis) {
                bounds.minimum[axis] *= 1.51f;
                bounds.maximum[axis] *= 1.51f;
            }
            bounds.minimum[0] -= .131f;
            bounds.maximum[0] += .001f;
        } else {
            bounds.minimum[0] *= 1.101f;
            bounds.maximum[0] *= 1.101f;
        }
        break;
    }
    if (entry.wheel_side && (polar_scope || hd_vehicle_front_axle_inset(entry.chassis.data(), 1)))
        bounds.maximum[0] += .14f; // Bounded inward interface for the short concentric wheel stub.
    auto fitting = path;
    fitting.replace_extension(".nrb");
    bool allowOutsideBounds = false;
    if (std::filesystem::exists(fitting)) {
        std::ifstream metadata(fitting, std::ios::binary);
        char marker[4];
        if (!metadata.read(marker, sizeof marker) || entry.wheel_side) return false;
        if (!std::memcmp(marker, "NRB3", 4)) entry.axle_layout = HD_AXLE_POLAR_RC10;
        if (!std::memcmp(marker, "NRB4", 4)) entry.axle_layout = HD_AXLE_POLAR_CENTERED;
        if (!std::memcmp(marker, "NRB5", 4)) entry.axle_layout = HD_AXLE_CORTEX_CENTERED;
        if ((entry.axle_layout == HD_AXLE_POLAR_RC10 || entry.axle_layout == HD_AXLE_POLAR_CENTERED) &&
            !polar_scope) return false;
        if (entry.axle_layout == HD_AXLE_CORTEX_CENTERED &&
            !hd_vehicle_front_axle_inset(entry.source.identity.data(), 1)) return false;
        if (entry.axle_layout != HD_AXLE_ORIGINAL || !std::memcmp(marker, "NRB2", 4)) {
            if (!metadata.read(reinterpret_cast<char *>(entry.distant_wheel_identity.data()),
                               entry.distant_wheel_identity.size())) return false;
            entry.needs_distant_wheels = true;
        } else if (std::memcmp(marker, "NRB1", 4)) return false;
        if (metadata.peek() != EOF) return false;
        allowOutsideBounds = true;
    }
    const auto *visual = entry.model.render(entry.source, {}, bounds, true, allowOutsideBounds);
    if (!visual) return false;
    entry.rigid = {visual->vertices.data(), visual->indices.data(), uint32_t(visual->indices.size()), sizeof(DrawVertex),
                   uint32_t(visual->vertices.size()),
                   nullptr, 0, 0, nullptr, 0, nullptr, 1, nullptr, nullptr, 0, nullptr, 0};
    return true;
}

bool openModelMetadata(std::filesystem::path path, Entry& entry) {
    path.replace_extension(entry.source.bones ? ".nrt" : ".nre");
    std::ifstream file(path, std::ios::binary);
    if (!file) return !std::filesystem::exists(path);
    std::array<uint8_t, 4> header;
    if (!file.read(reinterpret_cast<char*>(header.data()), header.size())) return false;
    if (!entry.source.bones) {
        const bool independent = !std::memcmp(header.data(), "NRE2", 4);
        const size_t payload = independent ? 112 : 48;
        std::array<uint8_t, 112> data;
        if ((!independent && std::memcmp(header.data(), "NRE1", 4)) ||
            !file.read(reinterpret_cast<char*>(data.data()), payload) || file.peek() != EOF) return false;
        auto outlets = std::make_unique<std::array<HdExhaustOutlet, 2>>();
        size_t offset = 0;
        const auto next = [&]() {
            const auto value = int32_t(get32(data.data()+offset));
            offset += 4;
            return value;
        };
        const auto readPosition = [&](int32_t (&position)[3]) {
            for (auto& coordinate : position) {
                coordinate = next();
                if (std::abs(int64_t(coordinate)) > 8*65536) return false;
            }
            return true;
        };
        const auto readDirection = [&](Vec3& direction) {
            for (auto& component : direction) component = next() / 65536.f;
            return std::abs(retarget::length(direction)-1.f) <= .001f;
        };
        for (auto& outlet : *outlets) {
            Vec3 direction;
            if (!readPosition(outlet.position) || !readDirection(direction)) return false;
            constexpr double degreesQ16 = 65536.0 * 180.0 / 3.141592653589793;
            outlet.smoke_pitch = int32_t(std::lround(
                (std::atan(.2) - std::atan2(direction[1], direction[2])) * degreesQ16));
            std::copy_n(outlet.position, 3, outlet.boost_position);
            outlet.boost_width = outlet.boost_length = 65536;
            if (independent) {
                if (!readPosition(outlet.boost_position) || !readDirection(direction)) return false;
                outlet.boost_width = next();
                outlet.boost_length = next();
                if (outlet.boost_width < 4096 || outlet.boost_width > 4*65536 ||
                    outlet.boost_length < 4096 || outlet.boost_length > 4*65536) return false;
            }
            // The cone is authored along +Z and GLES applies yaw before pitch.
            outlet.cone_pitch = int32_t(std::lround(-std::atan2(direction[1], direction[2]) * degreesQ16));
            outlet.cone_yaw = int32_t(std::lround(std::asin(std::clamp(direction[0], -1.f, 1.f)) * degreesQ16));
        }
        entry.rigid.exhaust = outlets->data();
        entry.exhaust = std::move(outlets);
        return true;
    }
    const bool quadruped = !std::memcmp(header.data(), "NRT4", 4);
    const bool supported = quadruped || !std::memcmp(header.data(), "NRT3", 4);
    if (supported || !std::memcmp(header.data(), "NRT2", 4)) {
        auto rig = std::make_unique<retarget::DrivenRig>();
        const auto bones = entry.source.bones;
        if (bones < 3 || bones > maxBones || (quadruped && bones != 14)) return false;
        rig->quadruped = quadruped;
        bool valid = true;
        const auto readVec = [&] {
            Vec3 p{};
            for (float& value : p) {
                uint8_t bytes[4]{};
                valid &= bool(file.read(reinterpret_cast<char*>(bytes), sizeof bytes));
                const uint32_t bits = get32(bytes);
                std::memcpy(&value, &bits, sizeof value);
                valid &= std::isfinite(value) && std::abs(value) <= 8.f;
            }
            return p;
        };
        rig->seat = readVec();
        rig->joints.reserve(bones);
        for (unsigned i = 0; i < bones; ++i) {
            const int parent = file.get();
            if ((!i && parent != 255) || (i && (parent < 0 || parent >= static_cast<int>(i)))) return false;
            rig->joints.push_back({i ? parent : -1, readVec(), readVec()});
        }
        for (auto& grip : rig->grips) {
            const int upper = file.get(), elbow = file.get(), wrist = file.get();
            if (upper < 1 || upper >= elbow || elbow >= wrist || wrist >= static_cast<int>(bones)) return false;
            grip = {unsigned(upper), unsigned(elbow), unsigned(wrist), readVec(), {}};
            if (retarget::length(retarget::sub(rig->joints[elbow].modern, rig->joints[upper].modern)) <= .01f ||
                retarget::length(retarget::sub(rig->joints[wrist].modern, rig->joints[elbow].modern)) <= .01f) return false;
        }
        if (supported) {
            for (auto& grip : rig->grips) grip.referenceWrist = readVec();
            uint8_t bytes[4];
            if (!file.read(reinterpret_cast<char*>(bytes), sizeof bytes)) return false;
            const uint32_t bits = get32(bytes);
            std::memcpy(&rig->pitch, &bits, sizeof rig->pitch);
            if (!std::isfinite(rig->pitch) || std::abs(rig->pitch) > (quadruped ? 1.5f : 1.f)) return false;
            rig->supportedWrists = true;
        }
        if (!valid || file.peek() != EOF) return false;
        entry.driven = std::move(rig);
        return true;
    }
    std::array<uint8_t, 20 + 125*4> data;
    const bool supportedLegacy = !std::memcmp(header.data(), "NRTA", 4);
    if ((!supportedLegacy && std::memcmp(header.data(), "NRT1", 4)) || entry.source.bones != retarget::Rig::bones ||
        !file.read(reinterpret_cast<char*>(data.data()), data.size()) || file.peek() != EOF) return false;
    auto rig = std::make_unique<retarget::Rig>();
    rig->supportedWrists = supportedLegacy;
    if (data[0] != 255) return false;
    rig->parent[0] = -1;
    for (size_t i = 1; i < rig->parent.size(); ++i) {
        if (data[i] >= i) return false;
        rig->parent[i] = data[i];
    }
    size_t offset = 20;
    bool valid = true;
    const auto readFloat = [&] {
        const uint32_t bits = get32(data.data()+offset);
        offset += 4;
        float value;
        std::memcpy(&value, &bits, sizeof value);
        valid &= std::isfinite(value) && std::abs(value) <= 8.f;
        return value;
    };
    const auto readVec = [&] { return Vec3{readFloat(), readFloat(), readFloat()}; };
    rig->pelvis = readVec();
    rig->pitch = readFloat();
    rig->headPitch = readFloat();
    for (auto& p : rig->modern) p = readVec();
    for (auto& p : rig->fuse) p = readVec();
    for (auto& arm : rig->arms) arm = {readVec(), readVec(), readVec()};
    for (size_t i : {8u, 9u, 10u, 13u, 14u, 15u})
        valid &= retarget::length(retarget::sub(rig->modern[i+1], rig->modern[i])) > .01f;
    for (const auto& arm : rig->arms) valid &= retarget::length(arm.palm) > .01f;
    if (!valid) return false;
    entry.rig = std::move(rig);
    return true;
}

struct CachedDraw {
    HdSourceDraw source{};
    const uint8_t *chassis = nullptr;
    unsigned side = 0;
    Entry *entry = nullptr;
};

bool sameDraw(const HdSourceDraw& a, const HdSourceDraw& b) {
    return a.bind_positions == b.bind_positions && a.uv == b.uv && a.index_data == b.index_data &&
        a.vertices == b.vertices && a.indices == b.indices && a.index_width == b.index_width &&
        a.material == b.material && a.bones == b.bones;
}

using Atlases = std::vector<std::pair<std::string, std::shared_ptr<Atlas>>>;

#ifdef __ANDROID__
const uint8_t *mapTexture(const std::filesystem::path& texture, size_t length) {
    const int fd = open(texture.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return nullptr;
    struct stat file_info;
    void *mapping = MAP_FAILED;
    if (fstat(fd, &file_info) == 0 && S_ISREG(file_info.st_mode) && file_info.st_size == off_t(length))
        mapping = mmap(nullptr, length, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    return mapping == MAP_FAILED ? nullptr : static_cast<const uint8_t *>(mapping);
}
#endif

bool openAtlas(const std::filesystem::path& path, std::shared_ptr<Atlas>& target, bool& cutout, Atlases& atlases) {
    auto meta = path;
    meta.replace_extension(".nrm");
    std::ifstream file(meta, std::ios::binary);
    if (!file) return !std::filesystem::exists(meta);
    uint8_t data[76];
    if (!file.read(reinterpret_cast<char *>(data), sizeof data) || file.peek() != EOF) return false;
    cutout = !std::memcmp(data, "NRM2", 4);
    if (!cutout && std::memcmp(data, "NRM1", 4)) return false;
    const uint32_t w = get32(data + 4), h = get32(data + 8);
    if (!w || !h || w > 4096 || h > 4096 || (w & (w - 1)) || (h & (h - 1))) return false;
    const std::string name(reinterpret_cast<char *>(data + 12), 64);
    if (!std::all_of(name.begin(), name.end(), [](char c) { return hex(c) >= 0; })) return false;
    for (const auto& cached : atlases) {
        if (cached.first != name) continue;
        if (cached.second->width != w || cached.second->height != h) return false;
        target = cached.second;
        return true;
    }
    auto atlas = std::make_shared<Atlas>();
    atlas->width = w;
    atlas->height = h;
    const auto texture = path.parent_path() / (name + ".rgba");
    const size_t length = size_t(w) * h * 4;
#ifdef __ANDROID__
    atlas->mapping = mapTexture(texture, length);
    if (!atlas->mapping) return false;
    atlas->bytes = length;
    atlas->atc_format = 0x8c92;
    atlas->atc = mapTexture(path.parent_path() / (name + ".atcr"), atlas->compressedBytes());
    if (!atlas->atc) {
        atlas->atc_format = 0x87ee;
        atlas->atc = mapTexture(path.parent_path() / (name + ".atci"), atlas->compressedBytes());
    }
    if (!atlas->atc) atlas->atc_format = 0;
#else
    atlas->rgba.resize(length);
    std::ifstream image(texture, std::ios::binary);
    if (!image.read(reinterpret_cast<char *>(atlas->rgba.data()), atlas->rgba.size()) || image.peek() != EOF)
        return false;
#endif
    atlases.emplace_back(name, atlas);
    target = std::move(atlas);
    return true;
}

void setDrawAtlas(HdReplacementDraw& draw, const Atlas *atlas) {
    draw.rgba = atlas->pixels();
    draw.texture_width = atlas->width;
    draw.texture_height = atlas->height;
    draw.atc_blocks = atlas->compressed();
    draw.atc_format = atlas->atc_format;
}

HdReplacementDraw makeDraw(const VisualMesh& mesh, const Atlas* atlas, unsigned lod, unsigned cutout) {
    HdReplacementDraw draw{mesh.vertices.data(), mesh.indices.data(), uint32_t(mesh.indices.size()),
                           sizeof(DrawVertex), uint32_t(mesh.vertices.size()), nullptr, 0, 0,
                           nullptr, cutout, nullptr, lod, nullptr, nullptr, 0, nullptr, 0};
    if (atlas) setDrawAtlas(draw, atlas);
    return draw;
}

void openDetails(const std::filesystem::path& path, Entry& entry, Atlases& atlases) {
    for (unsigned level = 2; level <= 4; ++level) {
        auto file = path;
        file.replace_extension(".l" + std::to_string(level) + ".nrv");
        if (!std::filesystem::exists(file)) continue;
        auto detail = std::make_unique<Detail>();
        bool cutout = false;
        if (!detail->model.load(file, entry.source) || !openAtlas(file, detail->atlas, cutout, atlases) || !detail->atlas)
            continue;
        const VisualMesh *mesh = &detail->model.loaded_mesh();
        if (!entry.source.bones) mesh = detail->model.render(entry.source, {}, entry.bounds, true, true);
        else detail->last_pose.reserve(entry.source.bones);
        if (!mesh) continue;
        detail->rigid = makeDraw(*mesh, detail->atlas.get(), level, cutout);
        detail->rigid.exhaust = entry.rigid.exhaust;
        entry.detail[level-2] = std::move(detail);
    }
}

Detail* selectDetail(const Entry& entry, unsigned lod) {
    const bool economy = (lod & HD_MODEL_LOD_ECONOMY) != 0;
    lod = std::min(lod & ~HD_MODEL_LOD_ECONOMY, 4u);
    if (lod == 2 && economy && entry.detail[1]) {
        const auto near = entry.rigid.index_count;
        const auto close = entry.detail[0] ? entry.detail[0]->rigid.index_count : near;
        const auto reduced = entry.detail[1]->rigid.index_count;
        if (close * 10 >= near * 9 && reduced * 10 < close * 9) return entry.detail[1].get();
    }
    for (; lod >= 2; --lod)
        if (entry.detail[lod-2]) return entry.detail[lod-2].get();
    return nullptr;
}

// Private fitted source identifiers, including the three historical meshes per pilot.
// No match for karts, guide, props, HUD or rigid art.
static void fitPilot(Entry& e, float amount = .125f) {
    if (!e.source.bones) return;
    static const struct { SourceId id; unsigned pilot; } known[] = {
        {{0xbe,0xd4,0x71,0x13,0x0c,0xcc,0x89,0xa4,0x20,0xbe,0x7a,0x05,0x49,0x27,0xb2,0x65,0x04,0xf6,0x36,0x06,0x81,0x12,0xd4,0x7a,0x58,0x7d,0x5c,0xa7,0xc9,0x8b,0x37,0xc4}, 1},
        {{0xd6,0x56,0xf1,0x47,0xe9,0x78,0x2e,0x3a,0x3c,0x7b,0xcf,0xa9,0x2f,0x69,0x99,0xfd,0xf2,0xaa,0x40,0x75,0xc1,0x74,0xf9,0xe9,0xe1,0x73,0x6a,0xa6,0xae,0x26,0x3f,0x1b}, 1},
        {{0x2a,0x44,0xf1,0xdf,0x9a,0xb2,0x66,0x93,0x9d,0x9c,0x53,0x74,0x59,0xc3,0x3b,0xcc,0xcc,0xc9,0xe2,0x2a,0x9c,0x09,0x1b,0xe6,0xd8,0x3c,0xb3,0xfd,0xfc,0x22,0xe2,0x1a}, 1},
        {{0x11,0x25,0x27,0xe3,0x4d,0x4e,0x7c,0x13,0x29,0x22,0xd4,0x52,0xb6,0x70,0x52,0x68,0x4c,0xf5,0x8c,0x3f,0x90,0x5b,0xa5,0xe1,0xdc,0x0b,0x9b,0x91,0xe2,0x79,0x61,0xf4}, 2},
        {{0xbb,0x30,0x61,0x47,0x2d,0xc3,0x47,0x8c,0xcb,0x97,0xb0,0x85,0x63,0xbd,0x7b,0x01,0x34,0x8f,0x0f,0x9d,0xf3,0xbf,0xb9,0x52,0x4c,0x00,0xbc,0x9e,0xa1,0xb8,0xdb,0xd0}, 2},
        {{0xdf,0x2b,0xfc,0x14,0x0c,0x7e,0x3c,0x57,0x67,0x7e,0xd9,0x06,0x54,0x49,0x71,0xac,0x16,0x68,0x41,0xca,0x2e,0xe0,0x14,0x91,0x87,0xf2,0x51,0x68,0xaf,0xdc,0x7d,0x51}, 2},
        {{0x32,0xb6,0xf9,0xce,0xe3,0xcf,0xde,0x93,0x71,0xe2,0xef,0x87,0x52,0x51,0x25,0xdb,0xc9,0x11,0x83,0xdb,0x51,0xf6,0x0a,0xe4,0x44,0x0f,0xc9,0x58,0xf8,0x7c,0xaa,0x19}, 3},
        {{0x31,0x61,0x1d,0xaf,0x3f,0xc7,0x90,0x19,0x58,0x3b,0xda,0xb4,0xda,0xc2,0x5d,0xa3,0xcd,0x6b,0x8c,0x28,0x63,0x8b,0x1b,0xda,0x58,0x3d,0xa1,0x0a,0xad,0xdd,0x59,0x43}, 3},
        {{0x1f,0xd0,0xda,0x53,0xbd,0xda,0xe9,0x97,0x94,0x77,0x0f,0xc8,0x9a,0x89,0x81,0x47,0xd0,0x5f,0x1f,0x25,0xf6,0xfc,0x83,0xda,0xd7,0x24,0xc5,0xba,0xb7,0x20,0x03,0x84}, 3},
        {{0x36,0x48,0x5f,0x2f,0x04,0x32,0x86,0x6d,0xdf,0xe6,0x9a,0x32,0x91,0xd6,0x1e,0x44,0x01,0x1a,0xda,0x3d,0xc3,0x06,0x9b,0xcc,0xd1,0xed,0x2d,0x09,0x75,0x7d,0xe9,0x3e}, 4},
        {{0x95,0x0b,0x9d,0xc6,0x64,0xeb,0x73,0x4d,0x8d,0x93,0x1c,0x62,0x0b,0x19,0x46,0xf0,0x35,0x75,0x5a,0x03,0xf9,0x43,0xa7,0xc5,0xf0,0x89,0x21,0xc0,0x9e,0xff,0xc4,0x0c}, 4},
        {{0xbb,0xda,0xbb,0x70,0x89,0x51,0xa0,0x9a,0x06,0x56,0x27,0xd8,0xbd,0xe5,0xc0,0x5d,0x63,0xf2,0xbb,0x7d,0x0d,0x91,0x0c,0x96,0xe9,0xc3,0xd7,0x17,0x34,0x70,0x4a,0x7f}, 4},
        {{0xd7,0xe4,0xd6,0xb7,0xe2,0xe0,0x54,0x64,0x19,0x47,0x76,0x8d,0x1c,0x4d,0x52,0xef,0x75,0x7b,0x20,0xa7,0x40,0x91,0xf9,0x13,0xb7,0xc5,0x14,0x68,0xbf,0xf1,0x3f,0x72}, 5},
        {{0xf2,0x27,0x3b,0x99,0x07,0xa3,0xa6,0x4e,0x3b,0xd4,0x46,0x52,0x1f,0x33,0xda,0x03,0x39,0xe5,0xa0,0x19,0xef,0x25,0x34,0x9c,0x6d,0x71,0x01,0xaa,0x0c,0x4a,0x67,0xba}, 5},
        {{0xff,0x45,0x7c,0xa9,0x89,0xaa,0x56,0xce,0xf3,0x54,0x67,0x45,0x26,0xaf,0xc3,0x75,0xfe,0x1a,0xd7,0x84,0xa6,0x1f,0x2f,0x30,0x4a,0x3e,0x4f,0xce,0x55,0x96,0x72,0xf5}, 5},
        {{0x4c,0xd6,0x31,0xb7,0xe0,0x1d,0x44,0xba,0x21,0x2c,0x13,0xe9,0x25,0x4b,0xad,0x84,0xa8,0x0d,0x2d,0x20,0x73,0xa3,0x28,0x5c,0xcd,0xf2,0xf6,0x2b,0x90,0x7c,0x43,0x81}, 6},
        {{0x70,0x92,0x74,0x4f,0xca,0x10,0x00,0xf7,0x99,0x7d,0x3c,0x89,0x68,0x14,0x3d,0x3c,0xcd,0x6d,0xef,0x6b,0xcc,0x0b,0x47,0x49,0xc5,0x84,0x89,0x91,0x28,0xc6,0x9a,0xe7}, 6},
        {{0xe2,0xe6,0x38,0x67,0x41,0xfb,0x58,0x28,0x3d,0x47,0xbc,0x39,0x05,0x88,0x07,0xe0,0x03,0xe4,0x90,0x0a,0x0d,0xe7,0xb5,0xee,0xa2,0x1c,0x8d,0x57,0x5f,0x81,0x08,0x84}, 6},
        {{0x2e,0xb7,0x21,0x33,0xf6,0x12,0x8d,0xb4,0x42,0x6c,0x63,0x3d,0xb9,0x3d,0xc9,0x69,0xe8,0xc1,0x80,0x25,0x8e,0x0b,0x19,0x70,0x90,0xf0,0x81,0xd2,0x66,0xe8,0x8d,0x14}, 7},
        {{0x06,0xa1,0x0f,0x5b,0x2b,0x72,0xa2,0x18,0x70,0xa0,0xd7,0x64,0x67,0x4d,0x2c,0xd7,0x8c,0x5c,0xa3,0xad,0x98,0xca,0x75,0xf1,0xc7,0xec,0xcc,0xbd,0x62,0x0d,0x6a,0x37}, 7},
        {{0xcd,0xaa,0xe7,0xec,0x10,0xfc,0xd6,0xf6,0xa1,0x53,0x26,0x17,0xfc,0x94,0x41,0x46,0x70,0x43,0x04,0x6a,0x40,0x82,0x3a,0xe6,0xea,0x49,0xe8,0x2d,0x1e,0xcd,0x41,0x45}, 7},
        {{0xab,0x42,0xc8,0x11,0x35,0x78,0x56,0x88,0xb8,0xff,0x2f,0xe1,0x49,0x02,0x83,0x75,0x82,0x86,0x60,0x14,0x62,0xcf,0xe6,0x3a,0x3f,0x83,0xba,0x6b,0x3e,0x93,0x85,0x7a}, 8},
        {{0x5c,0xd0,0x52,0x49,0x6b,0x7d,0x76,0xb7,0x1a,0xc6,0x61,0x98,0x6d,0xc2,0x27,0x99,0x0b,0x1f,0x17,0x57,0xcc,0xa4,0x3b,0xf1,0x81,0x84,0x4d,0x19,0x8f,0x44,0x66,0x04}, 8},
        {{0x92,0xf2,0x3b,0xb8,0x3f,0x9a,0xcf,0x42,0x13,0xf3,0x76,0x02,0xe2,0x47,0x46,0x1f,0x97,0x52,0x87,0x02,0xf8,0x8a,0x92,0x79,0x8d,0x39,0xe7,0x7b,0x1f,0x2f,0x1d,0x75}, 8},
    };
    for (const auto& k : known) if (e.source.identity == k.id) e.pilot = k.pilot;
    if (!e.pilot) return;
    const float factor = e.pilot == 2 ? 1.f-amount : 1.f+amount;
    e.pilotFactor=factor;
    const Vec3 base = e.rig ? e.rig->modern[0] : e.driven ? e.driven->joints[0].modern : Vec3{0,0,22170.f/65536};
    // Bind positions and modern joint offsets are in the same local frame.
    // Never scale the guest skeleton, the seat, or wheel contact goals.
    e.model.fitPilot(factor,base);
    for (auto& l:e.detail) if (l) l->model.fitPilot(factor,base);
    auto fit = [&](Vec3& p) {p=retarget::add(base,retarget::scale(retarget::sub(p,base),factor));};
    if(e.rig) for(auto& p:e.rig->modern) fit(p);
    if(e.driven) for(auto& j:e.driven->joints) fit(j.modern);
}

static void directFit(const Entry& e, std::vector<SkinMatrix>& r) {
    // Scale a direct-bound mesh around its animated root without moving
    // the root. The modern rig route instead refits its rest hierarchy.
    using namespace retarget;
    const Vec3 bind{0,0,22170.f/65536};
    const auto pelvis=point(r[0],bind);
    for (auto& m:r) anchor(m,bind,add(pelvis,scale(sub(point(m,bind),pelvis),e.pilotFactor)));
}

struct VictoryArc {
    float low, high, openLow, openHigh, reach, front, hand, raise, bias, twist;
};
// Upper-arm elevation and outward angles in radians. Depth values
// are direction slopes. No world positions or simulation state here.
static VictoryArc victoryArc(unsigned pilot) {
    if (pilot==2) return {-0.08f, 0.25f, 1.04f, 0.84f, 0.11f, 0.28f, -0.12f, 0.095f, 0.05f, 0.4f}; // cortex
    if (pilot==3) return {0.21f, 0.655f, 0.73f, 0.56f, 0.02f, 0.025f, -0.22f, 0.09f, 0.053f, 0.42f}; // coco
    return {0.14f, 0.785f, 0.32f, 0.185f, 0.09f, 0.09f, 0.0f, 0.0f, 0.057f, 0.32f}; // yaya
}

static void celebrate(const Entry& e, const std::vector<SkinMatrix>& guest,
                      std::vector<SkinMatrix>& result) {
    using namespace retarget;
    // Sample the original upper-body motion, including interpolated guest frames.
    // No dependence on wall time, frame rate or a previous driver.
    const SkinMatrix I{1,0,0,0,0,1,0,0,0,0,1,0};
    const auto root=podiumRotation(guest[0],I);
    const auto head=podiumRotation(guest[e.pilot==7 ? 4 : 2],root);
    const float nod=std::clamp(std::abs(head[9]-root[9])*1.55f,0.f,1.f);
    for(unsigned side=0;side<2;++side) {
        unsigned u,b,w;
        Vec3 upper,elbow,wrist;
        if(e.rig) {
            u=8+side*5;b=u+1;w=u+2;
            upper=e.rig->modern[u];elbow=e.rig->modern[b];wrist=e.rig->modern[w];
        } else if(e.driven) {
            const auto& grip=e.driven->grips[side];
            u=grip.upper;b=grip.elbow;w=grip.wrist;
            upper=e.driven->joints[u].modern; elbow=e.driven->joints[b].modern; wrist=e.driven->joints[w].modern;
        } else if(e.pilot==5 && guest.size()==18) {
            // Yaya is bound directly to the guest, including the fingertip joint.
            u=9+side*5;b=u+1;w=u+2;
            const float sideX=side?-1.f:1.f;
            const Vec3 base{0,0,22170.f/65536};
            const auto fit=[&](Vec3 x){return add(base,scale(sub(x,base),e.pilotFactor));};
            upper=fit({sideX*.47f,.49f,.427f});
            elbow=fit({sideX*.856f,.37f,.402f});
            wrist=fit({sideX*1.136f,.28f,.398f});
            result[side?13:8]=result[1];
            result[u]=result[1];
        } else return;
        const Vec3 first=sub(elbow,upper),second=sub(wrist,elbow);
        const float sign=upper[0]<0?-1.f:1.f;
        if (((e.pilot==2 || e.pilot==3) && e.rig) || (e.pilot==5 && !e.rig && !e.driven && guest.size()==18)) {
            const auto& motion = victoryArc(e.pilot);
            // Phase derives exclusively from the interpolated upper-body pose.
            // Round the extrema; keep the same period and a stable sample at loop closure.
            const float pulse=nod*nod*(3.f-2.f*nod);
            const float t=pulse+sign*motion.twist*pulse*(1.f-pulse);
            const float lift=motion.low+t*(motion.high-motion.low)+sign*motion.bias;
            const float open=motion.openLow+t*(motion.openHigh-motion.openLow)-sign*motion.bias*.45f;
            const auto direction=[&](float angle,float forward) {
                return rotate(root,unit({sign*std::sin(angle),std::cos(angle),-forward}));
            };
            const auto arm=rotate(root,unit({sign*std::cos(lift),std::sin(lift),-motion.reach}));
            const auto fore=direction(open,motion.front);
            auto a=point(result[u],upper);
            if(e.rig) {
                // Rotate the collar around its body attachment, without stretching it.
                const Vec3 collar=e.rig->modern[u-1];
                const auto base=point(result[u-1],collar);
                const Vec3 bind=sub(upper,collar);
                const auto delta=rotate(root,Vec3{0.f,motion.raise*(.38f+.62f*t),0.f});
                result[u-1]=align(result[u-1],bind,add(sub(a,base),delta));
                anchor(result[u-1],collar,base);
                a=point(result[u-1],upper);
            }
            const auto joint=add(a,scale(arm,length(first)));
            const auto palm=add(joint,scale(fore,length(second)));
            result[u]=align(root,first,arm);
            result[b]=align(result[u],second,fore);
            result[w]=align(result[b],second,direction(open+motion.hand,motion.front*.72f));
            anchor(result[u],upper,a);
            anchor(result[b],elbow,joint);
            anchor(result[w],wrist,palm);
            result[w+1]=result[w];
            continue;
        }
        const bool wide=e.pilot==2 || e.pilot==3 || e.pilot==4 || e.pilot==5;
        const float lift=-.095f+(wide?.34f:.45f)*nod+sign*.044f;
        const bool tall=e.pilot==2;
        const Vec3 arm=rotate(root,unit({sign*std::cos(lift),std::sin(lift),tall?-.30f:-.09f}));
        const Vec3 fore=rotate(root,unit({sign*(tall?.21f:(wide?.14f-.21f*nod:.04f-.29f*nod)),1.f,tall?-.75f:-.26f}));
        const auto a=point(result[u],upper);
        const auto joint=add(a,scale(arm,length(first)));
        const auto hand=add(joint,scale(fore,length(second)));
        result[u]=align(root,first,arm);
        result[b]=align(result[u],second,fore);
        anchor(result[u],upper,a);
        anchor(result[b],elbow,joint);
        for (unsigned i=b+1;i<w;++i) result[i]=result[b];
        result[w]=align(result[b],second,rotate(root,unit({sign*(tall?.53f:.04f),1.f,-.15f})));
        anchor(result[w],wrist,hand);
        if(e.rig || e.pilot==5) result[w+1]=result[w];
    }
}

void shareBuffers(HdReplacementDraw& draw, bool skin, std::vector<HdReplacementDraw>& streams) {
    draw.index_key = draw.indices;
    draw.vertex_key = skin ? nullptr : draw.vertices;
    for (const auto& other : streams) {
        if (other.index_count != draw.index_count ||
            std::memcmp(draw.indices, other.indices, size_t(draw.index_count)*sizeof(uint16_t))) continue;
        draw.index_key = other.index_key;
        if (draw.vertex_key && other.vertex_key && other.vertex_count == draw.vertex_count &&
            !std::memcmp(draw.vertices, other.vertices, size_t(draw.vertex_count)*draw.stride)) {
            draw.vertex_key = other.vertex_key;
            break;
        }
    }
    streams.push_back(draw);
}

} // namespace

struct HdModels {
    std::vector<Entry> entries;
    std::array<Pose, 64> poses;
    std::array<CachedDraw, 512> draws;
    size_t next_pose = 0;
#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
    bool pose_cache_enabled = true;
#endif
    uint64_t skin_revision = 0;
    unsigned last_failure = 0;
    bool last_podium_pose_repaired = false;
    const uint8_t *last_chassis = nullptr;
    const uint8_t *last_rigid = nullptr;
    unsigned last_axle_layout = HD_AXLE_ORIGINAL;
    bool polar_crash_shadow = false;
    std::vector<SkinMatrix> retargeted;
    std::vector<SkinMatrix> repaired_pose;
    std::vector<HdReplacementDraw> preload;
    std::vector<HdReplacementDraw> pilot_preload;
};

struct HdStaticModel {
    ModelVisualOverride model;
};

extern "C" HdStaticModel *hd_static_model_load(const void *data, size_t size, const uint8_t identity[32],
                                                 const float limits[6], HdReplacementDraw *draw) {
    SourceVisual source{{}, 0, 1};
    std::copy_n(identity, 32, source.identity.begin());
    const Bounds bounds{{limits[0], limits[1], limits[2]}, {limits[3], limits[4], limits[5]}};
    try {
        auto model = std::make_unique<HdStaticModel>();
        if (!model->model.load(static_cast<const uint8_t *>(data), size, source)) return nullptr;
        const auto *visual = model->model.render(source, {}, bounds, true);
        if (!visual || visual->batches.size() != 1) return nullptr;
        *draw = {visual->vertices.data(), visual->indices.data(), uint32_t(visual->indices.size()), sizeof(DrawVertex),
                 uint32_t(visual->vertices.size()),
                 nullptr, 0, 0, nullptr, 0, nullptr, 1, nullptr, nullptr, 0, nullptr, 0};
        return model.release();
    } catch (...) {
        return nullptr;
    }
}

extern "C" void hd_static_model_close(HdStaticModel *model) { delete model; }

extern "C" HdModels *hd_models_open(const char *directory) {
    try {
        auto models = std::make_unique<HdModels>();
        Atlases atlases;
        std::error_code error;
        auto item = std::filesystem::directory_iterator(directory, error);
        const auto end = std::filesystem::directory_iterator();
        for (size_t scanned = 0; !error && item != end && scanned < 1024 && models->entries.size() < 128;
             ++scanned, item.increment(error)) {
            if (item->path().extension() != ".nrs" || !item->is_regular_file(error)) continue;
            Entry entry;
            if (openEntry(item->path(), entry) &&
                (entry.suppressed || (openModelMetadata(item->path(), entry) &&
                                      openAtlas(item->path(), entry.atlas, entry.alpha_cutout, atlases)))) {
                if (!entry.suppressed) openDetails(item->path(), entry, atlases);
                fitPilot(entry);
                models->entries.push_back(std::move(entry));
            }
        }
        std::vector<HdReplacementDraw> streams;
        streams.reserve(models->entries.size()*3);
        for (auto& entry : models->entries) {
            if (entry.suppressed) continue;
            const bool skin = entry.source.bones != 0;
            if (skin) entry.rigid = makeDraw(entry.model.loaded_mesh(), entry.atlas.get(), 1, entry.alpha_cutout);
            shareBuffers(entry.rigid, skin, streams);
            for (auto& detail : entry.detail) if (detail) shareBuffers(detail->rigid, skin, streams);
        }
        for (auto& entry : models->entries) {
            if (entry.suppressed || entry.wheel_side || entry.source.bones) continue;
            std::array<const Entry *, 2> wheels{};
            for (const auto& wheel : models->entries) {
                if (!wheel.wheel_side || wheel.chassis != entry.source.identity) continue;
                entry.has_scoped_wheels = true;
                if (entry.needs_distant_wheels && wheel.source.identity == entry.distant_wheel_identity && wheel.atlas)
                    wheels[wheel.wheel_side-1] = &wheel;
            }
            if (!wheels[0] || !wheels[1]) continue;
            if (entry.axle_layout == HD_AXLE_POLAR_CENTERED)
                models->polar_crash_shadow = true;
            entry.distant_wheels = std::make_unique<std::array<HdReplacementDraw, 2>>();
            for (size_t side = 0; side < wheels.size(); ++side) {
                const Entry& wheel = *wheels[side];
                auto& draw = (*entry.distant_wheels)[side];
                draw = wheel.rigid;
                setDrawAtlas(draw, wheel.atlas.get());
            }
            entry.rigid.distant_wheels = entry.distant_wheels->data();
            for (auto& detail : entry.detail) {
                if (!detail) continue;
                detail->distant_wheels = std::make_unique<std::array<HdReplacementDraw, 2>>(*entry.distant_wheels);
                for (size_t side = 0; side < wheels.size(); ++side)
                    if (const Detail *wheel = selectDetail(*wheels[side], detail->rigid.lod))
                        (*detail->distant_wheels)[side] = wheel->rigid;
                detail->rigid.distant_wheels = detail->distant_wheels->data();
            }
        }
        for (const auto& entry : models->entries) {
            if (entry.suppressed) continue;
            if (entry.source.bones && entry.atlas &&
                std::none_of(models->pilot_preload.begin(), models->pilot_preload.end(),
                             [&](const HdReplacementDraw& draw) { return draw.rgba == entry.rigid.rgba; }))
                models->pilot_preload.push_back(entry.rigid);
            if (entry.atlas && (entry.has_scoped_wheels || entry.wheel_side || entry.source.bones || entry.exhaust)) {
                HdReplacementDraw draw = entry.rigid;
                setDrawAtlas(draw, entry.atlas.get());
                if (entry.source.bones) draw.vertex_count = 0;
                models->preload.push_back(draw);
            }
        }
        for (const auto& entry : models->entries) {
            if (entry.suppressed || !entry.atlas || !(entry.has_scoped_wheels || entry.wheel_side || entry.exhaust)) continue;
            HdReplacementDraw draw = entry.rigid;
            setDrawAtlas(draw, entry.atlas.get());
            if (std::none_of(models->pilot_preload.begin(), models->pilot_preload.end(),
                             [&](const HdReplacementDraw& warm) { return warm.rgba == draw.rgba; }))
                models->pilot_preload.push_back(draw);
        }
        if (std::any_of(models->entries.begin(), models->entries.end(),
                        [](const Entry& entry) { return entry.source.bones != 0; }))
            for (auto& pose : models->poses) pose.matrices.reserve(maxBones);
        models->retargeted.reserve(retarget::Rig::bones);
        return models->entries.empty() ? nullptr : models.release();
    } catch (...) {
        return nullptr;
    }
}

extern "C" void hd_models_close(HdModels *models) { delete models; }

extern "C" int hd_models_rigid(const HdModels *models, const char *key, HdReplacementDraw *out) {
    std::array<uint8_t,32> identity{};
    if (!models || !out || !key || !readIdentity(key,identity)) return 0;
    for (const auto& entry : models->entries) {
        if (entry.suppressed || entry.source.bones || !entry.atlas || entry.source.identity != identity) continue;
        *out = entry.rigid;
        setDrawAtlas(*out,entry.atlas.get());
        out->alpha_cutout = entry.alpha_cutout;
        return 1;
    }
    return 0;
}

extern "C" int hd_models_preload_at(const HdModels *models, unsigned index, HdReplacementDraw *output) {
    if (!models || !output || index >= models->preload.size()) return 0;
    *output = models->preload[index];
    return 1;
}

extern "C" int hd_models_preload_pilot_at(const HdModels *models, unsigned index, HdReplacementDraw *output) {
    if (!models || !output || index >= models->pilot_preload.size()) return 0;
    *output = models->pilot_preload[index];
    return 1;
}

extern "C" int hd_models_preload_default_pilot(const HdModels *models, HdReplacementDraw *output) {
    if (!models || !output) return 0;
    for (const auto& entry : models->entries) {
        if (entry.suppressed || entry.source.bones != 17 || entry.key.size() < headerSize ||
            get32(entry.key.data() + 8) != 333 || get32(entry.key.data() + 12) != 828 || !entry.atlas) continue;
        *output = entry.rigid;
        return 1;
    }
    return 0;
}

extern "C" void hd_models_begin_frame(HdModels *models) {
    if (models) for (auto& pose : models->poses) pose.mesh = 0;
}

#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
extern "C" void hd_models_set_pose_cache(HdModels *models, int enabled) {
    if (!models || models->pose_cache_enabled == (enabled != 0)) return;
    hd_models_begin_frame(models);
    models->pose_cache_enabled = enabled != 0;
}
#endif

extern "C" void hd_models_forget(HdModels *models, uint32_t guest_address, const void *address, size_t length) {
    if (!models || !address) return;
    const auto begin = reinterpret_cast<uintptr_t>(address);
    const auto released = [begin, length](const void *p) {
        return reinterpret_cast<uintptr_t>(p) - begin < length;
    };
    for (auto& draw : models->draws)
        if (released(draw.source.bind_positions) || released(draw.source.uv) || released(draw.source.index_data))
            draw = {};
    for (auto& pose : models->poses)
        if (pose.mesh && uint32_t(pose.mesh - guest_address) < length) pose.mesh = 0;
}

extern "C" unsigned hd_models_last_failure(const HdModels *models) {
    return models ? models->last_failure : 4;
}

extern "C" int hd_models_last_podium_pose_repaired(const HdModels *models) {
    return models && models->last_podium_pose_repaired;
}

extern "C" void hd_models_pose(HdModels *models, uint32_t mesh, const int32_t *matrices, uint32_t count) {
    if (!models || !mesh || !matrices || !count || count > maxBones) return;
    RACE_PROFILE_SCOPE(RACE_PROFILE_MESH);
    auto found = std::find_if(models->poses.begin(), models->poses.end(),
                             [mesh](const Pose& pose) { return pose.mesh == mesh; });
    const size_t source_bytes = size_t(count) * 12 * sizeof *matrices;
#ifdef IFUSE_HD_MODEL_DIAGNOSTICS
    const bool cache = models->pose_cache_enabled;
#else
    constexpr bool cache = true;
#endif
    const bool same_shape = cache && found != models->poses.end() && found->matrices.size() == count;
    // Guest pose storage can be overwritten in place between interpolated draws.
    if (same_shape) {
        if (std::memcmp(found->source.data(), matrices, source_bytes) == 0) return;
    } else if (std::none_of(models->entries.begin(), models->entries.end(),
                            [count](const Entry& entry) { return entry.source.bones == count; })) return;
    Pose& pose = found != models->poses.end() ? *found : models->poses[models->next_pose++ % models->poses.size()];
    pose.mesh = 0;
    try {
        pose.matrices.resize(count);
    } catch (...) {
        return;
    }
    if (cache) {
        std::memcpy(pose.source.data(), matrices, source_bytes);
        matrices = pose.source.data();
    }
    for (size_t bone = 0; bone < count; ++bone)
        for (size_t component = 0; component < 12; ++component)
            pose.matrices[bone][component] = matrices[bone * 12 + component] / 65536.f;
    PROFILE_MODEL_COUNT(MODEL_POSE_CONVERSIONS, 1);
    PROFILE_MODEL_COUNT(MODEL_POSE_BYTES, count * sizeof(SkinMatrix));
    pose.mesh = mesh;
}

extern "C" int hd_models_draw(HdModels *models, uint32_t mesh, const HdSourceDraw *source,
                                const int32_t *posed, HdReplacementDraw *output) {
    return hd_models_draw_for_vehicle(models, mesh, source, posed, nullptr, 0, output);
}

extern "C" int hd_models_polar_crash_shadow(const HdModels *models) {
    return models && models->polar_crash_shadow;
}

extern "C" unsigned hd_models_last_axle_layout(const HdModels *models) {
    return models ? models->last_axle_layout : (unsigned)HD_AXLE_ORIGINAL;
}

extern "C" const uint8_t *hd_models_last_rigid(const HdModels *models) {
    return models ? models->last_rigid : nullptr;
}

extern "C" const uint8_t *hd_models_last_chassis(const HdModels *models) {
    return models ? models->last_chassis : nullptr;
}

extern "C" int hd_models_draw_for_vehicle(HdModels *models, uint32_t mesh, const HdSourceDraw *source,
                                            const int32_t *posed, const uint8_t *chassis, unsigned wheel,
                                            HdReplacementDraw *output) {
    return hd_models_draw_at_lod(models, mesh, source, posed, chassis, wheel, 1, true, output);
}

static int draw_at_lod(HdModels *models, uint32_t mesh, const HdSourceDraw *source,
                       const int32_t *posed, const uint8_t *chassis, unsigned wheel,
                       unsigned lod, int use_normals, unsigned podium, HdReplacementDraw *output) {
    if (!models || !posed || !source || !output) return 0;
    models->last_failure = 1;
    models->last_podium_pose_repaired = false;
    models->last_chassis = nullptr;
    models->last_rigid = nullptr;
    models->last_axle_layout = HD_AXLE_ORIGINAL;
    if (source->bones) chassis = nullptr;
    const unsigned side = chassis && wheel ? 2 - (wheel & 1) : 0;
    const size_t bytes = keySize(source->bones, source->vertices, source->indices, source->index_width);
    if (!bytes || !source->bind_positions || !source->uv || !source->index_data) return 0;
    const auto index = reinterpret_cast<uintptr_t>(source->index_data);
    const auto bind = reinterpret_cast<uintptr_t>(source->bind_positions);
    const size_t slot = ((index >> 1) ^ (index >> 12) ^ (bind >> 3) ^
                         (reinterpret_cast<uintptr_t>(chassis) >> 4) ^ side) % models->draws.size();
    const auto matchesDraw = [&](const CachedDraw& candidate) {
        return candidate.chassis == chassis && candidate.side == side && sameDraw(candidate.source, *source);
    };
    Entry *found;
    {
        RACE_PROFILE_SCOPE(RACE_PROFILE_REGISTRY);
        CachedDraw *cached = nullptr;
        for (size_t probe = 0; probe < 8; ++probe) {
            auto& candidate = models->draws[(slot + probe) % models->draws.size()];
            if (!candidate.source.index_data && !cached) cached = &candidate;
            if (matchesDraw(candidate)) { cached = &candidate; break; }
        }
        if (!cached) cached = &models->draws[slot];
        if (!matchesDraw(*cached)) {
            auto match = std::find_if(models->entries.begin(), models->entries.end(),
                [&](const Entry& entry) {
                    return entry.wheel_side == side &&
                           (!side || !std::memcmp(entry.chassis.data(), chassis, entry.chassis.size())) &&
                           (!entry.suppressed || (chassis &&
                               !std::memcmp(entry.suppressed_by.data(), chassis, entry.suppressed_by.size()))) &&
                           matches(entry, *source, bytes);
                });
            *cached = {*source, chassis, side, match == models->entries.end() ? nullptr : &*match};
        }
        found = cached->entry;
    }
    if (!found) return 0;
    if (found->suppressed) return HD_MODEL_SUPPRESSED;
    models->last_failure = 0;
    Detail *detail = selectDetail(*found, lod);
    const Atlas *atlas = detail ? detail->atlas.get() : found->atlas.get();
    if (!source->bones) {
        if (!found->wheel_side) {
            models->last_rigid = found->source.identity.data();
            models->last_axle_layout = found->axle_layout;
        }
        if (found->has_scoped_wheels) models->last_chassis = found->source.identity.data();
        if (detail) { *output = detail->rigid; return HD_MODEL_REPLACED; }
        *output = found->rigid;
        if (atlas) {
            setDrawAtlas(*output, atlas);
        }
        output->alpha_cutout = found->alpha_cutout;
        return 1;
    }
    const auto pose = std::find_if(models->poses.begin(), models->poses.end(),
                                  [mesh](const Pose& value) { return value.mesh == mesh; });
    if (pose == models->poses.end() || pose->matrices.size() != source->bones) {
        models->last_failure = 2;
        return 0;
    }
    const VisualMesh *&visual = detail ? detail->last_visual : found->last_visual;
    auto& last_pose = detail ? detail->last_pose : found->last_pose;
    bool& last_used_normals = detail ? detail->last_used_normals : found->last_used_normals;
    uint64_t& vertex_revision = detail ? detail->vertex_revision : found->vertex_revision;
    const bool podiumPose = podium && ((podium==1 && found->rig) || found->driven || (source->bones == 17 && source->vertices == 333 &&
                                                       source->indices == 828 && source->material == 1));
    if (!visual || (use_normals && !last_used_normals) || last_pose != pose->matrices ||
        (!detail && found->last_podium_pose != podium)) {
        RACE_PROFILE_SCOPE(RACE_PROFILE_SKIN);
        const auto retargetPose = [&](const std::vector<SkinMatrix>& guest) -> const std::vector<SkinMatrix>& {
            if (found->rig)
                retarget::apply(*found->rig, guest, models->retargeted, podiumPose);
            else if (found->driven)
                retarget::apply(*found->driven, guest, models->retargeted, podiumPose);
            else if(found->pilot==5) { models->retargeted=guest;directFit(*found,models->retargeted); }
            else
                return guest;
            if(podium==1 && found->pilot) celebrate(*found,guest,models->retargeted);
            return models->retargeted;
        };
        // Skinning permits the external mesh to extend past the low-poly
        // envelope. Guest visibility and the original pose still gate this draw.
        auto& model = detail ? detail->model : found->model;
        const auto& matrices = retargetPose(pose->matrices);
        visual = model.render(found->source, matrices, {}, true, true, use_normals != 0, true);
        if (!visual) {
            // Fuse interpolates fixed-point skin matrices element by element.
            // Preserve the translations. In the cockpit, repair before retargeting
            // so that the seated rig can reconstruct its anchors and grip targets.
            const auto& input = podium ? matrices : pose->matrices;
            const SkinMatrix identity{1,0,0,0, 0,1,0,0, 0,0,1,0};
            const auto root = retarget::podiumRotation(input.front(), identity);
            auto& repaired = models->repaired_pose;
            repaired.resize(input.size());
            for (size_t bone = 0; bone < input.size(); ++bone) {
                const auto& sourceMatrix = input[bone];
                auto& matrix = repaired[bone];
                matrix = retarget::podiumRotation(sourceMatrix, root);
                for (size_t row = 0; row < 3; ++row) matrix[row*4+3] = sourceMatrix[row*4+3];
            }
            const auto& renderPose = podium ? repaired : retargetPose(repaired);
            visual = model.render(found->source, renderPose, {}, true, true, use_normals != 0, true);
            models->last_podium_pose_repaired = podium && visual;
        }
        PROFILE_MODEL_COUNT(MODEL_SKIN_RUNS, 1);
        if (visual) {
            PROFILE_MODEL_COUNT(MODEL_SKIN_VERTICES, static_cast<uint32_t>(visual->vertices.size()));
            PROFILE_MODEL_COUNT(MODEL_POSE_BYTES, static_cast<uint32_t>(pose->matrices.size() * sizeof(SkinMatrix)));
            PROFILE_MODEL_COUNT(MODEL_POSE_GROWTHS, last_pose.capacity() < pose->matrices.size());
            last_pose = pose->matrices;
            last_used_normals = use_normals != 0;
            vertex_revision = ++models->skin_revision;
            if (!detail) found->last_podium_pose = podium;
        }
    } else PROFILE_MODEL_COUNT(MODEL_SKIN_HITS, 1);
    if (!visual) {
        models->last_failure = 3;
        return 0;
    }
    static_assert(sizeof(DrawVertex) == 8 * sizeof(float));
    *output = makeDraw(*visual, atlas, detail ? detail->rigid.lod : 1, detail ? detail->rigid.alpha_cutout : found->alpha_cutout);
    output->index_key = detail ? detail->rigid.index_key : found->rigid.index_key;
    output->vertex_revision = vertex_revision;
    return 1;
}

extern "C" int hd_models_draw_at_lod(HdModels *models, uint32_t mesh, const HdSourceDraw *source,
                                     const int32_t *posed, const uint8_t *chassis, unsigned wheel,
                                     unsigned lod, int use_normals, HdReplacementDraw *output) {
    return draw_at_lod(models, mesh, source, posed, chassis, wheel, lod, use_normals, false, output);
}

extern "C" int hd_models_draw_podium_pilot(HdModels *models, uint32_t mesh, const HdSourceDraw *source,
                                          const int32_t *posed, int use_normals, unsigned place, HdReplacementDraw *output) {
    return draw_at_lod(models, mesh, source, posed, nullptr, 0, 1, use_normals, place, output);
}

extern "C" uint32_t hd_models_capture(const char *directory, const HdSourceDraw *source) {
    if (!keySize(source->bones, source->vertices, source->indices, source->index_width)) return 0;
    const auto prefix = header(*source);
    const void *chunks[] = {prefix.data(), source->bind_positions, source->uv, source->index_data};
    const size_t sizes[] = {prefix.size(), source->vertices * 12u, source->vertices * 8u,
                            source->indices * source->index_width};
    uint32_t hash = 2166136261u;
    for (size_t chunk = 0; chunk < 4; ++chunk) {
        const auto *data = static_cast<const uint8_t *>(chunks[chunk]);
        for (size_t i = 0; i < sizes[chunk]; ++i) hash = (hash ^ data[i]) * 16777619u;
    }
    char path[768];
    const int length = std::snprintf(path, sizeof path, "%s/hd-source-%08x.nrs", directory, hash);
    if (length < 0 || size_t(length) >= sizeof path) return 0;
#ifdef _WIN32
    FILE *file = nullptr;
    const int open_error = fopen_s(&file, path, "wbx");
#else
    auto *file = std::fopen(path, "wbx");
    const int open_error = file ? 0 : errno;
#endif
    if (!file) return open_error == EEXIST ? hash : 0;
    bool complete = true;
    for (size_t chunk = 0; chunk < 4; ++chunk) complete &= std::fwrite(chunks[chunk], 1, sizes[chunk], file) == sizes[chunk];
    complete &= std::fclose(file) == 0;
    if (!complete) std::remove(path);
    return complete ? hash : 0;
}
