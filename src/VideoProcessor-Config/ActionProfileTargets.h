#pragma once

#include <QComboBox>
#include <QSignalBlocker>
#include <QSet>
#include <QHBoxLayout>
#include <QPushButton>
#include <QStandardItemModel>
#include <QVBoxLayout>
#include <functional>

struct ProfileChoiceGroup
{
    QString id;
    QString label;
    QList<QPair<QString, QString>> choices;
    bool multiSelection = false;
};

// Keep configured identifiers visible while editing, even if the referenced
// profile has been removed. Validation can then identify the missing target.
class ActionProfileTargets final : public QWidget
{
public:
    explicit ActionProfileTargets(std::function<QList<ProfileChoiceGroup>()> groups)
        : groups_(std::move(groups))
    {
        setObjectName("config.actions.targets");
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        rows_ = new QVBoxLayout;
        layout->addLayout(rows_);
        add_ = new QPushButton(tr("+ Add profile"));
        add_->setObjectName("config.actions.addTarget");
        layout->addWidget(add_, 0, Qt::AlignLeft);
        connect(add_, &QPushButton::clicked, this, [this]{ appendFirstAvailable(); });
    }
    std::function<void(const QString&)> edited;

    void load(const QString& text)
    {
        for (const auto& row : entries_) { rows_->removeWidget(row.host); delete row.host; }
        entries_.clear();
        catalog_ = groups_();
        for (const auto& target : text.split(',', Qt::SkipEmptyParts))
        {
            const int equals = target.indexOf('=');
            const QString group = target.left(equals).trimmed().toLower();
            append(group, equals < 0 ? QString() : target.mid(equals+1).trimmed().toLower());
        }
        updateAvailability();
    }
    void appendFirstAvailable()
    {
        for (const auto& group : catalog_)
        {
            const QString next = nextProfile(group);
            if (next.isEmpty()) continue;
            append(group.id, next);
            notify();
            return;
        }
    }
    QString value() const
    {
        QStringList targets;
        for (const auto& row : entries_)
            targets << row.group->currentData().toString() + '=' + row.profile->currentData().toString();
        return targets.join(',');
    }
private:
    struct Row { QWidget* host; QComboBox* group; QComboBox* profile; };
    QList<Row> entries_;
    std::function<QList<ProfileChoiceGroup>()> groups_;
    QList<ProfileChoiceGroup> catalog_;
    QVBoxLayout* rows_;
    QPushButton* add_;

    bool used(const QString& id) const
    {
        for (const auto& row : entries_)
            if (row.group->currentData().toString() == id) return true;
        return false;
    }
    QString nextProfile(const ProfileChoiceGroup& group) const
    {
        if (!used(group.id)) return group.choices.front().first;
        if (!group.multiSelection) return {};
        QSet<QString> selected;
        for (const auto& row : entries_)
            if (row.group->currentData().toString() == group.id)
                selected.insert(row.profile->currentData().toString());
        if (selected.contains(group.choices.front().first)) return {};
        for (const auto& choice : group.choices)
            if (choice.first != group.choices.front().first && !selected.contains(choice.first)) return choice.first;
        return {};
    }
    void updateAvailability()
    {
        bool available = false;
        for (const auto& group : catalog_) available |= !nextProfile(group).isEmpty();
        add_->setEnabled(available);
        for (const auto& row : entries_)
        {
            auto* model = qobject_cast<QStandardItemModel*>(row.group->model());
            for (int i=0; i<row.group->count(); ++i)
                {
                const QString id = row.group->itemData(i).toString();
                bool selectable = i == row.group->currentIndex() || !used(id);
                for (const auto& group : catalog_)
                    if (group.id == id && !nextProfile(group).isEmpty()) selectable = true;
                model->item(i)->setEnabled(selectable);
            }
        }
    }
    void notify()
    {
        updateAvailability();
        if (edited) edited(value());
    }
    static void selectId(QComboBox* box, const QString& id)
    {
        if (id.isEmpty()) return;
        int index = box->findData(id);
        if (index < 0) { box->addItem(id, id); index = box->count()-1; }
        box->setCurrentIndex(index);
    }
    void populate(Row row, const QString& selected)
    {
        const QSignalBlocker blocker(row.profile);
        row.profile->clear();
        for (const auto& group : catalog_)
            if (group.id == row.group->currentData())
                for (const auto& choice : group.choices) row.profile->addItem(choice.second, choice.first);
        selectId(row.profile, selected);
    }
    void append(const QString& groupId, const QString& profileId)
    {
        Row row{new QWidget, new QComboBox, new QComboBox};
        auto* layout = new QHBoxLayout(row.host);
        layout->setContentsMargins(0, 0, 0, 0);
        row.group->setObjectName("config.actions.targetGroup");
        row.profile->setObjectName("config.actions.targetProfile");
        row.group->setAccessibleName(tr("Profile group"));
        row.profile->setAccessibleName(tr("Target profile"));
        for (const auto& group : catalog_) row.group->addItem(group.label, group.id);
        selectId(row.group, groupId);
        populate(row, profileId);
        layout->addWidget(row.group, 1);
        layout->addWidget(row.profile, 2);
        auto* remove = new QPushButton(tr("Remove"));
        layout->addWidget(remove);
        rows_->addWidget(row.host);
        entries_.append(row);
        connect(row.group, qOverload<int>(&QComboBox::currentIndexChanged), row.host, [this, row]{ populate(row, {}); notify(); });
        connect(row.profile, qOverload<int>(&QComboBox::currentIndexChanged), row.host, [this]{ notify(); });
        connect(remove, &QPushButton::clicked, row.host, [this, row]
        {
            entries_.removeIf([row](const Row& entry){ return entry.host == row.host; });
            rows_->removeWidget(row.host);
            row.host->hide();
            row.host->deleteLater();
            notify();
        });
    }
};
