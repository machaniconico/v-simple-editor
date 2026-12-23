#pragma once

#include "ai/AiEditPresets.h"
#include <QDockWidget>
#include <QColor>
#include <QHash>
#include <QElapsedTimer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

class MainWindow;
class Timeline;
class QEvent;
class QFileSystemWatcher;
class QLabel;
class QButtonGroup;
class QPlainTextEdit;
class QComboBox;
class QCheckBox;
class QPushButton;
class QStackedWidget;
class QVBoxLayout;
class QTimer;
class QToolButton;

namespace mcp { class McpHttpServer; }

class AiChatDock : public QDockWidget
{
    Q_OBJECT

public:
    explicit AiChatDock(MainWindow *mainWindow, mcp::McpHttpServer *server,
                        QWidget *parent = nullptr);
    ~AiChatDock() override;

    static QProcessEnvironment childEnvironment(
        const QProcessEnvironment& base);
    struct CliCommand {
        QString program;         // 実行ファイルの絶対パス (空 = 未解決)
        bool needsShell = false; // .cmd/.bat → cmd.exe /c 経由
        QStringList searched;    // 表示用: 探索した候補名とディレクトリ
    };
    static CliCommand resolveCliCommand(const QString& command,
                                        const QStringList& searchPaths = {});
    static QStringList buildArguments(const QString& configPath,
                                      const QString& sessionId,
                                      const QString& model = {});
    // cmd.exe /s /c 用。各引数を "…" で囲み、" % ! \r \n を含む値は拒否する。
    static QString buildShellCommandLine(const QString& program,
                                         const QStringList& args,
                                         QString* error = nullptr);
    static QByteArray buildMcpConfig(quint16 port, const QString& token);
    // 入力欄にキーボードフォーカスを移す (「LLM に指示を出す」ボタンから呼ばれる)。
    void focusPrompt();
    struct EditRecipe { QString name; QString prompt; };
    static const QList<EditRecipe>& editRecipes();
    void applyRecipe(int index);
    static QString buildContextHeader(const Timeline *timeline);
    static QString buildDetailedContextHeader(const Timeline *timeline, ai_edit::EditMode mode);
    static QString composePromptWithContext(const QString &userPrompt, const QString &contextHeader);

    // Dock が起動する CLI。Claude Code は HTTP の MCP 設定ファイル、Codex CLI は
    // `codex exec --json` に stdio ブリッジ (このエディタ自身 --mcp-stdio) を -c で渡す。
    enum class Provider { Claude, Codex };
    Provider provider() const { return m_provider; }
    // codex exec の引数。TOML の値はシングルクォート文字列にして、cmd.exe 経由の
    // クォート規則 (" % ! を拒否) を通す。threadId があれば `exec resume <id>`。
    static QStringList buildCodexArguments(quint16 port, const QString& token,
                                           const QString& editorPath,
                                           const QString& threadId,
                                           const QString& model = {});
    // ~/.codex/config.toml (CODEX_HOME) の model = "..."。無ければ空。
    static QString codexConfiguredModel();

protected:
    void resizeEvent(QResizeEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private slots:
    void sendPrompt();
    void stopProcess();
    void readStandardOutput();
    void readStandardError();
    void processFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void processError(QProcess::ProcessError error);

private:
    friend int runMcpSelftest();
    class ScopedCliHomeOverride {
    public:
        ScopedCliHomeOverride(const QString &codexHome, const QString &claudeHome);
        ~ScopedCliHomeOverride();
        Q_DISABLE_COPY(ScopedCliHomeOverride)

    private:
        QString m_previousCodexHome;
        QString m_previousClaudeHome;
    };
    Timeline *editorTimeline() const;
    QString promptForSend(const QString &prompt, bool approved = false, bool refine = false);
    void setupEditModes(QVBoxLayout *layout);
    void setFollowUps(bool plan, bool refine);
    void submitPrompt(const QString &prompt, bool approved = false, bool refine = false);
    ai_edit::EditMode editMode() const;
    QPushButton *m_preciseButton = nullptr;
    QPushButton *m_creativeButton = nullptr;
    QStackedWidget *m_modeStack = nullptr;
    QCheckBox *m_planFirst = nullptr;
    QPushButton *m_executePlan = nullptr;
    QComboBox *m_styleCombo = nullptr;
    QHash<QString, QPushButton *> m_styleButtons;
    QButtonGroup *m_styleGroup = nullptr;
    QLabel *m_styleDesc = nullptr;
    void refreshEditStyles(const QString &preferredId = {});
    void setStyleItem(int index, const ai_edit::EditStylePreset &style);
    void syncEditStyle();
    void updateStyleLayout(const QSize &size);
    void reloadAssets();
    void updateAssetDirLabel();
    QComboBox *m_intensity = nullptr;
    QComboBox *m_scope = nullptr;
    QCheckBox *m_visualCheck = nullptr;
    QList<QPushButton *> m_refinements;
    bool m_hasPendingPlan = false;
    bool m_hasCreativeTurn = false;
    bool m_retryPendingPlan = false;
    bool m_retryCreativeTurn = false;
    bool m_planning = false;
    bool m_planReady = false;
    QString modelSettingsKey() const;
    bool reloadModels();
    void updateModelWatchPaths();
    void scheduleModelRefresh();
    void refreshModels();
    void setTurnControlsEnabled(bool enabled);
    void beginAiTurn(bool followUp = false);
    void finishAiTurn();
    void restoreFocusAfterTurn();
    void resetAiUndo();
    QPushButton *m_newSessionButton = nullptr;
    QPushButton *m_undoAiButton = nullptr;
    quint64 m_beforeTurnId = 0;
    quint64 m_afterTurnId = 0;
    int m_turnSteps = 0;
    static void cleanupStaleConfigs();
    void appendLog(const QString& text, const QColor& color = QColor());
    void processOutputLine(const QByteArray& line);
    bool writeMcpConfig();
    void updateRunningStatus();
    void armWatchdog();
    // Dock 下部の接続状態行: MCP サーバの待受 (ポート)、接続元クライアント、CLI 検出、モデル。
    void refreshConnectionStatus();
    // 「接続 / 切断」ボタン: MCP サーバを起動 / 停止する。
    void toggleConnection();
    // codex exec --json の 1 イベント (thread.started / item.* / turn.* / error)。
    void processCodexOutputLine(const QJsonObject& object);

    MainWindow *m_mainWindow = nullptr;
    mcp::McpHttpServer *m_server = nullptr;
    QPlainTextEdit *m_log = nullptr;
    QPlainTextEdit *m_input = nullptr;
    QPushButton *m_sendButton = nullptr;
    QPushButton *m_stopButton = nullptr;
    QLabel *m_statusLabel = nullptr;
    QLabel *m_connectionLabel = nullptr;
    QPushButton *m_connectButton = nullptr;
    QComboBox *m_providerCombo = nullptr;
    QComboBox *m_modelCombo = nullptr;
    QToolButton *m_refreshModelsButton = nullptr;
    QFileSystemWatcher *m_modelWatcher = nullptr;
    QTimer *m_modelRefreshTimer = nullptr;
    QStringList m_configuredModels;
    bool m_modelRefreshPending = false;
    bool m_modelStatusRefreshPending = false;
    bool m_turnInProgress = false;
    QList<QPushButton *> m_recipeButtons;
    QComboBox *m_recipeCombo = nullptr;
    QPushButton *m_applyRecipeButton = nullptr;
    QCheckBox *m_localAssets = nullptr;
    QCheckBox *m_externalAssets = nullptr;
    QPushButton *m_assetSettings = nullptr;
    QLabel *m_assetDirLabel = nullptr;
    QString m_assetDirSummary;
    QCheckBox *m_attachContextCheck = nullptr;
    Provider m_provider = Provider::Claude;
    QString m_model;              // 起動した CLI が報告したモデル (Claude の init イベント)
    QString m_lastClientName;     // MCP サーバに initialize した最後のクライアント
    QString m_lastClientVersion;
    QProcess *m_process = nullptr;
    QTimer *m_watchdog = nullptr;
    QTimer *m_statusTimer = nullptr;
    QElapsedTimer m_runTimer;
    int m_watchdogTimeoutMs = 120000;
    QByteArray m_stdoutBuffer;
    QByteArray m_stderrBuffer;
    QString m_stderrText;
    QString m_configPath;
    QString m_sessionId;
    QString m_sessionWorkDir;
    bool m_gotResult = false;
    bool m_gotError = false;
    bool m_sessionResumeFailureReported = false;
};
