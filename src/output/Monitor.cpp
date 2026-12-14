#include "Monitor.hpp"
#include "../helpers/cm/Luminance.hpp"
#include "../helpers/cm/OutputEncoding.hpp"
#include "MonitorScale.hpp"
#include "../desktop/view/window/WindowEffectsController.hpp"
#include "../desktop/view/window/WindowPresentation.hpp"
#include "../helpers/MiscFunctions.hpp"
#include "../helpers/Format.hpp"
#include "../macros.hpp"
#include "SharedDefs.hpp"
#include "../helpers/TransferFunction.hpp"
#include "../helpers/math/Math.hpp"
#include "../protocols/ColorManagement.hpp"
#include "../Compositor.hpp"
#include "../config/ConfigValue.hpp"
#include "../config/shared/monitor/MonitorRuleManager.hpp"
#include "../config/shared/workspace/WorkspaceRuleManager.hpp"
#include "../config/shared/animation/AnimationTree.hpp"
#include "../protocols/GammaControl.hpp"
#include "../protocols/LayerShell.hpp"
#include "../protocols/PresentationTime.hpp"
#include "../protocols/DRMLease.hpp"
#include "../protocols/DRMSyncobj.hpp"
#include "../protocols/core/Output.hpp"
#include "../protocols/Screencopy.hpp"
#include "../protocols/ToplevelExport.hpp"
#include "../pointer/PointerManager.hpp"
#include "../pointer/PointerController.hpp"
#include "../layout/target/Target.hpp"
#include "../eventLoop/EventLoopManager.hpp"
#include "../protocols/core/Compositor.hpp"
#include "../protocols/core/DataDevice.hpp"
#include "../render/Renderer.hpp"
#include "../render/OpenGL.hpp"
#include "../ipc/s2/S2.hpp"
#include "../screenshare/ScreenshareManager.hpp"
#include "../animation/AnimationManager.hpp"
#include "../animation/WorkspaceAnimationController.hpp"
#include "../input/InputManager.hpp"
#include "../fullscreen/FullscreenController.hpp"
#include "../errorOverlay/Overlay.hpp"
#include "../layout/LayoutManager.hpp"
#include "../layout/space/Space.hpp"
#include "../layout/algorithm/Algorithm.hpp"
#include "../i18n/Engine.hpp"
#include "../helpers/cm/HardwareCM.hpp"
#include "../helpers/cm/ColorManagement.hpp"
#include "../state/MonitorState.hpp"
#include "../state/MonitorLayoutController.hpp"
#include "../state/workspace/PlacementController.hpp"
#include "../state/workspace/State.hpp"
#include "../state/workspace/LifecyclePolicyAdapter.hpp"
#include "../workspace/query/Query.hpp"
#include "../helpers/time/Time.hpp"
#include "../desktop/view/LayerSurface.hpp"
#include "../desktop/state/GlobalWindowController.hpp"
#include "../desktop/state/FocusState.hpp"
#include "../desktop/state/FadingOutState.hpp"
#include "../event/EventBus.hpp"
#include "../helpers/Drm.hpp"
#include "MonitorFrameScheduler.hpp"
#include "OutputCommitCoordinator.hpp"
#include "MonitorWindowTransaction.hpp"
#include <aquamarine/output/Output.hpp>
#include "debug/log/Logger.hpp"
#include "notification/NotificationOverlay.hpp"
#include "MonitorFrameScheduler.hpp"
#include <hyprutils/memory/UniquePtr.hpp>
#include <hyprutils/string/String.hpp>
#include <hyprutils/utils/ScopeGuard.hpp>
#include <cstring>
#include <climits>
#include <optional>
#include <ranges>
#include <vector>
#include <algorithm>

using namespace Hyprutils::String;
using namespace Hyprutils::Utils;
using namespace Hyprutils::OS;
using enum NContentType::eContentType;
using namespace NColorManagement;
using namespace Desktop::View;
using namespace Render::GL;
using namespace Monitor;

// Older aquamarine builds (including the pinned fork revision) derive max_bpc from the
// scanout format and have no explicit setter. Use the setter only where it exists.
template <typename TState>
static void setOutputMaxBpc(TState& state, uint8_t maxBpc) {
    if constexpr (requires { state.setMaxBpc(maxBpc); })
        state.setMaxBpc(maxBpc);
}

constexpr const char* drmFormatToString(uint32_t drmFormat) {
    switch (drmFormat) {
        case DRM_FORMAT_XRGB2101010: return "DRM_FORMAT_XRGB2101010";
        case DRM_FORMAT_XBGR2101010: return "DRM_FORMAT_XBGR2101010";
        case DRM_FORMAT_XRGB8888: return "DRM_FORMAT_XRGB8888";
        case DRM_FORMAT_XBGR8888: return "DRM_FORMAT_XBGR8888";
        default: return "Invalid";
    }
}

CMonitor::CMonitor(SP<Aquamarine::IOutput> output_) : m_name(output_->name), m_state(this), m_output(output_), m_imageDescription(getDefaultImageDescription()) {
    Animation::mgr()->createAnimation(0.f, m_specialFade, Config::animationTree()->getAnimationPropertyConfig("specialWorkspaceIn"), AVARDAMAGE_NONE);
    m_specialFade->setUpdateCallback([this](auto) { Render::renderer()->damageMonitor(m_self.lock()); });
    Animation::mgr()->createAnimation(0.f, m_specialDim, Config::animationTree()->getAnimationPropertyConfig("specialWorkspaceIn"), AVARDAMAGE_NONE);
    m_specialDim->setUpdateCallback([this](auto) { Render::renderer()->damageMonitor(m_self.lock()); });
    Animation::mgr()->createAnimation(0.f, m_specialBlur, Config::animationTree()->getAnimationPropertyConfig("specialWorkspaceIn"), AVARDAMAGE_NONE);
    m_specialBlur->setUpdateCallback([this](auto) { Render::renderer()->damageMonitor(m_self.lock()); });
    static auto PZOOMFACTOR = CConfigValue<Config::FLOAT>("cursor:zoom_factor");
    Animation::mgr()->createAnimation(*PZOOMFACTOR, m_cursorZoom, Config::animationTree()->getAnimationPropertyConfig("zoomFactor"), AVARDAMAGE_NONE);
    m_cursorZoom->setUpdateCallback([this](auto) { Render::renderer()->damageMonitor(m_self.lock()); });
    Animation::mgr()->createAnimation(0.F, m_zoomAnimProgress, Config::animationTree()->getAnimationPropertyConfig("monitorAdded"), AVARDAMAGE_NONE);
    m_zoomAnimProgress->setUpdateCallback([this](auto) { Render::renderer()->damageMonitor(m_self.lock()); });
    Animation::mgr()->createAnimation(0.F, m_backgroundOpacity, Config::animationTree()->getAnimationPropertyConfig("monitorAdded"), AVARDAMAGE_NONE);
    m_backgroundOpacity->setUpdateCallback([this](auto) { Render::renderer()->damageMonitor(m_self.lock()); });
    Animation::mgr()->createAnimation(0.F, m_dpmsBlackOpacity, Config::animationTree()->getAnimationPropertyConfig("fadeDpms"), AVARDAMAGE_NONE);
    m_dpmsBlackOpacity->setUpdateCallback([this](auto) { Render::renderer()->damageMonitor(m_self.lock()); });

    m_commitCoordinator = makeUnique<COutputCommitCoordinator>(this);

    // The reload's feedback recheck publishes the offer the reloaded settings give (see getAutoHDRImageDescription). Record it, so the next
    // frame compares against what the clients got.
    m_listeners.configReloaded = Event::bus()->m_events.config.reloaded.listen([this] { updateAutoHDROffer(); });
}

CMonitor::~CMonitor() {
    m_events.destroy.emit();
    if (Render::renderer() && Render::renderer()->glBackend())
        Render::renderer()->glBackend()->destroyMonitorResources(m_self);
}

void CMonitor::onConnect(bool noRule) {
    m_bt2020Signal.reset();
    Event::bus()->m_events.monitor.preAdded.emit(m_self.lock());
    CScopeGuard x = {[]() { State::monitorLayoutController()->arrange(); }};

    m_zoomAnimProgress->setValueAndWarp(0.F);
    m_zoomAnimFrameCounter = 0;

    EventLoop::mgr()->doLater([] {
        State::Workspace::placementController()->ensurePersistentWorkspacesPresent(
            nullptr, [](PHLWORKSPACE ws, PHLMONITOR mon, bool noWarp) { State::Workspace::placementController()->moveWorkspaceToMonitor(ws, mon, noWarp); });
        State::Workspace::placementController()->ensureWorkspacesOnAssignedMonitors(
            [](PHLWORKSPACE ws, PHLMONITOR mon, bool noWarp) { State::Workspace::placementController()->moveWorkspaceToMonitor(ws, mon, noWarp); });
    });

    m_listeners.frame        = m_output->events.frame.listen([this] {
        if (m_frameScheduler)
            m_frameScheduler->onFrame();
    });
    m_listeners.commit       = m_output->events.commit.listen([this] {
        if (!m_commitCoordinator->shouldForwardCommitEvent())
            return;

        m_committedContentType = m_output->state->state().contentType;
        m_events.commit.emit();
    });
    m_listeners.commitResult = m_output->events.commitResult.listen([this](const Aquamarine::IOutput::SCommitResult& result) { m_commitCoordinator->onCommitResult(result); });
    m_listeners.needsFrame   = m_output->events.needsFrame.listen([this] { scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_NEEDS_FRAME); });

    m_listeners.presented = m_output->events.present.listen([this](const Aquamarine::IOutput::SPresentEvent& event) {
        timespec ts{};
        auto     flags = event.flags;

        if (event.when && event.when->tv_sec > 2) {
            // drop this timestamp, it's not valid. Likely drm is cringe. We can't push it further because
            // a) it's wrong, b) our translations aren't 100% accurate and risk underflows
            ts = *event.when;
        } else {
            clock_gettime(CLOCK_MONOTONIC, &ts);
            flags &= ~Aquamarine::IOutput::AQ_OUTPUT_PRESENT_HW_CLOCK;
        }

        PROTO::presentation->onPresented(m_self.lock(), ts, event.refresh, event.seq, flags, event.commitID, event.presented);

        m_commitCoordinator->onPresented(event.commitID, event.presented);

        if (!event.presented) {
            m_damage.damageEntire();
            return;
        }

        if (m_pendingDpmsAnimation) {
            m_pendingDpmsAnimationCounter++;
            // we give ourselves 5 frames of a buffer. The first presentation event still doesn't usually say that we actually
            // are scanning out to the CRTC, and it could still be modesetting.
            // this is not ideal (some CRTCs will just eat frames) but it's better than nothing

            m_dpmsBlackOpacity->setValueAndWarp(1.F);

            if (m_pendingDpmsAnimationCounter == 5) {
                *m_dpmsBlackOpacity    = 0.F;
                m_pendingDpmsAnimation = false;
            }
        }

        if (m_zoomAnimFrameCounter < 5) {
            m_zoomAnimFrameCounter++;

            // we give ourselves 5 frames of a buffer. The first presentation event still doesn't usually say that we actually
            // are scanning out to the CRTC, and it could still be modesetting.
            // this is not ideal (some CRTCs will just eat frames) but it's better than nothing
            m_zoomAnimProgress->setValueAndWarp(0.F);
            if (m_zoomAnimFrameCounter == 5) {
                // start the animation for realzies
                *m_zoomAnimProgress = 1.F;
            }

            // damage the entire display to force a frame immediately
            EventLoop::mgr()->doLater([self = m_self] {
                if (!self)
                    return;

                Render::renderer()->damageMonitor(self.lock());
            });
        }

        // if the monitor has no pending frames, we wont hit the no damage send frame callback path in rendermonitor
        // this becomes really noticeable in new render scheduling. causing firefox to simply wait for a new frame callback.
        // when nothing is scheduling new frames.
        auto mon = m_self.lock();
        if (!isMirror() && !Render::renderer()->shouldRenderMonitor(mon)) {
            auto const NOW = Time::steadyNow();
            if (m_activeWorkspace)
                Render::renderer()->sendFrameEventsToWorkspace(mon, m_activeWorkspace, NOW);
            if (m_activeSpecialWorkspace)
                Render::renderer()->sendFrameEventsToWorkspace(mon, m_activeSpecialWorkspace, NOW);
        }

        m_frameScheduler->onPresented();

        m_events.presented.emit(Time::fromTimespec(&ts));
    });

    m_listeners.destroy = m_output->events.destroy.listen([this] {
        LOG(Log::DEBUG, "Destroy called for monitor {}", m_name);

        m_listeners = {};

        onDisconnect(true);

        m_output              = nullptr;
        m_renderingInitPassed = false;

        State::monitorState()->remove(m_self.lock());
    });

    m_listeners.state = m_output->events.state.listen([this](const Aquamarine::IOutput::SStateEvent& event) {
        if (event.size == Vector2D{}) {
            // an indication to re-set state
            // we can't do much for createdByUser displays I think
            if (m_createdByUser)
                return;

            LOG(Log::DEBUG, "Reapplying monitor rule for {} from a state request", m_name);
            auto cpy = m_activeMonitorRule;
            applyMonitorRule(std::move(cpy));
            State::monitorLayoutController()->scheduleRecheck();
            return;
        }

        if (!m_createdByUser)
            return;

        const auto SIZE = event.size;

        m_forceSize = SIZE;

        auto rule = m_activeMonitorRule;

        if (SIZE == rule.m_resolution)
            return;

        rule.m_resolution = SIZE;

        applyMonitorRule(std::move(rule));
        State::monitorLayoutController()->scheduleRecheck();
    });

    m_frameScheduler         = makeUnique<CMonitorFrameScheduler>(m_self.lock());
    m_frameScheduler->m_self = WP<CMonitorFrameScheduler>(m_frameScheduler);
    m_windowTransaction      = makeUnique<CMonitorWindowTransaction>(m_self.lock());

    m_tearingState.canTear = m_output->getBackend()->type() == Aquamarine::AQ_BACKEND_DRM;

    m_description = m_output->description;
    // remove comma character from description. This allow monitor specific rules to work on monitor with comma on their description
    std::erase(m_description, ',');

    // field is backwards-compatible with intended usage of `szDescription` but excludes the parenthesized DRM node name suffix
    m_shortDescription = trim(std::format("{} {} {}", m_output->make, m_output->model, m_output->serial));
    std::erase(m_shortDescription, ',');

    if (m_output->getBackend()->type() != Aquamarine::AQ_BACKEND_DRM)
        m_createdByUser = true; // should be true. WL and Headless backends should be addable / removable

    // get monitor rule that matches
    auto monitorRule = Config::monitorRuleMgr()->get(m_self.lock());

    if (m_enabled && !monitorRule.m_disabled) {
        auto cpy = monitorRule;
        applyMonitorRule(std::move(cpy));

        m_output->state->resetExplicitFences();
        m_output->state->setEnabled(true);
        m_state.commit();
        return;
    }

    // if it's disabled, disable and ignore
    if (monitorRule.m_disabled) {

        m_output->state->resetExplicitFences();
        m_output->state->setEnabled(false);

        if (!m_state.commit())
            LOG(Log::ERR, "Couldn't commit disabled state on output {}", m_name);

        m_enabled = false;

        m_listeners.frame.reset();
        return;
    }

    if (m_output->nonDesktop) {
        LOG(Log::DEBUG, "Not configuring non-desktop output");

        for (auto& [name, lease] : PROTO::lease) {
            if (!lease || m_output->getBackend() != lease->getBackend())
                continue;

            lease->offer(m_self.lock());
        }

        return;
    }

    m_enabled = true;

    m_output->state->resetExplicitFences();
    m_output->state->setEnabled(true);

    // set mode, also applies
    if (!noRule) {
        auto cpy = monitorRule;
        applyMonitorRule(std::move(cpy));
    }

    if (!m_state.commit())
        LOG(Log::WARN, "state.commit() failed in CMonitor::onCommit");

    m_damage.setSize(m_transformedSize);

    LOG(Log::DEBUG, "Added new monitor with name {} at {:j0} with size {:j0}, pointer {:x}", m_name, m_position, m_pixelSize, rc<uintptr_t>(m_output.get()));

    // Arrange monitors before handing workspaces back to this monitor. A freshly created monitor has an unset
    // position (-1, -1) until it's arranged, and moveWorkspaceToMonitor translates floating windows relative to
    // the target's position. CMonitor::moveTo deliberately doesn't shift windows when moving away from the unset
    // position, so arranging afterwards would leave returning floating windows outside of the monitor.
    State::monitorLayoutController()->arrange();

    if (!isMirror())
        State::Workspace::monitorConnected(m_self.lock());

    m_forceFullFrames = std::max(m_forceFullFrames, 3); // force at least 3 full frames to make sure there is no blinking due to double-buffering.

    if (!m_activeMonitorRule.m_mirrorOf.empty())
        setMirror(m_activeMonitorRule.m_mirrorOf);

    if (!Desktop::focusState()->monitor()) // set the last monitor if it isn't set yet
        Desktop::focusState()->rawMonitorFocus(m_self.lock());

    Render::renderer()->arrangeLayersForMonitor(m_id);
    Layout::mgr()->recalculateMonitor(m_self.lock());

    // ensure VRR (will enable if necessary)
    Config::monitorRuleMgr()->ensureVRR(m_self.lock());

    // verify last mon valid
    bool found = false;
    for (auto const& m : State::monitorState()->monitors()) {
        if (m == Desktop::focusState()->monitor()) {
            found = true;
            break;
        }
    }

    if (!found)
        Desktop::focusState()->rawMonitorFocus(m_self.lock());

    scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_NEW_MONITOR);

    PROTO::gamma->applyGammaToState(m_self.lock());

    m_events.connect.emit();

    IPC::Socket2::sock()->postEvent({"monitoradded", m_name});
    IPC::Socket2::sock()->postEvent({"monitoraddedv2", std::format("{},{},{}", m_id, m_name, m_shortDescription)});
    Event::bus()->m_events.monitor.added.emit(m_self.lock());
}

void CMonitor::onDisconnect(bool destroy) {
    Event::bus()->m_events.monitor.preRemoved.emit(m_self.lock());
    CScopeGuard x = {[this]() {
        if (Core::compositor()->m_isShuttingDown)
            return;
        IPC::Socket2::sock()->postEvent({"monitorremoved", m_name});
        IPC::Socket2::sock()->postEvent({"monitorremovedv2", std::format("{},{},{}", m_id, m_name, m_shortDescription)});
        Event::bus()->m_events.monitor.removed.emit(m_self.lock());
        State::monitorLayoutController()->scheduleRecheck();
    }};

    m_frameScheduler.reset();
    m_windowTransaction.reset();
    m_commitCoordinator->cancelPending();
    clearModeRetry();

    if (!m_enabled || Core::compositor()->m_isShuttingDown)
        return;

    LOG(Log::DEBUG, "onDisconnect called for {}", m_name);

    m_events.disconnect.emit();
    if (Render::renderer() && Render::renderer()->glBackend())
        Render::renderer()->glBackend()->destroyMonitorResources(m_self);

    // Cleanup everything. Move windows back, snap cursor, shit.
    PHLMONITOR BACKUPMON = nullptr;
    for (auto const& m : State::monitorState()->monitors()) {
        if (m.get() != this) {
            BACKUPMON = m;
            break;
        }
    }

    // remove mirror
    if (m_mirrorOf) {
        m_mirrorOf->m_mirrors.erase(std::ranges::find_if(m_mirrorOf->m_mirrors, [&](const auto& other) { return other == m_self; }));

        // unlock software for mirrored monitor
        Pointer::mgr()->unlockSoftwareForMonitor(m_mirrorOf.lock());
        m_mirrorOf.reset();
    }

    if (!m_mirrors.empty()) {
        for (auto const& m : m_mirrors) {
            m->setMirror("");
        }

        Config::monitorRuleMgr()->scheduleReload();
    }

    m_listeners.frame.reset();
    m_listeners.presented.reset();
    m_listeners.needsFrame.reset();
    m_listeners.commit.reset();
    m_listeners.commitResult.reset();

    for (size_t i = 0; i < 4; ++i) {
        for (auto const& ls : m_layerSurfaceLayers[i]) {
            if (ls->m_layerSurface)
                ls->m_layerSurface->sendClosed();
        }
        m_layerSurfaceLayers[i].clear();
    }

    LOG(Log::DEBUG, "Removed monitor {}!", m_name);

    m_enabled             = false;
    m_renderingInitPassed = false;

    State::Workspace::monitorDisconnected(m_self.lock());

    if (BACKUPMON) {
        // snap cursor
        Pointer::pointerController()->warpTo(BACKUPMON->m_position + BACKUPMON->m_transformedSize / 2.F, true);
    } else {
        Desktop::focusState()->surface().reset();
        Desktop::focusState()->window().reset();
        Desktop::focusState()->monitor().reset();
    }

    if (m_activeWorkspace)
        m_activeWorkspace->setVisible(false);
    m_activeWorkspace.reset();

    if (m_output) {
        m_output->state->resetExplicitFences();
        m_output->state->setAdaptiveSync(false);
        m_output->state->setEnabled(false);

        if (!m_state.commit())
            LOG(Log::WARN, "state.commit() failed in CMonitor::onDisconnect");
    }

    if (Desktop::focusState()->monitor() == m_self)
        Desktop::focusState()->rawMonitorFocus(BACKUPMON);

    if (Render::renderer()->m_mostHzMonitor == m_self) {
        int        mostHz         = 0;
        PHLMONITOR pMonitorMostHz = nullptr;

        for (auto const& m : State::monitorState()->monitors()) {
            if (m->m_refreshRate > mostHz && m != m_self) {
                pMonitorMostHz = m;
                mostHz         = m->m_refreshRate;
            }
        }

        Render::renderer()->m_mostHzMonitor = pMonitorMostHz;
    }
}

static NColorManagement::eTransferFunction chooseTF(NTransferFunction::eTF tf) {
    const auto sdrEOTF = NTransferFunction::fromConfig();

    switch (tf) {
        case NTransferFunction::TF_GAMMA22:
        case NTransferFunction::TF_FORCED_GAMMA22: return NColorManagement::CM_TRANSFER_FUNCTION_GAMMA22;
        case NTransferFunction::TF_DEFAULT:
        case NTransferFunction::TF_SRGB: return NColorManagement::CM_TRANSFER_FUNCTION_SRGB;

        case NTransferFunction::TF_AUTO: // use global setting
            switch (sdrEOTF) {
                case NTransferFunction::TF_AUTO: return NColorManagement::CM_TRANSFER_FUNCTION_GAMMA22;
                default: return chooseTF(sdrEOTF);
            }

        default: UNREACHABLE();
    }
}

void CMonitor::applyCMType(NCMType::eCMType cmType, NTransferFunction::eTF cmSdrEotf) {
    const bool hdrPreset           = NCMType::isHDR(cmType);
    auto       oldImageDescription = m_imageDescription;
    const auto chosenSdrEotf       = chooseTF(cmSdrEotf);

    const auto masteringPrimaries = getMasteringPrimaries();
    // The EDID HDR luminances can only be reached in PQ mode. An SDR transfer function tops out at its reference white,
    // so advertising them there gives clients headroom that doesn't exist and makes CM tonemap for the HDR peak.
    const NColorManagement::SImageDescription::SPCMasteringLuminances masteringLuminances =
        hdrPreset ? getMasteringLuminances() : NColorManagement::SImageDescription::SPCMasteringLuminances{};

    const auto maxFALL = hdrPreset ? this->maxFALL() : 0;
    const auto maxCLL  = hdrPreset ? this->maxCLL() : 0;

    switch (cmType) {
        case NCMType::CM_SRGB:
            m_imageDescription = CImageDescription::from({.transferFunction = chosenSdrEotf,
                                                          .primariesNameSet = true,
                                                          .primariesNamed   = NColorManagement::CM_PRIMARIES_SRGB,
                                                          .primaries        = NColorManagement::getPrimaries(NColorManagement::CM_PRIMARIES_SRGB)});
            break;
        case NCMType::CM_WIDE:
            m_imageDescription = CImageDescription::from({.transferFunction    = chosenSdrEotf,
                                                          .primariesNameSet    = true,
                                                          .primariesNamed      = NColorManagement::CM_PRIMARIES_BT2020,
                                                          .primaries           = NColorManagement::getPrimaries(NColorManagement::CM_PRIMARIES_BT2020),
                                                          .masteringPrimaries  = masteringPrimaries,
                                                          .masteringLuminances = masteringLuminances,
                                                          .maxCLL              = maxCLL,
                                                          .maxFALL             = maxFALL});
            break;
        case NCMType::CM_DCIP3:
            m_imageDescription = CImageDescription::from({.transferFunction    = chosenSdrEotf,
                                                          .primariesNameSet    = true,
                                                          .primariesNamed      = NColorManagement::CM_PRIMARIES_DCI_P3,
                                                          .primaries           = NColorManagement::getPrimaries(NColorManagement::CM_PRIMARIES_DCI_P3),
                                                          .masteringPrimaries  = masteringPrimaries,
                                                          .masteringLuminances = masteringLuminances,
                                                          .maxCLL              = maxCLL,
                                                          .maxFALL             = maxFALL});
            break;
        case NCMType::CM_DP3:
            m_imageDescription = CImageDescription::from({.transferFunction    = chosenSdrEotf,
                                                          .primariesNameSet    = true,
                                                          .primariesNamed      = NColorManagement::CM_PRIMARIES_DISPLAY_P3,
                                                          .primaries           = NColorManagement::getPrimaries(NColorManagement::CM_PRIMARIES_DISPLAY_P3),
                                                          .masteringPrimaries  = masteringPrimaries,
                                                          .masteringLuminances = masteringLuminances,
                                                          .maxCLL              = maxCLL,
                                                          .maxFALL             = maxFALL});
            break;
        case NCMType::CM_ADOBE:
            m_imageDescription = CImageDescription::from({.transferFunction    = chosenSdrEotf,
                                                          .primariesNameSet    = true,
                                                          .primariesNamed      = NColorManagement::CM_PRIMARIES_ADOBE_RGB,
                                                          .primaries           = NColorManagement::getPrimaries(NColorManagement::CM_PRIMARIES_ADOBE_RGB),
                                                          .masteringPrimaries  = masteringPrimaries,
                                                          .masteringLuminances = masteringLuminances,
                                                          .maxCLL              = maxCLL,
                                                          .maxFALL             = maxFALL});
            break;
        case NCMType::CM_EDID:
            // Native panel primaries are sent with the default colorimetry; without EDID chromaticities the panel is assumed to be sRGB.
            m_imageDescription = CImageDescription::from(
                {.transferFunction = chosenSdrEotf,
                 .primariesNameSet = !m_output->parsedEDID.chromaticityCoords.has_value(),
                 .primariesNamed   = NColorManagement::CM_PRIMARIES_SRGB,
                 .primaries        = m_output->parsedEDID.chromaticityCoords.has_value() ? masteringPrimaries : NColorManagement::getPrimaries(NColorManagement::CM_PRIMARIES_SRGB),
                 .masteringPrimaries  = masteringPrimaries,
                 .masteringLuminances = masteringLuminances,
                 .maxCLL              = maxCLL,
                 .maxFALL             = maxFALL});
            break;
        case NCMType::CM_HDR:
        case NCMType::CM_HDR_EDID: m_imageDescription = getHDRImageDescription(cmType); break;
        default: UNREACHABLE();
    }

    m_appliedCMType = cmType;

    if (oldImageDescription != m_imageDescription) {
        onImageDescriptionChanged();
        Pointer::mgr()->onMonitorImageDescriptionChanged();
    }
}

void CMonitor::onImageDescriptionChanged() {
    // The auto HDR offer depends on the installed description. Publish both together, before the feedback recheck answers
    // preferred-description requests.
    updateAutoHDROffer();
    if (PROTO::colorManagement)
        PROTO::colorManagement->onMonitorImageDescriptionChanged(m_self);
    m_blurFBDirty = true;
    // the output's colour transform changed, so everything already composited is stale
    Render::renderer()->damageMonitor(m_self.lock());
}

bool CMonitor::reloadICC() {
    // A profile that fails to load leaves the last applied colour state (description, cm and signalling) in place.
    const auto oldDescription = m_imageDescription;
    auto       image          = NColorManagement::SImageDescription::fromICC(m_activeMonitorRule.m_iccFile, m_imageDescription);
    if (!image) {
        LOG(Log::ERR, "icc for {} ({}) failed: {}", m_name, m_activeMonitorRule.m_iccFile, image.error());
        ErrorOverlay::overlay()->queueError(std::format("failed to apply icc {} to {}: {}", m_activeMonitorRule.m_iccFile, m_name, image.error()));
    } else if (const auto PROFILE = CImageDescription::from(*image); PROFILE) {
        m_imageDescription = PROFILE;
        m_cmType           = NCMType::CM_SRGB;
        // an installed profile ends a fallback episode, see applyOutputEncoding
        reportCMFallback(CM_FALLBACK_NONE, m_configuredCMType);
    } else {
        LOG(Log::ERR, "icc for {} ({}) failed 2", m_name, m_activeMonitorRule.m_iccFile);
        ErrorOverlay::overlay()->queueError(std::format("failed to apply icc {} to {}", m_activeMonitorRule.m_iccFile, m_name));
    }

    if (oldDescription == m_imageDescription)
        return false;

    onImageDescriptionChanged();
    return true;
}

bool CMonitor::stageContentType(uint16_t desired) {
    if (m_output->state->state().contentType != desired)
        m_output->state->setContentType(desired);
    return m_committedContentType != desired;
}

void CMonitor::refreshColorConfig() {
    static const auto PVCGT              = CConfigValue<Config::BOOL>("render:icc_vcgt_enabled");
    const auto        source             = NTransferFunction::fromConfig();
    const bool        sourceChanged      = m_appliedGlobalSdrEotf != source;
    const bool        calibrationChanged = !m_activeMonitorRule.m_iccFile.empty() && m_appliedVCGTEnabled != !!*PVCGT;
    if (!sourceChanged && !calibrationChanged)
        return;

    if (calibrationChanged) {
        m_appliedVCGTEnabled = !!*PVCGT;
        if (m_appliedVCGTEnabled)
            reloadICC();
        updateVCGTRamps();
    } else if (m_activeMonitorRule.m_iccFile.empty() && m_sdrEotf == NTransferFunction::TF_AUTO && !NColorManagement::isHDR(m_imageDescription->value()))
        applyCMType(m_cmType, m_sdrEotf);

    Pointer::mgr()->onMonitorImageDescriptionChanged();
    m_appliedGlobalSdrEotf = source;
    m_blurFBDirty          = true;
    m_damage.damageEntire();
    scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_DAMAGE);
}

bool CMonitor::applyMonitorRuleSoft(Config::CMonitorRule&& pMonitorRule) {
    m_activeMonitorRule     = std::move(pMonitorRule);
    static const auto PVCGT = CConfigValue<Config::BOOL>("render:icc_vcgt_enabled");
    m_appliedVCGTEnabled    = !!*PVCGT;
    if (m_appliedGlobalSdrEotf != NTransferFunction::fromConfig()) {
        m_blurFBDirty = true;
        m_damage.damageEntire();
        if (m_enabled && m_output)
            scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_DAMAGE);
    }
    m_appliedGlobalSdrEotf = NTransferFunction::fromConfig();
    m_reservedArea.setStatic(m_activeMonitorRule.m_reservedArea);
    m_transform         = m_activeMonitorRule.m_transform;
    m_supportsWideColor = m_activeMonitorRule.m_supportsWideColor;
    m_supportsHDR       = m_activeMonitorRule.m_supportsHDR;

    if (m_activeMonitorRule.m_iccFile.empty()) {
        // only apply explicit cm settings if we have no icc file

        m_configuredCMType    = m_activeMonitorRule.m_cmType;
        const auto CONFIGURED = resolveConfiguredCMType(m_configuredCMType, colorCapabilities());
        m_cmType              = CONFIGURED.cmType;
        // the next frame clears a reported fallback, together with one auto HDR may report
        if (CONFIGURED.fallback != CM_FALLBACK_NONE)
            reportCMFallback(CONFIGURED.fallback, m_configuredCMType);

        m_sdrEotf = m_activeMonitorRule.m_sdrEotf;

        m_sdrMinLuminance    = m_activeMonitorRule.m_sdrMinLuminance;
        m_referenceLuminance = m_activeMonitorRule.m_referenceLuminance;

        m_minLuminance    = m_activeMonitorRule.m_minLuminance;
        m_maxLuminance    = m_activeMonitorRule.m_maxLuminance;
        m_maxAvgLuminance = m_activeMonitorRule.m_maxAvgLuminance;

        applyCMType(m_cmType, m_sdrEotf);

        m_sdrSaturation = m_activeMonitorRule.m_sdrSaturation;
        m_sdrBrightness = m_activeMonitorRule.m_sdrBrightness;
    }

    const bool ICC_PUBLISHED = !m_activeMonitorRule.m_iccFile.empty() && reloadICC();
    if (!ICC_PUBLISHED && updateAutoHDROffer() && PROTO::colorManagement)
        PROTO::colorManagement->recheckFeedbacks(); // e.g. a configured HDR preset whose description auto HDR already installed

    // the VCGT belongs to the active profile, so replacing or removing the ICC must replace or drop it
    if (m_output)
        updateVCGTRamps();

    Vector2D xfmd     = m_transform % 2 == 1 ? Vector2D{m_pixelSize.y, m_pixelSize.x} : m_pixelSize;
    m_size            = (xfmd / m_scale).round();
    m_transformedSize = xfmd;

    if (m_createdByUser) {
        CBox transformedBox = {0, 0, m_transformedSize.x, m_transformedSize.y};
        transformedBox.transform(Math::wlTransformToHyprutils(Math::invertTransform(m_transform)), m_transformedSize.x, m_transformedSize.y);

        m_pixelSize = Vector2D(transformedBox.width, transformedBox.height);
    }

    updateMatrix();

    m_damage.setSize(m_transformedSize);

    setMirror(m_activeMonitorRule.m_mirrorOf);

    // Include ICC and SDR adjustments which need not change the image description.
    Pointer::mgr()->onMonitorImageDescriptionChanged();
    m_events.modeChanged.emit();

    return true;
}

bool CMonitor::applyMonitorRule(Config::CMonitorRule&& pMonitorRule) {

    static auto PDISABLESCALECHECKS = CConfigValue<Config::BOOL>("debug:disable_scale_checks");

    LOG(Log::DEBUG, "Applying monitor rule for {}", m_name);

    // Mode tests and commits below may move the output to a CRTC with other LUT sizes or without a CTM, where the current color
    // state would fail every one of them. LUTs are rebuilt after the commit, the renderer restages the CTM.
    m_hardwareCM.reset();
    m_hardwareCMFailed = false;
    if (!m_output->state->state().gammaLut.empty())
        m_output->state->setGammaLut({});
    if (!m_output->state->state().degammaLut.empty())
        m_output->state->setDeGammaLut({});
    m_output->state->setCTM(Mat3x3::identity());
    m_noShaderCTM = false;
    m_noShaderCM  = false;
    m_ctmUpdated  = true;
    m_previousFSWindow.reset();

    if (m_forceSize.has_value())
        m_activeMonitorRule.m_resolution = m_forceSize.value();

    const auto RULE = &pMonitorRule;

    // if it's disabled, disable and ignore
    if (RULE->m_disabled) {
        m_output->state->resetExplicitFences();
        m_output->state->setAdaptiveSync(false);
        m_output->state->setEnabled(false);

        m_activeMonitorRule = std::move(pMonitorRule);

        if (!m_state.commit())
            LOG(Log::WARN, "state.commit() failed in CMonitor::applyMonitorRule");

        m_events.modeChanged.emit();

        return true;
    }

    // don't touch VR headsets
    if (m_output->nonDesktop)
        return true;

    const bool autoScale = RULE->m_scale <= 0.1;

    m_transform = RULE->m_transform;

    // accumulate requested modes in reverse order (cause inesrting at front is inefficient)
    std::vector<SP<Aquamarine::SOutputMode>> requestedModes;
    std::string                              requestedStr = "unknown";

    // use sortFunc, add best 3 to requestedModes in reverse, since we test in reverse
    auto addBest3Modes = [&](auto const& sortFunc) {
        auto sortedModes = m_output->modes;
        std::ranges::sort(sortedModes, sortFunc);
        if (sortedModes.size() > 3)
            sortedModes.erase(sortedModes.begin() + 3, sortedModes.end());
        requestedModes.insert_range(requestedModes.end(), sortedModes | std::views::reverse);
    };

    // last fallback is always preferred mode
    if (!m_output->preferredMode())
        LOG(Log::ERR, "Monitor {} has NO PREFERRED MODE", m_name);
    else
        requestedModes.push_back(m_output->preferredMode());

    if (RULE->m_resolution == Vector2D()) {
        requestedStr = "preferred";

        // fallback to first 3 modes if preferred fails/doesn't exist
        requestedModes = m_output->modes;
        if (requestedModes.size() > 3)
            requestedModes.erase(requestedModes.begin() + 3, requestedModes.end());
        std::ranges::reverse(requestedModes.begin(), requestedModes.end());

        if (m_output->preferredMode())
            requestedModes.push_back(m_output->preferredMode());
    } else if (RULE->m_resolution == Vector2D(-1, -1)) {
        requestedStr = "highrr";

        // sort prioritizing refresh rate 1st and resolution 2nd, then add best 3
        addBest3Modes([](auto const& a, auto const& b) {
            if (std::round(a->refreshRate) > std::round(b->refreshRate))
                return true;
            else if (DELTALESSTHAN(sc<float>(a->refreshRate), sc<float>(b->refreshRate), 1.F) && a->pixelSize.x > b->pixelSize.x && a->pixelSize.y > b->pixelSize.y)
                return true;
            return false;
        });
    } else if (RULE->m_resolution == Vector2D(-1, -2)) {
        requestedStr = "highres";

        // sort prioritizing resolution 1st and refresh rate 2nd, then add best 3
        addBest3Modes([](auto const& a, auto const& b) {
            if (a->pixelSize.x > b->pixelSize.x && a->pixelSize.y > b->pixelSize.y)
                return true;
            else if (DELTALESSTHAN(a->pixelSize.x, b->pixelSize.x, 1) && DELTALESSTHAN(a->pixelSize.y, b->pixelSize.y, 1) &&
                     std::round(a->refreshRate) > std::round(b->refreshRate))
                return true;
            return false;
        });
    } else if (RULE->m_resolution == Vector2D(-1, -3)) {
        requestedStr = "maxwidth";

        // sort prioritizing widest resolution 1st and refresh rate 2nd, then add best 3
        addBest3Modes([](auto const& a, auto const& b) {
            if (a->pixelSize.x > b->pixelSize.x)
                return true;
            if (a->pixelSize.x == b->pixelSize.x && std::round(a->refreshRate) > std::round(b->refreshRate))
                return true;
            return false;
        });
    } else if (RULE->m_resolution != Vector2D()) {
        // user requested mode
        requestedStr = std::format("{:X0}@{:.2f}Hz", RULE->m_resolution, RULE->m_refreshRate);

        // sort by closeness to requested, then add best 3
        addBest3Modes([&](auto const& a, auto const& b) {
            if (abs(a->pixelSize.x - RULE->m_resolution.x) < abs(b->pixelSize.x - RULE->m_resolution.x))
                return true;
            if (a->pixelSize.x == b->pixelSize.x && abs(a->pixelSize.y - RULE->m_resolution.y) < abs(b->pixelSize.y - RULE->m_resolution.y))
                return true;
            if (a->pixelSize == b->pixelSize && abs((a->refreshRate / 1000.f) - RULE->m_refreshRate) < abs((b->refreshRate / 1000.f) - RULE->m_refreshRate))
                return true;
            return false;
        });

        // if the best mode isn't close to requested, then try requested as custom mode first
        if (!requestedModes.empty()) {
            auto bestMode = requestedModes.back();
            if (!DELTALESSTHAN(bestMode->pixelSize.x, RULE->m_resolution.x, 1) || !DELTALESSTHAN(bestMode->pixelSize.y, RULE->m_resolution.y, 1) ||
                !DELTALESSTHAN(bestMode->refreshRate / 1000.f, RULE->m_refreshRate, 1))
                requestedModes.push_back(
                    makeShared<Aquamarine::SOutputMode>(Aquamarine::SOutputMode{.pixelSize = RULE->m_resolution, .refreshRate = RULE->m_refreshRate * 1000.f}));
        }

        // then if requested is custom, try custom mode first
        if (RULE->m_drmMode.type == DRM_MODE_TYPE_USERDEF) {
            if (m_output->getBackend()->type() != Aquamarine::eBackendType::AQ_BACKEND_DRM)
                LOG(Log::ERR, "Tried to set custom modeline on non-DRM output");
            else
                requestedModes.push_back(makeShared<Aquamarine::SOutputMode>(Aquamarine::SOutputMode{
                    .pixelSize = {RULE->m_drmMode.hdisplay, RULE->m_drmMode.vdisplay}, .refreshRate = RULE->m_drmMode.vrefresh, .modeInfo = RULE->m_drmMode}));
        }
    }

    const auto WAS10B             = m_enabled10bit;
    const auto OLDPIXELSIZE       = m_pixelSize;
    const auto OLDTRANSFORMEDSIZE = m_transformedSize;
    bool       success            = false;

    // Needed in case we are switching from a custom modeline to a standard mode
    m_customDrmMode = {};
    m_currentMode   = nullptr;

    const auto initialFormat = m_drmFormat != DRM_FORMAT_INVALID ? m_drmFormat : DRM_FORMAT_XRGB8888;
    m_output->state->setFormat(initialFormat);
    m_prevDrmFormat = m_drmFormat;
    m_drmFormat     = initialFormat;
    m_output->state->resetExplicitFences();

    if (Env::isTrace()) {
        LOG(Log::TRACE, "Monitor {} requested modes:", m_name);
        if (requestedModes.empty())
            LOG(Log::TRACE, "| None");
        else {
            for (auto const& mode : requestedModes | std::views::reverse) {
                LOG(Log::TRACE, "| {:X0}@{:.2f}Hz", mode->pixelSize, mode->refreshRate / 1000.f);
            }
        }
    }

    for (auto const& mode : requestedModes | std::views::reverse) {
        std::string modeStr = std::format("{:X0}@{:.2f}Hz", mode->pixelSize, mode->refreshRate / 1000.f);

        if (mode->modeInfo.has_value() && mode->modeInfo->type == DRM_MODE_TYPE_USERDEF) {
            m_state.applyCustomModeWithSwapchain(mode);

            if (!m_state.test()) {
                LOG(Log::ERR, "Monitor {}: REJECTED custom mode {}!", m_name, modeStr);
                continue;
            }

            m_customDrmMode = mode->modeInfo.value();
        } else {
            m_state.applyModeWithSwapchain(mode);

            if (!m_state.test()) {
                LOG(Log::ERR, "Monitor {}: REJECTED available mode {}!", m_name, modeStr);
                if (mode->preferred)
                    LOG(Log::ERR, "Monitor {}: REJECTED preferred mode!!!", m_name);
                continue;
            }

            m_customDrmMode = {};
        }

        m_refreshRate = mode->refreshRate / 1000.f;
        m_size        = mode->pixelSize;
        m_currentMode = mode;

        success = true;

        if (mode->preferred)
            LOG(Log::DEBUG, "Monitor {}: requested {}, using preferred mode {}", m_name, requestedStr, modeStr);
        else if (mode->modeInfo.has_value() && mode->modeInfo->type == DRM_MODE_TYPE_USERDEF)
            LOG(Log::DEBUG, "Monitor {}: requested {}, using custom mode {}", m_name, requestedStr, modeStr);
        else
            LOG(Log::DEBUG, "Monitor {}: requested {}, using available mode {}", m_name, requestedStr, modeStr);

        break;
    }

    // try requested as custom mode jic it works
    if (!success && RULE->m_resolution != Vector2D() && RULE->m_resolution != Vector2D(-1, -1) && RULE->m_resolution != Vector2D(-1, -2)) {
        auto        refreshRate = m_output->getBackend()->type() == Aquamarine::eBackendType::AQ_BACKEND_DRM ? RULE->m_refreshRate * 1000 : 0;
        auto        mode        = makeShared<Aquamarine::SOutputMode>(Aquamarine::SOutputMode{.pixelSize = RULE->m_resolution, .refreshRate = refreshRate});
        std::string modeStr     = std::format("{:X0}@{:.2f}Hz", mode->pixelSize, mode->refreshRate / 1000.f);

        m_state.applyCustomModeWithSwapchain(mode);

        if (m_state.test()) {
            LOG(Log::DEBUG, "Monitor {}: requested {}, using custom mode {}", m_name, requestedStr, modeStr);

            refreshRate     = mode->refreshRate / 1000.f;
            m_size          = mode->pixelSize;
            m_currentMode   = mode;
            m_customDrmMode = {};

            success = true;
        } else
            LOG(Log::ERR, "Monitor {}: REJECTED custom mode {}!", m_name, modeStr);
    }

    // try any of the modes if none of the above work
    if (!success) {
        for (auto const& mode : m_output->modes) {
            m_state.applyModeWithSwapchain(mode);

            if (!m_state.test())
                continue;

            auto errorMessage = I18n::i18nEngine()->localize(I18n::TXT_KEY_NOTIF_MONITOR_MODE_FAIL,
                                                             {{"name", m_name}, {"mode", std::format("{:X0}@{:.2f}Hz", mode->pixelSize, mode->refreshRate / 1000.f)}});
            LOG(Log::WARN, errorMessage);
            Notification::overlay()->addNotification(errorMessage, CHyprColor(0xff0000ff), 5000, ICON_WARNING);

            m_refreshRate   = mode->refreshRate / 1000.f;
            m_size          = mode->pixelSize;
            m_currentMode   = mode;
            m_customDrmMode = {};

            success = true;

            break;
        }
    }

    if (!success) {
        m_activeMonitorRule = std::move(pMonitorRule);
        LOG(Log::ERR, "Monitor {} has NO FALLBACK MODES, and an INVALID one was requested: {:X0}@{:.2f}Hz", m_name, RULE->m_resolution, RULE->m_refreshRate);
        scheduleModeRetry();
        return true;
    }

    clearModeRetry();

    const auto OLD_PIXEL_SIZE = m_pixelSize;

    m_vrrActive = m_output->state->state().adaptiveSync // disabled here, will be tested in CConfigManager::ensureVRR()
        || m_createdByUser;                             // wayland backend doesn't allow for disabling adaptive_sync

    m_pixelSize = m_size;

    setOutputMaxBpc(*m_output->state, RULE->m_enable10bit ? 10 : 8);

    static constexpr auto formats10bit = std::to_array<uint32_t>({DRM_FORMAT_XRGB2101010, DRM_FORMAT_XBGR2101010});
    static constexpr auto formats8bit  = std::to_array<uint32_t>({DRM_FORMAT_XRGB8888, DRM_FORMAT_XBGR8888});

    const bool            legacy   = Render::renderer()->glBackend() && Render::renderer()->glBackend()->isLegacy();
    const bool            set10bit = !legacy && RULE->m_enable10bit && trySetFormat(formats10bit);
    if (!set10bit)
        trySetFormat(formats8bit);

    m_enabled10bit = set10bit;

    if (autoScale)
        m_scale = getDefaultScale();
    else
        m_scale = RULE->m_scale;

    m_setScale = m_scale;

    if (!*PDISABLESCALECHECKS) {
        if (const auto scale = cleanScale(m_pixelSize, m_scale))
            m_scale = *scale;
        else {
            // Invalid scale, find the nearest one that produces integral logical pixels.
            float searchScale = std::round(m_scale * SCALE_DENOMINATOR);
            bool  found       = false;
            for (size_t i = 1; i < 90; ++i) {
                double   scaleUp   = (searchScale + i) / SCALE_DENOMINATOR;
                double   scaleDown = (searchScale - i) / SCALE_DENOMINATOR;

                Vector2D logicalUp   = m_pixelSize / scaleUp;
                Vector2D logicalDown = m_pixelSize / scaleDown;

                if (logicalUp == logicalUp.round()) {
                    found       = true;
                    searchScale = scaleUp;
                    break;
                }
                if (logicalDown == logicalDown.round()) {
                    found       = true;
                    searchScale = scaleDown;
                    break;
                }
            }

            if (!found) {
                if (autoScale)
                    m_scale = std::round(searchScale / SCALE_DENOMINATOR);
                else {
                    LOG(Log::ERR, "Invalid scale passed to monitor, {} failed to find a clean divisor", m_scale);
                    ErrorOverlay::overlay()->queueError(std::format("Invalid scale passed to monitor {}, failed to find a clean divisor", m_name));
                    m_scale = getDefaultScale();
                }
            } else {
                if (!autoScale) {
                    LOG(Log::ERR, "Invalid scale passed to monitor, {} found suggestion {}", m_scale, searchScale);
                    static auto PDISABLENOTIFICATION = CConfigValue<Config::BOOL>("misc:disable_scale_notification");
                    if (!*PDISABLENOTIFICATION) {
                        Notification::overlay()->addNotification(
                            I18n::i18nEngine()->localize(I18n::TXT_KEY_NOTIF_MONITOR_AUTO_SCALE,
                                                         {{"name", m_name}, {"scale", std::format("{:.2f}", m_scale)}, {"fixed_scale", std::format("{:.2f}", searchScale)}}),
                            CHyprColor(1.0, 0.0, 0.0, 1.0), 5000, ICON_WARNING);
                    }
                }
                m_scale = searchScale;
            }
        }
    }

    m_output->scheduleFrame();

    if (!m_state.commit())
        LOG(Log::ERR, "Couldn't commit output named {}", m_name);

    Vector2D xfmd     = m_transform % 2 == 1 ? Vector2D{m_pixelSize.y, m_pixelSize.x} : m_pixelSize;
    m_size            = (xfmd / m_scale).round();
    m_transformedSize = xfmd;

    if (WAS10B != m_enabled10bit || OLDPIXELSIZE != m_pixelSize || OLDTRANSFORMEDSIZE != m_transformedSize) {
        m_resources.reset(); // TODO skip for 10bit change and fp16?

        if (Render::renderer() && Render::renderer()->glBackend())
            Render::renderer()->glBackend()->destroyMonitorResources(m_self);
    }

    applyMonitorRuleSoft(std::move(pMonitorRule));

    if (OLD_PIXEL_SIZE != m_pixelSize || OLDTRANSFORMEDSIZE != m_transformedSize) {
        m_background.reset();
        m_splash.reset();
    }

    applyColorLuts();

    LOG(Log::DEBUG, "Monitor {} data dump: res {:X}@{:.2f}Hz, scale {:.2f}, transform {}, pos {:X}, 10b {}", m_name, m_pixelSize, m_refreshRate, m_scale, sc<int>(m_transform),
        m_position, sc<int>(m_enabled10bit));

    m_events.modeChanged.emit();

    return true;
}

void CMonitor::scheduleModeRetry() {
    static constexpr int  MAX_MODE_RETRIES = 3;
    static constexpr auto RETRY_DELAY      = std::chrono::seconds(1);

    if (m_modeRetryTimer || m_modeRetryCount >= MAX_MODE_RETRIES)
        return;

    m_modeRetryCount++;

    LOG(Log::WARN, "Monitor {} failed to find a valid mode, retrying in 1s ({}/{})", m_name, m_modeRetryCount, MAX_MODE_RETRIES);

    m_modeRetryTimer = makeShared<EventLoop::CEventLoopTimer>(
        RETRY_DELAY,
        [self = m_self](SP<EventLoop::CEventLoopTimer>, void*) {
            const auto PMONITOR = self.lock();
            if (!PMONITOR)
                return;

            PMONITOR->m_modeRetryTimer.reset();

            if (!PMONITOR->m_output || !PMONITOR->m_enabled)
                return;

            auto rule = PMONITOR->m_activeMonitorRule;
            PMONITOR->applyMonitorRule(std::move(rule));
        },
        nullptr);
    EventLoop::mgr()->addTimer(m_modeRetryTimer);
}

void CMonitor::clearModeRetry() {
    m_modeRetryCount = 0;

    if (!m_modeRetryTimer)
        return;

    m_modeRetryTimer->cancel();
    EventLoop::mgr()->removeTimer(m_modeRetryTimer);
    m_modeRetryTimer.reset();
}

void CMonitor::scheduleFrame(Aquamarine::IOutput::scheduleFrameReason reason) {
    if ((Core::compositor()->m_aqBackend->hasSession() && !Core::compositor()->m_aqBackend->session->active) || !Core::compositor()->m_sessionActive)
        return;

    if (!m_enabled)
        return;

    if (m_renderingActive)
        m_pendingFrame = true;

    m_output->scheduleFrame(reason);
}

void CMonitor::addDamage(const pixman_region32_t* rg) {
    if (m_cursorZoom->value() != 1.f && State::monitorState()->query().vec(Pointer::mgr()->untransformedPosition()).run() == m_self) {
        m_damage.damageEntire();
        scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_DAMAGE);
    } else if (m_damage.damage(rg))
        scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_DAMAGE);
}

void CMonitor::addDamage(const CRegion& rg) {
    addDamage(const_cast<CRegion*>(&rg)->pixman());
}

void CMonitor::addDamage(const CBox& box) {
    if (m_cursorZoom->value() != 1.f && State::monitorState()->query().vec(Pointer::mgr()->untransformedPosition()).run() == m_self) {
        m_damage.damageEntire();
        scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_DAMAGE);
        return;
    }

    if (m_damage.damage(box))
        scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_DAMAGE);
}

bool CMonitor::shouldSkipScheduleFrameOnMouseEvent() {
    static auto PNOBREAK = CConfigValue<Config::INTEGER>("cursor:no_break_fs_vrr");
    static auto PMINRR   = CConfigValue<Config::INTEGER>("cursor:min_refresh_rate");

    // skip scheduling extra frames for fullsreen apps with vrr
    const auto FULLSCREEN_WINDOW  = Fullscreen::controller()->getFullscreenWindow(m_self.lock());
    const bool shouldRenderCursor = Render::renderer()->shouldRenderCursor();
    const bool noBreak            = FULLSCREEN_WINDOW && (*PNOBREAK == 1 || (*PNOBREAK == 2 && FULLSCREEN_WINDOW->getContentType() == CONTENT_TYPE_GAME));
    const bool shouldSkip         = (!shouldRenderCursor || noBreak) && m_output->state->state().adaptiveSync;

    // keep requested minimum refresh rate
    if (shouldSkip && *PMINRR && m_lastPresentationTimer.getMillis() > 1000.0f / *PMINRR) {
        // damage whole screen because some previous cursor box damages were skipped
        m_damage.damageEntire();
        return false;
    }

    return shouldSkip;
}

bool CMonitor::isMirror() {
    return m_mirrorOf != nullptr;
}

MONITORID CMonitor::id() const {
    return m_id;
}

std::string_view CMonitor::name() const {
    return m_name;
}

std::string_view CMonitor::description() const {
    return m_description;
}

std::string_view CMonitor::shortDescription() const {
    return m_shortDescription;
}

bool CMonitor::matchesStaticSelector(std::string_view selector) const {
    if (selector.starts_with("desc:")) {
        // match by description
        const auto DESCRIPTIONSELECTOR = trim(selector.substr(5));

        return m_description.starts_with(DESCRIPTIONSELECTOR) || m_shortDescription.starts_with(DESCRIPTIONSELECTOR);
    } else {
        // match by selector
        return m_name == selector;
    }
}

Vector2D CMonitor::position() const {
    return m_position;
}

Vector2D CMonitor::size() const {
    return m_size;
}

Vector2D CMonitor::pixelSize() const {
    return m_pixelSize;
}

Vector2D CMonitor::transformedSize() const {
    return m_transformedSize;
}

float CMonitor::scale() const {
    return m_scale;
}

Hyprutils::Math::eTransform CMonitor::transform() const {
    return Math::wlTransformToHyprutils(m_transform);
}

bool CMonitor::enabled() const {
    return m_enabled;
}

bool CMonitor::hasOutput() const {
    return !!m_output;
}

SP<Aquamarine::IOutput> CMonitor::output() const {
    return m_output;
}

std::optional<Vector2D> CMonitor::explicitPosition() const {
    if (m_activeMonitorRule.m_offset == Vector2D{-INT32_MAX, -INT32_MAX})
        return {};

    return m_activeMonitorRule.m_offset;
}

Config::eAutoDirs CMonitor::autoDirection() const {
    return m_activeMonitorRule.m_autoDir;
}

Vector2D CMonitor::xwaylandPosition() const {
    return m_xwaylandPosition;
}

float CMonitor::xwaylandScale() const {
    return m_xwaylandScale;
}

void CMonitor::setXWaylandPosition(const Vector2D& pos) {
    m_xwaylandPosition = pos;
}

void CMonitor::setXWaylandScale(float scale_) {
    m_xwaylandScale = scale_;
}

void CMonitor::setMirror(const std::string& mirrorOf) {
    const auto PMIRRORMON = State::monitorState()->query().relativeTo(Desktop::focusState()->monitor()).configString(mirrorOf).run();

    if (PMIRRORMON == m_mirrorOf)
        return;

    if (PMIRRORMON && PMIRRORMON->isMirror()) {
        LOG(Log::ERR, "Cannot mirror a mirror!");
        return;
    }

    if (PMIRRORMON == m_self) {
        LOG(Log::ERR, "Cannot mirror self!");
        return;
    }

    if (!PMIRRORMON) {
        // disable mirroring

        if (m_mirrorOf) {
            m_mirrorOf->m_mirrors.erase(std::ranges::find_if(m_mirrorOf->m_mirrors, [&](const auto& other) { return other == m_self; }));

            // unlock software for mirrored monitor
            Pointer::mgr()->unlockSoftwareForMonitor(m_mirrorOf.lock());
        }

        m_mirrorOf.reset();

        State::Workspace::monitorConnected(m_self.lock());
    } else {
        PHLMONITOR BACKUPMON = nullptr;
        for (auto const& m : State::monitorState()->monitors()) {
            if (m.get() != this) {
                BACKUPMON = m;
                break;
            }
        }

        // move all the WS
        std::vector<PHLWORKSPACE> wspToMove;
        for (auto const& w : State::Workspace::state()->workspaces()) {
            if (w->m_monitor == m_self || !w->m_monitor)
                wspToMove.emplace_back(w.lock());
        }

        for (auto const& w : wspToMove) {
            State::Workspace::placementController()->moveWorkspaceToMonitor(w, BACKUPMON);
            Animation::Workspace::startAnimation(w, Animation::Workspace::ANIMATION_TYPE_IN, true, true);
        }

        m_activeWorkspace.reset();

        m_position = PMIRRORMON->m_position;

        m_mirrorOf = PMIRRORMON;

        m_mirrorOf->m_mirrors.push_back(m_self);

        Desktop::focusState()->rawMonitorFocus(State::monitorState()->monitors().front());

        // Software lock mirrored monitor
        Pointer::mgr()->lockSoftwareForMonitor(PMIRRORMON);
    }

    m_events.modeChanged.emit();
    Event::bus()->m_events.monitor.layoutChanged.emit();
}

float CMonitor::getDefaultScale() {
    if (!m_output)
        return 1;

    static constexpr double MMPERINCH = 25.4;

    const auto              DIAGONALPX = sqrt(pow(m_pixelSize.x, 2) + pow(m_pixelSize.y, 2));
    const auto              DIAGONALIN = sqrt(pow(m_output->physicalSize.x / MMPERINCH, 2) + pow(m_output->physicalSize.y / MMPERINCH, 2));

    const auto              PPI = DIAGONALPX / DIAGONALIN;

    if (PPI > 200 /* High PPI, 2x*/)
        return 2;
    else if (PPI > 140 /* Medium PPI, 1.5x*/)
        return 1.5;
    return 1;
}

static bool shouldWraparound(const Workspace::WorkspaceIDContainer id1, const Workspace::WorkspaceIDContainer id2) {
    static auto PWORKSPACEWRAPAROUND = CConfigValue<Config::BOOL>("animations:workspace_wraparound");

    if (!*PWORKSPACEWRAPAROUND)
        return false;

    int64_t lowestID  = INT64_MAX;
    int64_t highestID = INT64_MIN;

    for (auto const& w : State::Workspace::state()->workspaces()) {
        const auto ID = w->numberedID();
        if (!ID)
            continue;
        lowestID  = std::min(sc<int64_t>(*ID), lowestID);
        highestID = std::max(sc<int64_t>(*ID), highestID);
    }

    return std::min(id1, id2) == lowestID && std::max(id1, id2) == highestID;
}

void CMonitor::changeWorkspace(const PHLWORKSPACE& pWorkspace, eWorkspaceChangeProps flag) {
    if (!pWorkspace)
        return;

    if (pWorkspace->type() == Workspace::eWorkspaceType::SPECIAL) {
        if (m_activeSpecialWorkspace != pWorkspace) {
            LOG(Log::DEBUG, "changeworkspace on special, togglespecialworkspace to {}", pWorkspace->addressableName());
            setSpecialWorkspace(pWorkspace, flag);
        }
        return;
    }

    if (pWorkspace == m_activeWorkspace)
        return;

    auto constraintGuard = Input::mgr()->pointerConstraints().suspend();

    if (!(flag & WORKSPACE_CHANGE_INTERNAL)) {
        Input::mgr()->m_emptyFocusCursorSet = false;
        Input::mgr()->releaseAllMouseButtons();
    }

    const auto POLDWORKSPACE = m_activeWorkspace;
    m_activeWorkspace        = pWorkspace;

    if (POLDWORKSPACE) {
        POLDWORKSPACE->setVisible(false);
        POLDWORKSPACE->m_events.activeChanged.emit();
    }

    pWorkspace->setVisible(true);

    if (!(flag & WORKSPACE_CHANGE_INTERNAL)) {
        const auto NEW_ID     = pWorkspace->numberedID();
        const auto OLD_ID     = POLDWORKSPACE ? POLDWORKSPACE->numberedID() : std::nullopt;
        const auto ANIMTOLEFT = NEW_ID && OLD_ID && (shouldWraparound(*NEW_ID, *OLD_ID) ^ (*NEW_ID > *OLD_ID));
        const auto ANIMSTYLE  = pWorkspace->m_animationStyle;
        if (POLDWORKSPACE)
            Animation::Workspace::startAnimation(POLDWORKSPACE, Animation::Workspace::ANIMATION_TYPE_OUT, ANIMTOLEFT, false, ANIMSTYLE);
        Animation::Workspace::startAnimation(pWorkspace, Animation::Workspace::ANIMATION_TYPE_IN, ANIMTOLEFT, false, ANIMSTYLE);

        // move pinned windows
        for (auto const& w : Desktop::windowState()->windows()) {
            if (w->m_workspace == POLDWORKSPACE && (w->m_state & WINDOW_STATE_PINNED))
                w->layoutTarget()->assignToSpace(pWorkspace->space());
        }

        if (!(flag & WORKSPACE_CHANGE_NO_FOCUS) && !Desktop::focusState()->monitor()->m_activeSpecialWorkspace &&
            !(Desktop::focusState()->window() && (Desktop::focusState()->window()->m_state & WINDOW_STATE_PINNED) && Desktop::focusState()->window()->m_monitor == m_self)) {
            static auto PFOLLOWMOUSE = CConfigValue<Config::INTEGER>("input:follow_mouse");

            auto        pWindow = pWorkspace->getLastFocusedWindow();

            if (!pWindow) {
                if (*PFOLLOWMOUSE == 1)
                    pWindow = Desktop::viewState()->hitTest().windowAt(Input::mgr()->getMouseCoordsInternal(),
                                                                       Desktop::View::RESERVED_EXTENTS | Desktop::View::INPUT_EXTENTS | Desktop::View::ALLOW_FLOATING);

                if (!pWindow)
                    pWindow = pWorkspace->getFocusCandidate();
            }

            Desktop::focusState()->fullWindowFocus(pWindow,
                                                   (flag & WORKSPACE_CHANGE_WINDOW_FOCUS_CHANGE) ?
                                                       static_cast<Desktop::eFocusReason>(Desktop::FOCUS_REASON_WORKSPACE_CHANGE | Desktop::FOCUS_REASON_SWITCH_TO_WINDOW_HARD) :
                                                       Desktop::FOCUS_REASON_WORKSPACE_CHANGE);
        }

        if (!(flag & WORKSPACE_CHANGE_NO_MOUSE_MOVE))
            Input::mgr()->simulateMouseMovement();

        Layout::mgr()->recalculateMonitor(m_self.lock(), Layout::CLayoutManager::RECALCULATE_MONITOR_REASON_WORKSPACE_CHANGE);

        if (!(flag & WORKSPACE_CHANGE_NO_FOCUS)) {
            IPC::Socket2::sock()->postEvent({"workspace", pWorkspace->addressableName()});
            IPC::Socket2::sock()->postEvent({"workspacev2", std::format("{},{}", pWorkspace->addressableName(), pWorkspace->displayName())});
            Event::bus()->m_events.workspace.active.emit(pWorkspace);
        }
    }

    // Reset layer surfaces state on workspace change
    for (auto const& ls : Desktop::layerState()->layers()) {
        if (ls->m_monitor == m_self)
            ls->m_flags &= ~LAYER_FLAG_ABOVE_FULLSCREEN;
    }

    pWorkspace->m_events.activeChanged.emit();

    Render::renderer()->damageMonitor(m_self.lock());

    Animation::Workspace::setFullscreenFadeAnimation(
        pWorkspace, Fullscreen::controller()->hasFullscreen(pWorkspace) ? Animation::Workspace::ANIMATION_TYPE_IN : Animation::Workspace::ANIMATION_TYPE_OUT);

    Config::monitorRuleMgr()->ensureVRR(m_self.lock());

    Desktop::globalWindowController()->updateSuspendedStates();

    if (m_activeSpecialWorkspace)
        Animation::Workspace::setFullscreenFadeAnimation(m_activeSpecialWorkspace,
                                                         Fullscreen::controller()->hasFullscreen(m_activeSpecialWorkspace) ? Animation::Workspace::ANIMATION_TYPE_IN :
                                                                                                                             Animation::Workspace::ANIMATION_TYPE_OUT);
}

void CMonitor::setSpecialWorkspaceVisualState(bool active) {
    static auto PDIMSPECIAL  = CConfigValue<Config::FLOAT>("decoration:dim_special");
    static auto PBLURSPECIAL = CConfigValue<Config::BOOL>("decoration:blur:special");
    static auto PBLUR        = CConfigValue<Config::BOOL>("decoration:blur:enabled");

    const auto  ANIM = active ? "specialWorkspaceIn" : "specialWorkspaceOut";

    m_specialFade->setConfig(Config::animationTree()->getAnimationPropertyConfig(ANIM));
    *m_specialFade = active ? 1.F : 0.F;
    m_specialDim->setConfig(Config::animationTree()->getAnimationPropertyConfig(ANIM));
    *m_specialDim = active ? *PDIMSPECIAL : 0.F;
    m_specialBlur->setConfig(Config::animationTree()->getAnimationPropertyConfig(ANIM));
    *m_specialBlur = active && *PBLURSPECIAL && *PBLUR ? 1.F : 0.F;
}

void CMonitor::setSpecialWorkspace(const PHLWORKSPACE& pWorkspace, eWorkspaceChangeProps flag) {
    if (m_activeSpecialWorkspace == pWorkspace)
        return;

    const auto POLDSPECIAL = m_activeSpecialWorkspace;

    setSpecialWorkspaceVisualState(!!pWorkspace);

    Render::renderer()->damageMonitor(m_self.lock());

    auto constraintGuard = Input::mgr()->pointerConstraints().suspend();

    if (!pWorkspace) {
        // remove special if exists
        if (m_activeSpecialWorkspace) {
            m_activeSpecialWorkspace->setVisible(false);
            Animation::Workspace::startAnimation(m_activeSpecialWorkspace, Animation::Workspace::ANIMATION_TYPE_OUT, false, false, m_activeSpecialWorkspace->m_animationStyle);
            IPC::Socket2::sock()->postEvent({"activespecial", std::format(",{}", m_name)});
            IPC::Socket2::sock()->postEvent({"activespecialv2", std::format(",,{}", m_name)});

            // Reset layer surface state when closing special workspace
            for (auto const& ls : Desktop::layerState()->layers()) {
                if (ls->m_monitor == m_self)
                    ls->m_flags &= ~LAYER_FLAG_ABOVE_FULLSCREEN;
            }
        }
        m_activeSpecialWorkspace.reset();

        if (POLDSPECIAL)
            POLDSPECIAL->m_events.activeChanged.emit();

        Layout::mgr()->recalculateMonitor(m_self.lock(), Layout::CLayoutManager::RECALCULATE_MONITOR_REASON_TOGGLE_SPECIAL_WORKSPACE);

        if (!((flag & WORKSPACE_CHANGE_NO_FOCUS) && Desktop::focusState()->monitor() != m_self) &&
            !(Desktop::focusState()->window() && (Desktop::focusState()->window()->m_state & WINDOW_STATE_PINNED) && Desktop::focusState()->window()->m_monitor == m_self)) {
            if (const auto PLAST = m_activeWorkspace->getLastFocusedWindow(); PLAST)
                Desktop::focusState()->fullWindowFocus(
                    PLAST,
                    (flag & WORKSPACE_CHANGE_WINDOW_FOCUS_CHANGE) ?
                        static_cast<Desktop::eFocusReason>(Desktop::FOCUS_REASON_TOGGLE_SPECIAL_WORKSPACE | Desktop::FOCUS_REASON_SWITCH_TO_WINDOW_HARD) :
                        Desktop::FOCUS_REASON_TOGGLE_SPECIAL_WORKSPACE);
            else
                Input::mgr()->refocus();
        }

        Animation::Workspace::setFullscreenFadeAnimation(
            m_activeWorkspace, Fullscreen::controller()->hasFullscreen(m_activeWorkspace) ? Animation::Workspace::ANIMATION_TYPE_IN : Animation::Workspace::ANIMATION_TYPE_OUT);

        Config::monitorRuleMgr()->ensureVRR(m_self.lock());

        Desktop::globalWindowController()->updateSuspendedStates();

        Event::bus()->m_events.workspace.specialActive.emit(nullptr, m_self.lock());

        return;
    }

    if (m_activeSpecialWorkspace) {
        m_activeSpecialWorkspace->setVisible(false);
        Animation::Workspace::startAnimation(m_activeSpecialWorkspace, Animation::Workspace::ANIMATION_TYPE_OUT, false, false, pWorkspace->m_animationStyle);
    }

    bool wasActive = false;
    //close if open elsewhere
    const auto PMONITOR = pWorkspace->m_monitor.lock();

    if (PMONITOR && PMONITOR->m_activeSpecialWorkspace == pWorkspace) {
        PMONITOR->setSpecialWorkspaceVisualState(false);
        PMONITOR->m_activeSpecialWorkspace.reset();
        Layout::mgr()->recalculateMonitor(PMONITOR, Layout::CLayoutManager::RECALCULATE_MONITOR_REASON_TOGGLE_SPECIAL_WORKSPACE);
        Render::renderer()->damageMonitor(PMONITOR);
        if ((flag & WORKSPACE_CHANGE_NO_FOCUS) &&
            (Desktop::focusState()->monitor() == PMONITOR &&
             !(Desktop::focusState()->window() && (Desktop::focusState()->window()->m_state & WINDOW_STATE_PINNED) && Desktop::focusState()->window()->m_monitor == PMONITOR))) {
            // leave focus behind
            if (const auto PLAST = PMONITOR->m_activeWorkspace->getLastFocusedWindow(); PLAST)
                Desktop::focusState()->fullWindowFocus(PLAST, Desktop::FOCUS_REASON_TOGGLE_SPECIAL_WORKSPACE);
            else
                Input::mgr()->refocus();
        }
        IPC::Socket2::sock()->postEvent({"activespecial", std::format(",{}", PMONITOR->m_name)});
        IPC::Socket2::sock()->postEvent({"activespecialv2", std::format(",,{}", PMONITOR->m_name)});

        // Reset layer surfaces state on the old monitor when special workspace is stolen
        for (auto const& ls : Desktop::layerState()->layers()) {
            if (ls->m_monitor == PMONITOR)
                ls->m_flags &= ~LAYER_FLAG_ABOVE_FULLSCREEN;
        }

        const auto PACTIVEWORKSPACE = PMONITOR->m_activeWorkspace;
        Animation::Workspace::setFullscreenFadeAnimation(PACTIVEWORKSPACE,
                                                         PACTIVEWORKSPACE && Fullscreen::controller()->hasFullscreen(PACTIVEWORKSPACE) ? Animation::Workspace::ANIMATION_TYPE_IN :
                                                                                                                                         Animation::Workspace::ANIMATION_TYPE_OUT);

        wasActive = true;
    }

    // open special
    pWorkspace->m_monitor    = m_self;
    m_activeSpecialWorkspace = pWorkspace;
    m_activeSpecialWorkspace->setVisible(true);

    // Reset layer surface state when opening special workspace
    for (auto const& ls : Desktop::layerState()->layers()) {
        if (ls->m_monitor == m_self)
            ls->m_flags &= ~LAYER_FLAG_ABOVE_FULLSCREEN;
    }

    if (POLDSPECIAL)
        POLDSPECIAL->m_events.activeChanged.emit();

    if (PMONITOR != m_self)
        pWorkspace->m_events.monitorChanged.emit();

    if (!wasActive)
        pWorkspace->m_events.activeChanged.emit();

    if (!wasActive)
        Animation::Workspace::startAnimation(pWorkspace, Animation::Workspace::ANIMATION_TYPE_IN, true, false, pWorkspace->m_animationStyle);

    for (auto const& w : Desktop::windowState()->windows()) {
        if (w->m_workspace == pWorkspace) {
            w->m_monitor = m_self;
            w->updateSurfaceScaleTransformDetails();
            w->presentation().setAnimationsToMove();

            const auto MIDDLE = w->middle();
            if (w->isFloating() && VECNOTINRECT(MIDDLE, m_position.x, m_position.y, m_position.x + m_size.x, m_position.y + m_size.y) && !w->backend().traits().overrideRedirect) {
                // if it's floating and the middle isn't on the current mon, move it to the center
                const auto PMONFROMMIDDLE = State::monitorState()->query().vec(MIDDLE).run();
                Vector2D   pos            = w->position(Desktop::View::IGeometric::GEOMETRIC_GOAL);
                if (VECNOTINRECT(MIDDLE, PMONFROMMIDDLE->m_position.x, PMONFROMMIDDLE->m_position.y, PMONFROMMIDDLE->m_position.x + PMONFROMMIDDLE->m_size.x,
                                 PMONFROMMIDDLE->m_position.y + PMONFROMMIDDLE->m_size.y)) {
                    // not on any monitor, center
                    pos = middle() - w->size(Desktop::View::IGeometric::GEOMETRIC_GOAL) / 2.f;
                } else
                    pos = pos - PMONFROMMIDDLE->m_position + m_position;

                w->layoutTarget()->setPositionGlobal(CBox{pos, w->layoutTarget()->position().size()});
            }
        }
    }

    Layout::mgr()->recalculateMonitor(m_self.lock(), Layout::CLayoutManager::RECALCULATE_MONITOR_REASON_TOGGLE_SPECIAL_WORKSPACE);

    if (!(flag & WORKSPACE_CHANGE_NO_FOCUS) ||
        (Desktop::focusState()->monitor() == m_self &&
         !(Desktop::focusState()->window() && (Desktop::focusState()->window()->m_state & WINDOW_STATE_PINNED) && Desktop::focusState()->window()->m_monitor == m_self))) {
        // focus the workspace we just moved
        if (const auto PLAST = pWorkspace->getLastFocusedWindow(); PLAST)
            Desktop::focusState()->fullWindowFocus(
                PLAST,
                (flag & WORKSPACE_CHANGE_WINDOW_FOCUS_CHANGE) ?
                    static_cast<Desktop::eFocusReason>(Desktop::FOCUS_REASON_TOGGLE_SPECIAL_WORKSPACE | Desktop::FOCUS_REASON_SWITCH_TO_WINDOW_HARD) :
                    Desktop::FOCUS_REASON_TOGGLE_SPECIAL_WORKSPACE);
        else
            Input::mgr()->refocus();
    }

    IPC::Socket2::sock()->postEvent({"activespecial", std::format("{},{}", pWorkspace->addressableName(), m_name)});
    IPC::Socket2::sock()->postEvent({"activespecialv2", std::format("{},{},{}", pWorkspace->addressableName(), pWorkspace->displayName(), m_name)});

    Render::renderer()->damageMonitor(m_self.lock());

    Animation::Workspace::setFullscreenFadeAnimation(
        pWorkspace, Fullscreen::controller()->hasFullscreen(pWorkspace) ? Animation::Workspace::ANIMATION_TYPE_IN : Animation::Workspace::ANIMATION_TYPE_OUT);

    Config::monitorRuleMgr()->ensureVRR(m_self.lock());

    Desktop::globalWindowController()->updateSuspendedStates();

    Event::bus()->m_events.workspace.specialActive.emit(pWorkspace, m_self.lock());
}

PHLWORKSPACE CMonitor::getCurrentWorkspace() {
    const auto MONITOR = m_self.lock();
    if (!MONITOR)
        return nullptr;

    // Check special workspace first as it renders on top of regular workspaces
    if (MONITOR->m_activeSpecialWorkspace)
        return MONITOR->m_activeSpecialWorkspace;

    return MONITOR->m_activeWorkspace;
}

void CMonitor::moveTo(const Vector2D& pos) {
    if (m_position == pos)
        return;

    const auto OLD_POSITION = m_position;

    m_position = pos;

    if (OLD_POSITION == Vector2D{-1, -1})
        return;

    const auto DELTA = pos - OLD_POSITION;

    for (const auto& w : Desktop::windowState()->windows()) {
        if (!validMapped(w) || !w->isFloating() || w->m_monitor != m_self)
            continue;

        w->layoutTarget()->setPositionGlobal(w->layoutTarget()->position().translate(DELTA));
    }
}

Vector2D CMonitor::middle() const {
    return m_position + m_size / 2.f;
}

const Mat3x3& CMonitor::getTransformMatrix() {
    return m_projMatrix;
}

const Mat3x3& CMonitor::getScaleMatrix() {
    return m_projOutputMatrix;
}

void CMonitor::updateMatrix() {
    m_projMatrix = Mat3x3::identity();
    if (m_transform != WL_OUTPUT_TRANSFORM_NORMAL)
        m_projMatrix.translate(m_pixelSize / 2.0).transform(Math::wlTransformToHyprutils(m_transform)).translate(-m_transformedSize / 2.0);

    m_projOutputMatrix = Mat3x3::outputProjection(m_pixelSize, HYPRUTILS_TRANSFORM_NORMAL);
}

CBox CMonitor::logicalBox() const {
    return {m_position, m_size};
}

CBox CMonitor::logicalBoxMinusReserved() const {
    return m_reservedArea.apply(logicalBox());
}

void CMonitor::scheduleDone() {
    if (m_doneScheduled)
        return;

    m_doneScheduled = true;

    EventLoop::mgr()->doLater([M = m_self] {
        if (!M) // if M is gone, we got destroyed, doesn't matter.
            return;

        if (!PROTO::outputs.contains(M->m_name))
            return;

        PROTO::outputs.at(M->m_name)->sendDone();
        M->m_doneScheduled = false;
    });
}

void CMonitor::setCTM(const Mat3x3& ctm_) {
    m_ctm        = ctm_;
    m_ctmUpdated = true;
    scheduleFrame(Aquamarine::IOutput::scheduleFrameReason::AQ_SCHEDULE_NEEDS_FRAME);
}

uint32_t CMonitor::isSolitaryBlocked(bool full) {
    uint32_t reasons = 0;

    if (m_windowTransaction && m_windowTransaction->hasPendingPresentation()) {
        reasons |= SC_TRANSFORM;
        if (!full)
            return reasons;
    }

    const auto PWORKSPACE = m_activeWorkspace;
    if (!PWORKSPACE) {
        reasons |= SC_WORKSPACE;
        return reasons;
    }

    // Monitor considers only FSMODE_FULLSCREEN as FS
    if (Fullscreen::controller()->getFullscreenModes(m_self.lock()).internal != Fullscreen::FSMODE_FULLSCREEN) {
        reasons |= SC_WINDOWED;
        if (!full)
            return reasons;
    }

    if (m_activeSpecialWorkspace) {
        reasons |= SC_SPECIAL;
        if (!full)
            return reasons;
    }

    if (Notification::overlay()->hasAny()) {
        reasons |= SC_NOTIFICATION;
        if (!full)
            return reasons;
    }

    // IME popups are only drawn on the regular scene path; the solitary path renders
    // the fullscreen window alone, and direct scanout cannot composite the popup.
    // Block solitary while one is supposed to be drawn on this monitor.
    if (Input::mgr()->m_relay.hasVisiblePopup(logicalBox())) {
        reasons |= SC_IMEPOPUP;
        if (!full)
            return reasons;
    }

    if (ErrorOverlay::overlay()->active() && Desktop::focusState()->monitor() == m_self) {
        reasons |= SC_ERRORBAR;
        if (!full)
            return reasons;
    }

    if (SessionLock::mgr()->isSessionLocked()) {
        reasons |= SC_LOCK;
        if (!full)
            return reasons;
    }

    if (PROTO::data->dndActive()) {
        reasons |= SC_DND;
        if (!full)
            return reasons;
    }

    if (PWORKSPACE->m_alpha->value() != 1.f) {
        reasons |= SC_ALPHA;
        if (!full)
            return reasons;
    }

    if (PWORKSPACE->m_renderOffset->value() != Vector2D{}) {
        reasons |= SC_OFFSET;
        if (!full)
            return reasons;
    }

    const auto PCANDIDATE = Fullscreen::controller()->getFullscreenWindow(m_self.lock());

    if (!PCANDIDATE) {
        reasons |= SC_CANDIDATE;
        return reasons;
    }

    if (!PCANDIDATE->presentation().opaque()) {
        reasons |= SC_OPAQUE;
        if (!full)
            return reasons;
    }

    if (PCANDIDATE->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT) != m_size || PCANDIDATE->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT) != m_position ||
        PCANDIDATE->positionAnimation()->isBeingAnimated() || PCANDIDATE->sizeAnimation()->isBeingAnimated()) {
        reasons |= SC_TRANSFORM;
        if (!full)
            return reasons;
    }

    for (auto const& overlayls : m_layerSurfaceLayers[ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY]) {
        if (overlayls->alpha()[LS_ALPHA_FADE]->goal() != 0.F) {
            reasons |= SC_OVERLAYS;
            if (!full)
                return reasons;
        }
    }

    for (auto const& fadeout : Desktop::fadingOutState()->fadeouts()) {
        if (!fadeout || fadeout->monitor() != m_self || fadeout->plane() < Desktop::eFadeoutPlane::FADEOUT_PLANE_WINDOW_OVER_FULLSCREEN)
            continue;

        reasons |= SC_FADEOUT;
        if (!full)
            return reasons;
    }

    for (auto const& w : Desktop::windowState()->windows()) {
        if (w == PCANDIDATE || !w->mapped() || !w->acceptsInput() || !w->alphaNonZero())
            continue;

        if (w->m_workspace == PCANDIDATE->m_workspace && w->isFloating() && w->isAllowedOverFullscreen() && w->presentation().visibleOnMonitor(m_self.lock())) {
            reasons |= SC_FLOAT;
            if (!full)
                return reasons;
        }
    }

    for (auto const& ws : State::Workspace::state()->workspaces()) {
        if (ws->m_alpha->value() <= 0.F || ws->type() != Workspace::eWorkspaceType::SPECIAL || ws->m_monitor != m_self)
            continue;

        reasons |= SC_WORKSPACES;
        if (!full)
            return reasons;
    }

    // check if it did not open any subsurfaces or shit
    if (!PCANDIDATE->getSolitaryResource())
        reasons |= SC_SURFACES;

    return reasons;
}

void CMonitor::recheckSolitary() {
    m_solitaryClient.reset(); // reset it, if we find one it will be set.

    const auto PWORKSPACE = m_activeWorkspace;
    if (!PWORKSPACE)
        return;

    if (isSolitaryBlocked())
        return;

    m_solitaryClient = Fullscreen::controller()->getFullscreenWindow(m_self.lock());
}

uint8_t CMonitor::isTearingBlocked(bool full) {
    uint8_t     reasons = 0;

    static auto PTEARINGENABLED = CConfigValue<Config::BOOL>("general:allow_tearing");

    if (!m_tearingState.nextRenderTorn) {
        reasons |= TC_NOT_TORN;
        if (!full)
            return reasons;
    }

    if (!*PTEARINGENABLED) {
        reasons |= TC_USER;
        if (!full) {
            LOG(Log::WARN, "Tearing commit requested but the master switch general:allow_tearing is off, ignoring");
            return reasons;
        }
    }

    if (CMonitorZoomController::zoomFactor(m_cursorZoom->value(), m_zoomAnimProgress->value(),
                                           m_self == State::monitorState()->query().vec(Pointer::mgr()->untransformedPosition()).run()) != 1.F) {
        reasons |= TC_ZOOM;
        if (!full) {
            LOG(Log::WARN, "Tearing commit requested but scale factor is not 1, ignoring");
            return reasons;
        }
    }

    if (!m_tearingState.canTear) {
        reasons |= TC_SUPPORT;
        if (!full) {
            LOG(Log::WARN, "Tearing commit requested but monitor doesn't support it, ignoring");
            return reasons;
        }
    }

    // TODO: remove this when kernel allows tearing + hw cursor updated
    if (Pointer::mgr()->hasVisibleHWCursor(m_self.lock()))
        reasons |= TC_HW_CURSOR;

    if (m_solitaryClient.expired()) {
        reasons |= TC_CANDIDATE;
        return reasons;
    }

    if (!m_solitaryClient->canBeTorn())
        reasons |= TC_WINDOW;

    return reasons;
}

void CMonitor::updateSurfaceScaleTransformDetails() {
    for (auto const& w : Desktop::windowState()->windows()) {
        if (w->m_monitor == m_self)
            w->updateSurfaceScaleTransformDetails();
    }

    for (auto const& lsl : m_layerSurfaceLayers) {
        for (auto const& ls : lsl) {
            ls->updateSurfaceScaleTransformDetails();
        }
    }
}

bool CMonitor::updateTearing() {
    m_tearingState.activelyTearing = !isTearingBlocked();
    m_tearingState.nextRenderTorn  = false;
    return m_tearingState.activelyTearing;
}

static bool isCompatibleTF(eTransferFunction sourceTF, eTransferFunction targetTF) {
    const auto sdrEOTF = NTransferFunction::fromConfig();
    return sourceTF == targetTF                                                                                        // same
        || (sdrEOTF == NTransferFunction::TF_FORCED_GAMMA22 && sourceTF == NColorManagement::CM_TRANSFER_FUNCTION_SRGB // forced source gamma22 to output gamma22
            && targetTF == NColorManagement::CM_TRANSFER_FUNCTION_GAMMA22)                                             //
        ;
}

uint16_t CMonitor::isDSBlocked(bool full) {
    uint16_t    reasons        = 0;
    static auto PDIRECTSCANOUT = CConfigValue<Config::INTEGER>("render:direct_scanout");
    static auto PNONSHADER     = CConfigValue<Config::INTEGER>("render:non_shader_cm");
    const auto  PWORKSPACE     = m_activeWorkspace;

    if (m_windowTransaction && m_windowTransaction->hasPendingPresentation()) {
        reasons |= DS_BLOCK_TRANSFORM;
        if (!full)
            return reasons;
    }

    // Fast reject for the hot render path; full=true callers still collect
    // the remaining blockers for hyprctl/debug output below.
    if (!canAttemptDirectScanoutFast()) {
        reasons |= DS_BLOCK_CANDIDATE;
        if (!full)
            return reasons;
    }

    if (*PDIRECTSCANOUT == 0) {
        reasons |= DS_BLOCK_USER;
        if (!full)
            return reasons;
    }

    if (*PDIRECTSCANOUT == 2) {
        const auto FSWINDOW = Fullscreen::controller()->getFullscreenWindow(m_self.lock());

        if (!PWORKSPACE || !FSWINDOW || Fullscreen::controller()->getFullscreenModes(FSWINDOW).internal != Fullscreen::FSMODE_FULLSCREEN) {
            reasons |= DS_BLOCK_WINDOWED;
            if (!full)
                return reasons;
        } else if (FSWINDOW->getContentType() != CONTENT_TYPE_GAME) {
            reasons |= DS_BLOCK_CONTENT;
            if (!full)
                return reasons;
        }
    }

    if (!m_mirrors.empty() || isMirror()) {
        reasons |= DS_BLOCK_MIRROR;
        if (!full)
            return reasons;
    }

    if (Screenshare::mgr()->isOutputDSBlocked(m_self.lock())) {
        reasons |= DS_BLOCK_RECORD;
        if (!full)
            return reasons;
    }

    if (Pointer::mgr()->softwareLockedFor(m_self.lock())) {
        reasons |= DS_BLOCK_SW;
        if (!full)
            return reasons;
    }

    const auto PCANDIDATE = m_solitaryClient.lock();
    if (!PCANDIDATE) {
        reasons |= DS_BLOCK_CANDIDATE;
        return reasons;
    }

    if (PCANDIDATE->effects().blocksDirectScanout()) {
        reasons |= DS_BLOCK_TRANSFORM;
        if (!full)
            return reasons;
    }

    if (PCANDIDATE->m_ruleApplicator->noScreenShare().valueOrDefault() && Screenshare::mgr()->isOutputBeingCaptured(m_self.lock())) {
        reasons |= DS_BLOCK_NO_SCREEN_SHARE;
        if (!full)
            return reasons;
    }

    const auto PSURFACE = PCANDIDATE->getSolitaryResource();
    if (!PSURFACE || !PSURFACE->m_current.texture || !PSURFACE->m_current.buffer) {
        reasons |= DS_BLOCK_SURFACE;
        return reasons;
    }

    if (PSURFACE->m_current.bufferSize != m_pixelSize || PSURFACE->m_current.transform != m_transform) {
        reasons |= DS_BLOCK_TRANSFORM;
        if (!full)
            return reasons;
    }

    // we can't scanout shm buffers, nor yuv, as we don't set the plane's color encoding.
    const auto params = PSURFACE->m_current.buffer->dmabuf();
    if (!params.success || !PSURFACE->m_current.texture->isDMA() /* dmabuf */ || NFormatUtils::isFormatYUV(params.format)) {
        reasons |= DS_BLOCK_DMA;
        if (!full)
            return reasons;
    }

    // Every colour check uses the buffer this candidate submits, not the description the window's content is classified by.
    const auto  SURFACE_DESCRIPTION = scanoutDescription(PSURFACE);
    const auto& surfaceDescription  = SURFACE_DESCRIPTION->value();
    const bool  surfaceIsHDR        = NColorManagement::isHDR(surfaceDescription);
    const auto& output              = m_imageDescription->value();
    const auto  POLICY              = sc<eNoShader>(*PNONSHADER);
    const bool  CHECKS_CM           = POLICY != CM_NS_IGNORE && isCompatibleTF(surfaceDescription.transferFunction, output.transferFunction);

    // SDR buffers can be converted exactly by the display hardware, see buildHardwareCM.
    const SScanoutCMState SCANOUT_CM = {
        .policy           = POLICY,
        .outputSignalsHDR = inHDR(),
        .compatibleTF     = isCompatibleTF(surfaceDescription.transferFunction, output.transferFunction),
        .hardwareCM       = !surfaceIsHDR && hardwareCMFor(surfaceDescription),
        .needsCM          = CHECKS_CM && SURFACE_DESCRIPTION != m_imageDescription,
        .ctmConverts      = CHECKS_CM && ctmConvertsTo(SURFACE_DESCRIPTION, m_imageDescription),
    };
    if (scanoutBlockedByCM(surfaceDescription, output, SCANOUT_CM))
        reasons |= DS_BLOCK_CM;

    return reasons;
}

bool CMonitor::attemptDirectScanout() {
    static const auto PSAME     = CConfigValue<Config::BOOL>("debug:ds_handle_same_buffer");
    static const auto PSAMEFIFO = CConfigValue<Config::BOOL>("debug:ds_handle_same_buffer_fifo");

    const auto        blockedReason = isDSBlocked();
    if (blockedReason)
        return false;

    const auto PCANDIDATE = m_solitaryClient.lock();
    const auto PSURFACE   = PCANDIDATE->getSolitaryResource();
    auto       PBUFFER    = PSURFACE->m_current.buffer.m_buffer;

    // Stage the candidate's signalling before testing or committing its first buffer.
    const auto  previousMetadata    = m_output->state->state().hdrMetadata;
    const bool  previousFromSurface = m_hdrMetadataFromSurface;
    const auto  previousHDRWindow   = m_hdrMetadataWindow;
    const auto  description         = scanoutDescription(PSURFACE);
    const bool  fromSurface         = supportsHDR() && inHDR() && description->value().transferFunction == CM_TRANSFER_FUNCTION_ST2084_PQ;
    const auto  metadata            = selectHDRMetadata(m_imageDescription->value(), inHDR(), fromSurface ? description : PImageDescription{});
    const bool  metadataChanged     = !hdrMetadataEqual(previousMetadata, metadata);
    bool        scanoutCommitted    = false;
    CScopeGuard rollbackMetadata    = {[this, previousMetadata, previousFromSurface, previousHDRWindow, &scanoutCommitted]() {
        if (scanoutCommitted)
            return;
        m_output->state->setHDRMetadata(previousMetadata);
        m_hdrMetadataFromSurface = previousFromSurface;
        m_hdrMetadataWindow      = previousHDRWindow;
    }};
    if (metadataChanged)
        m_output->state->setHDRMetadata(metadata);
    m_hdrMetadataFromSurface = fromSurface;
    m_hdrMetadataWindow      = fromSurface ? PCANDIDATE : PHLWINDOW{};
    // A CTM the renderer staged for this buffer (non_shader_cm) has to be submitted and tested with it, like the signalling.
    const bool signallingChanged = m_output->state->state().committed &
        (Aquamarine::COutputState::AQ_OUTPUT_STATE_HDR | Aquamarine::COutputState::AQ_OUTPUT_STATE_WCG | Aquamarine::COutputState::AQ_OUTPUT_STATE_CTM);

    // #TODO this entire bit needs figuring out, vrr goes down the drain without it
    // The same buffer is only resubmitted for cursor updates, so a hardware conversion that needs restaging takes the full path.
    if (PBUFFER == m_output->state->state().buffer && *PSAME && !signallingChanged && !scanoutCMNeedsUpdate(PSURFACE)) {
        PSURFACE->presentFeedback(Time::steadyNow(), m_self.lock());
        PROTO::presentation->tagQueued(m_self.lock(), 0, m_tearingState.activelyTearing, m_vrrActive);

        if (m_scanoutNeedsCursorUpdate) {
            if (!m_output->test()) {
                LOG(Log::TRACE, "attemptDirectScanout: failed basic test on cursor update");
                return false;
            }

            if (!m_output->commit()) {
                LOG(Log::TRACE, "attemptDirectScanout: failed to commit cursor update");
                m_lastScanout.reset();
                return false;
            }

            m_scanoutNeedsCursorUpdate = false;
        }

        //#TODO this entire bit is bootleg deluxe, above bit is to not make vrr go down the drain, returning early here means fifo gets forever locked.
        if (PSURFACE->m_fifo && !m_tearingState.activelyTearing && *PSAMEFIFO)
            PSURFACE->m_stateQueue.unlockFirst(LOCK_REASON_FIFO);

        scanoutCommitted = true;

        // nothing gets committed here, so pending captures would otherwise wait for the next client buffer
        if (Screenshare::mgr())
            Screenshare::mgr()->onOutputCommit(m_self.lock(), false);

        return true;
    }

    const auto params = PSURFACE->m_current.buffer->dmabuf();

    LOG(Log::TRACE, "attemptDirectScanout: surface {:x} passed, will attempt, buffer {} fmt: {} -> {} (mod {})", rc<uintptr_t>(PSURFACE.get()),
        rc<uintptr_t>(PSURFACE->m_current.buffer.m_buffer.get()), m_drmFormat, params.format, params.modifier);

    // FIXME: make sure the buffer actually follows the available scanout dmabuf formats
    // and comes from the appropriate device. This may implode on multi-gpu!!

    // entering into scanout, so save monitor format
    if (m_lastScanout.expired())
        m_prevDrmFormat = m_drmFormat;

    const auto  previousFormat           = m_drmFormat;
    const auto  previousBuffer           = m_output->state->state().buffer;
    const auto  previousPresentationMode = m_output->state->state().presentationMode;
    CScopeGuard rollbackState            = {[this, previousFormat, previousBuffer, previousPresentationMode, &scanoutCommitted]() {
        if (scanoutCommitted)
            return;

        m_drmFormat = previousFormat;
        m_output->state->setFormat(previousFormat);
        m_output->state->setBuffer(previousBuffer);
        m_output->state->setPresentationMode(previousPresentationMode);
        m_output->state->resetExplicitFences();
    }};

    // A buffer the CTM alone can't convert to the signalled encoding goes through the hardware DEGAMMA -> CTM -> GAMMA pipeline.
    const auto SURFACE_DESCRIPTION = scanoutDescription(PSURFACE);
    const bool HAD_HARDWARE_CM     = usesHardwareCM();
    bool       hardwareCMChanged   = false;
    if (scanoutNeedsHardwareCM(SURFACE_DESCRIPTION) && stageScanoutCM(SURFACE_DESCRIPTION->value(), hardwareCMChanged)) {
        if (hardwareCMChanged)
            LOG(Log::DEBUG, "attemptDirectScanout: converting the buffer with the display hardware");
    } else {
        hardwareCMChanged = HAD_HARDWARE_CM;
        clearScanoutCM();
    }
    const bool  HARDWARE_CM_CHANGED = hardwareCMChanged;
    CScopeGuard rollbackHardwareCM  = {[this, HAD_HARDWARE_CM, &scanoutCommitted]() {
        // Composited frames are converted by the shader, a staged hardware conversion would apply twice.
        if (!scanoutCommitted && !HAD_HARDWARE_CM)
            clearScanoutCM();
    }};

    const bool  NEEDS_TEST = !m_lastScanout || m_drmFormat != params.format || HARDWARE_CM_CHANGED || signallingChanged; // do not retest while it's active
    if (m_drmFormat != params.format) {
        m_output->state->setFormat(params.format);
        m_drmFormat = params.format;
    }

    m_output->state->setBuffer(PBUFFER);
    LOG(Log::TRACE, "attemptDirectScanout: setting presentation mode");
    m_output->state->setPresentationMode(m_tearingState.activelyTearing ? Aquamarine::eOutputPresentationMode::AQ_OUTPUT_PRESENTATION_IMMEDIATE :
                                                                          Aquamarine::eOutputPresentationMode::AQ_OUTPUT_PRESENTATION_VSYNC);

    if (NEEDS_TEST && !m_output->test()) {
        LOG(Log::TRACE, "attemptDirectScanout: failed basic test");
        if (usesHardwareCM()) {
            // Don't keep retrying a pipeline the driver rejects, composite with shader CM instead.
            LOG(Log::WARN, "Output {} rejected hardware color management, falling back to shader color management", m_name);
            m_hardwareCMFailed = true;
            clearScanoutCM();
        }
        return false;
    }

    PSURFACE->presentFeedback(Time::steadyNow(), m_self.lock());

    auto    damageTransaction = m_damage.beginTransaction();
    CRegion scanoutDamage     = damageTransaction.getBufferDamage(1);
    // the ring is in transformed space, the fb we hand to KMS is in pixel space
    scanoutDamage.transform(Math::wlTransformToHyprutils(Math::invertTransform(m_transform)), m_transformedSize.x, m_transformedSize.y);
    // expand to not miss pixels from rounding, being a bit over is safe, going below is stale pixels.
    scanoutDamage.expand(1).intersect(CBox{{}, m_pixelSize});
    m_output->state->addDamage(scanoutDamage);

    // multigpu needs a fence to trigger fence syncing blits and also committing with the recreated dgpu fence
    if (Render::renderer()->explicitSyncSupported() && isMultiGPU()) {
        auto sync = Render::renderer()->createSyncFDManager();

        if (sync && sync->isValid()) {
            m_inFence = sync->takeFd();
            m_output->state->setExplicitInFence(m_inFence.get());
        } else {
            m_inFence.reset();
            m_output->state->resetExplicitFences(); // good luck.
        }
    } else
        m_output->state->resetExplicitFences();

    // no need to do explicit sync here as surface current can only ever be ready to read

    COutputCommitCoordinator::SFrame frame{
        .kind              = COutputCommitCoordinator::FRAME_DIRECT_SCANOUT,
        .damage            = std::move(damageTransaction),
        .scanoutCandidate  = PCANDIDATE,
        .rollbackSwapchain = false,
        .tearing           = m_tearingState.activelyTearing,
        .vrr               = m_vrrActive,
        .previousFormat    = previousFormat,
    };

    const auto result = m_commitCoordinator->submit(std::move(frame));
    if (result == COutputCommitCoordinator::SUBMIT_FAILED) {
        LOG(Log::TRACE, "attemptDirectScanout: failed to scanout surface");
        m_lastScanout.reset();
        return false;
    }

    scanoutCommitted = true;

    if (m_tearingState.activelyTearing)
        m_tearingState.busy = true;

    m_scanoutNeedsCursorUpdate = false;

    if (!PBUFFER->lockedByBackend || PBUFFER->m_hlEvents.backendRelease)
        return true;

    // lock buffer while DRM/KMS is using it, then release it when page flip happens since DRM/KMS should be done by then
    // btw buffer's syncReleaser will take care of signaling release point, so we don't do that here
    PBUFFER->lock();
    PBUFFER->onBackendRelease([wb = WP<IHLBuffer>{PBUFFER}] {
        if (wb)
            wb->unlock();
    });

    return true;
}

void CMonitor::handleDSleave() {
    LOG(Log::DEBUG, "Left a direct scanout.");
    m_lastScanout.reset();
    m_previousFSWindow.reset(); // recalc fs settings
    m_directScanoutIsActive = false;
    clearScanoutCM();

    // reset DRM format, but only if needed since it might modeset
    if (m_output->state->state().drmFormat != m_prevDrmFormat)
        m_output->state->setFormat(m_prevDrmFormat);

    m_drmFormat   = m_prevDrmFormat;
    m_blurFBDirty = true;
    m_damage.damageEntire();

    // if swapchain in DS is an 8-bit format whilst we are configured for 10-bit, we may see a visible flicker
    // when leaving DS. Update the swapchain format here before any further rendering to avoid that
    m_state.updateSwapchain();
}

bool CMonitor::canAttemptDirectScanoutFast() const {
    return !m_solitaryClient.expired() || !m_lastScanout.expired() || m_directScanoutIsActive;
}

bool CMonitor::isMultiGPU() {
    if (!m_output || !Core::compositor())
        return false;

    const auto PREFERREDALLOCATOR = m_output->getBackend()->preferredAllocator();
    const int  allocatorFD        = PREFERREDALLOCATOR ? PREFERREDALLOCATOR->drmFD() : -1;
    const int  compositorFD       = Core::compositor()->m_drm.fd;

    if (allocatorFD < 0 || compositorFD < 0) {
        m_cachedAllocatorDRMDev.reset();
        m_cachedCompositorDRMDev.reset();
        m_cachedAllocatorDRMFD  = allocatorFD;
        m_cachedCompositorDRMFD = compositorFD;
        m_cachedSameGPU         = true;
        return false;
    }

    const auto allocatorDev  = DRM::devIDFromFD(allocatorFD);
    const auto compositorDev = DRM::devIDFromFD(compositorFD);

    // AQ can reopen DRM nodes for refcounting, so raw fd numbers are not a stable cache key.
    const bool useDeviceIDCache = allocatorDev.has_value() && compositorDev.has_value();
    const bool cacheStale       = !m_cachedSameGPU ||
        (useDeviceIDCache ? m_cachedAllocatorDRMDev != allocatorDev || m_cachedCompositorDRMDev != compositorDev :
                            m_cachedAllocatorDRMFD != allocatorFD || m_cachedCompositorDRMFD != compositorFD);

    if (cacheStale) {
        m_cachedAllocatorDRMDev  = allocatorDev;
        m_cachedCompositorDRMDev = compositorDev;
        m_cachedAllocatorDRMFD   = allocatorFD;
        m_cachedCompositorDRMFD  = compositorFD;
        m_cachedSameGPU          = DRM::sameGpu(allocatorFD, compositorFD);
    }

    return !*m_cachedSameGPU;
}

bool CMonitor::shouldUseSoftwareCursors() {
    static auto PNOHW      = CConfigValue<Config::INTEGER>("cursor:no_hardware_cursors");
    static auto PINVISIBLE = CConfigValue<Config::BOOL>("cursor:invisible");

    if (m_tearingState.activelyTearing)
        return true;

    if (*PINVISIBLE != 0)
        return true;

    switch (*PNOHW) {
        case 0: return false;
        case 1: return true;
        case 2: return Render::renderer()->isNvidia() && (Render::renderer()->isMgpu() || State::monitorLayoutController()->isVRRActiveOnAnyMonitor());
        default: break;
    }

    return true;
}

void CMonitor::setDPMS(bool on) {
    // Don't trigger animation if the target state is the same
    if (m_dpmsStatus == on)
        return;

    m_dpmsStatus = on;
    m_events.dpmsChanged.emit();

    if (on) {
        // enable the monitor. Wait for the frame to be presented, then begin animation
        m_dpmsBlackOpacity->setCallbackOnEnd(nullptr);
        m_dpmsBlackOpacity->setValueAndWarp(1.F);
        m_pendingDpmsAnimation        = true;
        m_pendingDpmsAnimationCounter = 0;
        commitDPMSState(true);
    } else {
        // disable the monitor. Begin the animation, then do dpms on its end.
        m_dpmsBlackOpacity->setCallbackOnEnd(nullptr);
        m_dpmsBlackOpacity->setValueAndWarp(0.F);
        *m_dpmsBlackOpacity = 1.F;
        m_dpmsBlackOpacity->setCallbackOnEnd(
            [this, self = m_self](auto) {
                if (!self)
                    return;

                // commit DPMS to disable the monitor, it's fully black now
                commitDPMSState(false);
            },
            true);
    }
}

void CMonitor::commitDPMSState(bool state) {
    m_output->state->resetExplicitFences();
    m_output->state->setEnabled(state);

    if (!m_state.commit()) {
        LOG(Log::ERR, "Couldn't commit output {} for DPMS = {}, will retry.", m_name, state);

        // retry in 2 frames. This could happen when the DRM backend rejects our commit
        // because disable + enable were sent almost instantly

        m_dpmsRetryTimer = makeShared<EventLoop::CEventLoopTimer>(
            std::chrono::milliseconds(2000 / sc<int>(m_refreshRate)),
            [this, self = m_self](SP<EventLoop::CEventLoopTimer> s, void* d) {
                if (!self)
                    return;

                m_output->state->resetExplicitFences();
                m_output->state->setEnabled(m_dpmsStatus);

                if (!m_state.commit()) {
                    LOG(Log::ERR, "Couldn't retry committing output {} for DPMS = {}", m_name, m_dpmsStatus);
                    return;
                }

                m_dpmsRetryTimer.reset();
            },
            nullptr);
        EventLoop::mgr()->addTimer(m_dpmsRetryTimer);

        return;
    }

    if (state)
        Render::renderer()->damageMonitor(m_self.lock());
}

void CMonitor::debugLastPresentation(const std::string& message) {
    LOG(Log::TRACE, "{} (last presentation {} - {} fps)", message, m_lastPresentationTimer.getMillis(),
        m_lastPresentationTimer.getMillis() > 0 ? 1000.0f / m_lastPresentationTimer.getMillis() : 0.0f);
}

void CMonitor::onCursorMovedOnMonitor() {
    if (!m_tearingState.activelyTearing || !m_solitaryClient || !Render::renderer()->shouldRenderCursor())
        return;

    // submit a frame immediately. This will only update the cursor pos.
    // output->state->setBuffer(output->state->state().buffer);
    // output->state->addDamage(CRegion{});
    // output->state->setPresentationMode(Aquamarine::eOutputPresentationMode::AQ_OUTPUT_PRESENTATION_IMMEDIATE);
    // if (!output->commit())
    //     LOG(Log::ERR, "onCursorMovedOnMonitor: tearing and wanted to update cursor, failed.");

    // FIXME: try to do the above. We currently can't just render because drm is a fucking bitch
    // and throws a "nO pRoP cAn Be ChAnGeD dUrInG AsYnC fLiP" on crtc_x
    // this will throw too but fix it if we use sw cursors

    m_tearingState.frameScheduledWhileBusy = true;
}

bool CMonitor::supportsWideColor() {
    // BT.2020 content must be signalled as such, which a DRM connector can only do when it lists BT2020_RGB.
    if (!canSignalBT2020())
        return false;

    switch (m_supportsWideColor) {
        case -1: return false;
        case 1: return true;
        default: return m_output->parsedEDID.supportsBT2020;
    }
}

bool CMonitor::supportsHDR() {
    if (!supportsWideColor())
        return false;

    switch (m_supportsHDR) {
        case -1: return false;
        case 1: return true;
        default: return m_output->parsedEDID.hdrMetadata.has_value() ? m_output->parsedEDID.hdrMetadata->supportsPQ : false;
    }
}

double CMonitor::minLuminance(double defaultValue) {
    return m_minLuminance >= 0 ? m_minLuminance :
                                 (m_output && m_output->parsedEDID.hdrMetadata.has_value() ? m_output->parsedEDID.hdrMetadata->desiredContentMinLuminance : defaultValue);
}

int CMonitor::referenceLuminance() const {
    return m_referenceLuminance > 0 ? m_referenceLuminance : sc<int>(HDR_REF_LUMINANCE);
}

int CMonitor::maxLuminance(int defaultValue) {
    if (m_maxLuminance > 0)
        return m_maxLuminance;
    if (m_output && m_output->parsedEDID.hdrMetadata) {
        const double peak = m_output->parsedEDID.hdrMetadata->desiredContentMaxLuminance;
        if (peak >= 1 && peak <= INT_MAX)
            return sc<int>(peak);
    }
    return defaultValue;
}

int CMonitor::maxAvgLuminance(int defaultValue) {
    if (m_maxAvgLuminance > 0)
        return m_maxAvgLuminance;
    if (m_output && m_output->parsedEDID.hdrMetadata) {
        const double average = m_output->parsedEDID.hdrMetadata->desiredMaxFrameAverageLuminance;
        if (average >= 0 && average <= INT_MAX)
            return sc<int>(average);
    }
    return defaultValue;
}

float CMonitor::maxFALL() {
    return maxAvgLuminance(0);
}

float CMonitor::maxCLL() {
    return maxLuminance(0);
}

bool CMonitor::wantsWideColor() {
    const auto& description = m_imageDescription->value();
    return supportsWideColor() && (wantsHDR() || (description.primariesNameSet && description.primariesNamed == CM_PRIMARIES_BT2020));
}

bool CMonitor::wantsHDR() {
    return supportsHDR() && inHDR();
}

bool CMonitor::inHDR() {
    return m_output && m_output->state->state().hdrMetadata.hdmi_metadata_type1.eotf == 2;
}

// Monitor considers only FSMODE_FULLSCREEN as FS. The presented window is the one whose pixels the frame draws, also while a fullscreen
// transaction holds the previous presentation.
static PHLWINDOW presentedFullscreenWindow(const PHLWORKSPACE& workspace) {
    const auto WINDOW = Fullscreen::controller()->getPresentedFullscreenModes(workspace).internal == Fullscreen::FSMODE_FULLSCREEN ?
        Fullscreen::controller()->getPresentedFullscreenWindow(workspace) :
        nullptr;
    return WINDOW && WINDOW->wlSurface() && WINDOW->wlSurface()->resource() ? WINDOW : nullptr;
}

PHLWINDOW CMonitor::updateFullscreenColorSource() {
    m_fullscreenColorSource = {.window = presentedFullscreenWindow(getCurrentWorkspace())};
    return m_fullscreenColorSource.window.lock();
}

NColorManagement::PImageDescription CMonitor::fullscreenContentDescription() {
    auto& source = m_fullscreenColorSource;
    if (!source.contentResolved) {
        const auto WINDOW      = source.window.lock();
        const auto SURF        = WINDOW && WINDOW->wlSurface() && WINDOW->wlSurface()->resource() ? WINDOW->wlSurface()->resource()->findWithCM() : nullptr;
        source.content         = SURF ? SURF->m_current.imageDescription : PImageDescription{};
        source.contentResolved = true;
    }

    return source.content;
}

SP<CWLSurfaceResource> CMonitor::solitaryColorSurface() {
    auto& source = m_fullscreenColorSource;
    if (!source.solitaryResolved) {
        const auto WINDOW          = source.window.lock();
        const auto SURF            = WINDOW && m_solitaryClient.lock() == WINDOW ? WINDOW->getSolitaryResource() : nullptr;
        source.solitary            = SURF;
        source.solitaryDescription = SURF ? scanoutDescription(SURF) : PImageDescription{};
        source.solitaryResolved    = true;
    }

    return source.solitary.lock();
}

NColorManagement::PImageDescription CMonitor::solitaryColorDescription() {
    return solitaryColorSurface() ? m_fullscreenColorSource.solitaryDescription : PImageDescription{};
}

bool CMonitor::fullscreenCoversFrame() {
    // The renderer acquires the cursor zoom's software cursor lock later in the frame, from the same sampled zoom, see IHyprRenderer::renderMonitor.
    const bool SOFTWARE_CURSOR = Pointer::mgr()->softwareLockedFor(m_self.lock()) || m_frameCursorZoom != 1.F;
    return solitaryColorSurface() && !SOFTWARE_CURSOR && m_dpmsBlackOpacity->value() == 0.F;
}

std::optional<NColorManagement::PImageDescription> CMonitor::getFSImageDescription() {
    // Resolved on every call: callers outside the frame must see the current presentation, not the last frame's snapshot.
    const auto WINDOW = presentedFullscreenWindow(getCurrentWorkspace());
    if (!WINDOW)
        return {};

    const auto SURF = WINDOW->wlSurface()->resource()->findWithCM();
    return SURF ? SURF->m_current.imageDescription : getDefaultImageDescription();
}

// the HDR description auto HDR would switch to, offered to the fullscreen surface with the prefer_* values so it can trigger the switch
std::optional<NColorManagement::PImageDescription> CMonitor::getAutoHDRImageDescription(const SP<CWLSurfaceResource>& surface) {
    // Decided with the switch's window and eligibility, evaluated now: settings can change between frames, e.g. on a config reload whose
    // feedback recheck runs before the next frame. Frames and rule changes publish offer changes, see updateAutoHDROffer.
    const auto WINDOW = m_fullscreenColorSource.window.lock();
    if (!WINDOW || !WINDOW->wlSurface() || WINDOW->wlSurface()->resource() != surface)
        return {};

    const auto OFFER = autoHDROfferCMType(outputEncodingInputs(colorCapabilities()));
    if (!OFFER)
        return {};

    return getHDRImageDescription(*OFFER);
}

static bool shaderCMAvailable() {
    static const auto PENABLECM = CConfigValue<Config::BOOL>("render:cm_enabled");
    // The GL backend reports whether its shaders can do CM at all (GLES2 can't).
    const auto GL = Render::renderer() ? Render::renderer()->glBackend() : WP<Render::GL::CHyprOpenGLImpl>{};
    return *PENABLECM && (!GL || GL->cmSupported());
}

NColorManagement::SOutputColorCapabilities CMonitor::colorCapabilities() {
    return {
        .shaderCM           = shaderCMAvailable(),
        .enabled10bit       = m_enabled10bit,
        .bt2020Signal       = canSignalBT2020(),
        .wideColor          = supportsWideColor(),
        .hdr                = supportsHDR(),
        .edidChromaticities = m_output && m_output->parsedEDID.chromaticityCoords.has_value(),
    };
}

NColorManagement::SOutputEncodingInputs CMonitor::outputEncodingInputs(const NColorManagement::SOutputColorCapabilities& caps) {
    static const auto     PAUTOHDR = CConfigValue<Config::INTEGER>("render:cm_auto_hdr");

    const auto            WINDOW = m_fullscreenColorSource.window.lock();
    SOutputEncodingInputs inputs = {
        .rule = m_configuredCMType,
        // the installed profile, not the configured file: a profile that failed to load left the previous state installed
        .iccProfile = m_imageDescription->value().icc.present,
        .caps       = caps,
        .autoHDR    = *PAUTOHDR,
        .fullscreen = WINDOW != nullptr,
    };

    // The window rule and the content matter only where auto HDR could act, which spares the surface tree search everywhere else.
    if (!autoHDRApplicable(inputs))
        return inputs;

    inputs.noAutoHDR = WINDOW->m_ruleApplicator->noAutoHDR().valueOrDefault();
    if (!inputs.noAutoHDR)
        inputs.content = classifyFullscreenContent(fullscreenContentDescription());
    return inputs;
}

bool CMonitor::updateAutoHDROffer() {
    // The fullscreen surface's preferred description depends on the window auto HDR offers it to, see getAutoHDRImageDescription().
    const auto OFFER        = autoHDROfferCMType(outputEncodingInputs(colorCapabilities()));
    const auto OFFER_WINDOW = OFFER ? m_fullscreenColorSource.window.lock() : nullptr;
    if (OFFER_WINDOW == m_autoHDRWindow && OFFER == m_autoHDROffer)
        return false;

    m_autoHDRWindow = OFFER_WINDOW;
    m_autoHDROffer  = OFFER;
    return true;
}

bool CMonitor::applyOutputEncoding(const NColorManagement::SOutputEncoding& encoding) {
    // Capabilities and render:cm_enabled can change without a monitor rule application.
    if (!encoding.icc)
        m_cmType = encoding.baseline;
    // An installed profile ends a fallback episode: a fallback after its removal is a new one.
    reportCMFallback(encoding.icc ? CM_FALLBACK_NONE : encoding.fallback, m_configuredCMType);

    if (!outputEncodingNeedsApply(encoding, m_appliedCMType, m_imageDescription->value().icc.present))
        return false;

    LOG(Log::INFO, "[CM] Output {} encoding: cm {}{}", m_name, NCMType::toString(encoding.cmType), encoding.autoHDR ? " (auto HDR)" : "");
    const auto OLD = m_imageDescription;
    applyCMType(encoding.cmType, m_sdrEotf);
    return OLD != m_imageDescription;
}

void CMonitor::reportCMFallback(NColorManagement::eCMFallback fallback, NCMType::eCMType configured) {
    if (fallback == m_reportedCMFallback)
        return;

    m_reportedCMFallback = fallback;

    switch (fallback) {
        case CM_FALLBACK_NONE: return;
        case CM_FALLBACK_CAPABILITY:
            LOG(Log::WARN, "Output {} can't signal cm {} (no BT2020_RGB colorimetry or no HDR support), using sRGB instead", m_name, NCMType::toString(configured));
            return;
        case CM_FALLBACK_NO_SHADER_CM:
            LOG(Log::WARN, "Output {}: cm = {} needs render:cm_enabled = true, using sRGB instead", m_name, NCMType::toString(configured));
            if (Notification::overlay())
                Notification::overlay()->addNotification(
                    I18n::i18nEngine()->localize(I18n::TXT_KEY_NOTIF_CM_NEEDS_SHADER_CM, {{"name", m_name}, {"cm", NCMType::toString(configured)}}), CHyprColor{}, 15000,
                    ICON_WARNING);
            return;
        case CM_FALLBACK_AUTO_HDR_NO_SHADER_CM:
            LOG(Log::WARN, "Output {}: render:cm_auto_hdr needs render:cm_enabled = true, showing the fullscreen HDR content in SDR", m_name);
            if (Notification::overlay())
                Notification::overlay()->addNotification(I18n::i18nEngine()->localize(I18n::TXT_KEY_NOTIF_CM_AUTO_HDR_NEEDS_SHADER_CM, {{"name", m_name}}), CHyprColor{}, 15000,
                                                         ICON_WARNING);
            return;
    }
}

NColorManagement::SPCPRimaries CMonitor::getMasteringPrimaries() {
    if (!m_output || !m_output->parsedEDID.chromaticityCoords)
        return {};

    const auto& edid      = *m_output->parsedEDID.chromaticityCoords;
    const auto  primaries = SPCPRimaries{
        .red   = {.x = edid.red.x, .y = edid.red.y},
        .green = {.x = edid.green.x, .y = edid.green.y},
        .blue  = {.x = edid.blue.x, .y = edid.blue.y},
        .white = {.x = edid.white.x, .y = edid.white.y},
    };
    return isPhysicalDisplayChromaticities(primaries) ? primaries : SPCPRimaries{};
}

NColorManagement::SImageDescription::SPCMasteringLuminances CMonitor::getMasteringLuminances() {
    return {
        .min = minLuminance(0),
        .max = sc<uint32_t>(maxLuminance(0)),
    };
}

// HDR10 signals BT.2020 colorimetry, so both HDR presets encode pixels in BT.2020. The panel's EDID gamut is only its mastering volume.
NColorManagement::PImageDescription CMonitor::getHDRImageDescription(NCMType::eCMType /* both HDR presets share the encoding */) {
    const auto pqPeak    = sc<int>(HDR_MAX_LUMINANCE);
    auto       reference = referenceLuminance();
    if (reference > pqPeak) {
        LOG(Log::WARN, "Output {}: reference_luminance exceeds the PQ encoding range, using the default", m_name);
        reference = sc<int>(HDR_REF_LUMINANCE);
    }

    auto peak = maxLuminance(pqPeak);
    if (peak > pqPeak) {
        if (m_maxLuminance > 0)
            LOG(Log::WARN, "Output {}: max_luminance exceeds the PQ encoding range, using the default", m_name);
        peak = pqPeak;
    }

    auto black = minLuminance(HDR_MIN_LUMINANCE);
    // CTA-861.3 encodes mastering black in an unsigned 16-bit field in units of 0.0001 cd/m².
    const auto blackEncoded = encodeMinimumLuminance(black);
    if (!std::isfinite(black) || black < 0 || blackEncoded > UINT16_MAX || blackEncoded >= std::min(reference, peak) * 10000.0) {
        if (m_minLuminance != -1.F)
            LOG(Log::WARN, "Output {}: min_luminance is outside the encodable range or is not below reference white and mastering peak, using the default", m_name);
        black = HDR_MIN_LUMINANCE;
    }

    const auto validLightLevel = [&](int value) { return value * 10000.0 > encodeMinimumLuminance(black) && value <= peak; };
    const auto cll             = maxLuminance(0);
    const auto fall            = maxAvgLuminance(0);
    const bool validCLL        = validLightLevel(cll);
    const bool validFALL       = validLightLevel(fall) && (!validCLL || fall <= cll);
    if (!validFALL && m_maxAvgLuminance > 0)
        LOG(Log::WARN, "Output {}: max_avg_luminance is outside the mastering range or exceeds MaxCLL, omitting MaxFALL", m_name);

    return CImageDescription::from({
        .transferFunction    = NColorManagement::CM_TRANSFER_FUNCTION_ST2084_PQ,
        .primariesNameSet    = true,
        .primariesNamed      = NColorManagement::CM_PRIMARIES_BT2020,
        .primaries           = NColorManagement::getPrimaries(NColorManagement::CM_PRIMARIES_BT2020),
        .masteringPrimaries  = getMasteringPrimaries(),
        .luminances          = {.min = black, .max = sc<uint32_t>(pqPeak), .reference = sc<uint32_t>(reference)},
        .masteringLuminances = {.min = black, .max = sc<uint32_t>(peak)},
        .maxCLL              = validCLL ? sc<uint32_t>(cll) : 0,
        .maxFALL             = validFALL ? sc<uint32_t>(fall) : 0,
    });
}

uint32_t CMonitor::getPreferredReadFormat() {
    if (Render::renderer()->glBackend() && Render::renderer()->glBackend()->isLegacy())
        return DRM_FORMAT_XRGB8888;

    static const auto PFORCE8BIT = CConfigValue<Config::BOOL>("misc:screencopy_force_8b");

    auto              monFmt = m_output->state->state().drmFormat;

    if (*PFORCE8BIT)
        if (monFmt == DRM_FORMAT_BGRA1010102 || monFmt == DRM_FORMAT_ARGB2101010 || monFmt == DRM_FORMAT_XRGB2101010 || monFmt == DRM_FORMAT_BGRX1010102 ||
            monFmt == DRM_FORMAT_XBGR2101010)
            monFmt = DRM_FORMAT_XRGB8888;

    return monFmt;
}

bool CMonitor::needsCM() {
    const auto SRC_DESC = getFSImageDescription();
    return SRC_DESC.has_value() && SRC_DESC.value() != m_imageDescription;
}

// TODO support more drm properties
bool CMonitor::canNoShaderCM(bool forDSmode) {
    if (!m_output)
        return false;

    static auto PNONSHADER = CConfigValue<Config::INTEGER>("render:non_shader_cm");
    if (*PNONSHADER == CM_NS_DISABLE)
        return false;

    // the work buffer's description is the one resources() installs
    const auto SOURCE = getFSImageDescription();
    return SOURCE.has_value() && ctmConvertsTo(SOURCE.value(), forDSmode ? m_imageDescription : workBufferImageDescription());
}

bool CMonitor::ctmConvertsTo(const PImageDescription& source, const PImageDescription& target) {
    static auto PNONSHADER = CConfigValue<Config::INTEGER>("render:non_shader_cm");
    if (!m_output || !source || !target || *PNONSHADER == CM_NS_DISABLE)
        return false;

    if (source == target)
        return true; // no CM needed

    if (m_imageDescription->value().icc.present || target->value().icc.present)
        return false;

    const auto& SRC_DESC_VALUE = source->value();
    const auto& DST_DESC_VALUE = target->value();
    LOG(Log::TRACE, "CM: can no shader compares src={} to {}", SRC_DESC_VALUE, DST_DESC_VALUE);

    return ctmConvertsExactly(SRC_DESC_VALUE, DST_DESC_VALUE, isCompatibleTF(SRC_DESC_VALUE.transferFunction, DST_DESC_VALUE.transferFunction), m_output->supportsCTM());
}

NColorManagement::SFullscreenCTMInputs CMonitor::fullscreenCTMInputs() {
    static auto          PNONSHADER = CConfigValue<Config::INTEGER>("render:non_shader_cm");
    static auto          PNSINTEROP = CConfigValue<Config::INTEGER>("render:non_shader_cm_interop");

    SFullscreenCTMInputs inputs = {.policy = sc<eNoShader>(*PNONSHADER)};
    const auto           WINDOW = m_fullscreenColorSource.window.lock();
    if (!WINDOW || inputs.policy == CM_NS_IGNORE)
        return inputs;

    // The CTM converts the pixels that reach the display: the solitary resource, which direct scanout submits and which is all a
    // solitary frame shows. Without one, the window's content stands in for the user CTM decision, the CTM converts nothing.
    const auto SOLITARY   = solitaryColorDescription();
    const auto CONTENT    = SOLITARY ? PImageDescription{} : fullscreenContentDescription();
    const auto SOURCE     = SOLITARY ? SOLITARY : CONTENT ? CONTENT : getDefaultImageDescription();
    inputs.fullscreen     = true;
    inputs.source         = SOURCE->id();
    inputs.solitarySource = SOLITARY != nullptr;
    inputs.target         = m_imageDescription->id();
    inputs.interop        = *PNSINTEROP == 1 || (*PNSINTEROP == 2 && WINDOW->getContentType() == CONTENT_TYPE_NONE);
    inputs.userCTM        = m_ctm != Mat3x3::identity();
    inputs.needsCM        = SOURCE != m_imageDescription;
    if (!inputs.needsCM || inputs.policy == CM_NS_DISABLE || !inputs.solitarySource)
        return inputs;

    // The CTM acts on the output signal, after the work buffer. Composited frames bypass every shader conversion including the final one
    // into the output: the CTM must take the source all the way to the output encoding.
    inputs.convertsToOutput = ctmConvertsTo(SOURCE, m_imageDescription);
    inputs.scanout          = !m_lastScanout.expired();
    if (!inputs.convertsToOutput || !fullscreenCTMAllowed(inputs.policy, inputs.scanout, false))
        return inputs;

    if (!inputs.scanout) {
        inputs.convertsToWork = ctmConvertsTo(SOURCE, workBufferImageDescription());
        inputs.coversFrame    = fullscreenCoversFrame();
    }
    inputs.frameCopied = needsACopyFB() || needsUnmodifiedCopy();
    return inputs;
}

bool CMonitor::doesNoShaderCM() {
    return m_noShaderCM;
}

static std::vector<uint16_t> resampleInterleavedToKms(const SVCGTTable16& t, size_t gammaSize) {
    const size_t entries = sc<size_t>(t.entries);

    if (gammaSize == 0 || entries == 0)
        return {};

    if (t.ch[0].size() < entries || t.ch[1].size() < entries || t.ch[2].size() < entries)
        return {};

    std::vector<uint16_t> out(gammaSize * 3);

    // No resampling is needed when the VCGT already matches the KMS LUT size.
    if (gammaSize == entries) {
        const uint16_t* __restrict red   = t.ch[0].data();
        const uint16_t* __restrict green = t.ch[1].data();
        const uint16_t* __restrict blue  = t.ch[2].data();
        uint16_t* __restrict dst         = out.data();

        for (size_t i = 0; i < gammaSize; ++i) {
            const size_t dstIndex = i * 3;

            dst[dstIndex + 0] = red[i];
            dst[dstIndex + 1] = green[i];
            dst[dstIndex + 2] = blue[i];
        }

        return out;
    }

    auto sample = [&](int c, float x) -> uint16_t {
        const float maxX = t.entries - 1;
        x                = std::clamp(x, 0.F, maxX);

        const size_t i0 = sc<size_t>(std::floor(x));
        const size_t i1 = std::min(i0 + 1, sc<size_t>(t.entries - 1));
        const float  f  = x - sc<float>(i0);

        const float  v0 = sc<float>(t.ch[c][i0]);
        const float  v1 = sc<float>(t.ch[c][i1]);
        const float  v  = v0 + ((v1 - v0) * f);

        int64_t      vi = std::round(v);
        vi              = std::clamp(vi, sc<int64_t>(0), sc<int64_t>(65535));

        return sc<uint16_t>(vi);
    };

    for (size_t i = 0; i < gammaSize; ++i) {
        const float x = sc<float>(i) * sc<float>(t.entries - 1) / sc<float>(gammaSize - 1);

        out[i * 3 + 0] = sample(0, x);
        out[i * 3 + 1] = sample(1, x);
        out[i * 3 + 2] = sample(2, x);
    }

    return out;
}

void CMonitor::updateVCGTRamps() {
    static auto PVCGTENABLED = CConfigValue<Config::BOOL>("render:icc_vcgt_enabled");

    const auto  gammaSize = m_output->getGammaSize();
    if (gammaSize <= 10 || !*PVCGTENABLED || !m_imageDescription->value().icc.vcgt) {
        m_vcgtRamp.clear();
        m_vcgtRampsSet = false;
        applyColorLuts();
        return;
    }

    m_vcgtRamp     = resampleInterleavedToKms(*m_imageDescription->value().icc.vcgt, gammaSize);
    m_vcgtRampsSet = true;
    applyColorLuts();
}

bool CMonitor::gammaRampsInUse() {
    return m_vcgtRampsSet;
}

void CMonitor::setClientGammaRamp(const std::vector<uint16_t>& ramp) {
    m_clientGammaRamp = ramp;
    applyColorLuts();
    scheduleFrame(Aquamarine::IOutput::scheduleFrameReason::AQ_SCHEDULE_NEEDS_FRAME);
}

void CMonitor::applyColorLuts() {
    if (!m_output)
        return;

    // VCGT and gamma-control are exclusive, see CGammaControl. Both act on the output signal, after the hardware CM encoding.
    const auto& ramp    = m_vcgtRampsSet ? m_vcgtRamp : m_clientGammaRamp;
    const auto  gamma   = composeGammaRamp(m_hardwareCM ? m_hardwareCM->gamma : std::vector<uint16_t>{}, ramp, m_output->getGammaSize());
    const auto  degamma = m_hardwareCM ? m_hardwareCM->degamma : std::vector<uint16_t>{};
    const auto& STATE   = m_output->state->state();
    if (STATE.gammaLut != gamma)
        m_output->state->setGammaLut(gamma);
    if (STATE.degammaLut != degamma)
        m_output->state->setDeGammaLut(degamma);
}

WP<SHardwareCM> CMonitor::hardwareCMFor(const SImageDescription& source) {
    static auto PNONSHADER = CConfigValue<Config::INTEGER>("render:non_shader_cm");
    if (!m_output || m_hardwareCMFailed || (*PNONSHADER != CM_NS_ALWAYS && *PNONSHADER != CM_NS_ONDEMAND))
        return {};

    // Same source transfer function as IHyprRenderer::getCMSettings picks for a color managed surface.
    auto effective = source;
    if (NTransferFunction::fromConfig() == NTransferFunction::TF_FORCED_GAMMA22 && effective.transferFunction == CM_TRANSFER_FUNCTION_SRGB)
        effective.transferFunction = CM_TRANSFER_FUNCTION_GAMMA22;

    // The user CTM acts on the encoded output of composited frames. Kept with non_shader_cm_interop, its diagonal folds into the encoding,
    // anything else has no hardware form after the GAMMA LUT.
    static auto PNSINTEROP = CConfigValue<Config::INTEGER>("render:non_shader_cm_interop");
    const auto  FSWINDOW   = m_fullscreenColorSource.window.lock();
    const bool  INTEROP    = *PNSINTEROP == 1 || (*PNSINTEROP == 2 && FSWINDOW && FSWINDOW->getContentType() == CONTENT_TYPE_NONE);
    const auto& USER_CTM   = INTEROP ? m_ctm : Mat3x3::identity();
    const auto& USER       = USER_CTM.getMatrix();
    if (USER[1] != 0 || USER[2] != 0 || USER[3] != 0 || USER[5] != 0 || USER[6] != 0 || USER[7] != 0)
        return {};

    const SHardwareCMParams params = {
        .degammaSize   = m_output->getDeGammaSize(),
        .gammaSize     = m_output->getGammaSize(),
        .supportsCTM   = m_output->supportsCTM(),
        .sdrBrightness = m_sdrBrightness,
        .sdrSaturation = m_sdrSaturation,
        .sdrBlack      = m_sdrMinLuminance,
        .outputGain    = {USER[0], USER[4], USER[8]},
    };

    return m_hardwareCMCache.get(CImageDescription::from(effective), m_imageDescription, params);
}

bool CMonitor::usesHardwareCM() const {
    return m_hardwareCM != nullptr;
}

bool CMonitor::canSignalBT2020() const {
    if (!m_output)
        return false;

    // The connector's colorspace list is fixed per connector, and querying it copies the list: read it once per connect.
    if (!m_bt2020Signal) {
        const auto BACKEND = m_output->getBackend();
        // Other backends have no colorimetry signalling of their own.
        m_bt2020Signal = BACKEND && (BACKEND->type() != Aquamarine::AQ_BACKEND_DRM || supportsColorspace("BT2020_RGB"));
    }

    return *m_bt2020Signal;
}

bool CMonitor::supportsColorspace(const std::string& name) const {
    if (!m_output)
        return false;
    const auto colorspaces = m_output->getSupportedColorspaces();
    return std::ranges::any_of(colorspaces, [&name](const auto& colorspace) { return colorspace.name == name; });
}

bool CMonitor::stageCTM(const Mat3x3& ctm) {
    if (!m_output)
        return false;
    if (ctm != Mat3x3::identity() && !m_output->supportsCTM()) {
        static bool warned = false;
        if (!warned)
            LOG(Log::WARN, "Output {} has no CTM support, ignoring a color transformation matrix", m_name);
        warned = true;
        return false;
    }
    m_output->state->setCTM(ctm);
    return true;
}

PImageDescription CMonitor::scanoutDescription(SP<CWLSurfaceResource> surface) {
    return surface->m_current.imageDescription ? surface->m_current.imageDescription : getDefaultImageDescription();
}

bool CMonitor::scanoutNeedsHardwareCM(const PImageDescription& surfaceDescription) {
    return surfaceDescription != m_imageDescription && !ctmConvertsTo(surfaceDescription, m_imageDescription);
}

bool CMonitor::scanoutCMNeedsUpdate(SP<CWLSurfaceResource> surface) {
    const auto DESCRIPTION = scanoutDescription(surface);
    const auto WANTED      = scanoutNeedsHardwareCM(DESCRIPTION) ? hardwareCMFor(DESCRIPTION->value()) : WP<SHardwareCM>{};
    if (!WANTED)
        return usesHardwareCM();
    return !m_hardwareCM || m_ctmUpdated || m_hardwareCM->degamma != WANTED->degamma || m_hardwareCM->gamma != WANTED->gamma || m_hardwareCM->ctm != WANTED->ctm;
}

bool CMonitor::stageScanoutCM(const SImageDescription& source, bool& changed) {
    changed             = false;
    const auto HARDWARE = hardwareCMFor(source);
    if (!HARDWARE)
        return false;
    if (m_hardwareCM && m_hardwareCM->degamma == HARDWARE->degamma && m_hardwareCM->gamma == HARDWARE->gamma && m_hardwareCM->ctm == HARDWARE->ctm && !m_ctmUpdated)
        return true;

    changed = true;

    // The user CTM is already folded into the GAMMA LUT, see hardwareCMFor.
    m_hardwareCM = makeUnique<SHardwareCM>(*HARDWARE);
    applyColorLuts();
    m_output->state->setCTM(Mat3x3{m_hardwareCM->ctm});
    m_ctmUpdated = false;
    return true;
}

void CMonitor::clearScanoutCM() {
    if (!m_hardwareCM)
        return;
    m_hardwareCM.reset();
    applyColorLuts();
    // Restore the composited CTM in the same commit as the LUTs, the renderer recomputes a non-shader CTM on its next pass.
    stageCTM(m_ctm);
    const bool CURSOR_PLANE_CHANGED = m_noShaderCM;
    m_noShaderCTM                   = false;
    m_noShaderCM                    = false;
    m_ctmUpdated                    = false;
    m_previousFSWindow.reset();
    if (CURSOR_PLANE_CHANGED)
        Pointer::mgr()->onMonitorImageDescriptionChanged();
}

CMonitorState::CMonitorState(CMonitor* owner) : m_owner(owner) {
    ;
}

void CMonitorState::ensureBufferPresent() {
    const auto& STATE = m_owner->m_output->state->state();
    if (!STATE.enabled) {
        LOG(Log::TRACE, "CMonitorState::ensureBufferPresent: Ignoring, monitor is not enabled");
        return;
    }

    if (STATE.buffer) {
        if (const auto params = STATE.buffer->dmabuf(); params.success && params.format == m_owner->m_drmFormat)
            return;
    }

    // this is required for modesetting being possible and might be missing in case of first tests in the renderer
    // where we test modes and buffers
    LOG(Log::DEBUG, "CMonitorState::ensureBufferPresent: no buffer or mismatched format, attaching one from the swapchain for modeset being possible");
    m_owner->m_output->state->setBuffer(m_owner->m_output->swapchain->next(nullptr));
    m_owner->m_output->swapchain->rollback(); // restore the counter, don't advance the swapchain
}

bool CMonitorState::commit() {
    if (m_owner->m_commitCoordinator->deferStateCommit())
        return true;

    if (!updateSwapchain())
        return false;

    Event::bus()->m_events.monitor.preCommit.emit(m_owner->m_self.lock());

    ensureBufferPresent();

    bool ret = m_owner->m_output->commit();
    return ret;
}

bool CMonitorState::test() {
    if (!updateSwapchain())
        return false;

    ensureBufferPresent();

    return m_owner->m_output->test();
}

bool CMonitorState::updateSwapchain() {
    if (!m_owner->m_output)
        return false;

    const auto& OPTIONS = m_owner->m_output->swapchain->currentOptions();
    const auto& STATE   = m_owner->m_output->state->state();
    const auto& MODE    = STATE.mode ? STATE.mode : STATE.customMode;
    if (!MODE) {
        LOG(Log::WARN, "updateSwapchain: No mode?");
        return true;
    }

    if (OPTIONS.format == m_owner->m_drmFormat && OPTIONS.scanout && OPTIONS.length == 3 && OPTIONS.size == MODE->pixelSize)
        return true;

    auto options    = OPTIONS;
    options.format  = m_owner->m_drmFormat;
    options.scanout = true;
    options.length  = 3;
    options.size    = MODE->pixelSize;
    return m_owner->m_output->swapchain->reconfigure(options);
}
void CMonitorState::applyModeWithSwapchain(const SP<Aquamarine::SOutputMode>& mode) {
    m_owner->m_output->state->setMode(mode);
    updateSwapchain();
}

void CMonitorState::applyCustomModeWithSwapchain(const SP<Aquamarine::SOutputMode>& mode) {
    m_owner->m_output->state->setCustomMode(mode);
    updateSwapchain();
}

bool CMonitor::needsACopyFB() {
    return !m_mirrors.empty() || Screenshare::mgr()->outputNeedsCopyFB(m_self.lock());
}

bool CMonitor::needsUnmodifiedCopy() {
    static const auto PKEEP = CConfigValue<Config::INTEGER>("render:keep_unmodified_copy");

    // the copy is a second color attachment, GLES2 has only one
    if (Render::renderer()->glBackend() && Render::renderer()->glBackend()->isLegacy())
        return false;
    if (*PKEEP != 2)
        return *PKEEP == 1;

    const bool HAS_MODS = m_sdrMinLuminance != sc<float>(SDR_MIN_LUMINANCE) || (m_sdrBrightness > 0 && m_sdrBrightness != 1.0) || (m_sdrSaturation > 0 && m_sdrSaturation != 1.0);

    if (!HAS_MODS)
        return false;

    // TODO handle some FP16 cases
    return m_imageDescription->value().transferFunction == CM_TRANSFER_FUNCTION_ST2084_PQ || m_imageDescription->value().transferFunction == CM_TRANSFER_FUNCTION_HLG;
}

bool CMonitor::useFP16() {
    static const auto PFP16 = CConfigValue<Config::INTEGER>("render:use_fp16");

    auto              isSRGB = [this] {
        if (m_imageDescription->value().transferFunction != CM_TRANSFER_FUNCTION_SRGB && m_imageDescription->value().transferFunction != CM_TRANSFER_FUNCTION_GAMMA22)
            return false;

        if (m_imageDescription->value().primariesNamed != CM_PRIMARIES_SRGB)
            return false;

        return true;
    };

    // Auto: use FP16 if the monitor is not sRGB or is 10 bit
    return Render::renderer()->fp16Supported() && (*PFP16 == 1 || (*PFP16 == 2 && (!isSRGB() || m_enabled10bit)));
}

PImageDescription CMonitor::workBufferImageDescription() {
    static const auto PFP16TF = CConfigValue<Config::INTEGER>("render:fp16_sdr_tf");

    if (!useFP16() && !m_imageDescription->value().icc.present)
        return m_imageDescription;

    const auto& value = m_imageDescription->value();

    const bool  isHDRLikeTF =
        value.transferFunction == CM_TRANSFER_FUNCTION_ST2084_PQ || value.transferFunction == CM_TRANSFER_FUNCTION_HLG || value.transferFunction == CM_TRANSFER_FUNCTION_EXT_LINEAR;

    const auto& cached = m_cachedInternalDescription->value();

    // HDR
    if (isHDRLikeTF || *PFP16TF != 0) {
        const auto peak  = value.masteringLuminances.max > 0 ? value.masteringLuminances.max : value.luminances.max;
        const auto range = SImageDescription::SPCLuminances{.min = value.luminances.min, .max = peak, .reference = value.luminances.reference};
        if (cached.transferFunction != LINEAR_IMAGE_DESCRIPTION->value().transferFunction || cached.luminances != range)
            m_cachedInternalDescription = LINEAR_IMAGE_DESCRIPTION->with(range);
        return m_cachedInternalDescription;
    }

    // SDR
    if (cached.transferFunction != chooseTF(m_sdrEotf))
        m_cachedInternalDescription = CImageDescription::from(SImageDescription{
            .transferFunction = chooseTF(m_sdrEotf),
            .primariesNameSet = true,
            // render:keep_unmodified_copy and other conditions that trigger MRT for screen sharing expect a work buffer with sRGB primaries
            .primariesNamed = NColorManagement::CM_PRIMARIES_SRGB,
            .primaries      = NColorPrimaries::BT709,
        });

    return m_cachedInternalDescription;
}

WP<CMonitorResources> CMonitor::resources() {
    const auto DRM_FORMAT = useFP16() ? DRM_FORMAT_ABGR16161616F : m_output->state->state().drmFormat;
    const auto DESC       = workBufferImageDescription();

    if (!m_resources || m_resources->m_drmFormat != DRM_FORMAT || m_resources->m_size != m_transformedSize)
        m_resources = makeUnique<CMonitorResources>(m_self, DRM_FORMAT, m_transformedSize, DESC);

    if (m_resources->m_imageDescription != DESC)
        m_resources->setImageDescription(DESC);

    return m_resources;
}

bool CMonitor::trySetFormat(std::span<const uint32_t> formats) {
    for (auto fmt : formats) {
        m_output->state->setFormat(fmt);
        m_prevDrmFormat = m_drmFormat;
        m_drmFormat     = fmt;

        const auto fmtName = drmFormatToString(fmt);
        if (!m_state.test()) {
            LOG(Log::ERR, "output {} failed basic test on format {}", m_name, fmtName);
        } else {
            LOG(Log::DEBUG, "output {} succeeded basic test on format {}", m_name, fmtName);
            return true;
        }
    }
    return false;
}
