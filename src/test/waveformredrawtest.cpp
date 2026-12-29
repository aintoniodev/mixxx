#include <gtest/gtest.h>

#include <QDomDocument>
#include <QImage>
#include <QPainter>
#include <functional>
#include <map>
#include <memory>
#include <vector>

#include "control/controlobject.h"
#include "engine/controls/cuecontrol.h"
#include "skin/legacy/skincontext.h"
#include "test/mixxxtest.h"
#include "track/beats.h"
#include "track/track.h"
#include "waveform/renderers/allshader/waveformrenderbackground.h"
#include "waveform/renderers/allshader/waveformrenderbeat.h"
#include "waveform/renderers/allshader/waveformrendererendoftrack.h"
#include "waveform/renderers/allshader/waveformrendererpreroll.h"
#include "waveform/renderers/allshader/waveformrendererrgb.h"
#include "waveform/renderers/allshader/waveformrendererslipmode.h"
#include "waveform/renderers/allshader/waveformrendermark.h"
#include "waveform/renderers/allshader/waveformrendermarkrange.h"
#include "waveform/renderers/waveformrenderbackground.h"
#include "waveform/renderers/waveformrenderbeat.h"
#include "waveform/renderers/waveformrendererendoftrack.h"
#include "waveform/renderers/waveformrendererfilteredsignal.h"
#include "waveform/renderers/waveformrendererhsv.h"
#include "waveform/renderers/waveformrendererpreroll.h"
#include "waveform/renderers/waveformrendererrgb.h"
#include "waveform/renderers/waveformrendermark.h"
#include "waveform/renderers/waveformrendermarkrange.h"
#include "waveform/renderers/waveformwidgetrenderer.h"
#include "waveform/visualplayposition.h"
#include "waveform/waveform.h"
#include "waveform/waveformwidgetfactory.h"

namespace {

const QString kGroup = QStringLiteral("[RedrawTest]");
const QString kEqGroup = QStringLiteral("[EqualizerRack1_[RedrawTest]_Effect1]");

constexpr int kWidth = 200;
constexpr int kHeight = 60;
constexpr int kSampleRate = 44100;
constexpr int kFrames = 10 * kSampleRate;
constexpr double kTrackSamples = 2.0 * kFrames;
// A changed picture is drawn twice. Some changes, like those of the marks,
// change the state while drawing, so it takes a few more frames.
constexpr int kMaxFramesUntilIdle = 6;

using Position = mixxx::audio::FramePos;

const char* const kSkinNode = R"(
<Visual>
  <BgColor>#000000</BgColor>
  <SignalColor>#4080C0</SignalColor>
  <SignalLowColor>#FF0000</SignalLowColor>
  <SignalMidColor>#00FF00</SignalMidColor>
  <SignalHighColor>#0000FF</SignalHighColor>
  <AxesColor>#606060</AxesColor>
  <BeatColor>#FFFFFF</BeatColor>
  <PlayPosColor>#FFFF00</PlayPosColor>
  <EndOfTrackColor>#EA0000</EndOfTrackColor>
  <DefaultMark>
    <Align>top|right</Align>
    <Color>#FF8000</Color>
    <TextColor>#FFFFFF</TextColor>
    <Text> %1 </Text>
  </DefaultMark>
  <MarkRange>
    <StartControl>loop_start_position</StartControl>
    <EndControl>loop_end_position</EndControl>
    <EnabledControl>loop_enabled</EnabledControl>
    <Color>#00FF00</Color>
    <DisabledColor>#FFFFFF</DisabledColor>
  </MarkRange>
  <MarkRange>
    <StartControl>intro_start_position</StartControl>
    <EndControl>intro_end_position</EndControl>
    <VisibilityControl>[RedrawTest],show_intro_outro</VisibilityControl>
    <Color>#0000FF</Color>
  </MarkRange>
  <Mark>
    <Control>cue_point</Control>
    <Text>CUE</Text>
    <Align>bottom|right</Align>
    <Color>#FF0000</Color>
    <TextColor>#FFFFFF</TextColor>
  </Mark>
  <Mark>
    <Control>outro_start_position</Control>
    <VisibilityControl>[RedrawTest],show_intro_outro</VisibilityControl>
    <Text>OUT</Text>
    <Align>top|left</Align>
    <Color>#00FFFF</Color>
    <TextColor>#FFFFFF</TextColor>
  </Mark>
</Visual>)";

class TestWaveform : public WaveformWidgetRenderer {
  public:
    using WaveformWidgetRenderer::WaveformWidgetRenderer;

    void setUp(const SkinContext& context) {
        ASSERT_TRUE(init());
        QDomDocument doc;
        doc.setContent(QString::fromLatin1(kSkinNode));
        setup(doc.documentElement(), context);
        resizeRenderer(kWidth, kHeight, 1.0f);
    }

    void drawToImage() {
        if (m_image.size() != QSize(getWidth(), getHeight())) {
            m_image = QImage(getWidth(), getHeight(), QImage::Format_ARGB32_Premultiplied);
        }
        QPainter painter(&m_image);
        draw(&painter, nullptr);
    }

    const QImage& image() const {
        return m_image;
    }

  private:
    QImage m_image;
};

template<typename SignalRenderer>
void addPainterRenderers(TestWaveform* pWaveform) {
    pWaveform->addRenderer<WaveformRenderBackground>();
    pWaveform->addRenderer<WaveformRendererEndOfTrack>();
    pWaveform->addRenderer<WaveformRendererPreroll>();
    pWaveform->addRenderer<WaveformRenderMarkRange>();
    pWaveform->addRenderer<SignalRenderer>();
    pWaveform->addRenderer<WaveformRenderBeat>();
    pWaveform->addRenderer<WaveformRenderMark>();
}

WaveformPointer createWaveform() {
    auto pWaveform = WaveformPointer(new Waveform(kSampleRate, kFrames, 441, -1));
    for (int i = 0; i < pWaveform->getDataSize(); ++i) {
        WaveformData& data = pWaveform->data()[i];
        data.filtered.low = static_cast<unsigned char>(40 + (i / 2) % 90);
        data.filtered.mid = static_cast<unsigned char>(30 + (i / 3) % 60);
        data.filtered.high = static_cast<unsigned char>(20 + (i / 5) % 40);
        data.filtered.all = static_cast<unsigned char>(60 + (i / 2) % 120);
    }
    pWaveform->setCompletion(pWaveform->getDataSize());
    return pWaveform;
}

class WaveformRedrawTest : public MixxxTest {
  protected:
    WaveformRedrawTest()
            : m_context(config(), QStringLiteral("test")) {
        WaveformWidgetFactory::createInstance();

        for (const auto* pItem : {"rate_ratio",
                     "total_gain",
                     "track_samples",
                     "filterWaveformEnable",
                     "end_of_track",
                     "time_remaining",
                     "slip_enabled",
                     "loop_start_position",
                     "loop_end_position",
                     "loop_enabled",
                     "intro_start_position",
                     "intro_end_position",
                     "outro_start_position",
                     "show_intro_outro",
                     "cue_point"}) {
            addControl(kGroup, QString::fromLatin1(pItem));
        }
        for (int i = 1; i <= NUM_HOT_CUES; ++i) {
            const QString prefix = QStringLiteral("hotcue_%1_").arg(i);
            addControl(kGroup, prefix + QStringLiteral("position"));
            addControl(kGroup, prefix + QStringLiteral("endposition"));
            addControl(kGroup, prefix + QStringLiteral("type"));
            set(prefix + QStringLiteral("position"), Cue::kNoPosition);
            set(prefix + QStringLiteral("endposition"), Cue::kNoPosition);
        }
        for (int i = 1; i <= 3; ++i) {
            addControl(kEqGroup, QStringLiteral("parameter%1").arg(i));
            addControl(kEqGroup, QStringLiteral("button_parameter%1").arg(i));
            setEq(QStringLiteral("parameter%1").arg(i), 1.0);
        }
        set("rate_ratio", 1.0);
        set("total_gain", 1.0);
        set("track_samples", kTrackSamples);
        set("time_remaining", 5.0);
        set("loop_start_position", Cue::kNoPosition);
        set("loop_end_position", Cue::kNoPosition);
        set("intro_start_position", Cue::kNoPosition);
        set("intro_end_position", Cue::kNoPosition);
        set("outro_start_position", Cue::kNoPosition);
        set("cue_point", Cue::kNoPosition);

        m_pVisualPlayPosition = VisualPlayPosition::getVisualPlayPosition(kGroup);
        setPosition(0.5);

        m_pTrack = createTrack();
    }

    ~WaveformRedrawTest() override {
        m_pSkipping.reset();
        m_pAlwaysDrawn.reset();
        WaveformWidgetFactory::destroy();
    }

    static TrackPointer createTrack() {
        TrackPointer pTrack = Track::newTemporary();
        pTrack->setAudioProperties(mixxx::audio::ChannelCount(2),
                mixxx::audio::SampleRate(kSampleRate),
                mixxx::audio::Bitrate(),
                mixxx::Duration::fromSeconds(10));
        pTrack->trySetBeats(createBeats(120));
        pTrack->setWaveform(createWaveform());
        return pTrack;
    }

    static mixxx::BeatsPointer createBeats(double bpm) {
        return mixxx::Beats::fromConstTempo(mixxx::audio::SampleRate(kSampleRate),
                Position(0),
                mixxx::Bpm(bpm));
    }

    void addControl(const QString& group, const QString& item) {
        m_controls.push_back(std::make_unique<ControlObject>(ConfigKey(group, item)));
    }

    static void set(const QString& item, double value) {
        ControlObject::set(ConfigKey(kGroup, item), value);
    }

    static void setEq(const QString& item, double value) {
        ControlObject::set(ConfigKey(kEqGroup, item), value);
    }

    void setPosition(double play, double slip = -1.0) {
        m_pVisualPlayPosition->set(play,
                0.0,
                0.0,
                slip,
                0.0,
                slip < 0 ? SlipModeState::Disabled : SlipModeState::Running,
                false,
                false,
                false,
                0.0,
                0.0,
                10.0,
                0.0);
    }

    void createWaveforms(const std::function<void(TestWaveform*)>& addRenderers) {
        for (auto* pWaveform : {&m_pSkipping, &m_pAlwaysDrawn}) {
            pWaveform->reset();
            *pWaveform = std::make_unique<TestWaveform>(kGroup);
            addRenderers(pWaveform->get());
            (*pWaveform)->setUp(m_context);
            (*pWaveform)->setTrack(m_pTrack);
        }
    }

    void forBoth(const std::function<void(TestWaveform*)>& function) {
        function(m_pSkipping.get());
        function(m_pAlwaysDrawn.get());
    }

    /// Renders until frames are skipped. After every frame both waveforms must
    /// look the same.
    void renderUntilIdle() {
        bool skipped = false;
        for (int i = 0; i < kMaxFramesUntilIdle; ++i) {
            m_pSkipping->onPreRender(nullptr);
            m_pAlwaysDrawn->onPreRender(nullptr);
            skipped = !m_pSkipping->updateDrawState();
            if (!skipped) {
                m_pSkipping->drawToImage();
            }
            m_pAlwaysDrawn->drawToImage();
            ASSERT_EQ(m_pAlwaysDrawn->image(), m_pSkipping->image()) << "frame " << i;
        }
        ASSERT_TRUE(skipped);
    }

    struct Change {
        const char* pName;
        std::function<void()> apply;
        // Whether the picture must differ with all renderers, with the RGB
        // renderer only or if it may stay the same.
        enum class Visible {
            Always,
            Rgb,
            Maybe,
        } visible = Visible::Always;
    };

    std::vector<Change> changes() {
        return {
                {"play position", [this] { setPosition(0.501); }},
                {"tiny play position", [this] { setPosition(0.5012); }},
                {"position before start", [this] { setPosition(-0.01); }},
                {"position after end", [this] { setPosition(1.001); }},
                {"position back", [this] { setPosition(0.5); }},
                {"rate", [] { set("rate_ratio", 1.08); }},
                {"zoom", [this] { forBoth([](auto* p) { p->setZoom(2.0); }); }},
                {"gain", [] { set("total_gain", 0.5); }},
                {"visual gain",
                        [] {
                            WaveformWidgetFactory::instance()->setVisualGain(
                                    WaveformWidgetFactory::All, 1.5);
                        }},
                {"kill without EQ", [] { setEq("button_parameter3", 1.0); }, Change::Visible::Maybe},
                {"kill off", [] { setEq("button_parameter3", 0.0); }, Change::Visible::Maybe},
                // Only drawn by the filtered renderers
                {"low kill without EQ",
                        [] { setEq("button_parameter1", 1.0); },
                        Change::Visible::Maybe},
                {"low kill without EQ off",
                        [] { setEq("button_parameter1", 0.0); },
                        Change::Visible::Maybe},
                {"EQ enabled",
                        [] {
                            setEq("parameter1", 0.5);
                            set("filterWaveformEnable", 1.0);
                        },
                        Change::Visible::Rgb},
                {"low EQ", [] { setEq("parameter1", 0.1); }, Change::Visible::Rgb},
                {"mid EQ", [] { setEq("parameter2", 0.1); }, Change::Visible::Rgb},
                {"high EQ", [] { setEq("parameter3", 3.0); }, Change::Visible::Rgb},
                {"low kill", [] { setEq("button_parameter1", 1.0); }, Change::Visible::Rgb},
                {"mid kill", [] { setEq("button_parameter2", 1.0); }, Change::Visible::Rgb},
                {"low kill off", [] { setEq("button_parameter1", 0.0); }, Change::Visible::Rgb},
                {"visual low gain",
                        [] {
                            WaveformWidgetFactory::instance()->setVisualGain(
                                    WaveformWidgetFactory::Low, 2.0);
                        },
                        Change::Visible::Rgb},
                {"hotcue",
                        [this] {
                            m_pCue = m_pTrack->createAndAddCue(mixxx::CueType::HotCue,
                                    0,
                                    Position(0.5 * kFrames),
                                    Position());
                            set("hotcue_1_type", static_cast<double>(mixxx::CueType::HotCue));
                            set("hotcue_1_position", 0.5 * kTrackSamples);
                        }},
                {"hotcue moved", [] { set("hotcue_1_position", 0.501 * kTrackSamples); }},
                {"hotcue label", [this] { m_pCue->setLabel(QStringLiteral("LABEL")); }},
                {"hotcue color",
                        [this] { m_pCue->setColor(mixxx::RgbColor(0x12FF34)); }},
                {"second hotcue at the same position",
                        [] { set("hotcue_2_position", 0.501 * kTrackSamples); }},
                {"saved loop",
                        [] {
                            set("hotcue_1_endposition", 0.503 * kTrackSamples);
                            set("hotcue_1_type", static_cast<double>(mixxx::CueType::Loop));
                        }},
                {"saved loop end",
                        [] { set("hotcue_1_endposition", 0.504 * kTrackSamples); }},
                {"hotcue removed",
                        [] { set("hotcue_1_position", Cue::kNoPosition); }},
                {"main cue", [] { set("cue_point", 0.499 * kTrackSamples); }},
                {"loop",
                        [] {
                            set("loop_start_position", 0.498 * kTrackSamples);
                            set("loop_end_position", 0.502 * kTrackSamples);
                        }},
                {"loop enabled", [] { set("loop_enabled", 1.0); }},
                {"loop end", [] { set("loop_end_position", 0.503 * kTrackSamples); }},
                {"intro and outro shown",
                        [] {
                            set("intro_start_position", 0.499 * kTrackSamples);
                            set("intro_end_position", 0.500 * kTrackSamples);
                            set("outro_start_position", 0.501 * kTrackSamples);
                            set("show_intro_outro", 1.0);
                        }},
                {"intro moved", [] { set("intro_end_position", 0.51 * kTrackSamples); }},
                {"outro moved", [] { set("outro_start_position", 0.502 * kTrackSamples); }},
                {"intro and outro hidden", [] { set("show_intro_outro", 0.0); }},
                {"beatgrid", [this] { m_pTrack->trySetBeats(createBeats(2000)); }},
                {"beatgrid removed", [this] { m_pTrack->trySetBeats(nullptr); }},
                {"beatgrid added", [this] { m_pTrack->trySetBeats(createBeats(1500)); }},
                {"beatgrid hidden",
                        [this] { forBoth([](auto* p) { p->setDisplayBeatGridAlpha(0); }); }},
                {"play marker position",
                        [this] { forBoth([](auto* p) { p->setPlayMarkerPosition(0.3); }); }},
                {"size",
                        [this] {
                            forBoth([](auto* p) { p->resizeRenderer(180, 70, 1.0f); });
                        }},
                {"passthrough",
                        [this] { forBoth([](auto* p) { p->setPassThroughEnabled(true); }); }},
                {"passthrough off",
                        [this] { forBoth([](auto* p) { p->setPassThroughEnabled(false); }); }},
                {"waveform removed", [this] { m_pTrack->setWaveform({}); }},
                {"empty waveform",
                        [this] {
                            m_pNewWaveform = createWaveform();
                            for (int i = 0; i < m_pNewWaveform->getDataSize(); ++i) {
                                m_pNewWaveform->data()[i] = WaveformData(0);
                            }
                            m_pNewWaveform->setCompletion(0);
                            m_pTrack->setWaveform(m_pNewWaveform);
                        },
                        Change::Visible::Maybe},
                {"analysis progress",
                        [this] {
                            const auto pReference = createWaveform();
                            std::copy_n(pReference->data(),
                                    pReference->getDataSize(),
                                    m_pNewWaveform->data());
                            m_pNewWaveform->setCompletion(m_pNewWaveform->getDataSize());
                        }},
                {"eject",
                        [this] {
                            forBoth([](auto* p) { p->setTrack(nullptr); });
                            set("track_samples", 0.0);
                        }},
                {"load",
                        [this] {
                            m_pTrack = createTrack();
                            set("track_samples", kTrackSamples);
                            forBoth([this](auto* p) { p->setTrack(m_pTrack); });
                        }},
        };
    }

    void testPainterRenderers(const std::function<void(TestWaveform*)>& addRenderers,
            bool rgb = false) {
        createWaveforms(addRenderers);
        renderUntilIdle();
        for (const auto& change : changes()) {
            SCOPED_TRACE(change.pName);
            const QImage before = m_pAlwaysDrawn->image().copy();
            change.apply();
            renderUntilIdle();
            if (HasFatalFailure()) {
                return;
            }
            // Make sure that the change is not outside of the visible range
            if (change.visible == Change::Visible::Always ||
                    (rgb && change.visible == Change::Visible::Rgb)) {
                EXPECT_NE(before, m_pAlwaysDrawn->image());
            }
        }
    }

    SkinContext m_context;
    std::vector<std::unique_ptr<ControlObject>> m_controls;
    QSharedPointer<VisualPlayPosition> m_pVisualPlayPosition;
    TrackPointer m_pTrack;
    CuePointer m_pCue;
    WaveformPointer m_pNewWaveform;
    std::unique_ptr<TestWaveform> m_pSkipping;
    std::unique_ptr<TestWaveform> m_pAlwaysDrawn;
};

TEST_F(WaveformRedrawTest, FilteredLooksLikeAlwaysDrawn) {
    testPainterRenderers(addPainterRenderers<WaveformRendererFilteredSignal>);
}

TEST_F(WaveformRedrawTest, HsvLooksLikeAlwaysDrawn) {
    testPainterRenderers(addPainterRenderers<WaveformRendererHSV>);
}

TEST_F(WaveformRedrawTest, RgbLooksLikeAlwaysDrawn) {
    testPainterRenderers(addPainterRenderers<WaveformRendererRGB>, true);
}

TEST_F(WaveformRedrawTest, EndOfTrackBlinks) {
    createWaveforms(addPainterRenderers<WaveformRendererRGB>);
    renderUntilIdle();

    set("end_of_track", 1.0);
    for (int i = 0; i < 2 * kMaxFramesUntilIdle; ++i) {
        m_pSkipping->onPreRender(nullptr);
        EXPECT_TRUE(m_pSkipping->updateDrawState());
        m_pSkipping->drawToImage();
    }

    set("end_of_track", 0.0);
    renderUntilIdle();
}

TEST_F(WaveformRedrawTest, PlayingDeckIsAlwaysDrawn) {
    createWaveforms(addPainterRenderers<WaveformRendererRGB>);
    renderUntilIdle();
    for (int i = 0; i < 20; ++i) {
        setPosition(0.4 + i * 0.0001);
        m_pSkipping->onPreRender(nullptr);
        EXPECT_TRUE(m_pSkipping->updateDrawState());
    }
}

#ifdef MIXXX_USE_QOPENGL
// There is no OpenGL context in the tests, so this only checks when a frame is
// requested, not how it looks.
TEST_F(WaveformRedrawTest, AllShaderRequestsFrames) {
    createWaveforms([](TestWaveform* pWaveform) {
        constexpr auto kSlip = ::WaveformRendererAbstract::Slip;
        pWaveform->addRenderer<allshader::WaveformRenderBackground>();
        pWaveform->addRenderer<allshader::WaveformRendererEndOfTrack>();
        pWaveform->addRenderer<allshader::WaveformRendererPreroll>();
        pWaveform->addRenderer<allshader::WaveformRenderMarkRange>();
        pWaveform->addRenderer<allshader::WaveformRendererRGB>();
        pWaveform->addRenderer<allshader::WaveformRenderBeat>();
        pWaveform->addRenderer<allshader::WaveformRenderMark>();
        pWaveform->addRenderer<allshader::WaveformRendererSlipMode>();
        pWaveform->addRenderer<allshader::WaveformRendererPreroll>(kSlip);
        pWaveform->addRenderer<allshader::WaveformRendererRGB>(kSlip);
        pWaveform->addRenderer<allshader::WaveformRenderBeat>(kSlip);
        pWaveform->addRenderer<allshader::WaveformRenderMark>(kSlip);
    });

    const auto isFrameRequested = [this] {
        m_pSkipping->onPreRender(nullptr);
        return m_pSkipping->updateDrawState();
    };
    const auto waitUntilIdle = [&] {
        for (int i = 0; i < kMaxFramesUntilIdle; ++i) {
            isFrameRequested();
        }
        return !isFrameRequested();
    };

    ASSERT_TRUE(waitUntilIdle());
    for (const auto& change : changes()) {
        SCOPED_TRACE(change.pName);
        change.apply();
        EXPECT_TRUE(isFrameRequested());
        EXPECT_TRUE(waitUntilIdle());
    }

    auto* pFactory = WaveformWidgetFactory::instance();
    const std::vector<Change> allShaderChanges = {
            {"beats until mark", [&] { pFactory->setUntilMarkShowBeats(true); }},
            {"time until mark", [&] { pFactory->setUntilMarkShowTime(true); }},
            {"time remaining", [] { set("time_remaining", 4.0); }},
            {"until mark align", [&] { pFactory->setUntilMarkAlign(Qt::AlignTop); }},
            {"until mark text size", [&] { pFactory->setUntilMarkTextPointSize(17); }},
            {"until mark height limit",
                    [&] { pFactory->setUntilMarkTextHeightLimit(1.f); }},
            {"slip position", [this] { setPosition(0.5, 0.51); }},
    };
    pFactory->setUntilMarkShowBeats(false);
    pFactory->setUntilMarkShowTime(false);
    pFactory->setUntilMarkAlign(Qt::AlignVCenter);
    pFactory->setUntilMarkTextHeightLimit(0.333f);
    ASSERT_TRUE(waitUntilIdle());
    for (const auto& change : allShaderChanges) {
        SCOPED_TRACE(change.pName);
        change.apply();
        EXPECT_TRUE(isFrameRequested());
        EXPECT_TRUE(waitUntilIdle());
    }

    // The slip mode frame blinks
    set("slip_enabled", 1.0);
    for (int i = 0; i < 2 * kMaxFramesUntilIdle; ++i) {
        EXPECT_TRUE(isFrameRequested());
    }
    set("slip_enabled", 0.0);
    EXPECT_TRUE(waitUntilIdle());
}
#endif

} // namespace
