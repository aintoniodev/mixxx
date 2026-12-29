#include "widget/whotcuebutton.h"

#include <gtest/gtest.h>

#include <QDomDocument>
#include <QMouseEvent>
#include <QPointer>
#include <QScreen>
#include <memory>

#include "control/controlobject.h"
#include "mixer/playerinfo.h"
#include "skin/legacy/skincontext.h"
#include "test/mixxxtest.h"
#include "track/cue.h"
#include "track/track.h"
#include "widget/wcuemenupopup.h"

namespace {

const QString kGroup = QStringLiteral("[Channel1]");
constexpr int kHotcue = 2;

class WHotcueButtonTest : public MixxxTest {
  protected:
    void SetUp() override {
        for (const auto* pItem : {"activate", "status", "color", "type"}) {
            m_controls.push_back(std::make_unique<ControlObject>(ConfigKey(kGroup,
                    QStringLiteral("hotcue_%1_%2")
                            .arg(QString::number(kHotcue + 1), QLatin1String(pItem)))));
        }
        PlayerInfo::create();

        m_pParent = std::make_unique<QWidget>();
        m_pParent->resize(300, 200);
        m_pButton = new WHotcueButton(kGroup, m_pParent.get());
        QDomDocument doc;
        doc.setContent(QStringLiteral(
                "<HotcueButton><Hotcue>%1</Hotcue>"
                "<NumberStates>2</NumberStates></HotcueButton>")
                        .arg(kHotcue + 1));
        m_pButton->setup(doc.documentElement(), SkinContext(config(), "test"));
        m_pButton->setGeometry(20, 10, 40, 20);
        m_pParent->show();
    }

    void TearDown() override {
        m_pParent.reset();
        PlayerInfo::destroy();
    }

    void setHotcue() {
        m_pTrack = Track::newTemporary();
        m_pCue = m_pTrack->createAndAddCue(mixxx::CueType::HotCue,
                kHotcue,
                mixxx::audio::FramePos(100),
                mixxx::audio::kInvalidFramePos);
        PlayerInfo::instance().setTrackInfo(kGroup, m_pTrack);
        ControlObject::set(ConfigKey(kGroup,
                                   QStringLiteral("hotcue_%1_status").arg(kHotcue + 1)),
                1.0);
    }

    void rightClick(Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
        const QPoint pos(3, 3);
        for (const auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            QMouseEvent event(type,
                    pos,
                    m_pButton->mapToGlobal(pos),
                    Qt::RightButton,
                    type == QEvent::MouseButtonPress ? Qt::RightButton : Qt::NoButton,
                    modifiers);
            QApplication::sendEvent(m_pButton, &event);
        }
    }

    QList<WCueMenuPopup*> popups() const {
        return m_pButton->findChildren<WCueMenuPopup*>();
    }

    std::vector<std::unique_ptr<ControlObject>> m_controls;
    std::unique_ptr<QWidget> m_pParent;
    WHotcueButton* m_pButton;
    TrackPointer m_pTrack;
    CuePointer m_pCue;
};

TEST_F(WHotcueButtonTest, CueMenuIsCreatedOnFirstUse) {
    EXPECT_TRUE(popups().isEmpty());
    rightClick();
    EXPECT_TRUE(popups().isEmpty()) << "There is no hotcue to edit";

    setHotcue();
    EXPECT_TRUE(popups().isEmpty());
    rightClick();
    ASSERT_EQ(1, popups().size());
    EXPECT_TRUE(popups().constFirst()->isVisible());
}

TEST_F(WHotcueButtonTest, CueMenuIsReused) {
    setHotcue();
    rightClick();
    ASSERT_EQ(1, popups().size());
    WCueMenuPopup* const pPopup = popups().constFirst();
    const QPoint expectedPos = m_pButton->mapToGlobal(QPoint(0, m_pButton->height()));

    int hideCount = 0;
    QObject::connect(pPopup, &WCueMenuPopup::aboutToHide, pPopup, [&hideCount] { ++hideCount; });
    for (int i = 1; i <= 3; ++i) {
        EXPECT_TRUE(pPopup->isVisible());
        // Some platforms add a window frame
        EXPECT_LE((pPopup->pos() - expectedPos).manhattanLength(), 10);
        pPopup->close();
        EXPECT_FALSE(pPopup->isVisible());
        EXPECT_EQ(i, hideCount);
        rightClick();
    }
    EXPECT_EQ(QList<WCueMenuPopup*>{pPopup}, popups());
}

TEST_F(WHotcueButtonTest, CueMenuFitsOnTheScreenWhenOpenedFirst) {
    const QRect screen = m_pParent->screen()->geometry();
    m_pParent->move(screen.right() - 70, screen.bottom() - 50);
    setHotcue();
    rightClick();
    ASSERT_EQ(1, popups().size());
    WCueMenuPopup* const pPopup = popups().constFirst();
    const QRect firstGeometry = pPopup->geometry();
    // Some platforms add a window frame
    EXPECT_NEAR(screen.right(), firstGeometry.right(), 5);
    EXPECT_NEAR(screen.bottom(), firstGeometry.bottom(), 5);
    pPopup->close();
    rightClick();
    EXPECT_EQ(firstGeometry, pPopup->geometry());
}

TEST_F(WHotcueButtonTest, CueMenuEditsTheHotcue) {
    setHotcue();
    m_pCue->setLabel(QStringLiteral("before"));
    rightClick();
    ASSERT_EQ(1, popups().size());
    auto* const pLabelEdit = popups().constFirst()->findChild<QLineEdit*>();
    ASSERT_TRUE(pLabelEdit);
    EXPECT_QSTRING_EQ(QStringLiteral("before"), pLabelEdit->text());
    pLabelEdit->setText(QStringLiteral("after"));
    emit pLabelEdit->textEdited(pLabelEdit->text());
    EXPECT_QSTRING_EQ(QStringLiteral("after"), m_pCue->getLabel());
}

TEST_F(WHotcueButtonTest, CueMenuIsStyledLikeTheSkin) {
    // The skin is applied before the cue menu is created
    m_pParent->setStyleSheet(QStringLiteral(
            "#CueColorPicker QPushButton { width: 38px; height: 20px; border: 1px solid red; }"
            "WCueMenuPopup #CueDeleteButton { width: 24px; height: 50px; border: 1px solid red; }"));
    setHotcue();
    rightClick();
    ASSERT_EQ(1, popups().size());
    const auto* const pPopup = popups().constFirst();
    const auto* const pColorPicker = pPopup->findChild<QWidget*>(QStringLiteral("CueColorPicker"));
    ASSERT_TRUE(pColorPicker);
    const auto colorButtons = pColorPicker->findChildren<QPushButton*>();
    ASSERT_FALSE(colorButtons.isEmpty());
    for (const auto* pColorButton : colorButtons) {
        EXPECT_EQ(QSize(40, 22), pColorButton->sizeHint());
    }
    const auto* const pDeleteButton =
            pPopup->findChild<QPushButton*>(QStringLiteral("CueDeleteButton"));
    ASSERT_TRUE(pDeleteButton);
    EXPECT_EQ(QSize(26, 52), pDeleteButton->sizeHint());
}

TEST_F(WHotcueButtonTest, ShiftRightClickDeletesTheHotcueWithoutMenu) {
    setHotcue();
    rightClick(Qt::ShiftModifier);
    EXPECT_TRUE(m_pTrack->getCuePoints().isEmpty());
    EXPECT_TRUE(popups().isEmpty());
}

TEST_F(WHotcueButtonTest, DestroyedWhileCueMenuIsOpen) {
    setHotcue();
    rightClick();
    ASSERT_EQ(1, popups().size());
    const QPointer<WCueMenuPopup> pPopup = popups().constFirst();
    ASSERT_TRUE(pPopup->isVisible());
    m_pParent.reset();
    EXPECT_TRUE(pPopup.isNull());
    EXPECT_EQ(nullptr, QApplication::activePopupWidget());
}

} // namespace
