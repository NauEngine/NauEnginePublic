// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#include <gtest/gtest.h>
#include <pxr/base/plug/registry.h>
#include <pxr/usd/usdGeom/xform.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>

#include "nau/app/application_services.h"
#include "nau/assets/asset_db.h"
#include "nau/diag/device_error.h"
#include "nau/io/virtual_file_system.h"
#include "nau/module/module_manager.h"
#include "nau/physics/components/rigid_body_component.h"
#include "nau/physics/core_physics.h"
#include "nau/scene/scene_factory.h"
#include "nau/scene/scene_manager.h"
#include "nau/service/service_provider.h"
#include "usd_translator/usd_stage_translator.h"

namespace UsdTranslator::test
{
    using namespace nau;
    using namespace nau::physics;
    using namespace nau::scene;

    namespace
    {
        class TestDeviceError final : public diag::IDeviceError
        {
            NAU_RTTI_CLASS(TestDeviceError, diag::IDeviceError)

            diag::FailureActionFlag handleFailure(const diag::FailureData& failure) override
            {
                std::fprintf(stderr, "%.*s:%u %.*s %.*s\n",
                    int(failure.source.filePath.size()), failure.source.filePath.data(), failure.source.line.value_or(0),
                    int(failure.condition.size()), failure.condition.data(), int(failure.message.size()), failure.message.data());
                std::exit(EXIT_FAILURE);
            }
        };

        // Collect the top of the debug geometry for two bodies spaced 20 units apart.
        class DebugLines final : public DebugRenderSystem
        {
            NAU_RTTI_CLASS(DebugLines, DebugRenderSystem)

        public:
            std::array<float, 2> top{};
            void clear() override { top = {}; }
            void drawLine(const math::Point3& a, const math::Point3& b, const math::Color4&, float) override
            {
                auto& z = top[a.getX() < 10.f ? 0 : 1];
                z = std::max({z, float(a.getZ()), float(b.getZ())});
            }
            void draw(const math::Matrix4&, float) override {}
            void drawBoundingBox(const math::BBox3&, const math::Color4&, float) override {}
            void drawBoundingBox(const math::BBox3&, const math::Matrix4&, const math::Color4&, float) override {}
            void drawArrow(const math::Point3&, const math::Point3&, const math::Color4&, const math::Vector3&, float) override {}
            void drawPoint(const math::Point3&, const float&, float) override {}
            void drawCircle(const double&, const math::Color4&, const math::Matrix4&, int, float) override {}
            void drawSphere(const double&, const math::Color4&, const math::Matrix4&, int, float) override {}
            void drawPlane(const math::Vector4&, const math::Color4&, float, float, bool, float) override {}
            void drawFrustrum(const math::Matrix4&, const math::Matrix4&, float) override {}
            void drawStaticMesh(const StaticMesh&, const math::Matrix4&, const math::Color4&, float) override {}
        };

        class MeshColliders : public testing::Test
        {
        protected:
            eastl::unique_ptr<Application> app;
            pxr::UsdStageRefPtr stage;
            std::unique_ptr<StageTranslator> translator;
            IScene::WeakRef scene;
            IPhysicsWorld::Ptr world;

            void SetUp() override
            {
                pxr::PlugRegistry::GetInstance().RegisterPlugins(NAU_TEST_USD_PLUGINS);
                app = createApplication([]() -> Result<>
                {
                    diag::setDeviceError(eastl::make_unique<TestDeviceError>());
                    NauCheckResult(loadModulesList(NAU_MODULES_LIST));
                    NauCheckResult(loadModulesList("Physics"));
                    getServiceProvider().addService(eastl::make_unique<DebugLines>());
                    return ResultSuccess;
                });
                app->startupOnCurrentThread();
                auto& services = getServiceProvider();
                auto& fs = services.get<io::IVirtualFileSystem>();
                ASSERT_TRUE(fs.mount("/assets_db", io::createNativeFileSystem(NAU_TEST_ASSET_DB)));
                services.get<IAssetDB>().addAssetDB("/assets_db/database.db");
                stage = pxr::UsdStage::CreateInMemory();
                translator = std::make_unique<StageTranslator>();
            }

            void TearDown() override
            {
                if (translator)
                {
                    auto stopped = translator->stopFollowing();
                    ASSERT_TRUE(until([&] { return stopped.isReady(); }));
                    EXPECT_FALSE(stopped.isRejected());
                }
                translator.reset();
                if (scene)
                {
                    getServiceProvider().get<ISceneManager>().deactivateScene(scene);
                }
                world = nullptr;
                stage.Reset();
                app->stop();
                while (app->step()) { std::this_thread::yield(); }
            }

            template <class Condition>
            bool until(Condition ready)
            {
                auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                while (!ready())
                {
                    if (std::chrono::steady_clock::now() >= deadline || !app->step())
                    {
                        return false;
                    }
                    std::this_thread::yield();
                }
                return true;
            }

            pxr::UsdPrim addBody(const char* name, const char* type, double x)
            {
                pxr::SdfPath path(std::string("/") + name);
                auto owner = pxr::UsdGeomXform::Define(stage, path);
                owner.AddTranslateOp().Set(pxr::GfVec3d(x, 0, 0));
                return stage->DefinePrim(path.AppendChild(pxr::TfToken("Body")), pxr::TfToken(type));
            }

            void openScene()
            {
                auto& manager = getServiceProvider().get<ISceneManager>();
                manager.getDefaultWorld().setSimulationPause(true);
                auto source = getServiceProvider().get<ISceneFactory>().createEmptyScene();
                translator->setSource(stage).setTarget(*source);
                auto init = translator->initScene();
                ASSERT_TRUE(until([&] { return init.isReady(); }));
                ASSERT_FALSE(init.isRejected());
                auto active = manager.activateScene(std::move(source));
                ASSERT_TRUE(until([&] { return active.isReady(); }));
                ASSERT_FALSE(active.isRejected());
                scene = *active;
                world = getServiceProvider().get<ICorePhysics>().getDefaultPhysicsWorld();
                ASSERT_TRUE(world);
                translator->follow();
            }

            RigidBodyComponent* body(const char* name)
            {
                return translator->getRootAdapter()->getChild(pxr::TfToken(name))->getSceneObject()
                    ->findFirstComponent<RigidBodyComponent>();
            }

            bool geometry(float x, float low, float high)
            {
                const auto hit = world->castRay({.origin = {x + .07f, .09f, 5}, .direction = {0, 0, -1}, .maxDistance = 10});
                return hit && hit->position.getZ() >= low && hit->position.getZ() <= high;
            }

            void expectDebugGeometry(float hullTop, float meshTop)
            {
                DebugLines lines;
                world->drawDebug(lines);
                EXPECT_NEAR(lines.top[0], hullTop, .08f);
                EXPECT_NEAR(lines.top[1], meshTop, .08f);
            }
        };

        TEST_F(MeshColliders, ModelSwitchUpdatesPhysicsAndDebugDrawingForBothShapes)
        {
            auto hull = addBody("Hull", "RigidBodyConvexHull", 0);
            auto mesh = addBody("Mesh", "RigidBodyMesh", 20);
            const pxr::TfToken model("Model:mesh");
            const pxr::SdfAssetPath cube("meshes/cube.usda.nausd");
            const pxr::SdfAssetPath teapot("uid:24ef5eff-a9a9-11ef-9120-502f9ba726f4");
            ASSERT_TRUE(hull.GetAttribute(model).Set(cube));
            ASSERT_TRUE(mesh.GetAttribute(model).Set(teapot));
            ASSERT_TRUE(mesh.GetAttribute(pxr::TfToken("isStatic")).Set(false));
            ASSERT_TRUE(hull.GetAttribute(pxr::TfToken("isStatic")).Set(false));
            ASSERT_NO_FATAL_FAILURE(openScene());
            ASSERT_TRUE(until([&] { return geometry(0, .99f, 1.01f) && geometry(20, 3.f, 3.16f); }));
            ASSERT_NE(body("Hull"), nullptr);
            ASSERT_NE(body("Mesh"), nullptr);
            EXPECT_TRUE(body("Hull")->useConvexHullForCollision());
            EXPECT_FALSE(body("Mesh")->useConvexHullForCollision());
            EXPECT_EQ(body("Hull")->getMotionType(), MotionType::Dynamic);
            body("Mesh")->setMotionType(MotionType::Dynamic);
            EXPECT_EQ(body("Mesh")->getMotionType(), MotionType::Static);
            expectDebugGeometry(1.f, 3.15f);

            const auto neighbour = body("Mesh")->getUid();
            ASSERT_TRUE(hull.GetAttribute(model).Set(teapot));
            ASSERT_TRUE(until([&] { return geometry(0, 3.f, 3.16f); }));
            // A ray through the handle passes through the triangle mesh but hits the convex hull.
            EXPECT_TRUE(world->castRay({.origin = {-2.3f, 5, 1.6f}, .direction = {0, -1, 0}, .maxDistance = 10}));
            EXPECT_FALSE(world->castRay({.origin = {17.7f, 5, 1.6f}, .direction = {0, -1, 0}, .maxDistance = 10}));
            ASSERT_NE(body("Mesh"), nullptr);
            EXPECT_EQ(body("Mesh")->getUid(), neighbour);
            ASSERT_TRUE(mesh.GetAttribute(model).Set(cube));
            ASSERT_TRUE(until([&] { return geometry(20, .99f, 1.01f); }));
            expectDebugGeometry(3.15f, 1.f);

            ASSERT_TRUE(mesh.GetAttribute(model).Set(pxr::SdfAssetPath()));
            ASSERT_TRUE(until([&]
            {
                return !body("Mesh") && !world->castRay({.origin = {20, 0, 5}, .direction = {0, 0, -1}, .maxDistance = 10});
            }));
            expectDebugGeometry(3.15f, 0.f);

            // Restoring the authored values sends the same USD notices as undo.
            ASSERT_TRUE(hull.GetAttribute(model).Set(cube));
            ASSERT_TRUE(mesh.GetAttribute(model).Set(teapot));
            ASSERT_TRUE(until([&] { return geometry(0, .99f, 1.01f) && geometry(20, 3.f, 3.16f); }));
            expectDebugGeometry(1.f, 3.15f);

            ASSERT_TRUE(hull.GetAttribute(model).Set(teapot));
            auto parentUpdate = translator->forceUpdate(hull.GetParent());
            ASSERT_TRUE(hull.GetAttribute(model).Set(pxr::SdfAssetPath()));
            ASSERT_TRUE(hull.GetAttribute(model).Set(cube));
            auto finalUpdate = translator->forceUpdate(hull.GetParent());
            ASSERT_TRUE(until([&] { return finalUpdate.isReady(); }));
            ASSERT_FALSE(finalUpdate.isRejected());
            ASSERT_TRUE(until([&] { return parentUpdate.isReady(); }));
            ASSERT_FALSE(parentUpdate.isRejected());
            ASSERT_TRUE(until([&] { return geometry(0, .99f, 1.01f) && geometry(20, 3.f, 3.16f); }));
            expectDebugGeometry(1.f, 3.15f);
            EXPECT_EQ(translator->getRootAdapter()->getChild(pxr::TfToken("Hull"))->getSceneObject()
                ->getAllComponents<RigidBodyComponent>().size(), 1u);
        }
    }
}
