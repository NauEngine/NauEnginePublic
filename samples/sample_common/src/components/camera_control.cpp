// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#include "nau/samples/components/camera_control.h"

#include <imgui.h>

#include <cstdio>
#include <cstdlib>

#include "nau/input.h"
#include "nau/samples/settings_sections.h"
#include "nau/scene/camera/camera_manager.h"
#include "nau/scene/components/camera_component.h"
#include "nau/scene/scene.h"

namespace nau::sample
{
    NAU_IMPLEMENT_DYNAMIC_OBJECT(CameraControl)

    CameraControl::~CameraControl()
    {
        SettingsSections::remove(this);
        NAU_LOG("~CameraControl");
    }

    void CameraControl::setCamControlKind(CamControlKind kind)
    {
        auto& manager = getServiceProvider().get<scene::ICameraManager>();

        m_cameraKind = kind;
        if (m_cameraKind == CamControlKind::UseCameraManager)
        {
            auto& cam = getDetachedCamera();
            manager.setMainCamera(cam);
        }
        else
        {
            auto *cam = getParentObject().getScene()->getRoot().findFirstComponent<scene::CameraComponent>(true);
            if (cam)
            {
                manager.setMainCamera(*cam);
            }
            else
            {
                manager.resetWorldMainCamera();
            }
        }
    }

    void CameraControl::setStepFactor(float stepFactor)
    {
        m_stepFactor = stepFactor;
    }

    scene::ICameraControl& CameraControl::getDetachedCamera()
    {
        if (!m_camera)
        {
            m_camera = getServiceProvider().get<scene::ICameraManager>().createDetachedCamera();
            m_camera->setCameraName(getParentObject().getName());
        }

        return *m_camera;
    }

    void CameraControl::updateComponent(float dt)
    {
        using namespace nau::input;

        if (!m_sectionsRegistered)
        {
            m_sectionsRegistered = true;
            registerSections();
        }
        // Without a Settings window (other samples) the settings are drawn in windows of their own, as before.
        const bool ownWindows = !SettingsSections::hosted();
        if (ownWindows)
        {
            ImGui::Begin("Component Window");
            ImGui::SetWindowSize(ImVec2(200, 100), ImGuiCond_Once);
            drawCameraSection(nullptr);
            ImGui::End();
        }

        const float setpOffset = m_stepFactor * dt;

        // The camera ignores the keyboard while M is held (M+S / M+U are mGPU shortcuts of MgpuToggle) and while an
        // ImGui text field is being edited (the search of the Settings window), and ignores the mouse while ImGui has it
        // (over a window, or a drag that started in one).
        const ImGuiIO& imguiIo = ImGui::GetIO();
        const bool mChord = isKeyboardButtonHold(0, input::Key::M) || isKeyboardButtonPressed(0, input::Key::M);
        const bool keysFree = !mChord && !imguiIo.WantTextInput;

        if (keysFree && isKeyboardButtonHold(0, input::Key::W))
        {
            doStep({0, 0, -setpOffset});
        }
        else if (keysFree && isKeyboardButtonHold(0, input::Key::S))
        {
            doStep({0, 0, setpOffset});
        }
        else if (keysFree && isKeyboardButtonHold(0, input::Key::A))
        {
            doStep({-setpOffset, 0, 0});
        }
        else if (keysFree && isKeyboardButtonHold(0, input::Key::D))
        {
            doStep({setpOffset, 0, 0});
        }
        else if (keysFree && isKeyboardButtonHold(0, input::Key::Q))
        {
            doStep({0, setpOffset, 0});
        }
        else if (keysFree && isKeyboardButtonHold(0, input::Key::E))
        {
            doStep({0, -setpOffset, 0});
        }
        else if (isKeyboardButtonHold(0, input::Key::Escape))
        {
            NAU_LOG("Quit the application...");
            getApplication().stop();
        }
        else if (keysFree && isKeyboardButtonPressed(0, input::Key::K))
        {
            const auto newControlKind = (m_cameraKind == CamControlKind::UseSceneObject ? CamControlKind::UseCameraManager : CamControlKind::UseSceneObject);
            setCamControlKind(newControlKind);
        }

        if (!imguiIo.WantCaptureMouse && isMouseButtonHold(0, MouseKey::Button0))
        {
            if (const float xr = getMouseAxisDelta(0, MouseKey::AxisX); xr != 0.f)
            {
                auto newRot = getControlledTransform().getRotation() * math::quat::rotationY(-xr * 2.f);
                getControlledTransform().setRotation(newRot);
            }
        }

        if (!m_omnilightComponent)
        {
            scene::OmnilightComponent& omnilight = this->getParentObject().addComponent<scene::OmnilightComponent>();
            omnilight.setIntensity(7.5);
            omnilight.setAttenuation(0);
            omnilight.setColor({1, 1, 0});
            omnilight.setRadius(15);
            omnilight.setShift({0, 0, 0});
            m_omnilightComponent = &omnilight;
        }

        if (m_omnilightComponent)
        {
            if (ownWindows)
            {
                ImGui::Begin("TestOmnilight");
                drawOmnilightSection(nullptr);
                ImGui::End();
            }
        }

        if (!m_spotlightComponent)
        {
            scene::SpotlightComponent& spotlight = this->getParentObject().addComponent<scene::SpotlightComponent>();
            spotlight.setIntensity(7.5);
            spotlight.setAttenuation(1.5);
            spotlight.setColor({1, 1, 0});
            spotlight.setRadius(15);
            spotlight.setAngle(std::numbers::pi_v<float> / 6.f);
            spotlight.setShift({0, 0, 0});
            m_spotlightComponent = &spotlight;
        }

        if (m_spotlightComponent)
        {
            if (ownWindows)
            {
                ImGui::Begin("TestSpotlight");
                drawSpotlightSection(nullptr);
                ImGui::End();
            }
            applyLights();
        }

    }

    void CameraControl::registerSections()
    {
        SettingsSections::add(this, "Camera", 50, [this](ISettingsItems& items) { drawCameraSection(&items); });
        SettingsSections::add(this, "Omnilight", 60, [this](ISettingsItems& items) { drawOmnilightSection(&items); });
        SettingsSections::add(this, "Spotlight", 70, [this](ISettingsItems& items) { drawSpotlightSection(&items); });
    }

    void CameraControl::drawCameraSection(ISettingsItems* items)
    {
        if (items == nullptr || items->item("Component name", "camera control"))
        {
            ImGui::Text("Component name: %s", reinterpret_cast<const char*>(m_name.c_str()));
        }
        if (items == nullptr || items->item("Camera keys", "wasd qe mouse k keys"))
        {
            ImGui::TextDisabled("W/A/S/D/Q/E - move, mouse drag - rotate, K - camera kind");
        }
    }

    void CameraControl::drawOmnilightSection(ISettingsItems* items)
    {
        auto show = [items](const char* label, const char* keywords = "omnilight light")
        {
            return items == nullptr || items->item(label, keywords);
        };
        if (show("Omnilight intensity")) ImGui::SliderFloat("Intencity", &m_omni.intensity, 0, 10);
        if (show("Omnilight radius")) ImGui::SliderFloat("Radius", &m_omni.radius, 0, 10);
        if (show("Omnilight attenuation")) ImGui::SliderFloat("Attenuation", &m_omni.attenuation, 0, 180);
        if (show("Omnilight shift")) ImGui::SliderFloat3("Shift", m_omni.shift, -3, 3);
        if (show("Omnilight debug draw")) ImGui::Checkbox("DrawDebug:", &m_omni.drawDebug);
        if (show("Omnilight color")) ImGui::ColorPicker3("LightColor", m_omni.color);
    }

    void CameraControl::drawSpotlightSection(ISettingsItems* items)
    {
        auto show = [items](const char* label, const char* keywords = "spotlight light")
        {
            return items == nullptr || items->item(label, keywords);
        };
        if (show("Spotlight intensity")) ImGui::SliderFloat("Intencity", &m_spot.intensity, 0, 10);
        if (show("Spotlight radius")) ImGui::SliderFloat("Radius", &m_spot.radius, 0, 10);
        if (show("Spotlight attenuation")) ImGui::SliderFloat("Attenuation", &m_spot.attenuation, 0, 180);
        if (show("Spotlight angle")) ImGui::SliderFloat("Angle", &m_spot.angle, 0, 180);
        if (show("Spotlight direction")) ImGui::SliderFloat3("Direction", m_spot.direction, -1, 1);
        if (show("Spotlight shift")) ImGui::SliderFloat3("Shift", m_spot.shift, -3, 3);
        if (show("Spotlight debug draw")) ImGui::Checkbox("DrawDebug:", &m_spot.drawDebug);
        if (show("Spotlight color")) ImGui::ColorPicker3("LightColor", m_spot.color);
    }

    void CameraControl::applyLights()
    {
        constexpr float toRadians = std::numbers::pi_v<float> / 180.f;
        if (m_omnilightComponent)
        {
            m_omnilightComponent->setIntensity(m_omni.intensity);
            m_omnilightComponent->setRadius(m_omni.radius);
            m_omnilightComponent->setAttenuation(m_omni.attenuation * toRadians);
            m_omnilightComponent->setShift(math::Vector3(m_omni.shift[0], m_omni.shift[1], m_omni.shift[2]));
            m_omnilightComponent->setDebugDraw(m_omni.drawDebug);
            m_omnilightComponent->setColor({m_omni.color[0], m_omni.color[1], m_omni.color[2]});
        }
        if (m_spotlightComponent)
        {
            m_spotlightComponent->setIntensity(m_spot.intensity);
            m_spotlightComponent->setRadius(m_spot.radius);
            m_spotlightComponent->setAttenuation(m_spot.attenuation * toRadians);
            m_spotlightComponent->setAngle(m_spot.angle * toRadians);
            const auto direction = math::Vector3(m_spot.direction[0], m_spot.direction[1], m_spot.direction[2]);
            if (!direction.similar(math::Vector3(0, 0, 0)))
            {
                m_spotlightComponent->setDirection(Vectormath::SSE::normalize(direction));
            }
            m_spotlightComponent->setShift(math::Vector3(m_spot.shift[0], m_spot.shift[1], m_spot.shift[2]));
            m_spotlightComponent->setDebugDraw(m_spot.drawDebug);
            m_spotlightComponent->setColor({m_spot.color[0], m_spot.color[1], m_spot.color[2]});
        }
    }

    void CameraControl::onComponentCreated()
    {
        NAU_LOG("Created ({})", m_name);
    }

    void CameraControl::onComponentActivated()
    {
        NAU_LOG("Component going to be activated");
        NAU_LOG("Component ready");

        getControlledTransform().setRotation(math::quat::identity());

        // NAU_CAMERA_POS="x,y,z" [NAU_CAMERA_YAW=<degrees>] puts the camera at a fixed pose at start, for repeatable
        // measurements (the default pose is wherever the camera manager starts). The camera looks along -Z with no yaw;
        // W moves it forward. Example for the scored loaf of sceneBase (world bounds x -5.5..-0.5, y -2.7..-1.1,
        // z 1.9..4.1): NAU_CAMERA_POS="-3,-1.9,10".
        if (const char* pose = std::getenv("NAU_CAMERA_POS"); pose != nullptr)
        {
            float x = 0.0f, y = 0.0f, z = 0.0f;
            if (std::sscanf(pose, "%f,%f,%f", &x, &y, &z) == 3)
            {
                auto& control = getControlledTransform();
                control.setTranslation(math::vec3(x, y, z));
                if (const char* yaw = std::getenv("NAU_CAMERA_YAW"); yaw != nullptr)
                {
                    control.setRotation(math::quat::rotationY(std::strtof(yaw, nullptr) * 3.14159265f / 180.0f));
                }
                NAU_LOG_INFO("camera: start pose from NAU_CAMERA_POS = ({}, {}, {})", x, y, z);
            }
            else
            {
                NAU_LOG_WARNING("camera: NAU_CAMERA_POS='{}' is not 'x,y,z', ignored", pose);
            }
        }
    }

    void CameraControl::doStep(const math::vec3& offset)
    {
        auto& control = getControlledTransform();

        const math::vec3 vec = math::mat3::rotation(control.getRotation()) * offset;
        control.setTranslation(control.getTranslation() + vec);
        //this->getParentObject().setTranslation(control.getTranslation());
    }

    scene::TransformControl& CameraControl::getControlledTransform()
    {
        if (m_cameraKind == CamControlKind::UseSceneObject)
        {
            return getParentObject();
        }

        return getDetachedCamera();
    }

}  // namespace nau::sample