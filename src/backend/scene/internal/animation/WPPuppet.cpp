#include "WPPuppet.hpp"
#include "scene/SceneMesh.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <sstream>
#include <nlohmann/json.hpp>
#include "utils/Logging.h"

using namespace wallpaper;
using namespace Eigen;

static Quaterniond ToQuaternion(Vector3f euler) {
    const std::array<Vector3d, 3> axis { Vector3d::UnitX(), Vector3d::UnitY(), Vector3d::UnitZ() };
    return AngleAxis<double>(euler.z(), axis[2]) * AngleAxis<double>(euler.y(), axis[1]) *
           AngleAxis<double>(euler.x(), axis[0]);
};

struct BindLinear {
    Quaterniond rotation;
    Vector3f    scale;
};

static BindLinear DecomposeBindLinear(const Matrix3f& linear) {
    Matrix3f rot = linear;
    Vector3f scale { rot.col(0).norm(), rot.col(1).norm(), rot.col(2).norm() };
    for (int i = 0; i < 3; ++i) {
        if (scale[i] > 0.000001f) {
            rot.col(i) /= scale[i];
        } else {
            rot.col(i).setZero();
            rot(i, i) = 1.0f;
            scale[i]  = 1.0f;
        }
    }
    if (rot.determinant() < 0.0f) {
        scale.x() = -scale.x();
        rot.col(0) *= -1.0f;
    }

    Quaterniond q { rot.cast<double>() };
    q.normalize();
    return { q, scale };
}

static bool HasAuthoredTrack(const WPPuppet::Animation::BoneFrames& track) {
    constexpr float kEpsilon = 1e-6f;
    auto            non_zero = [](const Eigen::Vector3f& value) {
        return value.cwiseAbs().maxCoeff() > kEpsilon;
    };
    auto non_default_scale = [](const Eigen::Vector3f& value) {
        const bool zero = value.cwiseAbs().maxCoeff() <= kEpsilon;
        const bool one  = (value - Eigen::Vector3f::Ones()).cwiseAbs().maxCoeff() <= kEpsilon;
        return ! zero && ! one;
    };

    for (const auto& frame : track.frames) {
        if (non_zero(frame.position) || non_zero(frame.angle) || non_default_scale(frame.scale)) {
            return true;
        }
    }
    return false;
}

static void ParseBoneSimulationJson(WPPuppet::Bone& bone) {
    bone.simulation = {};
    if (bone.simulation_json.empty()) return;
    const auto j = nlohmann::json::parse(bone.simulation_json, nullptr, false);
    if (j.is_discarded() || ! j.is_object()) return;

    auto& sim = bone.simulation;
    auto read_bool = [&](const char* key, bool& out) {
        if (j.contains(key) && j[key].is_boolean()) out = j[key].get<bool>();
        else if (j.contains(key) && j[key].is_number()) out = j[key].get<double>() != 0.0;
    };
    auto read_float = [&](const char* key, float& out) {
        if (j.contains(key) && j[key].is_number()) out = j[key].get<float>();
    };

    std::string mode_str;
    if (j.contains("mode") && j["mode"].is_string()) mode_str = j["mode"].get<std::string>();
    else if (j.contains("type") && j["type"].is_string()) mode_str = j["type"].get<std::string>();
    else if (j.contains("simulation") && j["simulation"].is_string()) mode_str = j["simulation"].get<std::string>();
    if (mode_str == "spring") sim.mode = WPPuppet::Bone::SimulationConfig::Mode::Spring;
    else if (mode_str == "rigid") sim.mode = WPPuppet::Bone::SimulationConfig::Mode::Rigid;

    read_bool("physicsrotation", sim.physics_rotation);
    if (! j.contains("physicsrotation")) read_bool("rotation", sim.physics_rotation);
    read_bool("physicstranslation", sim.physics_translation);
    if (! j.contains("physicstranslation")) read_bool("translation", sim.physics_translation);
    if (sim.mode == WPPuppet::Bone::SimulationConfig::Mode::None &&
        (sim.physics_rotation || sim.physics_translation)) {
        sim.mode = WPPuppet::Bone::SimulationConfig::Mode::Spring;
    }
    if (sim.mode != WPPuppet::Bone::SimulationConfig::Mode::None &&
        ! sim.physics_rotation && ! sim.physics_translation) {
        sim.physics_rotation = true;
    }

    read_float("rotationalstiffness", sim.rot_stiffness);
    if (! j.contains("rotationalstiffness")) read_float("stiffness", sim.rot_stiffness);
    read_float("rotationalfriction", sim.rot_friction);
    if (! j.contains("rotationalfriction")) read_float("friction", sim.rot_friction);
    if (! j.contains("rotationalfriction") && ! j.contains("friction")) read_float("damping", sim.rot_friction);
    read_float("rotationalinertia", sim.rot_inertia);
    if (! j.contains("rotationalinertia")) read_float("inertia", sim.rot_inertia);

    read_float("translationalstiffness", sim.trans_stiffness);
    if (! j.contains("translationalstiffness")) read_float("stiffness", sim.trans_stiffness);
    read_float("translationalfriction", sim.trans_friction);
    if (! j.contains("translationalfriction")) read_float("friction", sim.trans_friction);
    if (! j.contains("translationalfriction") && ! j.contains("friction")) read_float("damping", sim.trans_friction);
    read_float("translationalinertia", sim.trans_inertia);
    if (! j.contains("translationalinertia")) read_float("inertia", sim.trans_inertia);

    read_float("maxdistance", sim.max_distance);
    read_bool("gravityenabled", sim.gravity_enabled);
    if (! j.contains("gravityenabled")) read_bool("gravity", sim.gravity_enabled);
    read_float("tipmass", sim.tip_mass);
    if (! j.contains("tipmass")) read_float("mass", sim.tip_mass);
    read_float("tipsize", sim.tip_size);
    read_float("tipforwardangle", sim.tip_forward_angle_deg);

    if (j.contains("gravitydirection")) {
        const auto& gd = j["gravitydirection"];
        if (gd.is_array() && gd.size() >= 2) {
            sim.gravity_direction.x() = gd[0].get<float>();
            sim.gravity_direction.y() = gd[1].get<float>();
            sim.gravity_direction.z() = gd.size() >= 3 ? gd[2].get<float>() : 0.0f;
        } else if (gd.is_string()) {
            std::istringstream iss(gd.get<std::string>());
            float gx = 0.0f, gy = -1.0f, gz = 0.0f;
            if (iss >> gx >> gy) {
                iss >> gz;
                sim.gravity_direction = { gx, gy, gz };
            }
        }
        const float glen = sim.gravity_direction.norm();
        if (glen > 1e-5f) sim.gravity_direction /= glen;
    }

    read_bool("limitrotation", sim.limit_rotation);
    read_float("minangle", sim.min_angle_deg);
    read_float("maxangle", sim.max_angle_deg);
    read_bool("limittorque", sim.limit_torque);
    read_float("maxtorque", sim.max_torque);
    read_bool("interactive", sim.interactive_drag);
}

void WPPuppet::prepared() {
    for (uint i = 0; i < bones.size(); i++) {
        auto& bone = bones[i];
        if (! bone.noFileParent() && bone.file_parent >= i) {
            LOG_ERROR("puppet bone %u has invalid file parent %u during prepare, fallback to root",
                      i, bone.file_parent);
            bone.file_parent = NO_PARENT;
        }
        if (! bone.noBindParent() && bone.bind_parent >= i) {
            LOG_ERROR("puppet bone %u has invalid bind parent %u during prepare, fallback to root",
                      i, bone.bind_parent);
            bone.bind_parent = NO_PARENT;
        }
        if (! bone.noAnimParent() && bone.anim_parent >= i) {
            LOG_ERROR("puppet bone %u has invalid animation parent %u during prepare, fallback to root",
                      i, bone.anim_parent);
            bone.anim_parent = NO_PARENT;
        }

        if (bone.noBindParent()) {
            bone.world_bind = bone.local_bind;
            if (world_anchored_bones) {
                bone.world_bind.pretranslate(bone.vertex_centroid_offset);
            }
        } else {
            bone.world_bind = bones[bone.bind_parent].world_bind * bone.local_bind;
        }
        bone.inv_bind = bone.world_bind.inverse();
        ParseBoneSimulationJson(bone);
    }
    for (uint i = 0; i < bones.size(); i++) {
        auto& sim = bones[i].simulation;
        if (sim.tip_size > 0.0f) {
            sim.effective_tip_size = sim.tip_size;
        } else {
            uint child_count = 0;
            uint only_child  = 0;
            for (uint c = i + 1; c < bones.size(); ++c) {
                if (bones[c].bind_parent == i) {
                    child_count++;
                    only_child = c;
                }
            }
            if (child_count == 1) {
                const float d = (bones[only_child].world_bind.translation() -
                                 bones[i].world_bind.translation())
                                    .norm();
                sim.effective_tip_size = d > 1e-3f ? d : 32.0f;
            } else {
                sim.effective_tip_size = 32.0f;
            }
        }
    }
    for (auto& anim : anims) {
        anim.frame_time = 1.0f / anim.fps;
        anim.max_time   = anim.length / anim.fps;
        for (auto& b : anim.bframes_array) {
            for (auto& f : b.frames) {
                f.quaternion = ToQuaternion(f.angle);
            }
        }
    }

    m_final_affines.resize(bones.size());
    m_bone_model_affines.resize(bones.size());
}

std::span<const Eigen::Affine3f> WPPuppet::genFrame(WPPuppetLayer& puppet_layer,
                                                    double         time) noexcept {
    (void)puppet_layer.m_global_blend;

    puppet_layer.updateInterpolation(time);
    puppet_layer.m_bone_alpha.assign(bones.size(), 1.0f);
    auto& morphs = puppet_layer.m_morph_deltas;
    morphs.assign(morph_targets.empty() ? 0 : morph_targets.front().size(), { 0, 0, 0, 1 });
    for (const auto& layer : puppet_layer.m_layers) {
        if (! layer.anim || ! layer.anim_layer.visible) continue;
        const auto& info = layer.interp_info;
        const auto& curves = layer.anim->alpha_frames;
        const auto weight = std::clamp(static_cast<float>(layer.anim_layer.blend), 0.0f, 1.0f);
        for (const auto& curve : layer.anim->morph_curves) {
            if (curve.values.empty() || curve.target >= morph_targets.size()) continue;
            const auto a = std::min(static_cast<usize>(std::max<idx>(0, info.frame_a)), curve.values.size() - 1);
            const auto b = std::min(static_cast<usize>(std::max<idx>(0, info.frame_b)), curve.values.size() - 1);
            const auto amount = std::lerp(curve.values[a], curve.values[b], static_cast<float>(info.t)) * weight;
            if (amount == 0) continue;
            const auto& target = morph_targets[curve.target];
            for (usize vertex = 0; vertex < morphs.size(); ++vertex) {
                for (usize axis = 0; axis < 3; ++axis)
                    morphs[vertex][axis] += target[vertex][axis] * amount;
                morphs[vertex][3] *= std::lerp(1.0f, target[vertex][3], amount);
            }
        }
        for (usize bone = 0; bone < std::min(bones.size(), curves.size()); ++bone) {
            const auto& values = curves[bone];
            if (values.empty()) continue;
            const auto a = std::min(static_cast<usize>(std::max<idx>(0, info.frame_a)), values.size() - 1);
            const auto b = std::min(static_cast<usize>(std::max<idx>(0, info.frame_b)), values.size() - 1);
            const auto sample = std::lerp(values[a], values[b], static_cast<float>(info.t));
            auto& alpha = puppet_layer.m_bone_alpha[bone];
            alpha = layer.anim_layer.additive ? alpha + (sample - 1.0f) * weight
                                              : std::lerp(alpha, sample, weight);
        }
    }

    for (uint i = 0; i < m_final_affines.size(); i++) {
        const auto& bone   = bones[i];
        auto&       affine = m_final_affines[i];
        affine = Affine3f::Identity();

        Affine3f parent = Affine3f::Identity();
        if (! bone.noAnimParent() && bone.anim_parent < i) {
            parent = m_final_affines[bone.anim_parent];
            if (world_anchored_bones) {
                parent = parent * bones[bone.anim_parent].inv_bind.matrix();
            }
        }

        const WPPuppet::BoneFrame* replace_base_frame { nullptr };
        for (const auto& layer : puppet_layer.m_layers) {
            if (layer.anim == nullptr || ! layer.anim_layer.visible) continue;
            if (i >= layer.anim->bframes_array.size()) continue;
            const auto& track = layer.anim->bframes_array[i];
            if (! HasAuthoredTrack(track)) continue;
            replace_base_frame = std::addressof(track.frames[(usize)0]);
            break;
        }

        const BindLinear  bind_linear = DecomposeBindLinear(bone.local_bind.linear());
        Vector3f          trans { replace_base_frame != nullptr ? replace_base_frame->position
                                                                : bone.local_bind.translation() };
        Vector3f          scale { replace_base_frame != nullptr ? replace_base_frame->scale
                                                                : bind_linear.scale };
        Quaterniond       quat { replace_base_frame != nullptr ? replace_base_frame->quaternion
                                                               : bind_linear.rotation };
        Quaterniond ident { Quaterniond::Identity() };

        for (auto& layer : puppet_layer.m_layers) {
            auto& alayer = layer.anim_layer;
            if (layer.anim == nullptr || ! alayer.visible) continue;
            assert(i < layer.anim->bframes_array.size());
            if (i >= layer.anim->bframes_array.size()) continue;

            auto&  info    = layer.interp_info;
            auto&  track      = layer.anim->bframes_array[i];
            if (! HasAuthoredTrack(track)) continue;
            auto&  frame_base = track.frames[(usize)0];
            auto&  frame_a    = track.frames[(usize)info.frame_a];
            auto&  frame_b    = track.frames[(usize)info.frame_b];

            const double quat_t = info.t;
            const float  t = static_cast<float>(info.t);
            const float  one_t = 1.0f - t;
            const float  blend = static_cast<float>(layer.anim_layer.blend);

            const auto frame_a_quat_delta =
                frame_a.quaternion * frame_base.quaternion.conjugate();
            const auto frame_b_quat_delta =
                frame_b.quaternion * frame_base.quaternion.conjugate();
            quat *= frame_a_quat_delta.slerp(quat_t, frame_b_quat_delta).slerp(
                1.0 - layer.anim_layer.blend, ident);

            const auto frame_a_pos_delta = frame_a.position - frame_base.position;
            const auto frame_b_pos_delta = frame_b.position - frame_base.position;
            trans += blend * (frame_a_pos_delta * one_t + frame_b_pos_delta * t);

            const auto frame_a_scale_delta = frame_a.scale - frame_base.scale;
            const auto frame_b_scale_delta = frame_b.scale - frame_base.scale;
            scale += blend * (frame_a_scale_delta * one_t + frame_b_scale_delta * t);
        }
        if (bone.noBindParent() && world_anchored_bones) {
            trans += bone.vertex_centroid_offset;
        }
        affine.pretranslate(trans);
        affine.rotate(quat.cast<float>());
        affine.scale(scale);
        if (i < puppet_layer.m_bone_overrides.size() && puppet_layer.m_bone_overrides[i].enabled) {
            affine = puppet_layer.m_bone_overrides[i].local_transform;
        }
        affine = parent * affine;
        if (bone.simulation.mode != Bone::SimulationConfig::Mode::None) {
            if (puppet_layer.m_bone_physics.size() != bones.size()) {
                puppet_layer.m_bone_physics.resize(bones.size());
            }
            auto&          st           = puppet_layer.m_bone_physics[i];
            const auto&    sim          = bone.simulation;
            const float    dt           = static_cast<float>(std::clamp(time, 0.0, 0.05));
            const Vector3f target_pos   = affine.translation();
            const float    target_angle = std::atan2(affine.linear()(1, 0), affine.linear()(0, 0));
            const bool     is_dragged =
                puppet_layer.m_pointer_down && puppet_layer.m_drag_bone_index == i;

            if (! st.initialized) {
                st.initialized       = true;
                st.prev_target_pos   = target_pos;
                st.prev_target_angle = target_angle;
            } else if (dt > 1e-6f) {
                const Vector3f target_vel = (target_pos - st.prev_target_pos) / dt;
                float          d_angle    = target_angle - st.prev_target_angle;
                while (d_angle > std::numbers::pi_v<float>) d_angle -= 2.0f * std::numbers::pi_v<float>;
                while (d_angle < -std::numbers::pi_v<float>) d_angle += 2.0f * std::numbers::pi_v<float>;

                if (sim.physics_translation) {
                    const float inertia_scale = std::clamp(1.0f - sim.trans_inertia, 0.0f, 1.0f);
                    Vector3f    accel         = -target_vel * inertia_scale;
                    if (sim.mode == Bone::SimulationConfig::Mode::Spring) {
                        accel += -std::max(0.0f, sim.trans_stiffness) * st.trans_offset;
                    }
                    if (sim.gravity_enabled) {
                        accel += sim.gravity_direction * (std::max(0.0f, sim.tip_mass) * 50.0f);
                    }
                    if (is_dragged) {
                        const Vector3f desired_offset =
                            (puppet_layer.m_pointer_local_pos + puppet_layer.m_drag_grab_offset) -
                            target_pos;
                        const float drag_k = std::max(40.0f, sim.trans_stiffness * 4.0f);
                        accel += (desired_offset - st.trans_offset) * drag_k;
                    }
                    st.trans_vel += accel * dt;
                    st.trans_vel *= std::exp(-std::max(0.0f, sim.trans_friction) * dt);
                    st.trans_offset += st.trans_vel * dt;
                    if (sim.max_distance > 0.0f) {
                        const float dist = st.trans_offset.norm();
                        if (dist > sim.max_distance) {
                            st.trans_offset *= (sim.max_distance / dist);
                            st.trans_vel *= 0.5f;
                        }
                    }
                }

                if (sim.physics_rotation) {
                    const float inertia_scale = std::clamp(1.0f - sim.rot_inertia, 0.0f, 1.0f);
                    const float tip_len       = std::max(1.0f, sim.effective_tip_size);
                    float       torque        = -(d_angle / dt) * inertia_scale;
                    if (sim.mode == Bone::SimulationConfig::Mode::Spring) {
                        torque += -std::max(0.0f, sim.rot_stiffness) * st.rot_offset;
                    }
                    if (sim.gravity_enabled) {
                        const float fwd_rad = target_angle + st.rot_offset +
                                              sim.tip_forward_angle_deg * (std::numbers::pi_v<float> / 180.0f);
                        const Vector3f tip_dir { std::cos(fwd_rad), std::sin(fwd_rad), 0.0f };
                        const float    cross_z = tip_dir.x() * sim.gravity_direction.y() -
                                                 tip_dir.y() * sim.gravity_direction.x();
                        torque += cross_z * std::max(0.0f, sim.tip_mass) * (50.0f / tip_len);
                    }
                    if (is_dragged) {
                        const Vector3f to_ptr =
                            (puppet_layer.m_pointer_local_pos + puppet_layer.m_drag_grab_offset) -
                            (target_pos + st.trans_offset);
                        if (to_ptr.head<2>().squaredNorm() > 1.0f) {
                            const float desired_angle = std::atan2(to_ptr.y(), to_ptr.x());
                            float       err           = desired_angle - (target_angle + st.rot_offset);
                            while (err > std::numbers::pi_v<float>) err -= 2.0f * std::numbers::pi_v<float>;
                            while (err < -std::numbers::pi_v<float>) err += 2.0f * std::numbers::pi_v<float>;
                            torque += err * std::max(25.0f, sim.rot_stiffness * 3.0f);
                        }
                    }
                    if (sim.limit_torque && sim.max_torque > 0.0f) {
                        torque = std::clamp(torque, -sim.max_torque, sim.max_torque);
                    }
                    st.rot_vel += torque * dt;
                    st.rot_vel *= std::exp(-std::max(0.0f, sim.rot_friction) * dt);
                    st.rot_offset += st.rot_vel * dt;
                    if (sim.limit_rotation) {
                        constexpr float kDeg2Rad = std::numbers::pi_v<float> / 180.0f;
                        const float     min_rad  = std::min(sim.min_angle_deg, sim.max_angle_deg) * kDeg2Rad;
                        const float     max_rad  = std::max(sim.min_angle_deg, sim.max_angle_deg) * kDeg2Rad;
                        if (st.rot_offset < min_rad) {
                            st.rot_offset = min_rad;
                            if (st.rot_vel < 0.0f) st.rot_vel = 0.0f;
                        } else if (st.rot_offset > max_rad) {
                            st.rot_offset = max_rad;
                            if (st.rot_vel > 0.0f) st.rot_vel = 0.0f;
                        }
                    }
                }

                st.prev_target_pos   = target_pos;
                st.prev_target_angle = target_angle;
            }

            if (sim.physics_translation && st.trans_offset.squaredNorm() > 1e-12f) {
                affine.pretranslate(st.trans_offset);
            }
            if (sim.physics_rotation && std::abs(st.rot_offset) > 1e-7f) {
                affine.rotate(AngleAxis<float>(st.rot_offset, Vector3f::UnitZ()));
            }
        }
        m_bone_model_affines[i] = affine;
    }

    for (uint i = 0; i < m_final_affines.size(); i++) {
        m_final_affines[i] *= bones[i].inv_bind.matrix();
    }
    return m_final_affines;
}

const WPPuppet::Attachment* WPPuppet::FindAttachment(std::string_view name) const noexcept {
    auto it = std::find_if(attachments.begin(), attachments.end(), [name](const auto& attachment) {
        return attachment.name == name;
    });
    return it == attachments.end() ? nullptr : std::addressof(*it);
}

uint32_t WPPuppet::FindBoneIndex(std::string_view name) const noexcept {
    for (uint32_t i = 0; i < bones.size(); ++i) {
        if (bones[i].name == name) return i;
    }
    return 0xFFFFFFFFu;
}

const Affine3f& WPPuppet::BoneModelTransform(uint32_t index) const noexcept {
    static const Affine3f identity = Affine3f::Identity();
    if (index >= m_bone_model_affines.size()) return identity;
    return m_bone_model_affines[index];
}

static constexpr void genInterpolationInfo(WPPuppet::Animation::InterpolationInfo& info,
                                           double& cur, u32 length, double frame_time,
                                           double max_time) {
    cur          = std::fmod(cur, max_time);
    double _rate = cur / frame_time;

    info.frame_a = ((uint)_rate) % length;
    info.frame_b = (info.frame_a + 1) % length;
    info.t       = _rate - (double)info.frame_a;
}

double WPPuppet::Animation::EndTime() const noexcept {
    if (length <= 1 || frame_time <= std::numeric_limits<double>::epsilon()) return 0.0;
    return frame_time * static_cast<double>(length - 1);
}

WPPuppet::Animation::InterpolationInfo
WPPuppet::Animation::getInterpolationInfo(double* cur_time) const {
    InterpolationInfo _info;
    auto&             _cur_time = *cur_time;

    if (mode == PlayMode::Loop) {
        genInterpolationInfo(_info, _cur_time, (u32)length, frame_time, max_time);
    } else if (mode == PlayMode::Single) {
        // Clamp single-shot layers to the authored end frame so click-triggered animations
        // stay on their last pose instead of wrapping back to the start pose.
        _cur_time = std::clamp(_cur_time, 0.0, EndTime());
        const double frame_position = frame_time <= std::numeric_limits<double>::epsilon()
                                          ? 0.0
                                          : (_cur_time / frame_time);
        const auto last_frame = static_cast<idx>(std::max(length - 1, 0));
        _info.frame_a = std::min(static_cast<idx>(frame_position), last_frame);
        _info.frame_b = std::min(static_cast<idx>(_info.frame_a + 1), last_frame);
        _info.t = _info.frame_a == _info.frame_b
                      ? 0.0
                      : std::clamp(frame_position - static_cast<double>(_info.frame_a), 0.0, 1.0);
    } else if (mode == PlayMode::Mirror) {
        const auto _get_frame = [this](auto f) {
            return f >= length ? (length - 1) - (f - length) : f;
        };
        genInterpolationInfo(_info, _cur_time, (u32)length * 2, frame_time, max_time * 2.0f);
        _info.frame_a = _get_frame(_info.frame_a);
        _info.frame_b = _get_frame(_info.frame_b);
    }

    return _info;
}

void WPPuppetLayer::prepared(std::span<AnimationLayer> alayers) {
    m_layers.resize(alayers.size());
    m_bone_overrides.assign(m_puppet != nullptr ? m_puppet->bones.size() : 0, BoneOverride {});
    m_cached_skinning     = {};
    m_cached_frame_serial = std::numeric_limits<uint64_t>::max();

    if (m_puppet == nullptr) return;

    std::transform(
        alayers.rbegin(), alayers.rend(), m_layers.rbegin(), [this](const auto& layer) {
            const auto& anims = m_puppet->anims;

            auto it = std::find_if(anims.begin(), anims.end(), [&layer](auto& a) {
                return layer.id == a.id;
            });
            const bool has_animation = it != anims.end();

            auto runtime_layer = layer;
            if (has_animation && it->mode == WPPuppet::PlayMode::Single) {
                // Wallpaper Engine uses single-shot puppet layers for event-driven motions such
                // as clicks, so they must start paused until the script explicitly plays them.
                runtime_layer.playing = false;
            }

            // Keep the animation definition even when the authored/user initial state is hidden.
            // User properties may enable the layer later, and dropping the pointer here would make
            // false->true toggles impossible without reparsing the entire puppet.
            return Layer {
                .anim_layer = runtime_layer,
                .blend      = 0.0,
                .anim       = has_animation ? std::addressof(*it) : nullptr,
            };
        });
    RefreshBlendState();
}

void WPPuppetLayer::RefreshBlendState() noexcept {
    // Animation-layer visibility and blend are mutable user/script properties. Rebuilding the
    // normalized weights from the current runtime layer state keeps the base pose available when a
    // previously full-weight animation is disabled, which is what Wallpaper Engine expects.
    m_global_blend = 1.0;
    m_total_blend  = 0.0;

    for (const auto& layer : m_layers) {
        if (layer.anim != nullptr && layer.anim_layer.visible) {
            m_total_blend += layer.anim_layer.blend;
        }
    }

    double remaining_blend = 1.0;
    for (auto layer_it = m_layers.rbegin(); layer_it != m_layers.rend(); ++layer_it) {
        auto& layer = *layer_it;
        layer.blend = 0.0;
        if (layer.anim == nullptr || !layer.anim_layer.visible) continue;

        if (m_total_blend > 1.0) {
            layer.blend = layer.anim_layer.blend / m_total_blend;
            remaining_blend = 0.0;
        } else {
            layer.blend = remaining_blend * layer.anim_layer.blend;
            remaining_blend *= 1.0 - layer.anim_layer.blend;
            remaining_blend = remaining_blend < 0.0 ? 0.0 : remaining_blend;
        }
    }

    m_global_blend = remaining_blend;
    // The skinning matrices depend directly on the rebuilt blend weights, so cached bone matrices
    // must be invalidated even if the frame serial has not advanced yet.
    m_cached_skinning     = {};
    m_cached_frame_serial = std::numeric_limits<uint64_t>::max();
}

std::span<const Eigen::Affine3f> WPPuppetLayer::genFrame(double time) noexcept {
    m_cached_skinning = m_puppet->genFrame(*this, time);
    return m_cached_skinning;
}

std::span<const Eigen::Affine3f> WPPuppetLayer::AdvanceIfNeeded(double time,
                                                                uint64_t frame_serial) noexcept {
    if (!m_puppet) return {};
    if (m_cached_frame_serial != frame_serial) {
        m_cached_skinning     = m_puppet->genFrame(*this, time);
        m_cached_frame_serial = frame_serial;
    }
    return m_cached_skinning;
}

void WPPuppetLayer::ApplyMorphs(SceneMesh& mesh, const Eigen::Vector3f& offset) const {
    if (! m_puppet || m_morph_deltas.empty() || mesh.VertexCount() == 0) return;
    auto& vertices = mesh.GetVertexArray(0);
    // Morph meshes use the padded puppet layout.
    if (vertices.OneSize() != 20 || vertices.VertexCount() != m_puppet->morph_vertices.size()) return;
    for (usize i = 0; i < vertices.VertexCount(); ++i) {
        const auto& base = m_puppet->morph_vertices[i];
        std::array<float, 20> vertex;
        std::copy_n(vertices.Data() + i * vertex.size(), vertex.size(), vertex.begin());
        const std::array<float, 4> delta = base.index == 0 ? std::array<float, 4> { 0, 0, 0, 1 }
                                                         : m_morph_deltas[base.index - 1];
        for (usize axis = 0; axis < 3; ++axis)
            vertex[axis] = base.position[axis] + offset[axis] + delta[axis];
        vertex[19] = delta[3];
        vertices.SetVertexs(i, vertex);
    }
    mesh.SetDirty();
}

void WPPuppetLayer::updateInterpolation(double time) noexcept {
    for (auto& layer : m_layers) {
        layer.anim_layer.pending_events.clear();
        if (layer) {
            double current_time = layer.anim_layer.cur_time;
            if (layer.anim_layer.playing) {
                current_time += time * layer.anim_layer.rate;
                if (layer.anim->mode == WPPuppet::PlayMode::Single) {
                    const double end_time = layer.anim->EndTime();
                    const bool reached_boundary =
                        current_time < 0.0 || current_time > end_time;
                    if (reached_boundary) {
                        // Stop single-shot layers at their terminal frame and arm a completion
                        // callback so scripts can replay them on the next explicit play().
                        current_time = layer.anim_layer.rate < 0.0 ? 0.0 : end_time;
                        layer.anim_layer.playing = false;
                        layer.anim_layer.pending_ended_callback = true;
                    }
                }
                const double previous = layer.anim_layer.cur_time;
                const double delta = current_time - previous;
                const double period = layer.anim->mode == WPPuppet::PlayMode::Loop
                                          ? layer.anim->max_time
                                          : layer.anim->mode == WPPuppet::PlayMode::Mirror
                                                ? 2.0 * layer.anim->max_time : 0.0;
                const auto crossed = [&](double event_time) {
                    if (period > 0.0) {
                        if (delta > 0.0)
                            event_time += (std::floor((previous - event_time) / period) + 1.0) * period;
                        else
                            event_time += (std::ceil((previous - event_time) / period) - 1.0) * period;
                    }
                    constexpr double epsilon = 1e-6;
                    return delta > 0.0 ? event_time > previous + epsilon && event_time <= current_time + epsilon
                                       : delta < 0.0 && event_time < previous - epsilon && event_time >= current_time - epsilon;
                };
                for (usize i = 0; i < layer.anim->events.size(); ++i) {
                    const auto event_time = layer.anim->events[i].time;
                    const bool mirrored = layer.anim->mode == WPPuppet::PlayMode::Mirror &&
                        crossed(period - layer.anim->frame_time - event_time);
                    if (crossed(event_time) || mirrored)
                        layer.anim_layer.pending_events.push_back(i);
                }
            }
            layer.interp_info = layer.anim->getInterpolationInfo(&current_time);
            layer.anim_layer.cur_time = current_time;
        }
    }
}

const WPPuppetLayer::AnimationLayer* WPPuppetLayer::AnimationLayerState(usize index) const noexcept {
    if (index >= m_layers.size()) return nullptr;
    return std::addressof(m_layers[index].anim_layer);
}

WPPuppetLayer::AnimationLayer* WPPuppetLayer::AnimationLayerState(usize index) noexcept {
    if (index >= m_layers.size()) return nullptr;
    return std::addressof(m_layers[index].anim_layer);
}

const WPPuppet::Animation* WPPuppetLayer::AnimationDefinition(usize index) const noexcept {
    if (index >= m_layers.size()) return nullptr;
    return m_layers[index].anim;
}

bool WPPuppetLayer::SetLocalBoneTransform(usize index, const Eigen::Affine3f& transform) noexcept {
    if (!m_puppet || index >= m_puppet->bones.size()) return false;
    if (index >= m_bone_overrides.size()) {
        m_bone_overrides.resize(m_puppet->bones.size());
    }

    m_bone_overrides[index].enabled = true;
    m_bone_overrides[index].local_transform = transform;
    m_cached_skinning = {};
    m_cached_frame_serial = std::numeric_limits<uint64_t>::max();
    return true;
}

void WPPuppetLayer::UpdatePointerInput(bool down, const Eigen::Vector3f& local_pos) noexcept {
    const bool was_down = m_pointer_down;
    m_pointer_down      = down;
    m_pointer_local_pos = local_pos;
    if (! m_puppet) {
        m_drag_bone_index = WPPuppet::NO_PARENT;
        return;
    }
    if (! down) {
        m_drag_bone_index = WPPuppet::NO_PARENT;
        return;
    }
    if (! was_down) {
        uint32_t best_idx  = WPPuppet::NO_PARENT;
        float    best_dist = std::numeric_limits<float>::max();
        for (uint32_t i = 0; i < m_puppet->bones.size(); ++i) {
            const auto& sim = m_puppet->bones[i].simulation;
            if (sim.mode == WPPuppet::Bone::SimulationConfig::Mode::None || ! sim.interactive_drag) {
                continue;
            }
            const Eigen::Vector3f bone_pos =
                m_puppet->BoneModelTransform(i).translation();
            const float grab_radius = std::max(80.0f, sim.effective_tip_size * 1.5f);
            const float dist        = (bone_pos.head<2>() - local_pos.head<2>()).norm();
            if (dist <= grab_radius && dist < best_dist) {
                best_dist = dist;
                best_idx  = i;
            }
        }
        if (best_idx != WPPuppet::NO_PARENT) {
            m_drag_bone_index      = best_idx;
            m_drag_grab_offset     = m_puppet->BoneModelTransform(best_idx).translation() - local_pos;
            m_drag_grab_offset.z() = 0.0f;
        }
    }
}

void WPPuppetLayer::ResetPhysicsState() noexcept {
    m_bone_physics.clear();
    m_drag_bone_index = WPPuppet::NO_PARENT;
    m_pointer_down    = false;
}

WPPuppetLayer::WPPuppetLayer(std::shared_ptr<WPPuppet> pup): m_puppet(pup) {}
WPPuppetLayer::WPPuppetLayer()  = default;
WPPuppetLayer::~WPPuppetLayer() = default;
