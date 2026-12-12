// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.


#include <imgui.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include "nau/scene/components/static_mesh_component.h"


#include "./sample_components/asset_reloader.h"
#include "./sample_components/cocos_ui_demo.h"
#include "./sample_components/mgpu_toggle.h"
#include "./sample_components/ui_stress.h"
#include "./sample_components/scene_reloader.h"
#include "./sample_components/settings_panel.h"
#include "./sample_components/window_maker.h"
#include "./scene_loaders.h"
#include "nau/animation/animation_manager.h"
#include "nau/animation/components/animation_component.h"
#include "nau/animation/components/skeleton_component.h"
#include "nau/animation/components/skeleton_socket_component.h"
#include "nau/animation/playback/animation_instance.h"
#include "nau/animation/playback/animation_scalars.h"
#include "nau/animation/playback/animation_transforms.h"
#include "nau/app/core_window_manager.h"
#include "nau/app/global_properties.h"
#include "nau/app/run_application.h"
#include "nau/dataBlock/dag_dataBlock.h"
#include "nau/module/module_manager.h"
#include "nau/physics/components/rigid_body_component.h"
#include "nau/physics/physics_body.h"
#include "nau/physics/physics_collision_shapes_factory.h"
#include "nau/physics/physics_world.h"
#include "nau/samples/components/camera_control.h"
#include "nau/scene/components/directional_light_component.h"
#include "nau/scene/components/environment_component.h"
#include "nau/scene/components/omnilight_component.h"
#include "nau/scene/components/spotlight_component.h"
#include "nau/service/service_provider.h"

// #define USE_PHYSICS
#define USE_ANIMATION

namespace nau::sample
{
    async::Task<scene::IScene::Ptr> loadGltfScene(const eastl::string& sceneAssetPath, bool setupCamera);

    struct CustomHeightAnimTarget : animation::ScalarParameterAnimatable
    {
        NAU_CLASS(CustomHeightAnimTarget, rtti::RCPolicy::StrictSingleThread, animation::ScalarParameterAnimatable)

        CustomHeightAnimTarget(scene::SceneObject* obj) :
            objectToAnimate(*obj)
        {
            rootPos = obj->getTranslation();
        }

        virtual void animateFloat(float value) override
        {
            if (auto* object = objectToAnimate.get())
            {
                auto newPos = rootPos + math::vec3(.0f, value, .0f);
                object->setTranslation(newPos);
            }
        }

        scene::ObjectWeakRef<scene::SceneObject> objectToAnimate;
        math::vec3 rootPos;
    };

    async::Task<scene::IScene::Ptr> loadGltfScene(const eastl::string& sceneAssetPath, bool setupCamera)
    {
        using namespace nau::scene;

        AssetRef<> sceneAssetRef{sceneAssetPath};

        SceneAsset::Ptr sceneAsset = co_await sceneAssetRef.getAssetViewTyped<SceneAsset>();

        IScene::Ptr scene = getServiceProvider().get<scene::ISceneFactory>().createSceneFromAsset(*sceneAsset);

        bool isScalarAnimAttached = false;

#ifdef USE_PHYSICS
        auto& physWorld = getServiceProvider().get<physics::IPhysicsWorld>();
        auto& physShapesFactory = getServiceProvider().get<physics::ICollisionShapesFactory>();
#endif

#ifdef USE_ANIMATION
        // todo: Must get rid of this: move to scene service
        scene->getRoot().addComponent<animation::AnimationManager>();
#endif

        for (SceneObject* const obj : scene->getRoot().getChildObjects(true))
        {
            if (auto* const staticMesh = obj->findFirstComponent<StaticMeshComponent>(); staticMesh)
            {
#ifdef USE_PHYSICS
                physics::PhysicsBodyCreationData creationData;
                float boundingRadius = 1.f;
                creationData.collisionShape = physShapesFactory.createSphereCollision(boundingRadius);
                creationData.position = obj->getWorldTransform().getMatrix().getTranslation();
                creationData.rotation = obj->getRotation();
                creationData.isStatic = false;
                creationData.mass = 1.f;

                if (auto body = physWorld.createBody(creationData))
                {
                    auto& physComp = obj->addComponent<physics::RigidBodyComponent>();
                    physComp.initialize(body);
                }
#endif

#ifdef USE_ANIMATION
                if (obj->getName().find("Teapot", 0) == 0)
                {
                    using namespace animation;
                    using namespace math;

                    auto& animComp = obj->addComponent<animation::AnimationComponent>();

                    if (!isScalarAnimAttached)
                    {
                        isScalarAnimAttached = true;

                        auto animation = rtti::createInstance<FloatAnimation>();

                        if (auto animationEditor = animation->createEditor())
                        {
                            animationEditor.addKeyFrame(0, .0f);
                            animationEditor.addKeyFrame(50, 12.f);

                            animationEditor.addFrameEvent(3, FrameEvent("one-time"));
                            animationEditor.addFrameEvent(10, FrameEvent("long-lasting", FrameEventType::Start));
                            animationEditor.addFrameEvent(20, FrameEvent("long-lasting", FrameEventType::Stop));

                            DataBlock block;
                            animationEditor.serialize(block);
                            animationEditor.deserialize(block);
                        }

                        auto animInstance = rtti::createInstance<AnimationInstance>("jump", animation);
                        animInstance->setPlayMode(PlayMode::PingPong);
                        animInstance->setInterpolationMethod(animation::AnimationInterpolationMethod::Step);
                        animComp.addAnimation(animInstance);

                        IAnimatable::Ptr heightSetTarget = rtti::createInstance<CustomHeightAnimTarget>(obj);

                        animComp.addCustomAnimationTarget(std::move(heightSetTarget), animInstance->getPlayer());
                    }
                    else
                    {
                        auto animation = rtti::createInstance<TransformAnimation>();

                        if (auto animationEditor = animation->createEditor())
                        {
                            animationEditor.addKeyFrame(0, Transform::identity());
                            animationEditor.addKeyFrame(100, Transform(quat::identity(), vec3(10.f, .0f, 10.0f), vec3(1.f, 1.f, 1.f)));
                            animationEditor.addKeyFrame(200, Transform(quat::identity(), vec3(.0f, .0f, 20.0f), vec3(1.f, 1.f, 1.f)));
                            animationEditor.addKeyFrame(300, Transform(quat::identity(), vec3(-10.f, .0f, 10.0f), vec3(1.f, 1.f, 1.f)));
                            animationEditor.addKeyFrame(400, Transform::identity());
                        }

                        auto animInstance = rtti::createInstance<AnimationInstance>("move", animation);
                        animInstance->setPlayMode(PlayMode::Looping);
                        animComp.addAnimation(animInstance);
                    }
                }
                else if (obj->getName().find("Torus", 0) == 0)
                {
                    using namespace animation;
                    using namespace math;

                    auto& animComp = obj->addComponent<animation::AnimationComponent>();

                    auto animation = rtti::createInstance<TransformAnimation>();

                    if (auto animationEditor = animation->createEditor())
                    {
                        animationEditor.addKeyFrame(0, Transform::identity());
                        animationEditor.addKeyFrame(100, Transform(quat::identity(), vec3(.0f, 3.0f, .0f), vec3(1.f, 1.f, 1.f)));
                    }

                    auto animInstance = rtti::createInstance<AnimationInstance>("up-down", animation);
                    animInstance->setPlayMode(PlayMode::PingPong);
                    animComp.addAnimation(animInstance);
                }
#endif
            }

            if (auto* const skeletonComponent = obj->findFirstComponent<SkeletonComponent>(); skeletonComponent)
            {
                // example for adding skeleton socket from code
                auto& sceneFactory = getServiceProvider().get<ISceneFactory>();
                scene::ObjectUniquePtr<SceneObject> skeletonSocket = sceneFactory.createSceneObject<SkeletonSocketComponent>();
                skeletonSocket->setName("SkeletonSocket_HEAD");

                auto& skeletonSocketComponent = skeletonSocket->getRootComponent<SkeletonSocketComponent>();
                skeletonSocketComponent.setBoneName("head.R");
                skeletonSocketComponent.setRelativeToBoneOffset(math::Transform(math::quat::identity(), math::Vector3(0, 0.2, 0)));

                obj->attachChild(std::move(skeletonSocket));
            }
        }

        co_return scene;
    }

    async::Task<scene::IScene::Ptr> loadDemoScene(eastl::string sceneAssetPath)
    {
        IAssetDescriptor::Ptr asset = getServiceProvider().get<IAssetManager>().openAsset(AssetPath{sceneAssetPath});
        SceneAsset::Ptr sceneAsset = co_await asset->getAssetViewTyped<SceneAsset>();

        co_return getServiceProvider().get<scene::ISceneFactory>().createSceneFromAsset(*sceneAsset);
    }

    async::Task<> sampleStoreAsset()
    {
        using namespace nau::io;

        IAssetContainerLoader* textureLoader = nullptr;

        for (auto* const loader : getServiceProvider().getAll<IAssetContainerLoader>())
        {
            eastl::vector<eastl::string_view> supportedAssetKind = loader->getSupportedAssetKind();
            if (std::find(supportedAssetKind.begin(), supportedAssetKind.end(), eastl::string_view{"png"}) != supportedAssetKind.end())
                textureLoader = loader;
            break;
        }

        NAU_ASSERT(textureLoader != nullptr);

        auto& fileSystem = getServiceProvider().get<IFileSystem>();
        auto file = fileSystem.openFile("/content/textures/white_8x8.png", AccessMode::Read, OpenFileMode::OpenExisting);

        IAssetContainer::Ptr originalAssetContainer = co_await textureLoader->loadFromStream(file->createStream(), {"png", "", textureLoader->getDefaultImportSettings()});
        NAU_ASSERT(originalAssetContainer);

        nau::Ptr<> asset = originalAssetContainer->getAsset();
        NAU_ASSERT(asset);

        IAssetContainerBuilder& builder = getServiceProvider().get<IAssetContainerBuilder>();

        IStreamWriter::Ptr stream = io::createNativeFileStream("white_8x8.dds", io::AccessMode::Write, io::OpenFileMode::CreateAlways);
        builder.writeAssetToStream(stream, asset).ignore();
    }

    // Each shuttle carries a batch of loaves. Animate one parent per line so that the
    // renderer sees moving geometry without a separate animation player per loaf.
    // The loaves are the GPU load of the scene: one is 1,000,000 triangles in 11 meshes, so the geometry grows much
    // faster than the number of objects the CPU has to walk.
    async::Task<> loadWorkshop(int lanes, int loaves)
    {
        using namespace scene;
        using namespace math;
        auto& factory = getServiceProvider().get<ISceneFactory>();
        auto& manager = getServiceProvider().get<ISceneManager>();
        auto hall = factory.createEmptyScene();
        hall->setName("Assembly hall");
        auto& root = hall->getRoot();
        root.addComponent<animation::AnimationManager>();
        auto clearHelmet = co_await loadDemoScene("file:/content/scenes/damaged_helmet_translucent/DamagedHelmet_Translucent.gltf");
        auto& inspectionPart = *clearHelmet->getRoot().getChildObjects(true).front();

        StaticMeshAssetRef cube("file:/content/scenes/shadow_test.gltf+[mesh/0]");
        auto box = [&](SceneObject& parent, vec3 position, vec3 halfSize)
        {
            auto& obj = parent.attachChild(factory.createSceneObject<StaticMeshComponent>());
            obj.getRootComponent<StaticMeshComponent>().setMeshGeometry(cube);
            obj.setScale(halfSize);
            obj.setTranslation(position);
        };
        // The hall grows with the number of lines: 3.4 m of belt each, at least two loaf rows in the shortest hall.
        const float span = std::max(10.4f, 3.4f * lanes);
        // A loaf is 5 x 1.7 x 2.2; turned along the line, two fit side by side on a belt.
        constexpr int LoafMeshes = 11;
        constexpr float LoafPitch = 5.2f;
        const int loafRows = static_cast<int>(span / LoafPitch);
        auto loaf = [&](SceneObject& parent, vec3 position)
        {
            auto& obj = parent.attachChild(factory.createSceneObject());
            obj.setTranslation(position);
            obj.setRotation(quat::rotationY(1.5707963f));
            for (int mesh = 0; mesh < LoafMeshes; ++mesh)
            {
                auto& section = obj.attachChild(factory.createSceneObject<StaticMeshComponent>());
                const std::string path = "file:/content/scenes/scored_loaf.gltf+[mesh/" + std::to_string(mesh) + "]";
                section.getRootComponent<StaticMeshComponent>().setMeshGeometry(StaticMeshAssetRef(path.c_str()));
            }
        };
        box(root, {0, -0.3f, -span / 2}, {lanes * 3.6f + 2, 0.3f, span / 2 + 5});
        for (int lane = 0; lane < lanes; ++lane)
        {
            const float x = (lane - (lanes - 1) * 0.5f) * 7.2f;
            box(root, {x, 1, -span / 2}, {2.65f, 0.18f, span / 2 + 1});
            for (float side : {-1.f, 1.f})
            {
                box(root, {x + side * 2.7f, 1.24f, -span / 2}, {0.08f, 0.15f, span / 2 + 1});
                for (int support = 0; support < 4; ++support)
                    box(root, {x + side * 2.3f, 0.48f, -span * (support + 0.5f) / 4}, {0.16f, 0.48f, 0.22f});
            }
            auto& shuttle = root.attachChild(factory.createSceneObject());
            shuttle.setName("Inspection shuttle");
            // The loaves are dealt to the lines in turn: two side by side, then further along the line, then on top.
            for (int index = lane; index < loaves; index += lanes)
            {
                const int slot = index / lanes;
                const int row = slot / 2;
                const float side = slot % 2 ? 1.2f : -1.2f;
                loaf(shuttle, {x + side, 2.05f + 1.75f * (row / loafRows), -(row % loafRows + 0.5f) * LoafPitch});
            }
            auto motion = rtti::createInstance<animation::TransformAnimation>();
            auto editor = motion->createEditor();
            const float travel = lane % 2 ? 0.85f : -0.85f;
            editor.addKeyFrame(0, Transform::identity());
            editor.addKeyFrame(80, Transform(quat::identity(), vec3(0, 0, travel), vec3(1, 1, 1)));
            auto cycle = rtti::createInstance<animation::AnimationInstance>("Shuttle cycle", motion);
            cycle->setPlayMode(animation::PlayMode::PingPong);
            shuttle.addComponent<animation::AnimationComponent>().addAnimation(cycle);
            const int samples = std::max(1, lanes / 4);
            for (int i = 0; i < samples; ++i)
            {
                const float z = -span * (i + 0.5f) / samples;
                box(root, {x + 3.1f, 0.65f, z}, {0.48f, 0.65f, 0.6f});
                // Local task lighting catches the passing loaves and the inspection sample.
                box(root, {x + 3.55f, 1.7f, z}, {0.07f, 1.7f, 0.07f});
                box(root, {x + 3.08f, 3.4f, z}, {0.54f, 0.08f, 0.14f});
                auto& lamp = root.attachChild(factory.createSceneObject<OmnilightComponent>());
                lamp.setTranslation({x + 2.7f, 3.18f, z});
                auto& light = lamp.getRootComponent<OmnilightComponent>();
                light.setColor({1.0f, 0.86f, 0.68f});
                light.setIntensity(4.0f);
                light.setRadius(4.5f);
                auto& obj = root.attachChild(inspectionPart.clone());
                obj.setScale({0.55f, 0.55f, 0.55f});
                obj.setTranslation({x + 3.1f, 1.86f, z});
            }
        }
        co_await manager.activateScene(std::move(hall));
        for (int lane = 0; lane < lanes; ++lane)
            for (int station = 0; station < 4; ++station)
            {
                auto robot = co_await loadGltfScene("file:/content/scenes/robot/robot_skeletal_pbr.gltf", false);
                robot->getRoot().setTranslation({(lane - (lanes - 1) * 0.5f) * 7.2f - 3.2f,
                    0, -span * (station + 0.5f) / 4});
                co_await manager.activateScene(std::move(robot));
            }
    }

    async::Task<> startupDemo(int lanes, int loaves)
    {
        using namespace nau::async;
        using namespace nau::scene;
        auto& sceneManager = getServiceProvider().get<scene::ISceneManager>();
        auto& sceneFactory = getServiceProvider().get<scene::ISceneFactory>();

        {  // choose camera control kind: from scene object or standalone detached camera (from cam. manager):
            const auto CameraControlKind = lanes ? CamControlKind::UseSceneObject : CamControlKind::UseCameraManager;

            auto scene_00 = sceneFactory.createEmptyScene();
            scene_00->setName("scene_00");

            ObjectWeakRef<SceneObject> cameraObject;
            if (CameraControlKind == CamControlKind::UseSceneObject)
            {
                // The pose goes on the camera object itself: the renderer does not take the transform of a parent
                // object into account, so a camera under a posed parent looks from the origin.
                cameraObject = scene_00->getRoot().attachChild(sceneFactory.createSceneObject<scene::CameraComponent>());
                const float distance = 8.f + 4.f * lanes;
                cameraObject->setTranslation({0, distance * 0.62f, distance * 0.70f});
                cameraObject->setRotation(math::quat::rotationX(-0.49f));
            }
            else
            {
                cameraObject = scene_00->getRoot().attachChild(sceneFactory.createSceneObject());
            }
            cameraObject->setName("Camera.Main");
            auto& cameraControl = cameraObject->addComponent<CameraControl>();
            if (!lanes) cameraControl.setCamControlKind(CameraControlKind);

            // One "Settings" window with a section per component below (search, collapsing list).
            scene_00->getRoot().addComponent<SettingsPanel>();
            scene_00->getRoot().addComponent<SceneReloader>();
            scene_00->getRoot().addComponent<AssetReloader>();
            scene_00->getRoot().addComponent<MgpuToggle>();
            scene_00->getRoot().addComponent<UiStress>();

            // Shadows on, so that the cascades (drawn by the second GPU in an Mgpu build, see MgpuToggle) are visible.
            // Direction: the default of the DirectionalLightControl window of WindowMaker, (0.5, -0.5, 0): the light
            // travels down. DirectionalLightComponent::getDirection() is the rotation applied to (1, 0, 0), so the
            // rotation turns (1, 0, 0) into that direction.
            // Do not build it with Matrix4::lookAtRH(Point3(), ...): Point3() does not initialize its value, the
            // random eye turned the light direction into garbage (even NaN) at every start and the cascades broke.
            auto& light = scene_00->getRoot().addComponent<DirectionalLightComponent>();
            light.setCastShadows(true);
            {
                using namespace nau::math;
                const Vector3 direction = normalize(Vector3(0.5f, -0.5f, 0.0f));
                light.setRotation(Quat::rotation(Vector3(1.0f, 0.0f, 0.0f), direction));
            }

            auto& env = scene_00->getRoot().addComponent<EnvironmentComponent>();
            env.setIntensity(0.5f);
            TextureAssetRef panoramaTex = TextureAssetRef("file:/content/textures/environment/SunnyHills_2k.hdr");
            env.setTextureAsset(panoramaTex);


            // Uncomment to add ability to create new system windows (from the UI)
            // scene_00->getRoot().addComponent<WindowMaker>();
            

            co_await sceneManager.activateScene(std::move(scene_00));
            if (lanes) cameraControl.setCamControlKind(CameraControlKind);
        }
        if (lanes)
        {
            co_await loadWorkshop(lanes, loaves);
            co_await setupCocosUiDemo();
            NAU_LOG_INFO("Workshop ready: {} inspection lines, {} loaves", lanes, loaves);
            co_return;
        }
#if 1
        IScene::Ptr mainScene = co_await loadGltfScene("file:/content/scenes/scene_demo.gltf", true);
        IScene::Ptr helmetScene = co_await loadGltfScene("file:/content/scenes/damaged_helmet/DamagedHelmet.gltf", false);
        AssetRef<> loafAsset{"file:/content/scenes/scored_loaf.gltf"};
        auto loafView = co_await loafAsset.getAssetViewTyped<SceneAsset>();
        IScene::Ptr loafScene = getServiceProvider().get<ISceneFactory>().createSceneFromAsset(*loafView);
        IScene::Ptr shadowScene = co_await loadGltfScene("file:/content/scenes/shadow_test.gltf", true);
        IScene::Ptr helmetTranslucentScene = co_await loadGltfScene("file:/content/scenes/damaged_helmet_translucent/DamagedHelmet_Translucent.gltf", false);

        IScene::Ptr skeletalAnimScene = co_await loadGltfScene("file:/content/scenes/robot/robot_skeletal_pbr.gltf", false);
#else
        auto scene = co_await loadDemoScene("file:/content/scenes/scene_demo.nscene_json");
#endif

        mainScene->setName("Main");

        nau::async::TaskCollection sceneLoaders;

        sceneLoaders.push(sceneManager.activateScene(std::move(mainScene)));
        sceneLoaders.push(sceneManager.activateScene(std::move(shadowScene)));
        sceneLoaders.push(sceneManager.activateScene(std::move(loafScene)));
        sceneLoaders.push(sceneManager.activateScene(std::move(helmetScene)));
        //sceneLoaders.push(sceneManager.activateScene(std::move(helmetTranslucentScene)));
        // todo: NAU-1295 add scene to scene when API is present
        sceneLoaders.push(getServiceProvider().get<scene::ISceneManager>().activateScene(std::move(skeletalAnimScene)));

        sceneLoaders.push(sceneManager.activateScene(sample::makeTransformDemoScene({30.f, 0, 0}, false)));
        sceneLoaders.push(sceneManager.activateScene(sample::makeTransformDemoScene({42.f, 0, 0}, false)));
        sceneLoaders.push(sceneManager.activateScene(sample::makeInstancingDemoScene({40.0f, 0, 40.0f}, false)));
        sceneLoaders.push(sceneManager.activateScene(sample::makeBillboardsScene({-10.0f, 0, 40.0f}, false)));

        co_await sceneLoaders.awaitCompletion();

        // cocos2d-x UI next to the ImGui windows (nau_gui node of the render graph).
        co_await setupCocosUiDemo();
    }

    // ./sample_app_delegate.cpp
    ApplicationDelegate::Ptr createSampleAppDelegate(Functor<async::Task<>()>&& startup);

}  // namespace nau::sample

int main([[maybe_unused]] int argc, [[maybe_unused]] char** argv)
{
    // TODO Tracy
    /*
    if (argc > 1 && argv[1] == std::string("tracy"))
    {
        while (!TracyIsConnected)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1000));
        }
    }
    */

    using namespace nau;

    // --workshop          the assembly hall, 16 inspection lines.
    // --lanes N           that many lines instead, 1..32 (default 16). Lines load mostly the CPU (belts, lamps, four
    //                     robots each) and the loading time. The camera moves away with them, so a loaf covers fewer
    //                     pixels and costs the GPU less: about 4.8 ms per loaf with 1 line, 2.8 ms with 4, 1.5 ms
    //                     with 16 (RTX 4060 Laptop, 1920x1080).
    // --loaves N          loaves on the lines, 0..256 (default two per line). One loaf is 1,000,000 triangles in
    //                     11 meshes: the GPU load of the scene.
    //
    // Recommended (RTX 4060 Laptop, 1920x1080, VSync off; share of the frame the GPU0 works):
    //   --workshop --loaves 16            ~88%,  28 FPS   comparison of UI on GPU0 / GPU1 (GPU bound)
    //   --workshop                        ~90%,  17-19 FPS  maximum load (32 loaves)
    //   --workshop --loaves 1             ~57%,  74 FPS   half load
    //   --workshop --lanes 8 --loaves 0   ~18%, 143 FPS   CPU bound: the render thread limits the frame
    // Repeat every run at least three times: the same scene differs by up to 13% between runs.
    constexpr int WorkshopLanes = 16;
    int lanes = 0;
    int loaves = -1;
    for (int i = 1; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--workshop") == 0 && lanes == 0) lanes = WorkshopLanes;
        if (std::strcmp(argv[i], "--lanes") == 0 && i + 1 < argc) lanes = std::clamp(std::atoi(argv[++i]), 1, 32);
        if (std::strcmp(argv[i], "--loaves") == 0 && i + 1 < argc) loaves = std::clamp(std::atoi(argv[++i]), 0, 256);
    }
    if (loaves < 0) loaves = 2 * lanes;
    ApplicationDelegate::Ptr sampleAppDelegate =
        sample::createSampleAppDelegate([lanes, loaves]() { return sample::startupDemo(lanes, loaves); });

    return nau::runApplication(std::move(sampleAppDelegate));
}
