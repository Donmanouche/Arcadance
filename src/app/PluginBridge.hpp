#pragma once

#include "Runtime.hpp"

#include "midipad/Engine.hpp"
#include "midipad/SpscRing.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

// What the plugin sends to its DAW track: the engine's MIDI, queued by the
// input thread, taken by the audio thread at each block.
class HostMidiSink final : public midipad::MidiSink {
public:
    void send(const midipad::MidiMessage& message) override { queue_.push(message); }  // dropped when full
    std::optional<midipad::MidiMessage> pop() { return queue_.pop(); }

private:
    midipad::SpscRing<midipad::MidiMessage, 4096> queue_;
};

// Between the CLAP plugin (the host's threads) and Arcadance's window, which
// runs on a thread of its own with its runtime.
struct PluginBridge {
    std::shared_ptr<HostMidiSink> output = std::make_shared<HostMidiSink>();
    std::shared_ptr<HostClock> clock = std::make_shared<HostClock>();

    std::atomic<bool> quit{false};      // the plugin goes: the window closes for good
    std::atomic<bool> visible{false};   // the window shown (the host's Show / Hide)
    std::atomic<bool> ready{false};     // the window's thread runs
    std::function<void()> closedByUser;  // the window's close button: hidden, the host told (any thread)

    std::mutex titleMutex;
    std::string title;  // the host's name for this instance (CLAP suggest_title)

    // The plugin's state, as the DAW saves it in its project: the session, as JSON.
    std::mutex stateMutex;
    std::condition_variable stateDone;
    bool stateWanted = false;
    std::optional<std::string> stateSaved;   // the answer to stateWanted
    std::optional<std::string> stateToLoad;  // taken by the window's thread

    // The session as JSON, from the window's thread (nothing if it does not answer in time).
    std::optional<std::string> saveState(std::chrono::milliseconds wait) {
        std::unique_lock lock(stateMutex);
        if (!ready.load())
            return std::nullopt;
        stateWanted = true;
        stateSaved.reset();
        stateDone.wait_for(lock, wait, [this] { return stateSaved.has_value() || !ready.load(); });
        stateWanted = false;
        return std::exchange(stateSaved, std::nullopt);
    }
    void loadState(std::string json) {
        std::lock_guard lock(stateMutex);
        stateToLoad = std::move(json);
    }
};

// Arcadance's window and runtime for the plugin, until bridge->quit (on the calling thread).
int runPluginGui(std::shared_ptr<PluginBridge> bridge);
