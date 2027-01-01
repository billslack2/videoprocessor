#pragma once

#include "MotionConfig.h"
#include "PresentationConfig.h"
#include <QComboBox>
#include <QGridLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <algorithm>

// Display owns discovery, including remote queries. This view only consumes
// completed inventories and never probes or changes the display itself.
class FilmFiModeEditor final : public QWidget
{
public:
    FilmFiModeEditor(QComboBox* refresh, QComboBox* enabled)
        : refresh_(refresh), enabled_(enabled)
    {
        auto* grid=new QGridLayout(this);
        grid->setContentsMargins(0,0,0,0);
        grid->setColumnStretch(1,1);
        grid->setColumnStretch(2,1);
        grid->addWidget(new QLabel(tr("Input")),0,0);
        grid->addWidget(preferred_=new QLabel(tr("Preferred")),0,1);
        grid->addWidget(fallback_=new QLabel(tr("Fallback")),0,2);
        grid->addWidget(new QLabel(tr("Expected output")),0,3);
        for(size_t i=0;i<FilmFiInputCount;++i) {
            grid->addWidget(new QLabel(hz(FilmFiInputs[i])+tr(" fps")),int(i)+1,0);
            output_[i]=new QLabel;
            output_[i]->setObjectName("filmfi.preview."+QString::fromLatin1(MotionConfig::FilmFiInputKeys[i]));
            grid->addWidget(output_[i],int(i)+1,3);
        }
        hint_=new QLabel;
        hint_->setWordWrap(true);
        grid->addWidget(hint_,int(FilmFiInputCount)+1,0,1,4);
    }

    // A sample is local to the editor. It never writes a display preference,
    // selects a live profile or replaces the renderer's status.
    void attachPreview(QComboBox* input,QLabel* result,QPushButton* display)
    {
        input_=input;
        result_=result;
        display_=display;
        input->addItem(tr("Preview input\u2026"));
        for(const auto rate : FilmFiInputs)input->addItem(hz(rate)+tr(" fps"));
        input->addItems({tr("59.94 fps"),tr("60 fps")});
        connect(input,qOverload<int>(&QComboBox::currentIndexChanged),this,
            [this]{updateSample();});
        updateSample();
    }

    void setProcessing(const QString& smooth,const QString& strength,bool forced,bool film,const QString& label)
    {
        smooth_=smooth;
        strength_=strength;
        forced_=forced;
        film_=film;
        processingLabel_=label;
    }

    void addSelector(size_t index,QWidget* cell,QComboBox* choice)
    {
        cells_[index]=cell;
        choices_[index]=choice;
        grid()->addWidget(cell,int(index/2)+1,int(index%2)+1);
        choice->setAccessibleName((index%2 ? tr("Fallback for ") : tr("Preferred for "))+
            hz(FilmFiInputs[index/2])+tr(" fps"));
        choice->setMinimumWidth(106);
        if(auto* reset=cell->findChild<QPushButton*>()) {
            reset->setText(QStringLiteral("\u21ba"));
            reset->setAccessibleName(tr("Reset ")+choice->accessibleName());
            reset->setStyleSheet(QStringLiteral("QPushButton { padding: 0; font-size: 17px; }"));
            reset->setFixedWidth(28);
        }
        connect(choice,qOverload<int>(&QComboBox::currentIndexChanged),this,[this] {
            if(isVisible()) updatePreview();
        });
    }

    void setInventory(const std::vector<DisplayOutputMode>& available,
        const std::vector<DisplayOutputMode>& allowed, bool custom, QSize raster,
        bool known, const QString& switching, const QString& monitor={})
    {
        if(display_) {
            const auto name=monitor.trimmed();
            display_->setText(name.isEmpty()?tr("Display\u2026"):
                tr("Display \u00b7 %1").arg(display_->fontMetrics().elidedText(name,Qt::ElideRight,118)));
            display_->setToolTip(tr("Open Display settings for %1").arg(name.isEmpty()?tr("the selected monitor"):name));
        }
        switching_=switching;
        displayModes_.clear();
        known_=known;
        available_.clear();
        // Custom ordering breaks ties at the same rate, as in playback.
        for(const auto& mode : custom ? allowed : available) {
            if(custom && std::none_of(available.begin(),available.end(),[&](const auto& m) {
                return DisplayOutputModesExactlyEqual(mode,m);
            }))continue;
            if(!custom && raster.isValid() &&
               (int(mode.width)!=raster.width() || int(mode.height)!=raster.height()))continue;
            displayModes_.push_back(mode);
            if(FilmFiCompatibleMode(mode))available_.push_back(mode);
        }
        commonRaster_={};
        if(!available_.empty()) {
            const auto& first=available_.front();
            if(std::all_of(available_.begin(),available_.end(),[&](const auto& mode) {
                return mode.width==first.width && mode.height==first.height;
            }))commonRaster_=QSize(first.width,first.height);
        }
        rasterKnown_=custom || raster.isValid();
        rebuildChoices();
    }

    // Profile inheritance and Reset must retain disconnected selections,
    // without emitting changes or writing defaults during discovery.
    void rebuildChoices()
    {
        for(auto* combo:choices_) {
            const QSignalBlocker block(combo);
            const QString saved=combo->currentData().toString();
            combo->clear();
            combo->addItem(tr("Auto"),QStringLiteral("auto"));
            for(const auto& mode:available_) {
                const QString exact=QString::fromStdString(FormatDisplayOutputMode(mode));
                // At compact widths the timing must remain visible. The popup
                // and tooltip disambiguate resolutions for mixed mode lists.
                const QString rate=hz(mode.refreshRate);
                const QString text=commonRaster_.isValid() ? rate+tr(" Hz") :
                    rate+QStringLiteral(" \u00b7 %1x%2").arg(mode.width).arg(mode.height);
                combo->addItem(text,exact);
                combo->setItemData(combo->count()-1,exact,Qt::ToolTipRole);
            }
            for(const QString& value : {saved,combo->property("resetValue").toString()}) {
                if(value.isEmpty() || combo->findData(value)>=0)continue;
                DisplayOutputMode mode;
                const QString name=MotionConfig::ParseFilmFiMode(value.toStdString(),mode) && mode.width ?
                    hz(mode.refreshRate)+tr(" Hz") : value;
                combo->addItem("! "+name+(known_ ? tr(" (unavailable)") : tr(" (unverified)")),value);
                combo->setItemData(combo->count()-1,value,Qt::ToolTipRole);
                if(auto* model=qobject_cast<QStandardItemModel*>(combo->model()))
                    model->item(combo->count()-1)->setEnabled(false);
            }
            combo->setCurrentIndex(saved.isEmpty()?0:combo->findData(saved));
        }
        updatePreview();
    }

    void updatePreview()
    {
        updateSample();
        const bool film=film_;
        const auto rate=refresh_->currentData().toString();
        const bool advanced=rate=="advanced";
        if(auto* model=qobject_cast<QStandardItemModel*>(refresh_->model()))
            for(const auto& key:{"prefer_2x","advanced"})
                if(auto* item=model->item(refresh_->findData(key)))item->setEnabled(film);
        setVisible(film && enabled_->currentData()=="true" &&
            (advanced || rate=="best" || rate=="prefer_2x"));
        preferred_->setVisible(advanced);
        fallback_->setVisible(advanced);
        for(auto* cell:cells_)cell->setVisible(advanced);
        QString hint=advanced ? tr("Choose a preferred mode, then an optional fallback. VP tries Auto next. ") : QString();
        if(switching_=="never")hint+=tr("Display switching is off. VP keeps the current mode.");
        else if(!known_)hint+=tr("Display modes are unverified. Refresh availability on the Display page.");
        else if(!rasterKnown_)hint+=tr("VP checks the desktop resolution at playback.");
        else if(available_.empty())hint+=tr("No compatible FilmFI modes are available for this display policy.");
        else hint+=tr("Preview uses the selected Display profile. Playback verifies the actual mode.")+
            (switching_=="fullscreen_only"?tr(" Switching requires full screen."):QString());
        if(commonRaster_.isValid() && switching_!="never")
            hint.prepend(tr("%1x%2. ").arg(commonRaster_.width()).arg(commonRaster_.height()));
        if(advanced && std::any_of(choices_.begin(),choices_.end(),[](QComboBox* combo) {
            return combo->currentText().startsWith('!');
        }))hint+=known_ ? tr(" ! marks a saved mode unavailable on this display.") :
            tr(" ! marks an unverified saved mode.");
        hint_->setText(hint);
        for(size_t i=0;i<FilmFiInputCount;++i) {
            MotionConfig::Settings settings;
            settings.filmFiRefreshRate=rate.toStdString();
            for(size_t slot : {2*i,2*i+1}) {
                auto* combo=choices_[slot];
                const auto value=combo->currentData().toString();
                combo->setToolTip(value=="auto" ? tr("Use automatic selection") : value);
                MotionConfig::ParseFilmFiMode(value.toStdString(),settings.filmFiModes[slot]);
            }
            const auto request=settings.FilmRequest(FilmFiInputs[i]);
            cells_[2*i+1]->setEnabled(request.mode==FilmFiRefreshMode::Advanced);
            auto* out=output_[i];
            out->setToolTip({});
            if(switching_=="never") {out->setText(tr("Current"));continue;}
            if(!known_ || !rasterKnown_) {out->setText(tr("Unverified"));continue;}
            const auto ranked=RankDisplayOutputModesForInput(FilmFiInputs[i],false,available_,available_,request);
            if(ranked.empty()) {out->setText(tr("No match"));continue;}
            const auto& mode=ranked.front().mode;
            const bool overrideMode=request.mode==FilmFiRefreshMode::Advanced;
            const bool matched=overrideMode ? DisplayOutputModesExactlyEqual(mode,request.preferred) :
                DisplayRefreshRatesEquivalentForRestore(mode.refreshRate,request.Target(FilmFiInputs[i],false));
            const bool backup=overrideMode && DisplayOutputModesExactlyEqual(mode,request.fallback);
            QString reason;
            if(!matched)reason=backup ? tr("Fallback") : rate=="best" ? tr("Alternate") : tr("Auto");
            out->setText(hz(mode.refreshRate)+tr(" Hz")+(reason.isEmpty()?QString():" ("+reason+")"));
            out->setToolTip(label(mode)+(matched?QString():tr("\nPreferred mode unavailable or excluded by Display.")));
        }
    }

private:
    void updateSample()
    {
        if(!input_)return;
        const int index=input_->currentIndex()-1;
        result_->setVisible(index>=0);
        if(index<0){result_->clear();return;}
        const bool movieRate=index<int(FilmFiInputCount);
        const auto source=movieRate?FilmFiInputs[index]:
            (index==int(FilmFiInputCount)?DisplayRefreshRational{60000,1001}:DisplayRefreshRational{60,1});
        const auto prefix=tr("Preview \u00b7 %1 fps \u2192 ").arg(hz(source));
        if(switching_=="never"){result_->setText(prefix+tr("Current display rate (switching off)"));return;}
        if(!known_ || !rasterKnown_){result_->setText(prefix+tr("Unverified display modes"));return;}
        if(forced_){result_->setText(prefix+tr("Forced deinterlacing depends on field timing"));return;}

        MotionConfig::Settings settings;
        settings.filmFi=enabled_->currentData()=="true";
        settings.filmFiSports=!film_;
        settings.filmFiRefreshRate=refresh_->currentData().toString().toStdString();
        settings.smoothMotion=smooth_.toStdString();
        FilmFiRefreshRequest request;
        if(settings.filmFi) {
            if(settings.filmFiSports)
                request=FilmFiSportsRefreshMode(source,false,settings.filmFiRefreshRate);
            else if(settings.filmFiRefreshRate=="59.94")request=FilmFiRefreshMode::Fixed5994;
            else if(settings.filmFiRefreshRate=="60")request=FilmFiRefreshMode::Fixed60;
            else if(movieRate) {
                for(int slot:{2*index,2*index+1})
                    MotionConfig::ParseFilmFiMode(choices_[slot]->currentData().toString().toStdString(),
                        settings.filmFiModes[slot]);
                request=settings.FilmRequest(source);
            }
        }
        const auto& modes=request.mode==FilmFiRefreshMode::Off?displayModes_:available_;
        const auto ranked=RankDisplayOutputModesForInput(source,false,modes,modes,request);
        if(ranked.empty()){result_->setText(prefix+tr("No matching display mode"));return;}
        const auto output=ranked.front().mode.refreshRate;
        const auto src=DisplayRefreshRateHz(source),dst=DisplayRefreshRateHz(output);
        const bool eligible=settings.filmFi && (settings.filmFiSports ?
            MotionConfig::SportsRate(src) && MotionConfig::SportsRate(dst) &&
                PresentationConfig::MatchedSourceRate(src,dst) :
            movieRate && FilmFiCompatibleMode(ranked.front().mode));
        const QString sep=QStringLiteral(" \u00b7 ");
        const auto method=eligible ?
            tr("FilmFI on")+sep+processingLabel_+sep+strength_+tr("% strength") :
            (settings.filmFi?tr("FilmFI bypassed"):tr("FilmFI off"))+sep+
                (MotionConfig::Mix(settings,src,dst)?tr("Smooth Motion"):tr("Original frames"));
        result_->setText(prefix+hz(output)+tr(" Hz")+sep+method+
            (switching_=="fullscreen_only"?tr(" (full screen only)"):QString()));
    }
    QComboBox* input_=nullptr;
    QLabel* result_=nullptr;
    QPushButton* display_=nullptr;
    QString smooth_,strength_,processingLabel_;
    bool film_=true;
    bool forced_=false;
    std::vector<DisplayOutputMode> displayModes_;
    QGridLayout* grid() const {return static_cast<QGridLayout*>(layout());}
    static QString hz(DisplayRefreshRational rate) {
        QString value=QString::number(DisplayRefreshRateHz(rate),'f',3);
        while(value.endsWith('0'))value.chop(1);
        if(value.endsWith('.'))value.chop(1);
        return value;
    }
    static QString label(const DisplayOutputMode& mode) {
        return QStringLiteral("%1x%2  %3 Hz").arg(mode.width).arg(mode.height).arg(hz(mode.refreshRate));
    }
    QComboBox *refresh_, *enabled_;
    QLabel *preferred_, *fallback_, *hint_;
    std::array<QComboBox*,2*FilmFiInputCount> choices_{};
    std::array<QWidget*,2*FilmFiInputCount> cells_{};
    std::array<QLabel*,FilmFiInputCount> output_{};
    std::vector<DisplayOutputMode> available_;
    bool known_=false,rasterKnown_=false;
    QSize commonRaster_;
    QString switching_;
};
