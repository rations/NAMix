// NAMix native editor implementation.
//
// Each section below is one of the original plug-in's controls, carried over
// from its source: the layout from NeuralAmpModeler.cpp (mLayoutFunc), the
// controls from NeuralAmpModelerControls.h, and the iPlug2 base classes they
// build on (IVKnobControl, IVSlideSwitchControl, IVButtonControl,
// IVRadioButtonControl, IURLControl, ITextEntryControl, ICornerResizerControl,
// IVPeakAvgMeterControl). Names in comments are those classes and methods, so
// any line here can be checked against the line it came from.
//
// The original draws through iPlug2's NanoVG backend; Canvas reproduces the
// primitives it uses. What this file cannot reproduce, because iPlug2 does it
// through the operating system, is drawn in the panel instead: the file
// dialog and file menu (FileBrowser), the message box and the tooltips.
//
// Every art load is checked with a fallback, so a missing Resources directory
// degrades rather than crashes.
//
// Threading: everything here runs on the host's run-loop thread (the
// kPlatformTypeX11EmbedWindowID contract); the controller is called on the
// same thread, so value reads/writes and ParamChanged() need no locking.

#include "namview.h"
#include "namcontroller.h"
#include "namids.h"
#include "platform/respath.h"
#include "version.h"

#include "pluginterfaces/base/keycodes.h"
#include "pluginterfaces/vst/ivstcontextmenu.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <locale>
#include <sstream>
#include <string>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>
#include <vector>

using namespace Steinberg;

namespace NAMix
{

namespace fs = std::filesystem;

namespace
{
//--- the original's palette (Colors.h) and colour spec (NeuralAmpModeler.cpp) ---
const Color kBlack(255, 0, 0, 0);
const Color kWhite(255, 255, 255, 255);
const Color kTheme(255, 80, 133, 232);      // PluginColors::NAM_THEMECOLOR (NAM_2)
const Color kThemeFont(255, 242, 242, 242); // PluginColors::NAM_THEMEFONTCOLOR
const Color kBackground(255, 29, 26, 31);   // NAM_1, only if the backdrop art is missing
const Color kMouseOverColor = kThemeFont.withOpacity(0.1f); // PluginColors::MOUSEOVER
// The IVColorSpec every vector control is drawn with.
const Color kPR = kTheme.withOpacity(0.3f); // pressed
const Color kFR = kTheme.withOpacity(0.4f); // frame
const Color kHL = kMouseOverColor;          // highlight
const Color kSH(60, 0, 0, 0);               // DEFAULT_SHCOLOR
const Color kX1 = kTheme;
const Color kX3 = kTheme.withContrast(0.1f);
const Color kTranslucent(10, 0, 0, 0); // COLOR_TRANSLUCENT
// radioButtonStyle: kON (= kPR), kOFF (= kFG), and kX1 for unselected labels.
const Color kRadioOn = kTheme;
const Color kRadioOff = kTheme.withOpacity(0.1f);
const Color kRadioLabel = kTheme.withOpacity(0.6f);
// PluginColors::HELP_TEXT, HELP_TEXT_MO and HELP_TEXT_CLICKED.
const Color kHelpText = kWhite;
const Color kHelpTextMO = kWhite.withOpacity(0.9f);
const Color kHelpTextClicked = kWhite.withOpacity(0.8f);

//--- the original's text styles ---
// style.labelText and style.valueText: DEFAULT_TEXT_SIZE + 3.
TextStyle makeText(float size, const Color &c, Align a, VAlign v, Font f = Font::Body)
{
    TextStyle t;
    t.size = size;
    t.color = c;
    t.align = a;
    t.valign = v;
    t.font = f;
    return t;
}
const TextStyle kLabelText = makeText(17.0f, kThemeFont, Align::Center, VAlign::Middle);
const TextStyle kValueText = makeText(17.0f, kThemeFont, Align::Center, VAlign::Bottom);
// titleStyle: IText(30, COLOR_WHITE, "Michroma-Regular"), drawn with a shadow.
const TextStyle kTitleText = makeText(30.0f, kWhite, Align::Center, VAlign::Middle, Font::Title);
constexpr float kTitleShadowOffset = 2.0f;
// The settings page's IText(DEFAULT_TEXT_SIZE, EAlign::Center, HELP_TEXT) and
// its left-aligned copy.
const TextStyle kHelpCentre = makeText(14.0f, kHelpText, Align::Center, VAlign::Middle);
const TextStyle kHelpLeft = makeText(14.0f, kHelpText, Align::Near, VAlign::Middle);
// NAMix's About rows: its own text is longer than the original's, so it is set
// at 0.9.0's 11 px to fit the original's box width.
const TextStyle kAboutText = makeText(11.0f, kHelpText, Align::Near, VAlign::Middle);

//--- geometry constants from the original ---
constexpr float kKnobHeight = 120.0f;  // NAM_KNOB_HEIGHT
constexpr float kSwitchHeight = 50.0f; // NAM_SWTICH_HEIGHT
// IVKnobControl: the indicator track's thickness, the 270-degree sweep, and
// NAMKnobControl's radii.
constexpr float kTrackSize = 2.0f;
constexpr float kAngle1 = -135.0f, kAngle2 = 135.0f;
constexpr float kWidgetRadiusFrac = 0.73f;
constexpr float kInnerPointerFrac = 0.55f;
// IVectorBase::mValueDisplayFrac.
constexpr float kValueDisplayFrac = 0.66f;
// NAMSwitchControl's style: shadowOffset 1.5, frame 0.5, corner radius 7.
constexpr float kSwitchShadowOffset = 1.5f;
constexpr float kSwitchFrame = 0.5f;
constexpr float kSwitchRadius = 7.0f;
// ICornerResizerControl's size, and IGraphics's draw-scale limits.
constexpr float kResizerSize = 20.0f;
constexpr float kMinDrawScale = 0.5f, kMaxDrawScale = 4.0f;

//--- behaviour constants from the original ---
// DEFAULT_ANIMATION_DURATION: a button's press, a switch's slide, a splash.
constexpr auto kAnimation = std::chrono::milliseconds(100);
// IKnobControlBase: DEFAULT_GEARING, ten times finer with Shift or Ctrl, and
// the wheel's 1% (0.1% fine) per notch.
constexpr double kGearing = 4.0, kFineGearingFactor = 10.0;
constexpr double kWheelStep = 0.01, kFineWheelStep = 0.001;
// ITextEntryControl's cursor: a 1000 ms cycle, shown for the first half.
constexpr auto kBlinkPeriod = std::chrono::milliseconds(1000);
constexpr auto kBlinkOn = std::chrono::milliseconds(500);
// IVSlideSwitchControl's mMaxSplashRadius.
constexpr float kMaxSplashRadius = 50.0f;

// Tooltips are NAMix's own: the original leaves them to the operating system.
constexpr auto kTooltipDelay = std::chrono::milliseconds(500);

// The six main knobs, in the original's enum order, which is their order on
// the panel. Their labels are the original's parameter names (IVKnobControl
// takes GetParam()->GetName() when given no label); NAMix's own parameter
// titles are longer, and are what a host's generic UI shows.
constexpr Vst::ParamID kKnobIds[6] = {kInputGainId, kNoiseGateThresholdId, kBassId, kMiddleId,
                                      kTrebleId,    kOutputGainId};
constexpr const char *kKnobLabels[6] = {"Input", "Threshold", "Bass", "Middle", "Treble", "Output"};
constexpr const char *kOutputModeLabels[3] = {"Raw", "Normalized", "Calibrated"};
constexpr const char *kNotSupported = " [Not supported by model]";

constexpr const char *kGetUrl = "https://www.neuralampmodeler.com/users#comp-marb84o5";
constexpr const char *kNamUrl = "https://www.neuralampmodeler.com";
constexpr const char *kInputLevelTooltip =
    "The analog level, in dBu RMS, that corresponds to digital level of 0 dBFS peak in the "
    "host as its signal enters this plugin.";
constexpr const char *kOutputModeTooltip =
    "How to adjust the level of the output.\nRaw=No adjustment.\nNormalized=Adjust the level "
    "so that all models are about the same loudness.\nCalibrated=Match the input's "
    "digital-analog calibration.";
constexpr const char *kModelDefaultLabel = "Select model...";
constexpr const char *kCabDefaultLabel = "Select cab...";
constexpr const char *kModelExtensions = "nam";
constexpr const char *kCabExtensions = "wav nam";

// The original's GetArchStr().
#if defined(__aarch64__)
constexpr const char *kArch = "arm64";
#elif defined(__x86_64__)
constexpr const char *kArch = "x86-64";
#else
constexpr const char *kArch = "x86-32";
#endif

bool isFine(unsigned mods)
{
    return (mods & (X11PlugView::kPointerShift | X11PlugView::kPointerControl)) != 0;
}

const char *baseName(const std::string &path)
{
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path.c_str() : path.c_str() + slash + 1;
}

// NAMFileNameControl::SetLabelAndTooltipEllipsizing: names longer than 45
// characters keep their first and last 22.
std::string ellipsize(const std::string &name)
{
    if (name.size() <= 45)
        return name;
    return name.substr(0, 22) + "..." + name.substr(name.size() - 22);
}

// CornerButtonArea in NeuralAmpModelerControls.h.
IRect cornerButtonArea(const IRect &r)
{
    return r.padded(-20.0f).fromTRHC(50.0f, 50.0f).centredInside(20.0f, 20.0f);
}

float elapsedFraction(std::chrono::steady_clock::time_point start)
{
    const auto dt = std::chrono::steady_clock::now() - start;
    return std::chrono::duration<float>(dt).count() /
           std::chrono::duration<float>(kAnimation).count();
}
} // namespace

//------------------------------------------------------------------------
// static_cast, not reinterpret_cast: NamController inherits from both
// EditController and INamFileLoader, so converting to the base may need a
// pointer adjustment that only a static_cast performs.
NamEditorView::NamEditorView(NamController *controller)
    : X11PlugView(static_cast<Vst::EditController *>(controller)), mController(controller)
{
    // The draw scale the corner resizer left the last editor at, as the
    // original's IGEditorDelegate restores mLastScale when it reopens. Its
    // Resize() only rescales the resizer when that scale differs from 1.
    if (mController)
        mDrawScale = std::clamp(mController->editorScale(), kMinDrawScale, kMaxDrawScale);
    mResizerRescaled = mDrawScale != 1.0f;
    ViewRect size(0, 0, static_cast<int32>(kWidth * mDrawScale),
                  static_cast<int32>(kHeight * mDrawScale));
    setRect(size);
}

NamEditorView::~NamEditorView()
{
    if (mMeasureSurface)
        cairo_surface_destroy(mMeasureSurface);
}

//------------------------------------------------------------------------
// Art and fonts are loaded here rather than in the constructor: createView()
// must stay harmless in headless hosts, which create and destroy views without
// ever attaching them.
void NamEditorView::onAttached()
{
    if (!mResourcesLoaded) {
        const std::string &res = resourceDir();
        mFonts.load(res);
        mImages.setResourceDir(res);
        mSvgs.setResourceDir(res);
        mResourcesLoaded = true;
    }
    if (!mMeasureSurface) {
        mMeasureSurface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
        if (cairo_surface_status(mMeasureSurface) != CAIRO_STATUS_SUCCESS) {
            cairo_surface_destroy(mMeasureSurface);
            mMeasureSurface = nullptr;
            fprintf(stderr, "NAMix: cannot create the text measuring surface\n");
        }
    }
    mLayoutValid = false;
    // OnUIOpen: the original applies the loaded model's capabilities to a
    // freshly opened editor, and only when a model is loaded.
    if (mController && mController->modelCaps().loaded)
        applyModelCaps();
}

// The window is going: drop an open field without applying it, and hand the
// keyboard back while the window it was given to still exists. A drag cannot
// outlive the editor either, so its edit gesture is closed for the host.
void NamEditorView::onRemoved()
{
    cancelTextEdit();
    if (mDragParam) {
        lockPointer(false);
        if (mController)
            mController->endEdit(mDragParam);
        mDragParam = 0;
    }
    mResizing = false;
    mCaptured = kCtlNone;
}

//------------------------------------------------------------------------
// Values
//------------------------------------------------------------------------
double NamEditorView::paramValue(Vst::ParamID id) const
{
    return mController ? mController->getParamNormalized(id) : 0.0;
}

double NamEditorView::plainValue(Vst::ParamID id) const
{
    if (!mController)
        return 0.0;
    return mController->normalizedParamToPlain(id, mController->getParamNormalized(id));
}

// IParam::GetDisplay / GetDisplayWithLabel for the original's knobs: one
// decimal ("%.1f"), two for Slim, its gains labelled " dB", and an exact zero
// printed without a sign. Formatted in the classic locale, so a host running
// under a locale with a decimal comma still reads "0.0", as the original does.
std::string NamEditorView::displayText(Vst::ParamID id, bool withLabel) const
{
    const double v = plainValue(id);
    const int precision = id == kSlimId ? 2 : 1;
    const bool gain = id == kInputGainId || id == kOutputGainId || id == kNoiseGateThresholdId;
    std::ostringstream ss;
    ss.imbue(std::locale::classic());
    ss.setf(std::ios::fixed);
    ss.precision(precision);
    // "Squash all zeros to positive". A separate branch rather than a
    // conditional expression: under -ffast-math the compiler may treat -0.0
    // and 0.0 as one value and fold the conditional away.
    if (v == 0.0)
        ss << 0.0;
    else
        ss << v;
    if (withLabel && gain)
        ss << " dB";
    return ss.str();
}

// InputLevelControl::ConvertToString: the plain value through a default
// stream (six significant digits), then " dBu".
std::string NamEditorView::inputLevelText() const
{
    std::ostringstream ss;
    ss.imbue(std::locale::classic());
    ss << plainValue(kInputCalibrationLevelId) << " dBu";
    return ss.str();
}

bool NamEditorView::filePath(bool model, std::string &out) const
{
    if (!mController)
        return false;
    char buf[4096] = "";
    const tresult r = model ? mController->getModelFile(buf, sizeof(buf))
                            : mController->getIrFile(buf, sizeof(buf));
    if (r != kResultOk || buf[0] == 0)
        return false;
    out.assign(buf);
    return true;
}

bool NamEditorView::browsePath(bool model, std::string &out) const
{
    if (mController && mController->loadFailed(model, out) && !out.empty())
        return true;
    return filePath(model, out);
}

// NAMFileBrowserControl's states. Loaded: the file's name, ellipsized, with
// the clear button. Empty: the default label, or "(FAILED) " and the name of a
// file that would not load, with the "get" button. The tooltip is the full
// file name, or the label itself.
std::string NamEditorView::browserLabel(bool model, bool &loaded, std::string &tooltip) const
{
    std::string path;
    loaded = false;
    if (mController && mController->loadFailed(model, path)) {
        tooltip = "(FAILED) " + ellipsize(baseName(path));
        return tooltip;
    }
    if (filePath(model, path)) {
        loaded = true;
        tooltip = baseName(path);
        return ellipsize(tooltip);
    }
    tooltip = model ? kModelDefaultLabel : kCabDefaultLabel;
    return tooltip;
}

// _UpdateControlsFromModel: what the loaded capture supports, applied as it
// loads. A clear leaves these as they were, as the original's does.
void NamEditorView::applyModelCaps()
{
    if (!mController)
        return;
    const ModelCaps &caps = mController->modelCaps();
    if (!caps.loaded)
        return;
    mCalibrationDisabled = !caps.hasInputLevel;
    mNormalizedUnsupported = !caps.hasLoudness;
    mCalibratedUnsupported = !caps.hasOutputLevel;
}

float NamEditorView::deviceScale() const
{
    const float sx = static_cast<float>(rect.getWidth()) / kWidth;
    const float sy = static_cast<float>(rect.getHeight()) / kHeight;
    const float s = std::min(sx, sy);
    return s > 0.0f ? s : 1.0f;
}

//------------------------------------------------------------------------
// Layout (mLayoutFunc and each control's MakeRects)
//------------------------------------------------------------------------
IRect NamEditorView::measure(const TextStyle &t, const char *str) const
{
    if (!mMeasureSurface || !str || !*str)
        return IRect();
    cairo_t *cr = cairo_create(mMeasureSurface);
    IRect r;
    {
        Canvas c(cr, &mFonts, kWidth, kHeight, deviceScale());
        r = c.measureText(t, str);
    }
    cairo_destroy(cr);
    return r;
}

// IVectorBase::MakeRects for a knob: the label measured and centred at the
// top, the value measured at the bottom (its readout is wider than its text
// by mValueDisplayFrac on each side), and the knob in what is left. The value
// is measured as it reads when the layout is made, as the original's is.
NamEditorView::KnobRects NamEditorView::knobRects(const IRect &r, const char *label,
                                                  const std::string &value) const
{
    KnobRects k;
    k.rect = r;
    IRect clickable = r;
    const IRect tr = measure(kLabelText, label);
    if (label && *label) {
        k.label = r.fromTop(tr.H()).centredInside(tr.W(), tr.H());
        if (!k.label.empty())
            clickable = r.reducedFromTop(k.label.H());
    }
    const IRect vr = measure(kValueText, value.c_str());
    k.value = clickable.fromBottom(vr.H()).midHPadded(vr.W() * kValueDisplayFrac);
    k.widget = clickable.reducedFromBottom(vr.H()).scaledAboutCentre(1.0f);
    return k;
}

// IVSwitchControl::OnResize -> MakeRects(mRECT, true) for NAMSwitchControl:
// the label at the bottom, and the track at half the size of what is left,
// inside half its 0.5 px frame.
NamEditorView::SwitchRects NamEditorView::switchRects(const IRect &r, const char *label) const
{
    SwitchRects s;
    s.rect = r;
    const IRect tr = measure(kLabelText, label);
    s.label = r.fromBottom(tr.H()).centredInside(tr.W(), tr.H());
    const IRect clickable = r.reducedFromBottom(s.label.H());
    s.widget = clickable.padded(-0.5f * kSwitchFrame).scaledAboutCentre(0.5f);
    return s;
}

// NAMFileBrowserControl::OnAttached: square buttons as tall as the padded row.
NamEditorView::BrowserRects NamEditorView::browserRects(const IRect &area)
{
    BrowserRects b;
    b.area = area;
    IRect padded = area.padded(-6.0f).hPadded(-2.0f);
    const float w = padded.H();
    b.load = padded.reduceFromLeft(w);
    b.clearOrGet = padded.reduceFromRight(w);
    b.prev = padded.reduceFromLeft(w);
    b.next = padded.reduceFromLeft(w);
    b.name = padded;
    return b;
}

void NamEditorView::computeLayout()
{
    Layout &L = mLayout;
    const IRect b(0, 0, kWidth, kHeight);
    const IRect mainArea = b.padded(-20.0f);
    const IRect contentArea = mainArea.padded(-10.0f);
    const float titleHeight = 50.0f;
    L.title = contentArea.fromTop(titleHeight);

    // Knobs: a six-cell grid 25 px below the title, each cell grown by 2.
    const IRect knobsArea = contentArea.fromTop(kKnobHeight)
                                .reducedFromLeft(20.0f)
                                .reducedFromRight(20.0f)
                                .vShifted(titleHeight + 25.0f);
    for (int i = 0; i < 6; ++i)
        L.knobs[i] = knobRects(knobsArea.gridCell(0, i, 1, 6).padded(2.0f), kKnobLabels[i],
                               displayText(kKnobIds[i], true));
    const IRect &ngKnob = L.knobs[1].rect, &midKnob = L.knobs[3].rect;
    L.ng = switchRects(ngKnob.vShifted(ngKnob.H()).subRectVertical(2, 0).reducedFromTop(10.0f),
                       "Noise Gate");
    L.eq = switchRects(midKnob.vShifted(midKnob.H()).subRectVertical(2, 0).reducedFromTop(10.0f),
                       "EQ");

    // Model and cab rows.
    const IRect modelArea =
        contentArea.fromBottom(60.0f).fromTop(30.0f).midHPadded(200.0f).vShifted(-1.0f);
    L.slimIcon = IRect(modelArea.R + 6.0f, modelArea.MH() - 14.0f, modelArea.R + 62.0f,
                       modelArea.MH() + 14.0f);
    L.modelIcon = modelArea.fromLeft(30.0f).translated(-40.0f, 10.0f);
    const IRect cabArea = modelArea.vShifted(38.0f);
    L.cabSwitch = cabArea.fromLeft(30.0f).hShifted(-40.0f).scaledAboutCentre(0.6f);
    L.model = browserRects(modelArea);
    L.cab = browserRects(cabArea);

    // Meters and the gear.
    L.inMeter = contentArea.fromLeft(30.0f).hShifted(-20.0f).midVPadded(100.0f).vShifted(-25.0f);
    L.outMeter = contentArea.fromRight(30.0f).hShifted(20.0f).midVPadded(100.0f).vShifted(-25.0f);
    L.gear = cornerButtonArea(b);

    // NAMSettingsPageControl::OnAttached.
    const float pad = 20.0f;
    L.settingsTitle = b.padded(-(pad + 10.0f)).fromTop(50.0f);
    const float height = kKnobHeight + kSwitchHeight + 10.0f;
    const float width = L.settingsTitle.W();
    const IRect inputOutputArea = L.settingsTitle.fromBottom(height).translated(0.0f, height);
    const IRect inputArea = inputOutputArea.fromLeft(0.5f * width);
    const IRect outputArea = inputOutputArea.fromRight(0.5f * width);
    const float knobWidth = 87.0f; // the original's "HACK based on looking at the main page knobs"
    L.inputLevel = inputArea.fromTop(kKnobHeight).fromBottom(25.0f).midHPadded(0.5f * knobWidth);
    const IRect inputSwitchArea = inputArea.fromBottom(kSwitchHeight).midHPadded(0.5f * knobWidth);
    L.cal = switchRects(inputSwitchArea, "Calibrate Input");
    L.outputMode = outputArea.fromBottom(1.1f * (L.inputLevel.H() + inputSwitchArea.H()));
    // IVTabSwitchControl::OnResize: the label on top, three rows below it.
    const IRect tr = measure(kLabelText, "Output Mode");
    L.outputModeLabel = L.outputMode.fromTop(tr.H()).centredInside(tr.W(), tr.H());
    const IRect radioWidget = L.outputMode.reducedFromTop(L.outputModeLabel.H());
    for (int i = 0; i < 3; ++i)
        L.outputButtons[i] = radioWidget.subRectVertical(3, i);

    const float halfWidth = kWidth / 2.0f - pad;
    const IRect bottomArea = b.padded(-pad).fromBottom(78.0f);
    const float lineHeight = 15.0f;
    L.modelInfo = bottomArea.fromLeft(halfWidth).fromTop(4.0f * lineHeight);
    for (int i = 0; i < 2; ++i)
        L.modelInfoRows[i] = L.modelInfo.subRectVertical(4, i);
    // The original's About box holds its own five rows at lineHeight. NAMix
    // shows its own text there instead, six rows, so they share the whole
    // bottom area (6 x 13 = 78) at kAboutText's smaller size.
    L.about = bottomArea.fromRight(halfWidth).fromTop(kAboutRows * kAboutLineHeight);
    for (int i = 0; i < kAboutRows; ++i)
        L.aboutRows[i] = L.about.subRectVertical(kAboutRows, i);
    L.settingsClose = cornerButtonArea(b);

    // The Slim overlay's knob, centred in the panel.
    L.slim =
        knobRects(b.centredInside(100.0f, kKnobHeight + 24.0f), "Slim", displayText(kSlimId, true));
    mLayoutValid = true;
}

//------------------------------------------------------------------------
// Drawing
//------------------------------------------------------------------------
void NamEditorView::onDraw(cairo_t *cr)
{
    drawPanel(cr, deviceScale());
}

void NamEditorView::drawPanel(cairo_t *cr, float scale)
{
    Canvas c(cr, &mFonts, kWidth, kHeight, scale);
    if (!mLayoutValid)
        computeLayout();
    const Layout &L = mLayout;
    const IRect b(0, 0, kWidth, kHeight);
    // Art is chosen by the screen's scale alone, never by the resizer's draw
    // scale, as the original's IGraphics::LoadBitmap does.
    const float art = contentScale();

    // AttachBackground: the backdrop at its own size, from the top left.
    const Bitmap bg = mImages.bitmap("Background", art);
    if (bg)
        c.drawBitmap(bg, IRect(0, 0, static_cast<float>(bg.w), static_cast<float>(bg.h)));
    else
        c.fillRect(kBackground, b);
    // IBitmapControl(b, linesBitmap): the lines at their own size, centred.
    const Bitmap lines = mImages.bitmap("Lines", art);
    if (lines)
        c.drawBitmap(lines,
                     b.centredInside(static_cast<float>(lines.w), static_cast<float>(lines.h)));

    // IVLabelControl(titleArea, ..., titleStyle). The original's place and
    // style, with this port's own name: it is NAMix, not the original's
    // product name, at the original author's request.
    const char *title = "NAMix";
    c.drawText(kTitleText.withColor(kSH), title,
               L.title.translated(kTitleShadowOffset, kTitleShadowOffset));
    c.drawText(kTitleText, title, L.title);

    mSvgs.draw(c, "ModelIcon", L.modelIcon);
    drawBrowser(c, true);
    if (visible(kCtlSlimIcon))
        drawSquareButton(c, kCtlSlimIcon, L.slimIcon, "SlimmableIcon", 1.0f);
    // ISVGSwitchControl(cabSwitchArea, {cabIconOffSVG, cabIconOnSVG}, kCabToggle).
    mSvgs.draw(c, switchOn(kCabToggleId) ? "IRIconOn" : "IRIconOff", L.cabSwitch);
    drawBrowser(c, false);
    drawSwitch(c, kCtlNgSwitch, L.ng, kNoiseGateOnId, "Noise Gate", 1.0f);
    drawSwitch(c, kCtlEqSwitch, L.eq, kToneStackOnId, "EQ", 1.0f);

    // OnParamChangeUI: the gate's threshold greys with the gate, and the three
    // EQ knobs with the EQ.
    const bool ngOff = !switchOn(kNoiseGateOnId), eqOff = !switchOn(kToneStackOnId);
    for (int i = 0; i < 6; ++i) {
        const bool disabled = (i == 1 && ngOff) || (i >= 2 && i <= 4 && eqOff);
        drawKnob(c, kCtlKnob0 + i, L.knobs[i], kKnobIds[i], kKnobLabels[i], blendFor(disabled));
    }

    drawMeter(c, L.inMeter, mInMeter, mInMeter, false);
    drawMeter(c, L.outMeter, mOutMeterL, mOutMeterR, true);

    // NAMCircleButtonControl: a disc under the pointer, then the gear.
    if (mHover == kCtlGear)
        c.fillEllipse(kMouseOverColor, L.gear);
    mSvgs.draw(c, "Gear", L.gear);

    if (mSettingsOpen)
        drawSettings(c);

    if (mSlimOpen) {
        // NAMSlimOverlayBackdropControl, then the Slim knob.
        c.fillRect(kBlack.withOpacity(0.45f), b);
        drawKnob(c, kCtlSlimKnob, L.slim, kSlimId, "Slim", 1.0f);
    }

    // ICornerResizerControl, drawn over every control.
    {
        const IRect r = mResizerRescaled
                            ? b.fromBRHC(kResizerSize / mDrawScale, kResizerSize / mDrawScale)
                            : b.fromBRHC(kResizerSize, kResizerSize).padded(-1.0f);
        const Color &col = (mResizing || mHover == kCtlResizer) ? kBlack : kTranslucent;
        c.fillTriangle(col, r.L, r.B, r.R, r.T, r.R, r.B);
    }

    if (textEntryOpen())
        drawTextEntry(c);

    // What the original leaves to the operating system, drawn last.
    if (mBrowser.isOpen())
        mBrowser.draw(c);
    if (mMessageOpen)
        drawMessageBox(c);
    drawTooltip(c);
}

//------------------------------------------------------------------------
// NAMKnobControl (IVKnobControl): label, indicator arc, knob art, pointer dot,
// value.
void NamEditorView::drawKnob(Canvas &c, int ctl, const KnobRects &k, Vst::ParamID id,
                             const char *label, float blend)
{
    if (k.label.H() > 0.0f)
        c.drawText(kLabelText, label, k.label, blend);

    const IRect &w = k.widget;
    const float radius = std::min(w.W(), w.H()) / 2.0f - kTrackSize / 2.0f; // GetRadius
    const float widgetRadius = radius * kWidgetRadiusFrac;
    const IRect knobRect = w.centredInside(w.W(), w.W());
    const float cx = knobRect.MW(), cy = knobRect.MH();
    const float angle = kAngle1 + static_cast<float>(paramValue(id)) * (kAngle2 - kAngle1);
    c.drawArc(kX1, cx + 0.5f, cy, widgetRadius, kAngle1, angle, kTrackSize, blend);
    const Bitmap knob = mImages.bitmap("KnobBackground", contentScale());
    if (knob)
        c.drawFittedBitmap(knob, knobRect);
    else
        c.fillEllipse(Color(255, 40, 40, 46), knobRect);

    // RadialPoints: the dot sits at 0.55 of the track's radius.
    const float r = kInnerPointerFrac * widgetRadius;
    const double rad = (static_cast<double>(angle) - 90.0) * M_PI / 180.0;
    const float px = cx + r * static_cast<float>(std::cos(rad));
    const float py = cy + r * static_cast<float>(std::sin(rad));
    const bool over = mHover == ctl;
    c.fillCircleRadial(px, py, 3.0f, over ? kX3 : kX1, 4.0f, blend);
    c.drawCircle(kBlack.withOpacity(0.5f), px, py, 3.0f, 1.0f, blend);

    // DrawValue: a faint box under the pointer, then the value.
    if (over && mHoverSub == 1)
        c.fillRect(kTranslucent, k.value);
    c.drawText(kValueText, displayText(id, true).c_str(), k.value, blend);
}

//------------------------------------------------------------------------
// NAMSwitchControl (IVSlideSwitchControl): the embossed track, the handle art
// at whichever end the switch is at (sliding there over 100 ms after a
// click), and the label below.
void NamEditorView::drawSwitch(Canvas &c, int ctl, const SwitchRects &s, Vst::ParamID id,
                               const char *label, float blend)
{
    const bool on = switchOn(id);
    const int idx = on ? 1 : 0;
    IRect handle = s.widget.subRectHorizontal(2, idx);
    if (const SwitchAnim *a = animFor(ctl)) {
        if (a->active)
            handle = IRect::lerp(a->from, a->to, std::min(elapsedFraction(a->start), 1.0f));
    }
    const Bitmap art = mImages.bitmap("SlideSwitchHandle", contentScale());

    // DrawTrack: GetAdjustedHandleBounds, cut to the handle art's height.
    IRect hb = s.widget.padded(-0.5f * kSwitchFrame);
    hb.B = hb.T + (art ? static_cast<float>(art.h) : 18.0f);
    const IRect centre = hb.padded(-kSwitchShadowOffset);
    const IRect shadow = hb.translated(kSwitchShadowOffset, kSwitchShadowOffset);
    c.fillRoundRect(kPR, hb, kSwitchRadius);
    c.fillRoundRect(kSH, shadow, kSwitchRadius);
    c.fillRoundRect(on ? kX1 : kBlack, centre, kSwitchRadius, blend);
    if (mHover == ctl)
        c.fillRoundRect(kHL, centre, kSwitchRadius, blend);
    c.drawRoundRect(kBlack, hb, kSwitchRadius, kSwitchFrame, blend);

    // DrawHandle: the art at its own size, clipped to the handle's half.
    if (art) {
        const float aw = static_cast<float>(art.w);
        c.drawBitmap(art, idx == 0 ? handle.fromLeft(aw) : handle.fromRight(aw));
    }

    c.drawText(kLabelText, label, s.label, blend);
}

//------------------------------------------------------------------------
// NAMSquareButtonControl: a rounded square under the pointer, then the icon.
void NamEditorView::drawSquareButton(Canvas &c, int ctl, const IRect &r, const char *svg,
                                     float blend)
{
    if (mHover == ctl)
        c.fillRoundRect(kMouseOverColor, r, 2.0f);
    mSvgs.draw(c, svg, r, blend);
}

// NAMFileBrowserControl: its background art, then its children. With the cab
// switched off the cab browser is disabled, which greys its children but not
// its background.
void NamEditorView::drawBrowser(Canvas &c, bool model)
{
    const BrowserRects &r = model ? mLayout.model : mLayout.cab;
    const bool disabled = !model && !switchOn(kCabToggleId);
    const float blend = blendFor(disabled);
    const int base = model ? kCtlModelLoad : kCtlCabLoad;

    const Bitmap fb = mImages.bitmap("FileBackground", contentScale());
    if (fb)
        c.drawFittedBitmap(fb, r.area);
    else
        c.fillRoundRect(Color(255, 20, 22, 27), r.area, 6.0f);

    drawSquareButton(c, base + 0, r.load, "File", blend);
    drawSquareButton(c, base + 1, r.prev, "ArrowLeft", blend);
    drawSquareButton(c, base + 2, r.next, "ArrowRight", blend);

    // NAMFileNameControl (IVButtonControl): pressed for the 100 ms its click
    // animates, else a highlight under the pointer; the label centred.
    const int nameCtl = base + 3;
    bool loaded = false;
    std::string tooltip;
    const std::string label = browserLabel(model, loaded, tooltip);
    const float radius = 0.2f * std::min(r.name.W(), r.name.H()) / 2.0f; // roundness 0.2
    if (pressed(nameCtl))
        c.fillRoundRect(kPR.withContrast(disabled ? -kGrayedAlpha : 0.0f), r.name, radius);
    else if (mHover == nameCtl)
        c.fillRoundRect(kHL, r.name, radius, blend);
    c.drawText(kLabelText, label.c_str(), r.name, blend);

    if (loaded)
        drawSquareButton(c, base + 4, r.clearOrGet, "Cross", blend);
    else
        drawSquareButton(c, base + 5, r.clearOrGet, "Globe", blend);
}

//------------------------------------------------------------------------
// NAMMeterControl (IVPeakAvgMeterControl): the background art, then one track
// per channel -- or one across both when the two read the same, so that
// fractional scaling cannot leave a seam -- each a fill, a grid of black
// lines every 2 px, and a 1 px tick at the top of the fill.
void NamEditorView::drawMeter(Canvas &c, const IRect &r, float left, float right, bool stereo)
{
    const Bitmap mb = mImages.bitmap("MeterBackground", contentScale());
    if (mb)
        c.drawFittedBitmap(mb, r);
    else
        c.fillRect(Color(255, 16, 18, 22), r);

    const IRect widget = r.scaledAboutCentre(0.8f).midHPadded(5.0f).vPadded(10.0f);
    auto track = [&](const IRect &t, float v) {
        v = std::clamp(v, 0.0f, 1.0f);
        const IRect fill = t.fracRectVertical(v);
        if (fill.H() > 2.0f)
            c.fillRect(kX1, fill);
        c.drawGrid(kBlack, IRect(t.L, widget.T, t.R, widget.B), 10.0f, 2.0f);
        c.fillRect(kX3, IRect(fill.L, fill.T, fill.R, fill.T + 1.0f));
    };
    if (!stereo || left == right) {
        track(widget, left);
    } else {
        track(widget.subRectHorizontal(2, 0), left);
        track(widget.subRectHorizontal(2, 1), right);
    }
}

//------------------------------------------------------------------------
// NAMSettingsPageControl and its children, in the order it attaches them.
void NamEditorView::drawSettings(Canvas &c)
{
    const Layout &L = mLayout;
    const IRect b(0, 0, kWidth, kHeight);
    const float art = contentScale();

    const Bitmap bg = mImages.bitmap("Background", art);
    if (bg)
        c.drawBitmap(bg, b.centredInside(static_cast<float>(bg.w), static_cast<float>(bg.h)));
    else
        c.fillRect(kBackground, b);

    c.drawText(kTitleText.withColor(kSH), "SETTINGS",
               L.settingsTitle.translated(kTitleShadowOffset, kTitleShadowOffset));
    c.drawText(kTitleText, "SETTINGS", L.settingsTitle);

    // InputLevelControl: its art, and its text unless it is being edited.
    const float calBlend = blendFor(mCalibrationDisabled);
    const Bitmap ib = mImages.bitmap("InputLevelBackground", art);
    if (ib)
        c.drawFittedBitmap(ib, L.inputLevel);
    if (mEntryCtl != kCtlInputLevel)
        c.drawText(kHelpCentre, inputLevelText().c_str(), L.inputLevel, calBlend);

    drawSwitch(c, kCtlCalSwitch, L.cal, kCalibrateInputId, "Calibrate Input", calBlend);

    // OutputModeControl (IVRadioButtonControl).
    c.drawText(kLabelText, "Output Mode", L.outputModeLabel);
    const int selected = static_cast<int>(std::lround(paramValue(kOutputModeId) * 2.0));
    for (int i = 0; i < 3; ++i) {
        const IRect &r = L.outputButtons[i];
        const IRect dot = r.fromLeft(30.0f).centredInside(10.0f);
        const bool sel = i == selected;
        if (sel) {
            c.fillEllipse(kRadioOn, dot);
            if (mSplash) {
                c.pushClip(dot);
                c.fillCircle(kHL, mSplashX, mSplashY,
                             std::min(elapsedFraction(mSplashStart), 1.0f) * kMaxSplashRadius);
                c.popClip();
            }
        } else {
            c.fillEllipse(kRadioOff, dot);
            if (mHover == kCtlOutputMode && mHoverSub == i)
                c.fillEllipse(kHL, dot);
        }
        c.drawEllipse(kFR, dot, 2.0f);
        std::string label = kOutputModeLabels[i];
        if ((i == 1 && mNormalizedUnsupported) || (i == 2 && mCalibratedUnsupported))
            label += kNotSupported;
        const TextStyle t = kValueText.withAlign(Align::Near)
                                .withVAlign(VAlign::Middle)
                                .withColor(sel ? kRadioOn : kRadioLabel);
        c.drawText(t, label.c_str(), r.fromRight(r.W() - 30.0f));
    }

    // ModelInfoControl: shown only while it has a model to describe.
    if (visible(kCtlModelInfo)) {
        c.drawText(kHelpLeft, "Model information:", L.modelInfoRows[0]);
        std::ostringstream ss;
        ss.imbue(std::locale::classic());
        ss << "Sample rate: " << mController->modelCaps().sampleRate << " Hz";
        c.drawText(kHelpLeft, ss.str().c_str(), L.modelInfoRows[1]);
    }

    // AboutControl.
    // NAMix's About text (not the original's, whose name this port does not
    // use), then the original's version line and third party notices link.
    c.drawText(kAboutText, "NAMix \u2014 Neural Amp Modeler for Linux", aboutRow(kCtlAboutName));
    c.drawText(kAboutText, "\u00a9 2026 rations \u00b7 MIT License", aboutRow(kCtlAboutCopyright));
    c.drawText(kAboutText, "Based on NeuralAmpModelerPlugin by Steven Atkinson",
               aboutRow(kCtlAboutBasedOn));
    drawUrl(c, kCtlAboutUrl, aboutRow(kCtlAboutUrl), "www.neuralampmodeler.com");
    const std::string version = std::string("Version ") + VERSION_STR + " " + kArch + " " +
                                (mController ? mController->apiName() : "VST3");
    c.drawText(kAboutText, version.c_str(), aboutRow(kCtlAboutVersion));
    drawUrl(c, kCtlAboutNotices, aboutRow(kCtlAboutNotices), "Third party notices");

    drawSquareButton(c, kCtlSettingsClose, L.settingsClose, "Cross", 1.0f);
}

// IURLControl: white, lighter under the pointer, dimmer once followed, and
// underlined below its text's line.
void NamEditorView::drawUrl(Canvas &c, int ctl, const IRect &r, const char *str)
{
    const int i = ctl == kCtlAboutUrl ? 0 : 1;
    const Color col = mHover == ctl ? kHelpTextMO : (mUrlClicked[i] ? kHelpTextClicked : kHelpText);
    const TextStyle t = kAboutText.withColor(col);
    const IRect m = c.measureText(t, str);
    const float y = r.MH() + m.B;
    c.drawLine(col, r.L, y, r.L + m.W(), y, 1.0f);
    c.drawText(t, str, r);
}

//------------------------------------------------------------------------
// ITextEntryControl: a white box over the control, its text in black, the
// selection shaded, and a blinking 1 px cursor.
void NamEditorView::drawTextEntry(Canvas &c)
{
    const IRect &r = mEntryRect;
    c.fillRect(kWhite, r);
    const TextStyle t = mEntryStyle.withColor(kBlack);
    const float size = t.size;
    float ymin = 0.0f;
    if (t.valign == VAlign::Middle)
        ymin = r.H() * 0.5f - size * 0.5f;
    else if (t.valign == VAlign::Bottom)
        ymin = r.H() - size;
    const float ymax = ymin + size;

    const size_t s0 = std::min(mEntrySelStart, mEntrySelEnd);
    const size_t s1 = std::max(mEntrySelStart, mEntrySelEnd);
    const bool selection = s0 != s1;
    if (selection) {
        const IRect sel =
            IRect(textEntryX(s0), r.T + ymin, textEntryX(s1), r.T + ymax).vPadded(-size * 0.1f);
        c.fillRect(kBlack, sel, 0.2f);
    }
    c.drawText(t, mEntryText.c_str(), r);
    const auto phase = (Clock::now() - mEntryBlink) % kBlinkPeriod;
    if (!selection && phase < kBlinkOn) {
        const float pos = textEntryX(mEntryCursor);
        const IRect cur = IRect(std::round(pos - 1.0f), r.T + ymin, std::round(pos), r.T + ymax)
                              .vPadded(-size * 0.1f);
        c.fillRect(kBlack, cur);
    }
}

//------------------------------------------------------------------------
// The original's tooltips are the operating system's; these are NAMix's: a
// pale box below the pointer after it has rested on a control for half a
// second, its text wrapped at 300 px.
void NamEditorView::drawTooltip(Canvas &c)
{
    if (mCaptured != kCtlNone || mDragParam || textEntryOpen() || mBrowser.isOpen() ||
        mMessageOpen || !mPointerInside || Clock::now() - mHoverSince < kTooltipDelay)
        return;
    std::string storage;
    const char *tip = tooltipFor(mHover, storage);
    if (!tip || !*tip)
        return;

    const TextStyle t = makeText(13.0f, kBlack, Align::Near, VAlign::Top);
    const float maxW = 300.0f, lineH = 16.0f, pad = 5.0f;
    std::vector<std::string> lines;
    std::istringstream paras(tip);
    std::string para;
    while (std::getline(paras, para)) {
        std::string line;
        std::istringstream words(para);
        std::string word;
        while (words >> word) {
            const std::string trial = line.empty() ? word : line + " " + word;
            if (!line.empty() && c.measureText(t, trial.c_str()).W() > maxW) {
                lines.push_back(line);
                line = word;
            } else {
                line = trial;
            }
        }
        lines.push_back(line);
    }
    float w = 0.0f;
    for (const std::string &l : lines)
        w = std::max(w, c.measureText(t, l.c_str()).W());
    const float h = lineH * static_cast<float>(lines.size());
    float x = mMouseX, y = mMouseY + 20.0f;
    x = std::clamp(x, 2.0f, kWidth - w - 2.0f * pad - 2.0f);
    if (y + h + 2.0f * pad > kHeight - 2.0f)
        y = mMouseY - h - 2.0f * pad - 4.0f;
    const IRect box(x, y, x + w + 2.0f * pad, y + h + 2.0f * pad);
    c.fillRect(Color(255, 250, 250, 240), box);
    c.drawRoundRect(Color(255, 118, 118, 118), box, 0.0f, 1.0f);
    for (size_t i = 0; i < lines.size(); ++i) {
        const float ly = box.T + pad + lineH * static_cast<float>(i);
        c.drawText(t, lines[i].c_str(), IRect(box.L + pad, ly, box.R - pad, ly + lineH));
    }
}

//------------------------------------------------------------------------
// The original's ShowMessageBox(kMB_OK) on a failed load, drawn in the panel:
// title, the message word-wrapped to the box (explicit newlines kept, a word
// too long for a line clipped), and an OK button.
void NamEditorView::drawMessageBox(Canvas &c)
{
    const IRect b(0, 0, kWidth, kHeight);
    c.fillRect(kBlack.withOpacity(0.67f), b);
    const IRect box = b.centredInside(400.0f, 210.0f);
    c.fillRoundRect(Color(255, 22, 19, 24), box, 8.0f);
    c.drawRoundRect(Color(255, 46, 43, 52), box, 8.0f, 1.0f);

    const TextStyle title = makeText(14.0f, kThemeFont, Align::Near, VAlign::Top);
    c.drawText(title, mMessageTitle.c_str(), IRect(box.L + 16, box.T + 14, box.R - 16, box.T + 34));

    const TextStyle body = makeText(12.0f, kThemeFont, Align::Near, VAlign::Top);
    const float maxW = box.W() - 32.0f, lineH = 16.0f;
    const IRect ok = IRect(box.MW() - 40.0f, box.B - 40.0f, box.MW() + 40.0f, box.B - 14.0f);
    float y = box.T + 42.0f;
    auto emit = [&](const std::string &line) {
        if (y + lineH > ok.T - 6.0f)
            return; // out of room: the rest is in the host's log, not here
        c.pushClip(IRect(box.L + 16.0f, y, box.R - 16.0f, y + lineH));
        c.drawText(body, line.c_str(), IRect(box.L + 16.0f, y, box.R - 16.0f, y + lineH));
        c.popClip();
        y += lineH;
    };
    std::istringstream paras(mMessageText);
    std::string para;
    while (std::getline(paras, para)) {
        std::string line;
        size_t pos = 0;
        while (pos < para.size()) {
            size_t sp = para.find(' ', pos);
            if (sp == std::string::npos)
                sp = para.size();
            const std::string word = para.substr(pos, sp - pos);
            const std::string trial = line.empty() ? word : line + " " + word;
            if (!line.empty() && c.measureText(body, trial.c_str()).W() > maxW) {
                emit(line);
                line = word;
            } else {
                line = trial;
            }
            pos = sp + 1;
        }
        emit(line);
    }

    c.fillRoundRect(kTheme, ok, 5.0f);
    c.drawText(makeText(13.0f, kThemeFont, Align::Center, VAlign::Middle), "OK", ok);
}

//------------------------------------------------------------------------
// The pointer
//------------------------------------------------------------------------
bool NamEditorView::visible(int ctl) const
{
    if (ctl >= kCtlSettings && ctl <= kCtlSettingsClose) {
        if (!mSettingsOpen)
            return false;
        // ModelInfoControl::Hide: never shown without a model to describe.
        if (ctl == kCtlModelInfo)
            return mController && mController->modelCaps().loaded;
        return true;
    }
    if (ctl == kCtlSlimBackdrop || ctl == kCtlSlimKnob)
        return mSlimOpen;
    if (ctl == kCtlSlimIcon) // hidden on a clear, and for a model that is not slimmable
        return mController && mController->modelCaps().loaded && mController->modelCaps().slimmable;
    if (ctl == kCtlModelClear || ctl == kCtlModelGet || ctl == kCtlCabClear || ctl == kCtlCabGet) {
        const bool model = ctl == kCtlModelClear || ctl == kCtlModelGet;
        bool loaded = false;
        std::string tip;
        browserLabel(model, loaded, tip);
        return (ctl == kCtlModelClear || ctl == kCtlCabClear) == loaded;
    }
    return ctl > kCtlNone && ctl < kCtlCount;
}

// IGraphics::GetMouseControl: the resizer first, then the controls from the
// last attached to the first, each by its own IsHit.
int NamEditorView::hitTest(float x, float y, int *sub) const
{
    *sub = -1;
    const Layout &L = mLayout;
    const IRect b(0, 0, kWidth, kHeight);
    const IRect resizer = mResizerRescaled
                              ? b.fromBRHC(kResizerSize / mDrawScale, kResizerSize / mDrawScale)
                              : b.fromBRHC(kResizerSize, kResizerSize).padded(-1.0f);
    if (resizer.contains(x, y))
        return kCtlResizer;

    auto knobHit = [&](const KnobRects &k) {
        if (k.value.contains(x, y)) {
            *sub = 1;
            return true;
        }
        if (k.widget.contains(x, y)) {
            *sub = 0;
            return true;
        }
        return false;
    };
    for (int ctl = kCtlCount - 1; ctl > kCtlNone; --ctl) {
        if (ctl == kCtlResizer || !visible(ctl))
            continue;
        bool hit = false;
        switch (ctl) {
            case kCtlSlimKnob:
                hit = knobHit(L.slim);
                break;
            case kCtlSlimBackdrop:
            case kCtlSettings:
                hit = b.contains(x, y);
                break;
            case kCtlSettingsClose:
                hit = L.settingsClose.contains(x, y);
                break;
            case kCtlAboutName:
            case kCtlAboutCopyright:
            case kCtlAboutBasedOn:
            case kCtlAboutUrl:
            case kCtlAboutVersion:
            case kCtlAboutNotices:
                hit = aboutRow(ctl).contains(x, y);
                break;
            case kCtlAbout:
                hit = L.about.contains(x, y);
                break;
            case kCtlModelInfo:
                hit = L.modelInfo.contains(x, y);
                break;
            case kCtlOutputMode:
                for (int i = 0; i < 3 && !hit; ++i) {
                    if (L.outputButtons[i].contains(x, y)) {
                        *sub = i;
                        hit = true;
                    }
                }
                break;
            case kCtlCalSwitch:
                hit = L.cal.widget.contains(x, y);
                break;
            case kCtlInputLevel:
                hit = L.inputLevel.contains(x, y);
                break;
            case kCtlSettingsTitle:
                hit = L.settingsTitle.contains(x, y);
                break;
            case kCtlGear:
                hit = L.gear.contains(x, y);
                break;
            case kCtlOutMeter:
                hit = L.outMeter.contains(x, y);
                break;
            case kCtlInMeter:
                hit = L.inMeter.contains(x, y);
                break;
            case kCtlNgSwitch:
                hit = L.ng.widget.contains(x, y);
                break;
            case kCtlEqSwitch:
                hit = L.eq.widget.contains(x, y);
                break;
            case kCtlCabSwitch:
                hit = L.cabSwitch.contains(x, y);
                break;
            case kCtlSlimIcon:
                hit = L.slimIcon.contains(x, y);
                break;
            case kCtlModelIcon:
                hit = L.modelIcon.contains(x, y);
                break;
            case kCtlTitle:
                hit = L.title.contains(x, y);
                break;
            default:
                if (ctl >= kCtlKnob0 && ctl <= kCtlKnob5) {
                    hit = knobHit(L.knobs[ctl - kCtlKnob0]);
                } else if (ctl >= kCtlModelLoad && ctl <= kCtlModelGet) {
                    const BrowserRects &r = L.model;
                    const IRect rects[6] = {r.load, r.prev,       r.next,
                                            r.name, r.clearOrGet, r.clearOrGet};
                    hit = rects[ctl - kCtlModelLoad].contains(x, y);
                } else if (ctl >= kCtlCabLoad && ctl <= kCtlCabGet) {
                    const BrowserRects &r = L.cab;
                    const IRect rects[6] = {r.load, r.prev,       r.next,
                                            r.name, r.clearOrGet, r.clearOrGet};
                    hit = rects[ctl - kCtlCabLoad].contains(x, y);
                }
                break;
        }
        if (hit)
            return ctl;
    }
    return kCtlNone;
}

void NamEditorView::setHover(int ctl, int sub)
{
    if (ctl == mHover && sub == mHoverSub)
        return;
    if (ctl != mHover)
        mHoverSince = Clock::now();
    mHover = ctl;
    mHoverSub = sub;
    updateCursor();
    invalidate();
}

// The original's cursors: hidden while a knob is dragged, the resize arrow
// over its corner, and a hand over a link.
void NamEditorView::updateCursor()
{
    if (mDragParam)
        setCursor(PointerShape::Hidden);
    else if (mResizing || mHover == kCtlResizer)
        setCursor(PointerShape::SizeNWSE);
    else if (mHover == kCtlAboutUrl || mHover == kCtlAboutNotices)
        setCursor(PointerShape::Hand);
    else
        setCursor(PointerShape::Arrow);
}

const char *NamEditorView::tooltipFor(int ctl, std::string &storage) const
{
    switch (ctl) {
        case kCtlModelGet:
            return "Get NAM Models";
        case kCtlCabGet:
            return "Get cabs";
        case kCtlModelName:
        case kCtlCabName: {
            bool loaded = false;
            browserLabel(ctl == kCtlModelName, loaded, storage);
            return storage.c_str();
        }
        case kCtlInputLevel:
            return kInputLevelTooltip;
        case kCtlOutputMode:
            return kOutputModeTooltip;
        default:
            return nullptr;
    }
}

bool NamEditorView::isParamControl(int ctl, Vst::ParamID &id) const
{
    if (ctl >= kCtlKnob0 && ctl <= kCtlKnob5) {
        id = kKnobIds[ctl - kCtlKnob0];
        return true;
    }
    switch (ctl) {
        case kCtlSlimKnob:
            id = kSlimId;
            return true;
        case kCtlNgSwitch:
            id = kNoiseGateOnId;
            return true;
        case kCtlEqSwitch:
            id = kToneStackOnId;
            return true;
        case kCtlCabSwitch:
            id = kCabToggleId;
            return true;
        case kCtlCalSwitch:
            id = kCalibrateInputId;
            return true;
        case kCtlInputLevel:
            id = kInputCalibrationLevelId;
            return true;
        case kCtlOutputMode:
            id = kOutputModeId;
            return true;
        default:
            return false;
    }
}

// IGraphics::PopupHostContextMenuForParam: a right click on a parameter's
// control asks the host for its menu (automation, MIDI learn, ...). The
// original adds no items of its own.
void NamEditorView::popupContextMenu(Vst::ParamID id, float x, float y)
{
    if (!mController)
        return;
    FUnknownPtr<Vst::IComponentHandler3> handler(mController->getComponentHandler());
    if (!handler)
        return;
    Vst::ParamID param = id;
    Vst::IContextMenu *menu = handler->createContextMenu(this, &param);
    if (!menu)
        return;
    const float s = deviceScale();
    menu->popup(static_cast<UCoord>(x * s), static_cast<UCoord>(y * s));
    menu->release();
}

//------------------------------------------------------------------------
void NamEditorView::onMouseMove(int x, int y, unsigned mods)
{
    const float s = deviceScale();
    const float fx = static_cast<float>(x) / s, fy = static_cast<float>(y) / s;
    const bool moved = fx != mMouseX || fy != mMouseY;
    mMouseX = fx;
    mMouseY = fy;
    mPointerInside = true;

    // IGraphics::OnDragResize: the scale that puts the corner under the
    // pointer, from where the drag began.
    if (mResizing) {
        const float cs = contentScale() > 0.0f ? contentScale() : 1.0f;
        const float sx = static_cast<float>(x) / cs / mResizeDownX;
        const float sy = static_cast<float>(y) / cs / mResizeDownY;
        const float scale = std::clamp(std::min(sx, sy), kMinDrawScale, kMaxDrawScale);
        if (scale != mDrawScale) {
            const float previous = mDrawScale;
            mDrawScale = scale;
            mResizerRescaled = true;
            const int w = static_cast<int>(kWidth * scale * cs);
            const int h = static_cast<int>(kHeight * scale * cs);
            if (requestResize(w, h)) {
                if (mController)
                    mController->setEditorScale(scale);
            } else {
                mDrawScale = previous;
            }
            invalidate();
        }
        return;
    }
    if (mEntryDragging) {
        textEntryMouse(fx, true);
        return;
    }
    // IKnobControlBase::OnMouseDrag: the travel over the drag bounds' height,
    // geared, and clipped as it goes.
    if (mDragParam) {
        const double gearing = isFine(mods) ? kGearing * kFineGearingFactor : kGearing;
        mDragValue += static_cast<double>(mDragLastY - fy) / mDragHeight / gearing;
        mDragValue = std::clamp(mDragValue, 0.0, 1.0);
        mDragLastY = fy;
        if (mController) {
            mController->setParamNormalized(mDragParam, mDragValue);
            mController->performEdit(mDragParam, mDragValue);
        }
        invalidate();
        return;
    }
    // A button held on a control keeps the pointer: nothing else hovers.
    if (mCaptured != kCtlNone)
        return;
    if (mBrowser.isOpen() || mMessageOpen) {
        setHover(kCtlNone, -1);
        return;
    }
    int sub = -1;
    const int ctl = hitTest(fx, fy, &sub);
    // Moving restarts a tooltip's wait, as resting is what shows one.
    if (moved && ctl == mHover)
        mHoverSince = Clock::now();
    setHover(ctl, sub);
}

void NamEditorView::onMouseLeave()
{
    mPointerInside = false;
    if (mCaptured == kCtlNone && !mDragParam && !mResizing)
        setHover(kCtlNone, -1);
    invalidate();
}

//------------------------------------------------------------------------
void NamEditorView::onMouseDown(int x, int y, int button, unsigned mods, bool doubleClick)
{
    // Left and right only: the original has no use for the middle button.
    if (button != 1 && button != 3)
        return;
    const float s = deviceScale();
    const float fx = static_cast<float>(x) / s, fy = static_cast<float>(y) / s;
    mMouseX = fx;
    mMouseY = fy;
    mHoverSince = Clock::now(); // a click hides the tooltip until the pointer rests again

    // The message box is modal, as the original's is: its OK button closes
    // it, and nothing behind it takes the click.
    if (mMessageOpen) {
        const IRect box = IRect(0, 0, kWidth, kHeight).centredInside(400.0f, 210.0f);
        const IRect ok(box.MW() - 40.0f, box.B - 40.0f, box.MW() + 40.0f, box.B - 14.0f);
        if (button == 1 && ok.contains(fx, fy)) {
            mMessageOpen = false;
            invalidate();
        }
        return;
    }
    // So is the file browser, as the original's file dialog and menu are.
    if (mBrowser.isOpen()) {
        if (button != 1)
            return;
        const FileBrowser::Result r = mBrowser.handleClick(fx, fy);
        if (r == FileBrowser::Result::Chosen && mController) {
            if (mBrowserForModel)
                mController->setModelFile(mBrowser.chosenPath().c_str());
            else
                mController->setIrFile(mBrowser.chosenPath().c_str());
        }
        invalidate();
        return;
    }
    // ITextEntryControl takes every click while it is open: outside it, the
    // click commits the edit and goes no further.
    if (textEntryOpen()) {
        if (!mEntryRect.contains(fx, fy)) {
            commitTextEdit();
            return;
        }
        setKeyboardFocus(true);
        if (button == 1) {
            if (doubleClick) {
                mEntrySelStart = 0;
                mEntrySelEnd = mEntryCursor = mEntryText.size();
            } else {
                textEntryMouse(fx, false);
                mEntryDragging = true;
            }
            invalidate();
        }
        return;
    }

    int sub = -1;
    const int ctl = hitTest(fx, fy, &sub);
    setHover(ctl, sub);
    if (ctl == kCtlNone)
        return;
    Vst::ParamID id = 0;
    if (button == 3 && isParamControl(ctl, id)) {
        popupContextMenu(id, fx, fy);
        return;
    }
    mCaptured = ctl;
    clickControl(ctl, sub, fx, fy, doubleClick, mods);
}

// Each control's OnMouseDown (or OnMouseDblClick, for the controls that tell
// the two apart: the knobs and the resizer).
void NamEditorView::clickControl(int ctl, int sub, float x, float y, bool doubleClick,
                                 unsigned /*mods*/)
{
    const Layout &L = mLayout;
    if ((ctl >= kCtlKnob0 && ctl <= kCtlKnob5) || ctl == kCtlSlimKnob) {
        const Vst::ParamID id = ctl == kCtlSlimKnob ? kSlimId : kKnobIds[ctl - kCtlKnob0];
        const KnobRects &k = ctl == kCtlSlimKnob ? L.slim : L.knobs[ctl - kCtlKnob0];
        if (doubleClick)
            resetParam(id); // IVKnobControl::OnMouseDblClick -> SetValueToDefault
        else if (sub == 1)
            beginTextEdit(ctl, id, k.value, kValueText, displayText(id, false));
        else
            beginKnobDrag(ctl, id, y);
        return;
    }
    switch (ctl) {
        case kCtlNgSwitch:
            toggleSwitch(ctl, kNoiseGateOnId);
            break;
        case kCtlEqSwitch:
            toggleSwitch(ctl, kToneStackOnId);
            break;
        case kCtlCalSwitch:
            toggleSwitch(ctl, kCalibrateInputId);
            break;
        case kCtlCabSwitch:
            editParam(kCabToggleId, switchOn(kCabToggleId) ? 0.0 : 1.0);
            break;
        case kCtlModelLoad:
        case kCtlModelPrev:
        case kCtlModelNext:
        case kCtlModelName:
        case kCtlModelClear:
        case kCtlCabLoad:
        case kCtlCabPrev:
        case kCtlCabNext:
        case kCtlCabName:
        case kCtlCabClear:
        case kCtlSlimIcon:
            press(ctl); // DefaultClickActionFunc: the action follows the animation
            break;
        case kCtlModelGet:
        case kCtlCabGet:
            openUrl(kGetUrl);
            break;
        case kCtlGear:
            showSettings(true);
            break;
        case kCtlSettingsClose:
            showSettings(false);
            break;
        case kCtlInputLevel:
            // IEditableTextControl: the whole string, typed over.
            beginTextEdit(ctl, kInputCalibrationLevelId, L.inputLevel, kHelpCentre,
                          inputLevelText());
            break;
        case kCtlOutputMode:
            if (sub >= 0) {
                editParam(kOutputModeId, sub * 0.5);
                mSplash = true; // SplashClickActionFunc
                mSplashStart = Clock::now();
                mSplashX = x;
                mSplashY = y;
            }
            break;
        case kCtlAboutUrl:
            openUrl(kNamUrl);
            mUrlClicked[0] = true;
            break;
        case kCtlAboutNotices:
            openNotices();
            mUrlClicked[1] = true;
            break;
        case kCtlSlimBackdrop:
            showSlim(false);
            break;
        case kCtlResizer:
            if (doubleClick) { // ICornerResizerControl::OnMouseDblClick: back to 1x
                mDrawScale = 1.0f;
                mResizerRescaled = true;
                if (mController)
                    mController->setEditorScale(1.0f);
                requestResize(static_cast<int>(kWidth * contentScale()),
                              static_cast<int>(kHeight * contentScale()));
            } else {
                mResizing = true;
                mResizeDownX = x > 0.0f ? x : 1.0f;
                mResizeDownY = y > 0.0f ? y : 1.0f;
                updateCursor();
            }
            break;
        default:
            break; // labels, art and meters: the click lands on them and stops
    }
    invalidate();
}

void NamEditorView::onMouseUp(int x, int y, int button)
{
    if (button != 1 && button != 3)
        return;
    const float s = deviceScale();
    const float fx = static_cast<float>(x) / s, fy = static_cast<float>(y) / s;
    if (mEntryDragging) {
        textEntryMouse(fx, true);
        mEntryDragging = false;
        return;
    }
    releaseControl();
    int sub = -1;
    const int ctl = (mBrowser.isOpen() || mMessageOpen) ? kCtlNone : hitTest(fx, fy, &sub);
    setHover(ctl, sub);
    updateCursor();
}

void NamEditorView::releaseControl()
{
    if (mDragParam) {
        // IKnobControlBase::OnMouseUp: the cursor comes back where it left.
        lockPointer(false);
        if (mController)
            mController->endEdit(mDragParam);
        mDragParam = 0;
    }
    mResizing = false;
    mCaptured = kCtlNone;
    invalidate();
}

//------------------------------------------------------------------------
// IKnobControlBase::OnMouseWheel: whatever knob is under the pointer, by 1%
// a notch, or 0.1% with Shift or Ctrl.
void NamEditorView::onMouseWheel(int x, int y, int delta, unsigned mods)
{
    if (mBrowser.isOpen()) {
        if (mBrowser.handleWheel(delta))
            invalidate();
        return;
    }
    if (mMessageOpen || textEntryOpen() || mDragParam || mResizing)
        return;
    const float s = deviceScale();
    int sub = -1;
    const int ctl = hitTest(static_cast<float>(x) / s, static_cast<float>(y) / s, &sub);
    Vst::ParamID id = 0;
    if (!(ctl >= kCtlKnob0 && ctl <= kCtlKnob5) && ctl != kCtlSlimKnob)
        return;
    isParamControl(ctl, id);
    const double step = delta * (isFine(mods) ? kFineWheelStep : kWheelStep);
    editParam(id, std::clamp(paramValue(id) + step, 0.0, 1.0));
    invalidate();
}

//------------------------------------------------------------------------
// Size
//------------------------------------------------------------------------
// IPlugVST3View::checkSizeConstraint and IEditorDelegate::ConstrainEditorResize:
// each side is clipped on its own into PLUG_MIN_* .. PLUG_MAX_* (300x200 to
// 2400x1600, the draw-scale limits times 600x400), and the answer is always
// kResultTrue, where CPluginView's default answers kResultFalse. The limits
// are in pixels, so they follow the content scale as requestResize does.
tresult PLUGIN_API NamEditorView::checkSizeConstraint(ViewRect *rect)
{
    if (!rect)
        return kInvalidArgument;
    const float cs = contentScale() > 0.0f ? contentScale() : 1.0f;
    const int minW = static_cast<int>(kWidth * kMinDrawScale * cs);
    const int maxW = static_cast<int>(kWidth * kMaxDrawScale * cs);
    const int minH = static_cast<int>(kHeight * kMinDrawScale * cs);
    const int maxH = static_cast<int>(kHeight * kMaxDrawScale * cs);
    const int w = std::clamp(static_cast<int>(rect->getWidth()), minW, maxW);
    const int h = std::clamp(static_cast<int>(rect->getHeight()), minH, maxH);
    rect->right = rect->left + w;
    rect->bottom = rect->top + h;
    return kResultTrue;
}

//------------------------------------------------------------------------
// Keys
//------------------------------------------------------------------------
// The SDK's route: a host that passes keys to the view lands here, and one
// that does not reaches the same handler through onKeyDownNative instead. Only
// one of them can carry a given key -- while the editor holds the X focus the
// host never sees it -- so a key is never handled twice.
tresult PLUGIN_API NamEditorView::onKeyDown(char16 key, int16 keyCode, int16 modifiers)
{
    return onKeyDownNative(key, keyCode, modifiers) ? kResultTrue : kResultFalse;
}

bool NamEditorView::onKeyDownNative(char16 key, int16 keyCode, int16 modifiers)
{
    if (textEntryOpen())
        return handleTextKey(key, keyCode, modifiers);
    if (mMessageOpen) {
        if (keyCode == KEY_RETURN || keyCode == KEY_ENTER || keyCode == KEY_ESCAPE) {
            mMessageOpen = false;
            invalidate();
            return true;
        }
        return false;
    }
    if (mBrowser.isOpen()) {
        if (keyCode == KEY_ESCAPE) {
            mBrowser.close();
            invalidate();
            return true;
        }
        return false;
    }
    // NAMSettingsPageControl::OnKeyDown. iPlug2 gives a key to the control
    // under the pointer, so Escape closes the page from its own background.
    if (keyCode == KEY_ESCAPE && mSettingsOpen && mHover == kCtlSettings) {
        showSettings(false);
        return true;
    }
    return false;
}

//------------------------------------------------------------------------
// Animation, tooltips and the cursor's blink, at the original's 60 Hz.
void NamEditorView::onTick()
{
    bool animating = false;
    for (int ctl = 0; ctl < kCtlCount; ++ctl) {
        if (!mPressActive[ctl])
            continue;
        if (elapsedFraction(mPressStart[ctl]) > 1.0f) {
            mPressActive[ctl] = false;
            pressEnded(ctl);
        }
        animating = true;
    }
    for (SwitchAnim *a : {&mNgAnim, &mEqAnim, &mCalAnim}) {
        if (a->active) {
            if (elapsedFraction(a->start) > 1.0f)
                a->active = false;
            animating = true;
        }
    }
    if (mSplash) {
        if (elapsedFraction(mSplashStart) > 1.0f)
            mSplash = false;
        animating = true;
    }
    if (animating)
        invalidate();

    // The text entry's cursor: a repaint at each edge of its blink.
    if (textEntryOpen()) {
        const bool on = (Clock::now() - mEntryBlink) % kBlinkPeriod < kBlinkOn;
        if (on != mEntryCursorShown) {
            mEntryCursorShown = on;
            invalidate();
        }
    }

    // A tooltip appears once the pointer has rested long enough.
    std::string storage;
    const bool tooltip = mPointerInside && tooltipFor(mHover, storage) &&
                         Clock::now() - mHoverSince >= kTooltipDelay;
    if (tooltip != mTooltipShown) {
        mTooltipShown = tooltip;
        invalidate();
    }
}

void NamEditorView::press(int ctl)
{
    mPressActive[ctl] = true;
    mPressStart[ctl] = Clock::now();
    invalidate();
}

// The animation-end actions NAMFileBrowserControl::OnAttached and the slim
// icon set.
void NamEditorView::pressEnded(int ctl)
{
    switch (ctl) {
        case kCtlModelLoad:
        case kCtlModelName:
            openBrowser(true);
            break;
        case kCtlCabLoad:
        case kCtlCabName:
            openBrowser(false);
            break;
        case kCtlModelPrev:
            cycleFile(true, -1);
            break;
        case kCtlModelNext:
            cycleFile(true, +1);
            break;
        case kCtlCabPrev:
            cycleFile(false, -1);
            break;
        case kCtlCabNext:
            cycleFile(false, +1);
            break;
        case kCtlModelClear:
            clearFile(true);
            break;
        case kCtlCabClear:
            clearFile(false);
            break;
        case kCtlSlimIcon:
            if (visible(kCtlSlimIcon))
                showSlim(true);
            break;
        default:
            break;
    }
}

NamEditorView::SwitchAnim *NamEditorView::animFor(int ctl)
{
    switch (ctl) {
        case kCtlNgSwitch:
            return &mNgAnim;
        case kCtlEqSwitch:
            return &mEqAnim;
        case kCtlCalSwitch:
            return &mCalAnim;
        default:
            return nullptr;
    }
}

//------------------------------------------------------------------------
// Interaction
//------------------------------------------------------------------------
void NamEditorView::editParam(Vst::ParamID id, double norm)
{
    if (!mController)
        return;
    mController->beginEdit(id);
    mController->setParamNormalized(id, norm);
    mController->performEdit(id, norm);
    mController->endEdit(id);
    invalidate();
}

// IControl::SetValueToDefault.
void NamEditorView::resetParam(Vst::ParamID id)
{
    if (!mController)
        return;
    if (const Vst::Parameter *p = mController->getParameterObject(id))
        editParam(id, p->getInfo().defaultNormalizedValue);
}

// IKnobControlBase::OnMouseDown: the drag's height is half the knob's width
// (GetKnobDragBounds), and the cursor hides and stays put while it lasts.
void NamEditorView::beginKnobDrag(int ctl, Vst::ParamID id, float y)
{
    if (!mController)
        return;
    const IRect &w =
        ctl == kCtlSlimKnob ? mLayout.slim.widget : mLayout.knobs[ctl - kCtlKnob0].widget;
    const IRect drag =
        w.W() > w.H() ? w.centredInside(w.H() / 2.0f, w.H()) : w.centredInside(w.W(), w.W() / 2.0f);
    mDragHeight = drag.H() > 0.0f ? drag.H() : 1.0f;
    mDragParam = id;
    mDragValue = paramValue(id);
    mDragLastY = y;
    mController->beginEdit(id);
    lockPointer(true);
    updateCursor();
}

// ISwitchControlBase::OnMouseDown, and IVSlideSwitchControl's 100 ms slide
// from the old position to the new.
void NamEditorView::toggleSwitch(int ctl, Vst::ParamID id)
{
    const SwitchRects &s =
        ctl == kCtlNgSwitch ? mLayout.ng : (ctl == kCtlEqSwitch ? mLayout.eq : mLayout.cal);
    const int idx = switchOn(id) ? 1 : 0;
    if (SwitchAnim *a = animFor(ctl)) {
        a->from = s.widget.subRectHorizontal(2, idx);
        a->to = s.widget.subRectHorizontal(2, 1 - idx);
        a->start = Clock::now();
        a->active = true;
    }
    editParam(id, idx ? 0.0 : 1.0);
}

void NamEditorView::showSettings(bool show)
{
    mSettingsOpen = show;
    int sub = -1;
    setHover(hitTest(mMouseX, mMouseY, &sub), sub);
    invalidate();
}

void NamEditorView::showSlim(bool show)
{
    mSlimOpen = show;
    int sub = -1;
    setHover(hitTest(mMouseX, mMouseY, &sub), sub);
    invalidate();
}

void NamEditorView::showMessage(const std::string &title, const std::string &text)
{
    mMessageTitle = title;
    mMessageText = text;
    mMessageOpen = true;
    setHover(kCtlNone, -1);
    invalidate();
}

// The original's file dialog (the load button, or the name before anything is
// loaded) and its menu of the folder's files (the name once something is):
// both are this browser here, opened at the row's file.
void NamEditorView::openBrowser(bool model)
{
    std::string current;
    browsePath(model, current);
    mBrowserForModel = model;
    mBrowser.open(current, model ? kModelExtensions : kCabExtensions,
                  model ? "Select a model" : "Select a cab (.wav or .nam)");
    setHover(kCtlNone, -1);
    invalidate();
}

void NamEditorView::clearFile(bool model)
{
    if (!mController)
        return;
    if (model)
        mController->setModelFile("");
    else
        mController->setIrFile("");
    invalidate();
}

// The previous/next file the row accepts in the folder of the file it shows
// -- the loaded one, or the one that just failed, as the original's browser
// keeps its place on a failed file -- in alphabetical order, wrapping round.
// No-op when the row shows nothing.
void NamEditorView::cycleFile(bool model, int dir)
{
    std::string current;
    if (!browsePath(model, current))
        return;

    std::error_code ec;
    const fs::path curPath(current);
    const fs::path parent = curPath.parent_path();
    if (parent.empty())
        return;

    std::vector<std::string> files;
    fs::directory_iterator it(parent, fs::directory_options::skip_permission_denied, ec);
    if (ec)
        return;
    for (const fs::directory_entry &entry : it) {
        const std::string name = entry.path().filename().string();
        std::error_code fileError;
        if (!name.empty() && name[0] != '.' && entry.is_regular_file(fileError) &&
            FileBrowser::matchesExtension(name, model ? kModelExtensions : kCabExtensions))
            files.push_back(entry.path().string());
    }
    if (files.empty())
        return;
    std::sort(files.begin(), files.end());

    int idx = -1;
    for (size_t i = 0; i < files.size(); ++i)
        if (files[i] == curPath.string()) {
            idx = static_cast<int>(i);
            break;
        }
    if (idx < 0)
        return;

    const int n = static_cast<int>(files.size());
    const std::string &next = files[static_cast<size_t>(((idx + dir) % n + n) % n)];
    if (mController) {
        if (model)
            mController->setModelFile(next.c_str());
        else
            mController->setIrFile(next.c_str());
    }
    invalidate();
}

//------------------------------------------------------------------------
// Hand the URL to the desktop's default handler. fork+exec rather than
// system(): no shell is involved, so the URL cannot be interpreted, and the
// double fork means no zombie is left for the host to reap.
void NamEditorView::openUrl(const char *url)
{
    const pid_t pid = fork();
    if (pid == 0) {
        if (fork() == 0) {
            execlp("xdg-open", "xdg-open", url, static_cast<char *>(nullptr));
            _exit(127);
        }
        _exit(0);
    } else if (pid > 0) {
        int status = 0;
        waitpid(pid, &status, 0);
    }
}

// ThirdPartyNoticesControl: the notices file shipped with the plug-in, opened
// with the desktop's viewer, or a message saying it could not be.
void NamEditorView::openNotices()
{
    const std::string &res = resourceDir();
    const std::string path = res.empty() ? std::string() : res + "/ThirdPartyNotices.txt";
    bool found = false;
    if (!path.empty()) {
        if (FILE *f = fopen(path.c_str(), "rb")) {
            fclose(f);
            found = true;
        }
    }
    if (found)
        openUrl(path.c_str());
    else
        showMessage("Third party notices", "Could not open ThirdPartyNotices.txt.");
}

//------------------------------------------------------------------------
// Typed values (ITextEntryControl)
//------------------------------------------------------------------------
// CreateTextEntry: the seed selected whole, the cursor at its start.
void NamEditorView::beginTextEdit(int ctl, Vst::ParamID id, const IRect &r, const TextStyle &t,
                                  const std::string &seed)
{
    if (!mController)
        return;
    commitTextEdit();
    mEntryCtl = ctl;
    mEntryParam = id;
    mEntryRect = r;
    mEntryStyle = t;
    mEntryText = seed;
    mEntrySelStart = 0;
    mEntrySelEnd = seed.size();
    mEntryCursor = 0;
    mEntryUndo.clear();
    mEntryBlink = Clock::now();
    textEntryChanged();
    // Held for exactly as long as the field is open: every exit from it runs
    // through commitTextEdit() or cancelTextEdit(), which hand it back.
    setKeyboardFocus(true);
    setHover(kCtlNone, -1);
    invalidate();
}

// IGraphics::SetControlValueAfterTextEdit -> IParam::StringToValue: the text
// read as atof() reads it -- its leading number, or 0 when there is none --
// and constrained to the parameter's range. Read in the classic locale, so a
// decimal point works under any locale the host runs in.
void NamEditorView::commitTextEdit()
{
    if (!textEntryOpen())
        return;
    const Vst::ParamID id = mEntryParam;
    const std::string text = mEntryText;
    cancelTextEdit();
    if (!mController)
        return;
    Vst::Parameter *p = mController->getParameterObject(id);
    if (!p)
        return;
    std::istringstream in(text);
    in.imbue(std::locale::classic());
    double plain = 0.0;
    if (!(in >> plain))
        plain = 0.0;
    const double lo = p->toPlain(0.0), hi = p->toPlain(1.0);
    plain = std::clamp(plain, std::min(lo, hi), std::max(lo, hi));
    editParam(id, p->toNormalized(plain));
}

void NamEditorView::cancelTextEdit()
{
    if (!textEntryOpen())
        return;
    mEntryCtl = kCtlNone;
    mEntryParam = 0;
    mEntryText.clear();
    mEntryWidths.clear();
    mEntryUndo.clear();
    mEntryDragging = false;
    setKeyboardFocus(false);
    int sub = -1;
    setHover(hitTest(mMouseX, mMouseY, &sub), sub);
    invalidate();
}

// FillCharWidthCache / MeasureCharWidth: each character's width is the
// measured width of it and the one before it, less that of the one before.
void NamEditorView::textEntryChanged()
{
    mEntryWidths.assign(mEntryText.size(), 0.0f);
    for (size_t i = 0; i < mEntryText.size(); ++i) {
        const std::string one(1, mEntryText[i]);
        if (i == 0) {
            mEntryWidths[i] = measure(mEntryStyle, one.c_str()).W();
        } else {
            const std::string prev(1, mEntryText[i - 1]);
            mEntryWidths[i] = measure(mEntryStyle, (prev + one).c_str()).W() -
                              measure(mEntryStyle, prev.c_str()).W();
        }
    }
    invalidate();
}

float NamEditorView::textEntryX(size_t i) const
{
    float total = 0.0f;
    for (float w : mEntryWidths)
        total += w;
    float x = mEntryRect.L;
    if (mEntryStyle.align == Align::Center)
        x = mEntryRect.MW() - total * 0.5f;
    else if (mEntryStyle.align == Align::Far)
        x = mEntryRect.R - total;
    for (size_t k = 0; k < i && k < mEntryWidths.size(); ++k)
        x += mEntryWidths[k];
    return x;
}

// stb_textedit_click / stb_textedit_drag: the cursor to the nearest boundary,
// and a drag selecting from where it began.
void NamEditorView::textEntryMouse(float x, bool drag)
{
    size_t best = 0;
    float bestDist = std::fabs(x - textEntryX(0));
    for (size_t i = 1; i <= mEntryText.size(); ++i) {
        const float d = std::fabs(x - textEntryX(i));
        if (d < bestDist) {
            bestDist = d;
            best = i;
        }
    }
    if (!drag)
        mEntrySelStart = best;
    mEntrySelEnd = best;
    mEntryCursor = best;
    invalidate();
}

void NamEditorView::replaceSelection(const std::string &with)
{
    mEntryUndo.push_back(mEntryText);
    const size_t s0 = std::min(mEntrySelStart, mEntrySelEnd);
    const size_t s1 = std::max(mEntrySelStart, mEntrySelEnd);
    if (s0 != s1) {
        mEntryText.erase(s0, s1 - s0);
        mEntryCursor = s0;
    }
    mEntryText.insert(mEntryCursor, with);
    mEntryCursor += with.size();
    mEntrySelStart = mEntrySelEnd = mEntryCursor;
    textEntryChanged();
}

// ITextEntryControl::OnKeyDown. Return commits, Escape dismisses, Tab is left
// alone; a number takes digits, a sign, a point and spaces, and any other key
// is swallowed. Cut, copy and paste are not carried over: the X clipboard
// would need selection handling this editor does not have.
bool NamEditorView::handleTextKey(char16 key, int16 keyCode, int16 modifiers)
{
    if (!textEntryOpen())
        return false;
    const bool shift = (modifiers & kShiftKey) != 0;
    const bool ctrl = (modifiers & kCommandKey) != 0;
    const size_t s0 = std::min(mEntrySelStart, mEntrySelEnd);
    const size_t s1 = std::max(mEntrySelStart, mEntrySelEnd);
    const bool selection = s0 != s1;

    if (ctrl) {
        const char16 k = (key >= 'a' && key <= 'z') ? static_cast<char16>(key - 'a' + 'A') : key;
        if (k == 'A') {
            mEntrySelStart = 0;
            mEntrySelEnd = mEntryCursor = mEntryText.size();
            invalidate();
            return true;
        }
        if (k == 'Z') {
            if (!shift && !mEntryUndo.empty()) {
                mEntryText = mEntryUndo.back();
                mEntryUndo.pop_back();
                mEntryCursor = std::min(mEntryCursor, mEntryText.size());
                mEntrySelStart = mEntrySelEnd = mEntryCursor;
                textEntryChanged();
            }
            return true;
        }
        if (k == 'X' || k == 'C' || k == 'V')
            return true;
    }

    // Moving: with Shift the selection follows the cursor; without, a
    // selection collapses to the end the key points at.
    auto moveTo = [&](size_t pos, bool towardsStart) {
        if (shift) {
            if (!selection)
                mEntrySelStart = mEntryCursor;
            mEntryCursor = pos;
            mEntrySelEnd = pos;
        } else {
            mEntryCursor = selection ? (towardsStart ? s0 : s1) : pos;
            mEntrySelStart = mEntrySelEnd = mEntryCursor;
        }
        invalidate();
        return true;
    };
    switch (keyCode) {
        case KEY_RETURN:
        case KEY_ENTER:
            commitTextEdit();
            return true;
        case KEY_ESCAPE:
            cancelTextEdit();
            return true;
        case KEY_TAB:
            return false;
        case KEY_LEFT:
        case KEY_UP: // a single line: up is left, as stb_textedit has it
            return moveTo(mEntryCursor > 0 ? mEntryCursor - 1 : 0, true);
        case KEY_RIGHT:
        case KEY_DOWN:
            return moveTo(std::min(mEntryCursor + 1, mEntryText.size()), false);
        case KEY_HOME:
            return moveTo(0, true);
        case KEY_END:
            return moveTo(mEntryText.size(), false);
        case KEY_PAGEUP:
        case KEY_PAGEDOWN:
            return true;
        case KEY_BACK:
            if (selection) {
                replaceSelection("");
            } else if (mEntryCursor > 0) {
                mEntryUndo.push_back(mEntryText);
                mEntryText.erase(--mEntryCursor, 1);
                mEntrySelStart = mEntrySelEnd = mEntryCursor;
                textEntryChanged();
            }
            return true;
        case KEY_DELETE:
            if (selection) {
                replaceSelection("");
            } else if (mEntryCursor < mEntryText.size()) {
                mEntryUndo.push_back(mEntryText);
                mEntryText.erase(mEntryCursor, 1);
                textEntryChanged();
            }
            return true;
        default:
            break;
    }

    char16 ch = key;
    // For a host that fills in only the virtual code: keycodes.h encodes the
    // digits as '0' + VKEY_FIRST_ASCII, and VirtualKeyCodeToChar undoes it.
    if ((ch < 0x20 || ch > 0x7E) && (keyCode >= VKEY_FIRST_ASCII || keyCode == KEY_SPACE))
        ch = static_cast<char16>(VirtualKeyCodeToChar(static_cast<uint8>(keyCode)));
    const bool allowed =
        (ch >= '0' && ch <= '9') || ch == '+' || ch == '-' || ch == '.' || ch == ' ';
    if (allowed && !ctrl)
        replaceSelection(std::string(1, static_cast<char>(ch)));
    return true;
}

//------------------------------------------------------------------------
// Controller callbacks (host run-loop thread)
//------------------------------------------------------------------------
void NamEditorView::ParamChanged(Vst::ParamID id, Vst::ParamValue value)
{
    // The meters show what the processor last sent: it does the original's
    // peak-and-average smoothing itself (meterenvelope.h).
    if (id == kInputMeterId) {
        if (static_cast<float>(value) != mInMeter) {
            mInMeter = static_cast<float>(value);
            invalidate();
        }
        return;
    }
    if (id == kOutputMeterId || id == kOutputMeterRightId) {
        float &m = id == kOutputMeterId ? mOutMeterL : mOutMeterR;
        if (static_cast<float>(value) != m) {
            m = static_cast<float>(value);
            invalidate();
        }
        return;
    }
    invalidate();
}

void NamEditorView::ModelCapsChanged()
{
    if (mController && mController->modelCaps().loaded) {
        applyModelCaps();
        // _UpdateControlsFromModel hides the slim icon for a model that is
        // not slimmable; its overlay goes with it here.
        if (!mController->modelCaps().slimmable)
            mSlimOpen = false;
    } else {
        // The model was cleared: the original hides the slim icon and its
        // overlay, and the model information, and leaves the rest.
        mSlimOpen = false;
    }
    // A capture without "input_level_dbu" disables the dBu box: a value typed
    // for it must not land after that.
    if (mEntryCtl == kCtlInputLevel && mCalibrationDisabled)
        cancelTextEdit();
    int sub = -1;
    setHover(hitTest(mMouseX, mMouseY, &sub), sub);
    invalidate();
}

void NamEditorView::LoadStatusChanged()
{
    std::string title, text;
    if (mController && mController->takeLoadError(title, text))
        showMessage(title, text);
    invalidate();
}

//------------------------------------------------------------------------
void NamEditorView::onResized(int /*width*/, int /*height*/)
{
    // The value readouts are measured at the new scale, as the original's
    // controls are laid out again (OnResize) whenever it resizes.
    mLayoutValid = false;
    invalidate();
}

// IGraphics::SetScreenScale: a new screen scale resizes the window to keep
// the panel's size on screen, and picks the art for it.
void NamEditorView::onContentScaleChanged(float scale)
{
    requestResize(static_cast<int>(kWidth * mDrawScale * scale),
                  static_cast<int>(kHeight * mDrawScale * scale));
    mLayoutValid = false;
    invalidate();
}

} // namespace NAMix
