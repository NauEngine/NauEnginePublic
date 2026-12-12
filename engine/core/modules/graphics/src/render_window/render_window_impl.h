// Copyright 2024 N-GINN LLC. All rights reserved.
// Use of this source code is governed by a BSD-3 Clause license that can be found in the LICENSE file.


#pragma once

#include "graphics_nodes.h"
#include "graphics_scene.h"
#include "nau/async/work_queue.h"
#include "nau/math/dag_color.h"
#include "nau/render/deferredRenderer.h"
#include "nau/render/environmentRenderer.h"
#include "nau/render/render_window.h"
#include "render/daBfg/bfg.h"

#if defined(NAU_ENABLE_MGPU)
    #include <chrono>

    #include "nau/3d/dag_resPtr.h"
    #include "nau/mgpu/bridge/mgpu_bridge.h"
#endif

namespace nau
{
    class GraphicsImpl;
}

namespace nau::render
{
    class RenderWindowImpl : public IRenderWindow
    {
        NAU_CLASS(nau::render::RenderWindowImpl, rtti::RCPolicy::Concurrent, IRenderWindow);

    public:
        void setWorld(nau::Uid world) override;
        nau::Uid getWorld() override;

        async::Task<> requestViewportResize(int32_t width, int32_t height) override;
        async::Task<> requestViewportResizeImmediate(int32_t width, int32_t height) override;
        void getViewportSize(int32_t& width, int32_t& height) override;

        virtual void * getHwnd() const override;
        eastl::string_view getName() const override;

        virtual void initialize(eastl::string_view name, SWAPID swapchain, void* hwnd) override;
        
        virtual SWAPID getSwapchain() const override;
        void setCameraPreview(std::optional<CameraPreview> preview) override;

        void setDrawViewportGrid(bool isDrawGrid) override;
        bool getDrawViewportGrid() override;

    public:
        void setWorkQueue(WorkQueue::Ptr workQueue);

        int32_t getMainCameraIndex() override;
        void setMainCameraIndex(int32_t ind) override;

        async::Task<> createRenderGraph();

        void render();

        virtual async::Task<nau::Uid> requestUidByCoords(int32_t viewportX, int32_t viewportY) override;

        void setOutlineWidth(float newWidth) override;
        void setOutlineColor(const math::Color4&) override;

        virtual async::Task<> enableRenderStages(::nau::TypedFlag<NauRenderStage> stages) override;
        virtual async::Task<> disableRenderStages(::nau::TypedFlag<NauRenderStage> stages) override;

        void setRenderScene(eastl::shared_ptr<GraphicsScene> gScene);

    private:
        void createOutlineNodes();

        /**
         * @brief Registers the node of the Mgpu transfer bridge.
         *
         * Registers nothing when the engine is built without NAU_ENABLE_MGPU.
         */
        void createMgpuNodes();

        void queueViewportResize(int32_t width, int32_t height, int framesToWait);
        void resizeResolutions();

    private:
        void setName(eastl::string_view name);
        void setRenderTarget();
        math::Matrix4 getMainCameraProjection();

        struct GraphNodes
        {
            eastl::vector<dabfg::NodeHandle> m_frameGraphNodes;

            bool m_isEnabled = true;

            void resetState();

            void setEnabled(bool enabled);
            void disableNodesWeak();
            void addNode(dabfg::NodeHandle&&);
        };

        struct ScenePass : nau::csm::ICascadeShadowsClient
        {
            eastl::string suffix;
            eastl::string resolution;
            GraphicsScene* scene = nullptr;
            GraphicsSceneView view;
            eastl::span<const Uid> excludedComponents;
            eastl::unique_ptr<DeferredRenderTarget> gBuffer;
            eastl::unique_ptr<nau::csm::CascadeShadows> shadows;

            eastl::string name(const char* base) const;
            void initialize(MaterialAssetView::Ptr resolveMaterial, int width, int height);
            void renderDepth(BaseTexture* uidTarget);
            void renderCascadeShadowDepth(int cascade, const math::Vector2&) override;
            void getCascadeShadowAnchorPoint(float, math::Vector3& anchor) override;
            void getCascadeShadowSparseUpdateParams(int, const math::NauFrustum&, float& dist, int& frame) override;
        };

        void createGBufferNodes(ScenePass& pass, GraphNodes& nodes);
        void createEnvironmentNode();
        void createSkyboxNode(ScenePass& pass, GraphNodes& nodes);
        bool preparePreview(const CameraPreview& preview);
        void createPreviewGraph(int width, int height);
        void tonemap(BaseTexture* source);

        async::Task<> setEnabledRenderStages(::nau::TypedFlag<NauRenderStage> stages, bool enabled);

        GraphNodes m_gBufferNodes;
        GraphNodes m_outlineNodes;
        GraphNodes m_environmentNodes;
        GraphNodes m_nauGuiNodes;
        GraphNodes m_postFxNodes;
        GraphNodes m_uidNodes;
        GraphNodes m_debugNodes;

        GraphNodes m_previewNodes;

#if defined(NAU_ENABLE_MGPU)
        /**
         * @brief State of the Mgpu transfer path of the window.
         *
         * The secondary adapter draws an image in parallel with the frame of the engine. The bridge brings the image
         * to the adapter of the engine, where it is written into a texture. On screen the scene and the image take
         * turns, MGPU_ALTERNATE_PERIOD_FRAMES frames each. With one adapter, or while the path is switched off
         * with nau::mgpu::bridge::setEnabled, only the scene is shown.
         */
        struct MgpuTransferState
        {
            bool initAttempted = false;  ///< The bridge is initialized once per switching on, a failure is not retried every frame.
            bool hasImage = false;       ///< targetTexture holds at least one image of the secondary adapter.
            uint32_t frameCounter = 0;
            uint64_t reportedFailures = 0;
            uint32_t imagesSinceReport = 0;
            float imagesPerSecond = 0;
            std::chrono::steady_clock::time_point lastReport;
            nau::mgpu::bridge::TransferBridge bridge;
            TexPtr stagingTexture;  ///< System memory copy of the received image.
            TexPtr targetTexture;   ///< Texture that receives the image from the staging texture.
        };

        /// Number of scene frames that is followed by the same number of frames with the image of the secondary adapter.
        static constexpr uint32_t MGPU_ALTERNATE_PERIOD_FRAMES = 30;
        /// Period of the log line and of the status update for the user interface.
        static constexpr float MGPU_REPORT_PERIOD_SECONDS = 2.0f;

        void updateMgpuTransfer();
        void releaseMgpuTransfer();
        void uploadMgpuImage();
        void publishMgpuStatus() const;

        MgpuTransferState m_mgpuTransfer;

        // The node does not belong to a render stage, so disabling a stage does not remove it.
        // Declared after m_mgpuTransfer, so it is unregistered first.
        dabfg::NodeHandle m_mgpuNode;
#endif

        eastl::map<NauRenderStage, GraphNodes&> m_graphStages = {
            {    NauRenderStage::GBufferStage,     m_gBufferNodes},
            {    NauRenderStage::OutlineStage,     m_outlineNodes},
            {NauRenderStage::EnvironmentStage, m_environmentNodes},
            {     NauRenderStage::NauGUIStage,      m_nauGuiNodes},
            {     NauRenderStage::PostFXStage,      m_postFxNodes},
            {        NauRenderStage::UIDStage,         m_uidNodes},
            {      NauRenderStage::DebugStage,       m_debugNodes}
        };

        std::optional<int32_t> m_activeCamera;

        nau::Uid m_world = nau::NullUid;
        eastl::shared_ptr<GraphicsScene> m_graphicsScene = nullptr;

        eastl::unique_ptr<render::PostFxRenderer> m_postFXRenderer;
        eastl::unique_ptr<render::EnvironmentRenderer> m_environmentRenderer;

        void* m_windowHandle;
        SWAPID m_swapchain;

        eastl::string m_name;
        eastl::string m_resolutionName;
        eastl::string m_displayName;
        WeakPtr<async::Executor> m_preRenderWorkQueueRef;

        ScenePass m_mainPass;
        math::Matrix4 m_mainCameraProjection = math::Matrix4::identity();
        ScenePass m_previewPass;
        MaterialAssetView::Ptr m_resolveMaterial;
        eastl::shared_ptr<const CameraPreview> m_requestedPreview;
        eastl::shared_ptr<const CameraPreview> m_framePreview;

        nau::threading::SpinLock m_readWriteMutex;
        nau::threading::SpinLock m_resizeMutex;

        struct VieportObjectRequest
        {
            int32_t viewportX;
            int32_t viewportY;
            nau::async::TaskSource<nau::Uid> promise;
        };

        struct PixelData
        {
            nau::Uid uid;
            float depth;
        };

        eastl::vector<VieportObjectRequest> m_viewportRequests;
        MaterialAssetView::Ptr m_pixelDataExtractionMaterial;

        MaterialAssetView::Ptr m_gridMaterial;
        bool m_drawViewportGrid = false;

        std::atomic<float> m_outlineWidth;
        std::atomic<math::Color4> m_outlineColor;
        eastl::unique_ptr<render::PostFxRenderer> m_outlineRenderer;

        int32_t m_width = 0;
        int32_t m_height = 0;
        int32_t m_pendingWidth = 0;
        int32_t m_pendingHeight = 0;

        static constexpr int REQUEST_RESIZE = 5; // Wait 5 frames before actual
        static constexpr int PERFORM_RESIZE = 0;
        static constexpr int NO_RESIZE_REQUESTED = -1;

        // Frame count before resize will be done.
        // Resets each time when resize requested.
        int m_resizeFrameCounter = NO_RESIZE_REQUESTED;

        friend class nau::GraphicsImpl;
    };

}  // namespace nau::render
