#include "CelAnimationDialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QTabletEvent>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

class CelCanvasWidget : public QWidget
{
    Q_OBJECT

public:
    explicit CelCanvasWidget(celanim::CelAnimationDocument *doc, QWidget *parent = nullptr)
        : QWidget(parent)
        , m_doc(doc)
    {
        setMinimumSize(640, 360);
        setMouseTracking(false);
    }

    void setFrameIndex(int idx) { m_frameIndex = idx; update(); }
    void setOnionSkin(bool on) { m_onionSkin = on; update(); }
    void setBrushParams(const QColor &color, double width, bool eraser)
    {
        m_color = color;
        m_width = width;
        m_eraser = eraser;
    }

signals:
    void strokeStarted();
    void strokeCommitted();

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), QColor(36, 38, 44));
        if (!m_doc)
            return;

        const QImage rendered = m_onionSkin
            ? m_doc->renderFrameWithOnionSkin(m_frameIndex, 2, 1, 0.35, true)
            : m_doc->renderFrame(m_frameIndex, false);
        const QRect dst = targetRect();
        p.drawImage(dst, rendered);
        p.setPen(QPen(QColor(90, 96, 110), 1.0));
        p.drawRect(dst.adjusted(0, 0, -1, -1));
    }

    void mousePressEvent(QMouseEvent *ev) override
    {
        if (ev->button() == Qt::LeftButton)
            beginStroke(ev->position(), 1.0);
    }

    void mouseMoveEvent(QMouseEvent *ev) override
    {
        if (m_drawing && (ev->buttons() & Qt::LeftButton))
            continueStroke(ev->position(), 1.0);
    }

    void mouseReleaseEvent(QMouseEvent *ev) override
    {
        if (m_drawing && ev->button() == Qt::LeftButton)
            endStroke();
    }

    void tabletEvent(QTabletEvent *ev) override
    {
        if (ev->type() == QEvent::TabletPress) {
            beginStroke(ev->position(), std::clamp(ev->pressure(), 0.1, 1.0));
            ev->accept();
        } else if (ev->type() == QEvent::TabletMove && m_drawing) {
            continueStroke(ev->position(), std::clamp(ev->pressure(), 0.1, 1.0));
            ev->accept();
        } else if (ev->type() == QEvent::TabletRelease && m_drawing) {
            endStroke();
            ev->accept();
        }
    }

private:
    QRect targetRect() const
    {
        if (!m_doc || m_doc->width <= 0 || m_doc->height <= 0)
            return rect();
        const double sx = static_cast<double>(width()) / m_doc->width;
        const double sy = static_cast<double>(height()) / m_doc->height;
        const double s = std::min(sx, sy);
        const int w = std::max(1, static_cast<int>(std::llround(m_doc->width * s)));
        const int h = std::max(1, static_cast<int>(std::llround(m_doc->height * s)));
        return QRect((width() - w) / 2, (height() - h) / 2, w, h);
    }

    QPointF mapToDoc(const QPointF &widgetPos) const
    {
        const QRect dst = targetRect();
        const double nx = (widgetPos.x() - dst.left()) / std::max(1, dst.width());
        const double ny = (widgetPos.y() - dst.top()) / std::max(1, dst.height());
        return QPointF(nx * m_doc->width, ny * m_doc->height);
    }

    void beginStroke(const QPointF &pos, double pressure)
    {
        if (!m_doc || m_frameIndex < 0 || m_frameIndex >= m_doc->frames.size()) return;
        // Stop playback first so the frame cannot advance underneath an active stroke.
        emit strokeStarted();
        m_drawing = true;
        m_strokeFrameIndex = m_frameIndex;
        celanim::CelStroke st;
        st.color = m_color;
        st.width = m_width;
        st.isEraser = m_eraser;
        st.points.append(mapToDoc(pos));
        st.pressures.append(pressure);
        m_doc->addStroke(m_frameIndex, st);
        update();
    }

    void continueStroke(const QPointF &pos, double pressure)
    {
        // Points always go to the frame the stroke started on, even if the visible
        // frame changed meanwhile.
        const int frame = m_strokeFrameIndex;
        if (!m_doc || frame < 0 || frame >= m_doc->frames.size())
            return;
        auto &strokes = m_doc->frames[frame].strokes;
        if (strokes.isEmpty()) return;
        strokes.last().points.append(mapToDoc(pos));
        strokes.last().pressures.append(pressure);
        update();
    }

    void endStroke()
    {
        m_drawing = false;
        m_strokeFrameIndex = -1;
        update();
        emit strokeCommitted();
    }

    celanim::CelAnimationDocument *m_doc = nullptr;
    int m_frameIndex = 0;
    int m_strokeFrameIndex = -1;
    bool m_onionSkin = true;
    bool m_drawing = false;
    QColor m_color = Qt::black;
    double m_width = 5.0;
    bool m_eraser = false;
};

CelAnimationDialog::CelAnimationDialog(QWidget *parent)
    : QDialog(parent)
    , m_doc(1280, 720, 12.0)
{
    setWindowTitle(QStringLiteral("2D コマ撮り / セル作画スタジオ (オニオンスキン対応)"));
    setObjectName(QStringLiteral("CelAnimationDialog"));
    resize(840, 580);

    auto *root = new QVBoxLayout(this);

    auto *toolRow = new QHBoxLayout();
    m_onionCheck = new QCheckBox(QStringLiteral("オニオンスキン (前=赤 / 次=青)"), this);
    m_onionCheck->setObjectName(QStringLiteral("cel_onion_check"));
    m_onionCheck->setChecked(true);
    m_eraserCheck = new QCheckBox(QStringLiteral("消しゴム"), this);
    m_eraserCheck->setObjectName(QStringLiteral("cel_eraser_check"));

    m_colorCombo = new QComboBox(this);
    m_colorCombo->setObjectName(QStringLiteral("cel_color_combo"));
    m_colorCombo->addItem(QStringLiteral("黒 (主線)"), QColor(20, 20, 24));
    m_colorCombo->addItem(QStringLiteral("赤 (ラフ)"), QColor(220, 50, 60));
    m_colorCombo->addItem(QStringLiteral("青 (下描き)"), QColor(40, 110, 220));
    m_colorCombo->addItem(QStringLiteral("緑 (ガイド)"), QColor(35, 165, 90));

    m_brushSizeSpin = new QDoubleSpinBox(this);
    m_brushSizeSpin->setObjectName(QStringLiteral("cel_brush_size_spin"));
    m_brushSizeSpin->setRange(1.0, 64.0);
    m_brushSizeSpin->setValue(5.0);

    m_fpsCombo = new QComboBox(this);
    m_fpsCombo->setObjectName(QStringLiteral("cel_fps_combo"));
    m_fpsCombo->addItem(QStringLiteral("8 fps (3コマ打ち)"), 8.0);
    m_fpsCombo->addItem(QStringLiteral("12 fps (2コマ打ち)"), 12.0);
    m_fpsCombo->addItem(QStringLiteral("24 fps (フルアニメ)"), 24.0);
    m_fpsCombo->addItem(QStringLiteral("30 fps"), 30.0);
    m_fpsCombo->setCurrentIndex(1);

    toolRow->addWidget(m_onionCheck);
    toolRow->addWidget(m_eraserCheck);
    toolRow->addWidget(new QLabel(QStringLiteral("色:"), this));
    toolRow->addWidget(m_colorCombo);
    toolRow->addWidget(new QLabel(QStringLiteral("太さ:"), this));
    toolRow->addWidget(m_brushSizeSpin);
    toolRow->addWidget(new QLabel(QStringLiteral("FPS:"), this));
    toolRow->addWidget(m_fpsCombo);
    toolRow->addStretch();
    root->addLayout(toolRow);

    m_canvas = new CelCanvasWidget(&m_doc, this);
    m_canvas->setObjectName(QStringLiteral("cel_canvas_widget"));
    root->addWidget(m_canvas, 1);

    auto *frameRow = new QHBoxLayout();
    auto *prevBtn = new QPushButton(QStringLiteral("◀ 前のコマ"), this);
    auto *nextBtn = new QPushButton(QStringLiteral("次のコマ ▶"), this);
    auto *addBtn = new QPushButton(QStringLiteral("+ 新規コマ"), this);
    addBtn->setObjectName(QStringLiteral("cel_add_frame_btn"));
    auto *dupBtn = new QPushButton(QStringLiteral("コマ複製"), this);
    auto *delBtn = new QPushButton(QStringLiteral("コマ削除"), this);
    auto *undoBtn = new QPushButton(QStringLiteral("1画戻す"), this);
    auto *playBtn = new QPushButton(QStringLiteral("再生 / 停止"), this);
    auto *exportBtn = new QPushButton(QStringLiteral("連番 PNG 書き出し..."), this);
    exportBtn->setObjectName(QStringLiteral("cel_export_png_btn"));

    m_frameLabel = new QLabel(this);
    m_frameLabel->setObjectName(QStringLiteral("cel_frame_label"));

    frameRow->addWidget(prevBtn);
    frameRow->addWidget(m_frameLabel);
    frameRow->addWidget(nextBtn);
    frameRow->addWidget(addBtn);
    frameRow->addWidget(dupBtn);
    frameRow->addWidget(delBtn);
    frameRow->addWidget(undoBtn);
    frameRow->addWidget(playBtn);
    frameRow->addStretch();
    frameRow->addWidget(exportBtn);
    root->addLayout(frameRow);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    root->addWidget(buttons);

    m_playTimer = new QTimer(this);
    connect(m_playTimer, &QTimer::timeout, this, &CelAnimationDialog::onPlayTick);
    connect(m_canvas, &CelCanvasWidget::strokeStarted, m_playTimer, &QTimer::stop);

    connect(prevBtn, &QPushButton::clicked, this, &CelAnimationDialog::onPrevFrame);
    connect(nextBtn, &QPushButton::clicked, this, &CelAnimationDialog::onNextFrame);
    connect(addBtn, &QPushButton::clicked, this, &CelAnimationDialog::onAddFrame);
    connect(dupBtn, &QPushButton::clicked, this, &CelAnimationDialog::onDuplicateFrame);
    connect(delBtn, &QPushButton::clicked, this, &CelAnimationDialog::onDeleteFrame);
    connect(undoBtn, &QPushButton::clicked, this, &CelAnimationDialog::onUndoStroke);
    connect(playBtn, &QPushButton::clicked, this, &CelAnimationDialog::onTogglePlay);
    connect(exportBtn, &QPushButton::clicked, this, &CelAnimationDialog::onExportPngSequence);
    connect(m_onionCheck, &QCheckBox::toggled, this, &CelAnimationDialog::onToolParamsChanged);
    connect(m_eraserCheck, &QCheckBox::toggled, this, &CelAnimationDialog::onToolParamsChanged);
    connect(m_colorCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &CelAnimationDialog::onToolParamsChanged);
    connect(m_brushSizeSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, &CelAnimationDialog::onToolParamsChanged);
    connect(m_fpsCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &CelAnimationDialog::onToolParamsChanged);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    onToolParamsChanged();
    refreshCanvasAndLabel();
}

void CelAnimationDialog::setCurrentFrameIndex(int idx)
{
    m_currentFrame = qBound(0, idx, qMax(0, m_doc.frameCount() - 1));
    refreshCanvasAndLabel();
}

bool CelAnimationDialog::onionSkinEnabled() const
{
    return m_onionCheck && m_onionCheck->isChecked();
}

void CelAnimationDialog::setOnionSkinEnabled(bool on)
{
    if (m_onionCheck)
        m_onionCheck->setChecked(on);
}

QStringList CelAnimationDialog::exportSequenceToDir(const QString &dirPath, QString *errorOut) const
{
    return m_doc.exportPngSequence(dirPath, QStringLiteral("cel_"), errorOut);
}

void CelAnimationDialog::onAddFrame()
{
    const int next = m_doc.addFrame(m_currentFrame);
    if (next < 0) {
        QMessageBox::information(this, QStringLiteral("コマ数の上限"),
                                 QStringLiteral("コマ数は最大 %1 までです。").arg(celanim::kMaxFrameCount));
        return;
    }
    m_currentFrame = next;
    refreshCanvasAndLabel();
}

void CelAnimationDialog::onDuplicateFrame()
{
    const int next = m_doc.duplicateFrame(m_currentFrame);
    if (next < 0 && !m_doc.canAddFrame()) {
        QMessageBox::information(this, QStringLiteral("コマ数の上限"),
                                 QStringLiteral("コマ数は最大 %1 までです。").arg(celanim::kMaxFrameCount));
        return;
    }
    if (next >= 0)
        m_currentFrame = next;
    refreshCanvasAndLabel();
}

void CelAnimationDialog::onDeleteFrame()
{
    if (m_doc.deleteFrame(m_currentFrame))
        m_currentFrame = qBound(0, m_currentFrame, m_doc.frameCount() - 1);
    refreshCanvasAndLabel();
}

void CelAnimationDialog::onPrevFrame()
{
    setCurrentFrameIndex(m_currentFrame - 1);
}

void CelAnimationDialog::onNextFrame()
{
    setCurrentFrameIndex(m_currentFrame + 1);
}

void CelAnimationDialog::onUndoStroke()
{
    m_doc.undoLastStroke(m_currentFrame);
    refreshCanvasAndLabel();
}

void CelAnimationDialog::onTogglePlay()
{
    if (m_playTimer->isActive()) {
        m_playTimer->stop();
    } else {
        const int intervalMs = qMax(16, static_cast<int>(std::llround(1000.0 / qMax(1.0, m_doc.fps))));
        m_playTimer->start(intervalMs);
    }
}

void CelAnimationDialog::onPlayTick()
{
    if (m_doc.frameCount() <= 1) return;
    m_currentFrame = (m_currentFrame + 1) % m_doc.frameCount();
    refreshCanvasAndLabel();
}

void CelAnimationDialog::onExportPngSequence()
{
    const QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("連番 PNG 出力先フォルダを選択"));
    if (dir.isEmpty()) return;
    QString err;
    const QStringList files = exportSequenceToDir(dir, &err);
    if (!files.isEmpty()) {
        emit sequenceExported(files, m_doc.fps);
        QMessageBox::information(this, QStringLiteral("書き出し完了"),
                                 QStringLiteral("%1 枚の連番 PNG を書き出しました:\n%2").arg(files.size()).arg(dir));
    } else {
        QMessageBox::warning(this, QStringLiteral("書き出し失敗"), err);
    }
}

void CelAnimationDialog::onToolParamsChanged()
{
    if (m_fpsCombo) {
        m_doc.fps = std::clamp(m_fpsCombo->currentData().toDouble(), celanim::kMinFps, celanim::kMaxFps);
        // Keep an active playback in step with the newly chosen frame rate.
        if (m_playTimer && m_playTimer->isActive())
            m_playTimer->setInterval(qMax(16, static_cast<int>(std::llround(1000.0 / m_doc.fps))));
    }
    if (m_canvas) {
        m_canvas->setOnionSkin(onionSkinEnabled());
        const QColor col = m_colorCombo ? m_colorCombo->currentData().value<QColor>() : QColor(Qt::black);
        const double w = m_brushSizeSpin ? m_brushSizeSpin->value() : 5.0;
        const bool er = m_eraserCheck && m_eraserCheck->isChecked();
        m_canvas->setBrushParams(col, w, er);
    }
}

void CelAnimationDialog::refreshCanvasAndLabel()
{
    if (m_canvas)
        m_canvas->setFrameIndex(m_currentFrame);
    if (m_frameLabel)
        m_frameLabel->setText(QStringLiteral("Frame %1 / %2").arg(m_currentFrame + 1).arg(m_doc.frameCount()));
}

#include "CelAnimationDialog.moc"
