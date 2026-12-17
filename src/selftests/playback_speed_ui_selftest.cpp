#include "../MainWindow.h"
#include "../VideoPlayer.h"
#include "SelftestGate.h"

#include <QAction>
#include <QApplication>
#include <QDoubleSpinBox>
#include <QKeyEvent>
#include <QLabel>
#include <QLayout>
#include <QMenu>
#include <QPushButton>
#include <QStatusBar>
#include <QToolButton>

#include <cmath>

int runPlaybackSpeedUiSelftest()
{
    selftest::GateTally tally;

    MainWindow window;
    // ステータスバーの表示/非表示を検証するため、画面に出さずに show する。
    window.setAttribute(Qt::WA_DontShowOnScreen);
    window.show();

    VideoPlayer *player = window.m_player;
    auto *button = window.findChild<QToolButton *>(QStringLiteral("StatusPlaybackSpeedButton"));
    if (!player || !button) {
        tally.gate(1, false, "StatusPlaybackSpeedButton or VideoPlayer is missing");
        return tally.finish("playback-speed-ui");
    }

    const auto shows = [&](double speed, const char *text) {
        return std::abs(player->playbackSpeed() - speed) < 1e-9
            && button->text() == QLatin1String(text);
    };
    const auto state = [&]() { return button->property("speedState").toString(); };
    const auto openMenu = [&]() -> QMenu * {
        button->click();
        auto *menu = window.findChild<QMenu *>(QStringLiteral("PlaybackSpeedMenu"),
                                               Qt::FindDirectChildrenOnly);
        // 生成されただけで開いていないメニューは失敗扱いにする。
        return menu && menu->isVisible() ? menu : nullptr;
    };
    const auto presetAction = [](QMenu *menu, const char *speed) -> QAction * {
        return menu ? menu->findChild<QAction *>(
                          QStringLiteral("PlaybackSpeedPreset_") + QLatin1String(speed))
                    : nullptr;
    };

    // G1: 常設ボタンが表示され、既定は 1.0x。
    tally.gate(1, button->isVisible() && shows(1.0, "Speed: 1.0x")
                      && state() == QLatin1String("normal"),
               button->text().toStdString());

    // G2: プリセット選択がプレイヤーとラベルの両方へ反映される。
    {
        struct Case { const char *action; double speed; const char *label; const char *state; };
        const Case cases[] = {
            {"0.25x", 0.25, "Speed: 0.25x", "forward"},
            {"1.5x", 1.5, "Speed: 1.5x", "forward"},
            {"4.0x", 4.0, "Speed: 4.0x", "forward"},
            {"-2.0x", -2.0, "Speed: -2.0x", "reverse"},
            {"1.0x", 1.0, "Speed: 1.0x", "normal"},
        };
        bool ok = true;
        std::string detail;
        for (const Case &c : cases) {
            QMenu *menu = openMenu();
            QAction *action = presetAction(menu, c.action);
            if (!action) {
                ok = false;
                detail += std::string("missing ") + c.action + "; ";
                continue;
            }
            action->trigger();
            const bool caseOk = shows(c.speed, c.label) && state() == QLatin1String(c.state)
                && action->isChecked();
            if (!caseOk) {
                ok = false;
                detail += std::string(c.action) + " -> " + button->text().toStdString() + "; ";
            }
            menu->close();
        }
        QMenu *menu = openMenu();
        QAction *current = presetAction(menu, "1.0x");
        ok = ok && current && current->isChecked();
        if (menu) menu->close();
        tally.gate(2, ok, detail);
    }

    // G3: プレイヤー側 (J/K/L と同じ経路) の変更がボタンと開いたメニューへ届く。
    {
        player->setPlaybackSpeed(0.75);
        const bool direct = shows(0.75, "Speed: 0.75x");
        // デコーダ未読込のため再生は始まらず、speedUp は 1.0x にする。
        player->speedUp();
        const bool up = shows(1.0, "Speed: 1.0x");
        player->speedDown();
        const bool down = shows(-1.0, "Speed: -1.0x") && state() == QLatin1String("reverse");
        QMenu *menu = openMenu();
        player->setPlaybackSpeed(-4.0);
        QAction *reverse4 = presetAction(menu, "-4.0x");
        QAction *reverse1 = presetAction(menu, "-1.0x");
        const bool live = shows(-4.0, "Speed: -4.0x") && reverse4 && reverse4->isChecked()
            && reverse1 && !reverse1->isChecked();
        if (menu) menu->close();
        tally.gate(3, direct && up && down && live, button->text().toStdString());
    }

    // G4: カスタム入力 (適用 / Enter / リセット) と範囲の丸め。
    {
        player->setPlaybackSpeed(1.0);
        const auto spinOf = [](QMenu *menu) {
            return menu ? menu->findChild<QDoubleSpinBox *>(
                              QStringLiteral("PlaybackSpeedCustomSpin"))
                        : nullptr;
        };
        const auto press = [](QMenu *menu, const char *name) {
            auto *target = menu ? menu->findChild<QPushButton *>(QLatin1String(name)) : nullptr;
            if (target) target->click();
            return target != nullptr;
        };

        QMenu *menu = openMenu();
        QDoubleSpinBox *spin = spinOf(menu);
        bool ok = spin != nullptr;
        if (ok) {
            spin->setValue(1.25);
            ok = press(menu, "PlaybackSpeedApplyButton") && shows(1.25, "Speed: 1.25x");
        }

        menu = openMenu();
        spin = spinOf(menu);
        if (spin) {
            spin->setValue(100.0);
            ok = ok && spin->value() == 16.0;
            spin->setValue(0.01);
            ok = ok && spin->value() == 0.25;
            spin->setValue(16.0);
            QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QApplication::sendEvent(spin, &enter);
            ok = ok && shows(16.0, "Speed: 16.0x");
        } else {
            ok = false;
        }

        // 16.0 以外から始め、範囲外入力を無視する実装が通らないようにする。
        player->setPlaybackSpeed(2.0);
        ok = ok && shows(2.0, "Speed: 2.0x");
        player->setPlaybackSpeed(100.0);
        ok = ok && shows(16.0, "Speed: 16.0x");

        // 逆再生中は符号を保ったまま適用する。
        player->setPlaybackSpeed(-2.0);
        menu = openMenu();
        spin = spinOf(menu);
        if (spin) {
            ok = ok && spin->value() == 2.0;
            spin->setValue(4.0);
            ok = press(menu, "PlaybackSpeedApplyButton") && ok && shows(-4.0, "Speed: -4.0x");
        } else {
            ok = false;
        }

        menu = openMenu();
        ok = press(menu, "PlaybackSpeedResetButton") && ok && shows(1.0, "Speed: 1.0x");
        tally.gate(4, ok, button->text().toStdString());
    }

    // G5: showMessage 中もボタンは左下に残り、メッセージはその右側に出る。
    {
        auto *message = window.findChild<QLabel *>(QStringLiteral("StatusMessageLabel"));
        const QString text = QStringLiteral("playback-speed-ui メッセージ");
        window.statusBar()->showMessage(text);
        if (window.statusBar()->layout())
            window.statusBar()->layout()->activate();
        const int buttonLeft = button->mapTo(window.statusBar(), QPoint(0, 0)).x();
        bool ok = message && button->isVisible() && message->isVisible()
            && message->text() == text && buttonLeft < 16
            && message->x() >= button->x() + button->width();
        window.statusBar()->clearMessage();
        ok = ok && message->text().isEmpty() && button->isVisible();
        tally.gate(5, ok, "buttonLeft=" + std::to_string(buttonLeft));
    }

    return tally.finish("playback-speed-ui");
}
