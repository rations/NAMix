// NAMix native editor (IPlugView / kPlatformTypeX11EmbedWindowID).
//
// NamEditorView is the IPlugView the controller returns from createView(). It
// derives from X11PlugView, which owns the embedded X window, the run-loop
// registrations and the double buffer; everything below is the panel itself:
// the original Neural Amp Modeler's editor, control for control.
//
// The original is built from iPlug2 controls (IVKnobControl, IVSlideSwitch-
// Control, IVButtonControl, IVRadioButtonControl, ...) placed by its layout
// function in NeuralAmpModeler.cpp and NeuralAmpModelerControls.h. iPlug2 has
// no Linux graphics backend, so none of that can be linked here; instead each
// control's geometry, drawing and mouse behaviour is reproduced from its
// source, using the same IRECT arithmetic (gfx/irect.h) and the same drawing
// primitives (gfx/canvas.h). The panel is laid out in the original's 600x400
// units and drawn at whatever scale the window has.
//
// The controller pushes value changes in through ParamChanged() and model
// capabilities through ModelCapsChanged(); user edits go out through
// EditController::beginEdit/performEdit/endEdit, which reach the host's
// IComponentHandler. All of it runs on the host's run-loop thread, the same
// thread the controller is called on, so none of it needs locking.

#pragma once

#include "filebrowser.h"
#include "gfx/canvas.h"
#include "gfx/fontstack.h"
#include "gfx/image.h"
#include "gfx/irect.h"
#include "gfx/svg.h"
#include "platform/x11plugview.h"

#include <chrono>
#include <string>
#include <vector>

namespace NAMix
{

class NamController;

//------------------------------------------------------------------------
class NamEditorView : public Steinberg::X11PlugView
{
public:
    explicit NamEditorView(NamController *controller);
    ~NamEditorView() override;

    // The panel's size in layout units: the original's PLUG_WIDTH and
    // PLUG_HEIGHT.
    static constexpr float kWidth = 600.0f;
    static constexpr float kHeight = 400.0f;

    // Called by the controller whenever a parameter value changes
    // (automation, generic UI, state load, metering).
    void ParamChanged(Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value);

    // Called by the controller when the processor reports model capabilities:
    // after every model load and every clear.
    void ModelCapsChanged();

    // Called by the controller after every model or cab load. Repaints the
    // rows (a failed file reads "(FAILED) name") and, for a failed load the
    // user asked for, opens the message box with the reason.
    void LoadStatusChanged();

protected:
    //---from IPlugView---------------
    Steinberg::tresult PLUGIN_API onKeyDown(Steinberg::char16 key, Steinberg::int16 keyCode,
                                            Steinberg::int16 modifiers) SMTG_OVERRIDE;
    // IPlugVST3View::checkSizeConstraint: clips the size into the editor's
    // limits and accepts it, as the original does.
    Steinberg::tresult PLUGIN_API checkSizeConstraint(Steinberg::ViewRect *rect) SMTG_OVERRIDE;

    //---from X11PlugView-------------
    void onAttached() SMTG_OVERRIDE;
    void onRemoved() SMTG_OVERRIDE;
    void onDraw(cairo_t *cr) SMTG_OVERRIDE;
    void onMouseDown(int x, int y, int button, unsigned mods, bool doubleClick) SMTG_OVERRIDE;
    void onMouseUp(int x, int y, int button) SMTG_OVERRIDE;
    void onMouseMove(int x, int y, unsigned mods) SMTG_OVERRIDE;
    void onMouseLeave() SMTG_OVERRIDE;
    void onMouseWheel(int x, int y, int delta, unsigned mods) SMTG_OVERRIDE;
    bool onKeyDownNative(Steinberg::char16 key, Steinberg::int16 keyCode,
                         Steinberg::int16 modifiers) SMTG_OVERRIDE;
    void onTick() SMTG_OVERRIDE;
    void onResized(int width, int height) SMTG_OVERRIDE;
    void onContentScaleChanged(float scale) SMTG_OVERRIDE;

    // The panel's drawing, for a caller that renders it offscreen (the panel
    // renderer and the tests): `scale` device pixels per layout unit.
    void drawPanel(cairo_t *cr, float scale);

private:
    using Clock = std::chrono::steady_clock;

    // Every control of the original's panel, in the order its layout function
    // attaches them. That order is also the order they are drawn in and the
    // reverse of the order the pointer finds them in, exactly as in iPlug2,
    // where a later control lies on top of an earlier one.
    enum Ctl : int {
        kCtlNone = 0,
        kCtlTitle,
        kCtlModelIcon,
        kCtlModelLoad,
        kCtlModelPrev,
        kCtlModelNext,
        kCtlModelName,
        kCtlModelClear,
        kCtlModelGet,
        kCtlSlimIcon,
        kCtlCabSwitch,
        kCtlCabLoad,
        kCtlCabPrev,
        kCtlCabNext,
        kCtlCabName,
        kCtlCabClear,
        kCtlCabGet,
        kCtlNgSwitch,
        kCtlEqSwitch,
        kCtlKnob0, // Input, Threshold, Bass, Middle, Treble, Output
        kCtlKnob5 = kCtlKnob0 + 5,
        kCtlInMeter,
        kCtlOutMeter,
        kCtlGear,
        // The settings page and its children.
        kCtlSettings,
        kCtlSettingsTitle,
        kCtlInputLevel,
        kCtlCalSwitch,
        kCtlOutputMode,
        kCtlModelInfo,
        kCtlAbout,
        // NAMix's own About text, in the original's About box: one control
        // per row, top to bottom.
        kCtlAboutName,
        kCtlAboutCopyright,
        kCtlAboutBasedOn,
        kCtlAboutUrl,
        kCtlAboutVersion,
        kCtlAboutNotices,
        kCtlSettingsClose,
        // The Slim overlay.
        kCtlSlimBackdrop,
        kCtlSlimKnob,
        // Drawn and hit-tested ahead of every control, as iPlug2 does.
        kCtlResizer,
        kCtlCount
    };

    //--- layout ----------------------------------------------------------
    // The rects an IVKnobControl derives from its own (IVectorBase::
    // MakeRects): the label above, the value readout below, the knob between.
    struct KnobRects {
        IRect rect, label, widget, value;
    };
    // An IVSlideSwitchControl's: the label below and the two-position track.
    struct SwitchRects {
        IRect rect, label, widget;
    };
    // A NAMFileBrowserControl's child buttons. The clear and "get" buttons
    // share one rect; the browser shows one or the other.
    struct BrowserRects {
        IRect area, load, prev, next, name, clearOrGet;
    };
    // The About box's rows: one per About control, kCtlAboutName first.
    static constexpr int kAboutRows = 6;
    static constexpr float kAboutLineHeight = 13.0f;
    static_assert(kCtlAboutNotices - kCtlAboutName + 1 == kAboutRows,
                  "one About row per About control");
    struct Layout {
        IRect title, modelIcon, slimIcon, cabSwitch;
        BrowserRects model, cab;
        SwitchRects ng, eq, cal;
        KnobRects knobs[6], slim;
        IRect inMeter, outMeter, gear;
        IRect settingsTitle, inputLevel, outputMode, outputModeLabel, outputButtons[3];
        IRect modelInfo, modelInfoRows[2], about, aboutRows[kAboutRows], settingsClose;
    };
    void computeLayout();
    const IRect &aboutRow(int ctl) const
    {
        return mLayout.aboutRows[ctl - kCtlAboutName];
    }
    KnobRects knobRects(const IRect &r, const char *label, const std::string &value) const;
    SwitchRects switchRects(const IRect &r, const char *label) const;
    static BrowserRects browserRects(const IRect &area);
    IRect measure(const TextStyle &t, const char *str) const;

    //--- drawing ---------------------------------------------------------
    void drawKnob(Canvas &c, int ctl, const KnobRects &k, Steinberg::Vst::ParamID id,
                  const char *label, float blend);
    void drawSwitch(Canvas &c, int ctl, const SwitchRects &s, Steinberg::Vst::ParamID id,
                    const char *label, float blend);
    void drawBrowser(Canvas &c, bool model);
    void drawSquareButton(Canvas &c, int ctl, const IRect &r, const char *svg, float blend);
    void drawMeter(Canvas &c, const IRect &r, float left, float right, bool stereo);
    void drawSettings(Canvas &c);
    void drawUrl(Canvas &c, int ctl, const IRect &r, const char *str);
    void drawTextEntry(Canvas &c);
    void drawTooltip(Canvas &c);
    void drawMessageBox(Canvas &c);

    //--- the pointer -----------------------------------------------------
    // The topmost visible control the pointer is over, as iPlug2's
    // GetMouseControl finds it. `sub` receives which part of it: the radio
    // button of the output mode, or 1 on a knob's value readout.
    int hitTest(float x, float y, int *sub) const;
    bool visible(int ctl) const;
    void setHover(int ctl, int sub);
    void clickControl(int ctl, int sub, float x, float y, bool doubleClick, unsigned mods);
    void releaseControl();
    bool isParamControl(int ctl, Steinberg::Vst::ParamID &id) const;
    void popupContextMenu(Steinberg::Vst::ParamID id, float x, float y);
    void updateCursor();
    const char *tooltipFor(int ctl, std::string &storage) const;

    // A button's 100 ms press (iPlug2's DEFAULT_ANIMATION_DURATION): drawn
    // pressed meanwhile, its action run when it ends.
    void press(int ctl);
    bool pressed(int ctl) const
    {
        return mPressActive[ctl];
    }
    void pressEnded(int ctl);

    //--- interaction -----------------------------------------------------
    void editParam(Steinberg::Vst::ParamID id, double norm);
    void resetParam(Steinberg::Vst::ParamID id);
    void beginKnobDrag(int ctl, Steinberg::Vst::ParamID id, float y);
    void toggleSwitch(int ctl, Steinberg::Vst::ParamID id);
    void cycleFile(bool model, int dir);
    void openBrowser(bool model);
    void clearFile(bool model);
    void openUrl(const char *url);
    void openNotices();
    void showSettings(bool show);
    void showSlim(bool show);
    void showMessage(const std::string &title, const std::string &text);

    //--- typed values (the original's ITextEntryControl) -----------------
    void beginTextEdit(int ctl, Steinberg::Vst::ParamID id, const IRect &r, const TextStyle &t,
                       const std::string &seed);
    void commitTextEdit();
    void cancelTextEdit();
    bool handleTextKey(Steinberg::char16 key, Steinberg::int16 keyCode, Steinberg::int16 modifiers);
    void textEntryMouse(float x, bool drag);
    // The x of the boundary before character i, as the original's text entry
    // finds it: the sum of each character's measured width.
    float textEntryX(size_t i) const;
    void textEntryChanged();
    void replaceSelection(const std::string &with);
    bool textEntryOpen() const
    {
        return mEntryCtl != kCtlNone;
    }

    //--- values ----------------------------------------------------------
    double paramValue(Steinberg::Vst::ParamID id) const;
    double plainValue(Steinberg::Vst::ParamID id) const;
    // IParam::GetDisplayWithLabel and GetDisplay, as the original's knobs
    // print their values.
    std::string displayText(Steinberg::Vst::ParamID id, bool withLabel) const;
    std::string inputLevelText() const;
    bool switchOn(Steinberg::Vst::ParamID id) const
    {
        return paramValue(id) > 0.5;
    }
    bool filePath(bool model, std::string &out) const;
    // The file the row's browser and arrows start from: the one that failed,
    // when the last load did, else the one in effect.
    bool browsePath(bool model, std::string &out) const;
    // What the row's name button says, and its tooltip.
    std::string browserLabel(bool model, bool &loaded, std::string &tooltip) const;
    // The capabilities of the last model loaded while this editor was open,
    // as the original applies them: on a load, and kept through a clear.
    void applyModelCaps();
    float deviceScale() const;
    float blendFor(bool disabled) const
    {
        return disabled ? kGrayedAlpha : 1.0f;
    }

    // The original's GRAYED_ALPHA in its release builds (0.5, set in its
    // macOS xcconfig and Windows property sheets): the IBlend weight
    // IControl::SetDisabled gives a disabled control.
    static constexpr float kGrayedAlpha = 0.5f;

    NamController *mController = nullptr;

    FontStack mFonts;
    ImageCache mImages;
    SvgCache mSvgs;
    bool mResourcesLoaded = false;
    // A 1x1 surface text is measured on outside of a paint.
    cairo_surface_t *mMeasureSurface = nullptr;

    Layout mLayout;
    bool mLayoutValid = false;

    // The corner resizer's draw scale (ICornerResizerControl, EUIResizerMode::
    // Scale), and whether it has rescaled yet: the original's resizer starts
    // one pixel inside its corner and loses that inset at its first rescale.
    float mDrawScale = 1.0f;
    bool mResizerRescaled = false;
    bool mResizing = false;
    float mResizeDownX = 0, mResizeDownY = 0;

    FileBrowser mBrowser;
    bool mBrowserForModel = true;

    // The pointer.
    float mMouseX = -1, mMouseY = -1;
    int mHover = kCtlNone, mHoverSub = -1;
    int mCaptured = kCtlNone; // the control a held button went down on
    bool mPointerInside = false;
    Clock::time_point mHoverSince;
    bool mTooltipShown = false;

    // A knob drag (IKnobControlBase): the value it has reached, unclipped by
    // the steps of the pointer, and the last y it was moved from.
    Steinberg::Vst::ParamID mDragParam = 0;
    float mDragHeight = 1;
    double mDragValue = 0;
    float mDragLastY = 0;

    // Button presses in progress.
    bool mPressActive[kCtlCount] = {};
    Clock::time_point mPressStart[kCtlCount];

    // Slide-switch animations, one per switch: the handle moves between the
    // two positions over 100 ms after a click.
    struct SwitchAnim {
        bool active = false;
        Clock::time_point start;
        IRect from, to;
    };
    SwitchAnim mNgAnim, mEqAnim, mCalAnim;
    SwitchAnim *animFor(int ctl);

    // The output mode's click splash (SplashClickActionFunc).
    bool mSplash = false;
    Clock::time_point mSplashStart;
    float mSplashX = 0, mSplashY = 0;

    // Meter positions as the processor reports them (0 .. 1).
    float mInMeter = 0, mOutMeterL = 0, mOutMeterR = 0;

    bool mSettingsOpen = false;
    bool mSlimOpen = false;
    // IURLControl::mClicked: a link once followed keeps its "clicked" colour.
    // One per About link: the web site and the third party notices.
    bool mUrlClicked[2] = {};

    // What the last model loaded while this editor was open said it supports.
    // The original sets these from the model as it loads, and a cleared slot
    // leaves them as they were; a fresh editor starts with all of them on.
    bool mCalibrationDisabled = false;
    bool mNormalizedUnsupported = false;
    bool mCalibratedUnsupported = false;

    // The text entry: one at a time, over the control it edits.
    int mEntryCtl = kCtlNone;
    Steinberg::Vst::ParamID mEntryParam = 0;
    IRect mEntryRect;
    TextStyle mEntryStyle;
    std::string mEntryText;
    size_t mEntryCursor = 0, mEntrySelStart = 0, mEntrySelEnd = 0;
    std::vector<float> mEntryWidths; // per character, as the original measures them
    std::vector<std::string> mEntryUndo;
    Clock::time_point mEntryBlink;
    bool mEntryCursorShown = true;
    bool mEntryDragging = false;

    // The original's ShowMessageBox(kMB_OK), drawn in the panel: there is no
    // toolkit dialog to call.
    bool mMessageOpen = false;
    std::string mMessageTitle, mMessageText;
};

} // namespace NAMix
