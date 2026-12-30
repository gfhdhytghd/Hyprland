#include <Compositor.hpp>
#include <animation/AnimationManager.hpp>
#include <config/ConfigValue.hpp>
#include <config/lua/ConfigManager.hpp>
#include <config/lua/types/LuaConfigValue.hpp>
#include <config/shared/animation/AnimationTree.hpp>
#include <config/shared/complex/ComplexDataTypes.hpp>
#include <config/shared/inotify/ConfigWatcher.hpp>
#include <desktop/rule/windowRule/WindowRuleApplicator.hpp>
#include <desktop/view/window/WaylandBackend.hpp>
#include <desktop/view/window/Window.hpp>
#include <desktop/view/window/WindowPresentation.hpp>
#include <desktop/view/Group.hpp>
#include <desktop/state/WindowState.hpp>
#include <desktop/state/WindowFadeout.hpp>
#include <desktop/state/FadingOutState.hpp>
#include <layout/algorithm/Algorithm.hpp>
#include <layout/algorithm/FloatingAlgorithm.hpp>
#include <layout/algorithm/TiledAlgorithm.hpp>
#include <layout/algorithm/tiled/scrolling/ScrollingAlgorithm.hpp>
#include <layout/LayoutManager.hpp>
#include <layout/space/Space.hpp>
#include <layout/target/WindowGeometry.hpp>
#include <layout/target/WindowGroupTarget.hpp>
#include <layout/target/WindowTarget.hpp>
#include <pointer/PointerManager.hpp>
#include <protocols/FractionalScale.hpp>
#include <fullscreen/FullscreenController.hpp>
#include <fullscreen/handler/FullscreenHandler.hpp>
#include <animation/WorkspaceAnimationController.hpp>
#include <event/EventBus.hpp>
#include <eventLoop/EventLoopManager.hpp>
#include <output/Monitor.hpp>
#include <output/MonitorWindowTransaction.hpp>
#include <protocols/PresentationTime.hpp>
#include <protocols/XDGShell.hpp>
#include <protocols/core/Compositor.hpp>
#include <protocols/core/Subcompositor.hpp>
#include <protocols/ColorManagement.hpp>
#include <config/shared/monitor/MonitorRule.hpp>
#include <errorOverlay/Overlay.hpp>
#include <notification/NotificationOverlay.hpp>
#include <pointer/PointerManager.hpp>
#include <screenshare/ScreenshareManager.hpp>
#include <helpers/cm/OutputEncoding.hpp>
#include <output/MonitorColorController.hpp>
#include <render/ElementRenderer.hpp>
#include <render/Framebuffer.hpp>
#include <render/Renderer.hpp>
#include <render/SyncFDManager.hpp>
#include <render/decorations/BorderGeometry.hpp>
#include <render/decorations/DecorationPositioner.hpp>
#include <state/MonitorState.hpp>
#include <ipc/s2/S2.hpp>
#include <render/WindowRenderPresentation.hpp>
#include <render/pass/SurfacePassElement.hpp>
#include <workspace/HLWorkspace.hpp>
#include <workspace/RegularWorkspace.hpp>

#include <gtest/gtest.h>
#include <hyprutils/utils/ScopeGuard.hpp>
#include <lcms2.h>

#include <algorithm>
#include <filesystem>
#include <array>
#include <cstdlib>
#include <memory>
#include <sys/socket.h>
#include <utility>

extern "C" {
#include <lauxlib.h>
}

using namespace Desktop::View;
using namespace std::chrono_literals;

class CTransactionTestWorkspace : public Workspace::CHLWorkspace {
  public:
    explicit CTransactionTestWorkspace(PHLMONITOR monitor) : CHLWorkspace(Workspace::SWorkspaceNumberedID{1}, monitor, "transaction", "1", Workspace::eWorkspaceType::NORMAL) {
        ;
    }
};

class CTransactionTestOutput : public Aquamarine::IOutput {
  public:
    bool commit() override {
        ADD_FAILURE() << "Unexpected output commit";
        return false;
    }
    bool test() override {
        ADD_FAILURE() << "Unexpected output test";
        return false;
    }
    SP<Aquamarine::IBackendImplementation> getBackend() override {
        return nullptr;
    }
    std::vector<SDRMFormat> getRenderFormats() override {
        return {};
    }
    bool pendingPageFlip() override {
        return false;
    }
    bool pendingIdleFrame() override {
        return false;
    }
};

// Geometry application uses the real damage/decorations paths, but never draws.
class CTransactionTestRenderer : public Render::IHyprRenderer {
  public:
    eType type() override {
        return RT_GL;
    }
    Render::SRenderResult endRender(const std::function<void()>&) override {
        ADD_FAILURE() << "Unexpected rendering";
        return {};
    }
    void submitImplicitSync() override {
        ;
    }
    UP<Render::ISyncFDManager> createSyncFDManager() override {
        return nullptr;
    }
    WP<Render::IElementRenderer> elementRenderer() override {
        return nullptr;
    }
    SP<Render::ITexture> createStencilTexture(int, int) override {
        return nullptr;
    }
    SP<Render::ITexture> createTexture(bool) override {
        return nullptr;
    }
    SP<Render::ITexture> createTexture(uint32_t, uint8_t*, uint32_t, const Vector2D&, bool, bool) override {
        return nullptr;
    }
    SP<Render::ITexture> createTexture(const Aquamarine::SDMABUFAttrs&, bool, const NColorManagement::SColorRepresentation&) override {
        return nullptr;
    }
    SP<Render::ITexture> createTexture(int, int, unsigned char*) override {
        return nullptr;
    }
    SP<Render::ITexture> createTexture(cairo_surface_t*) override {
        return nullptr;
    }
    SP<Render::ITexture> createTexture(std::span<const float>, size_t) override {
        return nullptr;
    }
    bool explicitSyncSupported() override {
        return false;
    }
    bool fp16Supported() override {
        return false;
    }
    std::vector<SDRMFormat> getDRMFormats() override {
        return {};
    }
    std::vector<uint64_t> getDRMFormatModifiers(DRMFormat) override {
        return {};
    }
    SP<Render::IFramebuffer> createFB(const std::string&) override;

    bool                     m_observeSnapshotAllocations = false;
    size_t                   m_snapshotAllocationAttempts = 0;

    void                     disableScissor() override {
        ;
    }
    void blend(bool) override {
        ;
    }
    void drawShadow(Render::CRenderContext&, const CBox&, Math::SCornerRadii, float, int, const Config::CGradientValueData&, float,
                    const Render::SWindowRenderPresentation&) override {
        ADD_FAILURE() << "Unexpected shadow draw";
    }
    void drawShadow(Render::CRenderContext&, const CBox&, Math::SCornerRadii, float, int, const Config::CGradientValueData&, const Config::CGradientValueData&, float, float,
                    const Render::SWindowRenderPresentation&) override {
        ADD_FAILURE() << "Unexpected shadow draw";
    }
    void drawGlow(Render::CRenderContext&, const CBox&, Math::SCornerRadii, float, int, const Config::CGradientValueData&, float) override {
        ADD_FAILURE() << "Unexpected glow draw";
    }
    void drawGlow(Render::CRenderContext&, const CBox&, Math::SCornerRadii, float, int, const Config::CGradientValueData&, const Config::CGradientValueData&, float,
                  float) override {
        ADD_FAILURE() << "Unexpected glow draw";
    }
    void setViewport(int, int, int, int) override {
        ;
    }
    SP<Render::IFramebuffer> blurFramebuffer(Render::CRenderContext&, SP<Render::IFramebuffer>, float, const CRegion&, const Render::SBlurContext&) override {
        ADD_FAILURE() << "Unexpected blur";
        return nullptr;
    }
    void refreshBlurProvider() override {
        ;
    }
    void expandBlurDamage(CRegion&, float) const override {
        ;
    }
    bool blurProviderIsAnimated(Render::CRenderContext&) const override {
        return false;
    }
    bool blurProviderRequiresLiveBlur() const override {
        return false;
    }
    bool reloadShaders(const std::string&) override {
        return false;
    }

  private:
    void renderOffToMain(Render::CRenderContext&, SP<Render::IFramebuffer>) override {
        ADD_FAILURE() << "Unexpected rendering";
    }
    SP<Render::IRenderbuffer> getOrCreateRenderbufferInternal(SP<Aquamarine::IBuffer>, uint32_t) override {
        ADD_FAILURE() << "Unexpected renderbuffer allocation";
        return nullptr;
    }
};

class CTransactionTestTexture : public Render::ITexture {
  public:
    explicit CTransactionTestTexture(const Vector2D& size) {
        m_size = size;
    }
    bool ok() override {
        return true;
    }
    void setTexParameter(GLenum, GLint) override {
        ADD_FAILURE() << "Unexpected texture operation";
    }
    void allocate(const Vector2D&, uint32_t) override {
        ADD_FAILURE() << "Unexpected texture allocation";
    }
    void update(uint32_t, uint8_t*, uint32_t, const CRegion&) override {
        ADD_FAILURE() << "Unexpected texture upload";
    }
};

class CTransactionTestBuffer : public IHLBuffer {
  public:
    void sendRelease() override {
        ;
    }
    Aquamarine::eBufferCapability caps() override {
        return Aquamarine::BUFFER_CAPABILITY_NONE;
    }
    Aquamarine::eBufferType type() override {
        return Aquamarine::BUFFER_TYPE_SHM;
    }
    void update(const CRegion&) override {
        ADD_FAILURE() << "Unexpected buffer upload";
    }
    bool isSynchronous() override {
        return true;
    }
    bool good() override {
        return true;
    }
};

class CTransactionTestFramebuffer : public Render::IFramebuffer {
  public:
    explicit CTransactionTestFramebuffer(bool allowAllocationFailure = false) : m_allowAllocationFailure(allowAllocationFailure) {
        ;
    }

    void release() override {
        ;
    }
    bool readPixels(CHLBufferReference, uint32_t, uint32_t, uint32_t, uint32_t) override {
        ADD_FAILURE() << "Unexpected snapshot readback";
        return false;
    }
    void bind() override {
        ADD_FAILURE() << "Unexpected snapshot bind";
    }
    void addStencil(SP<Render::ITexture>) override {
        ADD_FAILURE() << "Unexpected stencil allocation";
    }

  private:
    bool internalAlloc(int, int, DRMFormat) override {
        if (!m_allowAllocationFailure)
            ADD_FAILURE() << "Unexpected snapshot allocation";
        return false;
    }

    bool m_allowAllocationFailure = false;
};

SP<Render::IFramebuffer> CTransactionTestRenderer::createFB(const std::string&) {
    if (!m_observeSnapshotAllocations) {
        ADD_FAILURE() << "Unexpected framebuffer allocation";
        return nullptr;
    }

    ++m_snapshotAllocationAttempts;
    return makeShared<CTransactionTestFramebuffer>(true);
}

class CMonitorWindowTransactionTest : public ::testing::Test {
  protected:
    void SetUp() override {
        m_previousCompositor         = std::move(Core::compositor());
        m_previousEventLoop          = std::move(EventLoop::mgr());
        m_previousRenderer           = std::move(Render::renderer());
        m_previousMonitors           = std::move(State::monitorState());
        m_previousWindows            = std::move(Desktop::windowState());
        m_previousFadeouts           = std::move(Desktop::fadingOutState());
        m_previousBus                = std::move(Event::bus());
        m_previousWatcher            = std::move(Config::watcher());
        m_previousConfig             = std::move(Config::mgr());
        m_previousAnimations         = std::move(Animation::mgr());
        m_previousTree               = std::move(Config::animationTree());
        m_previousPositioner         = std::move(Render::decorationPositioner());
        m_previousCompositorProtocol = std::move(PROTO::compositor);
        m_previousPresentation       = std::move(PROTO::presentation);
        m_previousXDG                = std::move(PROTO::xdgShell);
        m_previousLayout             = std::move(Layout::mgr());

        Event::bus()              = makeUnique<Event::CEventBus>();
        Desktop::windowState()    = makeUnique<Desktop::CWindowState>();
        Desktop::fadingOutState() = makeUnique<Desktop::CFadingOutState>();
        State::monitorState()     = makeUnique<State::CMonitorStateTracker>();
        Core::compositor()        = makeUnique<Core::CCompositor>(true);
        Config::watcher()         = makeUnique<Config::CConfigWatcher>();
        Config::mgr()             = makeUnique<Config::Lua::CConfigManager>();
        CConfigValueBase::flushCaches();
        *CConfigValue<Config::INTEGER>("misc:transaction_timeout").ptr() = 50;
        // Create animations before the event loop so timer expiry cannot tick them.
        Animation::mgr()               = makeUnique<Animation::CHyprAnimationManager>();
        Config::animationTree()        = makeUnique<Config::CAnimationTreeController>();
        Render::decorationPositioner() = makeUnique<Render::CDecorationPositioner>();
        Layout::mgr()                  = makeUnique<Layout::CLayoutManager>();

        m_display.reset(wl_display_create());
        ASSERT_TRUE(m_display);
        Core::compositor()->m_wlDisplay    = m_display.get();
        Core::compositor()->m_wlEventLoop  = wl_display_get_event_loop(m_display.get());
        Core::compositor()->m_drm.fd       = -1;
        Core::compositor()->m_instancePath = std::string(128, 'x');
        m_previousSocket2                  = std::move(IPC::Socket2::sock());
        IPC::Socket2::sock()               = makeUnique<IPC::Socket2::CSocket2>();
        Aquamarine::SBackendImplementationOptions backend;
        backend.backendType             = Aquamarine::AQ_BACKEND_NULL;
        Core::compositor()->m_aqBackend = Aquamarine::CBackend::create({backend}, Aquamarine::SBackendOptions{});
        ASSERT_TRUE(Core::compositor()->m_aqBackend);
        Core::compositor()->m_sessionActive = false;
        EventLoop::mgr()                    = makeUnique<EventLoop::CEventLoopManager>(m_display.get(), Core::compositor()->m_wlEventLoop);
        Render::renderer()                  = makeUnique<CTransactionTestRenderer>();

        std::array<int, 2> sockets{-1, -1};
        ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets.data()), 0);
        Hyprutils::OS::CFileDescriptor serverSocket{sockets[0]};
        m_socket = Hyprutils::OS::CFileDescriptor{sockets[1]};
        m_client = wl_client_create(m_display.get(), serverSocket.get());
        ASSERT_NE(m_client, nullptr);
        serverSocket.take();
        PROTO::compositor   = makeUnique<CWLCompositorProtocol>(&wl_compositor_interface, 6, "transaction-compositor-test");
        PROTO::presentation = makeUnique<CPresentationProtocol>(&wp_presentation_interface, 2, "transaction-presentation-test");
        PROTO::xdgShell     = makeUnique<CXDGShellProtocol>(&xdg_wm_base_interface, 6, "transaction-xdg-test");
        m_monitor           = makeMonitor();
    }

    void TearDown() override {
        Desktop::fadingOutState()->clear();
        Desktop::windowState()->clear();
        m_monitor.reset();
        if (m_display)
            wl_display_destroy_clients(m_display.get());
        m_subsurfaces.clear();
        m_clients.clear();
        IPC::Socket2::sock()           = std::move(m_previousSocket2);
        PROTO::xdgShell                = std::move(m_previousXDG);
        PROTO::presentation            = std::move(m_previousPresentation);
        PROTO::compositor              = std::move(m_previousCompositorProtocol);
        Render::renderer()             = std::move(m_previousRenderer);
        Render::decorationPositioner() = std::move(m_previousPositioner);
        State::monitorState()          = std::move(m_previousMonitors);
        Animation::mgr()               = std::move(m_previousAnimations);
        Config::animationTree()        = std::move(m_previousTree);
        Config::mgr()                  = std::move(m_previousConfig);
        Config::watcher()              = std::move(m_previousWatcher);
        if (Config::mgr())
            CConfigValueBase::flushCaches();
        EventLoop::mgr()          = std::move(m_previousEventLoop);
        Core::compositor()        = std::move(m_previousCompositor);
        Event::bus()              = std::move(m_previousBus);
        Desktop::windowState()    = std::move(m_previousWindows);
        Desktop::fadingOutState() = std::move(m_previousFadeouts);
        Layout::mgr()             = std::move(m_previousLayout);
    }

    PHLMONITOR makeMonitor() {
        auto monitor                 = makeShared<Monitor::CMonitor>(makeShared<CTransactionTestOutput>());
        monitor->m_self              = monitor;
        monitor->m_windowTransaction = makeUnique<Monitor::CMonitorWindowTransaction>(monitor);
        return monitor;
    }

    PHLWINDOW makeWindow(const CBox& box = {10, 20, 100, 80}, bool registered = false) {
        auto surface            = makeShared<CWLSurfaceResource>(makeShared<CWlSurface>(m_client, 6, m_nextID++));
        surface->m_self         = surface;
        auto xdg                = makeShared<CXDGSurfaceResource>(makeShared<CXdgSurface>(m_client, 6, m_nextID++), nullptr, surface);
        xdg->m_self             = xdg;
        xdg->m_current.geometry = {{}, box.size()};
        auto window             = CWindow::create(makeUnique<CWaylandBackend>(xdg));
        if (!registered)
            Desktop::windowState()->removeSafe(window);
        window->m_monitor = m_monitor;
        window->positionAnimation()->setValueAndWarp(box.pos());
        window->sizeAnimation()->setValueAndWarp(box.size());
        window->m_isMapped = true;
        // Exercise the real backend's committed geometry without full window-map,
        // layout, focus, and input handling. Commit delivery goes to the coordinator.
        window->m_backendListeners.geometryChanged.reset();
        window->m_backendListeners.commit.reset();
        m_clients.push_back({surface, xdg});
        return window;
    }

    PHLWORKSPACE makeWorkspace(bool visible, PHLMONITOR monitor = nullptr) {
        auto workspace    = makeShared<CTransactionTestWorkspace>(monitor ? monitor : m_monitor);
        workspace->m_self = workspace;
        workspace->setVisible(visible);
        Animation::mgr()->createAnimation(Vector2D{}, workspace->m_renderOffset, Config::animationTree()->getAnimationPropertyConfig("workspacesIn"), workspace, AVARDAMAGE_ENTIRE);
        Animation::mgr()->createAnimation(1.F, workspace->m_alpha, Config::animationTree()->getAnimationPropertyConfig("workspacesIn"), workspace, AVARDAMAGE_ENTIRE);
        return workspace;
    }

    void stageWorkspace(PHLWINDOW window, PHLWORKSPACE workspace) {
        window->m_monitor->m_enabled = true;
        window->presentation().stageWorkspace();
        window->m_workspace = workspace;
        window->m_monitor   = workspace->m_monitor;
    }

    void commit(PHLWINDOW window, const Vector2D& geometry, const Vector2D& acknowledged, bool newBuffer = true, bool withBuffer = true, bool withTexture = true,
                std::optional<CBox> windowGeometry = std::nullopt) {
        const auto surface = window->backend().surface();
        ASSERT_TRUE(surface);
        const auto client = std::ranges::find_if(m_clients, [&](const auto& client) { return client.surface == surface; });
        ASSERT_NE(client, m_clients.end());
        auto buffer                            = makeShared<CTransactionTestBuffer>();
        buffer->size                           = geometry;
        buffer->m_texture                      = withTexture ? makeShared<CTransactionTestTexture>(geometry) : nullptr;
        surface->m_current.buffer              = withBuffer ? CHLBufferReference(buffer) : CHLBufferReference{};
        surface->m_current.texture             = buffer->m_texture;
        surface->m_current.size                = geometry;
        surface->m_current.bufferSize          = geometry;
        surface->m_current.ackedSize           = acknowledged;
        surface->m_current.updated.bits.buffer = newBuffer;
        client->xdg->m_current.geometry        = windowGeometry.value_or(CBox{{}, geometry});
        client->xdg->m_events.commit.emit();
        window->m_monitor->m_windowTransaction->onWindowCommit(window);
    }

    CBox appliedGoal(PHLWINDOW window) {
        return window->CGeometricMovableAnimated::geometricBox(IGeometric::GEOMETRIC_GOAL);
    }

    bool pending(PHLWINDOW window) {
        return window->m_pendingGeometry.has_value();
    }

    bool ownedBy(PHLWINDOW window, PHLMONITOR monitor) {
        return window->m_geometryTransaction.get() == monitor->m_windowTransaction.get();
    }

    void stageDrag(SP<Layout::ITarget> target) {
        // Exercise the real release boundary without pointer input, hit testing, or layout setup.
        // The default invalid mode skips the input-specific drop hooks.
        Layout::mgr()->dragController()->m_target = target;
    }

    SP<CGroup> makeDragGroup(PHLWINDOW first, PHLWINDOW second) {
        *CConfigValue<Config::BOOL>("group:groupbar:enabled").ptr() = false;
        // A temporary space lets the public group constructor swap its target without a layout.
        const auto workspace = Workspace::CRegularWorkspace::create(Workspace::SWorkspaceNumberedID{9}, m_monitor, "transaction");
        workspace->space()->setAlgorithmProvider(nullptr);
        first->windowTarget()->setSpaceGhost(workspace->space());
        auto group = CGroup::create({first, second});
        for (const auto& window : {first, second}) {
            window->windowTarget()->setSpaceGhost(nullptr);
        }
        group->target()->setSpaceGhost(nullptr);
        return group;
    }

    void unmap(PHLWINDOW window) {
        window->m_isMapped = false;
    }

    SP<Desktop::CWindowFadeout> closeSnapshot(PHLWINDOW window) {
        unmap(window);
        auto fadeout = Desktop::CWindowFadeout::create(window, makeShared<CTransactionTestFramebuffer>(), 1.F);
        Desktop::fadingOutState()->add(fadeout);
        return fadeout;
    }

    void prepareNullBufferUnmap(PHLWINDOW window) {
        // Exercise the actual surface/XDG/backend ordering without desktop focus
        // and layout teardown, which the remaining transaction tests drive directly.
        window->m_backendListeners.unmap.reset();
        const auto client = std::ranges::find_if(m_clients, [&](const auto& client) { return client.surface == window->backend().surface(); });
        ASSERT_NE(client, m_clients.end());
        client->xdg->m_mapped = true;
        client->surface->map();
    }

    bool capturedCloseSnapshot(PHLWINDOW window) {
        return window->m_closeSnapshots.has_value();
    }

    void captureWithGeometryBlocked(PHLWINDOW window) {
        window->m_geometryTransactionsBlocked = true;
        window->captureCloseSnapshots();
        window->m_geometryTransactionsBlocked = false;
    }

    SP<EventLoop::CEventLoopTimer> timer(PHLMONITOR monitor) {
        return monitor->m_windowTransaction->m_timeout;
    }

    void expire(PHLMONITOR monitor) {
        timer(monitor)->updateTimeout(-1ms);
        EventLoop::mgr()->onTimerFire();
    }

    // A wl_subsurface of parent, the way wl_subcompositor.get_subsurface creates it.
    SP<CWLSurfaceResource> makeSubsurface(const SP<CWLSurfaceResource>& parent) {
        auto surface       = makeShared<CWLSurfaceResource>(makeShared<CWlSurface>(m_client, 6, m_nextID++));
        surface->m_self    = surface;
        auto subsurface    = makeShared<CWLSubsurfaceResource>(makeShared<CWlSubsurface>(m_client, 1, m_nextID++), surface, parent);
        subsurface->m_self = subsurface;
        surface->m_role    = makeShared<CSubsurfaceRole>(subsurface);
        parent->m_subsurfaces.emplace_back(subsurface);
        m_subsurfaces.push_back({surface, subsurface});
        return surface;
    }

    wl_client* client() const {
        return m_client;
    }

    // the next client object ID, which the server only accepts in sequence
    uint32_t nextID() {
        return m_nextID++;
    }

    // A raw request from the test client, dispatched by the server.
    void request(const std::vector<uint32_t>& words) {
        ASSERT_EQ(send(m_socket.get(), words.data(), words.size() * sizeof(uint32_t), MSG_NOSIGNAL), sc<ssize_t>(words.size() * sizeof(uint32_t)));
        ASSERT_EQ(wl_event_loop_dispatch(wl_display_get_event_loop(m_display.get()), 0), 0);
    }

    // The events the test client has received since the last call, each as its raw words.
    std::vector<std::vector<uint32_t>> receiveEvents() {
        wl_display_flush_clients(m_display.get());
        std::vector<std::vector<uint32_t>> events;
        for (;;) {
            std::array<uint32_t, 2> header = {};
            const auto              bytes  = recv(m_socket.get(), header.data(), sizeof(header), MSG_DONTWAIT);
            if (bytes != sc<ssize_t>(sizeof(header)))
                return events;
            const auto            size = header[1] >> 16;
            std::vector<uint32_t> event(std::max<size_t>(size / sizeof(uint32_t), 2));
            event[0] = header[0];
            event[1] = header[1];
            if (size > sizeof(header))
                recv(m_socket.get(), event.data() + 2, size - sizeof(header), MSG_DONTWAIT);
            events.push_back(std::move(event));
        }
    }

    PHLMONITOR m_monitor;

  private:
    struct SSubsurface {
        SP<CWLSurfaceResource>    surface;
        SP<CWLSubsurfaceResource> subsurface;
    };
    std::vector<SSubsurface> m_subsurfaces;
    struct SClient {
        SP<CWLSurfaceResource>  surface;
        SP<CXDGSurfaceResource> xdg;
    };
    std::vector<SClient>                                       m_clients;
    uint32_t                                                   m_nextID = 2;
    wl_client*                                                 m_client = nullptr;
    Hyprutils::OS::CFileDescriptor                             m_socket;
    std::unique_ptr<wl_display, decltype(&wl_display_destroy)> m_display{nullptr, wl_display_destroy};

    UP<Core::CCompositor>                                      m_previousCompositor;
    UP<EventLoop::CEventLoopManager>                           m_previousEventLoop;
    UP<Render::IHyprRenderer>                                  m_previousRenderer;
    UP<Event::CEventBus>                                       m_previousBus;
    UP<Config::CConfigWatcher>                                 m_previousWatcher;
    UP<Config::IConfigManager>                                 m_previousConfig;
    UP<Animation::CHyprAnimationManager>                       m_previousAnimations;
    UP<Config::CAnimationTreeController>                       m_previousTree;
    UP<Render::CDecorationPositioner>                          m_previousPositioner;
    UP<State::CMonitorStateTracker>                            m_previousMonitors;
    UP<CWLCompositorProtocol>                                  m_previousCompositorProtocol;
    UP<CPresentationProtocol>                                  m_previousPresentation;
    UP<CXDGShellProtocol>                                      m_previousXDG;
    UP<IPC::Socket2::CSocket2>                                 m_previousSocket2;
    UP<Desktop::CWindowState>                                  m_previousWindows;
    UP<Desktop::CFadingOutState>                               m_previousFadeouts;
    UP<Layout::CLayoutManager>                                 m_previousLayout;
};

TEST_F(CMonitorWindowTransactionTest, AutoOutputTransferFollowsGlobalChangeWithUnchangedRule) {
    m_monitor->m_enabled = true;
    m_monitor->m_sdrEotf = m_monitor->m_activeMonitorRule.m_sdrEotf = NTransferFunction::TF_AUTO;
    ASSERT_EQ(m_monitor->m_imageDescription->value().transferFunction, NColorManagement::CM_TRANSFER_FUNCTION_SRGB);

    const auto                                             mgr = sc<Config::Lua::CConfigManager*>(Config::mgr().get());
    const std::unique_ptr<lua_State, decltype(&lua_close)> lua{luaL_newstate(), lua_close};
    ASSERT_TRUE(lua);
    lua_pushliteral(lua.get(), "gamma22");
    ASSERT_EQ(mgr->m_configValues.at("render.cm_sdr_eotf")->parse(lua.get()).errorCode, Config::Lua::PARSE_ERROR_OK);

    auto previousPointer = std::move(Pointer::mgr());
    Pointer::mgr()       = makeUnique<Pointer::CPointerManager>();
    Hyprutils::Utils::CScopeGuard restorePointer([&] { Pointer::mgr() = std::move(previousPointer); });
    m_monitor->refreshColorConfig();
    EXPECT_EQ(m_monitor->m_imageDescription->value().transferFunction, NColorManagement::CM_TRANSFER_FUNCTION_GAMMA22);
    EXPECT_EQ(m_monitor->m_activeMonitorRule.m_sdrEotf, NTransferFunction::TF_AUTO);

    // A fullscreen Auto HDR transition can temporarily override the configured SDR target.
    const auto hdr                = m_monitor->getHDRImageDescription(NCMType::CM_HDR);
    m_monitor->m_imageDescription = hdr;
    lua_pushliteral(lua.get(), "srgb");
    ASSERT_EQ(mgr->m_configValues.at("render.cm_sdr_eotf")->parse(lua.get()).errorCode, Config::Lua::PARSE_ERROR_OK);
    m_monitor->refreshColorConfig();
    EXPECT_EQ(m_monitor->m_imageDescription, hdr);
}

TEST_F(CMonitorWindowTransactionTest, SettledSubsurfacesCoverFractionalWindowContent) {
    m_monitor->m_position = {};
    for (const float scale : {1.33333F, 4.F / 3.F, 1.25F, 1.5F, 2.F}) {
        m_monitor->m_scale = scale;
        for (const int width : {1438, 1439, 2878}) {
            SCOPED_TRACE(::testing::Message() << "scale=" << scale << " width=" << width);
            const CBox content = CBox{1, 1, width, 1918}.scale(1.0 / scale);
            const auto window  = makeWindow(content);
            const auto client  = content.size().floor();
            commit(window, client, client);

            CSurfacePassElement::SRenderData data;
            data.pMonitor    = m_monitor;
            data.pos         = content.pos();
            data.surface     = window->backend().surface();
            data.mainSurface = false;
            data.w           = content.w;
            data.h           = content.h;
            data.pWindow     = window;
            EXPECT_FALSE(window->sizeAnimation()->isBeingAnimated());
            CSurfacePassElement full{data};
            EXPECT_EQ(full.getTexBox().scale(scale).round(), content.copy().scale(scale).round());

            // The accumulated offset also represents a nested subsurface at the bottom right.
            data.localPos                = {17, 23};
            data.surface->m_current.size = client - data.localPos;
            CSurfacePassElement inset{data};
            const auto          box = inset.getTexBox().scale(scale).round();
            EXPECT_EQ(box.pos() + box.size(), ((content.pos() + content.size()) * scale).round());

            data.squishOversized = false;
            data.popup           = true;
            CSurfacePassElement popup{data};
            EXPECT_EQ(popup.getTexBox(), CBox(content.pos() + data.localPos, client - data.localPos));

            data.popup                   = false;
            data.squishOversized         = true;
            data.surface->m_current.size = client + Vector2D{10, 10};
            CSurfacePassElement clipped{data};
            const auto          clippedBox = clipped.getTexBox().scale(scale).round();
            EXPECT_EQ(clippedBox.pos() + clippedBox.size(), ((content.pos() + content.size()) * scale).round());

            data.localPos                = {};
            data.surface->m_current.size = {100, 80};
            CSurfacePassElement small{data};
            EXPECT_LT(small.getTexBox().w, 101);
            EXPECT_LT(small.getTexBox().h, 81);
        }
    }
}

class CWindowGeometryTest : public CMonitorWindowTransactionTest {
  protected:
    void SetUp() override {
        CMonitorWindowTransactionTest::SetUp();
        ASSERT_FALSE(HasFatalFailure());
        m_previousFractional = std::move(PROTO::fractional);
        PROTO::fractional    = makeUnique<CFractionalScaleProtocol>(&wp_fractional_scale_manager_v1_interface, 1, "geometry-fractional-scale-test");
        *CConfigValue<Config::INTEGER>("misc:transaction_timeout").ptr()       = 0;
        *CConfigValue<Config::INTEGER>("general:border_size").ptr()            = 1;
        *CConfigValue<Config::BOOL>("misc:size_limits_tiled").ptr()            = false;
        *CConfigValue<Config::VEC2>("layout:single_window_aspect_ratio").ptr() = {};
        *CConfigValue<Config::BOOL>("group:groupbar:enabled").ptr()            = false;
        setGaps("general:gaps_in", {-1});
        setGaps("general:gaps_out", {0});
        m_monitor->m_scale    = 1.25F;
        m_monitor->m_size     = {800, 600};
        m_monitor->m_position = {-123.36, 81.12};
        m_monitor->m_enabled  = true;
    }

    void TearDown() override {
        PROTO::fractional = std::move(m_previousFractional);
        CMonitorWindowTransactionTest::TearDown();
    }

    void setGaps(const char* name, const Config::CCssGapData& gaps) {
        *sc<Config::CCssGapData*>(CConfigValue<Config::IComplexConfigValue>(name).ptr()) = gaps;
    }

    PHLWORKSPACE makeGeometryWorkspace() {
        return Workspace::CRegularWorkspace::create(Workspace::SWorkspaceNumberedID{9}, m_monitor, "geometry");
    }

    PHLWINDOW makeTiledWindow(PHLWORKSPACE workspace) {
        auto window         = makeWindow();
        window->m_workspace = workspace;
        window->windowTarget()->setSpaceGhost(workspace->space());
        window->windowTarget()->setFloatingInitial(false);
        Render::decorationPositioner()->onWindowMap(window);
        window->presentation().invalidateBorderSize();
        window->presentation().updateDecorations();
        return window;
    }

    CBox physicalBox(const CBox& box) {
        return box.copy().translate(-m_monitor->m_position).scale(m_monitor->m_scale);
    }

    void expectBoxNear(const CBox& actual, const CBox& expected) {
        EXPECT_NEAR(actual.x, expected.x, 1e-9);
        EXPECT_NEAR(actual.y, expected.y, 1e-9);
        EXPECT_NEAR(actual.x + actual.w, expected.x + expected.w, 1e-9);
        EXPECT_NEAR(actual.y + actual.h, expected.y + expected.h, 1e-9);
    }

    void expectFacingBorderStrips(PHLWINDOW left, PHLWINDOW right, const CBox& expected) {
        const auto leftContent  = physicalBox(appliedGoal(left));
        const auto rightContent = physicalBox(appliedGoal(right));
        const auto leftWidth    = Render::borderSizeInPixels(left->presentation().renderBorderSize(), m_monitor->m_scale);
        const auto rightWidth   = Render::borderSizeInPixels(right->presentation().renderBorderSize(), m_monitor->m_scale);
        expectBoxNear({leftContent.x + leftContent.w, leftContent.y, sc<double>(leftWidth), leftContent.h}, expected);
        expectBoxNear({rightContent.x - rightWidth, rightContent.y, sc<double>(rightWidth), rightContent.h}, expected);
        EXPECT_LE(leftContent.x + leftContent.w, rightContent.x + 1e-9);
    }

  private:
    UP<CFractionalScaleProtocol> m_previousFractional;
};

TEST_F(CWindowGeometryTest, NegativeInnerGapsShareTheFractionalSplitAcrossMonitorOrigins) {
    for (const auto& origin : {Vector2D{}, Vector2D{-123.36, 81.12}}) {
        SCOPED_TRACE(::testing::Message() << "origin=" << origin.x << "," << origin.y);
        m_monitor->m_position = origin;
        const auto workspace  = makeGeometryWorkspace();
        const auto left       = makeTiledWindow(workspace);
        const auto right      = makeTiledWindow(workspace);
        for (const auto& window : {left, right}) {
            const auto reserved = window->getFullWindowReservedArea();
            ASSERT_EQ(reserved.topLeft, Vector2D(0.8, 0.8));
            ASSERT_EQ(reserved.bottomRight, Vector2D(0.8, 0.8));
        }

        // 400.48 maps to pixel 501; rounding the logical split first incorrectly gives 500.
        const CBox leftAllocation{origin, {400.48, 600.0}};
        const CBox rightAllocation{origin + Vector2D{400.48, 0.0}, {399.52, 600.0}};
        left->windowTarget()->setPositionGlobal(leftAllocation);
        right->windowTarget()->setPositionGlobal(rightAllocation);

        EXPECT_EQ(left->windowTarget()->position(), leftAllocation);
        EXPECT_EQ(right->windowTarget()->position(), rightAllocation);
        expectBoxNear(physicalBox(appliedGoal(left)), {1, 1, 500, 748});
        expectBoxNear(physicalBox(appliedGoal(right)), {501, 1, 498, 748});
        const auto leftDecorated  = physicalBox(appliedGoal(left).addExtents(left->getFullWindowReservedArea()));
        const auto rightDecorated = physicalBox(appliedGoal(right).addExtents(right->getFullWindowReservedArea()));
        EXPECT_NEAR(leftDecorated.x + leftDecorated.w - rightDecorated.x, 2, 1e-9);
        EXPECT_FALSE(pending(left));
        EXPECT_FALSE(pending(right));
    }
}

TEST_F(CWindowGeometryTest, BorderlessIntegerScaleRetainsHalfLogicalPixelGaps) {
    m_monitor->m_scale                                          = 2.F;
    *CConfigValue<Config::INTEGER>("general:border_size").ptr() = 0;
    setGaps("general:gaps_in", {0.5});
    const auto workspace = makeGeometryWorkspace();
    const auto left      = makeTiledWindow(workspace);
    const auto right     = makeTiledWindow(workspace);
    ASSERT_EQ(left->getFullWindowReservedArea().topLeft, Vector2D());
    ASSERT_EQ(right->getFullWindowReservedArea().bottomRight, Vector2D());

    left->windowTarget()->setPositionGlobal(CBox{m_monitor->m_position, {400.48, 600.0}});
    right->windowTarget()->setPositionGlobal(CBox{m_monitor->m_position + Vector2D{400.48, 0.0}, {399.52, 600.0}});

    expectBoxNear(physicalBox(appliedGoal(left)), {0, 0, 800, 1200});
    expectBoxNear(physicalBox(appliedGoal(right)), {802, 0, 798, 1200});
}

TEST_F(CWindowGeometryTest, NegativeInnerGapsTrackRenderedBorderThicknessAtFractionalScales) {
    for (const float scale : {1.25F, 1.5F}) {
        SCOPED_TRACE(scale);
        m_monitor->m_scale = scale;
        setGaps("general:gaps_in", {-0.5});
        const auto workspace = makeGeometryWorkspace();
        const auto left      = makeTiledWindow(workspace);
        const auto right     = makeTiledWindow(workspace);
        left->windowTarget()->setPositionGlobal(CBox{m_monitor->m_position, {400.48, 600.0}});
        right->windowTarget()->setPositionGlobal(CBox{m_monitor->m_position + Vector2D{400.48, 0.0}, {399.52, 600.0}});

        // Half a logical border must share one rendered border, including its odd-pixel placement.
        const CBox sharedBorder = scale == 1.25F ? CBox{500, 1, 1, 748} : CBox{600, 2, 2, 896};
        expectFacingBorderStrips(left, right, sharedBorder);
        left->windowTarget()->recalc();
        right->windowTarget()->recalc();
        expectFacingBorderStrips(left, right, sharedBorder);

        // A full negative border still makes the content edges touch and overlaps both borders.
        setGaps("general:gaps_in", {-1});
        left->windowTarget()->recalc();
        right->windowTarget()->recalc();
        const auto leftContent    = physicalBox(appliedGoal(left));
        const auto rightContent   = physicalBox(appliedGoal(right));
        const auto leftDecorated  = physicalBox(appliedGoal(left).addExtents(left->getFullWindowReservedArea()));
        const auto rightDecorated = physicalBox(appliedGoal(right).addExtents(right->getFullWindowReservedArea()));
        EXPECT_NEAR(leftContent.x + leftContent.w, rightContent.x, 1e-9);
        EXPECT_NEAR(leftDecorated.x + leftDecorated.w - rightDecorated.x, 2 * sharedBorder.w, 1e-9);
    }
}

TEST_F(CWindowGeometryTest, HalfBorderInnerGapsUsePerWindowBorderOverrides) {
    setGaps("general:gaps_in", {-1});
    const auto workspace = makeGeometryWorkspace();
    const auto left      = makeTiledWindow(workspace);
    const auto right     = makeTiledWindow(workspace);
    ASSERT_EQ(*CConfigValue<Config::INTEGER>("general:border_size"), 1);
    for (const auto& window : {left, right}) {
        window->m_ruleApplicator->borderSize().set(2, Desktop::Types::PRIORITY_SET_PROP);
        window->presentation().invalidateBorderSize();
        window->presentation().updateDecorations();
        ASSERT_EQ(window->presentation().borderSize(), 2);
        ASSERT_NEAR(window->presentation().borderExtent() * m_monitor->m_scale, 3, 1e-9);
    }

    left->windowTarget()->setPositionGlobal(CBox{m_monitor->m_position, {400.48, 600.0}});
    right->windowTarget()->setPositionGlobal(CBox{m_monitor->m_position + Vector2D{400.48, 0.0}, {399.52, 600.0}});

    // Three physical pixels split as -2 on the leading edge and -1 on the trailing edge.
    expectFacingBorderStrips(left, right, {499, 3, 3, 744});
    expectBoxNear(physicalBox(appliedGoal(left)), {3, 3, 496, 744});
    expectBoxNear(physicalBox(appliedGoal(right)), {502, 3, 495, 744});
}

TEST_F(CWindowGeometryTest, BorderlessNegativeInnerGapsKeepIndependentPixelRounding) {
    setGaps("general:gaps_in", {-0.5});
    for (const bool decorate : {false, true}) {
        SCOPED_TRACE(decorate);
        *CConfigValue<Config::INTEGER>("general:border_size").ptr() = decorate ? 0 : 1;
        const auto workspace                                        = makeGeometryWorkspace();
        const auto left                                             = makeTiledWindow(workspace);
        const auto right                                            = makeTiledWindow(workspace);
        for (const auto& window : {left, right}) {
            window->m_ruleApplicator->decorate().set(decorate, Desktop::Types::PRIORITY_SET_PROP);
            window->presentation().invalidateBorderSize();
            window->presentation().updateDecorations();
            ASSERT_EQ(window->presentation().borderExtent(), 0);
            ASSERT_EQ(window->getFullWindowReservedArea().topLeft, Vector2D());
            ASSERT_EQ(window->getFullWindowReservedArea().bottomRight, Vector2D());
        }

        left->windowTarget()->setPositionGlobal(CBox{m_monitor->m_position, {400.48, 600.0}});
        right->windowTarget()->setPositionGlobal(CBox{m_monitor->m_position + Vector2D{400.48, 0.0}, {399.52, 600.0}});

        // Without a visible border, each -0.5 gap still expands its content by one physical pixel.
        expectBoxNear(physicalBox(appliedGoal(left)), {0, 0, 502, 750});
        expectBoxNear(physicalBox(appliedGoal(right)), {500, 0, 500, 750});
    }
}

TEST_F(CWindowGeometryTest, DeferredHalfBorderVisualGapsFollowBorderChangesOnRecalc) {
    setGaps("general:gaps_in", {-0.5});
    const auto workspace = makeGeometryWorkspace();
    const auto window    = makeTiledWindow(workspace);
    const CBox allocation{m_monitor->m_position + Vector2D{100.24, 40.32}, {400.48, 300.16}};
    // Scrolling supplies logical gaps, so recalculation can resolve them against the current border.
    const Layout::STargetBox box{
        .logicalBox = allocation,
        .visualBox  = allocation.copy().translate({0.8, 0.8}),
        .visualGaps = SBoxExtents{{-0.5, -0.5}, {-0.5, -0.5}},
    };

    window->windowTarget()->setPositionGlobal(box);
    expectBoxNear(physicalBox(appliedGoal(window)), {126, 51, 500, 375});
    window->windowTarget()->recalc();
    EXPECT_EQ(window->windowTarget()->position(), allocation);
    expectBoxNear(physicalBox(appliedGoal(window)), {126, 51, 500, 375});

    window->m_ruleApplicator->borderSize().set(2, Desktop::Types::PRIORITY_SET_PROP);
    window->presentation().invalidateBorderSize();
    window->presentation().updateDecorations();
    window->windowTarget()->recalc();
    expectBoxNear(physicalBox(appliedGoal(window)), {128, 53, 497, 372});
}

TEST_F(CWindowGeometryTest, DeferredVisualGapsFollowGroupMemberBorderChanges) {
    setGaps("general:gaps_in", {-0.5});
    *CConfigValue<Config::INTEGER>("scrolling:follow_focus").ptr() = 0;
    const auto workspace                                           = makeGeometryWorkspace();
    const auto first                                               = makeTiledWindow(workspace);
    const auto second                                              = makeTiledWindow(workspace);
    const auto neighbor                                            = makeTiledWindow(workspace);
    first->m_ruleApplicator->borderSize().set(2, Desktop::Types::PRIORITY_SET_PROP);
    first->presentation().invalidateBorderSize();
    first->presentation().updateDecorations();
    const auto group = makeDragGroup(first, second);
    group->target()->setSpaceGhost(workspace->space());
    for (const auto& window : {first, second}) {
        window->m_workspace = workspace;
        window->windowTarget()->setSpaceGhost(workspace->space());
        window->windowTarget()->setFloatingInitial(false);
    }

    group->target()->setPositionGlobal(Layout::STargetBox{
        .logicalBox = {m_monitor->m_position, {400.48, 600.0}},
        .visualGaps = SBoxExtents{{0.0, 0.0}, {-0.5, 0.0}},
    });
    neighbor->windowTarget()->setPositionGlobal(CBox{m_monitor->m_position + Vector2D{400.48, 0.0}, {399.52, 600.0}});
    expectBoxNear(physicalBox(appliedGoal(first)), {3, 3, 496, 744});

    group->setCurrent(second);
    expectFacingBorderStrips(second, neighbor, {500, 1, 1, 748});
    group->target()->recalc();
    expectFacingBorderStrips(second, neighbor, {500, 1, 1, 748});
    group->setCurrent(first);
    expectBoxNear(physicalBox(appliedGoal(first)), {3, 3, 496, 744});

    first->windowTarget()->setSpaceGhost(nullptr);
    second->windowTarget()->setSpaceGhost(nullptr);
    group->target()->setSpaceGhost(nullptr);
}

TEST_F(CWindowGeometryTest, LogicalBorderChangesRecalculateGapsEvenWhenPixelWidthIsUnchanged) {
    m_monitor->m_scale = 0.5F;
    setGaps("general:gaps_in", {-1});
    const auto workspace = makeGeometryWorkspace();
    const auto left      = makeTiledWindow(workspace);
    const auto right     = makeTiledWindow(workspace);
    left->windowTarget()->setPositionGlobal(Layout::STargetBox{
        .logicalBox = {m_monitor->m_position, {400.48, 600.0}},
        .visualGaps = SBoxExtents{{0, 0}, {-1, 0}},
    });
    right->windowTarget()->setPositionGlobal(Layout::STargetBox{
        .logicalBox = {m_monitor->m_position + Vector2D{400.48, 0.0}, {399.52, 600.0}},
        .visualGaps = SBoxExtents{{-1, 0}, {0, 0}},
    });
    EXPECT_NEAR(physicalBox(appliedGoal(left)).x + physicalBox(appliedGoal(left)).w, physicalBox(appliedGoal(right)).x, 1e-9);

    for (const auto& window : {left, right}) {
        ASSERT_EQ(window->presentation().borderExtent(), 2);
        window->m_ruleApplicator->borderSize().set(2, Desktop::Types::PRIORITY_SET_PROP);
        window->presentation().invalidateBorderSize();
        window->presentation().updateDecorations();
        EXPECT_EQ(window->presentation().borderExtent(), 2);
    }
    // No explicit target recalc: the border update must invalidate its gap geometry itself.
    expectFacingBorderStrips(left, right, {199, 1, 1, 298});
}

TEST_F(CWindowGeometryTest, CoveringScrollingMaximizedBorderChangesRefreshDeferredGaps) {
    const auto                          WAS_SHUTTING_DOWN = Core::compositor()->m_isShuttingDown;
    const Hyprutils::Utils::CScopeGuard RESTORE_SHUTDOWN([WAS_SHUTTING_DOWN] { Core::compositor()->m_isShuttingDown = WAS_SHUTTING_DOWN; });
    m_monitor->m_scale = 0.5F;
    setGaps("general:gaps_in", {-1});
    const auto workspace = makeGeometryWorkspace();
    const auto window    = makeTiledWindow(workspace);
    const auto algorithm = workspace->space()->algorithm();
    algorithm->updateTiledAlgo(makeUnique<Layout::Tiled::CScrollingAlgorithm>());
    // The headless fixture has no input manager for fullscreen-handler teardown.
    const Hyprutils::Utils::CScopeGuard SKIP_INPUT_TEARDOWN([] { Core::compositor()->m_isShuttingDown = true; });
    auto&                               scrolling = *sc<Layout::Tiled::CScrollingAlgorithm*>(algorithm->tiledAlgo().get());
    scrolling.newTarget(window->windowTarget());
    const auto column = scrolling.dataFor(window->windowTarget())->column.lock();
    column->setColumnWidth(1.F);
    column->scrollingData->controller->setOffset(0);
    scrolling.getFSHandler()->setTargetFullscreenModeInternal(window->windowTarget(), Fullscreen::FSMODE_MAXIMIZED);
    ASSERT_TRUE(Fullscreen::controller()->layoutManagedFS(window));
    ASSERT_TRUE(Fullscreen::controller()->isFullscreen(window, Fullscreen::FSMODE_MAXIMIZED, true));

    {
        const auto ALLOW = Fullscreen::controller()->allowWindowPosSetting();
        window->windowTarget()->setPositionGlobal(Layout::STargetBox{
            .logicalBox = workspace->space()->workArea(),
            .visualGaps = SBoxExtents{{-1, 0}, {-1, 0}},
        });
    }
    expectBoxNear(physicalBox(appliedGoal(window)), {0, 1, 400, 298});

    for (const bool allowed : {false, true}) {
        const auto ALLOW = allowed ? Fullscreen::controller()->allowWindowPosSetting() : nullptr;
        window->m_ruleApplicator->borderSize().set(allowed ? 1 : 2, Desktop::Types::PRIORITY_SET_PROP);
        window->presentation().invalidateBorderSize();
        window->presentation().updateDecorations();
        EXPECT_EQ(window->presentation().borderExtent(), 2);
        expectBoxNear(physicalBox(appliedGoal(window)), {0, 1, allowed ? 400.0 : 399.0, 298});
        EXPECT_EQ(Fullscreen::controller()->windowPosSettingAllowed(), allowed);
    }
    window->windowTarget()->setSpaceGhost(nullptr);
}

TEST_F(CWindowGeometryTest, InverseWorkspaceEdgesUseTheWholeOddGapPair) {
    setGaps("general:gaps_in", {-0.5});
    const auto workspace = makeGeometryWorkspace();
    const auto left      = makeTiledWindow(workspace);
    const auto center    = makeTiledWindow(workspace);
    const auto right     = makeTiledWindow(workspace);
    const auto workArea  = workspace->space()->workArea();
    left->windowTarget()->setPositionGlobal(workArea.copy().translate({-workArea.w, 0.0}));
    center->windowTarget()->setPositionGlobal(workArea);
    right->windowTarget()->setPositionGlobal(workArea.copy().translate({workArea.w, 0.0}));

    // Each offscreen neighbor supplies the full -1 pair at the edge where the center has no inner gap.
    expectBoxNear(physicalBox(appliedGoal(left)), {-1000, 1, 1000, 748});
    expectBoxNear(physicalBox(appliedGoal(center)), {1, 1, 998, 748});
    expectBoxNear(physicalBox(appliedGoal(right)), {1000, 1, 999, 748});
    expectFacingBorderStrips(left, center, {0, 1, 1, 748});
    expectFacingBorderStrips(center, right, {999, 1, 1, 748});
}

TEST_F(CWindowGeometryTest, DeferredPositiveGapsMatchPreGappedVisualBoxesOnRecalc) {
    setGaps("general:gaps_in", {1.6, 2.4, 0.8, 3.2});
    const auto        workspace = makeGeometryWorkspace();
    const auto        window    = makeTiledWindow(workspace);
    const CBox        allocation{m_monitor->m_position + Vector2D{100.24, 40.32}, {400.48, 300.16}};
    const SBoxExtents logicalGaps = {{3.2, 1.6}, {2.4, 0.8}};
    const auto        gaps        = Layout::gapExtentsInPixels(logicalGaps, m_monitor->m_scale);
    for (const bool deferred : {false, true}) {
        SCOPED_TRACE(deferred);
        Layout::STargetBox box{
            .logicalBox = allocation,
            .visualBox  = deferred ? allocation : Layout::boxWithPixelGaps(allocation, gaps, m_monitor->m_position, m_monitor->m_scale),
        };
        box.visualBox.translate({0.8, 0.8});
        if (deferred)
            box.visualGaps = logicalGaps;

        window->windowTarget()->setPositionGlobal(box);
        expectBoxNear(physicalBox(appliedGoal(window)), {131, 54, 492, 371});
        window->windowTarget()->recalc();
        EXPECT_EQ(window->windowTarget()->position(), allocation);
        expectBoxNear(physicalBox(appliedGoal(window)), {131, 54, 492, 371});
    }
}

TEST_F(CWindowGeometryTest, GroupForwardingAndRecalcPreserveLogicalAndVisualFractions) {
    const auto workspace = makeGeometryWorkspace();
    const auto first     = makeTiledWindow(workspace);
    const auto second    = makeTiledWindow(workspace);
    const auto group     = makeDragGroup(first, second);
    group->target()->setSpaceGhost(workspace->space());
    for (const auto& window : {first, second}) {
        window->m_workspace = workspace;
        window->windowTarget()->setSpaceGhost(workspace->space());
        window->windowTarget()->setFloatingInitial(false);
    }

    const CBox allocation{m_monitor->m_position, {400.48, 600.0}};
    for (const bool visual : {false, true}) {
        SCOPED_TRACE(visual);
        Layout::STargetBox box{.logicalBox = allocation};
        if (visual)
            box.visualBox = Layout::boxWithPixelGaps(allocation, {{1, 0}, {-1, 0}}, m_monitor->m_position, m_monitor->m_scale);
        const CBox EXPECTED = visual ? CBox{2, 1, 499, 748} : CBox{1, 1, 500, 748};
        group->target()->setPositionGlobal(box);
        for (const auto& window : {first, second}) {
            expectBoxNear(physicalBox(appliedGoal(window)), EXPECTED);
        }
        group->target()->recalc();
        EXPECT_EQ(group->target()->position(), allocation);
        for (const auto& window : {first, second}) {
            EXPECT_EQ(window->windowTarget()->position(), allocation);
            expectBoxNear(physicalBox(appliedGoal(window)), EXPECTED);
        }
    }
    // Detach ghost spaces while all group members still have live targets.
    first->windowTarget()->setSpaceGhost(nullptr);
    second->windowTarget()->setSpaceGhost(nullptr);
    group->target()->setSpaceGhost(nullptr);
}

TEST_F(CWindowGeometryTest, OuterGapsSnapAfterReservationsAndKeepFloatingFallbackLogical) {
    m_monitor->m_reservedArea = Desktop::CReservedArea{0.24, 0.32, 0.16, 0.48};
    setGaps("general:gaps_out", {0.5, 1.25, 2.4, 0.8});
    setGaps("general:float_gaps", {-1});
    const auto workspace = makeGeometryWorkspace();
    const auto space     = workspace->space();
    space->recheckWorkArea();

    expectBoxNear(physicalBox(space->workArea()), {2, 1, 996, 746});
    expectBoxNear(space->workArea(true), CBox{1.28, 0.74, 797.15, 596.7}.translate(m_monitor->m_position));
    const auto window = makeTiledWindow(workspace);
    window->windowTarget()->setPositionGlobal(space->workArea());
    expectBoxNear(physicalBox(appliedGoal(window)), {3, 2, 994, 744});

    // Negative outer gaps still clamp to zero; the floating sentinel still uses logical gaps_out.
    setGaps("general:gaps_out", {-0.5, 1.25, -2.4, 0.8});
    space->recheckWorkArea();
    expectBoxNear(physicalBox(space->workArea()), {2, 0, 996, 750});
    expectBoxNear(space->workArea(true), CBox{1.28, 0.24, 797.15, 599.6}.translate(m_monitor->m_position));
    window->windowTarget()->setPositionGlobal(space->workArea());
    expectBoxNear(physicalBox(appliedGoal(window)), {3, 1, 994, 748});
}

TEST_F(CWindowGeometryTest, MaximizedGeometryAndSyncUseTheSameFractionalWorkArea) {
    m_monitor->m_position = {};
    setGaps("general:gaps_out", {1.25, 0.5, 2.4, 1.25});
    const auto workspace = makeGeometryWorkspace();
    const auto window    = makeTiledWindow(workspace);
    const auto handler   = workspace->space()->algorithm()->tiledAlgo()->getFSHandler();
    handler->setTargetFullscreenModeInternal(window->windowTarget(), Fullscreen::FSMODE_MAXIMIZED);
    window->presentation().invalidateBorderSize();
    window->presentation().updateDecorations();
    handler->setTargetSizeAndPosition(window->windowTarget());

    EXPECT_EQ(window->windowTarget()->position(), workspace->space()->workArea());
    expectBoxNear(physicalBox(appliedGoal(window)), {3, 3, 995, 743});
    const auto LEGACY_BOX = Layout::windowContentBox(workspace->space()->workArea().copy().round(), window->getFullWindowReservedArea(), m_monitor->m_position, m_monitor->m_scale);
    ASSERT_NE(LEGACY_BOX, appliedGoal(window));
    window->setBox(LEGACY_BOX);
    handler->syncTargetSizeAndPosition();
    expectBoxNear(physicalBox(appliedGoal(window)), {3, 3, 995, 743});
    handler->syncTargetSizeAndPosition();
    expectBoxNear(physicalBox(appliedGoal(window)), {3, 3, 995, 743});
    EXPECT_FALSE(pending(window));
}

TEST_F(CWindowGeometryTest, SizeLimitedTilesStayOnTheDeviceGridAfterCentering) {
    *CConfigValue<Config::BOOL>("misc:size_limits_tiled").ptr() = true;
    setGaps("general:gaps_in", {0});
    m_monitor->m_position = {};
    m_monitor->m_size     = {503, 503};
    for (const float scale : {1.F, 1.25F}) {
        SCOPED_TRACE(scale);
        m_monitor->m_scale   = scale;
        const auto workspace = makeGeometryWorkspace();
        const auto window    = makeTiledWindow(workspace);
        window->m_ruleApplicator->maxSize().set(Vector2D{400, 400}, Desktop::Types::PRIORITY_SET_PROP);
        window->windowTarget()->setPositionGlobal(workspace->space()->workArea());
        const auto OFFSET = scale == 1.F ? 52.0 : 65.0;
        expectBoxNear(physicalBox(appliedGoal(window)), {OFFSET, OFFSET, 400 * scale, 400 * scale});
    }
}

TEST_F(CWindowGeometryTest, OrdinaryFloatingAndFullscreenKeepLogicalRounding) {
    m_monitor->m_size    = {800.48, 600.64};
    const auto workspace = makeGeometryWorkspace();
    const auto window    = makeTiledWindow(workspace);
    const CBox floating{m_monitor->m_position + Vector2D{10.24, 20.48}, {100.48, 80.64}};
    window->windowTarget()->setFloatingInitial(true);
    window->windowTarget()->setPositionGlobal(floating);
    EXPECT_EQ(appliedGoal(window), floating.copy().round());

    window->windowTarget()->setFloatingInitial(false);
    const auto handler = workspace->space()->algorithm()->tiledAlgo()->getFSHandler();
    handler->setTargetFullscreenModeInternal(window->windowTarget(), Fullscreen::FSMODE_FULLSCREEN);
    handler->setTargetSizeAndPosition(window->windowTarget());
    EXPECT_EQ(appliedGoal(window), m_monitor->logicalBox().round());
    handler->syncTargetSizeAndPosition();
    EXPECT_EQ(appliedGoal(window), m_monitor->logicalBox().round());
}

TEST_F(CMonitorWindowTransactionTest, ZeroTimeoutAppliesLayoutGeometryAndWorkspaceWithoutWaiting) {
    *CConfigValue<Config::INTEGER>("misc:transaction_timeout").ptr() = 0;
    const auto workspace                                             = Workspace::CRegularWorkspace::create(Workspace::SWorkspaceNumberedID{9}, m_monitor, "transaction");
    auto       window                                                = makeWindow();
    window->m_workspace                                              = workspace;
    m_monitor->m_enabled                                             = true;
    window->windowTarget()->setSpaceGhost(workspace->space());
    window->windowTarget()->setFloatingInitial(true);
    const CBox goal{30, 40, 200, 160};

    window->windowTarget()->setPositionGlobal(goal);
    EXPECT_EQ(appliedGoal(window), goal);
    EXPECT_FALSE(pending(window));
    EXPECT_FALSE(timer(m_monitor)->armed());

    const auto destination = makeWorkspace(true);
    stageWorkspace(window, destination);
    EXPECT_EQ(window->presentation().workspace(), destination);
    EXPECT_FALSE(window->presentation().hasPendingState());
    EXPECT_FALSE(pending(window));
    EXPECT_FALSE(timer(m_monitor)->armed());
}

TEST_F(CMonitorWindowTransactionTest, ZeroTimeoutPublishesFullscreenAndPeerOpacityWithoutWaiting) {
    using namespace Fullscreen;
    *CConfigValue<Config::INTEGER>("misc:transaction_timeout").ptr() = 0;
    *CConfigValue<Config::BOOL>("animations:enabled").ptr()          = false;
    const auto workspace                                             = Workspace::CRegularWorkspace::create(Workspace::SWorkspaceNumberedID{9}, m_monitor, "transaction");
    workspace->setVisible(true);
    m_monitor->m_enabled         = true;
    m_monitor->m_activeWorkspace = workspace;
    auto window                  = makeWindow({10, 20, 100, 80}, true);
    auto peer                    = makeWindow({10, 20, 100, 80}, true);
    for (const auto& w : {window, peer}) {
        w->m_workspace = workspace;
        w->windowTarget()->setSpaceGhost(workspace->space());
    }
    const auto handler = workspace->space()->algorithm()->tiledAlgo()->getFSHandler();

    for (const auto mode : {FSMODE_FULLSCREEN, FSMODE_NONE}) {
        SCOPED_TRACE(mode);
        window->presentation().stageFullscreen();
        handler->setTargetFullscreenModeInternal(window->windowTarget(), mode);
        handler->setNoMembersAboveFullscreen();
        Animation::Workspace::setFullscreenFadeAnimation(workspace, mode == FSMODE_FULLSCREEN ? Animation::Workspace::ANIMATION_TYPE_IN : Animation::Workspace::ANIMATION_TYPE_OUT);

        EXPECT_EQ(controller()->getPresentedFullscreenModes(window).internal, mode);
        EXPECT_EQ(controller()->getPresentedFullscreenModes(workspace).internal, mode);
        EXPECT_FLOAT_EQ(peer->presentation().alphaValue(WINDOW_ALPHA_FULLSCREEN), mode == FSMODE_FULLSCREEN ? 0.F : 1.F);
        EXPECT_FALSE(workspace->m_fullscreenPresentation);
        EXPECT_FALSE(window->presentation().hasPendingState());
        EXPECT_FALSE(peer->presentation().hasPendingState());
        EXPECT_FALSE(pending(window));
        EXPECT_FALSE(timer(m_monitor)->armed());
    }
}

TEST_F(CMonitorWindowTransactionTest, SwitchingToZeroReleasesPendingPresentationAtASafeBoundary) {
    *CConfigValue<Config::BOOL>("animations:enabled").ptr() = false;
    for (const bool rendering : {false, true}) {
        SCOPED_TRACE(rendering);
        *CConfigValue<Config::INTEGER>("misc:transaction_timeout").ptr() = 50;
        const auto workspace                                             = makeWorkspace(true);
        auto       window                                                = makeWindow({0, 0, 100, 80}, true);
        auto       peer                                                  = makeWindow({100, 0, 100, 80}, true);
        auto       closed                                                = makeWindow({200, 0, 100, 80});
        window->m_workspace = peer->m_workspace = closed->m_workspace = workspace;
        m_monitor->m_enabled                                          = true;
        window->presentation().stageFullscreen();
        auto&      transaction = *m_monitor->m_windowTransaction;
        const CBox goal{0, 0, 200, 160}, peerGoal{200, 0, 200, 160};
        transaction.queue(window, goal);
        transaction.queue(peer, peerGoal);
        const auto before  = appliedGoal(window);
        const auto fadeout = closeSnapshot(closed);
        ASSERT_TRUE(fadeout);
        ASSERT_TRUE(workspace->m_fullscreenPresentation);
        ASSERT_FALSE(fadeout->done());

        if (rendering)
            transaction.onPreRender();
        else
            transaction.beginLayoutUpdate();
        *CConfigValue<Config::INTEGER>("misc:transaction_timeout").ptr() = 0;
        // Only one participant commits; zero must release the other without bypassing the active guard.
        commit(window, goal.size(), goal.size());
        EXPECT_EQ(appliedGoal(window), before);
        EXPECT_TRUE(pending(peer));
        EXPECT_TRUE(workspace->m_fullscreenPresentation);
        EXPECT_FALSE(fadeout->done());

        if (rendering)
            transaction.onPostRender();
        else
            transaction.endLayoutUpdate();
        EXPECT_EQ(appliedGoal(window), goal);
        EXPECT_EQ(appliedGoal(peer), peerGoal);
        EXPECT_FALSE(pending(window));
        EXPECT_FALSE(pending(peer));
        EXPECT_FALSE(window->presentation().hasPendingState());
        EXPECT_FALSE(peer->presentation().hasPendingState());
        EXPECT_FALSE(workspace->m_fullscreenPresentation);
        EXPECT_FALSE(transaction.hasPendingPresentation());
        EXPECT_TRUE(fadeout->done());
        EXPECT_FALSE(timer(m_monitor)->armed());
        Desktop::windowState()->clear();
    }
}

TEST_F(CMonitorWindowTransactionTest, RelayoutAfterSwitchingToZeroPreservesPendingFullscreenPresentation) {
    using namespace Fullscreen;
    *CConfigValue<Config::FLOAT>("decoration:fullscreen_opacity").ptr() = 0.4F;
    *CConfigValue<Config::BOOL>("animations:enabled").ptr()             = false;
    const auto workspace                                                = Workspace::CRegularWorkspace::create(Workspace::SWorkspaceNumberedID{9}, m_monitor, "transaction");
    workspace->setVisible(true);
    m_monitor->m_enabled         = true;
    m_monitor->m_activeWorkspace = workspace;
    auto window                  = makeWindow({0, 0, 400, 300}, true);
    window->m_workspace          = workspace;
    window->windowTarget()->setSpaceGhost(workspace->space());
    const auto handler = workspace->space()->algorithm()->tiledAlgo()->getFSHandler();
    handler->setTargetFullscreenModeInternal(window->windowTarget(), FSMODE_FULLSCREEN);
    window->presentation().refreshValues();
    window->presentation().alpha(WINDOW_ALPHA_ACTIVE)->warp();
    ASSERT_FLOAT_EQ(window->presentation().alphaValue(WINDOW_ALPHA_ACTIVE), 0.4F);

    window->presentation().stageFullscreen();
    handler->setTargetFullscreenModeInternal(window->windowTarget(), FSMODE_NONE);
    auto& transaction = *m_monitor->m_windowTransaction;
    transaction.queue(window, {10, 20, 200, 160});
    *CConfigValue<Config::INTEGER>("misc:transaction_timeout").ptr() = 0;
    const CBox latest{20, 30, 220, 180};
    window->setBox(latest);
    window->presentation().updateDecorations();
    EXPECT_TRUE(pending(window));
    EXPECT_TRUE(window->presentation().hasPendingState());
    transaction.onPreRender();
    transaction.onPostRender();

    EXPECT_EQ(appliedGoal(window), latest);
    EXPECT_EQ(controller()->getPresentedFullscreenModes(window).internal, FSMODE_NONE);
    EXPECT_FLOAT_EQ(window->presentation().alphaValue(WINDOW_ALPHA_ACTIVE), 1.F);
    EXPECT_FALSE(window->presentation().hasPendingState());
    EXPECT_FALSE(workspace->m_fullscreenPresentation);
    EXPECT_FALSE(pending(window));
    EXPECT_FALSE(timer(m_monitor)->armed());
}

TEST_F(CMonitorWindowTransactionTest, CoalescesMovesAndPublishesGoalsBeforeApplyingTheBatch) {
    auto       first        = makeWindow();
    auto       second       = makeWindow({120, 20, 100, 80});
    const auto firstBefore  = appliedGoal(first);
    const auto secondBefore = appliedGoal(second);
    const CBox latest{40, 50, 100, 80}, other{160, 60, 100, 80};
    auto&      transaction = *m_monitor->m_windowTransaction;
    transaction.queue(first, {30, 40, 100, 80});
    transaction.queue(second, other);
    transaction.queue(first, latest);
    transaction.queue(first, latest);

    EXPECT_EQ(first->geometricBox(IGeometric::GEOMETRIC_GOAL), latest);
    EXPECT_EQ(second->geometricBox(IGeometric::GEOMETRIC_GOAL), other);
    EXPECT_EQ(first->geometricBox(IGeometric::GEOMETRIC_CURRENT), firstBefore);
    EXPECT_EQ(appliedGoal(first), firstBefore);
    EXPECT_EQ(appliedGoal(second), secondBefore);

    transaction.onPreRender();
    EXPECT_EQ(appliedGoal(first), latest);
    EXPECT_EQ(appliedGoal(second), other);
    EXPECT_FALSE(pending(first));
    EXPECT_FALSE(pending(second));
    EXPECT_FALSE(timer(m_monitor)->armed());
    transaction.onPostRender();
}

static bool usesAnimation(const PHLANIMVAR<Vector2D>& animation, const std::string& leaf) {
    return animation->getConfig() == Config::animationTree()->getAnimationPropertyConfig(leaf);
}

static void startOpenAnimation(PHLWINDOW window, const CBox& goal) {
    window->presentation().setAnimatingIn(true);
    window->move(goal.pos());
    window->resize(goal.size());
}

TEST_F(CMonitorWindowTransactionTest, NewPositionDuringTheOpenAnimationUsesTheMoveAnimation) {
    auto       window = makeWindow({20, 28, 80, 64});
    const CBox open{10, 20, 100, 80}, scrolled{-310, 20, 100, 80};
    startOpenAnimation(window, open);
    ASSERT_TRUE(window->positionAnimation()->isBeingAnimated());
    EXPECT_TRUE(usesAnimation(window->positionAnimation(), "windowsIn"));
    EXPECT_TRUE(usesAnimation(window->sizeAnimation(), "windowsIn"));

    window->setBox(open);
    EXPECT_TRUE(usesAnimation(window->positionAnimation(), "windowsIn"));

    window->setBox(scrolled);
    EXPECT_TRUE(usesAnimation(window->positionAnimation(), "windowsMove"));
    EXPECT_TRUE(usesAnimation(window->sizeAnimation(), "windowsIn"));
    EXPECT_TRUE(window->presentation().animatingIn());
}

TEST_F(CMonitorWindowTransactionTest, NewSizeDuringTheOpenAnimationKeepsThePositionOnTheOpenAnimation) {
    auto window = makeWindow({20, 28, 80, 64});
    startOpenAnimation(window, {10, 20, 100, 80});

    window->resize({100, 40});

    EXPECT_TRUE(usesAnimation(window->positionAnimation(), "windowsIn"));
    EXPECT_TRUE(usesAnimation(window->sizeAnimation(), "windowsMove"));
}

TEST_F(CMonitorWindowTransactionTest, TransactionBoxDuringTheOpenAnimationMovesPositionAndSize) {
    auto       window = makeWindow({20, 28, 80, 64});
    const CBox split{60, 20, 50, 80};
    startOpenAnimation(window, {10, 20, 100, 80});
    auto& transaction = *m_monitor->m_windowTransaction;

    transaction.queue(window, split);
    EXPECT_TRUE(usesAnimation(window->positionAnimation(), "windowsIn"));
    expire(m_monitor);

    EXPECT_EQ(appliedGoal(window), split);
    EXPECT_TRUE(usesAnimation(window->positionAnimation(), "windowsMove"));
    EXPECT_TRUE(usesAnimation(window->sizeAnimation(), "windowsMove"));
}

TEST_F(CMonitorWindowTransactionTest, IdenticalGoalIsANoopUnlessTheWindowIsAlreadyHeld) {
    auto  window      = makeWindow();
    auto& transaction = *m_monitor->m_windowTransaction;
    EXPECT_FALSE(transaction.queue(window, appliedGoal(window)));
    EXPECT_FALSE(pending(window));
    EXPECT_FALSE(timer(m_monitor)->armed());

    const CBox goal{10, 20, 200, 160};
    EXPECT_TRUE(transaction.queue(window, goal));
    EXPECT_TRUE(transaction.queue(window, goal));
    EXPECT_TRUE(pending(window));
    expire(m_monitor);
    EXPECT_FALSE(transaction.queue(window, goal));
    EXPECT_FALSE(timer(m_monitor)->armed());
}

TEST_F(CMonitorWindowTransactionTest, ResizeHoldsMovesUntilTheFiftyMillisecondDeadline) {
    auto       resized     = makeWindow();
    auto       moved       = makeWindow({120, 20, 100, 80});
    const auto before      = appliedGoal(resized);
    const auto otherBefore = appliedGoal(moved);
    const CBox resize{10, 20, 200, 160}, move{240, 20, 100, 80};
    auto&      transaction = *m_monitor->m_windowTransaction;
    const auto started     = Time::steadyNow();
    transaction.queue(resized, resize);
    transaction.queue(moved, move);
    ASSERT_TRUE(timer(m_monitor)->armed());
    const auto remaining = timer(m_monitor)->leftUs();
    const auto elapsed   = std::chrono::duration_cast<std::chrono::microseconds>(Time::steadyNow() - started).count();
    EXPECT_LE(remaining, 50'000.F);
    EXPECT_GE(remaining, 50'000.F - elapsed - 1.F);

    transaction.onPreRender();
    transaction.onPostRender();
    EXPECT_EQ(appliedGoal(resized), before);
    EXPECT_EQ(appliedGoal(moved), otherBefore);
    expire(m_monitor);
    EXPECT_EQ(appliedGoal(resized), resize);
    EXPECT_EQ(appliedGoal(moved), move);
    EXPECT_FALSE(pending(resized));
    EXPECT_FALSE(timer(m_monitor)->armed());
}

TEST_F(CMonitorWindowTransactionTest, EveryResizeMustCommitBeforeTheBatchIsReleased) {
    for (const bool reverse : {false, true}) {
        for (const bool rendering : {false, true}) {
            SCOPED_TRACE(::testing::Message() << "reverse=" << reverse << ", rendering=" << rendering);
            auto       first  = makeWindow();
            auto       second = makeWindow();
            const auto before = appliedGoal(first);
            const CBox firstGoal{10, 20, 200, 160}, secondGoal{210, 20, 300, 240};
            auto&      transaction = *m_monitor->m_windowTransaction;
            transaction.queue(first, firstGoal);
            transaction.queue(second, secondGoal);
            if (rendering)
                transaction.onPreRender();

            commit(reverse ? second : first, reverse ? secondGoal.size() : firstGoal.size(), reverse ? secondGoal.size() : firstGoal.size());
            if (rendering)
                transaction.onPostRender();
            EXPECT_EQ(appliedGoal(first), before);
            EXPECT_EQ(appliedGoal(second), before);
            EXPECT_TRUE(timer(m_monitor)->armed());

            transaction.onPreRender();
            EXPECT_EQ(appliedGoal(first), before);
            EXPECT_EQ(appliedGoal(second), before);
            transaction.onPostRender();

            commit(reverse ? first : second, reverse ? firstGoal.size() : secondGoal.size(), reverse ? firstGoal.size() : secondGoal.size());
            EXPECT_EQ(appliedGoal(first), firstGoal);
            EXPECT_EQ(appliedGoal(second), secondGoal);
            EXPECT_FALSE(pending(first));
            EXPECT_FALSE(pending(second));
            EXPECT_FALSE(timer(m_monitor)->armed());
        }
    }
}

TEST_F(CMonitorWindowTransactionTest, PartiallyReadyBatchStillAppliesAtTheOriginalDeadline) {
    auto       first  = makeWindow();
    auto       second = makeWindow();
    const auto before = appliedGoal(first);
    const CBox goal{10, 20, 200, 160};
    auto&      transaction = *m_monitor->m_windowTransaction;
    transaction.queue(first, goal);
    transaction.queue(second, goal);
    timer(m_monitor)->updateTimeout(-1ms);
    commit(first, goal.size(), goal.size());
    EXPECT_EQ(appliedGoal(first), before);
    EXPECT_TRUE(timer(m_monitor)->passed());
    EventLoop::mgr()->onTimerFire();
    EXPECT_EQ(appliedGoal(first), goal);
    EXPECT_EQ(appliedGoal(second), goal);
    EXPECT_FALSE(timer(m_monitor)->armed());
}

TEST_F(CMonitorWindowTransactionTest, MovesDoNotRequireACommitAlongsideAReadyResize) {
    auto       resized = makeWindow();
    auto       moved   = makeWindow();
    const CBox resize{10, 20, 200, 160}, move{210, 20, 100, 80};
    auto&      transaction = *m_monitor->m_windowTransaction;
    transaction.queue(resized, resize);
    transaction.queue(moved, move);
    commit(resized, resize.size(), resize.size());
    EXPECT_EQ(appliedGoal(resized), resize);
    EXPECT_EQ(appliedGoal(moved), move);
    EXPECT_FALSE(timer(m_monitor)->armed());
}

TEST_F(CMonitorWindowTransactionTest, RemovingOrUnmappingTheLastBlockerReleasesReadyResizes) {
    for (const bool unmapped : {false, true}) {
        SCOPED_TRACE(unmapped);
        auto       ready   = makeWindow();
        auto       waiting = makeWindow();
        const auto before  = appliedGoal(ready);
        const CBox goal{10, 20, 200, 160};
        auto&      transaction = *m_monitor->m_windowTransaction;
        transaction.queue(ready, goal);
        transaction.queue(waiting, goal);
        commit(ready, goal.size(), goal.size());
        EXPECT_EQ(appliedGoal(ready), before);
        if (unmapped)
            unmap(waiting);
        else
            transaction.remove(waiting);

        transaction.onPreRender();
        EXPECT_EQ(appliedGoal(ready), goal);
        EXPECT_EQ(appliedGoal(waiting), before);
        EXPECT_FALSE(timer(m_monitor)->armed());
        transaction.onPostRender();
    }
}

TEST_F(CMonitorWindowTransactionTest, AckOnlyWrongGeometryAndMissingBufferOrTextureDoNotRelease) {
    auto       window = makeWindow();
    const auto before = appliedGoal(window);
    const CBox goal{10, 20, 200, 160};
    m_monitor->m_windowTransaction->queue(window, goal);

    commit(window, goal.size(), goal.size(), false);
    EXPECT_EQ(appliedGoal(window), before);
    commit(window, {199, 160}, goal.size());
    EXPECT_EQ(appliedGoal(window), before);
    commit(window, goal.size(), before.size());
    EXPECT_EQ(appliedGoal(window), before);
    commit(window, goal.size(), goal.size(), true, false);
    EXPECT_EQ(appliedGoal(window), before);
    commit(window, goal.size(), goal.size(), true, true, false);
    EXPECT_EQ(appliedGoal(window), before);
    EXPECT_TRUE(pending(window));

    commit(window, goal.size(), goal.size());
    EXPECT_EQ(appliedGoal(window), goal);
    EXPECT_FALSE(pending(window));
}

TEST_F(CMonitorWindowTransactionTest, SupersededConfigureCannotReleaseTheLatestResize) {
    auto       window = makeWindow();
    const auto before = appliedGoal(window);
    const CBox oldGoal{10, 20, 200, 160}, latest{30, 40, 300, 240};
    auto&      transaction = *m_monitor->m_windowTransaction;
    transaction.queue(window, oldGoal);
    transaction.queue(window, latest);
    commit(window, oldGoal.size(), oldGoal.size());
    EXPECT_EQ(appliedGoal(window), before);
    EXPECT_EQ(window->geometricBox(IGeometric::GEOMETRIC_GOAL), latest);
    commit(window, latest.size(), latest.size());
    EXPECT_EQ(appliedGoal(window), latest);
}

TEST_F(CMonitorWindowTransactionTest, UnsetWindowGeometryUsesTheCommittedSurfaceSize) {
    auto       window = makeWindow();
    const CBox goal{10, 20, 200, 160};
    m_monitor->m_windowTransaction->queue(window, goal);
    commit(window, goal.size(), goal.size(), true, true, true, CBox{});
    EXPECT_EQ(appliedGoal(window), goal);
    EXPECT_FALSE(pending(window));
}

TEST_F(CMonitorWindowTransactionTest, WindowGeometryIsClippedToTheCommittedSurfaceBounds) {
    auto       window = makeWindow();
    const auto before = appliedGoal(window);
    const CBox goal{10, 20, 200, 160};
    m_monitor->m_windowTransaction->queue(window, goal);

    commit(window, before.size(), goal.size(), true, true, true, CBox{{}, goal.size()});
    EXPECT_EQ(appliedGoal(window), before);
    EXPECT_TRUE(pending(window));

    commit(window, {220, 180}, goal.size(), true, true, true, CBox{10, 10, 200, 160});
    EXPECT_EQ(appliedGoal(window), goal);
    EXPECT_FALSE(pending(window));
}

TEST_F(CMonitorWindowTransactionTest, ReplacingAReadyResizeInvalidatesItsBufferButNotAnExpiredDeadline) {
    for (const bool timeout : {false, true}) {
        SCOPED_TRACE(timeout);
        auto       window = makeWindow();
        const auto before = appliedGoal(window);
        const CBox first{10, 20, 200, 160}, latest{20, 30, 300, 240};
        auto&      transaction = *m_monitor->m_windowTransaction;
        transaction.queue(window, first);
        transaction.onPreRender();
        commit(window, first.size(), first.size());
        if (timeout)
            expire(m_monitor);
        transaction.queue(window, latest);
        transaction.onPostRender();

        EXPECT_EQ(appliedGoal(window), timeout ? latest : before);
        if (!timeout) {
            EXPECT_TRUE(pending(window));
            commit(window, latest.size(), latest.size());
            EXPECT_EQ(appliedGoal(window), latest);
        }
    }
}

TEST_F(CMonitorWindowTransactionTest, RemovingTheReadyWindowDoesNotReleaseOtherResizes) {
    auto       ready   = makeWindow();
    auto       waiting = makeWindow();
    const auto before  = appliedGoal(waiting);
    const CBox goal{10, 20, 200, 160};
    auto&      transaction = *m_monitor->m_windowTransaction;
    transaction.queue(ready, goal);
    transaction.queue(waiting, goal);
    transaction.onPreRender();
    commit(ready, goal.size(), goal.size());
    transaction.remove(ready);
    transaction.onPostRender();
    EXPECT_EQ(appliedGoal(waiting), before);
    EXPECT_TRUE(pending(waiting));
    expire(m_monitor);
    EXPECT_EQ(appliedGoal(waiting), goal);
}

TEST_F(CMonitorWindowTransactionTest, ReleasingASynchronousBufferDoesNotLoseReadiness) {
    auto       window = makeWindow();
    const CBox goal{10, 20, 200, 160};
    auto&      transaction = *m_monitor->m_windowTransaction;
    transaction.queue(window, goal);
    transaction.onPreRender();
    commit(window, goal.size(), goal.size());
    window->backend().surface()->m_current.buffer = {};
    transaction.onPostRender();
    EXPECT_EQ(appliedGoal(window), goal);
    EXPECT_FALSE(pending(window));
}

TEST_F(CMonitorWindowTransactionTest, RequeueAndAdditionalWindowsDoNotRestartTheDeadline) {
    auto       first  = makeWindow();
    auto       second = makeWindow();
    const CBox latest{10, 20, 300, 240}, other{320, 20, 200, 160};
    auto&      transaction = *m_monitor->m_windowTransaction;
    transaction.queue(first, {10, 20, 200, 160});
    // An already-passed deadline makes accidental rearming observable without sleep.
    timer(m_monitor)->updateTimeout(-1ms);
    transaction.queue(first, latest);
    transaction.queue(second, other);
    EXPECT_TRUE(timer(m_monitor)->passed());
    EventLoop::mgr()->onTimerFire();
    EXPECT_EQ(appliedGoal(first), latest);
    EXPECT_EQ(appliedGoal(second), other);
}

TEST_F(CMonitorWindowTransactionTest, CommitAndTimeoutDuringRenderingWaitForPostRender) {
    for (const bool timeout : {false, true}) {
        SCOPED_TRACE(timeout);
        auto       window = makeWindow();
        const auto before = appliedGoal(window);
        const CBox goal{10, 20, 200, 160};
        auto&      transaction = *m_monitor->m_windowTransaction;
        transaction.queue(window, goal);
        transaction.onPreRender();
        if (timeout)
            expire(m_monitor);
        else
            commit(window, goal.size(), goal.size());
        EXPECT_EQ(appliedGoal(window), before);
        EXPECT_TRUE(pending(window));
        transaction.onPostRender();
        EXPECT_EQ(appliedGoal(window), goal);
        EXPECT_FALSE(pending(window));
    }
}

TEST_F(CMonitorWindowTransactionTest, SupersedingResizeWithMoveCanApplyAtPreRender) {
    auto       window = makeWindow();
    const CBox move{30, 40, 100, 80};
    auto&      transaction = *m_monitor->m_windowTransaction;
    transaction.queue(window, {30, 40, 200, 160});
    transaction.queue(window, move);
    transaction.onPreRender();
    EXPECT_EQ(appliedGoal(window), move);
    EXPECT_FALSE(pending(window));
    transaction.onPostRender();
}

TEST_F(CMonitorWindowTransactionTest, WindowMoveResizeAndSetBoxUpdateTheStagedGeometry) {
    auto       window = makeWindow();
    const auto before = appliedGoal(window);
    m_monitor->m_windowTransaction->queue(window, {30, 40, 200, 160});
    window->move({50, 60});
    EXPECT_EQ(window->geometricBox(IGeometric::GEOMETRIC_GOAL), CBox(50, 60, 200, 160));
    window->resize({300, 240});
    EXPECT_EQ(window->geometricBox(IGeometric::GEOMETRIC_GOAL), CBox(50, 60, 300, 240));
    const CBox latest{70, 80, 400, 320};
    window->setBox(latest);
    EXPECT_EQ(window->geometricBox(IGeometric::GEOMETRIC_GOAL), latest);
    EXPECT_EQ(appliedGoal(window), before);
    expire(m_monitor);
    EXPECT_EQ(appliedGoal(window), latest);
}

TEST_F(CMonitorWindowTransactionTest, FinishAnimationDefersWarpAndPreservesItAcrossSupersession) {
    auto       window = makeWindow();
    const auto before = appliedGoal(window);
    const CBox oldAnimation{20, 30, 110, 90};
    window->setBox(oldAnimation);
    const CBox latest{50, 60, 300, 240};
    m_monitor->m_windowTransaction->queue(window, {30, 40, 200, 160});
    window->finishAnimation();
    m_monitor->m_windowTransaction->queue(window, latest);
    EXPECT_EQ(window->geometricBox(IGeometric::GEOMETRIC_CURRENT), before);
    EXPECT_EQ(appliedGoal(window), oldAnimation);
    EXPECT_TRUE(window->positionAnimation()->isBeingAnimated());
    EXPECT_TRUE(window->sizeAnimation()->isBeingAnimated());
    expire(m_monitor);
    EXPECT_EQ(appliedGoal(window), latest);
    EXPECT_EQ(window->geometricBox(IGeometric::GEOMETRIC_CURRENT), latest);
    EXPECT_FALSE(window->positionAnimation()->isBeingAnimated());
    EXPECT_FALSE(window->sizeAnimation()->isBeingAnimated());
}

TEST_F(CMonitorWindowTransactionTest, DragReleaseConsumesMotionWarpBeforeDropGeometry) {
    for (const bool grouped : {false, true}) {
        for (const bool renderBeforeRelease : {false, true}) {
            SCOPED_TRACE(std::format("grouped={}, renderBeforeRelease={}", grouped, renderBeforeRelease));
            const CBox             initial{10, 20, 100, 80};
            const CBox             motion{70, 90, 100, 80};
            const CBox             drop{30, 40, 200, 160};
            std::vector<PHLWINDOW> windows{makeWindow(initial)};
            SP<CGroup>             group;
            SP<Layout::ITarget>    target = windows.front()->windowTarget();

            if (grouped) {
                windows.emplace_back(makeWindow(initial));
                group  = makeDragGroup(windows.front(), windows.back());
                target = group->target();
            }

            auto& transaction = *m_monitor->m_windowTransaction;
            for (const auto& window : windows) {
                window->positionAnimation()->setValueAndWarp(initial.pos());
                window->sizeAnimation()->setValueAndWarp(initial.size());
                transaction.queue(window, motion);
            }
            stageDrag(target);
            target->warpPositionSize();

            if (renderBeforeRelease) {
                transaction.onPreRender();
                transaction.onPostRender();
            }

            const auto peer       = makeWindow();
            const auto peerBefore = appliedGoal(peer);
            transaction.queue(peer, drop);

            ASSERT_TRUE(Layout::mgr()->endDragTarget());
            EXPECT_FALSE(Layout::mgr()->dragController()->target());
            for (const auto& window : windows) {
                EXPECT_FALSE(pending(window));
                EXPECT_FALSE(ownedBy(window, m_monitor));
                EXPECT_EQ(window->geometricBox(IGeometric::GEOMETRIC_CURRENT), motion);
                EXPECT_EQ(appliedGoal(window), motion);
                transaction.queue(window, drop);
            }
            EXPECT_TRUE(pending(peer));
            EXPECT_EQ(appliedGoal(peer), peerBefore);

            expire(m_monitor);
            for (const auto& window : windows) {
                EXPECT_EQ(appliedGoal(window), drop);
                EXPECT_EQ(window->geometricBox(IGeometric::GEOMETRIC_CURRENT), motion);
                EXPECT_TRUE(window->positionAnimation()->isBeingAnimated());
                EXPECT_TRUE(window->sizeAnimation()->isBeingAnimated());
            }
        }
    }
}

TEST_F(CMonitorWindowTransactionTest, ReentrantDragReleaseDoesNotFlushNewDropGeometry) {
    const auto first  = makeWindow();
    const auto second = makeWindow();
    const auto group  = makeDragGroup(first, second);
    const CBox motion{70, 90, 100, 80};
    const CBox drop{30, 40, 200, 160};
    auto&      transaction = *m_monitor->m_windowTransaction;
    transaction.queue(first, motion);
    transaction.queue(second, motion);
    stageDrag(group->target());
    group->target()->warpPositionSize();

    int  ended    = 0;
    auto listener = Layout::mgr()->dragController()->m_events.ended.listen([&] { ++ended; });
    first->positionAnimation()->setCallbackOnEnd([&](auto) {
        EXPECT_TRUE(Layout::mgr()->endDragTarget());
        transaction.queue(second, drop);
    });

    EXPECT_TRUE(Layout::mgr()->endDragTarget());
    EXPECT_EQ(ended, 1);
    EXPECT_FALSE(Layout::mgr()->dragController()->target());
    EXPECT_TRUE(pending(second));
    EXPECT_EQ(appliedGoal(second), motion);
    EXPECT_EQ(second->geometricBox(IGeometric::GEOMETRIC_CURRENT), motion);

    expire(m_monitor);
    EXPECT_EQ(appliedGoal(second), drop);
    EXPECT_EQ(second->geometricBox(IGeometric::GEOMETRIC_CURRENT), motion);
    EXPECT_TRUE(second->positionAnimation()->isBeingAnimated());
    EXPECT_TRUE(second->sizeAnimation()->isBeingAnimated());
}

TEST_F(CMonitorWindowTransactionTest, DisabledAnimationWarpsOnlyItsOwnGeometryVariable) {
    for (const bool disablePosition : {false, true}) {
        SCOPED_TRACE(disablePosition);
        auto       window   = makeWindow();
        const auto before   = appliedGoal(window);
        auto&      disabled = disablePosition ? window->positionAnimation() : window->sizeAnimation();
        disabled->setConfig(Config::animationTree()->getAnimationPropertyConfig("borderangle"));
        ASSERT_FALSE(disabled->enabled());
        const CBox goal{30, 40, 200, 160};
        m_monitor->m_windowTransaction->queue(window, goal);
        expire(m_monitor);
        EXPECT_EQ(appliedGoal(window), goal);
        EXPECT_EQ(window->position(IGeometric::GEOMETRIC_CURRENT), disablePosition ? goal.pos() : before.pos());
        EXPECT_EQ(window->size(IGeometric::GEOMETRIC_CURRENT), disablePosition ? before.size() : goal.size());
        EXPECT_EQ(window->positionAnimation()->isBeingAnimated(), !disablePosition);
        EXPECT_EQ(window->sizeAnimation()->isBeingAnimated(), disablePosition);
    }
}

TEST_F(CMonitorWindowTransactionTest, DisabledMoveIsVisibleInThePreRenderFrame) {
    auto window = makeWindow();
    window->positionAnimation()->setConfig(Config::animationTree()->getAnimationPropertyConfig("borderangle"));
    ASSERT_FALSE(window->positionAnimation()->enabled());

    const CBox goal{70, 90, 100, 80};
    auto&      transaction = *m_monitor->m_windowTransaction;
    transaction.queue(window, goal);
    transaction.onPreRender();
    EXPECT_EQ(window->geometricBox(IGeometric::GEOMETRIC_CURRENT), goal);
    EXPECT_FALSE(window->positionAnimation()->isBeingAnimated());
    transaction.onPostRender();
}

TEST_F(CMonitorWindowTransactionTest, GestureHandoffAppliesOnlyItsWindowAndDetachesItFromTheBatch) {
    auto       gesture = makeWindow();
    auto       waiting = makeWindow();
    const auto before  = appliedGoal(waiting);
    const CBox goal{30, 40, 200, 160};
    auto&      transaction = *m_monitor->m_windowTransaction;
    transaction.queue(gesture, goal);
    transaction.queue(waiting, goal);

    gesture->flushPendingGeometry();
    EXPECT_EQ(appliedGoal(gesture), goal);
    EXPECT_FALSE(pending(gesture));
    EXPECT_FALSE(ownedBy(gesture, m_monitor));
    EXPECT_EQ(appliedGoal(waiting), before);
    EXPECT_TRUE(pending(waiting));

    const CBox intermediate{50, 60, 140, 120};
    gesture->positionAnimation()->setValueAndWarp(intermediate.pos());
    gesture->sizeAnimation()->setValueAndWarp(intermediate.size());
    expire(m_monitor);
    EXPECT_EQ(appliedGoal(gesture), intermediate);
    EXPECT_EQ(appliedGoal(waiting), goal);
}

TEST_F(CMonitorWindowTransactionTest, RemovingAWindowDiscardsItsGoalWithoutDroppingOtherWindows) {
    auto       removed = makeWindow();
    auto       kept    = makeWindow();
    const auto before  = appliedGoal(removed);
    const CBox goal{10, 20, 200, 160};
    auto&      transaction = *m_monitor->m_windowTransaction;
    transaction.queue(removed, goal);
    transaction.queue(kept, goal);
    transaction.remove(removed);
    EXPECT_FALSE(pending(removed));
    EXPECT_FALSE(ownedBy(removed, m_monitor));
    EXPECT_EQ(removed->geometricBox(IGeometric::GEOMETRIC_GOAL), before);
    EXPECT_TRUE(timer(m_monitor)->armed());
    expire(m_monitor);
    EXPECT_EQ(appliedGoal(removed), before);
    EXPECT_EQ(appliedGoal(kept), goal);
}

TEST_F(CMonitorWindowTransactionTest, ClearDiscardsDeferredApplyAndAllowsAFreshBatch) {
    auto       window = makeWindow();
    const auto before = appliedGoal(window);
    const CBox goal{10, 20, 200, 160};
    auto&      transaction = *m_monitor->m_windowTransaction;
    transaction.queue(window, goal);
    transaction.onPreRender();
    expire(m_monitor);
    transaction.clear();
    transaction.onPostRender();
    EXPECT_EQ(window->geometricBox(IGeometric::GEOMETRIC_GOAL), before);
    EXPECT_FALSE(pending(window));
    EXPECT_FALSE(ownedBy(window, m_monitor));
    EXPECT_FALSE(timer(m_monitor)->armed());

    transaction.queue(window, goal);
    expire(m_monitor);
    EXPECT_EQ(appliedGoal(window), goal);
    EXPECT_FALSE(pending(window));
}

TEST_F(CMonitorWindowTransactionTest, SameBoxMigrationTransfersOwnershipAndWarpAndIgnoresOldCleanup) {
    auto       window = makeWindow();
    auto       next   = makeMonitor();
    const auto before = appliedGoal(window);
    const CBox latest{50, 60, 300, 240};
    m_monitor->m_windowTransaction->queue(window, latest);
    window->finishAnimation();
    window->m_monitor = next;
    next->m_windowTransaction->queue(window, latest);
    EXPECT_FALSE(timer(m_monitor)->armed());
    EXPECT_TRUE(ownedBy(window, next));
    m_monitor->m_windowTransaction->remove(window);
    m_monitor->m_windowTransaction->clear();
    EXPECT_TRUE(pending(window));
    EXPECT_EQ(appliedGoal(window), before);
    expire(next);
    EXPECT_EQ(appliedGoal(window), latest);
    EXPECT_EQ(window->geometricBox(IGeometric::GEOMETRIC_CURRENT), latest);
    EXPECT_FALSE(pending(window));
}

TEST_F(CMonitorWindowTransactionTest, UnmappedAndDestroyedWindowsAreSkippedWithoutHoldingTheBatch) {
    auto       unmapped  = makeWindow();
    auto       destroyed = makeWindow();
    auto       kept      = makeWindow();
    const auto before    = appliedGoal(unmapped);
    const CBox goal{10, 20, 200, 160};
    auto&      transaction = *m_monitor->m_windowTransaction;
    transaction.queue(unmapped, goal);
    transaction.queue(destroyed, goal);
    transaction.queue(kept, goal);
    unmap(unmapped);
    PHLWINDOWREF weak = destroyed;
    destroyed.reset();
    EXPECT_TRUE(weak.expired());
    expire(m_monitor);
    EXPECT_EQ(appliedGoal(unmapped), before);
    EXPECT_FALSE(pending(unmapped));
    EXPECT_EQ(appliedGoal(kept), goal);
    EXPECT_FALSE(timer(m_monitor)->armed());
}

TEST_F(CMonitorWindowTransactionTest, DestructionDiscardsGoalsAndCancelsExternallyHeldTimer) {
    auto       window = makeWindow();
    const auto before = appliedGoal(window);
    m_monitor->m_windowTransaction->queue(window, {10, 20, 200, 160});
    auto timeout = timer(m_monitor);
    timeout->updateTimeout(-1ms);
    m_monitor->m_windowTransaction.reset();
    EXPECT_TRUE(timeout->cancelled());
    EXPECT_FALSE(timeout->armed());
    EXPECT_FALSE(pending(window));
    EXPECT_EQ(window->geometricBox(IGeometric::GEOMETRIC_GOAL), before);
    EventLoop::mgr()->onTimerFire();
    EXPECT_EQ(appliedGoal(window), before);
}

TEST_F(CMonitorWindowTransactionTest, ReentrantAnimationCallbackQueuesANewBatchWithoutApplyingItEarly) {
    auto       first     = makeWindow();
    auto       second    = makeWindow();
    const auto workspace = makeWorkspace(true);
    first->m_workspace = second->m_workspace = workspace;
    m_monitor->m_enabled                     = true;
    first->presentation().stageFullscreen();
    second->presentation().stageFullscreen();
    const auto before = appliedGoal(second);
    const CBox firstGoal{30, 40, 100, 80}, latest{70, 80, 100, 80};
    auto&      transaction = *m_monitor->m_windowTransaction;
    transaction.queue(first, firstGoal);
    transaction.queue(second, {50, 60, 100, 80});
    int callbacks = 0;
    first->positionAnimation()->setCallbackOnBegin([&](auto) {
        ++callbacks;
        transaction.queue(second, latest);
    });
    transaction.onPreRender();
    EXPECT_EQ(callbacks, 1);
    EXPECT_EQ(appliedGoal(first), firstGoal);
    EXPECT_EQ(appliedGoal(second), before);
    EXPECT_EQ(second->geometricBox(IGeometric::GEOMETRIC_GOAL), latest);
    EXPECT_TRUE(ownedBy(second, m_monitor));
    EXPECT_TRUE(workspace->m_fullscreenPresentation);
    transaction.onPostRender();
    transaction.onPreRender();
    EXPECT_EQ(appliedGoal(second), latest);
    EXPECT_FALSE(pending(second));
    EXPECT_FALSE(workspace->m_fullscreenPresentation);
    transaction.onPostRender();
}

TEST_F(CMonitorWindowTransactionTest, DestructionDuringApplyDiscardsTheRestOfTheDetachedBatch) {
    auto       first        = makeWindow();
    auto       second       = makeWindow();
    const auto secondBefore = appliedGoal(second);
    const CBox goal{30, 40, 100, 80};
    m_monitor->m_windowTransaction->queue(first, goal);
    m_monitor->m_windowTransaction->queue(second, goal);
    auto timeout = timer(m_monitor);
    first->positionAnimation()->setCallbackOnBegin([&](auto) { m_monitor->m_windowTransaction.reset(); });
    m_monitor->m_windowTransaction->onPreRender();
    EXPECT_FALSE(m_monitor->m_windowTransaction);
    EXPECT_TRUE(timeout->cancelled());
    EXPECT_FALSE(pending(first));
    EXPECT_FALSE(pending(second));
    EXPECT_EQ(appliedGoal(first), goal);
    EXPECT_EQ(second->geometricBox(IGeometric::GEOMETRIC_GOAL), secondBefore);
}

TEST_F(CMonitorWindowTransactionTest, DestructionDuringRemovalReleasesRemainingGeometryAndCloseHolds) {
    const auto workspace = makeWorkspace(true);
    auto       removed   = makeWindow();
    auto       survivor  = makeWindow();
    auto       closed    = makeWindow();
    removed->m_workspace = survivor->m_workspace = closed->m_workspace = workspace;
    m_monitor->m_enabled                                               = true;
    removed->presentation().stageFullscreen();
    removed->presentation().setFullscreenAlpha(0.5F);
    m_monitor->m_windowTransaction->queue(survivor, {10, 20, 200, 160});
    const auto fadeout = closeSnapshot(closed);
    const auto timeout = timer(m_monitor);
    ASSERT_TRUE(fadeout);
    ASSERT_FALSE(fadeout->done());
    int callbacks = 0;
    removed->presentation().alpha(WINDOW_ALPHA_FULLSCREEN)->setCallbackOnBegin([&](auto) {
        ++callbacks;
        m_monitor->m_windowTransaction.reset();
    });

    m_monitor->m_windowTransaction->remove(removed);
    EXPECT_EQ(callbacks, 1);
    EXPECT_FALSE(m_monitor->m_windowTransaction);
    EXPECT_TRUE(timeout->cancelled());
    EXPECT_FALSE(pending(removed));
    EXPECT_FALSE(pending(survivor));
    EXPECT_FALSE(workspace->m_fullscreenPresentation);
    EXPECT_TRUE(fadeout->done());
}

TEST_F(CMonitorWindowTransactionTest, RemovalPreservesReplacementBatchQueuedByDeferredAlpha) {
    const auto workspace = makeWorkspace(true);
    auto       removed   = makeWindow();
    auto       next      = makeWindow();
    removed->m_workspace = next->m_workspace = workspace;
    m_monitor->m_enabled                     = true;
    removed->presentation().stageFullscreen();
    removed->presentation().setFullscreenAlpha(0.5F);
    const CBox goal{10, 20, 200, 160};
    int        callbacks = 0;
    removed->presentation().alpha(WINDOW_ALPHA_FULLSCREEN)->setCallbackOnBegin([&](auto) {
        ++callbacks;
        m_monitor->m_windowTransaction->queue(next, goal);
    });

    m_monitor->m_windowTransaction->remove(removed);
    EXPECT_EQ(callbacks, 1);
    EXPECT_FALSE(pending(removed));
    EXPECT_TRUE(ownedBy(next, m_monitor));
    EXPECT_TRUE(timer(m_monitor)->armed());
    EXPECT_TRUE(workspace->m_fullscreenPresentation);
    expire(m_monitor);
    EXPECT_EQ(appliedGoal(next), goal);
    EXPECT_FALSE(pending(next));
    EXPECT_FALSE(workspace->m_fullscreenPresentation);
}

TEST_F(CMonitorWindowTransactionTest, IncomingWorkspaceAndBothTileSizesPublishTogether) {
    for (const int order : {0, 1, 2}) {
        SCOPED_TRACE(order);
        const auto active   = makeWorkspace(true);
        const auto hidden   = makeWorkspace(false);
        auto       first    = makeWindow({0, 0, 400, 300});
        auto       second   = makeWindow({0, 0, 400, 300});
        first->m_workspace  = active;
        second->m_workspace = hidden;
        m_monitor->m_size   = {400, 300};
        second->presentation().alpha(WINDOW_ALPHA_MOVE_FROM_WORKSPACE)->setConfig(Config::animationTree()->getAnimationPropertyConfig("borderangle"));

        stageWorkspace(second, active);
        const CBox firstGoal{0, 0, 200, 300}, secondGoal{200, 0, 200, 300};
        auto&      transaction = *m_monitor->m_windowTransaction;
        transaction.queue(first, firstGoal);
        transaction.queue(second, secondGoal);
        first->finishAnimation();
        second->finishAnimation();
        commit(order == 1 ? second : first, {200, 300}, {200, 300});
        transaction.onPreRender();
        EXPECT_EQ(second->m_workspace, active);
        EXPECT_FALSE(second->presentation().visibleOn(m_monitor));
        EXPECT_EQ(first->size(IGeometric::GEOMETRIC_CURRENT), Vector2D(400, 300));
        transaction.onPostRender();

        if (order == 2)
            expire(m_monitor);
        else
            commit(order == 1 ? first : second, {200, 300}, {200, 300});
        transaction.onPreRender();
        EXPECT_TRUE(second->presentation().visibleOn(m_monitor));
        EXPECT_EQ(first->geometricBox(IGeometric::GEOMETRIC_CURRENT), firstGoal);
        EXPECT_EQ(second->geometricBox(IGeometric::GEOMETRIC_CURRENT), secondGoal);
        EXPECT_FLOAT_EQ(second->presentation().alphaValue(WINDOW_ALPHA_MOVE_FROM_WORKSPACE), 1.F);
        transaction.onPostRender();
    }
}

TEST_F(CMonitorWindowTransactionTest, SameBoxWorkspaceChangeWaitsForTheBatchWithoutAnotherBuffer) {
    const auto active     = makeWorkspace(true);
    const auto hidden     = makeWorkspace(false);
    auto       incoming   = makeWindow();
    auto       resized    = makeWindow();
    incoming->m_workspace = hidden;
    stageWorkspace(incoming, active);
    const auto before = appliedGoal(incoming);
    const CBox goal{0, 0, 200, 160};
    auto&      transaction = *m_monitor->m_windowTransaction;
    transaction.queue(resized, goal);
    transaction.onPreRender();
    EXPECT_EQ(incoming->presentation().workspace(), hidden);
    transaction.onPostRender();
    commit(resized, goal.size(), goal.size());
    EXPECT_EQ(incoming->presentation().workspace(), active);
    EXPECT_EQ(appliedGoal(incoming), before);
    EXPECT_FALSE(pending(incoming));
}

TEST_F(CMonitorWindowTransactionTest, WorkspaceSupersessionAndMonitorTransferRetainThePresentedSource) {
    auto       hidden       = makeWorkspace(false);
    const auto intermediate = makeWorkspace(true);
    const auto nextMonitor  = makeMonitor();
    const auto destination  = makeWorkspace(true, nextMonitor);
    auto       window       = makeWindow();
    window->m_workspace     = hidden;
    PHLWORKSPACEREF source  = hidden;
    stageWorkspace(window, intermediate);
    stageWorkspace(window, destination);
    const CBox goal{20, 30, 300, 240};
    nextMonitor->m_windowTransaction->queue(window, goal);
    hidden.reset();
    EXPECT_TRUE(source);
    EXPECT_EQ(window->presentation().workspace(), source.lock());
    EXPECT_EQ(window->presentation().monitor(), m_monitor);
    m_monitor->m_windowTransaction->clear();
    EXPECT_EQ(window->presentation().workspace(), source.lock());
    expire(nextMonitor);
    EXPECT_EQ(window->presentation().workspace(), destination);
    EXPECT_EQ(window->presentation().monitor(), nextMonitor);
    EXPECT_TRUE(source.expired());
    EXPECT_EQ(appliedGoal(window), goal);
}

TEST_F(CMonitorWindowTransactionTest, PresentedFullscreenModeFilterSurvivesPublication) {
    using namespace Fullscreen;
    const auto workspace = Workspace::CRegularWorkspace::create(Workspace::SWorkspaceNumberedID{9}, m_monitor, "transaction");
    auto       window    = makeWindow();
    window->m_workspace  = workspace;
    window->windowTarget()->setSpaceGhost(workspace->space());
    m_monitor->m_enabled = true;
    const auto handler   = workspace->space()->algorithm()->tiledAlgo()->getFSHandler();
    const auto check     = [&](eFullscreenMode mode) {
        EXPECT_EQ(controller()->getPresentedFullscreenModes(window).internal, mode);
        EXPECT_EQ(controller()->isPresentedFullscreen(window), mode != FSMODE_NONE);
        EXPECT_EQ(controller()->getPresentedFullscreenWindow(workspace), mode == FSMODE_NONE ? nullptr : window);
        for (const auto filter : {FSMODE_MAXIMIZED, FSMODE_FULLSCREEN}) {
            EXPECT_EQ(controller()->getPresentedFullscreenWindow(workspace, filter), mode == filter ? window : nullptr);
            EXPECT_EQ(controller()->isPresentedFullscreen(window, filter), mode == filter);
        }
    };

    check(FSMODE_NONE);
    for (const auto mode : {FSMODE_FULLSCREEN, FSMODE_MAXIMIZED, FSMODE_NONE}) {
        SCOPED_TRACE(mode);
        const auto beforeMode = controller()->getFullscreenModes(window).internal;
        window->presentation().stageFullscreen();
        handler->setTargetFullscreenModeInternal(window->windowTarget(), mode);
        check(beforeMode);
        expire(m_monitor);
        check(mode);
    }
}

TEST_F(CMonitorWindowTransactionTest, FullscreenClassificationAndPeerOpacityWaitForGeometry) {
    using namespace Fullscreen;
    *CConfigValue<Config::FLOAT>("decoration:fullscreen_opacity").ptr() = 0.4F;
    for (const bool entering : {false, true}) {
        SCOPED_TRACE(entering);
        const auto workspace = Workspace::CRegularWorkspace::create(Workspace::SWorkspaceNumberedID{9}, m_monitor, "transaction");
        workspace->setVisible(true);
        m_monitor->m_enabled         = true;
        m_monitor->m_size            = {400, 300};
        m_monitor->m_activeWorkspace = workspace;
        // Register these windows so the real fullscreen fade visits the peer.
        auto window = makeWindow({10, 20, 100, 80}, true);
        auto peer   = makeWindow({10, 20, 100, 80}, true);
        for (const auto& w : {window, peer}) {
            w->m_workspace = workspace;
            w->windowTarget()->setSpaceGhost(workspace->space());
            w->presentation().alpha(WINDOW_ALPHA_FULLSCREEN)->setConfig(Config::animationTree()->getAnimationPropertyConfig("borderangle"));
        }
        const auto handler    = workspace->space()->algorithm()->tiledAlgo()->getFSHandler();
        const auto beforeMode = entering ? FSMODE_NONE : FSMODE_FULLSCREEN;
        const auto afterMode  = entering ? FSMODE_FULLSCREEN : FSMODE_NONE;
        handler->setTargetFullscreenModeInternal(window->windowTarget(), beforeMode);
        handler->setNoMembersAboveFullscreen();
        Animation::Workspace::applyFullscreenFade(workspace);
        window->presentation().alpha(WINDOW_ALPHA_ACTIVE)->setConfig(Config::animationTree()->getAnimationPropertyConfig("borderangle"));
        window->presentation().refreshValues();
        window->presentation().alpha(WINDOW_ALPHA_ACTIVE)->warp();
        const auto before = appliedGoal(window);
        const CBox goal   = entering ? CBox{0, 0, 400, 300} : CBox{20, 30, 200, 160};

        window->presentation().stageFullscreen();
        handler->setTargetFullscreenModeInternal(window->windowTarget(), afterMode);
        handler->setNoMembersAboveFullscreen();
        Animation::Workspace::setFullscreenFadeAnimation(workspace, entering ? Animation::Workspace::ANIMATION_TYPE_IN : Animation::Workspace::ANIMATION_TYPE_OUT);
        m_monitor->m_windowTransaction->queue(window, goal);
        window->finishAnimation();
        m_monitor->m_windowTransaction->onPreRender();
        EXPECT_EQ(controller()->getFullscreenModes(window).internal, afterMode);
        EXPECT_EQ(controller()->getPresentedFullscreenModes(window).internal, beforeMode);
        EXPECT_EQ(controller()->isPresentedFullscreen(window), !entering);
        EXPECT_EQ(controller()->isAllowedOverFullscreen(peer), !entering);
        EXPECT_EQ(controller()->isAllowedOverPresentedFullscreen(peer), entering);
        EXPECT_EQ(peer->isBlockedByFullscreen(), entering);
        EXPECT_EQ(controller()->getPresentedFullscreenModes(workspace).internal, beforeMode);
        EXPECT_EQ(window->geometricBox(IGeometric::GEOMETRIC_CURRENT), before);
        EXPECT_FLOAT_EQ(peer->presentation().alphaValue(WINDOW_ALPHA_FULLSCREEN), entering ? 1.F : 0.F);
        EXPECT_FLOAT_EQ(window->presentation().alphaValue(WINDOW_ALPHA_ACTIVE), entering ? 1.F : 0.4F);
        EXPECT_EQ(window->presentation().renderBorderSize() > 0, entering);
        commit(window, goal.size(), goal.size());
        EXPECT_EQ(controller()->getPresentedFullscreenModes(window).internal, beforeMode);
        m_monitor->m_windowTransaction->onPostRender();
        EXPECT_EQ(window->geometricBox(IGeometric::GEOMETRIC_CURRENT), goal);
        EXPECT_EQ(controller()->getPresentedFullscreenModes(window).internal, afterMode);
        EXPECT_EQ(controller()->isPresentedFullscreen(window), entering);
        EXPECT_EQ(controller()->isAllowedOverPresentedFullscreen(peer), !entering);
        EXPECT_EQ(controller()->getPresentedFullscreenModes(workspace).internal, afterMode);
        EXPECT_FLOAT_EQ(peer->presentation().alphaValue(WINDOW_ALPHA_FULLSCREEN), entering ? 0.F : 1.F);
        EXPECT_FLOAT_EQ(window->presentation().alphaValue(WINDOW_ALPHA_ACTIVE), entering ? 0.4F : 1.F);
        EXPECT_EQ(window->presentation().renderBorderSize() > 0, !entering);
        Desktop::windowState()->clear();
    }
}

TEST_F(CMonitorWindowTransactionTest, WorkspaceOffsetUsesFullscreenStatePublishedWithGeometry) {
    using namespace Fullscreen;
    for (const bool entering : {false, true}) {
        SCOPED_TRACE(entering);
        const auto workspace = Workspace::CRegularWorkspace::create(Workspace::SWorkspaceNumberedID{9}, m_monitor, "transaction");
        workspace->setVisible(true);
        workspace->m_renderOffset->setValueAndWarp({200, 0});
        m_monitor->m_enabled         = true;
        m_monitor->m_size            = {400, 300};
        m_monitor->m_activeWorkspace = workspace;
        auto window                  = makeWindow({-20, 20, 100, 80});
        window->m_workspace          = workspace;
        window->windowTarget()->setSpaceGhost(workspace->space());
        window->windowTarget()->setFloatingInitial(true);
        auto& presentation = window->presentation();
        presentation.onWorkspaceAnimUpdate();
        ASSERT_GT(presentation.floatingOffset().x, 0);
        const auto handler = workspace->space()->algorithm()->floatingAlgo()->getFSHandler();
        handler->setTargetFullscreenModeInternal(window->windowTarget(), entering ? FSMODE_NONE : FSMODE_FULLSCREEN);
        presentation.onWorkspaceAnimUpdate();
        const auto before = presentation.floatingOffset();

        presentation.stageFullscreen();
        handler->setTargetFullscreenModeInternal(window->windowTarget(), entering ? FSMODE_FULLSCREEN : FSMODE_NONE);
        auto&      transaction = *m_monitor->m_windowTransaction;
        const CBox goal{-20, 20, 200, 160};
        transaction.queue(window, goal);
        window->finishAnimation();
        transaction.onPreRender();
        presentation.onWorkspaceAnimUpdate();
        EXPECT_EQ(presentation.floatingOffset(), before);
        commit(window, goal.size(), goal.size());
        presentation.onWorkspaceAnimUpdate();
        EXPECT_EQ(presentation.floatingOffset(), before);
        transaction.onPostRender();

        presentation.onWorkspaceAnimUpdate();
        EXPECT_EQ(window->geometricBox(IGeometric::GEOMETRIC_CURRENT), goal);
        if (entering)
            EXPECT_EQ(presentation.floatingOffset(), Vector2D{});
        else
            EXPECT_GT(presentation.floatingOffset().x, 0);
    }
}

TEST_F(CMonitorWindowTransactionTest, WorkspaceFadeCompletesBeforeReturningFromAHiddenWorkspace) {
    m_monitor->m_id = 1;
    for (const bool animated : {false, true}) {
        SCOPED_TRACE(animated);
        const auto active   = makeWorkspace(true);
        const auto hidden   = makeWorkspace(false);
        auto       window   = makeWindow();
        window->m_workspace = active;
        auto& presentation  = window->presentation();
        for (const auto channel : {WINDOW_ALPHA_MOVE_TO_WORKSPACE, WINDOW_ALPHA_MOVE_FROM_WORKSPACE})
            presentation.alpha(channel)->setConfig(Config::animationTree()->getAnimationPropertyConfig(animated ? "fade" : "borderangle"));

        stageWorkspace(window, hidden);
        auto& transaction = *m_monitor->m_windowTransaction;
        transaction.onPreRender();
        transaction.onPostRender();
        if (animated) {
            EXPECT_TRUE(presentation.movingFromMonitor());
            EXPECT_FLOAT_EQ(presentation.alpha(WINDOW_ALPHA_MOVE_TO_WORKSPACE)->goal(), 0.F);
            presentation.alpha(WINDOW_ALPHA_MOVE_TO_WORKSPACE)->warp();
        }
        EXPECT_FALSE(presentation.movingFromMonitor());
        EXPECT_FLOAT_EQ(presentation.alphaValue(WINDOW_ALPHA_MOVE_TO_WORKSPACE), 1.F);

        stageWorkspace(window, active);
        EXPECT_EQ(presentation.workspace(), hidden);
        transaction.onPreRender();
        transaction.onPostRender();
        presentation.alpha(WINDOW_ALPHA_MOVE_FROM_WORKSPACE)->warp();
        EXPECT_EQ(presentation.workspace(), active);
        EXPECT_FLOAT_EQ(presentation.alphaValue(WINDOW_ALPHA_MOVE_FROM_WORKSPACE), 1.F);
        EXPECT_FLOAT_EQ(presentation.alphaValue(WINDOW_ALPHA_MOVE_TO_WORKSPACE), 1.F);
    }
}

TEST_F(CMonitorWindowTransactionTest, TransferredFullscreenHoldsWaitForBothBatchesWithoutTakingUnrelatedWorkspaces) {
    for (const bool destinationFirst : {false, true}) {
        SCOPED_TRACE(destinationFirst);
        const auto source      = makeWorkspace(true);
        const auto unrelated   = makeWorkspace(false);
        const auto nextMonitor = makeMonitor();
        const auto destination = makeWorkspace(true, nextMonitor);
        auto       moved       = makeWindow({10, 20, 100, 80}, true);
        auto       peer        = makeWindow({10, 20, 100, 80}, true);
        auto       other       = makeWindow({10, 20, 100, 80}, true);
        moved->m_workspace = peer->m_workspace = source;
        other->m_workspace                     = unrelated;
        m_monitor->m_enabled = nextMonitor->m_enabled = true;
        moved->presentation().stageFullscreen();
        other->presentation().stageFullscreen();
        stageWorkspace(moved, destination);
        const CBox goal{10, 20, 200, 160};
        nextMonitor->m_windowTransaction->queue(moved, goal);
        m_monitor->m_windowTransaction->queue(peer, goal);
        m_monitor->m_windowTransaction->queue(other, goal);

        expire(destinationFirst ? nextMonitor : m_monitor);
        EXPECT_TRUE(source->m_fullscreenPresentation);
        EXPECT_EQ(!!unrelated->m_fullscreenPresentation, destinationFirst);
        expire(destinationFirst ? m_monitor : nextMonitor);
        EXPECT_FALSE(source->m_fullscreenPresentation);
        EXPECT_FALSE(unrelated->m_fullscreenPresentation);
        EXPECT_EQ(moved->presentation().workspace(), destination);
        EXPECT_EQ(appliedGoal(moved), goal);
        EXPECT_EQ(appliedGoal(peer), goal);
        Desktop::windowState()->clear();
    }
}

TEST_F(CMonitorWindowTransactionTest, FullscreenGestureFlushPublishesPeerPresentationToo) {
    const auto workspace = makeWorkspace(true);
    auto       window    = makeWindow({10, 20, 100, 80}, true);
    auto       peer      = makeWindow({10, 20, 100, 80}, true);
    window->m_workspace = peer->m_workspace = workspace;
    m_monitor->m_enabled                    = true;
    window->presentation().stageFullscreen();
    const CBox goal{0, 0, 200, 160};
    m_monitor->m_windowTransaction->queue(window, goal);
    window->flushPendingGeometry();
    EXPECT_FALSE(workspace->m_fullscreenPresentation);
    EXPECT_FALSE(window->presentation().hasPendingState());
    EXPECT_FALSE(peer->presentation().hasPendingState());
    EXPECT_EQ(appliedGoal(window), goal);
    EXPECT_FALSE(timer(m_monitor)->armed());
}

TEST_F(CMonitorWindowTransactionTest, CancellationReleasesHeldWorkspaceAndFullscreenState) {
    for (const bool clear : {false, true}) {
        SCOPED_TRACE(clear);
        auto       source      = makeWorkspace(false);
        const auto destination = makeWorkspace(true);
        auto       window      = makeWindow();
        window->m_workspace    = source;
        m_monitor->m_enabled   = true;
        window->presentation().stageFullscreen();
        stageWorkspace(window, destination);
        const PHLWORKSPACEREF previous = source;
        source.reset();
        if (clear)
            m_monitor->m_windowTransaction->clear();
        else {
            unmap(window);
            m_monitor->m_windowTransaction->remove(window);
        }
        EXPECT_TRUE(previous.expired());
        EXPECT_FALSE(window->presentation().hasPendingState());
        EXPECT_FALSE(pending(window));
        EXPECT_EQ(window->presentation().workspace(), destination);
        EXPECT_FALSE(timer(m_monitor)->armed());
    }
}

TEST_F(CMonitorWindowTransactionTest, NestedReleasePublishesTheLastSharedFullscreenHold) {
    const auto source      = makeWorkspace(true);
    const auto unrelated   = makeWorkspace(false);
    const auto nextMonitor = makeMonitor();
    const auto destination = makeWorkspace(true, nextMonitor);
    auto       moved       = makeWindow({10, 20, 100, 80}, true);
    auto       peer        = makeWindow({10, 20, 100, 80}, true);
    auto       other       = makeWindow({10, 20, 100, 80}, true);
    moved->m_workspace = peer->m_workspace = source;
    other->m_workspace                     = unrelated;
    m_monitor->m_enabled = nextMonitor->m_enabled = true;
    for (const auto& window : {peer, other})
        window->presentation().alpha(WINDOW_ALPHA_FULLSCREEN)->setValueAndWarp(0.F);
    moved->presentation().stageFullscreen();
    other->presentation().stageFullscreen();
    stageWorkspace(moved, destination);
    const CBox goal{10, 20, 200, 160};
    nextMonitor->m_windowTransaction->queue(moved, goal);
    int callbacks = 0;
    other->presentation().alpha(WINDOW_ALPHA_FULLSCREEN)->setCallbackOnBegin([&](auto) {
        ++callbacks;
        nextMonitor->m_windowTransaction->clear();
    });
    expire(m_monitor);
    EXPECT_EQ(callbacks, 1);
    EXPECT_FALSE(source->m_fullscreenPresentation);
    EXPECT_FALSE(unrelated->m_fullscreenPresentation);
    EXPECT_FLOAT_EQ(peer->presentation().alpha(WINDOW_ALPHA_FULLSCREEN)->goal(), 1.F);
}

TEST_F(CMonitorWindowTransactionTest, ClearingPreservesADeadlineQueuedByDeferredAlpha) {
    const auto workspace = makeWorkspace(true);
    auto       window    = makeWindow({10, 20, 100, 80}, true);
    window->m_workspace  = workspace;
    m_monitor->m_enabled = true;
    window->presentation().stageFullscreen();
    window->presentation().setFullscreenAlpha(0.5F);
    const CBox goal{10, 20, 200, 160};
    int        callbacks = 0;
    window->presentation().alpha(WINDOW_ALPHA_FULLSCREEN)->setCallbackOnBegin([&](auto) {
        if (++callbacks == 1)
            m_monitor->m_windowTransaction->queue(window, goal);
    });
    m_monitor->m_windowTransaction->clear();
    EXPECT_EQ(callbacks, 1);
    EXPECT_TRUE(pending(window));
    EXPECT_TRUE(timer(m_monitor)->armed());
    EXPECT_TRUE(workspace->m_fullscreenPresentation);
    expire(m_monitor);
    EXPECT_EQ(appliedGoal(window), goal);
    EXPECT_FALSE(pending(window));
    EXPECT_FALSE(workspace->m_fullscreenPresentation);
}

TEST_F(CMonitorWindowTransactionTest, DisabledCloseWaitsForReplacementGeometryWithoutAnExtraAnimationTick) {
    for (const int disabledBy : {0, 1, 2}) {
        for (const bool timeout : {false, true}) {
            SCOPED_TRACE(::testing::Message() << "disabledBy=" << disabledBy << ", timeout=" << timeout);
            *CConfigValue<Config::BOOL>("animations:enabled").ptr() = disabledBy != 0;
            Config::animationTree()->setConfigForNode("windows", disabledBy != 2, 8.F, "default");
            Config::animationTree()->setConfigForNode("fadeOut", disabledBy != 2, 8.F, "default");
            const auto workspace = makeWorkspace(true);
            auto       closed    = makeWindow({200, 0, 200, 300});
            auto       survivor  = makeWindow({0, 0, 200, 300});
            closed->m_workspace = survivor->m_workspace = workspace;
            if (disabledBy == 1) {
                closed->m_ruleApplicator->noAnim().set(true, Desktop::Types::PRIORITY_SET_PROP);
                survivor->m_ruleApplicator->noAnim().set(true, Desktop::Types::PRIORITY_SET_PROP);
            }
            const auto oldBox = appliedGoal(survivor);
            const CBox goal{0, 0, 400, 300};
            auto&      transaction = *m_monitor->m_windowTransaction;
            transaction.queue(survivor, goal);
            if (timeout)
                timer(m_monitor)->updateTimeout(-1ms);
            auto fadeout = closeSnapshot(closed);
            ASSERT_TRUE(fadeout);
            const auto                     snapshotBox = fadeout->geometricBox(IGeometric::GEOMETRIC_CURRENT);
            const WP<Render::IFramebuffer> snapshot    = fadeout->framebuffer();
            const PHLWINDOWREF             closedRef   = closed;
            closed.reset();
            EXPECT_TRUE(closedRef.expired());

            Animation::mgr()->tick();
            Desktop::fadingOutState()->cleanupForMonitor(m_monitor);
            transaction.onPreRender();
            EXPECT_EQ(survivor->geometricBox(IGeometric::GEOMETRIC_CURRENT), oldBox);
            EXPECT_EQ(fadeout->geometricBox(IGeometric::GEOMETRIC_CURRENT), snapshotBox);
            EXPECT_FLOAT_EQ(fadeout->alpha(), 1.F);
            EXPECT_FALSE(fadeout->done());
            EXPECT_TRUE(transaction.hasPendingPresentation());
            EXPECT_EQ(Desktop::fadingOutState()->fadeouts().size(), 1U);
            if (timeout) {
                EXPECT_TRUE(timer(m_monitor)->passed());
                EventLoop::mgr()->onTimerFire();
            } else
                commit(survivor, goal.size(), goal.size());
            EXPECT_FLOAT_EQ(fadeout->alpha(), 1.F);
            transaction.onPostRender();
            EXPECT_EQ(survivor->geometricBox(IGeometric::GEOMETRIC_CURRENT), goal);
            EXPECT_TRUE(fadeout->done());
            EXPECT_FLOAT_EQ(fadeout->alpha(), 0.F);
            EXPECT_FALSE(transaction.hasPendingPresentation());
            EXPECT_FALSE(timer(m_monitor)->armed());
            Desktop::fadingOutState()->cleanupForMonitor(m_monitor);
            fadeout.reset();
            EXPECT_TRUE(snapshot.expired());
        }
    }
}

TEST_F(CMonitorWindowTransactionTest, CloseWithoutAReplacementResizeDoesNotWaitOnOtherWorkspacesOrMoves) {
    *CConfigValue<Config::BOOL>("animations:enabled").ptr() = false;
    const auto workspace                                    = makeWorkspace(true);
    const auto unrelated                                    = makeWorkspace(false);
    auto       closed                                       = makeWindow();
    auto       moved                                        = makeWindow();
    auto       resized                                      = makeWindow();
    closed->m_workspace = moved->m_workspace = workspace;
    resized->m_workspace                     = unrelated;
    auto& transaction                        = *m_monitor->m_windowTransaction;
    transaction.queue(moved, {30, 40, 100, 80});
    transaction.queue(resized, {0, 0, 200, 160});
    const auto fadeout = closeSnapshot(closed);
    ASSERT_TRUE(fadeout);
    EXPECT_TRUE(fadeout->done());
    EXPECT_TRUE(Desktop::fadingOutState()->fadeouts().empty());
    EXPECT_FALSE(transaction.hasPendingPresentation());
    EXPECT_TRUE(pending(resized));
}

TEST_F(CMonitorWindowTransactionTest, ConsecutiveClosesKeepTheirSnapshotsAndTheOriginalDeadline) {
    *CConfigValue<Config::BOOL>("animations:enabled").ptr() = false;
    const auto workspace                                    = makeWorkspace(true);
    auto       first                                        = makeWindow();
    auto       second                                       = makeWindow();
    auto       survivor                                     = makeWindow();
    first->m_workspace = second->m_workspace = survivor->m_workspace = workspace;
    auto& transaction                                                = *m_monitor->m_windowTransaction;
    transaction.queue(second, {0, 0, 200, 160});
    const auto firstFadeout = closeSnapshot(first);
    timer(m_monitor)->updateTimeout(-1ms);
    transaction.beginLayoutUpdate();
    transaction.remove(second);
    EXPECT_FLOAT_EQ(firstFadeout->alpha(), 1.F);
    EXPECT_TRUE(timer(m_monitor)->passed());
    const CBox goal{0, 0, 400, 160};
    transaction.queue(survivor, goal);
    const auto secondFadeout = closeSnapshot(second);
    transaction.endLayoutUpdate();
    EXPECT_TRUE(timer(m_monitor)->passed());
    EXPECT_FLOAT_EQ(firstFadeout->alpha(), 1.F);
    EXPECT_FLOAT_EQ(secondFadeout->alpha(), 1.F);
    EventLoop::mgr()->onTimerFire();
    EXPECT_EQ(appliedGoal(survivor), goal);
    EXPECT_TRUE(firstFadeout->done());
    EXPECT_TRUE(secondFadeout->done());
}

TEST_F(CMonitorWindowTransactionTest, RemovingTheLastMatchingResizeReleasesCloseEvenWithOtherPendingWork) {
    *CConfigValue<Config::BOOL>("animations:enabled").ptr() = false;
    const auto workspace                                    = makeWorkspace(true);
    auto       closed                                       = makeWindow();
    auto       survivor                                     = makeWindow();
    auto       unrelated                                    = makeWindow();
    closed->m_workspace = survivor->m_workspace = workspace;
    unrelated->m_workspace                      = makeWorkspace(false);
    auto&      transaction                      = *m_monitor->m_windowTransaction;
    const CBox goal{0, 0, 200, 160};
    transaction.queue(survivor, goal);
    transaction.queue(unrelated, goal);
    const auto fadeout = closeSnapshot(closed);
    transaction.remove(survivor);
    EXPECT_TRUE(fadeout->done());
    EXPECT_TRUE(pending(unrelated));
    EXPECT_TRUE(timer(m_monitor)->armed());
}

TEST_F(CMonitorWindowTransactionTest, CancelledOrDestroyedTransactionsDiscardTheirCloseSnapshots) {
    for (const int cancellation : {0, 1, 2}) {
        SCOPED_TRACE(cancellation);
        const auto monitor   = makeMonitor();
        const auto workspace = makeWorkspace(true, monitor);
        auto       closed    = makeWindow();
        auto       survivor  = makeWindow();
        closed->m_monitor = survivor->m_monitor = monitor;
        closed->m_workspace = survivor->m_workspace = workspace;
        const auto before                           = appliedGoal(survivor);
        const CBox goal{0, 0, 200, 160};
        monitor->m_windowTransaction->queue(survivor, goal);
        const auto fadeout = closeSnapshot(closed);
        ASSERT_FALSE(fadeout->done());
        if (cancellation == 2) {
            survivor->positionAnimation()->setCallbackOnBegin([&](auto) { monitor->m_windowTransaction.reset(); });
            expire(monitor);
        } else if (cancellation == 1)
            monitor->m_windowTransaction.reset();
        else
            monitor->m_windowTransaction->clear();
        EXPECT_TRUE(fadeout->done());
        EXPECT_FLOAT_EQ(fadeout->alpha(), 0.F);
        EXPECT_EQ(appliedGoal(survivor), cancellation == 2 ? goal : before);
        Desktop::fadingOutState()->cleanupForMonitor(monitor);
        EXPECT_TRUE(Desktop::fadingOutState()->fadeouts().empty());
    }
}

TEST_F(CMonitorWindowTransactionTest, RequeuedReplacementRetainsTheCloseSnapshotUntilItsNextBatch) {
    *CConfigValue<Config::BOOL>("animations:enabled").ptr() = false;
    const auto workspace                                    = makeWorkspace(true);
    auto       closed                                       = makeWindow();
    auto       first                                        = makeWindow();
    auto       second                                       = makeWindow();
    closed->m_workspace = first->m_workspace = second->m_workspace = workspace;
    auto&      transaction                                         = *m_monitor->m_windowTransaction;
    const CBox goal{30, 40, 200, 160}, latest{40, 50, 300, 240};
    transaction.queue(first, goal);
    transaction.queue(second, goal);
    const auto fadeout = closeSnapshot(closed);
    first->positionAnimation()->setCallbackOnBegin([&](auto) { transaction.queue(second, latest); });
    expire(m_monitor);
    EXPECT_TRUE(pending(second));
    EXPECT_FLOAT_EQ(fadeout->alpha(), 1.F);
    EXPECT_FALSE(fadeout->done());
    commit(second, latest.size(), latest.size());
    EXPECT_EQ(appliedGoal(second), latest);
    EXPECT_TRUE(fadeout->done());
}

TEST_F(CMonitorWindowTransactionTest, AnimatedCloseHoldsCapturedGeometryBeforeStartingItsExitStyle) {
    const auto workspace = makeWorkspace(true);
    auto       closed    = makeWindow();
    auto       survivor  = makeWindow();
    closed->m_workspace = survivor->m_workspace = workspace;
    closed->m_ruleApplicator->animationStyle().set("slide right", Desktop::Types::PRIORITY_SET_PROP);
    *closed->sizeAnimation() = Vector2D{200, 160};
    const auto capturedBox   = closed->geometricBox(IGeometric::GEOMETRIC_CURRENT);
    const CBox goal{0, 0, 400, 300};
    m_monitor->m_windowTransaction->queue(survivor, goal);
    const auto fadeout = closeSnapshot(closed);
    closed.reset();
    Animation::mgr()->tick();
    EXPECT_EQ(fadeout->geometricBox(IGeometric::GEOMETRIC_CURRENT), capturedBox);
    EXPECT_EQ(fadeout->geometricBox(IGeometric::GEOMETRIC_GOAL), capturedBox);
    EXPECT_FLOAT_EQ(fadeout->alpha(), 1.F);
    commit(survivor, goal.size(), goal.size());
    EXPECT_EQ(fadeout->geometricBox(IGeometric::GEOMETRIC_CURRENT), capturedBox);
    EXPECT_NE(fadeout->geometricBox(IGeometric::GEOMETRIC_GOAL), capturedBox);
    EXPECT_FALSE(fadeout->done());
}

TEST_F(CMonitorWindowTransactionTest, CloseSnapshotAllocationRespectsTransactionEligibility) {
    auto& renderer                        = sc<CTransactionTestRenderer&>(*Render::renderer());
    renderer.m_observeSnapshotAllocations = true;
    m_monitor->m_size = m_monitor->m_pixelSize = m_monitor->m_transformedSize = {400, 300};
    const auto workspace                                                      = makeWorkspace(true);
    m_monitor->m_activeWorkspace                                              = workspace;

    struct SCase {
        int    timeout     = 0;
        bool   noAnim      = true;
        bool   pending     = false;
        bool   blocked     = false;
        size_t allocations = 0;
    };
    for (const auto& scenario : {
             SCase{},
             SCase{.timeout = 50, .allocations = 1},
             SCase{.noAnim = false, .allocations = 1},
             SCase{.pending = true, .allocations = 1},
             SCase{.timeout = 50, .blocked = true, .allocations = 1},
         }) {
        SCOPED_TRACE(::testing::Message() << "timeout=" << scenario.timeout << ", noAnim=" << scenario.noAnim << ", pending=" << scenario.pending
                                          << ", blocked=" << scenario.blocked);
        auto closed         = makeWindow();
        auto peer           = makeWindow();
        closed->m_workspace = peer->m_workspace = workspace;
        closed->m_ruleApplicator->noAnim().set(scenario.noAnim, Desktop::Types::PRIORITY_SET_PROP);
        commit(closed, {100, 80}, {100, 80});
        prepareNullBufferUnmap(closed);
        auto& transaction = *m_monitor->m_windowTransaction;
        transaction.beginLayoutUpdate();
        const CBox goal{10, 20, 200, 160};
        if (scenario.pending) {
            *CConfigValue<Config::INTEGER>("misc:transaction_timeout").ptr() = 50;
            transaction.queue(peer, goal);
            ASSERT_TRUE(pending(peer));
            ASSERT_FALSE(transaction.hasPendingPresentation());
        }

        *CConfigValue<Config::INTEGER>("misc:transaction_timeout").ptr() = scenario.timeout;
        renderer.m_snapshotAllocationAttempts                            = 0;
        if (scenario.blocked)
            captureWithGeometryBlocked(closed);
        else {
            SSurfaceState detach;
            detach.updated.bits.buffer = true;
            closed->backend().surface()->commitState(detach);
        }
        EXPECT_TRUE(capturedCloseSnapshot(closed));
        EXPECT_EQ(renderer.m_snapshotAllocationAttempts, scenario.allocations);
        EXPECT_EQ(pending(peer), scenario.pending);
        transaction.endLayoutUpdate();
        if (scenario.pending) {
            EXPECT_FALSE(pending(peer));
            EXPECT_EQ(appliedGoal(peer), goal);
        }
    }
}

TEST_F(CMonitorWindowTransactionTest, CloseSnapshotStillCapturesDuringDetachedBatchPublication) {
    auto& renderer                        = sc<CTransactionTestRenderer&>(*Render::renderer());
    renderer.m_observeSnapshotAllocations = true;
    m_monitor->m_size = m_monitor->m_pixelSize = m_monitor->m_transformedSize = {400, 300};
    const auto workspace                                                      = makeWorkspace(true);
    m_monitor->m_activeWorkspace                                              = workspace;
    auto closed                                                               = makeWindow();
    auto peer                                                                 = makeWindow();
    closed->m_workspace = peer->m_workspace = workspace;
    closed->m_ruleApplicator->noAnim().set(true, Desktop::Types::PRIORITY_SET_PROP);
    m_monitor->m_windowTransaction->queue(peer, {30, 40, 200, 160});
    *CConfigValue<Config::INTEGER>("misc:transaction_timeout").ptr() = 0;
    peer->positionAnimation()->setCallbackOnBegin([&](auto) { captureWithGeometryBlocked(closed); });
    m_monitor->m_windowTransaction->onPreRender();
    EXPECT_TRUE(capturedCloseSnapshot(closed));
    EXPECT_EQ(renderer.m_snapshotAllocationAttempts, 1U);
    EXPECT_FALSE(pending(peer));
    m_monitor->m_windowTransaction->onPostRender();
}

TEST_F(CMonitorWindowTransactionTest, NullBufferUnmapCapturesBeforeLosingTheLastSurfaceImage) {
    auto window         = makeWindow();
    window->m_workspace = makeWorkspace(true);
    window->m_ruleApplicator->noAnim().set(true, Desktop::Types::PRIORITY_SET_PROP);
    commit(window, {100, 80}, {100, 80});
    prepareNullBufferUnmap(window);
    const auto surface = window->backend().surface();
    const auto texture = surface->m_current.texture;
    ASSERT_TRUE(texture);
    EXPECT_FALSE(capturedCloseSnapshot(window));
    int           captures = 0, unmaps = 0;
    auto          before = surface->m_events.preUnmap.listen([&] {
        ++captures;
        EXPECT_EQ(surface->m_current.texture, texture);
        EXPECT_TRUE(capturedCloseSnapshot(window));
    });
    auto          after  = window->backend().m_events.unmap.listen([&] {
        ++unmaps;
        EXPECT_EQ(captures, 1);
        EXPECT_FALSE(surface->m_current.texture);
        EXPECT_TRUE(capturedCloseSnapshot(window));
    });
    SSurfaceState detach;
    detach.updated.bits.buffer = true;
    surface->commitState(detach);
    EXPECT_EQ(captures, 1);
    EXPECT_EQ(unmaps, 1);
    surface->commitState(detach);
    EXPECT_EQ(captures, 1);
    EXPECT_EQ(unmaps, 1);
}

TEST_F(CMonitorWindowTransactionTest, ClosingTheLastReplacementRetiresSnapshotsWhenLayoutUpdateFinishes) {
    *CConfigValue<Config::BOOL>("animations:enabled").ptr() = false;
    const auto workspace                                    = makeWorkspace(true);
    auto       closed                                       = makeWindow();
    auto       survivor                                     = makeWindow();
    closed->m_workspace = survivor->m_workspace = workspace;
    auto& transaction                           = *m_monitor->m_windowTransaction;
    transaction.queue(survivor, {0, 0, 200, 160});
    const auto fadeout = closeSnapshot(closed);
    transaction.beginLayoutUpdate();
    transaction.beginLayoutUpdate();
    transaction.remove(survivor);
    expire(m_monitor);
    transaction.endLayoutUpdate();
    EXPECT_FALSE(fadeout->done());
    transaction.endLayoutUpdate();
    EXPECT_TRUE(fadeout->done());
    EXPECT_FALSE(timer(m_monitor)->armed());
    EXPECT_FALSE(transaction.hasPendingPresentation());
}

// Finding 5: a held fullscreen transaction keeps presenting window A while the configured fullscreen window is already B. The output
// encoding, the CTM source, scanout CM and the auto HDR offer all use the presented window A until the transaction releases.
TEST_F(CMonitorWindowTransactionTest, HeldFullscreenTransactionKeepsOneColorSource) {
    using namespace Fullscreen;
    *CConfigValue<Config::BOOL>("animations:enabled").ptr()          = false;
    *CConfigValue<Config::INTEGER>("misc:transaction_timeout").ptr() = 50;
    const auto workspace                                             = Workspace::CRegularWorkspace::create(Workspace::SWorkspaceNumberedID{9}, m_monitor, "color source");
    workspace->setVisible(true);
    m_monitor->m_enabled         = true;
    m_monitor->m_activeWorkspace = workspace;

    auto presented = makeWindow({0, 0, 400, 300}, true);
    auto next      = makeWindow({0, 0, 400, 300}, true);
    for (const auto& window : {presented, next}) {
        window->m_workspace = workspace;
        window->windowTarget()->setSpaceGhost(workspace->space());
    }

    const auto PRESENTED_DESCRIPTION                               = NColorManagement::CImageDescription::from(NColorManagement::SImageDescription{
        .transferFunction = NColorManagement::CM_TRANSFER_FUNCTION_ST2084_PQ,
        .primariesNameSet = true,
        .primariesNamed   = NColorManagement::CM_PRIMARIES_BT2020,
    });
    presented->wlSurface()->resource()->m_current.imageDescription = PRESENTED_DESCRIPTION;
    next->wlSurface()->resource()->m_current.imageDescription      = NColorManagement::DEFAULT_SRGB_IMAGE_DESCRIPTION;

    const auto handler = workspace->space()->algorithm()->tiledAlgo()->getFSHandler();
    handler->setTargetFullscreenModeInternal(presented->windowTarget(), FSMODE_FULLSCREEN);
    ASSERT_EQ(m_monitor->updateFullscreenColorSource(), presented);

    // B becomes the fullscreen window while the transaction holds A's presentation
    presented->presentation().stageFullscreen();
    handler->setTargetFullscreenModeInternal(presented->windowTarget(), FSMODE_NONE);
    handler->setTargetFullscreenModeInternal(next->windowTarget(), FSMODE_FULLSCREEN);
    auto& transaction = *m_monitor->m_windowTransaction;
    transaction.queue(presented, {0, 0, 200, 160});
    ASSERT_TRUE(workspace->m_fullscreenPresentation);
    ASSERT_EQ(controller()->getPresentedFullscreenWindow(workspace), presented);
    ASSERT_EQ(controller()->getFullscreenWindow(m_monitor), next);

    EXPECT_EQ(m_monitor->updateFullscreenColorSource(), presented);
    EXPECT_EQ(m_monitor->fullscreenContentDescription(), PRESENTED_DESCRIPTION);
    ASSERT_TRUE(m_monitor->getFSImageDescription().has_value());
    EXPECT_EQ(m_monitor->getFSImageDescription().value(), PRESENTED_DESCRIPTION);
    EXPECT_EQ(m_monitor->fullscreenCTMInputs().source, 0U); // non_shader_cm = ignore queries nothing
    // the transaction blocks solitary rendering, so no surface stands in for the presented pixels
    EXPECT_FALSE(m_monitor->solitaryColorSurface());

    // releasing the transaction moves every consumer to B at once
    *CConfigValue<Config::INTEGER>("misc:transaction_timeout").ptr() = 0;
    transaction.onPreRender();
    transaction.onPostRender();
    EXPECT_FALSE(workspace->m_fullscreenPresentation);
    EXPECT_EQ(m_monitor->updateFullscreenColorSource(), next);
    EXPECT_EQ(m_monitor->getFSImageDescription().value(), NColorManagement::DEFAULT_SRGB_IMAGE_DESCRIPTION);
    Desktop::windowState()->clear();
}

// The colour state of an output driven through the renderer's own transition, CMonitorColorController::apply, monitor rule
// application and the preferred-description request, on an output that can signal HDR. Direct scanout admission is the real
// CMonitor::isDSBlocked. What needs KMS (the test and commit of a scanout buffer, its rollback) is not reachable without a DRM backend.
class CColorTestBackend : public Aquamarine::IBackendImplementation {
  public:
    Aquamarine::eBackendType type() override {
        return Aquamarine::AQ_BACKEND_HEADLESS;
    }
    bool start() override {
        return true;
    }
    std::vector<SP<Aquamarine::SPollFD>> pollFDs() override {
        return {};
    }
    int drmFD() override {
        return -1;
    }
    bool dispatchEvents() override {
        return true;
    }
    uint32_t capabilities() override {
        return 0;
    }
    void onReady() override {
        ;
    }
    std::vector<SDRMFormat> getRenderFormats() override {
        return {};
    }
    std::vector<SDRMFormat> getCursorFormats() override {
        return {};
    }
    bool createOutput(const std::string&) override {
        return false;
    }
    SP<Aquamarine::IAllocator> preferredAllocator() override {
        return nullptr;
    }
    std::vector<SP<Aquamarine::IAllocator>> getAllocators() override {
        return {};
    }
    WP<Aquamarine::IBackendImplementation> getPrimary() override {
        return {};
    }
    int drmRenderNodeFD() override {
        return -1;
    }
};

// A non-DRM backend has no colorimetry property of its own, so the output can signal BT.2020 and, with supports_hdr = 1, PQ.
class CColorTestOutput : public CTransactionTestOutput {
  public:
    SP<Aquamarine::IBackendImplementation> getBackend() override {
        return m_backend;
    }
    bool supportsCTM() const override {
        return true;
    }

  private:
    SP<Aquamarine::IBackendImplementation> m_backend = makeShared<CColorTestBackend>();
};

class COutputColorStateTest : public CMonitorWindowTransactionTest {
  protected:
    void SetUp() override {
        CMonitorWindowTransactionTest::SetUp();
        if (HasFatalFailure())
            return;

        m_previousPointer       = std::move(Pointer::mgr());
        m_previousScreenshare   = std::move(Screenshare::mgr());
        m_previousNotification  = std::move(Notification::overlay());
        m_previousErrorOverlay  = std::move(ErrorOverlay::overlay());
        m_previousSubcompositor = std::move(PROTO::subcompositor);
        m_previousColorProtocol = std::move(PROTO::colorManagement);
        PROTO::subcompositor    = makeUnique<CWLSubcompositorProtocol>(&wl_subcompositor_interface, 1, "color-state-subcompositor-test");
        PROTO::colorManagement  = makeUnique<CColorManagementProtocol>(&wp_color_manager_v1_interface, 1, "color-state-color-management-test");
        Pointer::mgr()          = makeUnique<Pointer::CPointerManager>();
        Screenshare::mgr()      = makeUnique<Screenshare::CScreenshareManager>();
        Notification::overlay() = makeUnique<Notification::CNotificationOverlay>();
        ErrorOverlay::overlay() = makeUnique<ErrorOverlay::COverlay>();
        m_installed             = true;

        *CConfigValue<Config::BOOL>("animations:enabled").ptr() = false;
        auto output                                             = makeShared<CColorTestOutput>();
        output->name                                            = "color-state-test";
        m_monitor                                               = makeShared<Monitor::CMonitor>(output);
        m_monitor->m_self                                       = m_monitor;
        m_monitor->m_windowTransaction                          = makeUnique<Monitor::CMonitorWindowTransaction>(m_monitor);
        m_monitor->m_enabled                                    = true;
        m_monitor->m_pixelSize                                  = SIZE;
        applyRule(NCMType::CM_SRGB, 1);
        ASSERT_TRUE(m_monitor->supportsHDR());

        m_workspace = Workspace::CRegularWorkspace::create(Workspace::SWorkspaceNumberedID{9}, m_monitor, "color state");
        m_workspace->setVisible(true);
        m_monitor->m_activeWorkspace = m_workspace;
    }

    void TearDown() override {
        Desktop::windowState()->clear();
        m_window.reset();
        m_workspace.reset();
        if (m_installed) {
            Pointer::mgr()          = std::move(m_previousPointer);
            Screenshare::mgr()      = std::move(m_previousScreenshare);
            Notification::overlay() = std::move(m_previousNotification);
            ErrorOverlay::overlay() = std::move(m_previousErrorOverlay);
        }
        // subsurfaces are destroyed with the client
        CMonitorWindowTransactionTest::TearDown();
        if (m_installed) {
            PROTO::subcompositor   = std::move(m_previousSubcompositor);
            PROTO::colorManagement = std::move(m_previousColorProtocol);
        }
    }

    void applyRule(NCMType::eCMType cmType, int supportsHDR, const std::string& iccFile = "") {
        Config::CMonitorRule rule;
        rule.m_name              = m_monitor->m_name;
        rule.m_cmType            = cmType;
        rule.m_supportsWideColor = 1;
        rule.m_supportsHDR       = supportsHDR;
        rule.m_iccFile           = iccFile;
        rule.m_maxLuminance      = 600; // the display peak scanout and composition check content against
        m_monitor->applyMonitorRuleSoft(std::move(rule));
    }

    // One pass of the renderer's colour state transition, as renderMonitor runs it before admission and again after leaving a scanout,
    // with the cursor zoom renderMonitor samples first.
    void frame() {
        m_monitor->m_frameCursorZoom = m_monitor->m_cursorZoom->value();
        m_monitor->m_colorController->apply();
    }

    // What IHyprRenderer::renderMonitor does with the colour state when admission rejects the candidate after a scanout.
    void rejectCandidate() {
        m_monitor->m_lastScanout.reset();
        m_monitor->m_colorController->invalidate();
        frame();
    }

    // A solitary fullscreen window whose root surface fills the output.
    SP<CWLSurfaceResource> makeFullscreenWindow(const NColorManagement::PImageDescription& description) {
        m_window              = makeWindow({0, 0, SIZE.x, SIZE.y}, true);
        m_window->m_workspace = m_workspace;
        m_window->windowTarget()->setSpaceGhost(m_workspace->space());
        m_workspace->space()->algorithm()->tiledAlgo()->getFSHandler()->setTargetFullscreenModeInternal(m_window->windowTarget(), Fullscreen::FSMODE_FULLSCREEN);
        m_monitor->m_solitaryClient = m_window;
        const auto ROOT             = m_window->wlSurface()->resource();
        ROOT->m_enteredOutputs      = {m_monitor};
        present(ROOT, description);
        return ROOT;
    }

    static void present(const SP<CWLSurfaceResource>& surface, const NColorManagement::PImageDescription& description) {
        auto buffer                         = makeShared<CTransactionTestBuffer>();
        buffer->size                        = SIZE;
        buffer->m_texture                   = makeShared<CTransactionTestTexture>(SIZE);
        buffer->m_texture->m_opaque         = true;
        surface->m_current.buffer           = CHLBufferReference(buffer);
        surface->m_current.texture          = buffer->m_texture;
        surface->m_current.size             = SIZE;
        surface->m_current.bufferSize       = SIZE;
        surface->m_current.imageDescription = description;
    }

    // PQ with the encoding of the output's HDR preset, so only the mastering volume and the primaries tell them apart
    NColorManagement::PImageDescription pqContent(uint32_t masteringMax, NColorManagement::ePrimaries primaries = NColorManagement::CM_PRIMARIES_BT2020) {
        auto value                    = m_monitor->getHDRImageDescription(NCMType::CM_HDR)->value();
        value.primariesNameSet        = true;
        value.primariesNamed          = primaries;
        value.primaries               = NColorManagement::getPrimaries(primaries);
        value.masteringLuminances.max = masteringMax;
        value.maxCLL                  = 0;
        value.maxFALL                 = 0;
        return NColorManagement::CImageDescription::from(value);
    }

    bool cmBlocked() {
        return m_monitor->isDSBlocked(true) & Monitor::CMonitor::DS_BLOCK_CM;
    }

    hdr_output_metadata staged() {
        return m_monitor->m_output->state->state().hdrMetadata;
    }

    static constexpr Vector2D SIZE = {400, 300};
    PHLWORKSPACE              m_workspace;
    PHLWINDOW                 m_window;

  private:
    bool                                   m_installed = false;
    UP<Pointer::CPointerManager>           m_previousPointer;
    UP<Screenshare::CScreenshareManager>   m_previousScreenshare;
    UP<Notification::CNotificationOverlay> m_previousNotification;
    UP<ErrorOverlay::COverlay>             m_previousErrorOverlay;
    UP<CWLSubcompositorProtocol>           m_previousSubcompositor;
    UP<CColorManagementProtocol>           m_previousColorProtocol;
};

// Second review, finding 1: the window code submits an opaque, covering child as the solitary buffer. Admission, the CTM and its key
// must describe that buffer, not the differently tagged root that findWithCM picks.
TEST_F(COutputColorStateTest, CoveredRootDoesNotDescribeTheSubmittedChild) {
    *CConfigValue<Config::INTEGER>("render:non_shader_cm").ptr() = NColorManagement::CM_NS_ALWAYS;
    const auto OUTPUT                                            = m_monitor->m_imageDescription;
    auto       p3                                                = OUTPUT->value();
    p3.primariesNamed                                            = NColorManagement::CM_PRIMARIES_DISPLAY_P3;
    p3.primaries                                                 = NColorManagement::getPrimaries(NColorManagement::CM_PRIMARIES_DISPLAY_P3);
    const auto P3                                                = NColorManagement::CImageDescription::from(p3);

    const auto ROOT  = makeFullscreenWindow(OUTPUT);
    const auto CHILD = makeSubsurface(ROOT);
    present(CHILD, P3);
    ASSERT_EQ(m_window->getSolitaryResource(), CHILD);

    frame();
    EXPECT_EQ(m_monitor->fullscreenContentDescription(), OUTPUT); // the root still classifies the content, as at HEAD
    EXPECT_EQ(m_monitor->solitaryColorDescription(), P3);
    EXPECT_TRUE(m_monitor->m_colorController->fullscreenCTMInputs().solitarySource);
    EXPECT_EQ(m_monitor->m_colorController->fullscreenCTMInputs().source, P3->id());
    EXPECT_TRUE(m_monitor->m_colorController->fullscreenCTMInputs().needsCM);
    EXPECT_FALSE(m_monitor->doesNoShaderCM());
    // P3 values must not reach an sRGB sink unconverted: neither the CTM nor the display hardware converts them
    EXPECT_TRUE(cmBlocked());

    // the other way round the child already is in the output's encoding
    present(ROOT, P3);
    present(CHILD, OUTPUT);
    frame();
    EXPECT_FALSE(cmBlocked());
    EXPECT_FALSE(m_monitor->m_colorController->fullscreenCTMInputs().needsCM);
    EXPECT_EQ(m_monitor->m_colorController->fullscreenCTMInputs().source, OUTPUT->id());
}

// Second review, finding 2: the cursor zoom takes its software cursor lock after the colour state pass of the same frame. The bypass must
// already see it, or the sRGB cursor is drawn with the monitor-wide skip.
TEST_F(COutputColorStateTest, CursorZoomKeepsShaderCMOnItsFirstFrame) {
    *CConfigValue<Config::INTEGER>("render:non_shader_cm").ptr() = NColorManagement::CM_NS_ALWAYS;
    // the output's encoding with other content light levels: the CTM converts it exactly
    auto content    = m_monitor->m_imageDescription->value();
    content.maxFALL = content.maxFALL + 1;
    makeFullscreenWindow(NColorManagement::CImageDescription::from(content));

    frame();
    ASSERT_TRUE(m_monitor->doesNoShaderCM());

    m_monitor->m_cursorZoom->setValueAndWarp(2.F);
    ASSERT_FALSE(Pointer::mgr()->softwareLockedFor(m_monitor)); // renderMonitor locks only after this pass
    frame();
    EXPECT_FALSE(m_monitor->doesNoShaderCM());
    EXPECT_FALSE(m_monitor->m_colorController->fullscreenCTMInputs().coversFrame);

    m_monitor->m_cursorZoom->setValueAndWarp(1.F);
    frame();
    EXPECT_TRUE(m_monitor->doesNoShaderCM());

    // a DPMS fade is drawn over the window too
    m_monitor->m_dpmsBlackOpacity->setValueAndWarp(0.5F);
    frame();
    EXPECT_FALSE(m_monitor->doesNoShaderCM());
}

// Second review, finding 3: a monitor rule change publishes the auto HDR offer together with the description. A preferred-description
// request before the next frame must not get the PQ description for an output that can no longer switch to it.
TEST_F(COutputColorStateTest, PreferredDescriptionFollowsARuleChangeBeforeTheNextFrame) {
    *CConfigValue<Config::INTEGER>("render:cm_auto_hdr").ptr() = 3;
    const auto ROOT                                            = makeFullscreenWindow(m_monitor->m_imageDescription);
    const auto HDR                                             = m_monitor->getHDRImageDescription(NCMType::CM_HDR);
    frame();
    ASSERT_EQ(ROOT->getPreferredImageDescription(), HDR);

    // HDR support withdrawn while the output stays sRGB: no description change, the offer goes anyway
    applyRule(NCMType::CM_SRGB, -1);
    EXPECT_EQ(ROOT->getPreferredImageDescription(), m_monitor->m_imageDescription);
    EXPECT_FALSE(NColorManagement::isHDR(ROOT->getPreferredImageDescription()->value()));
    applyRule(NCMType::CM_SRGB, 1);
    EXPECT_EQ(ROOT->getPreferredImageDescription(), HDR);

    // ... and while auto HDR holds the output in PQ: the description changes back with the offer
    present(ROOT, pqContent(500));
    frame();
    ASSERT_TRUE(m_monitor->inHDR());
    applyRule(NCMType::CM_SRGB, -1);
    EXPECT_FALSE(NColorManagement::isHDR(m_monitor->m_imageDescription->value()));
    EXPECT_EQ(ROOT->getPreferredImageDescription(), m_monitor->m_imageDescription);

    // a configured HDR preset already is the HDR mode: no offer, the output description is the preference
    applyRule(NCMType::CM_HDR, 1);
    EXPECT_FALSE(m_monitor->m_autoHDROffer.has_value());
    EXPECT_EQ(ROOT->getPreferredImageDescription(), m_monitor->m_imageDescription);
}

// Second review, findings 4 and 7: after an admitted PQ scanout, a candidate admission rejects never supplies the composited frame's
// metadata, neither before admission nor after the renderer leaves the scanout. Only a composite that reproduces the surface keeps it.
TEST_F(COutputColorStateTest, RejectedPQCandidateUsesTheOutputMetadata) {
    *CConfigValue<Config::INTEGER>("render:non_shader_cm").ptr() = NColorManagement::CM_NS_ONDEMAND;
    const auto ADMITTED                                          = pqContent(500);
    const auto ROOT                                              = makeFullscreenWindow(ADMITTED);
    frame();
    ASSERT_TRUE(m_monitor->inHDR());
    const auto OUTPUT_METADATA = NColorManagement::selectHDRMetadata(m_monitor->m_imageDescription->value(), true);

    // the state CMonitor::attemptDirectScanout commits for an admitted PQ buffer
    const auto admit = [&] {
        m_monitor->m_lastScanout = m_window;
        m_monitor->m_colorController->setHDRMetadataSource({.fromSurface = true, .window = m_window});
        m_monitor->m_output->state->setHDRMetadata(NColorManagement::selectHDRMetadata(m_monitor->m_imageDescription->value(), true, ADMITTED));
    };
    const auto SURFACE_METADATA = NColorManagement::selectHDRMetadata(m_monitor->m_imageDescription->value(), true, ADMITTED);

    struct SCase {
        const char*                         name;
        NColorManagement::PImageDescription candidate;
    };
    for (const auto& c : {SCase{"wider gamut", pqContent(500, NColorManagement::CM_PRIMARIES_DCI_P3)}, SCase{"4000 nit", pqContent(4000)}}) {
        SCOPED_TRACE(c.name);
        admit();
        present(ROOT, c.candidate);

        frame(); // before admission the output keeps the admitted surface's metadata
        EXPECT_TRUE(NColorManagement::hdrMetadataEqual(staged(), SURFACE_METADATA));
        EXPECT_TRUE(cmBlocked());

        rejectCandidate();
        EXPECT_TRUE(NColorManagement::hdrMetadataEqual(staged(), OUTPUT_METADATA));
        EXPECT_FALSE(m_monitor->m_colorController->hdrMetadataSource().fromSurface);

        frame(); // and keeps it
        EXPECT_TRUE(NColorManagement::hdrMetadataEqual(staged(), OUTPUT_METADATA));
    }

    // A candidate the colour checks admit but scanout can't take (here: no dmabuf) is composited unchanged: its own metadata stays...
    const auto SAME    = pqContent(400);
    const auto SAME_MD = NColorManagement::selectHDRMetadata(SAME->value(), true);
    admit();
    present(ROOT, SAME);
    frame();
    EXPECT_FALSE(cmBlocked());
    rejectCandidate();
    EXPECT_TRUE(NColorManagement::hdrMetadataEqual(staged(), SAME_MD));
    EXPECT_TRUE(m_monitor->m_colorController->hdrMetadataSource().fromSurface);

    // ... only while the frame shows nothing else
    m_monitor->m_cursorZoom->setValueAndWarp(2.F);
    frame();
    EXPECT_TRUE(NColorManagement::hdrMetadataEqual(staged(), OUTPUT_METADATA));
    EXPECT_FALSE(m_monitor->m_colorController->hdrMetadataSource().fromSurface);
}

// Second review, finding 5: auto HDR that only render:cm_enabled = false keeps from switching reports it once per monitor, and again
// after the condition ended.
TEST_F(COutputColorStateTest, AutoHDRWithoutShaderCMIsReportedOncePerEpisode) {
    *CConfigValue<Config::BOOL>("render:cm_enabled").ptr() = false;
    const auto ROOT                                        = makeFullscreenWindow(pqContent(500));

    frame();
    EXPECT_FALSE(m_monitor->inHDR());
    EXPECT_FALSE(NColorManagement::isHDR(m_monitor->m_imageDescription->value()));
    EXPECT_TRUE(Notification::overlay()->hasAny());

    Notification::overlay()->dismissNotifications(-1);
    frame();
    frame();
    EXPECT_FALSE(Notification::overlay()->hasAny());

    present(ROOT, m_monitor->m_imageDescription); // the condition ends
    frame();
    EXPECT_FALSE(Notification::overlay()->hasAny());

    present(ROOT, pqContent(500));
    frame();
    EXPECT_TRUE(Notification::overlay()->hasAny());
}

// First review, finding 1, through the real rule path: a profile that fails to load leaves the installed preset, auto HDR and the
// signalling in place.
TEST_F(COutputColorStateTest, RejectedICCLoadKeepsTheInstalledColourState) {
    makeFullscreenWindow(pqContent(500));
    frame();
    ASSERT_TRUE(m_monitor->inHDR());
    const auto DESCRIPTION = m_monitor->m_imageDescription;
    const auto METADATA    = staged();

    applyRule(NCMType::CM_SRGB, 1, (std::filesystem::current_path() / "verification" / "missing-profile.icc").string());
    EXPECT_EQ(m_monitor->m_imageDescription, DESCRIPTION);
    frame();
    EXPECT_EQ(m_monitor->m_imageDescription, DESCRIPTION);
    EXPECT_FALSE(m_monitor->m_imageDescription->value().icc.present);
    EXPECT_TRUE(m_monitor->inHDR());
    EXPECT_TRUE(NColorManagement::hdrMetadataEqual(staged(), METADATA));
}

// OUT-01 through the renderer: a configured HDR preset keeps PQ and HDR10 signalling for a tagged SDR fullscreen window, with and
// without auto HDR, also on the first pass after a scanout.
TEST_F(COutputColorStateTest, TaggedSDROnFixedHDRKeepsSignalling) {
    applyRule(NCMType::CM_HDR, 1);
    const auto HDR = m_monitor->m_imageDescription;
    ASSERT_TRUE(NColorManagement::isHDR(HDR->value()));
    makeFullscreenWindow(NColorManagement::DEFAULT_SRGB_IMAGE_DESCRIPTION);

    for (const int autoHDR : {1, 0}) {
        SCOPED_TRACE(autoHDR);
        *CConfigValue<Config::INTEGER>("render:cm_auto_hdr").ptr() = autoHDR;
        frame();
        EXPECT_EQ(m_monitor->m_imageDescription, HDR);
        EXPECT_TRUE(m_monitor->inHDR());

        m_monitor->m_lastScanout = m_window;
        frame();
        EXPECT_TRUE(m_monitor->inHDR());
        rejectCandidate();
        EXPECT_TRUE(m_monitor->inHDR());
    }
}

// OUT-02 through the renderer: auto HDR switched off, or HDR support withdrawn, while auto HDR holds the output in PQ restores the
// configured preset and SDR signalling on the next frame, also while the window is scanned out.
TEST_F(COutputColorStateTest, AutoOffAndCapabilityWithdrawalRestoreTheBaseline) {
    const auto SRGB = m_monitor->m_imageDescription;
    makeFullscreenWindow(pqContent(500));
    frame();
    ASSERT_TRUE(m_monitor->inHDR());
    // the reported preset is the applied one, the configured baseline stays
    EXPECT_TRUE(NCMType::isHDR(m_monitor->m_activeCMType));
    EXPECT_EQ(m_monitor->m_cmType, NCMType::CM_SRGB);

    m_monitor->m_lastScanout                                   = m_window;
    *CConfigValue<Config::INTEGER>("render:cm_auto_hdr").ptr() = 0;
    frame();
    EXPECT_EQ(m_monitor->m_imageDescription, SRGB);
    EXPECT_FALSE(m_monitor->inHDR());
    EXPECT_EQ(m_monitor->m_activeCMType, NCMType::CM_SRGB);

    m_monitor->m_lastScanout.reset();
    *CConfigValue<Config::INTEGER>("render:cm_auto_hdr").ptr() = 1;
    frame();
    ASSERT_TRUE(m_monitor->inHDR());

    m_monitor->m_lastScanout = m_window;
    applyRule(NCMType::CM_SRGB, -1);
    frame();
    EXPECT_EQ(m_monitor->m_imageDescription, SRGB);
    EXPECT_FALSE(m_monitor->inHDR());
    EXPECT_EQ(m_monitor->m_activeCMType, NCMType::CM_SRGB);
}

// Third review, blocker 1: a config reload rechecks the held feedback objects before the next frame. The preferred description must
// already follow the reloaded setting, and the frame after it must not change it again.
TEST_F(COutputColorStateTest, ConfigReloadPublishesTheAutoHDROfferBeforeTheNextFrame) {
    *CConfigValue<Config::INTEGER>("render:cm_auto_hdr").ptr() = 3;
    const auto ROOT                                            = makeFullscreenWindow(m_monitor->m_imageDescription);
    const auto HDR                                             = m_monitor->getHDRImageDescription(NCMType::CM_HDR);
    frame();
    ASSERT_EQ(ROOT->getPreferredImageDescription(), HDR);

    // wp_color_manager_v1.get_surface_feedback (3) for the window's root surface
    const uint32_t MANAGER  = nextID();
    const uint32_t FEEDBACK = nextID();
    PROTO::colorManagement->bindManager(client(), nullptr, 1, MANAGER);
    request({MANAGER, (16U << 16) | 3, FEEDBACK, ROOT->id()});
    PROTO::colorManagement->recheckFeedbacks(); // a new feedback object starts from the current preference, so this is silent
    const auto preferredChanges = [&] {
        return std::ranges::count_if(receiveEvents(), [FEEDBACK](const auto& event) { return event[0] == FEEDBACK && (event[1] & 0xFFFF) == 0; });
    };
    ASSERT_EQ(preferredChanges(), 0);

    *CConfigValue<Config::INTEGER>("render:cm_auto_hdr").ptr() = 0;
    Event::bus()->m_events.config.reloaded.emit();
    EXPECT_EQ(preferredChanges(), 1);
    EXPECT_EQ(ROOT->getPreferredImageDescription(), m_monitor->m_imageDescription);
    EXPECT_FALSE(NColorManagement::isHDR(ROOT->getPreferredImageDescription()->value()));

    frame();
    EXPECT_EQ(preferredChanges(), 0);
    EXPECT_EQ(ROOT->getPreferredImageDescription(), m_monitor->m_imageDescription);
}

// Third review, blocker 2: renderMonitor samples the cursor zoom once, after its pre-checks and animation tick, and takes the software cursor
// lock from that sample. The conversion bypass must follow the same sample, not the zoom from before the pre-checks.
TEST_F(COutputColorStateTest, ConversionBypassFollowsTheZoomTheFrameSampled) {
    *CConfigValue<Config::INTEGER>("render:non_shader_cm").ptr() = NColorManagement::CM_NS_ALWAYS;
    auto content                                                 = m_monitor->m_imageDescription->value();
    content.maxFALL                                              = content.maxFALL + 1;
    makeFullscreenWindow(NColorManagement::CImageDescription::from(content));
    frame();
    ASSERT_TRUE(m_monitor->doesNoShaderCM());

    float zoomDuringPreChecks = 2.F;
    auto  setZoom = Event::bus()->m_events.render.preChecks.listen([this, &zoomDuringPreChecks](PHLMONITOR) { m_monitor->m_cursorZoom->setValueAndWarp(zoomDuringPreChecks); });
    // The frame resolves the colour state, then stops before drawing, which needs GL.
    auto       stop       = Event::bus()->m_events.render.pre.listen([this](PHLMONITOR) {
        m_monitor->m_damage.rotate();
        m_monitor->m_output->needsFrame = false;
    });
    const auto renderOnce = [this] {
        m_monitor->m_damage.rotate();
        m_monitor->m_output->needsFrame     = true;
        Core::compositor()->m_sessionActive = true;
        Render::renderer()->renderMonitor(m_monitor);
        Core::compositor()->m_sessionActive = false;
    };

    // Zooming in during the pre-checks: the frame samples the new zoom, so the software cursor rules out the bypass.
    m_monitor->m_cursorZoom->setValueAndWarp(1.F);
    renderOnce();
    EXPECT_EQ(m_monitor->m_frameCursorZoom, 2.F);
    EXPECT_FALSE(m_monitor->m_colorController->fullscreenCTMInputs().coversFrame);
    EXPECT_FALSE(m_monitor->doesNoShaderCM());

    // Zooming out during the pre-checks: the frame samples 1, so the bypass returns.
    zoomDuringPreChecks = 1.F;
    m_monitor->m_cursorZoom->setValueAndWarp(2.F);
    renderOnce();
    EXPECT_EQ(m_monitor->m_frameCursorZoom, 1.F);
    EXPECT_TRUE(m_monitor->m_colorController->fullscreenCTMInputs().coversFrame);
    EXPECT_TRUE(m_monitor->doesNoShaderCM());
}

// Third review, blocker 3: needsCM() and canNoShaderCM() answer for what is presented now, between frames too.
TEST_F(COutputColorStateTest, PublicCMQueriesFollowThePresentationBetweenFrames) {
    *CConfigValue<Config::INTEGER>("render:non_shader_cm").ptr() = NColorManagement::CM_NS_ALWAYS;
    const auto OUTPUT                                            = m_monitor->m_imageDescription;
    auto       p3                                                = OUTPUT->value();
    p3.primariesNamed                                            = NColorManagement::CM_PRIMARIES_DISPLAY_P3;
    p3.primaries                                                 = NColorManagement::getPrimaries(NColorManagement::CM_PRIMARIES_DISPLAY_P3);
    const auto P3                                                = NColorManagement::CImageDescription::from(p3);

    EXPECT_FALSE(m_monitor->needsCM());
    // a newly fullscreen window, before its first colour state pass
    const auto ROOT = makeFullscreenWindow(P3);
    EXPECT_TRUE(m_monitor->needsCM());
    EXPECT_FALSE(m_monitor->canNoShaderCM(true));

    present(ROOT, OUTPUT);
    frame();
    EXPECT_FALSE(m_monitor->needsCM());
    EXPECT_TRUE(m_monitor->canNoShaderCM(true));

    // a colour commit on the same root, no frame in between: the CTM can't convert P3 into the sRGB output
    present(ROOT, P3);
    EXPECT_TRUE(m_monitor->needsCM());
    EXPECT_FALSE(m_monitor->canNoShaderCM(true));
}

// Third review, blocker 4, and fourth review, finding 2: a successfully installed ICC profile ends a fallback episode, also when no
// frame sees it before its removal, so the fallback after the removal is reported again. A profile that fails to load keeps the
// episode. Through the real rule path, for the suppressed auto HDR switch and for a configured HDR preset without shader CM.
TEST_F(COutputColorStateTest, ICCProfileEndsTheFallbackEpisode) {
    // a private directory per invocation, so parallel runs sharing TMPDIR don't share the profile
    auto directory = (std::filesystem::temp_directory_path() / "hyprland-color-state-XXXXXX").string();
    ASSERT_NE(mkdtemp(directory.data()), nullptr);
    const std::filesystem::path         DIRECTORY = directory;
    const Hyprutils::Utils::CScopeGuard removeDirectory([&] { std::filesystem::remove_all(DIRECTORY); });
    const auto                          PROFILE = DIRECTORY / "srgb.icc";
    {
        const auto SRGB = cmsCreate_sRGBProfile();
        ASSERT_NE(SRGB, nullptr);
        const bool SAVED = cmsSaveProfileToFile(SRGB, PROFILE.c_str());
        cmsCloseProfile(SRGB);
        ASSERT_TRUE(SAVED);
    }

    *CConfigValue<Config::BOOL>("render:cm_enabled").ptr() = false;
    makeFullscreenWindow(pqContent(500));

    struct SCase {
        const char*      name;
        NCMType::eCMType rule;
    };
    for (const auto& c : {SCase{"auto HDR", NCMType::CM_SRGB}, SCase{"HDR preset", NCMType::CM_HDR}}) {
        SCOPED_TRACE(c.name);
        applyRule(c.rule, 1);
        frame();
        EXPECT_FALSE(m_monitor->inHDR());
        EXPECT_TRUE(Notification::overlay()->hasAny());
        Notification::overlay()->dismissNotifications(-1);

        for (const bool profileFrame : {true, false}) {
            SCOPED_TRACE(profileFrame ? "a frame sees the profile" : "no frame sees the profile");
            applyRule(c.rule, 1, PROFILE.string());
            ASSERT_TRUE(m_monitor->m_imageDescription->value().icc.present);
            EXPECT_EQ(m_monitor->m_activeCMType, NCMType::CM_SRGB);
            if (profileFrame)
                frame();
            EXPECT_FALSE(Notification::overlay()->hasAny());

            applyRule(c.rule, 1);
            frame();
            EXPECT_FALSE(m_monitor->inHDR());
            EXPECT_TRUE(Notification::overlay()->hasAny());
            Notification::overlay()->dismissNotifications(-1);
        }

        // a profile that fails to load leaves the episode running
        applyRule(c.rule, 1, (DIRECTORY / "missing.icc").string());
        ASSERT_FALSE(m_monitor->m_imageDescription->value().icc.present);
        frame();
        applyRule(c.rule, 1);
        frame();
        EXPECT_FALSE(Notification::overlay()->hasAny());
    }
}

// Fourth review, finding 1: the offer a reload publishes is the one the next frame compares against. A retraction between the reload and
// that frame, here leaving fullscreen on the same output, changes the preference back exactly once.
TEST_F(COutputColorStateTest, ReloadedOfferIsRetractedByTheNextFrame) {
    *CConfigValue<Config::INTEGER>("render:cm_auto_hdr").ptr() = 0;
    const auto ROOT                                            = makeFullscreenWindow(m_monitor->m_imageDescription);
    const auto SDR                                             = m_monitor->m_imageDescription;
    frame();
    ASSERT_EQ(ROOT->getPreferredImageDescription(), SDR);

    // wp_color_manager_v1.get_surface_feedback (3) for the window's root surface
    const uint32_t MANAGER  = nextID();
    const uint32_t FEEDBACK = nextID();
    PROTO::colorManagement->bindManager(client(), nullptr, 1, MANAGER);
    request({MANAGER, (16U << 16) | 3, FEEDBACK, ROOT->id()});
    PROTO::colorManagement->recheckFeedbacks(); // a new feedback object starts from the current preference, so this is silent
    const auto preferredChanges = [&] {
        return std::ranges::count_if(receiveEvents(), [FEEDBACK](const auto& event) { return event[0] == FEEDBACK && (event[1] & 0xFFFF) == 0; });
    };
    ASSERT_EQ(preferredChanges(), 0);

    *CConfigValue<Config::INTEGER>("render:cm_auto_hdr").ptr() = 3;
    Event::bus()->m_events.config.reloaded.emit();
    EXPECT_EQ(preferredChanges(), 1);
    EXPECT_EQ(ROOT->getPreferredImageDescription(), m_monitor->getHDRImageDescription(NCMType::CM_HDR));

    m_workspace->space()->algorithm()->tiledAlgo()->getFSHandler()->setTargetFullscreenModeInternal(m_window->windowTarget(), Fullscreen::FSMODE_NONE);
    frame();
    EXPECT_EQ(preferredChanges(), 1);
    EXPECT_EQ(ROOT->getPreferredImageDescription(), SDR);

    frame();
    EXPECT_EQ(preferredChanges(), 0);
}

// cm_auto_hdr hdr and hdredid switch for an app that picks HDR itself but don't make HDR its preferred description. The prefer_* values
// do, and moving between them publishes the change on reload.
TEST_F(COutputColorStateTest, OnlyPreferValuesOfferTheHDRDescription) {
    *CConfigValue<Config::INTEGER>("render:cm_auto_hdr").ptr() = 1;
    const auto ROOT                                            = makeFullscreenWindow(m_monitor->m_imageDescription);
    const auto SDR                                             = m_monitor->m_imageDescription;
    frame();
    EXPECT_FALSE(m_monitor->m_autoHDROffer.has_value());
    EXPECT_EQ(ROOT->getPreferredImageDescription(), SDR);

    *CConfigValue<Config::INTEGER>("render:cm_auto_hdr").ptr() = 4;
    Event::bus()->m_events.config.reloaded.emit();
    EXPECT_EQ(m_monitor->m_autoHDROffer, NCMType::CM_HDR_EDID);
    EXPECT_EQ(ROOT->getPreferredImageDescription(), m_monitor->getHDRImageDescription(NCMType::CM_HDR_EDID));

    // a no_auto_hdr change on the same fullscreen window retracts and restores the offer on the next frame
    m_window->m_ruleApplicator->noAutoHDR().set(true, Desktop::Types::PRIORITY_SET_PROP);
    frame();
    EXPECT_FALSE(m_monitor->m_autoHDROffer.has_value());
    EXPECT_EQ(ROOT->getPreferredImageDescription(), SDR);
    m_window->m_ruleApplicator->noAutoHDR().unset(Desktop::Types::PRIORITY_SET_PROP);
    frame();
    EXPECT_EQ(m_monitor->m_autoHDROffer, NCMType::CM_HDR_EDID);
    EXPECT_EQ(ROOT->getPreferredImageDescription(), m_monitor->getHDRImageDescription(NCMType::CM_HDR_EDID));

    *CConfigValue<Config::INTEGER>("render:cm_auto_hdr").ptr() = 2;
    Event::bus()->m_events.config.reloaded.emit();
    EXPECT_FALSE(m_monitor->m_autoHDROffer.has_value());
    EXPECT_EQ(ROOT->getPreferredImageDescription(), SDR);

    // the switch itself still follows content the app tags as HDR
    *CConfigValue<Config::INTEGER>("render:cm_auto_hdr").ptr() = 1;
    present(ROOT, pqContent(500));
    frame();
    EXPECT_TRUE(m_monitor->inHDR());
    EXPECT_FALSE(m_monitor->m_autoHDROffer.has_value());
}

// Damage inside a cropped viewport is relative to the crop, whose rectangle is in surface units before the buffer scale.
TEST_F(COutputColorStateTest, ViewportSourceOffsetsSurfaceDamage) {
    const auto ROOT  = makeFullscreenWindow(NColorManagement::DEFAULT_SRGB_IMAGE_DESCRIPTION);
    auto&      STATE = ROOT->m_current;

    for (const int scale : {1, 2}) {
        SCOPED_TRACE(scale);
        STATE.scale              = scale;
        STATE.bufferSize         = SIZE * 2 * scale;
        STATE.viewport.hasSource = true;
        STATE.viewport.source    = CBox{{100, 50}, SIZE};

        STATE.damage.clear();
        STATE.bufferDamage = CRegion{CBox{110, 70, 30, 40}.scale(scale)};
        EXPECT_EQ(m_window->wlSurface()->computeDamage(std::nullopt).getExtents(), CBox(10, 20, 30, 40));

        // damage outside of the crop is not visible
        STATE.bufferDamage = CRegion{CBox{0, 0, 100, 50}.scale(scale)};
        EXPECT_TRUE(m_window->wlSurface()->computeDamage(std::nullopt).empty());
    }
}
