#include "FeatureGuideDialog.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QTabWidget>
#include <QTextBrowser>
#include <QTextDocument>
#include <QToolButton>
#include <QVBoxLayout>

QString formatRichToolTip(const QString &title, const QString &description, const QString &hint)
{
    return QStringLiteral("<b>%1</b><br>%2<br><i>%3</i>")
        .arg(title.toHtmlEscaped(), description.toHtmlEscaped(), hint.toHtmlEscaped());
}

ToolGuide ToolGuide::textTool()
{
    return {"テキストツール", "プレビュー上でドラッグして枠を作り、字幕やタイトルを直接入力します。",
            "開始時間と表示時間を確認してから「適用」を押します。"};
}

ToolGuide ToolGuide::workspace(const QString &name)
{
    if (name == "編集")
        return {name, "左上の素材パネルから動画をタイムラインに並べ、"
                      "左下のエフェクトコントロールで位置や効果を微調整できます。",
                "切りたい位置に再生ヘッドを移動し、S で分割します。"};
    if (name == "エフェクト")
        return {name, "左上のエフェクト一覧で効果を選び、"
                      "左下のエフェクトコントロールで強さやアニメーションを調整します。",
                "先にタイムラインで対象のクリップを選びます。"};
    if (name == "カラー")
        return {name, "右下のカラーグレーディングで明るさや色合いを整え、"
                      "右上のスコープで明るさや色の分布を確認します。",
                "左上のギャラリーにスチルを保存して、補正前後を比較できます。"};
    if (name == "オーディオ")
        return {name, "下のミキサーでトラックごとの音量を調整し、"
                      "右上のラウドネス・スペクトラム・メーターのタブで音を確認します。"
                      "右下のオーディオバスで音の送り先を設定します。",
                "声が聞き取りにくいときは、再生しながら BGM を下げます。"};
    return {name, "保存しておいたパネルの配置とウィンドウの大きさを呼び出します。",
            "配置の保存は「表示」→「ワークスペース」から行えます。"};
}

FeatureGuideDialog::FeatureGuideDialog(QWidget *parent) : QDialog(parent)
{
    setObjectName("FeatureGuideDialog");
    setWindowTitle("機能ガイド / クイックスタート");
    resize(640, 480);
    auto *layout = new QVBoxLayout(this);
    auto *tabs = new QTabWidget(this);
    tabs->setObjectName("FeatureGuideTabs");
    layout->addWidget(tabs);
    auto addPage = [tabs](const QString &title, const QString &html) {
        auto *page = new QTextBrowser(tabs);
        page->document()->setDocumentMargin(16);
        page->setHtml(html);
        tabs->addTab(page, title);
    };
    addPage("クイックスタート", QStringLiteral(
        "<h3>1　素材を読み込む</h3>"
        "「開く」(Ctrl+O) で動画を選びます。タイムラインに並ぶ映像のひと区切りを「クリップ」と呼びます。"
        "<h3>2　不要な場面をカットする</h3>"
        "クリップを選び、不要な部分の始めと終わりに再生位置を合わせて、それぞれ S で分割します。"
        "間のクリップを選んで Delete で削除します。間違えたら Ctrl+Z で戻せます。"
        "<h3>3　テキストとエフェクトを加える</h3>"
        "「テキスト」を押し、プレビュー上で枠をドラッグして文字を入力します。"
        "映像をぼかすにはクリップを選び、「効果」からぼかしを選びます。"
        "<h3>4　動画を書き出す</h3>"
        "Space で再生して映像と音を確認します。Ctrl+S で編集内容を保存し、"
        "「出力」(Ctrl+E) で保存先と形式を選んで動画を書き出します。"));
    addPage("ツール・パネル一覧", QStringLiteral(
        "<h3>上部のツールと標準ショートカット</h3>"
        "<p><b>分割 (S) ・ コピー (Ctrl+C) ・ 貼り付け (Ctrl+V)</b><br>"
        "クリップを切り分け、再生ヘッドの位置に複製できます。</p>"
        "<p><b>テキスト</b>　画面に直接入力します。T でテロップ追加ダイアログも開けます。<br>"
        "<b>色補正 (Ctrl+G) ・ 効果 (Ctrl+Shift+F)</b>　選んだ映像の見た目を変えます。<br>"
        "<b>マーカー (Ctrl+M)</b>　あとで見直す位置に目印を付けます。</p>"
        "<h3>左パネル</h3>"
        "<p><b>左上</b><br>"
        "<b>素材（メディアプール）</b>　動画・画像・音声を整理してタイムラインに配置します。<br>"
        "<b>エフェクト（エフェクトライブラリ）</b>　映像に加える効果を探します。</p>"
        "<p><b>左下</b><br>"
        "<b>エフェクトコントロール</b>　選んだクリップの位置や効果のパラメーター、アニメーションを調整します。</p>"
        "<h3>右パネル</h3>"
        "<b>カラー</b>　右上のスコープで映像を確認し、右下で明るさや色を調整します。<br>"
        "<b>オーディオ</b>　右上のメーターなどで音を確認し、右下のオーディオバスで音の送り先を設定します。"));
    QString workspaces = QStringLiteral(
        "<p>上部のボタンか「表示」→「ワークスペース」で作業に合わせてパネルを切り替えます。</p>");
    for (const auto *name : {"編集", "エフェクト", "カラー", "オーディオ"}) {
        const auto guide = ToolGuide::workspace(name);
        workspaces += QStringLiteral("<h3>%1</h3>%2<br>%3").arg(guide.title, guide.description, guide.hint);
    }
    addPage("ワークスペース", workspaces);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
}

ToolGuidePopup::ToolGuidePopup(QWidget *parent) : QFrame(parent)
{
    setObjectName("ToolGuidePopup");
    setFrameShape(QFrame::StyledPanel);
    setAutoFillBackground(true);
    setFocusPolicy(Qt::NoFocus);
    hide();

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 12, 16, 12);
    auto *header = new QHBoxLayout;
    m_title = new QLabel(this);
    auto font = m_title->font();
    font.setBold(true);
    m_title->setFont(font);
    header->addWidget(m_title, 1);
    auto *dismiss = new QToolButton(this);
    dismiss->setText("×");
    dismiss->setAccessibleName("ガイドを閉じる");
    dismiss->setFocusPolicy(Qt::NoFocus);
    connect(dismiss, &QToolButton::clicked, this, &QWidget::close);
    header->addWidget(dismiss);
    layout->addLayout(header);
    m_description = new QLabel(this);
    m_hint = new QLabel(this);
    for (auto *label : {m_title, m_description, m_hint}) {
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
    }
    layout->addWidget(m_description);
    layout->addWidget(m_hint);
    m_dontShow = new QCheckBox("次回から表示しない", this);
    m_dontShow->setObjectName("toolGuideDontShowCheck");
    m_dontShow->setFocusPolicy(Qt::NoFocus);
    layout->addWidget(m_dontShow);
}

void ToolGuidePopup::showGuide(const ToolGuide &guide)
{
    if (isHidden())
        m_dontShow->setChecked(false);
    m_title->setText(guide.title);
    m_description->setText(guide.description);
    m_hint->setText("コツ　" + guide.hint);
    show();
    reposition();
    raise();
}

void ToolGuidePopup::reposition()
{
    constexpr int margin = 16;
    const auto area = parentWidget()->rect().adjusted(margin, margin, -margin, -margin);
    const int popupWidth = qMin(360, area.width());
    resize(popupWidth, layout()->totalHeightForWidth(popupWidth));
    move(area.right() + 1 - width(), area.bottom() + 1 - height());
}

void ToolGuidePopup::closeEvent(QCloseEvent *event)
{
    QFrame::closeEvent(event);
    if (m_dontShow->isChecked()) {
        m_dontShow->setChecked(false);
        emit disableRequested();
    }
}
