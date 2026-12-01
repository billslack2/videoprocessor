#pragma once
#include <SubtitleBackedCueShadow.h>

// A displayed cue may nominate a bounded native-pixel verification after a
// weaker grouping. No old picture pixels, source identity or bar measurements
// are published. A recovered observation never renews its own lease.
class SubtitleDisplayedRecovery {
    using Seed=SubtitleBackedCueShadow::Seed;
    Seed seed{};
    uint64_t replacementFor=0;
    ActivePictureFrameIdentity last{};
    // The original source remains the only seed. This marker shortens its
    // lease and restricts later use to one complete finite-card check.
    uint64_t firstWidenedSource=0;
    // Grid classifications only, for corroborating an exterior feature on the
    // next strong widening. Never consulted when recovering a missing row.
    std::shared_ptr<const SubtitleInkSnapshot> lastWidenedInk;
    static bool OneLineWidening(const SubtitleBoxResult& prior,const SubtitleBoxResult& current,int step) {
        if(prior.lineCount!=1 || current.lineCount!=1 || step<1)return false;
        const auto& p=prior.lineBounds[0];const auto& r=current.lineBounds[0];
        if(!p.Valid() || !r.Valid() || std::abs(r.top-p.top)>step || std::abs(r.bottom-p.bottom)>step)return false;
        const int left=p.left-r.left,right=r.right-p.right,h=p.bottom-p.top;
        return (left>step && left<=2*h && std::abs(right)<=step) ||
            (right>step && right<=2*h && std::abs(left)<=step);
    }
    static bool Inside(const SubtitleBoxRect& b,int x,int y) {
        return x>=b.left && x<b.right && y>=b.top && y<b.bottom;
    }
    static bool OneStepContraction(const SubtitleBoxResult& prior,const SubtitleBoxResult& current,int step) {
        if(step<1 || step>8 || prior.lineCount!=current.lineCount || prior.lineCount<1 || prior.lineCount>3)return false;
        bool changed=false;
        for(int i=0;i<prior.lineCount;++i) {
            const auto& a=prior.lineBounds[i];const auto& b=current.lineBounds[i];
            if(!a.Valid() || !b.Valid() || b.left<a.left || b.left>a.left+step ||
                b.right>a.right || b.right<a.right-step || b.top<a.top || b.top>a.top+step ||
                b.bottom>a.bottom || b.bottom<a.bottom-step)return false;
            changed|=a.left!=b.left || a.right!=b.right || a.top!=b.top || a.bottom!=b.bottom;
        }
        return changed;
    }
    static bool ComparableGrid(const SubtitleInkSnapshot& old,const SubtitleInkSnapshot& cur,bool requirePaletteMatch=true) {
        if(old.width<1 || old.width>960 || old.height<1 || old.height>540 ||
            old.width!=cur.width || old.height!=cur.height || old.step<1 || old.step>8 ||
            old.step!=cur.step || old.sourceRows!=cur.sourceRows ||
            old.sourceRows.size()!=size_t(old.height) || !old.rawEvidenceComplete ||
            !old.paletteValid || !cur.paletteValid || !cur.rawEvidenceComplete ||
            (requirePaletteMatch && (std::abs(old.inkU-cur.inkU)>32 || std::abs(old.inkV-cur.inkV)>32 ||
            std::abs(old.inkFloor-cur.inkFloor)>48 || std::abs(old.blackLimit-cur.blackLimit)>12)))return false;
        const size_t words=(size_t(old.width)*old.height+63)/64;
        return old.rawInk.size()==words && cur.rawInk.size()==words && old.ownedInk.size()==words &&
            cur.ownedInk.size()==words && old.blackBacking.size()==words && cur.blackBacking.size()==words;
    }
    // The detector requires opaque backing for an isolated picture-side
    // component. Exclude it only when the entire current component, including
    // its two-cell exterior, is brighter than even the maximum cardDarkLimit.
    // Leave bar marks, incomplete components and exhausted budgets unresolved.
    bool SearchHasNovelCaption(const AnalysisLumaSource& src,const SubtitleInkSnapshot& cur) const {
        const auto& old=*seed.ink;
        std::vector<uint64_t> remaining;
        std::vector<int> component;
        size_t samples=0,visited=0;
        for(size_t w=0;w<cur.rawInk.size();++w) {
            const auto added=cur.rawInk[w]&~old.rawInk[w];
            if(!added)continue;
            if(remaining.empty())remaining=cur.rawInk;
            for(int bit=0;bit<64;++bit){
                if(!(added&remaining[w]&(uint64_t{1}<<bit)))continue;
                const int first=int(w*64)+bit;
                if(first>=cur.width*cur.height)return true;
                int left=first%cur.width,right=left,top=first/cur.width,bottom=top;
                component.clear();component.push_back(first);remaining[w]&=~(uint64_t{1}<<bit);
                for(size_t q=0;q<component.size();++q) {
                    const int x=component[q]%cur.width,y=component[q]/cur.width,sy=cur.sourceRows[y];
                    if(++visited>8192 || sy<=seed.top || sy>=seed.bottom ||
                       Inside(seed.cue.bounds,x*cur.step,sy) || Inside(seed.cue.sourcePanel,x*cur.step,sy))return true;
                    left=(std::min)(left,x);right=(std::max)(right,x);
                    top=(std::min)(top,y);bottom=(std::max)(bottom,y);
                    for(int yy=(std::max)(0,y-1);yy<=(std::min)(cur.height-1,y+1);++yy)
                        for(int xx=(std::max)(0,x-1);xx<=(std::min)(cur.width-1,x+1);++xx){
                            const size_t n=size_t(yy)*cur.width+xx;const auto mask=uint64_t{1}<<(n%64);
                            if(remaining[n/64]&mask){remaining[n/64]&=~mask;component.push_back(int(n));}
                        }
                }
                left-=2;right+=2;top-=2;bottom+=2;
                if(left<0 || right>=cur.width || top<0 || bottom>=cur.height ||
                    cur.sourceRows[top]<=seed.top || cur.sourceRows[bottom]>=seed.bottom)return true;
                samples+=size_t(right-left+1)*(bottom-top+1);
                if(samples>32768)return true;
                std::array<AnalysisLumaSample,960> row;
                for(int y=top;y<=bottom;++y){
                    if(!src.SampleRow(cur.sourceRows[y],left*cur.step,cur.step,row.data(),right-left+1))return true;
                    for(int x=0;x<=right-left;++x)if(row[x].luma<=cur.blackLimit+85)return true;
                }
            }
        }
        return false;
    }

    // Locate the finite black card on this source from a blank horizontal
    // margin above a bottom-crossing line. Require an independently visible
    // top edge and matching dark-to-picture transitions on both sides.
    bool CurrentCard(const AnalysisLumaSource& src,const SubtitleBoxRect& line,SubtitleBoxRect& card,
        std::array<SubtitleBoxRect,96>& margins) const {
        const auto& ink=*seed.ink;const int step=ink.step,h=line.bottom-line.top;
        if(h<4*step || h>src.height/8 || line.top>=seed.bottom || line.bottom<=seed.bottom ||
            line.right-line.left>src.width/2 || line.left<h || line.right+h>=src.width)return false;
        const int first=(line.left-h)/step,end=(line.right+h+step-1)/step;
        const int l=(line.left+step-1)/step-first,r=(line.right-1)/step-first;
        if(end-first>960 || end-first<4 || r-l<8)return false;
        std::array<AnalysisLumaSample,960> pixels;
        std::array<int,96> lefts{},rights{};int count=0,edge=-1,brightAbove=0;
        const int limit=(std::min)(64,(std::max)(16,ink.blackLimit+8));
        auto dark=[&](const AnalysisLumaSample& p) {
            return p.luma<=limit && std::abs(int(p.chromaU)-512)<=48 && std::abs(int(p.chromaV)-512)<=48;
        };
        for(int y=((line.top-1)/step)*step;y>=(std::max)(seed.top,line.top-h);y-=step) {
            if(!src.SampleRow(y,first*step,step,pixels.data(),end-first))return false;
            int darkInside=0;for(int x=l;x<=r;++x)darkInside+=dark(pixels[x]);
            if(darkInside*100<(r-l+1)*97) {
                if(count>=3 && darkInside*100<(r-l+1)*80){edge=y+step;brightAbove=r-l+1-darkInside;break;}
                if(count)break;
                continue;
            }
            int a=l,b=r;
            while(a>=0 && dark(pixels[a]))--a;
            while(b<end-first && dark(pixels[b]))++b;
            if(a<0 || b>=end-first || a>=l-1 || b<=r+1 || count>=int(lefts.size()))return false;
            lefts[count]=(first+a+1)*step;rights[count]=(first+b)*step;
            margins[count]={lefts[count],y,rights[count],y+step};++count;
        }
        if(edge<0 || !brightAbove)return false;
        auto median=[count](std::array<int,96> values){auto mid=values.begin()+count/2;
            std::nth_element(values.begin(),mid,values.begin()+count);return *mid;};
        const int left=median(lefts),right=median(rights);int consistent=0;
        for(int i=0;i<count;++i)consistent+=std::abs(lefts[i]-left)<=3*step && std::abs(rights[i]-right)<=3*step;
        if(consistent<3 || consistent*2<count)return false;
        card={left,edge,right,seed.bottom};return true;
    }

    // Examine each new current component independently. A single centered
    // character on a separate card is a possible companion; aggregating
    // scenery and text into one overall extension rectangle loses this case.
    bool NewBackedCompanion(const AnalysisLumaSource& src,const SubtitleInkSnapshot& cur,
        const SubtitleBoxRect& line,const SubtitleBoxRect& card) const {
        const auto& old=*seed.ink;const int step=cur.step,h=line.bottom-line.top;
        const auto low=std::lower_bound(cur.sourceRows.begin(),cur.sourceRows.end(),line.top-5*h);
        const auto stop=std::lower_bound(low,cur.sourceRows.end(),card.top);
        const int top=int(low-cur.sourceRows.begin()),bottom=int(stop-cur.sourceRows.begin());
        if(top>=bottom || size_t(bottom-top)*cur.width>131072)return true;
        // The detector completes its configured edge-band search, which can
        // leave reachable tall companions above those rows unread. Sample
        // that bounded gap directly; zero bits there are not absence proof.
        const int unknownTop=(std::max)(top,cur.rawTopEnd);
        const int unknownBottom=(std::min)(bottom,cur.rawBottomStart<0?bottom:cur.rawBottomStart);
        std::vector<uint8_t> gap;
        if(unknownTop<unknownBottom) {
            gap.resize(size_t(unknownBottom-unknownTop)*cur.width);
            std::array<AnalysisLumaSample,960> row;
            for(int y=unknownTop;y<unknownBottom;++y) {
                if(!src.SampleRow(cur.sourceRows[y],0,step,row.data(),cur.width))return true;
                for(int x=0;x<cur.width;++x) {
                    const auto& q=row[x];
                    const bool bright=q.luma>=old.inkFloor && std::abs(int(q.chromaU)-old.inkU)<=80 &&
                        std::abs(int(q.chromaV)-old.inkV)<=80;
                    gap[size_t(y-unknownTop)*cur.width+x]=bright?2:q.luma<=old.blackLimit+40?1:0;
                }
            }
        }
        const auto raw=[&](int x,int y) {
            if(cur.Get(x,y))return true;
            if(x<0 || x>=cur.width || y<unknownTop || y>=unknownBottom)return false;
            const size_t at=size_t(y-unknownTop)*cur.width+x;
            if(gap[at]!=2)return false;
            for(int dx=-3;dx<=3;++dx)if(x+dx>=0 && x+dx<cur.width && gap[at+dx]==1)return true;
            for(int dy=-3;dy<=3;++dy)if(y+dy>=unknownTop && y+dy<unknownBottom &&
                gap[size_t(y+dy-unknownTop)*cur.width+x]==1)return true;
            return false;
        };
        std::vector<uint8_t> seen(size_t(bottom-top)*cur.width);
        std::vector<int> pixels;size_t samples=0,visited=0;
        for(int y=top;y<bottom;++y)for(int x=0;x<cur.width;++x) {
            const int start=(y-top)*cur.width+x;
            if(seen[start] || !raw(x,y))continue;
            seen[start]=1;pixels.assign(1,start);int l=x,r=x,t=y,b=y,added=0;
            for(size_t n=0;n<pixels.size();++n) {
                const int xx=pixels[n]%cur.width,yy=top+pixels[n]/cur.width;
                if(++visited>24576)return true;
                l=(std::min)(l,xx);r=(std::max)(r,xx);t=(std::min)(t,yy);b=(std::max)(b,yy);
                added+=!old.Get(xx,yy);
                for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx) {
                    const int nx=xx+dx,ny=yy+dy;
                    if(nx<0 || nx>=cur.width || ny<top || ny>=bottom)continue;
                    const int next=(ny-top)*cur.width+nx;
                    if(!seen[next] && raw(nx,ny)){seen[next]=1;pixels.push_back(next);}
                }
            }
            const int height=cur.sourceRows[b]+step-cur.sourceRows[t],width=(r-l+1)*step;
            if(!added || cur.sourceRows[b]+step<line.top-3*h || height*2<h || height>2*h ||
                width>src.width*4/5 || pixels.size()<4 || (r+1)*step<line.left-2*h ||
                l*step>line.right+2*h)continue;
            // For a word or singleton already present in the scene, only new
            // current bright cells can contradict the acquired cue. Check
            // ink and whitespace against native current pixels, including
            // inter-letter spaces. The detector's card model needs 80% dark.
            int dark=0,count=0,core=0;
            for(int sy=(std::max)(0,t-2);sy<=(std::min)(cur.height-1,b+2);++sy)
                for(int sx=(std::max)(0,l-2);sx<=(std::min)(cur.width-1,r+2);++sx) {
                    bool neighbor=false;
                    for(int dy=-1;dy<=1 && !neighbor;++dy)for(int dx=-1;dx<=1;++dx)neighbor|=raw(sx+dx,sy+dy);
                    if(neighbor && !raw(sx,sy))continue;
                    if(++samples>32768)return true;
                    AnalysisLumaSample q;if(!src.Sample(sx*step,cur.sourceRows[sy],q))return true;
                    if(raw(sx,sy)){
                        core+=q.luma>=old.inkFloor && std::abs(int(q.chromaU)-old.inkU)<=48 &&
                            std::abs(int(q.chromaV)-old.inkV)<=48;
                    } else {
                        ++count;
                        dark+=q.luma<=(std::min)(96,(std::max)(32,old.blackLimit+12)) && std::abs(int(q.chromaU)-512)<=48 &&
                            std::abs(int(q.chromaV)-512)<=48;
                    }
                }
            if(core && (count<8 || dark*100>=count*80)){
                DEBUGLOG_ENHANCED("VP subtitle recovery reject: source=%llu reason=backed-companion xy=%d,%d extent=%d,%d counts=%d/%d/%d",
                    last.acceptedSequence,l*step,cur.sourceRows[t],width,height,core,dark,count);
                return true;
            }
        }
        return false;
    }
    // A second card beside the original line can sit entirely in the movie.
    // Check new candidate runs on BOTH sides at this height, including a
    // singleton and changed black backing under previously bright scenery.
    // True additions in either encoded bar are checked separately below.
    enum class CardCheck { Ordinary, Complete, BeginNomination, KeepVerifiedNomination };
    // A remote, unowned highlight can be a thin movie edge with dark flanks.
    // Trace its connection to an exposed midtone field. A native black margin
    // even one pixel thick closes the path. This test only retains a hint on
    // a strong source; the source that would use the hint has no exemption.
    bool OpensIntoMovie(const AnalysisLumaSource& src,const SubtitleBoxObservation& current,
        const SubtitleBoxRect& card,int start,int end,int row,int limit,size_t& inspected) const {
        const auto& ink=*current.ink;const auto& line=seed.cue.lineBounds[0];
        const int step=ink.step,y=ink.sourceRows[row],height=line.bottom-line.top;
        const int left=(std::min)({card.left,current.text.bounds.left,current.glyphLocalVerifiedBounds.left});
        const int right=(std::max)({card.right,current.text.bounds.right,current.glyphLocalVerifiedBounds.right});
        const auto& capture=current.text.capturePanel;
        if(!current.glyphLocalVerifiedBounds.Valid() || end-start>2 ||
            (end*step>left-height && start*step<right+height) ||
            (capture.Valid() && end*step>capture.left-height && start*step<capture.right+height))return false;
        const int reach=(std::min)(height/2,12*step);
        const auto read=[&](int x,int yy,AnalysisLumaSample& q) {
            if(x<0 || x>=src.width || yy<seed.top || yy>=seed.bottom || inspected>=32768)return false;
            ++inspected;
            return src.Sample(x,yy,q);
        };
        for(int cell=start;cell<end;++cell) {
            if(ink.Get(cell,row,true) || seed.ink->Get(cell,row,true))return false;
            const int x=cell*step;bool open=false;
            for(int dy : {-1,1}) {
                bool previousRow[2]{};
                for(int offset=0;offset<=reach && !open;++offset) {
                    const int yy=y+dy*offset;AnalysisLumaSample q;
                    if(!read(x,yy,q) || q.luma<=limit+32)break;
                    if(offset%step)continue;
                    for(int side=0;side<2;++side) {
                        const int dx=side?1:-1;int field=0;
                        for(int i=1;i<=4*step;++i) {
                            if(!read(x+dx*i,yy,q) || q.luma<=limit+32)break;
                            // Continuous midtone pixels away from the bright
                            // core must extend an entire three grid cells.
                            field=q.luma+16<seed.ink->inkFloor?field+1:0;
                            if(field>=3*step)break;
                        }
                        // Two adjoining sampled rows must expose the same flank.
                        open=previousRow[side] && field>=3*step;
                        previousRow[side]=field>=3*step;
                        if(open)break;
                    }
                }
                if(open)break;
            }
            if(!open)return false;
        }
        return true;
    }
    bool MovingExterior(const AnalysisLumaSource& src,const SubtitleInkSnapshot& cur,
        const SubtitleBoxRect& card,int start,int end,int row,int limit,size_t& inspected) const {
        if(!lastWidenedInk || !ComparableGrid(*lastWidenedInk,cur) || end-start>3)return false;
        const auto& prior=*lastWidenedInk;const int step=cur.step,y=cur.sourceRows[row];
        const int left=start*step,right=(end-1)*step;
        if(y<seed.bottom-3*step || (left<card.right+2*step && right>=card.left-2*step))return false;
        // The small current run must have existed one source earlier at a
        // displaced site. Compare exterior texture independently of the core.
        const auto value=[](const SubtitleInkSnapshot& m,int x,int yy){return m.Get(x,yy)?2:m.Black(x,yy)?0:1;};
        bool moving=false;
        const int center=(start+end-1)/2;
        if(center<10 || center+10>=cur.width || row-8<cur.rawBottomStart || row+3>=cur.height)return false;
        for(int dy=-2;dy<=2 && !moving;++dy)for(int dx=-4;dx<=4 && !moving;++dx) {
            if(!dx && !dy)continue;
            if(prior.sourceRows[row+dy]>=seed.bottom)continue;
            bool matching=true;
            for(int x=start;x<end;++x)matching&=prior.Get(x+dx,row+dy);
            if(!matching)continue;
            int count=0,fixed=0,errors=0,kinds[3]{};
            for(int yy=-6;yy<=1;++yy)for(int xx=-6;xx<=6;++xx) {
                if(std::abs(xx)<=2 && std::abs(yy)<=1)continue;
                if(cur.sourceRows[row+yy]>=seed.bottom || prior.sourceRows[row+yy+dy]>=seed.bottom)continue;
                const int v=value(cur,center+xx,row+yy);
                ++count;++kinds[v];fixed+=v!=value(prior,center+xx,row+yy);
                errors+=v!=value(prior,center+xx+dx,row+yy+dy);
            }
            const int diverse=(kinds[0]>=4)+(kinds[1]>=4)+(kinds[2]>=4);
            moving=count>=36 && diverse>=2 && fixed>=8 && 5*errors<=count && 2*errors+3<=fixed;
        }
        if(!moving)return false;
        // Four-connected native pixels cannot cross even a one-pixel opaque
        // rim. Every bright anchor must connect to the same exposed field,
        // including a whole step-square of non-core pixels outside the run.
        const int radius=(std::min)(24,6*step);
        const int x0=(std::max)(0,left-radius),x1=(std::min)(src.width,right+radius+1);
        const int y0=(std::max)(seed.top,y-radius),y1=(std::min)(seed.bottom,y+radius+1);
        const int w=x1-x0,h=y1-y0;
        if(w<1 || h<1 || w*h>4096 || (x0<card.right && x1>card.left))return false;
        std::array<uint8_t,4096> cells{};std::array<uint16_t,4096> pending;
        int head=0,tail=0;
        const auto visit=[&](int xx,int yy) {
            const int pos=yy*w+xx;
            if(cells[pos])return true;
            AnalysisLumaSample q;
            if(++inspected>32768 || !src.Sample(x0+xx,y0+yy,q))return false;
            cells[pos]=1;
            if(q.luma>limit+32) {
                const bool field=q.luma+16<seed.ink->inkFloor ||
                    std::abs(int(q.chromaU)-seed.ink->inkU)>48 || std::abs(int(q.chromaV)-seed.ink->inkV)>48;
                cells[pos]=field?3:2;pending[tail++]=static_cast<uint16_t>(pos);
            }
            return true;
        };
        if(!visit(left-x0,y-y0))return false;
        bool exterior=false;
        while(head<tail) {
            const int p=pending[head++],xx=p%w,yy=p/w;
            exterior|=xx==0 || xx==w-1 || yy==0;
            if((xx>0 && !visit(xx-1,yy)) || (xx+1<w && !visit(xx+1,yy)) ||
                (yy>0 && !visit(xx,yy-1)) || (yy+1<h && !visit(xx,yy+1)))return false;
        }
        if(!exterior)return false;
        for(int x=start;x<end;++x)if(cells[(y-y0)*w+x*step-x0]<2)return false;
        std::array<int,80> squares{};
        for(int yy=0;yy<h;++yy) {
            int diagonal=0;
            for(int xx=0;xx<w;++xx) {
                const int above=squares[xx],sx=x0+xx,sy=y0+yy;
                const bool outside=sx<=left-step || sx>=right+step || sy<=y-step || sy>=y+step;
                squares[xx]=cells[yy*w+xx]==3 && outside ? 1+(std::min)({above,diagonal,xx?squares[xx-1]:0}):0;
                if(squares[xx]>=step)return true;
                diagonal=above;
            }
        }
        return false;
    }
    bool AmbiguousBesideCard(const AnalysisLumaSource& src,const SubtitleInkSnapshot& cur,
        const SubtitleBoxRect& card,const SubtitleBoxObservation& current,CardCheck check,bool& unresolved) const {
        const auto& old=*seed.ink;const int step=cur.step;
        const auto first=std::lower_bound(cur.sourceRows.begin(),cur.sourceRows.end(),card.top);
        const auto end=std::lower_bound(first,cur.sourceRows.end(),seed.bottom);
        if(size_t(end-first)*cur.width>65536 || first==end || cur.rawBottomStart<0 ||
            first-cur.sourceRows.begin()<cur.rawBottomStart)return true;
        size_t inspected=0;
        const int limit=(std::min)(96,(std::max)(32,old.blackLimit+12));
        for(auto row=first;row!=end;++row) {
            const int y=int(row-cur.sourceRows.begin()),sy=*row;
            for(int x=0;x<cur.width;) {
                if((x*step>=card.left && x*step<card.right) || !cur.Get(x,y)){++x;continue;}
                const bool left=x*step<card.left;
                const int start=x;bool changed=false;
                do {
                    changed|=!old.Get(x,y) || cur.Get(x,y,true)!=old.Get(x,y,true);
                    ++x;
                } while(x<cur.width && (left?x*step<card.left:x*step>=card.right) && cur.Get(x,y));
                // Black backing appearing around an old scenery highlight
                // can turn the very same bright cells into possible text.
                for(int edge : {start-1,x})for(int dx=-1;dx<=1;++dx) {
                    const int sx=edge+dx;
                    if(sx>=0 && sx<cur.width)changed|=cur.Black(sx,y) && !old.Black(sx,y);
                }
                if(!changed)continue;
                // At the physical raster edge the far-side neighborhood does
                // not exist. Only a strong source can retain the hypothesis:
                // the entire remote, unowned run and its inboard margin must
                // form one uninterrupted lit strip right to the visible edge.
                const bool clippedLeft=start<3,clippedRight=x+2>=cur.width;
                if((check==CardCheck::BeginNomination || check==CardCheck::KeepVerifiedNomination) &&
                    (clippedLeft!=clippedRight)) {
                    const auto& group=current.text.bounds;const int height=group.bottom-group.top;
                    const int from=clippedLeft?0:(start-3)*step;
                    const int to=clippedRight?src.width:(std::min)(src.width,(x+3)*step);
                    bool exposed=group.Valid() && from>=0 && from<to &&
                        (to+height<=group.left || from>=group.right+height);
                    for(int cell=start;exposed && cell<x;++cell)
                        exposed=!cur.Get(cell,y,true) && !old.Get(cell,y,true);
                    const int lower=(std::min)(sy+step,seed.bottom-1);
                    if(sy-step<seed.top || lower<=sy)exposed=false;
                    for(int yy : {sy-step,sy,lower}) {
                        if(!exposed)break;
                        for(int xx=from;xx<to;++xx) {
                            AnalysisLumaSample q;
                            if(++inspected>32768 || !src.Sample(xx,yy,q))return true;
                            if(q.luma<=limit+32){exposed=false;break;}
                        }
                    }
                    if(exposed) {
                        if(!unresolved)DEBUGLOG_ENHANCED("VP subtitle recovery: reason=widened-card-lit-raster-edge source=%llu seed=%llu run=%d-%d y=%d",
                            last.acceptedSequence,seed.identity.acceptedSequence,start*step,x*step,sy);
                        unresolved=true;continue;
                    }
                }
                // One black sample at a movie edge is not an enclosing card.
                // Two dark flanks are ambiguous. With only one, require a
                // two-dimensional patch of independently lit source on the
                // exposed flank. Never count the verified card or encoded bar
                // as surrounding scene, or other bright glyph cores as movie.
                bool dark[2]{},litField[2]{};
                for(int side=0;side<2;++side) {
                    const int edge=side?x:start-1,dx=side?1:-1;
                    int patchRows=0,edgeRows=0,lo=1024,hi=0;
                    for(int dy=-step;dy<=step;dy+=step) {
                        // At the measured movie boundary use the last
                        // distinct native picture row for the exterior probe.
                        // A clipped patch still needs two observed rows.
                        const int yy=(std::min)(sy+dy,seed.bottom-1);
                        if(dy>0 && yy-sy<(step+1)/2)continue;
                        bool lit=true;int midtones=0,columns=0;
                        for(int i=0;i<3;++i) {
                            const int xx=(edge+dx*i)*step;
                            if(xx<0 || xx>=src.width || ++inspected>32768)return true;
                            if(Inside(card,xx,yy))continue;
                            AnalysisLumaSample q;if(!src.Sample(xx,yy,q))return true;
                            const bool neutral=std::abs(int(q.chromaU)-512)<=48 && std::abs(int(q.chromaV)-512)<=48;
                            lit &= q.luma>limit+32;
                            midtones+=q.luma<old.inkFloor-16 || !neutral;
                            lo=(std::min)(lo,int(q.luma));hi=(std::max)(hi,int(q.luma));++columns;
                        }
                        if(!lit || midtones<2)continue;
                        if(columns==3){++patchRows;continue;}
                        if(columns!=2)continue;
                        // This flank meets the measured card. Verify the
                        // current row's black margin inside its estimated
                        // edge before crediting the shorter exterior patch.
                        const int inner=dx<0?card.right-step:card.left;
                        bool margin=true;
                        for(int i=0;i<2;++i) {
                            const int xx=inner+dx*i*step;AnalysisLumaSample q;
                            if(Inside(seed.cue.lineBounds[0],xx,yy)){margin=false;break;}
                            if(++inspected>32768 || !src.Sample(xx,yy,q))return true;
                            if(q.luma>limit || std::abs(int(q.chromaU)-512)>48 ||
                               std::abs(int(q.chromaV)-512)>48){margin=false;break;}
                        }
                        edgeRows+=margin;
                    }
                    // A thin card around punctuation can be narrower than
                    // one grid step. Inspect every native column between the
                    // bright run and the surrounding patch on this scanline.
                    const int core=(side?x-1:start)*step;
                    for(int i=1;i<=3*step;++i) {
                        const int xx=core+dx*i;
                        if(xx<0 || xx>=src.width || ++inspected>32768)return true;
                        if(Inside(card,xx,sy))continue;
                        AnalysisLumaSample q;if(!src.Sample(xx,sy,q))return true;
                        if(q.luma<=limit && std::abs(int(q.chromaU)-512)<=48 && std::abs(int(q.chromaV)-512)<=48) {
                            dark[side]=true;break;
                        }
                    }
                    litField[side]=patchRows>=2 || (edgeRows==3 && hi-lo>=64);
                }
                if((dark[0] && dark[1]) || (dark[0] && !litField[1]) || (dark[1] && !litField[0])) {
                    if((check==CardCheck::BeginNomination || check==CardCheck::KeepVerifiedNomination) &&
                        OpensIntoMovie(src,current,card,start,x,y,limit,inspected)) {
                        if(!unresolved)DEBUGLOG_ENHANCED("VP subtitle recovery: reason=widened-card-open-movie-edge source=%llu seed=%llu run=%d-%d y=%d",
                            last.acceptedSequence,seed.identity.acceptedSequence,start*step,x*step,sy);
                        unresolved=true;continue;
                    }
                    if(check==CardCheck::KeepVerifiedNomination && Inside(current.text.bounds,start*step,sy) &&
                        Inside(current.text.bounds,(x-1)*step,sy) && MovingExterior(src,cur,card,start,x,y,limit,inspected)) {
                        if(!unresolved)DEBUGLOG_ENHANCED("VP subtitle recovery: reason=widened-card-moving-exterior source=%llu seed=%llu run=%d-%d y=%d",
                            last.acceptedSequence,seed.identity.acceptedSequence,start*step,x*step,sy);
                        unresolved=true;continue;
                    }
                    // On a strong result, an unresolved one-sided flank can
                    // touch the existing card: the grid cannot observe the
                    // far side of this exterior patch through the opaque
                    // card. This is no authority to draw. Only an ALREADY
                    // proved nomination may await a fresh, complete check.
                    const int gap=left?card.left-x*step:start*step-card.right;
                    const bool unresolvedAtCard=gap>=0 && gap<=step &&
                        (left ? dark[0] && !dark[1] : !dark[0] && dark[1]);
                    if(check==CardCheck::KeepVerifiedNomination && unresolvedAtCard) {
                        // New punctuation can cover the old card edge with
                        // a narrow extension. A continuous opaque margin
                        // spanning from the previous card beyond the current
                        // bright run is positive evidence for that extension.
                        // Look above and below the ink at native resolution.
                        const int from=left?start*step-step:card.right-step;
                        const int to=left?card.left+step:x*step+step;
                        if(from<0 || to>src.width || to-from>8*step)return true;
                        const int radius=(std::min)(8*step,(seed.cue.lineBounds[0].bottom-seed.cue.lineBounds[0].top)/4);
                        for(int direction : {-1,1}) {
                            int opaqueRows=0;
                            for(int offset=1;offset<=radius;++offset) {
                                const int yy=sy+direction*offset;if(yy<card.top || yy>=seed.bottom)break;
                                bool opaque=true;
                                for(int xx=from;xx<to;++xx) {
                                    AnalysisLumaSample q;
                                    if(++inspected>32768 || !src.Sample(xx,yy,q))return true;
                                    if(q.luma>limit || std::abs(int(q.chromaU)-512)>48 ||
                                       std::abs(int(q.chromaV)-512)>48){opaque=false;break;}
                                }
                                opaqueRows=opaque?opaqueRows+1:0;
                                if(opaqueRows>=2)return true;
                            }
                        }
                        if(!unresolved)DEBUGLOG_ENHANCED("VP subtitle recovery: reason=widened-card-unresolved-exterior source=%llu seed=%llu run=%d-%d y=%d",
                            last.acceptedSequence,seed.identity.acceptedSequence,start*step,x*step,sy);
                        unresolved=true;continue;
                    }
                    DEBUGLOG_ENHANCED("VP subtitle recovery reject: source=%llu reason=adjacent-backing run=%d-%d y=%d dark=%d/%d lit=%d/%d",
                        last.acceptedSequence,start*step,x*step,sy,dark[0],dark[1],litField[0],litField[1]);
                    return true;
                }
            }
        }
        return false;
    }
    bool RecoverFiniteCurrentCard(const AnalysisLumaSource& src,SubtitleBoxObservation& c,bool& measured,
        CardCheck check=CardCheck::Ordinary,bool* unresolvedEdge=nullptr) const {
        const auto& t=seed.cue;const auto& old=*seed.ink;const auto& cur=*c.ink;
        auto reject=[&](const char* why,int x=0,int y=0){
            DEBUGLOG_ENHANCED("VP subtitle recovery reject: source=%llu reason=finite-card-%s xy=%d,%d",c.identity.acceptedSequence,why,x,y);return false;
        };
        if(c.text.lineCount>1 || t.lineCount!=1 || !c.text.topSearchComplete ||
            !c.text.bottomSearchComplete || !t.capturePanelMeasured || !t.nearBarEligible ||
            !t.topSearchComplete || !t.bottomSearchComplete || !seed.verified.Valid() ||
            !ComparableGrid(old,cur,false))return false;
        const auto& line=t.lineBounds[0];SubtitleBoxRect card;
        std::array<SubtitleBoxRect,96> margins{};
        if(!CurrentCard(src,line,card,margins))return reject("unmeasured");
        measured=true;
        const int step=old.step;
        const int first=(card.left+step-1)/step,last=(card.right-1)/step;
        const int endY=(std::min)(c.height,seed.bottom+line.bottom-line.top);
        if(last<first || (last-first+1)*(endY-card.top)/step>32768)return false;
        std::array<AnalysisLumaSample,960> row;
        auto ink=std::make_shared<SubtitleInkSnapshot>(cur);
        ink->inkFloor=old.inkFloor;ink->blackLimit=old.blackLimit;ink->inkU=old.inkU;ink->inkV=old.inkV;
        std::fill(ink->ownedInk.begin(),ink->ownedInk.end(),uint64_t{});
        const int blackLimit=(std::min)(96,(std::max)(32,old.blackLimit+12));
        for(int y=0;y<cur.height;++y) {
            const int sy=cur.sourceRows[y];
            if(sy<card.top || sy>=endY)continue;
            if(!src.SampleRow(sy,first*step,step,row.data(),last-first+1))return false;
            for(int x=first;x<=last;++x) {
                const int sx=x*step;const auto& p=row[x-first];
                const bool palette=std::abs(int(p.chromaU)-old.inkU)<=80 && std::abs(int(p.chromaV)-old.inkV)<=80;
                const bool bright=palette && p.luma>=old.inkFloor;
                const bool black=p.luma<=blackLimit && std::abs(int(p.chromaU)-512)<=48 && std::abs(int(p.chromaV)-512)<=48;
                const bool nativeRow=Inside(line,sx,sy);
                if(bright && !nativeRow) {
                    // Row-specific visible edges follow the rounded top
                    // corners; a median side cannot classify their exterior.
                    bool exterior=false;
                    if(sy<line.top)for(const auto& m:margins) {
                        if(!m.Valid())break;
                        if(sy>=m.top && sy<m.bottom){exterior=sx<m.left || sx>=m.right;break;}
                    }
                    if(exterior)continue;
                    return reject("extra-ink",sx,sy);
                } // new character/row on this card
                const bool before=old.Get(x,y,true);
                if(nativeRow && before!=bright) {
                    bool nearby=false;
                    for(int dy=-1;dy<=1 && !nearby;++dy)for(int dx=-1;dx<=1;++dx)
                        nearby|=bright?old.Get(x+dx,y+dy,true):cur.Get(x+dx,y+dy);
                    if(!nearby && !(before && palette && !black))return reject("changed-glyph",sx,sy);
                }
                const size_t bit=size_t(y)*cur.width+x,w=bit/64;const uint64_t mask=uint64_t{1}<<(bit%64);
                const bool owned=nativeRow && (bright || (before && palette && !black));
                ink->ownedInk[w]|=owned?mask:0;
                // Native-fringe ownership is provisional until the final
                // per-cell bright-core check on this source succeeds.
                ink->rawInk[w]=(ink->rawInk[w]&~mask)|((bright || owned)?mask:0);
                ink->blackBacking[w]=(ink->blackBacking[w]&~mask)|(black?mask:0);
            }
        }
        bool unresolved=false;
        if(check!=CardCheck::Ordinary && AmbiguousBesideCard(src,cur,card,c,check,unresolved))return reject("possible-adjacent-card");
        if(unresolvedEdge)*unresolvedEdge=unresolved;
        if(NewBackedCompanion(src,cur,line,card))return reject("plausible-companion");
        unsigned boundaryChecks=0;
        const auto sceneBoundary=[&](int sx,int sy) {
            // A sampled row one pixel outside the opposite bar can share
            // the neighboring movie's resampling ramp. Prove dark beyond
            // it, rising current luma toward picture, and a broad unbacked
            // midtone field on BOTH sides. A black-backed caption fails.
            if(sy!=seed.top-1 || sx<4*step || sx+4*step>=src.width || ++boundaryChecks>256)return false;
            AnalysisLumaSample bar{},edge{},picture{};
            if(!src.Sample(sx,sy-2,bar) || !src.Sample(sx,sy,edge) || !src.Sample(sx,sy+2,picture) ||
                bar.luma>blackLimit || picture.luma<=edge.luma+16)return false;
            int low=1024,high=0;
            for(int dy : {1,1+step,1+2*step})for(int dx=-4;dx<=4;++dx) {
                AnalysisLumaSample q;if(!src.Sample(sx+dx*step,sy+dy,q) || q.luma<=old.blackLimit+85)return false;
                low=(std::min)(low,int(q.luma));high=(std::max)(high,int(q.luma));
            }
            return high-low>=64;
        };
        // No new mark may appear elsewhere in either encoded bar.
        for(size_t w=0;w<cur.rawInk.size();++w) {
            const uint64_t bits=cur.rawInk[w]&~old.rawInk[w];
            if(!bits)continue;
            for(int b=0;b<64;++b)if(bits&(uint64_t{1}<<b)) {
                const int i=int(w*64)+b,x=i%cur.width,y=i/cur.width;
                if(y>=cur.height)return false;
                const int sy=cur.sourceRows[y];
                if((sy<seed.top || sy>=seed.bottom) && !Inside(line,x*step,sy) &&
                    !sceneBoundary(x*step,sy))return reject("bar-addition",x*step,sy);
            }
        }
        return PublishCurrentRows(src,c,t,ink);
    }
    // When grouping retained every established row but also nominated a
    // distant interior object, the union can fail its maximum-height check.
    // Remove only a row outside the detector's own companion and bar reach.
    // The remaining glyphs and backing must independently pass on THIS source.
    bool RecoverCompleteCurrentRows(const AnalysisLumaSource& src,SubtitleBoxObservation& c) const {
        const auto& t=seed.cue;const auto& old=*seed.ink;const auto& cur=*c.ink;
        auto reject=[&](const char* why,int x=0,int y=0) {
            DEBUGLOG_ENHANCED("VP subtitle recovery reject: source=%llu reason=current-row-%s xy=%d,%d",c.identity.acceptedSequence,why,x,y);return false;
        };
        if(!t.anchor.Valid() || !t.topSearchComplete || !t.bottomSearchComplete ||
            !c.text.topSearchComplete || !c.text.bottomSearchComplete || !ComparableGrid(old,cur) ||
            !t.capturePanelMeasured || !t.nearBarEligible || !seed.verified.Valid())return reject("context");
        const int h=t.anchor.bottom-t.anchor.top;
        int slots[3]{},matched=0,excluded=0;
        for(int i=0;i<c.text.lineCount;++i) {
            const auto& r=c.text.lineBounds[i];
            if(!r.Valid())return reject("row-bounds");
            if(matched<t.lineCount && SubtitleBoxLookahead::SameLine(t.lineBounds[matched],r,cur.step)) {
                slots[matched++]=i;continue;
            }
            if(++excluded!=1 || r.top<=seed.top+seed.nearBar+2*h ||
                r.bottom>=seed.bottom-seed.nearBar-2*h ||
                !(r.bottom<t.anchor.top-3*h || r.top>t.anchor.bottom+3*h) ||
                !(r.bottom<seed.verified.top || r.top>seed.verified.bottom))return reject("plausible-extra",r.top,r.bottom);
        }
        if(excluded!=1 || matched!=t.lineCount)return reject("slot-count");
        auto text=t;
        auto ink=std::make_shared<SubtitleInkSnapshot>(cur);
        std::fill(ink->ownedInk.begin(),ink->ownedInk.end(),uint64_t{});
        for(int i=0;i<matched;++i) {
            const auto& line=c.text.lineBounds[slots[i]];
            // Recover the full current native row, including independently
            // measured interior components and punctuation.
            const auto first=std::lower_bound(cur.sourceRows.begin(),cur.sourceRows.end(),line.top);
            const auto last=std::lower_bound(first,cur.sourceRows.end(),line.bottom);
            const int left=(std::max)(0,line.left/cur.step),right=(std::min)(cur.width,(line.right+cur.step-1)/cur.step);
            for(auto it=first;it!=last;++it)for(int x=left;x<right;++x) {
                const int y=int(it-cur.sourceRows.begin());
                const bool before=old.Get(x,y,true),now=cur.Get(x,y,true);
                if(before!=now) {
                    const auto& opposite=now?old:cur;bool attached=false;
                    for(int dy=-1;dy<=1 && !attached;++dy)for(int dx=-1;dx<=1;++dx)
                        attached|=opposite.Get(x+dx,y+dy,true);
                    if(!attached)return reject("detached-change",x*cur.step,*it);
                }
                if(now){const size_t bit=size_t(y)*cur.width+x;ink->ownedInk[bit/64]|=uint64_t{1}<<(bit%64);}
            }
            text.lineBounds[i]=line;
        }
        return PublishCurrentRows(src,c,text,ink);
    }
    bool PublishCurrentRows(const AnalysisLumaSource& src,SubtitleBoxObservation& c,SubtitleBoxResult current,
        const std::shared_ptr<SubtitleInkSnapshot>& ink) const {
        const auto& t=seed.cue;auto observation=c;auto& text=observation.text;text=std::move(current);
        text.cue=0;text.held=false;text.revised=false;text.confirmationPending=false;text.observations=0;
        text.provenSourcePanel={};text.cleanupEstimate={};text.cleanupEstimateSamples=0; text.cleanupEstimateContext={};
        text.cleanupEstimateGeneration=text.cleanupEstimateSource=0;text.cleanupEstimateReason="none";text.panelTopEdges={};
        const auto proof=ProveCurrentSubtitleGlyphBacking(src,text,ink.get(),64000,true);
        if(!proof.accepted){DEBUGLOG_ENHANCED("VP subtitle recovery reject: source=%llu reason=publish-%s xy=%d,%d",c.identity.acceptedSequence,proof.reason,proof.mismatchX,proof.mismatchY);return false;}
        observation.ink=ink;observation.continuityEvidence.reset();
        auto reference=observation;reference.identity=seed.identity;reference.ink=seed.ink;reference.text=t;
        SubtitleBoxLookahead::InkMatchDiagnostics comparison;
        if(!SubtitleBoxLookahead::ConfidentSameInk(reference,observation,&comparison) || !comparison.backingConfirmed){
            DEBUGLOG_ENHANCED("VP subtitle recovery reject: source=%llu reason=compare-%s xy=%d,%d",c.identity.acceptedSequence,comparison.reason,comparison.minimumCoverage,comparison.maximumDifference);return false;
        }
        // A cue match preserves placement. Its current raw fingerprint must
        // still describe this source when Smooth Motion tests a cue boundary.
        text.signature={};text.anchorSignature={};text.lineSignatures={};
        auto unpadded=text.lineBounds[0];
        for(int i=1;i<text.lineCount;++i) {
            const auto& l=text.lineBounds[i];
            unpadded={(std::min)(unpadded.left,l.left),(std::min)(unpadded.top,l.top),
                (std::max)(unpadded.right,l.right),(std::max)(unpadded.bottom,l.bottom)};
        }
        const auto bucket=[](int value,int low,int high,int bins){
            return (std::min)(bins-1,(value-low)*bins/(high-low));
        };
        for(int i=0;i<text.lineCount;++i) {
            const auto& line=text.lineBounds[i];
            std::array<uint16_t,1024> samples{},cores{};
            const bool anchor=SubtitleBoxLookahead::SameLine(t.anchor,line,ink->step);
            if(anchor)text.anchor=line;
            const auto start=std::lower_bound(ink->sourceRows.begin(),ink->sourceRows.end(),line.top);
            const auto last=std::lower_bound(start,ink->sourceRows.end(),line.bottom);
            for(auto row=start;row!=last;++row)for(int x=(line.left+ink->step-1)/ink->step;x*ink->step<line.right;++x) {
                const int sx=x*ink->step,sy=*row;
                const int bx=bucket(sx,line.left,line.right,64),by=bucket(sy,line.top,line.bottom,16);
                const int cell=64*by+bx;++samples[cell];
                if(!ink->Get(x,int(row-ink->sourceRows.begin()),true))continue;
                ++cores[cell];
                if(anchor)text.anchorSignature[by]|=uint64_t{1}<<bx;
                text.signature[bucket(sy,unpadded.top,unpadded.bottom,16)]|=
                    uint64_t{1}<<bucket(sx,unpadded.left,unpadded.right,64);
            }
            for(size_t j=0;j<samples.size();++j)if(samples[j])
                text.lineSignatures[i][j]=uint8_t((255*cores[j]+samples[j]/2)/samples[j]);
        }
        text.diagnosticComponentCount=c.text.diagnosticComponentCount;
        const auto clip=[&](const SubtitleBoxRect& r) {
            const auto& v=proof.verifiedBounds;
            const SubtitleBoxRect b{(std::max)(r.left,v.left),(std::max)({r.top,v.top,c.pictureTop}),
                (std::min)(r.right,v.right),(std::min)({r.bottom,v.bottom,c.pictureBottom})};
            return b.Valid()?b:SubtitleBoxRect{};
        };
        text.sourcePanel=clip(t.sourcePanel);text.capturePanel=clip(t.capturePanel);
        for(int i=0;i<text.lineCount;++i) {
            text.linePanels[i]=clip(t.linePanels[i]);text.lineCapturePanels[i]=clip(t.lineCapturePanels[i]);
        }
        text.diagnosticReason="displayed-cue-current-pixels";observation.glyphLocalProofReason=text.diagnosticReason;
        observation.glyphLocalVerifiedBounds=proof.verifiedBounds;observation.glyphLocalBlackFloor=proof.blackFloor;
        observation.glyphSupportIdentity=c.identity;observation.glyphSupportPolicy=c.policyGeneration;
        observation.glyphSupportContinuity=c.continuityGeneration;observation.glyphSupportTop=c.pictureTop;
        observation.glyphSupportBottom=c.pictureBottom;
        const bool top=t.anchor.top+t.anchor.bottom<c.pictureTop+c.pictureBottom;
        observation.glyphLocalTop=!c.sharedNativePhysicalSupport && top;
        observation.glyphLocalBottom=!c.sharedNativePhysicalSupport && !top;
        c=std::move(observation);return true;
    }

public:
    void Learn(const Seed& s) {
        if(s.recovered)return;
        seed=s;last={};replacementFor=0;firstWidenedSource=0;lastWidenedInk.reset();
    }
    bool Apply(const AnalysisLumaSource& src,SubtitleBoxObservation& c,double fps) {
        if(!seed.ink) {
            if(replacementFor && SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(c))
                c.displayedSeedReplacementFor=replacementFor;
            return false;
        }
        const auto& a=seed.identity;const auto& b=c.identity;
        const auto& old=*seed.ink;
        auto reject=[&](const char* reason,int row=-1,int x=-1,int y=-1,int value=-1,int reference=-1){
            DEBUGLOG_ENHANCED("VP subtitle recovery reject: generation=%llu source=%llu source_frame=%llu seed=%llu cue=%llu prior_rows=%d full_rows=%d reason=%s row_index=%d xy=%d,%d measured=%d reference=%d",
                b.transportGeneration,b.acceptedSequence,b.sourceFrameNumber,a.acceptedSequence,seed.cue.cue,seed.cue.lineCount,c.text.lineCount,reason,row,x,y,value,reference);
            return false;
        };
        if(c.discontinuity || b.transportGeneration!=a.transportGeneration || b.sourceFormatGeneration!=a.sourceFormatGeneration ||
            b.analysisDomainKey!=a.analysisDomainKey || b.viewportGeneration!=a.viewportGeneration || b.rendererGeneration!=a.rendererGeneration ||
            c.policyGeneration!=seed.policy || c.continuityGeneration!=seed.continuity || c.width!=seed.width || c.height!=seed.height ||
            c.scriptHint!=seed.script || c.nearBarDistance!=seed.nearBar || c.optimizationMode!=seed.optimization ||
            c.pictureTop!=seed.top || c.pictureBottom!=seed.bottom || !c.sharedPicture.AvailableFor(b,c.width,c.height) ||
            c.sharedPicture.bounds.left!=seed.movieLeft || c.sharedPicture.bounds.right!=seed.movieRight ||
            b.acceptedSequence<=a.acceptedSequence || b.sourceFrameNumber<=a.sourceFrameNumber ||
            b.sourceFrameNumber-a.sourceFrameNumber!=b.acceptedSequence-a.acceptedSequence || b.captureTimestamp<=a.captureTimestamp ||
            !(fps>0 && fps<=240) || b.acceptedSequence-a.acceptedSequence>(std::min)(96.0,3*fps) ||
            (last.acceptedSequence && (b.acceptedSequence!=last.acceptedSequence+seed.stride || b.captureTimestamp<=last.captureTimestamp))){
            reject("context-order-or-lease");firstWidenedSource=0;lastWidenedInk.reset();seed={};return false;
        }
        last=b;
        const auto retire=[&] {
            replacementFor=a.acceptedSequence;
            if(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(c))c.displayedSeedReplacementFor=replacementFor;
            firstWidenedSource=0;lastWidenedInk.reset();seed={};
        };
        if(firstWidenedSource && b.acceptedSequence-firstWidenedSource>=8u*seed.stride) {
            reject("widened-card-lease");retire();return false;
        }
        if(!c.analyzed || c.analysisRefresh || c.pendingRefresh || c.cadenceSkipped || c.text.workLimit ||
            !SubtitleBoxLookahead::HasSharedNativeGeometry(c) || !c.ink || !c.ink->rawEvidenceComplete || !c.ink->paletteValid) {
            reject("incomplete-current-evidence");if(firstWidenedSource)retire();return false;
        }
        const auto& t=seed.cue;
        if(t.lineCount<1 || t.lineCount>3 || c.text.lineCount<0 || c.text.lineCount>3){
            reject("invalid-row-count");if(firstWidenedSource)retire();return false;
        }
        const bool strong=SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(c);
        const bool missingCard=!c.text.detected && c.text.lineCount==0 && c.text.diagnosticReason &&
            std::strcmp(c.text.diagnosticReason,"card-background-not-dark")==0;
        if(firstWidenedSource && (!strong || !OneLineWidening(t,c.text,old.step))) {
            bool measured=false;
            const bool recovered=missingCard && RecoverFiniteCurrentCard(src,c,measured,CardCheck::Complete);
            if(!recovered)reject("widened-card-released");
            // Spend the nomination even after success. The retired token
            // permits the next fresh group to publish but cannot seed this recovery.
            if(recovered) {
                DEBUGLOG_ENHANCED("VP subtitle recovery: reason=used-widened-card source=%llu seed=%llu first=%llu",
                    b.acceptedSequence,a.acceptedSequence,firstWidenedSource);
                c.displayedSeedReplacementFor=replacementFor=a.acceptedSequence;firstWidenedSource=0;lastWidenedInk.reset();seed={};
            }
            else retire();
            return recovered;
        }
        // A widened one-row measurement can be rejected as extra scene content
        // by presentation. Keep only the original, nonrenewing nomination when
        // the complete current search corroborates it. Always return the strong
        // current decision, and retire a changed or erased cue immediately.
        const bool contracted=strong && OneStepContraction(t,c.text,old.step);
        if(strong && c.text.lineCount>=t.lineCount && !contracted){
            bool changedOwnership=false;
            if(c.text.signature!=t.signature || OneLineWidening(t,c.text,old.step)) {
                changedOwnership=!c.text.topSearchComplete || !c.text.bottomSearchComplete ||
                    !ComparableGrid(old,*c.ink);
                // A newly owned character retires the nomination even when
                // every old letter survived. A later undercount must never
                // resurrect a displayed prefix of a genuinely changed cue.
                for(size_t i=0;!changedOwnership && i<old.ownedInk.size();++i)
                    changedOwnership=(old.ownedInk[i]&~c.ink->rawInk[i])!=0 ||
                        (c.ink->ownedInk[i]&~old.ownedInk[i])!=0;
            }
            if((changedOwnership || firstWidenedSource) && OneLineWidening(t,c.text,old.step)) {
                // The positive measurement remains the renderer's decision.
                // Only the original, independent finite-card hypothesis can
                // survive this conflict, after proving it on this very source.
                auto checked=c;bool measured=false,unresolved=false;
                const auto check=firstWidenedSource?CardCheck::KeepVerifiedNomination:CardCheck::BeginNomination;
                if(RecoverFiniteCurrentCard(src,checked,measured,check,&unresolved)) {
                    if(!firstWidenedSource)firstWidenedSource=b.acceptedSequence;
                    lastWidenedInk=c.ink;
                    c.displayedSeedReplacementFor=a.acceptedSequence;
                    DEBUGLOG_ENHANCED("VP subtitle recovery: reason=%s source=%llu seed=%llu first=%llu",
                        unresolved?"retained-widened-card-unresolved-exterior":"verified-widened-card",b.acceptedSequence,a.acceptedSequence,firstWidenedSource);
                    return false;
                }
                reject("widened-card-unverified");retire();return false;
            }
            if(c.text.lineCount!=t.lineCount || changedOwnership) {
                replacementFor=seed.identity.acceptedSequence;c.displayedSeedReplacementFor=replacementFor;
                DEBUGLOG_ENHANCED("VP subtitle recovery reject: source=%llu reason=retire-current-grouping seed=%llu changed_ownership=%d",
                    c.identity.acceptedSequence,replacementFor,changedOwnership);
                seed={};
            }
            return false;
        }
        const bool extraRow=c.text.lineCount==t.lineCount+1 && !c.text.detected &&
            c.text.diagnosticReason && std::strcmp(c.text.diagnosticReason,"unbounded-current-cue")==0;
        const bool localWorkLimit=!c.text.detected && c.text.lineCount==t.lineCount+1 &&
            c.text.diagnosticReason && std::strcmp(c.text.diagnosticReason,"local-work-limit")==0;
        if((extraRow || localWorkLimit) && RecoverCompleteCurrentRows(src,c))return true;

        if(!strong || contracted) {
            bool measured=false;
            if(RecoverFiniteCurrentCard(src,c,measured))return true;
            if(measured)return false; // A contradicted finite card cannot authorize a weaker legacy path.
        }
        const bool strict=extraRow || missingCard || contracted;
        if(c.text.lineCount>t.lineCount && !extraRow)return reject("additional-row");
        if(strict) {
            if(!c.text.topSearchComplete || !c.text.bottomSearchComplete ||
                !t.topSearchComplete || !t.bottomSearchComplete)return reject("search-not-complete");
            if(!t.capturePanelMeasured || !t.nearBarEligibilityMeasured || !t.nearBarEligible ||
                !t.sourcePanel.Valid() || !t.anchor.Valid() || !seed.verified.Valid())
                return reject("acquired-card-unavailable");
            if(!(t.anchor.top<seed.top && t.anchor.bottom>seed.top) &&
               !(t.anchor.top<seed.bottom && t.anchor.bottom>seed.bottom))return reject("acquired-anchor-not-crossing");
            if(!ComparableGrid(old,*c.ink))return reject("grid-or-palette-changed");
            // A complete strong current grouping already tested both bars and
            // returned exactly the established slots. Verify additions in the
            // measured footprint below, without rescanning unrelated scenery.
            if(contracted)for(size_t i=0;i<old.ownedInk.size();++i)
                if(c.ink->ownedInk[i]&~old.ownedInk[i])return reject("new-current-owned-ink");
            if(!contracted && SearchHasNovelCaption(src,*c.ink))return reject("potential-novel-caption");
        }
        unsigned matchedSlots=0;
        int extraRows=0;
        // Every newly nominated row must fit an established slot.
        for(int i=0;i<c.text.lineCount;++i){
            bool fits=false;
            const auto& r=c.text.lineBounds[i];
            for(int j=0;j<t.lineCount;++j) {
                const auto& p=t.lineBounds[j];const int e=old.step;
                if(r.Valid() && r.left>=p.left-e && r.right<=p.right+e && r.top>=p.top-e && r.bottom<=p.bottom+e) {
                    fits=true;matchedSlots|=1u<<j;
                }
            }
            if(!fits){
                if(!extraRow || ++extraRows!=1 || !r.Valid() || r.left<0 || r.right>c.width ||
                   r.top<seed.top || r.bottom>seed.bottom ||
                   !(r.bottom<t.bounds.top || r.top>t.bounds.bottom))
                    return reject("row-outside-slot",i,r.left,r.top,r.right,r.bottom);
                // The extra picture-side grouping must have the same raw strokes
                // AND their backing as the original unowned scene at these
                // positions. Geometry or distance alone never dismisses a row.
                const auto& cur=*c.ink;
                const int left=(std::max)(0,r.left/old.step-2);
                const int right=(std::min)(old.width,(r.right+old.step-1)/old.step+2);
                const auto first=std::lower_bound(old.sourceRows.begin(),old.sourceRows.end(),r.top-2*old.step);
                const auto end=std::lower_bound(first,old.sourceRows.end(),r.bottom+2*old.step);
                if(right<=left || end==first || size_t(end-first)*(right-left)>65536)return reject("extra-row-budget");
                bool witnessed=false;
                for(auto it=first;it!=end;++it)for(int x=left;x<right;++x) {
                    const int y=int(it-old.sourceRows.begin());
                    witnessed|=Inside(r,x*old.step,*it) && cur.Get(x,y);
                    if(old.Get(x,y,true) || old.Get(x,y)!=cur.Get(x,y) ||
                        old.Black(x,y)!=cur.Black(x,y))return reject("extra-row-changed",i,x*old.step,*it);
                }
                if(!witnessed)return reject("extra-row-unread",i);
            }
        }
        if(extraRow && (matchedSlots!=(1u<<t.lineCount)-1 || extraRows!=1))return reject("unmatched-cue-row");
        const auto& cur=*c.ink;
        if(old.step<=0 || old.width!=cur.width || old.height!=cur.height || old.sourceRows!=cur.sourceRows ||
            old.step!=cur.step || old.sourceRows.size()!=size_t(old.height) || old.rawInk.size()!=cur.rawInk.size() ||
            cur.ownedInk.size()!=cur.rawInk.size() || cur.blackBacking.size()!=cur.rawInk.size())return reject("grid-mismatch");
        auto roi=t.bounds;
        auto include=[&](SubtitleBoxRect r){if(r.Valid())roi={(std::min)(roi.left,r.left),(std::min)(roi.top,r.top),
            (std::max)(roi.right,r.right),(std::max)(roi.bottom,r.bottom)};};
        include(t.sourcePanel);include(t.capturePanel);include(seed.verified);
        for(int i=0;i<t.lineCount;++i){include(t.lineCapturePanels[i]);include(t.linePanels[i]);}
        if(!roi.Valid() || roi.left<0 || roi.top<0 || roi.bottom>src.height || roi.right>src.width)return reject("invalid-region");
        const int l=(roi.left+old.step-1)/old.step,r=(roi.right+old.step-1)/old.step;
        auto first=std::lower_bound(old.sourceRows.begin(),old.sourceRows.end(),roi.top);
        auto end=std::lower_bound(first,old.sourceRows.end(),roi.bottom);
        if(r<=l || r>old.width || r-l>960 || (end-first)*(r-l)>65536)return reject("region-budget");
        auto ink=std::make_shared<SubtitleInkSnapshot>(cur);
        std::array<AnalysisLumaSample,960> row;
        int expected[3]{},present[3]{},back[3]{},dark[3]{},added=0,blackFloor=1024;
        int panelBack[4]{},panelDark[4]{};
        for(auto it=first;it!=end;++it){
            const int y=int(it-old.sourceRows.begin()),sy=*it;
            if(!src.SampleRow(sy,l*old.step,old.step,row.data(),r-l))return reject("sample-unavailable",-1,l*old.step,sy);
            for(int x=l;x<r;++x){
                const auto& v=row[x-l];const int sx=x*old.step;
                const bool bright=v.luma>=old.inkFloor && std::abs(int(v.chromaU)-old.inkU)<=80 && std::abs(int(v.chromaV)-old.inkV)<=80;
                const bool black=v.luma<=old.blackLimit && std::abs(int(v.chromaU)-512)<=48 && std::abs(int(v.chromaV)-512)<=48;
                const bool panel=Inside(t.sourcePanel,sx,sy);
                bool owned=false;
                for(int i=0;i<t.lineCount;++i)if(Inside(t.lineBounds[i],sx,sy)){
                    if(old.Get(x,y,true)){
                        const bool currentEdge=strict && !bright && v.luma>old.blackLimit &&
                            std::abs(int(v.chromaU)-old.inkU)<=80 && std::abs(int(v.chromaV)-old.inkV)<=80;
                        if(strict && !bright && !currentEdge)return reject("acquired-stroke-missing",i,sx,sy);
                        ++expected[i];owned=bright || currentEdge;present[i]+=owned;
                    }
                    if(old.Black(x,y)){++back[i];dark[i]+=black;}
                }
                if(strict && Inside(t.bounds,sx,sy) && bright && !old.Get(x,y))
                    return reject("new-footprint-ink",-1,sx,sy);
                if(strict && panel && old.Black(x,y) && !black)return reject("current-card-changed",-1,sx,sy);
                if(panel && old.Black(x,y)){
                    const auto& p=t.sourcePanel;const int bin=4*(sx-p.left)/(p.right-p.left);
                    ++panelBack[bin];panelDark[bin]+=black;
                }
                if((panel || sy<seed.top || sy>=seed.bottom || owned) && bright && !old.Get(x,y) && ++added>3)return reject("added-ink",-1,sx,sy,v.luma,old.inkFloor);
                if(black)blackFloor=(std::min)(blackFloor,int(v.luma));
                const size_t idx=size_t(y)*old.width+x,w=idx/64;const uint64_t bit=uint64_t{1}<<(idx%64);
                ink->ownedInk[w]=(ink->ownedInk[w]&~bit)|(owned?bit:0);
                ink->rawInk[w]=(ink->rawInk[w]&~bit)|((bright || owned)?bit:0);
                ink->blackBacking[w]=(ink->blackBacking[w]&~bit)|(black?bit:0);
            }
        }
        for(int i=0;i<t.lineCount;++i){
            if(expected[i]<8 || present[i]*100<expected[i]*98)return reject("row-ink-coverage",i,-1,-1,present[i],expected[i]);
            if(back[i]<8 || dark[i]*100<back[i]*95)return reject("row-backing-coverage",i,-1,-1,dark[i],back[i]);
        }
        if(t.sourcePanel.Valid())for(int i=0;i<4;++i)if(panelBack[i]<4 || panelDark[i]*100<panelBack[i]*90)return reject("panel-backing-coverage",-1,-1,-1,panelDark[i],panelBack[i]);
        if(blackFloor>96)return reject("black-floor",-1,-1,-1,blackFloor,96);
        SubtitleBoxRect verified=seed.verified;
        if(strict) {
            // Owned bits from an outlying grouping cannot survive as caption
            // pixels. Retain only the acquired strokes verified on this source.
            for(size_t i=0;i<ink->ownedInk.size();++i)ink->ownedInk[i]&=old.ownedInk[i];
            const auto proof=ProveCurrentSubtitleGlyphBacking(src,t,ink.get());
            if(!proof.accepted)return reject(proof.reason);
            verified=proof.verifiedBounds;
        }
        auto& out=c.text;
        out.detected=true;out.lineCount=t.lineCount;out.bounds=t.bounds;out.anchor=t.anchor;out.signature=t.signature;
        out.anchorSignature=t.anchorSignature;out.lineBounds=t.lineBounds;out.lineSignatures=t.lineSignatures;out.linePanels=t.linePanels;
        out.capturePanel=t.capturePanel;out.capturePanelMeasured=t.capturePanelMeasured;out.sourcePanel=t.sourcePanel;out.lineCapturePanels=t.lineCapturePanels;
        if(strict) {
            // We directly verified the old bar-crossing anchor on the same
            // accepted planes. Published finite-card/cleanup proof stays empty.
            // Only coordinates inside the freshly sampled current backing can
            // authorize capture. The original panel outside it is a layout
            // nomination only and does not become current cleanup evidence.
            const auto clip=[&](SubtitleBoxRect p) {
                const SubtitleBoxRect cut{(std::max)(p.left,verified.left),
                    (std::max)({p.top,verified.top,c.pictureTop}),(std::min)(p.right,verified.right),
                    (std::min)({p.bottom,verified.bottom,c.pictureBottom})};
                return cut.Valid()?cut:SubtitleBoxRect{};
            };
            out.sourcePanel=clip(t.sourcePanel);out.capturePanel=clip(t.capturePanel);
            for(int i=0;i<t.lineCount;++i){
                out.linePanels[i]=clip(t.linePanels[i]);out.lineCapturePanels[i]=clip(t.lineCapturePanels[i]);
            }
            out.nearBarEligibilityMeasured=out.nearBarEligible=true;
            out.diagnosticNearBarGap=0;
            out.provenSourcePanel={};out.cleanupEstimate={};out.cleanupEstimateSamples=0;
            out.cleanupEstimateReason="none";out.cleanupEstimateGeneration=out.cleanupEstimateSource=0;
            out.cleanupEstimateContext={};out.panelTopEdges={};
        }
        out.diagnosticReason="displayed-cue-current-pixels";c.glyphLocalProofReason=out.diagnosticReason;
        c.glyphLocalBlackFloor=blackFloor;c.ink=std::move(ink);c.continuityEvidence.reset();
        c.glyphLocalVerifiedBounds=verified;c.glyphSupportIdentity=b;c.glyphSupportPolicy=c.policyGeneration;
        c.glyphSupportContinuity=c.continuityGeneration;c.glyphSupportTop=c.pictureTop;c.glyphSupportBottom=c.pictureBottom;
        const bool top=t.anchor.top+t.anchor.bottom<c.pictureTop+c.pictureBottom;
        c.glyphLocalTop=!c.sharedNativePhysicalSupport && top;c.glyphLocalBottom=!c.sharedNativePhysicalSupport && !top;
        return true;
    }
};
