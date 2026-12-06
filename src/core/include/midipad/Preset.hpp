#pragma once

#include "midipad/Chords.hpp"
#include "midipad/Controls.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace midipad {

enum class Mode : std::uint8_t {
    Momentary,  // sounds while held
    Toggle,     // press to latch, press again to release
};

enum class ActionType : std::uint8_t {
    None, Note, ControlChange, Chord, Transport, ChannelStep, Freeze, LoopRecord, ProgramChange, Shift, TapTempo,
    SessionScreen,  // opens and closes the session screen
    RecenterTilt,   // the tilt's center: where the controller is held now
    Effect          // a MIDI effect on the notes of the active channel (EffectKind)
};

// The MIDI effects:
// - Retrigger: each note sounding on the active channel when pressed (played
//   live or by a loop) ends and starts again;
// - Delay: each note played live on the active channel while it is on (held,
//   or latched by a Toggle press) echoes, each echo at effectFeedback percent
//   of the velocity of the one before, until it falls under
//   kMinEchoVelocity (kMaxEffectRepeats echoes at most), each transposed by
//   effectTranspose semitones more than the one before; an echo lasts as the
//   note, at most 90% of the time between echoes.
// Both repeat one every kEffectEveryBeats[effectEvery] beats of the tempo; a
// Retrigger effectRepeats times, repeat k at effectVelocity[k] percent of the
// note's velocity (1 to 127).
enum class EffectKind : std::uint8_t { Retrigger, Delay };
inline constexpr int kEffectKinds = 2;
inline constexpr std::array<std::string_view, kEffectKinds> kEffectNames{"retrigger", "delay"};
inline constexpr int kMaxEffectRepeats = 16;
inline constexpr int kMaxEffectVelocity = 200;  // percent
inline constexpr int kMaxEffectTranspose = 12;
inline constexpr int kMinEffectFeedback = 10, kMaxEffectFeedback = 95;  // percent
inline constexpr int kMinEchoVelocity = 5;
inline constexpr int kEffectEveryChoices = 7;
inline constexpr std::array<std::string_view, kEffectEveryChoices> kEffectEveryNames{"1/8", "1/8T", "1/16", "1/16T", "1/32", "1/32T", "1/64"};
inline constexpr std::array<double, kEffectEveryChoices> kEffectEveryBeats{0.5, 1.0 / 3.0, 0.25, 1.0 / 6.0, 0.125, 1.0 / 12.0, 0.0625};
inline constexpr std::array<std::uint8_t, kMaxEffectRepeats> kFullEffectVelocity = [] {
    std::array<std::uint8_t, kMaxEffectRepeats> v{};
    v.fill(100);
    return v;
}();

enum class TransportCommand : std::uint8_t { Start, Stop, Continue };

// Octaves a named chord's root can be placed in (4: C4 = 60, as parseChord).
inline constexpr int kMinChordOctave = 0;
inline constexpr int kMaxChordOctave = 8;
inline constexpr int kDefaultChordOctave = 4;

// What a discrete control (button, D-pad direction, touchpad zone) does.
struct TriggerBinding {
    ActionType type = ActionType::None;
    Mode mode = Mode::Momentary;
    std::uint8_t number = 0;     // note or controller number
    std::uint8_t velocity = 100; // Note, Chord
    std::uint8_t onValue = 127;  // ControlChange
    std::uint8_t offValue = 0;   // ControlChange
    ChordNotes chord;
    std::string chordName;       // empty when the chord was given as raw notes
    std::int8_t chordOctave = kDefaultChordOctave;  // octave of a named chord's root
    std::uint8_t chordRootBelow = 0;  // 1 or 2: the root doubled that many octaves lower
    std::uint8_t chordInversion = 0;  // a named chord's lowest note moved up an octave that many times
    bool chordVoiceLeading = false;   // the inversion nearest to the chord played before on the channel
    bool humanize = true;        // Note, Chord: follows the channel's humanization
    TransportCommand transport = TransportCommand::Start;
    std::int8_t channelStep = 1;
    std::uint8_t freezeAxes = 0; // one bit per Axis
    // ProgramChange: `number` when programStep is 0, else one up (+1) or down
    // (-1) from the last program sent on the channel, wrapping or stopping at
    // the ends; preceded by a Bank Select (CC 0, CC 32) when set.
    std::int8_t programStep = 0;
    bool programWrap = true;
    std::int16_t bankMsb = -1, bankLsb = -1;  // -1: none
    // Effect: see EffectKind.
    EffectKind effect = EffectKind::Retrigger;
    std::uint8_t effectRepeats = 4;  // 1 to kMaxEffectRepeats
    std::uint8_t effectEvery = 2;    // 1/16
    std::array<std::uint8_t, kMaxEffectRepeats> effectVelocity = kFullEffectVelocity;  // percent, per repeat
    std::int8_t effectTranspose = 0;  // Delay
    std::uint8_t effectFeedback = 60;  // Delay, percent
    // Note, `random`: at each press, a note drawn among the degrees ticked
    // (bit 0 the root, bit 6 the 7th) of the tonality (without one, of the
    // major scale of `number`'s pitch class), from `number` up over
    // randomSpan octaves; never the note before when randomNoRepeat; the root
    // and the 5th twice as often when randomWeighted. It lasts as the press.
    bool random = false;
    std::uint8_t randomDegrees = 0b1010101;  // root, 3rd, 5th, 7th
    std::uint8_t randomSpan = 2;             // 1 to 4 octaves
    bool randomNoRepeat = true;
    bool randomWeighted = false;

    bool isSet() const { return type != ActionType::None; }
};

// What a continuous control does:
// - Cc: sends a CC, scaled to [min, max] (min > max reverses it);
// - Program: chooses a Program Change among min..max, sent once the control has
//   stayed on it a moment, never on the way back to rest, and preceded by a
//   Bank Select (CC 0, CC 32) when set;
// - Velocity: raises the velocity of the notes then played, up to 127 at the
//   end of its travel, or lowers it, down to 1 (a trigger only raises it); on
//   the note loop (velocityTarget), each note of the loop the same way, from
//   the velocity it was recorded with, so the accents stay;
// - Transpose: transposes the notes then played, or the note loop's, by up to
//   transposeDown / transposeUp semitones at the ends of its travel (a trigger
//   only up); by degrees of the scale when a tonality is chosen.
// - Aftertouch: sends the channel's aftertouch (channel pressure), scaled to
//   [min, max] as a CC.
// A stick at rest changes nothing; a finger keeps its last value once lifted.
enum class AxisMode : std::uint8_t { Cc, Program, Velocity, Transpose, Aftertouch };
enum class TransposeTarget : std::uint8_t { Notes, Loop };
enum class VelocityTarget : std::uint8_t { Notes, Loop, Both };
inline constexpr int kMaxTranspose = 24;  // semitones each way

struct AxisBinding {
    bool enabled = false;
    std::uint8_t cc = 0;
    std::uint8_t min = 0;
    std::uint8_t max = 127;
    bool invert = false;
    AxisMode mode = AxisMode::Cc;
    std::int16_t bankMsb = -1, bankLsb = -1;  // Program: -1 none
    std::uint8_t transposeDown = 12, transposeUp = 12;
    TransposeTarget transposeTarget = TransposeTarget::Notes;
    VelocityTarget velocityTarget = VelocityTarget::Notes;

    bool sendsCc() const { return mode == AxisMode::Cc; }
    friend bool operator==(const AxisBinding&, const AxisBinding&) = default;
};

// A stick movement recorded by a LoopRecord button and played back in a loop,
// beside the stick, on CCs of its own. Envelope (movement loops only): played
// once from its start each time a note starts on the channel (played live or
// by the note loop), then held on its last value until the next note; with
// `legato`, only a note starting while none sounds starts it again.
enum class LoopPlayback : std::uint8_t { Forward, Reverse, BackAndForth, Envelope };

// A movement loop played in steps: each step holds one value, on one of
// `levels` levels of the CC range. `step` indexes kStepBeats.
// `value`: what a step holds: the value where it starts, the mean of its
// samples, or the highest of them.
enum class StepValue : std::uint8_t { Start, Mean, Peak };
struct StepGrid {
    bool on = false;
    int levels = 8;  // 2 to 128
    int step = 1;    // 1/32, 1/16, 1/8, 1/4, 1/2, 1 bar
    StepValue value = StepValue::Start;
    friend bool operator==(const StepGrid&, const StepGrid&) = default;
};
inline constexpr int kStepChoices = 6;
inline constexpr std::array<const char*, kStepChoices> kStepNames{"1/32", "1/16", "1/8", "1/4", "1/2", "1 bar"};
// A step's length in beats; a bar is 0 here (its beats come from the clock's bar).
inline constexpr std::array<double, kStepChoices> kStepBeats{0.125, 0.25, 0.5, 1.0, 2.0, 0.0};

struct LoopBinding {
    LoopPlayback playback = LoopPlayback::Forward;
    std::uint8_t ccX = 70, ccY = 71;
    std::array<StepGrid, 2> steps{};  // X (L2), Y (R2)
    bool legato = false;              // Envelope: notes tied to one sounding do not start it again
    // On ccX / ccY; else on the CC of the axis it recorded (an axis sending
    // CCs), which the control takes over while it moves. New presets play on
    // the axis' CC, those of 0.2.47 and before on their own.
    bool ownCcs = true;
    // Quantized on playback (the recording kept): each change of the loop moved
    // towards the nearest line of a grid of kStepBeats[quantizeGrid], by
    // quantizeStrength percent (50 to 100).
    bool quantize = false;
    int quantizeGrid = 1;
    int quantizeStrength = 100;
    friend bool operator==(const LoopBinding&, const LoopBinding&) = default;
};

// The CC a movement loop's axis (0: X, 1: Y) plays on, for that axis' binding.
inline int loopCc(const LoopBinding& loop, const AxisBinding& axis, int which) {
    if (!loop.ownCcs && axis.enabled && axis.mode == AxisMode::Cc)
        return axis.cc;
    return which == 0 ? loop.ccX : loop.ccY;
}

// What a loop records: a stick (X, Y), a touchpad finger (X, Y or its pads),
// the triggers' travel (L2 as X, R2 as Y), the tilt (X, Y), the D-pad (its
// directions sending CCs: left-right as X, down-up as Y, each at 0, 1/2 or
// 1), or the notes and chords played by the buttons, the D-pad and the
// triggers as buttons.
enum class LoopSource : std::uint8_t { LeftStick, RightStick, Finger1, Finger2, Triggers, Tilt, Dpad, Notes };
inline constexpr int kLoopSourceCount = 8;
// Their names in presets ("loops") and sessions, by LoopSource.
inline constexpr std::array<std::string_view, kLoopSourceCount> kLoopSourceKeys{"left", "right", "finger1", "finger2", "triggers", "tilt", "dpad", "notes"};

// By default on CC 70/71, 72/73 (sticks), 74/75, 76/77 (fingers), 78/79
// (triggers) and 80/81 (tilt); a note loop sends the notes it recorded, its CCs are unused.
inline constexpr std::array<LoopBinding, kLoopSourceCount> kDefaultLoops{{{LoopPlayback::Forward, 70, 71, {}},
                                                                          {LoopPlayback::Forward, 72, 73, {}},
                                                                          {LoopPlayback::Forward, 74, 75, {}},
                                                                          {LoopPlayback::Forward, 76, 77, {}},
                                                                          {LoopPlayback::Forward, 78, 79, {}},
                                                                          {LoopPlayback::Forward, 80, 81, {}},
                                                                          {LoopPlayback::Forward, 0, 0, {}},
                                                                          {LoopPlayback::Forward, 0, 0, {}}}};

enum class TouchMode : std::uint8_t { Off, Axis, Zones };

struct FingerBinding {
    TouchMode mode = TouchMode::Off;
    AxisBinding x, y;  // TouchMode::Axis; y grows upwards
    std::array<TriggerBinding, kZoneCount> zones;  // TouchMode::Zones
};

// What the buttons, D-pad directions and touchpad pads play while a Shift
// binding is held (or latched); an unset entry plays the normal mapping's.
struct ShiftLayer {
    std::array<TriggerBinding, kButtonCount> buttons;  // D-pad entries unused: see dpad
    std::array<TriggerBinding, kHatDirCount> dpad;
    std::array<std::array<TriggerBinding, kZoneCount>, kFingerCount> zones;
};

// The controller's tilt (its gyroscope and accelerometer): left-right as X,
// back-forward as Y, each an axis like a stick's. Off unless enabled; active
// always, or only while `hold` is held (it then goes on from where it was,
// without a jump). `angle`: the degrees each way that span an axis.
struct TiltBinding {
    bool enabled = false;
    bool whileHeld = true;
    Button hold = Button::LeftShoulder;
    int angle = 45;  // 15 to 90
    AxisBinding x{true, 64, 0, 127, false}, y{true, 65, 0, 127, false};
    friend bool operator==(const TiltBinding&, const TiltBinding&) = default;
};
inline constexpr int kMinTiltAngle = 15, kMaxTiltAngle = 90;

struct Mapping {
    std::array<TriggerBinding, kButtonCount> buttons;  // D-pad entries unused: see dpad
    std::array<TriggerBinding, kHatDirCount> dpad;
    std::array<AxisBinding, kAxisCount> axes;
    std::array<FingerBinding, kFingerCount> fingers;
    std::array<LoopBinding, kLoopSourceCount> loops = kDefaultLoops;  // by LoopSource
    TiltBinding tilt;
    ShiftLayer shift;
};

struct Preset {
    std::string name;
    Mapping base;  // channel 1's mapping, which every channel without its own plays
    // Replaces `base` entirely while that output channel is active (index 0 =
    // MIDI channel 1, which presets load into `base`).
    std::array<std::optional<Mapping>, kChannelCount> channels;
    // A name per channel ("BASS", "PADS"), shown with its number; empty: none.
    std::array<std::string, kChannelCount> channelNames;
    // A colour per channel (0xRRGGBB) for the session and song screens; none:
    // its own.
    std::array<std::optional<std::uint32_t>, kChannelCount> channelColors;
    // The channels whose note loop editor shows every note alike (chromatic,
    // drums), a bit each; the others move notes on the tonality's degrees.
    std::uint16_t chromaticChannels = 0;
    // The channels on which channel 1's Loop record control is a toggle
    // (pressed once to record, again to stop), a bit each; held on the others.
    std::uint16_t loopRecordToggle = 0;

    const Mapping& forChannel(int channel) const {
        if (channel < 0 || channel >= kChannelCount || !channels[static_cast<std::size_t>(channel)])
            return base;
        return *channels[static_cast<std::size_t>(channel)];
    }
};

}  // namespace midipad
