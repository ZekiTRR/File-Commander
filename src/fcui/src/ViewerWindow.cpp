#include "fcui/ViewerWindow.h"

#include "fcui/HexView.h"

#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFutureWatcher>
#include <QPainter>
#include <QPlainTextEdit>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QToolBar>
#include <QtConcurrentRun>

#include <algorithm>
#include <expected>

namespace fc {
namespace {

using LoadResult = std::expected<QByteArray, QString>;

constexpr qint64 maxFileBytes = 64 * 1024 * 1024;
constexpr qsizetype maxTextBytes = 8 * 1024 * 1024;

bool looksLikeImage(const QString& path)
{
    static const QStringList extensions = {QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
                                          QStringLiteral("bmp"), QStringLiteral("gif"), QStringLiteral("webp"),
                                          QStringLiteral("ico"), QStringLiteral("tif"), QStringLiteral("tiff")};
    return extensions.contains(QFileInfo(path).suffix().toLower());
}

bool looksLikeText(const QByteArray& data)
{
    if (data.startsWith("\xEF\xBB\xBF") || data.startsWith("\xFF\xFE") || data.startsWith("\xFE\xFF"))
    {
        return true;
    }
    const qsizetype probe = std::min<qsizetype>(data.size(), 4096);
    for (qsizetype i = 0; i < probe; ++i)
    {
        if (data[i] == '\0')
        {
            return false;
        }
    }
    return true;
}

QString decodeText(const QByteArray& data)
{
    if (data.startsWith("\xEF\xBB\xBF"))
    {
        return QString::fromUtf8(data.sliced(3));
    }
    if (data.startsWith("\xFF\xFE"))
    {
        return QString::fromUtf16(reinterpret_cast<const char16_t*>(data.constData() + 2),
                                 (data.size() - 2) / 2);
    }
    if (data.startsWith("\xFE\xFF"))
    {
        QByteArray copy = data.sliced(2);
        for (qsizetype i = 0; i + 1 < copy.size(); i += 2)
        {
            std::swap(copy[i], copy[i + 1]);
        }
        return QString::fromUtf16(reinterpret_cast<const char16_t*>(copy.constData()), copy.size() / 2);
    }
    const QString text = QString::fromUtf8(data);
    if (!text.contains(QChar::ReplacementCharacter))
    {
        return text;
    }
    return QString::fromLocal8Bit(data); // ANSI fallback (native NLS, no ICU)
}

// Draws the image centered and aspect-preserving; repaints on resize.
class ImagePage final : public QWidget
{
public:
    explicit ImagePage(QWidget* parent = nullptr)
        : QWidget(parent)
    {
    }

    void setImage(const QImage& image)
    {
        m_image = image;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        if (m_image.isNull())
        {
            return;
        }
        QPainter painter(this);
        painter.fillRect(rect(), palette().base());
        const QSize scaled = m_image.size().scaled(size(), Qt::KeepAspectRatio);
        const QRect target(QPoint((width() - scaled.width()) / 2, (height() - scaled.height()) / 2), scaled);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(target, m_image);
    }

private:
    QImage m_image;
};

} // namespace

ViewerWindow::ViewerWindow(const QString& path, QWidget* parent)
    : QMainWindow(parent)
    , m_path(path)
{
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(QDir::toNativeSeparators(path));
    resize(900, 600);

    m_modeCombo = new QComboBox(this);
    m_modeCombo->addItem(tr("Text"), static_cast<int>(Mode::Text));
    m_modeCombo->addItem(tr("Hex"), static_cast<int>(Mode::Hex));
    m_modeCombo->addItem(tr("Image"), static_cast<int>(Mode::Image));
    connect(m_modeCombo, &QComboBox::currentIndexChanged, this, [this](int index) {
        setMode(static_cast<Mode>(m_modeCombo->itemData(index).toInt()));
    });

    auto* toolbar = addToolBar(tr("View"));
    toolbar->setMovable(false);
    toolbar->addWidget(m_modeCombo);

    m_text = new QPlainTextEdit(this);
    m_text->setReadOnly(true);
    m_text->setLineWrapMode(QPlainTextEdit::NoWrap);
    QFont textFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    textFont.setPointSize(10);
    m_text->setFont(textFont);

    m_hex = new HexView(this);
    m_imagePage = new ImagePage(this);

    m_stack = new QStackedWidget(this);
    m_stack->addWidget(m_text);
    m_stack->addWidget(m_hex);
    m_stack->addWidget(m_imagePage);
    setCentralWidget(m_stack);

    load();
}

void ViewerWindow::load()
{
    auto* watcher = new QFutureWatcher<LoadResult>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        const LoadResult result = watcher->result();
        watcher->deleteLater();
        if (!result)
        {
            m_text->setPlainText(tr("Could not read file:\n%1").arg(result.error()));
            setMode(Mode::Text);
            return;
        }
        applyContent(*result);
    });
    watcher->setFuture(QtConcurrent::run([path = m_path]() -> LoadResult {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
        {
            return std::unexpected(file.errorString());
        }
        return file.read(maxFileBytes);
    }));
}

void ViewerWindow::applyContent(const QByteArray& content)
{
    m_hex->setData(content);

    if (looksLikeImage(m_path))
    {
        QImage image;
        if (image.loadFromData(content))
        {
            m_imageData = image;
            // m_imagePage is the ImagePage created in the constructor.
            static_cast<ImagePage*>(m_imagePage)->setImage(image);
        }
    }

    if (looksLikeText(content))
    {
        const QByteArray textData = content.size() > maxTextBytes ? content.first(maxTextBytes) : content;
        m_text->setPlainText(decodeText(textData));
        if (content.size() > maxTextBytes)
        {
            m_text->appendPlainText(tr("\n[text truncated at %1 MB; use Hex for the rest]")
                                        .arg(maxTextBytes / (1024 * 1024)));
        }
        setMode(Mode::Text);
    }
    else
    {
        setMode(Mode::Hex);
    }
}

void ViewerWindow::setMode(Mode mode)
{
    if (mode == Mode::Image && m_imageData.isNull())
    {
        mode = Mode::Hex;
    }
    m_stack->setCurrentIndex(static_cast<int>(mode));
    const int comboIndex = m_modeCombo->findData(static_cast<int>(mode));
    if (comboIndex >= 0 && m_modeCombo->currentIndex() != comboIndex)
    {
        const QSignalBlocker blocker(m_modeCombo);
        m_modeCombo->setCurrentIndex(comboIndex);
    }
}

} // namespace fc
