# Third-party provenance

Проект вдохновлён архитектурой и UX существующих файловых менеджеров.
Код копируется только из источников с совместимой лицензией и с явной
пометкой в месте заимствования.

## Изученные проекты

| Проект | Лицензия | Что берём |
|---|---|---|
| Arke | AGPL-3.0 | идеи: NTFS USN/MFT-индексатор, превью форматов, timeline, thumb cache, WPD/MTP |
| rustyfiles | MIT | идеи: shell-интеграция, fast copy/delete/recycle, disk usage, дубликаты, Git-статус, Everything-мост |
| Open Samandarin | GPL-2.0 | идеи: движок файловых операций source→target, plugin SDK с capability-интерфейсами, семейство архивных плагинов, UAC broker |
| Double Commander | GPL-2.0 | идеи: VFS «filesources», операции в потоках, архив как папка, flat view, search results |
| Total Commander | проприетарный | только UX-идеи: двухпанельность, F3–F8, quick filter, branch view, multi-rename, sync dirs |

## Заимствованный код

Пока отсутствует. При добавлении — указать файл, источник, автора и лицензию.

## Зависимости

| Компонент | Лицензия |
|---|---|
| Qt 6 | LGPL-3.0 / коммерческая |
| Ninja | Apache-2.0 |
| MSVC STL | MIT-подобная (Microsoft) |
