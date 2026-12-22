#pragma once

#include "AiEditPresets.h"
#include <QDialog>
#include <functional>

class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;

class EditStyleManagerDialog : public QDialog {
    Q_OBJECT
public:
    explicit EditStyleManagerDialog(QWidget *parent = nullptr, const QString &selectedId = {});

    void reject() override;

signals:
    void stylesChanged();

private:
    friend int runMcpSelftest();
    void reload(const QString &id, bool preserveForm = false);
    ai_edit::EditStylePreset formStyle() const;
    bool isDirty() const;
    void confirm(const QString &title, const QString &message, const QString &action,
                 std::function<void()> proceed);
    void discardThen(std::function<void()> proceed);
    void showStyle(const ai_edit::EditStylePreset &style, bool draft);
    void createDraft(bool duplicate);
    void saveStyle();
    void confirmDelete();
    void exchange(bool importing, QString path = {});

    QList<ai_edit::EditStylePreset> m_styles;
    ai_edit::EditStylePreset m_initial;
    int m_row = -1;
    QListWidget *m_list;
    QLabel *m_hint, *m_status;
    QLineEdit *m_id, *m_name, *m_tagline;
    QPlainTextEdit *m_cut, *m_color, *m_transition, *m_audio, *m_avoid, *m_tools;
    QPushButton *m_duplicate, *m_delete, *m_save;
};
