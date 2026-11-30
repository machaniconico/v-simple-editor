#pragma once
#include <QDialog>
#include <QKeySequence>

namespace shortcut { class ShortcutManager; }

class QComboBox;
class QLabel;
class QTableWidget;
class QLineEdit;
class QPushButton;

class ShortcutCustomizeDialog : public QDialog {
    Q_OBJECT
public:
    explicit ShortcutCustomizeDialog(shortcut::ShortcutManager* mgr,
                                     QWidget* parent = nullptr);

    // Wave 69: Programmatic JSON keymap file I/O & conflict status
    bool exportKeymapToFile(const QString& filePath, QString* errorOut = nullptr) const;
    int  importKeymapFromFile(const QString& filePath, bool clearConflicts = true,
                              QString* errorOut = nullptr);
    int  conflictCount() const;

private slots:
    void onPresetChanged(int comboIndex);
    void onFilterTextChanged(const QString& filter);
    void onItemDoubleClicked(int row, int column);
    void onResetClicked();
    void onExportJsonClicked();
    void onImportJsonClicked();
    void onRowEditKeyChanged(int row, const QKeySequence& newSeq);

private:
    void rebuildTable();
    void refreshRow(int row);
    void updateConflictBanner();

    shortcut::ShortcutManager* m_mgr          = nullptr;
    QComboBox*                 m_presetCombo  = nullptr;
    QLineEdit*                 m_filterEdit   = nullptr;
    QLabel*                    m_conflictBanner = nullptr;
    QTableWidget*              m_table        = nullptr;
    QPushButton*               m_exportButton = nullptr;
    QPushButton*               m_importButton = nullptr;
    QPushButton*               m_resetButton  = nullptr;
    QPushButton*               m_closeButton  = nullptr;

    QString                    m_currentFilter;
};
