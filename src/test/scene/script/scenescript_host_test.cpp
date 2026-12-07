#include "backend/scene/internal/scenescript/WPSceneScriptHost.hpp"
#include "backend/scene/internal/parser/WPSceneParser.hpp"
#include "backend/scene/internal/parser/WPSyntheticImageParser.hpp"
#include "backend/scene/internal/scenescript/WPSceneScriptMedia.hpp"

#include <cassert>
#include <cmath>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <fontconfig/fontconfig.h>

#include "backend/scene/internal/scene/include/scene/Scene.h"
#include "backend/scene/internal/scene/include/scene/SceneMaterial.h"
#include "backend/scene/internal/scene/include/scene/SceneMesh.h"
#include "backend/scene/internal/scene/include/scene/SceneCamera.h"
#include "backend/scene/internal/scene/include/scene/SceneImageEffectLayer.h"
#include "backend/scene/internal/scene/include/scene/SceneNode.h"
#include "backend/scene/internal/scene/include/scene/SceneTexture.h"
#include "backend/scene/internal/scene/include/scene/SceneTextPrimitive.h"
#include "backend/scene/internal/text/WPTextLayer.hpp"
#include "backend/scene/internal/shader/WPShaderValueUpdater.hpp"
#include "common/fs/include/fs/Fs.h"
#include "common/fs/include/fs/MemBinaryStream.h"
#include "common/fs/include/fs/VFS.h"
#include "host/audio/include/audio/SoundManager.h"

namespace
{

bool NearlyEqual(double lhs, double rhs, double epsilon = 0.0001) {
    return std::abs(lhs - rhs) <= epsilon;
}

wallpaper::WPSceneScriptRegistration MakeRegistration(
    int32_t object_id,
    std::string object_name,
    std::string property_name,
    wallpaper::WPSceneScriptTargetKind target_kind,
    wallpaper::WPDynamicValue::Type value_type,
    wallpaper::WPDynamicValue base_value) {
    wallpaper::WPSceneScriptRegistration registration;
    registration.object_id = object_id;
    registration.object_name = std::move(object_name);
    registration.property_name = std::move(property_name);
    registration.target_kind = target_kind;
    registration.value_type = value_type;
    registration.base_value = std::move(base_value);
    registration.setting.value = registration.base_value;
    return registration;
}

void BindToUserProperty(wallpaper::WPSceneScriptRegistration& registration, std::string name) {
    wallpaper::UserPropertyBinding binding;
    binding.name = std::move(name);
    registration.setting.property = std::move(binding);
}

std::shared_ptr<wallpaper::SceneNode> MakeLayerNode(int32_t id, std::string name) {
    auto node = std::make_shared<wallpaper::SceneNode>();
    node->ID() = id;
    node->SetName(std::move(name));
    return node;
}

class MemoryFs final : public wallpaper::fs::Fs {
public:
    explicit MemoryFs(std::unordered_map<std::string, std::string> files)
        : m_files(std::move(files)) {}

    bool Contains(std::string_view path) const override {
        return m_files.count(std::string(path)) != 0;
    }

    std::shared_ptr<wallpaper::fs::IBinaryStream> Open(std::string_view path) override {
        const auto it = m_files.find(std::string(path));
        if (it == m_files.end()) return nullptr;
        return std::make_shared<wallpaper::fs::MemBinaryStream>(
            std::vector<uint8_t>(it->second.begin(), it->second.end()));
    }

    std::shared_ptr<wallpaper::fs::IBinaryStreamW> OpenW(std::string_view) override {
        return nullptr;
    }

private:
    std::unordered_map<std::string, std::string> m_files;
};

std::string LoadSystemFontBytes() {
    FcConfig* config = FcInitLoadConfigAndFonts();
    assert(config != nullptr);
    FcPattern* pattern = FcNameParse(reinterpret_cast<const FcChar8*>("sans"));
    assert(pattern != nullptr);
    assert(FcConfigSubstitute(config, pattern, FcMatchPattern) == FcTrue);
    FcDefaultSubstitute(pattern);

    FcResult result = FcResultNoMatch;
    FcPattern* match = FcFontMatch(config, pattern, &result);
    assert(match != nullptr);
    FcChar8* font_path = nullptr;
    assert(FcPatternGetString(match, FC_FILE, 0, &font_path) == FcResultMatch);

    std::ifstream input(reinterpret_cast<const char*>(font_path), std::ios::binary);
    assert(input.good());
    std::string bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    assert(! bytes.empty());

    FcPatternDestroy(match);
    FcPatternDestroy(pattern);
    FcConfigDestroy(config);
    return bytes;
}

void RegisterLayer(wallpaper::Scene& scene,
                   int32_t id,
                   const std::shared_ptr<wallpaper::SceneNode>& node,
                   std::string config_json = "{}") {
    scene.layerOrder.push_back(id);
    scene.layerNodes[id] = node.get();
    scene.layerNameToId[node->Name()] = id;
    scene.initialLayerConfigJson[id] = std::move(config_json);
    scene.objectRuntimeNodes[id].push_back(node.get());
    scene.nodeOwners[node.get()] = id;
}

} // namespace

int main() {
    using wallpaper::Scene;
    using wallpaper::SceneMaterial;
    using wallpaper::SceneMesh;
    using wallpaper::SceneTexture;
    using wallpaper::ShaderValue;
    using wallpaper::UserProperty;
    using wallpaper::UserPropertyMap;
    using wallpaper::WPDynamicValue;
    using wallpaper::WPSceneScriptHost;
    using wallpaper::WPSceneScriptTargetKind;

    {
        Scene scene;
        auto node = MakeLayerNode(238, "Fan auto");
        RegisterLayer(scene, 238, node);
        WPSceneScriptHost host(&scene);
        auto registration = MakeRegistration(238, "Fan auto", "angles",
                                             WPSceneScriptTargetKind::Layer,
                                             WPDynamicValue::Type::Float3,
                                             WPDynamicValue(std::array<float, 3>{0, 0, 0}));
        registration.node = node.get();
        // Same two-turns-per-second rotation as Bunk's Day/Night variants.
        registration.setting.script = R"(
            export function update(value) {
                value.z = (engine.runtime * 2) % 1.0 * 360;
                return value;
            }
        )";
        assert(host.RegisterPropertyScript(std::move(registration)));
        host.Initialize();
        double elapsed = 0;
        for (double dt : {0.01, 0.04, 0.015, 0.035, 0.4, 0.02, 0.05}) {
            elapsed += dt;
            host.FrameBegin(dt);
            const double expected = std::fmod(elapsed * 2, 1.0) * 2 * std::acos(-1.0);
            assert(NearlyEqual(node->Rotation().z(), expected));
        }
    }

    {
        Scene scene;
        auto node = MakeLayerNode(9, "MaterialLayer");
        auto mesh = std::make_shared<SceneMesh>();
        SceneMaterial material;
        material.uniformAliases["accent"] = "g_AccentColor";
        material.customShader.constValues["g_AccentColor"] =
            ShaderValue(std::array<float, 3> { 0.1f, 0.2f, 0.3f });
        mesh->AddMaterial(std::move(material));
        node->AddMesh(mesh);

        WPSceneScriptHost host(&scene);
        assert(host.Ready());

        auto registration = MakeRegistration(9,
                                             "MaterialLayer",
                                             "g_AccentColor",
                                             WPSceneScriptTargetKind::MaterialUniform,
                                             WPDynamicValue::Type::Float3,
                                             WPDynamicValue(std::array<float, 3> {
                                                 0.1f,
                                                 0.2f,
                                                 0.3f,
                                             }));
        registration.node = node.get();
        BindToUserProperty(registration, "accent_color");
        assert(host.RegisterPropertyBinding(std::move(registration)));
        host.Initialize();

        UserPropertyMap properties;
        properties.emplace(
            "accent_color",
            UserProperty {
                .value = ShaderValue(std::array<float, 3> { 0.8f, 0.6f, 0.4f }),
                .condition = {},
                .is_boolean = false,
            });
        host.ApplyUserProperties(properties, false);

        const auto* updated_material = node->Mesh()->Material();
        assert(updated_material != nullptr);
        assert(updated_material->customShader.constValues.count("g_AccentColor") == 1);
        const auto& accent = updated_material->customShader.constValues.at("g_AccentColor");
        assert(accent.size() == 3);
        assert(NearlyEqual(accent[0], 0.8));
        assert(NearlyEqual(accent[1], 0.6));
        assert(NearlyEqual(accent[2], 0.4));
    }

    {
        Scene scene;
        SceneTexture texture;
        texture.isVideo = true;
        scene.textures.emplace("movie", texture);

        auto node = MakeLayerNode(20, "VideoLayer");
        auto mesh = std::make_shared<SceneMesh>();
        SceneMaterial material;
        material.textures.push_back("movie");
        mesh->AddMaterial(std::move(material));
        node->AddMesh(mesh);
        RegisterLayer(scene, 20, node);

        WPSceneScriptHost host(&scene);
        auto registration = MakeRegistration(20,
                                             "VideoLayer",
                                             "alpha",
                                             WPSceneScriptTargetKind::Layer,
                                             WPDynamicValue::Type::Float,
                                             WPDynamicValue(1.0f));
        registration.node = node.get();
        registration.setting.script = R"(
            export function update(value) {
                const video = thisLayer.getVideoTexture();
                if (video.isPlaying()) {
                    video.pause();
                }
                video.setCurrentTime(3.5);
                return value;
            }
        )";
        assert(host.RegisterPropertyScript(std::move(registration)));
        host.Initialize();
        host.FrameBegin(0.1);

        assert(scene.videoTexturePaused["movie"]);
        assert(scene.videoTextureStopped.count("movie") == 0);
        assert(NearlyEqual(scene.videoTextureSeekRequests["movie"], 3.5));

        auto control_registration = MakeRegistration(20,
                                                     "VideoLayer",
                                                     "alpha",
                                                     WPSceneScriptTargetKind::Layer,
                                                     WPDynamicValue::Type::Float,
                                                     WPDynamicValue(1.0f));
        control_registration.node = node.get();
        control_registration.setting.script = R"(
            export function update(value) {
                const video = thisLayer.getVideoTexture();
                video.play();
                video.stop();
                video.setCurrentTime(-5);
                return value;
            }
        )";
        assert(host.RegisterPropertyScript(std::move(control_registration)));
        host.FrameBegin(0.1);
        assert(scene.videoTexturePaused["movie"]);
        assert(scene.videoTextureStopped.count("movie") == 1);
        assert(NearlyEqual(scene.videoTextureSeekRequests["movie"], 0.0));
    }

    {
        Scene scene;
        auto back_node = MakeLayerNode(31, "Back");
        auto front_node = MakeLayerNode(32, "Front");
        scene.sceneGraph->AppendChild(back_node);
        scene.sceneGraph->AppendChild(front_node);
        RegisterLayer(scene, 31, back_node, R"({"id":31,"name":"Back"})");
        RegisterLayer(scene, 32, front_node, R"({"id":32,"name":"Front"})");
        scene.parallaxPropagationDisabledLayerIds.insert(32);

        WPSceneScriptHost sort_host(&scene);
        auto sort_registration = MakeRegistration(31,
                                                  "Back",
                                                  "alpha",
                                                  WPSceneScriptTargetKind::Layer,
                                                  WPDynamicValue::Type::Float,
                                                  WPDynamicValue(1.0f));
        sort_registration.node = back_node.get();
        sort_registration.setting.script = R"(
            export function update(value) {
                const back = thisScene.getLayer('Back');
                if (!back || thisScene.getLayerCount() !== 2) return 0;
                thisScene.sortLayer(back, 1);
                return value;
            }
        )";
        assert(sort_host.RegisterPropertyScript(std::move(sort_registration)));
        sort_host.Initialize();
        sort_host.FrameBegin(0.1);
        assert(scene.layerOrder.size() == 2);
        assert(scene.layerOrder[1] == 31);

        scene.renderGraphTopologyDirty = false;
        WPSceneScriptHost layer_host(&scene);
        auto layer_registration = MakeRegistration(31,
                                                   "Back",
                                                   "alpha",
                                                   WPSceneScriptTargetKind::Layer,
                                                   WPDynamicValue::Type::Float,
                                                   WPDynamicValue(1.0f));
        layer_registration.node = back_node.get();
        layer_registration.setting.script = R"(
            export function update(value) {
                const back = thisScene.getLayer('Back');
                const front = thisScene.getLayer('Front');
                if (!back || !front || thisScene.getLayerCount() !== 2) return 0;
                if (thisScene.getInitialLayerConfig(back).name !== 'Back') return 0;
                thisScene.destroyLayer(front);
                return value;
            }
        )";
        assert(layer_host.RegisterPropertyScript(std::move(layer_registration)));
        layer_host.Initialize();
        layer_host.FrameBegin(0.1);
        layer_host.FrameBegin(0.1);

        assert(scene.layerNameToId.count("Front") == 0);
        assert(scene.parallaxPropagationDisabledLayerIds.count(32) == 0);
        assert(scene.renderGraphTopologyDirty);
    }

    {
        Scene scene;
        scene.shaderValueUpdater = std::make_unique<wallpaper::WPShaderValueUpdater>(&scene);
        scene.vfs = std::make_unique<wallpaper::fs::VFS>();
        auto plain_node = MakeLayerNode(33, "Plain");
        auto deferred_node = MakeLayerNode(34, "Deferred");
        scene.sceneGraph->AppendChild(plain_node);
        scene.sceneGraph->AppendChild(deferred_node);
        RegisterLayer(scene, 33, plain_node, R"({"id":33,"name":"Plain"})");
        RegisterLayer(scene, 34, deferred_node, R"({"id":34,"name":"Deferred"})");
        scene.deferredRuntimeImageLayerIds.insert(34);

        WPSceneScriptHost host(&scene);
        auto registration = MakeRegistration(33,
                                             "Plain",
                                             "alpha",
                                             WPSceneScriptTargetKind::Layer,
                                             WPDynamicValue::Type::Float,
                                             WPDynamicValue(1.0f));
        registration.node = plain_node.get();
        registration.setting.script = R"(
            export function update(value) {
                const plain = thisScene.getLayer('Plain');
                const deferred = thisScene.getLayer('Deferred');
                if (plain.getTextureAnimation() !== undefined) return 0;
                const animation = deferred.getTextureAnimation();
                if (!animation || animation.isPlaying() || animation.frameCount !== 0) return 0;
                thisScene.createLayer({ name: 'TextureAnimationProbeOk', visible: true });
                return value;
            }
        )";
        assert(host.RegisterPropertyScript(std::move(registration)));
        host.Initialize();
        host.FrameBegin(0.1);

        assert(scene.layerNameToId.count("TextureAnimationProbeOk") == 1);
    }

    {
        Scene scene;
        scene.shaderValueUpdater = std::make_unique<wallpaper::WPShaderValueUpdater>(&scene);
        scene.vfs = std::make_unique<wallpaper::fs::VFS>();

        auto root_node = MakeLayerNode(40, "Root");
        scene.sceneGraph->AppendChild(root_node);
        RegisterLayer(scene, 40, root_node, R"({"id":40,"name":"Root"})");

        WPSceneScriptHost host(&scene);
        auto registration = MakeRegistration(40,
                                             "Root",
                                             "alpha",
                                             WPSceneScriptTargetKind::Layer,
                                             WPDynamicValue::Type::Float,
                                             WPDynamicValue(1.0f));
        registration.node = root_node.get();
        registration.setting.script = R"(
            export function update(value) {
                const created = thisScene.createLayer({
                    name: 'DynamicEmpty',
                    origin: [4, 5, 0],
                    scale: [1, 1, 1],
                    angles: [0, 0, 0],
                    parent: 'Root',
                    visible: true
                });
                if (!created) return 0;
                return thisScene.getInitialLayerConfig(created).name === 'DynamicEmpty' ? value : 0;
            }
        )";
        assert(host.RegisterPropertyScript(std::move(registration)));
        host.Initialize();
        host.FrameBegin(0.1);

        const auto created_it = scene.layerNameToId.find("DynamicEmpty");
        assert(created_it != scene.layerNameToId.end());
        const int32_t created_id = created_it->second;
        assert(created_id > 0);
        assert(scene.layerNodes.count(created_id) == 1);
        assert(scene.layerNodes.at(created_id) != nullptr);
        assert(scene.layerNodes.at(created_id)->Name() == "DynamicEmpty");
        assert(scene.objectRuntimeNodes.count(created_id) == 1);
        assert(scene.initialLayerConfigJson.count(created_id) == 1);
        assert(scene.GetLayerParentBinding(created_id).parent_id == 40);
        assert(scene.IsLayerVisible(created_id));
        assert(scene.renderGraphTopologyDirty);
    }

    {
        Scene scene;
        scene.shaderValueUpdater = std::make_unique<wallpaper::WPShaderValueUpdater>(&scene);
        scene.vfs = std::make_unique<wallpaper::fs::VFS>();

        auto root_node = MakeLayerNode(50, "ShapeRoot");
        scene.sceneGraph->AppendChild(root_node);
        RegisterLayer(scene, 50, root_node, R"({"id":50,"name":"ShapeRoot"})");

        WPSceneScriptHost host(&scene);
        auto registration = MakeRegistration(50,
                                             "ShapeRoot",
                                             "alpha",
                                             WPSceneScriptTargetKind::Layer,
                                             WPDynamicValue::Type::Float,
                                             WPDynamicValue(1.0f));
        registration.node = root_node.get();
        registration.setting.script = R"(
            export function update(value) {
                const created = thisScene.createLayer({
                    name: 'DynamicShapeFallback',
                    shape: 'rectangle',
                    size: [32, 16],
                    origin: [8, 9, 0],
                    scale: [1, 1, 1],
                    angles: [0, 0, 0],
                    parent: 'ShapeRoot',
                    visible: true
                });
                if (!created) return 0;
                return thisScene.getInitialLayerConfig(created).shape === 'rectangle' ? value : 0;
            }
        )";
        assert(host.RegisterPropertyScript(std::move(registration)));
        host.Initialize();
        host.FrameBegin(0.1);

        const auto created_it = scene.layerNameToId.find("DynamicShapeFallback");
        assert(created_it != scene.layerNameToId.end());
        const int32_t created_id = created_it->second;
        assert(created_id > 0);
        assert(scene.layerNodes.count(created_id) == 1);
        assert(scene.layerNodes.at(created_id) != nullptr);
        assert(scene.layerNodes.at(created_id)->Name() == "DynamicShapeFallback");
        assert(scene.objectRuntimeNodes.count(created_id) == 1);
        assert(scene.imageLayers.count(created_id) == 0);
        assert(scene.initialLayerConfigJson.at(created_id).find("\"shape\":\"rectangle\"") !=
               std::string::npos);
        assert(scene.GetLayerParentBinding(created_id).parent_id == 50);
        assert(scene.IsLayerVisible(created_id));
        assert(scene.renderGraphTopologyDirty);
    }

    {
        Scene scene;
        scene.shaderValueUpdater = std::make_unique<wallpaper::WPShaderValueUpdater>(&scene);
        scene.vfs = std::make_unique<wallpaper::fs::VFS>();
        assert(scene.vfs->Mount(
            "/assets",
            std::make_unique<MemoryFs>(
                std::unordered_map<std::string, std::string> { { "/silent.wav", "not-a-wav" } })));
        auto sound_manager = std::make_unique<wallpaper::audio::SoundManager>();
        scene.soundManager = sound_manager.get();

        auto root_node = MakeLayerNode(60, "SoundRoot");
        scene.sceneGraph->AppendChild(root_node);
        RegisterLayer(scene, 60, root_node, R"({"id":60,"name":"SoundRoot"})");

        WPSceneScriptHost host(&scene);
        auto registration = MakeRegistration(60,
                                             "SoundRoot",
                                             "alpha",
                                             WPSceneScriptTargetKind::Layer,
                                             WPDynamicValue::Type::Float,
                                             WPDynamicValue(1.0f));
        registration.node = root_node.get();
        registration.setting.script = R"(
            export function update(value) {
                const created = thisScene.createLayer({
                    name: 'DynamicSound',
                    sound: ['silent.wav'],
                    volume: 0.25,
                    startsilent: true,
                    visible: true
                });
                if (!created) return 0;
                return thisScene.getInitialLayerConfig(created).sound[0] === 'silent.wav' ? value : 0;
            }
        )";
        assert(host.RegisterPropertyScript(std::move(registration)));
        host.Initialize();
        host.FrameBegin(0.1);

        const auto created_it = scene.layerNameToId.find("DynamicSound");
        assert(created_it != scene.layerNameToId.end());
        const int32_t created_id = created_it->second;
        assert(created_id > 0);
        assert(scene.layerNodes.count(created_id) == 0 || scene.layerNodes.at(created_id) == nullptr);
        assert(scene.objectRuntimeSoundHandles.count(created_id) == 1);
        const auto handle = scene.objectRuntimeSoundHandles.at(created_id);
        assert(handle != 0);
        assert(!sound_manager->IsPlaying(handle));
        assert(NearlyEqual(sound_manager->StreamVolume(handle), 0.25));
        assert(scene.initialLayerConfigJson.at(created_id).find("\"sound\":[\"silent.wav\"]") !=
               std::string::npos);
        assert(scene.renderGraphTopologyDirty);

        auto asset_registration = MakeRegistration(60,
                                                   "SoundRoot",
                                                   "alpha",
                                                   WPSceneScriptTargetKind::Layer,
                                                   WPDynamicValue::Type::Float,
                                                   WPDynamicValue(1.0f));
        asset_registration.node = root_node.get();
        asset_registration.setting.script = R"(
            export function update(value) {
                const created = thisScene.createLayer({ file: 'silent.wav' });
                return created && thisScene.getInitialLayerConfig(created).sound[0] === 'silent.wav'
                    ? value
                    : 0;
            }
        )";
        assert(host.RegisterPropertyScript(std::move(asset_registration)));
        host.FrameBegin(0.1);

        const auto asset_created_it = scene.layerNameToId.find("silent.wav");
        assert(asset_created_it != scene.layerNameToId.end());
        const int32_t asset_created_id = asset_created_it->second;
        assert(scene.objectRuntimeSoundHandles.count(asset_created_id) == 1);
    }

    {
        Scene scene;
        auto root_node = MakeLayerNode(70, "UnresolvedRoot");
        auto root_mesh = std::make_shared<SceneMesh>();
        SceneMaterial root_material;
        root_material.customShader.constValues["g_UserAlpha"] = ShaderValue(0.0f);
        root_mesh->AddMaterial(std::move(root_material));
        root_node->AddMesh(root_mesh);
        scene.sceneGraph->AppendChild(root_node);
        RegisterLayer(scene, 70, root_node, R"({"id":70,"name":"UnresolvedRoot"})");

        // Logical layers such as deferred sound or imported layers can exist before they own a
        // SceneNode. Keep their proxy transform shape stable until materialization catches up.
        scene.layerOrder.push_back(71);
        scene.layerNameToId["late-sound"] = 71;
        scene.initialLayerConfigJson[71] = R"({"id":71,"name":"late-sound"})";

        WPSceneScriptHost host(&scene);
        auto registration = MakeRegistration(70,
                                             "UnresolvedRoot",
                                             "alpha",
                                             WPSceneScriptTargetKind::Layer,
                                             WPDynamicValue::Type::Float,
                                             WPDynamicValue(0.0f));
        registration.node = root_node.get();
        registration.setting.script = R"(
            export function update() {
                const late = thisScene.getLayer('late-sound');
                return late.scale.x + late.origin.x + late.angles.x;
            }
        )";
        assert(host.RegisterPropertyScript(std::move(registration)));
        host.Initialize();
        host.FrameBegin(0.1);

        const auto* material = root_node->Mesh()->Material();
        assert(material != nullptr);
        const auto alpha_it = material->customShader.constValues.find("g_UserAlpha");
        assert(alpha_it != material->customShader.constValues.end());
        assert(alpha_it->second.size() == 1);
        assert(NearlyEqual(alpha_it->second[0], 1.0));
    }

    {
        Scene scene;
        auto node = MakeLayerNode(80, "EffectOwner");
        auto mesh = std::make_shared<SceneMesh>();
        SceneMaterial material;
        material.customShader.constValues["g_UserAlpha"] = ShaderValue(0.0f);
        mesh->AddMaterial(std::move(material));
        node->AddMesh(mesh);
        node->SetCamera("effect-owner-camera");
        scene.sceneGraph->AppendChild(node);
        RegisterLayer(scene, 80, node, R"({"id":80,"name":"EffectOwner"})");

        auto camera_node = std::make_shared<wallpaper::SceneNode>();
        auto camera = std::make_shared<wallpaper::SceneCamera>(64, 64, -1.0f, 1.0f);
        camera->AttatchNode(camera_node);
        auto effect_layer = std::make_shared<wallpaper::SceneImageEffectLayer>(
            node.get(), 64.0f, 64.0f, "_rt_effect_name_a", "_rt_effect_name_b");
        auto effect = std::make_shared<wallpaper::SceneImageEffect>();
        effect->SetIdentity(80, 801, 0, "Glow");
        effect->SetLocalVisible(true);
        effect_layer->AddEffect(effect);
        camera->AttatchImgEffect(effect_layer);
        scene.cameras["effect-owner-camera"] = camera;
        scene.objectRuntimeCameraNames[80].push_back("effect-owner-camera");

        WPSceneScriptHost host(&scene);
        auto registration = MakeRegistration(80,
                                             "EffectOwner",
                                             "alpha",
                                             WPSceneScriptTargetKind::Layer,
                                             WPDynamicValue::Type::Float,
                                             WPDynamicValue(0.0f));
        registration.node = node.get();
        registration.setting.script = R"(
            export function update() {
                const effect = thisLayer.getEffect('Glow');
                if (!effect) return 0;
                effect.visible = false;
                return effect.visible ? 0 : 1;
            }
        )";
        assert(host.RegisterPropertyScript(std::move(registration)));
        host.Initialize();
        host.FrameBegin(0.1);

        assert(!effect->LocalVisible());
        const auto& alpha = node->Mesh()->Material()->customShader.constValues.at("g_UserAlpha");
        assert(alpha.size() == 1 && NearlyEqual(alpha[0], 1.0));
    }

    {
        Scene scene;
        auto node = MakeLayerNode(90, "ShapeOwner");
        node->SetScale(Eigen::Vector3f::Ones());
        scene.sceneGraph->AppendChild(node);
        RegisterLayer(scene, 90, node, R"({"id":90,"name":"ShapeOwner"})");

        WPSceneScriptHost host(&scene);
        auto registration = MakeRegistration(
            90,
            "ShapeOwner",
            "scale",
            WPSceneScriptTargetKind::Layer,
            WPDynamicValue::Type::Float3,
            WPDynamicValue(std::array<float, 3> { 1.0f, 1.0f, 1.0f }));
        registration.node = node.get();
        registration.setting.script = R"(
            let frame = 0;
            export function update(value) {
                frame += 1;
                if (frame === 1) return 2;
                const preserved = value.x === 2 && value.y === 2 && value.z === 2;
                return preserved ? new Vec3(3, 4, 5) : new Vec3(0, 0, 0);
            }
        )";
        assert(host.RegisterPropertyScript(std::move(registration)));
        host.Initialize();
        host.FrameBegin(0.1);
        assert(NearlyEqual(node->Scale().x(), 2.0));
        assert(NearlyEqual(node->Scale().y(), 2.0));
        assert(NearlyEqual(node->Scale().z(), 2.0));
        host.FrameBegin(0.1);
        assert(NearlyEqual(node->Scale().x(), 3.0));
        assert(NearlyEqual(node->Scale().y(), 4.0));
        assert(NearlyEqual(node->Scale().z(), 5.0));
    }

    {
        Scene scene;
        scene.vfs = std::make_unique<wallpaper::fs::VFS>();

        wallpaper::TextLayerRuntimeState text_state;
        text_state.object.id = 100;
        text_state.object.name = "CalendarLabel";
        text_state.object.text = "1";
        text_state.object.font = "sans";
        text_state.object.pointsize = 28.0f;
        text_state.object.size = { 1.0f, 1.0f };
        text_state.object.size_explicit = false;
        std::string text_error;
        assert(wallpaper::BuildSceneTextPrimitive(*scene.vfs,
                                                  text_state.object,
                                                  1,
                                                  1.0,
                                                  1.0,
                                                  &text_state.primitive,
                                                  &text_error));
        assert(text_state.primitive != nullptr);
        const auto initial_atlas_version = text_state.primitive->atlas_version;
        const auto initial_width = text_state.primitive->layout.visible_display_size[0];

        auto text_node = MakeLayerNode(100, "CalendarLabel");
        text_node->AddText(text_state.primitive);
        scene.sceneGraph->AppendChild(text_node);
        RegisterLayer(scene, 100, text_node, R"({"id":100,"name":"CalendarLabel"})");
        scene.textLayers[100] = text_state;
        scene.textPrimitives[100] = text_state.primitive;

        auto controller = MakeLayerNode(101, "CalendarController");
        auto controller_mesh = std::make_shared<SceneMesh>();
        SceneMaterial controller_material;
        controller_material.customShader.constValues["g_UserAlpha"] = ShaderValue(1.0f);
        controller_mesh->AddMaterial(std::move(controller_material));
        controller->AddMesh(controller_mesh);
        scene.sceneGraph->AppendChild(controller);
        RegisterLayer(scene,
                      101,
                      controller,
                      R"({"id":101,"name":"CalendarController"})");

        WPSceneScriptHost host(&scene);
        auto registration = MakeRegistration(101,
                                             "CalendarController",
                                             "alpha",
                                             WPSceneScriptTargetKind::Layer,
                                             WPDynamicValue::Type::Float,
                                             WPDynamicValue(1.0f));
        registration.node = controller.get();
        registration.setting.script = R"(
            export function update(value) {
                const label = thisScene.getLayer('CalendarLabel');
                label.text = 'Wednesday, September 30, 2026';
                return value;
            }
        )";
        assert(host.RegisterPropertyScript(std::move(registration)));
        host.Initialize();
        host.FrameBegin(0.1);

        const auto text_it = scene.textLayers.find(100);
        assert(text_it != scene.textLayers.end());
        assert(text_it->second.object.text == "Wednesday, September 30, 2026");
        assert(text_it->second.primitive != nullptr);
        assert(text_it->second.primitive->object.text ==
               "Wednesday, September 30, 2026");
        assert(text_it->second.primitive->atlas_version > initial_atlas_version);
        assert(text_it->second.primitive->layout.visible_display_size[0] > initial_width);
        assert(scene.dirtyTextLayerIds.contains(100));
    }

    {
        Scene scene;
        scene.imageParser = std::make_unique<wallpaper::WPSyntheticImageParser>(nullptr);
        auto node = MakeLayerNode(110, "MediaOwner");
        scene.sceneGraph->AppendChild(node);
        RegisterLayer(scene, 110, node, R"({"id":110,"name":"MediaOwner"})");

        WPSceneScriptHost host(&scene);
        auto registration = MakeRegistration(110,
                                             "MediaOwner",
                                             "origin",
                                             WPSceneScriptTargetKind::Layer,
                                             WPDynamicValue::Type::Float3,
                                             WPDynamicValue(std::array<float, 3> { 0.0f, 0.0f, 0.0f }));
        registration.node = node.get();
        registration.setting.script = R"(
            let thumbnailEvents = 0;
            let propertyEvents = 0;
            let playbackEvents = 0;
            let statusEnabledEvents = 0;
            let timelineEvents = 0;

            export function mediaStatusChanged(event) {
                const m = new Mat3();
                m.translation([3, 4]);
                const t = m.translation();
                const m2 = Mat3.fromArray([1, 0, 5, 0, 1, 6, 0, 0, 1]);
                if (m[0] === 1 && m[4] === 1 && m[8] === 1 &&
                    t.x === 3 && t.y === 4 &&
                    m2.translation().x === 5 && m2.translation().y === 6 &&
                    event.enabled === true) {
                    statusEnabledEvents++;
                }
            }

            export function mediaThumbnailChanged(event) {
                if (!event.hasThumbnail) return;
                thumbnailEvents++;
                if (!(Math.abs(event.primaryColor.x - 0.1) < 0.0001 &&
                      Math.abs(event.secondaryColor.y - 0.5) < 0.0001 &&
                      Math.abs(event.tertiaryColor.z - 0.9) < 0.0001 &&
                      Math.abs(event.textColor.x - 1) < 0.0001 &&
                      Math.abs(event.highContrastColor.z - 0.25) < 0.0001)) {
                    thumbnailEvents += 1000;
                }
            }

            export function mediaPropertiesChanged(event) {
                if (event.title === '' && event.artist === '') return;
                propertyEvents++;
                if (!((event.title === 'Track' || event.title === 'Track 2') &&
                      event.artist === 'Artist' &&
                      event.albumTitle === 'Album' &&
                      event.albumArtist === 'Album Artist' &&
                      event.subTitle === 'Subtitle' &&
                      event.genres === 'Ambient' &&
                      event.contentType === 'music')) {
                    propertyEvents += 1000;
                }
            }

            export function mediaPlaybackChanged(event) {
                if (event.state === MediaPlaybackEvent.PLAYBACK_STOPPED) return;
                playbackEvents++;
                if (event.state !== MediaPlaybackEvent.PLAYBACK_PLAYING &&
                    event.state !== MediaPlaybackEvent.PLAYBACK_PAUSED) {
                    playbackEvents += 1000;
                }
            }

            export function mediaTimelineChanged(event) {
                if (Math.abs(event.position - 42.5) < 0.001 &&
                    Math.abs(event.duration - 180.0) < 0.001) {
                    timelineEvents++;
                }
            }

            export function update() {
                return new Vec3(
                    thumbnailEvents,
                    propertyEvents,
                    playbackEvents + (statusEnabledEvents === 1 ? 0 : 100) +
                        (timelineEvents === 1 ? 0 : 200));
            }
        )";
        assert(host.RegisterPropertyScript(std::move(registration)));
        host.Initialize();

        wallpaper::WPSceneScriptMediaState media_state;
        media_state.has_thumbnail = true;
        media_state.playback_state = 1;
        media_state.primary_color = { 0.1f, 0.2f, 0.3f };
        media_state.secondary_color = { 0.4f, 0.5f, 0.6f };
        media_state.tertiary_color = { 0.7f, 0.8f, 0.9f };
        media_state.text_color = { 1.0f, 0.75f, 0.5f };
        media_state.high_contrast_color = { 0.75f, 0.5f, 0.25f };
        media_state.title = "Track";
        media_state.artist = "Artist";
        media_state.album_title = "Album";
        media_state.album_artist = "Album Artist";
        media_state.sub_title = "Subtitle";
        media_state.genres = "Ambient";
        media_state.content_type = "music";
        media_state.thumbnail_width = 2;
        media_state.thumbnail_height = 1;
        media_state.thumbnail_rgba = { 255, 0, 0, 255, 0, 255, 0, 255 };
        media_state.previous_thumbnail_width = 1;
        media_state.previous_thumbnail_height = 1;
        media_state.previous_thumbnail_rgba = { 0, 0, 255, 255 };
        media_state.position_seconds = 42.5;
        media_state.duration_seconds = 180.0;

        host.ApplyMediaState(media_state, true);
        host.FrameBegin(0.1);
        const auto require_event_counts = [&](float thumbnail, float properties, float playback) {
            assert(NearlyEqual(node->Translate().x(), thumbnail));
            assert(NearlyEqual(node->Translate().y(), properties));
            assert(NearlyEqual(node->Translate().z(), playback));
        };
        require_event_counts(1.0f, 1.0f, 1.0f);
        assert(scene.textures.at(std::string(
                   wallpaper::WP_SCENE_SCRIPT_MEDIA_THUMBNAIL_TEXTURE)).width == 2);
        assert(scene.textures.at(std::string(
                   wallpaper::WP_SCENE_SCRIPT_MEDIA_PREVIOUS_THUMBNAIL_TEXTURE)).height == 1);
        assert(scene.dirtyImportedTextureKeys.contains(std::string(
            wallpaper::WP_SCENE_SCRIPT_MEDIA_THUMBNAIL_TEXTURE)));
        assert(scene.dirtyImportedTextureKeys.contains(std::string(
            wallpaper::WP_SCENE_SCRIPT_MEDIA_PREVIOUS_THUMBNAIL_TEXTURE)));
        auto* synthetic_parser = wallpaper::AsSyntheticImageParser(scene.imageParser.get());
        assert(synthetic_parser != nullptr && synthetic_parser->TrackedImageCount() == 2);

        host.ApplyMediaState(media_state, false);
        host.FrameBegin(0.1);
        require_event_counts(1.0f, 1.0f, 1.0f);

        media_state.title = "Track 2";
        host.ApplyMediaState(media_state, false);
        host.FrameBegin(0.1);
        require_event_counts(1.0f, 2.0f, 1.0f);

        media_state.playback_state = 2;
        host.ApplyMediaState(media_state, false);
        host.FrameBegin(0.1);
        require_event_counts(1.0f, 2.0f, 2.0f);
    }

    {
        // IModelData (createModelData/destroyModelData) + IVideoTexture (getDuration/isReady).
        wallpaper::Scene scene;
        auto node = std::make_shared<wallpaper::SceneNode>();
        node->ID() = 510;
        scene.sceneGraph->AppendChild(node);
        scene.layerNodes[510] = node.get();
        scene.objectRuntimeNodes[510].push_back(node.get());

        wallpaper::WPSceneScriptHost host(&scene);
        assert(host.Ready());
        auto registration = MakeRegistration(510, "ModelLayer", "origin",
                                             wallpaper::WPSceneScriptTargetKind::Layer,
                                             wallpaper::WPDynamicValue::Type::Float3,
                                             wallpaper::WPDynamicValue(std::array<float, 3> { 0.0f, 0.0f, 0.0f }));
        registration.node = node.get();
        registration.setting.script = R"(
            let check = new Vec3(0, 0, 0);
            export function init() {
                const md = thisScene.createModelData({
                    vertices: [1, 2, 3, 4, 5, 6],
                    indices: [0, 1, 0]
                });
                const v0 = md.getVertexPosition(0);
                md.setVertexPosition(1, new Vec3(7, 8, 9));
                const v1 = md.getVertexPosition(1);
                const vc = md.getVertexCount();
                const ic = md.getIndexCount();
                const destroyed = thisScene.destroyModelData(md);
                const vt = thisLayer.getVideoTexture();
                const vtOk = typeof vt.getDuration === 'function' && typeof vt.isReady === 'function';
                check = new Vec3(
                    vc === 2 && ic === 3 ? 1 : 0,
                    (v0.x === 1 && v1.x === 7 && v1.z === 9 && destroyed) ? 1 : 0,
                    vtOk ? 1 : 0
                );
            }
            export function update() { return check; }
        )";
        assert(host.RegisterPropertyScript(std::move(registration)));
        host.Initialize();
        host.FrameBegin(0.1);
        assert(NearlyEqual(node->Translate().x(), 1.0f));
        assert(NearlyEqual(node->Translate().y(), 1.0f));
        assert(NearlyEqual(node->Translate().z(), 1.0f));
    }

    {
        auto vfs = std::make_unique<wallpaper::fs::VFS>();
        assert(vfs->Mount(
            "/assets",
            std::make_unique<MemoryFs>(std::unordered_map<std::string, std::string> {
                { "/models/coin.json",
                  R"({"width":16,"height":16,"material":"materials/coin.json"})" },
                { "/materials/coin.json",
                  R"({"passes":[{"shader":"genericimage","textures":[],"blending":"translucent"}]})" },
                { "/shaders/genericimage.vert",
                  R"(
                      attribute vec3 a_Position;
                      attribute vec2 a_TexCoord;
                      varying vec2 v_TexCoord;
                      void main() {
                          gl_Position = vec4(a_Position, 1.0);
                          v_TexCoord = a_TexCoord;
                      }
                  )" },
                { "/shaders/genericimage.frag",
                  R"(
                      uniform vec4 g_Color4;
                      uniform float g_UserAlpha;
                      varying vec2 v_TexCoord;
                      void main() {
                          gl_FragColor = vec4(g_Color4.rgb, g_UserAlpha);
                      }
                  )" },
            })));
        auto sound_manager = std::make_unique<wallpaper::audio::SoundManager>();
        wallpaper::WPSceneParser parser;
        auto scene_ptr = parser.Parse(
            "dynamic-asset-lifetime",
            R"({
                "camera":{"center":[0,0,0],"eye":[0,0,1],"up":[0,1,0]},
                "general":{"clearcolor":[0,0,0],"orthogonalprojection":{"width":128,"height":64},"zoom":1},
                "objects":[{
                    "id":1,"name":"AssetRoot","origin":[0,0,0],"angles":[0,0,0],
                    "scale":[1,1,1],"visible":true
                }]
            })",
            *vfs,
            *sound_manager);
        assert(scene_ptr != nullptr);
        scene_ptr->vfs = std::move(vfs);
        auto* root_node = scene_ptr->layerNodes.at(1);
        assert(root_node != nullptr);
        auto root_mesh = std::make_shared<SceneMesh>();
        SceneMaterial root_material;
        root_material.customShader.constValues["g_UserAlpha"] = ShaderValue(1.0f);
        root_mesh->AddMaterial(std::move(root_material));
        root_node->AddMesh(root_mesh);

        WPSceneScriptHost host(scene_ptr.get());
        auto registration = MakeRegistration(1,
                                             "AssetRoot",
                                             "alpha",
                                             WPSceneScriptTargetKind::Layer,
                                             WPDynamicValue::Type::Float,
                                             WPDynamicValue(1.0f));
        registration.node = root_node;
        registration.setting.script = R"(
            let initialized = false;
            export function update(value) {
                if (initialized) return value;
                initialized = true;
                const asset = engine.registerAsset('models/coin.json');
                const first = thisScene.createLayer(asset);
                if (!first) return 0;
                first.origin = new Vec3(42, 7, 0);
                thisScene.destroyLayer(first);

                const again = thisScene.createLayer(asset);
                if (!again) return 0;
                again.origin = new Vec3(8, 9, 0);

                const text = thisScene.createLayer({
                    name: 'TransientText',
                    text: 'temporary',
                    font: 'systemfont_default',
                    pointsize: 24,
                    origin: [64, 32, 0],
                    angles: [0, 0, 0],
                    scale: [1, 1, 1],
                    visible: true
                });
                if (!text) return 0;
                thisScene.destroyLayer(text);
                return 1;
            }
        )";
        assert(host.RegisterPropertyScript(std::move(registration)));
        host.Initialize();
        host.FrameBegin(0.1);
        assert(scene_ptr->imageLayers.size() == 2);
        assert(scene_ptr->textLayers.size() == 1);
        assert(scene_ptr->textPrimitives.size() == 1);
        const auto transient_text_it = scene_ptr->layerNameToId.find("TransientText");
        assert(transient_text_it != scene_ptr->layerNameToId.end());
        const int32_t transient_text_id = transient_text_it->second;
        scene_ptr->dirtyTextLayerIds.insert(transient_text_id);

        host.FrameBegin(0.1);
        assert(scene_ptr->imageLayers.size() == 1);
        assert(scene_ptr->textLayers.empty());
        assert(scene_ptr->textPrimitives.empty());
        assert(!scene_ptr->dirtyTextLayerIds.contains(transient_text_id));
        assert(!scene_ptr->layerNodes.contains(transient_text_id));
        assert(!scene_ptr->initialLayerConfigJson.contains(transient_text_id));
        assert(scene_ptr->layerNameToId.find("TransientText") == scene_ptr->layerNameToId.end());
        assert(scene_ptr->layerOrder.size() == 2);
        const auto surviving_image_id = scene_ptr->imageLayers.begin()->first;
        auto* surviving_node = scene_ptr->layerNodes.at(surviving_image_id);
        assert(surviving_node != nullptr);
        assert(NearlyEqual(surviving_node->Translate().x(), 8.0));
        assert(NearlyEqual(surviving_node->Translate().y(), 9.0));
    }

    {
        auto vfs = std::make_unique<wallpaper::fs::VFS>();
        assert(vfs->Mount(
            "/assets",
            std::make_unique<MemoryFs>(std::unordered_map<std::string, std::string> {
                { "/fonts/workshop/4242/runtime.ttf", LoadSystemFontBytes() },
            })));
        auto sound_manager = std::make_unique<wallpaper::audio::SoundManager>();
        wallpaper::WPSceneParser parser;
        auto scene_ptr = parser.Parse(
            "dynamic-font-lifetime",
            R"({
                "camera":{"center":[0,0,0],"eye":[0,0,1],"up":[0,1,0]},
                "general":{"clearcolor":[0,0,0],"orthogonalprojection":{"width":256,"height":128},"zoom":1},
                "objects":[{
                    "id":1,"name":"FontRoot","origin":[0,0,0],"angles":[0,0,0],
                    "scale":[1,1,1],"visible":true
                }]
            })",
            *vfs,
            *sound_manager);
        assert(scene_ptr != nullptr);
        scene_ptr->vfs = std::move(vfs);
        auto* root_node = scene_ptr->layerNodes.at(1);
        assert(root_node != nullptr);
        auto root_mesh = std::make_shared<SceneMesh>();
        SceneMaterial root_material;
        root_material.customShader.constValues["g_UserAlpha"] = ShaderValue(1.0f);
        root_mesh->AddMaterial(std::move(root_material));
        root_node->AddMesh(root_mesh);

        WPSceneScriptHost host(scene_ptr.get());
        auto registration = MakeRegistration(1,
                                             "FontRoot",
                                             "alpha",
                                             WPSceneScriptTargetKind::Layer,
                                             WPDynamicValue::Type::Float,
                                             WPDynamicValue(1.0f));
        registration.node = root_node;
        registration.setting.script = R"(
            let initialized = false;
            export function update(value) {
                if (initialized) return value;
                initialized = true;
                const fontAsset = engine.registerAsset('fonts/runtime.ttf');
                fontAsset.workshopId = '4242';
                const first = thisScene.createLayer({
                    name: 'FirstDynamicFont', text: 'first', font: fontAsset, pointsize: 24,
                    origin: [64, 32, 0], angles: [0, 0, 0], scale: [1, 1, 1], visible: true
                });
                if (!first) return 0;
                thisScene.destroyLayer(first);
                const again = thisScene.createLayer({
                    name: 'LiveDynamicFont', text: 'second', font: fontAsset, pointsize: 24,
                    origin: [128, 64, 0], angles: [0, 0, 0], scale: [1, 1, 1], visible: true
                });
                return again ? 1 : 0;
            }
        )";
        assert(host.RegisterPropertyScript(std::move(registration)));
        host.Initialize();
        host.FrameBegin(0.1);
        assert(scene_ptr->textLayers.size() == 2);
        assert(scene_ptr->textPrimitives.size() == 2);

        host.FrameBegin(0.1);
        assert(scene_ptr->textLayers.size() == 1);
        assert(scene_ptr->textPrimitives.size() == 1);
        const auto live_it = scene_ptr->layerNameToId.find("LiveDynamicFont");
        assert(live_it != scene_ptr->layerNameToId.end());
        const auto text_it = scene_ptr->textLayers.find(live_it->second);
        assert(text_it != scene_ptr->textLayers.end());
        assert(text_it->second.object.font == "fonts/workshop/4242/runtime.ttf");
        assert(text_it->second.object.text == "second");
        assert(scene_ptr->textPrimitives.contains(live_it->second));
    }

    {
        Scene scene;
        auto node = MakeLayerNode(302, "AnimationNames");
        scene.sceneGraph->AppendChild(node);
        RegisterLayer(scene, 302, node);
        scene.shaderValueUpdater = std::make_unique<wallpaper::WPShaderValueUpdater>(&scene);
        auto puppet = std::make_shared<wallpaper::WPPuppet>();
        puppet->anims.resize(2);
        std::vector<wallpaper::WPPuppetLayer::AnimationLayer> layers(2);
        for (int i = 0; i < 2; ++i) {
            puppet->anims[i].id = i + 1;
            puppet->anims[i].name = i == 0 ? "IDLE" : "HEAD2";
            puppet->anims[i].mode = wallpaper::WPPuppet::PlayMode::Loop;
            layers[i].id = i + 1;
            layers[i].name = i == 0 ? "idle alias" : "click alias";
        }
        wallpaper::WPShaderValueData data;
        data.puppet_layer = wallpaper::WPPuppetLayer(puppet);
        data.puppet_layer.prepared(layers);
        auto* updater = static_cast<wallpaper::WPShaderValueUpdater*>(scene.shaderValueUpdater.get());
        updater->SetNodeData(node.get(), data);
        WPSceneScriptHost host(&scene);
        auto registration = MakeRegistration(
            302, "AnimationNames", "scale", WPSceneScriptTargetKind::Layer,
            WPDynamicValue::Type::Float3,
            WPDynamicValue(std::array<float, 3> { 1.0f, 1.0f, 1.0f }));
        registration.node = node.get();
        registration.setting.script = R"(
            export function update(value) {
                if (thisLayer.getAnimationLayer('missing') !== undefined ||
                    thisLayer.getAnimationLayer(-1) !== undefined ||
                    thisLayer.getAnimationLayer(2) !== undefined) return new Vec3(0, 0, 0);
                thisLayer.getAnimationLayer('IDLE').visible = false;
                thisLayer.getAnimationLayer('HEAD2').visible = false;
                if (thisLayer.getAnimationLayer(0).visible ||
                    thisLayer.getAnimationLayer(1).visible) return new Vec3(0, 0, 0);
                thisLayer.getAnimationLayer('click alias').visible = true;
                return new Vec3(thisLayer.getAnimationLayer('idle alias').visible ? 0 : 1,
                                thisLayer.getAnimationLayer(1).visible ? 1 : 0, 1);
            }
        )";
        assert(host.RegisterPropertyScript(std::move(registration)));
        host.Initialize();
        host.FrameBegin(0.0);
        assert(node->Scale().isApprox(Eigen::Vector3f::Ones()));
        assert(!updater->GetNodeData(node.get())->puppet_layer.AnimationLayerState(0)->visible);
        assert(updater->GetNodeData(node.get())->puppet_layer.AnimationLayerState(1)->visible);
    }

    {
        Scene scene;
        auto node = MakeLayerNode(303, "AnimationEvents");
        scene.sceneGraph->AppendChild(node);
        RegisterLayer(scene, 303, node);
        scene.shaderValueUpdater = std::make_unique<wallpaper::WPShaderValueUpdater>(&scene);
        auto* updater = static_cast<wallpaper::WPShaderValueUpdater*>(scene.shaderValueUpdater.get());
        auto puppet = std::make_shared<wallpaper::WPPuppet>();
        puppet->bones.resize(1);
        puppet->anims.resize(1);
        auto& animation = puppet->anims[0];
        animation.id = 1;
        animation.fps = 10;
        animation.length = 4;
        animation.mode = wallpaper::WPPuppet::PlayMode::Single;
        animation.events.push_back({ float(0.3), R"({"frame":3,"name":"end"})" });
        animation.bframes_array.resize(1);
        animation.bframes_array[0].frames.resize(animation.length);
        for (auto& frame : animation.bframes_array[0].frames) {
            frame.position = Eigen::Vector3f::Zero();
            frame.angle = Eigen::Vector3f::Zero();
            frame.scale = Eigen::Vector3f::Ones();
        }
        puppet->prepared();
        wallpaper::WPShaderValueData data;
        data.puppet_layer = wallpaper::WPPuppetLayer(puppet);
        std::vector<wallpaper::WPPuppetLayer::AnimationLayer> layers(1);
        layers[0].id = 1;
        data.puppet_layer.prepared(layers);
        updater->SetNodeData(node.get(), data);
        scene.scriptHost = std::make_unique<WPSceneScriptHost>(&scene);
        auto& host = *scene.scriptHost;
        auto registration = MakeRegistration(
            303, "AnimationEvents", "scale", WPSceneScriptTargetKind::Layer,
            WPDynamicValue::Type::Float3,
            WPDynamicValue(std::array<float, 3> { 1.0f, 1.0f, 1.0f }));
        registration.node = node.get();
        registration.setting.script = R"(
            let count = 0;
            export function init(value) {
                thisLayer.getAnimationLayer(0).play();
                return value;
            }
            export function animationEvent(event, value) {
                if (event.name !== 'end' || event.frame !== 3) return new Vec3(-1, -1, -1);
                count++;
                thisLayer.getAnimationLayer(0).setFrame(0);
                thisLayer.getAnimationLayer(0).play();
                return new Vec3(count, value.y + 1, 1);
            }
        )";
        assert(host.RegisterPropertyScript(std::move(registration)));
        host.Initialize();
        auto& runtime = updater->GetNodeData(node.get())->puppet_layer;
        for (int count = 1; count <= 3; ++count) {
            scene.PassFrameTime(0.31);
            updater->FrameBegin();
            assert(NearlyEqual(node->Scale().x(), count));
            assert(NearlyEqual(node->Scale().y(), count + 1));
            assert(runtime.AnimationLayerState(0)->playing);
            assert(NearlyEqual(runtime.AnimationLayerState(0)->cur_time, 0.0));
            host.NotifyAnimationLayersAdvanced(node.get());
            assert(NearlyEqual(node->Scale().y(), count + 1));
        }
        runtime.AnimationLayerState(0)->playing = false;
        scene.PassFrameTime(1.0);
        updater->FrameBegin();
        assert(NearlyEqual(node->Scale().x(), 3));
        animation.mode = wallpaper::WPPuppet::PlayMode::Loop;
        animation.events[0].time = 0.2;
        runtime.AnimationLayerState(0)->playing = true;
        runtime.AnimationLayerState(0)->cur_time = 0.3;
        scene.PassFrameTime(0.35);
        updater->FrameBegin();
        assert(NearlyEqual(node->Scale().x(), 4));
        assert(NearlyEqual(runtime.AnimationLayerState(0)->cur_time, 0.0));
    }

    for (const bool virtual_parent : { false, true }) {
        for (const std::string alignment : { "center", "topleft", "bottomright" }) {
            Scene scene;
            scene.ortho[0] = scene.ortho[1] = 1000;
            auto parent = MakeLayerNode(300, "CursorParent");
            parent->SetTranslate({ 400.0f, 300.0f, 7.0f });
            parent->SetRotation({ 0.0f, 0.0f, 0.2f });
            parent->SetScale({ 1.2f, 0.8f, 1.0f });
            scene.sceneGraph->AppendChild(parent);
            auto node = MakeLayerNode(301, "CursorImage");
            node->SetTranslate({ 50.0f, 20.0f, 3.0f });
            node->SetRotation({ 0.0f, 0.0f, 0.4f });
            node->SetScale({ -2.0f, 1.5f, 1.0f });
            if (virtual_parent) {
                scene.sceneGraph->AppendChild(node);
                scene.shaderValueUpdater =
                    std::make_unique<wallpaper::WPShaderValueUpdater>(&scene);
                wallpaper::WPShaderValueData data;
                data.InheritParentTransform(parent.get());
                static_cast<wallpaper::WPShaderValueUpdater*>(scene.shaderValueUpdater.get())
                    ->SetNodeData(node.get(), data);
            } else {
                parent->AppendChild(node);
            }
            RegisterLayer(scene, 301, node);
            scene.imageLayers[301] = { { 80.0f, 60.0f }, alignment };

            WPSceneScriptHost host(&scene);
            auto registration = MakeRegistration(
                301, "CursorImage", "origin", WPSceneScriptTargetKind::Layer,
                WPDynamicValue::Type::Float3,
                WPDynamicValue(std::array<float, 3> { 50.0f, 20.0f, 3.0f }));
            registration.node = node.get();
            registration.setting.script = R"(
                let seen = 0;
                function record(event, bit, expectedX = 25) {
                    const p = event.localPosition.add(new Vec3(0, 0, 0));
                    if (Math.abs(p.x - expectedX) > 0.001 ||
                        Math.abs(p.y - 15) > 0.001 || p.z !== 0)
                        throw new Error('incorrect localPosition');
                    seen |= bit;
                }
                export function cursorEnter(e) { record(e, 1); }
                export function cursorMove(e) { record(e, 2); }
                export function cursorDown(e) { record(e, 4); }
                export function cursorUp(e) { record(e, 8); }
                export function cursorClick(e) { record(e, 16); }
                export function cursorLeave(e) { record(e, 32, 200); }
                export function update(value) { return new Vec3(seen, 0, 0); }
            )";
            assert(host.RegisterPropertyScript(std::move(registration)));
            host.Initialize();

            const double offset_x = alignment == "topleft" ? 40.0 :
                                    alignment == "bottomright" ? -40.0 : 0.0;
            const double offset_y = alignment == "topleft" ? -30.0 :
                                    alignment == "bottomright" ? 30.0 : 0.0;
            const Eigen::Matrix4d model = parent->GetLocalTrans() * node->GetLocalTrans();
            auto move = [&](double x) {
                const Eigen::Vector4d world =
                    model * Eigen::Vector4d(x - 40.0 + offset_x, 15.0 + offset_y, 0.0, 1.0);
                scene.mousePositionNormalized = {
                    static_cast<float>(world.x() / 1000.0),
                    static_cast<float>(1.0 - world.y() / 1000.0) };
                host.HandleCursorMove();
            };
            move(25.0);
            host.HandleCursorButton(true);
            host.HandleCursorButton(false);
            move(200.0);
            host.FrameBegin(0.0);
            assert(NearlyEqual(node->Translate().x(), 63.0));
        }
    }

    for (const std::string mode : { "direct", "inherited", "suppressed", "disabled" }) {
        Scene scene;
        scene.ortho[0] = 1000;
        scene.ortho[1] = 800;
        auto camera_node = MakeLayerNode(400, "Camera");
        camera_node->SetTranslate({ 500.0f, 400.0f, 0.0f });
        auto camera = std::make_shared<wallpaper::SceneCamera>(1000, 800, -1.0f, 1.0f);
        camera->AttatchNode(camera_node);
        camera->Update();
        scene.cameras["global"] = camera;
        scene.activeCamera = camera.get();
        scene.shaderValueUpdater = std::make_unique<wallpaper::WPShaderValueUpdater>(&scene);
        auto& updater = static_cast<wallpaper::WPShaderValueUpdater&>(*scene.shaderValueUpdater);
        updater.SetCameraParallax({ mode != "disabled", 0.5f, 0.1f, 0.5f });

        auto parent = MakeLayerNode(401, "ParallaxParent");
        parent->SetTranslate({ 500.0f, 400.0f, 0.0f });
        scene.sceneGraph->AppendChild(parent);
        wallpaper::WPShaderValueData parent_data;
        parent_data.parallaxDepth = { 1.5f, 2.0f };
        updater.SetNodeData(parent.get(), parent_data);
        auto node = MakeLayerNode(402, "ParallaxImage");
        node->SetTranslate(mode == "inherited" ? Eigen::Vector3f(0.0f, 0.0f, 0.0f)
                                               : Eigen::Vector3f(500.0f, 400.0f, 0.0f));
        node->SetScale({ -1.2f, 0.8f, 1.0f });
        node->SetRotation({ 0.0f, 0.0f, 0.2f });
        scene.sceneGraph->AppendChild(node);
        RegisterLayer(scene, 402, node);
        scene.imageLayers[402] = { { 80.0f, 60.0f }, "center" };
        wallpaper::WPShaderValueData data;
        data.parallaxDepth = { 1.5f, 2.0f };
        if (mode == "inherited") data.InheritParentTransform(parent.get());
        if (mode == "suppressed") data.SuppressOwnModelParallax();
        updater.SetNodeData(node.get(), data);

        WPSceneScriptHost host(&scene);
        auto registration = MakeRegistration(
            402, "ParallaxImage", "scale", WPSceneScriptTargetKind::Layer,
            WPDynamicValue::Type::Float3,
            WPDynamicValue(std::array<float, 3> { -1.2f, 0.8f, 1.0f }));
        registration.node = node.get();
        registration.setting.script = R"(
            let seen = 0;
            function record(event, bit, expectedX = 25) {
                if (Math.abs(event.localPosition.x - expectedX) > 0.002 ||
                    Math.abs(event.localPosition.y - 15) > 0.002)
                    throw new Error('parallax localPosition mismatch');
                seen |= bit;
            }
            export function cursorEnter(e) { record(e, 1); }
            export function cursorMove(e) { record(e, 2); }
            export function cursorDown(e) { record(e, 4); }
            export function cursorUp(e) { record(e, 8); }
            export function cursorClick(e) { record(e, 16); }
            export function cursorLeave(e) { record(e, 32, 200); }
            export function update(value) { return new Vec3(seen, value.y, value.z); }
        )";
        assert(host.RegisterPropertyScript(std::move(registration)));
        host.Initialize();
        updater.MouseInput(0.9, 0.1);
        scene.PassFrameTime(0.02);
        updater.FrameBegin();
        updater.InitUniforms(node.get(), [](std::string_view name) { return name == "g_ModelMatrix"; });
        wallpaper::sprite_map_t sprites;
        Eigen::Matrix4d model = Eigen::Matrix4d::Identity();
        updater.UpdateUniforms(node.get(), sprites, [&](std::string_view name, wallpaper::ShaderValue value) {
            if (name == "g_ModelMatrix") {
                assert(value.size() == 16);
                model = Eigen::Map<const Eigen::Matrix4f>(value.data()).cast<double>();
            }
        });
        if (mode == "direct" || mode == "inherited") {
            assert(model(1, 3) < 370.0 && model(1, 3) > 240.0);
        } else {
            assert(NearlyEqual(model(1, 3), 400.0));
        }
        auto effect_camera = std::make_shared<wallpaper::SceneCamera>(64, 64, -1.0f, 1.0f);
        scene.activeCamera = effect_camera.get();
        auto move = [&](double x) {
            const Eigen::Vector4d world = model * Eigen::Vector4d(x - 40.0, 15.0, 0.0, 1.0);
            scene.mousePositionNormalized = { static_cast<float>(world.x() / 1000.0),
                                              static_cast<float>(1.0 - world.y() / 800.0) };
            updater.MouseInput(scene.mousePositionNormalized[0], scene.mousePositionNormalized[1]);
            host.HandleCursorMove();
        };
        move(25.0);
        host.HandleCursorButton(true);
        host.HandleCursorButton(false);
        move(200.0);
        host.FrameBegin(0.0);
        assert(NearlyEqual(node->Scale().x(), 63.0));
    }

    return 0;
}
