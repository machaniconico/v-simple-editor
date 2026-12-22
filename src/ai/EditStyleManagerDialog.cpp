#include "EditStyleManagerDialog.h"

#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QSet>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <utility>

using namespace ai_edit;

EditStyleManagerDialog::EditStyleManagerDialog(QWidget *parent, const QString &selectedId)
    : QDialog(parent)
{
    setWindowTitle("編集スタイルを管理");
    auto *layout = new QVBoxLayout(this);
    auto *scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    auto *body = new QWidget;
    auto *sections = new QVBoxLayout(body);
    sections->setContentsMargins(0, 0, 0, 0);
    scroll->setWidget(body);
    layout->addWidget(scroll, 1);
    auto group = [sections](const QString &title) {
        auto *box = new QGroupBox(title);
        sections->addWidget(box);
        return new QVBoxLayout(box);
    };
    auto button = [](const QString &text, const QString &key) {
        auto *b = new QPushButton(text);
        b->setObjectName("EditStyle" + key);
        b->setAccessibleName(text);
        b->setAutoDefault(false);
        return b;
    };
    auto message = [] {
        auto *label = new QLabel;
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
        label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        return label;
    };
    auto *catalog = group("スタイル一覧");
    m_list = new QListWidget;
    m_list->setAccessibleName("編集スタイル一覧");
    m_list->setFixedHeight(fontMetrics().height() * 6);
    catalog->addWidget(m_list);
    m_hint = message();
    m_hint->setObjectName("EditStyleCatalogHint");
    catalog->addWidget(m_hint);
    auto *actions = new QHBoxLayout;
    auto *create = button("新規作成", "Create");
    m_duplicate = button("複製", "Duplicate");
    actions->addWidget(create);
    actions->addWidget(m_duplicate);
    catalog->addLayout(actions);

    auto *info = group("基本情報");
    auto field = [](QVBoxLayout *box, QWidget *editor, const QString &label, const QString &key) {
        auto *caption = new QLabel(label);
        caption->setBuddy(editor);
        caption->setWordWrap(true);
        editor->setObjectName("EditStyle" + key);
        editor->setAccessibleName(label);
        box->addWidget(caption);
        box->addWidget(editor);
    };
    m_id = new QLineEdit;
    field(info, m_id, "ID（保存後は変更不可）", "Id");
    auto *rule = message();
    rule->setText("英字で始め、半角英数字と _ で48文字以内。英大文字は小文字になります。");
    info->addWidget(rule);
    m_name = new QLineEdit;
    field(info, m_name, "スタイル名（必須）", "Name");
    m_tagline = new QLineEdit;
    field(info, m_tagline, "短い説明", "Tagline");
    auto *guides = group("編集方針");
    auto guide = [&](const QString &label, const QString &key) {
        auto *editor = new QPlainTextEdit;
        editor->setTabChangesFocus(true);
        editor->setFixedHeight(fontMetrics().height() * 3 + 12);
        field(guides, editor, label, key);
        return editor;
    };
    m_cut = guide("カット", "Cut");
    m_color = guide("色調", "Color");
    m_transition = guide("場面転換", "Transition");
    m_audio = guide("音声", "Audio");
    m_avoid = guide("避けたいこと", "Avoid");
    m_tools = guide("推奨ツール（1行に1件）", "Tools");
    auto *exchangeGroup = group("JSON ファイル");
    auto *load = button("JSONインポート…", "Import");
    auto *exportButton = button("JSONエクスポート…", "Export");
    exchangeGroup->addWidget(load);
    exchangeGroup->addWidget(exportButton);
    sections->addStretch();

    m_status = message();
    m_status->setObjectName("EditStyleStatus");
    m_status->setAccessibleName("保存結果とエラー");
    layout->addWidget(m_status);
    auto *footer = new QHBoxLayout;
    m_delete = button("削除", "Delete");
    m_save = button("保存", "Save");
    auto *dismiss = button("閉じる", "Close");
    footer->addWidget(m_delete);
    footer->addStretch();
    footer->addWidget(m_save);
    footer->addWidget(dismiss);
    layout->addLayout(footer);
    setTabOrder(m_list, create);
    setTabOrder(create, m_duplicate);
    setTabOrder(m_duplicate, m_id);
    setTabOrder(m_tools, load);
    setTabOrder(load, exportButton);
    setTabOrder(exportButton, m_delete);
    setTabOrder(m_delete, m_save);
    setTabOrder(m_save, dismiss);

    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row < 0 || row == m_row) return;
        discardThen([this, row] {
            const QSignalBlocker blocked(m_list);
            m_list->setCurrentRow(row);
            showStyle(m_styles.at(row), false);
        });
    });
    connect(create, &QPushButton::clicked, this, [this] {
        discardThen([this] { createDraft(false); });
    });
    connect(m_duplicate, &QPushButton::clicked, this, [this] {
        discardThen([this] { createDraft(true); });
    });
    connect(m_save, &QPushButton::clicked, this, &EditStyleManagerDialog::saveStyle);
    connect(m_delete, &QPushButton::clicked, this, &EditStyleManagerDialog::confirmDelete);
    connect(load, &QPushButton::clicked, this, [this] { exchange(true); });
    connect(exportButton, &QPushButton::clicked, this, [this] { exchange(false); });
    connect(dismiss, &QPushButton::clicked, this, &EditStyleManagerDialog::reject);
    resize(480, 680);
    reload(selectedId);
    m_list->setFocus();
}

void EditStyleManagerDialog::reload(const QString &id, bool preserveForm)
{
    QString error;
    const auto customs = loadCustomEditStyles(&error);
    m_styles = builtInEditStylePresets() + customs;
    const QSignalBlocker blocked(m_list);
    m_list->clear();
    int selected = preserveForm ? -1 : 0;
    for (const auto &style : m_styles) {
        if (style.id == id) selected = m_list->count();
        m_list->addItem((style.isCustom ? "[カスタム] " : "[標準] ") + style.name + "  (" + style.id + ")");
    }
    m_list->setCurrentRow(selected);
    m_hint->setText(!error.isEmpty() ? error : customs.isEmpty()
        ? "カスタムスタイルはまだありません。新規作成するか、標準スタイルを複製してください。"
        : "標準スタイルは読み取り専用です。複製して編集できます。");
    if (preserveForm) {
        m_row = selected;
        m_duplicate->setEnabled(selected >= 0);
        m_delete->setEnabled(selected >= 0 && m_styles.at(selected).isCustom);
    } else {
        showStyle(m_styles.at(selected), false);
    }
}

void EditStyleManagerDialog::showStyle(const EditStylePreset &p, bool draft)
{
    const bool editable = draft || p.isCustom;
    m_status->clear();
    m_id->setText(p.id);
    m_id->setReadOnly(!draft);
    m_name->setText(p.name);
    m_tagline->setText(p.tagline);
    m_name->setReadOnly(!editable);
    m_tagline->setReadOnly(!editable);
    m_cut->setPlainText(p.cuttingGuide);
    m_color->setPlainText(p.colorGuide);
    m_transition->setPlainText(p.transitionGuide);
    m_audio->setPlainText(p.audioGuide);
    m_avoid->setPlainText(p.avoidGuide);
    m_tools->setPlainText(p.recommendedTools.join('\n'));
    for (auto *editor : {m_cut, m_color, m_transition, m_audio, m_avoid, m_tools})
        editor->setReadOnly(!editable);
    m_duplicate->setEnabled(!draft);
    m_delete->setEnabled(!draft && editable);
    m_save->setEnabled(editable);
    m_row = m_list->currentRow();
    m_initial = formStyle();
}

void EditStyleManagerDialog::createDraft(bool duplicate)
{
    EditStylePreset draft;
    if (duplicate) {
        draft = m_styles.at(m_row);
        draft.name += " のコピー";
    }
    QSet<QString> used;
    for (const auto &style : m_styles) used.insert(style.id);
    int suffix = 1;
    do {
        draft.id = QStringLiteral("custom_%1").arg(suffix++);
    } while (used.contains(draft.id));
    m_list->setCurrentRow(-1);
    showStyle(draft, true);
    m_name->setFocus();
    m_name->selectAll();
}

EditStylePreset EditStyleManagerDialog::formStyle() const
{
    return {m_id->text(), m_name->text(), m_tagline->text(), m_cut->toPlainText(), m_color->toPlainText(),
        m_transition->toPlainText(), m_audio->toPlainText(), m_avoid->toPlainText(),
        m_tools->toPlainText().split('\n')};
}

bool EditStyleManagerDialog::isDirty() const
{
    return !(formStyle() == m_initial);
}

void EditStyleManagerDialog::discardThen(std::function<void()> proceed)
{
    if (!isDirty()) {
        proceed();
        return;
    }
    // A row change has already moved the list cursor. Keep it on the draft until confirmed.
    if (m_list->currentRow() != m_row) {
        const QSignalBlocker blocked(m_list);
        m_list->setCurrentRow(m_row);
    }
    confirm("変更を破棄", "保存していない変更を破棄しますか？", "破棄", std::move(proceed));
}

void EditStyleManagerDialog::reject()
{
    discardThen([this] { QDialog::reject(); });
}

void EditStyleManagerDialog::saveStyle()
{
    auto style = formStyle();
    const auto id = style.id.trimmed();
    if (!m_id->isReadOnly() && findEditStylePreset(id.toLower())) {
        m_status->setText("この ID は使用中です。別の ID を指定してください。");
        m_id->setFocus();
        return;
    }
    style.recommendedTools.removeAll(QString());
    QString error;
    if (!upsertCustomEditStyle(style, &error)) {
        m_status->setText(error);
        return;
    }
    reload(id.toLower());
    emit stylesChanged();
    m_status->setText("保存しました。");
}

void EditStyleManagerDialog::confirm(const QString &title, const QString &message, const QString &action,
                                     std::function<void()> proceed)
{
    auto *box = new QMessageBox(QMessageBox::Warning, title, message,
        QMessageBox::Yes | QMessageBox::Cancel, this);
    box->setTextFormat(Qt::PlainText);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setDefaultButton(QMessageBox::Cancel);
    box->button(QMessageBox::Yes)->setText(action);
    box->button(QMessageBox::Cancel)->setText("キャンセル");
    connect(box, &QMessageBox::finished, this, [proceed = std::move(proceed)](int result) {
        if (result == QMessageBox::Yes) proceed();
    });
    box->open();
}

void EditStyleManagerDialog::confirmDelete()
{
    const auto style = m_styles.value(m_row);
    if (!style.isCustom) return;
    confirm("スタイルを削除",
        QStringLiteral("「%1」を削除しますか？ この操作は取り消せません。").arg(style.name),
        "削除", [this, style] {
        QString error;
        if (!removeCustomEditStyle(style.id, &error)) {
            m_status->setText(error);
            return;
        }
        reload("free_creative");
        emit stylesChanged();
        m_list->setFocus();
    });
}

void EditStyleManagerDialog::exchange(bool importing, QString path)
{
    const QString filter = "JSON (*.json)";
    QString error;
    if (importing) {
        if (path.isEmpty()) path = QFileDialog::getOpenFileName(this, "スタイルを追加", {}, filter);
        if (path.isEmpty()) return;
        QFile file(path);
        const bool opened = file.open(QIODevice::ReadOnly);
        const auto bytes = opened ? file.readAll() : QByteArray{};
        int count = 0;
        if (!opened || file.error() != QFileDevice::NoError) error = file.errorString();
        else if (importCustomEditStylesJson(bytes, &count, &error)) {
            if (count) {
                reload(m_styles.value(m_row).id, isDirty());
                emit stylesChanged();
            }
            m_status->setText(QStringLiteral("%1件追加しました。").arg(count));
            return;
        }
    } else {
        if (path.isEmpty()) path = QFileDialog::getSaveFileName(this, "スタイルを書き出す", "styles.json", filter);
        if (path.isEmpty()) return;
        const QFileInfo source(customEditStylesFilePath()), destination(path);
#ifdef Q_OS_WIN
        constexpr auto sensitivity = Qt::CaseInsensitive;
#else
        constexpr auto sensitivity = Qt::CaseSensitive;
#endif
        if (source.absoluteFilePath().compare(destination.absoluteFilePath(), sensitivity) == 0
            || (source.exists() && destination.exists() && source == destination)) {
            m_status->setText("編集中の保存先とは別のファイルを選んでください。");
            return;
        }
        const auto bytes = exportCustomEditStylesJson(&error);
        if (error.isEmpty()) {
            QSaveFile file(path);
            file.setDirectWriteFallback(false);
            if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
                error = file.errorString();
            else {
                m_status->setText("書き出しました。");
                return;
            }
        }
    }
    m_status->setText(error);
}
