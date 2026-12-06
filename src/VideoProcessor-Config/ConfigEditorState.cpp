#include "ConfigEditorWindow.h"
#include "ActionProfileTargets.h"
#include "AdaptiveWorkspace.h"
#include <ConfigEditorCore.h>
#include <RendererProfileConfig.h>
#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QRegularExpression>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTableWidget>

namespace
{
QString stateIdentifier(QString label)
{
    label = label.trimmed().toLower();
    label.replace(QRegularExpression("[^a-z0-9_]+"), "_");
    if (label.isEmpty() || !label.front().isLetter()) label.prepend("state_");
    return label;
}

QString askName(QWidget* parent, const QString& title, const QStringList& existingIds, int maxLength)
{
    QString text;
    for (;;)
    {
        bool accepted = false;
        text = QInputDialog::getText(parent, title, QObject::tr("Name"), QLineEdit::Normal, text, &accepted).trimmed();
        if (!accepted) return {};
        const QString id = stateIdentifier(text);
        if (!text.isEmpty() && id.size() <= maxLength && !existingIds.contains(id, Qt::CaseInsensitive))
            return text;
        QMessageBox::warning(parent, title, QObject::tr("Choose a unique name that produces an identifier of %1 characters or fewer.").arg(maxLength));
    }
}

QString shortId(const QString& section)
{
    return section.section('.', -1).toLower();
}

QPushButton* stateButton(const QString& text, const QString& suffix)
{
    auto* button = new QPushButton(text);
    button->setObjectName("config.state." + suffix);
    return button;
}
}

QList<ProfileChoiceGroup> ConfigEditorWindow::profileChoiceGroups() const
{
    QList<ProfileChoiceGroup> result;
    const auto add = [&](QString id, QString label, QString root, const char* shaderType, bool multiSelection)
    {
        ProfileChoiceGroup group{id, label, {}, multiSelection};
        for (const auto& section : profileSections(root))
        {
            const bool base = section.compare(root, Qt::CaseInsensitive) == 0;
            if (id.startsWith("state.") && base) continue;
            if (shaderType && !base && value(section, "shader_type").compare(QString::fromLatin1(shaderType), Qt::CaseInsensitive)) continue;
            const QString profile = base ? QStringLiteral("base") : shortId(section);
            const QString name = value(section, "label", base ? tr("Base") : section.mid(root.size()+1).replace('_', ' '));
            if (base) group.choices.prepend({profile, name});
            else group.choices.append({profile, name});
        }
        // Older configurations declare the profile order explicitly.
        if (group.choices.isEmpty() && !id.startsWith("state."))
        {
            const auto members = RendererProfileConfig::SplitNames(value("profile_groups." + id, "profiles").toStdString());
            for (const std::string& member : members)
            {
                const QString profile = QString::fromStdString(member);
                group.choices.append({profile, value("profiles." + id + '.' + profile, "label", profile)});
            }
        }
        if (!group.choices.isEmpty()) result.push_back(group);
    };
    const QMap<QString, QString> titles{{"display", tr("VP Renderer")}, {"viewport", tr("Screen Config")},
        {"color", tr("Color Config")}, {"nls", "NLS"}, {"lldv", "LLDV"}, {"input", tr("Input processing")},
        {"standard_shaders", tr("Standard shaders")}, {"output_display", tr("Output display")}};
    for (const auto& def : ProfileGroups::Definitions())
    {
        if (!def.targetModel && !def.shader && value("profile_groups." + QString::fromLatin1(def.name), "profiles").isEmpty()) continue;
        const QString id = QString::fromLatin1(def.name);
        QString name = id;
        name[0] = name[0].toUpper();
        add(id, titles.value(id, name), QString::fromLatin1(def.section), def.expectedShaderType, def.multiSelection);
    }
    for (const auto& section : profileSections("state"))
        if (section.contains('.')) add(section.toLower(), value(section, "label", shortId(section)), section, nullptr, false);
    return result;
}

QWidget* ConfigEditorWindow::createStatePage()
{
    auto* tabs = new QTabWidget;
    tabs->setObjectName("config.state.tabs");
    tabs->setAccessibleName(tr("State configuration"));
    tabs->setProperty("statePages", true);
    if (auto* stack = tabs->findChild<QStackedWidget*>())
    {
        stack->setObjectName("pageViewport");
        stack->setAttribute(Qt::WA_StyledBackground);
    }
    auto* workspace = new AdaptiveProfileWorkspace;
    auto* selection = new QWidget;
    auto* pick = new QVBoxLayout(selection);
    pick->setContentsMargins(0,0,0,0);
    auto* add = stateButton(tr("+ Add state"), "add");
    auto* remove = stateButton(tr("Remove"), "remove");
    remove->setProperty("danger", true);
    auto* groups = new QListWidget;
    groups->setObjectName("config.state.groups");
    groups->setAccessibleName(tr("User-defined states"));
    pick->addWidget(add);
    pick->addWidget(remove);
    pick->addWidget(groups, 1);
    workspace->addWidget(createCard(tr("User-defined states"), tr("Add a state to track a selection using shortcuts."), selection));

    auto* details = new QWidget;
    auto* edit = new QVBoxLayout(details);
    edit->setContentsMargins(0,0,0,0);
    auto* name = new QLineEdit;
    name->setObjectName("config.state.name");
    name->setAccessibleName(tr("State name"));
    auto* variable = new QLineEdit;
    variable->setReadOnly(true);
    variable->setObjectName("config.state.variable");
    variable->setAccessibleName(tr("Variable for Actions"));
    auto* fields = new QFormLayout;
    fields->addRow(tr("Name"), name);
    fields->addRow(tr("Variable for Actions"), variable);
    edit->addLayout(fields);
    auto* values = new QTableWidget(0, 2);
    values->setObjectName("config.state.values");
    values->setAccessibleName(tr("State values and shortcuts"));
    values->setHorizontalHeaderLabels({tr("Value"),tr("Shortcut")});
    values->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    values->verticalHeader()->hide();
    values->setSelectionBehavior(QAbstractItemView::SelectRows);
    edit->addWidget(values);
    auto* buttons = new QHBoxLayout;
    auto* addValue = stateButton(tr("+ Add value"), "addValue");
    auto* removeValue = stateButton(tr("Remove value"), "removeValue");
    buttons->addWidget(addValue);
    buttons->addWidget(removeValue);
    buttons->addStretch();
    edit->addLayout(buttons);
    auto* def = new QComboBox;
    def->setObjectName("config.state.default");
    def->setAccessibleName(tr("Default state value"));
    auto* defaults = new QFormLayout;
    defaults->addRow(tr("Default value"), def);
    edit->addLayout(defaults);
    workspace->addWidget(createCard(tr("State details"),
        tr("Type a shortcut next to a value, then click Apply. Actions can read each value ID."), details));
    tabs->addTab(workspace, tr("User-defined states"));
    auto* policies = new QWidget;
    auto* policyLayout = new QGridLayout(policies);
    policyLayout->setContentsMargins(0,0,0,0);
    auto* policyPage = new QWidget;
    auto* policyHost = new QVBoxLayout(policyPage);
    policyHost->addWidget(createCard(tr("Startup selections"), tr("Choose how each configured group starts a new VP session."), policies));
    policyHost->addStretch();
    tabs->addTab(policyPage, tr("Startup selections"));
    const auto fillPolicies = [this, policyLayout]
    {
        while (auto* item = policyLayout->takeAt(0)) { delete item->widget(); delete item; }
        const QStringList headings{tr("Profile group"), tr("Group default"), tr("At startup")};
        for (int col=0; col<headings.size(); ++col) policyLayout->addWidget(new QLabel(headings[col]), 0, col);
        int row = 1;
        for (const auto& group : profileChoiceGroups())
        {
            auto* choice = new QComboBox;
            choice->setObjectName("config.state.policy." + group.id);
            choice->setAccessibleName(tr("%1 at startup").arg(group.label));
            choice->addItem(tr("Remember last selection"), true);
            choice->addItem(tr("Use group default"), false);
            const bool persist = remembersSelection(group.id);
            choice->setCurrentIndex(persist ? 0 : 1);
            QString defaultText = group.choices.front().second;
            const QString defaultRoot = group.id.startsWith("state.") ? group.id : "profile_groups." + group.id;
            const QString configuredDefault = value(defaultRoot, "default").toLower();
            if (configuredDefault == "auto") defaultText = tr("Automatic");
            for (const auto& entry : group.choices)
                if (entry.first == configuredDefault) defaultText = entry.second;
            policyLayout->addWidget(new QLabel(group.label), row, 0);
            policyLayout->addWidget(new QLabel(defaultText), row, 1);
            policyLayout->addWidget(choice, row++, 2);
            connect(choice, qOverload<int>(&QComboBox::currentIndexChanged), choice, [this, id=group.id, choice]
            {
                document_->SetKnown("profile_persistence", id.toStdString().c_str(), choice->currentData().toBool() ? "true" : "false");
                markDirty();
            });
        }
    };
    const auto groupSection = [groups] { return groups->currentItem() ? groups->currentItem()->data(Qt::UserRole).toString() : QString(); };
    const auto fillValues = [=]
    {
        const QString group = groupSection();
        const QSignalBlocker b1(name), b2(def), b3(values);
        details->setEnabled(!group.isEmpty());
        remove->setEnabled(!group.isEmpty());
        name->setText(value(group, "label", shortId(group)));
        variable->setText(group.isEmpty() ? QString() : "${" + group.toLower() + "}");
        values->setRowCount(0);
        def->clear();
        if (group.isEmpty()) return;
        for (const auto& section : profileSections(group))
        {
            if (!section.startsWith(group + '.', Qt::CaseInsensitive)) continue;
            const int row = values->rowCount();
            values->insertRow(row);
            const QString id = shortId(section);
            const QString label = value(section, "label", id);
            auto* item = new QTableWidgetItem(label);
            item->setData(Qt::UserRole, section);
            item->setToolTip(tr("Value ID for Actions: %1").arg(id));
            values->setItem(row, 0, item);

            auto* shortcut = new QLineEdit(value(section, "shortcut"));
            shortcut->setObjectName("config.state.shortcut." + id);
            shortcut->setAccessibleName(tr("Shortcut for %1").arg(label));
            shortcut->setPlaceholderText(tr("e.g. Ctrl+F8"));
            shortcut->setClearButtonEnabled(true);
            shortcut->setToolTip(tr("Type a shortcut such as Ctrl+F8. Clear the field to remove it."));
            values->setCellWidget(row, 1, shortcut);
            values->setRowHeight(row, qMax(values->rowHeight(row), shortcut->sizeHint().height()));
            connect(shortcut, &QLineEdit::textChanged, shortcut,
                [this, section = section.toStdString()](const QString& entered)
            {
                const QString chord = entered.trimmed();
                if (chord.isEmpty())
                    document_->RemoveKnown(section, "shortcut");
                else
                    document_->SetKnown(section, "shortcut", chord.toStdString());
                markDirty();
            });
            def->addItem(label, id);
        }
        const int index = def->findData(value(group, "default").toLower());
        if (index >= 0) def->setCurrentIndex(index);
        removeValue->setEnabled(values->rowCount()>0);
    };
    const auto fillGroups = [=](const QString& wanted)
    {
        const QSignalBlocker blocker(groups);
        groups->clear();
        int selected = 0;
        for (const auto& section : profileSections("state"))
        {
            if (!section.contains('.')) continue;
            auto* item = new QListWidgetItem(value(section, "label", shortId(section)), groups);
            item->setData(Qt::UserRole, section);
            if (wanted.compare(section, Qt::CaseInsensitive)==0) selected = groups->row(item);
        }
        groups->setCurrentRow(selected);
        fillValues();
    };
    connect(groups, &QListWidget::currentRowChanged, groups, fillValues);
    connect(add, &QPushButton::clicked, add, [=]
    {
        QStringList ids;
        for (const auto& section : profileSections("state")) ids << shortId(section);
        const QString label = askName(this, tr("Add state"), ids, 58);
        if (label.isEmpty()) return;
        const QString group = "state." + stateIdentifier(label);
        document_->SetKnown(group.toStdString(), "label", label.toStdString());
        fillGroups(group);
        markDirty();
    });
    connect(name, &QLineEdit::editingFinished, name, [=]
    {
        const QString group = groupSection(), label = name->text().trimmed();
        if (group.isEmpty()) return;
        if (label.isEmpty()) { fillValues(); return; }
        if (label == value(group,"label",shortId(group))) return;
        document_->SetKnown(group.toStdString(), "label", label.toStdString());
        groups->currentItem()->setText(label);
        markDirty();
    });
    connect(remove, &QPushButton::clicked, remove, [=]
    {
        const QString group = groupSection();
        if (group.isEmpty() || QMessageBox::question(this, tr("Remove state"), tr("Remove %1 and its values?").arg(name->text())) != QMessageBox::Yes) return;
        for (const auto& section : profileSections(group)) document_->RemoveSection(section.toStdString());
        document_->RemoveKnown("profile_persistence", group.toLower().toStdString().c_str());
        fillGroups({});
        markDirty();
    });
    connect(addValue, &QPushButton::clicked, addValue, [=]
    {
        const QString group = groupSection();
        if (group.isEmpty()) return;
        QStringList ids;
        for (int i=0; i<def->count(); ++i) ids << def->itemData(i).toString();
        const QString label = askName(this, tr("Add state value"), ids, 64);
        if (label.isEmpty()) return;
        const QString id = stateIdentifier(label), section = group + '.' + id;
        document_->SetKnown(section.toStdString(), "label", label.toStdString());
        if (ids.isEmpty()) document_->SetKnown(group.toStdString(), "default", id.toStdString());
        fillValues();
        values->selectRow(values->rowCount()-1);
        markDirty();
    });
    connect(removeValue, &QPushButton::clicked, removeValue, [=]
    {
        const int row = values->currentRow();
        if (row < 0) return;
        auto* item = values->item(row,0);
        if (QMessageBox::question(this,tr("Remove value"),tr("Remove %1?").arg(item->text())) != QMessageBox::Yes) return;
        const QString group = groupSection();
        document_->RemoveSection(item->data(Qt::UserRole).toString().toStdString());
        if (def->currentIndex() == row)
        {
            if (def->count() == 1) document_->RemoveKnown(group.toStdString(), "default");
            else document_->SetKnown(group.toStdString(), "default", def->itemData(row==0?1:0).toString().toStdString());
        }
        fillValues();
        markDirty();
    });
    connect(values, &QTableWidget::itemChanged, values, [=](QTableWidgetItem* item)
    {
        if (item->column() != 0) return;
        const QString text = item->text().trimmed();
        if (text.isEmpty()) { fillValues(); return; }
        const auto section = item->data(Qt::UserRole).toString().toStdString();
        document_->SetKnown(section, "label", text.toStdString());
        const int row = item->row();
        def->setItemText(row, text);
        if (auto* shortcut = values->cellWidget(row, 1))
            shortcut->setAccessibleName(tr("Shortcut for %1").arg(text));
        markDirty();
    });
    connect(def, qOverload<int>(&QComboBox::currentIndexChanged), def, [=](int index)
    {
        if (index < 0 || groupSection().isEmpty()) return;
        document_->SetKnown(groupSection().toStdString(), "default", def->itemData(index).toString().toStdString());
        markDirty();
    });
    connect(tabs, &QTabWidget::currentChanged, tabs, [fillPolicies](int i){ if (i==1) fillPolicies(); });
    connect(pages_, &QStackedWidget::currentChanged, tabs, [=](int){ if (tabs->isVisible() && tabs->currentIndex()==1) fillPolicies(); });
    fillGroups({});
    fillPolicies();
    return createPage(tr("State"), tr("Define named states and choose which selections VideoProcessor remembers."), tabs);
}
