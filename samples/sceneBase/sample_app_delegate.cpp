// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.

#include "nau/samples/sample_app_delegate.h"

#include "./sample_components/asset_reloader.h"
#if defined(NAU_ENABLE_MGPU)
    #include "./sample_components/mgpu_toggle.h"
#endif
#include "./sample_components/scene_reloader.h"
#include "./sample_components/window_maker.h"
#include "./texture_import_settings.h"
#include "nau/app/application_delegate.h"
#include "nau/app/global_properties.h"
#include "nau/graphics/core_graphics.h"
#include "nau/input.h"
#include "nau/platform/windows/app/window_message_handler.h"
#include "nau/render/render_window.h"
#include "nau/samples/components/camera_control.h"
#include "nau/samples/components/rotator.h"
#include "nau/scene/internal/scene_listener.h"
#include "nau/scene/internal/scene_manager_internal.h"
#include "nau/utils/functor.h"

namespace nau::sample
{
    namespace
    {
        class AmbientOcclusionSampleInput final : public IWindowMessageHandler,
                                                  public IRttiObject
        {
            NAU_RTTI_CLASS(nau::sample::AmbientOcclusionSampleInput, IWindowMessageHandler, IRttiObject)

        public:
            AmbientOcclusionSampleInput() = default;
            AmbientOcclusionSampleInput(const AmbientOcclusionSampleInput&) = delete;
            AmbientOcclusionSampleInput(AmbientOcclusionSampleInput&&) = delete;
            AmbientOcclusionSampleInput& operator=(const AmbientOcclusionSampleInput&) = delete;
            AmbientOcclusionSampleInput& operator=(AmbientOcclusionSampleInput&&) = delete;
            ~AmbientOcclusionSampleInput() = default;

            bool handleMessage(HWND hwnd, UINT message, WPARAM wParam, LPARAM) override
            {
                if (message != WM_KEYUP || (wParam != VK_F7 && wParam != VK_F8))
                {
                    return false;
                }
                ICoreGraphics* const graphics = getServiceProvider().find<ICoreGraphics>();
                const render::IRenderWindow::Ptr window = graphics ? graphics->getDefaultRenderWindow().lock() : nullptr;
                if (!window || window->getHwnd() != hwnd)
                {
                    return false;
                }
                if (wParam == VK_F8)
                {
#if defined(NAU_ENABLE_MGPU)
                    GlobalProperties& properties = getServiceProvider().get<GlobalProperties>();
                    const bool enabled = properties.getValue<bool>("render/ssao/mgpu").value_or(false);
                    return static_cast<bool>(properties.setValue("render/ssao/mgpu", !enabled));
#else
                    return false;
#endif
                }
                const uint32_t mode = static_cast<uint32_t>(window->getAmbientOcclusionMode());
                window->setAmbientOcclusionMode(static_cast<render::AmbientOcclusionMode>((mode + 1u) % 3u));
                return true;
            }
        };
    }  // namespace

    class DemoSceneListener final : public scene::ISceneListener
    {
    public:
        DemoSceneListener() = default;

    private:
        void onSceneBegin() override
        {
        }

        void onSceneEnd() override
        {
        }

        void onAfterActivatingObjects(eastl::span<const scene::SceneObject*> objects) override
        {
        }

        void onBeforeDeletingObjects(eastl::span<const scene::SceneObject*> objects) override
        {
        }

        void onAfterActivatingComponents(eastl::span<const scene::Component*> components) override
        {
        }

        void onBeforeDeletingComponents(eastl::span<const scene::Component*> components) override
        {
        }

        void onComponentsChange(eastl::span<const scene::Component*> components) override
        {
        }
    };

    class MySampleDelegate final : public SampleAppDelegate
    {
    public:
        MySampleDelegate(Functor<async::Task<>()>&& startup) :
            SampleAppDelegate("sceneBase"),
            m_startup(std::move(startup))
        {
        }

    private:
        Result<> initializeServices() override
        {
            if (getServiceProvider().get<GlobalProperties>().getValue<bool>("render/ssao/enabled").value_or(false))
            {
                getServiceProvider().addService<AmbientOcclusionSampleInput>();
            }
            getServiceProvider().addService<TextureImportSettingsProvider>();
            getServiceProvider().addClass<nau::sample::CameraControl>();
            getServiceProvider().addClass<nau::sample::MyRotator>();
            getServiceProvider().addClass<nau::sample::AssetReloader>();
            getServiceProvider().addClass<nau::sample::SceneReloader>();
            getServiceProvider().addClass<nau::sample::WindowMaker>();
#if defined(NAU_ENABLE_MGPU)
            MgpuToggle::installRenderStage();
            getServiceProvider().addClass<MgpuToggle>();
#endif

            return ResultSuccess;
        }

        async::Task<> startupApplication() override
        {
            return m_startup();
        }

        Functor<async::Task<>()> m_startup;

        scene::SceneListenerRegistration m_sceneListenerReg;
        DemoSceneListener m_sceneListener;
    };

    ApplicationDelegate::Ptr createSampleAppDelegate(Functor<async::Task<>()>&& startup)
    {
        return eastl::make_unique<MySampleDelegate>(std::move(startup));
    }

}  // namespace nau::sample
