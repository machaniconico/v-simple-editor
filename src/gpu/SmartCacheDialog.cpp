#include "SmartCacheDialog.h"
#include "GpuShaderPipeline.h"
#include "GpuSmartRenderCache.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QVBoxLayout>

SmartCacheDialog::SmartCacheDialog(Timeline *timeline, QWidget *parent)
    : QDialog(parent)
    , m_timeline(timeline)
{
    setWindowTitle(QStringLiteral("GPU スマートレンダーキャッシュ管理"));
    setObjectName(QStringLiteral("SmartCacheDialog"));
    setMinimumWidth(480);

    auto *root = new QVBoxLayout(this);
    auto *form = new QFormLayout();

    m_gpuStatusLabel = new QLabel(this);
    m_gpuStatusLabel->setObjectName(QStringLiteral("smartcache_gpu_status_label"));
    m_entriesLabel = new QLabel(this);
    m_entriesLabel->setObjectName(QStringLiteral("smartcache_entries_label"));
    m_hitRateLabel = new QLabel(this);
    m_hitRateLabel->setObjectName(QStringLiteral("smartcache_hitrate_label"));

    m_usageBar = new QProgressBar(this);
    m_usageBar->setObjectName(QStringLiteral("smartcache_usage_bar"));
    m_usageBar->setRange(0, 100);

    m_budgetCombo = new QComboBox(this);
    m_budgetCombo->setObjectName(QStringLiteral("smartcache_budget_combo"));
    m_budgetCombo->addItem(QStringLiteral("256 MB"), 256);
    m_budgetCombo->addItem(QStringLiteral("512 MB (推奨)"), 512);
    m_budgetCombo->addItem(QStringLiteral("1024 MB (1 GB)"), 1024);
    m_budgetCombo->addItem(QStringLiteral("2048 MB (2 GB)"), 2048);
    {
        const int curMb = budgetMb();
        int initialIdx = -1;
        for (int i = 0; i < m_budgetCombo->count(); ++i) {
            if (m_budgetCombo->itemData(i).toInt() == curMb) {
                initialIdx = i;
                break;
            }
        }
        if (initialIdx < 0 && curMb > 0) {
            m_budgetCombo->addItem(QStringLiteral("%1 MB").arg(curMb), curMb);
            initialIdx = m_budgetCombo->count() - 1;
        }
        m_budgetCombo->setCurrentIndex(initialIdx >= 0 ? initialIdx : 1);
    }

    form->addRow(QStringLiteral("GPU シェーダーパイプライン:"), m_gpuStatusLabel);
    form->addRow(QStringLiteral("キャッシュ済みフレーム:"), m_entriesLabel);
    form->addRow(QStringLiteral("ヒット率 / 統計:"), m_hitRateLabel);
    form->addRow(QStringLiteral("メモリ使用率:"), m_usageBar);
    form->addRow(QStringLiteral("メモリ上限:"), m_budgetCombo);
    root->addLayout(form);

    auto *btnRow = new QHBoxLayout();
    auto *prefetchBtn = new QPushButton(QStringLiteral("タイムライン先頭 15F プリフェッチ"), this);
    prefetchBtn->setObjectName(QStringLiteral("smartcache_prefetch_btn"));
    auto *clearBtn = new QPushButton(QStringLiteral("キャッシュクリア"), this);
    clearBtn->setObjectName(QStringLiteral("smartcache_clear_btn"));
    auto *refreshBtn = new QPushButton(QStringLiteral("更新"), this);
    btnRow->addWidget(prefetchBtn);
    btnRow->addWidget(clearBtn);
    btnRow->addWidget(refreshBtn);
    btnRow->addStretch();
    root->addLayout(btnRow);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    root->addWidget(buttons);

    connect(m_budgetCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &SmartCacheDialog::onBudgetChanged);
    connect(prefetchBtn, &QPushButton::clicked, this, &SmartCacheDialog::onPrefetchClicked);
    connect(clearBtn, &QPushButton::clicked, this, &SmartCacheDialog::onClearClicked);
    connect(refreshBtn, &QPushButton::clicked, this, &SmartCacheDialog::refreshStats);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    refreshStats();
}

void SmartCacheDialog::refreshStats()
{
    const auto st = gpupipe::GpuSmartRenderCache::instance().stats();
    const double usedMb = static_cast<double>(st.usedBytes) / (1024.0 * 1024.0);
    const double maxMb = static_cast<double>(st.maxBytes) / (1024.0 * 1024.0);
    const int pct = (st.maxBytes > 0) ? qBound(0, static_cast<int>((st.usedBytes * 100) / st.maxBytes), 100) : 0;

    if (m_gpuStatusLabel)
        m_gpuStatusLabel->setText(gpupipe::gpuShaderPipeEnabled() ? QStringLiteral("ON (D3D11 Compute)") : QStringLiteral("OFF (CPU SSOT)"));
    if (m_entriesLabel)
        m_entriesLabel->setText(QStringLiteral("%1 frames (%2 MB / %3 MB)")
                                    .arg(st.entryCount)
                                    .arg(usedMb, 0, 'f', 1)
                                    .arg(maxMb, 0, 'f', 0));
    if (m_hitRateLabel)
        m_hitRateLabel->setText(QStringLiteral("%1% (hits=%2, misses=%3, evictions=%4)")
                                    .arg(st.hitRate() * 100.0, 0, 'f', 1)
                                    .arg(st.hits)
                                    .arg(st.misses)
                                    .arg(st.evictions));
    if (m_usageBar)
        m_usageBar->setValue(pct);
}

void SmartCacheDialog::setBudgetMb(int mb)
{
    const int clamped = qBound(64, mb, 8192);
    gpupipe::GpuSmartRenderCache::instance().setMaxBytes(static_cast<qint64>(clamped) * 1024LL * 1024LL);
    if (m_budgetCombo) {
        for (int i = 0; i < m_budgetCombo->count(); ++i) {
            if (m_budgetCombo->itemData(i).toInt() == clamped) {
                m_budgetCombo->setCurrentIndex(i);
                break;
            }
        }
    }
    refreshStats();
}

int SmartCacheDialog::budgetMb() const
{
    return static_cast<int>(gpupipe::GpuSmartRenderCache::instance().maxBytes() / (1024LL * 1024LL));
}

int SmartCacheDialog::prefetchAhead(qint64 startUs, int frameCount, double fps, const QSize &outSize)
{
    if (!m_timeline)
        return 0;
    const int n = gpupipe::GpuSmartRenderCache::instance().prefetchFrames(m_timeline, startUs, frameCount, fps, outSize);
    refreshStats();
    return n;
}

void SmartCacheDialog::clearCache()
{
    gpupipe::GpuSmartRenderCache::instance().clear();
    refreshStats();
}

void SmartCacheDialog::onBudgetChanged(int index)
{
    if (!m_budgetCombo || index < 0)
        return;
    const int mb = m_budgetCombo->itemData(index).toInt();
    if (mb > 0) {
        gpupipe::GpuSmartRenderCache::instance().setMaxBytes(static_cast<qint64>(mb) * 1024LL * 1024LL);
        refreshStats();
    }
}

void SmartCacheDialog::onPrefetchClicked()
{
    prefetchAhead(0, 15, 30.0, QSize(640, 360));
}

void SmartCacheDialog::onClearClicked()
{
    clearCache();
}
