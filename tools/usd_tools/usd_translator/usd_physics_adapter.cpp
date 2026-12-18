// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.


#include "usd_physics_adapter.h"

#include <EASTL/string.h>
#include <nau/math/math.h>
#include <nau/scene/scene_factory.h>
#include <nau/service/service_provider.h>
#include <pxr/usd/usdGeom/xform.h>
#include <pxr/usd/usdGeom/xformCache.h>

#include <filesystem>

#include "nau/NauPhysicsSchema/physicsMaterial.h"
#include "nau/NauPhysicsSchema/rigidBody.h"
#include "nau/service/service_provider.h"
#include "nau/diag/logging.h"
#include "nau/assets/asset_db.h"
#include "nau/physics/components/rigid_body_component.h"
#include "nau/physics/physics_body.h"
#include "nau/physics/physics_collision_shapes_factory.h"
#include "nau/physics/physics_contact_listener.h"
#include "nau/physics/physics_material.h"
#include "nau/physics/physics_world.h"
#include "usd_proxy/usd_proxy_decorators_regestry.h"

using namespace nau;
using namespace nau::scene;
using namespace PXR_NS;

namespace UsdTranslator
{
    PhysicsRigidBodyAdapter::PhysicsRigidBodyAdapter(UsdPrim prim, UsdAttribute modelAttr) :
        IPrimAdapter(prim),
        m_modelAttr(modelAttr)
    {
    }

    bool PhysicsRigidBodyAdapter::isValid() const
    {
        return static_cast<bool>(m_obj);
    }

    nau::async::Task<> PhysicsRigidBodyAdapter::update()
    {
        using namespace nau::physics;
        if (!m_obj)
        {
            co_return;
        }

        if (!m_modelAttr)
        {
            UsdGeomXformCache cache;
            bool resetsXformStack = false;
            auto localTransform = cache.GetLocalTransformation(getPrim(), &resetsXformStack);
            const math::vec3 scale{float(localTransform.GetRow3(0).GetLength()),
                float(localTransform.GetRow3(1).GetLength()), float(localTransform.GetRow3(2).GetLength())};
            auto rotation = m_component ? m_component->getRotation() : math::quat::identity();
            if (localTransform.Orthonormalize(false))
            {
                // Primitive colliders are symmetric under a local axis reflection.
                if (localTransform.GetDeterminant3() < 0.0)
                {
                    localTransform.SetRow3(0, -localTransform.GetRow3(0));
                }
                const auto usdRotation = localTransform.ExtractRotationQuat();
                const auto xyz = usdRotation.GetImaginary();
                rotation = {float(xyz[0]), float(xyz[1]), float(xyz[2]), float(usdRotation.GetReal())};
            }

            if (!m_component)
            {
                m_component = m_obj->addComponent<RigidBodyComponent>([this, scale, rotation](RigidBodyComponent& component)
                {
                    initializeRigidBodyComponent(component);
                    component.setScale(scale);
                    component.setRotation(rotation);
                    updateRigidBodyComponent(component);
                });
            }
            else
            {
                m_component->setScale(scale);
                m_component->setRotation(rotation);
                updateRigidBodyComponent(*m_component);
            }
            co_return;
        }

        SdfAssetPath model;
        m_modelAttr.Get(&model);
        if (m_component && model.GetAssetPath() == m_modelPath)
        {
            co_return;
        }
        if (m_component)
        {
            m_obj->removeComponent(m_component);
            m_component = nullptr;
        }
        m_modelPath = model.GetAssetPath();
        if (AssetPath meshPath = getMeshAsset(m_modelPath))
        {
            m_component = co_await m_obj->addComponentAsync<RigidBodyComponent>([this, meshPath](RigidBodyComponent& component)
            {
                initializeRigidBodyComponent(component);
                component.setMeshCollision(meshPath);
            });
        }
    }

    nau::async::Task<nau::scene::ObjectWeakRef<nau::scene::SceneObject>> PhysicsRigidBodyAdapter::initializeSceneObject(
        nau::scene::ObjectWeakRef<nau::scene::SceneObject> dest)
    {
        m_obj = dest;

        co_await update();
        co_return m_obj;
    }

    nau::scene::ObjectWeakRef<nau::scene::SceneObject> PhysicsRigidBodyAdapter::getSceneObject() const
    {
        return m_obj;
    }

    void PhysicsRigidBodyAdapter::destroySceneObject()
    {
        if (m_obj && m_component)
        {
            m_obj->removeComponent(m_component);
        }
        // m_physBody.reset();
        m_component = nullptr;
        m_obj = nullptr;
    }

    void PhysicsRigidBodyAdapter::initializeRigidBodyComponent(nau::physics::RigidBodyComponent& component) const
    {
        using namespace nau::physics;

        const PhysicsRigidBody pxBody{getPrim()};


            bool isStatic = false;
            pxBody.GetIsStaticAttr().Get(&isStatic);
            component.setMotionType(isStatic ? MotionType::Static : MotionType::Dynamic);



            bool isTrigger = false;
            pxBody.GetIsTriggerAttr().Get(&isTrigger);
            component.setIsTrigger(isTrigger);


        double value = 0.0;

        pxBody.GetMassAttr().Get(&value);
        component.setMass(static_cast<TFloat>(value));

        pxBody.GetFrictionAttr().Get(&value);
        component.setFriction(static_cast<TFloat>(value));

        pxBody.GetRestitutionAttr().Get(&value);
        component.setRestitution(static_cast<TFloat>(value));

        bool debugDrawEnabled = false;
        pxBody.GetDebugDrawAttr().Get(&debugDrawEnabled);
        component.setDebugDrawEnabled(debugDrawEnabled);

        PXR_NS::GfVec3d offset;
        pxBody.GetCenterOfMassShiftAttr().Get(&offset);
        component.setCenterMassShift( {float(offset[0]), float(offset[1]), float(offset[2])});

        int channel = 0;
        pxBody.GetPhysicsCollisionChannelAttr().Get(&channel);
        component.setCollisionChannel(static_cast<CollisionChannel>(channel));

        fillRigidBodyComponent(component);
    }

    AssetPath PhysicsRigidBodyAdapter::getMeshAsset(const std::string& modelPath)
    {
        if (modelPath.empty())
        {
            return {};
        }

        Uid uid;
        if (modelPath.starts_with("uid:"))
        {
            if (!parse(std::string_view(modelPath).substr(4), uid))
            {
                return {};
            }
        }
        else
        {
            uid = getServiceProvider().get<IAssetDB>().getUidFromNausdPath(modelPath.c_str());
        }
        return uid ? AssetPath("uid", toString(uid).c_str(), "mesh/0") : AssetPath{};
    }

    nau::physics::IPhysicsMaterial::Ptr PhysicsRigidBodyAdapter::createMaterial(const PXR_NS::UsdPrim& prim)
    {
        // ToDo 
        return {};
    }
}  // namespace UsdTranslator
