#pragma once

#include <QDialog>
#include <QFrame>

class QCheckBox;
class QLabel;

QString formatRichToolTip(const QString &title, const QString &description, const QString &hint);

struct ToolGuide {
    QString title;
    QString description;
    QString hint;

    static ToolGuide textTool();
    static ToolGuide workspace(const QString &name);
};

class FeatureGuideDialog : public QDialog
{
    Q_OBJECT
public:
    explicit FeatureGuideDialog(QWidget *parent = nullptr);
};

class ToolGuidePopup : public QFrame
{
    Q_OBJECT
public:
    explicit ToolGuidePopup(QWidget *parent);
    void showGuide(const ToolGuide &guide);
    void reposition();

signals:
    void disableRequested();

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    QLabel *m_title;
    QLabel *m_description;
    QLabel *m_hint;
    QCheckBox *m_dontShow;
};
