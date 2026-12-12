// NAMix — Neural Amp Modeler for Linux, a raw VST3 plug-in (no framework).
//
// Based on NeuralAmpModelerPlugin by Steven Atkinson (MIT licence); the DSP
// core (NeuralAmpModelerCore, AudioDSPTools) is reused directly. This plug-in
// is written against the VST3 SDK only — no plug-in framework.
//
// The class UIDs and the parameter/message identities below are deliberately
// identical to the Haiku sibling port's: the two are the same plug-in on two
// operating systems, and they write byte-compatible state, so a project saved
// with one opens with the other.

#pragma once

#include "pluginterfaces/base/funknown.h"
#include "pluginterfaces/vst/vsttypes.h"

namespace NAMix
{

// Parameter IDs. Never change these after a release — projects embed them.
enum ParamIDs : Steinberg::Vst::ParamID {
    kBypassId = 100,
    kInputGainId = 101,             // -20 .. +20 dB, default 0
    kOutputGainId = 102,            // -40 .. +40 dB, default 0
    kNoiseGateThresholdId = 103,    // -100 .. 0 dB, default -80
    kBassId = 104,                  // 0 .. 10, default 5
    kMiddleId = 105,                // 0 .. 10, default 5
    kTrebleId = 106,                // 0 .. 10, default 5
    kToneStackOnId = 107,           // toggle, default on
    kNoiseGateOnId = 108,           // toggle, default on
    kOutputModeId = 109,            // Raw / Normalized / Calibrated, default Normalized
    kSlimId = 110,                  // 0 .. 1, default 0 — slimmable (A2) models only
    kCalibrateInputId = 111,        // toggle, default off — models with input level only
    kInputCalibrationLevelId = 112, // -60 .. +60 dBu, default 12
    kCabToggleId = 113,             // toggle, default on — bypasses the loaded cab

    // Hidden, read-only meter parameters (processor -> editor via output
    // parameter changes; never automated, never persisted). Values are the
    // meter position, 0 .. 1, as the original computes it (meterenvelope.h).
    // The output meter has two bars; a mono output drives both with the same
    // value, as the original's stereo meter does.
    kInputMeterId = 200,
    kOutputMeterId = 201,      // output, left (or mono)
    kOutputMeterRightId = 202, // output, right
};

// Plain-value ranges shared by the processor (denormalization) and the
// controller (RangeParameter setup). Keep the two sides in sync via these.
namespace ranges
{
// Output gain. Input gain has the original's narrower range: -20 .. +20 dB.
inline constexpr double kGainMin = -40.0, kGainMax = 40.0, kGainDefault = 0.0;
inline constexpr double kInputGainMin = -20.0, kInputGainMax = 20.0;
// State versions 1-3 stored input gain normalized over the OUTPUT range
// (-40 .. +40 dB). Re-express that dB value over the input range, clamped to
// it, so an old project opens at the same input level wherever it can.
inline double legacyInputGainNorm(double norm)
{
    const double db = kGainMin + norm * (kGainMax - kGainMin);
    const double n = (db - kInputGainMin) / (kInputGainMax - kInputGainMin);
    return n < 0.0 ? 0.0 : (n > 1.0 ? 1.0 : n);
}
inline constexpr double kNgMin = -100.0, kNgMax = 0.0, kNgDefault = -80.0;
inline constexpr double kToneMin = 0.0, kToneMax = 10.0, kToneDefault = 5.0;
// Input calibration level (dBu) — range and default match the original plug-in.
inline constexpr double kCalMin = -60.0, kCalMax = 60.0, kCalDefault = 12.0;
} // namespace ranges

// How many entries kOutputModeId has: Raw, Normalized, Calibrated. Named
// because a stepped parameter's step count is one less than its entry count,
// and the LV2 port table has to state both.
inline constexpr int kOutputModeCount = 3;

// Message IDs for controller -> processor file loading (IConnectionPoint).
// Attribute "path" carries a UTF-8 byte string (setBinary); empty = clear.
// The second slot holds a cab: a .wav impulse response or a .nam model. Its
// message keeps the "IR" name it had when the slot took only WAV files, as the
// original keeps "IRPath" in its saved state.
inline constexpr const char *kMsgLoadModel = "NAMLoadModel";
inline constexpr const char *kMsgLoadIr = "NAMLoadIR";
inline constexpr const char *kMsgPathAttr = "path";

// Slim travels controller -> processor as a message too (attribute "slim",
// setFloat): SetSlimmableSize rebuilds part of the network, which is
// thread-safe but NOT RT-safe, so it must run on the message thread — the
// RT parameter queue only carries the value for state bookkeeping.
inline constexpr const char *kMsgSetSlim = "NAMSetSlim";
inline constexpr const char *kSlimAttr = "slim";

// Model capabilities travel processor -> controller after every model load
// or clear (int attributes, 0/1), so the editor can disable or retitle the
// controls that the current capture does not support.
inline constexpr const char *kMsgModelCaps = "NAMModelCaps";
inline constexpr const char *kCapsLoadedAttr = "modelLoaded";
inline constexpr const char *kCapsSlimmableAttr = "slimmable";
inline constexpr const char *kCapsLoudnessAttr = "hasLoudness";
inline constexpr const char *kCapsInLevelAttr = "hasInputLevel";
inline constexpr const char *kCapsOutLevelAttr = "hasOutputLevel";
inline constexpr const char *kCapsSampleRateAttr = "sampleRate"; // float

// Latency travels processor -> controller whenever it may have changed (a
// load, a clear, a new sample rate), so the controller can ask the host to
// re-read getLatencySamples() when the figure actually moves — including when
// the Cab On parameter switches a cab with latency in or out. Int attributes,
// session-rate samples. "restart" is 0 when the host is already about to
// re-read latency on its own (after setupProcessing), so the controller only
// records the figures.
inline constexpr const char *kMsgLatency = "NAMLatency";
inline constexpr const char *kLatencyModelAttr = "model";
inline constexpr const char *kLatencyCabAttr = "cab";
inline constexpr const char *kLatencyRestartAttr = "restart";

// Cab On travels controller -> processor as a message as well as through the
// parameter queue (attribute "on", setFloat): the controller asks the host to
// re-read latency when the toggle moves it, and the host may do that before
// the next process() call delivers the queued value.
inline constexpr const char *kMsgSetCabOn = "NAMSetCabOn";
inline constexpr const char *kCabOnAttr = "on";

// The outcome of every model or cab load, processor -> controller, so the
// editor can mark a file that failed as the original does ("(FAILED) name")
// and, for a load the user asked for, say why. Attributes: "slot" (int,
// kLoadSlotModel / kLoadSlotCab), "ok" (int 0/1), "user" (int 0/1: 1 for a
// load the editor or INamFileLoader asked for, 0 for one from setState),
// "path" (binary UTF-8: the file attempted), "current" (binary UTF-8: the path
// now in effect, which is what the state will save) and "error" (binary UTF-8,
// empty on success).
inline constexpr const char *kMsgLoadResult = "NAMLoadResult";
inline constexpr const char *kLoadSlotAttr = "slot";
inline constexpr const char *kLoadOkAttr = "ok";
inline constexpr const char *kLoadUserAttr = "user";
inline constexpr const char *kLoadPathAttr = "path";
inline constexpr const char *kLoadCurrentAttr = "current";
inline constexpr const char *kLoadErrorAttr = "error";
inline constexpr int kLoadSlotModel = 0;
inline constexpr int kLoadSlotCab = 1;

// What the caps message carries. The three metadata flags are independent
// predicates over different JSON keys, and each gates a different control:
// "loudness" gates Normalized, "output_level_dbu" gates Calibrated, and
// "input_level_dbu" gates the Calibrate Input toggle. Merging any two of
// them disables a control over metadata it never needed. `loaded` is false
// for the model-cleared path, where the other flags say nothing at all:
// a capture that is not loaded has no metadata to be missing.
struct ModelCaps {
    bool loaded = false;
    bool slimmable = false;
    bool hasLoudness = false;
    bool hasInputLevel = false;
    bool hasOutputLevel = false;
    // The rate the capture was made at, as the settings page reports it.
    double sampleRate = 0.0;
};

// The name NAMix's standalone gives itself as the plug-in's host
// (IHostApplication::getName). The controller looks for it to tell the
// standalone from a DAW, so that the About box names the format as the
// original's standalone does ("APP").
inline constexpr const char *kStandaloneHostName = "NAMix Standalone";

static DECLARE_UID(NamProcessorUID, 0x80781530, 0x12284EB4, 0x89676AE5, 0x52A4FB2B);
static DECLARE_UID(NamControllerUID, 0xFD4220E5, 0xACFD437A, 0x9318389D, 0x1DED6791);

} // namespace NAMix
