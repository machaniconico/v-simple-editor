#pragma once

#include <QDialog>
#include <QSize>

class QComboBox;
class QLabel;
class QProgressBar;
class Timeline;

class SmartCacheDialog : public QDialog
{
    Q_OBJECT

public:
    explicit SmartCacheDialog(Timeline *timeline = nullptr, QWidget *parent = nullptr);

    void setTimeline(Timeline *timeline) { m_timeline = timeline; }
    void refreshStats();
    void setBudgetMb(int mb);
    int budgetMb() const;
    int prefetchAhead(qint64 startUs = 0, int frameCount = 15, double fps = 30.0,
                      const QSize &outSize = QSize(640, 360));
    void clearCache();

private slots:
    void onBudgetChanged(int index);
    void onPrefetchClicked();
    void onClearClicked();

private:
    Timeline *m_timeline = nullptr;
    QLabel *m_gpuStatusLabel = nullptr;
    QLabel *m_entriesLabel = nullptr;
    QLabel *m_hitRateLabel = nullptr;
    QProgressBar *m_usageBar = nullptr;
    QComboBox *m_budgetCombo = nullptr;
};
