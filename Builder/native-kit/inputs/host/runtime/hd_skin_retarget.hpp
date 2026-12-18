#pragma once

#include "model_visual_override.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace fuse_override {
namespace retarget {

struct Arm {
    Vec3 referenceWrist, wrist, palm;
};

struct Rig {
    static constexpr size_t bones = 17;
    std::array<int, bones> parent;
    Vec3 pelvis;
    float pitch, headPitch;
    std::array<Vec3, bones> modern, fuse;
    std::array<Arm, 2> arms;
    bool supportedWrists = false;
};

struct DrivenRig {
    struct Joint { int parent; Vec3 modern, fuse; };
    struct Grip { unsigned upper, elbow, wrist; Vec3 target, referenceWrist; };
    std::vector<Joint> joints;
    std::array<Grip, 2> grips;
    Vec3 seat;
    float pitch = 0.f;
    bool supportedWrists = false;
    bool quadruped = false;
};

inline Vec3 add(const Vec3& a, const Vec3& b) { return {a[0]+b[0], a[1]+b[1], a[2]+b[2]}; }
inline Vec3 sub(const Vec3& a, const Vec3& b) { return {a[0]-b[0], a[1]-b[1], a[2]-b[2]}; }
inline Vec3 scale(const Vec3& a, float s) { return {a[0]*s, a[1]*s, a[2]*s}; }
inline float dot(const Vec3& a, const Vec3& b) { return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; }
inline Vec3 cross(const Vec3& a, const Vec3& b) {
    return {a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0]};
}
inline float length(const Vec3& a) { return std::sqrt(dot(a, a)); }
inline Vec3 unit(const Vec3& a) { return scale(a, 1.f / length(a)); }

inline Vec3 rotate(const SkinMatrix& a, const Vec3& v) {
    return {dot({a[0], a[1], a[2]}, v), dot({a[4], a[5], a[6]}, v), dot({a[8], a[9], a[10]}, v)};
}

inline Vec3 point(const SkinMatrix& a, const Vec3& v) { return add(rotate(a, v), {a[3], a[7], a[11]}); }

inline SkinMatrix multiply(const SkinMatrix& a, const SkinMatrix& b) {
    SkinMatrix result{};
    for (size_t i = 0; i < 3; ++i)
        for (size_t j = 0; j < 3; ++j)
            result[i*4+j] = dot({a[i*4], a[i*4+1], a[i*4+2]}, {b[j], b[4+j], b[8+j]});
    return result;
}

inline SkinMatrix pitchRotation(float angle) {
    const float c = std::cos(angle), s = std::sin(angle);
    return {1,0,0,0, 0,c,-s,0, 0,s,c,0};
}

inline SkinMatrix supportedWrist(const SkinMatrix& forearm, const SkinMatrix& guestForearm,
                                  const SkinMatrix& guestWrist) {
    const auto& a = guestForearm;
    const SkinMatrix inverse{a[0],a[4],a[8],0, a[1],a[5],a[9],0, a[2],a[6],a[10],0};
    const auto articulation = multiply(inverse, guestWrist);
    // A small wrist motion is still transferred. A large bind-frame mismatch
    // must not impart another turn after the forearm has been aimed at the wheel.
    return articulation[0] + articulation[5] + articulation[10] >= 2.8f ?
        multiply(forearm, articulation) : forearm;
}

inline void anchor(SkinMatrix& matrix, const Vec3& rest, const Vec3& pose) {
    const auto translation = sub(pose, rotate(matrix, rest));
    for (size_t i = 0; i < 3; ++i) matrix[i*4+3] = translation[i];
}

inline SkinMatrix quadrupedBasis(const SkinMatrix& root, const SkinMatrix& guest, float pitch) {
    const SkinMatrix inverse{root[0],root[4],root[8],0, root[1],root[5],root[9],0, root[2],root[6],root[10],0};
    const auto relative = multiply(inverse, guest);
    // The quadruped bind axes differ from the historical seated rig. Carry a
    // small proper rotation relative to the root without folding the chest.
    const auto x = unit({.70f+.30f*relative[0], .30f*relative[4], .30f*relative[8]});
    const Vec3 sourceY{.30f*relative[1], .70f+.30f*relative[5], .30f*relative[9]};
    const auto z = unit(cross(x,sourceY));
    const auto y = cross(z,x);
    const SkinMatrix motion{x[0],y[0],z[0],0, x[1],y[1],z[1],0, x[2],y[2],z[2],0};
    return multiply(root, multiply(pitchRotation(pitch), motion));
}

inline SkinMatrix align(SkinMatrix current, const Vec3& rest, const Vec3& desired) {
    const auto from = unit(rotate(current, rest));
    const auto to = unit(desired);
    const float cosine = std::clamp(dot(from, to), -1.f, 1.f);
    auto axis = cross(from, to);
    if (cosine < -.9999f) {
        axis = cross(from, std::abs(from[1]) < .8f ? Vec3{0, 1, 0} : Vec3{1, 0, 0});
        axis = unit(axis);
        for (size_t i = 0; i < 3; ++i) {
            const Vec3 column{current[i], current[4+i], current[8+i]};
            const auto aligned = sub(scale(axis, 2.f*dot(axis, column)), column);
            for (size_t j = 0; j < 3; ++j) current[j*4+i] = aligned[j];
        }
        return current;
    }
    for (size_t i = 0; i < 3; ++i) {
        const Vec3 column{current[i], current[4+i], current[8+i]};
        const auto step = cross(axis, column);
        const auto aligned = add(add(column, step), scale(cross(axis, step), 1.f/(1.f+cosine)));
        for (size_t j = 0; j < 3; ++j) current[j*4+i] = aligned[j];
    }
    return current;
}

inline SkinMatrix podiumRotation(const SkinMatrix& guest, const SkinMatrix& fallback) {
    const Vec3 x{guest[0], guest[4], guest[8]};
    const Vec3 y{guest[1], guest[5], guest[9]};
    const Vec3 z = cross(x, y);
    if (dot(x, x) < 1.e-6f || dot(z, z) < 1.e-6f) return fallback;
    const Vec3 ix = unit(x), iz = unit(z), iy = cross(iz, ix);
    return {ix[0], iy[0], iz[0], 0, ix[1], iy[1], iz[1], 0, ix[2], iy[2], iz[2], 0};
}

inline void applyPodium(const DrivenRig& rig, const std::vector<SkinMatrix>& guest,
                        std::vector<SkinMatrix>& result) {
    result.resize(guest.size());
    constexpr SkinMatrix identity{1,0,0,0, 0,1,0,0, 0,0,1,0};
    const auto root = podiumRotation(guest[0], identity);
    for (size_t i = 0; i < result.size(); ++i) {
        const auto& joint = rig.joints[i];
        const auto& parent = i ? result[joint.parent] : identity;
        result[i] = i ? podiumRotation(guest[i], rig.quadruped ? root : parent) : root;
        if (rig.quadruped) {
            // Polar's lower limbs were baked in the fitted torso basis.
            // Retain that bind-axis correction without driving the paws to the wheel.
            const float bindPitch = i >= 3 && i <= 5 ? rig.pitch * .68f : rig.pitch;
            result[i] = quadrupedBasis(root, result[i], bindPitch);
        }
        const Vec3 target = i ? point(parent, joint.modern) :
            add(rig.seat, sub(point(guest[0], joint.fuse), joint.fuse));
        anchor(result[i], joint.modern, target);
    }
}

inline void apply(const DrivenRig& rig, const std::vector<SkinMatrix>& guest,
                  std::vector<SkinMatrix>& result, bool podium) {
    if (podium) {
        applyPodium(rig, guest, result);
        return;
    }
    result = guest;
    const SkinMatrix seatRotation = pitchRotation(rig.pitch);
    if (rig.pitch != 0.f) {
        for (size_t i = 0; i < result.size(); ++i) {
            const float pitch = i >= 3 && i <= 5 ? rig.pitch*.68f : rig.pitch;
            result[i] = rig.quadruped ? quadrupedBasis(guest[0],guest[i],pitch) : multiply(guest[i],seatRotation);
        }
    }
    for (size_t i = 0; i < rig.joints.size(); ++i) {
        const auto& joint = rig.joints[i];
        const Vec3 target = i == 0 ? add(rig.seat, sub(point(guest[0], joint.fuse), joint.fuse)) :
            point(result[joint.parent], joint.modern);
        anchor(result[i], joint.modern, target);
    }
    for (const auto& grip : rig.grips) {
        const auto& upper = rig.joints[grip.upper];
        const auto& elbow = rig.joints[grip.elbow];
        const auto& wrist = rig.joints[grip.wrist];
        const auto shoulder = point(result[grip.upper], upper.modern);
        const auto first = sub(elbow.modern, upper.modern);
        const auto second = sub(wrist.modern, elbow.modern);
        const auto guestWrist = point(guest[grip.wrist], wrist.fuse);
        const bool moves = length(sub(guestWrist, wrist.fuse)) > .04f;
        const auto drivingGoal = add(grip.target, scale(sub(guestWrist,
            rig.supportedWrists ? grip.referenceWrist : grip.target), rig.quadruped ? .18f : .35f));
        const auto goal = moves ? drivingGoal : grip.target;
        const auto delta = sub(goal, shoulder);
        const float a = length(first), b = length(second), d = length(delta);
        const auto axis = d > .001f ? unit(delta) : Vec3{0, 0, -1};
        const float reach = std::clamp(d, std::abs(a-b)+.001f, a+b-.001f);
        const float side = shoulder[0] < 0.f ? -1.f : 1.f;
        const Vec3 bend = rig.quadruped ? Vec3{side, -.28f, .14f} : Vec3{side*.4f, -1.f, 0.f};
        auto pole = sub(bend, scale(axis, dot(axis, bend)));
        if (length(pole) < .01f) pole = cross(axis, std::abs(axis[0]) < .8f ? Vec3{1,0,0} : Vec3{0,0,1});
        const float along = (a*a-b*b+reach*reach)/(2*reach);
        const auto elbowTarget = add(shoulder, add(scale(axis, along), scale(unit(pole), std::sqrt(std::max(0.f, a*a-along*along)))));
        const auto wristTarget = add(shoulder, scale(axis, reach));
        if (rig.supportedWrists) {
            const auto& collar = result[upper.parent];
            result[grip.upper] = align(collar, first, sub(elbowTarget, shoulder));
            result[grip.elbow] = align(result[grip.upper], second, sub(wristTarget, elbowTarget));
            result[grip.wrist] = supportedWrist(result[grip.elbow], guest[grip.elbow], guest[grip.wrist]);
        } else {
            result[grip.upper] = align(result[grip.upper], first, sub(elbowTarget, shoulder));
            result[grip.elbow] = align(result[grip.elbow], second, sub(wristTarget, elbowTarget));
        }
        anchor(result[grip.upper], upper.modern, shoulder);
        anchor(result[grip.elbow], elbow.modern, elbowTarget);
        anchor(result[grip.wrist], wrist.modern, wristTarget);
        // Some historical rigs have a cuff joint between the forearm and hand.
        for (int at = wrist.parent; at > static_cast<int>(grip.elbow); at = rig.joints[at].parent)
            result[at] = result[grip.elbow];
    }
}

inline void apply(const Rig& rig, const std::vector<SkinMatrix>& guest, std::vector<SkinMatrix>& result,
                  bool podium = false) {
    result.resize(Rig::bones);
    const float c = std::cos(rig.pitch), s = std::sin(rig.pitch);
    const SkinMatrix seat{1,0,0,0, 0,c,-s,0, 0,s,c,0};
    const float ch = std::cos(rig.headPitch), sh = std::sin(rig.headPitch);
    const SkinMatrix head{1,0,0,0, 0,ch,-sh,0, 0,sh,ch,0};
    std::array<Vec3, Rig::bones> origins;
    // Recover the animated joint origins from Fuse's skin matrices. Transfer
    // rotation to the modern rest basis, keeping the modern parent offsets.
    origins[0] = add(rig.pelvis, sub(point(guest[0], rig.fuse[0]), rig.fuse[0]));
    for (size_t i = 0; i < result.size(); ++i) {
        result[i] = multiply(guest[i], i >= 2 && i <= 6 ? head : seat);
        if (i) {
            const auto p = rig.parent[i];
            origins[i] = add(origins[p], rotate(result[p], sub(rig.modern[i], rig.modern[p])));
        }
        anchor(result[i], rig.modern[i], origins[i]);
    }
    for (size_t side = 0; side < rig.arms.size(); ++side) {
        const size_t collar = 7 + 5*side, upper = collar+1, elbow = collar+2, wrist = collar+3, fingers = collar+4;
        const bool opposite = rig.supportedWrists && rig.modern[wrist][0] * rig.fuse[wrist][0] < 0;
        const size_t guestWrist = opposite ? 10 + 5*(1-side) : wrist;
        const auto& arm = rig.arms[side];
        const float sign = side ? -1.f : 1.f;
        // The short modern clavicle follows the chest. The historical clavicle
        // is part of the much longer arm chain and would pull the shoulder seam.
        result[collar] = result[rig.parent[collar]];
        const auto shoulder = point(result[collar], rig.modern[upper]);
        auto motion = sub(point(guest[guestWrist], rig.fuse[guestWrist]), arm.referenceWrist);
        if (podium) {
            motion[0] *= .35f;
            motion[2] *= .70f;
        }
        const auto goal = add(arm.wrist, motion);
        const auto upperBind = sub(rig.modern[elbow], rig.modern[upper]);
        const auto lowerBind = sub(rig.modern[wrist], rig.modern[elbow]);
        const auto palmBind = sub(rig.modern[fingers], rig.modern[wrist]);
        const float a = length(upperBind), b = length(lowerBind);
        const auto offset = sub(goal, shoulder);
        const auto axis = length(offset) > .001f ? unit(offset) : Vec3{0, 0, -1};
        const float reach = std::clamp(length(offset), std::abs(a-b)+.001f, a+b-.001f);
        const auto bend = rotate(guest[rig.parent[collar]], {sign*.65f, -1, 0});
        auto pole = sub(bend, scale(axis, dot(axis, bend)));
        if (length(pole) < .01f) pole = cross(axis, std::abs(axis[0]) < .8f ? Vec3{1, 0, 0} : Vec3{0, 0, 1});
        const float along = (a*a-b*b+reach*reach)/(2.f*reach);
        const auto elbowTarget = add(shoulder, add(scale(axis, along), scale(unit(pole), std::sqrt(std::max(0.f, a*a-along*along)))));
        const auto wristTarget = add(shoulder, scale(axis, reach));
        result[upper] = align(rig.supportedWrists && !podium ? result[collar] : result[upper], upperBind, sub(elbowTarget, shoulder));
        result[elbow] = align(rig.supportedWrists && !podium ? result[upper] : result[elbow], lowerBind, sub(wristTarget, elbowTarget));
        const auto palmTarget = podium ? sub(wristTarget, elbowTarget)
                                       : rotate(guest[rig.parent[collar]], arm.palm);
        if (rig.supportedWrists && !podium) {
            result[wrist] = align(supportedWrist(result[elbow], guest[guestWrist-1], guest[guestWrist]), palmBind, palmTarget);
            result[fingers] = result[wrist];
        } else {
            result[wrist] = align(result[wrist], palmBind, palmTarget);
            result[fingers] = align(result[fingers], palmBind, palmTarget);
        }
        anchor(result[upper], rig.modern[upper], shoulder);
        anchor(result[elbow], rig.modern[elbow], elbowTarget);
        anchor(result[wrist], rig.modern[wrist], wristTarget);
        anchor(result[fingers], rig.modern[fingers], point(result[wrist], rig.modern[fingers]));
    }
    if (podium) {
        // Keep the animated joint positions while removing rotation error from
        // the shortest-arc solve near the ends of the victory gesture.
        for (size_t i = 7; i < result.size(); ++i) {
            auto& m = result[i];
            const Vec3 joint = point(m, rig.modern[i]);
            const Vec3 x = unit({m[0], m[1], m[2]});
            const Vec3 z = unit(cross(x, {m[4], m[5], m[6]}));
            const Vec3 y = cross(z, x);
            m = {x[0], x[1], x[2], 0, y[0], y[1], y[2], 0, z[0], z[1], z[2], 0};
            anchor(m, rig.modern[i], joint);
        }
    }
}

} // namespace retarget
} // namespace fuse_override
