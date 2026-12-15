#pragma once

#include <QObject>
#include <QString>

#include <memory>

namespace fc::win {

// Installs a low-level keyboard hook (WH_KEYBOARD_LL) that intercepts the
// Win+E shortcut and emits winEPressed() instead of letting Windows open
// Explorer. start()/stop() must be called on the GUI thread; the hook is
// removed again in stop() and in the destructor.
class WinKeyHook final : public QObject {
    Q_OBJECT
public:
    explicit WinKeyHook(QObject* parent = nullptr);
    ~WinKeyHook() override;
    bool start(QString* error = nullptr);
    void stop();
    bool isActive() const;
signals:
    void winEPressed();
private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace fc::win
