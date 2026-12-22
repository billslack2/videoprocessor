#define NOMINMAX
#include "ConfigEditorWindow.h"
#include "ActionProfileTargets.h"
#include "SettingsNavigationIcons.h"
#include <RendererProfileConfig.h>

#include <QCheckBox>
#include <QDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPainter>
#include <QScreen>
#include <QShortcut>
#include <QTextCursor>

namespace
{
using Type = DisplayRuleExpression::ValueType;
using Choices = QList<QPair<QString, QString>>;

// Work against the original selection so replacing text and adding its
// separators is a single undo operation in both kinds of editor.
QString spacedInsertion(const QString& line, int first, int last, QString text, bool command)
{
    // Keep grouped expressions, quoted arguments, paths and --key=value intact.
    const QString left = command ? QStringLiteral("(\"'=:/\\") : QStringLiteral("(");
    const QString right = command ? QStringLiteral(")\"',/\\") : QStringLiteral(")");
    if (first > 0 && !line.at(first-1).isSpace() && !left.contains(line.at(first-1)))
        text.prepend(' ');
    if (last == line.size() || (!line.at(last).isSpace() && !right.contains(line.at(last))))
        text.append(' ');
    return text;
}

struct Variable
{
    QString group, key, name, description;
    Type type;
    Choices choices;
    QString token() const { return QStringLiteral("${%1}").arg(key); }
};

// Names are for discovery. Validation and inserted values use the same keys
// and literal types as the runtime, including the intersection of all events.
QList<Variable> catalog(const QList<ProfileChoiceGroup>& groups,
    bool toneMapping, QListWidget* events, QCheckBox* startup,
    const Choices& screens, const Choices& zooms)
{
    std::vector<std::string> selected;
    if (events)
    {
        for (int i = 0; i < events->count(); ++i)
            if (events->item(i)->checkState() == Qt::Checked)
                selected.push_back(events->item(i)->data(Qt::UserRole).toString().toLower().toStdString());
        if (startup->isChecked()) selected.emplace_back("application.startup");
    }

    QList<Variable> rows;
    auto add = [&](QString group, QString key, QString name, QString description,
                   Choices choices = {}, bool history = true)
    {
        const auto id = key.toStdString();
        Type type;
        if (!DisplayRuleExpression::GetVariableType(id, type)) return;
        if (events)
        {
            if (!RendererProfileConfig::IsActionVariableAvailableForEvents(id, selected)) return;
        }
        else if (!RendererProfileConfig::ProfileSourceVariables().count(id) &&
            !(toneMapping && RendererProfileConfig::IsRenderingSelectionVariable(id)))
            return;
        if (type == Type::Boolean) choices = {{"true","True"}, {"false","False"}};
        rows.append(Variable{group, key, name, description, type, choices});
        if (events && history &&
            RendererProfileConfig::IsActionVariableAvailableForEvents("previous." + id, selected))
            rows.append(Variable{group, "previous." + key, "Previous " + name,
                "Before the event. " + description, type, choices});
    };
    add("Picture", "source_aspect", "Picture aspect",
        "Active picture width divided by height, excluding bars.", {}, false);
    add("Picture", "previous.source_aspect", "Previous picture aspect",
        "Last accepted ratio before the picture changed.", {}, false);
    add("Event", "video_delay_ms", "Video delay", "Capture to display in ms, excluding panel processing.", {}, false);
    add(events ? "Event" : "Signal", "actual_refresh", "Actual refresh rate", "Display refresh rate in Hz.", {}, false);
    add("Event", "requested_refresh", "Requested refresh rate", "Display rate requested by VP in Hz.", {}, false);
    add("Event", "previous_refresh", "Previous refresh rate", "Display rate before the switch in Hz.", {}, false);
    for (const auto& group : groups)
        if (group.id.startsWith("state."))
            add("States", group.id, group.label, "Selected value of this user-defined state.", group.choices);
    add("Profiles", "screen_config", "Screen name", "Visible name of the selected Screen profile.", screens);
    add("Profiles", "zoom_config", "Zoom name", "Visible name of the selected Zoom profile.", zooms);
    add("Picture", "screen_aspect", "Screen aspect", "Configured screen width divided by height.");
    add("Signal", "source_rate", "Source frame rate", "Nominal input rate in frames per second.");
    add("Signal", "eotf", "Source EOTF", "How the input signal encodes brightness.");
    add("Signal", "width", "Input width", "Full input width in pixels, including bars.");
    add("Signal", "height", "Input height", "Full input height in pixels, including bars.");
    add("Signal", "resolution", "Resolution", "Input raster size, including encoded bars.");
    add("Signal", "cadence", "Source cadence", "Stable cadence reported for the input.");
    add("Signal", "format", "Pixel format", "Pixel format reported by the source.");
    add("Signal", "transfer", "Transfer function", "Transfer characteristic of the input signal.");
    add("Signal", "colorspace", "Color space", "Color space reported by the source.");
    add("Signal", "primaries", "Color primaries", "Color primaries reported by the source.");
    add("Signal", "hdr_metadata", "HDR metadata", "Whether the source provides HDR metadata.");
    add("Signal", "scan", "Scan mode", "Progressive or interlaced scanning.");
    add("Signal", "interlaced", "Interlaced", "Whether the source has interlaced fields.");
    add("Signal", "renderer", "Renderer", "Name of the active video renderer.", {}, false);
    add("Event", "key", "Shortcut key", "Key that triggered the rule check.", {}, false);
    add("Event", "event", "Event name", "Identifier of the event that triggered this action.", {}, false);
    add("Event", "event_reason", "Event reason", "Why VP triggered this action.", {}, false);
    add("Profiles", "viewport_profile", "Screen ID", "Internal ID of the selected screen.");
    add("Profiles", "zoom_profile", "Zoom ID", "Internal ID of the selected zoom.");
    for (const auto& group : groups)
        if (!group.id.startsWith("state."))
            add("Profiles", "profile." + group.id, group.label + " profile",
                group.multiSelection ? "IDs of the active profiles in order." :
                "ID of the active profile in this group.", group.multiSelection ? Choices{} : group.choices);
    add("Picture", "vertical_alignment", "Vertical alignment", "Picture position within the screen.");
    add("Picture", "anamorphic_scale", "Anamorphic scale", "Configured anamorphic scaling factor.");
    add("Picture", "automatic_crop", "Automatic crop", "Whether automatic cropping is enabled.");
    add("Picture", "viewport_generation", "Screen revision", "Revision number for framing settings.");
    add("Picture", "hdr_peak_analysis_picture_only", "Picture-only analysis", "Whether HDR analysis uses the picture area.");
    add("Picture", "hdr_peak_analysis_motion_compensation", "Motion compensation", "Whether HDR analysis accounts for motion.");
    add("Picture", "hdr_peak_analysis_height_percent", "Analysis height", "Percentage of image height analyzed for HDR peaks.");
    add("Subtitles", "subtitle_fit", "Subtitle fit", "Whether subtitle fitting is enabled.");
    add("Subtitles", "subtitle_hold_seconds", "Subtitle hold", "Hold duration in seconds.");
    add("Subtitles", "subtitle_engage_drift_ms", "Engage drift", "Engagement threshold in milliseconds.");
    add("Subtitles", "subtitle_release_drift_ms", "Release drift", "Release threshold in milliseconds.");
    add("Subtitles", "subtitle_padding_pixels", "Subtitle padding", "Extra space around subtitles in pixels.");
    add("Subtitles", "subtitle_target_buffer_pixels", "Subtitle buffer", "Target clearance in pixels.");
    return rows;
}

QString literal(const Variable& row, const QString& value)
{
    if (row.type != Type::Text) return value;
    const QChar quote = value.contains('"') ? QChar('\'') : QChar('"');
    if (value.contains(quote)) return {}; // The expression lexer has no quote escapes.
    return quote + value + quote;
}

class VariablePicker final : public QDialog
{
public:
    VariablePicker(QPushButton* anchor, QList<Variable> rows, bool command,
        std::function<void(QString)> insert)
        : QDialog(anchor, Qt::Popup), rows_(std::move(rows)), insert_(std::move(insert))
    {
        setAttribute(Qt::WA_DeleteOnClose);
        setObjectName("config.variablePicker");
        setWindowTitle(tr("Insert Variable"));
        setStyleSheet(R"(
            QDialog { background:#142536; border:1px solid #46647f; }
            QListWidget { background:#102031; border:1px solid #2d475d; padding:3px; }
            QListWidget::item { padding:0; border:0; border-radius:4px; }
            QListWidget::item:hover { background:#192f43; }
            QListWidget::item:selected { background:#1e405b; color:#ffffff; }
            QListWidget#variableGroups::item { padding:9px 8px; }
            QLabel { background:transparent; color:#edf6ff; }
            QLabel[secondary="true"] { color:#b1c9dd; font-size:12px; }
            QComboBox:editable { padding-right:6px; }
            QComboBox:editable::drop-down { width:0; border:0; }
            QComboBox:editable::down-arrow { image:none; width:0; height:0; }
            QLabel[token="true"] { color:#86e4d4; font-family:Consolas; }
            QPushButton { padding:3px 9px; min-height:21px; }
            QPushButton#insertComparison { background:#76c7fc; color:#0b2335; font-weight:600; }
            QPushButton#insertComparison:disabled { background:#263849; color:#8da6bb; }
        )");
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(12,12,12,10);
        layout->setSpacing(10);
        auto* top = new QHBoxLayout;
        search_ = new QLineEdit;
        search_->setObjectName("variableSearch");
        search_->setClearButtonEnabled(true);
        search_->setPlaceholderText(tr("Search variables or descriptions"));
        search_->setAccessibleName(tr("Search variables"));
        top->addWidget(search_, 1);
        auto* close = new QPushButton(tr("Close"));
        close->setAutoDefault(false);
        connect(close, &QPushButton::clicked, this, &QDialog::reject);
        top->addWidget(close);
        layout->addLayout(top);

        auto* body = new QHBoxLayout;
        groups_ = new QListWidget;
        groups_->setObjectName("variableGroups");
        groups_->setAccessibleName(tr("Categories"));
        groups_->setFixedWidth(128);
        groups_->setIconSize(QSize(17,17));
        groups_->addItem(tr("All"));
        const QPair<QString,int> categories[] = {
            {"Picture",22},{"Signal",5},{"States",0},{"Profiles",14},{"Subtitles",10},{"Event",7}
        };
        for (const auto& category : categories)
            if (std::any_of(rows_.cbegin(), rows_.cend(),
                [&](const Variable& r){return r.group == category.first;}))
                groups_->addItem(new QListWidgetItem(
                    SettingsNavigationIcons::create(category.second),category.first));
        groups_->setCurrentRow(0);
        body->addWidget(groups_);
        results_ = new QListWidget;
        results_->setObjectName("variableResults");
        results_->setAccessibleName(tr("Available variables"));
        results_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        results_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        results_->setMouseTracking(true);
        body->addWidget(results_, 1);
        layout->addLayout(body, 1);
        comparison_ = new QWidget;
        auto* cmp = new QHBoxLayout(comparison_);
        cmp->setContentsMargins(0,0,0,0);
        preview_ = new QLabel;
        preview_->setObjectName("variablePreview");
        preview_->setTextFormat(Qt::PlainText);
        preview_->setProperty("token",true);
        preview_->setWordWrap(true);
        preview_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        cmp->addWidget(preview_,1);
        op_ = new QComboBox;
        op_->setObjectName("variableOperator");
        op_->setFixedWidth(100);
        op_->setAccessibleName(tr("Comparison operator"));
        cmp->addWidget(op_);
        value_ = new QComboBox;
        value_->setObjectName("variableValue");
        value_->setAccessibleName(tr("Comparison value"));
        value_->setFixedWidth(172);
        value_->setInsertPolicy(QComboBox::NoInsert);
        cmp->addWidget(value_);
        apply_ = new QPushButton(tr("Insert comparison"));
        apply_->setObjectName("insertComparison");
        apply_->setAutoDefault(false);
        cmp->addWidget(apply_);
        layout->addWidget(comparison_);
        comparison_->hide();

        auto* footer = new QHBoxLayout;
        count_ = new QLabel;
        count_->setProperty("secondary",true);
        footer->addWidget(count_,1);
        auto* hint = new QLabel(command ? tr("Enter  Insert argument      Esc  Close") :
            tr("Enter  Insert variable      Esc  Close"));
        hint->setProperty("secondary",true);
        footer->addWidget(hint);
        layout->addLayout(footer);

        for (int i=0; i<rows_.size(); ++i) addRow(i,command);
        connect(groups_, &QListWidget::currentRowChanged, this, [this]{ filter(); });
        connect(search_, &QLineEdit::textChanged, this, [this]{
            if (!search_->text().isEmpty()) groups_->setCurrentRow(0);
            filter();
        });
        connect(results_, &QListWidget::itemClicked, this, [this](QListWidgetItem* item){
            commit(rows_[results_->row(item)].token());
        });
        connect(op_, &QComboBox::currentTextChanged, this, [this]{ updatePreview(); });
        connect(value_, &QComboBox::currentTextChanged, this, [this]{ updatePreview(); });
        connect(apply_, &QPushButton::clicked, this, [this]{ commit(preview_->text()); });
        search_->installEventFilter(this);
        results_->installEventFilter(this);
        filter();
        const QRect area = anchor->screen()->availableGeometry().adjusted(6,6,-6,-6);
        const QSize size = QSize(710,455).boundedTo(area.size());
        QPoint pos = anchor->mapToGlobal(QPoint(anchor->width(),anchor->height()+5));
        pos.rx() -= size.width();
        if (pos.y()+size.height() > area.bottom())
            pos.ry() -= size.height()+anchor->height()+10;
        pos.setX(qBound(area.left(),pos.x(),area.right()-size.width()+1));
        pos.setY(qBound(area.top(),pos.y(),area.bottom()-size.height()+1));
        setGeometry(QRect(pos,size));
        search_->setFocus();
    }

private:
    void addRow(int i, bool command)
    {
        const auto& r = rows_[i];
        auto* item = new QListWidgetItem(results_);
        item->setData(Qt::UserRole, r.key);
        item->setData(Qt::AccessibleTextRole, r.name + ". " + r.description + " " + r.token());
        auto* row = new QWidget;
        auto* column = new QVBoxLayout(row);
        column->setContentsMargins(11,7,11,7);
        column->setSpacing(3);
        auto* title = new QHBoxLayout;
        auto* name = new QLabel;
        name->setTextFormat(Qt::PlainText);
        name->setText(r.name);
        name->setStyleSheet("font-weight:600");
        title->addWidget(name,1);
        auto* code = new QLabel(r.token());
        code->setProperty("token",true);
        title->addWidget(code);
        column->addLayout(title);
        auto* line = new QHBoxLayout;
        auto* description = new QLabel(r.description);
        description->setProperty("secondary",true);
        description->setWordWrap(true);
        line->addWidget(description,1);
        column->addLayout(line);
        auto button = [this](const QString& text) {
            auto* b = new QPushButton(text);
            b->setAutoDefault(false);
            b->setStyleSheet("QPushButton { background:#19374e; border:1px solid #42677e; "
                "color:#cfebff; border-radius:4px; font-size:12px; }"
                "QPushButton:hover { background:#245376; border-color:#7dcaff; }");
            return b;
        };
        if (!command)
        {
            const bool quick = !r.choices.isEmpty() && r.choices.size() <= 3 &&
                std::all_of(r.choices.cbegin(), r.choices.cend(),
                    [](const auto& pair){return pair.second.size() <= 16;});
            if (quick)
            {
                auto* shortcuts = new QHBoxLayout;
                for (const auto& pair : r.choices)
                {
                    const QString quoted = literal(r, pair.first);
                    if (quoted.isEmpty()) continue;
                    const auto expression = r.token() + " == " + quoted;
                    auto* b = button("= " + QString(pair.second).replace("&","&&"));
                    b->setToolTip(expression);
                    b->setObjectName("variableQuick." + r.key + "." + pair.first);
                    connect(b, &QPushButton::clicked, this, [this,expression]{ commit(expression); });
                    shortcuts->addWidget(b);
                }
                shortcuts->addStretch();
                column->addLayout(shortcuts);
            }
            else
            {
                auto* b = button(tr("Compare..."));
                b->setObjectName("variableCompare." + r.key);
                line->addWidget(b);
                connect(b, &QPushButton::clicked, this, [this,i]{ compare(i); });
            }
        }
        const int available = 500;
        if (title->minimumSize().width() > available-22)
        {
            title->removeWidget(code);
            column->insertWidget(1,code);
            code->setWordWrap(true);
            name->setWordWrap(true);
        }
        item->setSizeHint(QSize(0,qMax(column->sizeHint().height(),column->heightForWidth(available))));
        results_->setItemWidget(item,row);
    }

    void filter()
    {
        comparison_->hide();
        comparing_ = -1;
        const QString query = search_->text().trimmed();
        int first = -1, count = 0;
        for (int i=0; i<rows_.size(); ++i)
        {
            const auto& r = rows_[i];
            const auto matches = [&](const QString& s){ return s.contains(query,Qt::CaseInsensitive); };
            bool visible = (groups_->currentRow() == 0 || groups_->currentItem()->text() == r.group) &&
                (query.isEmpty() || matches(r.name) || matches(r.token()) || matches(r.description) ||
                    matches(r.group) || std::any_of(r.choices.cbegin(),r.choices.cend(),
                        [&](const auto& c){return matches(c.first) || matches(c.second);}));
            results_->item(i)->setHidden(!visible);
            if (!visible) continue;
            if (first == -1) first = i;
            ++count;
        }
        results_->setCurrentRow(first);
        results_->scrollToTop();
        count_->setText(count == 0 ? tr("No matching variables") :
            count == 1 ? tr("1 variable") : tr("%1 variables").arg(count));
    }

    void compare(int i)
    {
        results_->setCurrentRow(i);
        const auto& r = rows_[i];
        comparing_ = i;
        const QSignalBlocker opBlock(op_), valueBlock(value_);
        op_->clear();
        if (r.type == Type::Number)
            op_->addItems({">=", "<=", "==", "!=", ">", "<"});
        else
        {
            op_->addItems({"==","!="});
            if (r.key != "key" && r.type == Type::Text) op_->addItem("~=");
        }
        value_->clear();
        value_->setEditable(r.choices.isEmpty());
        for (const auto& pair : r.choices) value_->addItem(pair.second, pair.first);
        if (value_->isEditable())
        {
            value_->lineEdit()->setPlaceholderText(r.type == Type::Number ? tr("Number") : tr("Value"));
            value_->setEditText({});
            if (r.key.endsWith("source_aspect")) value_->setEditText("2.30");
            value_->lineEdit()->selectAll();
        }
        comparison_->show();
        apply_->setDefault(true);
        updatePreview();
        value_->setFocus();
    }

    void updatePreview()
    {
        if (comparing_ < 0) return;
        const auto& r = rows_[comparing_];
        const auto raw = value_->isEditable() ? value_->currentText() : value_->currentData().toString();
        const auto formatted = literal(r, raw);
        const auto expr = r.token() + " " + op_->currentText() + " " + formatted;
        std::string error;
        double number = 0;
        const bool valid = !raw.trimmed().isEmpty() && !formatted.isEmpty() &&
            (r.type != Type::Number || DisplayRuleExpression::ParseNumber(raw.toStdString(), number)) &&
            DisplayRuleExpression::Expression().Compile(expr.toStdString(), error, true);
        preview_->setText(expr);
        apply_->setEnabled(valid);
        apply_->setToolTip(valid ? QString() : (r.type == Type::Number ?
            tr("Enter a number or a fraction, such as 24000/1001.") : tr("Enter a valid comparison value.")));
    }

    void commit(const QString& text)
    {
        accept();
        insert_(text);
    }

    bool eventFilter(QObject* obj, QEvent* event) override
    {
        if (event->type() == QEvent::KeyPress)
        {
            const int key = static_cast<QKeyEvent*>(event)->key();
            if (key == Qt::Key_Return || key == Qt::Key_Enter)
            {
                const int index = results_->currentRow();
                if (index >= 0) commit(rows_[index].token());
                return true;
            }
            if (obj == search_ && (key == Qt::Key_Up || key == Qt::Key_Down))
            {
                const int delta = key == Qt::Key_Up ? -1 : 1;
                for (int i=results_->currentRow()+delta; i>=0 && i<results_->count(); i+=delta)
                    if (!results_->item(i)->isHidden()) { results_->setCurrentRow(i); break; }
                return true;
            }
        }
        return QDialog::eventFilter(obj,event);
    }

    QList<Variable> rows_;
    std::function<void(QString)> insert_;
    QLineEdit* search_;
    QListWidget *groups_, *results_;
    QWidget* comparison_;
    QLabel *count_, *preview_;
    QComboBox *op_, *value_;
    QPushButton* apply_;
    int comparing_ = -1;
};
constexpr int triggerWidth = 44;
constexpr int inset = 4;
constexpr int reservedWidth = triggerWidth + 2 * inset;

class RuleEditor final : public QPlainTextEdit
{
public:
    RuleEditor()
    {
        setMinimumHeight(72);
        setMaximumHeight(96);
        // Limit visible height only. A block limit disables undo and truncates pasted rules.
        // Keep wrapped text and the caret in the viewport. The native scroll
        // bar occupies its own space outside this margin.
        setViewportMargins(0, 0, reservedWidth, 0);
    }
};

class VariableTrigger final : public QPushButton
{
public:
    explicit VariableTrigger(QWidget* editor)
        : QPushButton(QStringLiteral("${}"), editor)
    {
        setObjectName(editor->objectName() + ".insertVariable");
        setAccessibleName(tr("Insert Variable"));
        setToolTip(tr("Insert Variable (Ctrl+Space)"));
        setCursor(Qt::PointingHandCursor);
        setAutoDefault(false);
        setProperty("variableTrigger", true);
        setStyleSheet(R"(
            QPushButton[variableTrigger="true"] {
                min-height: 0; padding: 0 14px 0 3px; font-size: 14px; font-weight: 600;
                background: transparent; color: #8ecffc;
                border: 1px solid transparent; border-radius: 4px;
            }
            QPushButton[variableTrigger="true"]:hover { color: #def4ff; background: #203f57; }
            QPushButton[variableTrigger="true"]:focus { border-color: #58a8d9; }
            QPushButton[variableTrigger="true"]:pressed { background: #204661; }
            QPushButton[variableTrigger="true"]:disabled { color: #768da0; }
        )");
        setFixedSize(triggerWidth, 24);
        if (auto* line = qobject_cast<QLineEdit*>(editor))
        {
            auto margins = line->textMargins();
            margins.setRight(margins.right() + reservedWidth);
            line->setTextMargins(margins);
            line->installEventFilter(this);
            place(line);
        }
        else
        {
            auto* viewport = static_cast<QPlainTextEdit*>(editor)->viewport();
            viewport->installEventFilter(this);
            place(viewport);
        }
    }

private:
    void place(QWidget* watched)
    {
        if (watched == parentWidget())
            move(watched->width() - width() - inset, (watched->height() - height()) / 2);
        else
            move(watched->geometry().right() + 1 + inset, inset);
    }

    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::Resize || event->type() == QEvent::Move ||
            event->type() == QEvent::Show)
            place(static_cast<QWidget*>(watched));
        return QPushButton::eventFilter(watched, event);
    }

    void paintEvent(QPaintEvent* event) override
    {
        QPushButton::paintEvent(event);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(palette().buttonText().color(), 1.4, Qt::SolidLine,
            Qt::RoundCap, Qt::RoundJoin));
        painter.translate(width() - 9, height() / 2);
        const QPointF points[] = {{-3.5, -1.5}, {0, 2}, {3.5, -1.5}};
        painter.drawPolyline(points, 3);
    }
};
}

QPlainTextEdit* ConfigEditorWindow::createRuleEditor(const QString& name, bool toneMapping,
    QListWidget* events, QCheckBox* startup)
{
    auto* rule = new RuleEditor;
    rule->setObjectName(name);
    attachVariableButton(rule, toneMapping, events, startup);
    return rule;
}

void ConfigEditorWindow::attachVariableButton(QWidget* editor, bool toneMapping,
    QListWidget* events, QCheckBox* startup)
{
    auto* button = new VariableTrigger(editor);
    auto* command = qobject_cast<QLineEdit*>(editor);
    if (command)
    {
        auto refresh = [command,button]{
            std::string path, args;
            const bool valid = RendererProfileConfig::ParseTargetActionRun(
                command->text().toStdString(),path,args);
            button->setEnabled(valid);
            button->setToolTip(valid ? tr("Insert Variable (Ctrl+Space)") :
                tr("Enter the executable path first."));
        };
        connect(command,&QLineEdit::textChanged,button,refresh);
        refresh();
    }
    auto* shortcut = new QShortcut(QKeySequence("Ctrl+Space"),editor);
    shortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(shortcut,&QShortcut::activated,button,&QPushButton::click);
    connect(button,&QPushButton::clicked,this,[=]{
        auto* rule = qobject_cast<QPlainTextEdit*>(editor);
        const auto cursor = rule ? rule->textCursor() : QTextCursor();
        const int start = command ? (command->hasSelectedText() ?
            command->selectionStart() : command->cursorPosition()) : 0;
        const int length = command ? int(command->selectedText().size()) : 0;
        auto insert = [=](QString text){
            if (command)
            {
                const QString line = command->text();
                int end = 0;
                while (end < line.size() && line.at(end).isSpace()) ++end;
                while (end < line.size() && !line.at(end).isSpace()) ++end;
                // Never replace the executable, even when the user selected the entire line.
                const int first = start <= end ? int(line.size()) : start;
                const int count = start <= end ? 0 : length;
                command->setSelection(first,count);
                command->insert(spacedInsertion(line,first,first+count,text,true));
            }
            else
            {
                auto edit = cursor;
                const auto insertion = spacedInsertion(rule->toPlainText(),
                    edit.selectionStart(),edit.selectionEnd(),text,false);
                edit.beginEditBlock();
                edit.insertText(insertion);
                edit.endEditBlock();
                rule->setTextCursor(edit);
            }
            editor->setFocus();
        };
        // Screen and Zoom use the exact visible label, falling back to the
        // profile ID. A user-defined state comparison always uses its ID.
        const auto labels = [this](const QString& root){
            Choices choices;
            for (const auto& section : profileSections(root))
            {
                const QString id = section.compare(root,Qt::CaseInsensitive) == 0 ?
                    QStringLiteral("base") : section.section('.',-1).toLower();
                const auto label = value(section,"label");
                const auto name = label.isEmpty() ? id : label;
                choices.append({name,name});
            }
            return choices;
        };
        auto* picker = new VariablePicker(button,
            catalog(profileChoiceGroups(),toneMapping,events,startup,
                labels("vprenderer.viewport"),labels("vprenderer.zoom")),command!=nullptr,insert);
        picker->show();
    });
}
