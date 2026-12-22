#include "AssetSearchSettingsDialog.h"
#include "AssetSearchService.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QGridLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>

AssetSearchSettingsDialog::AssetSearchSettingsDialog(QWidget *parent) : QDialog(parent)
{
    using namespace asset_search;
    auto settings = AssetSearchSettings::load();
    setWindowTitle("素材設定");
    auto *layout = new QVBoxLayout(this);
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *body = new QWidget;
    auto *sections = new QVBoxLayout(body);
    sections->setContentsMargins(0, 0, 0, 0);
    scroll->setWidget(body);
    layout->addWidget(scroll);
    auto group = [sections](const QString &title) {
        auto *box = new QGroupBox(title);
        sections->addWidget(box);
        return new QGridLayout(box);
    };
    auto check = [](const QString &name, bool on) {
        auto *box = new QCheckBox(name);
        box->setAccessibleName(name);
        box->setChecked(on);
        return box;
    };
    auto *local = group("PC内の許可フォルダ");
    auto *enableLocal = check("PC内素材の検索を許可", settings.enableLocalSearch);
    local->addWidget(enableLocal, 0, 0, 1, 2);
    local->addWidget(new QLabel("プロジェクト、登録素材、VFX 以外の検索先を追加できます。"), 1, 0, 1, 2);
    auto *dirs = new QListWidget;
    dirs->setAccessibleName("検索を許可したフォルダ");
    dirs->addItems(settings.allowedLocalDirs);
    dirs->setFixedHeight(fontMetrics().height() * 5);
    auto *add = new QPushButton("追加…");
    auto *remove = new QPushButton("削除");
    add->setAccessibleName("許可フォルダを追加");
    remove->setAccessibleName("許可フォルダから削除");
    local->addWidget(dirs, 2, 0, 2, 1);
    local->addWidget(add, 2, 1);
    local->addWidget(remove, 3, 1);
    remove->setEnabled(false);
    connect(dirs, &QListWidget::currentRowChanged, this, [remove](int row) { remove->setEnabled(row >= 0); });
    connect(add, &QPushButton::clicked, this, [this, dirs] {
        const auto dir = QFileDialog::getExistingDirectory(this, "検索を許可するフォルダ");
        if (!dir.isEmpty() && dirs->findItems(dir, Qt::MatchFixedString).isEmpty()) {
            dirs->addItem(dir);
            dirs->setCurrentRow(dirs->count() - 1);
        }
    });
    connect(remove, &QPushButton::clicked, this, [dirs] { delete dirs->takeItem(dirs->currentRow()); });

    auto *policy = group("外部検索ポリシー");
    auto *external = check("外部素材の検索を許可", settings.enableExternalSearch);
    auto *paid = check("有料プロバイダも許可", settings.allowPaidProviders);
    auto *automatic = check("外部素材の自動ダウンロードを許可", settings.allowAutoDownload);
    policy->addWidget(external, 0, 0);
    policy->addWidget(paid, 0, 1);
    policy->addWidget(automatic, 1, 0, 1, 2);
    auto *notice = new QLabel("オンにすると、AI が確認なしで素材を保存し、タイムラインに配置できます。利用条件と料金をご確認ください。");
    notice->setWordWrap(true);
    automatic->setAccessibleDescription(notice->text());
    policy->addWidget(notice, 2, 0, 1, 2);

    auto *providers = group("プロバイダと API キー");
    providers->setColumnStretch(1, 1);
    QMap<QString, QCheckBox *> enabled;
    QMap<QString, QLineEdit *> keys;
    int row = 0;
    const auto provider = [&](const QString &id, const QString &label, bool needsKey) {
        auto *toggle = check(label, settings.providers.value(id).enabled);
        enabled[id] = toggle;
        providers->addWidget(toggle, row, 0);
        if (needsKey) {
            auto *key = new QLineEdit(settings.providers.value(id).apiKey);
            key->setEchoMode(QLineEdit::Password);
            key->setAccessibleName(label + " API キー");
            key->setPlaceholderText(id == "shutterstock" ? "Bearer トークン" : "API キー");
            keys[id] = key;
            providers->addWidget(key, row, 1);
        } else providers->addWidget(new QLabel("キー不要"), row, 1);
        ++row;
    };
    provider("openverse", "Openverse", false);
    provider("wikimedia", "Wikimedia Commons", false);
    provider("pexels", "Pexels", true);
    provider("pixabay", "Pixabay", true);
    provider("freesound", "Freesound", true);
    provider("shutterstock", "Shutterstock（有料）", true);
    provider("custom_paid", "カスタム有料 API", true);
    auto *url = new QLineEdit(settings.providers.value("custom_paid").baseUrl);
    url->setAccessibleName("カスタム有料 API の検索 URL");
    url->setPlaceholderText("https://…");
    providers->addWidget(new QLabel("カスタム検索 URL"), row, 0);
    providers->addWidget(url, row, 1);
    sections->addStretch();

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, this, [=]() mutable {
        settings.allowedLocalDirs.clear();
        for (int i = 0; i < dirs->count(); ++i) settings.allowedLocalDirs << dirs->item(i)->text();
        settings.enableLocalSearch = enableLocal->isChecked();
        settings.enableExternalSearch = external->isChecked();
        settings.allowPaidProviders = paid->isChecked();
        settings.allowAutoDownload = automatic->isChecked();
        for (const auto &id : enabled.keys()) {
            settings.providers[id].enabled = enabled.value(id)->isChecked();
            if (keys.contains(id)) settings.providers[id].apiKey = keys.value(id)->text().trimmed();
        }
        settings.providers["custom_paid"].baseUrl = url->text().trimmed();
        settings.save();
        accept();
    });
    resize(540, 680);
}
