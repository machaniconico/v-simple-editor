#include "../MainWindow.h"
#include "../ShortcutManager.h"
#include "../Timeline.h"
#include "../gpu/GpuSmartRenderCache.h"
#include "../gpu/SmartCacheDialog.h"

#include <QAction>
#include <QComboBox>
#include <QDebug>
#include <QLabel>
#include <QProgressBar>

int runWave92SmartCacheUiSelftest()
{
    qInfo() << "=== Wave 92 GPU Smart Render Cache Manager UI Selftest ===";
    auto &cache = gpupipe::GpuSmartRenderCache::instance();
    cache.clear();
    cache.setMaxBytes(512LL * 1024 * 1024);

    int passed = 0;

    Timeline tl;
    tl.setProjectOutputConfig(256, 144, true, 30.0);
    Shape s;
    s.type = ShapeType::Rectangle;
    s.position = QPointF(128, 72);
    s.properties.size = QSizeF(256, 144);
    s.fill.enabled = true;
    s.fill.color = QColor(90, 140, 200, 255);
    s.stroke.enabled = false;
    ClipInfo c;
    c.inPoint = 0.0; c.outPoint = 2.0; c.duration = 2.0; c.speed = 1.0;
    c.shapes.append(s);
    tl.videoTracks().first()->addClip(c);

    SmartCacheDialog dlg(&tl);

    // G1: Controls exist with default 512 MB budget
    auto *entriesLbl = dlg.findChild<QLabel *>(QStringLiteral("smartcache_entries_label"));
    auto *hitLbl = dlg.findChild<QLabel *>(QStringLiteral("smartcache_hitrate_label"));
    auto *bar = dlg.findChild<QProgressBar *>(QStringLiteral("smartcache_usage_bar"));
    auto *combo = dlg.findChild<QComboBox *>(QStringLiteral("smartcache_budget_combo"));
    if (entriesLbl && hitLbl && bar && combo && dlg.budgetMb() == 512) {
        qInfo() << "[wave92] G1 PASS: SmartCacheDialog controls initialized (512 MB default)";
        ++passed;
    } else {
        qWarning() << "[wave92] G1 fail";
    }

    // G2: Prefetch 8 frames updates entry count & telemetry label
    const int nPref = dlg.prefetchAhead(0, 8, 30.0, QSize(256, 144));
    if (nPref == 8 && cache.stats().entryCount == 8
        && entriesLbl && entriesLbl->text().startsWith(QStringLiteral("8 frames"))) {
        qInfo() << "[wave92] G2 PASS: prefetchAhead cached 8 frames ->" << entriesLbl->text();
        ++passed;
    } else {
        qWarning() << "[wave92] G2 fail: nPref=" << nPref;
    }

    // G3: Subsequent renderOrFetch hits cache & updates hit rate > 0%
    cache.renderOrFetch(&tl, 0, QSize(256, 144));
    dlg.refreshStats();
    if (cache.stats().hits >= 1 && hitLbl && !hitLbl->text().startsWith(QStringLiteral("0.0%"))) {
        qInfo() << "[wave92] G3 PASS: hit rate telemetry updated ->" << hitLbl->text();
        ++passed;
    } else {
        qWarning() << "[wave92] G3 fail";
    }

    // G4: Changing budget to 1024 MB updates singleton maxBytes & combo
    dlg.setBudgetMb(1024);
    if (dlg.budgetMb() == 1024 && combo && combo->currentData().toInt() == 1024) {
        qInfo() << "[wave92] G4 PASS: budget updated to 1024 MB";
        ++passed;
    } else {
        qWarning() << "[wave92] G4 fail: budget=" << dlg.budgetMb();
    }

    // G5: Clear cache resets entries to 0 & progress bar to 0%
    dlg.clearCache();
    if (cache.stats().entryCount == 0 && bar && bar->value() == 0) {
        qInfo() << "[wave92] G5 PASS: clearCache reset entries=0, usageBar=0%";
        ++passed;
    } else {
        qWarning() << "[wave92] G5 fail";
    }

    // G6: Restore budget to 512 MB cleanly
    dlg.setBudgetMb(512);
    if (dlg.budgetMb() == 512) {
        qInfo() << "[wave92] G6 PASS: budget restored to 512 MB";
        ++passed;
    } else {
        qWarning() << "[wave92] G6 fail";
    }

    // G7: MainWindow Tools menu wires action_smart_cache_manager
    MainWindow win;
    auto *act = win.findChild<QAction *>(QStringLiteral("action_smart_cache_manager"));
    if (act && act->isEnabled()) {
        qInfo() << "[wave92] G7 PASS: MainWindow exposes action_smart_cache_manager";
        ++passed;
    } else {
        qWarning() << "[wave92] G7 fail: action_smart_cache_manager missing";
    }

    // G8: MainWindow live shortcut audit still has 0 conflicts
    if (shortcut::ShortcutManager::auditWidgetActions(&win).isEmpty()) {
        qInfo() << "[wave92] G8 PASS: MainWindow live shortcut conflicts = 0";
        ++passed;
    } else {
        qWarning() << "[wave92] G8 fail";
    }

    qInfo() << "=== Wave 92 Summary:" << passed << "/ 8 gates PASS ===";
    return (passed == 8) ? 0 : 1;
}
