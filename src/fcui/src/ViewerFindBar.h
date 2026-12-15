#pragma once

#include <QByteArray>
#include <QString>
#include <QWidget>

class QComboBox;
class QEvent;
class QLabel;
class QLineEdit;
class QToolButton;

namespace fc {

// Compact non-modal find bar for the text/hex viewer, meant to be placed in
// the viewer's toolbar. It only collects the query and mode: the owner
// performs the actual search in response to nextRequested() and
// previousRequested(), and builds the byte pattern for hex mode with
// encodeHexPattern().
//
// Key handling while any control of the panel has focus:
//   Esc          -> hideBar() + closed()
//   F3           -> nextRequested()
//   Shift+F3     -> previousRequested()
// and while the query field has focus:
//   Enter        -> nextRequested()
//   Shift+Enter  -> previousRequested()
// ShortcutOverride is accepted for Esc/F3 (and Shift+F3) on every control
// and for Return/Shift+Return on the query field, so the viewer window's
// WidgetWithChildrenShortcut Esc/F3 (close viewer) does not fire while the
// find bar is in use. Return/Space on the buttons keep their normal
// QToolButton activation. The Close button hides the bar and emits closed();
// hideBar() hides silently (programmatic).
class ViewerFindBar final : public QWidget
{
    Q_OBJECT

public:
    enum class Kind { Text, Hex };
    enum class HexMode { HexSignature = 0, Ascii = 1, UnicodeLE = 2, UnicodeBE = 3 };

    explicit ViewerFindBar(QWidget* parent = nullptr);
    ~ViewerFindBar() override = default;

    void setKind(Kind kind);
    [[nodiscard]] Kind kind() const;

    [[nodiscard]] QString query() const;
    void setQuery(const QString& text);

    // Current mode of the hex combo box (HexMode value). Meaningful in
    // Hex kind; while in Text kind it keeps the last selected hex mode.
    [[nodiscard]] int hexMode() const;

    // Encodes query() into the byte pattern for the current hex mode:
    //   HexSignature: hex digits with spaces/tabs/commas and 0x or \x
    //                 prefixes stripped; must be non-empty and even length.
    //   Ascii:        one byte per character; characters above U+00FF fail.
    //   UnicodeLE/BE: UTF-16 code units of the string, little/big endian,
    //                 no BOM.
    // Returns false and fills *error (when non-null) on invalid input; on
    // failure *pattern (when non-null) is cleared.
    [[nodiscard]] bool encodeHexPattern(QByteArray* pattern, QString* error = nullptr) const;

    // Shows the bar configured for kind, focuses and selects the query
    // field. When initialQuery is supplied (even empty) it replaces the
    // current text; otherwise the previous query is kept and selected.
    void showForMode(Kind kind, const QString& initialQuery = {});

    // Programmatic hide: does not emit closed().
    void hideBar();

    void setStatus(const QString& text, bool error = false);

    [[nodiscard]] QLineEdit* lineEdit() const;

signals:
    void nextRequested();
    void previousRequested();
    void closed();
    void queryChanged();
    void modeChanged();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void applyKindToControls();
    void closeByUser();

    QLineEdit* m_edit = nullptr;       // NOLINT: Qt-parented widget
    QComboBox* m_mode = nullptr;       // NOLINT: Qt-parented widget
    QToolButton* m_previous = nullptr; // NOLINT: Qt-parented widget
    QToolButton* m_next = nullptr;     // NOLINT: Qt-parented widget
    QToolButton* m_close = nullptr;    // NOLINT: Qt-parented widget
    QLabel* m_status = nullptr;        // NOLINT: Qt-parented widget
    Kind m_kind = Kind::Text;
};

} // namespace fc
