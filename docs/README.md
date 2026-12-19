# Документация FileCommander

Основной язык документации — русский. Для каждого ключевого документа есть
английское зеркало в [`docs/en/`](en/).

## Основное

| Документ | Русский | English |
|---|---|---|
| Архитектура и устройство проекта | [ARCHITECTURE.md](ARCHITECTURE.md) | [en/ARCHITECTURE.md](en/ARCHITECTURE.md) |
| Команды, кнопки, горячие клавиши и скрипты | [COMMANDS.md](COMMANDS.md) | [en/COMMANDS.md](en/COMMANDS.md) |
| Оформление, шрифты и цветовые схемы TC | [APPEARANCE.md](APPEARANCE.md) | [en/APPEARANCE.md](en/APPEARANCE.md) |
| Текущий статус и ограничения | [STATUS.md](STATUS.md) | [en/STATUS.md](en/STATUS.md) |

## Справочники

- [PLUGIN_SDK.md](PLUGIN_SDK.md) — контракт плагинов WDX/WLX/WCX/WFX (русский).
- [third_party.md](third_party.md) — вендоренные библиотеки, лицензии, заимствования (русский).
- [BUILD_PERFORMANCE.md](BUILD_PERFORMANCE.md) — скорость сборки: фактические замеры до и после оптимизаций (русский).
- [HOTKEYS-FC-AUDIT.md](HOTKEYS-FC-AUDIT.md) — полный аудит горячих клавиш FileCommander.
- [HOTKEYS-DC.md](HOTKEYS-DC.md), [HOTKEYS-SALAMANDER.md](HOTKEYS-SALAMANDER.md) — справочные таблицы клавиш Double Commander и Salamander для совместимости.
- [archive/](archive/) — исторические отчёты о слияниях и разовые аудиты; не описывают текущее состояние.

## Соглашения

- Русская версия документа — основная; при расхождении с английским зеркалом
  считайте верной русскую.
- Скриншоты и примеры путей даны в стиле Windows (`C:\...`), в командах
  PowerShell разделители можно использовать любые.
- Документация описывает текущий код, а не историю веток: устаревшие
  отчёты переносятся в `archive/`, а не переписываются.
