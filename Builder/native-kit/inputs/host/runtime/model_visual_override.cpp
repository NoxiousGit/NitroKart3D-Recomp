#include "model_visual_override.hpp"

#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <utility>

namespace fuse_override {
namespace {

constexpr std::uint32_t maxVertices = 65536, maxIndices = 524288, maxBatches = 256;
constexpr std::size_t headerSize = 4 + 32 + 2 + 2 + 4 + 4 + 4;
constexpr std::size_t vertexSize = 48, batchSize = 12;
constexpr std::size_t maxBytes = headerSize + maxVertices * vertexSize + maxIndices * 2 + maxBatches * batchSize;
static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);

class Reader {
public:
    explicit Reader(const std::uint8_t* data) : data_(data) {}

    std::uint16_t u16() {
        const std::uint16_t value = data_[0] | std::uint16_t(data_[1]) << 8;
        data_ += 2;
        return value;
    }

    std::uint32_t u32() {
        const std::uint32_t low = u16();
        return low | std::uint32_t(u16()) << 16;
    }

    float f32() {
        const auto bits = u32();
        float value;
        std::memcpy(&value, &bits, sizeof value);
        return value;
    }

private:
    const std::uint8_t* data_;
};

template<std::size_t N>
bool finite(const std::array<float, N>& vector) {
    for (float value : vector) {
        if (!std::isfinite(value)) return false;
    }
    return true;
}

float squaredLength(const Vec3& vector) {
    return vector[0] * vector[0] + vector[1] * vector[1] + vector[2] * vector[2];
}

bool equalSource(const SourceVisual& a, const SourceVisual& b) {
    return a.identity == b.identity && a.bones == b.bones && a.materials == b.materials;
}

bool contains(const Bounds& bounds, const Vec3& point) {
    for (std::size_t axis = 0; axis < point.size(); ++axis) {
        if (point[axis] < bounds.minimum[axis] - 0.001f || point[axis] > bounds.maximum[axis] + 0.001f)
            return false;
    }
    return true;
}

float rotateRow(const SkinMatrix& matrix, std::size_t row, const Vec3& vector) {
    return matrix[row] * vector[0] + matrix[row + 1] * vector[1] + matrix[row + 2] * vector[2];
}

bool rigid(const SkinMatrix& matrix) {
    if (!finite(matrix)) return false;
    constexpr float tolerance = 0.002f;
    const Vec3 x{matrix[0], matrix[1], matrix[2]}, y{matrix[4], matrix[5], matrix[6]};
    const Vec3 cross{x[1] * y[2] - x[2] * y[1], x[2] * y[0] - x[0] * y[2], x[0] * y[1] - x[1] * y[0]};
    return std::abs(squaredLength(x) - 1.0f) < tolerance &&
        std::abs(squaredLength(y) - 1.0f) < tolerance &&
        std::abs(rotateRow(matrix, 0, y)) < tolerance &&
        std::abs(matrix[8] - cross[0]) < tolerance &&
        std::abs(matrix[9] - cross[1]) < tolerance &&
        std::abs(matrix[10] - cross[2]) < tolerance;
}

} // namespace

bool ModelVisualOverride::load(const std::filesystem::path& path, const SourceVisual& source) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) return false;
    const auto size = input.tellg();
    if (size < static_cast<std::streamoff>(headerSize) || size > static_cast<std::streamoff>(maxBytes))
        return false;
    std::vector<std::uint8_t> data(static_cast<std::size_t>(size));
    if (!input.seekg(0).read(reinterpret_cast<char*>(data.data()), size)) return false;
    return load(data.data(), data.size(), source);
}

bool ModelVisualOverride::load(const std::uint8_t* data, std::size_t size, const SourceVisual& source) {
    if (!data || size < headerSize || size > maxBytes ||
        std::memcmp(data, "NRV1", 4) || std::memcmp(data + 4, source.identity.data(), 32))
        return false;

    Reader reader(data + 36);
    if (reader.u16() != source.bones || reader.u16() != source.materials ||
        source.bones > 1024 || source.materials == 0 || source.materials > 256)
        return false;
    const std::uint32_t vertices = reader.u32(), indices = reader.u32(), batches = reader.u32();
    if (!vertices || vertices > maxVertices || !indices || indices > maxIndices ||
        !batches || batches > maxBatches ||
        size != headerSize + vertices * vertexSize + indices * 2 + batches * batchSize)
        return false;

    std::vector<DrawVertex> bindVertices(vertices);
    std::vector<Skin> skin(vertices);
    for (std::size_t i = 0; i < vertices; ++i) {
        DrawVertex& vertex = bindVertices[i];
        for (float& value : vertex.position) value = reader.f32();
        for (float& value : vertex.normal) value = reader.f32();
        for (float& value : vertex.uv) value = reader.f32();
        if (!finite(vertex.position) || !finite(vertex.normal) || !finite(vertex.uv) ||
            std::abs(squaredLength(vertex.normal) - 1.0f) > 0.001f) return false;
        for (auto& slot : skin[i].bones) slot = reader.u16();
        std::uint32_t sum = 0;
        for (std::size_t j = 0; j < skin[i].weights.size(); ++j) {
            const std::uint16_t weight = skin[i].weights[j] = reader.u16();
            if (weight ? skin[i].bones[j] >= source.bones : skin[i].bones[j] != 0) return false;
            sum += weight;
        }
        if (sum != (source.bones ? 65535u : 0u)) return false;
    }

    VisualMesh posed;
    posed.vertices = bindVertices;
    posed.indices.resize(indices);
    for (auto& index : posed.indices) {
        index = reader.u16();
        if (index >= vertices) return false;
    }
    posed.batches.resize(batches);
    std::uint32_t next = 0;
    for (auto& batch : posed.batches) {
        batch.material = reader.u16();
        if (reader.u16() != 0 || batch.material >= source.materials) return false;
        batch.first = reader.u32();
        batch.count = reader.u32();
        if (batch.first != next || !batch.count || batch.count % 3 || batch.count > indices - next) return false;
        next += batch.count;
    }
    if (next != indices) return false;
    source_ = source;
    bindVertices_ = std::move(bindVertices);
    skin_ = std::move(skin);
    posed_ = std::move(posed);
    return true;
}

const VisualMesh* ModelVisualOverride::render(const SourceVisual& source, const std::vector<SkinMatrix>& pose,
                                             const Bounds& bounds, bool enabled, bool allowOutsideBounds,
                                             bool useNormals, bool keepOpposingNormals) {
    if (!enabled || bindVertices_.empty() || !equalSource(source, source_) || pose.size() != source.bones ||
        !finite(bounds.minimum) || !finite(bounds.maximum)) return nullptr;
    for (const auto& matrix : pose) {
        if (!rigid(matrix)) return nullptr;
    }
    for (std::size_t i = 0; i < bindVertices_.size(); ++i) {
        const auto& vertex = bindVertices_[i];
        auto& output = posed_.vertices[i];
        if (source.bones) {
            output.position = {};
            if (useNormals) output.normal = {};
            for (std::size_t j = 0; j < skin_[i].weights.size(); ++j) {
                if (!skin_[i].weights[j]) continue;
                const float factor = skin_[i].weights[j] / 65535.0f;
                const auto& matrix = pose[skin_[i].bones[j]];
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    const auto row = axis * 4;
                    output.position[axis] += factor * (rotateRow(matrix, row, vertex.position) + matrix[row + 3]);
                    if (useNormals) output.normal[axis] += factor * rotateRow(matrix, row, vertex.normal);
                }
            }
            if (useNormals) {
                float length = std::sqrt(squaredLength(output.normal));
                if (keepOpposingNormals && length < 0.00001f) {
                    // Opposing rotations can cancel the blended normal. Keep this
                    // vertex lit by its strongest influence for the ceremony.
                    const auto& influence = skin_[i];
                    const auto strongest = std::max_element(influence.weights.begin(), influence.weights.end());
                    const auto& matrix = pose[influence.bones[strongest - influence.weights.begin()]];
                    for (std::size_t axis = 0; axis < 3; ++axis)
                        output.normal[axis] = rotateRow(matrix, axis * 4, vertex.normal);
                    length = std::sqrt(squaredLength(output.normal));
                }
                if (!std::isfinite(length) || length < 0.00001f) return nullptr;
                for (float& axis : output.normal) axis /= length;
            }
        }
        if (!finite(output.position) || (!allowOutsideBounds && !contains(bounds, output.position))) return nullptr;
    }
    return &posed_;
}

} // namespace fuse_override
