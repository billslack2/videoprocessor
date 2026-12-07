#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <objbase.h>
#include <atlbase.h>
#include <dxgi1_2.h>

#include "ConfigEditorWindow.h"
#include "ConfigWheelGuard.h"
#include "ActionProfileTargets.h"
#include "SettingsNavigationIcons.h"
#include "DisplayMonitorInventory.h"
#include "UpdatePanel.h"
#include "ColorOutputProfileMigration.h"
#include "QualityProfileMigration.h"
#include "ProfileListController.h"
#include "InlineColorPicker.h"
#include "ToneMappingControl.h"
#include "ToneChartPanel.h"
#include "ToneProfileFile.h"
#include "../VideoProcessor-ChartCore/ToneProfileRequest.h"
#include "ToneGuiRules.h"
#include "PatternDisplayPeak.h"
#include "PatternLiveKeys.h"
#include "PatternChartSignal.h"
#include <source_plugin/PatgenChartShowing.h>
#include <source_plugin/PatgenRawOutput.h>
#include <source_plugin/PatgenLowLatency.h>
#include <source_plugin/PatgenLiveSave.h>
#include <source_plugin/SourcePluginStartTiming.h>
#include <ConfigurationApplyPolicy.h>
#include <ConfigurationIdentity.h>
#include <ConfigurationLiveApply.h>
#include <ActiveProfileStatus.h>
#include <UpdateLauncher.h>
#include <QMenuBar>

#include <ConfigEditorCore.h>
#include <ConfigurationRpcClient.h>
#include <RendererProfileConfig.h>

#include <QAbstractItemView>
#include <QAbstractItemModel>
#include <QAbstractSpinBox>
#include <QAccessible>
#include <QApplication>
#include <QDoubleValidator>
#include <QLocale>
#include <vprenderer/StatsOsdSettings.h>
#include <QRegularExpressionValidator>
#include <QStandardItemModel>
#include <QButtonGroup>
#include <QCheckBox>
#include <QCloseEvent>
#include <QColor>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDebug>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QHash>
#include <QHideEvent>
#include <QHBoxLayout>
#include <QIcon>
#include <QInputDialog>
#include <QIntValidator>
#include <QLabel>
#include <QLayout>
#include <QLibrary>
#include <QLineEdit>
#include <QListWidget>
#include <QListView>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QPixmap>
#include <QPushButton>
#include <QRegularExpression>
#include <QRadioButton>
#include <QRect>
#include <QRegion>
#include <QResizeEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSettings>
#include <QStyle>
#include <QShowEvent>
#include <QSplitter>
#include "AdaptiveWorkspace.h"
#include <QSpinBox>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QSystemTrayIcon>
#include <QTableWidget>
#include <QTabBar>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWindow>
#include <QWindowStateChangeEvent>
#include <QWinEventNotifier>

#include <algorithm>
#include <functional>
#include <cctype>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <set>

#pragma comment(lib, "dxgi.lib")

namespace
{
// What an unset key in a Rendering profile ([vprenderer] and
// [vprenderer.<profile>]) means: built-in values only, never another profile's.
QString RenderingBuiltInDefault(const QString& key)
{
    if (key == QStringLiteral("dynamic_target")) return QStringLiteral("true");
    if (key == QStringLiteral("custom_tone_mapping")) return QStringLiteral("false");
    if (key == QStringLiteral("output_path_profile")) return QStringLiteral("legacy");
    if (key == QStringLiteral("target_primaries")) return QStringLiteral("REC709");
    if (key == QStringLiteral("sdr_target_nits")) return QStringLiteral("203");
    if (key == QStringLiteral("sdr_black_nits")) return QString::number(HdrTargetLuminance::DefaultBlack);
    if (const char* preset = QualityProfileMigration::PresetValue("high", key.toStdString()))
        return QString::fromLatin1(preset);
    if (key == QStringLiteral("report_bt2020_to_display") ||
        key == QStringLiteral("assume_p3_mastering") ||
        key == QStringLiteral("output_diagnostics") ||
        key == QStringLiteral("diagnostic_disable_shader_cache") ||
        key == QStringLiteral("diagnostic_disable_compute") ||
        key == QStringLiteral("diagnostic_force_8bit_sdr_swapchain") ||
        key == QStringLiteral("diagnostic_allow_limited_g22") ||
        key == QStringLiteral("diagnostic_allow_full_g22") ||
        key == QStringLiteral("diagnostic_vp_owned_dxgi_presenter")) return QStringLiteral("false");
    return QStringLiteral("AUTO");
}

class TargetComboBox final : public QComboBox
{
protected:
	void resizeEvent(QResizeEvent* event) override
	{
		QComboBox::resizeEvent(event);
		QPainterPath shape;
		shape.addRoundedRect(QRectF(rect()), 4, 4);
		setMask(QRegion(shape.toFillPolygon().toPolygon()));
	}
};

// OUTOFCONTEXT events arrive on the Qt thread that installed the hook.
// No window ownership changes, cross-process SendMessage or recurring polling.
std::map<HWINEVENTHOOK, std::function<void()>> configForegroundHandlers;

QIcon targetRefreshIcon()
{
	QPixmap image(36, 36);
	image.setDevicePixelRatio(2.0);
	image.fill(Qt::transparent);
	QPainter painter(&image);
	painter.setRenderHint(QPainter::Antialiasing, true);
	painter.scale(0.75, 0.75);
	painter.setPen(QPen(QColor(QStringLiteral("#91c7e9")), 2.0,
		Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
	QPainterPath curves;
	curves.moveTo(3, 11);
	curves.cubicTo(3.5, 6.4, 7.3, 3, 12, 3);
	curves.cubicTo(15.5, 3, 18.4, 4.6, 20, 7);
	curves.moveTo(21, 13);
	curves.cubicTo(20.5, 17.6, 16.7, 21, 12, 21);
	curves.cubicTo(8.5, 21, 5.6, 19.4, 4, 17);
	painter.drawPath(curves);
	painter.drawPolyline(QPolygonF{ QPointF(16, 7), QPointF(20, 7),
		QPointF(20, 3) });
	painter.drawPolyline(QPolygonF{ QPointF(8, 17), QPointF(4, 17),
		QPointF(4, 21) });
	return QIcon(image);
}

void CALLBACK configWindowOrderChanged(HWINEVENTHOOK hook, DWORD, HWND,
    LONG, LONG, DWORD, DWORD)
{
    const auto found = configForegroundHandlers.find(hook);
    if (found != configForegroundHandlers.end()) found->second();
}
constexpr int kPageMargin = 16;
constexpr int kCardPadding = 12;
constexpr int kResponsiveContentWidth = 720;
constexpr int kRendererNameRole = Qt::UserRole + 1;

using DocumentSection = std::map<std::string, std::string>;
using DocumentSnapshot = std::map<std::string, DocumentSection>;
constexpr const char* kSnapshotSectionOrderKey = "\x1eprofile_section_order";

DocumentSnapshot captureDocumentSnapshot(
    const ConfigEditorCore::ConfigDocument& document)
{
    DocumentSnapshot snapshot;
    const std::vector<std::string> orderedSections = document.SectionNames();
    std::map<std::string, size_t> profileOrder;
    for (const std::string& section : orderedSections)
    {
        snapshot[section];
        const std::string profileGroup =
            ConfigurationApplyPolicy::OrderedProfileGroup(section);
        if (!profileGroup.empty())
        {
            // Section order is executable profile precedence. Keep it in the
            // in-memory comparison only so an order-only Apply still tells VP
            // to rebuild its ordered profile model.
            snapshot[section][kSnapshotSectionOrderKey] =
                std::to_string(profileOrder[profileGroup]++);
        }
        for (const auto& setting : document.SectionSettings(section))
            snapshot[section][setting.first] = setting.second;
    }
    return snapshot;
}

std::vector<ConfigurationApplyPolicy::Change> changedDocumentValues(
    const DocumentSnapshot& previous, const DocumentSnapshot& current)
{
    std::set<std::string> names;
    for (const auto& entry : previous) names.insert(entry.first);
    for (const auto& entry : current) names.insert(entry.first);
    std::vector<ConfigurationApplyPolicy::Change> changed;
    for (const std::string& name : names)
    {
        const auto before = previous.find(name);
        const auto after = current.find(name);
        if (before == previous.end())
        {
            if (after->second.empty()) changed.push_back({ name, {} });
            for (const auto& setting : after->second)
                changed.push_back({ name, setting.first });
            continue;
        }
        if (after == current.end())
        {
            if (before->second.empty()) changed.push_back({ name, {} });
            for (const auto& setting : before->second)
                changed.push_back({ name, setting.first });
            continue;
        }
        for (const auto& setting : before->second)
        {
            const auto replacement = after->second.find(setting.first);
            if (replacement == after->second.end() ||
                replacement->second != setting.second)
                changed.push_back({ name, setting.first });
        }
        for (const auto& setting : after->second)
            if (before->second.find(setting.first) == before->second.end())
                changed.push_back({ name, setting.first });
    }
    return changed;
}

bool snapshotUsesDirectShowRenderer(const DocumentSnapshot& snapshot)
{
    for (const auto& section : snapshot)
    {
        if (ConfigurationApplyPolicy::NormalizeSection(section.first) != "general")
            continue;
        for (const auto& setting : section.second)
        {
            if (ConfigFile::NormalizeName(setting.first) != "renderer") continue;
            std::string normalized = setting.second;
            std::transform(normalized.begin(), normalized.end(), normalized.begin(),
                [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
            return normalized.find("vp renderer") == std::string::npos &&
                normalized.find("videoprocessor renderer") == std::string::npos;
        }
    }
    return true;
}

QString effectCategory(const std::string& section)
{
    const std::string normalized = ConfigurationApplyPolicy::NormalizeSection(section);
    if (ConfigurationApplyPolicy::HasPrefix(normalized, "output_display"))
        return QStringLiteral("Display");
    if (ConfigurationApplyPolicy::HasPrefix(normalized, "queue") ||
        normalized == "queue_recovery") return QStringLiteral("Queue");
    if (ConfigurationApplyPolicy::HasPrefix(normalized, "directshow"))
        return QStringLiteral("DirectShow");
    if (ConfigurationApplyPolicy::HasPrefix(normalized, "vprenderer"))
        return QStringLiteral("VP Renderer");
    if (ConfigurationApplyPolicy::HasPrefix(normalized, "viewport") ||
        ConfigurationApplyPolicy::HasPrefix(normalized, "profiles.viewport"))
        return QStringLiteral("Viewport");
    if (ConfigurationApplyPolicy::HasPrefix(normalized, "profiles"))
        return QStringLiteral("Profiles");
    if (ConfigurationApplyPolicy::HasPrefix(normalized, "lldv"))
        return QStringLiteral("LLDV");
    if (ConfigurationApplyPolicy::HasPrefix(normalized, "shader") ||
        ConfigurationApplyPolicy::HasPrefix(normalized, "shaders"))
        return QStringLiteral("Shaders");
    if (ConfigurationApplyPolicy::HasPrefix(normalized, "actions") ||
        ConfigurationApplyPolicy::HasPrefix(normalized, "event_actions"))
        return QStringLiteral("Actions");
    if (ConfigurationApplyPolicy::HasPrefix(normalized, "state") || normalized == "profile_persistence") return QStringLiteral("State");
    if (normalized == "shortcuts") return QStringLiteral("Shortcuts");
    if (normalized == "logging") return QStringLiteral("Logging");
    if (normalized == "general" || normalized == "command_line" ||
        normalized == "renderer_alias" || normalized == "decklink" ||
        normalized == "p010_conversion" || normalized == "ppm_correction" ||
        normalized == "display_refresh_rate_override")
        return QStringLiteral("Startup / input");
    return QStringLiteral("Preserved content");
}

constexpr int ActiveProfileRole = ProfileListController::ActiveProfileRole;

class ProfileStateItemDelegate final : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
        const QModelIndex& index) const override
    {
        QStyleOptionViewItem base(option);
        initStyleOption(&base, index);
        const bool active = index.data(ActiveProfileRole).toBool();
        // Keep the standard selection treatment, including its full-width
        // background. Drawing the control ourselves is necessary because the
        // base delegate re-initializes its option and would discard this text
        // offset before it paints.
        // Reserve the marker column for every profile row so names stay
        // aligned as the active selection changes.
        base.text.prepend(QStringLiteral("   "));
        const QWidget* widget = base.widget;
        QStyle* style = widget ? widget->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &base, painter, widget);
        if (active)
        {
            painter->save();
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor(QStringLiteral("#26b46b")));
            constexpr int diameter = 8;
            painter->drawEllipse(option.rect.left() + 4,
                option.rect.center().y() - diameter / 2, diameter, diameter);
            painter->restore();
        }
    }
};

// The platform delegate centers its editor using the editor's size hint. Our
// themed QLineEdit has a larger minimum height than the parameter row, which
// made the editor appear to jump downward when a value was clicked. Parameter
// values are all plain text, so give every value cell the same compact editor
// geometry instead of allowing that platform-dependent repositioning.
class ShaderParameterItemDelegate final : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QWidget* createEditor(QWidget* parent, const QStyleOptionViewItem&,
        const QModelIndex& index) const override
    {
        if (index.column() != 1) return nullptr;
        auto* editor = new QLineEdit(parent);
        editor->setObjectName(QStringLiteral("config.shader.nls.parameter_value_editor"));
        // The application theme gives ordinary form fields a comfortable
        // minimum height. Table editors must instead fit the existing row.
        editor->setStyleSheet(QStringLiteral(
            "QLineEdit { min-height: 0; padding: 0 7px; }"));
        editor->setMinimumSize(0, 0);
        editor->setMaximumHeight(QWIDGETSIZE_MAX);
        return editor;
    }

    void updateEditorGeometry(QWidget* editor,
        const QStyleOptionViewItem& option, const QModelIndex&) const override
    {
        // Keep a one-pixel inset for the table gridline while occupying the
        // full row height. This is deterministic for every shader parameter.
        editor->setGeometry(option.rect.adjusted(1, 1, -1, -1));
    }
};

class ResponsiveCardGrid final : public QWidget
{
public:
    ResponsiveCardGrid()
    {
        layout_ = new QGridLayout(this);
        layout_->setContentsMargins(0, 0, 0, 0);
        layout_->setHorizontalSpacing(14);
        layout_->setVerticalSpacing(14);
        layout_->setAlignment(Qt::AlignTop);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
    }

    void addCard(QWidget* card)
    {
        // Cards share their row height on wide, two-column pages while their
        // contents stay top-justified. This keeps the visual grid aligned
        // without allowing controls to drift apart as the window grows.
        card->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
        if (card->layout()) card->layout()->setAlignment(Qt::AlignTop);
        cards_.push_back(card);
        reflow(width());
    }

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QWidget::resizeEvent(event);
        reflow(event->size().width());
    }

private:
    void reflow(int availableWidth)
    {
        if (reflowing_) return;
        reflowing_ = true;
        struct ReflowGuard { bool& active; ~ReflowGuard() { active = false; } } guard{ reflowing_ };
        // A vertical scrollbar changes the viewport width. Leave enough space
        // between transitions that adding it cannot flip the grid back again.
        // A lone card always uses the full width, including on a wide screen.
        const int threshold = kResponsiveContentWidth + (columns_ == 1 ? 40 : 0);
        const int columns = cards_.size() > 1 && availableWidth >= threshold ? 2 : 1;
        if (columns != columns_ || layout_->count() != cards_.size())
        {
            columns_ = columns;
            for (QWidget* card : cards_) layout_->removeWidget(card);
            for (int index = 0; index < cards_.size(); ++index)
                layout_->addWidget(cards_[index], index / columns_, index % columns_, Qt::AlignTop);
            for (int column = 0; column < 2; ++column)
                layout_->setColumnStretch(column, column < columns_ ? 1 : 0);
        }

        for (QWidget* card : cards_) card->setMinimumHeight(0);
        for (int row = 0; row < cards_.size(); ++row) layout_->setRowMinimumHeight(row, 0);
        if (columns_ != 2) return;

        layout_->activate();
        const int rowCount = (cards_.size() + columns_ - 1) / columns_;
        for (int row = 0; row < rowCount; ++row) layout_->setRowMinimumHeight(row, 0);
        for (int first = 0; first < cards_.size(); first += columns_)
        {
            const int second = first + 1;
            const int rowHeight = second < cards_.size() ?
                qMax(cards_[first]->sizeHint().height(), cards_[second]->sizeHint().height()) :
                cards_[first]->sizeHint().height();
            layout_->setRowMinimumHeight(first / columns_, rowHeight);
            cards_[first]->setMinimumHeight(rowHeight);
            if (second < cards_.size()) cards_[second]->setMinimumHeight(rowHeight);
        }
    }

    QGridLayout* layout_ = nullptr;
    QList<QWidget*> cards_;
    int columns_ = 0;
    bool reflowing_ = false;
};

QLabel* helpLabel(const QString& text)
{
    auto* label = new QLabel(text);
    label->setProperty("help", true);
    label->setWordWrap(true);
    return label;
}

QLineEdit* readOnlyValue(const QString& text)
{
    auto* edit = new QLineEdit(text);
    edit->setReadOnly(true);
    return edit;
}

QWidget* fieldWithHelp(const QString& labelText, QWidget* field, const QString& help)
{
    auto* widget = new QWidget;
    auto* layout = new QVBoxLayout(widget);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(5);
    auto* label = new QLabel(labelText);
    label->setBuddy(field);
    if (field->accessibleName().isEmpty()) field->setAccessibleName(labelText);
    if (!help.isEmpty()) field->setAccessibleDescription(help);
    layout->addWidget(label);
    layout->addWidget(field);
    if (!help.isEmpty()) layout->addWidget(helpLabel(help));
    return widget;
}

QString displayName(const QString& section, const QString& root)
{
    if (section.compare(root, Qt::CaseInsensitive) == 0) return QStringLiteral("Profile 1");
    QString name = section.mid(root.size() + 1);
    if (root.compare(QStringLiteral("vprenderer.viewport"), Qt::CaseInsensitive) == 0 &&
        name.startsWith(QStringLiteral("viewport_"), Qt::CaseInsensitive))
        name.remove(0, 9);
    name.replace(QStringLiteral("__"), QStringLiteral("\x1"));
    name.replace(u'_', u' ');
    name.replace(QStringLiteral("\x1"), QStringLiteral("_"));
    if (QRegularExpression(QStringLiteral("^profile \\d+$"), QRegularExpression::CaseInsensitiveOption).match(name).hasMatch())
        name[0] = name[0].toUpper();
    return name.isEmpty() ? QStringLiteral("Profile") : name;
}

QString profileIdentifier(const QString& name)
{
    QString result;
    for (const QChar character : name.trimmed())
    {
        if (character.unicode() < 128 && character.isLetterOrNumber()) result += character;
        else if (character == u'-') result += character;
        else if (character == u'_') result += QStringLiteral("__");
        else if (character.isSpace()) result += u'_';
        else result += u'_';
    }
    while (result.contains(QStringLiteral("___"))) result.replace(QStringLiteral("___"), QStringLiteral("__"));
    if (result.isEmpty() || !result.front().isLetter()) result.prepend(QStringLiteral("profile_"));
    return result;
}

QString canonicalShortcutText(const QString& text)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) return trimmed;
    std::string canonical;
    return RendererProfileConfig::CanonicalizeKeyChord(
        trimmed.toStdString(), canonical) ?
        QString::fromStdString(canonical) : trimmed;
}

QString effectiveChoiceValue(const QComboBox* combo)
{
    if (!combo) return {};
    const QString selected = combo->currentData().toString();
    return (selected.isEmpty() ? combo->property("effectiveValue").toString() : selected).trimmed().toLower();
}

QString diagnosticPresetForControls(const QObject* parent)
{
    for (const char* key : { "diagnostic_disable_compute", "diagnostic_force_8bit_sdr_swapchain",
        "diagnostic_vp_owned_dxgi_presenter", "diagnostic_disable_shader_cache" })
        if (const auto* flag = parent->findChild<QCheckBox*>("config.vprenderer.color." + QString::fromLatin1(key)))
            if (flag->isChecked()) return QStringLiteral("custom");
    const auto* diagnostics = parent->findChild<QCheckBox*>("config.vprenderer.color.output_diagnostics");
    return diagnostics && diagnostics->isChecked() ? QStringLiteral("proposed") : QStringLiteral("legacy");
}

bool configuredBooleanValue(const QString& value, bool defaultValue)
{
    const QString normalized = value.trimmed().toLower();
    if (normalized.isEmpty()) return defaultValue;
    if (normalized == QStringLiteral("true") || normalized == QStringLiteral("yes") ||
        normalized == QStringLiteral("1") || normalized == QStringLiteral("on"))
        return true;
    if (normalized == QStringLiteral("false") || normalized == QStringLiteral("no") ||
        normalized == QStringLiteral("0") || normalized == QStringLiteral("off"))
        return false;
    return defaultValue;
}

QCheckBox* configuredCheck(const QString& text, const QString& value, bool defaultValue = false)
{
    auto* check = new QCheckBox(text);
    check->setTristate(false);
    check->setChecked(configuredBooleanValue(value, defaultValue));
    check->setEnabled(false);
    return check;
}

QStringList discoverValues(const char* exportName, bool hideLegacyRenderers = true)
{
    static QLibrary library(QDir(QCoreApplication::applicationDirPath()).filePath(
        QStringLiteral("VideoProcessorConfigDiscovery.dll")));
    if (!library.load()) return {};
    using DiscoverNoArgument = wchar_t* (__stdcall*)();
    using DiscoverRenderers = wchar_t* (__stdcall*)(BOOL);
    wchar_t* values = nullptr;
    if (qstrcmp(exportName, "VPDiscoverRenderers") == 0)
    {
        auto discover = reinterpret_cast<DiscoverRenderers>(library.resolve(exportName));
        if (discover) values = discover(hideLegacyRenderers ? TRUE : FALSE);
    }
	else
	{
        auto discover = reinterpret_cast<DiscoverNoArgument>(library.resolve(exportName));
        if (discover) values = discover();
    }
    QStringList result;
    for (const wchar_t* current = values; current && *current; current += wcslen(current) + 1)
        result.push_back(QString::fromWCharArray(current));
    if (values) CoTaskMemFree(values);
    return result;
}

QStringList discoverCaptureConnections(const QString& captureDeviceName)
{
    static QLibrary library(QDir(QCoreApplication::applicationDirPath()).filePath(
        QStringLiteral("VideoProcessorConfigDiscovery.dll")));
    if (!library.load()) return {};
    using DiscoverConnections = wchar_t* (__stdcall*)(const wchar_t*);
    auto discover = reinterpret_cast<DiscoverConnections>(
        library.resolve("VPDiscoverCaptureConnections"));
    if (!discover) return {};
    wchar_t* values = discover(reinterpret_cast<const wchar_t*>(
        captureDeviceName.utf16()));
    QStringList result;
    for (const wchar_t* current = values; current && *current;
        current += wcslen(current) + 1)
        result.push_back(QString::fromWCharArray(current));
    if (values) CoTaskMemFree(values);
    return result;
}

QStringList withDefaultChoice(QStringList values)
{
    values.prepend(QString());
    return values;
}

void openValidationError(QWidget* parent, const QString& message)
{
    auto* dialog = new QDialog(parent, Qt::Dialog | Qt::MSWindowsFixedSizeDialogHint);
    dialog->setWindowTitle(QStringLiteral("Unable to save configuration"));
    dialog->setObjectName(QStringLiteral("noticeDialog"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setModal(true);
    dialog->setMinimumWidth(440);

    auto* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(24, 22, 24, 20);
    layout->setSpacing(16);
    layout->setSizeConstraint(QLayout::SetFixedSize);

    auto* headingRow = new QHBoxLayout;
    headingRow->setSpacing(12);
    auto* badge = new QLabel(QStringLiteral("!"));
    badge->setObjectName(QStringLiteral("errorBadge"));
    badge->setAlignment(Qt::AlignCenter);
    badge->setFixedSize(34, 34);
    auto* heading = new QLabel(QStringLiteral("Check this setting"));
    heading->setObjectName(QStringLiteral("noticeTitle"));
    headingRow->addWidget(badge);
    headingRow->addWidget(heading, 1);
    layout->addLayout(headingRow);

    auto* detail = new QLabel(message);
    detail->setObjectName(QStringLiteral("noticeMessage"));
    detail->setWordWrap(true);
    detail->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(detail);

    auto* actions = new QHBoxLayout;
    actions->addStretch();
    auto* ok = new QPushButton(QStringLiteral("OK"));
    ok->setProperty("primary", true);
    ok->setDefault(true);
    actions->addWidget(ok);
    layout->addLayout(actions);
    QObject::connect(ok, &QPushButton::clicked, dialog, &QDialog::accept);
    dialog->open();
}

bool isSharedInputSetting(const QString& key)
{
    return key == QStringLiteral("video_conversion") ||
        key == QStringLiteral("container_colorspace") ||
        key == QStringLiteral("hdr_colorspace") ||
        key == QStringLiteral("hdr_luminance");
}

bool isShaderStructuralKey(const QString& key)
{
    static const QStringList keys = {
        QStringLiteral("label"), QStringLiteral("shortcut"), QStringLiteral("cycle_shortcut"), QStringLiteral("when"),
        QStringLiteral("type"),
        QStringLiteral("shader_type"), QStringLiteral("hlsl_file"),
        QStringLiteral("glsl_file"), QStringLiteral("stage"), QStringLiteral("order")
    };
    return keys.contains(key, Qt::CaseInsensitive);
}

struct ShaderEditorState
{
    QString section;
    bool loading = false;
};

struct ShaderParameterControls
{
    QToolButton* toggle = nullptr;
    QWidget* fields = nullptr;
    QTableWidget* table = nullptr;
    std::function<void()> reload;
};

ShaderParameterControls addShaderParameterControls(QWidget* dialogParent,
    QObject* signalContext, QVBoxLayout* detailsLayout,
    const std::shared_ptr<ShaderEditorState>& state,
    std::function<ConfigEditorCore::ConfigDocument*()> document,
    std::function<void()> markDirty, const QString& objectPrefix,
    const QString& accessibleName, const QString& removeDescription)
{
    ShaderParameterControls result;
    result.toggle = new QToolButton;
    result.toggle->setObjectName(objectPrefix + QStringLiteral(".parameters_toggle"));
    result.toggle->setText(QStringLiteral("Custom parameters"));
    result.toggle->setProperty("profileSection", true);
    result.toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    result.toggle->setArrowType(Qt::RightArrow);
    result.toggle->setCheckable(true);
    result.toggle->setChecked(false);
    result.toggle->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    result.toggle->setAccessibleDescription(
        QStringLiteral("Expand or collapse custom parameters."));
    detailsLayout->addWidget(result.toggle);
    result.fields = new QWidget;
    auto* parameterLayout = new QVBoxLayout(result.fields);
    parameterLayout->setContentsMargins(0, 0, 0, 0);
    parameterLayout->setSpacing(10);
    result.table = new QTableWidget(0, 2);
    result.table->setAccessibleName(accessibleName);
    result.table->setAccessibleDescription(
        QStringLiteral("Shader-specific parameter names and values."));
    result.table->setObjectName(objectPrefix + QStringLiteral(".parameters"));
    result.table->setHorizontalHeaderLabels({ QStringLiteral("Parameter"), QStringLiteral("Value") });
    result.table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    result.table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    result.table->verticalHeader()->setVisible(false);
    result.table->setSelectionBehavior(QAbstractItemView::SelectRows);
    result.table->setSelectionMode(QAbstractItemView::SingleSelection);
    result.table->setItemDelegateForColumn(1,
        new ShaderParameterItemDelegate(result.table));
    auto updateHeight = [table = result.table]
    {
        const int frame = table->frameWidth() * 2;
        const int header = table->horizontalHeader()->height();
        int rows = 0;
        for (int row = 0; row < table->rowCount(); ++row)
            rows += table->rowHeight(row);
        table->setFixedHeight(frame + header + rows);
    };
    result.table->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* buttons = new QHBoxLayout;
    auto* add = new QPushButton(QStringLiteral("+ Add parameter"));
    auto* remove = new QPushButton(QStringLiteral("Remove selected"));
    remove->setProperty("danger", true);
    buttons->addWidget(add);
    buttons->addWidget(remove);
    buttons->addStretch();
    parameterLayout->addWidget(new QLabel(QStringLiteral("Custom parameters")));
    parameterLayout->addWidget(helpLabel(QStringLiteral(
        "Optional implementation-specific key/value pairs. Untouched keys and comments are preserved.")));
    parameterLayout->addWidget(result.table);
    parameterLayout->addLayout(buttons);
    result.fields->setVisible(false);
    detailsLayout->addWidget(result.fields);
    QObject::connect(result.table->model(), &QAbstractItemModel::rowsInserted, signalContext,
        [updateHeight](const QModelIndex&, int, int) { updateHeight(); });
    QObject::connect(result.table->model(), &QAbstractItemModel::rowsRemoved, signalContext,
        [updateHeight](const QModelIndex&, int, int) { updateHeight(); });
    QObject::connect(result.toggle, &QToolButton::toggled, signalContext,
        [toggle = result.toggle, fields = result.fields, state](bool open)
    {
        fields->setVisible(open && !state->section.isEmpty());
        toggle->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
    });
    QObject::connect(result.table, &QTableWidget::cellChanged, signalContext,
        [state, table = result.table, document, markDirty](int row, int column)
    {
        ConfigEditorCore::ConfigDocument* current = document();
        if (state->loading || state->section.isEmpty() || !current || column != 1) return;
        const auto* keyItem = table->item(row, 0);
        const auto* valueItem = table->item(row, 1);
        if (!keyItem || !valueItem) return;
        current->SetKnown(state->section.toStdString(),
            keyItem->text().toLocal8Bit().constData(),
            valueItem->text().toLocal8Bit().constData());
        markDirty();
    });
    QObject::connect(add, &QPushButton::clicked, signalContext,
        [dialogParent, state, table = result.table, document, markDirty]
    {
        ConfigEditorCore::ConfigDocument* current = document();
        if (state->section.isEmpty() || !current) return;
        bool accepted = false;
        const QString key = QInputDialog::getText(dialogParent,
            QStringLiteral("Add shader parameter"), QStringLiteral("Parameter name"),
            QLineEdit::Normal, QString(), &accepted).trimmed();
        if (!accepted || key.isEmpty()) return;
        if (!QRegularExpression(QStringLiteral("^[A-Za-z_][A-Za-z0-9_.-]*$")).match(key).hasMatch() ||
            isShaderStructuralKey(key))
        {
            QMessageBox::warning(dialogParent, QStringLiteral("Shader parameter"),
                QStringLiteral("Use a non-reserved key beginning with a letter or underscore."));
            return;
        }
        for (int row = 0; row < table->rowCount(); ++row)
            if (table->item(row, 0)->text().compare(key, Qt::CaseInsensitive) == 0)
            {
                QMessageBox::warning(dialogParent, QStringLiteral("Shader parameter"),
                    QStringLiteral("That parameter already exists."));
                return;
            }
        const QString value = QInputDialog::getText(dialogParent,
            QStringLiteral("Add shader parameter"), QStringLiteral("Value"),
            QLineEdit::Normal, QString(), &accepted);
        if (!accepted) return;
        current->SetKnown(state->section.toStdString(), key.toLocal8Bit().constData(),
            value.toLocal8Bit().constData());
        state->loading = true;
        const int row = table->rowCount();
        table->insertRow(row);
        auto* keyItem = new QTableWidgetItem(key);
        keyItem->setFlags(keyItem->flags() & ~Qt::ItemIsEditable);
        table->setItem(row, 0, keyItem);
        table->setItem(row, 1, new QTableWidgetItem(value));
        state->loading = false;
        markDirty();
    });
    QObject::connect(remove, &QPushButton::clicked, signalContext,
        [dialogParent, state, table = result.table, document, markDirty, removeDescription]
    {
        ConfigEditorCore::ConfigDocument* current = document();
        const int row = table->currentRow();
        if (state->section.isEmpty() || !current || row < 0) return;
        const QString key = table->item(row, 0)->text();
        if (QMessageBox::question(dialogParent, QStringLiteral("Remove shader parameter"),
            QStringLiteral("Remove '%1' from this %2?").arg(key, removeDescription),
            QMessageBox::Yes | QMessageBox::Cancel,
            QMessageBox::Cancel) != QMessageBox::Yes) return;
        current->RemoveKnown(state->section.toStdString(), key.toLocal8Bit().constData());
        state->loading = true;
        table->removeRow(row);
        state->loading = false;
        markDirty();
    });
    result.reload = [state, table = result.table, toggle = result.toggle,
        fields = result.fields, document, updateHeight]
    {
        ConfigEditorCore::ConfigDocument* current = document();
        const bool available = !state->section.isEmpty() && current;
        toggle->setVisible(available);
        fields->setVisible(available && toggle->isChecked());
        table->setRowCount(0);
        if (!available) return;
        for (const auto& setting : current->SectionSettings(state->section.toStdString()))
        {
            const QString key = QString::fromLocal8Bit(setting.first.c_str());
            if (isShaderStructuralKey(key)) continue;
            const int row = table->rowCount();
            table->insertRow(row);
            auto* keyItem = new QTableWidgetItem(key);
            keyItem->setFlags(keyItem->flags() & ~Qt::ItemIsEditable);
            table->setItem(row, 0, keyItem);
            table->setItem(row, 1,
                new QTableWidgetItem(QString::fromLocal8Bit(setting.second.c_str())));
        }
        updateHeight();
    };
    return result;
}

QString controlName(const QString& section, const QString& key)
{
    return QStringLiteral("config.%1.%2").arg(section, key);
}

QString accessibleSettingName(QString key)
{
    key.replace(u'_', u' ');
    key.replace(u'.', u' ');
    if (!key.isEmpty()) key[0] = key[0].toUpper();
    return key;
}

bool openPathExternally(const QString& path)
{
    const std::wstring native = QDir::toNativeSeparators(path).toStdWString();
    const auto result = reinterpret_cast<INT_PTR>(
        ShellExecuteW(nullptr, L"open", native.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
    return result > 32;
}

QString friendlyChoiceLabel(const QString& raw)
{
    static const QHash<QString, QString> labels = {
        { QStringLiteral("CLASSIC"), QStringLiteral("Classic") },
        { QStringLiteral("GENERATED_GRAY"), QStringLiteral("Move / Reconstruction (Beta)") },
        { QStringLiteral("BLACK"), QStringLiteral("Move / Solid Background (Beta)") },
        { QStringLiteral("AUTO"), QStringLiteral("From input") },
        { QStringLiteral("NONE"), QStringLiteral("Disabled") },
        { QStringLiteral("V210_TO_P010"), QStringLiteral("V210 to P010") },
        { QStringLiteral("FOLLOW_INPUT"), QStringLiteral("Follow input") },
        { QStringLiteral("FOLLOW_INPUT_LLDV"), QStringLiteral("Follow input (LLDV)") },
        { QStringLiteral("FOLLOW_CONTAINER"), QStringLiteral("Follow container") },
        { QStringLiteral("HDR_LUMINANCE_USER"), QStringLiteral("User values") },
        { QStringLiteral("FAST"), QStringLiteral("Fast") },
        { QStringLiteral("BALANCED"), QStringLiteral("Balanced") },
        { QStringLiteral("HIGH"), QStringLiteral("High") },
        { QStringLiteral("DIRECT"), QStringLiteral("Direct") },
        { QStringLiteral("COMPOSED"), QStringLiteral("Composed") },
        { QStringLiteral("FULL"), QStringLiteral("Full") },
        { QStringLiteral("LIMITED"), QStringLiteral("Limited") },
        { QStringLiteral("SMALL"), QStringLiteral("Small") },
        { QStringLiteral("ON"), QStringLiteral("On") },
        { QStringLiteral("OFF"), QStringLiteral("Off") },
        { QStringLiteral("LIGHT"), QStringLiteral("Light") },
        { QStringLiteral("DEFAULT"), QStringLiteral("Standard") },
        { QStringLiteral("BT1886"), QStringLiteral("BT.1886") },
        { QStringLiteral("SRGB"), QStringLiteral("sRGB") },
        { QStringLiteral("REC709"), QStringLiteral("Rec. 709") },
        { QStringLiteral("REC601_525"), QStringLiteral("Rec. 601 (525-line)") },
        { QStringLiteral("REC601_625"), QStringLiteral("Rec. 601 (625-line)") },
        { QStringLiteral("BT709"), QStringLiteral("BT.709") },
        { QStringLiteral("BT601"), QStringLiteral("BT.601") },
        { QStringLiteral("BT2020"), QStringLiteral("BT.2020") },
        { QStringLiteral("BT2020_CONST"), QStringLiteral("BT.2020 constant luminance") },
        { QStringLiteral("BT2020_10"), QStringLiteral("BT.2020 (10-bit)") },
        { QStringLiteral("BT2020_12"), QStringLiteral("BT.2020 (12-bit)") },
        { QStringLiteral("P3_D65"), QStringLiteral("P3-D65") },
        { QStringLiteral("P3_DCI"), QStringLiteral("DCI-P3") },
        { QStringLiteral("P3_D60"), QStringLiteral("P3-D60") },
        { QStringLiteral("HIGH_QUALITY"), QStringLiteral("High quality") },
		{ QStringLiteral("PIXEL_SHADERS"), QStringLiteral("Tone map HDR using pixel shaders") },
		{ QStringLiteral("EXTERNAL_3DLUT"), QStringLiteral("Tone map HDR using external 3D LUT") },
		{ QStringLiteral("PASSTHROUGH"), QStringLiteral("Pass HDR through to display") },
        { QStringLiteral("EWA_LANCZOSSHARP"), QStringLiteral("EWA Lanczos sharp") },
        { QStringLiteral("EWA_LANCZOS"), QStringLiteral("EWA Lanczos") },
        { QStringLiteral("EWA_LANCZOS4SHARPEST"), QStringLiteral("EWA Lanczos 4 sharpest") },
        { QStringLiteral("CATMULL_ROM"), QStringLiteral("Catmull-Rom") },
        { QStringLiteral("NEAREST"), QStringLiteral("Nearest") },
        { QStringLiteral("OVERSAMPLE"), QStringLiteral("Oversample") },
        { QStringLiteral("GAUSSIAN"), QStringLiteral("Gaussian") },
        { QStringLiteral("LANCZOS"), QStringLiteral("Lanczos") },
        { QStringLiteral("BOX"), QStringLiteral("Box") },
        { QStringLiteral("HERMITE"), QStringLiteral("Hermite") },
        { QStringLiteral("LINEAR"), QStringLiteral("Linear") },
        { QStringLiteral("CUBIC"), QStringLiteral("Cubic") },
        { QStringLiteral("MITCHELL_CLAMP"), QStringLiteral("Clamped Mitchell") },
        { QStringLiteral("BWDIF"), QStringLiteral("BWDIF") },
        { QStringLiteral("YADIF"), QStringLiteral("YADIF") },
        { QStringLiteral("BOB"), QStringLiteral("Bob") },
        { QStringLiteral("WEAVE"), QStringLiteral("Weave") },
        { QStringLiteral("BLUE_NOISE"), QStringLiteral("Blue noise") },
        { QStringLiteral("ORDERED_FIXED"), QStringLiteral("Ordered (fixed)") },
        { QStringLiteral("ORDERED_LUT"), QStringLiteral("Ordered (LUT)") },
        { QStringLiteral("ERROR_DIFFUSION_SIMPLE"), QStringLiteral("Error diffusion (simple)") },
        { QStringLiteral("ERROR_DIFFUSION_FALSE_FS"), QStringLiteral("Error diffusion (False Floyd-Steinberg)") },
        { QStringLiteral("ERROR_DIFFUSION_SIERRA_LITE"), QStringLiteral("Error diffusion (Sierra Lite)") },
        { QStringLiteral("ERROR_DIFFUSION_FLOYD_STEINBERG"), QStringLiteral("Error diffusion (Floyd-Steinberg)") },
        { QStringLiteral("ERROR_DIFFUSION_ATKINSON"), QStringLiteral("Error diffusion (Atkinson)") },
        { QStringLiteral("ERROR_DIFFUSION_JARVIS_JUDICE_NINKE"), QStringLiteral("Error diffusion (Jarvis-Judice-Ninke)") },
        { QStringLiteral("ERROR_DIFFUSION_STUCKI"), QStringLiteral("Error diffusion (Stucki)") },
        { QStringLiteral("ERROR_DIFFUSION_BURKES"), QStringLiteral("Error diffusion (Burkes)") },
        { QStringLiteral("ERROR_DIFFUSION_SIERRA2"), QStringLiteral("Error diffusion (Sierra 2)") },
        { QStringLiteral("ERROR_DIFFUSION_SIERRA3"), QStringLiteral("Error diffusion (Sierra 3)") },
        { QStringLiteral("WHITE_NOISE"), QStringLiteral("White noise") },
        { QStringLiteral("TRUE"), QStringLiteral("True") },
        { QStringLiteral("FALSE"), QStringLiteral("False") },
        { QStringLiteral("MITCHELL"), QStringLiteral("Mitchell") },
        { QStringLiteral("BICUBIC"), QStringLiteral("Bicubic") },
        { QStringLiteral("BILINEAR"), QStringLiteral("Bilinear") },
        { QStringLiteral("SPLINE"), QStringLiteral("Spline") },
        { QStringLiteral("BT2390"), QStringLiteral("BT.2390") },
        { QStringLiteral("ST2094-40"), QStringLiteral("ST 2094-40") },
        { QStringLiteral("REINHARD"), QStringLiteral("Reinhard") },
        { QStringLiteral("PERCEPTUAL"), QStringLiteral("Perceptual") },
        { QStringLiteral("SOFTCLIP"), QStringLiteral("Soft clip") },
        { QStringLiteral("RELATIVE"), QStringLiteral("Relative") },
        { QStringLiteral("DESATURATE"), QStringLiteral("Desaturate") },
        { QStringLiteral("GAMMA_1.8"), QStringLiteral("Gamma 1.8") },
        { QStringLiteral("GAMMA_2.0"), QStringLiteral("Gamma 2.0") },
        { QStringLiteral("GAMMA_2.2"), QStringLiteral("Gamma 2.2") },
        { QStringLiteral("GAMMA_2.6"), QStringLiteral("Gamma 2.6") },
        { QStringLiteral("GAMMA_2.8"), QStringLiteral("Gamma 2.8") },
        { QStringLiteral("LINEAR_RGB"), QStringLiteral("Linear RGB") },
        { QStringLiteral("8BIT_GAMMA_2.2"), QStringLiteral("8-bit gamma 2.2") },
        { QStringLiteral("LOG_100_1"), QStringLiteral("Log 100:1") },
        { QStringLiteral("LOG_316_1"), QStringLiteral("Log 316:1") },
        { QStringLiteral("HYBRID_LOG_GAMMA"), QStringLiteral("HLG") },
        { QStringLiteral("240M"), QStringLiteral("SMPTE 240M") },
        { QStringLiteral("YCGCO"), QStringLiteral("YCgCo") },
        { QStringLiteral("NTSC_SYSM"), QStringLiteral("NTSC System M") },
        { QStringLiteral("NTSC_SYSBG"), QStringLiteral("NTSC System B/G") },
        { QStringLiteral("CIE1931_ZYX"), QStringLiteral("CIE 1931 ZYX") },
        { QStringLiteral("ACES"), QStringLiteral("ACES") },
        { QStringLiteral("DCI-P3"), QStringLiteral("DCI-P3") },
        { QStringLiteral("PQ"), QStringLiteral("PQ") },
        { QStringLiteral("FCC"), QStringLiteral("FCC") }
    };
    return labels.value(raw.trimmed().toUpper(), raw);
}
}

QRect ConfigEditorPlacement::ClampFrameToWorkArea(const QRect& frame,
    const QRect& workArea)
{
    if (!frame.isValid() || !workArea.isValid()) return frame;
    const int maximumX = workArea.right() - frame.width() + 1;
    const int maximumY = workArea.bottom() - frame.height() + 1;
    const int x = frame.width() <= workArea.width() ?
        std::max(workArea.left(), std::min(frame.left(), maximumX)) :
        workArea.left();
    const int y = frame.height() <= workArea.height() ?
        std::max(workArea.top(), std::min(frame.top(), maximumY)) :
        workArea.top();
    return QRect(x, y, frame.width(), frame.height());
}

ConfigEditorWindow::ConfigEditorWindow(QString configPath, quintptr ownerHandle,
    bool testMode, const QStringList& testFilteredRenderers,
    const QStringList& testAllRenderers, const QString& remoteHost,
    quint16 remotePort, const QString& remoteName, bool noTarget,
    bool localAvailable, const QString& rememberedTargetId,
    const QString& rememberedTargetLabel)
    : configPath_(std::move(configPath)), localConfigPath_(configPath_),
      ownerHandle_(ownerHandle),
      noTarget_(noTarget), localAvailable_(localAvailable),
      rememberedTargetId_(rememberedTargetId),
      rememberedTargetLabel_(rememberedTargetLabel),
      initialSearchPending_(noTarget), testMode_(testMode),
      document_(std::make_unique<ConfigEditorCore::ConfigDocument>())
{
	remoteHost_ = remoteHost;
	remoteName_ = remoteName.isEmpty() ? remoteHost : remoteName;
	remotePort_ = remotePort;
	if (!remoteHost_.isEmpty())
		remoteClient_ = std::make_unique<ConfigurationRpcClient>(
			remoteHost_.toStdString(), remotePort);
    // A VP-launched editor can acquire a native HWND while it is still being
    // constructed. Keep that frame off-screen until reveal() has finished
    // layout/polish work and the event loop is ready to paint it.
    if (!testMode_)
        setAttribute(Qt::WA_DontShowOnScreen, true);
    // Windows advertises a roughly 150 ms combo-box animation through Qt.
    // Config is a dense control surface; dropdowns should open synchronously.
    QApplication::setEffectEnabled(Qt::UI_AnimateCombo, false);
    if (ownerHandle_)
    {
        DWORD processId = 0;
        if (IsWindow(reinterpret_cast<HWND>(ownerHandle_)))
            GetWindowThreadProcessId(reinterpret_cast<HWND>(ownerHandle_), &processId);
        ownerProcessId_ = processId;
    }
    setWindowTitle(remoteClient_ ?
		QStringLiteral("VideoProcessor Configuration · %1").arg(remoteName_) :
		QStringLiteral("VideoProcessor Configuration"));
    setAccessibleName(QStringLiteral("VideoProcessor Configuration"));
    setObjectName(QStringLiteral("root"));
    ConfigWheelGuard::install();
    // This must be a Qt-owned flag, not only a later SetWindowPos call: the
    // QWindows backend can otherwise recreate or restyle the native HWND and
    // silently remove WS_EX_TOPMOST after Config has been revealed.
    setWindowFlag(Qt::WindowStaysOnTopHint, true);
    // Navigation and profile workspaces compact before the editor is squeezed.
    // Use logical pixels so the same layout works on scaled Windows displays.
    resize(1120, 700);
    setMinimumSize(760, 540);
    loadConfiguration();
    migrateLldvInputPolicy();
    migrateSharedRefreshRate();
	migrateRefreshRateSwitchMode();
    migrateOutputDisplayProfiles();
    // Resolve legacy preset-dependent Auto before the editor separates fields
    // from their owning Rendering profile and its Quality value.
    migrateSeparatedRendererProfiles(migrateProcessingToScaling());
    migrateUnifiedColorOutputProfiles();
    migrateCalibrationProfiles();
    migrateViewportZoomProfiles();
    if (!testMode_ && !noTarget_) loadDiscoveryCache();
    else if (testMode_)
    {
        filteredRenderers_ = testFilteredRenderers;
        allRenderers_ = testAllRenderers;
    }
    setCentralWidget(createShell());
	if (noTarget_)
		setStatus(QStringLiteral("No VideoProcessor target is available. Searching this LAN."));
	else if (!remoteLoadError_.isEmpty())
		setStatus(remoteLoadError_, true);
    profileSelectionReady_ = true;
    refreshLimitedTransportControls();
    refreshCalibrationControls();
    if (!testMode_)
    {
        activeProfileTimer_ = new QTimer(this);
        connect(activeProfileTimer_, &QTimer::timeout, this,
            &ConfigEditorWindow::refreshActiveProfileIndicators);
        if (!remoteClient_ && !noTarget_) refreshActiveProfileIndicators();
        shaderCacheStatusTimer_ = new QTimer(this);
        shaderCacheStatusTimer_->setInterval(2000);
        connect(shaderCacheStatusTimer_, &QTimer::timeout, this,
            &ConfigEditorWindow::refreshShaderCacheStatus);
        shaderCacheStatusTimer_->start();
    }
    if (!testMode_)
    {
        setupTray();
        auto* updateTimer = new QTimer(this);
        updateTimer->setInterval(6 * 60 * 60 * 1000);
        connect(updateTimer, &QTimer::timeout, this, [] { UpdateLauncher::Launch(true); });
        updateTimer->start();
        QTimer::singleShot(30000, this, [] { UpdateLauncher::Launch(true); });
    }
	const std::wstring revealEventName =
		ConfigurationLiveApply::ConfigurationEditorRevealEventName(
			GetCurrentProcessId());
	revealEvent_ = CreateEventW(nullptr, FALSE, FALSE,
		revealEventName.c_str());
	if (revealEvent_)
	{
		revealEventNotifier_ = new QWinEventNotifier(revealEvent_, this);
		connect(revealEventNotifier_, &QWinEventNotifier::activated, this,
			[this]
		{
			// Consume the auto-reset event through the notifier and route the
			// command through the same current-window path as a tray click.
			reveal();
		});
	}
    const QKeySequence configToggle(value(QStringLiteral("shortcuts"),
        QStringLiteral("config_editor"), QStringLiteral("Ctrl+Shift+S")));
    if (!configToggle.isEmpty())
    {
        auto* toggleShortcut = new QShortcut(configToggle, this);
        toggleShortcut->setContext(Qt::ApplicationShortcut);
        connect(toggleShortcut, &QShortcut::activated, this, [this]
        {
            // The Config shortcut is a reveal command everywhere, including
            // when Qt itself owns the keyboard focus. It must not toggle the
            // editor back into the tray.
            reveal();
        });
    }

    const HWINEVENTHOOK foregroundHook = SetWinEventHook(
        EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
        configWindowOrderChanged, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    foregroundEventHook_ = foregroundHook;
    if (foregroundHook)
        configForegroundHandlers.emplace(foregroundHook,
            [this] { repairOrderAboveVideoProcessor(true); });
    if (ownerProcessId_)
    {
        // VP can raise a topmost fullscreen window without acquiring the
        // foreground, so a foreground-only hook misses that z-order change.
        const HWINEVENTHOOK orderHook = SetWinEventHook(
            EVENT_OBJECT_REORDER, EVENT_OBJECT_REORDER, nullptr,
            configWindowOrderChanged, ownerProcessId_, 0,
            WINEVENT_OUTOFCONTEXT);
        ownerOrderEventHook_ = orderHook;
        if (orderHook)
            configForegroundHandlers.emplace(orderHook,
                [this] { repairOrderAboveVideoProcessor(false); });
    }

    if (ownerHandle_)
    {
        // A background/warm editor still needs a usable native receiver.  Do
        // not wait for the first visible show cycle: VP may already have a
        // pending reveal by the time it acknowledges this association.
        (void)winId();
        applyNativeOwner();
        publishNativeAssociation();
    }
}

ConfigEditorWindow::~ConfigEditorWindow()
{
    if (foregroundEventHook_)
    {
        const auto hook = static_cast<HWINEVENTHOOK>(foregroundEventHook_);
        configForegroundHandlers.erase(hook);
        UnhookWinEvent(hook);
    }
    if (ownerOrderEventHook_)
    {
        const auto hook = static_cast<HWINEVENTHOOK>(ownerOrderEventHook_);
        configForegroundHandlers.erase(hook);
        UnhookWinEvent(hook);
    }
	if (monitorDiscoveryThread_)
	{
		monitorDiscoveryThread_->requestInterruption();
		monitorDiscoveryThread_->wait();
		monitorDiscoveryThread_ = nullptr;
	}
	if (targetSwitchThread_)
	{
		targetSwitchThread_->wait();
		targetSwitchThread_ = nullptr;
	}
	if (activeProfileThread_)
	{
		activeProfileThread_->wait();
		activeProfileThread_ = nullptr;
	}
	if (manualCommandThread_)
	{
		manualCommandThread_->wait();
		manualCommandThread_ = nullptr;
	}
	if (revealEventNotifier_)
		revealEventNotifier_->setEnabled(false);
	if (revealEvent_)
	{
		CloseHandle(revealEvent_);
		revealEvent_ = nullptr;
	}
    removeScopedTopmost();
    clearNativeOwner();
}

void ConfigEditorWindow::setTargetRefresh(std::function<void()> refresh)
{
	targetRefresh_ = std::move(refresh);
}

QString ConfigEditorWindow::rememberedTargetName() const
{
	return rememberedTargetLabel_.trimmed().isEmpty() ?
		QStringLiteral("Last used VideoProcessor") :
		rememberedTargetLabel_.trimmed();
}

QString ConfigEditorWindow::targetSearchTitleText(bool searching) const
{
	if (rememberedTargetId_.isEmpty())
		return searching ? QStringLiteral("Looking for VideoProcessor…") :
			!discoveredTargets_.isEmpty() ?
				QStringLiteral("Choose a VideoProcessor") :
				QStringLiteral("No VideoProcessor found");
	return searching ?
		QStringLiteral("Looking for %1…").arg(rememberedTargetName()) :
		QStringLiteral("%1 is unavailable").arg(rememberedTargetName());
}

void ConfigEditorWindow::finishInitialTargetSearch()
{
	initialSearchPending_ = false;
	if (!noTarget_) return;
	if (targetSearchTitle_)
		targetSearchTitle_->setText(targetSearchTitleText(false));
	if (targetSearchHelp_)
		targetSearchHelp_->setText(rememberedTargetId_.isEmpty() ?
			(discoveredTargets_.isEmpty() ?
				QStringLiteral("Available VideoProcessors on this LAN appear in the "
					"target menu above. Select one to edit its settings.") :
				QStringLiteral("Select an available VideoProcessor from the "
					"target menu above to edit its settings.")) :
			QStringLiteral("Still looking for your last target. Select another "
				"target above if you want to edit its settings."));
	if (targetSearchProgress_) targetSearchProgress_->hide();
	populateTargetChoices();
	if (!remoteLoadError_.isEmpty())
		setStatus(remoteLoadError_, true);
	else if (rememberedTargetId_.isEmpty())
		setStatus(discoveredTargets_.isEmpty() ?
			QStringLiteral("No target is available. Checking this LAN regularly.") :
			QStringLiteral("Choose a VideoProcessor from the target menu."));
	else
		setStatus(QStringLiteral("%1 is unavailable. Still checking for it.")
			.arg(rememberedTargetName()));
}

void ConfigEditorWindow::refreshTargetChoices()
{
	if (noTarget_)
	{
		remoteLoadError_.clear();
		initialSearchPending_ = true;
		if (targetSearchTitle_)
			targetSearchTitle_->setText(targetSearchTitleText(true));
		if (targetSearchHelp_)
			targetSearchHelp_->setText(rememberedTargetId_.isEmpty() ?
				QStringLiteral("Checking for VideoProcessors on this LAN. "
					"Select a target above to edit its settings.") :
				QStringLiteral("Checking your LAN for the last selected VideoProcessor."));
		if (targetSearchProgress_) targetSearchProgress_->show();
		populateTargetChoices();
		QTimer::singleShot(5000, this,
			[this] { finishInitialTargetSearch(); });
	}
	if (targetRefresh_) targetRefresh_();
	if (noTarget_)
		setStatus(QStringLiteral("Searching for VideoProcessor targets on this LAN."));
}

void ConfigEditorWindow::setDiscoveredTargets(const QList<Target>& targets)
{
	discoveredTargets_ = targets;
	if (targetChoice_ && targetChoice_->view()->isVisible()) return;
	populateTargetChoices();
	if (!noTarget_) return;
	if (!initialSearchPending_) finishInitialTargetSearch();
	const Target* preferred = nullptr;
	Target manual;
	if (rememberedTargetId_.startsWith(QStringLiteral("manual:")))
	{
		QSettings preferences;
		manual.host = preferences.value(
			QStringLiteral("configRpc/manualHost")).toString();
		manual.port = static_cast<quint16>(preferences.value(
			QStringLiteral("configRpc/manualPort"), 41686).toUInt());
		manual.label = manual.host;
		if (!manual.host.isEmpty() && manual.port != 0)
			preferred = &manual;
	}
	else if (!rememberedTargetId_.isEmpty() &&
		rememberedTargetId_ != QStringLiteral("local"))
	{
		for (const auto& target : discoveredTargets_)
			if (target.instanceId == rememberedTargetId_)
			{
				preferred = &target;
				break;
			}
	}
	else if (rememberedTargetId_.isEmpty() && !localAvailable_ &&
		discoveredTargets_.size() == 1)
		preferred = &discoveredTargets_.front();
	if (!preferred) return;
	const QString key = preferred->instanceId + u'|' + preferred->vpVersion +
		u'|' + preferred->host + u'|' + QString::number(preferred->port);
	const qint64 now = QDateTime::currentMSecsSinceEpoch();
	if (key == lastAutoAttemptKey_ && now - lastAutoAttemptMs_ < 3000) return;
	lastAutoAttemptKey_ = key;
	lastAutoAttemptMs_ = now;
	selectAnotherTarget(*preferred);
}

void ConfigEditorWindow::populateTargetChoices()
{
	if (!targetChoice_) return;
	const QSignalBlocker blocked(targetChoice_);
	targetChoice_->clear();
	targetChoices_.clear();
	targetChoices_.push_back({ currentInstanceId_,
		noTarget_ ? (rememberedTargetId_.isEmpty() ?
			(initialSearchPending_ ? QStringLiteral("Searching…") :
				(discoveredTargets_.isEmpty() ? QStringLiteral("No target") :
					QStringLiteral("Choose target"))) :
			QStringLiteral("%1 (%2)").arg(rememberedTargetName(),
				initialSearchPending_ ? QStringLiteral("searching…") :
					QStringLiteral("unavailable"))) : remoteClient_ ?
		remoteName_ : QStringLiteral("This computer"),
		remoteHost_, remotePort_, {} });
	if (localAvailable_ && (remoteClient_ || noTarget_))
		targetChoices_.push_back({ {}, QStringLiteral("This computer"), {}, 41686, {} });
	for (const auto& target : discoveredTargets_)
	{
		if (localAvailable_ && (target.local ||
			target.host == QStringLiteral("127.0.0.1")))
			continue;
		if (!noTarget_ &&
			((!currentInstanceId_.isEmpty() &&
				target.instanceId == currentInstanceId_) ||
			(target.host.compare(remoteHost_, Qt::CaseInsensitive) == 0 &&
				target.port == remotePort_)))
		{
			targetChoices_.front().instanceId = target.instanceId;
			targetChoices_.front().host = target.host;
			targetChoices_.front().port = target.port;
			targetChoices_.front().vpVersion = target.vpVersion;
			currentInstanceId_ = target.instanceId;
			continue;
		}
		targetChoices_.push_back(target);
	}
	for (int index = 0; index < targetChoices_.size(); ++index)
	{
		const auto& target = targetChoices_[index];
		targetChoice_->addItem(target.label);
		targetChoice_->setItemData(targetChoice_->count() - 1,
			noTarget_ && index == 0 ?
				(rememberedTargetId_.isEmpty() ?
					QStringLiteral("Searching for VideoProcessors") :
					QStringLiteral("%1 is not connected").arg(rememberedTargetName())) :
			target.host.isEmpty() ?
				QStringLiteral("Configuration file on this computer") :
				QStringLiteral("%1:%2 · %3").arg(target.host)
					.arg(target.port).arg(target.vpVersion),
			Qt::ToolTipRole);
	}
	targetChoice_->addItem(QStringLiteral("Enter address…"));
	// Fusion's styled popup needs an explicit viewport height to expose its
	// final row instead of adding an overflow control over that choice.
	auto* list = targetChoice_->view();
	const int visibleRows = std::min(targetChoice_->count(), 12);
	const int rowHeight = std::max(1, list->sizeHintForRow(0));
	list->setMinimumHeight(visibleRows * rowHeight +
		2 * list->frameWidth() + 2);
	targetChoice_->setCurrentIndex(0);
}

void ConfigEditorWindow::enterTargetAddress()
{
	bool entered = false;
	const QString address = QInputDialog::getText(this,
		QStringLiteral("Connect to VideoProcessor"),
		QStringLiteral("Computer name or IPv4 address:"),
		QLineEdit::Normal, {}, &entered).trimmed();
	if (!entered) return;
	QString host = address;
	quint16 port = 41686;
	const int colon = address.lastIndexOf(u':');
	if (colon > 0)
	{
		bool valid = false;
		const uint parsed = address.mid(colon + 1).toUInt(&valid);
		if (!valid || parsed == 0 || parsed > 65535)
		{
			QMessageBox::warning(this, QStringLiteral("Invalid address"),
				QStringLiteral("Enter a computer name or IPv4 address, optionally followed by :port."));
			return;
		}
		host = address.left(colon);
		port = static_cast<quint16>(parsed);
	}
	if (host.isEmpty())
	{
		QMessageBox::warning(this, QStringLiteral("Invalid address"),
			QStringLiteral("Enter a computer name or IPv4 address."));
		return;
	}
	selectAnotherTarget({ {}, host, host, port });
}

void ConfigEditorWindow::showTargetSwitchOverlay(const QString& label)
{
	if (!centralWidget()) return;
	auto* overlay = new QWidget(centralWidget());
	overlay->setObjectName(QStringLiteral("config.targetSwitchOverlay"));
	overlay->setAttribute(Qt::WA_StyledBackground);
	overlay->setStyleSheet(QStringLiteral("background: #0b121b;"));
	overlay->setGeometry(centralWidget()->rect());
	overlay->setFocusPolicy(Qt::StrongFocus);
	auto* layout = new QVBoxLayout(overlay);
	layout->setContentsMargins(24, 24, 24, 24);
	layout->addStretch();
	auto* title = new QLabel(label == QStringLiteral("This computer") ?
		QStringLiteral("Loading settings on this computer…") :
		QStringLiteral("Connecting to %1…").arg(label), overlay);
	title->setObjectName(QStringLiteral("config.targetSwitchTitle"));
	title->setAlignment(Qt::AlignCenter);
	title->setStyleSheet(QStringLiteral(
		"font-size: 22px; font-weight: 600; color: #f5f8ff;"));
	layout->addWidget(title);
	auto* help = new QLabel(QStringLiteral("Loading VideoProcessor settings and available devices."), overlay);
	help->setAlignment(Qt::AlignCenter);
	help->setStyleSheet(QStringLiteral("font-size: 14px; color: #a8bad0;"));
	layout->addWidget(help);
	auto* progress = new QProgressBar(overlay);
	progress->setObjectName(QStringLiteral("configTargetSearchProgress"));
	progress->setRange(0, 0);
	progress->setTextVisible(false);
	progress->setFixedSize(220, 5);
	layout->addWidget(progress, 0, Qt::AlignHCenter);
	layout->addStretch();
	targetSwitchOverlay_ = overlay;
	centralWidget()->installEventFilter(this);
	overlay->show();
	overlay->raise();
	overlay->setFocus();
}

void ConfigEditorWindow::hideTargetSwitchOverlay()
{
	if (!targetSwitchOverlay_) return;
	if (QWidget* parent = targetSwitchOverlay_->parentWidget())
		parent->removeEventFilter(this);
	delete targetSwitchOverlay_;
	targetSwitchOverlay_ = nullptr;
}

bool ConfigEditorWindow::eventFilter(QObject* watched, QEvent* event)
{
	if (targetSwitchOverlay_ && watched == targetSwitchOverlay_->parent() &&
		event->type() == QEvent::Resize)
		targetSwitchOverlay_->setGeometry(
			static_cast<QWidget*>(watched)->rect());
	return QMainWindow::eventFilter(watched, event);
}

void ConfigEditorWindow::beginRemoteTargetSwitch(const Target& target)
{
	targetSwitchPending_ = true;
	remoteLoadError_.clear();
	showTargetSwitchOverlay(target.label.section(QStringLiteral(" ("), 0, 0));
	struct Result
	{
		std::string path;
		std::string bytes;
		std::string error;
		ConfigurationRpcClient::Capabilities capabilities;
	};
	auto result = std::make_shared<Result>();
	targetSwitchThread_ = QThread::create([result, target]
	{
		ConfigurationRpcClient client(target.host.toStdString(), target.port);
		if (client.GetConfig(result->path, result->bytes, result->error))
			client.GetCapabilities(result->capabilities, result->error);
	});
	targetSwitchThread_->setParent(this);
	QThread* worker = targetSwitchThread_;
	connect(worker, &QThread::finished, this, [this, worker, target, result]
	{
		if (targetSwitchThread_ == worker) targetSwitchThread_ = nullptr;
		worker->deleteLater();
		finishRemoteTargetSwitch(target, std::move(result->path),
			std::move(result->bytes), std::move(result->capabilities),
			QString::fromUtf8(result->error));
	});
	worker->start();
}

void ConfigEditorWindow::finishRemoteTargetSwitch(const Target& target,
	std::string path, std::string bytes,
	ConfigurationRpcClient::Capabilities capabilities, const QString& error)
{
	targetSwitchPending_ = false;
	hideTargetSwitchOverlay();
	if (!error.isEmpty())
	{
		remoteLoadError_ = error;
		setStatus(error, true);
		return;
	}
	preparedRemoteSwitch_ = std::make_unique<PreparedRemoteSwitch>(
		PreparedRemoteSwitch{ std::move(path), std::move(bytes),
			std::move(capabilities) });
	selectAnotherTarget(target);
	preparedRemoteSwitch_.reset();
}

void ConfigEditorWindow::beginLocalTargetSwitch(const Target& target)
{
	targetSwitchPending_ = true;
	showTargetSwitchOverlay(QStringLiteral("This computer"));
	auto result = std::make_shared<PreparedLocalSwitch>();
	const QString path = QFileInfo(localConfigPath_).absoluteFilePath();
	targetSwitchThread_ = QThread::create([result, path]
	{
		result->document = std::make_unique<ConfigEditorCore::ConfigDocument>();
		std::wstring error;
		result->loaded = result->document->Load(path.toStdWString(), error);
		result->error = QString::fromStdWString(error);
		if (!result->loaded) return;
		const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		result->devices = discoverValues("VPDiscoverCaptureDevices");
		for (const QString& device : result->devices)
			result->connections.insert(device, discoverCaptureConnections(device));
		result->monitors = discoverValues("VPDiscoverMonitors");
		result->filteredRenderers = discoverValues("VPDiscoverRenderers", true);
		result->allRenderers = discoverValues("VPDiscoverRenderers", false);
		if (SUCCEEDED(initialized)) CoUninitialize();
	});
	targetSwitchThread_->setParent(this);
	QThread* worker = targetSwitchThread_;
	connect(worker, &QThread::finished, this, [this, worker, target, result]
	{
		if (targetSwitchThread_ == worker) targetSwitchThread_ = nullptr;
		worker->deleteLater();
		finishLocalTargetSwitch(target, std::move(result->document),
			result->loaded, result->error, result->devices,
			result->connections, result->monitors,
			result->filteredRenderers, result->allRenderers);
	});
	worker->start();
}

void ConfigEditorWindow::finishLocalTargetSwitch(const Target& target,
	std::unique_ptr<ConfigEditorCore::ConfigDocument> document,
	bool loaded, const QString& error, const QStringList& devices,
	const QMap<QString, QStringList>& connections,
	const QStringList& monitors, const QStringList& filteredRenderers,
	const QStringList& allRenderers)
{
	targetSwitchPending_ = false;
	hideTargetSwitchOverlay();
	if (!loaded)
	{
		remoteLoadError_ = error;
		setStatus(error, true);
		return;
	}
	preparedLocalSwitch_ = std::make_unique<PreparedLocalSwitch>();
	preparedLocalSwitch_->document = std::move(document);
	preparedLocalSwitch_->loaded = true;
	preparedLocalSwitch_->devices = devices;
	preparedLocalSwitch_->connections = connections;
	preparedLocalSwitch_->monitors = monitors;
	preparedLocalSwitch_->filteredRenderers = filteredRenderers;
	preparedLocalSwitch_->allRenderers = allRenderers;
	selectAnotherTarget(target);
	preparedLocalSwitch_.reset();
}

bool ConfigEditorWindow::selectAnotherTarget(const Target& target)
{
	if (targetSwitchPending_) return false;
	if (target.host.isEmpty() && !localAvailable_) return false;
	if (!noTarget_ && target.host.compare(remoteHost_, Qt::CaseInsensitive) == 0 &&
		target.port == remotePort_) return true;
	if (dirty_ && !preparedRemoteSwitch_ && !preparedLocalSwitch_)
	{
		QMessageBox prompt(this);
		prompt.setWindowTitle(QStringLiteral("Change VideoProcessor target"));
		prompt.setText(QStringLiteral("Resolve edits to the current target before switching."));
		auto* apply = prompt.addButton(QStringLiteral("Apply to current target"),
			QMessageBox::AcceptRole);
		auto* discard = prompt.addButton(QStringLiteral("Discard edits"),
			QMessageBox::DestructiveRole);
		prompt.addButton(QMessageBox::Cancel);
		prompt.exec();
		if (prompt.clickedButton() == apply)
		{
			if (!saveChanges()) return false;
		}
		else if (prompt.clickedButton() != discard) return false;
	}
	if (!preparedRemoteSwitch_ && !preparedLocalSwitch_)
	{
		if (target.host.isEmpty()) beginLocalTargetSwitch(target);
		else beginRemoteTargetSwitch(target);
		return true;
	}
	std::unique_ptr<ConfigurationRpcClient> replacement;
	if (!target.host.isEmpty())
		replacement = std::make_unique<ConfigurationRpcClient>(
			target.host.toStdString(), target.port);
	const QString previousHost = remoteHost_;
	const QString previousName = remoteName_;
	const QString previousInstanceId = currentInstanceId_;
	const quint16 previousPort = remotePort_;
	const bool previousNoTarget = noTarget_;
	const QString previousPath = configPath_;
	const auto previousDocument = *document_;
	const auto previousSnapshot = savedSnapshot_;
	const bool previousDirty = dirty_;
	const bool previousLoaded = configurationLoaded_;
	const bool previousMigrations = hasPendingMigrations_;
	const auto previousDevices = captureDevices_;
	const auto previousConnections = captureConnections_;
	const auto previousMonitors = monitors_;
	const auto previousFiltered = filteredRenderers_;
	const auto previousAll = allRenderers_;
	const auto previousLuts = remoteLuts_;
	auto previousClient = std::move(remoteClient_);
	remoteClient_ = std::move(replacement);
	remoteHost_ = target.host;
	remotePort_ = target.port;
	remoteName_ = target.host.isEmpty() ? QStringLiteral("This computer") :
		target.label.section(QStringLiteral(" ("), 0, 0);
	currentInstanceId_ = target.instanceId;
	noTarget_ = false;
	if (!remoteClient_) configPath_ = localConfigPath_;
	loadConfiguration();
	if (!remoteLoadError_.isEmpty() || !configurationLoaded_)
	{
		remoteClient_ = std::move(previousClient);
		remoteHost_ = previousHost;
		remoteName_ = previousName;
		currentInstanceId_ = previousInstanceId;
		remotePort_ = previousPort;
		noTarget_ = previousNoTarget;
		configPath_ = previousPath;
		*document_ = previousDocument;
		savedSnapshot_ = previousSnapshot;
		dirty_ = previousDirty;
		configurationLoaded_ = previousLoaded;
		hasPendingMigrations_ = previousMigrations;
		captureDevices_ = previousDevices;
		captureConnections_ = previousConnections;
		monitors_ = previousMonitors;
		filteredRenderers_ = previousFiltered;
		allRenderers_ = previousAll;
		remoteLuts_ = previousLuts;
		setStatus(remoteLoadError_, true);
		return false;
	}
	if (!testMode_)
	{
		QSettings preferences;
		preferences.setValue(QStringLiteral("configRpc/selectedLabel"),
			remoteName_);
		if (target.host.isEmpty())
			preferences.setValue(QStringLiteral("configRpc/selectedInstanceId"),
				QStringLiteral("local"));
		else if (!target.instanceId.isEmpty())
			preferences.setValue(QStringLiteral("configRpc/selectedInstanceId"),
				target.instanceId);
		else
		{
			preferences.setValue(QStringLiteral("configRpc/selectedInstanceId"),
				QStringLiteral("manual:%1:%2").arg(target.host).arg(target.port));
			preferences.setValue(QStringLiteral("configRpc/manualHost"), target.host);
			preferences.setValue(QStringLiteral("configRpc/manualPort"), target.port);
		}
	}
	dirty_ = false;
	migrateLldvInputPolicy();
	migrateSharedRefreshRate();
	migrateRefreshRateSwitchMode();
    migrateOutputDisplayProfiles();
	migrateSeparatedRendererProfiles(migrateProcessingToScaling());
	migrateUnifiedColorOutputProfiles();
	migrateCalibrationProfiles();
	migrateViewportZoomProfiles();
	loadDiscoveryCache();
	preparedRemoteSwitch_.reset();
	preparedLocalSwitch_.reset();
	rebuildConfigurationShell();
	if (activeProfileTimer_)
	{
		activeProfileTimer_->setInterval(remoteClient_ ? 3000 : 500);
		if (isVisible()) refreshActiveProfileIndicators();
	}
	setWindowTitle(QStringLiteral("VideoProcessor Configuration · %1")
		.arg(remoteName_));
	if (trayOpenAction_)
		trayOpenAction_->setText(QStringLiteral("Open Configuration (%1)")
			.arg(remoteName_));
	setStatus(remoteLoadError_.isEmpty() ?
		QStringLiteral("Connected to %1.").arg(remoteName_) :
		remoteLoadError_, !remoteLoadError_.isEmpty());
	return true;
}

void ConfigEditorWindow::selectPage(int index)
{
    if (!pages_ || index < 0 || index >= pages_->count()) return;
    if (noTarget_ && index != 20) index = 21;
    if (index == 13) index = 16; // Preserve old Output page links.
    pages_->setCurrentIndex(index);
    if (!navigation_) return;
    const int navigationIndex = index == 4 || index == 11 || index == 13 ? 2 :
        index == 12 ? 3 :
        index == statePageIndex_ ? 7 : index == 8 || index == 9 ? 8 : index;
    for (QAbstractButton* button : navigation_->findChildren<QAbstractButton*>())
    {
        const bool selected = button->property("pageIndex").isValid() &&
            button->property("pageIndex").toInt() == navigationIndex;
        if (button->isCheckable()) button->setChecked(selected);
        if (selected)
        {
            QWidget* container = button->parentWidget();
            if (container && container->property("navChildren").toBool())
            {
                container->setVisible(true);
                if (auto* header = qobject_cast<QToolButton*>(container->property("navHeader").value<QObject*>()))
                    header->setArrowType(Qt::DownArrow);
            }
        }
    }
}

void ConfigEditorWindow::loadConfiguration()
{
    std::wstring error;
	if (noTarget_)
	{
		document_ = std::make_unique<ConfigEditorCore::ConfigDocument>();
		configurationLoaded_ = false;
		dirty_ = false;
		hasPendingMigrations_ = false;
		remoteLoadError_.clear();
		return;
	}
	if (remoteClient_)
	{
		std::string path;
		std::string bytes;
		std::string rpcError;
		if (preparedRemoteSwitch_)
		{
			path = preparedRemoteSwitch_->path;
			bytes = preparedRemoteSwitch_->bytes;
		}
		else if (!remoteClient_->GetConfig(path, bytes, rpcError))
		{
			remoteLoadError_ = QString::fromUtf8(rpcError);
			return;
		}
		auto loaded = std::make_unique<ConfigEditorCore::ConfigDocument>();
		loaded->LoadBytes(QString::fromUtf8(path).toStdWString(), bytes);
		configPath_ = QString::fromUtf8(path);
		document_ = std::move(loaded);
		configurationLoaded_ = true;
		remoteLoadError_.clear();
	}
	else
	{
		if (preparedLocalSwitch_)
		{
			document_ = std::move(preparedLocalSwitch_->document);
			configurationLoaded_ = preparedLocalSwitch_->loaded;
			remoteLoadError_ = preparedLocalSwitch_->error;
		}
		else
		{
			document_ = std::make_unique<ConfigEditorCore::ConfigDocument>();
			configurationLoaded_ = document_->Load(
				QFileInfo(configPath_).absoluteFilePath().toStdWString(), error);
			remoteLoadError_ = configurationLoaded_ ? QString() :
				QString::fromStdWString(error);
		}
	}
	hasPendingMigrations_ = false;
	savedSnapshot_ = configurationLoaded_ ? captureDocumentSnapshot(*document_) :
		DocumentSnapshot{};
	bool migratedLegacyInputPolicy = false;
	if (configurationLoaded_)
	{
		for (const char* inputKey : { "video_conversion", "container_colorspace",
			"hdr_colorspace", "hdr_luminance" })
		{
			const std::string vpRendererInput =
				document_->Get("vprenderer.input_processing", inputKey);
			const std::string interimVpRendererInput =
				document_->Get("vprenderer.input", inputKey);
			const std::string legacyVpRenderer =
				document_->Get("vprenderer", inputKey);
			if (!interimVpRendererInput.empty())
			{
				if (vpRendererInput.empty())
				{
					document_->AddSection("vprenderer.input_processing");
					document_->SetKnown("vprenderer.input_processing", inputKey,
						interimVpRendererInput);
				}
				document_->RemoveKnown("vprenderer.input", inputKey);
				migratedLegacyInputPolicy = true;
			}
			if (!legacyVpRenderer.empty())
			{
				if (vpRendererInput.empty() && interimVpRendererInput.empty())
				{
					document_->AddSection("vprenderer.input_processing");
					document_->SetKnown("vprenderer.input_processing", inputKey,
						legacyVpRenderer);
				}
				document_->RemoveKnown("vprenderer", inputKey);
				migratedLegacyInputPolicy = true;
			}
		}
		if (document_->SectionSettings("vprenderer.input").empty())
			document_->RemoveSection("vprenderer.input");
		if (document_->SectionSettings("vprenderer").empty())
			document_->RemoveSection("vprenderer");
	}
	dirty_ = configurationLoaded_ && (!document_->existedAtLoad ||
		migratedLegacyInputPolicy);
	hasPendingMigrations_ = migratedLegacyInputPolicy;
    if (configurationLoaded_ && !document_->existedAtLoad)
    {
        seedCalibratedProfile(QStringLiteral("vprenderer"), QStringLiteral("vprenderer.Default"));
        seedCalibratedProfile(QStringLiteral("vprenderer.scaling"), QStringLiteral("vprenderer.scaling.Default"));
        seedCalibratedProfile(QStringLiteral("vprenderer.color"), QStringLiteral("vprenderer.color.Default"));
    }
}

void ConfigEditorWindow::migrateUnifiedColorOutputProfiles()
{
    if (!configurationLoaded_ || !document_) return;
    ColorOutputProfileMigration::Sections sections;
    std::vector<std::string> order;
    std::map<std::string, std::string> originalNames;
    for (const auto& section : document_->SectionNames())
    {
        const auto normalized = ConfigFile::NormalizeName(section);
        order.push_back(normalized);
        originalNames[normalized] = section;
        auto& values = sections[normalized];
        for (const auto& setting : document_->SectionSettings(section))
            values[ConfigFile::NormalizeName(setting.first)] = setting.second;
    }
    const auto plan = ColorOutputProfileMigration::Build(sections, order);
    if (plan.Empty()) return;
    for (const auto& item : plan.additions)
    {
        const auto existing = originalNames.find(item.first);
        const auto destination = existing == originalNames.end() ? item.first : existing->second;
        document_->AddSection(destination);
        for (const auto& setting : item.second)
            document_->SetKnown(destination, setting.first.c_str(), setting.second);
    }
    for (const auto& item : plan.archives)
        document_->RenameSection(originalNames.at(item.first), item.second);
    document_->requiresMigrationBackup = document_->existedAtLoad;
    dirty_ = true;
    hasPendingMigrations_ = true;
}

void ConfigEditorWindow::migrateCalibrationProfiles()
{
    if (!configurationLoaded_ || !document_) return;
    const bool profilesChanged = document_->MigrateCalibrationProfiles();
    const bool transfersChanged = document_->MigrateTransferChoices();
    if (profilesChanged || transfersChanged)
    {
        dirty_ = true;
        hasPendingMigrations_ = true;
    }
}

void ConfigEditorWindow::seedCalibratedProfile(const QString& root, const QString& section)
{
    if (!document_) return;
    document_->AddSection(section.toStdString());
    const auto set = [&](const char* key, const char* value)
    { document_->SetKnown(section.toStdString(), key, value); };
    if (root == QStringLiteral("vprenderer"))
    {
        set("sdr_target_nits", "100"); set("sdr_black_nits", "0");
    }
    else if (root == QStringLiteral("vprenderer.scaling"))
    {
        for (const auto& key : QualityProfileMigration::ScalingPresetKeys())
            set(key.c_str(), QualityProfileMigration::PresetValue("high", key));
        set("display_bit_depth", "output");
    }
    else if (root == QStringLiteral("vprenderer.color"))
    {
        set("target_primaries", "rec709"); set("output_gamma", "2.2");
        set("calibration_lut_enabled", "false"); set("hdr_tone_map_target_gamma", "2.2");
        set("calibration_lut_bt709", "none"); set("calibration_lut_p3_d65", "none");
        set("calibration_lut_bt2020", "none");
        set("sdr_input_transfer", "2.4"); set("sdr_adjust_gamma", "passthrough");
        set("sdr_lut_input_gamma", "passthrough");
        set("report_bt2020_to_display", "false");
        set("assume_p3_mastering", "false");
        set("output_range", "full"); set("output_transport_gamma", "2.2");
        set("output_presentation", "auto"); set("diagnostic_allow_limited_g22", "false");
    }
}

QMap<QString, QString> ConfigEditorWindow::outputTransportSelections() const
{
    QMap<QString, QString> result;
    const QStringList profiles = profileSections(QStringLiteral("vprenderer.color"));
    if (profiles.isEmpty()) return result;
    for (const QString& section : profiles)
    {
        const auto effective = [&](const char* key)
        {
            QString setting = value(section, QString::fromLatin1(key));
            if (setting.isEmpty()) setting = value(profiles.front(), QString::fromLatin1(key));
            return setting.trimmed().toLower();
        };
        result.insert(section, effective("output_range") + u'/' + effective("output_transport_gamma"));
    }
    return result;
}

void ConfigEditorWindow::synchronizeLimitedTransportFlags(
    const QMap<QString, QString>& before, const QString& editedSection)
{
    if (!document_) return;
    const auto after = outputTransportSelections();
    for (auto it = after.cbegin(); it != after.cend(); ++it)
    {
        // Repair only the explicitly edited profile or profiles whose effective
        // inherited transport actually changed. Unrelated legacy gates survive.
        if (it.key() != editedSection && before.contains(it.key()) && before.value(it.key()) == it.value()) continue;
        document_->SetKnown(it.key().toStdString(), "diagnostic_allow_limited_g22",
            it.value() == QStringLiteral("limited/2.2") ? "true" : "false");
    }
}

void ConfigEditorWindow::refreshLimitedTransportControls()
{
    auto* range = findChild<QComboBox*>(QStringLiteral("config.vprenderer.color.output_range"));
    auto* gamma = findChild<QComboBox*>(QStringLiteral("config.vprenderer.color.output_transport_gamma"));
    auto* flag = findChild<QCheckBox*>(QStringLiteral("config.vprenderer.color.diagnostic_allow_limited_g22"));
    if (!range || !gamma || !flag || !document_) return;
    const QString section = range->property("profileSection").toString();
    const QStringList profiles = profileSections(QStringLiteral("vprenderer.color"));
    const auto effective = [&](const char* key)
    {
        QString result = value(section, QString::fromLatin1(key));
        if (result.isEmpty() && !profiles.isEmpty()) result = value(profiles.front(), QString::fromLatin1(key));
        return result.trimmed().toLower();
    };
    const bool limited = effective("output_range") == QStringLiteral("limited");
    auto* notice = findChild<QLabel*>(QStringLiteral("config.vprenderer.color.transport_gamma_notice"));
    auto* match = findChild<QPushButton*>(QStringLiteral("config.vprenderer.color.match_transport_gamma"));
    const QString display = effective("output_gamma");
    const QString savedTransport = effective("output_transport_gamma");
    const QString transport = savedTransport.isEmpty() ? QStringLiteral("2.2") :
        savedTransport == QStringLiteral("auto") ? QStringLiteral("2.4") : savedTransport;
    const bool lut = effective("calibration_lut_enabled") == QStringLiteral("true");
    const bool canMatch = limited && !lut &&
        (display == QStringLiteral("2.2") || display == QStringLiteral("2.4")) && display != transport;
    if (match)
    {
        match->setVisible(canMatch);
        match->setEnabled(canMatch);
        match->setProperty("matchingGamma", canMatch ? display : QString());
        match->setText(QStringLiteral("Set Limited transfer to %1").arg(display));
    }
    if (notice)
    {
        QString text;
        if (limited)
        {
            if (lut)
                text = QStringLiteral("Selected profile: the LUT determines the final output response. Its input gamma does not establish its output gamma; transport agreement cannot be inferred. Check the live status for LUT fallback.");
            else if (display.isEmpty() || display == QStringLiteral("auto"))
                text = QStringLiteral("Selected profile: display gamma follows the accepted output. Check live status for the rendered encoding and DXGI declaration.");
            else if (display != transport)
                text = QStringLiteral("Selected profile: gamma mismatch - display gamma %1, Limited transfer %2. Changing the transport declaration does not change calibrated pixels.").arg(display, transport);
            else
                text = QStringLiteral("Selected profile: display gamma and Limited transfer are both %1. This does not verify the display signal.").arg(display);
            if (transport == QStringLiteral("2.2"))
                text += QStringLiteral(" Windows G22 is not an exact pure-2.2 declaration; this remains the beta transport path.");
            if (!lut && !canMatch && !display.isEmpty() && display != transport && display != QStringLiteral("auto"))
                text += QStringLiteral(" Limited transport has no matching declaration for this display gamma.");
        }
        notice->setText(text);
        notice->setVisible(!text.isEmpty());
    }
    gamma->setEnabled(!section.isEmpty() && limited);
    const QSignalBlocker blocker(flag);
    flag->setChecked(effective("diagnostic_allow_limited_g22") == QStringLiteral("true"));
    flag->setEnabled(false);
    const bool desired = limited && effective("output_transport_gamma") == QStringLiteral("2.2");
    flag->setToolTip(desired != flag->isChecked() ?
        QStringLiteral("Saved flag differs from the selected transport. Reselect the range or transfer to synchronize it; opening this profile preserves the saved behavior.") :
        QStringLiteral("Saved automatically: enabled only for Limited + 2.2. This is not an independent setting."));
}

void ConfigEditorWindow::migrateViewportZoomProfiles()
{
    if (!configurationLoaded_ || !document_) return;

    const QString legacyRoot = QStringLiteral("vprenderer.viewport");
    const QStringList legacySections = profileSections(legacyRoot);
    if (legacySections.isEmpty()) return;

    const QStringList zoomKeys = {
        QStringLiteral("automatic_crop"),
        QStringLiteral("ar_oscillation_protection_seconds"),
        QStringLiteral("crop_narrower_content_to_fill_screen"),
        QStringLiteral("crop_narrower_content_aspect_limit"),
        QStringLiteral("crop_wider_content_to_fill_screen"),
        QStringLiteral("crop_wider_content_aspect_limit"),
		QStringLiteral("fixed_crop_aspect"),
        QStringLiteral("hdr_peak_analysis_picture_only"),
		QStringLiteral("hdr_peak_analysis_motion_compensation"),
		QStringLiteral("hdr_peak_analysis_height_percent"),
		QStringLiteral("hdr_peak_analysis_position") };
    const QStringList screenKeys = {
        QStringLiteral("screen_aspect"),
        QStringLiteral("vertical_alignment"),
        QStringLiteral("anamorphic_enabled"),
        QStringLiteral("anamorphic_scale"),
        QStringLiteral("subtitle_in_picture_aspect_max") };

    bool migrated = false;
    for (const QString& legacySection : legacySections)
    {
        QStringList configuredZoomKeys;
        for (const QString& key : zoomKeys)
            if (!value(legacySection, key).isEmpty())
                configuredZoomKeys.push_back(key);
        if (configuredZoomKeys.isEmpty()) continue;

        const QString suffix = legacySection.compare(legacyRoot,
            Qt::CaseInsensitive) == 0 ? QStringLiteral("profile_1") :
            legacySection.mid(legacyRoot.size() + 1);
        const QString zoomSection = QStringLiteral("vprenderer.zoom.%1")
            .arg(suffix);
        document_->AddSection(zoomSection.toStdString());
        const QString label = value(legacySection, QStringLiteral("label"));
        if (!label.isEmpty() && value(zoomSection,
            QStringLiteral("label")).isEmpty())
            document_->SetKnown(zoomSection.toStdString(), "label",
                label.toLocal8Bit().constData());
        for (const QString& key : configuredZoomKeys)
        {
            const QString configured = value(legacySection, key);
            if (value(zoomSection, key).isEmpty())
                document_->SetKnown(zoomSection.toStdString(),
                    key.toLocal8Bit().constData(),
                    configured.toLocal8Bit().constData());
            document_->RemoveKnown(legacySection.toStdString(),
                key.toLocal8Bit().constData());
        }
        // A legacy viewport shortcut selected all viewport settings. Copy it
        // only to the new Zoom profile when that legacy profile actually
        // owned Zoom fields. This preserves F2's matching Scope zoom profile
        // while letting Shift+2 affect Zoom alone.
        for (const QString& selector : { QStringLiteral("shortcut"),
            QStringLiteral("cycle_shortcut"), QStringLiteral("when") })
        {
            const QString configured = value(legacySection, selector);
            if (!configured.isEmpty() && value(zoomSection, selector).isEmpty())
                document_->SetKnown(zoomSection.toStdString(),
                    selector.toLocal8Bit().constData(),
                    configured.toLocal8Bit().constData());
        }

        bool hasScreenSetting = false;
        for (const QString& key : screenKeys)
            if (!value(legacySection, key).isEmpty())
            {
                hasScreenSetting = true;
                break;
            }
        // A crop-only legacy profile must not remain a selectable Screen
        // profile. If it did, Shift+2 would still replace F2's Scope screen
        // with the inherited 16:9 baseline.
        if (!hasScreenSetting)
            document_->RemoveSection(legacySection.toStdString());
        migrated = true;
    }
    if (migrated)
    {
        dirty_ = true;
        hasPendingMigrations_ = true;
    }
}

void ConfigEditorWindow::migrateSeparatedRendererProfiles(const QStringList& movedScalingProfiles)
{
    if (!configurationLoaded_ || !document_) return;

    // Scaling, Color, and Output used to live together in Rendering.  They
    // are now independent profile families, so moving settings must also
    // remove a source profile which contains nothing except its old selector.
    // Leaving that shell behind is not benign: its shortcut would still select
    // Rendering and replace an unrelated active Rendering baseline.
    struct Transfer
    {
        const char* targetRoot;
        QStringList keys;
    };
    const std::vector<Transfer> transfers = {
        { "vprenderer.output", { QStringLiteral("output_path_profile"),
            QStringLiteral("output_presentation"),
            QStringLiteral("output_range"),
            QStringLiteral("output_transport_gamma"),
            QStringLiteral("output_diagnostics"),
            QStringLiteral("diagnostic_allow_limited_g22"),
            QStringLiteral("diagnostic_allow_full_g22"),
            QStringLiteral("diagnostic_disable_compute"),
            QStringLiteral("diagnostic_force_8bit_sdr_swapchain"),
            QStringLiteral("diagnostic_vp_owned_dxgi_presenter"),
            QStringLiteral("diagnostic_disable_shader_cache") } },
        { "vprenderer.color", { QStringLiteral("target_primaries"),
            QStringLiteral("output_gamma"),
            QStringLiteral("report_bt2020_to_display"),
            QStringLiteral("sdr_adjust_gamma"),
            QStringLiteral("sdr_input_transfer") } }
    };

    bool migrated = false;
    const QString renderingRoot = QStringLiteral("vprenderer");
    const QStringList legacySections = profileSections(renderingRoot);
    for (const QString& renderingSection : legacySections)
    {
        const QString suffix = renderingSection.compare(renderingRoot,
            Qt::CaseInsensitive) == 0 ? QStringLiteral("Default") :
            renderingSection.mid(renderingRoot.size() + 1);
        bool movedSettings = movedScalingProfiles.contains(renderingSection, Qt::CaseInsensitive);
        for (const Transfer& transfer : transfers)
        {
            QStringList configuredKeys;
            for (const QString& key : transfer.keys)
                if (!value(renderingSection, key).isEmpty())
                    configuredKeys.push_back(key);
            if (configuredKeys.isEmpty()) continue;

            const QString targetSection = QString::fromLatin1(transfer.targetRoot) +
                QStringLiteral(".%1").arg(suffix);
            document_->AddSection(targetSection.toStdString());
            for (const QString& key : configuredKeys)
            {
                const QString configured = value(renderingSection, key);
                if (value(targetSection, key).isEmpty())
                    document_->SetKnown(targetSection.toStdString(),
                        key.toStdString().c_str(),
                        configured.toLocal8Bit().constData());
                document_->RemoveKnown(renderingSection.toStdString(),
                    key.toStdString().c_str());
            }
            // A legacy selector selected all of its settings.  Copy it only to
            // a target family that actually received settings from this
            // profile; the old family is pruned below when it owns nothing.
            for (const QString& selector : { QStringLiteral("shortcut"),
                QStringLiteral("cycle_shortcut"), QStringLiteral("when") })
            {
                const QString configured = value(renderingSection, selector);
                if (!configured.isEmpty() && value(targetSection, selector).isEmpty())
                    document_->SetKnown(targetSection.toStdString(),
                        selector.toStdString().c_str(),
                        configured.toLocal8Bit().constData());
            }
            // Before Output had its own family, output_gamma doubled as the
            // transport gamma for a limited RGB experiment. Preserve that
            // legacy meaning before Color takes ownership of output_gamma.
            if (QString::fromLatin1(transfer.targetRoot) ==
                QStringLiteral("vprenderer.output") &&
                value(targetSection, QStringLiteral("output_range")).compare(
                    QStringLiteral("limited"), Qt::CaseInsensitive) == 0 &&
                value(targetSection, QStringLiteral("output_transport_gamma")).isEmpty())
            {
                const QString legacyGamma = value(renderingSection,
                    QStringLiteral("output_gamma")).toLower();
                if (legacyGamma == QStringLiteral("2.2") ||
                    legacyGamma == QStringLiteral("2.4"))
                    document_->SetKnown(targetSection.toStdString(),
                        "output_transport_gamma",
                        legacyGamma.toLocal8Bit().constData());
            }
            movedSettings = true;
            migrated = true;
        }

        if (!movedSettings || renderingSection == legacySections.front()) continue;
        const auto original = savedSnapshot_.find(renderingSection.toStdString());
        const auto& presetKeys = QualityProfileMigration::TonePresetKeys();
        bool hasRenderingSetting = false;
        for (const auto& setting : document_->SectionSettings(renderingSection.toStdString()))
        {
            const auto key = ConfigFile::NormalizeName(setting.first);
            if (key == "shortcut" || key == "cycle_shortcut" || key == "when")
                continue;
            // Preset migration fills missing tone values before moving fields.
            // Generated defaults must not turn a moved-only profile into a
            // Rendering selector. Keep explicit presets and the default profile.
            if (original != savedSnapshot_.end() &&
                std::find(presetKeys.begin(), presetKeys.end(), key) != presetKeys.end())
            {
                const bool originallyOwned = std::any_of(original->second.begin(), original->second.end(),
                    [&](const auto& entry) {
                        const auto originalKey = ConfigFile::NormalizeName(entry.first);
                        return originalKey == key || originalKey == "quality";
                    });
                if (!originallyOwned) continue;
            }
            hasRenderingSetting = true;
            break;
        }
        if (!hasRenderingSetting &&
            document_->RemoveSection(renderingSection.toStdString()))
            migrated = true;
    }
    if (migrated)
    {
        dirty_ = true;
        hasPendingMigrations_ = true;
    }
}

QStringList ConfigEditorWindow::migrateProcessingToScaling()
{
    if (!configurationLoaded_ || !document_) return {};

    // Quality is retired and debanding, dithering and dither depth are Scaling
    // settings now. VP's loader applies the same plan in memory, so the editor
    // shows and saves exactly what VP runs.
    QualityProfileMigration::Sections sections;
    std::vector<std::string> order;
    std::map<std::string, std::string> originalNames;
    for (const auto& section : document_->SectionNames())
    {
        const auto normalized = ConfigFile::NormalizeName(section);
        order.push_back(normalized);
        originalNames[normalized] = section;
        auto& values = sections[normalized];
        for (const auto& setting : document_->SectionSettings(section))
            values[ConfigFile::NormalizeName(setting.first)] = setting.second;
    }
    const auto plan = QualityProfileMigration::Build(sections, order);
    if (plan.Empty()) return {};
    // A Scaling copy keeps its Rendering profile's spelling.
    const std::string scalingPrefix = "vprenderer.scaling.";
    for (const auto& section : plan.newSections)
    {
        std::string destination = section;
        const auto source = originalNames.find("vprenderer." + section.substr(scalingPrefix.size()));
        if (source != originalNames.end())
            destination = scalingPrefix + source->second.substr(std::string("vprenderer.").size());
        document_->AddSection(destination);
        originalNames[ConfigFile::NormalizeName(section)] = destination;
    }
    for (const auto& item : plan.sets)
        document_->SetKnown(originalNames.at(std::get<0>(item)), std::get<1>(item).c_str(),
            std::get<2>(item));
    QStringList movedProfiles;
    for (const auto& item : plan.removals)
    {
        document_->RemoveKnown(originalNames.at(item.first), item.second.c_str(), true);
        if (item.first.rfind("vprenderer.", 0) != 0 ||
            (!QualityProfileMigration::ProcessingKey(item.second) && item.second != "chroma_upscaler"))
            continue;
        const auto suffix = item.first.substr(std::string("vprenderer.").size());
        const auto original = QString::fromLocal8Bit(originalNames.at(item.first).c_str());
        if (originalNames.count(scalingPrefix + suffix) && !movedProfiles.contains(original))
            movedProfiles.push_back(original);
    }
    document_->requiresMigrationBackup = document_->existedAtLoad;
    dirty_ = true;
    hasPendingMigrations_ = true;
    return movedProfiles;
}

void ConfigEditorWindow::loadDiscoveryCache()
{
	if (remoteClient_)
	{
		captureDevices_.clear();
		captureConnections_.clear();
		monitors_.clear();
		filteredRenderers_.clear();
		allRenderers_.clear();
		remoteLuts_.clear();
		ConfigurationRpcClient::Capabilities offered;
		std::string error;
		if (preparedRemoteSwitch_)
			offered = preparedRemoteSwitch_->capabilities;
		else if (!remoteClient_->GetCapabilities(offered, error))
		{
			remoteLoadError_ = QString::fromUtf8(error);
			return;
		}
		const auto strings = [](const std::vector<std::string>& source)
		{
			QStringList result;
			for (const auto& item : source) result.push_back(QString::fromUtf8(item));
			return result;
		};
		captureDevices_ = strings(offered.captureDevices);
		for (const auto& entry : offered.captureConnections)
			captureConnections_.insert(QString::fromUtf8(entry.first),
				strings(entry.second));
		monitors_ = strings(offered.monitors);
		filteredRenderers_ = strings(offered.filteredRenderers);
		allRenderers_ = strings(offered.allRenderers);
		remoteLuts_ = strings(offered.luts);
		return;
	}
	if (preparedLocalSwitch_)
	{
		captureDevices_ = preparedLocalSwitch_->devices;
		captureConnections_ = preparedLocalSwitch_->connections;
		monitors_ = preparedLocalSwitch_->monitors;
		filteredRenderers_ = preparedLocalSwitch_->filteredRenderers;
		allRenderers_ = preparedLocalSwitch_->allRenderers;
		remoteLuts_.clear();
		return;
	}
    // Hardware discovery can enumerate COM registrations and capture/display
    // devices. Do it once before the pages are created; General, Actions, and
    // Shortcuts then share an immutable startup snapshot.
    captureDevices_ = discoverValues("VPDiscoverCaptureDevices");
    for (const QString& captureDevice : captureDevices_)
        captureConnections_.insert(captureDevice,
            discoverCaptureConnections(captureDevice));
    monitors_ = discoverValues("VPDiscoverMonitors");
    filteredRenderers_ = discoverValues("VPDiscoverRenderers", true);
    allRenderers_ = discoverValues("VPDiscoverRenderers", false);
}

void ConfigEditorWindow::migrateLldvInputPolicy()
{
    if (!configurationLoaded_ || !document_) return;

    QStringList sections = profileSections(QStringLiteral("lldv"));
    if (sections.isEmpty()) return;

    const QString section = sections.front();

    bool hasMetadata = false;
    for (const char* key : { "max_cll", "max_fall",
        "mastering_min_luminance", "mastering_max_luminance" })
    {
        if (!document_->Get(section.toStdString().c_str(), key).empty())
        {
            hasMetadata = true;
            break;
        }
    }

    // Explicit LLDV metadata is an unambiguous request to use VP's established
    // LLDV-aware follow modes. Previously Config displayed and saved these
    // values while ordinary FOLLOW_INPUT silently bypassed all four of them.
    const auto normalizedGeneral = [this](const char* key)
    {
        return QString::fromLocal8Bit(document_->Get("general", key).c_str())
            .trimmed().toLower();
    };
    if (hasMetadata && normalizedGeneral("hdr_colorspace") == QStringLiteral("follow_input") &&
        normalizedGeneral("hdr_luminance") == QStringLiteral("follow_input"))
    {
        document_->SetKnown("general", "hdr_colorspace", "FOLLOW_INPUT_LLDV");
        document_->SetKnown("general", "hdr_luminance", "FOLLOW_INPUT_LLDV");
        dirty_ = true;
        hasPendingMigrations_ = true;
    }
}

void ConfigEditorWindow::migrateSharedRefreshRate()
{
    if (!configurationLoaded_ || !document_) return;

    const QString root = QStringLiteral("vprenderer");
    const QString key = QStringLiteral("switch_refresh_rate");
    QString shared = value(QStringLiteral("general"), key);
    bool migrated = false;
    for (const QString& section : profileSections(root))
    {
        const QString configured = value(section, key);
        if (configured.isEmpty()) continue;
        if (shared.isEmpty()) shared = configured;
        document_->RemoveKnown(section.toStdString(), key.toStdString().c_str());
        migrated = true;
    }
    if (migrated && !shared.isEmpty())
    {
        document_->AddSection("general");
        document_->SetKnown("general", key.toStdString().c_str(),
            shared.toLocal8Bit().constData());
        dirty_ = true;
        hasPendingMigrations_ = true;
    }
    if (document_->SectionSettings(root.toStdString()).empty())
        document_->RemoveSection(root.toStdString());
}

void ConfigEditorWindow::migrateRefreshRateSwitchMode()
{
	if (!configurationLoaded_ || !document_) return;
	const QString raw = value(QStringLiteral("general"),
		QStringLiteral("switch_refresh_rate")).trimmed().toLower();
	QString migrated = raw;
	if (raw.isEmpty() || raw == QStringLiteral("true") || raw == QStringLiteral("yes") ||
		raw == QStringLiteral("on") || raw == QStringLiteral("1"))
		migrated = QStringLiteral("fullscreen_only");
	else if (raw == QStringLiteral("false") || raw == QStringLiteral("no") ||
		raw == QStringLiteral("off") || raw == QStringLiteral("0"))
		migrated = QStringLiteral("never");
	if (migrated != raw)
	{
		document_->AddSection("general");
		document_->SetKnown("general", "switch_refresh_rate",
			migrated.toLocal8Bit().constData());
		dirty_ = true;
		hasPendingMigrations_ = true;
	}
}

void ConfigEditorWindow::migrateOutputDisplayProfiles()
{
    if (!configurationLoaded_ || !document_) return;
    auto sections = profileSections(QStringLiteral("output_display"));
    bool changed = false;
    if (sections.isEmpty())
    {
        const std::string section = "output_display.Default";
        if (!document_->AddSection(section)) return;
        document_->SetKnown(section, "mode_policy", "auto");
        document_->SetKnown(section, "restore_previous_mode", "true");
        sections.push_back(QString::fromStdString(section));
        changed = true;
    }
    // Preserve the existing playback target in the first profile; subsequent
    // profiles inherit it until the operator chooses another monitor.
    const auto first = sections.front().toStdString();
    if (value(sections.front(), QStringLiteral("monitor")).isEmpty())
    {
        QString monitor = value(QStringLiteral("general"), QStringLiteral("fullscreen_monitor_name"));
        if (monitor.isEmpty()) monitor = value(QStringLiteral("command_line"), QStringLiteral("fullscreen_monitor_name"));
        document_->SetKnown(first, "monitor", monitor.isEmpty() ? "auto" : monitor.toLocal8Bit().toStdString());
        changed = true;
    }
    for (const auto* legacySection : {"general", "command_line"})
        if (!document_->Get(legacySection, "fullscreen_monitor_name").empty())
        {
            document_->RemoveKnown(legacySection, "fullscreen_monitor_name");
            changed = true;
        }
    if (changed)
    {
        document_->requiresMigrationBackup = document_->existedAtLoad;
        dirty_ = true;
        hasPendingMigrations_ = true;
    }
}

void ConfigEditorWindow::installProfileContextMenu(QListWidget* list,
	const QString& sectionPrefix)
{
	list->setContextMenuPolicy(Qt::CustomContextMenu);
	connect(list, &QListWidget::customContextMenuRequested, this,
		[this, list, sectionPrefix](const QPoint& point)
		{
			QListWidgetItem* item = list->itemAt(point);
			if (!item) return;
			const QString section = item->data(Qt::UserRole).toString();
			if (section.isEmpty()) return;
            const auto* identity = ProfileGroups::ForSection(sectionPrefix.toStdString());
            const QString group = identity ? QString::fromLatin1(identity->name) : QString();
			if (group.isEmpty() ||
				(section.compare(sectionPrefix, Qt::CaseInsensitive) != 0 &&
				 !section.startsWith(sectionPrefix + u'.', Qt::CaseInsensitive)))
				return;
			const QString name = section.compare(sectionPrefix,
				Qt::CaseInsensitive) == 0 ? QStringLiteral("base") :
				section.mid(sectionPrefix.size() + 1);
			const bool standard = group == QStringLiteral("standard_shaders");
			const bool defaultShader = standard && name == QStringLiteral("base");
			const bool enabled = !standard || defaultShader ||
				!item->data(ActiveProfileRole).toBool();
			QMenu menu(list);
			QAction* command = menu.addAction(standard && !defaultShader ?
				(enabled ? QStringLiteral("Enable in VP") :
					QStringLiteral("Disable in VP")) :
				QStringLiteral("Activate in VP"));
			command->setEnabled(!noTarget_ && !manualCommandThread_);
			command->setToolTip(QStringLiteral(
				"Uses the configuration currently saved in VideoProcessor."));
			if (menu.exec(list->viewport()->mapToGlobal(point)) == command)
				runTargetCommand(group, name, enabled, false);
		});
}

void ConfigEditorWindow::installActionContextMenu(QListWidget* list)
{
	list->setContextMenuPolicy(Qt::CustomContextMenu);
	connect(list, &QListWidget::customContextMenuRequested, this,
		[this, list](const QPoint& point)
		{
			QListWidgetItem* item = list->itemAt(point);
			if (!item) return;
			const QString section = item->data(Qt::UserRole).toString();
			if (!section.startsWith(QStringLiteral("actions."),
				Qt::CaseInsensitive)) return;
			QMenu menu(list);
			QAction* command = menu.addAction(QStringLiteral("Run now in VP"));
			command->setToolTip(QStringLiteral(
				"Runs the saved enabled action on the selected VP without its event rule or delay."));
			const QString enabledText = value(section,
				QStringLiteral("enabled")).trimmed().toLower();
			const bool enabled = enabledText != QStringLiteral("false") &&
				enabledText != QStringLiteral("off") &&
				enabledText != QStringLiteral("no") &&
				enabledText != QStringLiteral("0");
			command->setEnabled(!noTarget_ && !manualCommandThread_ &&
				enabled);
			if (menu.exec(list->viewport()->mapToGlobal(point)) == command)
				runTargetCommand({}, section.mid(8), true, true);
		});
}

void ConfigEditorWindow::runTargetCommand(const QString& group,
	const QString& name, bool enabled, bool action)
{
	if (noTarget_ || manualCommandThread_) return;
	const QString host = remoteClient_ ? remoteHost_ : QStringLiteral("127.0.0.1");
	const quint16 port = remoteClient_ ? remotePort_ : 41686;
	const QString instanceId = currentInstanceId_;
	struct Result { bool success = false; std::string error; };
	const auto result = std::make_shared<Result>();
	setStatus(action ? QStringLiteral("Running action in VP…") :
		QStringLiteral("Selecting profile in VP…"));
	manualCommandThread_ = QThread::create([result, host, port,
		group, name, enabled, action]
	{
		ConfigurationRpcClient client(host.toStdString(), port);
		result->success = action ?
			client.RunAction(name.toLocal8Bit().toStdString(), result->error) :
			client.SelectProfile(group.toStdString(),
				name.toLocal8Bit().toStdString(), enabled, result->error);
	});
	manualCommandThread_->setParent(this);
	QThread* worker = manualCommandThread_;
	connect(worker, &QThread::finished, this,
		[this, worker, result, host, port, instanceId, name, action]
		{
			if (manualCommandThread_ == worker) manualCommandThread_ = nullptr;
			worker->deleteLater();
			if ((remoteClient_ ? remoteHost_ : QStringLiteral("127.0.0.1")) != host ||
				(remoteClient_ ? remotePort_ : 41686) != port ||
				currentInstanceId_ != instanceId) return;
			setStatus(result->success ?
				(action ? QStringLiteral("Action %1 queued in VP.") :
					QStringLiteral("Profile %1 selected in VP.")).arg(name) :
				QString::fromStdString(result->error), !result->success);
			if (result->success) refreshActiveProfileIndicators();
		});
	manualCommandThread_->start();
}

void ConfigEditorWindow::refreshActiveProfileIndicators()
{
    // A combo popup has its own transient native window. Avoid unrelated model
    // notifications while the operator is opening or selecting from it.
    if (hasActiveOwnedPopup()) return;
	if (remoteClient_)
	{
		if (activeProfileThread_ || !isVisible() || noTarget_) return;
		const QString host = remoteHost_;
		const quint16 port = remotePort_;
		const QString instanceId = currentInstanceId_;
		struct Result
		{
			ConfigurationRpcProtocol::LiveProfileStatus status;
			bool success = false;
		};
		const auto result = std::make_shared<Result>();
		activeProfileThread_ = QThread::create([result, host, port]
		{
			ConfigurationRpcClient client(host.toStdString(), port);
			std::string error;
			result->success = client.GetActiveProfileStatus(result->status, error);
		});
		activeProfileThread_->setParent(this);
		QThread* worker = activeProfileThread_;
		connect(worker, &QThread::finished, this,
			[this, worker, result, host, port, instanceId]
			{
				if (activeProfileThread_ == worker) activeProfileThread_ = nullptr;
				worker->deleteLater();
				if (!remoteClient_ || noTarget_ || !isVisible()) return;
				if (remoteHost_ != host || remotePort_ != port ||
					currentInstanceId_ != instanceId)
				{
					refreshActiveProfileIndicators();
					return;
				}
				if (hasActiveOwnedPopup()) return;
				const auto& status = result->status;
				const bool available = result->success && status.available;
				QStringList shaders;
				if (available && status.shaderAvailable)
					for (const auto& shader : status.shaders)
						shaders.push_back(QString::fromLocal8Bit(shader.c_str()));
                QStringList profiles;
                if (available)
                    for (const auto& section : status.profiles)
                        profiles.push_back(QString::fromLocal8Bit(section.c_str()));
                applyActiveProfileIndicators(available, profiles, shaders,
                    available && status.shaderAvailable);
			});
		activeProfileThread_->start();
		return;
	}

    // Config can remain in the tray across a VP restart. Its old owner HWND
    // then disappears; read the sole live publisher as a standalone editor
    // until a new VP activation associates this window with its fresh PID.
    const uint32_t expectedProcessId = nativeOwnerIsValid() ?
        ownerProcessId_ : 0;
    ActiveProfileStatus::Snapshot active;
    const bool available = ActiveProfileStatus::Read(expectedProcessId, active) &&
        active.profileCount <= ActiveProfileStatus::MaximumActiveProfiles;
    const QString renderer = available ? QString::fromLocal8Bit(active.renderer) : QString();
    const QString color = available ? QString::fromLocal8Bit(active.color) : QString();
    const QString sourceEotf = available ?
        QString::fromLocal8Bit(active.sourceEotf).trimmed() : QString();
    // The renderer assumes pure gamma 2.4 for captured SDR before applying the
    // configured SDR-transfer policy. For HDR inputs, expose the actual EOTF
    // so an SDR-only setting does not imply it is currently active.
    liveSourceTransfer_ = sourceEotf.compare(QStringLiteral("SDR"),
        Qt::CaseInsensitive) == 0 ? QStringLiteral("2.4 (assumed)") : sourceEotf;
    liveCalibrationAvailable_ = available && active.calibrationStatusAvailable != 0;
    liveCalibrationLutAttached_ = liveCalibrationAvailable_ && active.calibrationLutAttached != 0;
    liveCalibrationHdrSource_ = sourceEotf.startsWith(QStringLiteral("PQ"), Qt::CaseInsensitive) ||
        sourceEotf.compare(QStringLiteral("HLG"), Qt::CaseInsensitive) == 0 ||
        sourceEotf.compare(QStringLiteral("HDR"), Qt::CaseInsensitive) == 0;
    liveCalibrationConfigIdentity_ = available ? active.calibrationConfigIdentity : 0;
    liveCalibrationConfigPath_ = available ? QString::fromLocal8Bit(active.calibrationConfigPath) : QString();
    liveCalibrationRenderer_ = renderer;
    liveCalibrationColor_ = color;
    const bool shaderAvailable = available &&
        ActiveProfileStatus::ShaderSetIsCurrent(active);
    QStringList shaders;
    if (shaderAvailable)
        for (uint32_t index = 0; index < active.shaderCount; ++index)
            shaders.push_back(QString::fromLocal8Bit(active.shaders[index]));
    QStringList profiles;
    if (available && active.profileCount <= ActiveProfileStatus::MaximumActiveProfiles)
        for (uint32_t index = 0; index < active.profileCount; ++index)
            profiles.push_back(QString::fromLocal8Bit(active.profiles[index]));
    applyActiveProfileIndicators(available, profiles, shaders, shaderAvailable);
    refreshRendererAutoStatus();
    refreshCalibrationControls();
    if (auto* label = findChild<QLabel*>(QStringLiteral("config.color_output.live_status")))
        label->setText(available && active.outputSummary[0] ?
            QStringLiteral("Live output — Color / Output: %1\n%2\nApplies to the running renderer, not unsaved edits. Windows/HDMI wire state is not measured here.")
                .arg(color, QString::fromLocal8Bit(active.outputSummary)) :
            QStringLiteral("Live output unavailable. Saved preferences are not proof of the active output contract."));
}

void ConfigEditorWindow::setActiveProfileStatusForTesting(const QString& queue,
    const QString& renderer, const QString& color, const QString& viewport,
    const QStringList& shaders, bool shaderAvailable, const QString& zoom,
    const QString& scaling, const QString& output, const QString& subtitles,
    const QString& outputDisplay, const QString& motion)
{
    applyActiveProfileIndicators(true,
        { queue, renderer, color, viewport, zoom, scaling, output, subtitles, outputDisplay, motion },
        shaders, shaderAvailable);
}

void ConfigEditorWindow::setActiveProfileSectionsForTesting(const QStringList& profiles,
    const QStringList& shaders, bool available, bool shaderAvailable)
{
    applyActiveProfileIndicators(available, profiles, shaders, shaderAvailable);
}

void ConfigEditorWindow::applyActiveProfileIndicators(bool available,
    const QStringList& profiles, const QStringList& shaders, bool shaderAvailable)
{
    activeProfileSnapshotAvailable_ = available;
    for (ProfileListBinding& binding : activeProfileLists_)
    {
        const auto* identity = ProfileGroups::ForSection(binding.sectionPrefix.toStdString());
        const bool shaderList = identity && identity->shader;
        const int activeRow = ProfileListController::UpdateActiveStatus(binding.list,
            shaderList ? available && shaderAvailable : available,
            shaderList ? shaders : profiles);
        // A profile list initially edits its first (default) row. Once the
        // live snapshot arrives, open the active row instead. A later snapshot
        // must never move an operator away from a row they chose to edit.
        if (!shaderList && profileSelectionReady_ &&
            binding.pendingActiveSelection)
        {
            if (binding.editSelectionTouched)
                binding.pendingActiveSelection = false;
            else if (activeRow >= 0)
            {
                selectingActiveProfile_ = true;
                binding.list->setCurrentRow(activeRow);
                selectingActiveProfile_ = false;
                binding.pendingActiveSelection = false;
            }
        }
        ProfileListController::UpdateSelectedStatus(binding.list ? binding.list->currentItem() : nullptr,
            binding.selectedTitle, shaderList ? available && shaderAvailable : available);
    }
    QString viewport, zoom;
    for (const auto& section : profiles)
    {
        if (section == QStringLiteral("vprenderer.viewport") || section.startsWith(QStringLiteral("vprenderer.viewport."), Qt::CaseInsensitive)) viewport = section;
        if (section == QStringLiteral("vprenderer.zoom") || section.startsWith(QStringLiteral("vprenderer.zoom."), Qt::CaseInsensitive)) zoom = section;
    }
    const QString hdrSelection=available ? viewport+QStringLiteral("\n")+zoom : QString();
    if (hdrSelection!=subtitleHdrFallbackSelection_) {
        subtitleHdrFallbackSelection_=hdrSelection;
        if (refreshSubtitleHdrFallback_) refreshSubtitleHdrFallback_();
    }

    // The nits buttons' Rendering profile, refreshed on every snapshot.
    std::vector<std::string> activeSections;
    if (available)
        for (const auto& section : profiles)
            activeSections.push_back(section.toLocal8Bit().toStdString());
    patternRenderingProfile_ = QString::fromLocal8Bit(
        PatternDisplayPeak::ActiveRenderingSection(activeSections).c_str());
    if (refreshPatternDisplayPeak_) refreshPatternDisplayPeak_();
    if (checkPatternChartShowing_) checkPatternChartShowing_();
    // A newly built page reads "Pick a chart"; so does the screen.
    if (available && clearPatternChartOnOpen_) clearPatternChartOnOpen_();
    if (available && readPatternRawOutput_) readPatternRawOutput_();

    refreshRendererAutoStatus();
}

void ConfigEditorWindow::refreshMonitorDiscovery()
{
    if (testMode_ || remoteClient_ || monitorDiscoveryThread_) return;

    // Configuration activation can coincide with a Windows display-topology
    // rebuild. Keep hardware discovery away from the UI thread; every selector
    // continues serving the cache while this refresh is in flight.
    QPointer<ConfigEditorWindow> guarded(this);
    monitorDiscoveryThread_ = QThread::create([guarded]
    {
        const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const QStringList discovered = discoverValues("VPDiscoverMonitors");
        if (SUCCEEDED(initialized)) CoUninitialize();
        if (!guarded) return;
        QMetaObject::invokeMethod(guarded, [guarded, discovered]
        {
            if (guarded) guarded->applyMonitorDiscovery(discovered);
        }, Qt::QueuedConnection);
    });
    monitorDiscoveryThread_->setParent(this);
    QThread* worker = monitorDiscoveryThread_;
    connect(worker, &QThread::finished, this, [this, worker]
    {
        if (monitorDiscoveryThread_ == worker)
            monitorDiscoveryThread_ = nullptr;
        worker->deleteLater();
    });
    worker->start();
}

void ConfigEditorWindow::applyMonitorDiscovery(const QStringList& discovered)
{
    monitors_ = discovered;
    if (!monitorChoice_) return;

    QString selected = monitorChoice_->currentData().toString();
    if (monitorChoice_->isEditable())
    {
        const int current = monitorChoice_->currentIndex();
        if (current < 0 || monitorChoice_->currentText() !=
            monitorChoice_->itemText(current))
            selected = monitorChoice_->currentText().trimmed();
    }
    if (selected.isEmpty()) selected = QStringLiteral("auto");

    const QSignalBlocker blocker(monitorChoice_);
    monitorChoice_->clear();
    monitorChoice_->addItem(QStringLiteral("Windows primary monitor"), QStringLiteral("auto"));
    for (const QString& monitor : monitors_)
        monitorChoice_->addItem(monitor, monitor);

    int index = monitorChoice_->findData(selected, Qt::UserRole,
        Qt::MatchFixedString);
    if (!selected.isEmpty() && index < 0)
    {
        // A projector or secondary display can be offline while Config is
        // open. Keep the configured/typed target intact and editable; active
        // discovery is advisory, not validation.
        monitorChoice_->addItem(selected, selected);
        index = monitorChoice_->count() - 1;
    }
    monitorChoice_->setCurrentIndex(index >= 0 ? index : 0);
    if (monitorChoice_->isEditable())
        monitorChoice_->setEditText(monitorChoice_->itemText(
            monitorChoice_->currentIndex()));
    if (auto* refresh = findChild<QPushButton*>(QStringLiteral("config.output_display.refresh_availability")))
        QTimer::singleShot(0, refresh, &QPushButton::click);
}

QString ConfigEditorWindow::value(const QString& section, const QString& key, const QString& fallback) const
{
    if (!configurationLoaded_ || !document_) return fallback;
    const std::string result = document_->Get(section.toStdString().c_str(), key.toStdString().c_str());
    if (result.empty()) return fallback;
    // User-defined state labels are saved as UTF-8 by the State editor.
    if (key == QStringLiteral("label") && section.startsWith(QStringLiteral("state."), Qt::CaseInsensitive))
        return QString::fromStdString(result);
    return QString::fromLocal8Bit(result.c_str());
}

bool ConfigEditorWindow::remembersSelection(const QString& group) const
{
    const QString inherited = value("profile_groups." + group, "persist_profile_selection",
        value("general", "persist_profile_selection", "true"));
    return configuredBooleanValue(value("profile_persistence", group, inherited), true);
}

QStringList ConfigEditorWindow::profileSections(const QString& root) const
{
    QStringList result;
    if (!configurationLoaded_ || !document_) return result;
    const QString prefix = root + u'.';
    for (const std::string& raw : document_->SectionNamesWithPrefix(root.toStdString()))
    {
        const QString section = QString::fromLocal8Bit(raw.c_str());
        if (section.compare(root, Qt::CaseInsensitive) == 0 ||
            (section.startsWith(prefix, Qt::CaseInsensitive) && !section.mid(prefix.size()).contains(u'.')))
        {
            const QString suffix = section.mid(prefix.size()).toLower();
            if (root.compare(QStringLiteral("vprenderer"), Qt::CaseInsensitive) == 0 &&
                RendererProfileConfig::IsRendererChildRoot(suffix.toStdString()))
                continue;
            result.push_back(section);
        }
    }
    return result;
}

QString ConfigEditorWindow::inheritedSharedInputLabel(const QString& key) const
{
    // The General control is authoritative for the effective display value.
    // This also covers choices whose stored value is empty, such as Container
    // color space's "Follow input" policy.
    if (QComboBox* general = findChild<QComboBox*>(
        controlName(QStringLiteral("general"), key)))
    {
        const QString selected = general->currentData().toString();
        return selected.isEmpty() ? general->currentText() :
            friendlyChoiceLabel(selected);
    }

    const QString configured = value(QStringLiteral("general"), key);
    if (!configured.isEmpty()) return friendlyChoiceLabel(configured);
    if (key == QStringLiteral("container_colorspace"))
        return QStringLiteral("Follow input");
    if (key == QStringLiteral("video_conversion"))
        return QStringLiteral("Disabled");
    if (key == QStringLiteral("hdr_colorspace") ||
        key == QStringLiteral("hdr_luminance"))
        return QStringLiteral("Follow input");
    return {};
}

void ConfigEditorWindow::refreshInheritedSharedInputChoices(const QString& key)
{
    if (!isSharedInputSetting(key)) return;

    const QString inheritedLabel = inheritedSharedInputLabel(key);
    const QString text = inheritedLabel.isEmpty() ?
        QStringLiteral("Inherited / not set") :
        QStringLiteral("Inherited: %1").arg(inheritedLabel);
    const QString tooltip = inheritedLabel.isEmpty() ?
        QStringLiteral("No General value is currently set. Selecting a value creates a renderer override.") :
        QStringLiteral("Inherited from General: %1. Selecting a value creates a renderer override.")
            .arg(inheritedLabel);
    for (const QString& section : { QStringLiteral("directshow"),
        QStringLiteral("vprenderer.input_processing") })
    {
        QComboBox* combo = findChild<QComboBox*>(controlName(section, key));
        if (!combo) continue;
        const QSignalBlocker blocker(combo);
        combo->setItemText(0, text);
        if (combo->currentData().toString().trimmed().isEmpty())
        {
            combo->setToolTip(tooltip);
            combo->setProperty("inherited", true);
        }
    }
    refreshRendererAutoStatus();
}

void ConfigEditorWindow::setCalibrationStatusForTesting(bool available, bool attached,
    quint64 configIdentity, const QString& configPath,
    const QString& renderer, const QString& color, bool hdrSource)
{
    liveCalibrationAvailable_ = available;
    liveCalibrationLutAttached_ = attached;
    liveCalibrationConfigIdentity_ = configIdentity;
    liveCalibrationConfigPath_ = configPath;
    liveCalibrationRenderer_ = renderer;
    liveCalibrationColor_ = color;
    liveCalibrationHdrSource_ = hdrSource;
    refreshCalibrationControls();
}

void ConfigEditorWindow::refreshCalibrationControls()
{
    refreshLimitedTransportControls();
    auto* displayGamma = findChild<QComboBox*>(QStringLiteral("config.vprenderer.color.output_gamma"));
    auto* sourceGamma = findChild<QComboBox*>(QStringLiteral("config.vprenderer.color.sdr_input_transfer"));
    auto* conversion = findChild<QCheckBox*>(QStringLiteral("config.vprenderer.color.sdr_adjust_gamma"));
    auto* inherit = findChild<QPushButton*>(QStringLiteral("config.vprenderer.color.sdr_adjust_gamma.inherit"));
    auto* hdrGamma = findChild<QComboBox*>(QStringLiteral("config.vprenderer.color.hdr_tone_map_target_gamma"));
    const auto* enabled = findChild<QCheckBox*>(QStringLiteral("config.vprenderer.color.calibration_lut_enabled"));
    const bool lutConfigured = enabled && enabled->isChecked();
    if (auto* method = findChild<QRadioButton*>(QStringLiteral("config.vprenderer.color.calibration_method.vp")))
        method->setChecked(!lutConfigured);
    if (auto* method = findChild<QRadioButton*>(QStringLiteral("config.vprenderer.color.calibration_method.lut")))
        method->setChecked(lutConfigured);
    auto* fallback = findChild<QPushButton*>(QStringLiteral("config.vprenderer.color.edit_fallback"));
    const QString editedProfile = displayGamma ? displayGamma->property("profileSection").toString() : QString();
    if (fallback && (fallback->property("editedProfile").toString() != editedProfile || !lutConfigured))
    {
        const QSignalBlocker blocker(fallback);
        fallback->setChecked(false);
        fallback->setProperty("editedProfile", editedProfile);
    }
    const bool showFallback = lutConfigured && fallback && fallback->isChecked();
    if (fallback) fallback->setText(showFallback ? QStringLiteral("Hide fallback settings") : QStringLiteral("Edit fallback settings"));
    const auto* gamut = findChild<QComboBox*>(QStringLiteral("config.vprenderer.color.target_primaries"));
    QString selectedGamut = gamut ? gamut->currentData().toString() : QString();
    if (gamut && selectedGamut.isEmpty()) selectedGamut = gamut->property("effectiveValue").toString();
    const QString slot = selectedGamut.compare(QStringLiteral("BT2020"), Qt::CaseInsensitive) == 0 ?
        QStringLiteral("calibration_lut_bt2020") :
        selectedGamut.compare(QStringLiteral("P3_D65"), Qt::CaseInsensitive) == 0 ?
        QStringLiteral("calibration_lut_p3_d65") : QStringLiteral("calibration_lut_bt709");
    for (QWidget* control : findChildren<QWidget*>())
    {
        const bool displayRow = control->property("displayOnlyRow").toBool();
        if (!control->property("lutOnlyRow").toBool() && !displayRow) continue;
        auto* layout = qobject_cast<QFormLayout*>(control->property("calibrationForm").value<QObject*>());
        const QString key = control->property("lutConfigKey").toString();
        if (layout) {
            const bool visible = displayRow ? (!lutConfigured || showFallback) :
                lutConfigured && (key.isEmpty() || key == slot);
            QWidget* rowControl = control;
            int row = -1;
            QFormLayout::ItemRole role = QFormLayout::FieldRole;
            while (rowControl && row < 0) {
                layout->getWidgetPosition(rowControl, &row, &role);
                if (row < 0) rowControl = rowControl->parentWidget();
            }
            if (rowControl) layout->setRowVisible(rowControl, visible);
            if (rowControl != control) control->setVisible(visible);
        }
    }

    if (enabled)
        for (const QString& key : { QStringLiteral("calibration_lut_bt709"), QStringLiteral("calibration_lut_p3_d65"),
            QStringLiteral("calibration_lut_bt2020"), QStringLiteral("calibration_lut.open_folder") })
            if (auto* control = findChild<QWidget*>(controlName(QStringLiteral("vprenderer.color"), key)))
                control->setEnabled(lutConfigured);
    if (!displayGamma || !conversion || !hdrGamma || !document_) return;
    const auto normalizedPath = [](const QString& path)
    {
        const QFileInfo info(path);
        const QString canonical = info.canonicalFilePath();
        return QDir::cleanPath(QDir::fromNativeSeparators(
            canonical.isEmpty() ? info.absoluteFilePath() : canonical));
    };
    const QString colorSection = displayGamma->property("profileSection").toString();
    // The editor may be standalone, on another file, on another calibration profile,
    // or editing values the renderer has not applied yet. Only confirmed
    // runtime evidence may disable the physical-display fallback controls.
    // LUT preparation controls follow the edited profile's enablement instead.
    const bool matchesLive = liveCalibrationAvailable_ &&
        !liveCalibrationConfigPath_.isEmpty() && !colorSection.isEmpty() &&
        normalizedPath(configPath_).compare(normalizedPath(liveCalibrationConfigPath_), Qt::CaseInsensitive) == 0 &&
        colorSection.compare(liveCalibrationColor_, Qt::CaseInsensitive) == 0 &&
        liveCalibrationConfigIdentity_ != 0 &&
        ConfigurationIdentity::FromText(document_->Serialize()) == liveCalibrationConfigIdentity_;
    const bool usableLut = matchesLive && liveCalibrationLutAttached_;
    // These are editable profile settings, including fallback settings, not live-state switches.
    displayGamma->setEnabled(true);
    conversion->setEnabled(true);
    if (sourceGamma) sourceGamma->setEnabled(true);
    if (inherit)
        inherit->setEnabled(!value(colorSection, QStringLiteral("sdr_adjust_gamma")).isEmpty());
    // Allow preparing HDR settings while viewing SDR or editing offline.
    hdrGamma->setEnabled(lutConfigured);
    const auto effectiveChoice = [](const QComboBox* combo)
    {
        if (!combo) return QString();
        const QString selected = combo->currentData().toString();
        return (selected.isEmpty() ? combo->property("effectiveValue").toString() : selected).toLower();
    };
    if (auto* label = findChild<QLabel*>(QStringLiteral("config.vprenderer.color.target_primaries.label")))
    {
        const QString text = lutConfigured ? QStringLiteral("LUT input gamut") : QStringLiteral("Display calibrated gamut");
        label->setText(text);
        if (auto* control = findChild<QComboBox*>(QStringLiteral("config.vprenderer.color.target_primaries")))
            control->setAccessibleName(text);
    }
    if (auto* label = findChild<QLabel*>(QStringLiteral("config.vprenderer.color.output_gamma.label")))
        label->setText(lutConfigured ? QStringLiteral("Fallback display gamma") : QStringLiteral("Display calibrated gamma"));
    if (auto* response = findChild<QComboBox*>(QStringLiteral("config.vprenderer.color.sdr_response")))
    {
        const QSignalBlocker blocker(response);
        response->clear();
        response->addItem(QStringLiteral("No gamma adjustment"), QStringLiteral("passthrough"));
        for (const QString& gamma : { QStringLiteral("srgb"),
            QStringLiteral("1.8"), QStringLiteral("2.0"), QStringLiteral("2.2"),
            QStringLiteral("2.4"), QStringLiteral("2.6"), QStringLiteral("2.8") })
            response->addItem(friendlyChoiceLabel(gamma), gamma);
        const QString mode = conversion->property("effectiveValue").toString().toLower();
        const QString gamma = effectiveChoice(sourceGamma);
        QString selected = mode == QStringLiteral("passthrough") ? mode : gamma;
        if (response->findData(selected) < 0) selected = QStringLiteral("2.4");
        const QStringList profiles = profileSections(QStringLiteral("vprenderer.color"));
        if (!profiles.isEmpty() && colorSection != profiles.front())
            response->addItem(QStringLiteral("Use profile default"), QStringLiteral("__inherit"));
        response->setCurrentIndex(response->findData(selected));
        const QString label = lutConfigured ? QStringLiteral("Fallback desired SDR gamma") : QStringLiteral("Desired SDR gamma");
        response->setAccessibleName(label);
        if (auto* fieldLabel = findChild<QLabel*>(QStringLiteral("config.vprenderer.color.sdr_response.label")))
            fieldLabel->setText(label);
        response->setToolTip(QStringLiteral("SDR only. Select the viewing response VP should produce on your calibrated display. No gamma adjustment preserves the transfer without disabling gamut mapping, scaling or range conversion."));

    }
    if (sourceGamma)
    {
        const QString label = lutConfigured ? QStringLiteral("SDR reference gamma") :
            QStringLiteral("Desired SDR gamma");
        sourceGamma->setAccessibleName(label);
        if (auto* fieldLabel = findChild<QLabel*>(QStringLiteral("config.vprenderer.color.sdr_input_transfer.label")))
            fieldLabel->setText(label);
        const QString help = QStringLiteral("Assumed SDR reference response for decoding before linear-light processing. "
            "Default: pure gamma 2.4; this is not detected mastering metadata. "
            "SDR LUT input gamma separately chooses the encoding delivered to the LUT. HDR settings do not change this reference.");
        sourceGamma->setToolTip(help);
        if (auto* hint = findChild<QLabel*>(QStringLiteral("config.vprenderer.color.sdr_input_transfer.help")))
            hint->setText(help);
    }
    if (auto* status = findChild<QLabel*>(QStringLiteral("config.vprenderer.color.output_gamma.status")))
    {
        QString text = lutConfigured ? QStringLiteral("Used if no usable LUT is attached. Editing these settings does not disable the LUT.") :
            QStringLiteral("Enter the response your display is calibrated to.");
        status->setText(text);
    }
    if (auto* status = findChild<QLabel*>(QStringLiteral("config.vprenderer.color.lut_attachment_status")))
    {
        const QString fallbackGamma = effectiveChoice(displayGamma);
        QString text = !matchesLive ? QStringLiteral("Live LUT status unavailable for these settings.") :
            usableLut ? QStringLiteral("Attached - calibration LUT active.") :
            QStringLiteral("Not attached - using display gamma %1.").arg(fallbackGamma);
        if (!matchesLive) text += QStringLiteral(" Fallback display gamma: %1.").arg(fallbackGamma);
        status->setText(text);
        status->setToolTip(QStringLiteral("Attachment is confirmed only for the matching applied configuration. A last-known-good LUT can remain attached when a replacement is rejected; attachment does not prove that an edited file is active."));
    }
    if (auto* status = findChild<QLabel*>(QStringLiteral("config.vprenderer.color.hdr_tone_map_target_gamma.status")))
    {
        QString text = QStringLiteral("HDR only: match the encoding expected by the LUT. SDR uses its separate LUT input gamma.");
        status->setText(text);
        hdrGamma->setToolTip(text + QStringLiteral(" Without a usable LUT, the saved display gamma is used instead."));
        if (auto* layout = qobject_cast<QFormLayout*>(status->property("calibrationForm").value<QObject*>()))
            layout->setRowVisible(status, false);
    }

}

void ConfigEditorWindow::refreshRendererAutoStatus()
{
    // Quality is retired: every Auto below is the old High preset.
    const auto isAuto = [](QWidget* control)
    {
        if (const auto* combo = qobject_cast<QComboBox*>(control))
        {
            const QString selected = combo->currentData().toString();
            return (selected.isEmpty() ? combo->property("effectiveValue").toString() : selected).trimmed().compare(
                QStringLiteral("auto"), Qt::CaseInsensitive) == 0;
        }
        if (const auto* edit = qobject_cast<QLineEdit*>(control))
            return edit->text().trimmed().compare(QStringLiteral("auto"),
                Qt::CaseInsensitive) == 0;
        return false;
    };
    for (const RendererAutoStatusBinding& binding : rendererAutoStatusBindings_)
    {
        if (!binding.label || !binding.control) continue;
        if (!isAuto(binding.control))
        {
            binding.label->clear();
            binding.label->setVisible(false);
            continue;
        }

        QString text;
        if (binding.key == QStringLiteral("sdr_black_nits"))
        {
            text = QStringLiteral("0 nits (0.000001 nit internally)");
        }
		else if (binding.key == QStringLiteral("output_gamma"))
		{
			text = QStringLiteral("Follows accepted transport; see live output");
		}
        else if (binding.key == QStringLiteral("sdr_adjust_gamma"))
            // This selector controls the conversion policy, rather than
            // declaring the input transfer. Do not echo the live input EOTF
            // here: that belongs only to sdr_input_transfer below.
            text = QStringLiteral("Conditional SDR-to-sRGB policy");
        else if (binding.key == QStringLiteral("sdr_input_transfer"))
            text = liveSourceTransfer_.isEmpty() ?
                QStringLiteral("Source unavailable") : liveSourceTransfer_;
        else if (binding.key == QStringLiteral("tone_mapping"))
            text = QStringLiteral("Spline");
        else if (binding.key == QStringLiteral("gamut_mapping"))
            text = QStringLiteral("Perceptual");
        else if (binding.key == QStringLiteral("peak_detection"))
        {
            text = QStringLiteral("High quality");
        }
        else if (binding.key == QStringLiteral("contrast_recovery"))
        {
            text = QStringLiteral("0.30");
        }
        else if (binding.key == QStringLiteral("upscaler"))
        {
            text = QStringLiteral("EWA Lanczos sharp");
        }
        else if (binding.key == QStringLiteral("downscaler"))
        {
            text = QStringLiteral("Hermite");
        }
        else if (binding.key == QStringLiteral("deband_strength"))
        {
            text = QStringLiteral("Standard");
        }
        else if (binding.key == QStringLiteral("sigmoid"))
        {
            text = QStringLiteral("On");
        }
        else if (binding.key == QStringLiteral("dithering"))
        {
            text = QStringLiteral("Blue noise");
        }
        else if (binding.key == QStringLiteral("display_bit_depth"))
            text = QStringLiteral("Output format");
		else if (binding.sectionPrefix == QStringLiteral("vprenderer.color") &&
            binding.key == QStringLiteral("output_presentation"))
        {
            text = QStringLiteral("Flip");
        }
        else if (binding.sectionPrefix == QStringLiteral("vprenderer.color") &&
            binding.key == QStringLiteral("output_range"))
        {
            text = QStringLiteral("Full RGB");
        }
        else if (binding.sectionPrefix == QStringLiteral("vprenderer.color") &&
            binding.key == QStringLiteral("output_transport_gamma"))
        {
            const auto* range = findChild<QComboBox*>(
                QStringLiteral("config.vprenderer.color.output_range"));
            text = effectiveChoiceValue(range) == QStringLiteral("limited") ?
                QStringLiteral("2.4") : QStringLiteral("Not used");
        }
        if (text.isEmpty())
        {
            binding.label->clear();
            binding.label->setVisible(false);
            continue;
        }
        binding.label->setText(QStringLiteral("Resolved: %1").arg(text));
        binding.label->setVisible(true);
    }
    // Scaling / Quality: grey marks a setting at Auto or not set, in every
    // profile, as on Tone Mapping (his grey marks only inherited ones).
    // This runs after his change handler and after a profile loads.
    QList<QComboBox*> scalingChoices;
    for (const RendererAutoStatusBinding& binding : rendererAutoStatusBindings_)
        if (binding.sectionPrefix == QStringLiteral("vprenderer.scaling"))
            if (auto* combo = qobject_cast<QComboBox*>(binding.control))
                scalingChoices << combo;
    for (QComboBox* combo : scalingChoices)
    {
        const QString selected = combo->currentData().toString().trimmed();
        const bool grey = selected.isEmpty() ||
            selected.compare(QStringLiteral("auto"), Qt::CaseInsensitive) == 0;
        if (combo->property("inherited").toBool() == grey) continue;
        combo->setProperty("inherited", grey);
        combo->style()->unpolish(combo);
        combo->style()->polish(combo);
    }
}

QLineEdit* ConfigEditorWindow::bindTextField(const QString& section, const QString& key, const QString& fallback)
{
    auto* edit = new QLineEdit(value(section, key, fallback));
    edit->setObjectName(controlName(section, key));
    edit->setAccessibleName(accessibleSettingName(key));
    connect(edit, &QLineEdit::textChanged, this, [this, section, key](const QString& text)
    {
        if (!document_) return;
        const std::string sectionText = section.toStdString();
        const std::string keyText = key.toStdString();
        if (text.trimmed().isEmpty()) document_->RemoveKnown(sectionText, keyText.c_str());
        else document_->SetKnown(sectionText, keyText.c_str(), text.toLocal8Bit().constData());
        markDirty();
    });
    return edit;
}

QComboBox* ConfigEditorWindow::bindChoiceField(const QString& section, const QString& key,
    const QStringList& values, const QStringList& labels, bool editable)
{
    auto* combo = new QComboBox;
    combo->setObjectName(controlName(section, key));
    combo->setAccessibleName(accessibleSettingName(key));
    combo->setEditable(editable);
    combo->setInsertPolicy(QComboBox::NoInsert);
    combo->view()->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    combo->view()->setStyleSheet(QStringLiteral(R"(
        QAbstractItemView {
            color: #e7f0f8;
            background: #111e2b;
            border: 1px solid #3a5871;
            outline: 0;
            padding: 6px;
            selection-background-color: #173c59;
            selection-color: #f4fbff;
        }
        QAbstractItemView::item {
            min-height: 28px;
            padding: 5px 10px;
            border-radius: 4px;
        }
        QAbstractItemView::item:hover { background: #173047; }
        QAbstractItemView::item:selected { background: #173c59; color: #f4fbff; }
    )"));
    for (int index = 0; index < values.size(); ++index)
    {
        QString display = index < labels.size() ? labels[index] : friendlyChoiceLabel(values[index]);
        combo->addItem(display, values[index]);
    }

    QString fallback;
    const bool backendInputSetting =
        (section.compare(QStringLiteral("directshow"), Qt::CaseInsensitive) == 0 ||
         section.compare(QStringLiteral("vprenderer.input_processing"), Qt::CaseInsensitive) == 0) &&
        isSharedInputSetting(key);
    if (backendInputSetting ||
        section.compare(QStringLiteral("directshow"), Qt::CaseInsensitive) == 0)
        fallback = value(QStringLiteral("general"), key);
    const QString raw = value(section, key);
    const bool inherited = backendInputSetting && raw.isEmpty();
    const QString configuredValue = inherited ? fallback : value(section, key, fallback);
    const QString subtitleSectionPrefix = QStringLiteral("vprenderer.subtitles");
    const bool subtitleScriptField = key.compare(QStringLiteral("subtitle_script_hint"), Qt::CaseInsensitive) == 0 &&
        (section.compare(subtitleSectionPrefix, Qt::CaseInsensitive) == 0 ||
            section.startsWith(subtitleSectionPrefix + QStringLiteral("."), Qt::CaseInsensitive));
    const bool disabledGeneralConversion = section == QStringLiteral("general") &&
        key == QStringLiteral("video_conversion") && configuredValue.compare(QStringLiteral("NONE"), Qt::CaseInsensitive) == 0;
    const QString configured = disabledGeneralConversion ? QString() : subtitleScriptField &&
        configuredValue.compare(QStringLiteral("general"), Qt::CaseInsensitive) == 0
        ? QStringLiteral("latin") : configuredValue;
    if (inherited)
    {
        const QString inheritedLabel = inheritedSharedInputLabel(key);
        combo->setItemText(0, inheritedLabel.isEmpty() ?
            QStringLiteral("Inherited / not set") :
            QStringLiteral("Inherited: %1").arg(inheritedLabel));
        combo->setProperty("inherited", true);
        combo->setToolTip(inheritedLabel.isEmpty() ?
            QStringLiteral("No General value is currently set. Selecting a value creates a renderer override.") :
            QStringLiteral("Inherited from General: %1. Selecting a value creates a renderer override.")
                .arg(inheritedLabel));
        combo->setCurrentIndex(0);
    }
    else if (!configured.isEmpty())
    {
        int index = combo->findData(configured, Qt::UserRole, Qt::MatchFixedString);
        if (index < 0)
            for (int candidate = 0; candidate < combo->count(); ++candidate)
                if (combo->itemData(candidate).toString().compare(
                    configured, Qt::CaseInsensitive) == 0)
                {
                    index = candidate;
                    break;
                }
        bool customValue = false;
        if (index < 0)
        {
            const QString display = friendlyChoiceLabel(configured);
            combo->addItem(display, configured);
            index = combo->count() - 1;
            customValue = true;
        }
        combo->setCurrentIndex(index);
        if (editable && customValue) combo->setEditText(friendlyChoiceLabel(configured));
    }
    else if (combo->count() > 0)
        combo->setCurrentIndex(0);

    // Keep the inherit command meaningful even while a renderer override is
    // selected: users can see the value they will get before choosing it.
    if (backendInputSetting)
    {
        const QString inheritedLabel = inheritedSharedInputLabel(key);
        combo->setItemText(0, inheritedLabel.isEmpty() ?
            QStringLiteral("Inherited / not set") :
            QStringLiteral("Inherited: %1").arg(inheritedLabel));
    }

    auto save = [this, section, key](const QString& selected)
    {
        if (!document_) return;
        QString normalized = selected;
        if (section.compare(QStringLiteral("general"), Qt::CaseInsensitive) == 0 &&
            key.compare(QStringLiteral("renderer"), Qt::CaseInsensitive) == 0 &&
            (normalized.compare(QStringLiteral("VideoProcessor Renderer (Alpha)"), Qt::CaseInsensitive) == 0 ||
             normalized.compare(QStringLiteral("VP Renderer (Beta)"), Qt::CaseInsensitive) == 0 ||
             normalized.compare(QStringLiteral("VP Renderer (Legacy)"), Qt::CaseInsensitive) == 0 ||
             normalized.compare(QStringLiteral("libplacebo"), Qt::CaseInsensitive) == 0))
            normalized = QStringLiteral("VP Renderer");
        const std::string sectionText = section.toStdString();
        const std::string keyText = key.toStdString();
        if (section.compare(QStringLiteral("directshow"), Qt::CaseInsensitive) == 0 &&
            !isSharedInputSetting(key))
            document_->RemoveKnown("general", keyText.c_str());
        if (normalized.trimmed().isEmpty()) document_->RemoveKnown(sectionText, keyText.c_str());
        else if (!document_->SetKnown(sectionText, keyText.c_str(),
            normalized.toLocal8Bit().constData()))
        {
            document_->AddSection(sectionText);
            document_->SetKnown(sectionText, keyText.c_str(),
                normalized.toLocal8Bit().constData());
        }
        markDirty();
        if (section.compare(QStringLiteral("general"), Qt::CaseInsensitive) == 0)
            refreshInheritedSharedInputChoices(key);
    };
    if (editable)
    {
        connect(combo, qOverload<int>(&QComboBox::activated), this, [combo, save](int index)
        {
            if (index >= 0) save(combo->itemData(index).toString());
        });
        connect(combo->lineEdit(), &QLineEdit::textChanged, this,
            [combo, save](const QString& text)
        {
            const int index = combo->findText(text, Qt::MatchFixedString);
            save(index >= 0 ? combo->itemData(index).toString() : text);
        });
    }
    else
        connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [combo, save, backendInputSetting](int index)
        {
            if (index < 0) return;
            const bool inherited = backendInputSetting &&
                combo->itemData(index).toString().trimmed().isEmpty();
            combo->setProperty("inherited", inherited);
            combo->style()->unpolish(combo);
            combo->style()->polish(combo);
            save(combo->itemData(index).toString());
        });
    return combo;
}

QCheckBox* ConfigEditorWindow::bindCheckField(const QString& label, const QString& section,
    const QString& key, bool defaultValue)
{
    auto* check = configuredCheck(label, value(section, key), defaultValue);
    check->setObjectName(controlName(section, key));
    check->setEnabled(true);
    connect(check, &QCheckBox::toggled, this, [this, section, key](bool checked)
    {
        if (!document_) return;
        document_->SetKnown(section.toStdString(), key.toStdString().c_str(), checked ? "true" : "false");
        markDirty();
    });
    return check;
}

void ConfigEditorWindow::markDirty()
{
    if (QObject* edited = sender(); edited &&
        edited->objectName().startsWith(QStringLiteral("config.")))
        editOrder_[edited->objectName()] = ++editSerial_;
    dirty_ = document_ &&
        captureDocumentSnapshot(*document_) != savedSnapshot_;
    updateEffectSummary();
    updateValidationState();
    refreshCalibrationControls();
}

void ConfigEditorWindow::prepareRendererPopup()
{
    if (!rendererChoice_) return;
    auto* list = qobject_cast<QListView*>(rendererChoice_->view());
    if (!list) return;

    // QComboBox otherwise defers polishing and item geometry until the first
    // popup open. Renderer discovery is already cached; prepare the cached
    // view now so the user's first click has no one-time layout penalty.
    list->setUniformItemSizes(true);
    rendererChoice_->ensurePolished();
    list->ensurePolished();
    list->viewport()->ensurePolished();
    list->doItemsLayout();
    if (rendererChoice_->count() > 0)
    {
        list->sizeHintForRow(0);
        list->sizeHintForColumn(rendererChoice_->modelColumn());
        list->visualRect(rendererChoice_->model()->index(
            qMax(0, rendererChoice_->currentIndex()),
            rendererChoice_->modelColumn(), rendererChoice_->rootModelIndex()));
    }
    list->window()->ensurePolished();
}

void ConfigEditorWindow::updateEffectSummary()
{
    if (!effectSummary_) return;
    if (!configurationLoaded_ || !document_)
    {
        effectSummary_->setText(QStringLiteral("Configuration unavailable"));
        return;
    }
    if (!dirty_)
    {
        effectSummary_->setText(QStringLiteral("No pending changes"));
        return;
    }
    const DocumentSnapshot currentSnapshot = captureDocumentSnapshot(*document_);
    const std::vector<ConfigurationApplyPolicy::Change> changed = changedDocumentValues(
        savedSnapshot_, currentSnapshot);
    const auto action = ConfigurationApplyPolicy::ClassifyChanges(changed,
        snapshotUsesDirectShowRenderer(savedSnapshot_));
    QStringList sections;
    for (const ConfigurationApplyPolicy::Change& change : changed)
    {
        const QString category = effectCategory(change.section);
        if (!sections.contains(category)) sections.push_back(category);
    }
    effectSummary_->setText(QString::fromLatin1(
        ConfigurationApplyPolicy::ActionLabel(action)) +
        QStringLiteral(": ") + sections.join(QStringLiteral(", ")));
}

bool ConfigEditorWindow::validateCandidate(std::wstring& error,
    bool allowActionDrafts) const
{
    QStringList fields;
    const QStringList errors = validationErrors(fields, allowActionDrafts);
    if (errors.isEmpty()) return true;
    error = errors.front().toStdWString();
    return false;
}

QStringList ConfigEditorWindow::validationErrors(QStringList& fields,
    bool allowActionDrafts, bool includeCoreValidation) const
{
    QStringList errors;
    fields.clear();
    if (!configurationLoaded_ || !document_)
    {
        errors.push_back(QStringLiteral("The configuration was not loaded."));
        fields.push_back(QString());
        return errors;
    }
    ConfigEditorCore::ConfigDocument validationDocument = *document_;
    std::wstring coreError;
    bool coreValid = !includeCoreValidation;
    if (includeCoreValidation && allowActionDrafts)
    {
        const int maximumDrafts = static_cast<int>(
            validationDocument.SectionNamesWithPrefix("actions").size());
        for (int attempt = 0; attempt <= maximumDrafts; ++attempt)
        {
            if (ConfigEditorCore::ValidateCandidate(validationDocument, coreError))
            {
                coreValid = true;
                break;
            }
            const QString message = QString::fromStdWString(coreError);
            const QRegularExpression actionError(
                QStringLiteral("^\\[(actions\\.[^\\]]+)\\] (?!enabled(?: |$))"));
            const QRegularExpressionMatch match = actionError.match(message);
            if (!match.hasMatch()) break;
            const std::string section = match.captured(1).toStdString();
            if (!configuredBooleanValue(QString::fromLocal8Bit(
                validationDocument.Get(section.c_str(), "enabled").c_str()), true))
                break;
            validationDocument.SetKnown(section, "enabled", "false");
        }
        if (!coreValid)
            coreValid = ConfigEditorCore::ValidateCandidate(
                validationDocument, coreError);
    }
    else if (includeCoreValidation)
        coreValid = ConfigEditorCore::ValidateCandidate(
            validationDocument, coreError);

    if (includeCoreValidation && !coreValid)
    {
        const QString message = QString::fromStdWString(coreError);
        errors.push_back(message);
        const QRegularExpression sectionError(
            QStringLiteral("^\\[([^\\]]+)\\]"));
        const QRegularExpressionMatch sectionMatch = sectionError.match(message);
        const QRegularExpression quotedKey(
            QStringLiteral("\\bkey ['\"]([A-Za-z0-9_.-]+)['\"]"));
        const QRegularExpressionMatch quotedMatch = quotedKey.match(message);
        const QRegularExpression plainKey(
            QStringLiteral("^\\[[^\\]]+\\]\\s+([A-Za-z0-9_.-]+)"));
        const QRegularExpressionMatch plainMatch = plainKey.match(message);
        const QString key = quotedMatch.hasMatch() ? quotedMatch.captured(1) :
            (plainMatch.hasMatch() ? plainMatch.captured(1) : QString());
        fields.push_back(sectionMatch.hasMatch() && !key.isEmpty() ?
            controlName(sectionMatch.captured(1), key) : QString());
    }

    auto discoveredContains = [](const QStringList& discovered,
        const QString& candidate)
    {
        for (const QString& value : discovered)
            if (value.trimmed().compare(candidate.trimmed(),
                Qt::CaseInsensitive) == 0)
                return true;
        return false;
    };

    QString renderer = value(QStringLiteral("general"),
        QStringLiteral("renderer")).trimmed();
    if (renderer.compare(QStringLiteral("VideoProcessor Renderer (Alpha)"), Qt::CaseInsensitive) == 0 ||
        renderer.compare(QStringLiteral("VP Renderer (Beta)"), Qt::CaseInsensitive) == 0 ||
        renderer.compare(QStringLiteral("VP Renderer (Legacy)"), Qt::CaseInsensitive) == 0 ||
        renderer.compare(QStringLiteral("libplacebo"), Qt::CaseInsensitive) == 0)
        renderer = QStringLiteral("VP Renderer");
    // Discovery is advisory for validation. A transient or unavailable helper
    // must not make every unrelated profile edit unsavable. When it returns a
    // real list we remain strict; otherwise accept VP's built-in choices.
    const QStringList acceptedRenderers = allRenderers_.isEmpty() ?
        QStringList{ QStringLiteral("VP Renderer"),
            QStringLiteral("DirectShow - madVR") } : allRenderers_;
	if (!renderer.isEmpty() &&
		!discoveredContains(acceptedRenderers, renderer))
    {
        errors.push_back(QStringLiteral("[general] renderer '%1' was not discovered. Choose an available renderer.")
            .arg(renderer.isEmpty() ? QStringLiteral("(empty)") : renderer));
        fields.push_back(controlName(QStringLiteral("general"),
            QStringLiteral("renderer")));
    }

    const QString captureDevice = value(QStringLiteral("general"),
        QStringLiteral("capture_device")).trimmed();
	if (!captureDevice.isEmpty() && !captureDevices_.isEmpty() &&
		!discoveredContains(captureDevices_, captureDevice))
    {
        errors.push_back(QStringLiteral("[general] capture_device '%1' was not discovered. Choose an available capture device.")
            .arg(captureDevice.isEmpty() ? QStringLiteral("(empty)") : captureDevice));
        fields.push_back(controlName(QStringLiteral("general"),
            QStringLiteral("capture_device")));
    }
    // Validate luminance in memory as well as on Apply. Keep invalid text
    // visible and the saved document intact instead of substituting a default.
    const auto renderingProfiles = profileSections(QStringLiteral("vprenderer"));
    for (const QString& section : renderingProfiles)
    {
        const auto inheritedLuminance = [&](const QString& key)
        {
            QString result = value(section, key).trimmed();
            if (result.isEmpty() && !renderingProfiles.isEmpty())
                result = value(renderingProfiles.front(), key).trimmed();
            if (result.isEmpty()) result = value(QStringLiteral("vprenderer"), key).trimmed();
            return result;
        };
        std::string toneError, toneKey;
        if (!ToneMappingTuning::Validate([&](const char* key) {
            return inheritedLuminance(QString::fromUtf8(key)).toStdString();
        }, toneError, toneKey)) {
            errors.push_back(QStringLiteral("[%1] %2").arg(section, QString::fromStdString(toneError)));
            fields.push_back(controlName(section, QString::fromStdString(toneKey)));
        }
        // GUI-only tone rules: they block Save and Apply here and leave VP's
        // loader unchanged, so no saved configuration stops loading.
        else if (ToneGuiRules::Problem toneRule; !ToneGuiRules::Check([&](const char* key) {
            return inheritedLuminance(QString::fromUtf8(key)).toStdString();
        }, toneRule)) {
            errors.push_back(QStringLiteral("[%1] %2").arg(section, QString::fromStdString(toneRule.message)));
            fields.push_back(controlName(section, QString::fromStdString(toneRule.key)));
        }
        const QString white = value(section, QStringLiteral("sdr_target_nits")).trimmed();
        std::string expected;
        if (!white.isEmpty() && !RendererProfileConfig::ValidateProfileSetting(
            "display", "sdr_target_nits", white.toStdString(), expected))
        {
            errors.push_back(QStringLiteral("[%1] sdr_target_nits must be %2. The saved value is retained.")
                .arg(section, QString::fromStdString(expected)));
            fields.push_back(controlName(section, QStringLiteral("sdr_target_nits")));
        }
        const auto effectiveLuminance = [&](const QString& key) {
            const QString configured = value(section, key).trimmed();
            if (!configured.isEmpty() || !frozenRenderingValue_) return configured;
            return frozenRenderingValue_(section, key);
        };
        const QString black = effectiveLuminance(QStringLiteral("sdr_black_nits"));
        if (black.isEmpty() || black.compare(QStringLiteral("auto"), Qt::CaseInsensitive) == 0)
            continue;
        QString effectiveWhite = effectiveLuminance(QStringLiteral("sdr_target_nits"));
        if (effectiveWhite.isEmpty())
            effectiveWhite = RenderingBuiltInDefault(QStringLiteral("sdr_target_nits"));
        bool whiteOk = false, blackOk = false;
        const double whiteNits = effectiveWhite.toDouble(&whiteOk);
        const double blackNits = black.toDouble(&blackOk);
        if (!blackOk || !whiteOk || !HdrTargetLuminance::ValidBlack(blackNits, whiteNits))
        {
            errors.push_back(QStringLiteral("[%1] sdr_black_nits must be Auto or non-negative and below the HDR target white. The saved value is retained.").arg(section));
            fields.push_back(controlName(section, QStringLiteral("sdr_black_nits")));
        }
    }
    return errors;
}

QString ConfigEditorWindow::displayWarning() const
{
    QString display;
    if (monitorChoice_)
    {
        const int index = monitorChoice_->currentIndex();
        display = (index < 0 || monitorChoice_->currentText() != monitorChoice_->itemText(index)) ?
            monitorChoice_->currentText().trimmed() : monitorChoice_->currentData().toString().trimmed();
    }
    if (display.isEmpty() || display.compare(QStringLiteral("auto"), Qt::CaseInsensitive) == 0) return {};
    for (const QString& discovered : monitors_)
        if (discovered.trimmed().compare(display, Qt::CaseInsensitive) == 0)
            return {};
    return QStringLiteral("Warning: Display '%1' is not currently discoverable.")
        .arg(display);
}

bool ConfigEditorWindow::updateValidationState()
{
    QStringList fields;
    // Keep ordinary editing entirely in memory. Full schema/shader validation
    // serializes a candidate beside the configuration and is intentionally
    // reserved for Apply/OK, where safe persistence validates again.
    const QStringList errors = validationErrors(fields, true, false);
    const bool valid = errors.isEmpty();
    validationValid_ = valid;
    if (saveButton_)
        saveButton_->setEnabled(configurationLoaded_ && valid);
    if (applyButton_)
        applyButton_->setEnabled(configurationLoaded_ && valid && dirty_);
    if (!valid)
    {
        int latest = 0;
        quint64 latestOrder = 0;
        for (int index = 0; index < fields.size(); ++index)
        {
            quint64 order = editOrder_.value(fields[index], 0);
            if (order == 0 && !fields[index].isEmpty())
            {
                const QString keySuffix = fields[index].mid(
                    fields[index].lastIndexOf(u'.'));
                for (auto edited = editOrder_.cbegin(); edited != editOrder_.cend(); ++edited)
                    if (edited.key().endsWith(keySuffix, Qt::CaseInsensitive))
                        order = std::max(order, edited.value());
            }
            if (order >= latestOrder)
            {
                latest = index;
                latestOrder = order;
            }
        }
        QString message = errors[latest];
        const int additional = errors.size() - 1;
        if (additional > 0)
            message += QStringLiteral(" And %1 additional error%2.")
                .arg(additional).arg(additional == 1 ? QString() : QStringLiteral("s"));
        setStatus(message, true);
    }
    else if (const QString warning = displayWarning(); !warning.isEmpty())
        setWarningStatus(warning);
    else if (dirty_)
        setStatus(QStringLiteral("Unsaved changes. OK or Apply will validate again before saving."));
    else
        setStatus(QStringLiteral("Configuration loaded."));
    return valid;
}

void ConfigEditorWindow::applyNativeOwner()
{
	ownerApplied_ = false;
}

void ConfigEditorWindow::clearNativeOwner()
{
    ownerApplied_ = false;
}

bool ConfigEditorWindow::nativeOwnerIsValid() const
{
    const HWND owner = reinterpret_cast<HWND>(ownerHandle_);
    if (!owner || !IsWindow(owner) || ownerProcessId_ == 0) return false;
    DWORD actualProcessId = 0;
    GetWindowThreadProcessId(owner, &actualProcessId);
    return actualProcessId == ownerProcessId_;
}

void ConfigEditorWindow::publishNativeAssociation()
{
    const HWND owner = reinterpret_cast<HWND>(ownerHandle_);
    const HWND editor = reinterpret_cast<HWND>(effectiveWinId());
    if (!nativeOwnerIsValid() || !editor || !IsWindow(editor)) return;
    const quintptr handle = reinterpret_cast<quintptr>(editor);
    if (publishedWindowHandle_ == handle) return;

    static const UINT associationMessage = RegisterWindowMessageW(
        L"VideoProcessor.ConfigEditor.Association.v1");
    // Association is an advertisement, not a request. Posting prevents a
    // reverse SendMessage cycle when VP is itself synchronously activating us.
    if (associationMessage && PostMessageW(owner, associationMessage,
        GetCurrentProcessId(), reinterpret_cast<LPARAM>(editor)))
        publishedWindowHandle_ = handle;
}

void ConfigEditorWindow::positionForReveal()
{
    const HWND target = reinterpret_cast<HWND>(presentationTargetHandle_);
    if (!target || !IsWindow(target) ||
        presentationTargetProcessId_ == 0 ||
        presentationTargetProcessId_ != ownerProcessId_)
        return;
    DWORD actualProcessId = 0;
    GetWindowThreadProcessId(target, &actualProcessId);
    if (actualProcessId != presentationTargetProcessId_) return;
    const HMONITOR monitor = MonitorFromWindow(target, MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitorInfo{};
    monitorInfo.cbSize = sizeof(monitorInfo);
    if (!monitor || !GetMonitorInfoW(monitor, &monitorInfo)) return;
    const HWND editor = reinterpret_cast<HWND>(effectiveWinId());
    RECT current{};
    if (!editor || !IsWindow(editor) || !GetWindowRect(editor, &current)) return;
    const QRect frame(current.left, current.top,
        current.right - current.left, current.bottom - current.top);
    const RECT& work = monitorInfo.rcWork;
    const QRect workArea(work.left, work.top,
        work.right - work.left, work.bottom - work.top);
    const QRect placed = ConfigEditorPlacement::ClampFrameToWorkArea(
        frame, workArea);
    SetWindowPos(editor, nullptr, placed.left(), placed.top(), 0, 0,
        SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

void ConfigEditorWindow::repairOrderAboveVideoProcessor(
    bool requireOwnerForeground)
{
    if (foregroundRepairQueued_ || !isVisible() || isMinimized() || !nativeOwnerIsValid())
        return;
    DWORD foregroundProcess = 0;
    const HWND foreground = GetForegroundWindow();
    if (foreground) GetWindowThreadProcessId(foreground, &foregroundProcess);
    if (requireOwnerForeground && foregroundProcess != ownerProcessId_) return;
    foregroundRepairQueued_ = true;
    QTimer::singleShot(0, this, [this, requireOwnerForeground]
    {
        foregroundRepairQueued_ = false;
        if (!isVisible() || isMinimized() || !nativeOwnerIsValid()) return;
        const HWND foreground = GetForegroundWindow();
        DWORD process = 0;
        if (foreground) GetWindowThreadProcessId(foreground, &process);
        if (requireOwnerForeground && process != ownerProcessId_) return;
        const HWND editor = reinterpret_cast<HWND>(effectiveWinId());
        // Keep the relative order above VP, rather than merely checking the
        // WS_EX_TOPMOST bit shared by both Config and fullscreen presentation.
        for (HWND window = GetTopWindow(nullptr); window; window = GetWindow(window, GW_HWNDNEXT))
        {
            if (window == editor) return;
            DWORD windowProcess = 0;
            GetWindowThreadProcessId(window, &windowProcess);
            if (windowProcess == ownerProcessId_)
            {
                pendingTopmostReassert_ = true;
                applyScopedTopmost();
                return;
            }
        }
    });
}

void ConfigEditorWindow::applyScopedTopmost()
{
    if (!pendingTopmostReassert_ || !scopedTopmostEligible_ || !isVisible())
        return;
	if (hasActiveOwnedPopup())
	{
		if (!topmostReassertDeferredForPopup_)
		{
			topmostReassertDeferredForPopup_ = true;
			qInfo("Configuration editor z-order repair deferred: active Qt popup");
		}
		// A native topmost request can reorder the popup out from under its menu
		// or combo list. Keep the repair pending and retry from the Qt event loop
		// after the popup has had a chance to close.
		QTimer::singleShot(50, this, [this] { applyScopedTopmost(); });
		return;
	}
    // Config is an operator modal surface.  While it is visible, retain its
    // topmost placement even after another application receives foreground.
    // This deliberately matches madVR's configuration behavior and keeps the
    // editor above VP's exclusive fullscreen host.
    const HWND editor = reinterpret_cast<HWND>(effectiveWinId());
    if (!editor || !IsWindow(editor)) return;
    scopedTopmost_ = SetWindowPos(editor, HWND_TOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW) != FALSE;
    pendingTopmostReassert_ = false;
	if (topmostReassertDeferredForPopup_)
	{
		topmostReassertDeferredForPopup_ = false;
		qInfo("Configuration editor z-order repair applied after Qt popup closed");
	}
}

void ConfigEditorWindow::removeScopedTopmost()
{
    QWindow* editorWindow = windowHandle();
    const HWND editor = editorWindow ?
        reinterpret_cast<HWND>(editorWindow->winId()) : nullptr;
    if (editor && IsWindow(editor) &&
        (scopedTopmost_ ||
            (GetWindowLongPtrW(editor, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0))
    {
        SetWindowPos(editor, HWND_NOTOPMOST, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
    scopedTopmost_ = false;
}

bool ConfigEditorWindow::hasActiveOwnedPopup() const
{
    QWidget* popup = QApplication::activePopupWidget();
    if (!popup || !popup->isVisible()) return false;
    for (QWidget* parent = popup->parentWidget(); parent;
        parent = parent->parentWidget())
        if (parent == this) return true;
    QWindow* transient = popup->windowHandle() ?
        popup->windowHandle()->transientParent() : nullptr;
    return transient && transient == windowHandle();
}

bool ConfigEditorWindow::notifyVideoProcessor()
{
	if (remoteClient_) return false;
    // Tests may notify only their own isolated event, never a running VP.
    if (testMode_ && applyNotificationEventForTesting_.isEmpty()) return false;
    const std::wstring testEventName = applyNotificationEventForTesting_.toStdWString();
    const wchar_t* eventName = testMode_ ? testEventName.c_str() :
        ConfigurationLiveApply::ChangedEventName;
    SetLastError(ERROR_SUCCESS);
    HANDLE changedEvent = CreateEventW(nullptr, FALSE, FALSE, eventName);
    if (!changedEvent) return false;
    const bool videoProcessorWasListening = GetLastError() == ERROR_ALREADY_EXISTS;
    const bool signaled = videoProcessorWasListening && SetEvent(changedEvent) != FALSE;
    CloseHandle(changedEvent);
    return signaled;
}

void ConfigEditorWindow::setApplyNotificationEventForTesting(const QString& eventName)
{
    if (testMode_) applyNotificationEventForTesting_ = eventName;
}

void ConfigEditorWindow::applyChanges()
{
    // Apply commits pending settings. External LUT edits do not keep a clean
    // document actionable or turn a clean invocation into a reload request.
    if (!configurationLoaded_ || !document_ || !dirty_) return;
    saveChanges();
}

void ConfigEditorWindow::setRendererDiscoveryForTesting(
    const QStringList& allRenderers, const QStringList& filteredRenderers)
{
    allRenderers_ = allRenderers;
    filteredRenderers_ = filteredRenderers;
    rebuildConfigurationShell();
}

void ConfigEditorWindow::setAdvancedToneMappingWindow(bool active)
{
    if (active)
    {
        if (!basicWindowGeometry_.isValid())
        {
            basicWindowGeometry_ = normalGeometry();
            basicWindowState_ = windowState();
        }
        showMaximized();
    }
    else if (basicWindowGeometry_.isValid())
    {
        const QRect geometry = basicWindowGeometry_;
        basicWindowGeometry_ = {};
        // Already maximized on entry and still maximized: keep Qt's native
        // restore geometry untouched rather than unmaximize/maximize again.
        if (basicWindowState_.testFlag(Qt::WindowMaximized) && isMaximized() && !isFullScreen()) return;
        const bool visible = isVisible();
        setWindowState(Qt::WindowNoState);
        setGeometry(geometry);
        setWindowState(basicWindowState_);
        if (visible) show();
    }
}

void ConfigEditorWindow::rebuildConfigurationShell()
{
    // A rebuilt editor starts in Basic (for example after Cancel or target switch).
    setAdvancedToneMappingWindow(false);
    // Recreate the editor after a full document reload (for example Cancel).
    // Ordinary renderer-visibility changes are handled in place and never
    // enter this comparatively expensive path.
    migrateCalibrationProfiles();
    profileSelectionReady_ = false;
    const int currentPage = pages_ ? pages_->currentIndex() : 0;
	activeProfileLists_.clear();
	rendererAutoStatusBindings_.clear();
	monitorChoice_ = nullptr;
	rendererChoice_ = nullptr;
	actionRendererTarget_ = nullptr;
	rendererShortcutForm_ = nullptr;
    QWidget* replacement = createShell();
    QWidget* previous = takeCentralWidget();
    setCentralWidget(replacement);
    profileSelectionReady_ = true;
    selectPage(currentPage);
	if (!testMode_ && !remoteClient_) refreshActiveProfileIndicators();
    if (previous) previous->deleteLater();
}

void ConfigEditorWindow::applyRendererVisibilityFilter(bool hideLegacyRenderers)
{
    const auto containsRenderer = [](const QStringList& renderers,
        const QString& candidate)
    {
        return std::any_of(renderers.cbegin(), renderers.cend(),
            [&candidate](const QString& renderer)
            {
                return renderer.compare(candidate, Qt::CaseInsensitive) == 0;
            });
    };
    const auto isLegacy = [this, &containsRenderer](const QString& renderer)
    {
        return containsRenderer(allRenderers_, renderer) &&
            !containsRenderer(filteredRenderers_, renderer);
    };
    const auto filterCombo = [hideLegacyRenderers, &isLegacy](QComboBox* combo)
    {
        auto* view = combo ? qobject_cast<QListView*>(combo->view()) : nullptr;
        if (!view) return;
        for (int index = 0; index < combo->count(); ++index)
        {
            const QString renderer = combo->itemData(index,
                kRendererNameRole).toString();
            view->setRowHidden(index,
                hideLegacyRenderers && !renderer.isEmpty() &&
                isLegacy(renderer));
        }
    };

    filterCombo(rendererChoice_);
    filterCombo(actionRendererTarget_);
    if (!rendererShortcutForm_) return;
    for (int row = 0; row < rendererShortcutForm_->rowCount(); ++row)
    {
        QLayoutItem* fieldItem = rendererShortcutForm_->itemAt(row,
            QFormLayout::FieldRole);
        QWidget* field = fieldItem ? fieldItem->widget() : nullptr;
        const QString renderer = field ?
            field->property("rendererName").toString() : QString();
        rendererShortcutForm_->setRowVisible(row,
            !hideLegacyRenderers || renderer.isEmpty() ||
            !isLegacy(renderer));
    }
}

bool ConfigEditorWindow::saveChanges()
{
    if (!configurationLoaded_ || !document_) return false;
    if (freezeRenderingProfiles_) freezeRenderingProfiles_();

    const DocumentSnapshot currentSnapshot = captureDocumentSnapshot(*document_);
    const std::vector<ConfigurationApplyPolicy::Change> changed = changedDocumentValues(
        savedSnapshot_, currentSnapshot);
    // Only a start-up [pattern] key offers the generator's restart; a live
    // chart setting is already saved and sent (PatternLiveKeys.h).
    const bool patternChanged = std::any_of(changed.begin(), changed.end(),
        [](const ConfigurationApplyPolicy::Change& change) { return PatternLiveKeys::NeedsRestart(change.section, change.key); });
    const auto offerPatternRestart = [this]
    {
        offerSourcePluginRestart(QStringLiteral("pattern"), QStringLiteral("pattern generator"), QString());
    };
    const auto action = ConfigurationApplyPolicy::ClassifyChanges(changed,
        snapshotUsesDirectShowRenderer(savedSnapshot_));
    // Persist shortcut spelling in the same canonical form used by the
    // accelerator parser. Case is not a modifier: L and l are both L, while
    // Shift+L is the distinct shifted chord.
    const QStringList shortcutRoots = {
        QStringLiteral("shortcuts"), QStringLiteral("queue"),
        QStringLiteral("lldv"), QStringLiteral("vprenderer"),
        QStringLiteral("shader"), QStringLiteral("shaders"), QStringLiteral("state") };
    for (const QString& root : shortcutRoots)
    {
        for (const std::string& section : document_->SectionNamesWithPrefix(
            root.toStdString()))
        {
            for (const auto& setting : document_->SectionSettings(section))
            {
                const bool isShortcut =
                    (root == QStringLiteral("shortcuts") &&
                        ConfigFile::NormalizeName(setting.first) !=
                            "foreground_only") ||
                    ConfigFile::NormalizeName(setting.first) == "shortcut";
                if (!isShortcut || ConfigFile::Trim(setting.second).empty()) continue;
                std::string canonical;
                if (RendererProfileConfig::CanonicalizeKeyChord(setting.second, canonical))
                    document_->SetKnown(section, setting.first.c_str(), canonical);
            }
        }
    }

    // Saving is also the boundary at which an unfinished enabled action becomes
    // a draft.  Do not make users discover every required action field merely
    // to persist work in progress; disable only the action rejected by the
    // runtime validator, then validate the remaining configuration normally.
    QStringList draftedActions;
    const int maximumDrafts = static_cast<int>(document_->SectionNamesWithPrefix("actions").size());
    for (int attempt = 0; attempt <= maximumDrafts; ++attempt)
    {
        std::wstring validationError;
        if (ConfigEditorCore::ValidateCandidate(*document_, validationError)) break;

        const QString message = QString::fromStdWString(validationError);
        const QRegularExpression actionError(
            QStringLiteral("^\\[(actions\\.[^\\]]+)\\] (?!enabled(?: |$))"));
        const QRegularExpressionMatch match = actionError.match(message);
        if (!match.hasMatch()) break;

        const QString section = match.captured(1);
        if (!configuredBooleanValue(value(section, QStringLiteral("enabled")), true)) break;
        document_->SetKnown(section.toStdString(), "enabled", "false");
        draftedActions.push_back(displayName(section, QStringLiteral("actions")));
    }

	ConfigEditorCore::SaveResult result;
	std::wstring error;
	const bool creatingConfiguration = !document_->existedAtLoad;
    if (!validateCandidate(error))
    {
        setStatus(QString::fromStdWString(error), true);
        if (saveButton_) saveButton_->setEnabled(false);
        if (applyButton_) applyButton_->setEnabled(false);
        return false;
    }
	if (remoteClient_)
	{
		ConfigurationRpcClient::ApplyResult applied;
		std::string rpcError;
		const std::string candidate = document_->Serialize();
		if (!remoteClient_->ApplyConfig(document_->loadedBytes,
			candidate, applied, rpcError))
		{
			setStatus(QString::fromUtf8(rpcError), true);
			return false;
		}
		document_->loadedBytes = candidate;
		document_->requiresMigrationBackup = false;
		dirty_ = false;
		if (saveButton_) saveButton_->setEnabled(true);
		if (applyButton_) applyButton_->setEnabled(false);
		savedSnapshot_ = captureDocumentSnapshot(*document_);
		if (auto* notice = findChild<QLabel*>(QStringLiteral("rendererNoInheritanceNote")))
		{
		    notice->setProperty("migrationAcknowledged", true);
		    notice->hide();
		}
		updateEffectSummary();
		if (patternChanged) offerPatternRestart();
		const QString outcome = applied.status == 0 ?
			QStringLiteral("Saved on target for next start") :
			applied.status == 1 ? QStringLiteral("Applied on target") :
			QStringLiteral("Saved on target; reset or restart requested");
		setStatus(QStringLiteral("%1: %2.").arg(outcome,
			QString::fromUtf8(applied.action)));
		return true;
	}
    // Config is the interactive authority for this file. Save the user's
    // validated editor state instead of refusing a stale-file conflict.
    if (!ConfigEditorCore::SaveSafely(*document_, result, error, true))
    {
        setStatus(QString::fromStdWString(error), true);
        if (!testMode_) openValidationError(this, QString::fromStdWString(error));
        return false;
    }
    dirty_ = false;
    saveButton_->setEnabled(true);
    if (applyButton_) applyButton_->setEnabled(false);
    savedSnapshot_ = captureDocumentSnapshot(*document_);
    if (auto* notice = findChild<QLabel*>(QStringLiteral("rendererNoInheritanceNote")))
    {
        notice->setProperty("migrationAcknowledged", true);
        notice->hide();
    }
    updateEffectSummary();

    // The editor is a separate process. Signal the running VP instance only
    // after the atomic safe-save has committed the complete validated file.
    // An auto-reset event also makes saves harmless when VP is not running.
    const bool notified = notifyVideoProcessor();
    if (patternChanged) offerPatternRestart();
    if (!draftedActions.isEmpty())
    {
        if (auto* actions = findChild<QListWidget*>(QStringLiteral("config.actions.items"));
            actions && actions->currentItem() &&
            draftedActions.contains(actions->currentItem()->text(), Qt::CaseInsensitive))
        {
            if (auto* enabled = findChild<QCheckBox*>(QStringLiteral("config.actions.enabled")))
            {
                const QSignalBlocker blocker(enabled);
                enabled->setChecked(false);
            }
        }
        setStatus(QStringLiteral("Changes saved%1. Incomplete action%2 %3 saved as disabled draft%2.")
            .arg(notified ? QStringLiteral(" and sent to VideoProcessor") : QStringLiteral("; VideoProcessor could not be notified"))
            .arg(draftedActions.size() == 1 ? QString() : QStringLiteral("s"),
                draftedActions.join(QStringLiteral(", "))));
    }
	else if (creatingConfiguration)
    {
        const QString effect = QString::fromLatin1(
            ConfigurationApplyPolicy::ActionLabel(action));
        setStatus(notified ?
            QStringLiteral("Configuration created safely at %1. %2 was requested.")
                .arg(configPath_, effect) :
            QStringLiteral("Configuration created safely at %1. It will take effect when VideoProcessor next starts.")
                .arg(configPath_), false);
    }
    else
    {
        const QString effect = QString::fromLatin1(
            ConfigurationApplyPolicy::ActionLabel(action));
        setStatus(notified ?
            QStringLiteral("Changes saved safely. %1 was requested.").arg(effect) :
            QStringLiteral("Changes saved safely. Takes effect when VideoProcessor next starts."), false);
    }
    return true;
}

QWidget* ConfigEditorWindow::createShell()
{
    pages_ = nullptr;
    updatePanel_ = nullptr;
    navigation_ = nullptr;
    status_ = nullptr;
    effectSummary_ = nullptr;
    monitorChoice_ = nullptr;
    rendererChoice_ = nullptr;
    rendererShortcutForm_ = nullptr;
    actionRendererTarget_ = nullptr;
    targetChoice_ = nullptr;
	targetSearchTitle_ = nullptr;
	targetSearchHelp_ = nullptr;
	targetSearchProgress_ = nullptr;
    applyButton_ = nullptr;
    saveButton_ = nullptr;
    configurationHost_ = nullptr;
    shaderCacheStatus_ = nullptr;
    activeProfileLists_.clear();
    rendererAutoStatusBindings_.clear();
    auto* root = new QWidget;
    root->setObjectName(QStringLiteral("root"));
    auto* rootLayout = new QVBoxLayout(root);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    auto* header = new QFrame;
    header->setObjectName(QStringLiteral("brandHeader"));
    header->setMinimumHeight(56);
    header->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(16, 6, 16, 6);
    auto* icon = new QLabel;
    icon->setPixmap(windowIcon().pixmap(32, 32));
    icon->setAccessibleName(QStringLiteral("VideoProcessor"));
    headerLayout->addWidget(icon);
    auto* brand = new QWidget;
    auto* brandLayout = new QHBoxLayout(brand);
    brandLayout->setContentsMargins(5, 0, 0, 0);
    brandLayout->setSpacing(6);
    brand->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);
    auto* title = new QLabel(QStringLiteral("VideoProcessor Configuration"));
    title->setObjectName(QStringLiteral("brandTitle"));
    // Profile detail pages can legitimately request more horizontal space than
    // the initial window. Keep the product identity intact rather than
    // allowing the header labels to be the widgets that get compressed away.
    title->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    brandLayout->addWidget(title);
    headerLayout->addWidget(brand);
    headerLayout->addStretch();
	// Every launch mode can move from its current source to a discovered VP.
	{
		auto* caption = new QLabel(QStringLiteral("Configure VP:"));
		caption->setObjectName(QStringLiteral("configTargetCaption"));
		caption->setToolTip(QStringLiteral(
			"Choose which VideoProcessor this window configures."));
		headerLayout->addWidget(caption);
		targetChoice_ = new TargetComboBox;
		targetChoice_->setObjectName(QStringLiteral("config.targetChoice"));
		targetChoice_->setProperty("targetSelector", true);
		targetChoice_->setAccessibleName(QStringLiteral("VideoProcessor target"));
		targetChoice_->setToolTip(QStringLiteral(
			"Select the VideoProcessor whose settings you want to edit."));
		targetChoice_->setFixedSize(184, 24);
		targetChoice_->setMaxVisibleItems(12);
		targetChoice_->view()->setStyleSheet(QStringLiteral("padding: 0px;"));
		caption->setBuddy(targetChoice_);
		populateTargetChoices();
		connect(targetChoice_, qOverload<int>(&QComboBox::activated), this,
			[this](int index)
			{
				if (index == targetChoices_.size())
					enterTargetAddress();
				else if (index >= 0 && index < targetChoices_.size() &&
					(noTarget_ || index > 0 ||
						targetChoices_[index].host != remoteHost_ ||
						targetChoices_[index].port != remotePort_))
					selectAnotherTarget(targetChoices_[index]);
				if (targetChoice_) targetChoice_->setCurrentIndex(0);
			});
		headerLayout->addWidget(targetChoice_);
		auto* refresh = new QToolButton;
		refresh->setObjectName(QStringLiteral("config.refreshTargets"));
		refresh->setProperty("targetRefresh", true);
		refresh->setIcon(targetRefreshIcon());
		refresh->setIconSize(QSize(14, 14));
		refresh->setAccessibleName(QStringLiteral("Refresh targets"));
		refresh->setToolTip(QStringLiteral("Refresh targets"));
		refresh->setFixedSize(24, 24);
		connect(refresh, &QToolButton::clicked, this,
			[this] { refreshTargetChoices(); });
		headerLayout->addWidget(refresh);
	}
    rootLayout->addWidget(header);

    navigation_ = new QWidget;
    navigation_->setObjectName(QStringLiteral("sidebar"));
    navigation_->setMinimumWidth(172);
    navigation_->setMaximumWidth(200);
    navigation_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    navigation_->setAccessibleName(QStringLiteral("Settings navigation"));
    auto* navLayout = new QVBoxLayout(navigation_);
    navLayout->setContentsMargins(6, 6, 6, 6);
    navLayout->setSpacing(2);

    pages_ = new QStackedWidget;
    pages_->setObjectName(QStringLiteral("settingsPages"));
    pages_->addWidget(createStartupPage());
    pages_->addWidget(createQueuePage());
    pages_->addWidget(createRendererPage());
    pages_->addWidget(createDirectShowPage());
    pages_->addWidget(createViewportPage());
    pages_->addWidget(createDvPage());
    pages_->addWidget(createShortcutsPage());
    pages_->addWidget(createActionsPage());
    pages_->addWidget(createStandardShadersPage());
    pages_->addWidget(createNlsShadersPage());
    pages_->addWidget(createLogsPage());
    pages_->addWidget(createInputProcessingPage(
        QStringLiteral("Input processing"),
        QStringLiteral("Override the General input policy for VP Renderer, or inherit it."),
        QStringLiteral("vprenderer.input_processing")));
    pages_->addWidget(createInputProcessingPage(
        QStringLiteral("Input processing"),
        QStringLiteral("Override the General input policy for DirectShow, or inherit it."),
        QStringLiteral("directshow")));
    pages_->addWidget(new QWidget); // Former Output page; selectPage redirects to Color / Output.
    pages_->addWidget(createShadersSetupPage());
    pages_->addWidget(createShortcutsSetupPage());
    pages_->addWidget(createColorConfigPage());
	pages_->addWidget(createScalingPage());
	pages_->addWidget(createZoomPage());
    pages_->addWidget(createProfilePage(QStringLiteral("Subtitles"),
        QStringLiteral("Choose subtitle processing and inward placement. With no profile, processing is Off; otherwise the first profile is the default."),
        QStringLiteral("vprenderer.subtitles")));

    updatePanel_ = new UpdatePanel(QString::fromStdWString(UpdateLauncher::InstallationRoot()), nullptr, !testMode_);
    pages_->addWidget(createPage(QStringLiteral("Updates"),
        QStringLiteral("Manage updates on this computer. Remote VideoProcessors update separately."), updatePanel_));

    pages_->addWidget(createProfilePage(QStringLiteral("Motion"),
        QStringLiteral("Configure smooth motion and field-aware deinterlacing. Changes apply after renderer restart."),
        QStringLiteral("vprenderer.motion")));
    const int displayPageIndex = pages_->addWidget(createDisplayPage());
    statePageIndex_ = pages_->addWidget(createStatePage());
    auto* navGroup = new QButtonGroup(root);
    navGroup->setExclusive(true);
    const auto addLeaf = [this, navLayout, navGroup](const QString& title, int page)
    {
        QPushButton* button = addNavigationButton(title, page);
        navGroup->addButton(button, page);
        navLayout->addWidget(button);
        if (page == 0) button->setChecked(true);
        return button;
    };
    addLeaf(QStringLiteral("General"), 0);
    addLeaf(QStringLiteral("Display"), displayPageIndex);
    addLeaf(QStringLiteral("Queue"), 1);
    addLeaf(QStringLiteral("DV"), 5);
    QPushButton* shadersNavigation = addLeaf(QStringLiteral("Shaders"), 14);
    auto* actionsNavigation = addLeaf(QStringLiteral("Actions"), 7);
    QPushButton* shortcutsNavigation = addLeaf(QStringLiteral("Shortcuts"), 15);
    addLeaf(QStringLiteral("Logs"), 10);
    navLayout->addSpacing(8);
    QPushButton* vpNavigation = addLeaf(QStringLiteral("VP Renderer"), 2);
    QPushButton* directShowNavigation = addLeaf(QStringLiteral("DirectShow"), 3);
    // Added where its row goes; its icon is its own, never its page's index.
    addLeaf(QStringLiteral("Patterns"), pages_->addWidget(createPatternPage()))
        ->setIcon(SettingsNavigationIcons::create(SettingsNavigationIcons::Engine::PatternsIcon));
    addLeaf(QStringLiteral("Updates"), 20)->setObjectName(QStringLiteral("config.openUpdates"));
    navLayout->addStretch();

    auto* pageHost = new QWidget;
    pageHost->setObjectName(QStringLiteral("sectionPageHost"));
    auto* pageHostLayout = new QVBoxLayout(pageHost);
    pageHostLayout->setContentsMargins(0, 0, 0, 0);
    pageHostLayout->setSpacing(0);
    auto* sectionTabs = new QTabBar;
    sectionTabs->setObjectName(QStringLiteral("settingsSectionTabs"));
    sectionTabs->setAccessibleName(QStringLiteral("Settings section pages"));
    sectionTabs->setProperty("sectionTabs", true);
    sectionTabs->setExpanding(false);
    sectionTabs->setUsesScrollButtons(true);
    sectionTabs->setElideMode(Qt::ElideNone);
    sectionTabs->setDrawBase(false);
    sectionTabs->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    sectionTabs->setMinimumWidth(0);
    pageHostLayout->addWidget(sectionTabs);
    pageHostLayout->addWidget(pages_, 1);

    const auto showSectionTabs = [sectionTabs](
        const std::vector<std::pair<QString, int>>& entries, int currentPage)
    {
        QSignalBlocker blocker(sectionTabs);
        bool sameTabs = sectionTabs->count() == static_cast<int>(entries.size());
        for (int index = 0; sameTabs && index < sectionTabs->count(); ++index)
            sameTabs = sectionTabs->tabText(index) == entries[index].first &&
                sectionTabs->tabData(index).toInt() == entries[index].second;
        if (!sameTabs)
        {
            while (sectionTabs->count() > 0) sectionTabs->removeTab(0);
            for (int index = 0; index < static_cast<int>(entries.size()); ++index)
            {
                sectionTabs->addTab(entries[index].first);
                sectionTabs->setTabData(index, entries[index].second);
            }
        }
        int selected = 0;
        for (int index = 0; index < static_cast<int>(entries.size()); ++index)
            if (entries[index].second == currentPage) selected = index;
        sectionTabs->setCurrentIndex(selected);
        sectionTabs->setVisible(!entries.empty());
    };
    const auto updateSectionTabs = [showSectionTabs, shadersNavigation,
        shortcutsNavigation, vpNavigation, directShowNavigation, actionsNavigation, this](int page)
    {
        if (page == 7 || page == statePageIndex_)
        {
            actionsNavigation->setChecked(true);
            showSectionTabs({ { tr("Actions"), 7 }, { tr("State"), statePageIndex_ } }, page);
        }
        else if (page == 8 || page == 9 || page == 14)
        {
            shadersNavigation->setChecked(true);
            showSectionTabs({ { QStringLiteral("Setup"), 14 },
                { QStringLiteral("Standard"), 8 },
                { QStringLiteral("NLS"), 9 } }, page);
        }
        else if (page == 2 || page == 4 || page == 11 || page == 13 ||
			page == 16 || page == 17 || page == 18 || page == 19 || page == 21)
        {
            vpNavigation->setChecked(true);
            showSectionTabs({ { QStringLiteral("Tone Mapping"), 2 },
				{ QStringLiteral("Color / Output"), 16 },
				{ QStringLiteral("Scaling / Quality"), 17 },
				{ QStringLiteral("Screen"), 4 },
				{ QStringLiteral("Zoom"), 18 },
                { QStringLiteral("Subtitles"), 19 },
				{ QStringLiteral("Motion"), 21 },
				{ QStringLiteral("Input Processing"), 11 } }, page);
        }
        else if (page == 3 || page == 12)
        {
            directShowNavigation->setChecked(true);
            showSectionTabs({ { QStringLiteral("General"), 3 },
                { QStringLiteral("Input Processing"), 12 } }, page);
        }
        else if (page == 6 || page == 15)
        {
            shortcutsNavigation->setChecked(true);
            showSectionTabs({ { QStringLiteral("Setup"), 15 },
                { QStringLiteral("Shortcuts"), 6 } }, page);
        }
        else
            showSectionTabs({}, page);
    };
    connect(sectionTabs, &QTabBar::currentChanged, this,
        [this, sectionTabs](int tab)
        {
            if (tab < 0) return;
            const int page = sectionTabs->tabData(tab).toInt();
            if (page >= 0 && page < pages_->count() && pages_->currentIndex() != page)
                selectPage(page);
        });
    connect(pages_, &QStackedWidget::currentChanged, this, updateSectionTabs);
    updateSectionTabs(pages_->currentIndex());
    auto* center = new AdaptiveNavigationHost(navigation_, pageHost);
    for (auto* button : navigation_->findChildren<QPushButton*>())
        if (button->property("nav").toBool())
            center->addRailButton(button, button->icon());
    for (auto* widget : pageHost->findChildren<QWidget*>())
        if (auto* workspace = dynamic_cast<AdaptiveProfileWorkspace*>(widget))
        {
            auto previousSettingsScroll = std::make_shared<int>(0);
            auto previousToneSections = std::make_shared<std::vector<std::pair<QString, bool>>>();
            workspace->advancedFocusChanged = [this, center, workspace, previousSettingsScroll, previousToneSections](bool active) {
                auto* scroll = workspace->findChild<QScrollArea*>(QStringLiteral("workspaceSettingsViewport"));
                if (active && scroll) *previousSettingsScroll = scroll->verticalScrollBar()->value();
                if (active || !workspace->isAdvancedFocus()) setAdvancedToneMappingWindow(active);
                center->setAdvancedFocus(active);
                if (active)
                {
                    previousToneSections->clear();
                    for (const auto& name : { "rendererSection.toneMapping", "rendererSection.toneCurves" })
                        if (auto* section = workspace->findChild<QToolButton*>(QString::fromLatin1(name))) {
                            previousToneSections->emplace_back(QString::fromLatin1(name), section->isChecked());
                            section->setChecked(true);
                        }
                    QTimer::singleShot(0, workspace, [workspace, scroll] {
                        if (!scroll || !workspace->isAdvancedFocus()) return;
                        if (auto* section = workspace->findChild<QToolButton*>(QStringLiteral("rendererSection.toneMapping")))
                            scroll->verticalScrollBar()->setValue(section->mapTo(scroll->widget(), QPoint()).y() - 8);
                    });
                }
                else if (!workspace->isAdvancedFocus()) {
                    for (const auto& item : *previousToneSections)
                        if (auto* section = workspace->findChild<QToolButton*>(item.first)) section->setChecked(item.second);
                    if (scroll) QTimer::singleShot(0, workspace, [scroll, previousSettingsScroll] {
                        scroll->verticalScrollBar()->setValue(*previousSettingsScroll);
                    });
                }
            };
        }
    configurationHost_ = center;
	if (noTarget_)
	{

		auto* emptyState = new QWidget;
		auto* emptyLayout = new QVBoxLayout(emptyState);
		emptyLayout->setContentsMargins(24, 24, 24, 24);
		emptyLayout->addStretch();
		auto* emptyTitle = new QLabel(
			targetSearchTitleText(initialSearchPending_));
		emptyTitle->setObjectName(QStringLiteral("config.targetSearchTitle"));
		targetSearchTitle_ = emptyTitle;
		emptyTitle->setWordWrap(true);
		emptyTitle->setMaximumWidth(700);
		emptyTitle->setStyleSheet(QStringLiteral(
			"font-size: 22px; font-weight: 600; color: #f5f8ff;"));
		emptyTitle->setAlignment(Qt::AlignCenter);
		emptyLayout->addWidget(emptyTitle);
		auto* help = new QLabel(initialSearchPending_ ?
			(rememberedTargetId_.isEmpty() ? QStringLiteral(
				"Checking for VideoProcessors on this LAN. Select a target "
				"above to edit its settings.") :
				QStringLiteral("Checking your LAN for the last selected VideoProcessor.")) :
			QStringLiteral("Available targets appear automatically. Select another "
				"target above if you want to edit its settings."));
		help->setObjectName(QStringLiteral("config.targetSearchHelp"));
		targetSearchHelp_ = help;
		help->setWordWrap(true);
		help->setAlignment(Qt::AlignCenter);
		help->setMaximumWidth(560);
		help->setMinimumHeight(64);
		help->setStyleSheet(QStringLiteral(
			"font-size: 14px; color: #a8bad0;"));
		emptyLayout->addWidget(help, 0, Qt::AlignHCenter);
		auto* progress = new QProgressBar(emptyState);
		progress->setObjectName(QStringLiteral("configTargetSearchProgress"));
		progress->setRange(0, 0);
		progress->setTextVisible(false);
		progress->setFixedSize(220, 5);
		progress->setVisible(initialSearchPending_);
		targetSearchProgress_ = progress;
		emptyLayout->addWidget(progress, 0, Qt::AlignHCenter);
		emptyLayout->addStretch();
        pages_->addWidget(emptyState);
        pages_->setCurrentWidget(emptyState);
        for (auto* button : navigation_->findChildren<QPushButton*>())
            button->setEnabled(button->property("pageIndex").toInt() == 20);
	}
    rootLayout->addWidget(center, 1);

    auto* footer = new QWidget;
    footer->setObjectName(QStringLiteral("footer"));
    footer->setMinimumHeight(54);
    footer->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    auto* footerLayout = new QHBoxLayout(footer);
    footerLayout->setContentsMargins(16, 8, 16, 8);
    status_ = new QLabel;
    status_->setObjectName(QStringLiteral("configurationStatus"));
    status_->setAccessibleName(QStringLiteral("Configuration status"));
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    status_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    status_->setWordWrap(true);
    auto* messages = new QWidget;
    auto* messageLayout = new QVBoxLayout(messages);
    messageLayout->setContentsMargins(0, 0, 0, 0);
    messageLayout->setSpacing(2);
    messageLayout->addWidget(status_);
    footerLayout->addWidget(messages, 1);
    effectSummary_ = new QLabel;
    effectSummary_->setObjectName(QStringLiteral("configurationEffectSummary"));
    effectSummary_->setAccessibleName(QStringLiteral("Pending configuration effect"));
    effectSummary_->setWordWrap(true);
    messageLayout->addWidget(effectSummary_);
    applyButton_ = new QPushButton(QStringLiteral("&Apply"));
    saveButton_ = new QPushButton(QStringLiteral("&OK"));
    auto* cancel = new QPushButton(QStringLiteral("&Cancel"));
    applyButton_->setObjectName(QStringLiteral("applyConfiguration"));
    saveButton_->setObjectName(QStringLiteral("okConfiguration"));
    cancel->setObjectName(QStringLiteral("cancelConfiguration"));
    saveButton_->setProperty("primary", true);
    saveButton_->setDefault(true);
    applyButton_->setEnabled(configurationLoaded_ && dirty_);
    saveButton_->setEnabled(configurationLoaded_);
    footerLayout->addWidget(saveButton_);
    footerLayout->addWidget(cancel);
    footerLayout->addWidget(applyButton_);
    rootLayout->addWidget(footer);
    updateEffectSummary();

    connect(saveButton_, &QPushButton::clicked, this, [this]
    {
        // A clean OK is just a close. A dirty OK must remain open if validation
        // or safe persistence fails, so the user can correct the candidate.
        if (!dirty_) hide();
        else if (saveChanges()) hide();
    });
    connect(cancel, &QPushButton::clicked, this, [this]
    {
        // Cancel is intentionally an editor-only operation: the working copy
        // is discarded without touching the file or signaling VideoProcessor.
        dirty_ = false;
        hide();
		if (remoteClient_ && document_)
		{
			const std::string baseline = document_->loadedBytes;
			document_->LoadBytes(configPath_.toStdWString(), baseline);
			savedSnapshot_ = captureDocumentSnapshot(*document_);
			hasPendingMigrations_ = false;
		}
		else loadConfiguration();
		rebuildConfigurationShell();
    });
    connect(applyButton_, &QPushButton::clicked, this, [this] { applyChanges(); });
    auto* saveShortcut = new QShortcut(QKeySequence::Save, root);
    saveShortcut->setContext(Qt::ApplicationShortcut);
    connect(saveShortcut, &QShortcut::activated, applyButton_, [this]
    {
        if (applyButton_ && applyButton_->isEnabled()) applyButton_->click();
    });
    auto selectAdjacentPage = [this](int direction)
    {
        if (!pages_ || pages_->count() == 0) return;
        selectPage((pages_->currentIndex() + direction + pages_->count()) % pages_->count());
    };
    auto* nextPage = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Tab")), root);
    nextPage->setContext(Qt::ApplicationShortcut);
    connect(nextPage, &QShortcut::activated, this,
        [selectAdjacentPage] { selectAdjacentPage(1); });
    auto* previousPage = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+Tab")), root);
    previousPage->setContext(Qt::ApplicationShortcut);
    connect(previousPage, &QShortcut::activated, this,
        [selectAdjacentPage] { selectAdjacentPage(-1); });

    applyRendererVisibilityFilter(configuredBooleanValue(value(
        QStringLiteral("general"), QStringLiteral("hide_legacy_renderers")), true));
    updateValidationState();
    return root;
}

QPushButton* ConfigEditorWindow::addNavigationButton(const QString& text, int pageIndex)
{
    auto* button = new QPushButton;
    button->setIcon(SettingsNavigationIcons::create(pageIndex));
    button->setIconSize(QSize(18, 18));
    button->setToolTip(text);
    button->setText(text);
    button->setAccessibleName(text);
    button->setAccessibleDescription(QStringLiteral("Open the %1 settings page.").arg(text));
    button->setProperty("nav", true);
    button->setProperty("pageIndex", pageIndex);
    button->setObjectName(QStringLiteral("settingsNavigation.%1").arg(pageIndex));
    button->setCheckable(true);
    button->setFlat(true);
    button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    connect(button, &QToolButton::clicked, this, [this, pageIndex] { selectPage(pageIndex); });
    return button;
}

QWidget* ConfigEditorWindow::createCard(const QString& title, const QString& description, QWidget* content)
{
    auto* card = new QFrame;
    card->setProperty("card", true);
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(kCardPadding, kCardPadding, kCardPadding, kCardPadding);
    layout->setSpacing(6);
    auto* heading = new QLabel(title);
    heading->setProperty("cardTitle", true);
    layout->addWidget(heading);
    if (!description.isEmpty()) layout->addWidget(helpLabel(description));
    layout->addSpacing(4);
    layout->addWidget(content);
    heading->setWordWrap(true);
    for (auto* form : content->findChildren<QFormLayout*>())
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    return card;
}

QWidget* ConfigEditorWindow::createPage(const QString& title, const QString& description, QWidget* body)
{
    auto* scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scroll->setAccessibleName(QStringLiteral("%1 settings").arg(title));
    scroll->setObjectName(QStringLiteral("pageViewport"));
    auto* page = new QWidget;
    page->setObjectName(QStringLiteral("pageViewport"));
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(kPageMargin, 10, kPageMargin, 8);
    layout->setSpacing(4);
    auto* heading = new QLabel(title);
    heading->setObjectName(QStringLiteral("pageTitle"));
    heading->setAccessibleName(QStringLiteral("%1 settings").arg(title));
    layout->addWidget(heading);
    auto* subtitle = new QLabel(description);
    subtitle->setObjectName(QStringLiteral("pageDescription"));
    subtitle->setWordWrap(true);
    layout->addWidget(subtitle);
    layout->addSpacing(10);
    bool workspace = body->property("adaptiveWorkspace").toBool();
    for (auto* child : body->findChildren<QWidget*>())
        workspace = workspace || child->property("adaptiveWorkspace").toBool();
    layout->addWidget(body, workspace ? 1 : 0);
    if (!workspace) layout->addStretch();
    scroll->setWidget(page);
    return scroll;
}

QWidget* ConfigEditorWindow::createStartupPage()
{
    // Keep old configurations loadable, but migrate the former public display
    // name in the pending document so the next editor save uses the final name.
    const QString configuredRenderer = value(QStringLiteral("general"), QStringLiteral("renderer"));
    if (configurationLoaded_ && document_ &&
        (configuredRenderer.compare(QStringLiteral("VideoProcessor Renderer (Alpha)"), Qt::CaseInsensitive) == 0 ||
         configuredRenderer.compare(QStringLiteral("VP Renderer (Beta)"), Qt::CaseInsensitive) == 0 ||
         configuredRenderer.compare(QStringLiteral("VP Renderer (Legacy)"), Qt::CaseInsensitive) == 0 ||
         configuredRenderer.compare(QStringLiteral("libplacebo"), Qt::CaseInsensitive) == 0))
    {
        document_->SetKnown("general", "renderer", "VP Renderer");
        dirty_ = true;
        hasPendingMigrations_ = true;
    }

	auto* cards = new ResponsiveCardGrid;
	auto persistDiscoveredDefault = [this](const QString& key,
		const QStringList& choices)
	{
		if (!configurationLoaded_ || !document_ ||
			!value(QStringLiteral("general"), key).trimmed().isEmpty())
			return;
		QString selected;
		for (const QString& choice : choices)
			if (!choice.trimmed().isEmpty())
			{
				selected = choice.trimmed();
				break;
			}
		if (selected.isEmpty()) return;
		// A missing or zero-byte file has no legacy renderer-profile layout to
		// preserve. Mark the document as the unified format before adding startup
		// hardware keys so [general] is validated with the application schema.
		if (document_->loadedBytes.empty())
			document_->AddSection("vprenderer");
		document_->AddSection("general");
		if (document_->SetKnown("general", key.toLocal8Bit().constData(),
			selected.toLocal8Bit().constData()))
		{
			dirty_ = true;
			hasPendingMigrations_ = true;
		}
	};

    auto* hardware = new QWidget;
    auto* hardwareForm = new QFormLayout(hardware);
    hardwareForm->setContentsMargins(0, 0, 0, 0);
    hardwareForm->setHorizontalSpacing(18);
    hardwareForm->setVerticalSpacing(8);
	persistDiscoveredDefault(QStringLiteral("capture_device"), captureDevices_);
	auto* captureDevice = bindChoiceField(QStringLiteral("general"),
        QStringLiteral("capture_device"), captureDevices_.isEmpty() ?
            QStringList{ QString() } : captureDevices_,
        captureDevices_.isEmpty() ? QStringList{ QStringLiteral("No capture devices discovered") } : QStringList{});
    hardwareForm->addRow(QStringLiteral("Capture device"), captureDevice);

    auto* captureConnection = new QComboBox;
    captureConnection->setObjectName(QStringLiteral("fieldControl"));
    captureConnection->setObjectName(controlName(QStringLiteral("general"),
        QStringLiteral("capture_input")));
    auto updateCaptureConnections = [this, captureConnection](const QString& deviceName)
    {
        const QSignalBlocker blocker(captureConnection);
        captureConnection->clear();
        QStringList connections;
        for (auto found = captureConnections_.cbegin();
            found != captureConnections_.cend(); ++found)
            if (found.key().compare(deviceName, Qt::CaseInsensitive) == 0)
            {
                connections = found.value();
                break;
            }
        QStringList uniqueConnections;
        for (const QString& connection : connections)
        {
            const QString normalized = connection.trimmed();
            if (normalized.isEmpty() ||
                uniqueConnections.contains(normalized, Qt::CaseInsensitive))
                continue;
            uniqueConnections.push_back(normalized);
        }
        const QString configured = value(QStringLiteral("general"),
            QStringLiteral("capture_input"));
        if (uniqueConnections.size() == 1)
        {
            captureConnection->addItem(uniqueConnections.front(),
                uniqueConnections.front());
            captureConnection->setCurrentIndex(0);
            captureConnection->setEnabled(false);
            captureConnection->setToolTip(
                QStringLiteral("This capture device exposes only one input connection."));
            return;
        }

        captureConnection->setEnabled(uniqueConnections.size() > 1);
        captureConnection->setToolTip(uniqueConnections.isEmpty() ?
            QStringLiteral("No input connections were discovered for this capture device.") :
            QStringLiteral("Choose the capture device input connection."));
        captureConnection->addItem(uniqueConnections.isEmpty() ?
            QStringLiteral("No inputs discovered") : QStringLiteral("Device default"),
            QString());
        for (const QString& connection : uniqueConnections)
            captureConnection->addItem(connection, connection);
        if (!configured.isEmpty())
        {
            int index = captureConnection->findData(configured, Qt::UserRole,
                Qt::MatchFixedString);
            if (index < 0)
            {
                captureConnection->addItem(
                    QStringLiteral("%1 (unavailable)").arg(configured), configured);
                index = captureConnection->count() - 1;
            }
            captureConnection->setCurrentIndex(index);
        }
    };
    updateCaptureConnections(captureDevice->currentText());
    connect(captureDevice, &QComboBox::currentTextChanged, this,
        updateCaptureConnections);
    connect(captureConnection, qOverload<int>(&QComboBox::activated), this,
        [this, captureConnection](int index)
    {
        if (!document_ || index < 0) return;
        const QString selected = captureConnection->itemData(index).toString();
        if (selected.isEmpty()) document_->RemoveKnown("general", "capture_input");
        else document_->SetKnown("general", "capture_input",
            selected.toLocal8Bit().constData());
        markDirty();
    });
    hardwareForm->addRow(QStringLiteral("Input connection"), captureConnection);
    auto* behavior = new QWidget;
    auto* behaviorLayout = new QVBoxLayout(behavior);
    behaviorLayout->setContentsMargins(0, 0, 0, 0);
    behaviorLayout->setSpacing(8);
    behaviorLayout->addWidget(bindCheckField(QStringLiteral("Start fullscreen"), QStringLiteral("general"), QStringLiteral("fullscreen")));
    behaviorLayout->addWidget(bindCheckField(QStringLiteral("Windowed fullscreen"), QStringLiteral("general"), QStringLiteral("windowed_fullscreen_mode")));
    behaviorLayout->addWidget(bindCheckField(QStringLiteral("Start as Video Only"),
        QStringLiteral("general"), QStringLiteral("noui"),
        configuredBooleanValue(value(QStringLiteral("general"),
            QStringLiteral("no_ui")), false)));
    behaviorLayout->addWidget(bindCheckField(QStringLiteral("Start minimized"), QStringLiteral("general"), QStringLiteral("startminimized")));
    // Scene detection is the sole supported choice here. It is deliberately
    // opt-in: an absent value means off, and clearing the checkbox writes the
    // explicit false value. The basic correction and feature-disable switches
    // are retained for manual compatibility editing only.
    behaviorLayout->addWidget(bindCheckField(QStringLiteral("Scene detection"),
        QStringLiteral("general"), QStringLiteral("scene_detect"), false));

    auto* source = new QWidget;
    auto* sourceForm = new QFormLayout(source);
    sourceForm->setContentsMargins(0, 0, 0, 0);
    sourceForm->setVerticalSpacing(8);
	const bool hideLegacy = configuredBooleanValue(value(QStringLiteral("general"),
		QStringLiteral("hide_legacy_renderers")), true);
	const QStringList visibleRenderers = hideLegacy ? filteredRenderers_ : allRenderers_;
	persistDiscoveredDefault(QStringLiteral("renderer"), visibleRenderers);
    rendererChoice_ = bindChoiceField(QStringLiteral("general"),
        QStringLiteral("renderer"), allRenderers_.isEmpty() ?
            QStringList{ QString() } : allRenderers_,
        allRenderers_.isEmpty() ? QStringList{ QStringLiteral("No renderers discovered") } : QStringList{});
    for (int index = 0; index < rendererChoice_->count(); ++index)
        rendererChoice_->setItemData(index,
            rendererChoice_->itemData(index).toString(), kRendererNameRole);
    sourceForm->addRow(QStringLiteral("Renderer"), rendererChoice_);
    connect(rendererChoice_, qOverload<int>(&QComboBox::currentIndexChanged), this,
        [this] { refreshShaderCacheStatus(); });
    auto* hideLegacyRenderers = configuredCheck(
        QStringLiteral("Hide legacy renderers"), value(QStringLiteral("general"),
            QStringLiteral("hide_legacy_renderers")), true);
    hideLegacyRenderers->setObjectName(controlName(QStringLiteral("general"),
        QStringLiteral("hide_legacy_renderers")));
    hideLegacyRenderers->setEnabled(true);
    sourceForm->addRow(QString(), hideLegacyRenderers);
    connect(hideLegacyRenderers, &QCheckBox::toggled, this,
        [this](bool hide) { applyRendererVisibilityFilter(hide); });
    connect(hideLegacyRenderers, &QCheckBox::toggled, this,
        [this, hideLegacyRenderers](bool checked)
    {
        if (!document_) return;
        document_->SetKnown("general", "hide_legacy_renderers",
            checked ? "true" : "false");
        editOrder_[hideLegacyRenderers->objectName()] = ++editSerial_;
        dirty_ = true;
        if (effectSummary_)
            effectSummary_->setText(QStringLiteral(
                "Save required: Config renderer visibility"));
        if (saveButton_)
            saveButton_->setEnabled(configurationLoaded_ && validationValid_);
        if (applyButton_)
            applyButton_->setEnabled(configurationLoaded_ && validationValid_ && dirty_);
    });
    applyRendererVisibilityFilter(hideLegacy);
    prepareRendererPopup();
	auto* profileChangeDisplay = new QSpinBox;
	profileChangeDisplay->setObjectName(controlName(QStringLiteral("general"),
		QStringLiteral("profile_change_display_seconds")));
	profileChangeDisplay->setAccessibleName(
		QStringLiteral("Profile change display duration"));
	profileChangeDisplay->setRange(0, 60);
	profileChangeDisplay->setSuffix(QStringLiteral(" seconds"));
	profileChangeDisplay->setSpecialValueText(QStringLiteral("Off"));
	profileChangeDisplay->setToolTip(QStringLiteral(
		"How long profile selections remain visible, including the fade. Set 0 to never display them."));
	bool profileDisplayOk = false;
	const int configuredProfileDisplay = value(QStringLiteral("general"),
		QStringLiteral("profile_change_display_seconds")).toInt(&profileDisplayOk);
	profileChangeDisplay->setValue(profileDisplayOk ? configuredProfileDisplay : 5);
	connect(profileChangeDisplay, qOverload<int>(&QSpinBox::valueChanged), this,
		[this, profileChangeDisplay](int seconds)
	{
		if (!document_) return;
		document_->SetKnown("general", "profile_change_display_seconds",
			std::to_string(seconds));
		editOrder_[profileChangeDisplay->objectName()] = ++editSerial_;
		markDirty();
	});
	sourceForm->addRow(QStringLiteral("Profile display"),
		profileChangeDisplay);
	auto* scaleOsd = bindCheckField(QStringLiteral("Scale OSD with screen geometry"),
		QStringLiteral("general"), QStringLiteral("scale_osd"));
	scaleOsd->setToolTip(QStringLiteral(
		"Size the OSD from the active Screen aspect ratio and output resolution. For constant-image-height (CIH) projection, this compensates the optical zoom used to fill the screen. Movie cropping and software zoom do not change the reference size. Applies to VP Renderer overlays and madVR stats. Unticked, existing sizing is preserved."));
	sourceForm->addRow(QString(), scaleOsd);

    auto* statsOsdSize = new QSpinBox;
    statsOsdSize->setObjectName(controlName(QStringLiteral("general"),
        QStringLiteral("stats_osd_size_percent")));
    statsOsdSize->setAccessibleName(QStringLiteral("Stats OSD size"));
    statsOsdSize->setRange(NativeStatsOverlayPlacement::kMinimumStatsDisplayPercent,
        NativeStatsOverlayPlacement::kMaximumStatsDisplayPercent);
    statsOsdSize->setSingleStep(5);
    statsOsdSize->setSuffix(QStringLiteral("%"));
    statsOsdSize->setKeyboardTracking(false);
    statsOsdSize->setToolTip(QStringLiteral(
        "100% is the standard stats OSD size. Increase this percentage to enlarge the stats OSD while keeping its projected size consistent between Screen profiles. Only affects stats and its edge inset; profile and sweep notices keep their own sizes. Requires Scale OSD with screen geometry."));
    const float configuredStatsSize = StatsOsdSettings::ParseSizePercent(
        value(QStringLiteral("general"), QStringLiteral("stats_osd_size_percent")).toStdString());
    // Saved fractional calibration remains untouched until this control is
    // actually edited; rounding its display must not rewrite the document.
    statsOsdSize->setValue(StatsOsdSettings::UiPercentFromCalibration(configuredStatsSize));
    statsOsdSize->setEnabled(scaleOsd->isChecked());
    connect(scaleOsd, &QCheckBox::toggled, statsOsdSize, &QWidget::setEnabled);
    connect(statsOsdSize, qOverload<int>(&QSpinBox::valueChanged), this,
        [this, statsOsdSize](int percent)
    {
        if (!document_) return;
        const float calibration = StatsOsdSettings::CalibrationFromUiPercent(percent);
        document_->SetKnown("general", "stats_osd_size_percent",
            QString::number(calibration, 'g', 12).toStdString());
        editOrder_[statsOsdSize->objectName()] = ++editSerial_;
        markDirty();
    });
    sourceForm->addRow(QStringLiteral("Stats OSD size"), statsOsdSize);

    auto* input = new QWidget;
    auto* inputForm = new QFormLayout(input);
    inputForm->setContentsMargins(0, 0, 0, 0);
    inputForm->setVerticalSpacing(8);
    inputForm->addRow(QStringLiteral("Video conversion"), bindChoiceField(QStringLiteral("general"),
        QStringLiteral("video_conversion"), { QString(), QStringLiteral("V210_TO_P010") },
        { QStringLiteral("Disabled"), QStringLiteral("V210 to P010") }));
    inputForm->addRow(QStringLiteral("Container color space"), bindChoiceField(QStringLiteral("general"),
        QStringLiteral("container_colorspace"),
        { QString(), QStringLiteral("BT2020"), QStringLiteral("P3_D65"), QStringLiteral("P3_DCI"),
          QStringLiteral("P3_D60"), QStringLiteral("REC709"), QStringLiteral("REC601_525"), QStringLiteral("REC601_625") },
        { QStringLiteral("Follow input") }));
    inputForm->addRow(QStringLiteral("HDR color space"), bindChoiceField(QStringLiteral("general"),
        QStringLiteral("hdr_colorspace"),
        { QStringLiteral("FOLLOW_INPUT"), QStringLiteral("FOLLOW_INPUT_LLDV"),
          QStringLiteral("FOLLOW_CONTAINER"), QStringLiteral("BT2020"), QStringLiteral("P3"), QStringLiteral("REC709") },
        { QStringLiteral("Follow input"), QStringLiteral("Follow input (LLDV)"),
          QStringLiteral("Follow container"), QStringLiteral("BT.2020"), QStringLiteral("P3"), QStringLiteral("Rec. 709") }));
    inputForm->addRow(QStringLiteral("HDR luminance"), bindChoiceField(QStringLiteral("general"),
        QStringLiteral("hdr_luminance"),
        { QStringLiteral("FOLLOW_INPUT"), QStringLiteral("FOLLOW_INPUT_LLDV"), QStringLiteral("HDR_LUMINANCE_USER") },
        { QStringLiteral("Follow input"), QStringLiteral("Follow input (LLDV)"), QStringLiteral("User values") }));

    cards->addCard(createCard(QStringLiteral("Hardware"),
        QStringLiteral("Capture selection used when VP starts."), hardware));
    cards->addCard(createCard(QStringLiteral("General behavior"),
        QStringLiteral("How VideoProcessor opens and prepares a source."), behavior));
    cards->addCard(createCard(QStringLiteral("Renderer"),
        QStringLiteral("Choose the output renderer and profile notifications."), source));
    cards->addCard(createCard(QStringLiteral("Input processing"),
        QStringLiteral("Shared source conversion and metadata defaults. Apply restarts the renderer; renderer pages may override each value."), input));
    return createPage(QStringLiteral("General"), QStringLiteral("Choose how VideoProcessor starts and which hardware it uses."), cards);
}

QWidget* ConfigEditorWindow::createDisplayPage()
{
    return createProfilePage(QStringLiteral("Display"),
        QStringLiteral("Choose a playback monitor for each profile, with refresh-rate behavior and optional complete output modes."),
        QStringLiteral("output_display"));
}

QString ConfigEditorWindow::legacySubtitleHdrValue(const QString& key) const
{
                    QString legacy;
                    for (const QString& root : {QStringLiteral("vprenderer.viewport"),QStringLiteral("vprenderer.zoom")}) {
                        const auto sections=profileSections(root);
                        if (sections.isEmpty()) continue;
                        QString selected=sections.front();
                        for (const auto& binding : activeProfileLists_)
                            if (binding.sectionPrefix==root)
                                for (int i=0;i<binding.list->count();++i)
                                    if (binding.list->item(i)->data(ActiveProfileRole).toBool())
                                        selected=binding.list->item(i)->data(Qt::UserRole).toString();
                        QString configured=value(selected,key);
                        if (configured.isEmpty()) configured=value(sections.front(),key);
                        if (!configured.isEmpty()) legacy=configured;
                    }
                    if (!legacy.isEmpty()) return legacy;
                    if (key==QStringLiteral("hdr_peak_analysis_height_percent")) return QStringLiteral("75");
                    if (key==QStringLiteral("hdr_peak_analysis_position")) return QStringLiteral("top");
                    return QStringLiteral("false");
}

QWidget* ConfigEditorWindow::createProfilePage(const QString& title, const QString& description,
    const QString& sectionPrefix)
{
    const auto legacyPresetCompatibility = [this] {
        if (!document_) return false;
        for (const auto& section : document_->SectionNames()) {
            const auto normalized = ConfigFile::NormalizeName(section);
            if (normalized != "vprenderer" && normalized.rfind("vprenderer.", 0) != 0) continue;
            const auto preset = QualityProfileMigration::Lower(document_->Get(section.c_str(), "quality"));
            if ((!preset.empty() && preset != "high") || !document_->Get(section.c_str(), "deband").empty()) return true;
        }
        return false;
    };

    // A short-lived Color Config split placed the SDR white/black targets in
    // the wrong group. Restore them to the matching Rendering profile in the
    // pending document. The disk file changes only after the user explicitly
    // applies the editor changes.
    if (configurationLoaded_ && document_ &&
        sectionPrefix == QStringLiteral("vprenderer"))
    {
        const QStringList luminanceKeys = {
            QStringLiteral("sdr_target_nits"),
            QStringLiteral("sdr_black_nits")
        };
        bool migrated = false;
        for (const QString& renderingSection : profileSections(
            QStringLiteral("vprenderer")))
        {
            const QString suffix = renderingSection == QStringLiteral("vprenderer") ?
                QStringLiteral("Default") :
                renderingSection.mid(QStringLiteral("vprenderer.").size());
            const QString colorSection =
                QStringLiteral("vprenderer.color.%1").arg(suffix);
            for (const QString& key : luminanceKeys)
            {
                const QString configured = value(colorSection, key);
                if (configured.isEmpty()) continue;
                if (value(renderingSection, key).isEmpty())
                    document_->SetKnown(renderingSection.toStdString(),
                        key.toStdString().c_str(),
                        configured.toLocal8Bit().constData());
                document_->RemoveKnown(colorSection.toStdString(),
                    key.toStdString().c_str());
                migrated = true;
            }
        }
        if (migrated)
        {
            dirty_ = true;
            hasPendingMigrations_ = true;
        }
    }

    // Literal roots are the legacy unnamed form. Profiles in the editor are
    // named and their file order alone selects the default, so migrate a root
    // to a unique generated name in the pending document. Disk is unchanged
    // until the user explicitly saves.
    const bool rendererOwnsInputPolicy = sectionPrefix == QStringLiteral("vprenderer") &&
        ( !value(sectionPrefix, QStringLiteral("video_conversion")).isEmpty() ||
          !value(sectionPrefix, QStringLiteral("container_colorspace")).isEmpty() ||
          !value(sectionPrefix, QStringLiteral("hdr_colorspace")).isEmpty() ||
          !value(sectionPrefix, QStringLiteral("hdr_luminance")).isEmpty() );
    // Do not hide an ambiguous Base identity by silently renaming its root.
    // Retain both sections so shared validation can request an explicit rename.
    if (configurationLoaded_ && document_ && !rendererOwnsInputPolicy &&
        !profileSections(sectionPrefix).contains(sectionPrefix + QStringLiteral(".base"), Qt::CaseInsensitive) &&
        profileSections(sectionPrefix).contains(sectionPrefix, Qt::CaseInsensitive))
    {
        const QStringList before = profileSections(sectionPrefix);
        QString renamed = sectionPrefix + QStringLiteral(".profile_1");
        int suffix = 2;
        while (before.contains(renamed, Qt::CaseInsensitive))
            renamed = sectionPrefix + QStringLiteral(".profile_%1").arg(suffix++);
        if (document_->RenameSection(sectionPrefix.toStdString(), renamed.toStdString()))
        {
            QStringList ordered = before;
            ordered[ordered.indexOf(sectionPrefix, 0, Qt::CaseInsensitive)] = renamed;
            const QString newDefault = ordered.front();
            if (newDefault != renamed)
            {
                QStringList defaultOnlyKeys;
                for (const QString& key : defaultOnlyKeys)
                {
                    const QString configured = value(renamed, key);
                    if (configured.isEmpty()) continue;
                    const std::string keyText = key.toStdString();
                    document_->RemoveKnown(renamed.toStdString(), keyText.c_str());
                    document_->SetKnown(newDefault.toStdString(), keyText.c_str(), configured.toLocal8Bit().constData());
                }
            }
            dirty_ = true;
            hasPendingMigrations_ = true;
        }
    }

    // Fold legacy queue ownership into the first ordered queue profile in the
    // pending document. Compatibility readers remain in place for old files,
    // but every save from this editor uses [queue.*] exclusively.
    if (configurationLoaded_ && document_ && sectionPrefix == QStringLiteral("queue"))
    {
        const QStringList queues = profileSections(sectionPrefix);
        if (!queues.isEmpty())
        {
            const QString baseline = queues.front();
            bool migrated = false;
            auto migrate = [this, &baseline, &migrated](const QString& oldSection,
                const QString& oldKey, const QString& newKey)
            {
                const QString legacy = value(oldSection, oldKey);
                if (legacy.isEmpty()) return;
                if (value(baseline, newKey).isEmpty())
                    document_->SetKnown(baseline.toStdString(),
                        newKey.toStdString().c_str(), legacy.toLocal8Bit().constData());
                document_->RemoveKnown(oldSection.toStdString(),
                    oldKey.toStdString().c_str());
                migrated = true;
            };
            migrate(QStringLiteral("queue_recovery"),
                QStringLiteral("reset_after_render_restart_seconds"),
                QStringLiteral("reset_after_render_restart_seconds"));
            migrate(QStringLiteral("queue_recovery"),
                QStringLiteral("reset_queue_too_large_percent"),
                QStringLiteral("reset_queue_too_large_percent"));
            migrate(QStringLiteral("directshow"),
                QStringLiteral("presentation_lead_frames"),
                QStringLiteral("lead_frames"));
            migrate(QStringLiteral("command_line"),
                QStringLiteral("queue_size"), QStringLiteral("queue_size"));
            for (const QString& queueSection : queues)
            {
                const QString legacy = value(queueSection,
                    QStringLiteral("steady_reserve_frames"));
                if (legacy.isEmpty()) continue;
                if (value(queueSection, QStringLiteral("target_frames")).isEmpty())
                    document_->SetKnown(queueSection.toStdString(), "target_frames",
                        legacy.toLocal8Bit().constData());
                document_->RemoveKnown(queueSection.toStdString(),
                    "steady_reserve_frames");
                migrated = true;
            }
            if (migrated) markDirty();
        }
    }
    struct Field
    {
        QString key;
        QWidget* widget = nullptr;
        enum Kind { Text, Boolean, SdrGamma, Choice, Integer, DvMode } kind = Text;
        double displayScale = 1.0;
    };
    struct State { QString section; bool loading = false; };
    struct QueuePolicy
    {
        const char* id;
        const char* label;
        const char* summary;
        int capacity;
        int lead;
        int target;
    };
    static constexpr QueuePolicy queuePolicies[] = {
        { "low_latency", "Low latency", "Keeps at most two VP queue frames; targets one frame.", 2, 0, 1 },
        { "balanced", "Balanced", "Uses a moderate queue for ordinary playback.", 16, 3, 2 },
        { "reliable", "Reliable", "Uses a larger queue for the most resilient playback.", 32, 4, 3 },
    };
    auto state = std::make_shared<State>();
    auto fields = std::make_shared<std::vector<Field>>();
    std::function<void()> updateOutputCompatibility = [] {};
    std::function<void()> updateToneControls = [] {};
    std::function<void()> updateDvModeControls = [] {};
    QWidget* dvModeControls = nullptr;
    QRadioButton* dvLldvMode = nullptr;
    ToneChartPanel* toneCharts = nullptr;
    // Tone Mapping only: what a save must write so that no profile
    // inherits from the default profile (see the note on that page).
    struct RenderingFreezeWrite { QString section, key, value; bool frozen = false; };
    std::function<std::vector<RenderingFreezeWrite>()> renderingFreezePlan;
    std::function<void()> refreshNoInheritanceNote = [] {};
    QLabel* noInheritanceNote = nullptr; // placed under the page title
    // Tone Mapping only: fill every profile when the page is built, and
    // grey only the values at their unset meaning.
    std::function<void()> fillRenderingProfiles;
    std::function<void()> restyleRenderingFields = [] {};

    auto* splitter = new AdaptiveProfileWorkspace;

    auto* listContent = new QWidget;
    auto* listLayout = new QVBoxLayout(listContent);
    listLayout->setContentsMargins(0, 0, 0, 0);
    listLayout->setSpacing(8);
    auto* add = new QPushButton(QStringLiteral("+ Add profile"));
    add->setObjectName(controlName(sectionPrefix, QStringLiteral("add_profile")));
    listLayout->addWidget(add);
    auto* actions = new QHBoxLayout;
    auto* remove = new QPushButton(QStringLiteral("Remove"));
    auto* up = new QPushButton(QStringLiteral("Move up"));
    auto* down = new QPushButton(QStringLiteral("Move down"));
    remove->setObjectName(controlName(sectionPrefix, QStringLiteral("remove_profile")));
    up->setObjectName(controlName(sectionPrefix, QStringLiteral("move_up")));
    down->setObjectName(controlName(sectionPrefix, QStringLiteral("move_down")));
    remove->setProperty("danger", true);
    actions->addWidget(remove);
    actions->addWidget(up);
    actions->addWidget(down);
    listLayout->addLayout(actions);
    auto* list = new QListWidget;
    list->setObjectName(controlName(sectionPrefix, QStringLiteral("profiles")));
    list->setAccessibleName(QStringLiteral("%1 profiles").arg(title));
    list->setAccessibleDescription(
        QStringLiteral("Ordered profiles. The first profile is the default. Use the buttons or drag to reorder."));
    list->setDragDropMode(QAbstractItemView::InternalMove);
    list->setDefaultDropAction(Qt::MoveAction);
    list->setDragDropOverwriteMode(false);
    const bool showsActiveProfile = ProfileGroups::ForSection(sectionPrefix.toStdString()) != nullptr;
    if (showsActiveProfile)
    {
        list->setItemDelegate(new ProfileStateItemDelegate(list));
        activeProfileLists_.push_back({ list, sectionPrefix });
    }
    installProfileContextMenu(list, sectionPrefix);
    listLayout->addWidget(list, 1);

    auto* detail = new QWidget;
    auto* detailLayout = new QVBoxLayout(detail);
    detailLayout->setContentsMargins(0, 0, 0, 0);
    detailLayout->setSpacing(12);
    auto* selectedTitle = new QLabel(QStringLiteral("Profile"));
    selectedTitle->setObjectName(controlName(sectionPrefix,
        QStringLiteral("selected_profile_status")));
    selectedTitle->setProperty("cardTitle", true);
    selectedTitle->setWordWrap(true);
    detailLayout->addWidget(selectedTitle);
    if (showsActiveProfile)
        activeProfileLists_.back().selectedTitle = selectedTitle;
    auto* name = new QLineEdit;
    name->setObjectName(controlName(sectionPrefix, QStringLiteral("name")));
    detailLayout->addWidget(fieldWithHelp(QStringLiteral("Name"), name,
        QStringLiteral("The first profile in the list is the default; list order determines precedence.")));
    auto* shortcut = new QLineEdit;
    shortcut->setObjectName(controlName(sectionPrefix, QStringLiteral("shortcut")));
    detailLayout->addWidget(fieldWithHelp(QStringLiteral("Shortcut key"), shortcut,
        QStringLiteral("Optional. Activates this profile in addition to its rule.")));
    auto* cycleShortcut = new QLineEdit;
    cycleShortcut->setObjectName(controlName(sectionPrefix, QStringLiteral("cycle_shortcut")));
    detailLayout->addWidget(fieldWithHelp(QStringLiteral("Cycle shortcut key"), cycleShortcut,
        QStringLiteral("Optional. Cycles through profiles that use the same key, in list order.")));
    auto* useRule = new QCheckBox(QStringLiteral("Use rule"));
    useRule->setObjectName(controlName(sectionPrefix, QStringLiteral("use_rule")));
    detailLayout->addWidget(useRule);
    auto* rule = new QPlainTextEdit;
    rule->setObjectName(controlName(sectionPrefix, QStringLiteral("when")));
    rule->setPlaceholderText(QStringLiteral("${key} == \"F2\""));
    rule->setMaximumBlockCount(3);
    rule->setMinimumHeight(72);
    rule->setMaximumHeight(96);
    auto* ruleField = fieldWithHelp(QStringLiteral("When should VP use this profile?"), rule,
        sectionPrefix == QStringLiteral("vprenderer")
            ? tr("VP checks this rule at startup and when its inputs change. Combine state values and screen selections with && (and) or || (or).")
            : QStringLiteral("Optional source-condition rule. Example: ${renderer} ~= \"VP Renderer\" && ${source_rate} <= 30. ~= matches a literal substring (case-insensitive for renderer names). Use one non-empty quoted string with a text variable, not a number, Boolean, or ${key}. Parentheses group conditions; ! negates, then && binds before ||. Active profiles can still be selected manually when their rule is false."));
    if (sectionPrefix == QStringLiteral("vprenderer"))
    {
        rule->setPlaceholderText(QStringLiteral("${state.lamp} == \"low\" && ${screen_config} == \"Scope\""));
        auto* button = createStateConditionButton(rule);
        ruleField->layout()->addWidget(button);
        ruleField->layout()->setAlignment(button, Qt::AlignLeft);
    }
    detailLayout->addWidget(ruleField);

    auto* profileFields = new QWidget;
    auto* profileFieldsLayout = new QVBoxLayout(profileFields);
    profileFieldsLayout->setContentsMargins(0, 8, 0, 0);
    profileFieldsLayout->setSpacing(8);
    QFormLayout* form = nullptr;
    const auto profileFieldLabel = [&form](QWidget* field) -> QWidget* {
        while (form && field) {
            if (auto* label = form->labelForField(field)) return label;
            field = field->parentWidget();
        }
        return nullptr;
    };
    auto createForm = [] (QWidget* parent)
    {
        auto* created = new QFormLayout(parent);
        created->setContentsMargins(0, 0, 0, 0);
        created->setHorizontalSpacing(18);
        created->setVerticalSpacing(8);
        return created;
    };
    auto addPlainForm = [&]
    {
        auto* content = new QWidget;
        profileFieldsLayout->addWidget(content);
        return createForm(content);
    };
    auto addCollapsibleSection = [&](const QString& id, const QString& heading,
        const QString& description, bool expanded)
    {
        const QString sectionObjectPrefix = sectionPrefix == QStringLiteral("vprenderer.viewport") ?
            QStringLiteral("screenSection") :
            (sectionPrefix == QStringLiteral("vprenderer.zoom") ?
                QStringLiteral("zoomSection") : (sectionPrefix == QStringLiteral("vprenderer.subtitles") ?
                QStringLiteral("subtitleSection") : QStringLiteral("rendererSection")));
        auto* section = new QWidget(profileFields);
        auto* sectionLayout = new QVBoxLayout(section);
        sectionLayout->setContentsMargins(0, 0, 0, 0);
        sectionLayout->setSpacing(5);
        auto* toggle = new QToolButton;
        toggle->setObjectName(QStringLiteral("%1.%2").arg(sectionObjectPrefix, id));
        toggle->setText(heading);
        toggle->setProperty("profileSection", true);
        toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        toggle->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
        toggle->setCheckable(true);
        toggle->setChecked(expanded);
        toggle->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        toggle->setAccessibleDescription(
            QStringLiteral("Expand or collapse the %1 settings.").arg(heading));
        sectionLayout->addWidget(toggle);
        auto* content = new QWidget(section);
        content->setObjectName(QStringLiteral("%1.%2.content").arg(sectionObjectPrefix, id));
        auto* contentLayout = new QVBoxLayout(content);
        contentLayout->setContentsMargins(12, 4, 4, 8);
        contentLayout->setSpacing(7);
        if (!description.isEmpty()) contentLayout->addWidget(helpLabel(description));
        auto* formContent = new QWidget;
        QFormLayout* sectionForm = createForm(formContent);
        contentLayout->addWidget(formContent);
        sectionLayout->addWidget(content);
        // The content must be parented and attached before it can be made
        // visible. Calling setVisible(true) while it is parentless promotes it
        // to a temporary native top-level window on Windows.
        content->setVisible(expanded);
        connect(toggle, &QToolButton::toggled, this, [toggle, content](bool open)
        {
            content->setVisible(open);
            toggle->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
        });
        profileFieldsLayout->addWidget(section);
        return sectionForm;
    };
    if (sectionPrefix != QStringLiteral("vprenderer") &&
        sectionPrefix != QStringLiteral("vprenderer.color") &&
        sectionPrefix != QStringLiteral("vprenderer.viewport") &&
        sectionPrefix != QStringLiteral("vprenderer.zoom") &&
        sectionPrefix != QStringLiteral("vprenderer.motion"))
        form = addPlainForm();
    QCheckBox* sdrGammaEnabled = nullptr;
    QLabel* sdrGammaStatus = nullptr;
    QPushButton* sdrGammaInherit = nullptr;
    QComboBox* desiredSdrGamma = nullptr;
    QComboBox* combinedSdrResponse = nullptr;
    QCheckBox* anamorphicEnabled = nullptr;
    QLineEdit* anamorphicValue = nullptr;
	QComboBox* hdrAnalysisMode = nullptr;
	QCheckBox* pictureOnlyHdrAnalysis = nullptr;
	QCheckBox* motionCompensatedHdrAnalysis = nullptr;
	QLineEdit* hdrAnalysisHeight = nullptr;
	QComboBox* hdrAnalysisPosition = nullptr;
	QRadioButton* outputDisplayAuto = nullptr;
	QRadioButton* outputDisplayAdvanced = nullptr;
	QWidget* outputDisplayAdvancedFields = nullptr;
	QListWidget* outputDisplayModesList = nullptr;
	QCheckBox* outputDisplayRestore = nullptr;
	QComboBox* outputDisplayPreviewRate = nullptr;
	QCheckBox* outputDisplayPreviewInterlaced = nullptr;
	QLabel* outputDisplayAvailability = nullptr;
	QLabel* outputDisplayPreview = nullptr;
	QPushButton* outputDisplayRefreshAvailability = nullptr;
	auto outputDisplayAvailableModes =
		std::make_shared<std::vector<DisplayOutputMode>>();
	auto outputDisplayAvailabilityKnown = std::make_shared<bool>(false);
	std::function<void()> refreshOutputDisplayPresentation = [] {};
    std::function<void()> requestOutputDisplayAvailability = [] {};
    auto outputDisplayAvailabilityMessage = std::make_shared<QString>();
    auto outputDisplayPreferredResolution = std::make_shared<QSize>();
    auto outputDisplayRequestGeneration = std::make_shared<quint64>(0);
    auto outputDisplayQueryInFlight = std::make_shared<bool>(false);
    auto outputDisplayQueryPending = std::make_shared<bool>(false);






    const int fixedUnitFieldWidth = QLineEdit().sizeHint().width();
    const auto deprecatedViewportAlias = [sectionPrefix](const QString& key) -> QString
    {
        if (sectionPrefix != QStringLiteral("vprenderer.viewport")) return {};
        if (key == QStringLiteral("screen_aspect")) return QStringLiteral("scope_screen_aspect");
        if (key == QStringLiteral("automatic_crop")) return QStringLiteral("scope_automatic_crop");
        if (key == QStringLiteral("subtitle_fit")) return QStringLiteral("scope_subtitle_fit");
        if (key == QStringLiteral("subtitle_hold_seconds")) return QStringLiteral("scope_subtitle_hold_seconds");
        if (key == QStringLiteral("subtitle_engage_drift_ms")) return QStringLiteral("scope_subtitle_engage_drift_ms");
        if (key == QStringLiteral("subtitle_release_drift_ms")) return QStringLiteral("scope_subtitle_release_drift_ms");
        if (key == QStringLiteral("subtitle_padding_pixels")) return QStringLiteral("scope_subtitle_padding_pixels");
        return {};
    };
    auto addText = [&](const QString& label, const QString& key,
        const QString& unit = {}, double displayScale = 1.0)
    {
        auto* edit = new QLineEdit;
        edit->setObjectName(controlName(sectionPrefix, key));
        edit->setAccessibleName(label);
        if (!unit.isEmpty()) edit->setAccessibleDescription(
            QStringLiteral("Value in %1.").arg(unit));
        QWidget* control = edit;
        if (!unit.isEmpty())
        {
            auto* row = new QWidget;
            auto* rowLayout = new QHBoxLayout(row);
            rowLayout->setContentsMargins(0, 0, 0, 0);
            rowLayout->setSpacing(8);
            edit->setFixedWidth(fixedUnitFieldWidth);
            edit->setAlignment(Qt::AlignRight);
            rowLayout->addWidget(edit);
            auto* unitLabel = new QLabel(unit);
            unitLabel->setObjectName(controlName(sectionPrefix, key) + QStringLiteral(".unit"));
            rowLayout->addWidget(unitLabel);
            rowLayout->addStretch();
            control = row;
        }
        form->addRow(label, control);
        fields->push_back({ key, edit, Field::Text, displayScale });
        connect(edit, &QLineEdit::textChanged, this,
            [this, state, key, sectionPrefix, deprecatedViewportAlias,
                displayScale, edit](const QString& text)
        {
            if (state->loading || state->section.isEmpty() || !document_) return;
            // Text inherited from the default profile is deliberately muted.
            // As soon as the operator types an override, update that state
            // immediately instead of leaving the new value looking inherited
            // until they reselect the profile.
            const bool inherited = text.trimmed().isEmpty() &&
                state->section != sectionPrefix;
            if (edit->property("inherited").toBool() != inherited)
            {
                edit->setProperty("inherited", inherited);
                edit->style()->unpolish(edit);
                edit->style()->polish(edit);
            }
            const QString alias = deprecatedViewportAlias(key);
            if (!alias.isEmpty())
                document_->RemoveKnown(state->section.toStdString(), alias.toStdString().c_str());
			if (text.trimmed().isEmpty())
				document_->RemoveKnown(state->section.toStdString(),
					key.toStdString().c_str());
			else
            {
                QString stored = text.trimmed().compare(
                    QStringLiteral("Auto"), Qt::CaseInsensitive) == 0 ?
                    QStringLiteral("AUTO") : text;
                if (displayScale != 1.0)
                {
                    bool ok = false;
                    const double displayed = text.trimmed().toDouble(&ok);
                    if (ok)
                        stored = QString::number(displayed / displayScale,
                            'g', 12);
                }
                document_->SetKnown(state->section.toStdString(), key.toStdString().c_str(), stored.toLocal8Bit().constData());
            }
            markDirty();
        });
        return edit;
    };
    auto addBoolean = [&](const QString& label, const QString& key)
    {
        auto* check = new QCheckBox;
        check->setObjectName(controlName(sectionPrefix, key));
        check->setAccessibleName(label);
        check->setTristate(false);
        form->addRow(label, check);
        fields->push_back({ key, check, Field::Boolean });
        connect(check, &QCheckBox::toggled, this,
            [this, state, key, deprecatedViewportAlias, check](bool checked)
        {
            if (state->loading || state->section.isEmpty() || !document_) return;
            if (check->property("inherited").toBool())
            {
                check->setProperty("inherited", false);
                check->style()->unpolish(check);
                check->style()->polish(check);
            }
            const QString alias = deprecatedViewportAlias(key);
            if (!alias.isEmpty())
                document_->RemoveKnown(state->section.toStdString(), alias.toStdString().c_str());
            document_->SetKnown(state->section.toStdString(), key.toStdString().c_str(), checked ? "true" : "false");
            markDirty();
        });
		return check;
    };
    auto addChoice = [&](const QString& label, const QString& key,
        const QStringList& choices, bool allowInherited = true)
    {
        auto* combo = new QComboBox;
        combo->setObjectName(controlName(sectionPrefix, key));
        combo->setAccessibleName(label);
        combo->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        combo->setMinimumContentsLength(0);
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        if (allowInherited)
            combo->addItem(QStringLiteral("Inherited / not set"), QString());
        for (const QString& choice : choices)
            combo->addItem(friendlyChoiceLabel(choice), choice);
        auto* choiceRow = new QWidget;
        auto* choiceLayout = new QHBoxLayout(choiceRow);
        choiceLayout->setContentsMargins(0, 0, 0, 0);
        choiceLayout->setSpacing(6);
        choiceLayout->addWidget(combo, 1);
        auto* reset = new QPushButton(QStringLiteral("Reset"), choiceRow);
        reset->setAccessibleName(QStringLiteral("Reset override"));
        // Keep the styled text and padding visible at every font/DPI size.
        reset->setStyleSheet(QStringLiteral("QPushButton { padding: 0 6px; }"));
        reset->setMinimumWidth(56);
        reset->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        reset->setObjectName(combo->objectName() + QStringLiteral(".reset_override"));
        reset->setToolTip(QStringLiteral("Remove this setting's override and follow the inherited or built-in value."));
        reset->setVisible(allowInherited);
        choiceLayout->addWidget(reset);
        form->addRow(label, choiceRow);
        fields->push_back({ key, combo, Field::Choice });
        connect(reset, &QPushButton::clicked, this, [this, state, key, combo, reset, sectionPrefix] {
            if (state->loading || state->section.isEmpty() || !document_) return;
            const auto previousTransport = outputTransportSelections();
            document_->RemoveKnown(state->section.toStdString(), key.toStdString().c_str());
            state->loading = true;
            const QString resolved = combo->property("resetValue").toString();
            combo->setCurrentIndex(combo->findData(resolved, Qt::UserRole, Qt::MatchFixedString));
            combo->setProperty("effectiveValue", resolved);
            combo->setProperty("inherited", true);
            state->loading = false;
            reset->setEnabled(false);
            if (sectionPrefix == QStringLiteral("vprenderer.color") &&
                (key == QStringLiteral("output_range") || key == QStringLiteral("output_transport_gamma")))
                synchronizeLimitedTransportFlags(previousTransport, state->section);
            markDirty();
            refreshRendererAutoStatus();
            refreshCalibrationControls();
        });
        connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this, state, key, combo, sectionPrefix](int index)
        {
            if (state->loading || state->section.isEmpty() || !document_ || index < 0) return;
            const auto previousTransport = outputTransportSelections();
            const QString selected = combo->itemData(index).toString();
            const bool inherited = selected.isEmpty() &&
                state->section != sectionPrefix;
            if (combo->property("inherited").toBool() != inherited)
            {
                combo->setProperty("inherited", inherited);
                combo->style()->unpolish(combo);
                combo->style()->polish(combo);
            }
            const bool canonicalDebanding =
                sectionPrefix == QStringLiteral("vprenderer") &&
                key == QStringLiteral("deband_strength");
            // deband_strength is the single canonical control. Preserve
            // reading the legacy deband toggle, but never write both keys
            // from the editor because they have overlapping semantics.
            if (canonicalDebanding)
                document_->RemoveKnown(state->section.toStdString(), "deband");
            if (selected.isEmpty()) document_->RemoveKnown(state->section.toStdString(), key.toStdString().c_str());
            else
            {
                document_->SetKnown(state->section.toStdString(), key.toStdString().c_str(), selected.toLocal8Bit().constData());
            }
            if (sectionPrefix == QStringLiteral("vprenderer.color") &&
                (key == QStringLiteral("output_range") || key == QStringLiteral("output_transport_gamma")))
                synchronizeLimitedTransportFlags(previousTransport, state->section);
            if (auto* reset = combo->parentWidget()->findChild<QPushButton*>(combo->objectName() + QStringLiteral(".reset_override")))
                reset->setEnabled(!selected.isEmpty());
            markDirty();
            refreshLimitedTransportControls();
        });
        connect(combo, qOverload<int>(&QComboBox::activated), this, [this, state, key, combo, reset](int index) {
            if (state->loading || state->section.isEmpty() || !document_ || index < 0) return;
            const QString selected = combo->itemData(index).toString();
            if (selected.isEmpty()) return;
            document_->SetKnown(state->section.toStdString(), key.toStdString().c_str(), selected.toStdString());
            combo->setProperty("inherited", false);
            reset->setEnabled(true);
            markDirty();
        });
        if (sectionPrefix == QStringLiteral("vprenderer.color") &&
            (key == QStringLiteral("output_range") || key == QStringLiteral("output_transport_gamma")))
            connect(combo, qOverload<int>(&QComboBox::activated), this, [this, state](int)
            {
                if (state->loading || state->section.isEmpty()) return;
                synchronizeLimitedTransportFlags(outputTransportSelections(), state->section);
                refreshLimitedTransportControls();
                markDirty();
            });
        return combo;
    };
    const auto addRendererAutoStatus = [this, &form, sectionPrefix](
        const QString& key, QWidget* control)
    {
        if ((sectionPrefix != QStringLiteral("vprenderer") &&
             sectionPrefix != QStringLiteral("vprenderer.scaling") &&
             sectionPrefix != QStringLiteral("vprenderer.color")) ||
            !form || !control)
            return;
        auto* status = helpLabel(QString());
        status->setObjectName(controlName(sectionPrefix, key) +
            QStringLiteral(".auto_status"));
        QFont statusFont = status->font();
        statusFont.setItalic(true);
        status->setFont(statusFont);
        status->setVisible(false);
        int row = -1;
        QFormLayout::ItemRole role = QFormLayout::SpanningRole;
        QWidget* fieldControl = control;
        while (fieldControl && row < 0)
        {
            form->getWidgetPosition(fieldControl, &row, &role);
            if (row < 0)
                fieldControl = fieldControl->parentWidget();
        }
        if (row < 0 || role != QFormLayout::FieldRole)
        {
            delete status;
            return;
        }
        auto* field = new QWidget;
        auto* fieldLayout = new QVBoxLayout(field);
        fieldLayout->setContentsMargins(0, 0, 0, 0);
        fieldLayout->setSpacing(2);
        form->removeWidget(fieldControl);
        fieldLayout->addWidget(fieldControl);
        fieldLayout->addWidget(status);
        form->setWidget(row, QFormLayout::FieldRole, field);
        rendererAutoStatusBindings_.push_back(
            { sectionPrefix, key, control, status });
        if (auto* combo = qobject_cast<QComboBox*>(control))
            connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this,
                [this](int) { refreshRendererAutoStatus(); });
        else if (auto* edit = qobject_cast<QLineEdit*>(control))
            connect(edit, &QLineEdit::textChanged, this,
                [this](const QString&) { refreshRendererAutoStatus(); });
    };
    auto addInteger = [&](const QString& label, const QString& key,
        int minimum, int maximum, const QString& unit)
    {
        auto* spin = new QSpinBox;
        spin->setObjectName(controlName(sectionPrefix, key));
        spin->setAccessibleName(label);
        if (!unit.isEmpty()) spin->setAccessibleDescription(
            QStringLiteral("Value in %1.").arg(unit));
        spin->setRange(minimum, maximum);
        spin->setButtonSymbols(QAbstractSpinBox::NoButtons);
        spin->setAlignment(Qt::AlignRight);
        spin->setFixedWidth(fixedUnitFieldWidth);
        if (key == QStringLiteral("reset_queue_too_large_percent"))
            spin->setToolTip(QStringLiteral(
                "Allowed range: 1-200%. Observed depth can exceed 100% because "
                "the complete queue path includes work outside nominal capacity."));
        QWidget* control = spin;
        if (!unit.isEmpty())
        {
            auto* row = new QWidget;
            auto* rowLayout = new QHBoxLayout(row);
            rowLayout->setContentsMargins(0, 0, 0, 0);
            rowLayout->setSpacing(8);
            rowLayout->addWidget(spin);
            auto* unitLabel = new QLabel(unit);
            unitLabel->setObjectName(controlName(sectionPrefix, key) +
                QStringLiteral(".unit"));
            rowLayout->addWidget(unitLabel);
            rowLayout->addStretch();
            control = row;
        }
        form->addRow(label, control);
        fields->push_back({ key, spin, Field::Integer });
        connect(spin, qOverload<int>(&QSpinBox::valueChanged), this,
            [this, state, key](int selected)
        {
            if (state->loading || state->section.isEmpty() || !document_) return;
            document_->SetKnown(state->section.toStdString(),
                key.toStdString().c_str(), std::to_string(selected));
            markDirty();
        });
    };

    if (sectionPrefix == QStringLiteral("output_display"))
    {
        monitorChoice_ = new QComboBox;
        monitorChoice_->setEditable(true);
        monitorChoice_->setInsertPolicy(QComboBox::NoInsert);
        monitorChoice_->setObjectName(QStringLiteral("config.output_display.monitor"));
        monitorChoice_->setAccessibleName(QStringLiteral("Monitor"));
        monitorChoice_->addItem(QStringLiteral("Windows primary monitor"), QStringLiteral("auto"));
        for (const auto& monitor : monitors_) monitorChoice_->addItem(monitor, monitor);
        form->addRow(QStringLiteral("Monitor"), monitorChoice_);
        form->addRow(QString(), helpLabel(QStringLiteral(
            "This profile uses the selected monitor for playback, available modes, and selection preview. "
            "A monitor can remain configured while disconnected.")));
        auto* switchRate = bindChoiceField(QStringLiteral("general"),
            QStringLiteral("switch_refresh_rate"),
            { QStringLiteral("never"), QStringLiteral("fullscreen_only"),
                QStringLiteral("always") },
            { QStringLiteral("Never"), QStringLiteral("Full Screen Only"),
                QStringLiteral("Always") });
        switchRate->setObjectName(QStringLiteral("config.general.switch_refresh_rate"));
        switchRate->setAccessibleName(QStringLiteral("Switch refresh rate"));
        form->addRow(QStringLiteral("Switch refresh rate"), switchRate);
        auto* everyRefresh = bindCheckField(
            QStringLiteral("Present on every display refresh"),
            QStringLiteral("general"), QStringLiteral("present_every_vsync"));
        everyRefresh->setToolTip(QStringLiteral(
            "VP Renderer only. Present at the display refresh rate, repeating the processed image "
            "when no new source frame is due. Does not blend frames or change source speed. "
            "Disabled by default. Apply restarts VP Renderer."));
        form->addRow(QStringLiteral("Presentation"), everyRefresh);
        auto* presentationDepth = new QSpinBox;
        presentationDepth->setObjectName(QStringLiteral("config.general.presentation_queue_depth"));
        presentationDepth->setAccessibleName(QStringLiteral("Presentation queue depth"));
        presentationDepth->setRange(1, 8);
        bool depthOk = false;
        const int savedDepth = value(QStringLiteral("general"),
            QStringLiteral("presentation_queue_depth")).toInt(&depthOk);
        presentationDepth->setValue(depthOk ? savedDepth : 2);
        presentationDepth->setToolTip(QStringLiteral(
            "VP Renderer only. Maximum pending presentations, including repeated pictures. "
            "Higher values can absorb short stalls but add latency. Independent of the capture Queue. "
            "Default 2. Apply restarts VP Renderer."));
        connect(presentationDepth, qOverload<int>(&QSpinBox::valueChanged), this,
            [this, presentationDepth](int depth) {
                if (!document_) return;
                document_->SetKnown("general", "presentation_queue_depth", std::to_string(depth));
                editOrder_[presentationDepth->objectName()] = ++editSerial_;
                markDirty();
            });
        form->addRow(QStringLiteral("Presentation queue depth"), presentationDepth);
        form->addRow(QString(), helpLabel(QStringLiteral(
            "Controls whether VP may change display timing during playback. "
            "Auto matches refresh rate only. Advanced also chooses an allowed "
            "progressive resolution.")));

        auto* policyRow = new QWidget;
        auto* policyLayout = new QHBoxLayout(policyRow);
        policyLayout->setContentsMargins(0, 0, 0, 0);
        policyLayout->setSpacing(24);
        outputDisplayAuto = new QRadioButton(QStringLiteral("Match refresh rate"));
        outputDisplayAuto->setObjectName(QStringLiteral("config.output_display.mode_policy.auto"));
        outputDisplayAdvanced = new QRadioButton(QStringLiteral("Advanced"));
        outputDisplayAdvanced->setObjectName(QStringLiteral("config.output_display.mode_policy.advanced"));
        auto* modePolicyGroup = new QButtonGroup(policyRow);
        modePolicyGroup->addButton(outputDisplayAuto);
        modePolicyGroup->addButton(outputDisplayAdvanced);
        policyLayout->addWidget(outputDisplayAuto);
        policyLayout->addWidget(outputDisplayAdvanced);
        policyLayout->addStretch();
        form->addRow(QStringLiteral("Mode selection"), policyRow);
        form->addRow(QString(), helpLabel(QStringLiteral(
            "Auto keeps the current desktop resolution and selects a safe "
            "refresh rate. Advanced chooses the first available mode from "
            "your ordered list that matches the source cadence. Exact cadence "
            "multiples and divisors follow, then other available allowed modes "
            "in list order. One entry means fixed output.")));

        outputDisplayAdvancedFields = new QWidget;
        auto* advancedLayout = new QVBoxLayout(outputDisplayAdvancedFields);
        advancedLayout->setContentsMargins(0, 4, 0, 0);
        advancedLayout->setSpacing(7);
        outputDisplayModesList = new QListWidget;
        outputDisplayModesList->setObjectName(QStringLiteral("config.output_display.allowed_modes"));
        outputDisplayModesList->setAccessibleName(QStringLiteral("Allowed display modes"));
        outputDisplayModesList->setAccessibleDescription(QStringLiteral(
            "Ordered progressive display modes. VP tries available choices in cadence order."));
        outputDisplayModesList->setMinimumHeight(96);
        outputDisplayModesList->setMaximumHeight(150);
        advancedLayout->addWidget(helpLabel(QStringLiteral(
            "Add complete progressive modes such as 3840x2160p23.976 or "
            "1920x1080p60. Entries stay listed when unavailable; only exact "
            "progressive DXGI or 32-bit GDI mode matches can be selected during playback.")));
        advancedLayout->addWidget(outputDisplayModesList);
        auto* modeButtons = new QHBoxLayout;
        auto* addMode = new QPushButton(QStringLiteral("Add mode"));
        addMode->setObjectName(QStringLiteral("config.output_display.add_mode"));
        auto* removeMode = new QPushButton(QStringLiteral("Remove"));
        removeMode->setObjectName(QStringLiteral("config.output_display.remove_mode"));
        auto* moveModeUp = new QPushButton(QStringLiteral("Move up"));
        moveModeUp->setObjectName(QStringLiteral("config.output_display.move_up"));
        auto* moveModeDown = new QPushButton(QStringLiteral("Move down"));
        moveModeDown->setObjectName(QStringLiteral("config.output_display.move_down"));
        modeButtons->addWidget(addMode);
        modeButtons->addWidget(removeMode);
        modeButtons->addStretch();
        modeButtons->addWidget(moveModeUp);
        modeButtons->addWidget(moveModeDown);
        advancedLayout->addLayout(modeButtons);

        outputDisplayRestore = new QCheckBox(QStringLiteral(
            "Restore previous display mode when VP stops"));
        outputDisplayRestore->setObjectName(QStringLiteral("config.output_display.restore_previous_mode"));
        advancedLayout->addWidget(outputDisplayRestore);

        auto* availabilityRow = new QWidget;
        auto* availabilityLayout = new QHBoxLayout(availabilityRow);
        availabilityLayout->setContentsMargins(0, 0, 0, 0);
        outputDisplayAvailability = helpLabel(QString());
        outputDisplayAvailability->setObjectName(QStringLiteral("config.output_display.availability"));
        outputDisplayRefreshAvailability = new QPushButton(QStringLiteral("Refresh availability"));
        outputDisplayRefreshAvailability->setObjectName(QStringLiteral("config.output_display.refresh_availability"));
        availabilityLayout->addWidget(outputDisplayAvailability, 1);
        availabilityLayout->addWidget(outputDisplayRefreshAvailability);
        advancedLayout->addWidget(availabilityRow);

        auto* previewBox = new QGroupBox(QStringLiteral("Selection preview"));
        previewBox->setObjectName(QStringLiteral("config.output_display.selection_preview"));
        auto* previewForm = new QFormLayout(previewBox);
        previewForm->setContentsMargins(10, 10, 10, 10);
        previewForm->setHorizontalSpacing(12);
        previewForm->setVerticalSpacing(6);
        outputDisplayPreviewRate = new QComboBox;
        outputDisplayPreviewRate->setObjectName(QStringLiteral("config.output_display.preview_rate"));
        const std::pair<const char*, const char*> previewRates[] = {
            { "23.976", "24000/1001" }, { "24", "24/1" }, { "25", "25/1" },
            { "29.97", "30000/1001" }, { "30", "30/1" }, { "50", "50/1" },
            { "59.94", "60000/1001" }, { "60", "60/1" }, { "120", "120/1" }
        };
        for (const auto& choice : previewRates)
            outputDisplayPreviewRate->addItem(QString::fromLatin1(choice.first),
                QString::fromLatin1(choice.second));
        outputDisplayPreviewInterlaced = new QCheckBox(QStringLiteral("Interlaced source"));
        outputDisplayPreviewInterlaced->setObjectName(QStringLiteral("config.output_display.preview_interlaced"));
        outputDisplayPreview = helpLabel(QString());
        outputDisplayPreview->setObjectName(QStringLiteral("config.output_display.preview_result"));
        previewForm->addRow(QStringLiteral("Source cadence"), outputDisplayPreviewRate);
        previewForm->addRow(QString(), outputDisplayPreviewInterlaced);
        previewForm->addRow(QStringLiteral("Best available choice"), outputDisplayPreview);
        advancedLayout->addWidget(previewBox);
        form->addRow(QString(), outputDisplayAdvancedFields);

        const auto selectedDisplayName = [monitor = monitorChoice_]()
        {
            const int index = monitor->currentIndex();
            if (index < 0 || monitor->currentText() != monitor->itemText(index))
                return monitor->currentText().trimmed();
            return monitor->currentData().toString();
        };
        const auto saveAllowedModes = [this, state, outputDisplayModesList]
        {
            if (state->loading || state->section.isEmpty() || !document_) return;
            QStringList values;
            for (int index = 0; index < outputDisplayModesList->count(); ++index)
                values.push_back(outputDisplayModesList->item(index)->data(Qt::UserRole).toString());
            if (values.isEmpty())
                document_->RemoveKnown(state->section.toStdString(), "allowed_modes");
            else
                document_->SetKnown(state->section.toStdString(), "allowed_modes",
                    values.join(QStringLiteral(", ")).toStdString());
            markDirty();
        };
        const auto updateModeButtons = [outputDisplayModesList, removeMode,
            moveModeUp, moveModeDown]
        {
            const int row = outputDisplayModesList->currentRow();
            removeMode->setEnabled(row >= 0);
            moveModeUp->setEnabled(row > 0);
            moveModeDown->setEnabled(row >= 0 && row + 1 < outputDisplayModesList->count());
        };
        refreshOutputDisplayPresentation = [outputDisplayModesList,
            outputDisplayAvailableModes, outputDisplayAvailabilityKnown,
            outputDisplayAvailability, outputDisplayPreviewRate,
            outputDisplayPreviewInterlaced, outputDisplayPreview,
            outputDisplayAdvancedFields, outputDisplayAdvanced, outputDisplayAvailabilityMessage,
            outputDisplayPreferredResolution]
        {
            std::vector<DisplayOutputMode> configured;
            QStringList rawModes;
            for (int index = 0; index < outputDisplayModesList->count(); ++index)
                rawModes.push_back(outputDisplayModesList->item(index)->data(Qt::UserRole).toString());
            std::string parseError;
            const bool parsed = ParseDisplayOutputModeList(
                rawModes.join(QStringLiteral(" ")).toStdString(), configured, parseError);
            int availableCount = 0;
            for (int index = 0; index < outputDisplayModesList->count(); ++index)
            {
                QListWidgetItem* item = outputDisplayModesList->item(index);
                const QString raw = item->data(Qt::UserRole).toString();
                DisplayOutputMode mode;
                std::string error;
                const bool valid = ParseDisplayOutputMode(raw.toStdString(), mode, error);
                const bool modeAvailable = valid && *outputDisplayAvailabilityKnown &&
                    std::any_of(outputDisplayAvailableModes->begin(),
                        outputDisplayAvailableModes->end(), [&mode](const DisplayOutputMode& candidate)
                        { return DisplayOutputModesExactlyEqual(mode, candidate); });
                if (modeAvailable) ++availableCount;
                const QString stateText = !*outputDisplayAvailabilityKnown ?
                    QStringLiteral("Availability unknown") :
                    modeAvailable ? QStringLiteral("Available") : QStringLiteral("Unavailable");
                item->setText(valid ? QStringLiteral("%1  ·  %2")
                    .arg(QString::fromStdString(FormatDisplayOutputModeLabel(mode)), stateText) :
                    QStringLiteral("Invalid mode: %1").arg(raw));
                item->setToolTip(valid ? QStringLiteral("Exact refresh: %1 Hz")
                    .arg(DisplayRefreshRateHz(mode.refreshRate), 0, 'g', 9) : QString::fromStdString(error));
                item->setForeground(modeAvailable ? QBrush() :
                    QBrush(QColor(155, 165, 175)));
            }
            if (!*outputDisplayAvailabilityKnown)
                outputDisplayAvailability->setText(outputDisplayAvailabilityMessage->isEmpty() ?
                    QStringLiteral("Refresh availability to query this monitor.") : *outputDisplayAvailabilityMessage);
            else if (outputDisplayAvailableModes->empty())
                outputDisplayAvailability->setText(QStringLiteral(
                    "No progressive DXGI or 32-bit GDI modes are currently available for the selected display."));
            else
                outputDisplayAvailability->setText(QStringLiteral(
                    "%1 progressive modes reported. %2 of %3 allowed modes are available.")
                    .arg(outputDisplayAvailableModes->size()).arg(availableCount).arg(outputDisplayModesList->count()));
            if (*outputDisplayAvailabilityKnown && outputDisplayPreferredResolution->isValid())
                outputDisplayAvailability->setText(outputDisplayAvailability->text() +
                    QStringLiteral(" Windows preferred: %1x%2.")
                        .arg(outputDisplayPreferredResolution->width()).arg(outputDisplayPreferredResolution->height()));
            outputDisplayAdvancedFields->setVisible(outputDisplayAdvanced->isChecked());

            DisplayRefreshRational input{ 24000, 1001 };
            const QString rate = outputDisplayPreviewRate->currentData().toString();
            const int slash = rate.indexOf(u'/');
            bool numeratorOk = false, denominatorOk = false;
            const uint numerator = rate.left(slash).toUInt(&numeratorOk);
            const uint denominator = rate.mid(slash + 1).toUInt(&denominatorOk);
            if (slash > 0 && numeratorOk && denominatorOk && denominator > 0)
                input = { numerator, denominator };
            const auto choices = parsed ? RankDisplayOutputModesForInput(input,
                outputDisplayPreviewInterlaced->isChecked(), configured,
                *outputDisplayAvailableModes) : std::vector<DisplayOutputModeChoice>{};
            if (!parsed)
                outputDisplayPreview->setText(QStringLiteral("Fix the mode list: %1")
                    .arg(QString::fromStdString(parseError)));
            else if (!*outputDisplayAvailabilityKnown)
                outputDisplayPreview->setText(QStringLiteral("Waiting for monitor availability. Preview does not change the display."));
            else if (choices.empty())
                outputDisplayPreview->setText(QStringLiteral(
                    "None of the allowed modes is available on this monitor. The current display mode will be kept."));
            else
            {
                const auto& choice = choices.front();
                const QString reason = configured.size() == 1 ? QStringLiteral("fixed output; only allowed mode") :
                    choice.exactCadenceRatio ? QStringLiteral("exact cadence multiple or divisor") :
                    choice.configuredFallback ? QStringLiteral("first available allowed mode; source cadence differs") :
                    choice.ratePath == DisplayRefreshModeSelectionPath::ExactOrClose ?
                    QStringLiteral("exact or tight cadence match") :
                    choice.doubledRate ? QStringLiteral("bounded doubled-rate fallback") :
                        QStringLiteral("bounded cadence fallback");
                outputDisplayPreview->setText(QStringLiteral("%1 (%2). Preview only; the real display is unchanged.")
                    .arg(QString::fromStdString(FormatDisplayOutputModeLabel(choice.mode)), reason));
            }
        };

        connect(outputDisplayAuto, &QRadioButton::toggled, this,
            [this, state, outputDisplayAdvanced, refreshOutputDisplayPresentation](bool checked)
        {
            if (state->loading || !checked || state->section.isEmpty() || !document_) return;
            document_->SetKnown(state->section.toStdString(), "mode_policy", "auto");
            outputDisplayAdvanced->setChecked(false);
            markDirty();
            refreshOutputDisplayPresentation();
        });
        connect(outputDisplayAdvanced, &QRadioButton::toggled, this,
            [this, state, refreshOutputDisplayPresentation](bool checked)
        {
            if (state->loading || !checked || state->section.isEmpty() || !document_) return;
            document_->SetKnown(state->section.toStdString(), "mode_policy", "advanced");
            markDirty();
            refreshOutputDisplayPresentation();
        });
        connect(outputDisplayRestore, &QCheckBox::toggled, this,
            [this, state](bool checked)
        {
            if (state->loading || state->section.isEmpty() || !document_) return;
            document_->SetKnown(state->section.toStdString(), "restore_previous_mode",
                checked ? "true" : "false");
            markDirty();
        });
        connect(addMode, &QPushButton::clicked, this,
            [this, state, addMode, outputDisplayModesList, outputDisplayAvailableModes,
                outputDisplayPreferredResolution, saveAllowedModes, refreshOutputDisplayPresentation, updateModeButtons]
        {
            if (state->section.isEmpty()) return;
            QDialog dialog(this);
            dialog.setWindowTitle(QStringLiteral("Add display mode"));
            dialog.setMinimumWidth(480);
            auto* layout = new QVBoxLayout(&dialog);
            auto* guidance = new QLabel(QStringLiteral(
                "Choose a reported mode or enter one manually. Whole-number labels retain the exact refresh timing."));
            guidance->setWordWrap(true);
            layout->addWidget(guidance);
            auto* showAll = new QCheckBox(QStringLiteral("Show all supported resolutions"), &dialog);
            showAll->setObjectName(QStringLiteral("config.output_display.show_all_modes"));
            const auto preferred = *outputDisplayPreferredResolution;
            const bool recommendedAvailable = preferred.isValid() &&
                !DisplayOutputModePickerChoices(*outputDisplayAvailableModes,
                    preferred.width(), preferred.height(), true).empty();
            showAll->setChecked(!recommendedAvailable);
            showAll->setEnabled(recommendedAvailable);
            layout->addWidget(showAll);
            auto* catalogSummary = new QLabel(&dialog);
            catalogSummary->setWordWrap(true);
            catalogSummary->setObjectName(QStringLiteral("config.output_display.catalog_summary"));
            layout->addWidget(catalogSummary);
            auto* entry = new QComboBox(&dialog);
            entry->setEditable(true);
            entry->setInsertPolicy(QComboBox::NoInsert);
            entry->setMaxVisibleItems(18);
            entry->setObjectName(QStringLiteral("config.output_display.mode_entry"));
            entry->lineEdit()->setPlaceholderText(QStringLiteral("3840x2160p59"));
            layout->addWidget(entry);
            const auto populate = [entry, showAll, catalogSummary, outputDisplayAvailableModes, preferred]
            {
                const QString previous = entry->currentData().toString();
                const QString typed = entry->currentIndex() < 0 || entry->currentText() != entry->itemText(entry->currentIndex()) ?
                    entry->currentText() : QString();
                entry->clear();
                const auto choices = DisplayOutputModePickerChoices(*outputDisplayAvailableModes,
                    preferred.isValid() ? preferred.width() : 0,
                    preferred.isValid() ? preferred.height() : 0, !showAll->isChecked());
                uint32_t width = 0, height = 0;
                int firstMode = -1;
                for (const auto& mode : choices)
                {
                    if (mode.width != width || mode.height != height)
                    {
                        width = mode.width; height = mode.height;
                        entry->addItem(QStringLiteral("%1x%2%3").arg(width).arg(height).arg(
                            preferred.isValid() && width == uint32_t(preferred.width()) && height == uint32_t(preferred.height()) ?
                                QStringLiteral(" (preferred)") : QString()));
                        if (auto* model = qobject_cast<QStandardItemModel*>(entry->model()))
                        {
                            auto* heading = model->item(entry->count() - 1);
                            heading->setFlags(Qt::NoItemFlags);
                            auto font = heading->font(); font.setBold(true); heading->setFont(font);
                        }
                    }
                    if (firstMode < 0) firstMode = entry->count();
                    entry->addItem(QString::fromStdString(FormatDisplayOutputModeLabel(mode)),
                        QString::fromStdString(FormatDisplayOutputMode(mode)));
                    entry->setItemData(entry->count() - 1, QStringLiteral("Exact refresh: %1 Hz")
                        .arg(DisplayRefreshRateHz(mode.refreshRate), 0, 'g', 9), Qt::ToolTipRole);
                }
                const int previousIndex = previous.isEmpty() ? -1 : entry->findData(previous);
                entry->setCurrentIndex(previousIndex >= 0 ? previousIndex : firstMode);
                if (!typed.isEmpty()) entry->setEditText(typed);
                catalogSummary->setText(preferred.isValid() ?
                    QStringLiteral("Windows preferred: %1x%2. %3 mode choices shown.%4")
                        .arg(preferred.width()).arg(preferred.height()).arg(choices.size()).arg(
                            showAll->isChecked() ? QString() : QStringLiteral(
                                " Includes supported HD/UHD video resolutions related by integer scaling.")) :
                    QStringLiteral("Windows did not report a preferred resolution. Showing all %1 mode choices.").arg(choices.size()));
            };
            connect(showAll, &QCheckBox::toggled, &dialog, [populate](bool) { populate(); });
            populate();
            auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
            buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("Add"));
            layout->addWidget(buttons);
            connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
            connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
            if (dialog.exec() != QDialog::Accepted) return;
            DisplayOutputMode mode;
            std::string error;
            const int selectedIndex = entry->currentIndex();
            const QString selectedMode = selectedIndex >= 0 && entry->currentText() == entry->itemText(selectedIndex) ?
                entry->currentData().toString() : entry->currentText();
            if (!ParseDisplayOutputMode(selectedMode.toStdString(), mode, error))
            {
                QMessageBox::warning(this, QStringLiteral("Display mode"),
                    QString::fromStdString(error));
                return;
            }
            const QString canonical = QString::fromStdString(FormatDisplayOutputMode(mode));
            for (int index = 0; index < outputDisplayModesList->count(); ++index)
                if (outputDisplayModesList->item(index)->data(Qt::UserRole).toString() == canonical)
                {
                    QMessageBox::information(this, QStringLiteral("Display mode"),
                        QStringLiteral("That mode is already in the list."));
                    return;
                }
            auto* item = new QListWidgetItem;
            item->setData(Qt::UserRole, canonical);
            outputDisplayModesList->addItem(item);
            outputDisplayModesList->setCurrentItem(item);
            saveAllowedModes();
            refreshOutputDisplayPresentation();
            updateModeButtons();
        });
        connect(removeMode, &QPushButton::clicked, this,
            [outputDisplayModesList, saveAllowedModes, refreshOutputDisplayPresentation,
                updateModeButtons]
        {
            delete outputDisplayModesList->takeItem(outputDisplayModesList->currentRow());
            saveAllowedModes();
            refreshOutputDisplayPresentation();
            updateModeButtons();
        });
        connect(moveModeUp, &QPushButton::clicked, this,
            [outputDisplayModesList, saveAllowedModes, refreshOutputDisplayPresentation,
                updateModeButtons]
        {
            const int row = outputDisplayModesList->currentRow();
            if (row <= 0) return;
            QListWidgetItem* item = outputDisplayModesList->takeItem(row);
            outputDisplayModesList->insertItem(row - 1, item);
            outputDisplayModesList->setCurrentRow(row - 1);
            saveAllowedModes();
            refreshOutputDisplayPresentation();
            updateModeButtons();
        });
        connect(moveModeDown, &QPushButton::clicked, this,
            [outputDisplayModesList, saveAllowedModes, refreshOutputDisplayPresentation,
                updateModeButtons]
        {
            const int row = outputDisplayModesList->currentRow();
            if (row < 0 || row + 1 >= outputDisplayModesList->count()) return;
            QListWidgetItem* item = outputDisplayModesList->takeItem(row);
            outputDisplayModesList->insertItem(row + 1, item);
            outputDisplayModesList->setCurrentRow(row + 1);
            saveAllowedModes();
            refreshOutputDisplayPresentation();
            updateModeButtons();
        });
        connect(outputDisplayModesList, &QListWidget::currentRowChanged,
            this, [updateModeButtons](int) { updateModeButtons(); });
        connect(outputDisplayPreviewRate, qOverload<int>(&QComboBox::currentIndexChanged),
            this, [refreshOutputDisplayPresentation](int) { refreshOutputDisplayPresentation(); });
        connect(outputDisplayPreviewInterlaced, &QCheckBox::toggled, this,
            [refreshOutputDisplayPresentation](bool) { refreshOutputDisplayPresentation(); });
        requestOutputDisplayAvailability = [this, state, selectedDisplayName,
            outputDisplayAvailableModes, outputDisplayAvailabilityKnown,
            outputDisplayAvailabilityMessage, outputDisplayRequestGeneration,
            refreshOutputDisplayPresentation, outputDisplayRefreshAvailability,
            outputDisplayQueryInFlight, outputDisplayQueryPending, outputDisplayPreferredResolution]
        {
            const auto generation = ++*outputDisplayRequestGeneration;
            *outputDisplayPreferredResolution = QSize();
            *outputDisplayAvailabilityKnown = false;
            outputDisplayAvailableModes->clear();
            *outputDisplayAvailabilityMessage = QStringLiteral("Reading modes from the selected VP computer...");
            refreshOutputDisplayPresentation();
            if (testMode_) return;
            if (*outputDisplayQueryInFlight) { *outputDisplayQueryPending = true; return; }
            *outputDisplayQueryInFlight = true;
            const QString monitor = selectedDisplayName();
            const QString section = state->section;
            const QString host = remoteClient_ ? remoteHost_ : QString();
            const quint16 port = remotePort_;
            const QString instance = currentInstanceId_;
            struct Result { DisplayMonitorInventory::Inventory inventory; };
            const auto result = std::make_shared<Result>();
            QThread* worker = QThread::create([result, host, port, monitor]
            {
                if (host.isEmpty()) result->inventory = DisplayMonitorInventory::Query(monitor.toStdWString());
                else
                {
                    ConfigurationRpcClient client(host.toStdString(), port);
                    ConfigurationRpcProtocol::DisplayModes modes;
                    std::string error;
                    if (!client.GetDisplayModes(monitor.toUtf8().toStdString(), modes, error))
                        result->inventory.diagnostic = "Could not read monitor modes from VP: " + error;
                    else
                    {
                        result->inventory.known = modes.known;
                        result->inventory.preferredWidth = modes.preferredWidth;
                        result->inventory.preferredHeight = modes.preferredHeight;
                        result->inventory.monitor = QString::fromUtf8(modes.monitor.c_str()).toStdWString();
                        result->inventory.diagnostic = modes.diagnostic;
                        for (const auto& mode : modes.modes)
                            result->inventory.modes.push_back({mode.width, mode.height, {mode.numerator, mode.denominator}});
                    }
                }
            });
            // The worker owns no widgets. A page/target rebuild disconnects the
            // completion handler; its result cannot update another target/profile.
            connect(worker, &QThread::finished, worker, &QObject::deleteLater);
            connect(worker, &QThread::finished, outputDisplayRefreshAvailability,
                [this, state, result, generation, section, host, port, instance, monitor,
                 selectedDisplayName, outputDisplayAvailableModes, outputDisplayAvailabilityKnown,
                 outputDisplayAvailabilityMessage, outputDisplayRequestGeneration,
                 refreshOutputDisplayPresentation, outputDisplayRefreshAvailability,
                 outputDisplayQueryInFlight, outputDisplayQueryPending, outputDisplayPreferredResolution]
            {
                *outputDisplayQueryInFlight = false;
                if (*outputDisplayQueryPending)
                {
                    *outputDisplayQueryPending = false;
                    QTimer::singleShot(0, outputDisplayRefreshAvailability, &QPushButton::click);
                    return;
                }
                if (generation != *outputDisplayRequestGeneration || state->section != section ||
                    selectedDisplayName() != monitor || (remoteClient_ ? remoteHost_ : QString()) != host ||
                    remotePort_ != port || currentInstanceId_ != instance) return;
                *outputDisplayAvailabilityKnown = result->inventory.known;
                *outputDisplayAvailableModes = result->inventory.modes;
                *outputDisplayPreferredResolution = result->inventory.preferredWidth && result->inventory.preferredHeight ?
                    QSize(result->inventory.preferredWidth, result->inventory.preferredHeight) : QSize();
                *outputDisplayAvailabilityMessage = QString::fromStdString(result->inventory.diagnostic);
                refreshOutputDisplayPresentation();
            });
            worker->start();
        };
        connect(outputDisplayRefreshAvailability, &QPushButton::clicked,
            outputDisplayRefreshAvailability, requestOutputDisplayAvailability);
        auto* monitorDebounce = new QTimer(monitorChoice_);
        monitorDebounce->setSingleShot(true);
        monitorDebounce->setInterval(250);
        connect(monitorDebounce, &QTimer::timeout, outputDisplayRefreshAvailability,
            requestOutputDisplayAvailability);
        connect(monitorChoice_, &QComboBox::currentTextChanged, this,
            [this, state, monitor = monitorChoice_, selectedDisplayName, monitorDebounce,
             outputDisplayAvailabilityKnown, outputDisplayAvailableModes,
             outputDisplayAvailabilityMessage, outputDisplayRequestGeneration,
             refreshOutputDisplayPresentation](const QString&)
        {
            if (state->loading || state->section.isEmpty() || !document_) return;
            const QString selected = selectedDisplayName();
            document_->SetKnown(state->section.toStdString(), "monitor",
                selected.isEmpty() ? "auto" : selected.toLocal8Bit().toStdString());
            ++*outputDisplayRequestGeneration;
            *outputDisplayAvailabilityKnown = false;
            outputDisplayAvailableModes->clear();
            *outputDisplayAvailabilityMessage = QStringLiteral("Waiting to read modes for this monitor...");
            refreshOutputDisplayPresentation();
            markDirty();
            monitorDebounce->start();
        });
        refreshOutputDisplayPresentation();
        updateModeButtons();
    }

    QComboBox* queuePolicy = nullptr;
    QLabel* queuePolicySummary = nullptr;
    if (sectionPrefix == QStringLiteral("queue"))
    {
        queuePolicy = new QComboBox;
        queuePolicy->setObjectName(QStringLiteral("config.queue.policy_preset"));
        queuePolicy->setAccessibleName(QStringLiteral("Queue buffering policy"));
        queuePolicy->addItem(QStringLiteral("Custom"), QString());
        for (const QueuePolicy& policy : queuePolicies)
            queuePolicy->addItem(QString::fromLatin1(policy.label),
                QString::fromLatin1(policy.id));
        form->addRow(QStringLiteral("Buffering policy"), queuePolicy);
        queuePolicySummary = helpLabel(QStringLiteral(
            "Choose a policy for a complete queue baseline."));
        queuePolicySummary->setObjectName(QStringLiteral("config.queue.policy_summary"));
        form->addRow(QString(), queuePolicySummary);
        form = addCollapsibleSection(QStringLiteral("queueAdvanced"),
            QStringLiteral("Advanced"), QStringLiteral(
                "Fine-tune individual queue values. Editing one switches this profile to Custom."), false);
        addInteger(QStringLiteral("Queue depth"), QStringLiteral("queue_size"),
            1, INT_MAX, QStringLiteral("frames"));
        addInteger(QStringLiteral("Lead frames"), QStringLiteral("lead_frames"),
            0, 16, QStringLiteral("frames"));
        addInteger(QStringLiteral("Startup pre-roll"), QStringLiteral("startup_preroll_frames"),
            0, 16, QStringLiteral("frames"));
        addInteger(QStringLiteral("Target frames"), QStringLiteral("target_frames"),
            0, 16, QStringLiteral("frames"));
        addInteger(QStringLiteral("Active-picture lookahead"), QStringLiteral("active_picture_lookahead_frames"),
            0, 8, QStringLiteral("frames"));
        addInteger(QStringLiteral("Queue reset delay"), QStringLiteral("reset_after_render_restart_seconds"),
            1, INT_MAX, QStringLiteral("seconds"));
        addInteger(QStringLiteral("Queue recovery threshold"), QStringLiteral("reset_queue_too_large_percent"),
            1, 200, QStringLiteral("%"));
    }
    else if (sectionPrefix == QStringLiteral("vprenderer.color"))
    {
        form = addCollapsibleSection(QStringLiteral("calibration"),
            QStringLiteral("Display calibration"), QStringLiteral(
                "Configure the display response or a calibration LUT. Target white and black remain in Rendering."), true);
        auto* calibrationForm = form;
        auto* calibrationLutEnabled = addBoolean(
            QStringLiteral("Enable display calibration 3D LUT"),
            QStringLiteral("calibration_lut_enabled"));
        form->setRowVisible(calibrationLutEnabled, false);
        auto* methodRow = new QWidget;
        auto* methodLayout = new QHBoxLayout(methodRow);
        methodLayout->setContentsMargins(0, 0, 0, 0);
        auto* vpMethod = new QRadioButton(QStringLiteral("VP"));
        auto* lutMethod = new QRadioButton(QStringLiteral("3D LUT"));
        vpMethod->setObjectName(QStringLiteral("config.vprenderer.color.calibration_method.vp"));
        lutMethod->setObjectName(QStringLiteral("config.vprenderer.color.calibration_method.lut"));
        vpMethod->setToolTip(QStringLiteral("VP uses the display gamut and gamma you specify."));
        lutMethod->setToolTip(QStringLiteral("The selected 3D LUT handles display calibration."));
        auto* methodGroup = new QButtonGroup(methodRow);
        methodGroup->addButton(vpMethod, 0);
        methodGroup->addButton(lutMethod, 1);
        methodLayout->addWidget(vpMethod);
        methodLayout->addWidget(lutMethod);
        methodLayout->addStretch();
        form->addRow(QStringLiteral("Calibration method"), methodRow);
        connect(methodGroup, &QButtonGroup::idClicked, this,
            [calibrationLutEnabled](int id) { calibrationLutEnabled->setChecked(id == 1); });
        auto* luminanceLink = new QPushButton(QStringLiteral("Target white / black - Rendering"));
        luminanceLink->setObjectName(QStringLiteral("config.vprenderer.color.luminance_link"));
        luminanceLink->setMaximumWidth(280);
        luminanceLink->setToolTip(QStringLiteral("Edit the current Rendering profile's HDR target luminance. These values are not yet owned by this Color / Output profile."));
        form->addRow(QStringLiteral("Display luminance"), luminanceLink);
        connect(luminanceLink, &QPushButton::clicked, this, [this]
        {
            selectPage(2);
            if (auto* section = findChild<QToolButton*>(QStringLiteral("rendererSection.toneMapping")))
                if (!section->isChecked()) section->click();
            if (auto* white = findChild<QWidget*>(QStringLiteral("config.vprenderer.sdr_target_nits")))
            {
                white->setFocus();
                for (QWidget* parent = white->parentWidget(); parent; parent = parent->parentWidget())
                    if (auto* scroll = qobject_cast<QScrollArea*>(parent)) { scroll->ensureWidgetVisible(white); break; }
            }
        });
		auto* targetGamut = addChoice(QStringLiteral("Target gamut"),
			QStringLiteral("target_primaries"),
			{ QStringLiteral("REC709"), QStringLiteral("P3_D65"),
				QStringLiteral("BT2020") }, false);
        profileFieldLabel(targetGamut)->setObjectName(QStringLiteral("config.vprenderer.color.target_primaries.label"));
        connect(targetGamut, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this](int) { refreshCalibrationControls(); });
        auto* outputGamma = addChoice(QStringLiteral("Calibrated display gamma"),
            QStringLiteral("output_gamma"),
            { QStringLiteral("srgb"), QStringLiteral("1.8"),
                QStringLiteral("2.0"), QStringLiteral("2.2"),
                QStringLiteral("2.4"), QStringLiteral("2.6"),
                QStringLiteral("2.8") });
        outputGamma->setToolTip(QStringLiteral(
            "The calibrated physical display response used without a usable calibration LUT. "
            "A usable LUT owns display calibration, so this setting has no effect while it is attached. "
			"This setting does not change Windows' normal Full RGB / sRGB presentation declaration."));
        profileFieldLabel(outputGamma)->setObjectName(QStringLiteral("config.vprenderer.color.output_gamma.label"));
        addRendererAutoStatus(QStringLiteral("output_gamma"), outputGamma);
        auto* displayGammaRow = outputGamma->parentWidget();
        auto* calibrationStatus = helpLabel(QString());
        calibrationStatus->setObjectName(QStringLiteral("config.vprenderer.color.output_gamma.status"));
        form->addRow(QString(), calibrationStatus);
        sdrGammaEnabled = new QCheckBox;
        sdrGammaEnabled->setObjectName(controlName(sectionPrefix, QStringLiteral("sdr_adjust_gamma")));
        sdrGammaEnabled->setAccessibleName(QStringLiteral("Enable SDR gamma processing"));
        sdrGammaEnabled->setToolTip(QStringLiteral("Without a usable LUT, compensate for calibrated display gamma to produce the desired SDR gamma. With a usable LUT, VP automatically preserves the source encoding through the pre-LUT transfer stage. Range, gamut, scaling and the LUT still apply."));
        auto* gammaRow = new QWidget;
        auto* gammaRowLayout = new QHBoxLayout(gammaRow);
        gammaRowLayout->setContentsMargins(0, 0, 0, 0);
        gammaRowLayout->addWidget(sdrGammaEnabled);
        sdrGammaInherit = new QPushButton(QStringLiteral("Use profile default"));
        sdrGammaInherit->setObjectName(controlName(sectionPrefix, QStringLiteral("sdr_adjust_gamma.inherit")));
        gammaRowLayout->addWidget(sdrGammaInherit);
        gammaRowLayout->addStretch();
        form->addRow(QStringLiteral("Enable SDR gamma processing"), gammaRow);
        form->setRowVisible(gammaRow, false);
        fields->push_back({ QStringLiteral("sdr_adjust_gamma"), sdrGammaEnabled, Field::SdrGamma });
        sdrGammaStatus = helpLabel(QString());
        sdrGammaStatus->setObjectName(controlName(sectionPrefix, QStringLiteral("sdr_adjust_gamma.status")));
        form->addRow(QString(), sdrGammaStatus);
        form->setRowVisible(sdrGammaStatus, false);
        auto* sdrResponse = new QComboBox;
        combinedSdrResponse = sdrResponse;
        sdrResponse->setObjectName(QStringLiteral("config.vprenderer.color.sdr_response"));
        form->addRow(QStringLiteral("Desired SDR gamma"), sdrResponse);
        profileFieldLabel(sdrResponse)->setObjectName(QStringLiteral("config.vprenderer.color.sdr_response.label"));
        desiredSdrGamma = addChoice(QStringLiteral("Desired SDR gamma"),
            QStringLiteral("sdr_input_transfer"),
            { QStringLiteral("srgb"),
                QStringLiteral("1.8"), QStringLiteral("2.0"), QStringLiteral("2.2"),
                QStringLiteral("2.4"), QStringLiteral("2.6"), QStringLiteral("2.8") });
        if (auto* label = qobject_cast<QLabel*>(profileFieldLabel(desiredSdrGamma)))
            label->setObjectName(controlName(sectionPrefix, QStringLiteral("sdr_input_transfer.label")));
        auto* sdrReferenceHelp = helpLabel(QString());
        sdrReferenceHelp->setObjectName(controlName(sectionPrefix, QStringLiteral("sdr_input_transfer.help")));
        form->addRow(QString(), sdrReferenceHelp);
        connect(sdrResponse, qOverload<int>(&QComboBox::activated), this,
            [this, state, sdrResponse, sdrGammaEnabled, desiredSdrGamma](int index)
        {
            if (state->loading || state->section.isEmpty() || !document_) return;
            const QString choice = sdrResponse->itemData(index).toString();
            if (choice.isEmpty() || choice == QStringLiteral("__inherit")) return; // Preserve conditional settings; inheritance is handled after profile binding.
            const bool passthrough = choice == QStringLiteral("passthrough");
            const QSignalBlocker modeBlock(sdrGammaEnabled);
            const QSignalBlocker referenceBlock(desiredSdrGamma);
            document_->SetKnown(state->section.toStdString(), "sdr_adjust_gamma", passthrough ? "passthrough" : "on");
            sdrGammaEnabled->setTristate(false);
            sdrGammaEnabled->setChecked(!passthrough);
            sdrGammaEnabled->setProperty("effectiveValue", passthrough ? "passthrough" : "on");
            sdrGammaEnabled->setProperty("inherited", false);
            if (!passthrough)
            {
                document_->SetKnown(state->section.toStdString(), "sdr_input_transfer", choice.toStdString());
                desiredSdrGamma->setCurrentIndex(desiredSdrGamma->findData(choice));
                desiredSdrGamma->setProperty("effectiveValue", choice);
                desiredSdrGamma->setProperty("inherited", false);
            }
            markDirty();
            refreshCalibrationControls();
        });
        connect(sdrGammaEnabled, &QCheckBox::checkStateChanged, this,
            [this, state, sdrGammaEnabled, sdrGammaStatus, desiredSdrGamma, sdrGammaInherit](Qt::CheckState checked)
        {
            if (state->loading || state->section.isEmpty() || !document_ || checked == Qt::PartiallyChecked) return;
            const bool enabled = checked == Qt::Checked;
            // Existing 'off' is transport-based conversion, not an unchecked
            // checkbox. Only an explicit user edit replaces its behavior.
            const QSignalBlocker blocker(sdrGammaEnabled);
            sdrGammaEnabled->setTristate(false);
            sdrGammaEnabled->setProperty("effectiveValue", enabled ? "on" : "passthrough");
            sdrGammaEnabled->setProperty("inherited", false);
            sdrGammaStatus->setText(enabled ? QStringLiteral("Compensate for calibrated display gamma to produce the desired SDR gamma when no usable LUT is attached.") :
                QStringLiteral("No SDR gamma adjustment without a LUT. A usable LUT handles calibration; other processing still applies."));
            desiredSdrGamma->setEnabled(true);
            sdrGammaInherit->setEnabled(true);
            document_->SetKnown(state->section.toStdString(), "sdr_adjust_gamma", enabled ? "on" : "passthrough");
            markDirty();
        });

		calibrationLutEnabled->setToolTip(QStringLiteral(
			"A usable LUT handles display calibration. SDR can retain its reference encoding or convert to the declared SDR LUT input gamma; HDR uses its separate LUT input gamma. "
            "HDR peak analysis and pixel-shader tone mapping remain active."));
        auto* sdrLutGamma = addChoice(QStringLiteral("SDR LUT input gamma"),
            QStringLiteral("sdr_lut_input_gamma"),
            { QStringLiteral("passthrough"), QStringLiteral("srgb"),
              QStringLiteral("1.8"), QStringLiteral("2.0"), QStringLiteral("2.2"),
              QStringLiteral("2.4"), QStringLiteral("2.6"), QStringLiteral("2.8") });
        sdrLutGamma->setItemText(sdrLutGamma->findData(QStringLiteral("passthrough")), QStringLiteral("No gamma conversion"));
        sdrLutGamma->setToolTip(QStringLiteral("SDR only, with a usable LUT. Select the input gamma the LUT was built for. "
            "VP decodes using SDR reference gamma, then encodes into this gamma before the LUT. "
            "No gamma conversion uses the same reference on both sides. This does not change HDR LUT input gamma. "
            "A .cube file does not reliably identify its intended input gamma."));
        auto* hdrTargetGamma = addChoice(QStringLiteral("HDR LUT input gamma"),
            QStringLiteral("hdr_tone_map_target_gamma"),
            { QStringLiteral("srgb"),
              QStringLiteral("1.8"), QStringLiteral("2.0"), QStringLiteral("2.2"),
              QStringLiteral("2.4"), QStringLiteral("2.6"), QStringLiteral("2.8") });
        hdrTargetGamma->setToolTip(QStringLiteral(
            "The SDR encoding produced by HDR tone mapping before a usable calibration LUT. "
            "Prepare the LUT for this input gamma. Default: 2.2. SDR has its own LUT input gamma setting. "
            "Without a usable LUT, calibrated display gamma is used instead."));
        auto* hdrGammaStatus = helpLabel(QString());
        hdrGammaStatus->setObjectName(QStringLiteral("config.vprenderer.color.hdr_tone_map_target_gamma.status"));

        const QString lutDirectoryPath = QFileInfo(configPath_).absoluteDir()
            .filePath(QStringLiteral("luts"));
        const auto discoveredLuts = [this, lutDirectoryPath]()
        {
			if (remoteClient_) return remoteLuts_;
            QStringList result;
            const QDir lutDirectory(lutDirectoryPath);
            const QFileInfoList lutFiles = lutDirectory.entryInfoList(
                { QStringLiteral("*.cube"), QStringLiteral("*.CUBE") },
                QDir::Files | QDir::Readable, QDir::Name | QDir::IgnoreCase);
            for (const QFileInfo& lutFile : lutFiles)
                result << QStringLiteral("luts/%1").arg(lutFile.fileName());
            return result;
        };
		auto* lutBt709 = addChoice(QStringLiteral("LUT file"),
			QStringLiteral("calibration_lut_bt709"), QStringList{ QStringLiteral("none") } + discoveredLuts());
		auto* lutP3 = addChoice(QStringLiteral("LUT file"),
			QStringLiteral("calibration_lut_p3_d65"), QStringList{ QStringLiteral("none") } + discoveredLuts());
		auto* lutBt2020 = addChoice(QStringLiteral("LUT file"),
			QStringLiteral("calibration_lut_bt2020"), QStringList{ QStringLiteral("none") } + discoveredLuts());
        auto* lutAttachmentStatus = helpLabel(QString());
        lutAttachmentStatus->setObjectName(QStringLiteral("config.vprenderer.color.lut_attachment_status"));
        form->addRow(QString(), lutAttachmentStatus);
        form->addRow(QString(), hdrGammaStatus);
        auto* fallbackButton = new QPushButton(QStringLiteral("Edit fallback settings"));
        fallbackButton->setObjectName(QStringLiteral("config.vprenderer.color.edit_fallback"));
        fallbackButton->setCheckable(true);
        fallbackButton->setMaximumWidth(190);
        form->addRow(QString(), fallbackButton);
        connect(fallbackButton, &QPushButton::toggled, this, [this](bool) { refreshCalibrationControls(); });
		const QList<QComboBox*> externalLutSelectors = {
			lutBt709, lutP3, lutBt2020
		};
		lutBt709->setProperty("lutConfigKey", QStringLiteral("calibration_lut_bt709"));
		lutP3->setProperty("lutConfigKey", QStringLiteral("calibration_lut_p3_d65"));
		lutBt2020->setProperty("lutConfigKey", QStringLiteral("calibration_lut_bt2020"));
		for (QComboBox* selector : externalLutSelectors)
			selector->setToolTip(QStringLiteral(
				"The slot follows Target gamut for both SDR and HDR, never source gamut. "
                "The Cube receives full-domain RGB in the selected SDR or HDR LUT input gamma. "
                "Prepare calibration LUTs for that input contract; gamut mapping has already run. "
                "None disables this slot; inheritance uses the default Color / Output profile's slot."));
		const auto refreshLutSelectors = [this, state, externalLutSelectors, discoveredLuts]
        {
            const QStringList available = discoveredLuts();
			const auto availablePath = [&available](const QString& configured)
			{
				const QString normalized = QDir::fromNativeSeparators(configured.trimmed());
                if (normalized.compare(QStringLiteral("none"), Qt::CaseInsensitive) == 0)
                    return QStringLiteral("none");
				for (const QString& candidate : available)
					if (candidate.compare(normalized, Qt::CaseInsensitive) == 0)
						return candidate;
				return QString();
			};
			const auto displayName = [](const QString& path)
			{
                return path.compare(QStringLiteral("none"), Qt::CaseInsensitive) == 0 ?
                    QStringLiteral("None") : QFileInfo(path).completeBaseName();
			};
			for (QComboBox* selector : externalLutSelectors)
			{
				const QSignalBlocker blocker(selector);
				const QString selected = selector->currentData().toString();
				const QString effective = selected.isEmpty() ?
					selector->property("effectiveValue").toString() : selected;
				const QString resolvedSelected = availablePath(selected);
				const QString resolvedEffective = availablePath(effective);
				selector->clear();
				QString emptyLabel = QStringLiteral("None");
				if (selected.isEmpty() && !resolvedEffective.isEmpty())
					emptyLabel = QStringLiteral("Inherited: %1").arg(displayName(resolvedEffective));
                const QStringList profiles = profileSections(QStringLiteral("vprenderer.color"));
                const bool defaultProfile = !profiles.isEmpty() && selector->property("profileSection").toString() == profiles.front();
				selector->addItem(emptyLabel, QString());
                selector->addItem(QStringLiteral("None"), QStringLiteral("none"));
                if (auto* view = qobject_cast<QListView*>(selector->view())) view->setRowHidden(0, defaultProfile);
				for (const QString& lut : available)
					selector->addItem(displayName(lut), lut);
                if (selected.isEmpty() && !effective.isEmpty() && resolvedEffective.isEmpty())
                    selector->setItemText(0, QStringLiteral("Inherited - Missing: %1").arg(effective));
                if (!selected.isEmpty() && resolvedSelected.isEmpty())
                    selector->addItem(QStringLiteral("Missing: %1").arg(selected), selected);
                const QString selection = resolvedSelected.isEmpty() ? selected : resolvedSelected;
                selector->setCurrentIndex(std::max(0, selector->findData(selection, Qt::UserRole, Qt::MatchFixedString)));
			}
        };
		refreshLutSelectors();
		auto* lutWatcher = new QFileSystemWatcher(lutBt709);
        const auto watchLutDirectory = [lutWatcher, lutDirectoryPath]
        {
            if (QDir(lutDirectoryPath).exists() &&
                !lutWatcher->directories().contains(lutDirectoryPath))
                lutWatcher->addPath(lutDirectoryPath);
        };
        if (!remoteClient_) watchLutDirectory();
        connect(lutWatcher, &QFileSystemWatcher::directoryChanged, this,
			[refreshLutSelectors](const QString&) { refreshLutSelectors(); });
        auto* openLutFolder = new QPushButton;
		openLutFolder->setObjectName(QStringLiteral("config.vprenderer.color.calibration_lut.open_folder"));
        openLutFolder->setText(QStringLiteral("Open LUT folder"));
        openLutFolder->setToolTip(QStringLiteral("Open the folder where VideoProcessor discovers 3D LUT files."));
        openLutFolder->setAccessibleName(QStringLiteral("Open LUT folder"));
        openLutFolder->setMaximumWidth(170);
		openLutFolder->setEnabled(!remoteClient_);
		if (remoteClient_) openLutFolder->setToolTip(
			QStringLiteral("Manage LUT files on the VP computer."));
        connect(openLutFolder, &QPushButton::clicked, this,
			[this, lutDirectoryPath, watchLutDirectory, refreshLutSelectors]
        {
            if (!QDir().mkpath(lutDirectoryPath))
            {
                QMessageBox::warning(this, QStringLiteral("LUT folder"),
                    QStringLiteral("VideoProcessor could not create the LUT folder."));
                return;
            }
            watchLutDirectory();
			refreshLutSelectors();
            if (!openPathExternally(lutDirectoryPath))
                QMessageBox::warning(this, QStringLiteral("LUT folder"),
                    QStringLiteral("Windows could not open the LUT folder."));
        });
        form->addRow(QString(), openLutFolder);
        auto* lutFolderHelp = helpLabel(QStringLiteral(
            "Put .cube files in the luts folder next to VideoProcessor.cfg (normally the VP installation). "
			"A missing or invalid selection falls back to the normal tone-mapped image. "
			"Target gamut above selects the LUT slot. HDR tone-map target gamma belongs to this calibration profile; Target nits and target black remain in Rendering. "
            "A retained last-known-good LUT remains active if a replacement for the same contract is rejected. "
            "LUT file changes reload when you apply configuration changes or restart the renderer. Files are not monitored during playback."));
        form->addRow(QString(), lutFolderHelp);

        for (QWidget* control : QList<QWidget*>{ sdrLutGamma, hdrTargetGamma, hdrGammaStatus,
            lutBt709, lutP3, lutBt2020, openLutFolder, lutFolderHelp, lutAttachmentStatus, fallbackButton, desiredSdrGamma })
        {
            control->setProperty("calibrationForm", QVariant::fromValue(static_cast<QObject*>(calibrationForm)));
            control->setProperty("lutOnlyRow", true);
        }

        for (QWidget* control : QList<QWidget*>{ displayGammaRow, calibrationStatus, sdrResponse })
        {
            control->setProperty("calibrationForm", QVariant::fromValue(static_cast<QObject*>(calibrationForm)));
            control->setProperty("displayOnlyRow", true);
        }
        const int calibrationLabelWidth = outputGamma->fontMetrics().horizontalAdvance(
            QStringLiteral("Fallback desired SDR gamma"));
        for (int row = 0; row < calibrationForm->rowCount(); ++row)
            if (auto* item = calibrationForm->itemAt(row, QFormLayout::LabelRole))
                if (auto* label = item->widget()) label->setFixedWidth(calibrationLabelWidth + 24);
        // Detailed explanations belong in tooltips; keep the working form compact.
        form->setRowVisible(sdrReferenceHelp, false);
        form->setRowVisible(lutFolderHelp, false);
        lutFolderHelp->setProperty("lutOnlyRow", false);
        openLutFolder->setToolTip(lutFolderHelp->text());

		const QList<QWidget*> calibrationLutControls = {
			lutBt709, lutP3, lutBt2020, openLutFolder
		};
		const auto updateCalibrationLutControls = [calibrationLutEnabled,
			calibrationLutControls]
		{
			for (QWidget* control : calibrationLutControls)
				control->setEnabled(calibrationLutEnabled->isChecked());
		};
		connect(calibrationLutEnabled, &QCheckBox::toggled, this,
			[this, updateCalibrationLutControls](bool)
			{
				updateCalibrationLutControls();
				refreshRendererAutoStatus();
			});
		updateCalibrationLutControls();
		// Generic field loading occurs after page construction; reapply gating on
		// the first event turn so disabled profiles are correct on first open.
		QTimer::singleShot(0, calibrationLutEnabled,
			updateCalibrationLutControls);

        form = addCollapsibleSection(QStringLiteral("advancedOutput"),
            QStringLiteral("Output"), QStringLiteral(
                "Presentation preference and RGB transport for this output path. "
                "Windows determines the final presentation path."), true);
        form->addRow(QString(), helpLabel(QStringLiteral(
            "Full RGB is the default. Limited transport uses 2.2 for the beta; "
            "the live status reports whether the requested contract is active.")));
        auto* outputPresentation = addChoice(QStringLiteral("Presentation preference"),
            QStringLiteral("output_presentation"),
            { QStringLiteral("AUTO"), QStringLiteral("direct"),
                QStringLiteral("composed") });
        outputPresentation->setItemText(outputPresentation->findData(QStringLiteral("AUTO")), QStringLiteral("Prefer flip (allow fallback)"));
        outputPresentation->setItemText(outputPresentation->findData(QStringLiteral("direct")), QStringLiteral("Flip model"));
        outputPresentation->setItemText(outputPresentation->findData(QStringLiteral("composed")), QStringLiteral("BitBlt model"));
        outputPresentation->setToolTip(QStringLiteral(
            "Flip model does not guarantee DirectFlip: Windows may compose it. "
            "BitBlt uses the copy-based presentation path. Fallback may change RGB range; check live status."));
		addRendererAutoStatus(QStringLiteral("output_presentation"), outputPresentation);
        auto* outputRange = addChoice(QStringLiteral("RGB output range"),
            QStringLiteral("output_range"),
            {  QStringLiteral("full"),
                QStringLiteral("limited") });
        outputRange->setToolTip(QStringLiteral(
            "Full RGB is the fresh-profile default. Select Limited only for a known "
            "limited-range display chain or a transport diagnostic."));
		addRendererAutoStatus(QStringLiteral("output_range"), outputRange);
        auto* outputTransportGamma = addChoice(
            QStringLiteral("Limited transport transfer"),
            QStringLiteral("output_transport_gamma"),
            {  QStringLiteral("2.2"),
                QStringLiteral("2.4") });
        outputTransportGamma->setToolTip(QStringLiteral(
            "Only active for Limited RGB. Selecting 2.2 enables its beta transport flag; "
            "2.4 or Full disables it. Display gamma remains independent."));
		addRendererAutoStatus(QStringLiteral("output_transport_gamma"), outputTransportGamma);
        if (auto* label = qobject_cast<QLabel*>(profileFieldLabel(outputTransportGamma->parentWidget())))
            label->setContentsMargins(16, 0, 0, 0);

        auto* transportGammaNotice = helpLabel(QString());
        transportGammaNotice->setObjectName(QStringLiteral("config.vprenderer.color.transport_gamma_notice"));
        form->addRow(QString(), transportGammaNotice);
        auto* matchTransportGamma = new QPushButton;
        matchTransportGamma->setObjectName(QStringLiteral("config.vprenderer.color.match_transport_gamma"));
        matchTransportGamma->setToolTip(QStringLiteral("Update this profile's Limited transport declaration and derived beta flag. Display calibration and pixel processing stay unchanged. Save with Apply or OK."));
        form->addRow(QString(), matchTransportGamma);
        connect(matchTransportGamma, &QPushButton::clicked, this,
            [outputTransportGamma, matchTransportGamma]()
            {
                const QString gamma = matchTransportGamma->property("matchingGamma").toString();
                const int index = outputTransportGamma->findData(gamma);
                if (!gamma.isEmpty() && index >= 0) outputTransportGamma->setCurrentIndex(index);
            });

        auto* outputCompatibility = helpLabel(QString());
        outputCompatibility->setObjectName(
            QStringLiteral("config.vprenderer.color.advanced_output.compatibility"));
        form->addRow(QString(), outputCompatibility);

        addBoolean(QStringLiteral("Report BT.2020 to display"),
            QStringLiteral("report_bt2020_to_display"))->setToolTip(QStringLiteral(
                "Request BT.2020 signalling to the display. This does not change the rendering gamut."));

        addBoolean(QStringLiteral("Assume P3 mastering when untagged"),
            QStringLiteral("assume_p3_mastering"))->setToolTip(QStringLiteral(
                "PQ HDR10 without valid mastering metadata uses P3-D65. Dolby Vision L9 "
                "presets 0-8 or custom index 255 supply source primaries; malformed L9 is "
                "ignored without invalidating DM and does not trigger P3 inference. "
                "Off by default: preserve existing source/container primaries."));


        form = addCollapsibleSection(QStringLiteral("outputExperiments"),
            QStringLiteral("Output Experiments (beta)"), QStringLiteral(
                "Implementation diagnostics for repeatable renderer testing. "
                "They do not change display calibration, presentation preference, or RGB range. "
                "Changes are saved with this output profile; Apply performs "
                "a hard capture-and-renderer reinitialization before they take effect."), false);
        form->addRow(QString(), helpLabel(QStringLiteral(
            "Diagnostic presets set only the beta controls below. Apply always "
            "hard-reinitializes capture and renderer state.")));
        auto* outputPathProfile = addChoice(QStringLiteral("Diagnostic preset"),
            QStringLiteral("output_path_profile"),
            { QStringLiteral("legacy"), QStringLiteral("proposed"),
                QStringLiteral("custom") });

        outputPathProfile->setItemText(outputPathProfile->findData(QStringLiteral("legacy")),
            QStringLiteral("Normal diagnostics"));
        outputPathProfile->setItemText(outputPathProfile->findData(QStringLiteral("proposed")),
            QStringLiteral("Output investigation"));
        outputPathProfile->setItemText(outputPathProfile->findData(QStringLiteral("custom")),
            QStringLiteral("Custom diagnostics"));
        auto* limitedFlag = addBoolean(QStringLiteral("Limited 2.2 beta transport (derived)"),
            QStringLiteral("diagnostic_allow_limited_g22"));
        limitedFlag->setProperty("derivedSetting", true);
        limitedFlag->setEnabled(false);
        form->setRowVisible(limitedFlag, false);
        addBoolean(QStringLiteral("Disable D3D11 compute shaders"),
            QStringLiteral("diagnostic_disable_compute"));
        addBoolean(QStringLiteral("Force 8-bit SDR swapchain"),
            QStringLiteral("diagnostic_force_8bit_sdr_swapchain"));
        addBoolean(QStringLiteral("Force VP-owned DXGI presenter (flip only, beta)"),
            QStringLiteral("diagnostic_vp_owned_dxgi_presenter"));
        form->addRow(QString(), helpLabel(QStringLiteral(
            "Experimental only: VP owns the DXGI swapchain and Present call. "
            "It supports flip/direct only; Composed always uses libplacebo's "
            "proven presenter.")));
        addBoolean(QStringLiteral("Capture detailed output diagnostics"),
            QStringLiteral("output_diagnostics"));
        addBoolean(QStringLiteral("Disable shader cache"),
            QStringLiteral("diagnostic_disable_shader_cache"));
        updateOutputCompatibility = [profileFields, outputPresentation,
            outputRange, outputTransportGamma, outputCompatibility]()
        {
            const auto* vpOwned = profileFields->findChild<QCheckBox*>(
                QStringLiteral("config.vprenderer.color.diagnostic_vp_owned_dxgi_presenter"));
            QStringList notices;
            if (effectiveChoiceValue(outputPresentation) == QStringLiteral("composed") &&
                vpOwned && vpOwned->isChecked())
            {
                notices << QStringLiteral(
				"Notice: VP-owned DXGI is Direct-only; Composed uses libplacebo's presenter.");
			}
			const QString gamma = effectiveChoiceValue(outputTransportGamma);
			const bool limited = effectiveChoiceValue(outputRange) == QStringLiteral("limited");
			if (limited)
			{
				const auto* limitedG22 = profileFields->findChild<QCheckBox*>(
					QStringLiteral("config.vprenderer.color.diagnostic_allow_limited_g22"));
				if (gamma == QStringLiteral("2.2") &&
					(!limitedG22 || !limitedG22->isChecked()))
				{
					notices << QStringLiteral(
						"Limited 2.2 requires the beta transport flag. Selecting Limited + 2.2 enables it automatically.");
				}
				else if (gamma != QStringLiteral("auto") &&
					gamma != QStringLiteral("2.4") && gamma != QStringLiteral("2.2"))
				{
					notices << QStringLiteral(
						"Blocked: Limited RGB supports Auto/2.4, plus the 2.2 diagnostic experiment.");
				}
				else
				{
					notices << QStringLiteral(
						"Limited RGB changes output transport only; display calibration remains independent.");
				}
			}
            outputCompatibility->setText(notices.join(QStringLiteral("\n")));
            outputCompatibility->setVisible(!notices.isEmpty());
        };
        connect(outputPresentation, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [updateOutputCompatibility](int) { updateOutputCompatibility(); });
        connect(outputTransportGamma, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [updateOutputCompatibility](int) { updateOutputCompatibility(); });
        connect(outputRange, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [updateOutputCompatibility](int) { updateOutputCompatibility(); });
        if (auto* vpOwned = findChild<QCheckBox*>(
            QStringLiteral("config.vprenderer.color.diagnostic_vp_owned_dxgi_presenter")))
        {
            connect(vpOwned, &QCheckBox::toggled, this,
                [updateOutputCompatibility](bool) { updateOutputCompatibility(); });
        }
		if (auto* limitedG22 = findChild<QCheckBox*>(
			QStringLiteral("config.vprenderer.color.diagnostic_allow_limited_g22")))
		{
			connect(limitedG22, &QCheckBox::toggled, this,
				[updateOutputCompatibility](bool) { updateOutputCompatibility(); });
        }
        updateOutputCompatibility();
        const auto applyOutputPathProfile = [this, state, fields,
            outputPathProfile, updateOutputCompatibility](const QString& profile)
        {
            if (state->loading || state->section.isEmpty() || !document_ ||
                profile.isEmpty() || profile == QStringLiteral("custom")) return;
            struct Value { const char* key; const char* value; };
		static constexpr Value legacy[] = {
				{ "diagnostic_disable_compute", "false" },
                { "diagnostic_force_8bit_sdr_swapchain", "false" },
                { "diagnostic_vp_owned_dxgi_presenter", "false" },
                { "output_diagnostics", "false" },
                { "diagnostic_disable_shader_cache", "false" }
            };
		static constexpr Value proposed[] = {
                { "diagnostic_disable_compute", "false" },
                { "diagnostic_force_8bit_sdr_swapchain", "false" },
                { "diagnostic_vp_owned_dxgi_presenter", "false" },
                { "output_diagnostics", "true" },
                { "diagnostic_disable_shader_cache", "false" }
            };
            const Value* values = profile == QStringLiteral("proposed") ?
                proposed : legacy;
            const size_t count = profile == QStringLiteral("proposed") ?
                std::size(proposed) : std::size(legacy);
            const std::string section = state->section.toStdString();
            document_->SetKnown(section, "output_path_profile",
                profile.toLocal8Bit().constData());
            for (size_t index = 0; index < count; ++index)
            {
                document_->SetKnown(section, values[index].key, values[index].value);
                for (const Field& field : *fields)
                    if (field.key == QString::fromLatin1(values[index].key))
                    {
                        const QSignalBlocker blocker(field.widget);
                        if (field.kind == Field::Boolean)
                            qobject_cast<QCheckBox*>(field.widget)->setChecked(
                                QString::fromLatin1(values[index].value) == QStringLiteral("true"));
                        else if (field.kind == Field::Choice)
                            qobject_cast<QComboBox*>(field.widget)->setCurrentIndex(
                                qobject_cast<QComboBox*>(field.widget)->findData(
                                    QString::fromLatin1(values[index].value)));
                        break;
                    }
            }
            const QSignalBlocker profileBlocker(outputPathProfile);
            outputPathProfile->setCurrentIndex(outputPathProfile->findData(profile));
            updateOutputCompatibility();
            refreshLimitedTransportControls();
            markDirty();
        };
        connect(outputPathProfile, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [outputPathProfile, applyOutputPathProfile](int)
        { applyOutputPathProfile(outputPathProfile->currentData().toString()); });
        const auto markOutputPathCustom = [this, state, outputPathProfile]
        {
            if (state->loading || state->section.isEmpty() || !document_) return;
            const QString preset = diagnosticPresetForControls(this);
            const QSignalBlocker blocker(outputPathProfile);
            outputPathProfile->setCurrentIndex(outputPathProfile->findData(preset));
            document_->SetKnown(state->section.toStdString(), "output_path_profile", preset.toStdString());
            markDirty();
        };
        for (const Field& field : *fields)
			if (field.key.startsWith(QStringLiteral("diagnostic_")) ||
                field.key == QStringLiteral("output_diagnostics"))
            {
                if (field.kind == Field::Boolean)
                    connect(qobject_cast<QCheckBox*>(field.widget), &QCheckBox::toggled,
                        this, [markOutputPathCustom](bool) { markOutputPathCustom(); });
                else if (field.kind == Field::Choice && field.widget != outputPathProfile)
                    connect(qobject_cast<QComboBox*>(field.widget),
                        qOverload<int>(&QComboBox::currentIndexChanged), this,
                        [markOutputPathCustom](int) { markOutputPathCustom(); });
            }
        auto* resetOutputExperiments = new QPushButton(
            QStringLiteral("Restore Normal Diagnostics"));
        resetOutputExperiments->setObjectName(
            QStringLiteral("config.vprenderer.color.output_experiments.reset_defaults"));
        resetOutputExperiments->setToolTip(QStringLiteral(
            "Restore this profile's normal diagnostic settings."));
        resetOutputExperiments->setAccessibleName(
            QStringLiteral("Restore normal diagnostic settings"));
        connect(resetOutputExperiments, &QPushButton::clicked, this,
            [this, state, applyOutputPathProfile]
        {
            if (state->section.isEmpty() || !document_) return;
            if (QMessageBox::question(this,
                QStringLiteral("Restore normal diagnostics"),
				QStringLiteral("Restore normal diagnostic settings for this output "
				"profile? This leaves display calibration, presentation preference, "
                    "and RGB range unchanged."),
                QMessageBox::Yes | QMessageBox::Cancel,
                QMessageBox::Cancel) != QMessageBox::Yes) return;
            applyOutputPathProfile(QStringLiteral("legacy"));
        });
        form->addRow(QString(), resetOutputExperiments);
    }
    else if (sectionPrefix == QStringLiteral("vprenderer"))
    {
        // No inheritance on this page (GUI only; VP's loader is unchanged).
        // VP layers the default profile under the selected one, so when the
        // page is built every profile, the default included, gets each setting
        // here explicitly, as an unsaved change: a value it inherited at the
        // last save is frozen, and the rest take their unset meaning (Auto,
        // libplacebo's default), never the default profile's. Save and Apply
        // repeat that for settings cleared since.
        static const QString noInheritance = QStringLiteral(
            "Tone settings are saved independently for each profile. "
            "Scaling, debanding and dithering are configured on Scaling / Quality. "
            "Legacy preset defaults are preserved until replaced with explicit choices.");
        noInheritanceNote = helpLabel(noInheritance);
        noInheritanceNote->setObjectName(QStringLiteral("rendererNoInheritanceNote"));
        noInheritanceNote->setStyleSheet(QStringLiteral("color: #ff8d86;"));
        // A setting's unset meaning, spelled out; empty when VP would refuse it.
        const auto unsetValue = [](const Field& field) -> QString {
            const QString builtIn = RenderingBuiltInDefault(field.key);
            std::string expected;
            if (RendererProfileConfig::ValidateProfileSetting("display", field.key.toStdString(), builtIn.toStdString(), expected))
                return builtIn;
            return {};
        };
        renderingFreezePlan = [this, fields, unsetValue, legacyPresetCompatibility] {
            std::vector<RenderingFreezeWrite> writes;
            if (!document_) return writes;
            const bool preservePresets = legacyPresetCompatibility();
            const auto settingOf = [](const DocumentSection& settings, const QString& key) {
                for (const auto& [name, value] : settings)
                    if (key.compare(QString::fromLocal8Bit(name.c_str()), Qt::CaseInsensitive) == 0)
                        return QString::fromLocal8Bit(value.c_str()).trimmed();
                return QString();
            };
            const auto savedSection = [this](const QString& section) -> const DocumentSection* {
                for (const auto& [name, settings] : savedSnapshot_)
                    if (section.compare(QString::fromLocal8Bit(name.c_str()), Qt::CaseInsensitive) == 0)
                        return &settings;
                return nullptr;
            };
            // The default profile at the last save: first in VP's rendering order.
            const DocumentSection* savedDefault = nullptr;
            for (const auto& [name, settings] : savedSnapshot_)
            {
                const auto order = settings.find(kSnapshotSectionOrderKey);
                if (order != settings.end() && order->second == "0" &&
                    ConfigurationApplyPolicy::OrderedProfileGroup(name) == "vprenderer")
                    savedDefault = &settings;
            }
            const auto inheritedValue = [&](const QString& key) {
                return savedDefault ? settingOf(*savedDefault, key) : QString();
            };
            const QStringList profiles = profileSections(QStringLiteral("vprenderer"));
            for (int index = 0; index < profiles.size(); ++index)
            {
                const QString& section = profiles[index];
                const DocumentSection* saved = savedSection(section);
                for (const Field& field : *fields)
                {
                    if (QualityProfileMigration::ProcessingKey(field.key.toStdString()) ||
                        (preservePresets && QualityProfileMigration::PresetValue("high", field.key.toStdString())) ||
                        field.key == QStringLiteral("output_diagnostics") ||
                        field.key == QStringLiteral("diagnostic_disable_shader_cache") ||
                        field.widget->property("requiresExplicitValue").toBool() ||
                        field.widget->property("derivedSetting").toBool() ||
                        (!value(section, field.key).trimmed().isEmpty() &&
                         !(value(section, field.key).trimmed().compare("auto", Qt::CaseInsensitive) == 0 &&
                           QualityProfileMigration::PresetValue("high", field.key.toStdString()))))
                        continue;
                    // Inherited at the last save: keep what it runs now.
                    const QString frozen = saved && saved != savedDefault &&
                        settingOf(*saved, field.key).isEmpty() ? inheritedValue(field.key) : QString();
                    const char* preset = QualityProfileMigration::PresetValue("high", field.key.toStdString());
                    const QString written = frozen.isEmpty() ||
                        (preset && frozen.compare("auto", Qt::CaseInsensitive) == 0) ? unsetValue(field) : frozen;
                    if (!written.isEmpty()) writes.push_back({ section, field.key, written, !frozen.isEmpty() });
                }
            }
            return writes;
        };
        // The plan reads this page's widgets; skip it once the page is gone.
        // What the fill on opening wrote: how many settings, in which profiles.
        auto filled = std::make_shared<std::pair<int, QStringList>>();
        frozenRenderingValue_ = [plan = renderingFreezePlan, page = QPointer<QLabel>(noInheritanceNote)](
            const QString& section, const QString& key) -> QString {
            if (!page) return {};
            for (const RenderingFreezeWrite& write : plan())
                if (write.section == section && write.key == key) return write.value;
            return {};
        };
        freezeRenderingProfiles_ = [this, plan = renderingFreezePlan, page = QPointer<QLabel>(noInheritanceNote), filled] {
            if (!page) return;
            for (const RenderingFreezeWrite& write : plan())
                document_->SetKnown(write.section.toStdString(), write.key.toStdString().c_str(),
                    write.value.toStdString());
            // Keep the notice until persistence actually succeeds.
        };
        fillRenderingProfiles = [this, plan = renderingFreezePlan, filled] {
            if (!document_) return;
            const std::vector<RenderingFreezeWrite> writes = plan();
            for (const RenderingFreezeWrite& write : writes)
            {
                document_->SetKnown(write.section.toStdString(), write.key.toStdString().c_str(),
                    write.value.toStdString());
                ++filled->first;
                const QString label = value(write.section, QStringLiteral("label"));
                const QString name = label.isEmpty() ? ::displayName(write.section, QStringLiteral("vprenderer")) : label;
                if (!filled->second.contains(name)) filled->second << name;
            }
            if (writes.empty()) return;
            // Unsaved migration, with a backup on the eventual explicit Save.
            document_->requiresMigrationBackup = document_->existedAtLoad;
            hasPendingMigrations_ = true;
            dirty_ = true;
            QTimer::singleShot(0, this, [this] { markDirty(); });
        };
        refreshNoInheritanceNote = [this, noInheritanceNote, plan = renderingFreezePlan, filled] {
            QStringList names;
            int count = 0;
            for (const RenderingFreezeWrite& write : plan())
            {
                if (!write.frozen) continue;
                ++count;
                const QString label = value(write.section, QStringLiteral("label"));
                const QString name = label.isEmpty() ? ::displayName(write.section, QStringLiteral("vprenderer")) : label;
                if (!names.contains(name)) names << name;
            }
            const bool migrated = filled->first > 0 && dirty_ &&
                !noInheritanceNote->property("migrationAcknowledged").toBool();
            noInheritanceNote->setVisible(migrated || count > 0);
            noInheritanceNote->setText(migrated ? QStringLiteral(
                "Profiles updated: %1 tone settings now keep their existing values independently. Save or Apply to keep this migration.")
                .arg(filled->first) : QStringLiteral(
                "%1 inherited tone settings will be preserved when you Save or Apply.").arg(count));
            noInheritanceNote->setToolTip(noInheritance + QStringLiteral("\nAffected profiles: ") +
                (migrated ? filled->second : names).join(QStringLiteral(", ")));
        };
        // His grey ("inherited") here marks a value at its unset meaning, Auto
        // and the like; a value taken from another profile is now this one's own.
        restyleRenderingFields = [this, state, fields, unsetValue] {
            if (state->section.isEmpty()) return;
            for (const Field& field : *fields)
            {
                if (field.key == QStringLiteral("output_diagnostics") ||
                    field.key == QStringLiteral("diagnostic_disable_shader_cache") ||
                    field.widget->property("requiresExplicitValue").toBool())
                    continue;
                const QString raw = value(state->section, field.key).trimmed();
                const QString unset = unsetValue(field);
                const bool grey = raw.isEmpty() ||
                    (!unset.isEmpty() && raw.compare(unset, Qt::CaseInsensitive) == 0);
                if (field.widget->property("inherited").toBool() == grey) continue;
                field.widget->setProperty("inherited", grey);
                field.widget->style()->unpolish(field.widget);
                field.widget->style()->polish(field.widget);
            }
        };

        form = addCollapsibleSection(QStringLiteral("toneMapping"),
            QStringLiteral("General"), QStringLiteral(
                "HDR tone mapping, gamut compression, dynamic peak handling, and contrast recovery."), false);
        auto* sdrTargetWhiteLevel = addText(QStringLiteral("Target nits"),
            QStringLiteral("sdr_target_nits"), QStringLiteral("nits"));
        sdrTargetWhiteLevel->setToolTip(QStringLiteral(
            "HDR-to-SDR tone-mapping destination: above 0.000001 through 10000 nits, and above target black. "
            "Does not change SDR input brightness or processing. "
            "Invalid values are rejected when saving; the saved value is retained."));
        sdrTargetWhiteLevel->setValidator(new QDoubleValidator(HdrTargetLuminance::BlackFloor, HdrTargetLuminance::Maximum, -1, sdrTargetWhiteLevel));
        connect(sdrTargetWhiteLevel, &QLineEdit::textChanged, this,
            [this](const QString&) { refreshRendererAutoStatus(); });
        auto* sdrBlackLevel = addText(QStringLiteral("HDR tone-map target black"),
            QStringLiteral("sdr_black_nits"), QStringLiteral("nits"));
        sdrBlackLevel->setToolTip(QStringLiteral(
            "Black level for HDR-to-SDR tone mapping only. Omitted values and legacy Auto default to 0 (0.000001 nit internally); positive values are used as entered. SDR input is unaffected."));
        sdrBlackLevel->setPlaceholderText(QStringLiteral("0 or a measured black level"));
        sdrBlackLevel->setValidator(new QDoubleValidator(0.0, HdrTargetLuminance::Maximum, -1, sdrBlackLevel));
        addRendererAutoStatus(QStringLiteral("sdr_black_nits"), sdrBlackLevel);

        auto wrapToneControl = [&](const ToneMappingTuning::Spec& spec, QLineEdit* edit) {
            auto row = form->takeRow(edit);
            if (row.labelItem) { delete row.labelItem->widget(); delete row.labelItem; }
            delete row.fieldItem;
            auto* control = new ToneMappingControl(spec, edit);
            form->addRow(control);
            return control;
        };
        // General retains its existing Auto status; the new controls show their
        // resolved defaults numerically without creating configuration entries.
        std::array<ToneMappingControl*, ToneMappingTuning::Count> toneControls{};
        const auto addToneControl = [&](int i) {
            const auto& spec = ToneMappingTuning::Specs()[i];
            toneControls[i] = wrapToneControl(spec, addText(QString::fromUtf8(spec.label), QString::fromUtf8(spec.key)));
        };
        // Settings only the promoted VP Renderer runs, each beside the control it works
        // with; any other renderer shows them greyed.
        const QStringList betaRendererKeys{ QStringLiteral("dynamic_target"), QStringLiteral("film_strength"),
            QStringLiteral("mastering_clip"), QStringLiteral("custom_tone_mapping") };
        auto* dynamicTarget = addBoolean(QStringLiteral("Dynamic target nits"), QStringLiteral("dynamic_target"));
        dynamicTarget->setToolTip(QStringLiteral("Automatically trades some scene brightness for highlight headroom. Target nits remains the physical display peak. Default: On. Requires scene-average metadata; peak detection supplies it when available."));
        auto* toneMapping = addChoice(QStringLiteral("Tone mapping"), QStringLiteral("tone_mapping"), { QStringLiteral("spline"), QStringLiteral("bt2390"), QStringLiteral("st2094-40"), QStringLiteral("reinhard") });
        addRendererAutoStatus(QStringLiteral("tone_mapping"), toneMapping);
        addToneControl(ToneMappingTuning::FilmStrength);
        addToneControl(ToneMappingTuning::MasteringClip);
        auto* gamutMapping = addChoice(QStringLiteral("Gamut mapping"), QStringLiteral("gamut_mapping"), { QStringLiteral("perceptual"), QStringLiteral("softclip"), QStringLiteral("relative"), QStringLiteral("desaturate") });
        addRendererAutoStatus(QStringLiteral("gamut_mapping"), gamutMapping);
        auto* customToneMapping = addBoolean(QStringLiteral("Gamut overflow correction (Experimental)"), QStringLiteral("custom_tone_mapping"));
        customToneMapping->setToolTip(QStringLiteral("Off: original tone/gamut mapping. On: smoothly compresses colors near or beyond the target gamut or brightness limits after the selected gamut mapping during HDR tone mapping. May reduce brightness or saturation. Default: Off. Apply to compare."));
        // Each of them carries an amber Beta tag after its label, greyed or not.
        // A slider's label has a fixed width, so it wraps to make room; a
        // checkbox's label widens its column and stays on one line.
        const auto tagBeta = [](QLabel* label, bool wrap) {
            if (!label) return;
            label->setWordWrap(wrap);
            label->setText(label->text().toHtmlEscaped() + QStringLiteral(" <span style=\"color:#e8a93b\">Beta</span>"));
        };
        tagBeta(qobject_cast<QLabel*>(profileFieldLabel(dynamicTarget)), false);
        tagBeta(qobject_cast<QLabel*>(profileFieldLabel(customToneMapping)), false);
        for (int i : { ToneMappingTuning::FilmStrength, ToneMappingTuning::MasteringClip })
            for (auto* label : toneControls[i]->findChildren<QLabel*>())
                if (label->buddy() == toneControls[i]->editor()) tagBeta(label, true);
        QComboBox* peakDetection = nullptr; // heads the Peak Detection section below
        auto* contrastRecovery = addText(QStringLiteral("Contrast recovery (0 to 2)"), QStringLiteral("contrast_recovery"));
        contrastRecovery->setPlaceholderText(QStringLiteral("Auto or a value from 0 to 2"));
        addRendererAutoStatus(QStringLiteral("contrast_recovery"), contrastRecovery);

        // One section for every curve's settings: the chosen curve's show, the
        // rest hide with a note.
        const char* ids[] = { "toneCurves", "tonePeak" };
        const char* headings[] = { "Curves", "Peak Detection" };
        const char* descriptions[] = {
            "Shows the settings the chosen tone-mapping curve uses. Knee controls also apply to ST2094-40.",
            "Controls apply while peak detection is enabled. Defaults follow the selected peak-detection mode." };
        const int starts[] = { 0, ToneMappingTuning::Percentile };
        const int ends[] = { ToneMappingTuning::Percentile, ToneMappingTuning::FilmStrength };
        constexpr int toneSections = static_cast<int>(std::size(ids));
        constexpr int peakSection = toneSections - 1;
        for (int section = 0; section < toneSections; ++section) {
            form = addCollapsibleSection(QString::fromUtf8(ids[section]), QString::fromUtf8(headings[section]),
                QString::fromUtf8(descriptions[section]), false);
            // The peak-detection mode sits with the settings it governs.
            if (section == peakSection) {
                peakDetection = addChoice(QStringLiteral("Peak detection"), QStringLiteral("peak_detection"), { QStringLiteral("AUTO"), QStringLiteral("high_quality"), QStringLiteral("on"), QStringLiteral("off") });
                peakDetection->setItemText(peakDetection->findData(QStringLiteral("on")),
                    QStringLiteral("Standard"));
                addRendererAutoStatus(QStringLiteral("peak_detection"), peakDetection);
            }
            for (int i = starts[section]; i < ends[section]; ++i) {
                const auto& spec = ToneMappingTuning::Specs()[i];
                auto* edit = addText(QString::fromUtf8(spec.label), QString::fromUtf8(spec.key));
                toneControls[i] = wrapToneControl(spec, edit);
            }
            auto* restore = new QPushButton(QStringLiteral("Restore visible defaults"));
            restore->setObjectName(QStringLiteral("config.vprenderer.%1.restore_defaults").arg(QString::fromUtf8(ids[section])));
            restore->setToolTip(QStringLiteral("Restore the built-in defaults of the settings shown in this section for the selected profile."));
            auto* restoreRow = new QHBoxLayout;
            restoreRow->addStretch();
            restoreRow->addWidget(restore);
            form->addRow(restoreRow);
            // Hidden settings keep their values for when they show again.
            connect(restore, &QPushButton::clicked, this, [toneControls, start=starts[section], end=ends[section]] {
                for (int i = start; i < end; ++i)
                    if (!toneControls[i]->isHidden()) toneControls[i]->restoreDefault();
            });
        }
        // Settings the chosen curve or peak detection cannot use are hidden,
        // with a note inside their section, and the charts sit in a third
        // column beside them.
        std::array<QLabel*, toneSections> toneNotes{};
        for (int section = 0; section < toneSections; ++section) {
            const QString id = QString::fromUtf8(ids[section]);
            toneNotes[section] = helpLabel(QString());
            toneNotes[section]->setObjectName(QStringLiteral("rendererSection.%1.hiddenNote").arg(id));
            toneNotes[section]->hide();
            if (auto* content = profileFields->findChild<QWidget*>(QStringLiteral("rendererSection.%1.content").arg(id)))
                if (auto* contentLayout = qobject_cast<QVBoxLayout*>(content->layout()))
                    contentLayout->insertWidget(1, toneNotes[section]);
        }
        auto* peakNote = helpLabel(QString());
        peakNote->setObjectName(QStringLiteral("rendererSection.tonePeak.modeNote"));
        peakNote->hide();
        if (auto* content = profileFields->findChild<QWidget*>(QStringLiteral("rendererSection.tonePeak.content")))
            content->layout()->addWidget(peakNote);
        toneCharts = new ToneChartPanel;
        updateToneControls = [this, toneControls, toneMapping, peakDetection, state, dynamicTarget, customToneMapping] {
            if (state->loading) return;
            const bool beta = rendererChoice_ && effectiveChoiceValue(rendererChoice_).compare(
                QStringLiteral("VP Renderer"), Qt::CaseInsensitive) == 0;
            dynamicTarget->setEnabled(beta);
            customToneMapping->setEnabled(beta);
            QString curve = effectiveChoiceValue(toneMapping);
            if (curve.isEmpty() || curve == "auto") curve = "spline";
            QString peak = effectiveChoiceValue(peakDetection);
            if (peak.isEmpty() || peak == "auto") {
                QString preset = value(state->section, QStringLiteral("quality"));
                const auto profiles = profileSections(QStringLiteral("vprenderer"));
                if (preset.isEmpty() && !profiles.isEmpty()) preset = value(profiles.front(), QStringLiteral("quality"));
                preset = preset.toLower();
                peak = preset == "fast" ? "off" : preset == "balanced" ? "on" : "high_quality";
            }
            for (int i = 0; i < ToneMappingTuning::Count; ++i) {
                const bool enabled = i < ToneMappingTuning::SlopeTuning ? (curve == "spline" || curve == "st2094-40") :
                    i < ToneMappingTuning::KneeOffset ? curve == "spline" :
                    i == ToneMappingTuning::KneeOffset ? curve == "bt2390" :
                    i == ToneMappingTuning::ReinhardContrast ? curve == "reinhard" :
                    i < ToneMappingTuning::FilmStrength ? peak != "off" : beta;
                toneControls[i]->setEnabled(enabled);
                toneControls[i]->refresh();
            }
            toneControls[ToneMappingTuning::Percentile]->setDefault(peak == "high_quality" ? 99.995 : 100.);
            const double low = toneControls[ToneMappingTuning::KneeMinimum]->value();
            const double high = toneControls[ToneMappingTuning::KneeMaximum]->value();
            if (low > 0 && low < .5 && high > .5 && high < 1) {
                toneControls[ToneMappingTuning::KneeDefault]->setBounds(low, high);
                toneControls[ToneMappingTuning::KneeDefault]->setDefault(std::clamp(.4, low, high));
            }
            const double sceneLow = toneControls[ToneMappingTuning::SceneThresholdLow]->value();
            const double sceneHigh = toneControls[ToneMappingTuning::SceneThresholdHigh]->value();
            // Keep drags within the valid window. Zero remains an explicit Off
            // detent; typed values retain the full API range and validation.
            toneControls[ToneMappingTuning::SceneThresholdLow]->setSliderBounds(0.,
                sceneHigh > 0 && sceneHigh <= 100 ? sceneHigh - std::min(.01, sceneHigh / 2.) : 100.);
            toneControls[ToneMappingTuning::SceneThresholdHigh]->setSliderBounds(
                sceneLow > 0 && sceneLow < 100 ? sceneLow + std::min(.01, (100. - sceneLow) / 2.) : 0.,
                sceneLow == 100 ? 0. : 100., sceneLow > 0);
            std::string error, key;
            if (!ToneMappingTuning::Validate([&](const char* name) {
                return toneControls[ToneMappingTuning::Find(name)]->configuredValue().toStdString();
            }, error, key)) toneControls[ToneMappingTuning::Find(key)]->setError(QString::fromStdString(error));
        };
        if (rendererChoice_)
            connect(rendererChoice_, qOverload<int>(&QComboBox::currentIndexChanged), dynamicTarget,
                [updateToneControls] { updateToneControls(); });
        connect(customToneMapping, &QCheckBox::toggled, this, [updateToneControls] { updateToneControls(); });
        // Around his update: hide what he disabled, show the GUI-only rules on
        // the controls, and redraw the charts from the profile as VP resolves
        // it (this profile, then the first profile, then [vprenderer]).
        // As VP will run a profile once saved (no inheritance on this page):
        // its own value, else what the next save writes into it, else Auto.
        auto plannedTone = std::make_shared<std::vector<RenderingFreezeWrite>>();
        const auto sectionTone = [this, plannedTone](const QString& section, const char* key) {
            const QString name = QString::fromUtf8(key);
            const QString own = value(section, name).trimmed();
            if (!own.isEmpty()) return own;
            if (name == QStringLiteral("quality")) {
                const auto profiles = profileSections(QStringLiteral("vprenderer"));
                if (!profiles.isEmpty()) {
                    const auto inherited = value(profiles.front(), name);
                    if (!inherited.isEmpty()) return inherited;
                }
                return value(QStringLiteral("vprenderer"), name, QStringLiteral("high"));
            }
            for (const RenderingFreezeWrite& write : *plannedTone)
                if (write.key == name && write.section.compare(section, Qt::CaseInsensitive) == 0)
                    return write.value;
            return QString();
        };
        const auto inheritedTone = [state, sectionTone](const char* key) { return sectionTone(state->section, key); };
        auto peakNoteSection = std::make_shared<QString>();
        // The key being dragged and its on-screen number; empty when none is.
        auto toneDrag = std::make_shared<std::pair<std::string, QString>>();
        // A chart request from any source of one profile's values: the edited
        // profile, another profile, or an exported profile file.
        const auto requestFrom = [this](const std::function<QString(const char*)>& get) {
            auto request = ToneProfileRequest::From(get, RenderingBuiltInDefault);
            // Edited, compared and preloaded profiles use the same renderer.
            request.betaRenderer = rendererChoice_ && effectiveChoiceValue(rendererChoice_).compare(
                QStringLiteral("VP Renderer"), Qt::CaseInsensitive) == 0;
            for (const auto& section : profileSections(QStringLiteral("vprenderer.scaling"))) {
                const auto preset = value(section, QStringLiteral("quality")).toLower();
                if (!preset.isEmpty() && preset != "high") request.defaultsKnown = false;
            }
            return request;
        };
        const auto toneRequest = [this, inheritedTone, toneDrag, plannedTone, plan = renderingFreezePlan, requestFrom] {
            if (toneDrag->first.empty())
                *plannedTone = plan ? plan() : std::vector<RenderingFreezeWrite>{};
            auto request = requestFrom([&](const char* name) {
                return !toneDrag->first.empty() && toneDrag->first == name ?
                    toneDrag->second.trimmed() : inheritedTone(name);
            });
            request.betaRenderer = rendererChoice_ && effectiveChoiceValue(rendererChoice_).compare(
                QStringLiteral("VP Renderer"), Qt::CaseInsensitive) == 0;
            return request;
        };
        // Compared profiles come from this page: its profiles, or an exported
        // profile file, through the same request as the edited one.
        toneCharts->setCompareSources({
            [this] {
                std::vector<std::pair<QString, QString>> profiles;
                for (const QString& section : profileSections(QStringLiteral("vprenderer")))
                {
                    const QString label = value(section, QStringLiteral("label"));
                    profiles.emplace_back(section, label.isEmpty() ? ::displayName(section, QStringLiteral("vprenderer")) : label);
                }
                return profiles;
            },
            [state] { return state->section; },
            [sectionTone, plannedTone, plan = renderingFreezePlan, requestFrom](const QString& section) {
                *plannedTone = plan ? plan() : std::vector<RenderingFreezeWrite>{};
                return requestFrom([&](const char* name) { return sectionTone(section, name); });
            },
            [requestFrom](const std::map<QString, QString>& values) {
                return requestFrom([&](const char* name) {
                    const auto found = values.find(QString::fromUtf8(name));
                    return found == values.end() ? QString() : found->second;
                });
            } });
        updateToneControls = [his = updateToneControls, toneControls, toneNotes, peakNote, peakNoteSection,
            toneCharts, toneMapping, state, toneRequest, refreshNoInheritanceNote, restyleRenderingFields, betaRendererKeys] {
            his();
            if (state->loading) return;
            refreshNoInheritanceNote();
            restyleRenderingFields();
            if (*peakNoteSection != state->section) peakNote->hide();
            // The curve or peak section a control sits in; -1 for General.
            const auto sectionOf = [&](int i) {
                for (int section = 0; section < toneSections; ++section)
                    if (toneNotes[section]->parentWidget()->isAncestorOf(toneControls[i])) return section;
                return -1;
            };
            // What this profile's own choices rule out is hidden; what the
            // renderer cannot run stays in view, greyed.
            std::array<QStringList, toneSections> hidden;
            for (int i = 0; i < ToneMappingTuning::Count; ++i) {
                const bool shown = toneControls[i]->isEnabled() ||
                    betaRendererKeys.contains(QString::fromUtf8(ToneMappingTuning::Specs()[i].key));
                toneControls[i]->setVisible(shown);
                if (!shown && sectionOf(i) >= 0) hidden[sectionOf(i)] << QString::fromUtf8(ToneMappingTuning::Specs()[i].label);
            }

            // His Validate has already put its error on its control; the GUI-only
            // rules add theirs only when his pass.
            const auto configured = [&](const char* name) {
                return toneControls[ToneMappingTuning::Find(name)]->configuredValue().toStdString();
            };
            std::string error, key;
            ToneGuiRules::Problem problem;
            const bool hisValid = ToneMappingTuning::Validate(configured, error, key);
            const bool rulesValid = !hisValid || ToneGuiRules::Check(configured, problem);
            if (!rulesValid)
                toneControls[ToneMappingTuning::Find(problem.key)]->setError(QString::fromStdString(problem.message));
            const int failing = !hisValid ? ToneMappingTuning::Find(key) :
                !rulesValid ? ToneMappingTuning::Find(problem.key) : -1;

            QString curve = effectiveChoiceValue(toneMapping);
            if (curve.isEmpty() || curve == "auto") curve = "spline";
            const QString curveName = curve == "bt2390" ? QStringLiteral("BT.2390") :
                curve == "st2094-40" ? QStringLiteral("ST2094-40") :
                curve == "reinhard" ? QStringLiteral("Reinhard") : QStringLiteral("Spline");
            for (int section = 0; section < toneSections; ++section) {
                QString text;
                if (!hidden[section].isEmpty())
                    text = section == peakSection ?
                        QStringLiteral("Hidden: %1. Peak detection is off. The profile keeps their values.").arg(
                            hidden[section].join(QStringLiteral(", "))) :
                        QStringLiteral("Hidden: settings the %1 curve does not use. The profile keeps their values.").arg(curveName);
                // A hidden setting still blocks Save and Apply when it breaks a rule.
                if (failing >= 0 && sectionOf(failing) == section && !toneControls[failing]->isEnabled())
                    text += QStringLiteral(" Hidden setting %1 breaks a rule: show it by %2, or reset it.").arg(
                        QString::fromUtf8(ToneMappingTuning::Specs()[failing].label),
                        QString::fromUtf8(ToneGuiRules::ShowHint(failing)));
                toneNotes[section]->setText(text.trimmed());
                toneNotes[section]->setVisible(!text.isEmpty());
            }

            toneCharts->setRequest(toneRequest());
        };
        // His slider holds its edit back until release; while one is dragged,
        // the charts alone follow the number on screen.
        for (int i = 0; i < ToneMappingTuning::Count; ++i) {
            auto* slider = toneControls[i]->findChild<QSlider*>(toneControls[i]->editor()->objectName() + ".slider");
            if (!slider) continue;
            connect(slider, &QSlider::valueChanged, this, [i, slider, toneControls, toneCharts, toneRequest, toneDrag, state] {
                if (state->loading || !slider->isSliderDown()) return;
                *toneDrag = { ToneMappingTuning::Specs()[i].key, toneControls[i]->editor()->text() };
                toneCharts->setRequest(toneRequest());
                toneDrag->first.clear();
            });
        }
        for (auto* control : toneControls)
            connect(control->editor(), &QLineEdit::textChanged, this, [updateToneControls] { updateToneControls(); });
        for (auto* combo : { toneMapping, peakDetection })
            connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this, [updateToneControls] { updateToneControls(); });
        // Target white and black move every curve, so they redraw the charts too.
        for (auto* edit : { sdrTargetWhiteLevel, sdrBlackLevel })
            connect(edit, &QLineEdit::textChanged, this, [updateToneControls] { updateToneControls(); });
        // So do Dynamic target and the renderer (the charts draw the Beta only).
        connect(dynamicTarget, &QCheckBox::toggled, this, [updateToneControls] { updateToneControls(); });
        // Gamut mapping and Gamut overflow correction move the Colour charts.
        connect(gamutMapping, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [updateToneControls] { updateToneControls(); });
        connect(customToneMapping, &QCheckBox::toggled, this, [updateToneControls] { updateToneControls(); });
        if (rendererChoice_)
            connect(rendererChoice_, qOverload<int>(&QComboBox::currentIndexChanged), this,
                [updateToneControls] { updateToneControls(); });
        // Peak-detection mode and percentile are one setting: libplacebo's high
        // quality differs from standard only by percentile 99.995. Changing the
        // mode clears the profile's percentile; a percentile that names a mode
        // selects that mode instead of being stored.
        auto coupling = std::make_shared<bool>(false);
        connect(peakDetection, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [toneControls, peakNote, state, coupling](int) {
            if (state->loading || *coupling) return;
            peakNote->hide();
            toneControls[ToneMappingTuning::Percentile]->restoreDefault();
        });
        connect(toneControls[ToneMappingTuning::Percentile]->editor(), &QLineEdit::textChanged, this,
            [toneControls, peakDetection, peakNote, peakNoteSection, state, coupling](const QString& text) {
            if (state->loading || *coupling) return;
            bool ok = false;
            const double percentile = text.trimmed().toDouble(&ok);
            const char* mode = ok ? ToneGuiRules::ModeForPercentile(percentile) : nullptr;
            const int index = mode ? peakDetection->findData(QString::fromLatin1(mode)) : -1;
            if (index < 0) return;
            *coupling = true;
            peakDetection->setCurrentIndex(index);
            toneControls[ToneMappingTuning::Percentile]->restoreDefault();
            *coupling = false;
            peakNote->setText(QStringLiteral("Percentile %1 is the same as peak detection %2, so the mode was set to %2.")
                .arg(text.trimmed(), peakDetection->itemText(index)));
            *peakNoteSection = state->section;
            peakNote->show();
        });
    }

	else if (sectionPrefix == QStringLiteral("vprenderer.scaling"))
	{
        form = addCollapsibleSection(QStringLiteral("scaling"), QStringLiteral("Scaling"),
			QString(), false);
		auto* upscaler = addChoice(QStringLiteral("Upscaler"),
			QStringLiteral("upscaler"), { QStringLiteral("AUTO"),
			QStringLiteral("ewa_lanczos4sharpest"),
			QStringLiteral("ewa_lanczossharp"), QStringLiteral("ewa_lanczos"),
			QStringLiteral("lanczos"), QStringLiteral("catmull_rom"),
			QStringLiteral("bicubic"), QStringLiteral("gaussian"),
			QStringLiteral("oversample"), QStringLiteral("bilinear"),
			QStringLiteral("nearest"), QStringLiteral("none") });
		upscaler->setItemText(upscaler->findData(QStringLiteral("none")),
			QStringLiteral("Built-in GPU sampling"));
		addRendererAutoStatus(QStringLiteral("upscaler"), upscaler);
		auto* downscaler = addChoice(QStringLiteral("Downscaler"),
			QStringLiteral("downscaler"), { QStringLiteral("AUTO"),
			QStringLiteral("lanczos"), QStringLiteral("mitchell"),
			QStringLiteral("catmull_rom"),
			QStringLiteral("bicubic"), QStringLiteral("gaussian"),
			QStringLiteral("hermite"), QStringLiteral("bilinear"),
			QStringLiteral("box"), QStringLiteral("gpu") });
		downscaler->setItemText(downscaler->findData(QStringLiteral("gpu")),
			QStringLiteral("Built-in GPU sampling"));
		addRendererAutoStatus(QStringLiteral("downscaler"), downscaler);
		auto* antiRinging = addChoice(QStringLiteral("Sigmoid upscaling"),
			QStringLiteral("sigmoid"), { QStringLiteral("AUTO"),
			QStringLiteral("on"), QStringLiteral("off") });
		antiRinging->setToolTip(QStringLiteral(
			"Optional sigmoidization before upscaling. It reduces ringing artifacts; the default is On."));
		addRendererAutoStatus(QStringLiteral("sigmoid"), antiRinging);
        addChoice(QStringLiteral("Chroma upscaler"), QStringLiteral("chroma_upscaler"),
            { "ewa_lanczossharp", "ewa_lanczos", "lanczos", "bicubic", "bilinear" });
        form->addRow(helpLabel(QStringLiteral("Chroma reconstruction applies to 4:2:0 and 4:2:2 input even at native image resolution. Bicubic is the default. RGB input does not need chroma upscaling.")));
        // Moved from the Rendering page: ordinary Scaling settings, inherited
        // from the first Scaling profile like the scalers above.
        form = addCollapsibleSection(QStringLiteral("debandingDithering"), QStringLiteral("Debanding / Dithering"),
            QString(), false);
        auto* debanding = addChoice(QStringLiteral("Debanding"), QStringLiteral("deband_strength"), { QStringLiteral("AUTO"), QStringLiteral("default"), QStringLiteral("light"), QStringLiteral("off") });
        debanding->setItemText(debanding->findData(QStringLiteral("default")), QStringLiteral("Standard"));
        addRendererAutoStatus(QStringLiteral("deband_strength"), debanding);
        auto* dithering = addChoice(QStringLiteral("Dithering"), QStringLiteral("dithering"),
            { "blue_noise", "ordered_fixed", "white_noise", "off" });
        dithering->setToolTip(QStringLiteral(
            "Blue noise is recommended for video. Ordered (fixed) is a fast patterned alternative. "
            "White noise is inexpensive but more visible. Off disables dithering. "
            "Calibration LUT processing runs before final dithering."));
        auto* displayBitDepth = addChoice(QStringLiteral("Dither target depth"),
            QStringLiteral("display_bit_depth"),
            { QStringLiteral("output"), QStringLiteral("10"), QStringLiteral("8") });
        displayBitDepth->setItemText(displayBitDepth->findData(QStringLiteral("output")), QStringLiteral("Match output format"));
        displayBitDepth->setItemText(displayBitDepth->findData(QStringLiteral("10")), QStringLiteral("10-bit"));
        displayBitDepth->setItemText(displayBitDepth->findData(QStringLiteral("8")), QStringLiteral("8-bit"));
        displayBitDepth->setToolTip(QStringLiteral(
            "Dithering precision, clamped to the active surface depth. This does not configure GPU/HDMI bit depth or detect panel precision."));
        addRendererAutoStatus(QStringLiteral("display_bit_depth"), displayBitDepth);
        // Legacy Auto remains accepted in configuration files and is migrated
        // into an explicit preset choice. New edits choose the actual algorithm.
        for (auto* choice : { upscaler, downscaler, antiRinging, debanding, dithering })
        {
            const int automatic = choice->findData(QStringLiteral("AUTO"), Qt::UserRole, Qt::MatchFixedString);
            if (automatic >= 0) choice->removeItem(automatic);
        }
    }

    else if(sectionPrefix==QStringLiteral("vprenderer.motion")) {
        const auto addMotionSection=[&](const QString& id,const QString& heading,const QString& explanation) {
            auto* section=new QWidget(profileFields);
            section->setAccessibleName(heading);
            auto* layout=new QVBoxLayout(section);
            layout->setContentsMargins(0,0,0,4);layout->setSpacing(5);
            auto* title=new QLabel(heading);
            title->setObjectName(QStringLiteral("motionSection.")+id);
            auto font=title->font();font.setBold(true);title->setFont(font);
            layout->addWidget(title);layout->addWidget(helpLabel(explanation));
            auto* controls=new QWidget(section);
            auto* sectionForm=createForm(controls);layout->addWidget(controls);
            profileFieldsLayout->addWidget(section);
            return sectionForm;
        };
        form=addMotionSection(QStringLiteral("smoothMotion"),QStringLiteral("Smooth motion"),
            QStringLiteral("Blends frames to reduce cadence judder; adds buffering."));
        auto* smoothMotion=addChoice(QStringLiteral("Mode"),QStringLiteral("smooth_motion"),{QStringLiteral("off"),QStringLiteral("auto"),QStringLiteral("always")});
        auto* frameMixer=addChoice(QStringLiteral("Mixing filter"),QStringLiteral("frame_mixer"),
            {QStringLiteral("oversample"),QStringLiteral("linear"),QStringLiteral("hermite"),QStringLiteral("mitchell_clamp")});
        frameMixer->setItemText(frameMixer->findData(QStringLiteral("oversample")),
            QStringLiteral("Oversample (default)"));
        form=addMotionSection(QStringLiteral("deinterlacing"),QStringLiteral("Deinterlacing"),
            QStringLiteral("Converts interlaced video to progressive frames. Auto detects input."));
        auto* deinterlacing=addChoice(QStringLiteral("Mode"),QStringLiteral("deinterlace"),{QStringLiteral("auto"),QStringLiteral("off"),QStringLiteral("force")});
        auto* deinterlaceAlgorithm=addChoice(QStringLiteral("Algorithm"),QStringLiteral("deinterlace_algorithm"),{QStringLiteral("bwdif"),QStringLiteral("yadif"),QStringLiteral("bob"),QStringLiteral("weave")});
        auto* fieldOrder=addChoice(QStringLiteral("Field order"),QStringLiteral("field_order"),{QStringLiteral("auto"),QStringLiteral("top"),QStringLiteral("bottom")});
        form=addCollapsibleSection(QStringLiteral("deinterlacingAdvanced"),QStringLiteral("Advanced deinterlacing"),QStringLiteral("Output cadence and YADIF-specific tuning."),false);
        auto* fieldCadence=addChoice(QStringLiteral("Output cadence"),QStringLiteral("deinterlace_cadence"),{QStringLiteral("field"),QStringLiteral("frame")});
        auto* spatialCheck=addChoice(QStringLiteral("YADIF skip spatial check"),QStringLiteral("deinterlace_skip_spatial"),{QStringLiteral("false"),QStringLiteral("true")});
        smoothMotion->setItemText(smoothMotion->findData("off"),"Off");
        smoothMotion->setItemText(smoothMotion->findData("auto"),"Cadence mismatch only");
        smoothMotion->setItemText(smoothMotion->findData("always"),"Always");
        fieldOrder->setItemText(fieldOrder->findData("auto"),"From input");
        fieldOrder->setItemText(fieldOrder->findData("top"),"Top field first");
        fieldOrder->setItemText(fieldOrder->findData("bottom"),"Bottom field first");
        fieldCadence->setItemText(fieldCadence->findData("field"),"Field rate (preserve motion)");
        fieldCadence->setItemText(fieldCadence->findData("frame"),"Frame rate");
        deinterlacing->setItemText(deinterlacing->findData("auto"), "Interlaced input only");
        deinterlacing->setItemText(deinterlacing->findData("force"), "Force");
        for(auto* combo:{deinterlaceAlgorithm}) {
            for(const auto& label: {QStringLiteral("bwdif"),QStringLiteral("yadif")})
                combo->setItemText(combo->findData(label),label.toUpper());
        }
        const auto setMotionHelp=[&](QComboBox* combo,const QString& text) {
            combo->setToolTip(text);
            combo->setProperty("settingHelp",text);
            if(auto* layout=qobject_cast<QFormLayout*>(combo->parentWidget()->layout()))
                if(auto* label=layout->labelForField(combo))label->setToolTip(text);
        };
        setMotionHelp(smoothMotion,QStringLiteral("Smooth motion blends neighboring frames; it does not generate motion-compensated frames like RIFE.\nOff: normal playback (default).\nAuto: blend only when measured source/display rates are not an integer match.\nAlways: blend even at matching rates. Active mixing adds frame buffering."));
        setMotionHelp(frameMixer,QStringLiteral("Applies only to smooth motion.\nOversample: default frame blending.\nHermite: smooth transition between neighboring frames.\nLinear: linear blend between neighboring frames.\nClamped Mitchell: clamped spline frame mixing.\nThese are libplacebo frame mixers, not image upscalers."));
        setMotionHelp(deinterlacing,QStringLiteral("Applies to interlaced input.\nAuto: deinterlace only when input reports interlacing and a known field order (default).\nOff: leave input unchanged.\nForce: apply the selected algorithm even if input is reported progressive; field order must still be known or explicitly selected."));
        setMotionHelp(deinterlaceAlgorithm,QStringLiteral("Applies only to deinterlacing.\nBWDIF: default temporal deinterlacer.\nYADIF: alternative temporal deinterlacer.\nBob: deinterlace each field without neighboring-frame references.\nWeave: preserve both fields in the original frame.\nBWDIF/YADIF use neighboring frames; missing references fall back to Bob."));
        setMotionHelp(fieldOrder,QStringLiteral("The order in which interlaced fields were captured.\nFrom input: use capture metadata (default). Unknown order bypasses deinterlacing.\nTop/Bottom field first: override missing or incorrect metadata. An incorrect order can cause uneven motion."));
        setMotionHelp(fieldCadence,QStringLiteral("Applies only to deinterlacing.\nField rate: submit both fields as separate progressive images to preserve motion (default), limited by the actual display refresh rate.\nFrame rate: submit one field-derived image per source frame."));
        setMotionHelp(spatialCheck,QStringLiteral("Applies only to YADIF. False keeps its spatial check enabled (default). True skips that check. Leave False unless you specifically need this YADIF option."));
        updateToneControls=[smoothMotion,frameMixer,deinterlacing,deinterlaceAlgorithm,fieldOrder,fieldCadence,spatialCheck] {
            frameMixer->setEnabled(smoothMotion->currentData().toString()!="off");
            const bool enabled=deinterlacing->currentData().toString()!="off";
            deinterlaceAlgorithm->setEnabled(enabled);fieldOrder->setEnabled(enabled);fieldCadence->setEnabled(enabled);
            spatialCheck->setEnabled(enabled&&deinterlaceAlgorithm->currentData().toString()=="yadif");
        };
        for(auto* combo:{smoothMotion,deinterlacing,deinterlaceAlgorithm})connect(combo,qOverload<int>(&QComboBox::currentIndexChanged),this,[updateToneControls]{updateToneControls();});

    }
    else if (sectionPrefix == QStringLiteral("vprenderer.subtitles"))
    {
        auto* type = addChoice(QStringLiteral("Processing style"), QStringLiteral("type"),
            {QStringLiteral("off"), QStringLiteral("classic"), QStringLiteral("generated_gray"), QStringLiteral("black")}, false);
        type->setItemText(0, QStringLiteral("Off"));
        type->setItemText(1, QStringLiteral("Classic"));
        type->setItemText(2, QStringLiteral("Move / Reconstruction (Beta)"));
        type->setItemText(3, QStringLiteral("Move / Solid Background (Beta)"));
        auto* scriptHint = addChoice(QStringLiteral("Subtitle script hint"),
            QStringLiteral("subtitle_script_hint"),
            { QStringLiteral("latin"), QStringLiteral("cjk"),
              QStringLiteral("arabic"), QStringLiteral("thai") });
        scriptHint->setItemText(scriptHint->findData(QStringLiteral("latin")),
            QStringLiteral("Latin"));
        scriptHint->setItemText(scriptHint->findData(QStringLiteral("cjk")),
            QStringLiteral("CJK (Chinese / Japanese / Korean)"));
        scriptHint->setItemText(scriptHint->findData(QStringLiteral("arabic")),
            QStringLiteral("Arabic"));
        scriptHint->setItemText(scriptHint->findData(QStringLiteral("thai")),
            QStringLiteral("Thai"));
        scriptHint->setToolTip(QStringLiteral(
            "Guides Alpha's pixel-based grouping of subtitle rows, marks, and spacing. "
            "This does not recognize text or select Windows OCR languages."));
        auto* offset = addText(QStringLiteral("Bar-edge padding / Classic padding"), QStringLiteral("offset_pixels"), QStringLiteral("source pixels"));
        offset->setValidator(new QIntValidator(0,500,offset));
        offset->setToolTip(QStringLiteral("Reserves this many source pixels at the bar-facing edge: below bottom subtitles or above top subtitles. Text is vertically centered in the remaining final subtitle background, including accepted original backing. Floating boxes keep this gap outside the box. In Classic, this is the original subtitle padding."));
        auto* offZoomHold = addText(QStringLiteral("Legacy fit hold (inactive)"), QStringLiteral("off_zoom_hold_seconds"), QStringLiteral("seconds"));
        auto* offZoomValidator = new QDoubleValidator(0,30,3,offZoomHold);
        offZoomValidator->setNotation(QDoubleValidator::StandardNotation);
        offZoomHold->setValidator(offZoomValidator);
        offZoomHold->setReadOnly(true);
        offZoomHold->setToolTip(QStringLiteral("Preserved for configuration compatibility. Caption-driven fit and zoom holds are disabled: subtitles never resize the movie. Classic same-size shifting has separate controls."));
        auto* commonForm=form;
        form = addCollapsibleSection(QStringLiteral("classic"), QStringLiteral("Classic picture movement"), QString(), true);
        auto* classicSection=profileFieldsLayout->itemAt(profileFieldsLayout->count()-1)->widget();
        auto number=[&](const QString& label,const QString& key,double low,double high,const QString& unit) {
            auto* field=addText(label,key,unit);
            if(key==QStringLiteral("subtitle_engage_drift_ms") || key==QStringLiteral("subtitle_release_drift_ms") || key==QStringLiteral("subtitle_target_buffer_pixels"))
                field->setValidator(new QIntValidator(static_cast<int>(low),static_cast<int>(high),field));
            else {
                auto* validator=new QDoubleValidator(low,high,3,field);
                validator->setNotation(QDoubleValidator::StandardNotation);
                field->setValidator(validator);
            }
            return field;
        };
        number(QStringLiteral("Hold after subtitles disappear"),QStringLiteral("subtitle_hold_seconds"),0.25,30,QStringLiteral("seconds"));
        number(QStringLiteral("Engage drift duration"),QStringLiteral("subtitle_engage_drift_ms"),0,30000,QStringLiteral("ms"));
        number(QStringLiteral("Release drift duration"),QStringLiteral("subtitle_release_drift_ms"),0,30000,QStringLiteral("ms"));
        number(QStringLiteral("Target buffer"),QStringLiteral("subtitle_target_buffer_pixels"),0,50,QStringLiteral("source pixels"));
        form = addCollapsibleSection(QStringLiteral("appearance"), QStringLiteral("Subtitle appearance"), QString(), true);
        auto* appearanceSection=profileFieldsLayout->itemAt(profileFieldsLayout->count()-1)->widget();
        auto color=[&](const QString& label,const QString& key) {
            auto* field=addText(label,key,QStringLiteral("RRGGBB"));
            field->setMaxLength(6);
            field->setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral("[0-9A-Fa-f]{6}")),field));
            form->addRow(new InlineColorPicker(field,label));
            return field;
        };
        auto* backgroundGuard = addBoolean(QStringLiteral("Guard oversized subtitle backgrounds"), QStringLiteral("background_sanity_guard"));
        backgroundGuard->setToolTip(QStringLiteral("Automatically size padding to the subtitle text when a detected background has excessive or strongly uneven margins. Keeps all detected lines. Applies to moved subtitles."));
        auto* rounded = addBoolean(QStringLiteral("Rounded corners"), QStringLiteral("rounded_corners"));
        rounded->setToolTip(QStringLiteral("Round the subtitle box corners. Floating boxes round all four corners."));
        auto* edge = addChoice(QStringLiteral("Background edge"), QStringLiteral("background_edge"),
            {QStringLiteral("extend"), QStringLiteral("float")}, false);
        edge->setItemText(0, QStringLiteral("Extend to black bar"));
        edge->setItemText(1, QStringLiteral("Float"));
        edge->setToolTip(QStringLiteral("Float offsets the whole box from the black bar. Original subtitle backing that overlaps the picture always forces extension to the bar."));
        auto* textReduction = addText(QStringLiteral("Text size reduction"),
            QStringLiteral("text_reduction_percent"), QStringLiteral("% (0 = unchanged)"));
        textReduction->setValidator(new QIntValidator(0,75,textReduction));
        textReduction->setToolTip(QStringLiteral(
            "Reduces moved subtitle text size. 0% keeps the current size; "
            "75% reduces it to 25% of its original size. Applies to both moved styles."));
        number(QStringLiteral("Minimum headroom above text"),QStringLiteral("minimum_headroom_pixels"),0,200,QStringLiteral("source pixels"));
        color(QStringLiteral("Text color"),QStringLiteral("subtitle_text_color"))->setToolTip(
            QStringLiteral("White (FFFFFF) preserves the original text. Choose a darker gray to dim it, or a color to tint it. Applies to both Move styles; detection and background are unchanged."));
        color(QStringLiteral("Background color"),QStringLiteral("subtitle_generated_gray_color"));
        color(QStringLiteral("Border color"),QStringLiteral("subtitle_generated_gray_border_color"));
        number(QStringLiteral("Border opacity"),QStringLiteral("subtitle_generated_gray_border_opacity"),0,1,QStringLiteral("0–1"));
        number(QStringLiteral("Border width"),QStringLiteral("subtitle_generated_gray_border_width"),0,8,QStringLiteral("source pixels"));
        form = addCollapsibleSection(QStringLiteral("reconstruction"), QStringLiteral("Reconstruction"), QString(), true);
        auto* reconstructionSection=profileFieldsLayout->itemAt(profileFieldsLayout->count()-1)->widget();
        number(QStringLiteral("Background opacity"),QStringLiteral("subtitle_generated_gray_opacity"),0,1,QStringLiteral("0–1"));
        number(QStringLiteral("Background blur"),QStringLiteral("subtitle_generated_gray_blur_px"),0,30,QStringLiteral("source pixels"));
        number(QStringLiteral("Brightness limit"),QStringLiteral("subtitle_generated_gray_max_luminance"),0.01,1,QStringLiteral("linear 0.01–1"));
        auto* cleanupFill=addChoice(QStringLiteral("Old subtitle area fill"),QStringLiteral("cleanup_fill"),
            {QStringLiteral("mirror"),QStringLiteral("stretch"),QStringLiteral("surround"),QStringLiteral("stable_surround")},false);
        cleanupFill->setItemText(0,QStringLiteral("Mirror nearby picture"));
        cleanupFill->setItemText(1,QStringLiteral("Stretch clean picture"));
        cleanupFill->setItemText(2,QStringLiteral("Blend surrounding picture"));
        cleanupFill->setItemText(3,QStringLiteral("Stable blend surrounding picture"));
        cleanupFill->setToolTip(QStringLiteral("Stretch fills only the old subtitle area inside the picture from a nearby clean strip. It needs at least half a clean picture height and falls back to mirror. Blend surrounding picture combines stretched and mirrored samples from clean edges. Stable blend surrounding picture uses fixed clean samples with a slightly wider, softer border transition for consistent blending during motion. Black bars and subtitle pixels are excluded; hidden detail is approximated."));
        form = addCollapsibleSection(QStringLiteral("hdr_analysis"),
            QStringLiteral("HDR analysis"), QStringLiteral("Protect HDR analysis from subtitles in every processing style."), false);
		pictureOnlyHdrAnalysis = addBoolean(
            QStringLiteral("Limit HDR analysis to picture center"),
            QStringLiteral("hdr_peak_analysis_picture_only"));
        pictureOnlyHdrAnalysis->setToolTip(QStringLiteral(
            "When a current trusted active-picture rectangle is available, "
			"use its configured central height and full available width for "
			"libplacebo's HDR peak and average-luminance analysis. This inset "
			"rejects subtitles and OSDs that cross from a black bar into the "
			"picture. Full-raster, invalid, or stale geometry falls back to "
			"full-frame analysis."));
		motionCompensatedHdrAnalysis = addBoolean(
			QStringLiteral("Protect HDR analysis during subtitle movement"),
			QStringLiteral("hdr_peak_analysis_motion_compensation"));
		motionCompensatedHdrAnalysis->setToolTip(QStringLiteral(
			"Experimental. When fixed center analysis is off, use VP's pending or "
			"active subtitle handling to exclude the affected active-picture "
			"edge from HDR analysis. This uses existing geometry and does not use OCR."));
		// Keep the established Boolean keys as the persistence contract, but
		// present their mutually exclusive semantics as one mode. This also
		// preserves configurations written by earlier VP-0147 test builds.
		pictureOnlyHdrAnalysis->hide();
		motionCompensatedHdrAnalysis->hide();
		if (QWidget* label = profileFieldLabel(pictureOnlyHdrAnalysis))
			label->hide();
		if (QWidget* label = profileFieldLabel(motionCompensatedHdrAnalysis))
			label->hide();
		hdrAnalysisMode = new QComboBox;
		hdrAnalysisMode->setObjectName(controlName(sectionPrefix,
			QStringLiteral("hdr_peak_analysis_mode")));
		hdrAnalysisMode->setAccessibleName(
			QStringLiteral("HDR analysis protection"));
		hdrAnalysisMode->setSizePolicy(
			QSizePolicy::Expanding, QSizePolicy::Fixed);
		hdrAnalysisMode->addItem(QStringLiteral("Off"), QStringLiteral("off"));
		hdrAnalysisMode->addItem(QStringLiteral("Smart (Experimental)"),
			QStringLiteral("automatic"));
		hdrAnalysisMode->addItem(QStringLiteral("Percentage (Beta)"),
			QStringLiteral("fixed"));
		hdrAnalysisMode->setToolTip(QStringLiteral(
			"Off uses normal full-presentation HDR analysis. Smart protects only the "
			"active-picture edge affected by VP's subtitle handling. Percentage "
			"uses the configured top, center, or bottom band. On bar-cropped content it "
			"uses the visible active picture; on full-raster content it uses the final "
			"presentation crop."));
		form->addRow(QStringLiteral("HDR analysis protection"), hdrAnalysisMode);
		hdrAnalysisHeight = addText(
			QStringLiteral("HDR analysis height"),
			QStringLiteral("hdr_peak_analysis_height_percent"),
			QStringLiteral("%"));
		hdrAnalysisHeight->setValidator(new QIntValidator(10, 100, hdrAnalysisHeight));
		hdrAnalysisHeight->setToolTip(QStringLiteral(
			"Percentage of visible picture height analyzed by libplacebo. Smaller values "
			"exclude more subtitle and OSD area."));
		hdrAnalysisHeight->setEnabled(false);
		hdrAnalysisPosition = addChoice(QStringLiteral("HDR analysis position"),
			QStringLiteral("hdr_peak_analysis_position"),
			{ QStringLiteral("top"), QStringLiteral("center"),
				QStringLiteral("bottom") }, false);
		hdrAnalysisPosition->setToolTip(QStringLiteral(
			"Anchors the percentage band within the visible picture. Top is the default "
			"because subtitles are usually at the bottom."));
		hdrAnalysisPosition->setProperty("requiresHdrFixedMode", true);
		hdrAnalysisPosition->setEnabled(false);
		connect(hdrAnalysisMode,
			qOverload<int>(&QComboBox::currentIndexChanged), this,
			[this, state, hdrAnalysisMode, pictureOnlyHdrAnalysis,
			 motionCompensatedHdrAnalysis, hdrAnalysisHeight, hdrAnalysisPosition](int index)
			{
				if (index < 0) return;
				const QString mode = hdrAnalysisMode->itemData(index).toString();
				const bool fixed = mode == QStringLiteral("fixed");
				const bool automatic = mode == QStringLiteral("automatic");
				hdrAnalysisHeight->setEnabled(fixed);
				hdrAnalysisPosition->setEnabled(fixed);
				if (state->loading) return;
				pictureOnlyHdrAnalysis->setChecked(fixed);
				motionCompensatedHdrAnalysis->setChecked(automatic);
                // Persist both halves even if one checkbox did not change:
                // an omitted half must not revive a conflicting legacy mode.
                if (!state->section.isEmpty() && document_) {
                    document_->SetKnown(state->section.toStdString(), "hdr_peak_analysis_picture_only", fixed ? "true" : "false");
                    document_->SetKnown(state->section.toStdString(), "hdr_peak_analysis_motion_compensation", automatic ? "true" : "false");
                    markDirty();
                }
			});
        // Let the scroll area grow to the styled controls' minimum sizes rather
        // than squeezing newly visible sections into the previous style's height.
        for(auto* layout:profileFields->findChildren<QLayout*>())
            layout->setSizeConstraint(QLayout::SetMinimumSize);
        profileFieldsLayout->setSizeConstraint(QLayout::SetMinimumSize);
        detailLayout->setSizeConstraint(QLayout::SetMinimumSize);
        auto update=[type,classicSection,appearanceSection,reconstructionSection,commonForm,offset,offZoomHold,scriptHint] {
            const auto mode=type->currentData().toString();
            classicSection->setVisible(mode==QStringLiteral("classic"));
            appearanceSection->setVisible(mode==QStringLiteral("generated_gray") || mode==QStringLiteral("black"));
            reconstructionSection->setVisible(mode==QStringLiteral("generated_gray"));
            commonForm->setRowVisible(scriptHint->parentWidget(), mode != QStringLiteral("off"));
            commonForm->setRowVisible(offset->parentWidget(),mode!=QStringLiteral("off"));
            commonForm->setRowVisible(offZoomHold->parentWidget(),mode==QStringLiteral("off"));
        };
        connect(type,qOverload<int>(&QComboBox::currentIndexChanged),this,[update](int){update();});
        update();
    }
	else if (sectionPrefix == QStringLiteral("vprenderer.viewport") ||
		sectionPrefix == QStringLiteral("vprenderer.zoom"))
    {
		const bool showGeometry = sectionPrefix == QStringLiteral("vprenderer.viewport");
		const bool showZoom = sectionPrefix == QStringLiteral("vprenderer.zoom");
		if (showGeometry)
		{
        form = addCollapsibleSection(QStringLiteral("geometry"),
            QStringLiteral("Screen geometry"), QStringLiteral(
                "Physical screen shape, picture placement, and fitting controls."), true);
        auto* screenAspect = addText(
            QStringLiteral("Screen aspect ratio"),
            QStringLiteral("screen_aspect"));
        screenAspect->setPlaceholderText(QStringLiteral("Use output display aspect"));
        screenAspect->setToolTip(QStringLiteral(
            "The physical screen shape. Enter a ratio, decimal aspect, or "
            "screen dimensions. If omitted and not inherited, use the output display aspect. This same value controls destination layout, "
            "black-bar cropping, subtitle fitting, and NLS's target aspect."));
        form->addRow(QString(), helpLabel(QStringLiteral(
            "Enter the physical screen shape as a ratio (for example 2.1:1), "
            "a decimal (2.1), or dimensions (2100x1000). VP uses this value "
            "consistently for black bars, cropping, subtitles, and NLS.")));
        auto* verticalAlignment = addChoice(
            QStringLiteral("Vertical picture alignment"),
            QStringLiteral("vertical_alignment"),
            { QStringLiteral("top"), QStringLiteral("center"),
                QStringLiteral("bottom") });
        verticalAlignment->setToolTip(QStringLiteral(
            "Sets the picture's resting position when unused vertical screen "
            "space remains. Subtitle fitting may temporarily move it away "
            "from this edge to keep HDMI subtitle pixels visible."));
        form->addRow(QString(), helpLabel(QStringLiteral(
            "Top and Bottom support one-sided masking. Center preserves the "
            "current presentation. Enabled subtitle fitting can still move "
            "the picture upward or downward as required.")));
        auto* alignmentMode = addChoice(QStringLiteral("Align to"),
            QStringLiteral("picture_alignment_mode"), { QStringLiteral("manual"), QStringLiteral("auto") });
        alignmentMode->setItemText(alignmentMode->findData(QStringLiteral("manual")), QStringLiteral("Raster edge"));
        alignmentMode->setItemText(alignmentMode->findData(QStringLiteral("auto")), QStringLiteral("Screen edge"));
        alignmentMode->setToolTip(QStringLiteral("Align to the full output raster or to the configured visible screen."));
        auto* padding = addText(QStringLiteral("Edge padding"),
            QStringLiteral("screen_edge_padding"), QStringLiteral("px"));
        padding->setValidator(new QIntValidator(-100000, 100000, padding));
        form->addRow(QString(), helpLabel(QStringLiteral(
            "Raster edge: positive padding moves inward. Negative padding acts as zero. "
            "Screen edge: positive moves down and negative moves up. "
            "Center ignores padding.")));
        connect(verticalAlignment, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [verticalAlignment, padding](int) {
                padding->setEnabled(verticalAlignment->currentData().toString() != QStringLiteral("center"));
            });
        anamorphicEnabled = new QCheckBox(QStringLiteral("Enable anamorphic lens compensation"));
        anamorphicEnabled->setObjectName(controlName(sectionPrefix,
            QStringLiteral("anamorphic_enabled")));
        form->addRow(QString(), anamorphicEnabled);
        anamorphicValue = addText(QStringLiteral("Lens expansion ratio"), QStringLiteral("anamorphic_scale"));
        connect(anamorphicEnabled, &QCheckBox::toggled, this, [this, state, anamorphicValue](bool enabled)
        {
            anamorphicValue->setEnabled(enabled);
            if (state->loading || state->section.isEmpty()) return;
            if (!enabled) document_->RemoveKnown(state->section.toStdString(), "anamorphic_scale");
            else if (anamorphicValue->text().trimmed().isEmpty())
            {
                anamorphicValue->setText(QStringLiteral("1:1"));
                document_->SetKnown(state->section.toStdString(), "anamorphic_scale", "1:1");
            }
            markDirty();
        });
        auto* subtitleAspectMax = addText(
            QStringLiteral("Maximum assumed in-picture subtitle aspect"),
            QStringLiteral("subtitle_in_picture_aspect_max"));
        subtitleAspectMax->setPlaceholderText(QStringLiteral("Inherit / off"));
        subtitleAspectMax->setToolTip(QStringLiteral(
            "For a verified snap to this measured aspect or narrower, assume subtitles are inside the picture during the transition. Normal steady-state handling is unchanged. Enter none to disable an inherited value."));
        form->addRow(QString(), helpLabel(QStringLiteral(
            "Optional ratio from 1.0 to 4.0. Enter none to explicitly disable an inherited value.")));
		}
		if (showZoom && !showGeometry)
			form = addPlainForm();
		if (showZoom)
		{
		addBoolean(QStringLiteral("Automatically crop black bars"),
			QStringLiteral("automatic_crop"));
        auto* protection = addText(QStringLiteral("AR oscillation protection"),
            QStringLiteral("ar_oscillation_protection_seconds"), QStringLiteral("seconds"));
        auto* duration = new QDoubleValidator(0, RendererProfileConfig::MAX_AR_OSCILLATION_PROTECTION_SECONDS, 3, protection);
        duration->setLocale(QLocale::c());
        duration->setNotation(QDoubleValidator::StandardNotation);
        protection->setValidator(duration);
        protection->setToolTip(QStringLiteral(
            "VP Renderer waits for a stable aspect after rapid reversals during automatic cropping or nonlinear stretch. "
            "Set to 0 to disable protection. The default is 2 seconds."));
		auto* cropNarrower = addBoolean(
			QStringLiteral("Crop narrower content to fill screen"),
			QStringLiteral("crop_narrower_content_to_fill_screen"));
		auto* cropNarrowerLimit = addText(QStringLiteral("Minimum eligible source aspect"),
			QStringLiteral("crop_narrower_content_aspect_limit"));
		cropNarrowerLimit->setToolTip(QStringLiteral(
            "Applies to content narrower than the screen, down to this source aspect. "
            "Fills the screen by cropping top and bottom. This is an eligibility limit, not the output aspect."));
        cropNarrowerLimit->setPlaceholderText(QStringLiteral("Optional, e.g. 2.20:1"));
		cropNarrowerLimit->setEnabled(cropNarrower->isChecked());
		connect(cropNarrower, &QCheckBox::toggled, this,
			[cropNarrowerLimit](bool enabled)
			{ cropNarrowerLimit->setEnabled(enabled); });

		auto* cropWider = addBoolean(
			QStringLiteral("Crop wider content to fill screen"),
			QStringLiteral("crop_wider_content_to_fill_screen"));
		auto* cropWiderLimit = addText(QStringLiteral("Maximum eligible source aspect"),
			QStringLiteral("crop_wider_content_aspect_limit"));
		cropWiderLimit->setToolTip(QStringLiteral(
            "Applies to content wider than the screen, up to this source aspect. "
            "For a 16:9 screen, 1.90 allows 1.85:1 content to fill by cropping left and right. "
            "This is an eligibility limit, not the output aspect."));
        cropWiderLimit->setPlaceholderText(QStringLiteral("Optional, e.g. 2.76:1"));
		cropWiderLimit->setEnabled(cropWider->isChecked());
		connect(cropWider, &QCheckBox::toggled, this,
			[cropWiderLimit](bool enabled)
			{ cropWiderLimit->setEnabled(enabled); });
		auto* fixedCropAspect = addText(QStringLiteral("Fixed crop aspect"),
			QStringLiteral("fixed_crop_aspect"));
		fixedCropAspect->setPlaceholderText(QStringLiteral("Off; e.g. 2.00:1"));
		fixedCropAspect->setToolTip(QStringLiteral(
			"Center-crop trusted content to this exact aspect before fitting it to the physical screen. "
			"This overrides the fill-screen crop choices for this Zoom profile."));



		}
    }
    else if (sectionPrefix != QStringLiteral("output_display"))
    {
        addText(QStringLiteral("MaxCLL"), QStringLiteral("max_cll"), QStringLiteral("nits"));
        addText(QStringLiteral("MaxFALL"), QStringLiteral("max_fall"), QStringLiteral("nits"));
        addText(QStringLiteral("Mastering minimum"), QStringLiteral("mastering_min_luminance"), QStringLiteral("nits"));
        addText(QStringLiteral("Mastering maximum"), QStringLiteral("mastering_max_luminance"), QStringLiteral("nits"));
    }
    if (sectionPrefix == QStringLiteral("lldv"))
    {
        dvModeControls = new QWidget;
        auto* modeLayout = new QVBoxLayout(dvModeControls);
        modeLayout->setContentsMargins(0, 0, 0, 0);
        modeLayout->setSpacing(8);
        modeLayout->addWidget(new QLabel(QStringLiteral("Input mode")));
        auto* choices = new QHBoxLayout;
        choices->setSpacing(28);
        dvLldvMode = new QRadioButton(QStringLiteral("LLDV"));
        dvLldvMode->setObjectName(QStringLiteral("config.dv.mode.lldv"));
        auto* tunneling = new QRadioButton(QStringLiteral("DV Tunneling"));
        tunneling->setObjectName(QStringLiteral("config.dv.mode.tunneling"));
        auto* modes = new QButtonGroup(dvModeControls);
        modes->addButton(dvLldvMode);
        modes->addButton(tunneling);
        choices->addWidget(dvLldvMode);
        choices->addWidget(tunneling);
        choices->addStretch();
        modeLayout->addLayout(choices);
        auto* summary = helpLabel(QStringLiteral(
            "DV Tunneling uses VP Renderer and needs no additional input settings."));
        modeLayout->addWidget(summary);
        detailLayout->insertWidget(2, dvModeControls);
        fields->push_back({ QStringLiteral("dolby_vision_tunnel"), tunneling, Field::DvMode });

        auto* lldvSettings = new QWidget;
        lldvSettings->setObjectName(QStringLiteral("config.dv.lldv_settings"));
        auto* lldvLayout = new QVBoxLayout(lldvSettings);
        lldvLayout->setContentsMargins(0, 0, 0, 0);
        lldvLayout->setSpacing(12);
        lldvLayout->addWidget(helpLabel(QStringLiteral(
            "Uses this profile's metadata for recognized HDFury LLDV input with DirectShow and VP Renderer.")));
        lldvLayout->addWidget(bindCheckField(QStringLiteral("Alternate LLDV detection"),
            QStringLiteral("general"), QStringLiteral("newlldv")));
        lldvLayout->addWidget(helpLabel(QStringLiteral(
            "Alternate detection applies to all LLDV profiles. Restart VideoProcessor after changing it.")));
        lldvLayout->addWidget(profileFields);
        detailLayout->addWidget(lldvSettings);
        updateDvModeControls = [tunneling, lldvSettings, summary]()
        {
            lldvSettings->setVisible(!tunneling->isChecked());
            summary->setVisible(tunneling->isChecked());
        };
        connect(tunneling, &QRadioButton::toggled, this,
            [this, state, updateDvModeControls](bool enabled)
        {
            updateDvModeControls();
            if (state->loading || state->section.isEmpty() || !document_) return;
            document_->SetKnown(state->section.toStdString(), "dolby_vision_tunnel",
                enabled ? "true" : "false");
            markDirty();
        });
    }
    else if(sectionPrefix==QStringLiteral("vprenderer.motion"))detailLayout->insertWidget(2,profileFields);
    else detailLayout->addWidget(profileFields);
    detailLayout->addStretch();

    const auto updateQueuePolicyPresentation = [queuePolicy, queuePolicySummary,
        profileFields]()
    {
        if (!queuePolicy) return;
        const QString selectedId = queuePolicy->currentData().toString();
        if (selectedId.isEmpty())
        {
            queuePolicySummary->setText(QStringLiteral(
                "Custom queue values are shown in Advanced."));
            if (auto* advanced = profileFields->findChild<QToolButton*>(
                QStringLiteral("rendererSection.queueAdvanced")); advanced &&
                !advanced->isChecked())
                advanced->setChecked(true);
        }
        else
        {
            for (const QueuePolicy& policy : queuePolicies)
                if (selectedId == QString::fromLatin1(policy.id))
                {
                    queuePolicySummary->setText(QString::fromLatin1(policy.summary));
                    break;
                }
        }
    };
    const auto updateQueuePolicyFromValues = [fields, queuePolicy,
        updateQueuePolicyPresentation]()
    {
        if (!queuePolicy) return;
        const auto queueValue = [fields](const QString& key) -> int
        {
            for (const Field& field : *fields)
                if (field.key == key && field.kind == Field::Integer)
                    return qobject_cast<QSpinBox*>(field.widget)->value();
            return -1;
        };
        QString policyId;
        for (const QueuePolicy& policy : queuePolicies)
            if (queueValue(QStringLiteral("queue_size")) == policy.capacity &&
                queueValue(QStringLiteral("lead_frames")) == policy.lead &&
                queueValue(QStringLiteral("target_frames")) == policy.target &&
                queueValue(QStringLiteral("startup_preroll_frames")) == 0 &&
                queueValue(QStringLiteral("active_picture_lookahead_frames")) == 0 &&
                queueValue(QStringLiteral("reset_after_render_restart_seconds")) == 5 &&
                queueValue(QStringLiteral("reset_queue_too_large_percent")) == 75)
            {
                policyId = QString::fromLatin1(policy.id);
                break;
            }
        const QSignalBlocker blocker(queuePolicy);
        queuePolicy->setCurrentIndex(std::max(0, queuePolicy->findData(policyId)));
        updateQueuePolicyPresentation();
    };

    auto loadDetails = [this, state, fields, legacyPresetCompatibility, selectedTitle, name, shortcut, cycleShortcut, rule, ruleField, useRule, remove, up, down, list, sdrGammaEnabled, sdrGammaStatus, desiredSdrGamma, sdrGammaInherit,
		profileFields, sectionPrefix, anamorphicEnabled, anamorphicValue,
		hdrAnalysisMode, pictureOnlyHdrAnalysis,
		motionCompensatedHdrAnalysis, hdrAnalysisHeight, hdrAnalysisPosition,
        deprecatedViewportAlias, queuePolicy, updateQueuePolicyFromValues, updateOutputCompatibility, updateToneControls, dvModeControls, dvLldvMode, updateDvModeControls,
        outputDisplayAuto, outputDisplayAdvanced, outputDisplayAdvancedFields,
        outputDisplayModesList, outputDisplayRestore, refreshOutputDisplayPresentation, requestOutputDisplayAvailability](QListWidgetItem* current)
    {
        state->loading = true;
        state->section = current ? current->data(Qt::UserRole).toString() : QString();
        const bool available = !state->section.isEmpty();
        name->setEnabled(available);
        shortcut->setEnabled(available);
        cycleShortcut->setEnabled(available);
        useRule->setEnabled(available);
        rule->setEnabled(available && useRule->isChecked());
        profileFields->setEnabled(available);
        if (dvModeControls) dvModeControls->setEnabled(available);
        if (sectionPrefix == QStringLiteral("output_display"))
        {
            outputDisplayAuto->setEnabled(available);
            outputDisplayAdvanced->setEnabled(available);
            outputDisplayAdvancedFields->setEnabled(available);
        }
        remove->setEnabled(available && list->count() > 1);
        up->setEnabled(available && list->currentRow() > 0);
        down->setEnabled(available && list->currentRow() + 1 < list->count());
        if (!available)
        {
            selectedTitle->setText(QStringLiteral("Add a profile to configure it"));
            name->clear();
            shortcut->clear();
            cycleShortcut->clear();
            useRule->setChecked(false);
            ruleField->setVisible(false);
            if (sectionPrefix == QStringLiteral("output_display"))
                outputDisplayModesList->clear();
            state->loading = false;
            return;
        }
        const QString section = state->section;
        const QString display = current->data(Qt::UserRole + 1).toString();
        ProfileListController::UpdateSelectedStatus(current, selectedTitle,
            activeProfileSnapshotAvailable_);
        name->setText(display);
        shortcut->setText(canonicalShortcutText(
            value(section, QStringLiteral("shortcut"))));
        cycleShortcut->setText(canonicalShortcutText(
            value(section, QStringLiteral("cycle_shortcut"))));
        const QString expression = value(section, QStringLiteral("when"));
        rule->setPlainText(expression);
        useRule->setChecked(!expression.isEmpty());
        ruleField->setVisible(!expression.isEmpty());
        if (sectionPrefix == QStringLiteral("output_display"))
        {
            const QString defaultSection = list->count() > 0 ?
                list->item(0)->data(Qt::UserRole).toString() : QString();
            const auto displayProfileValue = [this, section, defaultSection](
                const QString& key, const QString& defaultValue) -> QString
            {
                QString configured = value(section, key);
                if (configured.isEmpty() && !defaultSection.isEmpty() &&
                    section.compare(defaultSection, Qt::CaseInsensitive) != 0)
                    configured = value(defaultSection, key);
                return configured.isEmpty() ? defaultValue : configured;
            };
            {
                const QSignalBlocker blocker(monitorChoice_);
                const QString monitor = displayProfileValue(QStringLiteral("monitor"), QStringLiteral("auto"));
                int index = monitorChoice_->findData(monitor, Qt::UserRole, Qt::MatchFixedString);
                if (index < 0) { monitorChoice_->addItem(monitor, monitor); index = monitorChoice_->count() - 1; }
                monitorChoice_->setCurrentIndex(index);
            }
            const QString modePolicy = displayProfileValue(
                QStringLiteral("mode_policy"), QStringLiteral("auto"));
            {
                const QSignalBlocker autoBlocker(outputDisplayAuto);
                const QSignalBlocker advancedBlocker(outputDisplayAdvanced);
                const bool advanced = modePolicy.compare(QStringLiteral("advanced"),
                    Qt::CaseInsensitive) == 0;
                outputDisplayAuto->setChecked(!advanced);
                outputDisplayAdvanced->setChecked(advanced);
            }
            outputDisplayRestore->setChecked(configuredBooleanValue(
                displayProfileValue(QStringLiteral("restore_previous_mode"),
                    QStringLiteral("true")), true));
            outputDisplayModesList->clear();
            const QString configuredModes = displayProfileValue(
                QStringLiteral("allowed_modes"), QString());
            std::vector<DisplayOutputMode> parsedModes;
            std::string modeError;
            if (ParseDisplayOutputModeList(configuredModes.toStdString(),
                parsedModes, modeError))
            {
                for (const DisplayOutputMode& mode : parsedModes)
                {
                    auto* item = new QListWidgetItem;
                    item->setData(Qt::UserRole,
                        QString::fromStdString(FormatDisplayOutputMode(mode)));
                    outputDisplayModesList->addItem(item);
                }
            }
            else if (!configuredModes.trimmed().isEmpty())
            {
                const QStringList rawEntries = configuredModes.split(
                    QRegularExpression(QStringLiteral("[,\\s]+")),
                    Qt::SkipEmptyParts);
                for (const QString& entry : rawEntries)
                {
                    auto* item = new QListWidgetItem;
                    item->setData(Qt::UserRole, entry);
                    outputDisplayModesList->addItem(item);
                }
            }
            outputDisplayAdvancedFields->setVisible(outputDisplayAdvanced->isChecked());
            refreshOutputDisplayPresentation();
        }
        const bool preservePresetDefaults = legacyPresetCompatibility();
        auto fallback = [this, sectionPrefix, section, preservePresetDefaults](const QString& key) -> QString
        {
            if (sectionPrefix == QStringLiteral("vprenderer.zoom") && key == QStringLiteral("ar_oscillation_protection_seconds"))
                return QString::number(RendererProfileConfig::DEFAULT_AR_OSCILLATION_PROTECTION_MS / 1000.0);
            if (sectionPrefix == QStringLiteral("vprenderer.color"))
            {
                if (key == QStringLiteral("target_primaries")) return QStringLiteral("rec709");
                if (key == QStringLiteral("sdr_adjust_gamma")) return QStringLiteral("passthrough");
                if (key == QStringLiteral("sdr_input_transfer")) return QStringLiteral("2.4");
                if (key == QStringLiteral("sdr_lut_input_gamma")) return QStringLiteral("passthrough");
                if (key == QStringLiteral("report_bt2020_to_display")) return QStringLiteral("false");
                if (key == QStringLiteral("assume_p3_mastering")) return QStringLiteral("false");
                if (key == QStringLiteral("hdr_tone_map_target_gamma")) return QStringLiteral("2.2");
                if (key == QStringLiteral("calibration_lut_enabled")) return QStringLiteral("false");
                if (key.startsWith(QStringLiteral("calibration_lut_"))) return QStringLiteral("none");
                if (key.startsWith(QStringLiteral("diagnostic_")) || key == QStringLiteral("output_diagnostics")) return QStringLiteral("false");
                if (key == QStringLiteral("output_path_profile")) return QStringLiteral("legacy");
                return QStringLiteral("auto");
            }
            if (sectionPrefix == QStringLiteral("queue"))
            {
                if (key == QStringLiteral("queue_size")) return QStringLiteral("32");
                if (key == QStringLiteral("lead_frames")) return QStringLiteral("1");
                if (key == QStringLiteral("target_frames")) return QStringLiteral("4");
                if (key == QStringLiteral("active_picture_lookahead_frames")) return QStringLiteral("0");
                if (key == QStringLiteral("startup_preroll_frames")) return QStringLiteral("0");
                if (key == QStringLiteral("steady_reserve_frames")) return QStringLiteral("4");
                if (key == QStringLiteral("reset_after_render_restart_seconds")) return QStringLiteral("5");
                if (key == QStringLiteral("reset_queue_too_large_percent")) return QStringLiteral("75");
            }
            if (sectionPrefix == QStringLiteral("vprenderer.viewport"))
            {
                if (key == QStringLiteral("screen_aspect")) return QString();
                if (key == QStringLiteral("vertical_alignment")) return QStringLiteral("center");
				if (key == QStringLiteral("picture_alignment_mode")) return QStringLiteral("manual");
                if (key == QStringLiteral("screen_edge_padding")) return QStringLiteral("0");
            }
            if (sectionPrefix == QStringLiteral("vprenderer.subtitles")) {
                if (key.startsWith(QStringLiteral("hdr_peak_analysis_"))) {
                    return legacySubtitleHdrValue(key);
                }
                if(key == QStringLiteral("type")) return QStringLiteral("classic");
                if(key == QStringLiteral("subtitle_script_hint")) return QStringLiteral("latin");
                if(key == QStringLiteral("offset_pixels")) return value(section,QStringLiteral("type"))==QStringLiteral("classic") || value(section,QStringLiteral("type")).isEmpty() ? QString::number(RendererProfileConfig::DEFAULT_CLASSIC_SUBTITLE_PADDING_PIXELS) : QStringLiteral("0");
                if(key == QStringLiteral("subtitle_hold_seconds")) return QStringLiteral("2");
                if(key == QStringLiteral("off_zoom_hold_seconds")) return QStringLiteral("2");
                if(key == QStringLiteral("subtitle_engage_drift_ms")) return QString::number(RendererProfileConfig::DEFAULT_CLASSIC_SUBTITLE_ENGAGE_DRIFT_MS);
                if(key == QStringLiteral("subtitle_release_drift_ms")) return QString::number(RendererProfileConfig::DEFAULT_CLASSIC_SUBTITLE_RELEASE_DRIFT_MS);
                if(key == QStringLiteral("subtitle_target_buffer_pixels")) return QStringLiteral("10");
                if(key == QStringLiteral("subtitle_text_color")) return QStringLiteral("FFFFFF");
                if(key == QStringLiteral("subtitle_generated_gray_color")) return value(section,QStringLiteral("type"))==QStringLiteral("black") ? QStringLiteral("000000") : QStringLiteral("040404");
                if(key == QStringLiteral("minimum_headroom_pixels")) return QStringLiteral("12");
                if(key == QStringLiteral("text_reduction_percent")) return QStringLiteral("0");
                if(key == QStringLiteral("rounded_corners")) return QStringLiteral("true");
                if(key == QStringLiteral("background_edge")) return QStringLiteral("extend");
                if(key == QStringLiteral("background_sanity_guard")) return QStringLiteral("true");
                if(key == QStringLiteral("subtitle_generated_gray_border_color")) return QStringLiteral("000000");
                if(key == QStringLiteral("subtitle_generated_gray_border_opacity")) return QStringLiteral("0.65");
                if(key == QStringLiteral("subtitle_generated_gray_border_width")) return QStringLiteral("0");
                if(key == QStringLiteral("subtitle_generated_gray_opacity")) return QStringLiteral("0.85");
                if(key == QStringLiteral("subtitle_generated_gray_blur_px")) return QStringLiteral("3");
                if(key == QStringLiteral("subtitle_generated_gray_max_luminance")) return QStringLiteral("0.16");
                if(key == QStringLiteral("temporal_fill")) return QStringLiteral("false");
                if(key == QStringLiteral("cleanup_fill"))
                    return value(section,QStringLiteral("temporal_fill")).compare(QStringLiteral("true"),Qt::CaseInsensitive)==0
                        ? QStringLiteral("temporal") : QStringLiteral("mirror");
            }
            if (sectionPrefix == QStringLiteral("vprenderer.zoom"))
            {
                if (key == QStringLiteral("subtitle_hold_seconds")) return QStringLiteral("2");
				if (key == QStringLiteral("hdr_peak_analysis_height_percent")) return QStringLiteral("75");
				if (key == QStringLiteral("hdr_peak_analysis_position")) return QStringLiteral("top");
                if (key == QStringLiteral("subtitle_engage_drift_ms")) return QStringLiteral("0");
                if (key == QStringLiteral("subtitle_release_drift_ms")) return QStringLiteral("0");
                if (key == QStringLiteral("subtitle_padding_pixels")) return QStringLiteral("20");
                if (key == QStringLiteral("subtitle_target_buffer_pixels")) return QStringLiteral("10");
            }
            if (sectionPrefix == QStringLiteral("lldv"))
            {
                if (key == QStringLiteral("dolby_vision_tunnel"))
                    return value(QStringLiteral("general"), key,
                        value(QStringLiteral("command_line"), key, QStringLiteral("false")));
                QString enabled = value(QStringLiteral("general"), QStringLiteral("newlldv"));
                if (enabled.isEmpty()) enabled = value(QStringLiteral("general"), QStringLiteral("new_lldv"));
                if (enabled.isEmpty()) enabled = value(QStringLiteral("command_line"), QStringLiteral("newlldv"));
                if (enabled.isEmpty()) enabled = value(QStringLiteral("command_line"), QStringLiteral("new_lldv"));
                const QString normalized = enabled.trimmed().toLower();
                const bool modern = normalized == QStringLiteral("true") || normalized == QStringLiteral("yes") ||
                    normalized == QStringLiteral("on") || normalized == QStringLiteral("1");
                if (key == QStringLiteral("max_cll")) return QStringLiteral("1000");
                if (key == QStringLiteral("max_fall")) return modern ? QStringLiteral("401") : QStringLiteral("1000");
                if (key == QStringLiteral("mastering_min_luminance")) return modern ? QStringLiteral("0.001") : QStringLiteral("0.0001");
                if (key == QStringLiteral("mastering_max_luminance")) return modern ? QStringLiteral("4000") : QStringLiteral("1000");
            }
            if (sectionPrefix == QStringLiteral("vprenderer")) {
                if (QualityProfileMigration::ProcessingKey(key.toStdString())) return {};
                if (preservePresetDefaults && QualityProfileMigration::PresetValue("high", key.toStdString()))
                    return QStringLiteral("AUTO");
                return RenderingBuiltInDefault(key);
            }
            if (sectionPrefix == QStringLiteral("vprenderer.scaling"))
            {
                if (key == QStringLiteral("chroma_upscaler")) return QStringLiteral("bicubic");
                if (const char* preset = QualityProfileMigration::PresetValue("high", key.toStdString()))
                    return preservePresetDefaults ? QStringLiteral("AUTO") : QString::fromLatin1(preset);
            }
            if(sectionPrefix==QStringLiteral("vprenderer.motion")) {
                if(key=="smooth_motion")return "off";
                if(key=="frame_mixer")return "oversample";
                if(key=="deinterlace")return "auto";
                if(key=="deinterlace_algorithm")return "bwdif";
                if(key=="field_order")return "auto";
                if(key=="deinterlace_cadence")return "field";
                if(key=="deinterlace_skip_spatial")return "false";
            }
            return {};
        };
        const bool defaultProfile = list->currentRow() == 0;
        const auto profileValue = [this, deprecatedViewportAlias, sectionPrefix](
            const QString& profileSection, const QString& key) -> QString
        {
            QString configured = value(profileSection, key);
            if (configured.isEmpty() && sectionPrefix == QStringLiteral("vprenderer") &&
                key == QStringLiteral("deband_strength"))
            {
                const QString legacy = value(profileSection, QStringLiteral("deband")).trimmed();
                if (legacy.compare(QStringLiteral("on"), Qt::CaseInsensitive) == 0 ||
                    legacy.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0)
                    configured = QStringLiteral("default");
                else if (legacy.compare(QStringLiteral("off"), Qt::CaseInsensitive) == 0 ||
                    legacy.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0)
                    configured = QStringLiteral("off");
                else if (legacy.compare(QStringLiteral("auto"), Qt::CaseInsensitive) == 0)
                    configured = QStringLiteral("AUTO");
            }
            const QString alias = deprecatedViewportAlias(key);
            if (configured.isEmpty() && !alias.isEmpty())
                configured = value(profileSection, alias);
            return configured;
        };
		for (const Field& field : *fields)
		{
            QString raw = profileValue(section, field.key);
			const bool calibrationLutSlot =
				sectionPrefix == QStringLiteral("vprenderer.color") &&
				(field.key == QStringLiteral("calibration_lut_bt709") ||
                 field.key == QStringLiteral("calibration_lut_p3_d65") ||
                 field.key == QStringLiteral("calibration_lut_bt2020"));
            if (calibrationLutSlot && !raw.isEmpty())
            {
                const QString normalized = QDir::fromNativeSeparators(raw);
                if (normalized != raw)
                {
                    document_->SetKnown(section.toStdString(), field.key.toStdString().c_str(), normalized.toStdString());
                    raw = normalized;
                    markDirty();
                }
            }
			const bool requiresExplicitValue =
				field.widget->property("requiresExplicitValue").toBool();
			const bool scalingDownscaler =
				sectionPrefix == QStringLiteral("vprenderer.scaling") &&
				field.key == QStringLiteral("downscaler");
			if (scalingDownscaler && !preservePresetDefaults && !raw.isEmpty())
			{
				const QString normalized = raw.trimmed().toLower();
                if (normalized == QStringLiteral("none") || normalized == QStringLiteral("ewa_lanczos"))
				{
                    // These retired spellings resolve to the quality preset.
                    // Keep the default explicit instead of inheriting a parent's named filter.
                    raw = QString::fromLatin1(QualityProfileMigration::PresetValue("high", "downscaler"));
                    document_->SetKnown(section.toStdString(), field.key.toStdString().c_str(), raw.toStdString());
					markDirty();
				}
			}
			const bool viewportAspectLimit =
				sectionPrefix == QStringLiteral("vprenderer.zoom") &&
				(field.key == QStringLiteral("crop_narrower_content_aspect_limit") ||
				 field.key == QStringLiteral("crop_wider_content_aspect_limit"));
			if (viewportAspectLimit && !raw.isEmpty())
			{
				AspectRatio ignored;
				std::string parseError;
				if (!AspectRatioParser::Parse(raw.toStdString(), 1.0, 4.0,
					ignored, parseError))
				{
					// Optional limits are best-effort. Clean up any legacy or
					// malformed value on the next save rather than carrying it on.
					document_->RemoveKnown(section.toStdString(),
						field.key.toStdString().c_str());
					raw.clear();
				}
			}
            const bool defaultOnlyRendererField = sectionPrefix == QStringLiteral("vprenderer") &&
                (field.key == QStringLiteral("output_diagnostics") ||
                 field.key == QStringLiteral("diagnostic_disable_shader_cache"));
            const bool defaultOnlyField = defaultOnlyRendererField;
            QString configured = raw;
			if (!requiresExplicitValue && configured.isEmpty() && list->count() > 0)
                configured = defaultProfile ? fallback(field.key) :
                    profileValue(list->item(0)->data(Qt::UserRole).toString(), field.key);
			if (!requiresExplicitValue && configured.isEmpty())
				configured = fallback(field.key);
            const auto concreteChoice = [&](QString choice) {
                const QString lower = choice.trimmed().toLower();
                if (field.key == QStringLiteral("dithering") &&
                    (lower == "auto" || lower == "on" || lower == "true")) return QStringLiteral("blue_noise");
                if (lower != QStringLiteral("auto")) return choice;
                const auto key = field.key.toStdString();
                if (sectionPrefix == "vprenderer" || sectionPrefix == "vprenderer.scaling") {
                    QString quality = value(section, QStringLiteral("quality"));
                    if (quality.isEmpty() && list->count() > 0)
                        quality = profileValue(list->item(0)->data(Qt::UserRole).toString(), QStringLiteral("quality"));
                    if (quality.isEmpty()) quality = QStringLiteral("high");
                    if (const char* preset = QualityProfileMigration::PresetValue(quality.toStdString(), key))
                        return QString::fromLatin1(preset);
                    if (field.key == "tone_mapping") return QStringLiteral("spline");
                    if (field.key == "gamut_mapping") return QStringLiteral("perceptual");
                }
                return choice;
            };
            if (field.kind == Field::Choice) configured = concreteChoice(configured);
            QString resetChoice = defaultProfile ? fallback(field.key) :
                profileValue(list->item(0)->data(Qt::UserRole).toString(), field.key);
            if (resetChoice.isEmpty()) resetChoice = fallback(field.key);
            field.widget->setProperty("resetValue", concreteChoice(resetChoice));
            if (auto* reset = profileFields->findChild<QPushButton*>(field.widget->objectName() + QStringLiteral(".reset_override")))
                reset->setEnabled(!raw.isEmpty());
            // Display the accepted legacy alias as Latin without rewriting the
            // stored profile value; edits persist only after the user changes it.
            if (sectionPrefix == QStringLiteral("vprenderer.subtitles") &&
                field.key == QStringLiteral("subtitle_script_hint") &&
                configured.compare(QStringLiteral("general"), Qt::CaseInsensitive) == 0)
                configured = QStringLiteral("latin");
            if (defaultOnlyField && !defaultProfile && list->count() > 0)
                configured = value(list->item(0)->data(Qt::UserRole).toString(), field.key, fallback(field.key));
            field.widget->setEnabled((!defaultOnlyField || defaultProfile) &&
                !field.widget->property("derivedSetting").toBool());
            field.widget->setProperty("profileSection", section);
			if (field.widget->property("requiresHdrFixedMode").toBool())
			{
				auto* mode = findChild<QComboBox*>(controlName(sectionPrefix,
					QStringLiteral("hdr_peak_analysis_mode")));
				field.widget->setEnabled(mode &&
					mode->currentData().toString() == QStringLiteral("fixed"));
			}
			field.widget->setProperty("effectiveValue", configured);
			field.widget->setProperty("inherited",
				!requiresExplicitValue && raw.isEmpty() && !defaultProfile);
			if (requiresExplicitValue && raw.isEmpty())
				field.widget->setToolTip(QStringLiteral(
					"An explicit value is required for this setting."));
			            else
            {
                if (!field.widget->property("settingHelp").isValid())
                    field.widget->setProperty("settingHelp", field.widget->toolTip());
                QStringList tooltipParts;
                const QString settingHelp=field.widget->property("settingHelp").toString().trimmed();
                if(!settingHelp.isEmpty())tooltipParts.push_back(settingHelp);
                if(raw.isEmpty())tooltipParts.push_back(defaultProfile ?
                    QStringLiteral("Using the built-in default. Editing creates an explicit setting.") :
                    QStringLiteral("Inherited from the default profile. Editing creates an override."));
                field.widget->setToolTip(tooltipParts.join(u'\n'));
            }
            field.widget->style()->unpolish(field.widget);
            field.widget->style()->polish(field.widget);
            if (field.kind == Field::Text)
            {
                QString displayed = configured.compare(
                    QStringLiteral("AUTO"), Qt::CaseInsensitive) == 0 ?
                    QStringLiteral("Auto") : configured;
                if (field.displayScale != 1.0)
                {
                    bool ok = false;
                    const double stored = configured.toDouble(&ok);
                    if (ok)
                        displayed = QString::number(stored * field.displayScale,
                            'g', 12);
                }
                if (auto* tone = ToneMappingControl::For(field.widget)) tone->loadValue(displayed);
                else qobject_cast<QLineEdit*>(field.widget)->setText(displayed);
            }
            else if (field.kind == Field::Integer)
                qobject_cast<QSpinBox*>(field.widget)->setValue(configured.toInt());
            else if (field.kind == Field::SdrGamma)
            {
                const QString mode = configured.toLower();
                const bool retained = mode != QStringLiteral("on") && mode != QStringLiteral("passthrough");
                sdrGammaInherit->setVisible(!defaultProfile);
                sdrGammaInherit->setEnabled(!raw.isEmpty());
                sdrGammaEnabled->setTristate(retained);
                sdrGammaEnabled->setCheckState(retained ? Qt::PartiallyChecked :
                    mode == QStringLiteral("on") ? Qt::Checked : Qt::Unchecked);
                sdrGammaStatus->setText(mode == QStringLiteral("off") ?
                    QStringLiteral("Saved behavior retained: use output transport transfer as SDR input. Click the checkbox to select explicit gamma processing.") :
                    retained ? QStringLiteral("Saved behavior retained: conditional SDR gamma processing. Click the checkbox to select explicit gamma processing.") :
                    mode == QStringLiteral("on") ? QStringLiteral("Compensate for calibrated display gamma to produce the desired SDR gamma when no usable LUT is attached.") :
                    QStringLiteral("No SDR gamma adjustment without a LUT. A usable LUT handles calibration; other processing still applies."));
            }
            else if (field.kind == Field::DvMode)
            {
                const bool tunnel = configuredBooleanValue(configured, false);
                if (tunnel) qobject_cast<QRadioButton*>(field.widget)->setChecked(true);
                else dvLldvMode->setChecked(true);
            }
            else if (field.kind == Field::Boolean)
            {
                auto* check = qobject_cast<QCheckBox*>(field.widget);
                check->setChecked(configuredBooleanValue(configured, false));
            }
            else
            {
                auto* combo = qobject_cast<QComboBox*>(field.widget);
                const bool subtitleCleanupFill =
                    sectionPrefix == QStringLiteral("vprenderer.subtitles") &&
                    field.key == QStringLiteral("cleanup_fill");
                const bool retiredSubtitleFill = subtitleCleanupFill &&
                    configured.compare(QStringLiteral("temporal"), Qt::CaseInsensitive) == 0;
                // Keep saved legacy behavior intact, but never offer it as a
                // selectable fill. Remove the previous profile's placeholder.
                if (subtitleCleanupFill)
                    for (int candidate = combo->count() - 1; candidate >= 0; --candidate)
                        if (combo->itemData(candidate).toString().compare(
                            QStringLiteral("temporal"), Qt::CaseInsensitive) == 0)
                            combo->removeItem(candidate);
                const int autoIndex = combo->findData(QStringLiteral("AUTO"),
                    Qt::UserRole, Qt::MatchFixedString);
                // A VP Renderer root profile already has an explicit quality
                // policy. Where libplacebo offers AUTO, it is the meaningful
                // default: an additional empty "Use default" choice is both
                // redundant and ambiguous. Keep that omission available only
                // to named profiles, where it means inherit this root value.
                const bool rootRendererExplicitDefault = defaultProfile &&
                    sectionPrefix == QStringLiteral("vprenderer") &&
                    (field.key == QStringLiteral("quality") ||
                     field.key == QStringLiteral("target_primaries"));
                const bool scalingAutoChoice = sectionPrefix == QStringLiteral("vprenderer.scaling") && autoIndex >= 0;
                const bool hasUnspecifiedChoice = combo->count() > 0 &&
                    combo->itemData(0).toString().isEmpty();
                static const QStringList calibratedKeys = { "output_gamma", "output_range", "output_transport_gamma", "sdr_adjust_gamma", "sdr_input_transfer", "display_bit_depth", "hdr_tone_map_target_gamma", "sdr_lut_input_gamma" };
                const bool retainedProcessingOverride = sectionPrefix == QStringLiteral("vprenderer") &&
                    QualityProfileMigration::ProcessingKey(field.key.toStdString());
                const bool retiredRootDefault = defaultProfile && !retainedProcessingOverride &&
                    (calibratedKeys.contains(field.key) || calibrationLutSlot);
                if (hasUnspecifiedChoice)
                    if (auto* model = qobject_cast<QStandardItemModel*>(combo->model()))
                        model->item(0)->setEnabled(!retiredRootDefault && !(defaultProfile && scalingAutoChoice));
                const bool hideUnspecifiedChoice = (defaultProfile && calibrationLutSlot) || (retiredRootDefault && (!raw.isEmpty() || field.key == QStringLiteral("sdr_lut_input_gamma"))) || rootRendererExplicitDefault ||
                    (defaultProfile && ((sectionPrefix == QStringLiteral("vprenderer") && !retainedProcessingOverride) || scalingAutoChoice) &&
                        autoIndex >= 0);
                if (auto* view = qobject_cast<QListView*>(combo->view()))
                    view->setRowHidden(0, hasUnspecifiedChoice &&
                        hideUnspecifiedChoice);
                if (calibrationLutSlot)
                    combo->setItemText(combo->findData(QStringLiteral("none")), QStringLiteral("None"));
				const QString inheritedDisplay = calibrationLutSlot
                    ? (configured.compare(QStringLiteral("none"), Qt::CaseInsensitive) == 0 ? QStringLiteral("None") : QFileInfo(configured).completeBaseName())
					: (field.key == QStringLiteral("sdr_lut_input_gamma") && configured == QStringLiteral("passthrough") ?
                        QStringLiteral("No gamma conversion") : friendlyChoiceLabel(configured));
                if (hasUnspecifiedChoice)
                {
					if (requiresExplicitValue && raw.isEmpty())
						combo->setItemText(0, QStringLiteral("Required - select gamut"));
					const bool emptyExternalLutSlot =
						calibrationLutSlot &&
						raw.isEmpty() && configured.isEmpty();
					if (emptyExternalLutSlot)
						combo->setItemText(0, QStringLiteral("None"));
					const int externalLutEffectiveIndex = combo->findData(
						configured, Qt::UserRole, Qt::MatchFixedString);
					const bool inheritedMissingExternalLut =
						calibrationLutSlot &&
						raw.isEmpty() && !configured.isEmpty() &&
						(externalLutEffectiveIndex < 0 || combo->itemData(
							externalLutEffectiveIndex, Qt::UserRole + 1).toBool());
					if ((requiresExplicitValue && raw.isEmpty()) || emptyExternalLutSlot)
					{
						// Keep the explicit required placeholder established above.
					}
					else if (inheritedMissingExternalLut)
						combo->setItemText(0, defaultProfile ?
							QStringLiteral("Default - Missing: %1").arg(inheritedDisplay) :
							QStringLiteral("Inherited - Missing: %1").arg(inheritedDisplay));
					else if (raw.isEmpty() && !configured.isEmpty())
                        combo->setItemText(0, defaultProfile ?
                            (retiredRootDefault ? QStringLiteral("When unset: %1") : QStringLiteral("Default: %1")).arg(inheritedDisplay) :
                            QStringLiteral("Inherited: %1").arg(inheritedDisplay));
                    else
                        combo->setItemText(0, defaultProfile ?
                            QStringLiteral("Use default") : QStringLiteral("Use inherited value"));
                }
                if (hasUnspecifiedChoice && scalingAutoChoice && !defaultProfile)
                    combo->setItemText(0, QStringLiteral("Inherit from default profile"));
                const int effectiveIndex = combo->findData(configured, Qt::UserRole, Qt::MatchFixedString);
                int index = raw.isEmpty() ?
                    (hideUnspecifiedChoice || !hasUnspecifiedChoice ? effectiveIndex : 0) :
                    (configured.isEmpty() && hasUnspecifiedChoice ? 0 :
                        combo->findData(configured, Qt::UserRole, Qt::MatchFixedString));
                if (index < 0)
                    for (int candidate = 0; candidate < combo->count(); ++candidate)
                        if (combo->itemData(candidate).toString().compare(
                            configured, Qt::CaseInsensitive) == 0)
                        { index = candidate; break; }
				if (index < 0)
                {
                    const bool legacyAuto = configured.compare(QStringLiteral("auto"), Qt::CaseInsensitive) == 0;
                    combo->addItem(legacyAuto ? (field.key == QStringLiteral("sdr_input_transfer") ? QStringLiteral("SDR reference: 2.4") : QStringLiteral("Saved automatic policy")) :
                        calibrationLutSlot ? QStringLiteral("Missing: %1").arg(configured) : friendlyChoiceLabel(configured), configured);
                    if (calibrationLutSlot)
                        combo->setItemData(combo->count() - 1, true, Qt::UserRole + 1);
                    if (legacyAuto)
                        if (auto* model = qobject_cast<QStandardItemModel*>(combo->model()))
                            model->item(combo->count() - 1)->setEnabled(false);
                    index = combo->count() - 1;
                }
                if (retiredSubtitleFill)
                {
                    // A disabled, hidden current-value placeholder avoids both
                    // silent migration and reintroducing Temporal in the popup.
                    combo->setItemText(index, QStringLiteral("Saved legacy fill - choose a replacement"));
                    if (auto* model = qobject_cast<QStandardItemModel*>(combo->model()))
                        model->item(index)->setEnabled(false);
                    if (auto* view = qobject_cast<QListView*>(combo->view()))
                        view->setRowHidden(index, true);
                }
                if (hasUnspecifiedChoice && !calibrationLutSlot) {
                    const int concreteIndex = configured.isEmpty() ? -1 :
                        combo->findData(configured, Qt::UserRole, Qt::MatchFixedString);
                    combo->removeItem(0);
                    index = concreteIndex > 0 ? concreteIndex - 1 : -1;
                    if (index < 0 && configured.isEmpty())
                        combo->setPlaceholderText(sectionPrefix == "vprenderer" &&
                            QualityProfileMigration::ProcessingKey(field.key.toStdString()) ?
                            QStringLiteral("Follows selected Scaling profile") : QStringLiteral("Not configured"));
                }
                for (int candidate = 0; candidate < combo->count(); ++candidate) {
                    const QString data = combo->itemData(candidate).toString().toLower();
                    const bool legacyCubic = field.key == "frame_mixer" && data == "cubic";
                    const bool retired = legacyCubic || (field.key == "dithering" &&
                        (data == "ordered_lut" || data.startsWith("error_diffusion_") || data == "on" || data == "auto"));
                    const bool staticAuto = data == "auto" &&
                        (sectionPrefix == "vprenderer" || sectionPrefix == "vprenderer.scaling");
                    if (retired || staticAuto) {
                        if (auto* model = qobject_cast<QStandardItemModel*>(combo->model())) model->item(candidate)->setEnabled(false);
                        if (auto* view = qobject_cast<QListView*>(combo->view())) view->setRowHidden(candidate, true);
                        if (candidate == index) {
                            combo->setPlaceholderText(legacyCubic ? QStringLiteral("Saved legacy mixer: Cubic (no mixing)") :
                                QStringLiteral("Saved legacy method: %1").arg(friendlyChoiceLabel(configured)));
                            index = -1;
                        }
                    }
                }
                combo->setCurrentIndex(index);
            }
        }
        if (desiredSdrGamma) desiredSdrGamma->setEnabled(true);
        if (anamorphicEnabled && anamorphicValue)
        {
            const QString configured = value(section, QStringLiteral("anamorphic_scale"));
            anamorphicEnabled->setChecked(!configured.isEmpty());
            anamorphicValue->setEnabled(!configured.isEmpty());
            if (configured.isEmpty()) anamorphicValue->setText(QStringLiteral("1:1"));
        }
		if (hdrAnalysisMode && pictureOnlyHdrAnalysis &&
			motionCompensatedHdrAnalysis && hdrAnalysisHeight &&
			hdrAnalysisPosition)
		{
			const QString mode = pictureOnlyHdrAnalysis->isChecked()
				? QStringLiteral("fixed")
				: (motionCompensatedHdrAnalysis->isChecked()
					? QStringLiteral("automatic") : QStringLiteral("off"));
			const QSignalBlocker blocker(hdrAnalysisMode);
			hdrAnalysisMode->setCurrentIndex(hdrAnalysisMode->findData(mode));
			hdrAnalysisHeight->setEnabled(mode == QStringLiteral("fixed"));
			hdrAnalysisPosition->setEnabled(mode == QStringLiteral("fixed"));
		}
        if (queuePolicy)
            updateQueuePolicyFromValues();
        updateOutputCompatibility();
        if (sectionPrefix == QStringLiteral("vprenderer.color"))
            if (auto* preset = profileFields->findChild<QComboBox*>("config.vprenderer.color.output_path_profile"))
            {
                const QString rawPreset = preset->currentData().toString();
                if (rawPreset.isEmpty() || rawPreset == "legacy" || rawPreset == "proposed" || rawPreset == "custom")
                {
                    const QSignalBlocker blocker(preset);
                    preset->setCurrentIndex(preset->findData(diagnosticPresetForControls(profileFields)));
                    preset->setToolTip("Derived from the effective diagnostic flags. Selecting a preset writes those flags; a saved preset name alone does not enable them.");
                }
            }
        state->loading = false;
        if (sectionPrefix == QStringLiteral("output_display")) requestOutputDisplayAvailability();
        updateToneControls();
        updateDvModeControls();
		if (sectionPrefix == QStringLiteral("vprenderer.viewport"))
		{
			auto* alignment = profileFields->findChild<QComboBox*>(
				controlName(sectionPrefix, QStringLiteral("vertical_alignment")));
			auto* padding = profileFields->findChild<QLineEdit*>(
				controlName(sectionPrefix, QStringLiteral("screen_edge_padding")));
            if (padding) padding->setEnabled(alignment &&
                alignment->currentData().toString() != QStringLiteral("center"));
		}
        refreshLimitedTransportControls();
        refreshCalibrationControls();
        if (sectionPrefix == QStringLiteral("vprenderer") ||
			sectionPrefix == QStringLiteral("vprenderer.scaling") ||
            sectionPrefix == QStringLiteral("vprenderer.color"))
            refreshRendererAutoStatus();
    };

    if (sectionPrefix == QStringLiteral("vprenderer.subtitles")) {
        const QPointer<QListWidget> guardedList=list;
        refreshSubtitleHdrFallback_=[this,state,fields,guardedList,hdrAnalysisMode,
            pictureOnlyHdrAnalysis,motionCompensatedHdrAnalysis,hdrAnalysisHeight,hdrAnalysisPosition] {
            if (!guardedList || state->loading || state->section.isEmpty()) return;
            for (const Field& field : *fields) {
                if (!field.key.startsWith(QStringLiteral("hdr_peak_analysis_"))) continue;
                // Preserve both the current profile's edits and explicit values
                // inherited from the default Subtitle profile.
                if (!value(state->section,field.key).isEmpty() ||
                    (guardedList->count()>0 && !value(guardedList->item(0)->data(Qt::UserRole).toString(),field.key).isEmpty())) continue;
                const QString inherited=legacySubtitleHdrValue(field.key);
                const QSignalBlocker blocker(field.widget);
                if (field.kind==Field::Boolean)
                    qobject_cast<QCheckBox*>(field.widget)->setChecked(configuredBooleanValue(inherited,false));
                else if (field.kind==Field::Text)
                    qobject_cast<QLineEdit*>(field.widget)->setText(inherited);
                else if (field.kind==Field::Choice) {
                    auto* combo=qobject_cast<QComboBox*>(field.widget);
                    combo->setCurrentIndex(combo->findData(inherited));
                }
                field.widget->setProperty("effectiveValue",inherited);
            }
            const QString mode=pictureOnlyHdrAnalysis->isChecked() ? QStringLiteral("fixed") :
                (motionCompensatedHdrAnalysis->isChecked()?QStringLiteral("automatic"):QStringLiteral("off"));
            const QSignalBlocker blocker(hdrAnalysisMode);
            hdrAnalysisMode->setCurrentIndex(hdrAnalysisMode->findData(mode));
            hdrAnalysisHeight->setEnabled(mode==QStringLiteral("fixed"));
            hdrAnalysisPosition->setEnabled(mode==QStringLiteral("fixed"));
        };
        auto* style=profileFields->findChild<QComboBox*>(controlName(sectionPrefix,QStringLiteral("type")));
        connect(style,qOverload<int>(&QComboBox::currentIndexChanged),this,[state,list,loadDetails](int) {
            if(!state->loading) loadDetails(list->currentItem());
        });
    }

    if (sectionPrefix == QStringLiteral("vprenderer.color"))
        if (auto* response = combinedSdrResponse)
            connect(response, qOverload<int>(&QComboBox::activated), this,
                [this, state, list, loadDetails, response](int index)
            {
                if (state->loading || list->currentRow() <= 0 || !document_ ||
                    response->itemData(index).toString() != QStringLiteral("__inherit")) return;
                document_->RemoveKnown(state->section.toStdString(), "sdr_adjust_gamma");
                document_->RemoveKnown(state->section.toStdString(), "sdr_input_transfer");
                markDirty();
                loadDetails(list->currentItem());
            });

    if (sdrGammaInherit)
        connect(sdrGammaInherit, &QPushButton::clicked, this, [this, state, list, loadDetails]()
        {
            if (state->loading || list->currentRow() <= 0 || !document_) return;
            document_->RemoveKnown(state->section.toStdString(), "sdr_adjust_gamma");
            markDirty();
            loadDetails(list->currentItem());
        });

    if (queuePolicy)
    {
        auto* advanced = profileFields->findChild<QToolButton*>(
            QStringLiteral("rendererSection.queueAdvanced"));
        connect(advanced, &QToolButton::toggled, this, [queuePolicy, advanced](bool open)
        {
            if (!open && queuePolicy->currentData().toString().isEmpty())
                advanced->setChecked(true);
        });
        connect(queuePolicy, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this, queuePolicy, state, fields, updateQueuePolicyPresentation](int index)
        {
            if (state->loading || state->section.isEmpty() || !document_ || index < 0) return;
            const QString selectedId = queuePolicy->itemData(index).toString();
            if (selectedId.isEmpty())
            {
                updateQueuePolicyPresentation();
                return;
            }
            const QueuePolicy* selected = nullptr;
            for (const QueuePolicy& policy : queuePolicies)
                if (selectedId == QString::fromLatin1(policy.id)) { selected = &policy; break; }
            if (!selected) return;
            const std::string section = state->section.toStdString();
            const auto setValue = [this, &section](const char* key, int value)
            {
                document_->SetKnown(section, key, std::to_string(value));
            };
            setValue("queue_size", selected->capacity);
            setValue("lead_frames", selected->lead);
            setValue("startup_preroll_frames", 0);
            setValue("target_frames", selected->target);
            setValue("active_picture_lookahead_frames", 0);
            setValue("reset_after_render_restart_seconds", 5);
            setValue("reset_queue_too_large_percent", 75);
            for (const Field& field : *fields)
                if (field.kind == Field::Integer)
                {
                    int value = 0;
                    if (field.key == QStringLiteral("queue_size")) value = selected->capacity;
                    else if (field.key == QStringLiteral("lead_frames")) value = selected->lead;
                    else if (field.key == QStringLiteral("target_frames")) value = selected->target;
                    else if (field.key == QStringLiteral("reset_after_render_restart_seconds")) value = 5;
                    else if (field.key == QStringLiteral("reset_queue_too_large_percent")) value = 75;
                    QSignalBlocker blocker(field.widget);
                    qobject_cast<QSpinBox*>(field.widget)->setValue(value);
                }
            markDirty();
            updateQueuePolicyPresentation();
        });
        for (const Field& field : *fields)
            if (field.kind == Field::Integer)
                connect(qobject_cast<QSpinBox*>(field.widget),
                    qOverload<int>(&QSpinBox::valueChanged), this,
                    [state, updateQueuePolicyFromValues](int)
                {
                    if (state->loading) return;
                    updateQueuePolicyFromValues();
                });
    }

    if(document_ && sectionPrefix==QStringLiteral("vprenderer.motion") && profileSections(sectionPrefix).isEmpty()) {
        // Seed the final named form so Cancel/reopen does not introduce a second migration.
        document_->AddSection("vprenderer.motion.Default");
        const std::pair<const char*,const char*> defaults[]={
            {"label","Default"},{"smooth_motion","off"},{"frame_mixer","oversample"},
            {"deinterlace","auto"},{"deinterlace_algorithm","bwdif"},{"field_order","auto"},
            {"deinterlace_cadence","field"},{"deinterlace_skip_spatial","false"}};
        for(const auto& entry:defaults)document_->SetKnown("vprenderer.motion.Default",entry.first,entry.second);
    }
    ProfileListPolicy listPolicy;
    listPolicy.sections = [this, sectionPrefix]
        { return profileSections(sectionPrefix); };
    listPolicy.displayName = [this, sectionPrefix](const QString& section)
    {
        const QString configuredLabel = value(section, QStringLiteral("label"));
        return configuredLabel.isEmpty() ?
            ::displayName(section, sectionPrefix) : configuredLabel;
    };
    listPolicy.addProfile = [this, sectionPrefix]() -> QString
    {
        if (!document_) return {};
        const auto previousTransport = outputTransportSelections();
        const QStringList existing = profileSections(sectionPrefix);
        for (int number = 1; number <= 1000; ++number)
        {
            const QString requested = QStringLiteral("New %1").arg(number);
            const QString candidate = sectionPrefix + u'.' +
                profileIdentifier(requested);
            bool nameInUse = false;
            for (const QString& existingSection : existing)
            {
                const QString configuredLabel = value(existingSection,
                    QStringLiteral("label"));
                const QString existingName = configuredLabel.isEmpty() ?
                    ::displayName(existingSection, sectionPrefix) : configuredLabel;
                nameInUse = nameInUse ||
                    existingName.compare(requested, Qt::CaseInsensitive) == 0;
            }
            if (!nameInUse && !existing.contains(candidate, Qt::CaseInsensitive) &&
                document_->AddSection(candidate.toStdString()))
            {
                if (existing.isEmpty()) seedCalibratedProfile(sectionPrefix, candidate);
                if (sectionPrefix == QStringLiteral("vprenderer.color")) synchronizeLimitedTransportFlags(previousTransport);
                return candidate;
            }
        }
        setStatus(QStringLiteral(
            "Cannot add profile: New 1 through New 1000 are already in use."), true);
        return {};
    };
    listPolicy.removeProfile = [this, sectionPrefix](const QString& section)
    {
        const auto before = outputTransportSelections();
        const bool changed = document_ && document_->RemoveSection(section.toStdString());
        if (changed && sectionPrefix == QStringLiteral("vprenderer.color")) synchronizeLimitedTransportFlags(before);
        return changed;
    };
    listPolicy.normalizeForOrdering = [this, sectionPrefix](const QString& section)
    {
        if (!document_ || section.compare(sectionPrefix,
            Qt::CaseInsensitive) != 0)
            return section;
        const QStringList sections = profileSections(sectionPrefix);
        QString renamed = sectionPrefix + QStringLiteral(".profile_1");
        int suffix = 2;
        while (sections.contains(renamed, Qt::CaseInsensitive))
            renamed = sectionPrefix + QStringLiteral(".profile_%1").arg(suffix++);
        if (!document_->RenameSection(sectionPrefix.toStdString(),
            renamed.toStdString()))
            return section;
        markDirty();
        return renamed;
    };
    listPolicy.moveAfter = [this, sectionPrefix](const QString& section, const QString& previous)
    {
        const auto before = outputTransportSelections();
        const bool changed = document_ && document_->MoveSectionAfter(section.toStdString(), previous.toStdString());
        if (changed && sectionPrefix == QStringLiteral("vprenderer.color")) synchronizeLimitedTransportFlags(before);
        return changed;
    };
    listPolicy.markDirty = [this] { markDirty(); };
    listPolicy.refreshIndicators = [this] { refreshActiveProfileIndicators(); };
    if (renderingFreezePlan)
    {
        // Tone Mapping: a new profile starts with every setting explicit
        // (Auto), so it never shows or runs the default profile's values.
        listPolicy.addProfile = [this, his = listPolicy.addProfile, plan = renderingFreezePlan]() -> QString
        {
            const QString section = his();
            if (!section.isEmpty() && document_)
                for (const RenderingFreezeWrite& write : plan())
                    if (write.section.compare(section, Qt::CaseInsensitive) == 0)
                        document_->SetKnown(write.section.toStdString(), write.key.toStdString().c_str(),
                            write.value.toStdString());
            return section;
        };
    }
    auto* profileList = new ProfileListController(this, this, list, add,
        remove, up, down, std::move(listPolicy));
    profileList->setCurrentChanged(loadDetails);
    std::function<void(const QString&)> refresh = [profileList](const QString& wanted)
        { profileList->refresh(wanted); };
    if (renderingFreezePlan)
    {
        // Tone Mapping only: one "+ Add profile" button with a menu to add a
        // new profile, duplicate, import or export. His Add button stays in the
        // page, hidden, and "New profile" presses it. What a copy or a file
        // carries is the profile's own settings plus what the next save writes
        // into it, so it never depends on the default profile; never its
        // shortcut keys.
        auto* profileMenu = new QPushButton(QStringLiteral("+ Add profile"));
        profileMenu->setObjectName(QStringLiteral("rendererProfileMenu"));
        auto* menu = new QMenu(profileMenu);
        profileMenu->setMenu(menu);
        listLayout->insertWidget(listLayout->indexOf(add) + 1, profileMenu);
        add->hide();
        connect(menu->addAction(QStringLiteral("New profile")), &QAction::triggered, add, &QPushButton::click);
        QAction* duplicateAction = menu->addAction(QStringLiteral("Duplicate selected"));
        QAction* importAction = menu->addAction(QStringLiteral("Import from file..."));
        menu->addSeparator();
        QAction* exportAction = menu->addAction(QStringLiteral("Export selected..."));

        const auto profileName = [this](const QString& section) {
            const QString label = value(section, QStringLiteral("label"));
            return label.isEmpty() ? displayName(section, QStringLiteral("vprenderer")) : label;
        };
        const auto carried = [](const QString& key) {
            return key != QStringLiteral("label") && key != QStringLiteral("shortcut") &&
                key != QStringLiteral("cycle_shortcut");
        };
        const auto profileSettings = [this, carried, plan = renderingFreezePlan](const QString& section) {
            std::vector<std::pair<QString, QString>> settings;
            for (const auto& setting : document_->SectionSettings(section.toStdString()))
            {
                const QString key = QString::fromLocal8Bit(setting.first.c_str()).toLower();
                if (carried(key)) settings.emplace_back(key, QString::fromLocal8Bit(setting.second.c_str()));
            }
            const auto profiles = profileSections(QStringLiteral("vprenderer"));
            if (!profiles.isEmpty() && section.compare(profiles.front(), Qt::CaseInsensitive) != 0) {
                for (const auto& setting : document_->SectionSettings(profiles.front().toStdString())) {
                    const QString key = QString::fromStdString(setting.first).toLower();
                    if (!QualityProfileMigration::ProcessingKey(setting.first) && key != QStringLiteral("quality")) continue;
                    if (std::none_of(settings.begin(), settings.end(), [&](const auto& item) { return item.first == key; }))
                        settings.emplace_back(key, QString::fromStdString(setting.second));
                }
            }
            for (const RenderingFreezeWrite& write : plan())
                if (write.section.compare(section, Qt::CaseInsensitive) == 0)
                {
                    const auto existing = std::find_if(settings.begin(), settings.end(),
                        [&](const auto& setting) { return setting.first == write.key; });
                    if (existing != settings.end()) existing->second = write.value;
                    else settings.emplace_back(write.key, write.value);
                }
            return settings;
        };
        // His rename rules: names unique, and encoded in 64 characters or fewer.
        const auto nameInUse = [this, profileName](const QString& name) {
            const QString section = QStringLiteral("vprenderer.") + profileIdentifier(name);
            for (const QString& existing : profileSections(QStringLiteral("vprenderer")))
                if (profileName(existing).compare(name, Qt::CaseInsensitive) == 0 ||
                    existing.compare(section, Qt::CaseInsensitive) == 0)
                    return true;
            return false;
        };
        // Adds a profile only if his whole-configuration check passes with it.
        const auto addProfileFrom = [this, refresh, plan = renderingFreezePlan](const QString& name,
            const std::vector<std::pair<QString, QString>>& settings)
        {
            const QString identifier = profileIdentifier(name);
            if (identifier.isEmpty() || identifier.size() > 64)
            {
                QMessageBox::warning(this, QStringLiteral("Profile name"),
                    QStringLiteral("Profile names must encode to 64 characters or fewer."));
                return;
            }
            const std::string section = (QStringLiteral("vprenderer.") + identifier).toStdString();
            ConfigEditorCore::ConfigDocument candidate = *document_;
            candidate.AddSection(section);
            for (const auto& setting : settings)
                candidate.SetKnown(section, setting.first.toStdString().c_str(), setting.second.toStdString());
            std::wstring error;
            if (!ConfigEditorCore::ValidateCandidate(candidate, error))
            {
                std::wstring currentError;
                const bool currentValid = ConfigEditorCore::ValidateCandidate(*document_, currentError);
                QMessageBox::warning(this, QStringLiteral("Profile not added"), currentValid ?
                    QStringLiteral("The profile was not added: %1").arg(QString::fromStdWString(error)) :
                    QStringLiteral("Fix the configuration's current errors first: %1").arg(QString::fromStdWString(currentError)));
                return;
            }
            document_->AddSection(section);
            for (const auto& setting : settings)
                document_->SetKnown(section, setting.first.toStdString().c_str(), setting.second.toStdString());
            const QString added = QString::fromStdString(section);
            for (const RenderingFreezeWrite& write : plan()) // anything the file left out: Auto
                if (write.section.compare(added, Qt::CaseInsensitive) == 0)
                    document_->SetKnown(section, write.key.toStdString().c_str(), write.value.toStdString());
            migrateProcessingToScaling();
            markDirty();
            refresh(added);
        };
        const auto selectedSection = [list] {
            QListWidgetItem* item = list->currentItem();
            return item ? item->data(Qt::UserRole).toString() : QString();
        };

        connect(duplicateAction, &QAction::triggered, this,
            [this, selectedSection, profileName, profileSettings, nameInUse, addProfileFrom]
        {
            const QString source = selectedSection();
            if (source.isEmpty() || !document_) return;
            const QString base = profileName(source) + QStringLiteral(" copy");
            QString name = base;
            for (int number = 2; nameInUse(name); ++number) name = base + QStringLiteral(" %1").arg(number);
            addProfileFrom(name, profileSettings(source));
        });
        connect(exportAction, &QAction::triggered, this,
            [this, selectedSection, profileName, profileSettings]
        {
            const QString source = selectedSection();
            if (source.isEmpty() || !document_) return;
            const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("Export profile"),
                profileName(source) + QStringLiteral(".vpprofile"),
                QStringLiteral("VP Tone Mapping profile (*.vpprofile)"));
            if (path.isEmpty()) return;
            const ToneProfileFile::Profile file{
                QStringLiteral("vprenderer.") + profileIdentifier(profileName(source)), profileSettings(source) };
            QString error;
            if (!ToneProfileFile::Write(path, file, error))
                QMessageBox::warning(this, QStringLiteral("Export profile"), error);
            else
                setStatus(QStringLiteral("Exported %1 to %2.").arg(profileName(source), QDir::toNativeSeparators(path)), false);
        });
        connect(importAction, &QAction::triggered, this,
            [this, carried, nameInUse, addProfileFrom]
        {
            if (!document_) return;
            const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("Import profile"), QString(),
                QStringLiteral("VP Tone Mapping profile (*.vpprofile);;All files (*)"));
            if (path.isEmpty()) return;
            ToneProfileFile::Profile file;
            QString error;
            if (!ToneProfileFile::Read(path, file, error))
            {
                QMessageBox::warning(this, QStringLiteral("Import profile"), error);
                return;
            }
            QString name = displayName(file.section, QStringLiteral("vprenderer"));
            std::vector<std::pair<QString, QString>> settings;
            for (const auto& setting : file.settings)
            {
                if (setting.first == QStringLiteral("label") && !setting.second.isEmpty()) name = setting.second;
                if (carried(setting.first)) settings.push_back(setting);
            }
            while (nameInUse(name))
            {
                bool accepted = false;
                name = QInputDialog::getText(this, QStringLiteral("Import profile"),
                    QStringLiteral("A profile named %1 already exists. Name for the imported profile:").arg(name),
                    QLineEdit::Normal, name + QStringLiteral(" imported"), &accepted).trimmed();
                if (!accepted || name.isEmpty()) return;
            }
            addProfileFrom(name, settings);
        });
    }
    connect(shortcut, &QLineEdit::textChanged, this, [this, state](const QString& text)
    {
        if (state->loading || state->section.isEmpty()) return;
        if (text.trimmed().isEmpty()) document_->RemoveKnown(state->section.toStdString(), "shortcut");
        else document_->SetKnown(state->section.toStdString(), "shortcut", text.toLocal8Bit().constData());
        markDirty();
    });
    connect(shortcut, &QLineEdit::editingFinished, this, [this, state, shortcut]
    {
        if (state->loading || state->section.isEmpty() || shortcut->text().trimmed().isEmpty()) return;
        std::string canonical;
        if (!RendererProfileConfig::CanonicalizeKeyChord(shortcut->text().toStdString(), canonical))
        {
            QMessageBox::warning(this, QStringLiteral("Shortcut key"),
                QStringLiteral("Use one key with optional Ctrl, Alt, or Shift modifiers (for example Ctrl+F2)."));
            return;
        }
        const QString normalized = QString::fromStdString(canonical);
        if (normalized == shortcut->text()) return;
        shortcut->setText(normalized);
        document_->SetKnown(state->section.toStdString(), "shortcut", canonical);
        markDirty();
    });
    connect(cycleShortcut, &QLineEdit::textChanged, this, [this, state](const QString& text)
    {
        if (state->loading || state->section.isEmpty()) return;
        if (text.trimmed().isEmpty()) document_->RemoveKnown(state->section.toStdString(), "cycle_shortcut");
        else document_->SetKnown(state->section.toStdString(), "cycle_shortcut", text.toLocal8Bit().constData());
        markDirty();
    });
    connect(cycleShortcut, &QLineEdit::editingFinished, this, [this, state, cycleShortcut]
    {
        if (state->loading || state->section.isEmpty() || cycleShortcut->text().trimmed().isEmpty()) return;
        std::string canonical;
        if (!RendererProfileConfig::CanonicalizeKeyChord(cycleShortcut->text().toStdString(), canonical))
        {
            QMessageBox::warning(this, QStringLiteral("Cycle shortcut key"),
                QStringLiteral("Use one key with optional Ctrl, Alt, or Shift modifiers (for example Ctrl+F2)."));
            return;
        }
        const QString normalized = QString::fromStdString(canonical);
        if (normalized == cycleShortcut->text()) return;
        cycleShortcut->setText(normalized);
        document_->SetKnown(state->section.toStdString(), "cycle_shortcut", canonical);
        markDirty();
    });
    connect(useRule, &QCheckBox::toggled, this, [this, state, rule, ruleField](bool enabled)
    {
        ruleField->setVisible(enabled);
        rule->setEnabled(enabled);
        if (state->loading || state->section.isEmpty()) return;
        if (!enabled) document_->RemoveKnown(state->section.toStdString(), "when");
        markDirty();
    });
    connect(rule, &QPlainTextEdit::textChanged, this, [this, state, rule]
    {
        if (state->loading || state->section.isEmpty()) return;
        QString text = rule->toPlainText().trimmed();
        text.replace(QRegularExpression(QStringLiteral("[\\r\\n]+")), QStringLiteral(" "));
        if (text.isEmpty()) document_->RemoveKnown(state->section.toStdString(), "when");
        else document_->SetKnown(state->section.toStdString(), "when", text.toLocal8Bit().constData());
        markDirty();
    });
    connect(name, &QLineEdit::textChanged, this,
        [state, profileList](const QString& text)
    {
        if (!state->loading) profileList->updateCurrentLabel(text);
    });
    connect(name, &QLineEdit::editingFinished, this, [this, state, name, sectionPrefix, refresh]
    {
        if (state->loading || state->section.isEmpty() || !document_) return;
        const QString requested = name->text().trimmed();
        const QString configuredLabel = value(state->section, QStringLiteral("label"));
        const QString currentName = configuredLabel.isEmpty() ?
            displayName(state->section, sectionPrefix) : configuredLabel;
        if (requested.isEmpty())
        {
            name->setText(currentName);
            QMessageBox::warning(this, QStringLiteral("Profile name"),
                QStringLiteral("Profile names cannot be empty."));
            return;
        }
        for (const QString& existingSection : profileSections(sectionPrefix))
        {
            if (existingSection.compare(state->section, Qt::CaseInsensitive) == 0) continue;
            const QString existingLabel = value(existingSection, QStringLiteral("label"));
            const QString existingName = existingLabel.isEmpty() ? displayName(existingSection, sectionPrefix) : existingLabel;
            if (existingName.compare(requested, Qt::CaseInsensitive) == 0)
            {
                name->setText(currentName);
                QMessageBox::warning(this, QStringLiteral("Profile name"), QStringLiteral("Profile names must be unique."));
                return;
            }
        }
        QString identifier = profileIdentifier(requested);
        if (identifier.size() > 64)
        {
            name->setText(currentName);
            QMessageBox::warning(this, QStringLiteral("Profile name"), QStringLiteral("Profile names must encode to 64 characters or fewer."));
            return;
        }
        QString renamed = sectionPrefix + u'.' + identifier;
        if (renamed == state->section) return;
        const QStringList existing = profileSections(sectionPrefix);
        if (existing.contains(renamed, Qt::CaseInsensitive) &&
            renamed.compare(state->section, Qt::CaseInsensitive) != 0)
        {
            QMessageBox::warning(this, QStringLiteral("Profile name"), QStringLiteral("Another profile already uses that name."));
            name->setText(currentName);
            return;
        }
        const QString old = state->section;
        if (!document_->RenameSection(old.toStdString(), renamed.toStdString())) return;
        if (sectionPrefix == QStringLiteral("vprenderer.viewport") ||
            sectionPrefix == QStringLiteral("vprenderer.zoom") || sectionPrefix == QStringLiteral("vprenderer.subtitles"))
            document_->SetKnown(renamed.toStdString(), "label", requested.toLocal8Bit().constData());
        state->section = renamed;
        markDirty();
        refresh(renamed);
    });
    if (fillRenderingProfiles)
    {
        // Tone Mapping: no "Inherited / not set" in a drop-down. It goes
        // where the choices already hold Auto, or where VP has no Auto;
        // where VP takes auto but the choices lack it, it becomes Auto.
        for (const Field& field : *fields)
            if (auto* combo = qobject_cast<QComboBox*>(field.widget))
            {
                if (QualityProfileMigration::ProcessingKey(field.key.toStdString())) continue;
                if (combo->count() == 0 || !combo->itemData(0).toString().isEmpty()) continue;
                std::string expected;
                if (combo->findData(QStringLiteral("AUTO"), Qt::UserRole, Qt::MatchFixedString) < 0 &&
                    RendererProfileConfig::ValidateProfileSetting("display", field.key.toStdString(), "AUTO", expected))
                {
                    combo->setItemText(0, QStringLiteral("Auto"));
                    combo->setItemData(0, QStringLiteral("AUTO"));
                }
                else
                    combo->removeItem(0);
            }
        // Each edit restyles the grey after his handler has stored it.
        for (const Field& field : *fields)
            if (auto* edit = qobject_cast<QLineEdit*>(field.widget))
                connect(edit, &QLineEdit::textChanged, this, [restyle = restyleRenderingFields] { restyle(); });
            else if (auto* check = qobject_cast<QCheckBox*>(field.widget))
                connect(check, &QCheckBox::toggled, this, [restyle = restyleRenderingFields] { restyle(); });
            else if (auto* combo = qobject_cast<QComboBox*>(field.widget))
                connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this,
                    [restyle = restyleRenderingFields] { restyle(); });
        fillRenderingProfiles();
    }
    refresh({});
    if (showsActiveProfile)
    {
        const auto markEditSelection = [this, list]
        {
            if (!profileSelectionReady_ || selectingActiveProfile_) return;
            for (ProfileListBinding& binding : activeProfileLists_)
                if (binding.list == list)
                {
                    binding.editSelectionTouched = true;
                    break;
                }
        };
        connect(list, &QListWidget::currentRowChanged, this,
            [markEditSelection](int) { markEditSelection(); });
        connect(list, &QListWidget::itemClicked, this,
            [markEditSelection](QListWidgetItem*) { markEditSelection(); });
        for (QPushButton* button : { add, remove, up, down })
            connect(button, &QPushButton::pressed, this,
                markEditSelection);
    }

    splitter->addWidget(createCard(QStringLiteral("Profiles"),
        QStringLiteral("The first profile in the list is the default. Add, remove, or reorder profiles here."), listContent));
    auto* detailsCard=createCard(QStringLiteral("Profile details"),
        sectionPrefix == QStringLiteral("lldv") ?
        QStringLiteral("Choose this profile's input mode, shortcut, and rule.") :
        sectionPrefix==QStringLiteral("vprenderer.motion") ? QStringLiteral("Configure playback processing; shortcuts and rules follow below.") :
        QStringLiteral("Shortcut and rule come first, followed by profile-specific settings."), detail);
    if(sectionPrefix==QStringLiteral("vprenderer.subtitles"))
        detailsCard->layout()->setSizeConstraint(QLayout::SetMinimumSize);
    splitter->addWidget(detailsCard);
    if (toneCharts)
        splitter->addWidget(createCard(QStringLiteral("Tone charts"),
            QStringLiteral("Compare this profile with PQ and other profiles."), toneCharts));
    auto* page=createPage(title, description, splitter);
    if (noInheritanceNote)
        if (auto* subtitle = page->findChild<QLabel*>(QStringLiteral("pageDescription")))
            if (auto* header = qobject_cast<QVBoxLayout*>(subtitle->parentWidget()->layout()))
                header->insertWidget(header->indexOf(subtitle) + 1, noInheritanceNote);
    return page;
}

QWidget* ConfigEditorWindow::createQueuePage()
{
    return createProfilePage(QStringLiteral("Queue"),
        QStringLiteral("Configure ordered queue profiles. Choose a buffering policy for a complete baseline, or tune its advanced values."),
        QStringLiteral("queue"));
}

QWidget* ConfigEditorWindow::createRendererPage()
{
    return createProfilePage(QStringLiteral("Tone Mapping"),
        QStringLiteral("Configure ordered rendering profiles. The first profile is the default: VP uses it when no rule matches."), QStringLiteral("vprenderer"));
}

QWidget* ConfigEditorWindow::createScalingPage()
{
	return createProfilePage(QStringLiteral("Scaling / Quality"),
		QStringLiteral("Configure ordered scaling profiles. The first profile in the list is the default."),
		QStringLiteral("vprenderer.scaling"));
}

QWidget* ConfigEditorWindow::createColorConfigPage()
{
    auto* body = new QWidget;
    auto* layout = new QVBoxLayout(body);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* live = helpLabel(QStringLiteral("Live output unavailable. Saved preferences are not proof of the active output contract."));
    live->setObjectName(QStringLiteral("config.color_output.live_status"));
    layout->addWidget(live);
    auto* family = qobject_cast<QScrollArea*>(createProfilePage(
        QStringLiteral("Profiles"),
        QStringLiteral("One profile selects display color, SDR interpretation, calibration LUTs and output transport. HDR target nits and target black remain in Rendering."),
        QStringLiteral("vprenderer.color")));
    layout->addWidget(family->takeWidget());
    delete family;
    return createPage(QStringLiteral("Color / Output"),
        QStringLiteral("Configure display color and output together in one profile."), body);
}

void ConfigEditorWindow::refreshShaderCacheStatus()
{
	if (remoteClient_)
	{
		if (shaderCacheStatus_) shaderCacheStatus_->setText(
			QStringLiteral("Remote cache status is unavailable."));
		return;
	}
    const QDir rendererDirectory(QFileInfo(configPath_).absoluteDir().filePath(
        QStringLiteral("vprenderer-beta")));
    const QFileInfo cache(rendererDirectory.filePath(
        QStringLiteral("VideoProcessorShaderCache.bin")));
    if (shaderCacheStatus_)
    {
        shaderCacheStatus_->setText(cache.exists() ?
            QStringLiteral("Persistent cache: %1 MB · Updated %2")
                .arg(cache.size() / (1024.0 * 1024.0), 0, 'f', 1)
                .arg(cache.lastModified().toString(QStringLiteral("MMM d, h:mm AP"))) :
            QStringLiteral("Persistent cache: Not created yet"));
    }
}

QWidget* ConfigEditorWindow::createInputProcessingPage(const QString& title,
    const QString& description, const QString& section)
{
    auto* input = new QWidget;
    auto* inputForm = new QFormLayout(input);
    inputForm->setContentsMargins(0, 0, 0, 0);
    inputForm->setVerticalSpacing(8);
    inputForm->addRow(QStringLiteral("Video conversion"), bindChoiceField(section,
        QStringLiteral("video_conversion"),
        { QString(), QStringLiteral("NONE"), QStringLiteral("V210_TO_P010") },
        { QStringLiteral("Inherited / not set"), QStringLiteral("Disabled"),
          QStringLiteral("V210 to P010") }));
    inputForm->addRow(QStringLiteral("Container color space"), bindChoiceField(section,
        QStringLiteral("container_colorspace"),
        { QString(), QStringLiteral("BT2020"), QStringLiteral("P3_D65"), QStringLiteral("P3_DCI"),
          QStringLiteral("P3_D60"), QStringLiteral("REC709"), QStringLiteral("REC601_525"),
          QStringLiteral("REC601_625") },
        { QStringLiteral("Inherited / not set") }));
    inputForm->addRow(QStringLiteral("HDR color space"), bindChoiceField(section,
        QStringLiteral("hdr_colorspace"),
        { QString(), QStringLiteral("FOLLOW_INPUT"), QStringLiteral("FOLLOW_INPUT_LLDV"),
          QStringLiteral("FOLLOW_CONTAINER"), QStringLiteral("BT2020"), QStringLiteral("P3"),
          QStringLiteral("REC709") },
        { QStringLiteral("Inherited / not set"), QStringLiteral("Follow input"),
          QStringLiteral("Follow input (LLDV)"), QStringLiteral("Follow container"),
          QStringLiteral("BT.2020"), QStringLiteral("P3"), QStringLiteral("Rec. 709") }));
    inputForm->addRow(QStringLiteral("HDR luminance"), bindChoiceField(section,
        QStringLiteral("hdr_luminance"),
        { QString(), QStringLiteral("FOLLOW_INPUT"), QStringLiteral("FOLLOW_INPUT_LLDV"),
          QStringLiteral("HDR_LUMINANCE_USER") },
        { QStringLiteral("Inherited / not set"), QStringLiteral("Follow input"),
          QStringLiteral("Follow input (LLDV)"), QStringLiteral("User values") }));

    auto* cards = new ResponsiveCardGrid;
    cards->addCard(createCard(QStringLiteral("Input processing"),
        QStringLiteral("Choose per-renderer overrides, or inherit the General defaults. Changes apply after restart."),
        input));
    return createPage(title, description, cards);
}

QWidget* ConfigEditorWindow::createDirectShowPage()
{
    const QString section = QStringLiteral("directshow");
    auto* cards = new ResponsiveCardGrid;

    auto* timing = new QWidget;
    auto* timingForm = new QFormLayout(timing);
    timingForm->setContentsMargins(0, 0, 0, 0);
    timingForm->setVerticalSpacing(8);
    timingForm->addRow(QStringLiteral("Start/stop method"), bindChoiceField(section,
        QStringLiteral("renderer_start_stop_time_method"),
        { QStringLiteral("CLOCK_SMART"), QStringLiteral("CLOCK_SMART2"),
          QStringLiteral("RATIONAL_RATIONAL"), QStringLiteral("CLOCK_RATIONAL"),
          QStringLiteral("CLOCK_THEO"), QStringLiteral("CLOCK_CLOCK"),
          QStringLiteral("THEO_THEO"), QStringLiteral("CLOCK_NONE"),
          QStringLiteral("THEO_NONE"), QStringLiteral("NONE") },
        { QStringLiteral("Clock Smart"), QStringLiteral("Clock Smart 2"),
          QStringLiteral("Rational / Rational"), QStringLiteral("Clock / Rational"),
          QStringLiteral("Clock / Theoretical"), QStringLiteral("Clock / Clock"),
          QStringLiteral("Theoretical / Theoretical"), QStringLiteral("Clock / None"),
          QStringLiteral("Theoretical / None"), QStringLiteral("None") }));
    QString configuredFrameOffset = value(section, QStringLiteral("frame_offset"));
    if (configuredFrameOffset.isEmpty())
        configuredFrameOffset = value(QStringLiteral("general"), QStringLiteral("frame_offset"), QStringLiteral("AUTO"));
    const bool automaticFrameOffset = configuredFrameOffset.isEmpty() ||
        configuredFrameOffset.compare(QStringLiteral("AUTO"), Qt::CaseInsensitive) == 0;
    auto* frameOffsetRow = new QWidget;
    auto* frameOffsetLayout = new QHBoxLayout(frameOffsetRow);
    frameOffsetLayout->setContentsMargins(0, 0, 0, 0);
    frameOffsetLayout->setSpacing(12);
    auto* frameOffsetAuto = new QCheckBox(QStringLiteral("Auto (90 ms)"));
    frameOffsetAuto->setObjectName(QStringLiteral("config.directshow.frame_offset.auto"));
    frameOffsetAuto->setChecked(automaticFrameOffset);
    auto* frameOffsetValue = new QSpinBox;
    frameOffsetValue->setObjectName(QStringLiteral("config.directshow.frame_offset.value"));
    frameOffsetValue->setAccessibleName(QStringLiteral("Frame offset in milliseconds"));
    frameOffsetValue->setRange(0, INT_MAX);
    frameOffsetValue->setButtonSymbols(QAbstractSpinBox::NoButtons);
    frameOffsetValue->setMaximumWidth(180);
    frameOffsetValue->setValue(automaticFrameOffset ? ConfigurationLiveApply::DefaultDirectShowFrameOffsetMs : configuredFrameOffset.toInt());
    frameOffsetValue->setEnabled(!automaticFrameOffset);
    frameOffsetValue->setFixedWidth(180);
    frameOffsetLayout->addWidget(frameOffsetValue);
    frameOffsetLayout->addWidget(frameOffsetAuto);
    frameOffsetLayout->addStretch();
    connect(frameOffsetAuto, &QCheckBox::toggled, this,
        [this, frameOffsetValue](bool automatic)
    {
        if (!document_) return;
        frameOffsetValue->setEnabled(!automatic);
        if (automatic)
        {
            const QSignalBlocker blocker(frameOffsetValue);
            frameOffsetValue->setValue(ConfigurationLiveApply::DefaultDirectShowFrameOffsetMs);
        }
        document_->RemoveKnown("general", "frame_offset");
        document_->SetKnown("directshow", "frame_offset",
            automatic ? "AUTO" : std::to_string(frameOffsetValue->value()));
        markDirty();
    });
    connect(frameOffsetValue, qOverload<int>(&QSpinBox::valueChanged), this,
        [this, frameOffsetAuto](int offset)
    {
        if (!document_ || frameOffsetAuto->isChecked()) return;
        document_->RemoveKnown("general", "frame_offset");
        document_->SetKnown("directshow", "frame_offset", std::to_string(offset));
        markDirty();
    });
    timingForm->addRow(QStringLiteral("Frame offset (ms)"), frameOffsetRow);

    auto* overrides = new QWidget;
    auto* overrideForm = new QFormLayout(overrides);
    overrideForm->setContentsMargins(0, 0, 0, 0);
    overrideForm->setVerticalSpacing(8);
    overrideForm->addRow(QStringLiteral("Nominal range"), bindChoiceField(section, QStringLiteral("renderer_nominal_range"),
        { QStringLiteral("AUTO"), QStringLiteral("FULL"), QStringLiteral("LIMITED"), QStringLiteral("SMALL") }));
    overrideForm->addRow(QStringLiteral("Transfer function"), bindChoiceField(section, QStringLiteral("renderer_transfer_function"),
        { QStringLiteral("AUTO"), QStringLiteral("PQ"), QStringLiteral("REC709"), QStringLiteral("BT2020_CONST"),
          QStringLiteral("GAMMA_1.8"), QStringLiteral("GAMMA_2.0"), QStringLiteral("GAMMA_2.2"), QStringLiteral("GAMMA_2.6"),
          QStringLiteral("GAMMA_2.8"), QStringLiteral("LINEAR_RGB"), QStringLiteral("204M"), QStringLiteral("8BIT_GAMMA_2.2"),
          QStringLiteral("LOG_100_1"), QStringLiteral("LOG_316_1"), QStringLiteral("BT2020"), QStringLiteral("HYBRID_LOG_GAMMA") }));
    overrideForm->addRow(QStringLiteral("Transfer matrix"), bindChoiceField(section, QStringLiteral("renderer_transfer_matrix"),
        { QStringLiteral("AUTO"), QStringLiteral("BT2020_10"), QStringLiteral("BT2020_12"), QStringLiteral("BT709"),
          QStringLiteral("BT601"), QStringLiteral("240M"), QStringLiteral("FCC"), QStringLiteral("YCGCO") }));
    overrideForm->addRow(QStringLiteral("Primaries"), bindChoiceField(section, QStringLiteral("renderer_primaries"),
        { QStringLiteral("AUTO"), QStringLiteral("BT2020"), QStringLiteral("DCI-P3"), QStringLiteral("BT709"),
          QStringLiteral("NTSC_SYSM"), QStringLiteral("NTSC_SYSBG"), QStringLiteral("CIE1931_ZYX"), QStringLiteral("ACES") }));

    cards->addCard(createCard(QStringLiteral("Timing"),
        QStringLiteral("Timing controls used only by DirectShow renderers."), timing));
    cards->addCard(createCard(QStringLiteral("Renderer overrides"),
        QStringLiteral("DirectShow color overrides. Auto lets the renderer decide."), overrides));
    return createPage(QStringLiteral("General"),
        QStringLiteral("Configure timing and color overrides used only by DirectShow renderers."), cards);
}

QWidget* ConfigEditorWindow::createViewportPage()
{
	return createProfilePage(QStringLiteral("Screen"),
		QStringLiteral("Configure VP Renderer screen geometry and selection. The first profile in the list is the default."),
		QStringLiteral("vprenderer.viewport"));
}

QWidget* ConfigEditorWindow::createZoomPage()
{
	return createProfilePage(QStringLiteral("Zoom"),
		QStringLiteral("Configure independent crop/fill profiles. Zoom shortcuts never change the selected Screen geometry."),
		QStringLiteral("vprenderer.zoom"));
}

QWidget* ConfigEditorWindow::createDvPage()
{
    return createProfilePage(QStringLiteral("DV"),
        QStringLiteral("Configure Dolby Vision profiles. Each profile selects DV Tunneling or LLDV."),
        QStringLiteral("lldv"));
}

QWidget* ConfigEditorWindow::createNlsShadersPage()
{
    auto state = std::make_shared<ShaderEditorState>();
    const QString root = QStringLiteral("shader.nls");

    auto* splitter = new AdaptiveProfileWorkspace;

    auto* selection = new QWidget;
    auto* selectionLayout = new QVBoxLayout(selection);
    selectionLayout->setContentsMargins(0, 0, 0, 0);
    selectionLayout->setSpacing(10);
    auto* list = new QListWidget;
    list->setAccessibleName(QStringLiteral("NLS profiles"));
    list->setAccessibleDescription(
        QStringLiteral("Configured nonlinear-stretch profiles."));
    list->setObjectName(QStringLiteral("config.shader.nls.modes"));
    list->setSelectionMode(QAbstractItemView::SingleSelection);
    list->setDragDropMode(QAbstractItemView::InternalMove);
    list->setDefaultDropAction(Qt::MoveAction);
    list->setDragDropOverwriteMode(false);
    list->setItemDelegate(new ProfileStateItemDelegate(list));
    activeProfileLists_.push_back({ list, QStringLiteral("shader.nls") });
    installProfileContextMenu(list, QStringLiteral("shader.nls"));
    auto* profileActions = new QHBoxLayout;
    auto* addProfile = new QPushButton(QStringLiteral("+ Add profile"));
    addProfile->setObjectName(QStringLiteral("config.shader.nls.add"));
    addProfile->setAccessibleDescription(
        QStringLiteral("Add a named NLS shader profile."));
    auto* removeProfile = new QPushButton(QStringLiteral("Remove selected"));
    removeProfile->setObjectName(QStringLiteral("config.shader.nls.remove"));
    removeProfile->setProperty("danger", true);
    removeProfile->setAccessibleDescription(
        QStringLiteral("Remove the selected named NLS shader profile."));
    profileActions->addWidget(addProfile);
    profileActions->addWidget(removeProfile);
    profileActions->addStretch();
    selectionLayout->addLayout(profileActions);
    auto* orderActions = new QHBoxLayout;
    auto* moveUp = new QPushButton(QStringLiteral("Move up"));
    auto* moveDown = new QPushButton(QStringLiteral("Move down"));
    moveUp->setObjectName(QStringLiteral("config.shader.nls.move_up"));
    moveDown->setObjectName(QStringLiteral("config.shader.nls.move_down"));
    moveUp->setAccessibleDescription(
        QStringLiteral("Move the selected named NLS profile earlier in the selection order."));
    moveDown->setAccessibleDescription(
        QStringLiteral("Move the selected named NLS profile later in the selection order."));
    orderActions->addWidget(moveUp);
    orderActions->addWidget(moveDown);
    orderActions->addStretch();
    selectionLayout->addLayout(orderActions);
    selectionLayout->addWidget(helpLabel(
        QStringLiteral("A single NLS profile can be active.")));
    selectionLayout->addWidget(list, 1);

    QStringList manualSections;
    bool editableSingleGroup = true;
    if (document_)
    {
        const QString groupType = value(root, QStringLiteral("type")).trimmed();
        editableSingleGroup = groupType.isEmpty() ||
            groupType.compare(QStringLiteral("single"), Qt::CaseInsensitive) == 0;
        for (const std::string& section : document_->SectionNamesWithPrefix("shader"))
        {
            const QString name = QString::fromStdString(section);
            const bool directNlsChild = name.startsWith(root + u'.', Qt::CaseInsensitive) &&
                !name.mid(root.size() + 1).contains(u'.');
            const bool standardSection = name.compare(
                QStringLiteral("shader.standard"), Qt::CaseInsensitive) == 0 ||
                name.startsWith(QStringLiteral("shader.standard."), Qt::CaseInsensitive);
            const bool managedNlsProfile = editableSingleGroup && directNlsChild &&
                value(name, QStringLiteral("shader_type")).compare(
                    QStringLiteral("nls"), Qt::CaseInsensitive) == 0;
            if (!managedNlsProfile &&
                name.compare(root, Qt::CaseInsensitive) != 0 && !standardSection)
                manualSections.push_back(name);
        }
    }
    if (!editableSingleGroup)
    {
        auto* warning = helpLabel(QStringLiteral(
            "This NLS group uses advanced multi/effect semantics and is preserved for manual editing."));
        warning->setProperty("warning", true);
        selectionLayout->addWidget(warning);
    }
    if (!manualSections.isEmpty())
    {
        auto* custom = helpLabel(QStringLiteral(
            "%1 custom/manual shader section(s) are preserved unchanged. "
            "Use manual configuration for their program-specific parameters.")
            .arg(manualSections.size()));
        custom->setProperty("warning", true);
        custom->setToolTip(manualSections.join(u'\n'));
        selectionLayout->addWidget(custom);
    }

    auto* details = new QWidget;
    auto* detailsLayout = new QVBoxLayout(details);
    detailsLayout->setContentsMargins(0, 0, 0, 0);
    detailsLayout->setSpacing(12);
    auto* title = new QLabel(QStringLiteral("NLS selection"));
    title->setProperty("cardTitle", true);
    detailsLayout->addWidget(title);

    auto* shortcut = new QLineEdit;
    shortcut->setObjectName(QStringLiteral("config.shader.nls.shortcut"));
    shortcut->setMaximumWidth(280);
    detailsLayout->addWidget(fieldWithHelp(QStringLiteral("Shortcut key"), shortcut,
        QStringLiteral("Optional. Selects this NLS profile.")));
    auto* cycleShortcut = new QLineEdit;
    cycleShortcut->setObjectName(QStringLiteral("config.shader.nls.cycle_shortcut"));
    cycleShortcut->setMaximumWidth(280);
    detailsLayout->addWidget(fieldWithHelp(QStringLiteral("Cycle shortcut key"), cycleShortcut,
        QStringLiteral("Optional. Cycles through NLS modes that use the same key, in list order.")));
    auto* useRule = new QCheckBox(QStringLiteral("Select automatically with a rule"));
    useRule->setObjectName(QStringLiteral("config.shader.nls.use_rule"));
    detailsLayout->addWidget(useRule);
    auto* rule = new QPlainTextEdit;
    rule->setObjectName(QStringLiteral("config.shader.nls.when"));
    rule->setMinimumHeight(72);
    rule->setMaximumHeight(96);
    rule->setMaximumBlockCount(3);
    rule->setPlaceholderText(QStringLiteral("${eotf} == \"HDR\""));
    auto* ruleField = fieldWithHelp(QStringLiteral("Rule"), rule,
        QStringLiteral("Optional source-condition rule. Shortcut and rule are alternatives; either may select this profile."));
    detailsLayout->addWidget(ruleField);

    auto* normalFields = new QWidget;
    auto* normalLayout = new QVBoxLayout(normalFields);
    normalLayout->setContentsMargins(0, 4, 0, 0);
    normalLayout->setSpacing(10);
    auto* label = new QLineEdit;
    label->setObjectName(QStringLiteral("config.shader.nls.label"));
    normalLayout->addWidget(fieldWithHelp(QStringLiteral("Display name"), label,
        QStringLiteral("The friendly name shown for this NLS profile.")));
    detailsLayout->addWidget(normalFields);

    auto* advanced = new QWidget;
    auto* advancedForm = new QFormLayout(advanced);
    advancedForm->setContentsMargins(0, 0, 0, 0);
    advancedForm->setHorizontalSpacing(18);
    advancedForm->setVerticalSpacing(10);
    auto* stage = new QComboBox;
    stage->setObjectName(QStringLiteral("config.shader.nls.stage"));
    stage->setAccessibleName(QStringLiteral("Shader stage"));
    stage->addItem(QStringLiteral("Before resize"), QStringLiteral("pre_resize"));
    stage->addItem(QStringLiteral("After resize"), QStringLiteral("post_resize"));
    auto* hlsl = new QLineEdit;
    auto* glsl = new QLineEdit;
    hlsl->setObjectName(QStringLiteral("config.shader.nls.hlsl_file"));
    glsl->setObjectName(QStringLiteral("config.shader.nls.glsl_file"));
    hlsl->setAccessibleName(QStringLiteral("DirectShow shader file"));
    glsl->setAccessibleName(QStringLiteral("VP Renderer shader file"));
    hlsl->setPlaceholderText(QStringLiteral("Leave blank when unsupported"));
    glsl->setPlaceholderText(QStringLiteral("Leave blank when unsupported"));
    advancedForm->addRow(QStringLiteral("Stage"), stage);
    advancedForm->addRow(QStringLiteral("DirectShow shader file"), hlsl);
    advancedForm->addRow(QStringLiteral("VP Renderer shader file"), glsl);
    detailsLayout->addWidget(advanced);

    const ShaderParameterControls parameterEditor = addShaderParameterControls(
        this, this, detailsLayout, state, [this] { return document_.get(); },
        [this] { markDirty(); }, QStringLiteral("config.shader.nls"),
        QStringLiteral("Shader parameters"), QStringLiteral("shader mode"));
    detailsLayout->addStretch();

    auto setText = [this, state](const char* key, const QString& text)
    {
        if (state->loading || state->section.isEmpty() || !document_) return;
        const QByteArray keyBytes(key);
        if (text.trimmed().isEmpty())
            document_->RemoveKnown(state->section.toStdString(), keyBytes.constData());
        else
        {
            document_->AddSection(state->section.toStdString());
			if ((std::strcmp(key, "hlsl_file") == 0 ||
				std::strcmp(key, "glsl_file") == 0) &&
				value(state->section, QStringLiteral("shader_type")).trimmed().isEmpty())
				document_->SetKnown(state->section.toStdString(), "shader_type", "nls");
            document_->SetKnown(state->section.toStdString(), keyBytes.constData(),
                text.trimmed().toLocal8Bit().constData());
        }
        markDirty();
    };
    for (const auto& field : std::vector<std::pair<QLineEdit*, const char*>>{
        { hlsl, "hlsl_file" }, { glsl, "glsl_file" } })
        connect(field.first, &QLineEdit::textChanged, this,
            [setText, field](const QString& text) { setText(field.second, text); });
    connect(shortcut, &QLineEdit::textChanged, this,
        [setText](const QString& text) { setText("shortcut", text); });
    connect(shortcut, &QLineEdit::editingFinished, this, [this, state, shortcut]
    {
        if (state->loading || state->section.isEmpty() || shortcut->text().trimmed().isEmpty()) return;
        std::string canonical;
        if (!RendererProfileConfig::CanonicalizeKeyChord(shortcut->text().toStdString(), canonical))
        {
            QMessageBox::warning(this, QStringLiteral("Shortcut key"),
                QStringLiteral("Use one key with optional Ctrl, Alt, or Shift modifiers."));
            return;
        }
        const QString normalized = QString::fromStdString(canonical);
        if (normalized != shortcut->text()) shortcut->setText(normalized);
    });
    connect(cycleShortcut, &QLineEdit::textChanged, this,
        [setText](const QString& text) { setText("cycle_shortcut", text); });
    connect(cycleShortcut, &QLineEdit::editingFinished, this, [this, state, cycleShortcut]
    {
        if (state->loading || state->section.isEmpty() || cycleShortcut->text().trimmed().isEmpty()) return;
        std::string canonical;
        if (!RendererProfileConfig::CanonicalizeKeyChord(cycleShortcut->text().toStdString(), canonical))
        {
            QMessageBox::warning(this, QStringLiteral("Cycle shortcut key"),
                QStringLiteral("Use one key with optional Ctrl, Alt, or Shift modifiers."));
            return;
        }
        const QString normalized = QString::fromStdString(canonical);
        if (normalized != cycleShortcut->text()) cycleShortcut->setText(normalized);
    });
    auto setChoice = [this, state](const char* key, QComboBox* combo)
    {
        if (state->loading || state->section.isEmpty() || !document_) return;
        const QString stored = combo->currentData().toString();
        document_->SetKnown(state->section.toStdString(), key,
            (stored.isEmpty() ? combo->currentText().trimmed() : stored)
                .toLocal8Bit().constData());
        markDirty();
    };
    connect(stage, &QComboBox::currentTextChanged, this,
        [setChoice, stage](const QString&) { setChoice("stage", stage); });
    connect(useRule, &QCheckBox::toggled, this, [this, state, rule, ruleField](bool enabled)
    {
        ruleField->setVisible(enabled);
        rule->setEnabled(enabled);
        if (state->loading || state->section.isEmpty() || !document_) return;
        if (!enabled) document_->RemoveKnown(state->section.toStdString(), "when");
        markDirty();
    });
    connect(rule, &QPlainTextEdit::textChanged, this, [this, state, rule]
    {
        if (state->loading || state->section.isEmpty() || !document_) return;
        QString expression = rule->toPlainText().trimmed();
        expression.replace(QRegularExpression(QStringLiteral("[\\r\\n]+")), QStringLiteral(" "));
        if (expression.isEmpty()) document_->RemoveKnown(state->section.toStdString(), "when");
        else
        {
            document_->AddSection(state->section.toStdString());
            document_->SetKnown(state->section.toStdString(), "when", expression.toLocal8Bit().constData());
        }
        markDirty();
    });

    auto load = [this, state, root, title, shortcut, cycleShortcut, useRule, rule, ruleField,
        normalFields, parameterEditor, advanced, label,
        stage, hlsl, glsl]
        (QListWidgetItem* item)
    {
        state->loading = true;
        state->section = item ? item->data(Qt::UserRole).toString() : QString();
        const bool available = !state->section.isEmpty();
        title->setText(item ? item->text() : QStringLiteral("No NLS profiles are configured"));
        shortcut->setEnabled(available);
        cycleShortcut->setEnabled(available);
        useRule->setEnabled(available);
        normalFields->setVisible(available);
        advanced->setVisible(available);
        if (!available)
        {
            shortcut->clear();
            cycleShortcut->clear();
            useRule->setChecked(false);
            ruleField->setVisible(false);
            parameterEditor.reload();
            parameterEditor.toggle->setVisible(false);
            state->loading = false;
            return;
        }
        shortcut->setText(canonicalShortcutText(
            value(state->section, QStringLiteral("shortcut"))));
        cycleShortcut->setText(canonicalShortcutText(
            value(state->section, QStringLiteral("cycle_shortcut"))));
        const QString expression = value(state->section, QStringLiteral("when"));
        useRule->setChecked(!expression.isEmpty());
        rule->setPlainText(expression);
        ruleField->setVisible(!expression.isEmpty());
        rule->setEnabled(!expression.isEmpty());
        label->setText(value(state->section, QStringLiteral("label")));
        auto loadCombo = [this, state](QComboBox* combo, const QString& key, const QString& fallback)
        {
            const QString configured = value(state->section, key, fallback);
            int index = combo->findData(configured, Qt::UserRole, Qt::MatchFixedString);
            if (index < 0)
                for (int candidate = 0; candidate < combo->count(); ++candidate)
                    if (combo->itemData(candidate).toString().compare(
                        configured, Qt::CaseInsensitive) == 0)
                    { index = candidate; break; }
            if (index < 0) { combo->addItem(friendlyChoiceLabel(configured), configured); index = combo->count() - 1; }
            combo->setCurrentIndex(index);
        };
        loadCombo(stage, QStringLiteral("stage"), QStringLiteral("pre_resize"));
        parameterEditor.reload();
        parameterEditor.toggle->setVisible(available);
        parameterEditor.fields->setVisible(available && parameterEditor.toggle->isChecked());
        // A logical shader member may implement only one renderer. Preserve an
        // omitted backend file as blank rather than silently substituting NLS.
        hlsl->setText(value(state->section, QStringLiteral("hlsl_file")));
        glsl->setText(value(state->section, QStringLiteral("glsl_file")));
        state->loading = false;
    };
    ProfileListPolicy listPolicy;
    listPolicy.sections = [this, root]
    {
        QStringList sections;
        if (!document_) return sections;
        for (const std::string& raw : document_->SectionNamesWithPrefix("shader"))
        {
            const QString section = QString::fromStdString(raw);
            if (section.compare(root, Qt::CaseInsensitive) == 0)
            {
                sections.push_back(section);
                continue;
            }
            if (!section.startsWith(root + u'.', Qt::CaseInsensitive) ||
                section.mid(root.size() + 1).contains(u'.'))
                continue;
            if (value(section, QStringLiteral("shader_type")).compare(
                QStringLiteral("nls"), Qt::CaseInsensitive) == 0)
                sections.push_back(section);
        }
        return sections;
    };
    listPolicy.displayName = [this, root](const QString& section)
    {
        const QString configured = value(section, QStringLiteral("label"));
        return configured.isEmpty() ?
            (section.compare(root, Qt::CaseInsensitive) == 0 ?
                QStringLiteral("Unnamed profile") : ::displayName(section, root)) :
            configured;
    };
    listPolicy.addProfile = [this, root]() -> QString
    {
        if (!document_) return {};
        const QStringList existing = profileSections(root);
        for (int number = 1; number <= 1000; ++number)
        {
            const QString shown = QStringLiteral("New %1").arg(number);
            const QString section = root + u'.' + profileIdentifier(shown);
            if (existing.contains(section, Qt::CaseInsensitive)) continue;
            if (!document_->AddSection(section.toStdString())) return {};
            document_->SetKnown(section.toStdString(), "shader_type", "nls");
            document_->SetKnown(section.toStdString(), "label",
                shown.toLocal8Bit().constData());
            document_->SetKnown(section.toStdString(), "stage", "pre_resize");
            return section;
        }
        return {};
    };
    listPolicy.removeProfile = [this](const QString& section)
    {
        return document_ && document_->RemoveSection(section.toStdString());
    };
    listPolicy.normalizeForOrdering = [this, root](const QString& section)
    {
        if (!document_ || section.compare(root, Qt::CaseInsensitive) != 0)
            return section;
        const QStringList existing = profileSections(root);
        QString renamed = root + QStringLiteral(".profile_1");
        int suffix = 2;
        while (existing.contains(renamed, Qt::CaseInsensitive))
            renamed = root + QStringLiteral(".profile_%1").arg(suffix++);
        if (!document_->RenameSection(root.toStdString(), renamed.toStdString()))
            return section;
        document_->SetKnown(renamed.toStdString(), "shader_type", "nls");
        markDirty();
        return renamed;
    };
    listPolicy.moveAfter = [this](const QString& section, const QString& previous)
    {
        return document_ && document_->MoveSectionAfter(
            section.toStdString(), previous.toStdString());
    };
    listPolicy.markDirty = [this] { markDirty(); };
    listPolicy.refreshIndicators = [this] { refreshActiveProfileIndicators(); };
    listPolicy.removeTitle = QStringLiteral("Remove NLS profile");
    listPolicy.removeQuestion = QStringLiteral(
        "Remove '%1'? This does not delete either shader file.");
    listPolicy.decorateFirstAsDefault = false;
    listPolicy.enabled = editableSingleGroup;
    auto* profileList = new ProfileListController(this, this, list, addProfile,
        removeProfile, moveUp, moveDown, std::move(listPolicy));
    profileList->setCurrentChanged(load);
    connect(label, &QLineEdit::textChanged, this,
        [state, setText, profileList](const QString& text)
    {
        setText("label", text);
        if (!state->loading) profileList->updateCurrentLabel(text);
    });
    profileList->refresh();

    splitter->addWidget(createCard(QStringLiteral("NLS profiles"),
        QStringLiteral("A profile with no shader files is unconfigured (Off). Reorder profiles by dragging or using the buttons; when no shortcut or rule matches, the first profile is selected."), selection));
    splitter->addWidget(createCard(QStringLiteral("Profile details"),
        QStringLiteral("NLS profiles do not inherit shader settings. Clear both shader files to leave the selected profile unconfigured."), details));
    return createPage(QStringLiteral("NLS"),
        QStringLiteral("Configure nonlinear stretch (NLS) profiles. A single NLS profile can be active."), splitter);
}

QWidget* ConfigEditorWindow::createShadersSetupPage()
{
    auto* content = new QWidget;
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);

    auto* statusContent = new QWidget;
    auto* statusLayout = new QVBoxLayout(statusContent);
    statusLayout->setContentsMargins(0, 0, 0, 0);
    statusLayout->setSpacing(8);
    shaderCacheStatus_ = helpLabel(QStringLiteral("Checking shader cache..."));
    shaderCacheStatus_->setObjectName(QStringLiteral("config.shader.cache.status"));
    statusLayout->addWidget(shaderCacheStatus_);
    layout->addWidget(createCard(QStringLiteral("Shader cache"),
        QStringLiteral("VP Renderer compiles shaders when they are required and stores them here."),
        statusContent));

    auto* controls = new QWidget;
    auto* controlsLayout = new QVBoxLayout(controls);
    controlsLayout->setContentsMargins(0, 0, 0, 0);
    controlsLayout->setSpacing(8);
    auto* buttons = new QHBoxLayout;
    auto* clearCache = new QPushButton(QStringLiteral("Clear shader cache"));
    clearCache->setObjectName(QStringLiteral("config.shader.cache.clear"));
    clearCache->setProperty("danger", true);
    clearCache->setAccessibleDescription(QStringLiteral(
        "Clear the persistent VP Renderer shader cache at the next renderer start."));
	clearCache->setEnabled(!remoteClient_);
	if (remoteClient_) clearCache->setToolTip(
		QStringLiteral("Clear the cache on the VP computer."));
    buttons->addWidget(clearCache);
    buttons->addStretch();
    controlsLayout->addLayout(buttons);
    controlsLayout->addWidget(helpLabel(QStringLiteral(
        "The cache is rebuilt automatically as VP Renderer uses shaders.")));
    layout->addWidget(createCard(QStringLiteral("Cache maintenance"),
        QStringLiteral("Remove the persistent VP Renderer shader cache."),
        controls));
    layout->addStretch();

    connect(clearCache, &QPushButton::clicked, this, [this]
    {
        const QDir configurationDirectory = QFileInfo(configPath_).absoluteDir();
        const QString rendererDirectory = configurationDirectory.filePath(
            QStringLiteral("vprenderer-beta"));
        if (!QDir().mkpath(rendererDirectory))
        {
            setStatus(QStringLiteral("Could not access the VP Renderer cache folder."), true);
            return;
        }
        const QDir cacheDirectory(rendererDirectory);
        const QString cachePath = cacheDirectory.filePath(
            QStringLiteral("VideoProcessorShaderCache.bin"));
        const QString temporaryPath = cachePath + QStringLiteral(".tmp");
        const QString requestPath = cacheDirectory.filePath(
            QStringLiteral("VideoProcessorShaderCache.clear"));
        QFile request(requestPath);
        if (!request.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
            request.write("clear\n") < 0)
        {
            setStatus(QStringLiteral("Could not request a shader cache clear."), true);
            return;
        }
        request.close();
        QFile::remove(cachePath);
        QFile::remove(temporaryPath);
        setStatus(QStringLiteral(
            "Shader cache will be cleared at the next VP Renderer start."));
        refreshShaderCacheStatus();
    });
    refreshShaderCacheStatus();
    return createPage(QStringLiteral("Shaders"),
        QStringLiteral("Inspect or clear VP Renderer shader storage."), content);
}

QWidget* ConfigEditorWindow::createStandardShadersPage()
{
    auto state = std::make_shared<ShaderEditorState>();
    const QString root = QStringLiteral("shader.standard");

    auto* splitter = new AdaptiveProfileWorkspace;
    auto* selection = new QWidget;
    auto* selectionLayout = new QVBoxLayout(selection);
    selectionLayout->setContentsMargins(0, 0, 0, 0);
    selectionLayout->setSpacing(10);
    auto* list = new QListWidget;
    list->setObjectName(QStringLiteral("config.shader.standard.items"));
    list->setAccessibleName(QStringLiteral("Standard shaders"));
    list->setAccessibleDescription(QStringLiteral(
        "Configured standard shader profiles. Multiple matching profiles compose in list order."));
    list->setSelectionMode(QAbstractItemView::SingleSelection);
    list->setDragDropMode(QAbstractItemView::InternalMove);
    list->setDefaultDropAction(Qt::MoveAction);
    list->setDragDropOverwriteMode(false);
    list->setItemDelegate(new ProfileStateItemDelegate(list));
    activeProfileLists_.push_back({ list, root });
    installProfileContextMenu(list, root);
    auto* addShader = new QPushButton(QStringLiteral("+ Add profile"));
    addShader->setObjectName(QStringLiteral("config.shader.standard.add"));
    addShader->setAccessibleDescription(
        QStringLiteral("Add a standard shader profile."));
    auto* removeShader = new QPushButton(QStringLiteral("Remove selected"));
    removeShader->setObjectName(QStringLiteral("config.shader.standard.remove"));
    removeShader->setProperty("danger", true);
    removeShader->setAccessibleDescription(
        QStringLiteral("Remove the selected standard shader profile."));
    auto* shaderButtons = new QHBoxLayout;
    shaderButtons->setContentsMargins(0, 0, 0, 0);
    shaderButtons->addWidget(addShader);
    shaderButtons->addWidget(removeShader);
    shaderButtons->addStretch();
    selectionLayout->addLayout(shaderButtons);
    auto* orderActions = new QHBoxLayout;
    auto* moveUp = new QPushButton(QStringLiteral("Move up"));
    auto* moveDown = new QPushButton(QStringLiteral("Move down"));
    moveUp->setObjectName(QStringLiteral("config.shader.standard.move_up"));
    moveDown->setObjectName(QStringLiteral("config.shader.standard.move_down"));
    moveUp->setAccessibleDescription(
        QStringLiteral("Move the selected named standard shader profile earlier in execution order."));
    moveDown->setAccessibleDescription(
        QStringLiteral("Move the selected named standard shader profile later in execution order."));
    orderActions->addWidget(moveUp);
    orderActions->addWidget(moveDown);
    orderActions->addStretch();
    selectionLayout->addLayout(orderActions);
    selectionLayout->addWidget(helpLabel(
        QStringLiteral("Multiple standard shaders profile can be active.")));
    selectionLayout->addWidget(list, 1);
    selectionLayout->addWidget(helpLabel(QStringLiteral(
        "Standard profiles do not inherit shader settings. A profile with no shader files is unconfigured (Off). Matching profiles compose in this order.")));
    auto* details = new QWidget;
    auto* detailsLayout = new QVBoxLayout(details);
    detailsLayout->setContentsMargins(0, 0, 0, 0);
    detailsLayout->setSpacing(12);
    auto* title = new QLabel(QStringLiteral("Standard shader details"));
    title->setProperty("cardTitle", true);
    detailsLayout->addWidget(title);
    auto* shortcut = new QLineEdit;
    shortcut->setObjectName(QStringLiteral("config.shader.standard.shortcut"));
    shortcut->setMaximumWidth(280);
    detailsLayout->addWidget(fieldWithHelp(QStringLiteral("Shortcut key"), shortcut,
        QStringLiteral("Optional. Selects this standard shader profile.")));
    auto* useRule = new QCheckBox(QStringLiteral("Select automatically with a rule"));
    useRule->setObjectName(QStringLiteral("config.shader.standard.use_rule"));
    detailsLayout->addWidget(useRule);
    auto* rule = new QPlainTextEdit;
    rule->setObjectName(QStringLiteral("config.shader.standard.when"));
    rule->setMinimumHeight(72);
    rule->setMaximumHeight(96);
    rule->setMaximumBlockCount(3);
    rule->setPlaceholderText(QStringLiteral("${eotf} == \"HDR\""));
    auto* ruleField = fieldWithHelp(QStringLiteral("Rule"), rule,
        QStringLiteral("Optional source-condition rule. Shortcut and rule are alternatives; either may select this profile."));
    detailsLayout->addWidget(ruleField);

    auto* label = new QLineEdit;
    label->setObjectName(QStringLiteral("config.shader.standard.label"));
    detailsLayout->addWidget(fieldWithHelp(QStringLiteral("Display name"), label,
        QStringLiteral("The friendly name shown for this standard shader profile.")));
    auto* form = new QFormLayout;
    form->setContentsMargins(0, 0, 0, 0);
    form->setHorizontalSpacing(18);
    form->setVerticalSpacing(10);
    auto* stage = new QComboBox;
    stage->setObjectName(QStringLiteral("config.shader.standard.stage"));
    stage->setAccessibleName(QStringLiteral("Shader stage"));
    stage->addItem(QStringLiteral("Before resize"), QStringLiteral("pre_resize"));
    stage->addItem(QStringLiteral("After resize"), QStringLiteral("post_resize"));
    auto* hlsl = new QLineEdit;
    auto* glsl = new QLineEdit;
    hlsl->setObjectName(QStringLiteral("config.shader.standard.hlsl_file"));
    glsl->setObjectName(QStringLiteral("config.shader.standard.glsl_file"));
    hlsl->setAccessibleName(QStringLiteral("DirectShow shader file"));
    glsl->setAccessibleName(QStringLiteral("VP Renderer shader file"));
    hlsl->setPlaceholderText(QStringLiteral("Leave blank when unsupported"));
    glsl->setPlaceholderText(QStringLiteral("Leave blank when unsupported"));
    form->addRow(QStringLiteral("Stage"), stage);
    form->addRow(QStringLiteral("DirectShow shader file"), hlsl);
    form->addRow(QStringLiteral("VP Renderer shader file"), glsl);
    detailsLayout->addLayout(form);
    auto* unsupported = helpLabel(QStringLiteral(
        "A blank backend file is intentional: that renderer does not support this shader implementation. "
        "Other existing shader sections are preserved unchanged."));
    detailsLayout->addWidget(unsupported);
    const ShaderParameterControls parameterEditor = addShaderParameterControls(
        this, this, detailsLayout, state, [this] { return document_.get(); },
        [this] { markDirty(); }, QStringLiteral("config.shader.standard"),
        QStringLiteral("Standard shader parameters"), QStringLiteral("standard shader"));
    auto* empty = helpLabel(QStringLiteral(
        "No standard shader configurations are present. The shipped example configuration includes optional defaults."));
    empty->setProperty("emptyState", true);
    detailsLayout->addWidget(empty);
    detailsLayout->addStretch();

    auto setText = [this, state, root](const char* key, const QString& text)
    {
        if (state->loading || state->section.isEmpty() || !document_) return;
        const QByteArray keyBytes(key);
        if (text.trimmed().isEmpty())
            document_->RemoveKnown(state->section.toStdString(), keyBytes.constData());
        else
        {
            document_->AddSection(state->section.toStdString());
			if (state->section.compare(root, Qt::CaseInsensitive) == 0)
				document_->SetKnown(root.toStdString(), "type", "multi");
			if ((std::strcmp(key, "hlsl_file") == 0 ||
				std::strcmp(key, "glsl_file") == 0) &&
				value(state->section, QStringLiteral("shader_type")).trimmed().isEmpty())
				document_->SetKnown(state->section.toStdString(), "shader_type", "custom");
            document_->SetKnown(state->section.toStdString(), keyBytes.constData(),
                text.trimmed().toLocal8Bit().constData());
        }
        markDirty();
    };
    for (const auto& field : std::vector<std::pair<QLineEdit*, const char*>>{
        { hlsl, "hlsl_file" }, { glsl, "glsl_file" } })
        connect(field.first, &QLineEdit::textChanged, this,
            [setText, field](const QString& text) { setText(field.second, text); });
    connect(shortcut, &QLineEdit::textChanged, this,
        [setText](const QString& text) { setText("shortcut", text); });
    connect(shortcut, &QLineEdit::editingFinished, this, [this, state, shortcut]
    {
        if (state->loading || state->section.isEmpty() || shortcut->text().trimmed().isEmpty()) return;
        std::string canonical;
        if (!RendererProfileConfig::CanonicalizeKeyChord(shortcut->text().toStdString(), canonical))
        {
            QMessageBox::warning(this, QStringLiteral("Shortcut key"),
                QStringLiteral("Use one key with optional Ctrl, Alt, or Shift modifiers."));
            return;
        }
        const QString normalized = QString::fromStdString(canonical);
        if (normalized != shortcut->text()) shortcut->setText(normalized);
    });
    connect(stage, &QComboBox::currentTextChanged, this, [this, state, stage](const QString&)
    {
        if (state->loading || state->section.isEmpty() || !document_) return;
        document_->SetKnown(state->section.toStdString(), "stage",
            stage->currentData().toString().toLocal8Bit().constData());
        markDirty();
    });
    connect(useRule, &QCheckBox::toggled, this, [this, state, rule, ruleField](bool enabled)
    {
        ruleField->setVisible(enabled);
        rule->setEnabled(enabled);
        if (state->loading || state->section.isEmpty() || !document_) return;
        if (!enabled) document_->RemoveKnown(state->section.toStdString(), "when");
        markDirty();
    });
    connect(rule, &QPlainTextEdit::textChanged, this, [this, state, rule]
    {
        if (state->loading || state->section.isEmpty() || !document_) return;
        QString expression = rule->toPlainText().trimmed();
        expression.replace(QRegularExpression(QStringLiteral("[\\r\\n]+")), QStringLiteral(" "));
        if (expression.isEmpty()) document_->RemoveKnown(state->section.toStdString(), "when");
        else
        {
            document_->AddSection(state->section.toStdString());
            document_->SetKnown(state->section.toStdString(), "when", expression.toLocal8Bit().constData());
        }
        markDirty();
    });

    auto load = [this, state, title, shortcut, useRule, rule, ruleField, label,
        stage, hlsl, glsl, parameterEditor, empty, unsupported](QListWidgetItem* item)
    {
        state->loading = true;
        state->section = item ? item->data(Qt::UserRole).toString() : QString();
        const bool available = !state->section.isEmpty();
        title->setText(item ? item->text() : QStringLiteral("No standard shaders are configured"));
        const std::vector<QWidget*> controls = {
            shortcut, useRule, rule, label, stage, hlsl, glsl
        };
        for (QWidget* control : controls) control->setEnabled(available);
        unsupported->setVisible(available);
        empty->setVisible(!available);
        if (!available)
        {
            shortcut->clear();
            useRule->setChecked(false);
            rule->clear();
            ruleField->setVisible(false);
            label->clear();
            hlsl->clear();
            glsl->clear();
            parameterEditor.reload();
            state->loading = false;
            return;
        }
        shortcut->setText(canonicalShortcutText(value(state->section, QStringLiteral("shortcut"))));
        const QString expression = value(state->section, QStringLiteral("when"));
        useRule->setChecked(!expression.isEmpty());
        rule->setPlainText(expression);
        ruleField->setVisible(!expression.isEmpty());
        rule->setEnabled(!expression.isEmpty());
        label->setText(value(state->section, QStringLiteral("label")));
        const QString configuredStage = value(state->section, QStringLiteral("stage"), QStringLiteral("pre_resize"));
        int index = stage->findData(configuredStage, Qt::UserRole, Qt::MatchFixedString);
        if (index < 0) { stage->addItem(friendlyChoiceLabel(configuredStage), configuredStage); index = stage->count() - 1; }
        stage->setCurrentIndex(index);
        hlsl->setText(value(state->section, QStringLiteral("hlsl_file")));
        glsl->setText(value(state->section, QStringLiteral("glsl_file")));
        parameterEditor.reload();
        state->loading = false;
    };
    ProfileListPolicy listPolicy;
    listPolicy.sections = [this, root]
    {
        QStringList sections;
        if (!document_) return sections;
        for (const std::string& raw : document_->SectionNamesWithPrefix("shader"))
        {
            const QString section = QString::fromStdString(raw);
            if (section.compare(root, Qt::CaseInsensitive) == 0)
            {
                sections.push_back(section);
                continue;
            }
            if (!section.startsWith(root + u'.', Qt::CaseInsensitive) ||
                section.mid(root.size() + 1).contains(u'.'))
                continue;
            if (value(section, QStringLiteral("shader_type")).compare(
                QStringLiteral("custom"), Qt::CaseInsensitive) == 0)
                sections.push_back(section);
        }
        return sections;
    };
    listPolicy.displayName = [this, root](const QString& section)
    {
        const QString configured = value(section, QStringLiteral("label"));
        return configured.isEmpty() ?
            (section.compare(root, Qt::CaseInsensitive) == 0 ?
                QStringLiteral("Unnamed profile") : ::displayName(section, root)) :
            configured;
    };
    listPolicy.addProfile = [this, root]() -> QString
    {
        if (!document_) return {};
        const QStringList existing = profileSections(root);
        for (int number = 1; number <= 1000; ++number)
        {
            const QString shown = QStringLiteral("New %1").arg(number);
            const QString section = root + u'.' + profileIdentifier(shown);
            if (existing.contains(section, Qt::CaseInsensitive)) continue;
            if (!document_->AddSection(section.toStdString())) return {};
            document_->SetKnown(section.toStdString(), "shader_type", "custom");
            document_->SetKnown(section.toStdString(), "label",
                shown.toLocal8Bit().constData());
            document_->SetKnown(section.toStdString(), "stage", "pre_resize");
            return section;
        }
        return {};
    };
    listPolicy.removeProfile = [this](const QString& section)
    {
        return document_ && document_->RemoveSection(section.toStdString());
    };
    listPolicy.normalizeForOrdering = [this, root](const QString& section)
    {
        if (!document_ || section.compare(root, Qt::CaseInsensitive) != 0)
            return section;
        const QStringList existing = profileSections(root);
        QString renamed = root + QStringLiteral(".profile_1");
        int suffix = 2;
        while (existing.contains(renamed, Qt::CaseInsensitive))
            renamed = root + QStringLiteral(".profile_%1").arg(suffix++);
        if (!document_->RenameSection(root.toStdString(), renamed.toStdString()))
            return section;
        document_->RemoveKnown(renamed.toStdString(), "type");
        document_->SetKnown(renamed.toStdString(), "shader_type", "custom");
        markDirty();
        return renamed;
    };
    listPolicy.moveAfter = [this](const QString& section, const QString& previous)
    {
        return document_ && document_->MoveSectionAfter(
            section.toStdString(), previous.toStdString());
    };
    listPolicy.markDirty = [this] { markDirty(); };
    listPolicy.refreshIndicators = [this] { refreshActiveProfileIndicators(); };
    listPolicy.removeTitle = QStringLiteral("Remove standard shader profile");
    listPolicy.removeQuestion = QStringLiteral(
        "Remove '%1'? This does not delete either shader file.");
    listPolicy.decorateFirstAsDefault = false;
    auto* profileList = new ProfileListController(this, this, list, addShader,
        removeShader, moveUp, moveDown, std::move(listPolicy));
    profileList->setCurrentChanged(load);
    connect(label, &QLineEdit::textChanged, this,
        [state, setText, profileList](const QString& text)
    {
        setText("label", text);
        if (!state->loading) profileList->updateCurrentLabel(text);
    });
    profileList->refresh();

    splitter->addWidget(createCard(QStringLiteral("Standard shaders"),
        QStringLiteral("A profile with no shader files is unconfigured (Off). Reorder profiles by dragging or using the buttons; matching profiles compose in this order, and the first profile is selected when no shortcut or rule matches."), selection));
    splitter->addWidget(createCard(QStringLiteral("Profile details"),
        QStringLiteral("Standard shader profiles do not inherit shader settings. Clear both shader files to leave the selected profile unconfigured."), details));
    return createPage(QStringLiteral("Standard"),
        QStringLiteral("Configure standard shader profiles separately from NLS. Multiple standard shaders profile can be active."), splitter);
}

QPushButton* ConfigEditorWindow::createStateConditionButton(QPlainTextEdit* rule)
{
    auto* insertCondition = new QPushButton;
    insertCondition->setText(tr("Insert state condition"));
    auto* conditionMenu = new QMenu(insertCondition);
    insertCondition->setMenu(conditionMenu);
    connect(conditionMenu, &QMenu::aboutToShow, conditionMenu, [this, conditionMenu, rule]
    {
        conditionMenu->clear();
        for (const auto& group : profileChoiceGroups())
        {
            if (!group.id.startsWith("state.")) continue;
            auto* values = conditionMenu->addMenu(group.label);
            for (const auto& choice : group.choices)
            {
                const QString expression = QStringLiteral("${%1} == \"%2\"").arg(group.id, choice.first);
                values->addAction(choice.second, rule, [rule, expression]
                {
                    rule->insertPlainText(expression);
                    rule->setFocus();
                });
            }
        }
        if (conditionMenu->isEmpty()) conditionMenu->addAction(tr("Add a user-defined state on the State tab"))->setEnabled(false);
    });
    return insertCondition;
}

QWidget* ConfigEditorWindow::createActionsPage()
{
    struct State { QString section; bool loading = false; };
    auto state = std::make_shared<State>();
    auto* splitter = new AdaptiveProfileWorkspace;

    auto* listContent = new QWidget;
    auto* listLayout = new QVBoxLayout(listContent);
    listLayout->setContentsMargins(0, 0, 0, 0);
    listLayout->setSpacing(8);
    auto* add = new QPushButton(QStringLiteral("+ Add action"));
    add->setObjectName(QStringLiteral("config.actions.add"));
    auto* remove = new QPushButton(QStringLiteral("Remove"));
    remove->setProperty("danger", true);
    auto* list = new QListWidget;
    list->setObjectName(QStringLiteral("config.actions.items"));
    list->setAccessibleName(QStringLiteral("Configured actions"));
    list->setAccessibleDescription(QStringLiteral("Actions that VideoProcessor can run after selected events."));
    installActionContextMenu(list);
    listLayout->addWidget(add);
    listLayout->addWidget(remove);
    listLayout->addWidget(list, 1);

    auto* detailStack = new QStackedWidget;
    detailStack->setObjectName(QStringLiteral("config.actions.details"));
    auto* emptyDetail = new QWidget;
    auto* emptyLayout = new QVBoxLayout(emptyDetail);
    emptyLayout->setContentsMargins(0, 0, 0, 0);
    emptyLayout->setSpacing(6);
    auto* emptyTitle = new QLabel(QStringLiteral("No actions configured"));
    emptyTitle->setProperty("cardTitle", true);
    emptyLayout->addWidget(emptyTitle);
    emptyLayout->addWidget(helpLabel(QStringLiteral(
        "Add an action to run a command or activate profiles after an event.")));
    emptyLayout->addStretch();
    detailStack->addWidget(emptyDetail);

    auto* detail = new QWidget;
    auto* detailLayout = new QVBoxLayout(detail);
    detailLayout->setContentsMargins(0, 0, 0, 0);
    detailLayout->setSpacing(12);
    auto* selectedTitle = new QLabel(QStringLiteral("Add an action to configure it"));
    selectedTitle->setProperty("cardTitle", true);
    selectedTitle->setWordWrap(true);
    detailLayout->addWidget(selectedTitle);

    auto* name = new QLineEdit;
    name->setObjectName(QStringLiteral("config.actions.name"));
    detailLayout->addWidget(fieldWithHelp(QStringLiteral("Name"), name,
        QStringLiteral("Names must be unique. Spaces are supported.")));

    auto* enabled = new QCheckBox(QStringLiteral("Enable this action"));
    enabled->setObjectName(QStringLiteral("config.actions.enabled"));
    enabled->setAccessibleDescription(QStringLiteral(
        "Disabled actions are saved as drafts and ignored by VideoProcessor."));
    detailLayout->addWidget(enabled);
    detailLayout->addWidget(helpLabel(QStringLiteral(
        "Leave disabled while setting up an incomplete action. VP ignores disabled drafts.")));

    auto* rendererTarget = new QComboBox;
    actionRendererTarget_ = rendererTarget;
    rendererTarget->setObjectName(QStringLiteral("config.actions.renderer"));
    rendererTarget->setEditable(true);
    rendererTarget->setInsertPolicy(QComboBox::NoInsert);
    rendererTarget->addItem(QStringLiteral("VP Renderer (default)"), QStringLiteral("vprenderer"));
    rendererTarget->addItem(QStringLiteral("All renderers"), QStringLiteral("*"));
    const QStringList& renderers = allRenderers_;
    for (int index = 0; index < renderers.size(); ++index)
    {
        if (renderers[index].compare(QStringLiteral("VP Renderer"), Qt::CaseInsensitive) == 0 ||
            renderers[index].compare(QStringLiteral("VideoProcessor Renderer (Alpha)"), Qt::CaseInsensitive) == 0)
            continue;
        rendererTarget->addItem(QStringLiteral("%1 - %2").arg(index + 1).arg(renderers[index]), QString::number(index + 1));
        rendererTarget->setItemData(rendererTarget->count() - 1,
            renderers[index], kRendererNameRole);
    }
    rendererTarget->setCurrentIndex(0);
    rendererTarget->setEditText(rendererTarget->itemText(0));
    detailLayout->addWidget(fieldWithHelp(QStringLiteral("Renderer target"), rendererTarget,
        QStringLiteral("Choose VP Renderer, a discovered renderer, or All renderers.")));

    auto* coalesceRole = new QLineEdit;
    coalesceRole->setObjectName(QStringLiteral("config.actions.coalesce_role"));
    coalesceRole->setPlaceholderText(QStringLiteral("Optional, e.g. Color"));
    detailLayout->addWidget(fieldWithHelp(QStringLiteral("Group"), coalesceRole,
        QStringLiteral("Actions in the same group replace one another while waiting, so only the newest matching action runs. Leave blank to group this action by itself.")));

    auto* delaySeconds = new QSpinBox;
    delaySeconds->setObjectName(QStringLiteral("config.actions.delay_seconds"));
    delaySeconds->setRange(0, 30);
    delaySeconds->setSuffix(QStringLiteral(" seconds"));
    detailLayout->addWidget(fieldWithHelp(QStringLiteral("Delay"), delaySeconds,
        QStringLiteral("Wait before launching this action. Use 0 for immediate actions; a later trigger in the same coalescing role replaces it while waiting.")));

    auto* events = new QListWidget;
    events->setObjectName(QStringLiteral("config.actions.on"));
    events->setAccessibleName(QStringLiteral("Action events"));
    events->setAccessibleDescription(QStringLiteral("Check one or more events that can run this action."));
    events->setMinimumHeight(170);
    struct ActionEventChoice
    {
        const char* token;
        const char* label;
        const char* description;
    };
    const ActionEventChoice supportedEvents[] = {
        { "state.committed", "Any VP state update", "Runs once after VP accepts a complete source and profile snapshot." },
        { "renderer.ready", "Renderer is ready", "Runs when the selected renderer reaches Ready, including after a rebuild." },
        { "profile.changed", "Any active profile changed", "Runs once when one or more effective profile selections change." },
        { "profile.display.changed", "VP Renderer profile changed", "Runs when the selected VP Renderer rendering profile changes." },
        { "profile.color.changed", "Color Config changed", "Runs when the selected Rec.709 or BT.2020 Color Config changes." },
        { "profile.viewport.changed", "Screen Config profile changed", "Runs when the selected VP Renderer Screen Config profile changes." },
        { "profile.zoom.changed", "Zoom profile changed", "Runs when the selected VP Renderer Zoom profile changes without changing Screen geometry." },
        { "profile.queue.changed", "Queue profile changed", "Runs when the selected Queue profile changes." },
        { "profile.lldv.changed", "LLDV configuration changed", "Runs when the effective LLDV configuration changes." },
        { "profile.input.changed", "VP Renderer input settings changed", "Runs when advanced VP Renderer input settings change." },
        { "profile.scaling.changed", "VP Renderer scaling settings changed", "Runs when advanced VP Renderer scaling settings change." },
        { "profile.motion.changed", "Motion profile changed", "Runs when the selected Motion profile changes." },
        { "profile.output_display.changed", "Output Display profile changed", "Runs when the selected Output Display profile changes." },
        { "profile.output.changed", "Output profile changed", "Runs when the selected output profile changes." },
        { "profile.subtitles.changed", "Subtitle profile changed", "Runs when the selected subtitle profile changes." },
        { "profile.nls.changed", "NLS profile changed", "Runs when the selected NLS profile changes." },
        { "profile.standard_shaders.changed", "Shader selection changed", "Runs when the active standard shader selection changes." },
        { "source.eotf.changed", "Source EOTF changed", "Runs when the stable source EOTF changes." },
        { "source.transfer.changed", "Source transfer changed", "Runs when the stable source transfer characteristic changes." },
        { "source.colorspace.changed", "Source color space changed", "Runs when the reported source color space changes." },
        { "source.primaries.changed", "Source primaries changed", "Runs when the reported source color primaries change." },
        { "source.format.changed", "Source pixel format changed", "Runs when the stable source pixel format changes." },
        { "source.resolution.changed", "Source resolution changed", "Runs when the stable source resolution changes." },
        { "source.width.changed", "Source width changed", "Runs when the stable source width changes." },
        { "source.height.changed", "Source height changed", "Runs when the stable source height changes." },
        { "source.scan.changed", "Source scan mode changed", "Runs when progressive/interlaced scan reporting changes." },
        { "source.interlaced.changed", "Source interlacing changed", "Runs when the stable interlaced state changes." },
        { "source.hdr_metadata.changed", "HDR metadata availability changed", "Runs when source HDR metadata becomes available or unavailable." },
        { "source.source_rate.changed", "Source frame rate changed", "Runs when the stable nominal source frame rate changes." },
        { "source.cadence.changed", "Source cadence changed", "Runs when VP's stable source cadence changes." },
        { "refresh.applied", "Refresh rate switch applied", "VP Renderer changed the Windows display refresh rate." },
        { "refresh.confirmed", "Refresh rate already matched", "VP Renderer confirmed that the display was already at the requested refresh rate." },
        { "refresh.restored", "Previous refresh rate restored", "VP Renderer restored the display refresh rate it found before playback." }
    };
    for (const ActionEventChoice& event : supportedEvents)
    {
        const QString token = QString::fromLatin1(event.token);
        auto* item = new QListWidgetItem(QString::fromLatin1(event.label), events);
        item->setData(Qt::UserRole, token);
        item->setToolTip(QString::fromLatin1(event.description));
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Unchecked);
    }
    detailLayout->addWidget(fieldWithHelp(QStringLiteral("Run on these events"), events,
        QStringLiteral("Choose one or more moments that may trigger this action. Nothing is selected for a new action; hover an entry for details.")));

    auto* startup = new QCheckBox(tr("Also evaluate at startup"));
    startup->setObjectName("config.actions.evaluate_at_startup");
    detailLayout->addWidget(startup);

    auto* rule = new QPlainTextEdit;
    rule->setObjectName(QStringLiteral("config.actions.when"));
    rule->setMinimumHeight(72);
    rule->setMaximumHeight(96);
    rule->setMaximumBlockCount(3);
    rule->setPlaceholderText(QStringLiteral("${eotf} == \"PQ\""));
    detailLayout->addWidget(fieldWithHelp(QStringLiteral("Only run when (optional)"), rule,
        QStringLiteral("Leave blank to run for every selected event, or add a condition such as ${eotf} == \"PQ\". For Screen Config actions, use its visible name: ${screen_config} == \"Scope\".")));

    detailLayout->addWidget(createStateConditionButton(rule), 0, Qt::AlignLeft);

    auto* actionType = new QComboBox;
    actionType->setObjectName("config.actions.type");
    actionType->addItem(tr("Run command"), "command");
    actionType->addItem(tr("Activate profiles"), "profiles");
    detailLayout->addWidget(fieldWithHelp(tr("Action type"), actionType, {}));
    auto* targets = new ActionProfileTargets([this]{ return profileChoiceGroups(); });
    auto* command = new QLineEdit;
    command->setObjectName(QStringLiteral("config.actions.run"));
    command->setPlaceholderText(QStringLiteral("C:\\Tools\\action.cmd argument"));
    auto* commandField = fieldWithHelp(tr("Command line"), command,
        tr("Begin with an .exe, .bat, or .cmd path. Arguments may use supported variables."));
    detailLayout->addWidget(commandField);
    detailLayout->addWidget(targets);
    detailLayout->addStretch();
    detailStack->addWidget(detail);

    auto actionSections = [this]
    {
        QStringList result;
        if (!document_) return result;
        for (const std::string& raw : document_->SectionNamesWithPrefix("actions"))
        {
            const QString section = QString::fromLocal8Bit(raw.c_str());
            if (section.startsWith(QStringLiteral("actions."), Qt::CaseInsensitive) &&
                !section.mid(8).contains(u'.'))
                result.push_back(section);
        }
        return result;
    };

    auto loadDetails = [this, state, list, remove, detailStack, selectedTitle, name, enabled,
        rendererTarget, coalesceRole, delaySeconds, events, rule, command, actionType, startup, targets, commandField](QListWidgetItem* current)
    {
        state->loading = true;
        state->section = current ? current->data(Qt::UserRole).toString() : QString();
        const bool available = !state->section.isEmpty();
        remove->setEnabled(available);
        if (!available)
        {
            detailStack->setCurrentIndex(0);
            state->loading = false;
            return;
        }
        detailStack->setCurrentIndex(1);
        const QString shown = displayName(state->section, QStringLiteral("actions"));
        selectedTitle->setText(shown);
        name->setText(shown);
        enabled->setChecked(configuredBooleanValue(
            value(state->section, QStringLiteral("enabled")), true));
        size_t line, start, end;
        const bool activate = document_->Find(state->section.toStdString(), "activate_profiles", line, start, end);
        const QString configuredRenderer = value(state->section, "renderer", activate ? "*" : "vprenderer");
        int rendererIndex = rendererTarget->findData(configuredRenderer, Qt::UserRole, Qt::MatchFixedString);
        if (rendererIndex < 0)
        {
            rendererTarget->addItem(configuredRenderer, configuredRenderer);
            rendererIndex = rendererTarget->count() - 1;
        }
        rendererTarget->setCurrentIndex(rendererIndex);
        rendererTarget->setEditText(rendererTarget->itemText(rendererIndex));
        coalesceRole->setText(value(state->section, QStringLiteral("coalesce_role")));
        bool validDelay = false;
        int configuredDelay = value(state->section,
            QStringLiteral("delay_seconds")).toInt(&validDelay);
        if (!validDelay)
        {
            configuredDelay = value(QStringLiteral("general"),
                QStringLiteral("event_action_delay_seconds"),
                QStringLiteral("5")).toInt(&validDelay);
            if (!validDelay) configuredDelay = 5;
        }
        delaySeconds->setValue(qBound(0, configuredDelay, 30));
        const QString targetList = value(state->section, "activate_profiles");
        if (activate && value(state->section, "delay_seconds").isEmpty()) delaySeconds->setValue(0);
        actionType->setCurrentIndex(activate ? 1 : 0);
        targets->load(targetList);
        targets->setVisible(activate);
        commandField->setVisible(!activate);
        startup->setChecked(configuredBooleanValue(value(state->section, "evaluate_at_startup"), false));
        for (int index = events->count()-1; index>=0; --index)
            if (events->item(index)->data(Qt::UserRole+1).toBool()) delete events->takeItem(index);
        auto addDynamic = [events](const QString& token, const QString& label)
        {
            auto* item = new QListWidgetItem(label, events);
            item->setData(Qt::UserRole, token);
            item->setData(Qt::UserRole+1, true);
            item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            item->setCheckState(Qt::Unchecked);
        };
        for (const auto& group : profileSections("state"))
            if (group.contains('.')) addDynamic(group.toLower()+".changed", tr("%1 changed").arg(value(group, "label", group.mid(6))));
        const QStringList configuredEvents = value(state->section, QStringLiteral("on")).split(u',', Qt::SkipEmptyParts);
        // Keep unrecognized configured events editable, including references to removed states.
        for (const auto& configured : configuredEvents)
        {
            bool known = false;
            for (int i=0; i<events->count(); ++i)
                if (events->item(i)->data(Qt::UserRole).toString().compare(configured.trimmed(), Qt::CaseInsensitive)==0) { known=true; break; }
            if (!known) addDynamic(configured.trimmed(), configured.trimmed());
        }
        QListWidgetItem* firstChecked = nullptr;
        for (int index = 0; index < events->count(); ++index)
        {
            bool checked = false;
            for (const QString& configured : configuredEvents)
                if (configured.trimmed().compare(
                    events->item(index)->data(Qt::UserRole).toString(), Qt::CaseInsensitive) == 0)
                { checked = true; break; }
            events->item(index)->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
            if (checked && !firstChecked) firstChecked = events->item(index);
        }
        if (firstChecked)
        {
            events->setCurrentItem(firstChecked);
            events->scrollToItem(firstChecked, QAbstractItemView::PositionAtCenter);
        }
        else
        {
            events->setCurrentItem(nullptr);
            events->scrollToTop();
        }
        rule->setPlainText(value(state->section, QStringLiteral("when")));
        command->setText(value(state->section, QStringLiteral("run")));
        state->loading = false;
    };

    std::function<void(const QString&)> refresh = [list, actionSections, loadDetails](const QString& wanted)
    {
        list->clear();
        int selected = 0;
        const QStringList sections = actionSections();
        for (int index = 0; index < sections.size(); ++index)
        {
            auto* item = new QListWidgetItem(displayName(sections[index], QStringLiteral("actions")));
            item->setData(Qt::UserRole, sections[index]);
            item->setSizeHint(QSize(0, 36));
            list->addItem(item);
            if (sections[index] == wanted) selected = index;
        }
        if (list->count() == 0) loadDetails(nullptr);
        else list->setCurrentRow(selected);
    };

    connect(list, &QListWidget::currentItemChanged, this,
        [loadDetails](QListWidgetItem* current) { loadDetails(current); });
    connect(pages_, &QStackedWidget::currentChanged, list, [loadDetails,list](int page)
    {
        if (page==7) loadDetails(list->currentItem());
    });
    targets->edited = [this, state](const QString& selection)
    {
        if (state->loading || state->section.isEmpty()) return;
        document_->SetKnown(state->section.toStdString(), "activate_profiles", selection.toStdString());
        markDirty();
    };
    connect(actionType, qOverload<int>(&QComboBox::currentIndexChanged), actionType, [=](int index)
    {
        if (state->loading || state->section.isEmpty()) return;
        const auto section = state->section.toStdString();
        commandField->setVisible(index==0);
        targets->setVisible(index==1);
        if (index==1)
        {
            document_->RemoveKnown(section, "run");
            document_->SetKnown(section, "activate_profiles", targets->value().toStdString());
        }
        else
        {
            document_->RemoveKnown(section, "activate_profiles");
            if (!command->text().isEmpty()) document_->SetKnown(section, "run", command->text().toStdString());
        }
        if (value(state->section, "renderer").isEmpty())
        {
            const QSignalBlocker blocker(rendererTarget);
            rendererTarget->setCurrentIndex(rendererTarget->findData(index==1 ? "*" : "vprenderer"));
        }
        if (value(state->section, "delay_seconds").isEmpty())
        {
            const QSignalBlocker blocker(delaySeconds);
            delaySeconds->setValue(index==1 ? 0 : value("general","event_action_delay_seconds","5").toInt());
        }
        markDirty();
    });
    connect(startup, &QCheckBox::toggled, startup, [this, state](bool checked)
    {
        if (state->loading || state->section.isEmpty()) return;
        if (checked) document_->SetKnown(state->section.toStdString(), "evaluate_at_startup", "true");
        else document_->RemoveKnown(state->section.toStdString(), "evaluate_at_startup");
        markDirty();
    });
    connect(enabled, &QCheckBox::toggled, this, [this, state](bool checked)
    {
        if (state->loading || state->section.isEmpty()) return;
        if (checked) document_->RemoveKnown(state->section.toStdString(), "enabled");
        else document_->SetKnown(state->section.toStdString(), "enabled", "false");
        markDirty();
    });
    connect(rendererTarget, qOverload<int>(&QComboBox::activated), this,
        [this, state, rendererTarget, actionType](int index)
    {
        if (state->loading || state->section.isEmpty() || index < 0) return;
        const QString selected = rendererTarget->itemData(index).toString();
        if (selected == (actionType->currentIndex()==1 ? "*" : "vprenderer")) document_->RemoveKnown(state->section.toStdString(), "renderer");
        else document_->SetKnown(state->section.toStdString(), "renderer", selected.toStdString());
        markDirty();
    });
    connect(rendererTarget->lineEdit(), &QLineEdit::editingFinished, this,
        [this, state, rendererTarget, actionType]
    {
        if (state->loading || state->section.isEmpty()) return;
        QString selected = rendererTarget->currentText().trimmed();
        const int current = rendererTarget->currentIndex();
        if (current >= 0 && selected == rendererTarget->itemText(current))
            selected = rendererTarget->itemData(current).toString();
        if (selected.isEmpty() || selected.compare(actionType->currentIndex()==1 ? "*" : "vprenderer", Qt::CaseInsensitive) == 0)
            document_->RemoveKnown(state->section.toStdString(), "renderer");
        else document_->SetKnown(state->section.toStdString(), "renderer", selected.toStdString());
        markDirty();
    });
    connect(coalesceRole, &QLineEdit::textChanged, this,
        [this, state](const QString& text)
    {
        if (state->loading || state->section.isEmpty()) return;
        const QString role = text.trimmed();
        if (role.isEmpty())
            document_->RemoveKnown(state->section.toStdString(), "coalesce_role");
        else
            document_->SetKnown(state->section.toStdString(), "coalesce_role",
                role.toStdString());
        markDirty();
    });
    connect(delaySeconds, qOverload<int>(&QSpinBox::valueChanged), this,
        [this, state](int seconds)
    {
        if (state->loading || state->section.isEmpty()) return;
        document_->SetKnown(state->section.toStdString(), "delay_seconds",
            std::to_string(seconds));
        markDirty();
    });
    connect(events, &QListWidget::itemChanged, this, [this, state, events](QListWidgetItem*)
    {
        if (state->loading || state->section.isEmpty()) return;
        QStringList selected;
        for (int index = 0; index < events->count(); ++index)
            if (events->item(index)->checkState() == Qt::Checked)
                selected.push_back(events->item(index)->data(Qt::UserRole).toString());
        if (selected.isEmpty()) document_->RemoveKnown(state->section.toStdString(), "on");
        else document_->SetKnown(state->section.toStdString(), "on", selected.join(u',').toStdString());
        markDirty();
    });
    connect(rule, &QPlainTextEdit::textChanged, this, [this, state, rule]
    {
        if (state->loading || state->section.isEmpty()) return;
        QString text = rule->toPlainText().trimmed();
        text.replace(QRegularExpression(QStringLiteral("[\\r\\n]+")), QStringLiteral(" "));
        if (text.isEmpty()) document_->RemoveKnown(state->section.toStdString(), "when");
        else document_->SetKnown(state->section.toStdString(), "when", text.toStdString());
        markDirty();
    });
    connect(command, &QLineEdit::textChanged, this, [this, state](const QString& text)
    {
        if (state->loading || state->section.isEmpty()) return;
        if (text.trimmed().isEmpty()) document_->RemoveKnown(state->section.toStdString(), "run");
        else document_->SetKnown(state->section.toStdString(), "run", text.toStdString());
        markDirty();
    });
    connect(name, &QLineEdit::editingFinished, this, [this, state, name, actionSections, refresh]
    {
        if (state->loading || state->section.isEmpty()) return;
        const QString requested = name->text().trimmed();
        if (requested.isEmpty())
        {
            QMessageBox::warning(this, QStringLiteral("Action name"), QStringLiteral("Action names cannot be empty."));
            return;
        }
        const QString identifier = profileIdentifier(requested);
        if (identifier.size() > 64)
        {
            QMessageBox::warning(this, QStringLiteral("Action name"), QStringLiteral("Action names must encode to 64 characters or fewer."));
            return;
        }
        const QString renamed = QStringLiteral("actions.") + identifier;
        if (actionSections().contains(renamed, Qt::CaseInsensitive) &&
            renamed.compare(state->section, Qt::CaseInsensitive) != 0)
        {
            QMessageBox::warning(this, QStringLiteral("Action name"), QStringLiteral("Another action already uses that name."));
            return;
        }
        if (renamed == state->section || !document_->RenameSection(state->section.toStdString(), renamed.toStdString())) return;
        state->section = renamed;
        markDirty();
        refresh(renamed);
    });
    connect(add, &QPushButton::clicked, this, [this, actionSections, refresh, command]
    {
        bool ok = false;
        const QString requested = QInputDialog::getText(this, QStringLiteral("Add action"),
            QStringLiteral("Action name"), QLineEdit::Normal, {}, &ok).trimmed();
        if (!ok || requested.isEmpty()) return;
        const QString identifier = profileIdentifier(requested);
        if (identifier.size() > 64) return;
        QString section = QStringLiteral("actions.") + identifier;
        const QStringList existing = actionSections();
        int suffix = 2;
        while (existing.contains(section, Qt::CaseInsensitive))
            section = QStringLiteral("actions.") + identifier + QString::number(suffix++);
        if (!document_->AddSection(section.toStdString())) return;
        document_->SetKnown(section.toStdString(), "enabled", "false");
        markDirty();
        refresh(section);
        command->setFocus();
    });
    connect(remove, &QPushButton::clicked, this, [this, state, refresh]
    {
        if (state->section.isEmpty() || QMessageBox::question(this, QStringLiteral("Remove action"),
            QStringLiteral("Remove this action?"),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
        document_->RemoveSection(state->section.toStdString());
        markDirty();
        refresh({});
    });
    refresh({});

    splitter->addWidget(createCard(QStringLiteral("Actions"),
        QStringLiteral("Actions have no default or priority. Disabled actions are retained as drafts."), listContent));
    splitter->addWidget(createCard(QStringLiteral("Action details"),
        QStringLiteral("Choose when an action runs and which command or profiles it activates."), detailStack));
    return createPage(QStringLiteral("Actions"),
        QStringLiteral("Run commands or activate profiles when selected VideoProcessor events occur."), splitter);
}

QWidget* ConfigEditorWindow::createLogsPage()
{
    auto* content = new QWidget;
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);

    auto* enabled = bindCheckField(QStringLiteral("Enable logging"),
        QStringLiteral("logging"), QStringLiteral("enabled"), true);
    enabled->setObjectName(QStringLiteral("config.logging.enabled"));
    enabled->setAccessibleDescription(QStringLiteral(
        "Enable VP logging. Logging is enabled by default."));
    layout->addWidget(enabled);

    auto* enhanced = bindCheckField(QStringLiteral("Enable enhanced logging"),
        QStringLiteral("logging"), QStringLiteral("debug"), false);
    enhanced->setObjectName(QStringLiteral("config.logging.debug"));
    enhanced->setAccessibleDescription(QStringLiteral(
        "Include detailed diagnostics in the VP log and write additional live telemetry files."));
    layout->addWidget(enhanced);

    auto* counter = bindCheckField(QStringLiteral("Always show frame counter"),
        QStringLiteral("logging"), QStringLiteral("always_show_frame_counter"), false);
    counter->setObjectName(QStringLiteral("config.logging.always_show_frame_counter"));
    counter->setToolTip(QStringLiteral("During enhanced logging, also show the frame counter when the statistics OSD is hidden."));
    layout->addWidget(counter);

    auto* retention = new QSpinBox;
    retention->setObjectName(QStringLiteral("config.logging.debug_log_retention"));
    retention->setAccessibleName(QStringLiteral("Log retention"));
    retention->setRange(1, 100);
    retention->setButtonSymbols(QAbstractSpinBox::UpDownArrows);
    retention->setMaximumWidth(108);
    retention->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    retention->setAlignment(Qt::AlignRight);
    bool validRetention = false;
    const int configuredRetention = value(QStringLiteral("logging"),
        QStringLiteral("debug_log_retention"), QStringLiteral("10")).toInt(&validRetention);
    retention->setValue(validRetention && configuredRetention >= 1 && configuredRetention <= 100 ? configuredRetention : 10);
    retention->setToolTip(QStringLiteral(
        "Keep 1 to 100 total files, including the active VP log. Default: 10."));
    connect(retention, qOverload<int>(&QSpinBox::valueChanged), this,
        [this](int count)
    {
        if (!document_) return;
        document_->SetKnown("logging", "debug_log_retention",
            std::to_string(count));
        markDirty();
    });
    auto syncLoggingControls = [enabled, enhanced, counter, retention]
    {
        const bool loggingEnabled = enabled->isChecked();
        enhanced->setEnabled(loggingEnabled);
        counter->setEnabled(loggingEnabled && enhanced->isChecked());
        retention->setEnabled(loggingEnabled);
    };
    connect(enabled, &QCheckBox::toggled, this, syncLoggingControls);
    connect(enhanced, &QCheckBox::toggled, this, syncLoggingControls);
    syncLoggingControls();
    layout->addWidget(fieldWithHelp(QStringLiteral("Log files to keep"), retention,
        QStringLiteral("1–100 total files, including the active log. Default: 10. Changes apply when VP next starts.")));

    layout->addWidget(helpLabel(QStringLiteral(
        "VP rotates the main log at startup in both modes. Separate live telemetry files are kept outside log retention.")));

    QString logDirectory = QFileInfo(configPath_).absoluteDir().filePath(QStringLiteral("logs"));
    const QString logPath = QDir(logDirectory).filePath(QStringLiteral("vp.log"));
    auto* actions = new QHBoxLayout;
    auto* openFolder = new QPushButton(QStringLiteral("Open log folder"));
    auto* openLog = new QPushButton(QStringLiteral("Open current log"));
	openFolder->setEnabled(!remoteClient_);
	openLog->setEnabled(!remoteClient_);
	if (remoteClient_)
	{
		openFolder->setToolTip(QStringLiteral("Logs are on the VP computer."));
		openLog->setToolTip(QStringLiteral("Logs are on the VP computer."));
	}
    openFolder->setAccessibleDescription(QStringLiteral("Open the folder containing VideoProcessor logs."));
    openLog->setAccessibleDescription(QStringLiteral("Open the current VideoProcessor log."));
    actions->addWidget(openFolder);
    actions->addWidget(openLog);
    actions->addStretch();
    layout->addLayout(actions);
    connect(openFolder, &QPushButton::clicked, this, [this, logDirectory]
    {
        if (!QDir(logDirectory).exists())
        {
            QMessageBox::information(this, QStringLiteral("Log folder"),
                QStringLiteral("VP has not created its logs folder yet. Start VideoProcessor once, then try again."));
            return;
        }
        if (!openPathExternally(logDirectory))
            QMessageBox::warning(this, QStringLiteral("Log folder"),
                QStringLiteral("Windows could not open the log folder."));
    });
    connect(openLog, &QPushButton::clicked, this, [this, logPath]
    {
        if (!QFileInfo::exists(logPath))
        {
            QMessageBox::information(this, QStringLiteral("Current log"),
                QStringLiteral("No current VP log exists yet. Start VideoProcessor once, then try again."));
            return;
        }
        if (!openPathExternally(logPath))
            QMessageBox::warning(this, QStringLiteral("Current log"),
                QStringLiteral("Windows could not open the current log."));
    });
    layout->addStretch();

    return createPage(QStringLiteral("Logs"),
        QStringLiteral("Control VideoProcessor log files and diagnostic detail."), content);
}

namespace
{
    // A card whose title opens and closes it, styled as the renderer pages' sections.
    QWidget* collapsibleCard(const QString& title, const QString& description, QWidget* content,
        bool open, QToolButton** toggleOut = nullptr)
    {
        auto* card = new QFrame;
        card->setProperty("card", true);
        auto* layout = new QVBoxLayout(card);
        layout->setContentsMargins(kCardPadding, kCardPadding, kCardPadding, kCardPadding);
        layout->setSpacing(6);
        auto* toggle = new QToolButton;
        toggle->setText(title);
        toggle->setProperty("profileSection", true);
        toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        toggle->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
        toggle->setCheckable(true);
        toggle->setChecked(open);
        toggle->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        toggle->setAccessibleDescription(QStringLiteral("Expand or collapse %1.").arg(title));
        layout->addWidget(toggle);
        auto* body = new QWidget;
        auto* bodyLayout = new QVBoxLayout(body);
        bodyLayout->setContentsMargins(0, 4, 0, 0);
        bodyLayout->setSpacing(6);
        if (!description.isEmpty()) bodyLayout->addWidget(helpLabel(description));
        bodyLayout->addWidget(content);
        for (auto* form : content->findChildren<QFormLayout*>())
            form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        layout->addWidget(body);
        // body has its parent now, so showing it never makes a top-level window.
        body->setVisible(open);
        QObject::connect(toggle, &QToolButton::toggled, body, [toggle, body](bool opened)
        {
            body->setVisible(opened);
            toggle->setArrowType(opened ? Qt::DownArrow : Qt::RightArrow);
        });
        if (toggleOut) *toggleOut = toggle;
        return card;
    }

}
void ConfigEditorWindow::runTargetAction(const QString& action, std::function<void(bool, const QString&)> done)
{
    const QString host = remoteClient_ ? remoteHost_ : QStringLiteral("127.0.0.1");
    const quint16 port = remoteClient_ ? remotePort_ : 41686;
    struct Result { bool success = false; std::string error; };
    const auto result = std::make_shared<Result>();
    const std::string name = action.toLocal8Bit().toStdString();
    QThread* worker = QThread::create([result, host, port, name]
    {
        ConfigurationRpcClient client(host.toStdString(), port);
        result->success = client.RunAction(name, result->error);
    });
    worker->setParent(this);
    connect(worker, &QThread::finished, this, [worker, result, done]
    {
        worker->deleteLater();
        done(result->success, QString::fromUtf8(result->error));
    });
    worker->start();
}


void ConfigEditorWindow::offerSourcePluginRestart(const QString& section, const QString& title,
    const QString& warning)
{
    if (noTarget_ || testMode_) return;
    const QString heading = title.left(1).toUpper() + title.mid(1);
    runTargetAction(section + QStringLiteral(".active"), [this, section, title, heading, warning](bool active, const QString&)
    {
        // Not the active input: the saved settings are used at its next start.
        if (!active) return;
        QMessageBox box(QMessageBox::Question, QStringLiteral("%1 settings saved").arg(heading),
            QStringLiteral("Restart the %1 now to use them?%2").arg(title,
                warning.isEmpty() ? QString() : QStringLiteral(" ") + warning),
            QMessageBox::NoButton, this);
        QPushButton* restart = box.addButton(QStringLiteral("Restart now"), QMessageBox::AcceptRole);
        box.addButton(QStringLiteral("Settings applied at next start"), QMessageBox::RejectRole);
        box.setDefaultButton(restart);
        box.exec();
        if (box.clickedButton() != restart)
        {
            setStatus(QStringLiteral("%1 settings saved; applied at the %2's next start.").arg(heading, title));
            return;
        }
        setStatus(QStringLiteral("Restarting the %1...").arg(title));
        runTargetAction(section + QStringLiteral(".restart"), [this, title, heading](bool restarted, const QString& error)
        {
            setStatus(restarted ? QStringLiteral("The %1 is restarting with the new settings.").arg(title) :
                QStringLiteral("The %1 could not be restarted: %2").arg(title, error), !restarted);
        });
    });
}

bool ConfigEditorWindow::saveLiveSetting(const QString& section, const QString& key)
{
    if (!configurationLoaded_ || !document_ || !document_->existedAtLoad) return false;
    const std::string sectionText = section.toStdString();
    const std::string keyText = key.toStdString();

    // The file as last saved, with only this key as it now is in the editor.
    size_t line = 0, start = 0, end = 0;
    const bool present = document_->Find(sectionText, keyText, line, start, end);
    ConfigEditorCore::ConfigDocument saved;
    saved.LoadBytes(document_->path, document_->loadedBytes);
    saved.remoteSource = document_->remoteSource;
    if (!present)
        saved.RemoveKnown(sectionText, keyText.c_str());
    else
    {
        const std::string wanted = document_->Get(sectionText.c_str(), keyText.c_str());
        if (!saved.SetKnown(sectionText, keyText.c_str(), wanted))
        {
            saved.AddSection(sectionText);
            saved.SetKnown(sectionText, keyText.c_str(), wanted);
        }
    }

    const std::string candidate = saved.Serialize();
    if (candidate != document_->loadedBytes)
    {
        if (remoteClient_)
        {
            ConfigurationRpcClient::ApplyResult applied;
            std::string rpcError;
            if (!remoteClient_->ApplyConfig(document_->loadedBytes, candidate, applied, rpcError))
            {
                setStatus(QStringLiteral("%1 not saved: %2 Apply saves it.").arg(key, QString::fromUtf8(rpcError)), true);
                return false;
            }
            document_->loadedBytes = candidate;
        }
        else
        {
            // Never over a file changed outside this editor: then Apply saves it.
            ConfigEditorCore::SaveResult result;
            std::wstring error;
            if (!ConfigEditorCore::SaveSafely(saved, result, error))
            {
                setStatus(QStringLiteral("%1 not saved: %2 Apply saves it.").arg(key, QString::fromStdWString(error)), true);
                return false;
            }
            document_->loadedBytes = saved.loadedBytes;
        }
        // VP reads [pattern] from the file when the input starts; nothing to notify.
    }

    // This section is now saved as the file has it; any other unsaved edit stays.
    const DocumentSnapshot savedNow = captureDocumentSnapshot(saved);
    for (auto entry = savedSnapshot_.begin(); entry != savedSnapshot_.end();)
        entry = _stricmp(entry->first.c_str(), sectionText.c_str()) == 0 ? savedSnapshot_.erase(entry) : std::next(entry);
    for (const auto& entry : savedNow)
        if (_stricmp(entry.first.c_str(), sectionText.c_str()) == 0)
            savedSnapshot_[entry.first] = entry.second;
    markDirty();
    return true;
}

namespace
{
    // The tag beside each Patterns page setting, saying when it acts.
    enum class PatternActs { NextStart, LiveResets, LiveSaved };

    QLabel* patternTag(PatternActs acts)
    {
        struct Look { const char* text; const char* colours; };
        static const Look looks[] =
        {
            { "At the next start", "color: #e0b867; background: #19160f; border: 1px solid #5e4c28;" },
            { "Live, resets on restart", "color: #a9bccd; background: #0e1823; border: 1px solid #3a5269;" },
            { "Live, saved on restart", "color: #6cbcf7; background: #0d1d2b; border: 1px solid #2a5677;" },
        };
        const Look& look = looks[static_cast<int>(acts)];
        auto* tag = new QLabel(QString::fromLatin1(look.text));
        tag->setStyleSheet(QString::fromLatin1(look.colours) +
            QStringLiteral(" border-radius: 3px; padding: 0px 6px; font-size: 11px;"));
        tag->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        return tag;
    }

    QWidget* withTag(QWidget* lead, QLabel* tag)
    {
        if (!tag) return lead;
        auto* line = new QWidget;
        auto* lineLayout = new QHBoxLayout(line);
        lineLayout->setContentsMargins(0, 0, 0, 0);
        lineLayout->setSpacing(8);
        lineLayout->addWidget(lead);
        lineLayout->addWidget(tag);
        lineLayout->addStretch();
        return line;
    }

    // The red line under a live setting: a change VP refuses, or one never
    // sent, sets it back and says why there; its next change clears it.
    const char* const kRefusalLine = "patternRefusalLine";
    const char* const kRefusalWhat = "patternRefusalWhat";

    QLabel* refusalLine(QWidget* setting, const QString& what)
    {
        auto* line = new QLabel;
        line->setWordWrap(true);
        line->setStyleSheet(QStringLiteral("color: #ff8d86; font-size: 12px;"));
        line->hide();
        setting->setProperty(kRefusalLine, QVariant::fromValue(static_cast<QObject*>(line)));
        setting->setProperty(kRefusalWhat, what);
        return line;
    }

    QString refusalWhat(const QWidget* setting)
    {
        return setting->property(kRefusalWhat).toString();
    }

    // Empty text clears the line.
    void showRefusal(const QWidget* setting, const QString& text)
    {
        if (auto* line = qobject_cast<QLabel*>(setting->property(kRefusalLine).value<QObject*>()))
        {
            line->setText(text);
            line->setVisible(!text.isEmpty());
        }
    }

    const char* const kNoVpFound = "Config has not found a running VideoProcessor.";

    QString notTaken(const QString& what, const QString& error)
    {
        return error == QLatin1String(kNoVpFound) ?
            QStringLiteral("%1 was not sent: %2").arg(what, error) :
            QStringLiteral("%1 was refused: %2").arg(what, error);
    }

    QWidget* patternField(const QString& labelText, QLabel* tag, QWidget* field, QLabel* refusal,
        const QString& help)
    {
        auto* widget = new QWidget;
        auto* layout = new QVBoxLayout(widget);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(5);
        auto* label = new QLabel(labelText);
        label->setBuddy(field);
        if (field->accessibleName().isEmpty()) field->setAccessibleName(labelText);
        if (!help.isEmpty()) field->setAccessibleDescription(help);
        layout->addWidget(withTag(label, tag));
        layout->addWidget(field);
        if (refusal) layout->addWidget(refusal);
        if (!help.isEmpty()) layout->addWidget(helpLabel(help));
        return widget;
    }

    QWidget* patternCheck(QCheckBox* box, QLabel* tag, QLabel* refusal)
    {
        if (!refusal) return withTag(box, tag);
        auto* widget = new QWidget;
        auto* layout = new QVBoxLayout(widget);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(5);
        layout->addWidget(withTag(box, tag));
        layout->addWidget(refusal);
        return widget;
    }

    // A small group inside a section: its title, with the tag when one covers
    // the whole group, and a rule above it when it follows another group.
    QVBoxLayout* addPatternGroup(QVBoxLayout* section, const QString& title, QLabel* tag, bool ruled,
        QWidget** groupOut = nullptr)
    {
        auto* group = new QWidget;
        auto* groupLayout = new QVBoxLayout(group);
        groupLayout->setContentsMargins(0, 0, 0, 0);
        groupLayout->setSpacing(10);
        if (ruled)
        {
            auto* rule = new QFrame;
            rule->setFixedHeight(1);
            rule->setStyleSheet(QStringLiteral("background: #1c2e40; border: none;"));
            groupLayout->addWidget(rule);
            groupLayout->addSpacing(2);
        }
        auto* heading = new QLabel(title);
        heading->setStyleSheet(QStringLiteral("color: #f0f6fb; font-weight: 650;"));
        groupLayout->addWidget(withTag(heading, tag));
        section->addWidget(group);
        if (groupOut) *groupOut = group;
        return groupLayout;
    }

    // A closed section's header names its live switches that are on, once VP
    // has answered the first read.
    void listSwitchesOn(QToolButton* toggle, const std::vector<QCheckBox*>& switches)
    {
        auto* on = new QLabel(toggle);
        on->setAttribute(Qt::WA_TransparentForMouseEvents);
        on->setStyleSheet(QStringLiteral("color: #41a8f5; font-size: 12px; font-weight: 400; background: transparent;"));
        auto* line = new QHBoxLayout(toggle);
        line->setContentsMargins(0, 0, 10, 0);
        line->addStretch();
        line->addWidget(on);
        const auto refresh = [toggle, on, switches]
        {
            QStringList names;
            for (QCheckBox* box : switches)
                if (box->isChecked()) names.push_back(refusalWhat(box));
            on->setText(QStringLiteral("on: %1").arg(names.join(QStringLiteral(", "))));
            on->setVisible(!toggle->isChecked() && !names.isEmpty());
        };
        QObject::connect(toggle, &QToolButton::toggled, on, refresh);
        for (QCheckBox* box : switches)
            QObject::connect(box, &QCheckBox::toggled, on, refresh);
        refresh();
    }
}

// The pattern generator's page: [pattern] is read when its input starts; charts
// show at once through RunAction "pattern.<command>" while it is the active input.
QWidget* ConfigEditorWindow::createPatternPage()
{
    const QString section = QStringLiteral("pattern");
    auto* content = new QWidget;
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);

    // The answer line: every click on the page is answered here.
    auto* status = helpLabel(QStringLiteral("To show a chart, switch VP's input to VP TPG, then pick a chart below."));
    status->setObjectName(QStringLiteral("config.pattern.status"));
    // Chart commands sent and not yet answered: the "still showing?" question
    // waits for them and drops an answer they overtook.
    const auto chartCommands = std::make_shared<uint64_t>(0);
    const auto chartPending = std::make_shared<int>(0);
    // Sends one command now; its answer shows in the answer line, then goes to done.
    const auto send = [this, status, chartCommands, chartPending](const QString& command,
        const QString& what, std::function<void(bool, const QString&)> done = {})
    {
        if (noTarget_ || testMode_)
        {
            const QString error = QString::fromLatin1(kNoVpFound);
            status->setText(notTaken(what, error));
            if (done) done(false, error);
            return;
        }
        const bool chartCommand = command.startsWith(QStringLiteral("chart "));
        if (chartCommand)
        {
            ++*chartCommands;
            ++*chartPending;
        }
        status->setText(QStringLiteral("Sending %1...").arg(command));
        runTargetAction(QStringLiteral("pattern.") + command,
            [status, command, chartCommand, chartPending, done](bool sent, const QString& error)
        {
            if (chartCommand) --*chartPending;
            status->setText(sent ? QStringLiteral("Sent: %1").arg(command) : error);
            if (done) done(sent, error);
        });
    };

    // Three sections, closed at every open. Signal first: the depth and range
    // of every chart and patch, the timing, two live switches, the HDR10 block.
    const auto sectionBody = []
    {
        auto* body = new QWidget;
        auto* bodyLayout = new QVBoxLayout(body);
        bodyLayout->setContentsMargins(0, 0, 0, 0);
        bodyLayout->setSpacing(10);
        return body;
    };
    QWidget* signalBody = sectionBody();
    auto* signalBodyLayout = static_cast<QVBoxLayout*>(signalBody->layout());
    QToolButton* signalToggle = nullptr;
    layout->addWidget(collapsibleCard(QStringLiteral("Signal"), QString(), signalBody, false, &signalToggle));
    QWidget* patchesBody = sectionBody();
    auto* patchesBodyLayout = static_cast<QVBoxLayout*>(patchesBody->layout());
    QToolButton* patchesToggle = nullptr;
    layout->addWidget(collapsibleCard(QStringLiteral("Patches"), QString(), patchesBody, false, &patchesToggle));
    QComboBox* patchGamut = nullptr;
    {
        QComboBox* mode = bindChoiceField(section, QStringLiteral("mode"),
            { QStringLiteral("r10l_legal_10"), QStringLiteral("r10l_legal_8"), QStringLiteral("bgra8_full_8") },
            { QStringLiteral("RGB 10-bit, limited range"), QStringLiteral("RGB 8-bit, limited range"),
              QStringLiteral("RGB 8-bit, full range") });
        signalBodyLayout->addWidget(patternField(QStringLiteral("Depth and range"),
            patternTag(PatternActs::NextStart), mode, nullptr,
            QStringLiteral("Every chart and every ColourSpace patch. Set ColourSpace to the same depth and range; "
                "a patch at another depth is refused. The charts need a limited-range signal.")));
        // "Same as the display", then the modes Output display profiles allow; a saved
        // pick not listed stays shown, and VP checks the pick again at start.
        QStringList timingValues{ QString::fromLatin1(SourcePluginStartTiming::Display) };
        QStringList timingLabels{ QStringLiteral("Same as the display") };
        for (const QString& outputSection : profileSections(QStringLiteral("output_display")))
        {
            if (value(outputSection, QStringLiteral("mode_policy")).compare(
                    QStringLiteral("advanced"), Qt::CaseInsensitive) != 0)
                continue;
            std::vector<DisplayOutputMode> modes;
            std::string error;
            if (!ParseDisplayOutputModeList(value(outputSection, QStringLiteral("allowed_modes")).toStdString(),
                    modes, error))
                continue;
            for (const DisplayOutputMode& outputMode : modes)
            {
                const QString text = QString::fromStdString(FormatDisplayOutputMode(outputMode));
                if (timingValues.contains(text, Qt::CaseInsensitive)) continue;
                timingValues.push_back(text);
                timingLabels.push_back(QString::fromStdString(FormatDisplayOutputModeLabel(outputMode)));
            }
        }
        QComboBox* timing = bindChoiceField(section, QString::fromLatin1(SourcePluginStartTiming::Key),
            timingValues, timingLabels);
        signalBodyLayout->addWidget(patternField(QStringLiteral("Timing"),
            patternTag(PatternActs::NextStart), timing, nullptr,
            QStringLiteral("The size and frame rate the VP TPG input draws at. Same as the display: the display's "
                "own mode when the input starts. The other choices are the allowed display modes of your Output "
                "display profiles: VP switches the display to the one you pick, and back to the desktop mode when "
                "the input stops. To add a choice, add the mode on the Output display page.")));

        // Never saved and off at every start, so the box shows the generator's
        // state; only the user's click sends.
        auto* raw = new QCheckBox(QStringLiteral("Raw output: no VP processing"));
        raw->setObjectName(QStringLiteral("config.pattern.raw"));
        signalBodyLayout->addWidget(patternCheck(raw, patternTag(PatternActs::LiveResets),
            refusalLine(raw, QStringLiteral("Raw output"))));
        signalBodyLayout->addWidget(helpLabel(QStringLiteral(
            "The generator's codes reach the screen exactly as made: no tone or gamut mapping, no calibration "
            "LUT, no scaling, no overlays. 10-bit and 8-bit limited range only; the frame size must match the "
            "output, otherwise the screen goes black and vp.log says why. Off whenever VP or the VP TPG input "
            "starts.")));
        auto* rawLock = helpLabel(QString());
        rawLock->setObjectName(QStringLiteral("config.pattern.raw.lock"));
        rawLock->hide();
        signalBodyLayout->addWidget(rawLock);

        // Full range cannot go raw: each greys the other. A box already on
        // stays clickable, so it can always be switched off.
        const int fullIndex = mode->findData(QStringLiteral("bgra8_full_8"));
        const auto interlock = [mode, raw, rawLock, fullIndex]
        {
            const bool fullSelected = fullIndex >= 0 && mode->currentIndex() == fullIndex;
            raw->setEnabled(!fullSelected || raw->isChecked());
            if (auto* model = qobject_cast<QStandardItemModel*>(mode->model()))
                if (QStandardItem* full = fullIndex >= 0 ? model->item(fullIndex) : nullptr)
                    full->setEnabled(!raw->isChecked());
            const QString why = raw->isChecked() ?
                QStringLiteral("RGB 8-bit, full range cannot be chosen while raw output is on.") :
                fullSelected ? QStringLiteral("Raw output needs a limited-range signal; RGB 8-bit, full range is chosen.") :
                QString();
            rawLock->setText(why);
            rawLock->setVisible(!why.isEmpty());
        };
        interlock();
        connect(mode, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [interlock](int) { interlock(); });

        // Refused or unsent, the box goes back and its red line says why.
        const auto rawClicks = std::make_shared<uint64_t>(0);
        connect(raw, &QCheckBox::clicked, this, [this, raw, status, interlock, rawClicks](bool on)
        {
            ++*rawClicks;
            const QString command = on ? QStringLiteral("raw on") : QStringLiteral("raw off");
            const QString what = refusalWhat(raw) + (on ? QStringLiteral(" on") : QStringLiteral(" off"));
            showRefusal(raw, QString());
            if (noTarget_ || testMode_)
            {
                raw->setChecked(!on);
                interlock();
                const QString unsent = notTaken(what, QString::fromLatin1(kNoVpFound));
                status->setText(unsent);
                showRefusal(raw, unsent);
                return;
            }
            interlock();
            status->setText(QStringLiteral("Sending %1...").arg(command));
            runTargetAction(QStringLiteral("pattern.") + command,
                [raw, status, interlock, command, what, on](bool sent, const QString& error)
            {
                status->setText(sent ? QStringLiteral("Sent: %1").arg(command) : error);
                if (!sent && raw->isChecked() == on)
                {
                    raw->setChecked(!on);
                    interlock();
                    showRefusal(raw, notTaken(what, error));
                }
            });
        });

        // The read: moves the box, never sends. An answer overtaken by a click
        // is dropped; another input or an older generator leaves the box alone.
        const auto rawAsking = std::make_shared<bool>(false);
        readPatternRawOutput_ = [this, raw, interlock, rawAsking, rawClicks]
        {
            if (*rawAsking || noTarget_ || testMode_) return;
            *rawAsking = true;
            const uint64_t askedAfter = *rawClicks;
            runTargetAction(QStringLiteral("pattern.") + QString::fromUtf8(PatgenRawOutput::StateCommand),
                [raw, interlock, rawAsking, rawClicks, askedAfter](bool sent, const QString& error)
            {
                *rawAsking = false;
                if (*rawClicks != askedAfter) return;
                if (sent) raw->setChecked(true);
                else if (error == QString::fromUtf8(PatgenRawOutput::Off)) raw->setChecked(false);
                else return;
                interlock();
            });
        };

        // The other live boxes, by the raw box's rules without its interlock;
        // Low latency's state is VP's own.
        const auto liveSwitch = [this, status](QVBoxLayout* bodyLayout, QCheckBox* box,
            const QString& what, const QString& help, const QString& verb,
            const char* stateCommand, const char* offText) -> std::function<void()>
        {
            bodyLayout->addWidget(patternCheck(box, patternTag(PatternActs::LiveResets), refusalLine(box, what)));
            bodyLayout->addWidget(helpLabel(help));
            const auto clicks = std::make_shared<uint64_t>(0);
            connect(box, &QCheckBox::clicked, this, [this, box, status, verb, what, clicks](bool on)
            {
                ++*clicks;
                const QString command = verb + (on ? QStringLiteral(" on") : QStringLiteral(" off"));
                const QString clicked = what + (on ? QStringLiteral(" on") : QStringLiteral(" off"));
                showRefusal(box, QString());
                if (noTarget_ || testMode_)
                {
                    box->setChecked(!on);
                    const QString unsent = notTaken(clicked, QString::fromLatin1(kNoVpFound));
                    status->setText(unsent);
                    showRefusal(box, unsent);
                    return;
                }
                status->setText(QStringLiteral("Sending %1...").arg(command));
                runTargetAction(QStringLiteral("pattern.") + command,
                    [box, status, command, clicked, on](bool sent, const QString& error)
                {
                    status->setText(sent ? QStringLiteral("Sent: %1").arg(command) : error);
                    if (!sent && box->isChecked() == on)
                    {
                        box->setChecked(!on);
                        showRefusal(box, notTaken(clicked, error));
                    }
                });
            });
            const auto asking = std::make_shared<bool>(false);
            return [this, box, asking, clicks, stateCommand, offText]
            {
                if (*asking || noTarget_ || testMode_) return;
                *asking = true;
                const uint64_t askedAfter = *clicks;
                runTargetAction(QStringLiteral("pattern.") + QString::fromUtf8(stateCommand),
                    [box, asking, clicks, askedAfter, offText](bool sent, const QString& error)
                {
                    *asking = false;
                    if (*clicks != askedAfter) return;
                    if (sent) box->setChecked(true);
                    else if (error == QString::fromUtf8(offText)) box->setChecked(false);
                });
            };
        };
        auto* lowLatency = new QCheckBox(QStringLiteral("Low latency"));
        lowLatency->setObjectName(QStringLiteral("config.pattern.low_latency"));
        const auto readLowLatency = liveSwitch(signalBodyLayout, lowLatency, QStringLiteral("Low latency"),
            QStringLiteral("On: VP holds no frames back for the VP TPG input: one frame queued, one present waiting "
                "for the screen, no frame blending and no HDR peak smoothing, so each patch reaches the screen "
                "sooner. Switching it on or off restarts the renderer, a pause of up to a few seconds. It stays on "
                "while the VP TPG input stays the input, through a restart of that input too, and goes off by "
                "itself whenever VP starts or another input is chosen. "
                "Your own queue and renderer settings are never changed and come back as they were."),
            QStringLiteral("low_latency"),
            PatgenLowLatency::StateCommand, PatgenLowLatency::Off);
        listSwitchesOn(signalToggle, { raw, lowLatency });

        // What VP is told the patches are; their HDR10 block is Signal's.
        QVBoxLayout* allPatches = addPatternGroup(patchesBodyLayout, QStringLiteral("All patches"), nullptr, false);
        patchGamut = bindChoiceField(section, QStringLiteral("gamut"),
            { QStringLiteral("bt709"), QStringLiteral("bt2020"), QStringLiteral("p3_bt2020"),
                QStringLiteral("bt2020_pq"), QStringLiteral("p3_bt2020_pq") },
            { QStringLiteral("BT.709"), QStringLiteral("BT.2020"), QStringLiteral("BT.2020, P3 mastering"),
                QStringLiteral("BT.2020, PQ"), QStringLiteral("BT.2020 PQ, P3 mastering") });
        allPatches->addWidget(patternField(QStringLiteral("Gamut"), patternTag(PatternActs::NextStart), patchGamut,
            nullptr,
            QStringLiteral("What VP is told ColourSpace's patches are; never the charts, which follow the Chart signal. "
                "ColourSpace's numbers are always sent unchanged. P3 mastering: declared as P3 inside BT.2020. "
                "PQ: the HDR10 block decides the block.")));

        // Where ColourSpace is, its log, and its patches 1:1 (on at every VP start).
        QVBoxLayout* colourSpace = addPatternGroup(patchesBodyLayout, QStringLiteral("ColourSpace"), nullptr, true);
        QLineEdit* host = bindTextField(section, QStringLiteral("cs_host"));
        host->setPlaceholderText(QStringLiteral("found on the network"));
        host->setMaximumWidth(220);
        colourSpace->addWidget(patternField(QStringLiteral("ColourSpace address"), patternTag(PatternActs::NextStart),
            host, nullptr,
            QStringLiteral("Empty: the pattern generator connects to the ColourSpace that announces itself on the network.")));
        QLineEdit* port = bindTextField(section, QStringLiteral("cs_port"));
        port->setPlaceholderText(QStringLiteral("20002"));
        port->setMaximumWidth(108);
        colourSpace->addWidget(patternField(QStringLiteral("Port"), patternTag(PatternActs::NextStart), port, nullptr,
            QStringLiteral("Default: 20002.")));
        colourSpace->addWidget(patternCheck(bindCheckField(QStringLiteral("Log every ColourSpace message"), section,
            QStringLiteral("log_messages")), patternTag(PatternActs::NextStart), nullptr));
        auto* oneToOne = new QCheckBox(QStringLiteral("Show ColourSpace's patches 1:1: no resize, no crop"));
        oneToOne->setObjectName(QStringLiteral("config.pattern.one_to_one"));
        const auto readOneToOne = liveSwitch(colourSpace, oneToOne, QStringLiteral("1:1"),
            QStringLiteral("On: each patch reaches the output pixel for pixel, the Screen and Zoom profiles set aside, "
                "so no resampling touches its codes. Off: the patches go through the Screen and Zoom profiles as "
                "configured, the path a film takes. On whenever VP starts."),
            QStringLiteral("one_to_one"),
            PatgenRawOutput::OneToOneStateCommand, PatgenRawOutput::OneToOneOff);

        std::vector<QCheckBox*> patchesSwitches{ oneToOne };
        listSwitchesOn(patchesToggle, patchesSwitches);
        const std::function<void()> readRaw = readPatternRawOutput_;
        readPatternRawOutput_ = [readRaw, readOneToOne, readLowLatency]
        {
            readRaw();
            readOneToOne();
            readLowLatency();
        };
    }

    // Chart settings are sent at once, saved on VP's answer without Apply, and shown
    // only with a chart that uses them; an empty field sends its placeholder.
    const auto entered = [](const QLineEdit* field)
    {
        const QString text = field->text().trimmed();
        return text.isEmpty() ? field->placeholderText() : text;
    };
    // A live typed field, saved when its edit is finished, not per keystroke;
    // only a failed save lights Apply.
    const auto liveTextField = [this, section](const QString& key, const QString& fallback)
    {
        auto* field = new QLineEdit(value(section, key));
        field->setObjectName(controlName(section, key));
        field->setAccessibleName(accessibleSettingName(key));
        field->setPlaceholderText(fallback);
        field->setMaximumWidth(108);
        return field;
    };
    // A typed field's text, as sent, into the editor and saved; true when saved.
    const auto storeLive = [this, section](const QString& key, const QString& text)
    {
        if (!document_) return false;
        const std::string sectionText = section.toStdString();
        const std::string keyText = key.toStdString();
        if (text.isEmpty()) document_->RemoveKnown(sectionText, keyText.c_str());
        else if (!document_->SetKnown(sectionText, keyText.c_str(), text.toLocal8Bit().constData()))
        {
            document_->AddSection(sectionText);
            document_->SetKnown(sectionText, keyText.c_str(), text.toLocal8Bit().constData());
        }
        if (saveLiveSetting(section, key)) return true;
        markDirty();
        return false;
    };
    // A bound control set back: its key goes back to what the file holds, so
    // a key the file never had lights no Apply.
    const auto restoreSaved = [this, section](const QString& key)
    {
        if (!document_) return;
        const std::string sectionText = section.toStdString();
        const std::string keyText = key.toStdString();
        ConfigEditorCore::ConfigDocument saved;
        saved.LoadBytes(document_->path, document_->loadedBytes);
        size_t line = 0, start = 0, end = 0;
        if (!saved.Find(sectionText, keyText, line, start, end))
            document_->RemoveKnown(sectionText, keyText.c_str());
        else
        {
            const std::string kept = saved.Get(sectionText.c_str(), keyText.c_str());
            if (!document_->SetKnown(sectionText, keyText.c_str(), kept))
            {
                document_->AddSection(sectionText);
                document_->SetKnown(sectionText, keyText.c_str(), kept);
            }
        }
        markDirty();
    };
    // Sent first, saved on VP's answer, else set back by goBack without sending;
    // only a control's newest change acts on its answer.
    const auto reverting = std::make_shared<bool>(false);
    const auto sendLive = [send, status, reverting, page = QPointer<QWidget>(content)](
        const std::shared_ptr<uint64_t>& changes, QWidget* setting, const QString& command, const QString& what,
        std::function<bool()> save, std::function<void()> goBack)
    {
        const uint64_t change = ++*changes;
        showRefusal(setting, QString());
        send(command, what, [status, setting, what, save, goBack, reverting, page, changes, change](bool sent,
            const QString& error)
        {
            if (!page || *changes != change) return;
            if (PatgenLiveSave::Saved(sent, error.toStdString()))
            {
                if (save() && !sent) status->setText(QStringLiteral("Saved; used when VP TPG starts."));
                return;
            }
            *reverting = true;
            goBack();
            *reverting = false;
            showRefusal(setting, notTaken(what, error));
        });
    };
    const auto newPanel = [content]
    {
        auto* panel = new QWidget(content);
        auto* panelLayout = new QVBoxLayout(panel);
        panelLayout->setContentsMargins(0, 0, 0, 0);
        panelLayout->setSpacing(10);
        panel->hide();
        return panel;
    };
    // Set back, a typed field shows the editor's value again: it is written
    // there only once saved.
    const auto typedField = [this, sendLive, section, entered, liveTextField, storeLive](const QString& key, const QString& fallback)
    {
        QLineEdit* field = liveTextField(key, fallback);
        const auto changes = std::make_shared<uint64_t>(0);
        connect(field, &QLineEdit::editingFinished, this, [this, sendLive, section, field, key, entered, storeLive, changes]
        {
            const QString text = field->text().trimmed();
            sendLive(changes, field, QStringLiteral("%1 %2").arg(key, entered(field)), refusalWhat(field),
                [storeLive, key, text] { return storeLive(key, text); },
                [this, section, field, key, text]
                {
                    if (field->text().trimmed() == text) field->setText(value(section, key));
                });
        });
        return field;
    };
    // A bound drop-down or tick box: bound as any other, then saved once VP
    // has answered; set back, it shows the value last kept.
    const auto saveLive = [this, section](const QString& key)
    {
        return saveLiveSetting(section, key);
    };
    const auto choiceField = [this, sendLive, section, saveLive, reverting, restoreSaved](const QString& key,
        const QStringList& values, const QStringList& labels)
    {
        QComboBox* combo = bindChoiceField(section, key, values, labels);
        const auto kept = std::make_shared<QString>(combo->currentData().toString());
        const auto changes = std::make_shared<uint64_t>(0);
        connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [sendLive, combo, key, saveLive, reverting, restoreSaved, kept, changes](int)
        {
            if (*reverting) return;
            const QString chosen = combo->currentData().toString();
            sendLive(changes, combo, QStringLiteral("%1 %2").arg(key, chosen), refusalWhat(combo),
                [saveLive, key, kept, chosen]
                {
                    *kept = chosen;
                    return saveLive(key);
                },
                [combo, key, kept, restoreSaved]
                {
                    combo->setCurrentIndex(combo->findData(*kept));
                    restoreSaved(key);
                });
        });
        return combo;
    };
    // A bound tick box, sent as "<key> on" or "<key> off".
    const auto checkField = [this, sendLive, saveLive, reverting, restoreSaved](QCheckBox* box, const QString& key)
    {
        const auto kept = std::make_shared<bool>(box->isChecked());
        const auto changes = std::make_shared<uint64_t>(0);
        connect(box, &QCheckBox::toggled, this, [sendLive, box, key, saveLive, reverting, restoreSaved, kept, changes](bool on)
        {
            if (*reverting) return;
            sendLive(changes, box, key + (on ? QStringLiteral(" on") : QStringLiteral(" off")),
                refusalWhat(box) + (on ? QStringLiteral(" on") : QStringLiteral(" off")),
                [saveLive, key, kept, on]
                {
                    *kept = on;
                    return saveLive(key);
                },
                [box, key, kept, restoreSaved]
                {
                    box->setChecked(*kept);
                    restoreSaved(key);
                });
        });
    };
    // Side by side at their own widths, whatever the window's: a cell never
    // grows, even holding a line edit, which expands by default.
    const auto row = [](std::initializer_list<QWidget*> widgets)
    {
        auto* line = new QWidget;
        auto* lineLayout = new QHBoxLayout(line);
        lineLayout->setContentsMargins(0, 0, 0, 0);
        lineLayout->setSpacing(16);
        for (QWidget* widget : widgets)
        {
            widget->setSizePolicy(QSizePolicy::Maximum, widget->sizePolicy().verticalPolicy());
            lineLayout->addWidget(widget, 0, Qt::AlignTop);
        }
        lineLayout->addStretch();
        return line;
    };

    // No SDR gamma field: VP sends the generator its SDR decode gamma (PatgenSdrGamma.h).

    // The HDR10 block's primaries are the Chart signal's. Shown only while the
    // Chart signal or the patches' Gamut is PQ; its luminances only while it is on.
    QWidget* hdr10Group = nullptr;
    QVBoxLayout* hdr10Layout = addPatternGroup(signalBodyLayout, QStringLiteral("HDR10 block"),
        patternTag(PatternActs::LiveSaved), false, &hdr10Group);
    hdr10Layout->addWidget(helpLabel(QStringLiteral("Every PQ chart and every PQ ColourSpace patch.")));
    QLineEdit* masteringPeak = nullptr;
    {
        QCheckBox* block = bindCheckField(QStringLiteral("Send the HDR10 block"), section, QStringLiteral("hdr10"), true);
        // "none" reads as off.
        if (value(section, QStringLiteral("hdr10")).trimmed().compare(QStringLiteral("none"), Qt::CaseInsensitive) == 0)
        {
            const QSignalBlocker quiet(block);
            block->setChecked(false);
        }
        checkField(block, QStringLiteral("hdr10"));
        hdr10Layout->addWidget(patternCheck(block, nullptr, refusalLine(block, QStringLiteral("Send the HDR10 block"))));
        hdr10Layout->addWidget(helpLabel(QStringLiteral(
            "Carried by the PQ charts, in the Chart signal's primaries: P3 for P3 in BT.2020 PQ, else BT.2020. "
            "Also by ColourSpace's PQ patches, in their Gamut's primaries.")));
        auto* luminances = new QWidget;
        auto* luminancesLayout = new QVBoxLayout(luminances);
        luminancesLayout->setContentsMargins(0, 0, 0, 0);
        luminancesLayout->setSpacing(10);
        masteringPeak = typedField(QStringLiteral("hdr10_peak"), QStringLiteral("1000"));
        QLineEdit* masteringMin = typedField(QStringLiteral("hdr10_min"), QStringLiteral("0.0001"));
        luminancesLayout->addWidget(row({
            patternField(QStringLiteral("Minimum mastering luminance, cd/m2"), nullptr, masteringMin,
                refusalLine(masteringMin, QStringLiteral("Minimum mastering luminance")), QStringLiteral("Default: 0.0001.")),
            patternField(QStringLiteral("Peak mastering luminance, cd/m2"), nullptr, masteringPeak,
                refusalLine(masteringPeak, QStringLiteral("Peak mastering luminance")), QStringLiteral("Default: 1000.")) }));
        QLineEdit* maxCll = typedField(QStringLiteral("hdr10_maxcll"), QStringLiteral("none"));
        QLineEdit* maxFall = typedField(QStringLiteral("hdr10_maxfall"), QStringLiteral("none"));
        luminancesLayout->addWidget(row({
            patternField(QStringLiteral("MaxFALL, cd/m2"), nullptr, maxFall, refusalLine(maxFall, QStringLiteral("MaxFALL")),
                QStringLiteral("Default: none, not sent.")),
            patternField(QStringLiteral("MaxCLL, cd/m2"), nullptr, maxCll, refusalLine(maxCll, QStringLiteral("MaxCLL")),
                QStringLiteral("Default: none, not sent.")) }));
        hdr10Layout->addWidget(luminances);
        luminances->setVisible(block->isChecked());
        connect(block, &QCheckBox::toggled, luminances, &QWidget::setVisible);
    }

    // The nits range of the PQ nits chart and the DTM chart's strip. Range
    // sets From and To, and names the entry they hold, else Custom.
    QWidget* nitsPanel = newPanel();
    {
        QLineEdit* from = liveTextField(QStringLiteral("nits_from"), QStringLiteral("0"));
        QLineEdit* to = liveTextField(QStringLiteral("nits_to"), QStringLiteral("75"));

        // Empty, its two entries greyed, while VP names no active Rendering profile.
        const auto displayPeak = [this]
        {
            return QString::fromLocal8Bit(PatternDisplayPeak::TargetNits(savedSnapshot_,
                patternRenderingProfile_.toLocal8Bit().toStdString(),
                RenderingBuiltInDefault(QStringLiteral("sdr_target_nits")).toStdString()).c_str());
        };
        enum RangeEntry { kUpToPeak, kAbovePeak, kNearBlackHalf, kNearBlackOne, kNearBlackTwo, kCustom, kRangeEntries };
        // The From and To an entry sets; both empty while it is not known.
        const auto entryRange = [displayPeak, masteringPeak, entered](int entry)
        {
            const QString peak = (entry == kUpToPeak || entry == kAbovePeak) ? displayPeak() : QString();
            switch (entry)
            {
            case kUpToPeak: return peak.isEmpty() ? QStringList() : QStringList{ QStringLiteral("0"), peak };
            case kAbovePeak: return peak.isEmpty() ? QStringList() : QStringList{ peak, entered(masteringPeak) };
            case kNearBlackHalf: return QStringList{ QStringLiteral("0"), QStringLiteral("0.5") };
            case kNearBlackOne: return QStringList{ QStringLiteral("0"), QStringLiteral("1") };
            case kNearBlackTwo: return QStringList{ QStringLiteral("0"), QStringLiteral("2") };
            default: return QStringList();
            }
        };
        auto* range = new QComboBox;
        range->setObjectName(QStringLiteral("config.pattern.nits.range"));
        range->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        range->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        for (int entry = 0; entry < kRangeEntries; ++entry)
            range->addItem(QString());
        // Names the entry whose numbers From and To hold, else Custom.
        const auto matchRange = [range, from, to, entered, entryRange]
        {
            bool lowOk = false, highOk = false;
            const double low = entered(from).toDouble(&lowOk);
            const double high = entered(to).toDouble(&highOk);
            int match = kCustom;
            for (int entry = 0; lowOk && highOk && entry < kCustom && match == kCustom; ++entry)
            {
                const QStringList numbers = entryRange(entry);
                if (numbers.size() == 2 && std::abs(numbers[0].toDouble() - low) < 1e-6 &&
                    std::abs(numbers[1].toDouble() - high) < 1e-6)
                    match = entry;
            }
            if (range->currentIndex() != match) range->setCurrentIndex(match);
        };
        // From and To go as one command; set back, both show the editor's
        // values again and Range names their entry.
        const auto sendRange = [this, section, sendLive, from, to, entered, storeLive, matchRange,
            changes = std::make_shared<uint64_t>(0)]
        {
            const QString low = from->text().trimmed();
            const QString high = to->text().trimmed();
            sendLive(changes, from, QStringLiteral("nits_range %1 %2").arg(entered(from), entered(to)), refusalWhat(from),
                [storeLive, low, high]
                {
                    const bool lowSaved = storeLive(QStringLiteral("nits_from"), low);
                    return storeLive(QStringLiteral("nits_to"), high) && lowSaved;
                },
                [this, section, from, to, low, high, matchRange]
                {
                    if (from->text().trimmed() != low || to->text().trimmed() != high) return;
                    from->setText(value(section, QStringLiteral("nits_from")));
                    to->setText(value(section, QStringLiteral("nits_to")));
                    matchRange();
                });
        };
        connect(from, &QLineEdit::editingFinished, this, sendRange);
        connect(to, &QLineEdit::editingFinished, this, sendRange);
        // Entry labels carry their numbers, so they follow the display peak and
        // the peak mastering luminance.
        const auto labelRange = [range, entryRange]
        {
            auto* model = qobject_cast<QStandardItemModel*>(range->model());
            for (int entry = 0; entry < kRangeEntries; ++entry)
            {
                const QStringList numbers = entryRange(entry);
                const QString shown = numbers.size() == 2 ?
                    QStringLiteral(" (%1 - %2)").arg(numbers[0], numbers[1]) : QStringLiteral(" (not known)");
                QString text;
                switch (entry)
                {
                case kUpToPeak: text = QStringLiteral("Up to display peak") + shown; break;
                case kAbovePeak: text = QStringLiteral("Above display peak") + shown; break;
                case kCustom: text = QStringLiteral("Custom"); break;
                default: text = QStringLiteral("Near black") + shown; break;
                }
                if (range->itemText(entry) != text) range->setItemText(entry, text);
                if (model && model->item(entry) && entry != kCustom)
                    model->item(entry)->setEnabled(numbers.size() == 2);
            }
        };
        connect(range, qOverload<int>(&QComboBox::activated), this, [from, to, sendRange, entryRange](int entry)
        {
            const QStringList numbers = entryRange(entry);
            if (numbers.size() != 2) return;
            from->setText(numbers[0]);
            to->setText(numbers[1]);
            sendRange();
        });
        const auto typedCustom = [range] { range->setCurrentIndex(kCustom); };
        connect(from, &QLineEdit::textEdited, this, typedCustom);
        connect(to, &QLineEdit::textEdited, this, typedCustom);
        connect(from, &QLineEdit::editingFinished, this, matchRange);
        connect(to, &QLineEdit::editingFinished, this, matchRange);
        connect(masteringPeak, &QLineEdit::editingFinished, this, [labelRange, matchRange]
        {
            labelRange();
            matchRange();
        });

        // From and To go to VP as one command, so one red line, under From.
        nitsPanel->layout()->addWidget(row({ patternField(QStringLiteral("Range"),
            patternTag(PatternActs::LiveSaved), range, nullptr, QString()) }));
        nitsPanel->layout()->addWidget(row({
            patternField(QStringLiteral("From, cd/m2"), patternTag(PatternActs::LiveSaved), from,
                refusalLine(from, QStringLiteral("From and To")), QStringLiteral("Default: 0.")),
            patternField(QStringLiteral("To, cd/m2"), patternTag(PatternActs::LiveSaved), to, nullptr,
                QStringLiteral("Default: 75.")) }));
        auto* peakStatus = helpLabel(QString());
        peakStatus->setObjectName(QStringLiteral("config.pattern.nits.display_peak"));
        // Every status poll: the labels follow the display peak; the match is
        // left alone while From or To is being typed in.
        refreshPatternDisplayPeak_ = [this, displayPeak, labelRange, matchRange,
            guardedRange = QPointer<QComboBox>(range), guardedFrom = QPointer<QLineEdit>(from),
            guardedTo = QPointer<QLineEdit>(to), guardedStatus = QPointer<QLabel>(peakStatus)]
        {
            if (!guardedRange || !guardedFrom || !guardedTo || !guardedStatus) return;
            labelRange();
            if (!guardedFrom->hasFocus() && !guardedTo->hasFocus()) matchRange();
            const QString peak = displayPeak();
            const QString text = peak.isEmpty() ?
                QStringLiteral("Display peak: not known until VP reports its active Rendering profile.") :
                QStringLiteral("Display peak: %1 cd/m2, the target nits of VP's active Rendering profile [%2], as saved.")
                    .arg(peak, patternRenderingProfile_);
            if (guardedStatus->text() != text) guardedStatus->setText(text);
        };
        nitsPanel->layout()->addWidget(peakStatus);
        nitsPanel->layout()->addWidget(helpLabel(QStringLiteral(
            "24 bars an equal number of PQ codes apart, each labelled with its cd/m2 and code. "
            "Up to display peak runs from 0 to VP's target nits; above display peak, from them "
            "to the peak mastering luminance.")));
        refreshPatternDisplayPeak_();
    }

    // The SDR nits chart's range, in % of the video range.
    QWidget* sdrRangePanel = newPanel();
    {
        QLineEdit* from = liveTextField(QStringLiteral("sdr_from"), QStringLiteral("0"));
        QLineEdit* to = liveTextField(QStringLiteral("sdr_to"), QStringLiteral("100"));
        const auto sendRange = [this, section, sendLive, from, to, entered, storeLive,
            changes = std::make_shared<uint64_t>(0)]
        {
            // Above 109.5 is set to 109.5, never refused.
            for (QLineEdit* field : { from, to })
            {
                bool number = false;
                if (field->text().trimmed().toDouble(&number) > 109.5 && number)
                    field->setText(QStringLiteral("109.5"));
            }
            const QString low = from->text().trimmed();
            const QString high = to->text().trimmed();
            sendLive(changes, from, QStringLiteral("sdr_range %1 %2").arg(entered(from), entered(to)), refusalWhat(from),
                [storeLive, low, high]
                {
                    const bool lowSaved = storeLive(QStringLiteral("sdr_from"), low);
                    return storeLive(QStringLiteral("sdr_to"), high) && lowSaved;
                },
                [this, section, from, to, low, high]
                {
                    if (from->text().trimmed() != low || to->text().trimmed() != high) return;
                    from->setText(value(section, QStringLiteral("sdr_from")));
                    to->setText(value(section, QStringLiteral("sdr_to")));
                });
        };
        connect(from, &QLineEdit::editingFinished, this, sendRange);
        connect(to, &QLineEdit::editingFinished, this, sendRange);
        sdrRangePanel->layout()->addWidget(row({
            patternField(QStringLiteral("From, %"), patternTag(PatternActs::LiveSaved), from,
                refusalLine(from, QStringLiteral("From and To")), QStringLiteral("Default: 0. At most 109.5.")),
            patternField(QStringLiteral("To, %"), patternTag(PatternActs::LiveSaved), to, nullptr,
                QStringLiteral("Default: 100. At most 109.5.")) }));
        sdrRangePanel->layout()->addWidget(helpLabel(QStringLiteral(
            "A number above 109.5 is set to 109.5. A tick marks where 100 % falls.")));
    }

    // The nits charts' colour rows; their primaries are the Chart signal's.
    QWidget* coloursPanel = newPanel();
    {
        QComboBox* saturation = choiceField(QStringLiteral("saturation"),
            { QStringLiteral("100"), QStringLiteral("75"), QStringLiteral("50"), QStringLiteral("25") },
            { QStringLiteral("100 %"), QStringLiteral("75 %"), QStringLiteral("50 %"), QStringLiteral("25 %") });
        coloursPanel->layout()->addWidget(patternField(QStringLiteral("Saturation"), patternTag(PatternActs::LiveSaved),
            saturation, refusalLine(saturation, QStringLiteral("Saturation")),
            QStringLiteral("Every colour row; the other channels carry the rest of the bar's light. "
                "The rows are in the Chart signal's primaries.")));
    }

    // The PQ grey ramp's top.
    QWidget* rampPanel = newPanel();
    {
        QLineEdit* rampPeak = typedField(QStringLiteral("ramp_peak"), QStringLiteral("1000"));
        rampPanel->layout()->addWidget(patternField(QStringLiteral("Ramp peak, cd/m2"),
            patternTag(PatternActs::LiveSaved), rampPeak, refusalLine(rampPeak, QStringLiteral("Ramp peak")),
            QStringLiteral("Default: 1000.")));
    }

    // The DTM chart's bright patch. The sentence that would stretch the patch
    // size column sits under the row.
    QWidget* dtmPanel = newPanel();
    {
        QComboBox* patchSize = choiceField(QStringLiteral("dtm_size"),
            { QStringLiteral("cycle"), QStringLiteral("1"), QStringLiteral("10"), QStringLiteral("25"), QStringLiteral("50") },
            { QStringLiteral("Cycle 1, 10, 25, 50 %"), QStringLiteral("1 %"), QStringLiteral("10 %"),
              QStringLiteral("25 %"), QStringLiteral("50 %") });
        patchSize->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        patchSize->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        QLineEdit* hold = typedField(QStringLiteral("dtm_hold"), QStringLiteral("5"));
        dtmPanel->layout()->addWidget(row({
            patternField(QStringLiteral("Hold each size, s"), patternTag(PatternActs::LiveSaved), hold,
                refusalLine(hold, QStringLiteral("Hold each size")), QStringLiteral("1 to 60. Default: 5.")),
            patternField(QStringLiteral("Patch size"), patternTag(PatternActs::LiveSaved), patchSize,
                refusalLine(patchSize, QStringLiteral("Patch size")), QString()) }));
        dtmPanel->layout()->addWidget(helpLabel(
            QStringLiteral("The patch is drawn at MaxCLL, or the peak mastering luminance without one.")));
    }

    // The focus chart's lines: width and colour.
    QWidget* focusPanel = newPanel();
    {
        QComboBox* width = choiceField(QStringLiteral("focus_width"),
            { QStringLiteral("1"), QStringLiteral("2"), QStringLiteral("3"), QStringLiteral("4") },
            { QStringLiteral("1 px"), QStringLiteral("2 px"), QStringLiteral("3 px"), QStringLiteral("4 px") });
        // Unset: the default, 2 px.
        if (value(section, QStringLiteral("focus_width")).trimmed().isEmpty())
        {
            const QSignalBlocker quiet(width);
            width->setCurrentIndex(width->findData(QStringLiteral("2")));
        }
        QComboBox* colour = choiceField(QStringLiteral("focus_colour"),
            { QStringLiteral("white"), QStringLiteral("red"), QStringLiteral("green"), QStringLiteral("blue") },
            { QStringLiteral("White"), QStringLiteral("Red"), QStringLiteral("Green"), QStringLiteral("Blue") });
        for (QComboBox* combo : { width, colour })
        {
            combo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
            combo->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        }
        focusPanel->layout()->addWidget(row({
            patternField(QStringLiteral("Line width"), patternTag(PatternActs::LiveSaved), width,
                refusalLine(width, QStringLiteral("Line width")), QStringLiteral("Default: 2 px.")),
            patternField(QStringLiteral("Colour"), patternTag(PatternActs::LiveSaved), colour,
                refusalLine(colour, QStringLiteral("Colour")), QStringLiteral("Default: White.")) }));
    }

    // The saturation chart: its full colour's level, % of white's light, and
    // its PQ white, VP's target white unless one is typed.
    QWidget* saturationPanel = newPanel();
    {
        QComboBox* level = choiceField(QStringLiteral("sat_level"),
            { QStringLiteral("100"), QStringLiteral("75"), QStringLiteral("50"), QStringLiteral("25") },
            { QStringLiteral("100 %"), QStringLiteral("75 %"), QStringLiteral("50 %"), QStringLiteral("25 %") });
        level->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        level->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        QLineEdit* white = typedField(QStringLiteral("sat_peak"), QStringLiteral("none"));
        saturationPanel->layout()->addWidget(row({
            patternField(QStringLiteral("Full colour at"), patternTag(PatternActs::LiveSaved), level,
                refusalLine(level, QStringLiteral("Full colour at")), QStringLiteral("Of white's light. Default: 100 %.")),
            patternField(QStringLiteral("PQ white, cd/m2"), patternTag(PatternActs::LiveSaved), white,
                refusalLine(white, QStringLiteral("PQ white")), QStringLiteral("Default: none, VP's target white.")) }));
        saturationPanel->layout()->addWidget(helpLabel(QStringLiteral(
            "Each row steps from grey to the Chart signal's full colour at one brightness. "
            "The % labels follow \"Code and % under each bar\" in Clipping.")));
    }

    // Which chart uses which settings, in the order they show.
    struct PanelUse { QWidget* panel; QStringList charts; };
    const std::vector<PanelUse> panels =
    {
        { nitsPanel, { QStringLiteral("nits_pq"), QStringLiteral("dtm_response") } },
        { sdrRangePanel, { QStringLiteral("nits_sdr") } },
        { coloursPanel, { QStringLiteral("nits_pq"), QStringLiteral("nits_sdr") } },
        { rampPanel, { QStringLiteral("grey_ramp_pq") } },
        { dtmPanel, { QStringLiteral("dtm_response") } },
        { focusPanel, { QStringLiteral("focus") } },
        { saturationPanel, { QStringLiteral("sat_sweep") } },
    };
    const auto showSettings = [panels](const QString& chart, QVBoxLayout* settings)
    {
        for (const PanelUse& use : panels)
        {
            if (use.charts.contains(chart))
            {
                if (settings) settings->addWidget(use.panel);
                use.panel->show();
            }
            else
                use.panel->hide();
        }
    };

    // The groups below list only the charts drawn for the Chart signal.
    std::vector<QString> signalValues, signalLabels;
    {
        size_t count = 0;
        const PatternChartSignal::Signal* table = PatternChartSignal::Signals(count);
        for (size_t index = 0; index < count; ++index)
        {
            signalValues.push_back(QString::fromUtf8(table[index].value));
            signalLabels.push_back(QString::fromUtf8(table[index].label));
        }
    }
    QComboBox* chartSignal = choiceField(QStringLiteral("chart_signal"),
        QStringList(signalValues.begin(), signalValues.end()), QStringList(signalLabels.begin(), signalLabels.end()));
    // Shown while the page's chart is not drawn for the Chart signal.
    QLabel* refusedNote = helpLabel(QString());
    refusedNote->setObjectName(QStringLiteral("config.pattern.chart.refused"));
    refusedNote->hide();
    QWidget* chartsBody = sectionBody();
    auto* chartsLayout = static_cast<QVBoxLayout*>(chartsBody->layout());
    chartsLayout->addWidget(status);
    chartsLayout->addWidget(helpLabel(QStringLiteral(
        "Charts are drawn at VP's output resolution. A ColourSpace patch replaces the chart on screen.")));
    chartsLayout->addWidget(patternField(QStringLiteral("Chart signal"), patternTag(PatternActs::LiveSaved),
        chartSignal, refusalLine(chartSignal, QStringLiteral("Chart signal")),
        QStringLiteral("What every chart is drawn in and declares to VP; ColourSpace's patches keep their own Gamut. "
            "Only the charts drawn for this signal are listed.")));
    chartsLayout->addWidget(refusedNote);
    // Shown while the Chart signal or the patches' Gamut is PQ.
    const auto showHdr10 = [hdr10Group, patchGamut](const QString& signal)
    {
        hdr10Group->setVisible(PatternChartSignal::Hdr10CardShown(signal.toStdString(),
            patchGamut->currentData().toString().toStdString()));
    };
    showHdr10(chartSignal->currentData().toString());
    connect(patchGamut, qOverload<int>(&QComboBox::currentIndexChanged), this, [chartSignal, showHdr10](int)
    {
        showHdr10(chartSignal->currentData().toString());
    });

    // One drop-down per group. One chart is on screen at a time, so picking
    // one clears the other groups.
    struct ChartItem { const char* label; const char* id; };
    struct ChartGroup { const char* title; std::vector<ChartItem> charts; };
    const ChartGroup groups[] =
    {
        { "Clipping", { { "Black, grey", "clip_black_grey" }, { "Black, colour", "clip_black" },
            { "White, grey", "clip_white_grey" }, { "White, colour", "clip_white" },
            { "Nits range, PQ", "nits_pq" }, { "Range, SDR", "nits_sdr" } } },
        { "Greyscale", { { "Steps", "grey_steps" }, { "Ramp", "grey_ramp" },
            { "PQ ramp to a peak", "grey_ramp_pq" }, { "10-bit gradient", "gradient_10bit" } } },
        { "Colour ramps", { { "BT.709", "ramp_709" }, { "BT.2020 SDR", "ramp_2020_sdr" },
            { "BT.2020 PQ", "ramp_2020_pq" }, { "P3 in BT.2020 SDR", "ramp_p3_sdr" },
            { "P3 in BT.2020 PQ", "ramp_p3_pq" }, { "DTM response", "dtm_response" },
            { "Saturation", "sat_sweep" } } },
        { "Sharpness", { { "Resolution", "resolution" }, { "Focus", "focus" } } },
        { "Aspect", { { "1.33", "aspect_1.33" }, { "1.78", "aspect_1.78" }, { "1.85", "aspect_1.85" },
            { "1.896 (4096x2160)", "aspect_1.896" }, { "2.00", "aspect_2.00" }, { "2.39", "aspect_2.39" } } },
    };
    std::vector<QComboBox*> pickers;
    std::vector<QVBoxLayout*> settingsAreas;
    // Each group's drop-down, group and charts, refilled for each Chart signal.
    struct GroupView { QComboBox* picker; QWidget* group; QVBoxLayout* settings; std::vector<ChartItem> charts; };
    const auto views = std::make_shared<std::vector<GroupView>>();
    QCheckBox* exactCrop = nullptr;
    for (const ChartGroup& group : groups)
    {
        const QString title = QString::fromUtf8(group.title);
        QWidget* groupWidget = nullptr;
        QVBoxLayout* bodyLayout = addPatternGroup(chartsLayout, title, nullptr,
            title != QStringLiteral("Clipping"), &groupWidget);

        if (title == QStringLiteral("Clipping"))
        {
            QCheckBox* flash = bindCheckField(QStringLiteral("Flash the bars (0.75 s on, 0.75 s off)"),
                section, QStringLiteral("flash"));
            checkField(flash, QStringLiteral("flash"));
            QCheckBox* labels = bindCheckField(QStringLiteral("Code and % under each bar"),
                section, QStringLiteral("text"), true);
            checkField(labels, QStringLiteral("text"));
            bodyLayout->addWidget(row({
                patternCheck(flash, patternTag(PatternActs::LiveSaved), refusalLine(flash, QStringLiteral("Flash the bars"))),
                patternCheck(labels, patternTag(PatternActs::LiveSaved),
                    refusalLine(labels, QStringLiteral("Code and % under each bar"))) }));
        }
        if (title == QStringLiteral("Aspect"))
        {
            // VP's own switch, never saved (PatgenNoCrop.h). Refused or
            // unsent, it goes back and its red line says why.
            exactCrop = new QCheckBox(QStringLiteral("Crop exactly to the chart"));
            exactCrop->setObjectName(QStringLiteral("config.pattern.aspect.exact_crop"));
            bodyLayout->addWidget(patternCheck(exactCrop, patternTag(PatternActs::LiveResets),
                refusalLine(exactCrop, QStringLiteral("Crop exactly to the chart"))));
            connect(exactCrop, &QCheckBox::clicked, this, [send, box = exactCrop](bool on)
            {
                const QString what = refusalWhat(box) + (on ? QStringLiteral(" on") : QStringLiteral(" off"));
                showRefusal(box, QString());
                send(on ? QStringLiteral("exact_crop on") : QStringLiteral("exact_crop off"), what,
                    [box, what, on](bool sent, const QString& error)
                {
                    if (sent || box->isChecked() != on) return;
                    box->setChecked(!on);
                    showRefusal(box, notTaken(what, error));
                });
            });
            const QString help = QStringLiteral("On: each aspect chart is cropped exactly to its ratio and shown "
                "through your Screen profile, as a perfectly cropped film of that ratio would be; automatic crop "
                "and Zoom are set aside while it is on screen, and come back as they were. Off: the chart goes "
                "through Screen, Zoom and automatic crop as set. Not saved.");
            exactCrop->setAccessibleDescription(help);
            bodyLayout->addWidget(helpLabel(help));
        }

        auto* picker = new QComboBox;
        picker->setObjectName(QStringLiteral("config.pattern.group.%1").arg(title.toLower().replace(QLatin1Char(' '), QLatin1Char('_'))));
        picker->setAccessibleName(title);
        picker->setMinimumWidth(240);
        bodyLayout->addWidget(row({ picker }));
        auto* settings = new QVBoxLayout;
        settings->setContentsMargins(0, 0, 0, 0);
        settings->setSpacing(10);
        bodyLayout->addLayout(settings);
        pickers.push_back(picker);
        settingsAreas.push_back(settings);

        views->push_back({ picker, groupWidget, settings, group.charts });
    }
    // showing and showingChart: the group and the chart on screen. fillPickers lists
    // the charts drawn for a signal; false if the chart on screen is not among them.
    const auto showing = std::make_shared<QPointer<QComboBox>>();
    const auto showingChart = std::make_shared<QString>();
    const auto fillPickers = [views, showing, showingChart](const QString& signal)
    {
        bool kept = true;
        for (GroupView& view : *views)
        {
            const QString was = showing->data() == view.picker ? *showingChart : view.picker->currentData().toString();
            const QString current = QString::fromStdString(PatternChartSignal::Follow(
                was.toStdString(), signal.toStdString()));
            if (showing->data() == view.picker) *showingChart = current;
            view.picker->clear();
            view.picker->addItem(QStringLiteral("Pick a chart"), QString());
            for (const ChartItem& chart : view.charts)
                if (PatternChartSignal::Drawn(chart.id, signal.toStdString()))
                    view.picker->addItem(QString::fromUtf8(chart.label), QString::fromUtf8(chart.id));
            view.group->setVisible(view.picker->count() > 1);
            const int index = current.isEmpty() ? -1 : view.picker->findData(current);
            view.picker->setCurrentIndex(index < 0 ? 0 : index);
            if (!current.isEmpty() && index < 0 && showing->data() == view.picker) kept = false;
        }
        return kept;
    };
    fillPickers(chartSignal->currentData().toString());
    // A new Chart signal, sent by choiceField: the lists and the HDR10 card follow
    // it; a chart not drawn for it stays picked, with refusedNote shown.
    connect(chartSignal, qOverload<int>(&QComboBox::currentIndexChanged), this,
        [chartSignal, fillPickers, showing, showingChart, showSettings, showHdr10, views, refusedNote, groups](int)
    {
        const QString signal = chartSignal->currentData().toString();
        showHdr10(signal);
        refusedNote->hide();
        const bool kept = fillPickers(signal);
        for (const GroupView& view : *views)
            if (showing->data() == view.picker)
                showSettings(kept ? view.picker->currentData().toString() : QString(), kept ? view.settings : nullptr);
        if (kept || !showing->data()) return;
        QString label = *showingChart;
        for (const ChartGroup& group : groups)
            for (const ChartItem& chart : group.charts)
                if (*showingChart == QString::fromUtf8(chart.id))
                    label = QStringLiteral("%1, %2").arg(QString::fromUtf8(group.title), QString::fromUtf8(chart.label));
        refusedNote->setText(QStringLiteral("%1 is not drawn for %2: the screen says so until you pick a chart, "
            "or a signal it is drawn for.").arg(label, chartSignal->currentText()));
        refusedNote->show();
    });

    for (size_t index = 0; index < pickers.size(); ++index)
    {
        QComboBox* picker = pickers[index];
        QVBoxLayout* settings = settingsAreas[index];
        connect(picker, qOverload<int>(&QComboBox::activated), this,
            [send, pickers, picker, settings, showSettings, showing, showingChart, refusedNote](int item)
        {
            const QString chart = picker->itemData(item).toString();
            if (chart.isEmpty())
            {
                // "Pick a chart" in the showing chart's group takes it off, as
                // "Charts off" does; in any other group it does nothing.
                if (showing->data() != picker) return;
                showing->clear();
                showingChart->clear();
                refusedNote->hide();
                showSettings(QString(), nullptr);
                send(QStringLiteral("chart off"), QStringLiteral("Charts off"));
                return;
            }
            for (QComboBox* other : pickers)
                if (other != picker) other->setCurrentIndex(0);
            *showing = picker;
            *showingChart = chart;
            refusedNote->hide();
            showSettings(chart, settings);
            send(QStringLiteral("chart %1").arg(chart),
                QStringLiteral("%1, %2").arg(picker->accessibleName(), picker->itemText(item)));
        });
    }

    auto* off = new QPushButton(QStringLiteral("Charts off"));
    off->setObjectName(QStringLiteral("config.pattern.chart.off"));
    connect(off, &QPushButton::clicked, this, [send, pickers, showSettings, showing, showingChart, refusedNote]
    {
        for (QComboBox* picker : pickers)
            picker->setCurrentIndex(0);
        showing->clear();
        showingChart->clear();
        refusedNote->hide();
        showSettings(QString(), nullptr);
        send(QStringLiteral("chart off"), QStringLiteral("Charts off"));
    });
    // On the status tick, with a chart up and no chart command unanswered, ask if it
    // still shows; once ColourSpace has the screen, the drop-downs reset, sending no command.
    const auto asking = std::make_shared<bool>(false);
    checkPatternChartShowing_ = [this, pickers, showing, showingChart, refusedNote, showSettings, asking, chartCommands, chartPending]
    {
        if (*asking || *chartPending > 0 || !showing->data() || noTarget_ || testMode_) return;
        *asking = true;
        const uint64_t askedAfter = *chartCommands;
        runTargetAction(QStringLiteral("pattern.") + QString::fromUtf8(PatgenChartShowing::Command),
            [pickers, showing, showingChart, refusedNote, showSettings, asking, chartCommands, askedAfter](bool sent, const QString& error)
        {
            *asking = false;
            if (sent || error != QString::fromUtf8(PatgenChartShowing::ColourSpaceHasScreen) ||
                *chartCommands != askedAfter || !showing->data())
                return;
            for (QComboBox* picker : pickers)
                picker->setCurrentIndex(0);
            showing->clear();
            showingChart->clear();
            refusedNote->hide();
            showSettings(QString(), nullptr);
        });
    };
    // The page opens on "Pick a chart", so a chart an earlier page put up is cleared
    // once, on the first status tick to reach VP, unless a chart was picked since.
    const auto cleared = std::make_shared<bool>(false);
    clearPatternChartOnOpen_ = [this, cleared, chartCommands]
    {
        if (*cleared || noTarget_ || testMode_) return;
        *cleared = true;
        if (*chartCommands > 0) return;
        runTargetAction(QStringLiteral("pattern.chart_clear"), [](bool, const QString&) {});
    };

    auto* offRow = new QHBoxLayout;
    offRow->addWidget(off);
    offRow->addStretch();
    chartsLayout->addLayout(offRow);
    QToolButton* chartsToggle = nullptr;
    layout->addWidget(collapsibleCard(QStringLiteral("Charts"), QString(), chartsBody, false, &chartsToggle));
    listSwitchesOn(chartsToggle, { exactCrop });
    layout->addStretch();

    return createPage(QStringLiteral("Pattern generator"),
        QStringLiteral("The VP TPG input: ColourSpace's patches and built-in charts; its switch key is on the "
            "Shortcuts page. Each setting's tag says when it acts. Applying one tagged At the next start offers to "
            "restart the input, which uses it from then on."), content);
}

QWidget* ConfigEditorWindow::createShortcutsPage()
{
    struct ShortcutField
    {
        const char* label;
        const char* key;
        const char* defaultValue;
    };
    const ShortcutField applicationFields[] = {
        { "Open configuration", "config_editor", "Ctrl+Shift+S" },
        { "Toggle video-only UI", "toggle_noui", "Ctrl+Shift+U" },
        { "Toggle fullscreen", "fullscreen_toggle", "Alt+Enter" },
        { "Exit fullscreen", "fullscreen_exit", "Esc" },
        { "Toggle statistics", "toggle_stats_overlay", "Ctrl+I" },
        { "Screenshot", "capture_rendered_output", "Ctrl+Alt+S" },
        { "Re-apply rules", "reapply_rules", "" },
        { "Show profiles", "show_profiles", "Ctrl+Alt+I" },
        { "Automatic transfer", "auto_set", "Ctrl+Shift+A" },
        { "PQ transfer", "pq_set", "Ctrl+Shift+P" }
    };
    const ShortcutField captureFields[] = {
        { "Restart renderer", "renderer_restart", "Shift+R" },
        { "Reset renderer", "renderer_reset", "R" },
        { "DeckLink input 1", "capture_1", "Ctrl+1" },
        { "DeckLink input 2", "capture_2", "Ctrl+2" },
        { "DeckLink input 3", "capture_3", "Ctrl+3" },
        { "DeckLink input 4", "capture_4", "Ctrl+4" },
        { "Pattern generator input", "capture_pattern", "Ctrl+Alt+T" },
        { "Video conversion off", "video_conversion_off", "V" },
        { "V210 to P010 conversion", "video_conversion_p010", "Shift+V" }
    };

    auto makeEditor = [this](const QString& key, const QString& defaultValue)
    {
        const std::string section = "shortcuts";
        const std::string keyText = key.toStdString();
        size_t line = 0, start = 0, end = 0;
        const bool explicitlyConfigured = document_ &&
            document_->Find(section, keyText.c_str(), line, start, end);
        const QString initial = canonicalShortcutText(explicitlyConfigured ?
            QString::fromLocal8Bit(document_->Get(section.c_str(), keyText.c_str()).c_str()) :
            defaultValue);
        auto* edit = new QLineEdit(initial);
        edit->setObjectName(controlName(QStringLiteral("shortcuts"), key));
        edit->setAccessibleName(accessibleSettingName(key));
        // QLineEdit's size hint shrinks when the clear button is absent. Keep
        // every shortcut column aligned whether the value is populated,
        // explicitly empty, or currently has no visible clear affordance.
        edit->setFixedWidth(220);
        edit->setClearButtonEnabled(true);
        edit->setToolTip(defaultValue.isEmpty() ?
            QStringLiteral("No built-in shortcut. Clear and save to disable.") :
            QStringLiteral("VP default: %1. Clear and save to disable.").arg(defaultValue));
        connect(edit, &QLineEdit::textChanged, this, [this, key = keyText](const QString& text)
        {
            if (!document_) return;
            if (!document_->SetKnown("shortcuts", key.c_str(), text.toLocal8Bit().constData()))
            {
                document_->AddSection("shortcuts");
                document_->SetKnown("shortcuts", key.c_str(), text.toLocal8Bit().constData());
            }
            markDirty();
        });
        connect(edit, &QLineEdit::editingFinished, this, [this, edit, key = keyText]
        {
            const QString entered = edit->text().trimmed();
            if (entered.isEmpty()) return;
            std::string canonical;
            if (!RendererProfileConfig::CanonicalizeKeyChord(entered.toStdString(), canonical))
            {
                edit->setProperty("invalid", true);
                edit->style()->unpolish(edit);
                edit->style()->polish(edit);
                setStatus(QStringLiteral("%1 is not a valid shortcut. Use a chord such as Ctrl+Shift+A.").arg(entered), true);
                return;
            }
            edit->setProperty("invalid", false);
            edit->style()->unpolish(edit);
            edit->style()->polish(edit);
            const QString normalized = QString::fromStdString(canonical);
            if (edit->text() != normalized) edit->setText(normalized);
            else if (document_) document_->SetKnown("shortcuts", key.c_str(), canonical);
        });
        return edit;
    };

    auto makeForm = [&makeEditor](const ShortcutField* fields, size_t count)
    {
        auto* content = new QWidget;
        auto* form = new QFormLayout(content);
        form->setContentsMargins(0, 0, 0, 0);
        form->setHorizontalSpacing(18);
        form->setVerticalSpacing(8);
        form->setFieldGrowthPolicy(QFormLayout::FieldsStayAtSizeHint);
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        for (size_t index = 0; index < count; ++index)
            form->addRow(QString::fromLatin1(fields[index].label), makeEditor(
                QString::fromLatin1(fields[index].key), QString::fromLatin1(fields[index].defaultValue)));
        return content;
    };

    auto* content = new QWidget;
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(16);
    auto* fixedShortcuts = new ResponsiveCardGrid;
    auto* applicationCard = createCard(QStringLiteral("Application"),
        QStringLiteral("Built-in application and display controls."),
        makeForm(applicationFields, std::size(applicationFields)));
    auto* captureCard = createCard(QStringLiteral("Capture & renderer"),
        QStringLiteral("Capture selection, renderer control, and active-renderer conversion."),
        makeForm(captureFields, std::size(captureFields)));
    fixedShortcuts->addCard(applicationCard);
    fixedShortcuts->addCard(captureCard);
    layout->addWidget(fixedShortcuts);

    const QStringList& renderers = allRenderers_;
    if (!renderers.isEmpty())
    {
        auto* rendererContent = new QWidget;
        auto* rendererForm = new QFormLayout(rendererContent);
        rendererShortcutForm_ = rendererForm;
        rendererForm->setContentsMargins(0, 0, 0, 0);
        rendererForm->setHorizontalSpacing(18);
        rendererForm->setVerticalSpacing(8);
        rendererForm->setFieldGrowthPolicy(QFormLayout::FieldsStayAtSizeHint);
        rendererForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
        for (int index = 0; index < renderers.size(); ++index)
        {
            QLineEdit* edit = makeEditor(QStringLiteral("render.%1").arg(index + 1), QString());
            edit->setProperty("rendererName", renderers[index]);
            rendererForm->addRow(QStringLiteral("%1 - %2").arg(index + 1).arg(renderers[index]), edit);
        }
        layout->addWidget(createCard(QStringLiteral("Renderer selection"),
            QStringLiteral("Optional shortcuts select a renderer by its one-based position in VP's renderer list on this PC."),
            rendererContent));
        applyRendererVisibilityFilter(configuredBooleanValue(value(
            QStringLiteral("general"), QStringLiteral("hide_legacy_renderers")),
            true));
    }
    return createPage(QStringLiteral("Shortcuts"),
        QStringLiteral("Configure keyboard shortcuts. Defaults are shown; clear a field and save to disable it. A running VP applies saved shortcuts immediately."),
        content);
}

bool ConfigEditorWindow::savedForegroundOnlyEnabled() const
{
    for (const auto& section : savedSnapshot_)
    {
        if (ConfigurationApplyPolicy::NormalizeSection(section.first) !=
            "shortcuts")
            continue;
        for (const auto& setting : section.second)
            if (ConfigurationApplyPolicy::NormalizeSection(setting.first) ==
                "foreground_only")
                return configuredBooleanValue(
                    QString::fromLocal8Bit(setting.second.c_str()), false);
    }
    return false;
}

void ConfigEditorWindow::returnFocusToPresentationTarget(const char* reason)
{
    const HWND target = reinterpret_cast<HWND>(presentationTargetHandle_);
    DWORD actualProcessId = 0;
    const bool validTarget = target && IsWindow(target) &&
        presentationTargetProcessId_ != 0 &&
        presentationTargetProcessId_ == ownerProcessId_ &&
        GetWindowThreadProcessId(target, &actualProcessId) != 0 &&
        actualProcessId == presentationTargetProcessId_;
    if (!ConfigurationLiveApply::ShouldReturnPresentationFocus(
        savedForegroundOnlyEnabled(), true, validTarget))
        return;

    if (IsIconic(target)) ShowWindowAsync(target, SW_RESTORE);
    AllowSetForegroundWindow(ownerProcessId_);
    BringWindowToTop(target);
    const BOOL requested = SetForegroundWindow(target);
    const HWND foreground = GetForegroundWindow();
    const QString diagnostic = QStringLiteral(
        "VideoProcessor Config focus handoff: reason=%1 target=0x%2 requested=%3 foreground=0x%4\n")
        .arg(QString::fromLatin1(reason))
        .arg(reinterpret_cast<quintptr>(target), 0, 16)
        .arg(requested ? QStringLiteral("true") : QStringLiteral("false"))
        .arg(reinterpret_cast<quintptr>(foreground), 0, 16);
    OutputDebugStringW(reinterpret_cast<LPCWSTR>(diagnostic.utf16()));
}

QWidget* ConfigEditorWindow::createShortcutsSetupPage()
{
    auto* content = new QWidget;
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(16);

    auto* handling = new QWidget;
    auto* handlingLayout = new QVBoxLayout(handling);
    handlingLayout->setContentsMargins(0, 0, 0, 0);
    handlingLayout->setSpacing(8);
    handlingLayout->addWidget(bindCheckField(
        QStringLiteral("Only process shortcuts while VideoProcessor is in the foreground"),
        QStringLiteral("shortcuts"), QStringLiteral("foreground_only"), false));
    auto* help = new QLabel(QStringLiteral(
        "When enabled, background applications keep their keystrokes. VideoProcessor asks Windows to return focus after startup, a renderer change, or closing or minimizing Config."));
    help->setWordWrap(true);
    help->setObjectName(QStringLiteral("fieldHelp"));
    handlingLayout->addWidget(help);
    layout->addWidget(createCard(QStringLiteral("Keyboard handling"),
        QStringLiteral("Choose whether shortcuts remain global or require VideoProcessor focus."),
        handling));
    layout->addStretch();

    return createPage(QStringLiteral("Shortcuts"),
        QStringLiteral("Control when VideoProcessor processes configured keyboard shortcuts."),
        content);
}

void ConfigEditorWindow::showUpdates()
{
    reveal();
    selectPage(20);
}

void ConfigEditorWindow::setupTray()
{
    if (!QSystemTrayIcon::isSystemTrayAvailable()) return;
    tray_ = new QSystemTrayIcon(windowIcon(), this);
    tray_->setToolTip(QStringLiteral("VideoProcessor Configuration"));
    auto* menu = new QMenu(this);
	QAction* open = menu->addAction(noTarget_ ?
		QStringLiteral("Open Configuration (%1)").arg(
			rememberedTargetId_.isEmpty() ? QStringLiteral("no target") :
				rememberedTargetName()) : remoteClient_ ?
		QStringLiteral("Open Configuration (%1)").arg(remoteName_) :
		QStringLiteral("Open Configuration (This computer)"));
	trayOpenAction_ = open;
	// Keep target selection available even when this instance opened a file.
	{
		targetsMenu_ = menu->addMenu(QStringLiteral("Targets"));
		connect(targetsMenu_, &QMenu::aboutToShow, this,
			[this] { populateTrayTargets(); });
	}
    menu->addSeparator();
    connect(menu->addAction(QStringLiteral("Check for updates on this computer…")),
        &QAction::triggered, this, [this] { showUpdates(); });
    QAction* exit = menu->addAction(QStringLiteral("Exit"));
    tray_->setContextMenu(menu);
    connect(open, &QAction::triggered, this, [this] { reveal(); });
    connect(exit, &QAction::triggered, this, [this] { exitApplication(); });
    connect(tray_, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason)
    {
        if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) reveal();
    });
    tray_->show();
}

void ConfigEditorWindow::populateTrayTargets()
{
	if (!targetsMenu_) return;
	targetsMenu_->clear();
	if (targetChoices_.isEmpty() ||
		(noTarget_ && targetChoices_.size() == 1))
	{
		auto* unavailable = targetsMenu_->addAction(
			QStringLiteral("No VideoProcessor found"));
		unavailable->setEnabled(false);
	}
	else
	{
		if (noTarget_)
		{
			auto* waiting = targetsMenu_->addAction(targetChoices_.front().label);
			waiting->setEnabled(false);
		}
		for (int index = noTarget_ ? 1 : 0;
			index < targetChoices_.size(); ++index)
		{
			const Target target = targetChoices_[index];
			auto* action = targetsMenu_->addAction(target.label);
			action->setToolTip(target.host.isEmpty() ?
				QStringLiteral("Configuration file on this computer") :
				QStringLiteral("%1:%2 · %3")
					.arg(target.host).arg(target.port).arg(target.vpVersion));
			if (!noTarget_ && index == 0)
			{
				action->setCheckable(true);
				action->setChecked(true);
			}
			connect(action, &QAction::triggered, this, [this, target]
			{
				reveal();
				selectAnotherTarget(target);
			});
		}
	}
	targetsMenu_->addSeparator();
	connect(targetsMenu_->addAction(QStringLiteral("Enter address…")),
		&QAction::triggered, this, [this]
		{
			reveal();
			enterTargetAddress();
		});
	connect(targetsMenu_->addAction(QStringLiteral("Refresh")),
		&QAction::triggered, this,
		[this] { refreshTargetChoices(); });
}

void ConfigEditorWindow::reveal()
{
    // AppMain deliberately defers the first reveal until the event loop has
    // started. Clearing this only here prevents a transient blank native frame
    // from appearing during construction or owner association.
    setAttribute(Qt::WA_DontShowOnScreen, false);
    // A reveal that arrived after an older queued close is the newer command.
    // Remove only already-posted close requests; a subsequent user close is
    // still delivered normally and returns the editor to the tray.
    QCoreApplication::removePostedEvents(this, QEvent::Close);
    positionForReveal();
    showNormal();
    scopedTopmostEligible_ = true;
    explicitRevealIntent_ = true;
    pendingTopmostReassert_ = true;
    // Let Qt issue its activation/z-order requests first. The native placement
    // below is authoritative and must run last; otherwise Qt can finalize a
    // queued raise afterward and remove WS_EX_TOPMOST a few seconds later.
    raise();
    activateWindow();
    applyScopedTopmost();
	// Execute the native z-order/foreground request for every explicit reveal,
	// even when our cached state already says the window is topmost. Renderer
	// handoffs and exclusive fullscreen can reorder or cover the native window
	// without changing Qt's visibility/topmost bookkeeping.
	const HWND editor = reinterpret_cast<HWND>(effectiveWinId());
	if (editor && IsWindow(editor))
	{
		ShowWindow(editor, SW_RESTORE);
		SetWindowPos(editor, HWND_TOPMOST, 0, 0, 0, 0,
			SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
		BringWindowToTop(editor);
		SetForegroundWindow(editor);
	}
    // Ignore only activation churn caused by this reveal itself. A later,
    // settled user transition away from Config disables lifecycle reasserts.
    QTimer::singleShot(100, this, [this] { explicitRevealIntent_ = false; });
}

void ConfigEditorWindow::exitApplication()
{
    exitRequested_ = true;
    if (tray_) tray_->hide();
    QCoreApplication::quit();
}

void ConfigEditorWindow::closeEvent(QCloseEvent* event)
{
    if (!exitRequested_ && tray_ && tray_->isVisible())
    {
        const HWND editor = reinterpret_cast<HWND>(effectiveWinId());
        returnFocusAfterHide_ = savedForegroundOnlyEnabled() && editor &&
            GetForegroundWindow() == editor;
        if (returnFocusAfterHide_ && ownerProcessId_ != 0)
            AllowSetForegroundWindow(ownerProcessId_);
        hide();
        event->ignore();
        return;
    }
    QMainWindow::closeEvent(event);
}

void ConfigEditorWindow::hideEvent(QHideEvent* event)
{
    for (ProfileListBinding& binding : activeProfileLists_)
    {
        binding.pendingActiveSelection = true;
        binding.editSelectionTouched = false;
    }
    if (activeProfileTimer_) activeProfileTimer_->stop();
    pendingTopmostReassert_ = false;
    explicitRevealIntent_ = false;
    scopedTopmostEligible_ = false;
    removeScopedTopmost();
    clearNativeOwner();
    QMainWindow::hideEvent(event);
    if (returnFocusAfterHide_)
    {
        returnFocusAfterHide_ = false;
        returnFocusToPresentationTarget("config-close");
    }
}

void ConfigEditorWindow::showEvent(QShowEvent* event)
{
    QMainWindow::showEvent(event);
    if (activeProfileTimer_ && !activeProfileTimer_->isActive())
    {
        refreshActiveProfileIndicators();
        activeProfileTimer_->start(remoteClient_ ? 3000 : 500);
    }
    scopedTopmostEligible_ = true;
    pendingTopmostReassert_ = true;
    applyNativeOwner();
    publishNativeAssociation();
    // QWindows can finalize its native top-level style/owner after showEvent.
    // Reapply once at the next event-loop turn so that finalization cannot
    // clear the validated cross-process owner.
    QTimer::singleShot(0, this, [this]
    {
        applyNativeOwner();
        publishNativeAssociation();
        applyScopedTopmost();
    });
}

bool ConfigEditorWindow::nativeEvent(const QByteArray& eventType,
    void* nativeMessage, qintptr* result)
{
    Q_UNUSED(eventType);
    MSG* message = static_cast<MSG*>(nativeMessage);
    static const UINT updateExitMessage = RegisterWindowMessageW(L"VideoProcessor.UpdateExit.v1");
    if (message && updateExitMessage && message->message == updateExitMessage)
    {
        // New helpers request visibility in the acknowledgment; old helpers still receive 1.
        // Capture the actual window state immediately before shutdown.
        *result = message->wParam == 1 && !isVisible() ? 3 : 1;
        if (!updateExitPending_)
        {
            updateExitPending_ = true;
            QTimer::singleShot(0, this, [this] { exitApplication(); });
        }
        return true;
    }

    static const UINT activationMessage = RegisterWindowMessageW(
        L"VideoProcessor.ConfigEditor.Activate.v1");
    static const UINT presentationTargetMessage = RegisterWindowMessageW(
        L"VideoProcessor.ConfigEditor.PresentationTarget.v1");
	static const UINT presentationTargetMessageV2 = RegisterWindowMessageW(
		L"VideoProcessor.ConfigEditor.PresentationTarget.v2");
	static const UINT presentationTargetAcknowledgementEndpointMessage =
		RegisterWindowMessageW(
			L"VideoProcessor.ConfigEditor.PresentationTargetAckEndpoint.v1");
	static const UINT presentationTargetAcknowledgementMessageV2 =
		RegisterWindowMessageW(
			L"VideoProcessor.ConfigEditor.PresentationTargetAck.v2");
    static const UINT reassertMessage = RegisterWindowMessageW(
        L"VideoProcessor.ConfigEditor.Reassert.v1");
    if (!message)
        return QMainWindow::nativeEvent(eventType, nativeMessage, result);
	if (presentationTargetAcknowledgementEndpointMessage &&
		message->message == presentationTargetAcknowledgementEndpointMessage)
	{
		const DWORD requestedProcessId = static_cast<DWORD>(message->wParam);
		const HWND requestedEndpoint = reinterpret_cast<HWND>(message->lParam);
		DWORD actualProcessId = 0;
		if (requestedEndpoint && IsWindow(requestedEndpoint))
			GetWindowThreadProcessId(requestedEndpoint, &actualProcessId);
		const bool accepted = requestedProcessId != 0 &&
			requestedProcessId == ownerProcessId_ &&
			actualProcessId == requestedProcessId;
		if (accepted)
		{
			presentationTargetAcknowledgementHandle_ =
				reinterpret_cast<quintptr>(requestedEndpoint);
			presentationTargetAcknowledgementProcessId_ = requestedProcessId;
		}
		if (result) *result = accepted ? 1 : 0;
		return true;
	}

    if (message->message == presentationTargetMessage ||
		message->message == presentationTargetMessageV2)
    {
        const DWORD requestedProcessId = static_cast<DWORD>(message->wParam);
		const quint32 requestedSequence =
			message->message == presentationTargetMessageV2 ?
				static_cast<quint32>(static_cast<quint64>(message->wParam) >> 32) :
				0;
        const HWND requestedTarget = reinterpret_cast<HWND>(message->lParam);
        DWORD actualProcessId = 0;
        if (requestedTarget && IsWindow(requestedTarget))
            GetWindowThreadProcessId(requestedTarget, &actualProcessId);
        const bool accepted = requestedProcessId != 0 &&
            requestedProcessId == ownerProcessId_ &&
            actualProcessId == requestedProcessId;
        if (accepted)
        {
            presentationTargetHandle_ = reinterpret_cast<quintptr>(requestedTarget);
            presentationTargetProcessId_ = requestedProcessId;
			// The warm editor may be revealed through its process event before
			// this asynchronous target update is dispatched.  Place it immediately
			// as well as during reveal so every open follows VP's current display.
			positionForReveal();
			if (isVisible() && scopedTopmostEligible_)
			{
				pendingTopmostReassert_ = true;
				QTimer::singleShot(0, this, [this] { applyScopedTopmost(); });
			}
			// The target is placement metadata only: Config remains an independent
			// native top-level window and never acquires the fullscreen HWND as an
			// owner. v2 acknowledges receiver acceptance asynchronously; VP treats
			// a queued PostMessage as pending, never as accepted.
			const HWND editor = reinterpret_cast<HWND>(effectiveWinId());
			if (requestedSequence != 0 && presentationTargetAcknowledgementMessageV2 &&
				presentationTargetAcknowledgementHandle_ && editor &&
				IsWindow(editor) &&
				presentationTargetAcknowledgementProcessId_ == requestedProcessId &&
				IsWindow(reinterpret_cast<HWND>(
					presentationTargetAcknowledgementHandle_)))
			{
				PostMessageW(reinterpret_cast<HWND>(
					presentationTargetAcknowledgementHandle_),
					presentationTargetAcknowledgementMessageV2,
					static_cast<WPARAM>(requestedSequence),
					reinterpret_cast<LPARAM>(editor));
			}
        }
        if (result) *result = accepted ? 1 : 0;
        return true;
    }
    if (message->message == reassertMessage)
    {
        const DWORD requestedProcessId = static_cast<DWORD>(message->wParam);
        const HWND requestedTarget = reinterpret_cast<HWND>(message->lParam);
        DWORD actualProcessId = 0;
        if (requestedTarget && IsWindow(requestedTarget))
            GetWindowThreadProcessId(requestedTarget, &actualProcessId);
        const bool accepted = requestedProcessId != 0 &&
            requestedProcessId == ownerProcessId_ &&
            actualProcessId == requestedProcessId &&
            reinterpret_cast<quintptr>(requestedTarget) ==
                presentationTargetHandle_;
        if (accepted && scopedTopmostEligible_)
        {
            pendingTopmostReassert_ = true;
            QTimer::singleShot(0, this, [this] { applyScopedTopmost(); });
        }
        if (result) *result = accepted ? 1 : 0;
        return true;
    }
    if (message->message != activationMessage)
        return QMainWindow::nativeEvent(eventType, nativeMessage, result);

    const DWORD requestedProcessId = static_cast<DWORD>(message->wParam);
    const HWND requestedOwner = reinterpret_cast<HWND>(message->lParam);
    if (requestedOwner && IsWindow(requestedOwner) && requestedProcessId != 0)
    {
        DWORD actualProcessId = 0;
        GetWindowThreadProcessId(requestedOwner, &actualProcessId);
        if (actualProcessId == requestedProcessId)
        {
            clearNativeOwner();
            ownerHandle_ = reinterpret_cast<quintptr>(requestedOwner);
            ownerProcessId_ = requestedProcessId;
            if (presentationTargetProcessId_ != requestedProcessId)
            {
                presentationTargetHandle_ = 0;
                presentationTargetProcessId_ = 0;
            }
            ownerApplied_ = false;
            publishedWindowHandle_ = 0;
            if (isVisible()) applyNativeOwner();
        }
    }

    // Acknowledge the cross-process SendMessage immediately. Revealing can
    // synchronously enter showEvent; doing it inside this handler used to send
    // Association back to the VP UI thread while that thread was blocked here.
    // Queue all UI work until this native call stack has unwound.
    if (result) *result = 1;
    QTimer::singleShot(0, this, [this]
    {
        // A popup from the hidden/previous editor state must not survive as an
        // independently floating native window when VP reactivates Config.
        if (QWidget* popup = QApplication::activePopupWidget()) popup->close();
        reveal();
    });
    return true;
}

bool ConfigEditorWindow::event(QEvent* event)
{
    bool returnAfterMinimize = false;
    if (event->type() == QEvent::WindowStateChange)
    {
        const auto* stateChange = static_cast<QWindowStateChangeEvent*>(event);
        const HWND editor = reinterpret_cast<HWND>(effectiveWinId());
        returnAfterMinimize = !(stateChange->oldState() & Qt::WindowMinimized) &&
            editor && GetForegroundWindow() == editor &&
            savedForegroundOnlyEnabled();
        if (returnAfterMinimize && ownerProcessId_ != 0)
            AllowSetForegroundWindow(ownerProcessId_);
    }
    const bool handled = QMainWindow::event(event);
    if (returnAfterMinimize && isMinimized())
        returnFocusToPresentationTarget("config-minimize");
    if (event->type() == QEvent::WinIdChange)
    {
        if (scopedTopmost_)
        {
            scopedTopmost_ = false;
            pendingTopmostReassert_ = true;
        }
        publishedWindowHandle_ = 0;
        QTimer::singleShot(0, this, [this]
        {
            if (isVisible()) applyNativeOwner();
            publishNativeAssociation();
            applyScopedTopmost();
        });
    }
    return handled;
}

void ConfigEditorWindow::setStatus(const QString& message, bool error)
{
    if (!status_) return;
    status_->setText(message);
    status_->setStyleSheet(error ? QStringLiteral("color: #ff8d86;") : QStringLiteral("color: #9fb2c4;"));
    QAccessibleEvent changed(status_, QAccessible::NameChanged);
    QAccessible::updateAccessibility(&changed);
}

void ConfigEditorWindow::setWarningStatus(const QString& message)
{
    if (!status_) return;
    status_->setText(message);
    status_->setStyleSheet(QStringLiteral("color: #e0b45c;"));
    QAccessibleEvent changed(status_, QAccessible::NameChanged);
    QAccessible::updateAccessibility(&changed);
}
