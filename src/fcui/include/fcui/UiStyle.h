#pragma once

#include <QAbstractButton>
#include <QColor>
#include <QList>
#include <QSize>
#include <QString>
#include <QVariant>
#include <QWidget>

class QLabel;
class QPushButton;

namespace fc::uistyle {

// Role tokens derived from the current QPalette, so every theme (dark,
// system light, Total Commander palettes) and the custom accent color
// from Settings are followed automatically.
struct Tokens
{
    bool dark = true;
    QColor app;
    QColor chrome;
    QColor surface;
    QColor raised;
    QColor hover;
    QColor sunken;
    QColor line;
    QColor lineSoft;
    QColor text;
    QColor text2;
    QColor text3;
    QColor accent;
    QColor accentHover;
    QColor accentSoft;
    QColor onAccent;
    QColor selection;
    QColor selectionText;
    QColor danger;
    QColor dangerSoft;
    QColor ok;
    QColor warn;
    QColor warnSoft;
    QColor codeBg;
    QColor kw;
    QColor str;
    QColor num;
    QColor com;
    QColor fn;
    QColor folder;
};

Tokens tokens();
// Interpolates two colors: percentA of a, the rest of b.
QColor mix(const QColor& a, const QColor& b, int percentA);
QColor withAlpha(const QColor& color, int alpha);

// Applies the shared dialog/controls stylesheet to root (a dialog or any
// container). Roles are picked with dynamic properties, see setRole()/setKind().
void applyStyle(QWidget* root);
void setRole(QWidget* widget, const char* role);
void setKind(QWidget* widget, const char* kind);

QPushButton* makeButton(const QString& text, const char* kind, QWidget* parent);
QLabel* makeLabel(const QString& text, const char* role, QWidget* parent);
void applyLabelFont(QLabel* label, const char* role);

// Row of mutually exclusive flat buttons inside a sunken pill.
class SegmentedControl final : public QWidget
{
    Q_OBJECT

public:
    explicit SegmentedControl(QWidget* parent = nullptr);
    void addOption(const QString& text, const QVariant& data);
    [[nodiscard]] int count() const;
    [[nodiscard]] int currentIndex() const;
    [[nodiscard]] QVariant currentData() const;
    void setCurrentIndex(int index);
    void setCurrentData(const QVariant& data);

signals:
    void currentIndexChanged(int index);

private:
    QList<QPushButton*> m_buttons; // NOLINT: Qt-parented widgets
    int m_current = -1;
};

// Painted on/off switch that behaves like a checkable button (text optional).
class ToggleSwitch final : public QAbstractButton
{
    Q_OBJECT

public:
    explicit ToggleSwitch(const QString& text = {}, QWidget* parent = nullptr);
    [[nodiscard]] QSize sizeHint() const override;
    [[nodiscard]] QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
};

} // namespace fc::uistyle
