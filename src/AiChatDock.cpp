#include "AiChatDock.h"
#include "ai/AssetSearchService.h"
#include "ai/AssetSearchSettingsDialog.h"
#include "ai/EditStyleManagerDialog.h"

#include "MainWindow.h"
#include "UndoManager.h"
#include "mcp/McpHttpServer.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QButtonGroup>
#include <QStackedWidget>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QRegularExpression>
#include <QDateTime>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QGridLayout>
#include <QResizeEvent>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QUuid>

#include <algorithm>
#include <limits>

namespace {

constexpr int kDefaultAiChatTimeoutMs = 120000;
constexpr int kModelRefreshDelayMs = 150;
constexpr qsizetype kClaudeRecentModelLimit = 5;
const auto kClaudeRecentModelsKey = QStringLiteral("aiChatClaudeRecentModels");
const auto kCodexCacheFile = QStringLiteral("models_cache.json");
const auto kCodexConfigFile = QStringLiteral("config.toml");
const QStringList kClaudeSettingsFiles{QStringLiteral("settings.json"),
                                      QStringLiteral("settings.local.json")};
QString codexHomeOverride;
QString claudeHomeOverride;

using Provider = AiChatDock::Provider;

QString plainToolTip(const QString &text)
{
    QString html = text.toHtmlEscaped();
    html.replace(QLatin1Char('\n'), QStringLiteral("<br>"));
    return QStringLiteral("<span style=\"white-space:pre\">%1</span>").arg(html);
}

QDir cliHome(Provider provider)
{
    const bool codex = provider == Provider::Codex;
    const QString &overridePath = codex ? codexHomeOverride : claudeHomeOverride;
    if (!overridePath.isEmpty())
        return QDir(overridePath);
    const QString path = qEnvironmentVariable(codex ? "CODEX_HOME" : "CLAUDE_CONFIG_DIR");
    return QDir(path.isEmpty()
        ? QDir::homePath() + (codex ? QStringLiteral("/.codex") : QStringLiteral("/.claude"))
        : path);
}

QJsonObject readModelJson(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

struct ModelOption {
    QString id;
    QString label;
};

QStringList configuredModels(Provider provider)
{
    if (provider == Provider::Codex)
        return {AiChatDock::codexConfiguredModel()};

    QStringList models;
    const QDir home = cliHome(provider);
    for (const auto &file : kClaudeSettingsFiles)
        models.append(readModelJson(home.filePath(file)).value(QStringLiteral("model")).toString().trimmed());
    return models;
}

QList<ModelOption> availableModels(Provider provider, const QStringList &configured)
{
    QList<ModelOption> options;
    const auto add = [&options](const QString &id, const QString &label = {}) {
        if (id.isEmpty() || std::any_of(options.cbegin(), options.cend(),
                                       [&id](const ModelOption &option) { return option.id == id; }))
            return;
        options.append(ModelOption{id, label.isEmpty() ? id : label});
    };
    if (provider == Provider::Claude) {
        add(QStringLiteral("sonnet"), QStringLiteral("Sonnet (最新)"));
        add(QStringLiteral("opus"), QStringLiteral("Opus (最新)"));
        add(QStringLiteral("haiku"), QStringLiteral("Haiku (最新)"));
        for (const auto &model : configured)
            add(model);
        add(qEnvironmentVariable("ANTHROPIC_MODEL").trimmed());
        const auto recent = QSettings("VSimpleEditor", "Preferences")
            .value(kClaudeRecentModelsKey).toStringList();
        for (const auto &model : recent)
            add(model.trimmed());
        return options;
    }

    struct CachedModel {
        ModelOption option;
        double priority;
    };
    QList<CachedModel> visible;
    const auto models = readModelJson(cliHome(provider).filePath(kCodexCacheFile))
        .value(QStringLiteral("models")).toArray();
    for (const auto &entry : models) {
        const auto model = entry.toObject();
        const auto id = model.value(QStringLiteral("slug")).toString().trimmed();
        if (id.isEmpty() || model.value(QStringLiteral("visibility")).toString() != QStringLiteral("list"))
            continue;
        visible.append(CachedModel{
            {id, model.value(QStringLiteral("display_name")).toString().trimmed()},
            model.value(QStringLiteral("priority")).toDouble(std::numeric_limits<double>::infinity())
        });
    }
    std::stable_sort(visible.begin(), visible.end(), [](const CachedModel &lhs, const CachedModel &rhs) {
        return lhs.priority < rhs.priority;
    });
    for (const auto &model : visible)
        add(model.option.id, model.option.label);
    if (options.isEmpty()) {
        add(QStringLiteral("gpt-6.3-astra"));
        add(QStringLiteral("gpt-6.2-sol"));
        add(QStringLiteral("gpt-6.1-terra"));
    }
    const auto catalogSize = options.size();
    add(configured.value(0).trimmed());
    if (options.size() > catalogSize)
        options.move(options.size() - 1, 0);
    return options;
}

bool containsUnsafeShellCharacter(const QString& value)
{
    return value.contains(QLatin1Char('"'))
        || value.contains(QLatin1Char('%'))
        || value.contains(QLatin1Char('!'))
        || value.contains(QLatin1Char('\r'))
        || value.contains(QLatin1Char('\n'));
}

// Reserve vertical space only for the active mode and its follow-up controls.
class EditModeStack final : public QStackedWidget
{
public:
    using QStackedWidget::QStackedWidget;
    QSize sizeHint() const override { return currentWidget() ? currentWidget()->sizeHint() : QSize(); }
    QSize minimumSizeHint() const override { return currentWidget() ? currentWidget()->minimumSizeHint() : QSize(); }
};

} // namespace

AiChatDock::ScopedCliHomeOverride::ScopedCliHomeOverride(const QString &codexHome,
                                                        const QString &claudeHome)
    : m_previousCodexHome(codexHomeOverride)
    , m_previousClaudeHome(claudeHomeOverride)
{
    codexHomeOverride = codexHome;
    claudeHomeOverride = claudeHome;
}

AiChatDock::ScopedCliHomeOverride::~ScopedCliHomeOverride()
{
    codexHomeOverride = m_previousCodexHome;
    claudeHomeOverride = m_previousClaudeHome;
}

AiChatDock::AiChatDock(MainWindow *mainWindow, mcp::McpHttpServer *server,
                       QWidget *parent)
    : QDockWidget(QStringLiteral("AI チャット"), parent)
    , m_mainWindow(mainWindow)
    , m_server(server)
{
    cleanupStaleConfigs();
    setObjectName(QStringLiteral("AiChatDock"));

    auto *content = new QWidget(this);
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(6);

    auto *session = new QHBoxLayout();
    m_newSessionButton = new QPushButton(QStringLiteral("新規会話"), content);
    m_newSessionButton->setObjectName("AiChatNewSessionButton");
    m_undoAiButton = new QPushButton(QStringLiteral("AI編集を戻す"), content);
    m_undoAiButton->setObjectName("AiChatUndoAiButton");
    resetAiUndo();
    m_statusLabel = new QLabel(QStringLiteral("待機中"), content);
    m_statusLabel->setObjectName(QStringLiteral("AiChatStatus"));
    session->addWidget(m_newSessionButton);
    session->addStretch();
    session->addWidget(m_statusLabel);
    session->addStretch();
    session->addWidget(m_undoAiButton);
    layout->addLayout(session);
    connect(m_newSessionButton, &QPushButton::clicked, this, [this] {
        m_sessionId.clear();
        setFollowUps(false, false);
        m_model.clear();
        m_log->clear();
        resetAiUndo();
        m_statusLabel->setText(QStringLiteral("待機中"));
        refreshConnectionStatus();
    });
    if (auto *tl = editorTimeline()) {
        connect(tl->undoManager(), &UndoManager::historyChanged, this, [this] {
            if (m_afterTurnId) resetAiUndo();
            if (m_modeStack) setFollowUps(false, false);
        });
    }
    connect(m_undoAiButton, &QPushButton::clicked, this, [this] {
        auto *tl = editorTimeline();
        const int steps = tl && tl->undoManager()->currentId() == m_afterTurnId ? m_turnSteps : 0;
        resetAiUndo();
        for (int i = 0; i < steps && tl->canUndo(); ++i)
            tl->undo();
    });

    m_log = new QPlainTextEdit(content);
    m_log->setReadOnly(true);
    m_log->setObjectName(QStringLiteral("AiChatLog"));
    layout->addWidget(m_log, 1);

    setupEditModes(layout);

    auto *assets = new QHBoxLayout;
    assets->setSpacing(6);
    m_localAssets = new QCheckBox("PC内素材", content);
    m_localAssets->setObjectName("AiChatLocalAssetsCheck");
    m_externalAssets = new QCheckBox("外部素材", content);
    m_externalAssets->setObjectName("AiChatExternalAssetsCheck");
    m_assetDirLabel = new QLabel(content);
    m_assetDirLabel->setObjectName(QStringLiteral("AiChatAssetDirLabel"));
    m_assetDirLabel->setAccessibleName(QStringLiteral("素材フォルダ"));
    m_assetDirLabel->setTextFormat(Qt::PlainText);
    m_assetDirLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_assetDirLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    m_assetDirLabel->installEventFilter(this);
    m_assetSettings = new QPushButton("素材設定…", content);
    m_assetSettings->setObjectName("AiChatAssetSettingsButton");
    assets->addWidget(m_localAssets);
    assets->addWidget(m_externalAssets);
    assets->addWidget(m_assetDirLabel, 1);
    assets->addWidget(m_assetSettings);
    layout->addLayout(assets);
    reloadAssets();
    connect(m_localAssets, &QCheckBox::toggled, m_assetDirLabel, &QLabel::setEnabled);
    connect(m_localAssets, &QCheckBox::toggled, this, [](bool on) {
        QSettings("VSimpleEditor", "Preferences").setValue("assetSearch/enableLocalSearch", on);
    });
    connect(m_externalAssets, &QCheckBox::toggled, this, [](bool on) {
        QSettings("VSimpleEditor", "Preferences").setValue("assetSearch/enableExternalSearch", on);
    });
    connect(m_assetSettings, &QPushButton::clicked, this, [this] {
        AssetSearchSettingsDialog dialog(this);
        if (dialog.exec() == QDialog::Accepted) reloadAssets();
    });

    m_input = new QPlainTextEdit(content);
    m_input->setObjectName(QStringLiteral("AiChatInput"));
    m_input->setAccessibleName("編集の指示");
    m_input->setTabChangesFocus(true);
    const auto updateHint = [this] {
        m_input->setPlaceholderText(editMode() == ai_edit::EditMode::Creative
            ? "追加の希望（空欄でも実行できます）" : "編集の指示を入力…");
    };
    connect(m_modeStack, &QStackedWidget::currentChanged, this, updateHint);
    updateHint();
    m_input->setFixedHeight(72);
    m_input->installEventFilter(this);
    layout->addWidget(m_input);

    auto *buttons = new QHBoxLayout();
    m_sendButton = new QPushButton(QStringLiteral("送信"), content);
    m_sendButton->setDefault(true);
    m_sendButton->setToolTip(QStringLiteral("Ctrl+Enter でも送信できます。"));
    m_stopButton = new QPushButton(QStringLiteral("停止"), content);
    m_stopButton->setEnabled(false);
    connect(m_sendButton, &QPushButton::clicked, this, &AiChatDock::sendPrompt);
    connect(m_stopButton, &QPushButton::clicked, this, &AiChatDock::stopProcess);
    m_attachContextCheck = new QCheckBox(QStringLiteral("編集情報を添付"), content);
    m_attachContextCheck->setObjectName("AiChatAttachContextCheck");
    m_attachContextCheck->setToolTip(QStringLiteral("再生位置、尺、トラック数、選択クリップなどを指示文の先頭に追加します。"));
    m_attachContextCheck->setChecked(QSettings("VSimpleEditor", "Preferences")
                                         .value("aiChatAttachContext", true).toBool());
    connect(m_attachContextCheck, &QCheckBox::toggled, this, [](bool checked) {
        QSettings("VSimpleEditor", "Preferences").setValue("aiChatAttachContext", checked);
    });
    buttons->addWidget(m_attachContextCheck);
    buttons->addStretch(1);
    setTabOrder(m_preciseButton, m_creativeButton);
    setTabOrder(m_creativeButton, m_recipeCombo);
    setTabOrder(m_recipeCombo, m_applyRecipeButton);
    setTabOrder(m_planFirst, m_executePlan);
    setTabOrder(m_intensity, m_scope);
    setTabOrder(m_scope, m_visualCheck);
    setTabOrder(m_refinements.last(), m_input);
    setTabOrder(m_input, m_attachContextCheck);
    setTabOrder(m_attachContextCheck, m_sendButton);
    buttons->addWidget(m_sendButton);
    buttons->addWidget(m_stopButton);
    layout->addLayout(buttons);

    // CLI とモデルを同じ行にまとめ、接続状態はその下に表示する。
    auto *connection = new QHBoxLayout();
    m_connectionLabel = new QLabel(content);
    m_connectionLabel->setObjectName(QStringLiteral("AiChatConnectionStatus"));
    m_connectionLabel->setTextFormat(Qt::PlainText);
    // A long unbroken model ID must not set the minimum width of the dock.
    m_connectionLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_providerCombo = new QComboBox(content);
    m_providerCombo->setObjectName(QStringLiteral("AiChatProviderCombo"));
    m_providerCombo->setAccessibleName(QStringLiteral("プロバイダー"));
    m_providerCombo->addItem(QStringLiteral("Claude Code"), QStringLiteral("claude"));
    m_providerCombo->addItem(QStringLiteral("Codex CLI"), QStringLiteral("codex"));
    m_providerCombo->setToolTip(QStringLiteral(
        "この Dock が起動する CLI。どちらもログイン済みのサブスク枠で動き、MCP でこのエディタを操作します。"));
    {
        QSettings settings(QStringLiteral("VSimpleEditor"), QStringLiteral("Preferences"));
        const QString saved = settings.value(QStringLiteral("aiChatProvider"),
                                             QStringLiteral("claude")).toString();
        m_provider = saved == QStringLiteral("codex") ? Provider::Codex : Provider::Claude;
        m_providerCombo->setCurrentIndex(m_provider == Provider::Codex ? 1 : 0);
    }
    m_modelCombo = new QComboBox(content);
    m_modelCombo->view()->installEventFilter(this);
    m_modelCombo->setObjectName("AiChatModelCombo");
    m_modelCombo->setAccessibleName(QStringLiteral("モデル"));
    m_modelCombo->setToolTip(QStringLiteral("次の送信で使うモデルを選びます。CLI ごとに保存されます。"));
    m_modelCombo->setMinimumContentsLength(1);
    m_modelCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_refreshModelsButton = new QToolButton(content);
    m_refreshModelsButton->setObjectName(QStringLiteral("AiChatRefreshModelsButton"));
    m_refreshModelsButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_refreshModelsButton->setText(QStringLiteral("更新"));
    m_refreshModelsButton->setAccessibleName(QStringLiteral("モデル一覧を更新"));
    m_refreshModelsButton->setFocusPolicy(Qt::StrongFocus);
    connect(m_refreshModelsButton, &QToolButton::clicked, this, [this] {
        m_modelStatusRefreshPending = true;
        refreshModels();
    });

    m_modelWatcher = new QFileSystemWatcher(this);
    m_modelRefreshTimer = new QTimer(this);
    m_modelRefreshTimer->setSingleShot(true);
    m_modelRefreshTimer->setInterval(kModelRefreshDelayMs);
    connect(m_modelWatcher, &QFileSystemWatcher::fileChanged, this, &AiChatDock::scheduleModelRefresh);
    connect(m_modelWatcher, &QFileSystemWatcher::directoryChanged, this, &AiChatDock::scheduleModelRefresh);
    connect(m_modelRefreshTimer, &QTimer::timeout, this, &AiChatDock::refreshModels);
    updateModelWatchPaths();
    reloadModels();
    connect(m_modelCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        QSettings("VSimpleEditor", "Preferences").setValue(modelSettingsKey(), m_modelCombo->currentData());
        m_model.clear();
        refreshConnectionStatus();
    });
    auto *models = new QHBoxLayout();
    models->setSpacing(6);
    m_modelCombo->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    models->addWidget(m_providerCombo);
    models->addWidget(m_modelCombo, 1);
    models->addWidget(m_refreshModelsButton);
    layout->addLayout(models);
    connect(m_providerCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this](int index) {
        const Provider next = m_providerCombo->itemData(index).toString()
                == QStringLiteral("codex") ? Provider::Codex : Provider::Claude;
        if (next != m_provider) {
            // セッション id とモデルは CLI ごとの値なので切替時に捨てる。
            m_provider = next;
            reloadModels();
            m_sessionId.clear();
            setFollowUps(false, false);
            m_model.clear();
        }
        QSettings settings(QStringLiteral("VSimpleEditor"), QStringLiteral("Preferences"));
        settings.setValue(QStringLiteral("aiChatProvider"),
                          m_provider == Provider::Codex ? QStringLiteral("codex")
                                                        : QStringLiteral("claude"));
        refreshConnectionStatus();
    });
    m_connectButton = new QPushButton(QStringLiteral("接続"), content);
    m_connectButton->setObjectName(QStringLiteral("AiChatConnectButton"));
    setTabOrder(m_providerCombo, m_modelCombo);
    setTabOrder(m_modelCombo, m_refreshModelsButton);
    setTabOrder(m_refreshModelsButton, m_connectButton);
    connect(m_connectButton, &QPushButton::clicked, this, &AiChatDock::toggleConnection);
    connection->addWidget(m_connectionLabel, 1);
    m_connectionLabel->setWordWrap(true);
    connection->addWidget(m_connectButton);
    layout->addLayout(connection);
    if (m_server) {
        connect(m_server, &mcp::McpHttpServer::started, this,
                [this](quint16) { refreshConnectionStatus(); });
        connect(m_server, &mcp::McpHttpServer::stopped, this,
                &AiChatDock::refreshConnectionStatus);
        connect(m_server, &mcp::McpHttpServer::clientInitialized, this,
                [this](const QString& name, const QString& version) {
            m_lastClientName = name;
            m_lastClientVersion = version;
            refreshConnectionStatus();
            appendLog(QStringLiteral("MCP クライアント接続: %1 %2").arg(name, version).trimmed(),
                      QColor(Qt::gray));
        });
        m_lastClientName = m_server->lastClientName();
        m_lastClientVersion = m_server->lastClientVersion();
    }
    refreshConnectionStatus();

    setWidget(content);
    setMinimumWidth(360);

    m_watchdog = new QTimer(this);
    m_watchdog->setSingleShot(true);
    connect(m_watchdog, &QTimer::timeout, this, [this]() {
        if (!m_process || m_process->state() == QProcess::NotRunning)
            return;
        const int seconds = qMax(1, (m_watchdogTimeoutMs + 999) / 1000);
        appendLog(QStringLiteral(
                       "%1 秒間応答がありません。停止ボタンで中断できます。")
                      .arg(seconds), QColor(Qt::red));
    });

    m_statusTimer = new QTimer(this);
    m_statusTimer->setInterval(1000);
    connect(m_statusTimer, &QTimer::timeout,
            this, &AiChatDock::updateRunningStatus);

    // Anthropic の API キー方式は従量課金で、Pro/Max のサブスク枠は使えない。
    // サブスク枠を使うにはログイン済みの claude CLI をサブプロセスとして回し、
    // そこから MCP 経由でエディタを操作させるしかない。子プロセスの環境から
    // ANTHROPIC_API_KEY / ANTHROPIC_AUTH_TOKEN を削除しないと、Claude Code は
    // Console の従量課金に落ちるため、起動時に childEnvironment() を適用する。
}

ai_edit::EditMode AiChatDock::editMode() const
{
    return m_modeStack->currentIndex() == 1 ? ai_edit::EditMode::Creative : ai_edit::EditMode::Precise;
}

void AiChatDock::setupEditModes(QVBoxLayout *outer)
{
    QSettings prefs("VSimpleEditor", "Preferences");
    auto *host = outer->parentWidget();
    auto *modes = new QButtonGroup(this);
    auto *row = new QHBoxLayout;
    m_preciseButton = new QPushButton("精密", host);
    m_creativeButton = new QPushButton("おまかせ", host);
    m_preciseButton->setObjectName("AiChatModePreciseButton");
    m_creativeButton->setObjectName("AiChatModeCreativeButton");
    for (auto *button : {m_preciseButton, m_creativeButton}) {
        button->setAccessibleName(button->text() + "モード");
        button->setCheckable(true);
        modes->addButton(button);
        row->addWidget(button);
    }
    outer->addLayout(row);
    m_modeStack = new EditModeStack(host);
    m_modeStack->setObjectName("AiChatModeStack");
    outer->addWidget(m_modeStack);
    const auto page = [this] {
        auto *widget = new QWidget(m_modeStack);
        auto *box = new QVBoxLayout(widget);
        box->setContentsMargins(0, 0, 0, 0);
        box->setSpacing(4);
        m_modeStack->addWidget(widget);
        return box;
    };
    auto *layout = page();
    auto *content = layout->parentWidget();
    auto *recipes = new QHBoxLayout();
    recipes->setSpacing(6);
    m_recipeCombo = new QComboBox(content);
    m_recipeCombo->setObjectName("AiChatRecipeCombo");
    m_recipeCombo->setAccessibleName(QStringLiteral("編集レシピ"));
    m_recipeCombo->setToolTip(QStringLiteral("編集の目的に合うレシピを選びます。"));
    for (const auto &recipe : editRecipes())
        m_recipeCombo->addItem(recipe.name);
    m_applyRecipeButton = new QPushButton(QStringLiteral("レシピを適用"), content);
    m_applyRecipeButton->setObjectName("AiChatApplyRecipeButton");
    m_applyRecipeButton->setToolTip(QStringLiteral("入力欄をレシピの指示文に置き換えます。送信前に編集できます。"));
    connect(m_applyRecipeButton, &QPushButton::clicked, this, [this] {
        applyRecipe(m_recipeCombo->currentIndex());
    });
    m_recipeCombo->hide();
    m_applyRecipeButton->hide();
    recipes->addWidget(m_recipeCombo, 1);
    recipes->addWidget(m_applyRecipeButton);
    layout->addLayout(recipes);

    auto *grid = new QGridLayout();
    grid->setSpacing(6);
    for (int i = 0; i < editRecipes().size(); ++i) {
        const auto &recipe = editRecipes().at(i);
        auto *button = new QPushButton(recipe.name, content);
        button->setObjectName(QStringLiteral("AiChatRecipeButton%1").arg(i));
        button->setToolTip(recipe.prompt);
        button->setMinimumHeight(button->fontMetrics().height() + 12);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        connect(button, &QPushButton::clicked, this, [this, i] {
            m_recipeCombo->setCurrentIndex(i);
            applyRecipe(i);
        });
        m_recipeButtons.append(button);
        grid->addWidget(button, i / 2, i % 2);
    }
    layout->addLayout(grid);

    auto *plan = new QHBoxLayout;
    m_planFirst = new QCheckBox("計画を先に確認", content);
    m_planFirst->setObjectName("AiChatPlanFirstCheck");
    m_planFirst->setAccessibleName(m_planFirst->text());
    m_planFirst->setChecked(prefs.value("aiChatPlanFirst", false).toBool());
    connect(m_planFirst, &QCheckBox::toggled, this, [this](bool on) {
        QSettings("VSimpleEditor", "Preferences").setValue("aiChatPlanFirst", on);
        setFollowUps(false, false);
    });
    m_executePlan = new QPushButton("この計画を実行", content);
    m_executePlan->setObjectName("AiChatExecutePlanButton");
    m_executePlan->setAccessibleName(m_executePlan->text());
    connect(m_executePlan, &QPushButton::clicked, this, [this] {
        if (m_hasPendingPlan) submitPrompt(ai_edit::executeApprovedPlanPrompt(), true);
    });
    plan->addWidget(m_planFirst);
    plan->addWidget(m_executePlan);
    layout->addLayout(plan);

    auto *creative = page();
    auto *panel = creative->parentWidget();
    m_styleCombo = new QComboBox(panel);
    m_styleCombo->setObjectName("AiChatStyleCombo");
    m_styleCombo->setAccessibleName("編集スタイル");
    m_styleCombo->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    auto *styleRow = new QHBoxLayout;
    auto *manage = new QPushButton("スタイル管理…", panel);
    manage->setObjectName("AiChatStyleManageButton");
    manage->setAccessibleName("編集スタイルを管理");
    styleRow->addWidget(m_styleCombo, 1);
    styleRow->addWidget(manage);
    creative->addLayout(styleRow);
    setTabOrder(m_styleCombo, manage);
    connect(manage, &QPushButton::clicked, this, [this, manage] {
        auto *dialog = new EditStyleManagerDialog(this, m_styleCombo->currentData().toString());
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        connect(dialog, &EditStyleManagerDialog::stylesChanged, this, [this] {
            refreshEditStyles();
            setFollowUps(false, false);
        });
        connect(dialog, &QDialog::finished, manage, [manage] { manage->setFocus(); });
        dialog->open();
    });
    m_styleGroup = new QButtonGroup(panel);
    auto *styleGrid = new QGridLayout;
    styleGrid->setSpacing(4);
    creative->addLayout(styleGrid);
    for (const auto &preset : ai_edit::builtInEditStylePresets()) {
        const int i = int(m_styleButtons.size());
        auto *button = new QPushButton(preset.name, panel);
        button->setObjectName(QStringLiteral("AiChatStyleButton%1").arg(i));
        button->setAccessibleName(preset.name);
        button->setToolTip(preset.tagline);
        button->setCheckable(true);
        button->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        m_styleGroup->addButton(button);
        m_styleButtons.insert(preset.id, button);
        styleGrid->addWidget(button, i / 4, i % 4);
        connect(button, &QPushButton::clicked, this, [this, id = preset.id] {
            m_styleCombo->setCurrentIndex(m_styleCombo->findData(id));
        });
    }
    m_styleDesc = new QLabel(panel);
    m_styleDesc->setTextFormat(Qt::PlainText);
    m_styleDesc->setObjectName("AiChatStyleDescLabel");
    m_styleDesc->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    creative->addWidget(m_styleDesc);
    refreshEditStyles(prefs.value("aiChatStyleId", "youtube_explainer").toString());
    connect(m_styleCombo, &QComboBox::currentIndexChanged, this, [this](int i) {
        if (i < 0) return;
        syncEditStyle();
        QSettings("VSimpleEditor", "Preferences").setValue("aiChatStyleId", m_styleCombo->currentData());
        setFollowUps(false, false);
    });

    auto *adjust = new QHBoxLayout;
    adjust->setSpacing(4);
    const auto combo = [&](const QString &key, const QString &label, const QStringList &items, int initial) {
        auto *box = new QComboBox(panel);
        box->setObjectName("AiChat" + key + "Combo");
        box->setAccessibleName(label);
        box->setToolTip(label);
        box->addItems(items);
        const QString setting = "aiChat" + key;
        const int saved = prefs.value(setting, initial).toInt();
        box->setCurrentIndex(saved >= 0 && saved < box->count() ? saved : initial);
        connect(box, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, setting](int i) {
            QSettings("VSimpleEditor", "Preferences").setValue(setting, i);
            setFollowUps(false, false);
        });
        box->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        adjust->addWidget(box, key == "Scope" ? 2 : 1);
        return box;
    };
    m_intensity = combo("Intensity", "強さ", {"控えめ", "標準", "しっかり"}, 1);
    m_scope = combo("Scope", "対象範囲", {"タイムライン全体", "選択クリップのみ"}, 0);
    m_visualCheck = new QCheckBox("視覚確認", panel);
    m_visualCheck->setObjectName("AiChatVisualCheckBox");
    m_visualCheck->setAccessibleName("仕上げ視覚チェック");
    m_visualCheck->setToolTip("仕上がりを画像で確認し、必要なら微調整します。");
    m_visualCheck->setChecked(prefs.value("aiChatVisualCheck", true).toBool());
    connect(m_visualCheck, &QCheckBox::toggled, this, [](bool on) {
        QSettings("VSimpleEditor", "Preferences").setValue("aiChatVisualCheck", on);
    });
    adjust->addWidget(m_visualCheck);
    creative->addLayout(adjust);
    auto *refine = new QGridLayout;
    refine->setSpacing(4);
    refine->setColumnStretch(0, 1);
    refine->setColumnStretch(1, 1);
    for (const auto &item : ai_edit::quickRefinements()) {
        const int i = m_refinements.size();
        auto *button = new QPushButton(item.label, panel);
        button->setObjectName(QStringLiteral("AiChatRefineButton%1").arg(i));
        button->setAccessibleName(item.label);
        button->setToolTip(item.prompt);
        connect(button, &QPushButton::clicked, this, [this, item] {
            if (m_hasCreativeTurn) submitPrompt(item.prompt, false, true);
        });
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        refine->addWidget(button, i / 2, i % 2);
        m_refinements.append(button);
    }
    creative->addLayout(refine);
    const bool savedCreative = prefs.value("aiChatEditMode").toString() == "creative";
    (savedCreative ? m_creativeButton : m_preciseButton)->setChecked(true);
    m_modeStack->setCurrentIndex(savedCreative ? 1 : 0);
    setFollowUps(false, false);
    connect(m_creativeButton, &QPushButton::toggled, this, [this](bool on) {
        m_modeStack->setCurrentIndex(on ? 1 : 0);
        QSettings("VSimpleEditor", "Preferences").setValue("aiChatEditMode", on ? "creative" : "precise");
        setFollowUps(false, false);
    });
}

void AiChatDock::setFollowUps(bool plan, bool refine)
{
    m_hasPendingPlan = plan;
    m_hasCreativeTurn = refine;
    m_executePlan->setEnabled(plan);
    m_executePlan->setVisible(plan);
    for (auto *button : m_refinements) {
        button->setEnabled(refine);
        button->setVisible(refine);
    }
    m_modeStack->updateGeometry();
}

Timeline *AiChatDock::editorTimeline() const
{
    return m_mainWindow ? m_mainWindow->findChild<Timeline *>("mainTimeline") : nullptr;
}

QString AiChatDock::buildContextHeader(const Timeline *timeline)
{
    if (!timeline) return {};
    QStringList selection;
    const auto describe = [&selection](const QString &kind, const QVector<TimelineTrack *> &tracks) {
        int clips = 0;
        for (int i = 0; i < tracks.size(); ++i) {
            const auto *track = tracks.at(i);
            if (!track) continue;
            clips += track->clipCount();
            const int index = track->selectedClip();
            if (index >= 0 && index < track->clipCount())
                selection << QStringLiteral("%1 trackIndex=%2 clipIndex=%3 (%4s)")
                    .arg(kind).arg(i).arg(index).arg(track->clips().at(index).effectiveDuration(), 0, 'f', 3);
        }
        return QStringLiteral("%1 tracks=%2 clips=%3").arg(kind).arg(tracks.size()).arg(clips);
    };
    const auto video = describe("video", timeline->videoTracks());
    const auto audio = describe("audio", timeline->audioTracks());
    return QStringLiteral("[Editor] playhead=%1s duration=%2s | %3 | %4 | selected=%5\n"
                          "Tools: batch_edit, list_effects, get_storyboard, compare_frames, analyze_clip_cuts, "
                          "list_transitions, list_export_presets, get_audio_mix, set_audio_ducking, get_color_pipeline_status")
        .arg(timeline->playheadPosition(), 0, 'f', 3).arg(timeline->totalDuration(), 0, 'f', 3)
        .arg(video, audio, selection.isEmpty() ? QStringLiteral("none") : selection.join(", "));
}

QString AiChatDock::buildDetailedContextHeader(const Timeline *timeline, ai_edit::EditMode mode)
{
    if (!timeline) return {};
    QStringList selected, locked, muted;
    const auto collect = [&](const QString &kind, const QVector<TimelineTrack *> &tracks) {
        for (int i = 0; i < tracks.size(); ++i) {
            const auto *track = tracks.at(i);
            if (!track) continue;
            const auto name = kind + " trackIndex=" + QString::number(i);
            if (track->isLocked()) locked << name;
            if (track->isMuted()) muted << name;
            for (int index : track->selectedClips())
                if (index >= 0 && index < track->clipCount())
                    selected << name + QStringLiteral(" clipIndex=%1 (%2s)").arg(index)
                        .arg(track->clips().at(index).effectiveDuration(), 0, 'f', 3);
        }
    };
    collect("video", timeline->videoTracks());
    collect("audio", timeline->audioTracks());
    const auto &markers = timeline->markers();
    QJsonArray sample;
    for (int i = 0; i < 10 && i < markers.size(); ++i) {
        const auto &marker = markers.at(i);
        sample.append(QJsonObject{{"timeSec", marker.timelineUs / 1000000.0}, {"label", marker.label}});
    }
    return buildContextHeader(timeline)
        + QStringLiteral("\n素材ツール: get_asset_search_settings search_media_pool list_vfx_footage list_motion_templates "
                         "search_local_assets preview_local_asset search_external_assets download_external_asset")
        + QStringLiteral("\n[Editor details] mode=%1\nselectedAll=%2\nlocked=%3\nmuted=%4\nmarkers=%5 ")
              .arg(mode == ai_edit::EditMode::Creative ? "creative" : "precise")
              .arg(selected.join(", "), locked.join(", "), muted.join(", ")).arg(markers.size())
        + QString::fromUtf8(QJsonDocument(sample).toJson(QJsonDocument::Compact));
}

QString AiChatDock::composePromptWithContext(const QString &userPrompt, const QString &contextHeader)
{
    return contextHeader.trimmed().isEmpty() ? userPrompt : contextHeader.trimmed() + "\n\n" + userPrompt;
}

void AiChatDock::setStyleItem(int index, const ai_edit::EditStylePreset &style)
{
    m_styleCombo->setItemText(index, style.name);
    m_styleCombo->setItemData(index, style.tagline, Qt::UserRole + 1);
    const auto tip = style.tagline.isEmpty() ? QString()
        : QStringLiteral("<span>%1</span>").arg(style.tagline.toHtmlEscaped());
    m_styleCombo->setItemData(index, tip, Qt::ToolTipRole);
}

void AiChatDock::refreshEditStyles(const QString &preferredId)
{
    const auto id = preferredId.isEmpty() ? m_styleCombo->currentData().toString() : preferredId;
    const QSignalBlocker blocked(m_styleCombo);
    m_styleCombo->clear();
    QString loadError;
    for (const auto &style : ai_edit::editStylePresets(&loadError)) {
        m_styleCombo->addItem(style.name, style.id);
        setStyleItem(m_styleCombo->count() - 1, style);
    }
    int index = m_styleCombo->findData(id);
    if (!loadError.isEmpty()) {
        appendLog(loadError, QColor(Qt::red));
        if (index < 0) {
            // Keep the unavailable ID selected so a retry cannot send a different style.
            index = m_styleCombo->count();
            m_styleCombo->addItem("読み込み不可 / " + id, id);
        }
    } else if (index < 0) {
        index = m_styleCombo->findData("free_creative");
        QSettings("VSimpleEditor", "Preferences").setValue("aiChatStyleId", "free_creative");
    }
    m_styleCombo->setCurrentIndex(index);
    syncEditStyle();
    updateStyleLayout(size());
}

void AiChatDock::syncEditStyle()
{
    const auto id = m_styleCombo->currentData().toString();
    m_styleGroup->setExclusive(false);
    for (auto it = m_styleButtons.begin(); it != m_styleButtons.end(); ++it)
        it.value()->setChecked(it.key() == id);
    m_styleGroup->setExclusive(true);
    const auto text = m_styleCombo->currentData(Qt::ToolTipRole).toString();
    m_styleDesc->setText(m_styleCombo->currentData(Qt::UserRole + 1).toString());
    m_styleDesc->setToolTip(text);
    m_styleCombo->setToolTip(text);
}

void AiChatDock::updateStyleLayout(const QSize &size)
{
    int widest = 0;
    bool gridFocus = false;
    for (auto *button : m_styleButtons) {
        widest = qMax(widest, button->sizeHint().width());
        gridFocus |= button->hasFocus();
    }
    const bool small = size.height() < 30 * fontMetrics().height() || size.width() < 4 * widest + 32;
    const bool showCombo = small || m_styleCombo->count() > m_styleButtons.size();
    const bool comboFocus = m_styleCombo->hasFocus();
    m_styleCombo->setVisible(showCombo);
    for (auto *button : m_styleButtons) button->setVisible(!small);
    if (small && gridFocus) m_styleCombo->setFocus();
    if (!showCombo && comboFocus) {
        if (auto *button = m_styleButtons.value(m_styleCombo->currentData().toString())) button->setFocus();
    }
    m_modeStack->updateGeometry();
}

void AiChatDock::reloadAssets()
{
    const auto settings = asset_search::AssetSearchSettings::load();
    const QSignalBlocker local(m_localAssets), external(m_externalAssets);
    m_localAssets->setChecked(settings.enableLocalSearch);
    m_externalAssets->setChecked(settings.enableExternalSearch);
    m_externalAssets->setToolTip(settings.allowAutoDownload
        ? "外部検索時は確認なしでダウンロードできます" : "ダウンロードには承認が必要です");

    QStringList paths;
    for (const auto &dir : settings.allowedLocalDirs) {
        if (!dir.trimmed().isEmpty())
            paths.append(QDir::fromNativeSeparators(dir));
    }
    QString tooltip;
    if (paths.isEmpty()) {
        m_assetDirSummary = QStringLiteral("フォルダ未指定");
        tooltip = QStringLiteral("素材設定…からPC内の素材フォルダを指定できます");
    } else {
        const auto name = QFileInfo(QDir::cleanPath(paths.first())).fileName();
        m_assetDirSummary = name.isEmpty() ? QDir::toNativeSeparators(paths.first()) : name;
        if (paths.size() > 1)
            m_assetDirSummary += QStringLiteral(" 他%1件").arg(paths.size() - 1);
        tooltip = QDir::toNativeSeparators(paths.join(QLatin1Char('\n')));
    }
    m_assetDirLabel->setToolTip(plainToolTip(tooltip));
    m_assetDirLabel->setAccessibleDescription(tooltip);
    m_assetDirLabel->setEnabled(settings.enableLocalSearch);
    updateAssetDirLabel();
}

void AiChatDock::updateAssetDirLabel()
{
    const auto metrics = m_assetDirLabel->fontMetrics();
    const int width = m_assetDirLabel->contentsRect().width();
    if (metrics.horizontalAdvance(m_assetDirSummary) <= width) {
        m_assetDirLabel->setText(m_assetDirSummary);
        return;
    }

    int budget = width;
    auto text = metrics.elidedText(m_assetDirSummary, Qt::ElideMiddle, budget);
    // Elision and measuring its result can round glyph advances differently.
    while (budget > 0 && metrics.horizontalAdvance(text) > width)
        text = metrics.elidedText(m_assetDirSummary, Qt::ElideMiddle, --budget);
    m_assetDirLabel->setText(text);
}

void AiChatDock::resizeEvent(QResizeEvent *event)
{
    QDockWidget::resizeEvent(event);
    if (m_recipeButtons.isEmpty()) return;
    // Keep room for the conversation in a short dock or at large font sizes.
    int widest = 0;
    for (auto *button : m_recipeButtons)
        widest = qMax(widest, button->sizeHint().width());
    const bool compact = event->size().height() < 28 * fontMetrics().height()
        || event->size().width() < 2 * widest + 24;
    const bool recipeFocus = m_recipeCombo->hasFocus() || m_applyRecipeButton->hasFocus()
        || m_recipeButtons.contains(qobject_cast<QPushButton *>(QApplication::focusWidget()));
    updateStyleLayout(event->size());
    const bool recipeChanged = compact == m_recipeCombo->isHidden();
    m_recipeCombo->setVisible(compact);
    m_applyRecipeButton->setVisible(compact);
    for (auto *button : m_recipeButtons)
        button->setVisible(!compact);
    if (recipeChanged && recipeFocus && m_recipeCombo->currentIndex() >= 0) {
        if (compact) m_recipeCombo->setFocus();
        else m_recipeButtons.at(m_recipeCombo->currentIndex())->setFocus();
    }
    m_modeStack->updateGeometry();
}

const QList<AiChatDock::EditRecipe>& AiChatDock::editRecipes()
{
    static const QList<EditRecipe> recipes{
        {"無音カット", "analyze_clip_cuts で無音区間を調べ、話し始めと語尾に余白を残してカットしてください。映像と音声の同期を保ち、短縮した秒数を教えてください。"},
        {"シネマティック調色", "選択クリップをシネマティックに調色してください。肌色を自然に保ち、暗部を少し青く、明部を暖かく整え、白飛びを確認してください。"},
        {"ダイジェスト作成", "detect_highlights で見どころを探し、話の流れを保って約30秒のダイジェストを作成してください。get_storyboard で構成を確認してください。"},
        {"SNS縦動画化", "SNS 向けに縦長（9:16）に整えてください。被写体が画面内に収まるよう構図を調整し、字幕の見切れを確認してください。"},
        {"BGM自動ダッキング", "get_audio_mix と get_timeline で話し声と BGM のトラックを特定し、不明なら私に確認してください。ロックされたトラックは変更せず、set_audio_ducking に enabled=true、話し声の triggerTrack と BGM の duckTrack、reductionDb=-12 を指定して一度だけ適用し、結果を報告してください。"},
        {"トランジション一括適用", "get_timeline と list_transitions で V1 の隣接カットを確認し、既存の効果を残して CrossDissolve を各境界に一度ずつ設定してください。短いクリップでは長さを調整し、set_transition を batch_edit でまとめて実行し、適用数を報告してください。カット境界が多い場合は、batch_edit の上限を超えないよう 1 回 64 件以内に分割して実行してください。"}
    };
    return recipes;
}

void AiChatDock::applyRecipe(int index)
{
    if (index < 0 || index >= editRecipes().size() || !m_applyRecipeButton->isEnabled()) return;
    // Keep the previous draft recoverable with the input editor’s Undo action.
    m_input->selectAll();
    m_input->insertPlainText(editRecipes().at(index).prompt);
    focusPrompt();
}

QString AiChatDock::modelSettingsKey() const
{
    return m_provider == Provider::Codex ? QStringLiteral("aiChatCodexModel") : QStringLiteral("aiChatClaudeModel");
}

bool AiChatDock::reloadModels()
{
    if (const auto *view = m_modelCombo->view(); view && view->isVisible()) {
        m_modelRefreshPending = true;
        return false;
    }

    struct Item {
        QString text;
        QVariant data;
        QVariant tooltip;
    };
    QList<Item> items{{QStringLiteral("既定 (CLI設定)"), QString(), {}}};
    m_configuredModels = configuredModels(m_provider);
    const auto models = availableModels(m_provider, m_configuredModels);
    const auto saved = QSettings("VSimpleEditor", "Preferences").value(modelSettingsKey()).toString();
    int index = 0;
    for (const auto &model : models) {
        if (model.id == saved)
            index = items.size();
        items.append(Item{model.label, model.id, model.id});
    }
    if (index == 0 && !saved.trimmed().isEmpty()) {
        index = items.size();
        items.append(Item{QStringLiteral("%1 (保存済み)").arg(saved), saved, saved});
    }

    bool sameItems = items.size() == m_modelCombo->count();
    for (int i = 0; sameItems && i < items.size(); ++i) {
        const auto &item = items.at(i);
        sameItems = m_modelCombo->itemText(i) == item.text
            && m_modelCombo->itemData(i) == item.data
            && m_modelCombo->itemData(i, Qt::ToolTipRole) == item.tooltip;
    }
    if (sameItems && m_modelCombo->currentIndex() == index)
        return false;

    const QSignalBlocker blocker(m_modelCombo);
    if (!sameItems) {
        m_modelCombo->clear();
        for (const auto &item : items) {
            m_modelCombo->addItem(item.text, item.data);
            if (item.tooltip.isValid())
                m_modelCombo->setItemData(m_modelCombo->count() - 1, item.tooltip, Qt::ToolTipRole);
        }
        m_refreshModelsButton->setToolTip(
            QStringLiteral("CLI のキャッシュ・設定から最新のモデル一覧を再読み込みします。\n選択可能なモデル: %1")
                .arg(items.size() - 1));
    }
    m_modelCombo->setCurrentIndex(index);
    return true;
}

void AiChatDock::updateModelWatchPaths()
{
    QStringList paths;
    QStringList modelFiles;
    for (const auto provider : {Provider::Codex, Provider::Claude}) {
        const auto home = cliHome(provider);
        const QStringList files = provider == Provider::Codex
            ? QStringList{kCodexCacheFile, kCodexConfigFile} : kClaudeSettingsFiles;
        for (const auto &file : files)
            modelFiles.append(home.absoluteFilePath(file));
        // Watch the parent too, so file creation and atomic replacement are detected.
        // If the CLI home has yet to be created, start with its nearest existing ancestor.
        QString directory = home.absolutePath();
        while (!QFileInfo(directory).isDir()) {
            const auto parent = QFileInfo(directory).absolutePath();
            if (parent == directory)
                break;
            directory = parent;
        }
        if (QFileInfo(directory).isDir())
            paths.append(directory);
    }
    paths.removeDuplicates();
    // Install directory watches before checking for files so creation or replacement
    // during this scan can schedule another refresh.
    const auto directories = m_modelWatcher->directories();
    for (const auto &path : paths) {
        if (!directories.contains(path))
            m_modelWatcher->addPath(path);
    }
    const auto files = m_modelWatcher->files();
    modelFiles.removeDuplicates();
    for (const auto &path : modelFiles) {
        if (!QFileInfo(path).isFile())
            continue;
        paths.append(path);
        if (!files.contains(path))
            m_modelWatcher->addPath(path);
    }
    for (const auto &path : directories + files) {
        if (!paths.contains(path))
            m_modelWatcher->removePath(path);
    }
}

void AiChatDock::scheduleModelRefresh()
{
    m_modelRefreshPending = true;
    if (!m_turnInProgress)
        m_modelRefreshTimer->start();
}

void AiChatDock::refreshModels()
{
    if (m_turnInProgress) {
        m_modelRefreshPending = true;
        return;
    }
    m_modelRefreshTimer->stop();
    m_modelRefreshPending = false;
    updateModelWatchPaths();
    // A configured default can change to a model already in the catalog.
    const auto previousConfiguredModels = m_configuredModels;
    const bool comboChanged = reloadModels();
    if (m_modelRefreshPending)
        return;
    if (comboChanged || m_configuredModels != previousConfiguredModels || m_modelStatusRefreshPending)
        refreshConnectionStatus();
    m_modelStatusRefreshPending = false;
}

void AiChatDock::setTurnControlsEnabled(bool enabled)
{
    m_preciseButton->setEnabled(enabled);
    m_creativeButton->setEnabled(enabled);
    m_modeStack->setEnabled(enabled);
    m_newSessionButton->setEnabled(enabled);
    m_recipeCombo->setEnabled(enabled);
    m_applyRecipeButton->setEnabled(enabled);
    for (auto *button : m_recipeButtons) button->setEnabled(enabled);
    m_localAssets->setEnabled(enabled);
    m_externalAssets->setEnabled(enabled);
    m_assetSettings->setEnabled(enabled);
    m_attachContextCheck->setEnabled(enabled);
    m_providerCombo->setEnabled(enabled);
    m_modelCombo->setEnabled(enabled);
    m_refreshModelsButton->setEnabled(enabled);
    m_connectButton->setEnabled(enabled);
}

void AiChatDock::resetAiUndo()
{
    m_beforeTurnId = m_afterTurnId = 0;
    m_turnSteps = 0;
    m_undoAiButton->setEnabled(false);
    m_undoAiButton->setText(QStringLiteral("AI編集を戻す"));
}

void AiChatDock::beginAiTurn(bool followUp)
{
    m_turnInProgress = true;
    m_retryPendingPlan = followUp && m_hasPendingPlan;
    m_retryCreativeTurn = followUp && m_hasCreativeTurn;
    setFollowUps(false, false);
    resetAiUndo();
    setTurnControlsEnabled(false);
    if (auto *tl = editorTimeline())
        m_beforeTurnId = tl->undoManager()->currentId();
}

void AiChatDock::finishAiTurn()
{
    m_turnInProgress = false;
    if (m_modelRefreshPending)
        refreshModels();
    setTurnControlsEnabled(true);
    if (auto *tl = editorTimeline(); tl && m_beforeTurnId) {
        auto *history = tl->undoManager();
        const int before = history->indexOfId(m_beforeTurnId);
        if (before >= 0 && before < history->currentIndex()) {
            m_afterTurnId = history->currentId();
            m_turnSteps = history->currentIndex() - before;
            m_undoAiButton->setText(QStringLiteral("AI編集を戻す (%1)").arg(m_turnSteps));
            m_undoAiButton->setEnabled(true);
        }
    }

    const bool sessionValid = !m_sessionId.isEmpty() && !m_sessionResumeFailureReported;
    const bool failed = m_gotError || !m_gotResult;
    if (failed) {
        const bool canRetry = sessionValid && !m_turnSteps;
        setFollowUps(canRetry && m_retryPendingPlan, canRetry && m_retryCreativeTurn);
    } else {
        setFollowUps(sessionValid && m_planning && m_planReady && !m_turnSteps,
                     sessionValid && editMode() == ai_edit::EditMode::Creative);
    }
    m_retryPendingPlan = m_retryCreativeTurn = false;

    if (m_planning && m_turnSteps > 0)
        appendLog("計画確認中に編集が実行されました。元に戻すには『AI編集を戻す』を使用してください。", QColor(Qt::red));
    else if (m_hasPendingPlan && !failed)
        appendLog("内容を確認し、よければ「この計画を実行」を押してください。");
    else if (m_planning && !failed)
        appendLog("承認できる計画がありません。回答を確認して再送信してください。");
}

void AiChatDock::restoreFocusAfterTurn()
{
    if (isVisible() && isActiveWindow() && !QApplication::focusWidget()) {
        if (m_executePlan->isVisible() && m_executePlan->isEnabled())
            m_executePlan->setFocus(Qt::OtherFocusReason);
        else
            focusPrompt();
    }
}

void AiChatDock::focusPrompt()
{
    if (m_input)
        m_input->setFocus(Qt::OtherFocusReason);
}

void AiChatDock::refreshConnectionStatus()
{
    if (!m_connectionLabel || !m_connectButton)
        return;
    const bool running = m_server && m_server->isRunning();
    const bool codex = m_provider == Provider::Codex;
    const QSettings settings(QStringLiteral("VSimpleEditor"),
                             QStringLiteral("Preferences"));
    const QString command = codex
        ? settings.value(QStringLiteral("aiChatCodexCommand"), QStringLiteral("codex")).toString()
        : settings.value(QStringLiteral("aiChatCommand"), QStringLiteral("claude")).toString();
    const CliCommand cli = resolveCliCommand(command);
    const QString serverText = running
        ? QStringLiteral("● MCP サーバ: 待受中 (ポート %1)").arg(m_server->port())
        : QStringLiteral("○ MCP サーバ: 停止中");
    const QString clientText = m_lastClientName.isEmpty()
        ? QStringLiteral("接続元: まだ接続なし")
        : QStringLiteral("接続元: %1 %2").arg(m_lastClientName, m_lastClientVersion).trimmed();
    QString model = m_model.isEmpty() ? m_modelCombo->currentData().toString() : m_model;
    if (model.isEmpty() && codex)
        model = codexConfiguredModel();
    const QString modelText = model.isEmpty()
        ? (codex ? QStringLiteral("モデル: Codex 既定") : QStringLiteral("モデル: 送信後に表示"))
        : QStringLiteral("モデル: %1").arg(model);
    const QString cliText = QStringLiteral("CLI: %1 %2")
        .arg(command, cli.program.isEmpty() ? QStringLiteral("未検出") : QStringLiteral("検出済み"));
    m_connectionLabel->setText(serverText + QStringLiteral(" / ") + clientText
                               + QLatin1Char('\n') + cliText + QStringLiteral(" / ") + modelText);
    m_connectionLabel->setStyleSheet(running
        ? QStringLiteral("QLabel { color: #3fb950; }")
        : QStringLiteral("QLabel { color: #8b949e; }"));
    const QString installHint = codex
        ? QStringLiteral("npm i -g @openai/codex")
        : QStringLiteral("npm i -g @anthropic-ai/claude-code");
    m_connectionLabel->setToolTip(cli.program.isEmpty()
        ? QStringLiteral("%1 が見つかりません。%2 を実行してください。\n探索:\n%3")
              .arg(command, installHint, cli.searched.join(QLatin1Char('\n')))
        : cli.program);
    m_connectButton->setText(running ? QStringLiteral("切断") : QStringLiteral("接続"));
    m_connectButton->setToolTip(running
        ? QStringLiteral("MCP サーバを停止します (Claude Code / Codex CLI からの接続も切れます)")
        : QStringLiteral("MCP サーバを起動して、Claude Code から接続できるようにします"));
}

void AiChatDock::processCodexOutputLine(const QJsonObject& object)
{
    const QString type = object.value(QStringLiteral("type")).toString();
    if (type == QStringLiteral("thread.started")) {
        const QString threadId = object.value(QStringLiteral("thread_id")).toString();
        if (!threadId.isEmpty())
            m_sessionId = threadId;
        return;
    }
    if (type == QStringLiteral("item.started") || type == QStringLiteral("item.completed")) {
        const QJsonObject item = object.value(QStringLiteral("item")).toObject();
        const QString itemType = item.value(QStringLiteral("type")).toString();
        const bool completed = type == QStringLiteral("item.completed");
        if (itemType == QStringLiteral("agent_message")) {
            if (completed) {
                const auto text = item.value(QStringLiteral("text")).toString();
                m_planReady = text.trimmed().endsWith("[PLAN_READY]");
                appendLog(text);
            }
        } else if (itemType == QStringLiteral("mcp_tool_call")) {
            const QString tool = item.value(QStringLiteral("server")).toString()
                + QLatin1Char('/') + item.value(QStringLiteral("tool")).toString();
            if (!completed)
                appendLog(QStringLiteral("ツール実行: ") + tool, QColor(Qt::gray));
            else if (item.value(QStringLiteral("status")).toString() == QStringLiteral("failed"))
                appendLog(QStringLiteral("ツール失敗: ") + tool, QColor(Qt::red));
        } else if (itemType == QStringLiteral("command_execution")) {
            if (!completed) {
                appendLog(QStringLiteral("コマンド実行: ")
                              + item.value(QStringLiteral("command")).toString(),
                          QColor(Qt::gray));
            }
        } else if (itemType == QStringLiteral("error")) {
            appendLog(QStringLiteral("codex エラー: ")
                          + item.value(QStringLiteral("message")).toString(),
                      QColor(Qt::red));
            m_gotError = true;
        }
        return;
    }
    if (type == QStringLiteral("turn.completed")) {
        m_gotResult = true;
        return;
    }
    if (type == QStringLiteral("turn.failed") || type == QStringLiteral("error")) {
        QString message = object.value(QStringLiteral("message")).toString();
        if (message.isEmpty()) {
            message = object.value(QStringLiteral("error")).toObject()
                .value(QStringLiteral("message")).toString();
        }
        appendLog(QStringLiteral("codex エラー: ")
                      + (message.isEmpty() ? QStringLiteral("(詳細なし)") : message),
                  QColor(Qt::red));
        m_gotError = true;
        m_gotResult = true;
    }
}

QStringList AiChatDock::buildCodexArguments(quint16 port, const QString& token,
                                            const QString& editorPath,
                                            const QString& threadId,
                                            const QString& model)
{
    // 値は TOML のシングルクォート文字列にする (" を含むと cmd.exe 経由で拒否される)。
    // -s はトップレベルの exec だけが受けるので resume では付けない。
    QStringList arguments{QStringLiteral("exec")};
    if (!threadId.isEmpty())
        arguments << QStringLiteral("resume");
    arguments << QStringLiteral("--json") << QStringLiteral("--skip-git-repo-check");
    if (!model.isEmpty())
        arguments << QStringLiteral("-m") << model;
    if (threadId.isEmpty())
        arguments << QStringLiteral("-s") << QStringLiteral("read-only");
    arguments << QStringLiteral("-c")
              << QStringLiteral("mcp_servers.veditor.command='%1'")
                     .arg(QDir::fromNativeSeparators(editorPath))
              << QStringLiteral("-c")
              << QStringLiteral("mcp_servers.veditor.args=['--mcp-stdio','--port','%1']")
                     .arg(port)
              << QStringLiteral("-c")
              << QStringLiteral("mcp_servers.veditor.env={VEDITOR_MCP_TOKEN='%1'}")
                     .arg(token)
              // Codex は MCP ツール呼び出しごとに承認を求め、非対話の exec では
              // 「user cancelled MCP tool call」で自動拒否される。このエディタのツールは
              // モーダルを開かず Ctrl+Z で戻せるので、このサーバだけ自動承認にする。
              << QStringLiteral("-c")
              << QStringLiteral("mcp_servers.veditor.default_tools_approval_mode='approve'");
    if (!threadId.isEmpty())
        arguments << threadId;
    arguments << QStringLiteral("-"); // プロンプトは stdin
    return arguments;
}

QString AiChatDock::codexConfiguredModel()
{
    QFile file(cliHome(Provider::Codex).filePath(kCodexConfigFile));
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return {};
    static const QRegularExpression pattern(
        QStringLiteral("^\\s*model\\s*=\\s*[\"']([^\"']+)[\"']"));
    while (!file.atEnd()) {
        const QString line = QString::fromUtf8(file.readLine());
        if (line.trimmed().startsWith(QLatin1Char('[')))
            break; // トップレベルの model だけ見る (profiles の中は無視)
        const QRegularExpressionMatch match = pattern.match(line);
        if (match.hasMatch())
            return match.captured(1);
    }
    return {};
}

void AiChatDock::toggleConnection()
{
    if (!m_mainWindow)
        return;
    const bool wasRunning = m_server && m_server->isRunning();
    m_mainWindow->toggleMcpServer(!wasRunning);
    refreshConnectionStatus();
    const bool running = m_server && m_server->isRunning();
    if (!wasRunning && running) {
        appendLog(QStringLiteral("MCP サーバを起動しました (ポート %1)。")
                      .arg(m_server->port()), QColor(Qt::gray));
    } else if (!wasRunning) {
        appendLog(QStringLiteral("MCP サーバを起動できませんでした。"), QColor(Qt::red));
    } else if (!running) {
        appendLog(QStringLiteral("MCP サーバを停止しました。"), QColor(Qt::gray));
    }
}

AiChatDock::~AiChatDock()
{
    if (m_watchdog)
        m_watchdog->stop();
    if (m_statusTimer)
        m_statusTimer->stop();
    if (m_process) {
        m_process->disconnect(this);
        if (m_process->state() != QProcess::NotRunning) {
#ifdef Q_OS_WIN
            const QStringList taskkillArguments{
                QStringLiteral("/PID"), QString::number(m_process->processId()),
                QStringLiteral("/T"), QStringLiteral("/F")
            };
            QProcess::startDetached(QStringLiteral("taskkill"), taskkillArguments);
#else
            m_process->kill();
#endif
        }
        m_process->waitForFinished(2000);
    }
    if (!m_configPath.isEmpty())
        QFile::remove(m_configPath);
}

QProcessEnvironment AiChatDock::childEnvironment(
    const QProcessEnvironment& base)
{
    QProcessEnvironment environment = base;
    environment.remove(QStringLiteral("ANTHROPIC_API_KEY"));
    environment.remove(QStringLiteral("ANTHROPIC_AUTH_TOKEN"));
    return environment;
}

AiChatDock::CliCommand AiChatDock::resolveCliCommand(
    const QString& command, const QStringList& searchPaths)
{
    CliCommand result;
    const auto setProgram = [&result](const QString& path) {
        result.program = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
        const QString suffix = QFileInfo(result.program).suffix().toLower();
        result.needsShell = suffix == QStringLiteral("cmd")
            || suffix == QStringLiteral("bat");
    };

    if (command.isEmpty()) {
        result.searched.append(QStringLiteral("候補: (空のコマンド名)"));
        return result;
    }

    const QFileInfo commandInfo(command);
    if (commandInfo.isAbsolute() && commandInfo.exists()) {
        setProgram(command);
        return result;
    }

    QStringList candidates{command};
    const QString suffix = commandInfo.suffix().toLower();
    if (suffix != QStringLiteral("cmd")
        && suffix != QStringLiteral("bat")
        && suffix != QStringLiteral("exe")) {
        candidates.append(command + QStringLiteral(".cmd"));
        candidates.append(command + QStringLiteral(".bat"));
        candidates.append(command + QStringLiteral(".exe"));
    }

    for (const QString& candidate : candidates)
        result.searched.append(QStringLiteral("候補: ") + candidate);

    if (!searchPaths.isEmpty()) {
        for (const QString& path : searchPaths)
            result.searched.append(QStringLiteral("検索先: ") + path);
        for (const QString& candidate : candidates) {
            const QString resolved = QStandardPaths::findExecutable(
                candidate, searchPaths);
            if (!resolved.isEmpty()) {
                setProgram(resolved);
                return result;
            }
        }
        return result;
    }

    const QStringList pathEntries = qEnvironmentVariable("PATH")
        .split(QDir::listSeparator(), Qt::SkipEmptyParts);
    for (const QString& path : pathEntries)
        result.searched.append(QStringLiteral("検索先: ") + path);
    for (const QString& candidate : candidates) {
        const QString resolved = QStandardPaths::findExecutable(candidate);
        if (!resolved.isEmpty()) {
            setProgram(resolved);
            return result;
        }
    }

    const QStringList fallbackPaths{
        QDir::home().filePath(QStringLiteral("AppData/Roaming/npm")),
        QDir::home().filePath(QStringLiteral(".local/bin"))
    };
    for (const QString& path : fallbackPaths)
        result.searched.append(QStringLiteral("検索先: ") + path);
    for (const QString& candidate : candidates) {
        const QString resolved = QStandardPaths::findExecutable(
            candidate, fallbackPaths);
        if (!resolved.isEmpty()) {
            setProgram(resolved);
            return result;
        }
    }
    return result;
}

void AiChatDock::cleanupStaleConfigs()
{
    QString tempDir = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    if (tempDir.isEmpty())
        tempDir = QDir::tempPath();

    const QDateTime cutoff = QDateTime::currentDateTime().addDays(-1);
    const QFileInfoList configFiles = QDir(tempDir).entryInfoList(
        QStringList{QStringLiteral("veditor-mcp-*.json")}, QDir::Files);
    for (const QFileInfo& fileInfo : configFiles) {
        if (fileInfo.lastModified() <= cutoff)
            QFile::remove(fileInfo.absoluteFilePath());
    }
}

QStringList AiChatDock::buildArguments(const QString& configPath,
                                       const QString& sessionId,
                                       const QString& model)
{
    // プロンプトは argv に置かず stdin へ渡す。--allowedTools は可変長引数
    // なので必ず最後に置き、--resume はその前に置くこと。
    QStringList arguments{
        QStringLiteral("-p"),
        QStringLiteral("--output-format"), QStringLiteral("stream-json"),
        QStringLiteral("--verbose"),
        QStringLiteral("--mcp-config"), configPath,
        QStringLiteral("--strict-mcp-config")
    };
    if (!model.isEmpty())
        arguments << QStringLiteral("--model") << model;
    if (!sessionId.isEmpty())
        arguments << QStringLiteral("--resume") << sessionId;
    arguments << QStringLiteral("--allowedTools") << QStringLiteral("mcp__veditor");
    return arguments;
}

QString AiChatDock::buildShellCommandLine(const QString& program,
                                          const QStringList& args,
                                          QString* error)
{
    if (error)
        error->clear();

    const auto quote = [error](const QString& value) {
        if (containsUnsafeShellCharacter(value)) {
            if (error) {
                *error = QStringLiteral("cmd.exe で安全に扱えない値: ") + value;
            }
            return QString();
        }
        return QStringLiteral("\"") + value + QStringLiteral("\"");
    };

    if (program.isEmpty()) {
        if (error)
            *error = QStringLiteral("実行ファイルのパスが空です");
        return {};
    }

    QStringList tokens;
    tokens.reserve(args.size() + 1);
    const QString quotedProgram = quote(program);
    if (quotedProgram.isEmpty())
        return {};
    tokens.append(quotedProgram);
    for (const QString& arg : args) {
        const QString quotedArg = quote(arg);
        if (quotedArg.isEmpty())
            return {};
        tokens.append(quotedArg);
    }
    return tokens.join(QLatin1Char(' '));
}

QByteArray AiChatDock::buildMcpConfig(quint16 port, const QString& token)
{
    const QJsonObject root{
        {QStringLiteral("mcpServers"), QJsonObject{
            {QStringLiteral("veditor"), QJsonObject{
                {QStringLiteral("type"), QStringLiteral("http")},
                {QStringLiteral("url"),
                 QStringLiteral("http://127.0.0.1:%1/mcp").arg(port)},
                {QStringLiteral("headers"), QJsonObject{
                    {QStringLiteral("Authorization"),
                     QStringLiteral("Bearer ") + token}
                }}
            }}
        }}
    };
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

bool AiChatDock::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::Hide && m_modelRefreshPending
        && m_modelCombo && watched == m_modelCombo->view()) {
        // Let the popup finish closing and save any new selection before reloading.
        scheduleModelRefresh();
    }
    if (watched == m_assetDirLabel && (event->type() == QEvent::Resize
        || event->type() == QEvent::FontChange || event->type() == QEvent::Show))
        updateAssetDirLabel();
    if (watched == m_input && event->type() == QEvent::KeyPress) {
        auto *keyEvent = static_cast<QKeyEvent *>(event);
        if (keyEvent->key() == Qt::Key_Return
            && keyEvent->modifiers().testFlag(Qt::ControlModifier)) {
            sendPrompt();
            return true;
        }
    }
    return QDockWidget::eventFilter(watched, event);
}

void AiChatDock::appendLog(const QString& text, const QColor& color)
{
    if (!m_log)
        return;
    QTextCursor cursor(m_log->document());
    cursor.movePosition(QTextCursor::End);
    QTextCharFormat format;
    if (color.isValid())
        format.setForeground(color);
    cursor.insertText(text + QLatin1Char('\n'), format);
    m_log->setTextCursor(cursor);
    m_log->ensureCursorVisible();
}

bool AiChatDock::writeMcpConfig()
{
    if (!m_server || !m_server->isRunning())
        return false;

    QString tempDir = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    if (tempDir.isEmpty())
        tempDir = QDir::tempPath();
    if (!m_configPath.isEmpty())
        QFile::remove(m_configPath);
    m_configPath = QDir(tempDir).filePath(
        QStringLiteral("veditor-mcp-%1.json")
            .arg(QUuid::createUuid().toString(QUuid::WithoutBraces)));

    QFile config(m_configPath);
    if (!config.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    // Windows の QFile::setPermissions は NTFS ACL ではなく ReadOnly 属性を
    // 操作するだけだが、TempLocation (%LOCALAPPDATA%\\Temp) 自体はユーザー
    // 限定 ACL になっている。開いたファイルに対して書き込み前に設定する。
    const bool permissionsOk = config.setPermissions(
        QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    if (!permissionsOk) {
        appendLog(QStringLiteral(
            "警告: MCP 設定ファイルの所有者専用権限を設定できませんでした。"),
                  QColor(Qt::gray));
    }
    const QByteArray data = buildMcpConfig(m_server->port(), m_server->token());
    const bool writeOk = config.write(data) == data.size();
    config.close();
    return writeOk;
}

QString AiChatDock::promptForSend(const QString &prompt, bool approved, bool refine)
{
    const auto mode = editMode();
    const auto header = m_attachContextCheck->isChecked()
        ? buildDetailedContextHeader(editorTimeline(), mode) : QString();
    const auto settings = asset_search::AssetSearchSettings::load();
    const ai_edit::AssetSearchDirective assets{m_localAssets->isChecked(), m_externalAssets->isChecked(),
                                               settings.allowPaidProviders, settings.allowAutoDownload};
    if (approved)
        return ai_edit::composePrecisePrompt(prompt, header, {}, assets);
    if (refine)
        return ai_edit::composeRefinementPrompt(prompt, header, m_visualCheck->isChecked());
    if (mode == ai_edit::EditMode::Creative) {
        const auto id = m_styleCombo->currentData().toString();
        QString loadError;
        const auto resolved = ai_edit::findEditStylePreset(id, &loadError);
        if (!resolved) {
            appendLog(loadError.isEmpty()
                ? QStringLiteral("編集スタイル「%1」が削除されたため、送信を中止しました。スタイルを選び直してください。").arg(id)
                : QStringLiteral("編集スタイル「%1」を読み込めないため、送信を中止しました。JSON ファイルを確認してください。").arg(id),
                QColor(Qt::red));
            refreshEditStyles();
            return {};
        }
        setStyleItem(m_styleCombo->currentIndex(), *resolved);
        syncEditStyle();
        return ai_edit::composeCreativePrompt(prompt, header, {resolved->id,
            static_cast<ai_edit::EditIntensity>(m_intensity->currentIndex()),
            static_cast<ai_edit::EditScope>(m_scope->currentIndex()), m_visualCheck->isChecked()}, *resolved, assets);
    }
    return ai_edit::composePrecisePrompt(prompt, header, {m_planFirst->isChecked(), true}, assets);
}

void AiChatDock::sendPrompt()
{
    submitPrompt(m_input->toPlainText());
}

void AiChatDock::submitPrompt(const QString &prompt, bool approved, bool refine)
{
    if (m_process && m_process->state() != QProcess::NotRunning) {
        appendLog(QStringLiteral("実行中です。完了または停止を待ってください。"),
                  QColor(Qt::gray));
        return;
    }

    const bool creative = editMode() == ai_edit::EditMode::Creative;
    if (!creative && prompt.trimmed().isEmpty()) return;
    const auto request = promptForSend(prompt, approved, refine);
    if (request.isEmpty()) return;
    if (creative && !refine && m_scope->currentIndex() == 1) {
        const auto *tl = editorTimeline();
        bool selected = false;
        if (tl) {
            for (auto *track : tl->videoTracks() + tl->audioTracks())
                if (track && !track->selectedClips().isEmpty()) selected = true;
        }
        if (!selected) {
            appendLog("対象のクリップを選択してから再送信してください。");
            return;
        }
    }

    const QSettings settings(QStringLiteral("VSimpleEditor"),
                             QStringLiteral("Preferences"));
    const bool codex = m_provider == Provider::Codex;
    const QString command = codex
        ? settings.value(QStringLiteral("aiChatCodexCommand"), QStringLiteral("codex")).toString()
        : settings.value(QStringLiteral("aiChatCommand"), QStringLiteral("claude")).toString();
    const CliCommand cli = resolveCliCommand(command);
    if (cli.program.isEmpty()) {
        const QString searched = cli.searched.isEmpty()
            ? QStringLiteral("(なし)")
            : cli.searched.join(QLatin1Char('\n'));
        appendLog(QStringLiteral(
                       "%1 が見つかりません\n探索:\n%2\n%3 を実行してください。")
                      .arg(command, searched,
                           codex ? QStringLiteral("npm i -g @openai/codex")
                                 : QStringLiteral("npm i -g @anthropic-ai/claude-code")),
                  QColor(Qt::red));
        if (m_statusLabel)
            m_statusLabel->setText(QStringLiteral("エラー"));
        return;
    }

    if (!m_server || !m_server->isRunning()) {
        if (m_mainWindow)
            m_mainWindow->toggleMcpServer(true);
    }
    if (!m_server || !m_server->isRunning()) {
        appendLog(QStringLiteral("MCP サーバを起動できませんでした。"),
                  QColor(Qt::red));
        if (m_statusLabel)
            m_statusLabel->setText(QStringLiteral("エラー"));
        return;
    }

    const QString workDir = m_mainWindow ? m_mainWindow->projectDirectory()
                                         : QString();
    const QString resolvedWorkDir = workDir.isEmpty() ? QDir::homePath() : workDir;
    if (!m_sessionWorkDir.isEmpty() && m_sessionWorkDir != resolvedWorkDir)
        m_sessionId.clear();
    m_sessionWorkDir = resolvedWorkDir;
    if ((approved || refine) && m_sessionId.isEmpty()) {
        setFollowUps(false, false);
        appendLog("会話が切り替わりました。編集内容を再送信してください。");
        return;
    }

    if (!writeMcpConfig()) {
        if (!m_configPath.isEmpty()) {
            QFile::remove(m_configPath);
            m_configPath.clear();
        }
        appendLog(QStringLiteral("MCP 設定ファイルを書き込めませんでした。"),
                  QColor(Qt::red));
        if (m_statusLabel)
            m_statusLabel->setText(QStringLiteral("エラー"));
        return;
    }

    bool timeoutOk = false;
    const int configuredTimeout = settings.value(
        QStringLiteral("aiChatTimeoutMs"), kDefaultAiChatTimeoutMs).toInt(&timeoutOk);
    m_watchdogTimeoutMs = timeoutOk && configuredTimeout > 0
        ? configuredTimeout : kDefaultAiChatTimeoutMs;

    // Codex は MCP 設定ファイルではなく -c 上書きで stdio ブリッジ (このエディタ自身) を渡す。
    const QString model = m_modelCombo->currentData().toString();
    const QStringList arguments = codex
        ? buildCodexArguments(m_server->port(), m_server->token(),
                              QDir::fromNativeSeparators(QCoreApplication::applicationFilePath()),
                              m_sessionId, model)
        : buildArguments(m_configPath, m_sessionId, model);
#ifdef Q_OS_WIN
    QString shellLine;
    if (cli.needsShell) {
        QString shellError;
        shellLine = buildShellCommandLine(cli.program, arguments, &shellError);
        if (shellLine.isEmpty()) {
            if (!m_configPath.isEmpty()) {
                QFile::remove(m_configPath);
                m_configPath.clear();
            }
            appendLog(QStringLiteral(
                           "一時ディレクトリまたはコマンドのパスに使えない文字が含まれています: ")
                          + shellError, QColor(Qt::red));
            if (m_statusLabel)
                m_statusLabel->setText(QStringLiteral("エラー"));
            return;
        }
    }
#endif

    if (m_process)
        m_process->deleteLater();
    m_process = new QProcess(this);
    connect(m_process, &QProcess::readyReadStandardOutput,
            this, &AiChatDock::readStandardOutput);
    connect(m_process, &QProcess::readyReadStandardError,
            this, &AiChatDock::readStandardError);
    connect(m_process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this, &AiChatDock::processFinished);
    connect(m_process, &QProcess::errorOccurred,
            this, &AiChatDock::processError);

    m_process->setProcessEnvironment(childEnvironment(
        QProcessEnvironment::systemEnvironment()));
    m_process->setWorkingDirectory(resolvedWorkDir);

    appendLog(QStringLiteral("You: ") + (prompt.trimmed().isEmpty()
        ? "おまかせ / " + m_styleCombo->currentText() : prompt));
    if (!approved && !refine) m_input->clear();
    m_planning = !creative && !approved && !refine && m_planFirst->isChecked();
    m_planReady = false;
    m_sendButton->setEnabled(false);
    m_stopButton->setEnabled(true);
    m_stdoutBuffer.clear();
    m_stderrBuffer.clear();
    m_stderrText.clear();
    m_gotResult = false;
    m_gotError = false;
    m_sessionResumeFailureReported = false;
    m_runTimer.start();
    if (m_statusLabel)
        m_statusLabel->setText(QStringLiteral("実行中 (0 秒)"));
    if (m_statusTimer)
        m_statusTimer->start();

    beginAiTurn(approved || refine);
    if (cli.needsShell) {
#ifdef Q_OS_WIN
        const QString comspec = qEnvironmentVariable("COMSPEC").isEmpty()
            ? QStringLiteral("cmd.exe") : qEnvironmentVariable("COMSPEC");
        m_process->setProgram(comspec);
        m_process->setArguments(QStringList());
        m_process->setNativeArguments(QStringLiteral("/d /s /c \"")
                                      + shellLine + QLatin1Char('"'));
        m_process->start();
#else
        m_process->start(cli.program, arguments);
#endif
    } else {
        m_process->start(cli.program, arguments);
    }
    armWatchdog();
    m_process->write(request.toUtf8());
    m_process->closeWriteChannel();
}

void AiChatDock::stopProcess()
{
    if (!m_process || m_process->state() == QProcess::NotRunning)
        return;
    m_gotError = true;
    if (m_watchdog)
        m_watchdog->stop();
#ifdef Q_OS_WIN
    const QStringList taskkillArguments{
        QStringLiteral("/PID"), QString::number(m_process->processId()),
        QStringLiteral("/T"), QStringLiteral("/F")
    };
    QProcess::startDetached(QStringLiteral("taskkill"), taskkillArguments);
#else
    m_process->kill();
#endif
}

void AiChatDock::readStandardOutput()
{
    if (!m_process)
        return;
    armWatchdog();
    m_stdoutBuffer += m_process->readAllStandardOutput();
    while (true) {
        const qsizetype newline = m_stdoutBuffer.indexOf('\n');
        if (newline < 0)
            break;
        const QByteArray line = m_stdoutBuffer.left(newline).trimmed();
        m_stdoutBuffer.remove(0, newline + 1);
        if (!line.isEmpty())
            processOutputLine(line);
    }
}

void AiChatDock::readStandardError()
{
    if (!m_process)
        return;
    armWatchdog();
    m_stderrBuffer += m_process->readAllStandardError();
    while (true) {
        const qsizetype newline = m_stderrBuffer.indexOf('\n');
        if (newline < 0)
            break;
        const QByteArray line = m_stderrBuffer.left(newline).trimmed();
        m_stderrBuffer.remove(0, newline + 1);
        const QString error = QString::fromUtf8(line).trimmed();
        if (error.isEmpty())
            continue;
        if (!m_stderrText.isEmpty())
            m_stderrText += QLatin1Char('\n');
        m_stderrText += error;
        appendLog(QStringLiteral("stderr: ") + error, QColor(Qt::gray));
    }
}

void AiChatDock::updateRunningStatus()
{
    if (!m_statusLabel || !m_process
        || m_process->state() == QProcess::NotRunning) {
        return;
    }
    m_statusLabel->setText(QStringLiteral("実行中 (%1 秒)")
                               .arg(m_runTimer.elapsed() / 1000));
}

void AiChatDock::armWatchdog()
{
    if (!m_watchdog || !m_process
        || m_process->state() == QProcess::NotRunning) {
        return;
    }
    m_watchdog->start(m_watchdogTimeoutMs);
}

void AiChatDock::processOutputLine(const QByteArray& line)
{
    const QJsonDocument document = QJsonDocument::fromJson(line);
    if (!document.isObject()) {
        const QString text = QString::fromUtf8(line).trimmed();
        if (!text.isEmpty()) {
            appendLog((m_provider == Provider::Codex ? QStringLiteral("codex: ")
                                                     : QStringLiteral("claude: ")) + text,
                      QColor(Qt::gray));
        }
        return;
    }
    const QJsonObject object = document.object();
    if (m_provider == Provider::Codex) {
        processCodexOutputLine(object);
        return;
    }
    const QString sessionId = object.value(QStringLiteral("session_id"))
        .toString();
    if (!sessionId.isEmpty())
        m_sessionId = sessionId;

    const QString type = object.value(QStringLiteral("type")).toString();
    if (type == QStringLiteral("system")
        && object.value(QStringLiteral("subtype")).toString() == QStringLiteral("init")) {
        // 起動時イベントにモデル名が入る。接続状態行の「モデル」に反映する。
        const QString model = object.value(QStringLiteral("model")).toString().trimmed();
        if (!model.isEmpty()) {
            QSettings settings("VSimpleEditor", "Preferences");
            const auto previous = settings.value(kClaudeRecentModelsKey).toStringList();
            auto recent = previous;
            recent.removeAll(model);
            recent.prepend(model);
            if (recent.size() > kClaudeRecentModelLimit)
                recent.resize(kClaudeRecentModelLimit);
            if (recent != previous) {
                settings.setValue(kClaudeRecentModelsKey, recent);
                scheduleModelRefresh();
            }
            if (model != m_model) {
                m_model = model;
                refreshConnectionStatus();
            }
        }
    }
    if (type == QStringLiteral("assistant")) {
        const QJsonArray content = object.value(QStringLiteral("message"))
            .toObject().value(QStringLiteral("content")).toArray();
        for (const QJsonValue& value : content) {
            const QJsonObject item = value.toObject();
            const QString itemType = item.value(QStringLiteral("type")).toString();
            if (itemType == QStringLiteral("text"))
                appendLog(item.value(QStringLiteral("text")).toString());
            else if (itemType == QStringLiteral("tool_use"))
                appendLog(QStringLiteral("ツール実行: ")
                              + item.value(QStringLiteral("name")).toString(),
                          QColor(Qt::gray));
        }
    } else if (type == QStringLiteral("result")) {
        m_gotResult = true;
        const bool isError = object.value(QStringLiteral("is_error"))
            .toBool(false);
        const QString subtype = object.value(QStringLiteral("subtype"))
            .toString();
        const QString result = object.value(QStringLiteral("result"))
            .toString();
        if (isError) {
            m_gotError = true;
            QString message = QStringLiteral("claude エラー");
            if (!subtype.isEmpty())
                message += QStringLiteral(": ") + subtype;
            if (!result.isEmpty()) {
                message += QLatin1Char('\n');
                message += result;
            }
            appendLog(message, QColor(Qt::red));

            const bool resumeFailed = subtype
                    == QStringLiteral("error_during_execution")
                || m_stderrText.contains(QStringLiteral("No conversation found"));
            if (resumeFailed) {
                m_sessionId.clear();
                if (!m_sessionResumeFailureReported) {
                    appendLog(QStringLiteral(
                                  "セッションを再開できなかったので次回は新規に開始します。"),
                              QColor(Qt::red));
                    m_sessionResumeFailureReported = true;
                }
            }
        } else {
            m_planReady = result.trimmed().endsWith("[PLAN_READY]");
            appendLog(result);
        }
    } else if (type == QStringLiteral("rate_limit_event")) {
        const QString status = object.value(QStringLiteral("rate_limit_info"))
            .toObject().value(QStringLiteral("status")).toString();
        if (status != QStringLiteral("allowed")) {
            appendLog(QStringLiteral("claude のレート制限状態: ")
                          + (status.isEmpty() ? QStringLiteral("不明") : status),
                      QColor(Qt::gray));
        }
    }
}

void AiChatDock::processFinished(int exitCode, QProcess::ExitStatus exitStatus)
{
    if (m_watchdog)
        m_watchdog->stop();
    if (m_statusTimer)
        m_statusTimer->stop();
    readStandardOutput();
    readStandardError();
    if (!m_stdoutBuffer.trimmed().isEmpty()) {
        processOutputLine(m_stdoutBuffer.trimmed());
        m_stdoutBuffer.clear();
    }
    if (!m_stderrBuffer.trimmed().isEmpty()) {
        const QString error = QString::fromUtf8(m_stderrBuffer).trimmed();
        if (!error.isEmpty()) {
            if (!m_stderrText.isEmpty())
                m_stderrText += QLatin1Char('\n');
            m_stderrText += error;
            appendLog(QStringLiteral("stderr: ") + error, QColor(Qt::gray));
        }
        m_stderrBuffer.clear();
    }

    if (!m_sessionResumeFailureReported
        && m_stderrText.contains(QStringLiteral("No conversation found"))) {
        m_sessionId.clear();
        appendLog(QStringLiteral(
                      "セッションを再開できなかったので次回は新規に開始します。"),
                  QColor(Qt::red));
        m_sessionResumeFailureReported = true;
    }

    const bool abnormalExit = exitStatus == QProcess::CrashExit || exitCode != 0;
    if (abnormalExit) {
        QString message = QStringLiteral("%1 が終了コード %2 で終了しました")
            .arg(m_provider == Provider::Codex ? QStringLiteral("codex")
                                               : QStringLiteral("claude"))
            .arg(exitCode);
        if (!m_stderrText.isEmpty()) {
            message += QLatin1Char('\n');
            message += m_stderrText;
        }
        appendLog(message, QColor(Qt::red));
        m_gotError = true;
    }
    if (!m_gotResult) {
        appendLog(QStringLiteral("応答が返りませんでした。"), QColor(Qt::red));
        m_gotError = true;
    }
    finishAiTurn();
    if (m_sendButton)
        m_sendButton->setEnabled(true);
    if (m_stopButton)
        m_stopButton->setEnabled(false);
    restoreFocusAfterTurn();
    if (m_statusLabel)
        m_statusLabel->setText(m_gotError ? QStringLiteral("エラー")
                                          : QStringLiteral("完了"));
    if (!m_configPath.isEmpty()) {
        QFile::remove(m_configPath);
        m_configPath.clear();
    }
}

void AiChatDock::processError(QProcess::ProcessError error)
{
    if (m_watchdog)
        m_watchdog->stop();
    if (m_statusTimer)
        m_statusTimer->stop();
    m_gotError = true;
    if (error == QProcess::FailedToStart) {
        const QString command = QSettings(QStringLiteral("VSimpleEditor"),
                                          QStringLiteral("Preferences"))
            .value(QStringLiteral("aiChatCommand"), QStringLiteral("claude"))
            .toString();
        appendLog(QStringLiteral("%1 が見つかりません。Claude Code をインストールし、PATH を通してください "
                               "(npm i -g @anthropic-ai/claude-code)。設定の aiChatCommand で別の CLI を指定できます。")
                      .arg(command), QColor(Qt::red));
        finishAiTurn();
    } else if (m_process) {
        appendLog(QStringLiteral("AI チャットのプロセスでエラーが発生しました: ")
                      + m_process->errorString(), QColor(Qt::red));
    }
    if (!m_configPath.isEmpty()) {
        QFile::remove(m_configPath);
        m_configPath.clear();
    }
    if (m_sendButton)
        m_sendButton->setEnabled(true);
    if (m_stopButton)
        m_stopButton->setEnabled(false);
    restoreFocusAfterTurn();
    if (m_statusLabel)
        m_statusLabel->setText(QStringLiteral("エラー"));
}
