#include <Compositor.hpp>
#include <animation/AnimationManager.hpp>
#include <config/shared/animation/AnimationTree.hpp>
#include <output/Monitor.hpp>
#include <state/MonitorState.hpp>
#include <event/EventBus.hpp>
#include <config/ConfigValue.hpp>
#include <config/lua/ConfigManager.hpp>
#include <config/shared/inotify/ConfigWatcher.hpp>
#include <protocols/ColorManagement.hpp>
#include <protocols/PresentationTime.hpp>
#include <protocols/core/Compositor.hpp>
#include <protocols/core/Output.hpp>
#include <render/CMSettings.hpp>
#include <protocols/core/Subcompositor.hpp>
#include <gtest/gtest.h>
#include <hyprutils/os/FileDescriptor.hpp>
#include <array>
#include <cstring>
#include <memory>
#include <sys/socket.h>
#include <unistd.h>

using namespace NColorManagement;

// Dispatch real Wayland requests without a GPU, output backend, or desktop session.
class CColorManagementProtocolTest : public ::testing::Test {
  protected:
    void                                                       SetUp() override;
    void                                                       TearDown() override;
    void                                                       request(uint32_t object, uint16_t opcode, std::initializer_list<uint32_t> arguments);
    void                                                       expectError(uint32_t object, uint32_t code);
    void                                                       expectEvent(uint32_t object, uint16_t opcode, std::optional<uint32_t> argument = {});
    void                                                       expectEventArguments(uint32_t object, uint16_t opcode, std::initializer_list<uint32_t> arguments);
    void                                                       createSurface();
    void                                                       createParams(uint32_t version = 1);

    std::unique_ptr<wl_display, decltype(&wl_display_destroy)> m_display{nullptr, wl_display_destroy};
    Hyprutils::OS::CFileDescriptor                             m_socket;
    wl_client*                                                 m_client           = nullptr; // Owned by m_display.
    bool                                                       m_installedGlobals = false;
    UP<Event::CEventBus>                                       m_previousBus;
    UP<Core::CCompositor>                                      m_previousCompositor;
    UP<Config::IConfigManager>                                 m_previousConfig;
    UP<Config::CConfigWatcher>                                 m_previousWatcher;
    UP<CColorManagementProtocol>                               m_previousColor;
    UP<CWLCompositorProtocol>                                  m_previousCore;
    UP<CWLSubcompositorProtocol>                               m_previousSubcompositor;
    UP<CPresentationProtocol>                                  m_previousPresentation;
};

void CColorManagementProtocolTest::SetUp() {
    m_display.reset(wl_display_create());
    ASSERT_TRUE(m_display);
    std::array<int, 2> sockets{-1, -1};
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets.data()), 0);
    Hyprutils::OS::CFileDescriptor server{sockets[0]};
    m_socket = Hyprutils::OS::CFileDescriptor{sockets[1]};
    m_client = wl_client_create(m_display.get(), server.get());
    ASSERT_NE(m_client, nullptr);
    server.take();
    m_installedGlobals                = true;
    m_previousCompositor              = std::move(Core::compositor());
    Core::compositor()                = makeUnique<Core::CCompositor>(true);
    Core::compositor()->m_wlDisplay   = m_display.get();
    Core::compositor()->m_wlEventLoop = wl_display_get_event_loop(m_display.get());
    m_previousWatcher                 = std::move(Config::watcher());
    Config::watcher()                 = makeUnique<Config::CConfigWatcher>();
    m_previousConfig                  = std::move(Config::mgr());
    Config::mgr()                     = makeUnique<Config::Lua::CConfigManager>();
    CConfigValueBase::flushCaches();
    m_previousBus           = std::move(Event::bus());
    Event::bus()            = makeUnique<Event::CEventBus>();
    m_previousColor         = std::move(PROTO::colorManagement);
    m_previousCore          = std::move(PROTO::compositor);
    m_previousSubcompositor = std::move(PROTO::subcompositor);
    m_previousPresentation  = std::move(PROTO::presentation);
    PROTO::colorManagement  = makeUnique<CColorManagementProtocol>(&wp_color_manager_v1_interface, 3, "cm-test");
    PROTO::compositor       = makeUnique<CWLCompositorProtocol>(&wl_compositor_interface, 6, "cm-core-test");
    PROTO::subcompositor    = makeUnique<CWLSubcompositorProtocol>(&wl_subcompositor_interface, 1, "cm-subcompositor-test");
    PROTO::presentation     = makeUnique<CPresentationProtocol>(&wp_presentation_interface, 2, "cm-presentation-test");
}

void CColorManagementProtocolTest::TearDown() {
    if (m_display)
        wl_display_destroy_clients(m_display.get());
    if (!m_installedGlobals)
        return;
    PROTO::colorManagement = std::move(m_previousColor);
    PROTO::compositor      = std::move(m_previousCore);
    PROTO::subcompositor   = std::move(m_previousSubcompositor);
    PROTO::presentation    = std::move(m_previousPresentation);
    Config::mgr()          = std::move(m_previousConfig);
    Config::watcher()      = std::move(m_previousWatcher);
    if (Config::mgr())
        CConfigValueBase::flushCaches();
    Event::bus()       = std::move(m_previousBus);
    Core::compositor() = std::move(m_previousCompositor);
}

void CColorManagementProtocolTest::request(uint32_t object, uint16_t opcode, std::initializer_list<uint32_t> arguments) {
    std::vector<uint32_t> message{object, sc<uint32_t>(((arguments.size() + 2) * sizeof(uint32_t) << 16) | opcode)};
    message.insert(message.end(), arguments);
    ASSERT_EQ(send(m_socket.get(), message.data(), message.size() * sizeof(uint32_t), MSG_NOSIGNAL), sc<ssize_t>(message.size() * sizeof(uint32_t)));
    ASSERT_EQ(wl_event_loop_dispatch(wl_display_get_event_loop(m_display.get()), 0), 0);
    wl_display_flush_clients(m_display.get());
}

void CColorManagementProtocolTest::expectError(uint32_t object, uint32_t code) {
    std::array<uint32_t, 4096> events{};
    const auto                 bytes = recv(m_socket.get(), events.data(), sizeof(events), MSG_DONTWAIT);
    ASSERT_GT(bytes, 0);
    size_t offset = 0;
    while ((offset + 2) * sizeof(uint32_t) <= sc<size_t>(bytes)) {
        const auto size = events[offset + 1] >> 16;
        ASSERT_GE(size, 8U);
        ASSERT_LE(offset * sizeof(uint32_t) + size, sc<size_t>(bytes));
        if (events[offset] == 1 && (events[offset + 1] & 0xFFFF) == 0) {
            ASSERT_GE(size, 20U);
            EXPECT_EQ(events[offset + 2], object);
            EXPECT_EQ(events[offset + 3], code);
            return;
        }
        offset += size / sizeof(uint32_t);
    }
    FAIL() << "No wl_display.error event received";
}

void CColorManagementProtocolTest::expectEvent(uint32_t object, uint16_t opcode, std::optional<uint32_t> argument) {
    if (argument)
        expectEventArguments(object, opcode, {*argument});
    else
        expectEventArguments(object, opcode, {});
}

void CColorManagementProtocolTest::expectEventArguments(uint32_t object, uint16_t opcode, std::initializer_list<uint32_t> arguments) {
    std::array<uint32_t, 4096> events{};
    const auto                 bytes = recv(m_socket.get(), events.data(), sizeof(events), MSG_DONTWAIT);
    ASSERT_GT(bytes, 0);
    size_t offset = 0;
    while ((offset + 2) * sizeof(uint32_t) <= sc<size_t>(bytes)) {
        const auto size = events[offset + 1] >> 16;
        ASSERT_GE(size, 8U);
        EXPECT_FALSE(events[offset] == 1 && (events[offset + 1] & 0xFFFF) == 0) << "Unexpected wl_display.error";
        if (events[offset] == object && (events[offset + 1] & 0xFFFF) == opcode) {
            ASSERT_GE(size, (arguments.size() + 2) * sizeof(uint32_t));
            ASSERT_LE(offset + 2 + arguments.size(), sc<size_t>(bytes) / sizeof(uint32_t));
            EXPECT_TRUE(std::ranges::equal(arguments, std::span(events).subspan(offset + 2, arguments.size())));
            return;
        }
        offset += size / sizeof(uint32_t);
    }
    FAIL() << "Event " << opcode << " was not sent to object " << object;
}

void CColorManagementProtocolTest::createParams(uint32_t version) {
    PROTO::colorManagement->bindManager(m_client, nullptr, version, 2);
    request(2, 5, {3});
}

void CColorManagementProtocolTest::createSurface() {
    PROTO::colorManagement->bindManager(m_client, nullptr, 1, 2);
    PROTO::compositor->bindManager(m_client, nullptr, 6, 3);
    request(3, 0, {4});
    ASSERT_NE(wl_client_get_object(m_client, 4), nullptr);
}

class CFeedbackTestOutput : public Aquamarine::IOutput {
  public:
    bool commit() override {
        return false;
    }
    bool test() override {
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

class CFeedbackTestMonitor : public Monitor::CMonitor {
  public:
    CFeedbackTestMonitor(SP<Aquamarine::IOutput> output, bool enabled);
    bool enabled() const override;

  private:
    bool m_testEnabled = false;
};

CFeedbackTestMonitor::CFeedbackTestMonitor(SP<Aquamarine::IOutput> output, bool enabled) : CMonitor(output), m_testEnabled(enabled) {
    ;
}

bool CFeedbackTestMonitor::enabled() const {
    return m_testEnabled;
}

class CColorManagementMonitorFeedbackTest : public CColorManagementProtocolTest {
  protected:
    void SetUp() override;
    void TearDown() override;
    void checkUnavailableMonitor(bool detached);
    void checkRemovedOutput(bool requestInfo);

  private:
    UP<Animation::CHyprAnimationManager> m_previousAnimations;
    UP<Config::CAnimationTreeController> m_previousTree;
    UP<State::CMonitorStateTracker>      m_previousMonitors;
};

void CColorManagementMonitorFeedbackTest::SetUp() {
    CColorManagementProtocolTest::SetUp();
    m_previousAnimations    = std::move(Animation::mgr());
    m_previousTree          = std::move(Config::animationTree());
    m_previousMonitors      = std::move(State::monitorState());
    Animation::mgr()        = makeUnique<Animation::CHyprAnimationManager>();
    Config::animationTree() = makeUnique<Config::CAnimationTreeController>();
    State::monitorState()   = makeUnique<State::CMonitorStateTracker>();
}

void CColorManagementMonitorFeedbackTest::TearDown() {
    State::monitorState().reset();
    Animation::mgr().reset();
    Config::animationTree().reset();
    CColorManagementProtocolTest::TearDown();
    Animation::mgr()        = std::move(m_previousAnimations);
    Config::animationTree() = std::move(m_previousTree);
    State::monitorState()   = std::move(m_previousMonitors);
}

void CColorManagementMonitorFeedbackTest::checkUnavailableMonitor(bool detached) {
    createSurface();
    const auto surface = CWLSurfaceResource::fromResource(wl_client_get_object(m_client, 4));
    ASSERT_TRUE(surface);
    auto monitor                = makeShared<CFeedbackTestMonitor>(makeShared<CFeedbackTestOutput>(), detached);
    monitor->m_self             = monitor;
    monitor->m_imageDescription = DEFAULT_HDR_IMAGE_DESCRIPTION;
    surface->m_enteredOutputs.emplace_back(monitor);
    if (detached)
        monitor->m_output.reset();

    // The stale per-surface reference must not supply its old HDR description.
    EXPECT_EQ(surface->getPreferredImageDescription(), getDefaultImageDescription());
    request(2, 3, {5, 4}); // wp_color_manager_v1.get_surface_feedback
    PROTO::colorManagement->onImagePreferredChanged();
    request(5, 1, {6}); // wp_color_management_surface_feedback_v1.get_preferred
    expectEvent(6, 1);  // wp_image_description_v1.ready
    surface->m_enteredOutputs.clear();
}

TEST_F(CColorManagementMonitorFeedbackTest, DetachedMonitorUsesGlobalPreferredDescription) {
    checkUnavailableMonitor(true);
}

TEST_F(CColorManagementMonitorFeedbackTest, DisabledMonitorUsesGlobalPreferredDescription) {
    checkUnavailableMonitor(false);
}

TEST_F(CColorManagementMonitorFeedbackTest, InertFeedbackSurvivesDescriptionChange) {
    createSurface();
    request(2, 3, {5, 4});
    request(4, 0, {});
    PROTO::colorManagement->onMonitorImageDescriptionChanged({});
    PROTO::colorManagement->onImagePreferredChanged();
    request(5, 1, {6});
    expectError(5, WP_COLOR_MANAGEMENT_SURFACE_FEEDBACK_V1_ERROR_INERT);
}

TEST_F(CColorManagementProtocolTest, InertSurfaceRejectsUnset) {
    createSurface();
    request(2, 2, {5, 4});
    request(4, 0, {});
    request(5, 2, {});
    expectError(5, WP_COLOR_MANAGEMENT_SURFACE_V1_ERROR_INERT);
}

TEST_F(CColorManagementProtocolTest, DescriptionAndDestructionAreDoubleBuffered) {
    createSurface();
    request(2, 2, {5, 4});
    request(2, 5, {6});
    request(6, 1, {WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_GAMMA22});
    request(6, 3, {WP_COLOR_MANAGER_V1_PRIMARIES_SRGB});
    request(6, 0, {7});
    const auto surface = CWLSurfaceResource::fromResource(wl_client_get_object(m_client, 4));
    ASSERT_TRUE(surface);
    ASSERT_TRUE(surface->m_colorManagement);
    request(5, 1, {7, WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL});
    EXPECT_FALSE(surface->m_current.imageDescription);
    request(7, 0, {});
    EXPECT_TRUE(surface->m_pending.imageDescription);
    request(4, 6, {});
    ASSERT_TRUE(surface->m_current.imageDescription);
    EXPECT_EQ(surface->m_current.imageDescription->value().transferFunction, CM_TRANSFER_FUNCTION_GAMMA22);
    // Destroying the extension object unsets the description only on the next commit.
    request(5, 0, {});
    EXPECT_FALSE(surface->m_colorManagement);
    EXPECT_TRUE(surface->m_current.imageDescription);
    EXPECT_EQ(Render::surfaceSourceTF(surface->m_current, CM_TRANSFER_FUNCTION_GAMMA22, NTransferFunction::TF_SRGB), CM_TRANSFER_FUNCTION_GAMMA22);
    request(4, 6, {});
    EXPECT_FALSE(surface->m_current.imageDescription);
    EXPECT_EQ(Render::surfaceSourceTF(surface->m_current, CM_TRANSFER_FUNCTION_GAMMA22, NTransferFunction::TF_SRGB), CM_TRANSFER_FUNCTION_SRGB);
}

void CColorManagementMonitorFeedbackTest::checkRemovedOutput(bool requestInfo) {
    createSurface();
    request(2, 2, {5, 4});
    auto monitor                = makeShared<CFeedbackTestMonitor>(makeShared<CFeedbackTestOutput>(), true);
    monitor->m_self             = monitor;
    monitor->m_imageDescription = getDefaultImageDescription();
    auto output                 = makeShared<CWLOutputProtocol>(&wl_output_interface, 4, "cm-output-test", monitor);
    output->m_self              = output;
    output->bindManager(m_client, nullptr, 4, 6);
    request(2, 1, {7, 6});
    request(6, 0, {}); // wl_output.release
    request(7, 1, {8});
    expectEvent(8, 1);
    output->remove();
    request(7, 1, {9});
    expectEvent(9, 0, WP_IMAGE_DESCRIPTION_V1_CAUSE_NO_OUTPUT);
    if (requestInfo) {
        request(9, 1, {10});
        expectError(9, WP_IMAGE_DESCRIPTION_V1_ERROR_NOT_READY);
    } else {
        request(5, 1, {9, WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL});
        expectError(5, WP_COLOR_MANAGEMENT_SURFACE_V1_ERROR_IMAGE_DESCRIPTION);
    }
}

TEST_F(CColorManagementMonitorFeedbackTest, RemovedOutputDescriptionRejectsInformation) {
    checkRemovedOutput(true);
}

TEST_F(CColorManagementMonitorFeedbackTest, RemovedOutputDescriptionRejectsSurfaceUse) {
    checkRemovedOutput(false);
}

TEST_F(CColorManagementProtocolTest, ManagerDestructionPreservesCreator) {
    createParams();
    request(2, 0, {});
    EXPECT_EQ(wl_client_get_object(m_client, 2), nullptr);
    request(3, 1, {WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_LINEAR});
    request(3, 3, {WP_COLOR_MANAGER_V1_PRIMARIES_SRGB});
    request(3, 0, {4});
    expectEvent(4, 1);
}

TEST_F(CColorManagementMonitorFeedbackTest, UnchangedFeedbackIsSilentBeforeAndAfterQuery) {
    createSurface();
    request(2, 3, {5, 4});
    expectEvent(2, 4); // drain manager advertisement
    const auto recheck = [&] {
        PROTO::colorManagement->onImagePreferredChanged();
        wl_display_flush_clients(m_display.get());
        char byte = 0;
        EXPECT_EQ(recv(m_socket.get(), &byte, 1, MSG_DONTWAIT), -1);
        EXPECT_EQ(errno, EAGAIN);
    };
    recheck();
    request(5, 1, {6});
    expectEvent(6, 1);
    recheck();
}

TEST_F(CColorManagementProtocolTest, NarrowWireLuminanceRangesAreValid) {
    createParams();
    request(3, 5, {20479999, 2048, 2048});
    request(3, 7, {20479999, 2048});
    request(3, 1, {WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_LINEAR});
    request(3, 3, {WP_COLOR_MANAGER_V1_PRIMARIES_SRGB});
    request(3, 0, {4});
    expectEvent(4, 1);
}

TEST_F(CColorManagementProtocolTest, V1RejectsLightLevelAboveFractionalPQMaximum) {
    createParams();
    request(3, 5, {7500, 0, 203});
    request(3, 1, {WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ});
    request(3, 3, {WP_COLOR_MANAGER_V1_PRIMARIES_BT2020});
    request(3, 8, {10001});
    request(3, 0, {4});
    expectError(3, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INVALID_LUMINANCE);
}

TEST_F(CColorManagementProtocolTest, V2PermitsLightLevelAboveFractionalPQMaximum) {
    createParams(2);
    request(3, 1, {WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ});
    request(3, 5, {7500, 0, 203});
    request(3, 3, {WP_COLOR_MANAGER_V1_PRIMARIES_BT2020});
    request(3, 8, {10001});
    request(3, 0, {4});
    expectEvent(4, 2);
}

TEST_F(CColorManagementProtocolTest, PALMMasteringPrimariesOnTriangleBoundaryAreValid) {
    createParams();
    request(3, 1, {WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ});
    request(3, 3, {WP_COLOR_MANAGER_V1_PRIMARIES_BT2020});
    request(3, 6, {670000, 330000, 210000, 710000, 140000, 80000, 310000, 316000});
    request(3, 0, {4});
    expectEvent(4, 1);
}

TEST_F(CColorManagementProtocolTest, WhiteAtNTSCPrimaryFails) {
    createParams();
    request(3, 1, {WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_LINEAR});
    request(3, 4, {630000, 340000, 310000, 595000, 155000, 70000, 630000, 340000});
    request(3, 0, {4});
    expectEvent(4, 0, WP_IMAGE_DESCRIPTION_V1_CAUSE_UNSUPPORTED);
}

TEST_F(CColorManagementProtocolTest, IncompleteCreatorIsRejected) {
    createParams();
    request(3, 1, {WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ});
    request(3, 0, {4});
    expectError(3, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INCOMPLETE_SET);
}

TEST_F(CColorManagementProtocolTest, ZeroMasteringRangeIsRejected) {
    createParams();
    request(3, 7, {0, 0});
    expectError(3, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INVALID_LUMINANCE);
}

TEST_F(CColorManagementProtocolTest, ContentLightLevelsAreOrdered) {
    createParams();
    request(3, 1, {WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ});
    request(3, 3, {WP_COLOR_MANAGER_V1_PRIMARIES_BT2020});
    request(3, 8, {400});
    request(3, 9, {500});
    request(3, 0, {4});
    expectError(3, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INVALID_LUMINANCE);
}

TEST_F(CColorManagementProtocolTest, TFPowerUsesCreatorErrorCode) {
    createParams();
    request(3, 2, {22000});
    expectError(3, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_UNSUPPORTED_FEATURE);
}

TEST_F(CColorManagementProtocolTest, VersionOneRejectsCompoundPower) {
    createParams();
    request(3, 1, {WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_COMPOUND_POWER_2_4});
    expectError(3, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INVALID_TF);
}

TEST_F(CColorManagementProtocolTest, VersionOneRejectsExtendedSRGB) {
    createParams();
    request(3, 1, {WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_SRGB});
    expectError(3, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INVALID_TF);
}

TEST_F(CColorManagementProtocolTest, VersionOneRejectsAmbiguousSRGB) {
    createParams();
    request(3, 1, {WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_SRGB});
    expectError(3, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INVALID_TF);
}

TEST_F(CColorManagementProtocolTest, VersionTwoRejectsDeprecatedSRGB) {
    createParams(2);
    request(3, 1, {WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_SRGB});
    expectError(3, WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INVALID_TF);
}

TEST_F(CColorManagementProtocolTest, ExplicitZeroPrimariesFail) {
    createParams();
    request(3, 1, {WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_GAMMA22});
    request(3, 4, {0, 0, 0, 0, 0, 0, 0, 0});
    request(3, 0, {4});
    expectEvent(4, 0, WP_IMAGE_DESCRIPTION_V1_CAUSE_UNSUPPORTED); // wp_image_description_v1.failed
}

TEST_F(CColorManagementProtocolTest, NonPhysicalMasteringPrimariesFail) {
    createParams();
    request(3, 1, {WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ});
    request(3, 3, {WP_COLOR_MANAGER_V1_PRIMARIES_BT2020});
    // Mastering display chromaticities outside the xy unit triangle can't describe a display, nor be sent as HDR metadata.
    request(3, 6, {INT32_MAX, INT32_MAX, 265000, 690000, 150000, 60000, 312700, 329000});
    request(3, 0, {4});
    expectEvent(4, 0, WP_IMAGE_DESCRIPTION_V1_CAUSE_UNSUPPORTED); // wp_image_description_v1.failed
}

TEST_F(CColorManagementProtocolTest, PreferredDescriptionOfAnOrphanedSubsurface) {
    createSurface();
    request(3, 0, {5});
    PROTO::subcompositor->bindManager(m_client, nullptr, 1, 6);
    request(6, 1, {7, 5, 4}); // child 5 below parent 4
    const auto child = CWLSurfaceResource::fromResource(wl_client_get_object(m_client, 5));
    ASSERT_TRUE(child);
    // The parent goes away while the wl_subsurface and its role stay: the child falls back to its own outputs.
    request(4, 0, {});
    EXPECT_TRUE(child->getPreferredImageDescription());
}

static SP<CWLSubsurfaceResource> subsurfaceOf(wl_client* client, uint32_t surface) {
    const auto SURF = CWLSurfaceResource::fromResource(wl_client_get_object(client, surface));
    return sc<CSubsurfaceRole*>(SURF->m_role.get())->m_subsurface.lock();
}

TEST_F(CColorManagementProtocolTest, SubsurfaceOfAnOrphanedSubsurface) {
    createSurface();
    request(3, 0, {5});
    PROTO::subcompositor->bindManager(m_client, nullptr, 1, 6);
    request(6, 1, {7, 5, 4});
    request(4, 0, {});
    request(3, 0, {8});
    // the parent's own parent is gone, so there's no top-level surface to compare against
    request(6, 1, {9, 8, 5});
    ASSERT_TRUE(subsurfaceOf(m_client, 8));
    EXPECT_FALSE(subsurfaceOf(m_client, 8)->t1Parent());
    EXPECT_EQ(subsurfaceOf(m_client, 8)->posRelativeToParent(), Vector2D{});
}

TEST_F(CColorManagementProtocolTest, DeeplyNestedSubsurfaceWalksEveryAncestor) {
    createSurface();
    request(3, 0, {5});
    PROTO::subcompositor->bindManager(m_client, nullptr, 1, 6);
    request(6, 1, {7, 5, 4});
    request(3, 0, {8});
    request(6, 1, {9, 8, 5});
    request(3, 0, {10});
    request(6, 1, {11, 10, 8});
    request(7, 1, {100, 0});
    request(9, 1, {10, 0});
    request(11, 1, {1, 0});
    const auto LEAF = subsurfaceOf(m_client, 10);
    EXPECT_EQ(LEAF->posRelativeToParent(), (Vector2D{111, 0}));
    EXPECT_EQ(LEAF->t1Parent(), CWLSurfaceResource::fromResource(wl_client_get_object(m_client, 4)));
}

TEST_F(CColorManagementProtocolTest, ParametricDescriptionIsFreedOnResourceDestroy) {
    createParams();
    request(3, 1, {WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_GAMMA22});
    request(3, 4, {640123, 330000, 300000, 600000, 150000, 60000, 312700, 329000});
    request(3, 5, {123, 997, 149});
    request(3, 0, {4});
    auto resource = CColorManagementImageDescription::fromReference(wl_client_get_object(m_client, 4));
    ASSERT_TRUE(resource);
    ASSERT_TRUE(resource->ready());
    const auto                  id          = resource->m_settings->id();
    const auto                  primariesId = resource->m_settings->getPrimaries()->id();
    WP<const CImageDescription> weak        = resource->m_settings;
    resource.reset();
    request(4, 0, {});
    EXPECT_TRUE(weak.expired());
    EXPECT_FALSE(CImageDescription::from(id));
    EXPECT_FALSE(CPrimaries::from(primariesId));
}

TEST_F(CColorManagementProtocolTest, ClientDisconnectReleasesParametricDescription) {
    createParams();
    request(3, 1, {WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_GAMMA22});
    request(3, 4, {640321, 330000, 300000, 600000, 150000, 60000, 312700, 329000});
    request(3, 0, {4});
    auto resource = CColorManagementImageDescription::fromReference(wl_client_get_object(m_client, 4));
    ASSERT_TRUE(resource);
    ASSERT_TRUE(resource->ready());
    const auto                  id          = resource->m_settings->id();
    const auto                  primariesId = resource->m_settings->getPrimaries()->id();
    WP<const CImageDescription> weak        = resource->m_settings;
    resource.reset();
    wl_display_destroy_clients(m_display.get());
    m_client = nullptr;
    EXPECT_TRUE(weak.expired());
    EXPECT_FALSE(CImageDescription::from(id));
    EXPECT_FALSE(CPrimaries::from(primariesId));
}

TEST_F(CColorManagementProtocolTest, MinimumLuminanceUsesTheSameUnitsInBothWireEvents) {
    SImageDescription settings;
    settings.luminances          = {.min = 0.99995F, .max = 10000, .reference = 1};
    settings.masteringLuminances = {.min = settings.luminances.min, .max = 1};
    CColorManagementImageDescriptionInfo info{makeShared<CWpImageDescriptionInfoV1>(m_client, 1, 2), settings};
    ASSERT_TRUE(info.good());
    wl_display_flush_clients(m_display.get());

    std::array<uint32_t, 128> events{};
    const auto                bytes = recv(m_socket.get(), events.data(), sizeof(events), MSG_DONTWAIT);
    ASSERT_GT(bytes, 0);
    bool primary = false, target = false;
    for (size_t offset = 0; offset + 2 <= sc<size_t>(bytes) / 4;) {
        const auto words = (events[offset + 1] >> 16) / 4;
        ASSERT_GE(words, 2U);
        ASSERT_LE(offset + words, sc<size_t>(bytes) / 4);
        const auto opcode = events[offset + 1] & 0xffff;
        if (events[offset] == 2 && (opcode == 6 || opcode == 8)) {
            ASSERT_EQ(words, opcode == 6 ? 5U : 4U);
            EXPECT_EQ(events[offset + 2], 9999U);
            if (opcode == 6) {
                primary = true;
                EXPECT_EQ(events[offset + 4], 1U);
            } else {
                target = true;
                EXPECT_EQ(events[offset + 3], 1U);
            }
        }
        offset += words;
    }
    EXPECT_TRUE(primary);
    EXPECT_TRUE(target);
}

TEST_F(CColorManagementProtocolTest, UnrepresentableBT1886RangeFailsWithoutDisconnect) {
    createParams();
    request(3, 5, {40959999, 4096, 4096});
    request(3, 1, {WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_BT1886});
    request(3, 3, {WP_COLOR_MANAGER_V1_PRIMARIES_SRGB});
    request(3, 0, {4});
    expectEvent(4, 0, WP_IMAGE_DESCRIPTION_V1_CAUSE_UNSUPPORTED);
    request(2, 5, {5});
    ASSERT_NE(wl_client_get_object(m_client, 5), nullptr);
}

TEST_F(CColorManagementProtocolTest, UnsupportedHLGBlackLiftFails) {
    createParams();
    request(3, 5, {9900000, 1000, 1000});
    request(3, 1, {WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_HLG});
    request(3, 3, {WP_COLOR_MANAGER_V1_PRIMARIES_SRGB});
    request(3, 0, {4});
    expectEvent(4, 0, WP_IMAGE_DESCRIPTION_V1_CAUSE_UNSUPPORTED);
}

TEST_F(CColorManagementProtocolTest, PrimariesSingularAfterFloatConversionFail) {
    createParams();
    request(3, 1, {WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_LINEAR});
    request(3, 4, {1024000000, 1024000000, 1024000003, 1024000000, 1024000000, 1024000003, 1024000001, 1024000001});
    request(3, 0, {4});
    expectEvent(4, 0, WP_IMAGE_DESCRIPTION_V1_CAUSE_UNSUPPORTED);
}

TEST_F(CColorManagementMonitorFeedbackTest, BothPreferredQueriesPreservePendingNotification) {
    createSurface();
    request(2, 3, {5, 4});
    expectEvent(2, 4);
    auto monitor                = makeShared<CFeedbackTestMonitor>(makeShared<CFeedbackTestOutput>(), true);
    monitor->m_self             = monitor;
    monitor->m_imageDescription = DEFAULT_HDR_IMAGE_DESCRIPTION;
    auto& monitors              = const_cast<std::vector<PHLMONITOR>&>(State::monitorState()->monitors());
    monitors.emplace_back(monitor);
    request(5, 1, {6});
    expectEvent(6, 1);
    request(5, 2, {7});
    expectEvent(7, 1);
    const auto recheck = [&] {
        PROTO::colorManagement->onImagePreferredChanged();
        wl_display_flush_clients(m_display.get());
    };
    recheck();
    expectEvent(5, 0, DEFAULT_HDR_IMAGE_DESCRIPTION->id());
    monitors.clear();
    recheck();
    expectEvent(5, 0, getDefaultImageDescription()->id());
    recheck();
    char byte = 0;
    EXPECT_EQ(recv(m_socket.get(), &byte, 1, MSG_DONTWAIT), -1);
    EXPECT_EQ(errno, EAGAIN);
}

TEST_F(CColorManagementMonitorFeedbackTest, ReportsSwitchBackAfterQueryBeforeNotification) {
    createSurface();
    request(2, 3, {5, 4});
    expectEvent(2, 4);
    auto monitor                = makeShared<CFeedbackTestMonitor>(makeShared<CFeedbackTestOutput>(), true);
    monitor->m_self             = monitor;
    monitor->m_imageDescription = DEFAULT_HDR_IMAGE_DESCRIPTION;
    auto& monitors              = const_cast<std::vector<PHLMONITOR>&>(State::monitorState()->monitors());

    for (uint16_t query : {1, 2}) {
        const uint32_t id = 5U + query;
        monitors.emplace_back(monitor);
        request(5, query, {id});
        expectEvent(id, 1, DEFAULT_HDR_IMAGE_DESCRIPTION->id());
        monitors.clear();

        PROTO::colorManagement->onImagePreferredChanged();
        wl_display_flush_clients(m_display.get());
        expectEvent(5, 0, getDefaultImageDescription()->id());
    }
}

TEST_F(CColorManagementMonitorFeedbackTest, OutputInfoPreservesLuminanceWireUnits) {
    createSurface();
    auto monitor                = makeShared<CFeedbackTestMonitor>(makeShared<CFeedbackTestOutput>(), true);
    monitor->m_self             = monitor;
    auto description            = DEFAULT_SRGB_IMAGE_DESCRIPTION->value();
    description.luminances      = {.min = 4095.9999, .max = 16777217, .reference = 16777219};
    monitor->m_imageDescription = CImageDescription::from(description);
    auto output                 = makeShared<CWLOutputProtocol>(&wl_output_interface, 4, "cm-output-test", monitor);
    output->m_self              = output;
    output->bindManager(m_client, nullptr, 4, 5);
    request(2, 1, {6, 5});
    request(5, 0, {});
    request(6, 1, {7});
    expectEvent(7, 1);
    request(7, 1, {8});
    expectEventArguments(8, 6, {40959999, 16777217, 16777219});
    request(7, 1, {9});
    expectEventArguments(9, 8, {40959999, 16777217});
}
