#pragma once

#include "MotionConfig.h"

#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QToolButton>
#include <cmath>
#include <functional>
#include <vector>

// Reuse the Motion profile editor's choice binding. A preset item follows the
// selected mode, even where a fixed override currently gives the same result.
// Only user edits (including Reset) may write settings.
class FilmFiProcessingEditor final : public QObject
{
public:
    template<class AddChoice>
    FilmFiProcessingEditor(QFormLayout* form, QToolButton* heading, AddChoice addChoice)
        : QObject(form), form_(form), heading_(heading)
    {
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        const auto add=[&](MotionConfig::Control control, const QString& label,
                           const QStringList& names, const QString& hint) {
            const char* key=MotionConfig::AdvancedKeys[control];
            QStringList choices{"preset"};
            for(const auto* value:MotionConfig::AdvancedChoices[control])
                if(value)choices.append(QString::fromLatin1(value));
            Q_ASSERT(names.size()+1==choices.size());
            auto* combo=addChoice(label,QString::fromLatin1(key),choices,false);
            combo->setToolTip(hint);
            combo->setAccessibleDescription(hint);
            combo->setMinimumWidth(combo->fontMetrics().horizontalAdvance(tr("Preset \u00b7 5 samples"))+40);
            for(int i=0;i<names.size();++i)combo->setItemText(i+1,names.at(i));
            rows_.push_back({key,combo});
            return combo;
        };
        add(MotionConfig::Samples,tr("Sample pattern"),
            {tr("3 samples"),tr("5 samples")},
            tr("Keep the original at the center. Use two estimates at half a frame or four at quarter and three-quarter frames."));
        add(MotionConfig::Camera,tr("Camera weighting"),{tr("Off"),tr("Adaptive")},
            tr("Reduce the blend when local motion differs from the camera pan. The blend limit stays independent."));
        add(MotionConfig::Sensitivity,tr("Pan sensitivity"),
            {tr("Low"),tr("Normal"),tr("High")},tr("Higher sensitivity responds to slower camera motion."));
        add(MotionConfig::Limit,tr("Generated limit"),{tr("50%"),tr("65%")},
            tr("Maximum generated share at 100% Strength. Reducing Strength returns more of the original frame."));
        const QStringList labels={tr("Low"),tr("Normal"),tr("High")};
        add(MotionConfig::Ghost,tr("Ghost suppression"),labels,
            tr("Higher suppression keeps more of the real image when a motion estimate disagrees with it."));
        add(MotionConfig::Graphics,tr("Static graphics"),labels,
            tr("Higher protection requires more change in the source before blending stationary graphics."));
        analysis_=add(MotionConfig::Analysis,tr("Analysis width"),
            {tr("480 px"),tr("720 px"),tr("960 px"),tr("Adaptive")},
            tr("Motion analysis width at 4K. Higher resolution can preserve small objects and costs more GPU time. Output resolution stays unchanged."));
        add(MotionConfig::Retry,tr("Retry fast motion"),{tr("Off"),tr("On")},
            tr("Retry a fast pair at 480 px if the 960 px pass struggles. This can increase GPU work."));
        add(MotionConfig::PanLimit,tr("Pan correction limit"),
            {tr("0.05%"),tr("0.10%"),tr("0.15%")},
            tr("Maximum correction as a fraction of picture width. At 4K, 0.15% is 5.76 pixels."));
        add(MotionConfig::Spacing,tr("Exposure spacing"),
            {tr("Standard (1/8)"),tr("Narrow (1/16)")},
            tr("Distance from the center to either side sample as a fraction of the interval between anchors."));
        auto* bar=new QWidget;
        bar->setAccessibleName(tr("Maximum sample contributions"));
        weights_=new QHBoxLayout(bar);
        weights_->setContentsMargins(0,0,0,0);
        weights_->setSpacing(2);
        for(int i=0;i<5;++i) {
            auto* part=new QWidget;
            part->setFixedHeight(8);
            part->setStyleSheet(i==2?"background-color: #63d6ab;":"background-color: #62c6ff;");
            weights_->addWidget(part);
        }
        form->addRow(bar);
        mix_=new QLabel;
        mix_->setObjectName("config.motion.processingPreview");
        mix_->setWordWrap(true);
        mix_->setTextFormat(Qt::PlainText);
        form->addRow(mix_);
        reset_=new QPushButton(tr("Reset to preset"));
        reset_->setObjectName("config.motion.processingReset");
        reset_->setToolTip(tr("Clear all advanced overrides for this profile, including inactive modes. Keep Strength and refresh preferences."));
        form->addRow(reset_);
        connect(reset_,&QPushButton::clicked,this,[this] {
            for(const auto& row:rows_)row.widget->setCurrentIndex(row.widget->findData("preset"));
        });
    }

    void onEdited(const std::function<void()>& changed)
    {
        for(const auto& row:rows_)
            connect(row.widget,qOverload<int>(&QComboBox::currentIndexChanged),this,[changed]{changed();});
    }

    void refresh(bool enabled, const QString& mode, int strength, QLabel* strengthHelp)
    {
        heading_->parentWidget()->setVisible(enabled);
        if(!enabled)return;
        MotionConfig::Settings preset;
        preset.filmFi=true;
        preset.filmFiStrength=strength;
        preset.filmFiSports=mode!="false";
        preset.filmFiSportsFps=(mode=="60" || MotionConfig::NativeVariant(mode.toStdString()))?60:mode=="20"?20:30;
        if(mode!="false" && mode!="60" && mode!="30" && mode!="20")
            preset.filmFiSportsMode=mode.toStdString();
        auto effective=preset;
        bool custom=false;
        for(const auto& row:rows_) {
            const auto value=row.widget->currentData().toString();
            if(!value.isEmpty() && value!="preset") {
                effective.SetAdvanced(row.key,value.toStdString());
                custom=true;
            }
        }
        const bool native=effective.Native60();
        const bool adaptive=effective.AdvancedValue("filmfi_analysis")=="adaptive";
        const auto visible=[&](const std::string& key) {
            if(key=="filmfi_analysis")return mode!="adaptive";
            if(key=="filmfi_retry")return adaptive;
            if(key=="filmfi_pan_limit")return mode=="pan";
            if(key=="filmfi_spacing")return mode=="subframe";
            if(key=="filmfi_graphics")return effective.GuardGraphics();
            if(key=="filmfi_sensitivity")return effective.AdaptiveExposure();
            return native;
        };
        for(const auto& row:rows_) {
            auto* combo=row.widget;
            const QSignalBlocker block(combo);
            form_->setRowVisible(combo->parentWidget(),visible(row.key));
            const auto value=QString::fromStdString(preset.AdvancedValue(row.key));
            const int which=combo->findData(value);
            combo->setItemText(combo->findData("preset"),which<0 ? tr("Preset") :
                tr("Preset \u00b7 %1").arg(combo->itemText(which)));
        }
        // Preserve a Film override across mode changes without promising an
        // adaptive network on the fixed-width Sports / Native paths.
        const int automatic=analysis_->findData("adaptive");
        if(auto* model=qobject_cast<QStandardItemModel*>(analysis_->model())) {
            const QSignalBlocker block(analysis_);
            model->item(automatic)->setEnabled(!effective.filmFiSports);
            analysis_->setItemText(automatic,effective.filmFiSports?tr("720 px (Adaptive in Film)"):tr("Adaptive"));
        }
        heading_->setText(custom ? tr("Advanced processing \u00b7 Custom") : tr("Advanced processing"));
        reset_->setEnabled(custom);
        form_->setRowVisible(weights_->parentWidget(),native);
        if(native) {
            const int generated=qRound(effective.NativeSideWeight()*20000.);
            const double total=generated/100.;
            const int count=effective.FiveSamples()?4:2;
            for(int i=0;i<5;++i) {
                weights_->itemAt(i)->widget()->setVisible(count==4 || (i>=1 && i<=3));
                weights_->setStretch(i,i==2?(10000-generated)*count:generated);
            }
            strengthHelp->setText(tr("Each output retains at least %1% of the original. The %2 motion samples contribute up to %3% each (%4% total).")
                .arg(100.-total).arg(count).arg(total/count).arg(total));
            mix_->setText(tr("At maximum effect, the center contributes %1% and each of the %2 samples contributes %3%.")
                .arg(100.-total).arg(count).arg(total/count) +
                (effective.AdaptiveExposure()?tr(" Camera weighting reduces this away from the pan."):QString()));
            weights_->parentWidget()->setAccessibleDescription(mix_->text());
        } else if(!effective.filmFiSports) {
            mix_->setText(tr("At %1% Strength, a midpoint moves %2% of the way to the next source frame.")
                .arg(strength).arg(strength*.5));
        } else {
            mix_->setText(tr("On a processed frame, the mix is %1% processed and %2% original.")
                .arg(strength).arg(100-strength));
        }
        if(adaptive)mix_->setText(mix_->text()+tr(" Adaptive analysis uses 960 and 480 px at 4K."));
    }

private:
    struct Row { const char* key; QComboBox* widget; };
    std::vector<Row> rows_;
    QFormLayout* form_;
    QToolButton* heading_;
    QComboBox* analysis_;
    QHBoxLayout* weights_;
    QLabel* mix_;
    QPushButton* reset_;
};
