// NAMix edit controller — parameters plus the INamFileLoader interface that
// lets GUI-less hosts load .nam models and cabs (.wav impulse responses or
// .nam cab models).

#pragma once

#include "inamfileloader.h"
#include "namids.h"
#include "public.sdk/source/vst/vsteditcontroller.h"

#include <string>

namespace NAMix
{

class NamEditorView;

//------------------------------------------------------------------------
class NamController : public Steinberg::Vst::EditController, public INamFileLoader
{
public:
    static Steinberg::FUnknown *createInstance(void *)
    {
        return (Steinberg::Vst::IEditController *)new NamController();
    }

    Steinberg::tresult PLUGIN_API initialize(Steinberg::FUnknown *context) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setComponentState(Steinberg::IBStream *state) SMTG_OVERRIDE;
    // Overridden to forward Slim changes to the processor as a message: its
    // DSP application (a partial network rebuild) must run on the message
    // thread, not on the RT thread the parameter queue feeds.
    Steinberg::tresult PLUGIN_API
    setParamNormalized(Steinberg::Vst::ParamID tag, Steinberg::Vst::ParamValue value) SMTG_OVERRIDE;
    // Receives the processor's model-capability message and retitles the
    // parameters the loaded capture does not support ("… (n/a)").
    Steinberg::tresult PLUGIN_API notify(Steinberg::Vst::IMessage *message) SMTG_OVERRIDE;

    // Native X11 editor (IPlugView). The live view is tracked through the
    // EditorView attach hooks; setParamNormalized and the model-caps message
    // push updates to it. All run on the host's UI/run-loop thread (host
    // contract), so no locking is needed around mView.
    Steinberg::IPlugView *PLUGIN_API createView(Steinberg::FIDString name) SMTG_OVERRIDE;
    void editorAttached(Steinberg::Vst::EditorView *editor) SMTG_OVERRIDE;
    void editorRemoved(Steinberg::Vst::EditorView *editor) SMTG_OVERRIDE;

    // INamFileLoader
    Steinberg::tresult PLUGIN_API setModelFile(const Steinberg::char8 *path) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API setIrFile(const Steinberg::char8 *path) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getModelFile(Steinberg::char8 *buffer,
                                               Steinberg::int32 bufferSize) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getIrFile(Steinberg::char8 *buffer,
                                            Steinberg::int32 bufferSize) SMTG_OVERRIDE;

    //---Interface---------
    OBJ_METHODS(NamController, EditController)
    DEFINE_INTERFACES
    DEF_INTERFACE(INamFileLoader)
    END_DEFINE_INTERFACES(EditController)
    REFCOUNT_METHODS(EditController)

    // What the loaded capture states about its own levels, for greying the
    // controls it cannot honour. The caps live here rather than in the editor
    // because the caps message arrives only on a load or a clear: a copy held
    // by the view would describe whatever was loaded when that view was built,
    // and an editor closed and reopened over a live capture would start from
    // the defaults. The view asks as it draws, so there is nothing to go stale.
    const ModelCaps &modelCaps() const
    {
        return mCaps;
    }

    // Whether the last load into a slot failed, and which file it was. Held
    // here for the same reason as the caps: a reopened editor must still show
    // it.
    bool loadFailed(bool model, std::string &path) const;
    // The error of a failed load the user asked for, once: the editor shows it
    // and it is gone. Returns false when there is none waiting.
    bool takeLoadError(std::string &title, std::string &text);

    // The editor's draw scale, as its corner resizer last left it. Kept here
    // so an editor closed and reopened comes back at that size, as the
    // original's IGEditorDelegate keeps mLastScale; like the original, it is
    // not saved with the state.
    float editorScale() const
    {
        return mEditorScale;
    }
    void setEditorScale(float scale)
    {
        mEditorScale = scale;
    }

    // The plug-in format the About box names, as the original's GetAPIStr()
    // does: "VST3", "LV2", or "APP" in the standalone.
    const char *apiName() const
    {
        return mApiName;
    }

private:
    void handleLoadResult(Steinberg::Vst::IAttributeList *attrs);
    void updateLatency(bool restart);
    Steinberg::tresult sendPath(const char *messageID, const Steinberg::char8 *path);
    static Steinberg::tresult copyPath(const std::string &src, Steinberg::char8 *buffer,
                                       Steinberg::int32 bufferSize);

    std::string mModelPath;
    std::string mIrPath;
    // Last capabilities reported by the processor.
    ModelCaps mCaps;
    struct LoadStatus {
        bool failed = false;
        std::string failedPath;
    };
    LoadStatus mLoadStatus[2]; // [0] model, [1] cab
    struct LoadError {
        bool pending = false;
        std::string title, text;
    };
    LoadError mLoadError;
    // Latency figures last reported by the processor, and the sum last
    // reported to the host (session-rate samples).
    Steinberg::int32 mModelLatency = 0, mCabLatency = 0, mReportedLatency = 0;
    NamEditorView *mView = nullptr; // live editor, host UI/run-loop thread only
    float mEditorScale = 1.0f;
    const char *mApiName = "VST3";
};

} // namespace NAMix
