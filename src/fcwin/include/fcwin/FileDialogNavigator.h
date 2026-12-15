#pragma once

#include <QString>
#include <QtGlobal>

namespace fc::win {

class FileDialogNavigator final {
public:
    // Проверяет, что path — существующий локальный каталог, пригодный для
    // навигации в системном файловом диалоге (не VFS/архив/shell-пространство).
    static bool isNavigableFolderPath(const QString& path);

    // Программно переходит в targetPath внутри активного файлового диалога.
    // Возвращает true, если основная или резервная последовательность отправлена.
    static bool navigateToFolder(quintptr dialogHwnd, const QString& targetPath);
};

} // namespace fc::win
