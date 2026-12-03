// Copyright (c) 2026 The Motchi authors. MIT License.
#include "clipboard.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <utility>

#include "motchi/clickgui/click_gui.h"
#include "motchi/core/scope_exit.h"
#include "motchi/host/session.h"
#include "motchi/host/settings_checkpoint.h"
#include "motchi/model/demo_modules.h"
#include "motchi/model/fps_display.h"
#include "motchi/model/notifications.h"
#include "motchi/overlay/overlay.h"
#include "motchi/overlay/pinned_thread.h"
#include "motchi/platform/clock.h"
#include "motchi/platform/utf16.h"
#include "motchi/runtime_v1_reference.h"

using namespace motchi;

namespace {
constexpr uint32_t kOpenScan = 0x36;  // Right Shift, set 1.
std::mutex imageGate;
bool imageOccupied = false;
}

struct motchi_rt_instance final : overlay::ContentProvider {
    motchi_rt_instance(const motchi_rt_create_info& info, config::ScopedRoot root, uint64_t caps)
        : host(*info.host), capabilities(caps), target(reinterpret_cast<HWND>(info.surface_handle)),
          dataRoot(std::move(root)),
          diagnostics({false, (caps & MOTCHI_RT_HOST_CAP_DIAGNOSTIC_SINK) ? host.diagnostic : nullptr, host.context}) {
        app::registerModules(registry, {
            [this] { if (gui) gui->resetLayout(); },
            [this] { notify("Motchi", "Test notification"); }
        });
        fps = app::FpsDisplay::attach(registry);
        if (capabilities & MOTCHI_RT_HOST_CAP_FRAME_SAMPLES)
            fps->sampler().setSource(app::SampleSource::Synthetic);
        context.theme = &theme;
        context.animator = &animator;
        context.clipboard = &clipboard;
        context.notify = [this](std::string_view title, std::string_view message) { notify(title, message); };
    }

    motchi_rt_status prepare() {
        overlay::OverlayOptions options;
        options.target = target;
        options.content = this;
        options.readinessContext = this;
        options.readiness = [](void* raw, uint64_t, motchi_rt_status status) {
            auto& self = *static_cast<motchi_rt_instance*>(raw);
            std::lock_guard lock(self.gate);
            self.graphicsReady = status;
            self.wake.notify_all();
        };
        if (capabilities & MOTCHI_RT_HOST_CAP_DIAGNOSTIC_SINK) {
            options.diagnostic = host.diagnostic;
            options.diagnosticContext = host.context;
        }
        return overlay::Overlay::create(options, renderer);
    }

    motchi_rt_status initialize(const motchi_rt_init_info* info) {
        const auto validation = motchi_rt_validate_init_info(info);
        if (validation != MOTCHI_RT_OK) return validation;
        std::unique_lock lock(gate);
        if (stopReason) return MOTCHI_RT_E_STOPPING;
        if (state != MOTCHI_RT_STATE_NEW) return MOTCHI_RT_E_WRONG_STATE;
        generation = info->instance_generation;
        readyDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(info->readiness_timeout_ms);
        try {
            supervisor = overlay::PinnedThread::start([this] { supervise(); }, "motchi-host-lifecycle");
            if (!supervisor.valid()) return MOTCHI_RT_E_OUT_OF_MEMORY;
        } catch (...) {
            return MOTCHI_RT_E_OUT_OF_MEMORY;
        }
        state = MOTCHI_RT_STATE_INITIALIZING;
        diagnostics.setInstanceGeneration(generation);
        try {
            const auto started = renderer->start(generation);
            if (started != MOTCHI_RT_PENDING) graphicsReady = started;
        } catch (...) {
            graphicsReady = MOTCHI_RT_E_OUT_OF_MEMORY;
        }
        return MOTCHI_RT_PENDING;
    }

    motchi_rt_status startPersistence() noexcept {
        try {
            worker = app::PersistenceWorker::start();
            if (worker) {
                mailbox = std::make_shared<app::Mailbox>([this] { renderer->invalidate(); });
                if (worker->submit([this] { loadConfig(); })) return MOTCHI_RT_PENDING;
                return MOTCHI_RT_E_QUEUE_FULL;
            }
        } catch (...) {
            // The supervisor retains partially started resources for orderly stop.
        }
        return MOTCHI_RT_E_OUT_OF_MEMORY;
    }

    void loadConfig() noexcept {
        motchi_rt_status status = MOTCHI_RT_E_IO;
        try {
            auto store = std::make_unique<app::ConfigStore>(dataRoot, worker, mailbox);
            if (store->status() != app::StoreStatus::RootUnavailable) {
                initialSettings = store->read();
                settings = std::move(store);
                status = MOTCHI_RT_OK;
            }
        } catch (...) {
            // Configuration preparation failed. The host receives a status without a local path.
        }
        std::lock_guard lock(gate);
        configReady = status;
        wake.notify_all();
    }

    void supervise() {
        std::unique_lock lock(gate);
        if (!stopReason && (graphicsReady == MOTCHI_RT_PENDING || graphicsReady == MOTCHI_RT_OK)) {
            lock.unlock();
            const auto status = startPersistence();
            lock.lock();
            if (status != MOTCHI_RT_PENDING) configReady = status;
        }
        {
            const auto failed = [](motchi_rt_status status) {
                return status != MOTCHI_RT_OK && status != MOTCHI_RT_PENDING;
            };
            const bool signalled = wake.wait_until(lock, readyDeadline, [&] {
                return stopReason || failed(graphicsReady) || failed(configReady) ||
                       (graphicsReady == MOTCHI_RT_OK && configReady == MOTCHI_RT_OK);
            });
            const motchi_rt_status ready = stopReason ? MOTCHI_RT_E_STOPPING :
                !signalled ? MOTCHI_RT_E_DEADLINE_EXCEEDED :
                failed(graphicsReady) ? graphicsReady : configReady;
            if (!stopReason) state = ready == MOTCHI_RT_OK ? MOTCHI_RT_STATE_READY : MOTCHI_RT_STATE_FAILED;
            lock.unlock();
            host.readiness(host.context, generation, ready);
            if (ready == MOTCHI_RT_OK) renderer->invalidate();
            lock.lock();
        }
        wake.wait(lock, [this] { return stopReason && !renderActive; });
        const uint32_t reason = stopReason;
        lock.unlock();

        // Admission and UI callbacks have drained. Finish accepted persistence
        // before requesting GPU retirement. Keep retries on the supervisor so
        // Runtime V1 dispatch polling never performs persistence I/O or waits.
        if (mailbox) mailbox->close();
        if (worker) {
            while (worker->stopWithOutcome(250) == app::PersistenceWorker::StopOutcome::TimedOut) {
                // The worker has closed admission and requested cancellation. Keep
                // the instance and its callback backing alive until it actually exits.
            }
        }
        finishPersistenceAndRetire(reason);
    }

    void finishPersistenceAndRetire(uint32_t reason) noexcept {
        if (settings && checkpoint.pending()) {
            bool saved = false;
            try {
                saved = checkpoint.flush(*settings);
            } catch (...) {
                // A failed retry is reported before GPU retirement.
            }
            diagnostics.write(saved ? log::Level::Notice : log::Level::Error, MOTCHI_RT_STAGE_STOP,
                saved ? MOTCHI_RT_OK : MOTCHI_RT_E_IO, "final settings checkpoint");
        }
        (void)renderer->requestStop(reason);
        std::lock_guard lock(gate);
        retirementRequested = true;
    }

    motchi_rt_status stop(uint32_t reason) noexcept {
        bool stopWithoutSupervisor;
        {
            std::lock_guard lock(gate);
            if (stopReason) return MOTCHI_RT_OK;
            if (reason < MOTCHI_RT_STOP_HOST_SHUTDOWN || reason > MOTCHI_RT_STOP_FAILURE)
                return MOTCHI_RT_E_INVALID_ARGUMENT;
            stopWithoutSupervisor = !supervisor.valid();
            // This signal has no callbacks. Invalidate before publishing
            // stopReason, while the gate prevents poll/destroy from retiring
            // the renderer underneath this caller.
            renderer->invalidate();
            stopReason = reason;
            stopAt = core::Clock::nanoseconds();
            state = MOTCHI_RT_STATE_STOPPING;
            inbox.cancel();
            lease = false;
            release.endEpoch();
            wake.notify_all();
        }
        if (stopWithoutSupervisor) {
            // requestStop can invoke diagnostics. Keep it outside gate and
            // leave the retirement fence closed until it has returned.
            (void)renderer->requestStop(reason);
            std::lock_guard lock(gate);
            retirementRequested = true;
        }
        return MOTCHI_RT_OK;
    }

    motchi_rt_status poll(motchi_rt_stop_status* out) {
        if (!out) return MOTCHI_RT_E_NULL_ARGUMENT;
        if (out->struct_size < sizeof(*out)) return MOTCHI_RT_E_BUFFER_TOO_SMALL;
        std::lock_guard lock(gate);
        uint64_t elapsed = 0;
        motchi_rt_status result = MOTCHI_RT_E_WRONG_STATE;
        if (stopReason) {
            elapsed = (core::Clock::nanoseconds() - stopAt) / 1'000'000;
            motchi_rt_stop_status gpu{};
            gpu.struct_size = sizeof(gpu);
            if (supervisor.exited() && retirementRequested && renderer->pollStop(&gpu) == MOTCHI_RT_OK) {
                state = MOTCHI_RT_STATE_STOPPED;
                result = MOTCHI_RT_OK;
            } else if (elapsed >= MOTCHI_RT_STOP_QUIESCENCE_TIMEOUT_MS) {
                state = MOTCHI_RT_STATE_QUARANTINED;
                result = MOTCHI_RT_E_QUIESCENCE_TIMEOUT;
            } else {
                result = MOTCHI_RT_PENDING;
            }
        }
        *out = {sizeof(*out), state, result, 0, elapsed};
        return result;
    }

    motchi_rt_status surface(const motchi_rt_surface_info* info) {
        std::lock_guard lock(gate);
        if (stopReason) return MOTCHI_RT_E_STOPPING;
        const auto status = renderer->surfaceChanged(info);
        if (status == MOTCHI_RT_OK) {
            surfaceGeneration = info->generation;
            usable = (info->flags & MOTCHI_RT_SURFACE_FLAGS_KNOWN_V1_0) ==
                     (MOTCHI_RT_SURFACE_FOCUSED | MOTCHI_RT_SURFACE_VISIBLE);
            inbox.cancel();
            openPending = false;
            if (!usable) {
                if (lease) requireRelease();
            }
        }
        return status;
    }

    motchi_rt_status frame(uint64_t surfaceId) {
        std::lock_guard lock(gate);
        if (stopReason) return MOTCHI_RT_E_STOPPING;
        if (fault) return MOTCHI_RT_E_INTERNAL;
        const auto overlayState = renderer->state();
        if (overlayState == MOTCHI_RT_STATE_FAILED) return MOTCHI_RT_E_DEVICE_UNAVAILABLE;
        if (!ready()) return MOTCHI_RT_E_WRONG_STATE;
        const auto status = renderer->requestFrame(surfaceId);
        if (status == MOTCHI_RT_OK) state = MOTCHI_RT_STATE_ACTIVE;
        return status;
    }

    motchi_rt_status capture(const motchi_rt_capture_info* info) {
        std::lock_guard lock(gate);
        if (stopReason) return MOTCHI_RT_E_STOPPING;
        const auto status = motchi_rt_validate_capture(info, epoch);
        if (status != MOTCHI_RT_OK) return status;
        if (!(capabilities & MOTCHI_RT_HOST_CAP_CAPTURE_CONTROL)) return MOTCHI_RT_E_MISSING_CAPABILITY;
        epoch = info->capture_epoch;
        release.endEpoch();
        lease = usable && ready() && info->state == MOTCHI_RT_CAPTURE_RUNTIME;
        uiAdmitting = false;
        openPending = false;
        inbox.cancel();
        renderer->invalidate();
        return MOTCHI_RT_OK;
    }

    motchi_rt_status sample(const motchi_rt_frame_sample* info) {
        std::lock_guard lock(gate);
        if (stopReason) return MOTCHI_RT_E_STOPPING;
        if (fault) return MOTCHI_RT_E_INTERNAL;
        if (renderer->state() == MOTCHI_RT_STATE_FAILED) return MOTCHI_RT_E_DEVICE_UNAVAILABLE;
        const auto result = motchi_rt_validate_frame_sample(info, sampleIndex);
        if (result != MOTCHI_RT_OK) return result;
        if (fps->sampler().source() != app::SampleSource::Synthetic ||
            !(info->flags & MOTCHI_RT_SAMPLE_SYNTHETIC))
            return MOTCHI_RT_E_INVALID_ARGUMENT;
        const auto accepted = fps->sampler().offer(*info, core::Clock::nanoseconds());
        if (accepted == app::SampleVerdict::Dropped) return MOTCHI_RT_DROPPED;
        if (accepted == app::SampleVerdict::Rejected) return MOTCHI_RT_E_INVALID_ARGUMENT;
        sampleIndex = info->frame_index;
        if (accepted == app::SampleVerdict::Published) renderer->invalidate();
        return MOTCHI_RT_OK;
    }

    motchi_rt_status input(const motchi_rt_input_batch* batch) {
        std::lock_guard lock(gate);
        if (stopReason) return MOTCHI_RT_E_STOPPING;
        const auto status = motchi_rt_validate_input_batch(batch);
        if (status != MOTCHI_RT_OK) return status;
        bool invalidate = false;
        bool overflow = false;
        for (uint32_t i = 0; i < batch->event_count; ++i) {
            const auto& event = batch->events[i];
            auto& disposition = batch->dispositions[i];
            if (batch->capture_epoch != epoch || event.capture_epoch != epoch) {
                disposition = MOTCHI_RT_DISPOSITION_DROPPED;
                continue;
            }
            if (event.kind == MOTCHI_RT_INPUT_CANCEL) {
                inbox.cancel();
                openPending = false;
                disposition = MOTCHI_RT_DISPOSITION_PASS;
                invalidate = true;
                continue;
            }
            const bool shortcut = !lease && ready() && usable && !fault &&
                event.kind == MOTCHI_RT_INPUT_KEY && event.value == 1;
            if (shortcut && event.code == kOpenScan && (capabilities & MOTCHI_RT_HOST_CAP_CAPTURE_CONTROL)) {
                openPending = true;
                invalidate = true;
            }
            // The lease owns input admitted to its queue. Preserve an earlier
            // pass-through make, and suppress an orphan break even after close.
            const bool accepting = lease && uiAdmitting && ready() && !fault;
            if (accepting && release.resynchronizeFull(epoch, inbox)) {
                uiAdmitting = false;
                openPending = false;
                overflow = true;
            }
            const uint8_t proposed = overflow ? MOTCHI_RT_DISPOSITION_DROPPED :
                                     accepting ? MOTCHI_RT_DISPOSITION_CONSUMED : MOTCHI_RT_DISPOSITION_PASS;
            disposition = pairs.route(event, proposed);
            if (accepting && !overflow && disposition == MOTCHI_RT_DISPOSITION_CONSUMED) inbox.push(event);
            if (shortcut && event.code != kOpenScan && disposition == MOTCHI_RT_DISPOSITION_PASS)
                invalidate |= inbox.push(event);
            invalidate |= accepting;
        }
        if (invalidate) renderer->invalidate();
        return MOTCHI_RT_OK;
    }

    void attach(gfx::TextSystem& text) override { context.text = &text; }

    void surfaceChanged(const overlay::SurfaceSnapshot&) override { publishRelease(); }

    overlay::ContentStatus build(const overlay::FrameContext& frame, overlay::ContentSink& sink) override {
        host::InputBuffer pending;
        uint32_t captureEpoch;
        bool captured;
        bool opening;
        bool releasing;
        {
            std::lock_guard lock(gate);
            if (stopReason || !ready() || fault || surfaceGeneration != frame.surface->generation) return {};
            renderActive = true;
            captureEpoch = epoch;
            captured = lease;
            releasing = release.pending(epoch);
            opening = std::exchange(openPending, false);
            pending = std::exchange(inbox, {});
        }
        ScopeExit done([this] {
            std::lock_guard lock(gate);
            renderActive = false;
            if (stopReason) wake.notify_all();
        });
        try {
            if (releasing) publishRelease();
            return buildUi(frame, sink, pending, captureEpoch, captured && !releasing, opening);
        } catch (...) {
            sink.clear();
            std::lock_guard lock(gate);
            fault = true;
            return {};
        }
    }

    void detach() noexcept override {
        gui.reset();
        context.text = nullptr;
    }

    bool ready() const noexcept { return state == MOTCHI_RT_STATE_READY || state == MOTCHI_RT_STATE_ACTIVE; }

    void requireRelease() {
        release.request(epoch);
        uiAdmitting = false;
        inbox.cancel();
        openPending = false;
    }

    void requestRelease(uint32_t captureEpoch, uint64_t surfaceId) {
        {
            std::lock_guard lock(gate);
            if (stopReason || !lease || !host::CaptureRelease::eligible(
                captureEpoch, epoch, surfaceId, surfaceGeneration, MOTCHI_RT_CAPTURE_INTENT_RELEASE)) return;
            requireRelease();
        }
        publishRelease();
    }

    void publishRelease() {
        uint32_t captureEpoch;
        {
            std::lock_guard lock(gate);
            if (stopReason || !release.pending(epoch)) return;
            captureEpoch = epoch;
        }
        if (host.capture_intent) host.capture_intent(host.context, captureEpoch, MOTCHI_RT_CAPTURE_INTENT_RELEASE);
    }

    void requestAcquire(uint32_t captureEpoch, uint64_t surfaceId) {
        {
            std::lock_guard lock(gate);
            if (stopReason || release.pending(epoch) || !host::CaptureRelease::eligible(
                captureEpoch, epoch, surfaceId, surfaceGeneration, MOTCHI_RT_CAPTURE_INTENT_ACQUIRE)) return;
        }
        if (host.capture_intent) host.capture_intent(host.context, captureEpoch, MOTCHI_RT_CAPTURE_INTENT_ACQUIRE);
    }

    void resetInteractions() {
        gui->cancelInteractions();
        for (uint32_t code = 1; code < 128; ++code) {
            for (const uint32_t scan : {code, code | 0xe000u}) {
                motchi_rt_input_event event{};
                event.kind = MOTCHI_RT_INPUT_KEY;
                event.code = scan;
                (void)gui->routeInput(event, {}, context.now);
            }
        }
        for (uint32_t button = 1; button <= MOTCHI_RT_MAX_MOUSE_BUTTON; ++button) {
            motchi_rt_input_event event{};
            event.kind = MOTCHI_RT_INPUT_MOUSE_BUTTON;
            event.code = button;
            (void)gui->routeInput(event, {}, context.now);
        }
    }

    void notify(std::string_view title, std::string_view message) {
        using namespace app::client_ids;
        const auto* enabled = static_cast<const app::BoolSetting*>(registry.findSetting(kNotifications, kNotifyEnabled));
        const auto* duration = static_cast<const app::NumberSetting*>(registry.findSetting(kNotifications, kNotifyDuration));
        if (enabled->value()) toasts.push(title, message, context.now, duration->value());
    }

    overlay::ContentStatus buildUi(const overlay::FrameContext& frame, overlay::ContentSink& sink,
                                   const host::InputBuffer& pending, uint32_t captureEpoch, bool captured, bool opening) {
        using namespace app::client_ids;
        context.now = frame.now;
        if (!gui) {
            (void)settings->apply(initialSettings, registry, layout);
            initialSettings = {};
            clipboard.setOwner(renderer->window());
            gui = std::make_unique<clickgui::ClickGui>(context, animator, registry, settings.get(), layout);
            gui->setCloseKey(kClickGuiOpenKey);
            static_cast<app::NumberSetting*>(registry.findSetting(kClickGui, kScale))->setFormatter(
                [this](double value) {
                    char display[64]{};
                    if (effectiveScale + 0.005 < value)
                        std::snprintf(display, sizeof(display), "%.2fx (%.2fx)", value, effectiveScale);
                    else
                        std::snprintf(display, sizeof(display), "%.2fx", value);
                    return std::string(display);
                });
            registry.setListener([this](app::Module* module, app::Setting*) {
                gui->onSettingChanged(module);
                modelChanged = true;
            });
        }
        mailbox->drain();
        const auto number = [this](const char* key) {
            return static_cast<const app::NumberSetting*>(registry.findSetting(kClickGui, key))->value();
        };
        const auto* accent = static_cast<const app::ColorSetting*>(registry.findSetting(kClickGui, kAccent));
        const float userScale = static_cast<float>(number(kScale));
        const float effective = clickgui::ClickGui::finalScale(frame.viewport, frame.dpiScale, userScale);
        effectiveScale = static_cast<double>(effective / frame.dpiScale);
        const bool resize = effective != theme.scale() || frame.viewport != previousViewport;
        theme.configure(accent->value(), effective);
        if (resize) {
            previousViewport = frame.viewport;
            gui->setViewport(frame.viewport.x, frame.viewport.y);
        }
        gui->setBackdropStrength(static_cast<float>(number(kBackdrop) / 100.0));
        animator.setSpeed(static_cast<float>(number(kAnimSpeed)));
        const double limit = number(kFpsLimit);
        if (limit != lastLimit) {
            lastLimit = limit;
            renderer->setFrameRateLimit(limit);
        }
        context.tooltipsEnabled = static_cast<const app::BoolSetting*>(registry.findSetting(kClickGui, kTooltips))->value();

        if (pending.cancelled()) resetInteractions();
        if (captured && !gui->isOpen()) gui->open();
        if (!captured) {
            if (gui->isOpen()) gui->close();
        }
        if (opening && !captured)
            requestAcquire(captureEpoch, frame.surface->generation);
        for (const auto& event : pending.events()) {
            if (!captured) {
                if (event.kind != MOTCHI_RT_INPUT_KEY || event.value != 1) continue;
                const auto* notifyToggles = static_cast<const app::BoolSetting*>(
                    registry.findSetting(kNotifications, kNotifyToggles));
                for (auto* module : registry.handleKey(ui::keyFromSet1(event.code))) {
                    if (notifyToggles->value()) notify(module->name(), module->enabled() ? "Enabled" : "Disabled");
                }
                continue;
            }
            std::optional<Vec2> position;
            if (event.kind == MOTCHI_RT_INPUT_MOUSE_MOVE || event.kind == MOTCHI_RT_INPUT_MOUSE_BUTTON ||
                (event.kind == MOTCHI_RT_INPUT_WHEEL && motchi_rt_unit_interval(event.x) &&
                 motchi_rt_unit_interval(event.y)))
                position = frame.surface->mapNormalized(event.x, event.y);
            (void)gui->routeInput(event, position, frame.now);
            if (gui->takeCloseRequest()) {
                gui->close();
                requestRelease(captureEpoch, frame.surface->generation);
                break;
            }
        }
        if (gui->takeStateDirty() || modelChanged) {
            checkpoint.submit(*settings, app::ConfigStore::snapshot(registry, layout));
            modelChanged = false;
        }
        const auto uiFrame = gui->buildFrame(frame.now);
        double next = drawHud(frame, sink);
        if (uiFrame.fullViewport) sink.requestFullViewport();
        for (const auto* layer : uiFrame.layers) {
            if (layer->visible() && !layer->stale(context))
                sink.add(layer->geometry(), layer->bounds(), layer->offset, layer->opacity, layer->atlasGeneration());
        }
        if (uiFrame.nextFrameAt > 0 && (next == 0 || uiFrame.nextFrameAt < next)) next = uiFrame.nextFrameAt;
        {
            std::lock_guard lock(gate);
            if (stopReason || epoch != captureEpoch || surfaceGeneration != frame.surface->generation) {
                sink.clear();
                return {};
            }
            uiAdmitting = gui->isOpen() && !release.pending(epoch);
            if (release.pending(epoch)) {
                const double retry = frame.now + 0.05;
                if (next == 0 || retry < next) next = retry;
            }
        }
        return {next};
    }

    double drawHud(const overlay::FrameContext& frame, overlay::ContentSink& sink) {
        hud.clear();
        auto& text = *frame.text;
        const uint32_t atlas = text.generation();
        double next = 0;
        if (auto reading = fps->hud(core::Clock::nanoseconds())) {
            const float margin = 8 * frame.dpiScale;
            const float px = 9 * reading->scale * frame.dpiScale;
            const float w = text.measure(gfx::Font::SemiBold, px, reading->text) + 2 * margin;
            const float h = px + margin;
            const bool right = reading->corner == app::HudCorner::TopRight || reading->corner == app::HudCorner::BottomRight;
            const bool bottom = reading->corner == app::HudCorner::BottomLeft || reading->corner == app::HudCorner::BottomRight;
            const RectF rect{right ? frame.viewport.x - w - margin : margin,
                             bottom ? frame.viewport.y - h - margin : margin, w, h};
            if (reading->background) hud.rect(rect, Color::rgb(0x030303, 210), margin / 2);
            text.draw(hud, gfx::Font::SemiBold, px, rect.x + margin,
                      text.centeredBaseline(gfx::Font::SemiBold, px, rect.y, h), reading->text, reading->color);
            sink.add(hud, rect, {}, 1, atlas);
            next = frame.now + 0.25;
        }
        (void)toasts.update(frame.now);
        size_t index = 0;
        for (const auto& toast : toasts.items()) {
            auto& list = toastLists[index++];
            list.clear();
            const float s = theme.scale();
            const auto& metrics = theme.m();
            const float progress = clamp01(static_cast<float>(std::min(
                (frame.now - toast.start) / app::NotificationCenter::kEnterSeconds,
                (toast.start + toast.duration + app::NotificationCenter::kExitSeconds - frame.now) /
                    app::NotificationCenter::kExitSeconds)));
            const RectF rect{frame.viewport.x - (metrics.notificationWidth + 10 * s) * progress,
                frame.viewport.y - static_cast<float>(index) * (metrics.notificationHeight + 6 * s),
                metrics.notificationWidth, metrics.notificationHeight};
            list.rect(rect, theme.pal().panelBg, 5 * s, theme.pal().panelBorder, metrics.border);
            text.draw(list, gfx::Font::SemiBold, metrics.fontModule, rect.x + 8 * s, rect.y + 15 * s,
                      toast.title, theme.pal().textHeader, rect.w - 16 * s);
            text.draw(list, gfx::Font::Regular, metrics.fontSmall, rect.x + 8 * s, rect.y + 30 * s,
                      toast.message, theme.pal().textSecondary, rect.w - 16 * s);
            if (progress > 0) sink.add(list, rect, {}, progress, atlas);
            const double due = toasts.transitioning(frame.now) ? frame.now : toast.start + toast.duration;
            if (next == 0 || due < next) next = due;
        }
        return next;
    }

    const motchi_rt_host_v1& host;
    const uint64_t capabilities;
    const HWND target;
    const config::ScopedRoot dataRoot;
    log::Log diagnostics;
    const DWORD dispatchThread = GetCurrentThreadId();
    uint32_t dispatchDepth = 0;
    std::mutex gate;
    std::condition_variable wake;
    std::chrono::steady_clock::time_point readyDeadline;
    uint32_t state = MOTCHI_RT_STATE_NEW;
    uint32_t stopReason = 0;
    uint64_t stopAt = 0;
    uint64_t generation = 0;
    uint64_t sampleIndex = 0;
    uint64_t surfaceGeneration = 0;
    uint32_t epoch = 0;
    bool usable = false;
    bool lease = false;
    bool openPending = false;
    bool renderActive = false;
    bool fault = false;
    bool uiAdmitting = false;
    bool retirementRequested = false;
    host::InputPairs pairs;
    host::CaptureRelease release;
    host::InputBuffer inbox;
    motchi_rt_status graphicsReady = MOTCHI_RT_PENDING;
    motchi_rt_status configReady = MOTCHI_RT_PENDING;

    std::shared_ptr<app::PersistenceWorker> worker;
    std::shared_ptr<app::Mailbox> mailbox;
    std::unique_ptr<app::ConfigStore> settings;
    app::LoadedConfig initialSettings;
    app::ModuleRegistry registry;
    app::GuiState layout;
    std::unique_ptr<app::FpsDisplay> fps;
    app::NotificationCenter toasts;
    host::Clipboard clipboard;
    ui::Theme theme;
    ui::Animator animator;
    ui::UiContext context;
    std::unique_ptr<clickgui::ClickGui> gui;
    gfx::DrawList hud;
    std::array<gfx::DrawList, app::NotificationCenter::kMaxVisible> toastLists;
    bool modelChanged = false;
    host::SettingsCheckpoint checkpoint;
    double lastLimit = 0;
    double effectiveScale = 1;
    Vec2 previousViewport;
    std::unique_ptr<overlay::Overlay> renderer;
    overlay::PinnedThread supervisor;
};

namespace {
template <auto method, class Arg>
motchi_rt_status MOTCHI_RT_CALL dispatch(motchi_rt_instance* instance, Arg arg) {
    if (!instance) return MOTCHI_RT_E_NULL_ARGUMENT;
    if (GetCurrentThreadId() != instance->dispatchThread) return MOTCHI_RT_E_WRONG_STATE;
    const auto entered = motchi_rt_dispatch_enter(&instance->dispatchDepth);
    if (entered != MOTCHI_RT_OK) return entered;
    ScopeExit leave([instance] { motchi_rt_dispatch_leave(&instance->dispatchDepth); });
    return (instance->*method)(arg);
}

motchi_rt_status MOTCHI_RT_CALL query(const motchi_rt_query_info* info, motchi_rt_query_result* out);
motchi_rt_status MOTCHI_RT_CALL create(const motchi_rt_create_info* info, motchi_rt_instance** out);

motchi_rt_status MOTCHI_RT_CALL requestStop(motchi_rt_instance* instance, uint32_t reason) {
    return instance ? instance->stop(reason) : MOTCHI_RT_E_NULL_ARGUMENT;
}

motchi_rt_status MOTCHI_RT_CALL destroy(motchi_rt_instance* instance) {
    if (!instance) return MOTCHI_RT_E_NULL_ARGUMENT;
    if (GetCurrentThreadId() != instance->dispatchThread) return MOTCHI_RT_E_WRONG_STATE;
    if (instance->dispatchDepth) return MOTCHI_RT_E_REENTRANT;
    if (instance->state != MOTCHI_RT_STATE_STOPPED) return MOTCHI_RT_E_WRONG_STATE;
    delete instance;
    std::lock_guard lock(imageGate);
    imageOccupied = false;
    return MOTCHI_RT_OK;
}

const motchi_rt_api_v1 api{
    {sizeof(motchi_rt_api_v1), MOTCHI_RT_ABI_MAJOR, MOTCHI_RT_ABI_MINOR,
        MOTCHI_RT_RUNTIME_CAP_OWNS_RENDERER | MOTCHI_RT_RUNTIME_CAP_INPUT |
        MOTCHI_RT_RUNTIME_CAP_FRAME_SAMPLES | MOTCHI_RT_RUNTIME_CAP_CAPTURE_INTENT, 0, 0},
    query, create,
    dispatch<&motchi_rt_instance::initialize, const motchi_rt_init_info*>,
    dispatch<&motchi_rt_instance::surface, const motchi_rt_surface_info*>,
    dispatch<&motchi_rt_instance::frame, uint64_t>,
    dispatch<&motchi_rt_instance::input, const motchi_rt_input_batch*>,
    dispatch<&motchi_rt_instance::capture, const motchi_rt_capture_info*>,
    dispatch<&motchi_rt_instance::sample, const motchi_rt_frame_sample*>,
    requestStop, dispatch<&motchi_rt_instance::poll, motchi_rt_stop_status*>, destroy
};

motchi_rt_status MOTCHI_RT_CALL query(const motchi_rt_query_info* info, motchi_rt_query_result* out) {
    auto status = motchi_rt_validate_query_info(info);
    if (status != MOTCHI_RT_OK) return status;
    motchi_rt_negotiated negotiated{};
    status = motchi_rt_negotiate_v1(info->host, &api, &negotiated);
    return status == MOTCHI_RT_OK ? motchi_rt_write_query_result(out, &negotiated) : status;
}

motchi_rt_status MOTCHI_RT_CALL create(const motchi_rt_create_info* info, motchi_rt_instance** out) {
    if (!out) return MOTCHI_RT_E_NULL_ARGUMENT;
    auto status = motchi_rt_validate_create_info(info);
    if (status != MOTCHI_RT_OK) return status;
    motchi_rt_negotiated negotiated{};
    status = motchi_rt_negotiate_v1(info->host, &api, &negotiated);
    if (status != MOTCHI_RT_OK) return status;
    if (info->options.size || !info->data_root.size) return MOTCHI_RT_E_INVALID_ARGUMENT;
    const HWND target = reinterpret_cast<HWND>(info->surface_handle);
    DWORD process = 0;
    if (!GetWindowThreadProcessId(target, &process) || process != GetCurrentProcessId() ||
        GetAncestor(target, GA_ROOT) != target)
        return MOTCHI_RT_E_SURFACE_MISMATCH;
    std::lock_guard lock(imageGate);
    if (imageOccupied) return MOTCHI_RT_E_BUSY;
    try {
        const auto path = utf::toWideStrict({info->data_root.data, info->data_root.size}, MOTCHI_RT_MAX_DATA_ROOT_BYTES);
        if (!path) return MOTCHI_RT_E_INVALID_UTF8;
        auto root = config::ScopedRoot::make(*path);
        if (!root) return MOTCHI_RT_E_INVALID_ARGUMENT;
        auto instance = std::make_unique<motchi_rt_instance>(*info, std::move(*root), negotiated.host_capabilities);
        status = instance->prepare();
        if (status != MOTCHI_RT_OK) return status;
        imageOccupied = true;
        *out = instance.release();
        return MOTCHI_RT_OK;
    } catch (const std::bad_alloc&) {
        return MOTCHI_RT_E_OUT_OF_MEMORY;
    } catch (...) {
        return MOTCHI_RT_E_INTERNAL;
    }
}
}  // namespace

extern "C" const motchi_rt_api_v1* MOTCHI_RT_CALL motchi_runtime_v1_get_api(uint32_t major) {
    return major == 1 ? &api : nullptr;
}
