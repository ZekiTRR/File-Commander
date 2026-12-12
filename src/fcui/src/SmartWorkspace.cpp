#include "fcui/SmartWorkspace.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>

#include <algorithm>
#include <utility>

namespace fc {
namespace {

constexpr int kJsonVersion = 1;
constexpr int kMinPanes = 1;
constexpr int kMaxPanes = 4;
constexpr int kMinFontZoom = 50;
constexpr int kMaxFontZoom = 250;
constexpr int kMaxViewMode = 10; // PanelWidget::BranchMode

void normalizePane(WorkspacePaneState& pane)
{
    const int lastTab = pane.tabPaths.isEmpty() ? 0 : static_cast<int>(pane.tabPaths.size() - 1);
    pane.activeTab = std::clamp(pane.activeTab, 0, lastTab);
    pane.viewMode = std::clamp(pane.viewMode, 0, kMaxViewMode);
}

// Single normalization shared by toJson/fromJson so both directions are
// idempotent: paneCount is authoritative, panes padded/truncated to it.
WorkspaceSnapshot normalized(WorkspaceSnapshot snapshot)
{
    snapshot.paneCount = std::clamp(snapshot.paneCount, kMinPanes, kMaxPanes);
    snapshot.panes.resize(snapshot.paneCount);
    for (WorkspacePaneState& pane : snapshot.panes)
    {
        normalizePane(pane);
    }
    snapshot.activePane = std::clamp(snapshot.activePane, 0, snapshot.paneCount - 1);
    snapshot.fontZoom = std::clamp(snapshot.fontZoom, kMinFontZoom, kMaxFontZoom);
    return snapshot;
}

QByteArray decodeBase64(const QJsonValue& value)
{
    if (!value.isString())
    {
        return {};
    }
    return QByteArray::fromBase64(value.toString().toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
}

QDateTime parseDateTime(const QJsonValue& value)
{
    if (!value.isString())
    {
        return {};
    }
    const QDateTime parsed = QDateTime::fromString(value.toString(), Qt::ISODateWithMs);
    return parsed.isValid() ? parsed.toUTC() : QDateTime{};
}

} // namespace

QString SmartWorkspace::autosavePath()
{
    return QDir(QCoreApplication::applicationDirPath())
        .filePath(QStringLiteral("workspaces/autosave.json"));
}

QJsonObject SmartWorkspace::toJson(const WorkspaceSnapshot& snapshotIn)
{
    const WorkspaceSnapshot snapshot = normalized(snapshotIn);

    QJsonObject object;
    object.insert(QStringLiteral("version"), kJsonVersion);
    object.insert(QStringLiteral("geometry"), QString::fromLatin1(snapshot.geometry.toBase64()));
    object.insert(QStringLiteral("splitterState"), QString::fromLatin1(snapshot.splitterState.toBase64()));
    object.insert(QStringLiteral("paneCount"), snapshot.paneCount);
    object.insert(QStringLiteral("activePane"), snapshot.activePane);
    object.insert(QStringLiteral("fontZoom"), snapshot.fontZoom);
    if (snapshot.savedAtUtc.isValid())
    {
        object.insert(QStringLiteral("savedAtUtc"),
                      snapshot.savedAtUtc.toUTC().toString(Qt::ISODateWithMs));
    }

    QJsonArray panes;
    for (const WorkspacePaneState& pane : snapshot.panes)
    {
        QJsonObject paneObject;
        paneObject.insert(QStringLiteral("tabs"), QJsonArray::fromStringList(pane.tabPaths));
        paneObject.insert(QStringLiteral("active"), pane.activeTab);
        paneObject.insert(QStringLiteral("viewMode"), pane.viewMode);
        panes.append(paneObject);
    }
    object.insert(QStringLiteral("panes"), panes);
    return object;
}

std::optional<WorkspaceSnapshot> SmartWorkspace::fromJson(const QJsonObject& object)
{
    const QJsonValue version = object.value(QStringLiteral("version"));
    if (version.isDouble() && version.toInt() != kJsonVersion)
    {
        return std::nullopt; // unknown/newer format: refuse rather than misread
    }

    WorkspaceSnapshot snapshot;
    snapshot.geometry = decodeBase64(object.value(QStringLiteral("geometry")));
    snapshot.splitterState = decodeBase64(object.value(QStringLiteral("splitterState")));
    snapshot.paneCount = object.value(QStringLiteral("paneCount")).toInt(2);
    snapshot.activePane = object.value(QStringLiteral("activePane")).toInt(0);
    snapshot.fontZoom = object.value(QStringLiteral("fontZoom")).toInt(100);
    snapshot.savedAtUtc = parseDateTime(object.value(QStringLiteral("savedAtUtc")));

    // Non-object entries and non-string tabs degrade to empty panes, kept
    // at their index (panels handle empty tab lists); count capped here,
    // padded/truncated to paneCount by normalized() below.
    const QJsonArray panes = object.value(QStringLiteral("panes")).toArray();
    for (const QJsonValue& value : panes)
    {
        if (snapshot.panes.size() >= kMaxPanes)
        {
            break;
        }
        const QJsonObject paneObject = value.toObject();
        WorkspacePaneState pane;
        for (const QJsonValue& tab : paneObject.value(QStringLiteral("tabs")).toArray())
        {
            if (tab.isString())
            {
                pane.tabPaths.append(tab.toString());
            }
        }
        pane.activeTab = paneObject.value(QStringLiteral("active")).toInt(0);
        pane.viewMode = paneObject.value(QStringLiteral("viewMode")).toInt(0);
        snapshot.panes.append(pane);
    }
    return normalized(std::move(snapshot));
}

bool SmartWorkspace::saveAutosave(const WorkspaceSnapshot& snapshot)
{
    const QString path = autosavePath();
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
    {
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
    {
        return false;
    }
    const QByteArray json = QJsonDocument(toJson(snapshot)).toJson(QJsonDocument::Indented);
    if (file.write(json) != static_cast<qint64>(json.size()) || !file.commit())
    {
        return false;
    }
    return true;
}

std::optional<WorkspaceSnapshot> SmartWorkspace::loadAutosave()
{
    QFile file(autosavePath());
    if (!file.open(QIODevice::ReadOnly))
    {
        return std::nullopt;
    }
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
    {
        return std::nullopt;
    }
    return fromJson(document.object());
}

bool SmartWorkspace::hasAutosave()
{
    return QFileInfo(autosavePath()).isFile();
}

} // namespace fc
