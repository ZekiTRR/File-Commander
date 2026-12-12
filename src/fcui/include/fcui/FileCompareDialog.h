#pragma once

#include <QDialog>
#include <QString>

#include <memory>

namespace fc {

// Side-by-side compare dialog for two files. Both files are read and diffed on
// a worker thread; the UI thread only renders the result. The view switches
// automatically between a line diff for text, a virtualized hex diff for
// binary data, and a side-by-side image view when both files decode as
// images, and the user can force any of the modes.
class FileCompareDialog final : public QDialog
{
    Q_OBJECT

public:
    FileCompareDialog(const QString& leftPath, const QString& rightPath, QWidget* parent = nullptr);
    ~FileCompareDialog() override;

    FileCompareDialog(const FileCompareDialog&) = delete;
    FileCompareDialog& operator=(const FileCompareDialog&) = delete;
    FileCompareDialog(FileCompareDialog&&) = delete;
    FileCompareDialog& operator=(FileCompareDialog&&) = delete;

private:
    void done(int result) override;

    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace fc
