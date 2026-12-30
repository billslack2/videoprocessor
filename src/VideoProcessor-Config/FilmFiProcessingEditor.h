#pragma once

#include "MotionConfig.h"

#include <QButtonGroup>
#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <functional>
#include <vector>

// Only the Presets pane reads a bundled mode. The editor copies its resolved
// values when the user first chooses Advanced or explicitly requests a reset.
class FilmFiProcessingEditor final : public QObject
{
    using Settings=MotionConfig::Settings;
    using Read=std::function<QString(const QString&)>;
    struct Row { const char* key; QComboBox* widget; };
    std::vector<Row> rows_;
    QFormLayout *top_, *form_;
    QComboBox *preset_, *cadence_, *midpoint_, *analysis_, *graphics_;
    QPushButton *presets_, *advanced_, *reset_;
    QHBoxLayout* weights_;
    QLabel *mix_, *nativeHelp_, *pairHelp_, *analysisHelp_;
    bool stored_=false;
    std::function<void()> save_;

    static void select(QComboBox* choice,const QString& item)
    {
        const QSignalBlocker block(choice);
        choice->setCurrentIndex(choice->findData(item));
    }
    QComboBox* choice(const char* key,const QString& title,const QStringList& values,
                     const QStringList& names,const QString& hint)
    {
        auto* combo=new QComboBox;
        combo->setObjectName(QStringLiteral("config.vprenderer.motion.")+QString::fromLatin1(key));
        combo->setAccessibleName(title);
        combo->setToolTip(hint);
        combo->setAccessibleDescription(hint);
        combo->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
        combo->setMinimumWidth(combo->fontMetrics().horizontalAdvance(tr("5 samples"))+48);
        Q_ASSERT(names.size()==values.size());
        for(int i=0;i<values.size();++i)combo->addItem(names.at(i),values.at(i));
        rows_.push_back({key,combo});
        return combo;
    }
    Settings presetSettings() const
    {
        const auto mode=preset_->currentData().toString();
        Settings s;
        s.filmFi=true;
        s.filmFiSports=mode!="false";
        s.filmFiSportsFps=(mode=="60" || MotionConfig::NativeVariant(mode.toStdString()))?60:mode=="20"?20:30;
        if(MotionConfig::SportsMode(mode.toStdString()))s.filmFiSportsMode=mode.toStdString();
        return s;
    }
    Settings effective() const
    {
        if(!manual())return presetSettings();
        Settings s;
        s.filmFi=true;
        for(const auto& r:rows_)if(MotionConfig::AdvancedSetting(r.key))
            s.SetAdvanced(r.key,r.widget->currentData().toString().toStdString());
        s.SetProcessing(cadence_->currentData().toString().toStdString(),
                        midpoint_->currentData().toString().toStdString());
        return s;
    }
    void seed(const Settings& s,const Read& read={})
    {
        const auto technique=s.SportsEffect();
        for(const auto& r:rows_) {
            const auto key=QString::fromLatin1(r.key);
            auto value=read?read(key).trimmed():QString();
            if(r.widget->findData(value)<0) {
                if(r.widget==cadence_)value=s.filmFiSports?QString::number(s.filmFiSportsFps):"film";
                else if(r.widget==midpoint_)value=technique=="pan" || technique=="subframe"?
                    QString::fromStdString(technique):QStringLiteral("single");
                else value=QString::fromStdString(s.AdvancedValue(r.key));
            }
            select(r.widget,value);
        }
    }
    void normalize()
    {
        const bool fixed=requiresFixedWidth();
        if(fixed && analysis_->currentData()=="adaptive")select(analysis_,"720");
        if(needsGuard() && graphics_->currentData()=="off")select(graphics_,"normal");
    }
    bool requiresFixedWidth() const
    {
        const auto cadence=cadence_->currentData();
        return cadence!="film" && (cadence!="30" || midpoint_->currentData()!="single");
    }
    bool needsGuard() const
    {
        const auto s=effective();
        return manual() && (s.AdaptiveExposure() || s.FiveSamples());
    }
public:
    FilmFiProcessingEditor(QFormLayout* top,QComboBox* preset,QFormLayout* form)
        : QObject(form),top_(top),form_(form),preset_(preset)
    {
        auto* toggle=new QWidget;
        auto* toggles=new QHBoxLayout(toggle);
        toggles->setContentsMargins(0,0,0,0);
        toggles->setSpacing(6);
        auto* group=new QButtonGroup(toggle);
        const auto button=[&](bool advanced) {
            auto* b=new QPushButton(advanced?tr("Advanced"):tr("Presets"));
            b->setAccessibleName(advanced?tr("Advanced FilmFI processing"):tr("FilmFI presets"));
            b->setObjectName(advanced?"config.motion.processing.advanced":"config.motion.processing.preset");
            b->setCheckable(true);
            b->setAutoDefault(false);
            b->setStyleSheet(QStringLiteral(
                "QPushButton { color: #b9c9d9; background: #0b1520; border: 1px solid #3a5368; border-radius: 5px; }"
                "QPushButton:hover { border-color: #62c6ff; }"
                "QPushButton:checked { background: #285176; border-color: #73b9ec; color: white; font-weight: 700; }"
                "QPushButton:focus { border: 2px solid #f4faff; }"));
            group->addButton(b);
            toggles->addWidget(b,1);
            return b;
        };
        presets_=button(false);
        advanced_=button(true);
        presets_->setChecked(true);
        top_->insertRow(0,tr("Processing"),toggle);
        cadence_=choice("filmfi_cadence",tr("Cadence"),
            {"film","60","30","20"},
            {tr("Film interpolation"),tr("60 fps \u00b7 every frame"),tr("30 fps \u00b7 every second frame"),tr("20 fps \u00b7 every third frame")},
            tr("Film converts progressive movie input to a higher refresh rate. The other choices set the spacing of reference frames on a 59.94 or 60 fps input."));
        top_->insertRow(2,tr("Cadence"),cadence_);

        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        const auto section=[&](const QString& label) {
            auto* title=new QLabel(label);
            title->setStyleSheet("color: #87caff; font-weight: 600; padding-top: 6px;");
            form->addRow(title);
            auto* help=new QLabel;
            help->setWordWrap(true);
            help->setTextFormat(Qt::PlainText);
            form->addRow(help);
            return help;
        };
        const auto add=[&](MotionConfig::Control control,const QString& label,
                           const QStringList& names,const QString& hint) {
            const char* key=MotionConfig::AdvancedKeys[control];
            QStringList values;
            for(const auto* v:MotionConfig::AdvancedChoices[control])if(v)values.append(QString::fromLatin1(v));
            auto* combo=choice(key,label,values,names,hint);
            form->addRow(label,combo);
            return combo;
        };
        analysisHelp_=section(tr("Motion analysis"));
        analysis_=add(MotionConfig::Analysis,tr("Analysis width"),
            {tr("480 px"),tr("720 px"),tr("960 px"),tr("Adaptive")},
            tr("Width at 4K input. Higher resolutions cost more GPU time. Output resolution stays unchanged."));
        add(MotionConfig::Retry,tr("Retry fast motion"),{tr("Off"),tr("On")},
            tr("With adaptive analysis, retry a fast pair at 480 px if the 960 px pass struggles."));
        nativeHelp_=section(tr("Centered exposure"));
        add(MotionConfig::Samples,tr("Sample pattern"),{tr("3 samples"),tr("5 samples")},
            tr("Keep the center frame. Add two estimates at half a frame or four at quarter and three-quarter frames."));
        add(MotionConfig::Limit,tr("Generated limit"),{tr("50%"),tr("65%")},
            tr("Maximum generated share at 100% Strength. Lower Strength returns more of the original frame."));
        add(MotionConfig::Camera,tr("Camera weighting"),{tr("Off"),tr("Adaptive")},
            tr("Reduce the blend when local motion differs from the camera pan. The generated limit stays independent."));
        add(MotionConfig::Sensitivity,tr("Pan sensitivity"),{tr("Low"),tr("Normal"),tr("High")},
            tr("With adaptive camera weighting, higher sensitivity responds to slower camera motion."));
        add(MotionConfig::Ghost,tr("Ghost suppression"),{tr("Low"),tr("Normal"),tr("High")},
            tr("Higher suppression keeps more of the source when a motion estimate disagrees with it."));
        graphics_=add(MotionConfig::Graphics,tr("Static graphics"),{tr("Low"),tr("Normal"),tr("High"),tr("Off")},
            tr("Higher protection requires more movement in the original before blending stationary graphics."));
        pairHelp_=section(tr("Alternating frames"));
        midpoint_=choice("filmfi_midpoint",tr("Interpolation"),{"single","subframe","pan"},
            {tr("Single midpoint"),tr("Multi-sample exposure"),tr("Pan correction")},
            tr("Create one midpoint, average samples around each output, or compensate for changes in pan speed."));
        form->addRow(tr("Interpolation"),midpoint_);
        add(MotionConfig::PanLimit,tr("Pan correction limit"),{tr("0.05%"),tr("0.10%"),tr("0.15%")},
            tr("Maximum correction relative to picture width. At 4K, 0.15% is 5.76 pixels."));
        add(MotionConfig::Spacing,tr("Exposure spacing"),{tr("1/8 interval"),tr("1/16 interval")},
            tr("Distance from the center to either side sample as a fraction of the interval between reference frames."));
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
        form->insertRow(0,bar);
        mix_=new QLabel;
        mix_->setObjectName("config.motion.processingPreview");
        mix_->setWordWrap(true);
        mix_->setTextFormat(Qt::PlainText);
        form->insertRow(1,mix_);
        reset_=new QPushButton(tr("Reset advanced settings"));
        reset_->setObjectName("config.motion.processingReset");
        reset_->setToolTip(tr("Copy values from the last preset for this Motion profile. Strength, refresh and fallback stay as set."));
        form->addRow(reset_);
        connect(reset_,&QPushButton::clicked,this,[this] {
            seed(presetSettings());
            save_();
        });
        connect(group,&QButtonGroup::buttonClicked,this,[this](QAbstractButton*) {
            if(manual() && !stored_)seed(presetSettings());
            save_();
        });
        for(auto r:rows_)
            connect(r.widget,qOverload<int>(&QComboBox::currentIndexChanged),this,[this]{save_();});
    }

    bool manual() const {return advanced_->isChecked();}
    QString cadenceLabel() const {return manual()?cadence_->currentText():preset_->currentText();}
    QString mode() const {
        if(!manual())return preset_->currentData().toString();
        const auto s=effective();
        if(!s.filmFiSports)return "false";
        if(s.filmFiSportsFps==30 && s.SportsEffect()!="standard")return QString::fromStdString(s.SportsEffect());
        return QString::number(s.filmFiSportsFps);
    }

    void load(const Read& read)
    {
        const auto mode=read("filmfi_processing").trimmed();
        bool legacy=false;
        for(const auto* key:MotionConfig::AdvancedKeys) {
            const auto value=read(QString::fromLatin1(key)).trimmed();
            if(!value.isEmpty() && value!="preset")legacy=true;
        }
        stored_=legacy || !read("filmfi_cadence").isEmpty() || mode=="advanced";
        const bool direct=mode=="advanced" || (mode.isEmpty() && legacy);
        (direct?advanced_:presets_)->setChecked(true);
        // A partial legacy profile follows the original preset. Explicit
        // manual profiles instead start from the renderer's neutral values.
        Settings initial;
        initial.filmFi=true;
        if(mode!="advanced" && read("filmfi_cadence").isEmpty())initial=presetSettings();
        if(mode.isEmpty() && legacy) {
            // Some older presets ignored stored controls (e.g. a fixed width
            // in Sports 30 Adaptive). Do not silently enable these on edit.
            for(const auto* key:MotionConfig::AdvancedKeys) {
                const auto v=read(QString::fromLatin1(key)).trimmed();
                if(!v.isEmpty())initial.SetAdvanced(key,v.toStdString());
            }
            seed(initial,[&](const QString& key) {
                if(key=="filmfi_analysis" || (key=="filmfi_graphics" && initial.Native60()))
                    return QString::fromStdString(initial.AdvancedValue(key.toStdString()));
                return read(key);
            });
        } else seed(initial,read);
        normalize();
    }

    void bind(const std::function<void(const char*,const std::string&)>& write,
              const std::function<void()>& changed)
    {
        save_=[this,write,changed] {
            normalize();
            write("filmfi_processing",manual()?"advanced":"preset");
            if(stored_ || manual()) {
                for(const auto& row:rows_)write(row.key,row.widget->currentData().toString().toStdString());
                stored_=true;
            }
            changed();
        };
    }

    void refresh(bool enabled,int strength,QLabel* strengthHelp)
    {
        const bool direct=manual();
        top_->setRowVisible(preset_->parentWidget(),!direct);
        top_->setRowVisible(cadence_,direct);
        form_->parentWidget()->setVisible(enabled && direct);
        strengthHelp->setVisible(!direct);
        if(!enabled)return;
        auto s=effective();
        s.filmFiStrength=strength;
        const bool native=s.Native60(), adaptive=s.AnalysisWidth()==0;
        const bool alternate=s.filmFiSports && s.filmFiSportsFps==30;
        const auto applies=[&](const std::string& key) {
            if(key=="filmfi_analysis" || key=="filmfi_cadence")return true;
            if(key=="filmfi_midpoint")return alternate;
            if(key=="filmfi_retry")return adaptive;
            if(key=="filmfi_pan_limit")return s.Sports30("pan");
            if(key=="filmfi_spacing")return s.Sports30("subframe");
            if(key=="filmfi_sensitivity")return s.AdaptiveExposure();
            return native;
        };
        for(const auto& row:rows_) {
            const bool active=applies(row.key);
            row.widget->setEnabled(active);
            if(auto* label=form_->labelForField(row.widget))label->setEnabled(active);
        }
        const auto allow=[](QComboBox* box,const char* option,bool allowed) {
            if(auto* items=qobject_cast<QStandardItemModel*>(box->model()))
                if(auto* item=items->item(box->findData(option)))item->setEnabled(allowed);
        };
        allow(analysis_,"adaptive",!requiresFixedWidth());
        allow(graphics_,"off",!needsGuard());
        analysisHelp_->setText(adaptive ?
            tr("At 4K, analysis switches between 960 and 480 px. Retry checks fast motion again at 480 px.") :
            requiresFixedWidth()?tr("Adaptive analysis and retry are available for film and single midpoints at 30 fps.") :
            tr("Width controls motion detail and GPU cost. Adaptive analysis enables retry on fast motion."));
        nativeHelp_->setText(!native?tr("Select 60 fps cadence to adjust the samples around each original frame.") :
            needsGuard()?tr("Five samples or camera weighting require static graphics protection. Pan sensitivity controls camera weighting.") :
            tr("Camera weighting enables pan sensitivity. The generated limit sets the maximum mix at full strength."));
        pairHelp_->setText(!alternate?tr("Use 30 fps cadence to adjust the frames between references.") :
            s.Sports30("pan")?tr("Pan correction limits the shift as a fraction of picture width.") :
            s.Sports30("subframe")?tr("Spacing sets the distance between each side sample and the center.") :
            tr("A single midpoint uses no pan correction or exposure spacing."));
        weights_->parentWidget()->setVisible(native);
        if(native) {
            const int generated=qRound(s.NativeSideWeight()*20000.);
            const double total=generated/100.;
            const int count=s.FiveSamples()?4:2;
            for(int i=0;i<5;++i) {
                weights_->itemAt(i)->widget()->setVisible(count==4 || (i>=1 && i<=3));
                weights_->setStretch(i,i==2?(10000-generated)*count:generated);
            }
            strengthHelp->setText(tr("Each output retains at least %1% of the original. The %2 motion samples contribute up to %3% each (%4% total).")
                .arg(100.-total).arg(count).arg(total/count).arg(total));
            mix_->setText(tr("At least %1% original, plus up to %3% from each of %2 motion samples.")
                .arg(100.-total).arg(count).arg(total/count) +
                (s.AdaptiveExposure()?tr(" Camera weighting reduces the mix outside a pan."):QString()));
            weights_->parentWidget()->setAccessibleDescription(mix_->text());
        } else if(!s.filmFiSports) {
            mix_->setText(tr("At %1% Strength, a midpoint moves %2% of the way to the next source frame.")
                .arg(strength).arg(strength*.5));
        } else {
            mix_->setText(tr("On a processed frame, the mix is %1% processed and %2% original.")
                .arg(strength).arg(100-strength));
        }
    }
};
