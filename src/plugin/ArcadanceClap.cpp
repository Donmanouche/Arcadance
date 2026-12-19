// Arcadance as a CLAP plugin: its window (floating, its own) and its engine
// in the DAW, the MIDI it plays going to the plugin's track, its clock the
// DAW's (tempo, beat, Play and Stop), its session saved in the DAW's project.

#include "PluginBridge.hpp"

#include <SDL3/SDL.h>
#include <clap/clap.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace {

// One thread for the window, for the whole process: SDL's video belongs to
// the thread that started it. One instance at a time has the window (and the
// engine); the others pass their MIDI through. The thread never ends (the
// plugin is never unloaded either, -z nodelete): a thread ending after the
// graphics drivers ran on it can crash the DAW (Mesa's thread data).
class WindowThread {
public:
    static WindowThread& get() {
        static WindowThread* instance = new WindowThread;  // never destroyed: its thread waits until the process ends
        return *instance;
    }

    bool start(std::shared_ptr<PluginBridge> bridge) {
        std::lock_guard lock(mutex_);
        if (busy_)
            return false;
        if (!started_) {
            std::thread([this] { loop(); }).detach();
            started_ = true;
        }
        job_ = std::move(bridge);
        busy_ = true;
        changed_.notify_all();
        return true;
    }
    // The window of `bridge` closed for good; back when it is.
    void finish(const std::shared_ptr<PluginBridge>& bridge) {
        bridge->quit = true;
        std::unique_lock lock(mutex_);
        changed_.wait(lock, [this] { return !busy_; });
    }

private:
    void loop() {
        std::unique_lock lock(mutex_);
        for (;;) {
            changed_.wait(lock, [this] { return job_ != nullptr; });
            const std::shared_ptr<PluginBridge> job = job_;
            lock.unlock();
            runPluginGui(job);
            lock.lock();
            job_.reset();
            busy_ = false;
            changed_.notify_all();
        }
    }

    std::mutex mutex_;
    std::condition_variable changed_;
    std::shared_ptr<PluginBridge> job_;
    bool busy_ = false, started_ = false;
};

constexpr const char* kFeatures[] = {CLAP_PLUGIN_FEATURE_NOTE_EFFECT, CLAP_PLUGIN_FEATURE_UTILITY, nullptr};

const clap_plugin_descriptor kDescriptor = {
    CLAP_VERSION_INIT,
    "com.donmanouche.arcadance",
    "Arcadance",
    "Donmanouche",
    "https://github.com/Donmanouche/Arcadance",
    "https://github.com/Donmanouche/Arcadance",
    "https://github.com/Donmanouche/Arcadance",
    MIDIPAD_VERSION,
    "A game controller as a MIDI instrument: notes, curves, loops, clips and songs",
    kFeatures,
};

struct Plugin {
    clap_plugin clap{};
    const clap_host* host = nullptr;
    const clap_host_gui* hostGui = nullptr;
    std::shared_ptr<PluginBridge> bridge = std::make_shared<PluginBridge>();
    bool owner = false;  // this instance has the window and the engine
    std::atomic<bool> closedPending{false};
    std::string lastState;  // the state last loaded or saved: kept when the window does not answer

    static Plugin* of(const clap_plugin* p) { return static_cast<Plugin*>(p->plugin_data); }
};

// --- Note ports: MIDI in (passed on), MIDI out (Arcadance's and what came in) ---

std::uint32_t notePortsCount(const clap_plugin_t*, bool) { return 1; }

bool notePortsGet(const clap_plugin_t*, std::uint32_t index, bool isInput, clap_note_port_info_t* info) {
    if (index != 0)
        return false;
    info->id = isInput ? 0 : 1;
    info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
    info->preferred_dialect = CLAP_NOTE_DIALECT_MIDI;
    std::snprintf(info->name, sizeof info->name, "%s", isInput ? "MIDI in" : "Arcadance");
    return true;
}

const clap_plugin_note_ports_t kNotePorts = {notePortsCount, notePortsGet};

// --- GUI: Arcadance's own window, floating ---

bool guiIsApiSupported(const clap_plugin_t*, const char* api, bool isFloating) {
    return isFloating && (std::strcmp(api, CLAP_WINDOW_API_X11) == 0 || std::strcmp(api, CLAP_WINDOW_API_WAYLAND) == 0);
}
bool guiGetPreferredApi(const clap_plugin_t*, const char** api, bool* isFloating) {
    *api = CLAP_WINDOW_API_X11;
    *isFloating = true;
    return true;
}
bool guiCreate(const clap_plugin_t* p, const char* api, bool isFloating) {
    return guiIsApiSupported(p, api, isFloating) && Plugin::of(p)->owner;
}
void guiDestroy(const clap_plugin_t* p) { Plugin::of(p)->bridge->visible = false; }
bool guiSetScale(const clap_plugin_t*, double) { return false; }
bool guiGetSize(const clap_plugin_t*, std::uint32_t*, std::uint32_t*) { return false; }
bool guiCanResize(const clap_plugin_t*) { return false; }
bool guiGetResizeHints(const clap_plugin_t*, clap_gui_resize_hints_t*) { return false; }
bool guiAdjustSize(const clap_plugin_t*, std::uint32_t*, std::uint32_t*) { return false; }
bool guiSetSize(const clap_plugin_t*, std::uint32_t, std::uint32_t) { return false; }
bool guiSetParent(const clap_plugin_t*, const clap_window_t*) { return false; }
bool guiSetTransient(const clap_plugin_t*, const clap_window_t*) { return true; }
void guiSuggestTitle(const clap_plugin_t* p, const char* title) {
    PluginBridge& bridge = *Plugin::of(p)->bridge;
    std::lock_guard lock(bridge.titleMutex);
    bridge.title = title ? title : "";
}
bool guiShow(const clap_plugin_t* p) {
    Plugin::of(p)->bridge->visible = true;
    return true;
}
bool guiHide(const clap_plugin_t* p) {
    Plugin::of(p)->bridge->visible = false;
    return true;
}

const clap_plugin_gui_t kGui = {guiIsApiSupported, guiGetPreferredApi, guiCreate,       guiDestroy, guiSetScale,
                                guiGetSize,        guiCanResize,       guiGetResizeHints, guiAdjustSize, guiSetSize,
                                guiSetParent,      guiSetTransient,    guiSuggestTitle,  guiShow,    guiHide};

// --- State: the session, as JSON, in the DAW's project ---

constexpr char kStateHeader[] = "ARCADANCE-SESSION-1\n";

bool stateSave(const clap_plugin_t* p, const clap_ostream_t* stream) {
    Plugin& self = *Plugin::of(p);
    if (self.owner)
        if (auto json = self.bridge->saveState(std::chrono::milliseconds(3000)))
            self.lastState = std::move(*json);
    const std::string data = kStateHeader + self.lastState;
    std::size_t done = 0;
    while (done < data.size()) {
        const std::int64_t n = stream->write(stream, data.data() + done, data.size() - done);
        if (n <= 0)
            return false;
        done += static_cast<std::size_t>(n);
    }
    return true;
}

bool stateLoad(const clap_plugin_t* p, const clap_istream_t* stream) {
    Plugin& self = *Plugin::of(p);
    std::string data;
    char buffer[8192];
    for (;;) {
        const std::int64_t n = stream->read(stream, buffer, sizeof buffer);
        if (n < 0)
            return false;
        if (n == 0)
            break;
        data.append(buffer, static_cast<std::size_t>(n));
    }
    if (data.rfind(kStateHeader, 0) != 0)
        return false;
    self.lastState = data.substr(sizeof kStateHeader - 1);
    if (!self.lastState.empty() && self.owner)
        self.bridge->loadState(self.lastState);
    return true;
}

const clap_plugin_state_t kState = {stateSave, stateLoad};

// --- The plugin ---

bool pluginInit(const clap_plugin* p) {
    Plugin& self = *Plugin::of(p);
    self.hostGui = static_cast<const clap_host_gui*>(self.host->get_extension(self.host, CLAP_EXT_GUI));
    Plugin* raw = &self;
    self.bridge->closedByUser = [raw] {  // (the window's thread): the host is told on its main thread
        raw->closedPending = true;
        raw->host->request_callback(raw->host);
    };
    self.owner = WindowThread::get().start(self.bridge);
    return true;
}

void pluginDestroy(const clap_plugin* p) {
    Plugin* self = Plugin::of(p);
    if (self->owner)
        WindowThread::get().finish(self->bridge);
    delete self;
}

bool pluginActivate(const clap_plugin*, double, std::uint32_t, std::uint32_t) { return true; }
void pluginDeactivate(const clap_plugin*) {}
bool pluginStartProcessing(const clap_plugin*) { return true; }
void pluginStopProcessing(const clap_plugin*) {}
void pluginReset(const clap_plugin*) {}

clap_process_status pluginProcess(const clap_plugin* p, const clap_process_t* process) {
    Plugin& self = *Plugin::of(p);
    PluginBridge& bridge = *self.bridge;
    // The DAW's tempo, beat and transport, for the engine's clock.
    if (const clap_event_transport_t* t = process->transport) {
        HostClock::State state;
        state.valid = (t->flags & CLAP_TRANSPORT_HAS_TEMPO) && (t->flags & CLAP_TRANSPORT_HAS_BEATS_TIMELINE);
        state.playing = (t->flags & CLAP_TRANSPORT_IS_PLAYING) != 0;
        state.tempo = t->tempo;
        state.beat = static_cast<double>(t->song_pos_beats) / static_cast<double>(CLAP_BEATTIME_FACTOR);
        state.atNs = SDL_GetTicksNS();
        bridge.clock->write(state);
    }
    const clap_output_events_t* out = process->out_events;
    // What Arcadance played since the last block, at its start.
    while (const auto m = bridge.output->pop()) {
        if (m->size == 0 || m->bytes[0] >= 0xF0)  // (MIDI Clock and the like: the DAW keeps its own)
            continue;
        clap_event_midi_t e{};
        e.header.size = sizeof e;
        e.header.time = 0;
        e.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        e.header.type = CLAP_EVENT_MIDI;
        e.port_index = 0;
        e.data[0] = m->bytes[0];
        e.data[1] = m->size > 1 ? m->bytes[1] : 0;
        e.data[2] = m->size > 2 ? m->bytes[2] : 0;
        out->try_push(out, &e.header);
    }
    // What came in on the track: passed on.
    const clap_input_events_t* in = process->in_events;
    const std::uint32_t count = in->size(in);
    for (std::uint32_t i = 0; i < count; ++i) {
        const clap_event_header_t* h = in->get(in, i);
        if (h->space_id != CLAP_CORE_EVENT_SPACE_ID)
            continue;
        switch (h->type) {
        case CLAP_EVENT_NOTE_ON:
        case CLAP_EVENT_NOTE_OFF:
        case CLAP_EVENT_NOTE_CHOKE:
        case CLAP_EVENT_NOTE_EXPRESSION:
        case CLAP_EVENT_MIDI:
        case CLAP_EVENT_MIDI_SYSEX:
        case CLAP_EVENT_MIDI2:
            out->try_push(out, h);
            break;
        default:
            break;
        }
    }
    return CLAP_PROCESS_CONTINUE;
}

const void* pluginGetExtension(const clap_plugin* p, const char* id) {
    if (std::strcmp(id, CLAP_EXT_NOTE_PORTS) == 0)
        return &kNotePorts;
    if (std::strcmp(id, CLAP_EXT_STATE) == 0)
        return &kState;
    if (std::strcmp(id, CLAP_EXT_GUI) == 0)
        return Plugin::of(p)->owner ? &kGui : nullptr;
    return nullptr;
}

void pluginOnMainThread(const clap_plugin* p) {
    Plugin& self = *Plugin::of(p);
    if (self.closedPending.exchange(false) && self.hostGui)
        self.hostGui->closed(self.host, false);
}

const clap_plugin* createPlugin(const clap_plugin_factory*, const clap_host_t* host, const char* id) {
    if (!clap_version_is_compatible(host->clap_version) || std::strcmp(id, kDescriptor.id) != 0)
        return nullptr;
    auto* self = new Plugin;
    self->host = host;
    self->clap.desc = &kDescriptor;
    self->clap.plugin_data = self;
    self->clap.init = pluginInit;
    self->clap.destroy = pluginDestroy;
    self->clap.activate = pluginActivate;
    self->clap.deactivate = pluginDeactivate;
    self->clap.start_processing = pluginStartProcessing;
    self->clap.stop_processing = pluginStopProcessing;
    self->clap.reset = pluginReset;
    self->clap.process = pluginProcess;
    self->clap.get_extension = pluginGetExtension;
    self->clap.on_main_thread = pluginOnMainThread;
    return &self->clap;
}

std::uint32_t factoryCount(const clap_plugin_factory*) { return 1; }
const clap_plugin_descriptor* factoryDescriptor(const clap_plugin_factory*, std::uint32_t index) {
    return index == 0 ? &kDescriptor : nullptr;
}

const clap_plugin_factory kFactory = {factoryCount, factoryDescriptor, createPlugin};

bool entryInit(const char*) { return true; }
void entryDeinit() {}  // (every instance is gone, and its window with it)
const void* entryGetFactory(const char* id) {
    return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &kFactory : nullptr;
}

}  // namespace

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry = {CLAP_VERSION_INIT, entryInit, entryDeinit, entryGetFactory};
