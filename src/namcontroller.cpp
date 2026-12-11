// NAMix edit controller implementation.

#include "namcontroller.h"
#include "namids.h"
#include "namview.h"

#include "base/source/fstreamer.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/vst/ivsthostapplication.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "public.sdk/source/vst/utility/stringconvert.h"

#include <algorithm>
#include <cstring>

using namespace Steinberg;

namespace NAMix
{

// The one and only definition of the INamFileLoader interface ID.
DEF_CLASS_IID(INamFileLoader)

//------------------------------------------------------------------------
tresult PLUGIN_API NamController::initialize(FUnknown *context)
{
    tresult result = EditController::initialize(context);
    if (result != kResultOk)
        return result;

#if defined(NAMIX_LV2_UI)
    mApiName = "LV2";
#else
    // NAMix's own standalone names itself; any other host is a DAW.
    if (FUnknownPtr<Vst::IHostApplication> host = FUnknownPtr<Vst::IHostApplication>(context)) {
        Vst::String128 name = {};
        if (host->getName(name) == kResultOk &&
            Vst::StringConvert::convert(name) == kStandaloneHostName)
            mApiName = "APP";
    }
#endif

    parameters.addParameter(STR16("Bypass"), nullptr, 1, 0.0,
                            Vst::ParameterInfo::kCanAutomate | Vst::ParameterInfo::kIsBypass,
                            kBypassId);

    auto *inGain =
        new Vst::RangeParameter(STR16("Input Gain"), kInputGainId, STR16("dB"),
                                ranges::kInputGainMin, ranges::kInputGainMax, ranges::kGainDefault);
    inGain->setPrecision(1);
    parameters.addParameter(inGain);

    auto *outGain =
        new Vst::RangeParameter(STR16("Output Gain"), kOutputGainId, STR16("dB"), ranges::kGainMin,
                                ranges::kGainMax, ranges::kGainDefault);
    outGain->setPrecision(1);
    parameters.addParameter(outGain);

    auto *ngThresh =
        new Vst::RangeParameter(STR16("Noise Gate"), kNoiseGateThresholdId, STR16("dB"),
                                ranges::kNgMin, ranges::kNgMax, ranges::kNgDefault);
    ngThresh->setPrecision(1);
    parameters.addParameter(ngThresh);

    auto *bass = new Vst::RangeParameter(STR16("Bass"), kBassId, nullptr, ranges::kToneMin,
                                         ranges::kToneMax, ranges::kToneDefault);
    bass->setPrecision(1);
    parameters.addParameter(bass);

    auto *middle = new Vst::RangeParameter(STR16("Middle"), kMiddleId, nullptr, ranges::kToneMin,
                                           ranges::kToneMax, ranges::kToneDefault);
    middle->setPrecision(1);
    parameters.addParameter(middle);

    auto *treble = new Vst::RangeParameter(STR16("Treble"), kTrebleId, nullptr, ranges::kToneMin,
                                           ranges::kToneMax, ranges::kToneDefault);
    treble->setPrecision(1);
    parameters.addParameter(treble);

    parameters.addParameter(STR16("Tone Stack"), nullptr, 1, 1.0, Vst::ParameterInfo::kCanAutomate,
                            kToneStackOnId);
    parameters.addParameter(STR16("Noise Gate On"), nullptr, 1, 1.0,
                            Vst::ParameterInfo::kCanAutomate, kNoiseGateOnId);

    auto *outputMode = new Vst::StringListParameter(STR16("Output Mode"), kOutputModeId);
    outputMode->appendString(STR16("Raw"));
    outputMode->appendString(STR16("Normalized"));
    outputMode->appendString(STR16("Calibrated"));
    outputMode->setNormalized(0.5); // default: Normalized
    // ...and say so in the parameter's own info. StringListParameter takes no
    // default in its constructor, so defaultNormalizedValue stays 0 (Raw) while
    // the live value above is Normalized — the two disagree about what "reset
    // this control" means. Harmless under VST3, where nothing much reads it;
    // not harmless under LV2, where a host initialises a control port from
    // lv2:default and namix_ttlgen writes that number straight out of here.
    outputMode->getInfo().defaultNormalizedValue = 0.5;
    parameters.addParameter(outputMode);

    // Slim (0 .. 1, default 0): dynamic size reduction on slimmable (A2)
    // models — a no-op on models that don't support it, matching the
    // original plug-in (whose GUI shows the knob only for slimmable models).
    auto *slim = new Vst::RangeParameter(STR16("Slim"), kSlimId, nullptr, 0.0, 1.0, 0.0);
    slim->setPrecision(2);
    parameters.addParameter(slim);

    // Input calibration (models that state their expected input level only):
    // when on, the input gain is shifted by (level - model input level).
    parameters.addParameter(STR16("Calibrate Input"), nullptr, 1, 0.0,
                            Vst::ParameterInfo::kCanAutomate, kCalibrateInputId);
    auto *calLevel = new Vst::RangeParameter(STR16("Input Calibration Level"),
                                             kInputCalibrationLevelId, STR16("dBu"),
                                             ranges::kCalMin, ranges::kCalMax, ranges::kCalDefault);
    calLevel->setPrecision(1);
    parameters.addParameter(calLevel);

    // Cab on/off (the original's "IRToggle"): bypasses the loaded cab, and
    // with it the cab's latency, tail and WAV level compensation.
    parameters.addParameter(STR16("Cab On"), nullptr, 1, 1.0, Vst::ParameterInfo::kCanAutomate,
                            kCabToggleId);

    // Input/output level meters (processor -> editor via output parameter
    // changes). Hidden and read-only: never automated, never persisted,
    // invisible to generic parameter UIs.
    parameters.addParameter(STR16("Input Meter"), nullptr, 0, 0.0,
                            Vst::ParameterInfo::kIsReadOnly | Vst::ParameterInfo::kIsHidden,
                            kInputMeterId);
    parameters.addParameter(STR16("Output Meter"), nullptr, 0, 0.0,
                            Vst::ParameterInfo::kIsReadOnly | Vst::ParameterInfo::kIsHidden,
                            kOutputMeterId);
    parameters.addParameter(STR16("Output Meter Right"), nullptr, 0, 0.0,
                            Vst::ParameterInfo::kIsReadOnly | Vst::ParameterInfo::kIsHidden,
                            kOutputMeterRightId);

    return kResultOk;
}

//------------------------------------------------------------------------
tresult PLUGIN_API NamController::setComponentState(IBStream *state)
{
    // Mirror of NamProcessor::getState — keep the two in sync.
    if (!state)
        return kResultFalse;
    IBStreamer streamer(state, kLittleEndian);

    int32 version = 0;
    if (!streamer.readInt32(version) || version < 1 || version > 4)
        return kResultFalse;

    const Vst::ParamID ids[10] = {
        kBypassId, kInputGainId, kOutputGainId,  kNoiseGateThresholdId, kBassId,
        kMiddleId, kTrebleId,    kToneStackOnId, kNoiseGateOnId,        kOutputModeId};
    for (Vst::ParamID id : ids) {
        double v = 0;
        if (!streamer.readDouble(v))
            return kResultFalse;
        // Before version 4, input gain was stored over the -40 .. +40 dB range.
        if (id == kInputGainId && version < 4)
            v = ranges::legacyInputGainNorm(v);
        setParamNormalized(id, v);
    }
    if (version >= 2) { // v2 appends Slim
        double v = 0;
        if (!streamer.readDouble(v))
            return kResultFalse;
        // Base-class call on purpose: the processor already applied this
        // value in its own setState, so no kMsgSetSlim round-trip is needed.
        EditController::setParamNormalized(kSlimId, v);
    }
    if (version >= 3) { // v3 appends the input-calibration pair
        double calOn = 0, calLevel = 0;
        if (!streamer.readDouble(calOn) || !streamer.readDouble(calLevel))
            return kResultFalse;
        setParamNormalized(kCalibrateInputId, calOn);
        setParamNormalized(kInputCalibrationLevelId, calLevel);
    }
    double cabOn = 1.0; // v4 appends Cab On; older states had the cab always on
    if (version >= 4 && !streamer.readDouble(cabOn))
        return kResultFalse;
    setParamNormalized(kCabToggleId, cabOn);

    if (char8 *modelPath = streamer.readStr8()) {
        mModelPath = modelPath;
        delete[] modelPath;
    }
    if (char8 *irPath = streamer.readStr8()) {
        mIrPath = irPath;
        delete[] irPath;
    }
    return kResultOk;
}

//------------------------------------------------------------------------
tresult PLUGIN_API NamController::notify(Vst::IMessage *message)
{
    const char *id = message ? message->getMessageID() : nullptr;
    if (id && strcmp(id, kMsgModelCaps) == 0) {
        int64 loaded = 0, slimmable = 0, hasLoud = 0, hasIn = 0, hasOut = 0;
        Vst::IAttributeList *attrs = message->getAttributes();
        attrs->getInt(kCapsLoadedAttr, loaded);
        attrs->getInt(kCapsSlimmableAttr, slimmable);
        attrs->getInt(kCapsLoudnessAttr, hasLoud);
        attrs->getInt(kCapsInLevelAttr, hasIn);
        attrs->getInt(kCapsOutLevelAttr, hasOut);

        mCaps.loaded = loaded != 0;
        mCaps.slimmable = slimmable != 0;
        mCaps.hasLoudness = hasLoud != 0;
        mCaps.hasInputLevel = hasIn != 0;
        mCaps.hasOutputLevel = hasOut != 0;
        double sampleRate = 0.0;
        attrs->getFloat(kCapsSampleRateAttr, sampleRate);
        mCaps.sampleRate = sampleRate;

        // Let the editor repaint the model-gated controls; it reads the new
        // caps back out of modelCaps() as it draws.
        if (mView)
            mView->ModelCapsChanged();
        return kResultOk;
    }
    if (id && strcmp(id, kMsgLatency) == 0) {
        int64 model = 0, cab = 0, restart = 0;
        Vst::IAttributeList *attrs = message->getAttributes();
        attrs->getInt(kLatencyModelAttr, model);
        attrs->getInt(kLatencyCabAttr, cab);
        attrs->getInt(kLatencyRestartAttr, restart);
        mModelLatency = static_cast<int32>(model);
        mCabLatency = static_cast<int32>(cab);
        updateLatency(restart != 0);
        return kResultOk;
    }
    if (id && strcmp(id, kMsgLoadResult) == 0) {
        handleLoadResult(message->getAttributes());
        return kResultOk;
    }
    return EditController::notify(message);
}

//------------------------------------------------------------------------
namespace
{
std::string readString(Vst::IAttributeList *attrs, const char *key)
{
    const void *data = nullptr;
    uint32 size = 0;
    if (attrs->getBinary(key, data, size) != kResultOk || !data)
        return {};
    // Bounded: an attribute is processor output, but the LV2 build carries it
    // through a host, and a path longer than any file system allows is noise.
    return std::string(static_cast<const char *>(data), std::min<uint32>(size, 65536));
}
} // namespace

// What a load did, as the original reports it: a file that failed is shown
// as "(FAILED) name" in its row, and a load the user asked for also says why.
// A failed load the user asked for leaves the previous file in effect; one
// from saved state keeps the saved path, so the "current" path is taken from
// the processor rather than assumed.
void NamController::handleLoadResult(Vst::IAttributeList *attrs)
{
    int64 slot = 0, ok = 0, user = 0;
    attrs->getInt(kLoadSlotAttr, slot);
    attrs->getInt(kLoadOkAttr, ok);
    attrs->getInt(kLoadUserAttr, user);
    if (slot != kLoadSlotModel && slot != kLoadSlotCab)
        return;
    const bool model = slot == kLoadSlotModel;
    const std::string path = readString(attrs, kLoadPathAttr);
    const std::string error = readString(attrs, kLoadErrorAttr);

    (model ? mModelPath : mIrPath) = readString(attrs, kLoadCurrentAttr);
    LoadStatus &status = mLoadStatus[model ? 0 : 1];
    status.failed = ok == 0;
    status.failedPath = ok ? std::string() : path;

    // Only while an editor is open, as the original raises its message box
    // from the editor's own completion handler; a GUI-less load reports
    // through INamFileLoader's return value instead.
    if (!ok && user && mView) {
        if (model) {
            mLoadError.title = "Failed to load model!";
            mLoadError.text = "Failed to load NAM model. Message:\n\n" + error;
        } else {
            mLoadError.title = "Failed to load cab!";
            mLoadError.text = "Failed to load cab file " + path + ":\n" + error;
        }
        mLoadError.pending = true;
    }
    if (mView)
        mView->LoadStatusChanged();
}

bool NamController::loadFailed(bool model, std::string &path) const
{
    const LoadStatus &status = mLoadStatus[model ? 0 : 1];
    if (!status.failed)
        return false;
    path = status.failedPath;
    return true;
}

bool NamController::takeLoadError(std::string &title, std::string &text)
{
    if (!mLoadError.pending)
        return false;
    mLoadError.pending = false;
    title = mLoadError.title;
    text = mLoadError.text;
    return true;
}

//------------------------------------------------------------------------
// Ask the host to re-read getLatencySamples() when the figure the processor
// will report has actually moved. The processor computes the same sum from
// the same inputs: the latencies it sent, and Cab On, which it also receives
// by message so the two agree before the host asks.
void NamController::updateLatency(bool restart)
{
    const bool cabOn = getParamNormalized(kCabToggleId) > 0.5;
    const int32 latency = mModelLatency + (cabOn ? mCabLatency : 0);
    if (latency == mReportedLatency)
        return;
    mReportedLatency = latency;
    if (restart && componentHandler)
        componentHandler->restartComponent(Vst::kLatencyChanged);
}

//------------------------------------------------------------------------
IPlugView *PLUGIN_API NamController::createView(FIDString name)
{
    if (name && strcmp(name, Vst::ViewType::kEditor) == 0)
        return new NamEditorView(this);
    return nullptr;
}

void NamController::editorAttached(Vst::EditorView *editor)
{
    mView = static_cast<NamEditorView *>(editor);
}

void NamController::editorRemoved(Vst::EditorView *editor)
{
    if (mView == static_cast<NamEditorView *>(editor))
        mView = nullptr;
}

//------------------------------------------------------------------------
tresult PLUGIN_API NamController::setParamNormalized(Vst::ParamID tag, Vst::ParamValue value)
{
    tresult result = EditController::setParamNormalized(tag, value);
    if (tag == kCabToggleId && result == kResultOk) {
        IPtr<Vst::IMessage> message = owned(allocateMessage());
        if (message) {
            message->setMessageID(kMsgSetCabOn);
            message->getAttributes()->setFloat(kCabOnAttr, value);
            sendMessage(message);
        }
        updateLatency(true);
    }
    if (tag == kSlimId && result == kResultOk) {
        // Hand the new size to the processor's message thread; the RT
        // parameter queue delivers the same value for state bookkeeping only.
        IPtr<Vst::IMessage> message = owned(allocateMessage());
        if (message) {
            message->setMessageID(kMsgSetSlim);
            message->getAttributes()->setFloat(kSlimAttr, value);
            sendMessage(message);
        }
    }
    // Push every value change into the live editor (metering, automation,
    // generic UI, state load). Same UI thread as the host caller.
    if (mView && result == kResultOk)
        mView->ParamChanged(tag, value);
    return result;
}

//------------------------------------------------------------------------
tresult NamController::sendPath(const char *messageID, const char8 *path)
{
    // Forward the path to the processor over the connection. When no peer is
    // connected (e.g. a host inspecting the controller alone), the local copy
    // is still updated and kResultFalse is returned.
    IPtr<Vst::IMessage> message = owned(allocateMessage());
    if (!message)
        return kResultFalse;
    message->setMessageID(messageID);
    const char *p = path ? path : "";
    message->getAttributes()->setBinary(kMsgPathAttr, p, static_cast<uint32>(strlen(p)));
    return sendMessage(message);
}

//------------------------------------------------------------------------
tresult PLUGIN_API NamController::setModelFile(const char8 *path)
{
    // A new attempt (or a clear) replaces whatever failure was showing. The
    // processor's load result then settles the path and the status.
    mModelPath = path ? path : "";
    mLoadStatus[0] = LoadStatus{};
    return sendPath(kMsgLoadModel, path);
}

tresult PLUGIN_API NamController::setIrFile(const char8 *path)
{
    mIrPath = path ? path : "";
    mLoadStatus[1] = LoadStatus{};
    return sendPath(kMsgLoadIr, path);
}

//------------------------------------------------------------------------
tresult NamController::copyPath(const std::string &src, char8 *buffer, int32 bufferSize)
{
    if (!buffer || bufferSize <= static_cast<int32>(src.size()))
        return kResultFalse;
    memcpy(buffer, src.c_str(), src.size() + 1);
    return kResultOk;
}

tresult PLUGIN_API NamController::getModelFile(char8 *buffer, int32 bufferSize)
{
    return copyPath(mModelPath, buffer, bufferSize);
}

tresult PLUGIN_API NamController::getIrFile(char8 *buffer, int32 bufferSize)
{
    return copyPath(mIrPath, buffer, bufferSize);
}

} // namespace NAMix
