#include "glass.h"
#include "menu.h"
#include "filesystem/watch.h"
#include <objidl.h>
#include <gdiplus.h>
#include <cmath>

namespace {
constexpr Text tabs[]{Text::SpaceFolders,Text::SpaceLargest,Text::SpaceTypes,Text::SpaceReview};
constexpr Text groups[]{
    Text::Videos,Text::Pictures,Text::Music,Text::SpaceArchives,Text::SpaceInstallers,
    Text::Documents,Text::SpaceCode,Text::SpaceApps,Text::Other,Text::SpaceOldInstaller,
    Text::SpaceArchive,Text::SpaceDormant,Text::SpaceTemp,Text::SpaceLogs,Text::SpaceDownloads,Text::SpaceDev
};
static_assert(std::size(groups)==size_t(SpaceKind::Count));
constexpr size_t reviewStart=size_t(SpaceKind::OldInstaller);
constexpr COLORREF typeColors[]{
    RGB(126,112,164),RGB(73,147,131),RGB(188,108,129),RGB(186,137,72),RGB(95,127,173),
    RGB(87,148,163),RGB(94,123,111),RGB(123,121,145),RGB(133,135,140)
};
static_assert(std::size(typeColors)==reviewStart);
constexpr int limits[]{0,100,500,1024,5120};
constexpr LPCWSTR filters[]{L"",L"> 100 MB",L"> 500 MB",L"> 1 GB",L"> 5 GB"};

wstring percent(Bytes part,Bytes total) {
    if (!part || !total) return L"0%";
    const int tenth=int(1000.*part/total+.5);
    if (!tenth) return L"<0.1%";
    return to_wstring(tenth/10)+L"."+to_wstring(tenth%10)+L"%";
}

LPCWSTR criteria(size_t group) {
    switch (SpaceKind(group)) {
    case SpaceKind::OldInstaller:
    case SpaceKind::OldDownload: return tr(Text::SpaceDownloadsRule);
    case SpaceKind::LargeArchive: return filters[2];
    case SpaceKind::OldLarge: return tr(Text::SpaceOldRule);
    case SpaceKind::Temporary: return tr(Text::SpaceTempRule);
    case SpaceKind::Logs: return L".log / .dmp  ≥ 10 MB";
    case SpaceKind::Dependencies: return L"node_modules / __pycache__";
    default: return L"";
    }
}

void usageBar(HDC dc,RECT rect,double part,COLORREF color) {
    using namespace Gdiplus;
    Graphics graphics(dc);
    graphics.SetSmoothingMode(SmoothingModeAntiAlias);
    const float thickness=float(rect.bottom-rect.top);
    const float start=rect.left+thickness/2, y=rect.top+thickness/2;
    const float length=rect.right-rect.left-thickness;
    if (length<=0) return;
    Color rail;
    rail.SetFromCOLORREF(mixColor(white,muted,.18f));
    Pen track(rail,thickness);
    Color tint;
    tint.SetFromCOLORREF(color);
    Pen fillBar(tint,thickness);
    for (auto pen:{&track,&fillBar}) pen->SetLineCap(LineCapRound,LineCapRound,DashCapRound);
    graphics.DrawLine(&track,start,y,start+length,y);
    if (part>0) graphics.DrawLine(&fillBar,start,y,start+length*float(part),y);
}
}

void Window::rememberSpace() {
    constexpr size_t budget=16*1024*1024;
    const auto& job=*report;
    size_t bytes=sizeof(Analysis)+job.rows.capacity()*sizeof(ToolRow)+
        job.spaceOrder.capacity()*sizeof(size_t)+job.spaceEnds.capacity()*sizeof(Bytes);
    if (bytes>budget) return;
    for (const auto& row:job.rows) bytes+=row.path.native().capacity()*sizeof(wchar_t);
    for (const auto& item:job.details.items)
        bytes+=sizeof(SkippedPath)+sizeof(item)+item->path.native().capacity()*sizeof(wchar_t);
    const auto rankedBytes=[](const SpaceGroup& group) {
        size_t size=group.ranked.capacity()*sizeof(RankedFiles::value_type);
        for (const auto& file:group.ranked) size+=sizeof(SpaceFile)+file->path.native().capacity()*sizeof(wchar_t);
        return size;
    };
    bytes+=rankedBytes(job.stats.all);
    for (const auto& group:job.stats.groups) bytes+=rankedBytes(group);
    if (bytes>budget) return;
    report->historyBytes=bytes;
    spaceHistory.push_front(report);
    for (auto it=spaceHistory.begin()+1;it!=spaceHistory.end();++it) {
        bytes+=(*it)->historyBytes;
        if (bytes<=budget && it-spaceHistory.begin()<24) continue;
        spaceHistory.erase(it,spaceHistory.end());
        break;
    }
}

void Window::updateSpace() {
    auto& job=*report;
    if (job.ordering) return;
    const bool complete=job.ready || job.cancelled;
    if (!complete) {
        for (auto peer:spaceWindows) {
            if (peer==this) break;
            if (peer->report==report) return;
        }
    }
    if (job.profile && !complete) {
        std::shared_ptr<Analysis> snapshot;
        {
            std::lock_guard guard(job.batchLock);
            snapshot=std::move(job.profile->preview);
        }
        if (snapshot) {
            job.provisional=snapshot->provisional;
            job.rows=std::move(snapshot->rows);
            job.stats=std::move(snapshot->stats);
            job.total=snapshot->total;
            if (job.provisional) job.orderSpace();
        }
        const auto seconds=(GetTickCount64()-scanStarted)/1000;
        const auto done=job.profile->completed.load();
        const auto folders=job.profile->folders.load();
        for (auto peer:spaceWindows) {
            if (peer->report!=report) continue;
            if (!snapshot && peer->countedFolders==done && peer->totalFolders==folders && peer->scanSeconds==seconds) continue;
            peer->countedFolders=done;
            peer->totalFolders=folders;
            peer->scanSeconds=seconds;
            if (snapshot) {
                peer->displaySpace(job.provisional);
                InvalidateRect(peer->results,nullptr,FALSE);
            }
            peer->refreshReport();
        }
        return;
    }
    if (job.profile && (job.provisional || job.spaceOrder.empty())) {
        countedFolders=totalFolders=0;
        job.provisional=false;
        job.rows.clear();
        job.spaceOrder.clear();
        job.spaceEnds.clear();
        job.stats={};
        job.total=0;
        for (auto peer:spaceWindows) {
            if (peer->report!=report) continue;
            ListView_SetItemCount(peer->results,0);
            peer->rowIndex.clear();
            peer->spaceFiles.clear();
            peer->spaceMarks.clear();
            peer->spaceLevels.clear();
        }
    }
    SpaceBatch batch;
    {
        std::lock_guard guard(job.batchLock);
        if (job.profile) job.profile->preview.reset();
        std::swap(batch,job.pending);
    }
    const auto seconds=(GetTickCount64()-scanStarted)/1000;
    if (!complete && seconds==scanSeconds && batch.added.empty() && batch.changes.empty() && !batch.capacity &&
        !batch.stats.all.count && !batch.skipped && batch.details.items.empty()) return;
    if (batch.capacity) {
        job.capacity=batch.capacity;
        job.free=batch.free;
        for (auto peer:spaceWindows) if (peer->report==report) peer->play(peer->graphMotion,600);
    }
    const auto previous=job.total;
    job.stats.merge(batch.stats);
    job.details.append(batch.details);
    job.total=job.stats.all.bytes;
    job.skipped+=batch.skipped;
    job.links+=batch.skipped;
    for (auto& row:batch.added) {
        if (row.directory()) ++totalFolders;
        job.rows.push_back(std::move(row));
    }
    for (const auto& change:batch.changes) {
        auto& row=job.rows[change.index];
        job.skipped+=change.skipped-row.skipped;
        job.links+=change.links-row.links;
        row.size=change.bytes;
        row.state=change.state;
        row.skipped=unsigned(change.skipped);
        row.links=unsigned(change.links);
        if (change.state==SizeState::Counting) continue;
        if (sizeMode!=SizeMode::Off && !job.cancelled)
            folderSizes.remember(row.path,{row.size,GetTickCount64(),job.hidden,row.state==SizeState::Partial});
        ++countedFolders;
    }
    // The final batch is now merged. All windows read the same frozen rows until the index is ready.
    const bool prepare=complete && !job.cancelled && job.rows.size()>=4096 && job.spaceOrder.empty();
    if (prepare) {
        job.ordering=true;
        std::thread([snapshot=report] {
            snapshot->orderSpace();
            snapshot->ordering=false;
            snapshot->notifySpace();
        }).detach();
    }
    const bool finished=complete && !prepare;
    if (finished) {
        if (!job.cancelled && !job.issue.empty()) ++job.skipped;
        const bool successful=!job.cancelled && job.issue.empty();
        if (successful) GetLocalTime(&job.scannedAt);
        if (successful && !job.superseded) {
            const auto refreshed=[&](const auto& old) {
                return old->hidden==job.hidden && under(old->root,job.root);
            };
            std::erase_if(spaceHistory,refreshed);
            std::erase_if(spacePrefetch,refreshed);
            rememberSpace();
            for (auto& child:job.children) {
                child->scannedAt=job.scannedAt;
                spacePrefetch.push_front(std::move(child));
            }
            size_t rows=0;
            for (auto it=spacePrefetch.begin();it!=spacePrefetch.end();++it) {
                rows+=(*it)->rows.size();
                if (rows<=8192 && it-spacePrefetch.begin()<7) continue;
                spacePrefetch.erase(it,spacePrefetch.end());
                break;
            }
        }
        if (!job.cancelled) job.children.clear();
    }
    for (auto peer:spaceWindows) {
        if (peer->report!=report) continue;
        if (previous!=job.total) {
            peer->spaceFrom+=Bytes((previous-peer->spaceFrom)*double(peer->spaceNumber.value));
            peer->play(peer->spaceNumber,finished?360:145);
        }
        peer->countedFolders=countedFolders;
        peer->totalFolders=totalFolders;
        peer->scanSeconds=seconds;
        if (finished) {
            peer->scanning=false;
            KillTimer(peer->hwnd,30);
        }
        const bool changed=!batch.changes.empty() || !batch.added.empty();
        if (finished) {
            peer->play(peer->spaceMotion,220);
            peer->displaySpace(false);
            peer->refreshReport();
            continue;
        }
        if (changed && !peer->reportFilter) {
            const int first=ListView_GetTopIndex(peer->results);
            const int end=first+ListView_GetCountPerPage(peer->results)+2;
            const int oldCount=int(peer->rowIndex.size());
            if (!batch.added.empty()) peer->displaySpace(false);
            const bool updatePage=previous!=job.total || (oldCount<end && !batch.added.empty());
            if (oldCount && updatePage) {
                ListView_RedrawItems(peer->results,first,std::min(end,int(peer->rowIndex.size()))-1);
            }
            if (!updatePage) {
                for (const auto& change:batch.changes) {
                    const int row=int(change.index);
                    if (row>=first && row<end) ListView_RedrawItems(peer->results,row,row);
                }
            }
        }
        if (peer->reportFilter && batch.stats.all.count) {
            const auto& rank=peer->spaceGroup<0?batch.stats.all:batch.stats.groups[peer->spaceGroup];
            if (rank.count) peer->displaySpace(false);
            if (peer->fileRanking()) {
                const RECT controls{peer->content.left,peer->px(214),peer->content.right,peer->reportY};
                InvalidateRect(peer->hwnd,&controls,FALSE);
            }
        }
        const RECT footer{peer->content.left,peer->content.bottom,peer->content.right,peer->content.bottom+peer->px(32)};
        InvalidateRect(peer->hwnd,&footer,FALSE);
        if (changed) InvalidateRect(peer->hwnd,&peer->spacePlot,FALSE);
        if (changed || batch.capacity) {
            const RECT meter{peer->content.left,peer->px(104),peer->content.right,peer->px(172)};
            InvalidateRect(peer->hwnd,&meter,FALSE);
        }
    }
}

void Window::separateSpaceResult() {
    const auto next=std::ranges::find_if(spaceWindows,[&](Window* peer){return peer!=this && peer->report==report;});
    if (next==spaceWindows.end()) return;
    if (scanning && report->spaceTarget==hwnd) report->spaceTarget=(*next)->hwnd;
    // Only copy the displayed rows when stopping or retrying in one of several views.
    auto copy=std::make_shared<Analysis>();
    copy->tool=Tool::Space;
    copy->root=report->root;
    copy->hidden=report->hidden;
    copy->rows=report->rows;
    copy->stats=report->stats;
    copy->details=report->details;
    copy->total=report->total;
    copy->skipped=report->skipped;
    copy->links=report->links;
    copy->capacity=report->capacity;
    copy->free=report->free;
    copy->scannedAt=report->scannedAt;
    copy->superseded=report->superseded;
    copy->historyBytes=report->historyBytes;
    copy->ready=!scanning;
    if (!scanning) std::replace(spaceHistory.begin(),spaceHistory.end(),report,copy);
    report=std::move(copy);
}

void Window::applySpaceRetry(const Analysis& retry,const vector<size_t>& indices) {
    separateSpaceResult();
    auto& job=*report;
    const auto& batch=retry.pending;
    auto& items=job.details.items;
    std::map<Path,size_t,PathOrder> affected;
    for (const auto& change:batch.changes) {
        const auto relative=items[indices[change.index]]->path.lexically_relative(job.root);
        const auto top=job.root / *relative.begin();
        auto [it,inserted]=affected.try_emplace(top);
        if (inserted) {
            const auto row=std::ranges::find(job.rows,top,&ToolRow::path);
            it->second=size_t(row-job.rows.begin());
        }
        auto& row=job.rows[it->second];
        row.size+=change.bytes;
        row.skipped=row.skipped-1+unsigned(change.skipped);
        row.links+=unsigned(change.links);
        if (row.state!=SizeState::Counting) row.state=row.skipped?SizeState::Partial:SizeState::Complete;
        job.skipped=job.skipped-1+change.skipped;
        job.links+=change.links;
    }
    for (const auto& [path,index]:affected) {
        const auto& row=job.rows[index];
        if (sizeMode!=SizeMode::Off && row.state!=SizeState::Counting)
            folderSizes.remember(path,{row.size,GetTickCount64(),job.hidden,row.skipped!=0});
    }
    for (const auto i:indices) items[i].reset();
    std::erase(items,nullptr);
    job.details.append(batch.details);
    job.stats.merge(batch.stats);
    job.total=job.stats.all.bytes;
    job.orderSpace();
    const auto retried=[&](const auto& snapshot) {
        if (snapshot->hidden!=job.hidden) return false;
        const auto relative=snapshot->root.lexically_relative(job.root);
        return !relative.empty() && affected.contains(job.root / *relative.begin());
    };
    std::erase_if(spacePrefetch,[&](const auto& snapshot) {
        return under(job.root,snapshot->root) || retried(snapshot);
    });
    const bool cached=std::erase(spaceHistory,report)!=0;
    std::erase_if(spaceHistory,retried);
    if (cached) rememberSpace();
    displaySpace(false);
    refreshReport();
}

void Window::displaySpace(bool reset) {
    stopSpaceSelection();
    const auto& job=*report;
    const auto& stats=job.stats;
    spaceLevels.clear();
    if (reset) {
        ListView_SetItemCount(results,0);
        rowIndex.clear();
        spaceMarks.clear();
        spaceFiles.clear();
        if (!scanning) play(spaceMotion,220);
        refreshReport();
    }
    if (reportFilter==0 && scanning && !job.provisional) {
        if (reset) layoutTool();
        while (rowIndex.size()<job.rows.size()) rowIndex.push_back(rowIndex.size());
        const bool empty=!ListView_GetItemCount(results);
        ListView_SetItemCountEx(results,int(rowIndex.size()),LVSICF_NOSCROLL|LVSICF_NOINVALIDATEALL);
        if (empty) InvalidateRect(results,nullptr,FALSE);
        return;
    }

    RankedFiles ranking;
    if (fileRanking()) {
        const auto& rank=spaceGroup<0?stats.all:stats.groups[spaceGroup];
        ranking=rank.ranked;
        if (reportFilter==1) std::erase_if(ranking,[&](const auto& file) {
            return file->size<=Bytes(limits[threshold])*1024*1024;
        });
        std::sort(ranking.begin(),ranking.end(),[](const auto& a,const auto& b) {
            if (a->size!=b->size) return a->size>b->size;
            return a->path<b->path;
        });
        if (scanning && !reset && ranking==spaceFiles) return;
    }

    // Preserve selections by file or group while incoming batches change the ranking.
    std::unordered_set<size_t> selected;
    std::unordered_set<const SpaceFile*> picked;
    const int focus=ListView_GetNextItem(results,-1,LVNI_FOCUSED);
    const auto focusedFile=fileRanking() && focus>=0?spaceFiles[focus].get():nullptr;
    const auto focusedRow=!fileRanking() && focus>=0?rowIndex[focus]:SIZE_MAX;
    for (int i=ListView_GetNextItem(results,-1,LVNI_SELECTED);i>=0;i=ListView_GetNextItem(results,i,LVNI_SELECTED)) {
        if (fileRanking()) picked.insert(spaceFiles[i].get());
        if (!fileRanking()) selected.insert(rowIndex[i]);
    }
    ListView_SetItemState(results,-1,0,LVIS_SELECTED|LVIS_FOCUSED);
    if (fileRanking()) spaceFiles=std::move(ranking);
    int restore=-1,top=0;
    if (reportFilter==0) {
        if (job.spaceOrder.empty()) report->orderSpace();
        rowIndex=job.spaceOrder;
        if (!spaceVisits.empty() && spaceVisits.back().folder.parent_path()==job.root) {
            const auto visit=std::move(spaceVisits.back());
            spaceVisits.pop_back();
            const auto found=std::ranges::find_if(rowIndex,[&](size_t index) {
                return job.rows[index].path==visit.folder;
            });
            if (found!=rowIndex.end()) {
                restore=int(found-rowIndex.begin());
                top=visit.top;
                if (visit.source.lock()==report && visit.total==job.total) {
                    for (const auto& [group,groupTop]:visit.groups) {
                        restore-=group.row;
                        enterSpaceGroup(group,groupTop);
                    }
                }
            }
        }
    }
    if (reportFilter>=2 && spaceGroup<0) {
        rowIndex.clear();
        const size_t end=reportFilter==2?reviewStart:stats.groups.size();
        for (size_t i=reportFilter==2?0:reviewStart;i<end;++i)
            if (stats.groups[i].count) rowIndex.push_back(i);
        std::stable_sort(rowIndex.begin(),rowIndex.end(),[&](size_t a,size_t b) {
            return stats.groups[a].bytes>stats.groups[b].bytes;
        });
    }
    if (reset) layoutTool();
    if (!reset) arrangeSpace();
    const int count=int(fileRanking()?spaceFiles.size():rowIndex.size());
    ListView_SetItemCountEx(results,count,LVSICF_NOSCROLL);
    if (restore<0 && (focus>=0 || !selected.empty() || !picked.empty())) {
        for (int i=0;i<count;++i) {
            const bool chosen=fileRanking()?picked.contains(spaceFiles[i].get()):selected.contains(rowIndex[i]);
            const bool focused=fileRanking()?spaceFiles[i].get()==focusedFile:rowIndex[i]==focusedRow;
            const UINT state=(chosen?LVIS_SELECTED:0)|(focused?LVIS_FOCUSED:0);
            if (state) ListView_SetItemState(results,i,state,state);
        }
    }
    if (restore>=0) selectSpaceRows(restore,1,top);
    if (reset && count) {
        if (restore<0) ListView_EnsureVisible(results,0,FALSE);
        enterList(results);
    }
    InvalidateRect(results,nullptr,FALSE);
}

wstring Window::SpaceMark::groupName() const {
    return wstring(tr(Text::Other))+L" \u00b7 "+to_wstring(count)+tr(Text::Items);
}

wstring Window::SpaceMark::summary(Bytes total) const {
    return groupName()+L"   \u00b7   "+formatSize(bytes)+L"   \u00b7   "+percent(bytes,total);
}

namespace {
constexpr int maxMapTiles=50;

// Each cut rounds one side and gives the rest to its neighbour. Both spans
// grow monotonically with the parent, including at single-pixel boundaries.
RECT takeSpace(RECT& rest,bool across,Bytes part,Bytes total) {
    RECT item=rest;
    const auto span=across?rest.right-rest.left:rest.bottom-rest.top;
    const auto length=LONG(std::round(span*(double(part)/total)));
    if (across) item.right=rest.left+=length;
    if (!across) item.bottom=rest.top+=length;
    return item;
}

struct TileWidth {
    int minimum,withName;
};

bool layoutSpaceTiles(vector<Window::SpaceMark>& marks,RECT plot,const TileWidth* widths,int minHeight,int stackHeight,int gap) {
    const int count=int(marks.size());
    std::array<Bytes,maxMapTiles+1> sums{};
    for (int i=0;i<count;++i) sums[i+1]=sums[i]+marks[i].bytes;
    // Prefer tiles that fit both fields, then favour compact rectangles over thin strips.
    const auto score=[&](int i,RECT r) {
        const int w=r.right-r.left,h=r.bottom-r.top;
        if (w<widths[i].minimum || h<minHeight) return -1.;
        const bool pair=h>=stackHeight || w>=widths[i].withName;
        const double shape=double(std::min(w,2*h))/std::max(w,2*h);
        const bool thin=w>6*h || h>3*w;
        return (pair?2.:1.)+shape-(thin?.5:0.);
    };
    using Boxes=std::array<RECT,maxMapTiles>;
    Boxes best;
    const auto partition=[&](auto& self,int begin,int end,RECT box,Boxes& boxes)->double {
        if (end==begin+1) {
            boxes[begin]=box;
            return score(begin,box);
        }
        const auto total=sums[end]-sums[begin];
        int mid=begin+1;
        while (mid<end-1 && double(sums[mid]-sums[begin])+marks[mid].bytes*.5<total*.5) ++mid;
        // Bound the depth even for geometrically decreasing sizes.
        const int limit=(end-begin+2)/3;
        mid=std::clamp(mid,begin+limit,end-limit);
        double quality=-1;
        Boxes trial;
        for (bool across:{true,false}) {
            auto rest=box;
            const auto head=takeSpace(rest,across,sums[mid]-sums[begin],total);
            if (head.right-head.left<widths[begin].minimum || rest.right-rest.left<widths[mid].minimum ||
                head.bottom-head.top<minHeight || rest.bottom-rest.top<minHeight) continue;
            const double right=self(self,mid,end,rest,trial);
            if (right<0) continue;
            const double left=self(self,begin,mid,head,trial);
            if (left<0 || left+right<=quality) continue;
            quality=left+right;
            std::copy(trial.begin()+begin,trial.begin()+end,boxes.begin()+begin);
        }
        return quality;
    };
    double quality=partition(partition,0,count,plot,best);

    // Equal-count bands also cover grids that no near-half split can pack.
    const int minWidth=std::ranges::min_element(widths,widths+count,{},&TileWidth::minimum)->minimum;
    for (bool across:{true,false}) {
        const int span=across?plot.right-plot.left:plot.bottom-plot.top;
        const int bands=std::min(count,span/(across?minWidth:minHeight));
        for (int n=1;n<=bands;++n) {
            Boxes trial;
            auto rest=plot;
            double value=0;
            for (int j=0;j<n && value>=0;++j) {
                const int start=j*count/n,end=(j+1)*count/n;
                auto band=takeSpace(rest,across,sums[end]-sums[start],sums[count]-sums[start]);
                for (int i=start;i<end;++i) {
                    trial[i]=takeSpace(band,!across,marks[i].bytes,sums[end]-sums[i]);
                    const double part=score(i,trial[i]);
                    if (part<0) {
                        value=-1;
                        break;
                    }
                    value+=part;
                }
            }
            if (value<=quality) continue;
            quality=value;
            std::copy_n(trial.begin(),count,best.begin());
        }
    }
    if (quality<0) return false;
    for (int i=0;i<count;++i) {
        marks[i].rect=best[i];
        InflateRect(&marks[i].rect,-gap,-gap);
    }
    return true;
}
}

void Window::groupSpace() {
    if (rowIndex.empty() || !spaceTotal()) return;
    const int base=spaceLevels.empty()?0:spaceLevels.back().offset;
    const auto& ends=report->spaceEnds;
    const auto first=ends.begin()+base;
    const auto before=base?ends[base-1]:0;
    const auto total=spaceTotal();
    const int count=int(std::lower_bound(first,first+rowIndex.size(),before+total)-first)+1;
    const auto sum=[&](int end) {return end?first[end-1]-before:Bytes(0);};
    const auto item=[&](int row,int end) {
        return SpaceMark{{},row,sum(end)-sum(row),0,0,end-row};
    };
    if (IsRectEmpty(&spacePlot)) {
        const int slots=std::min(count,maxMapTiles);
        for (int i=0;i<slots-1;++i) spaceMarks.push_back(item(i,i+1));
        spaceMarks.push_back(item(slots-1,count));
        return;
    }

    const int gap=px(3);
    const int budget=(spacePlot.bottom-spacePlot.top)/3;
    const int rowHeight=px(36)+2*gap,cardHeight=px(68)+2*gap;
    const int limit=std::min(count,maxMapTiles);
    const auto dc=GetDC(hwnd);
    const auto previous=SelectObject(dc,captionFont);
    TEXTMETRICW metrics{};
    GetTextMetricsW(dc,&metrics);
    const int minHeight=std::max(px(22),int(metrics.tmHeight)+px(2))+2*gap;
    const int stackHeight=2*metrics.tmHeight+px(2)+2*gap;
    const auto measured=[&](const wstring& name) {
        SIZE size{};
        GetTextExtentPoint32W(dc,name.c_str(),int(name.size()),&size);
        return int(size.cx);
    };
    std::array<TileWidth,maxMapTiles> widths{};
    vector<SpaceMark> tiles;
    tiles.reserve(maxMapTiles);
    const auto layout=[&](int singles,int external,bool card) {
        const int reserved=external*rowHeight+(card?cardHeight:0);
        if (reserved>budget) return false;
        auto plot=spacePlot;
        plot.bottom-=reserved;
        const bool inlineGroup=!card && singles+external<count;
        const auto mapBytes=inlineGroup?total:sum(singles);
        const double area=double(plot.right-plot.left)*(plot.bottom-plot.top);
        const auto fitsArea=[&](Bytes bytes,int width) {
            return area*bytes/mapBytes>=double(width-1)*(minHeight-1);
        };
        if (!fitsArea(sum(singles)-sum(singles-1),px(56))) return false;
        for (int i=singles-1;i>=0;--i) {
            const auto& row=report->rows[rowIndex[i]];
            if (!widths[i].minimum) {
                const int name=measured(row.path.filename().native());
                const int size=measured(formatSize(row.size));
                const int minimum=std::clamp(name+px(16)+2*gap,px(56),px(88));
                widths[i]={std::max(minimum,size+px(2)+2*gap),std::min(name,px(88))+size+px(32)+2*gap};
            }
            if (!fitsArea(row.size,widths[i].minimum)) return false;
        }
        tiles.clear();
        for (int i=0;i<singles;++i) tiles.push_back(item(i,i+1));
        auto required=widths;
        if (inlineGroup) {
            const auto group=item(singles,count);
            const int width=measured(group.groupName())+2*(px(13)+gap);
            if (!fitsArea(group.bytes,width)) return false;
            const int size=measured(formatSize(group.bytes));
            required[singles]={std::max(width,measured(tr(Text::Other))+size+px(22)+2*gap),width+size+px(8)};
            tiles.push_back(group);
        }
        if (!layoutSpaceTiles(tiles,plot,required.data(),minHeight,stackHeight,gap)) return false;
        spaceMarks=tiles;
        for (int i=0;i<external+int(card);++i) {
            const bool grouped=i==external;
            const int start=singles+i;
            const int next=grouped?count:start+1;
            auto mark=item(start,next);
            mark.external=true;
            const auto bottom=plot.bottom+(grouped?cardHeight:rowHeight);
            mark.rect={plot.left+gap,plot.bottom+gap,plot.right-gap,bottom-gap};
            spaceMarks.push_back(mark);
            plot.bottom=bottom;
        }
        return true;
    };

    // First try to name every item. External rows never consume map area twice.
    for (int n=limit;n>=1 && count-n<=budget/rowHeight;--n) {
        if (layout(n,count-n,false)) break;
    }
    for (int n=std::min(count-2,maxMapTiles);n>=1 && spaceMarks.empty();--n) {
        const auto tail=total-sum(n);
        const auto last=sum(n)-sum(n-1);
        if (n<maxMapTiles && tail<=sum(n) && layout(n,0,false)) break;
        if (layout(n,0,true)) break;
        if (n>1 && last>tail && layout(n-1,1,true)) break;
    }
    SelectObject(dc,previous);
    ReleaseDC(hwnd,dc);
}

void Window::enterSpaceGroup(const SpaceMark& group,int top) {
    const int offset=(spaceLevels.empty()?0:spaceLevels.back().offset)+group.row;
    spaceLevels.push_back({offset,group,top});
    const auto start=report->spaceOrder.begin()+offset;
    rowIndex.assign(start,start+group.count);
}

void Window::changeSpaceLevel(const SpaceMark* group) {
    stopSpaceSelection();
    const int top=ListView_GetTopIndex(results);
    const bool entering=group!=nullptr;
    ListView_SetItemCount(results,0);
    int first=0,parentTop=0,count=0;
    if (group) enterSpaceGroup(*group,top);
    if (!entering) {
        first=spaceLevels.back().group.row;
        count=spaceLevels.back().group.count;
        parentTop=spaceLevels.back().top;
        const auto start=report->spaceOrder.begin()+spaceLevels.back().offset-first;
        spaceLevels.pop_back();
        const auto length=spaceLevels.empty()?report->spaceOrder.size():spaceLevels.back().group.count;
        rowIndex.assign(start,start+length);
    }
    spaceOrigin={};
    spaceReturn.clear();
    arrangeSpace();
    ListView_SetItemCount(results,int(rowIndex.size()));
    if (entering) ListView_EnsureVisible(results,0,FALSE);
    if (!entering) selectSpaceRows(first,count,parentTop);
    play(spaceMotion,260);
    refreshReport();
}

COLORREF Window::spaceColor(int row) const {
    if (!reportFilter && !spaceMarks.empty()) {
        const auto it=std::ranges::find_if(spaceMarks,[&](const auto& mark){return row<mark.row+mark.count;});
        if (it==spaceMarks.end()) return muted;
        if (it->count>1) return RGB(96,157,162);
        row=int(it-spaceMarks.begin());
    }
    if (!fileRanking() && reportFilter==2) return typeColors[rowIndex[row]];
    constexpr COLORREF colors[]{
        RGB(78,137,238),RGB(42,179,162),RGB(151,116,226),RGB(239,152,69),
        RGB(225,110,135),RGB(62,168,209),RGB(139,182,75),RGB(114,123,215),
        RGB(229,178,56),RGB(72,181,137),RGB(168,128,205),RGB(97,152,183)
    };
    if (reportFilter==3 && !fileRanking()) return colors[(rowIndex[row]-reviewStart+3)%std::size(colors)];
    if (!reportFilter) return colors[row%std::size(colors)];
    return size_t(row)<std::size(colors)?colors[row]:muted;
}

void Window::arrangeSpace() {
    if (spaceHot>=0) hint(ShowTool);
    spaceMarks.clear();
    spaceHover={};
    spaceHot=spacePressed=-1;
    spaceHotCount=1;
    if (!report || (scanning && !report->provisional) || (!report->total && !fileRanking())) return;
    const int w=spacePlot.right-spacePlot.left,h=spacePlot.bottom-spacePlot.top;
    const int left=spacePlot.left,top=spacePlot.top;
    if (fileRanking() || reportFilter==3) {
        const int count=fileRanking()?std::min(int(spaceFiles.size()),std::clamp(h/px(60),4,9)):int(rowIndex.size());
        const int step=std::min(px(fileRanking()?81:104),h/std::max(1,count));
        for (int i=0;i<count;++i) {
            const auto bytes=fileRanking()?spaceFiles[i]->size:report->stats.groups[rowIndex[i]].bytes;
            spaceMarks.push_back({{left,top+i*step,spacePlot.right,top+(i+1)*step-px(4)},i,bytes});
        }
        return;
    }
    if (reportFilter==2) {
        const int radius=std::min({w,h,px(395)})/2-px(14);
        const int x=left+w/2,y=top+h/2;
        float angle=0;
        for (int i=0;i<int(rowIndex.size());++i) {
            const auto bytes=report->stats.groups[rowIndex[i]].bytes;
            const float sweep=float(360.*bytes/report->total);
            spaceMarks.push_back({{x-radius,y-radius,x+radius,y+radius},i,bytes,angle,sweep});
            angle+=sweep;
        }
        return;
    }
    groupSpace();
    if (!spaceReturn.empty()) {
        for (const auto& mark:spaceMarks)
            if (mark.count==1 && report->rows[rowIndex[mark.row]].path==spaceReturn) spaceOrigin=mark.rect;
    }
}

RECT Window::spaceTileRect(RECT rect) const {
    if (spaceMotion.value>=1 || IsRectEmpty(&spaceOrigin) || motionLevel!=2) return rect;
    const auto axis=[&](int v,int origin,int length,int start,int span) {
        const double local=spaceReturn.empty()?start+(v-origin)*double(span)/length:
                                               origin+(v-start)*double(length)/span;
        return LONG(std::round(v+(local-v)*(1-spaceMotion.value)));
    };
    for (auto edge:{&rect.left,&rect.right})
        *edge=axis(*edge,spacePlot.left,spacePlot.right-spacePlot.left,spaceOrigin.left,spaceOrigin.right-spaceOrigin.left);
    for (auto edge:{&rect.top,&rect.bottom})
        *edge=axis(*edge,spacePlot.top,spacePlot.bottom-spacePlot.top,spaceOrigin.top,spaceOrigin.bottom-spaceOrigin.top);
    return rect;
}

const Window::SpaceMark* Window::spaceAt(POINT pt) const {
    if (!PtInRect(&spacePlot,pt)) return nullptr;
    if (reportFilter==2 && !fileRanking() && !spaceMarks.empty()) {
        const auto r=spaceMarks.front().rect;
        const int radius=(r.right-r.left)/2;
        const double x=pt.x-r.left-radius,y=pt.y-r.top-radius;
        const auto distance=std::hypot(x,y);
        if (distance<radius*.68 || distance>radius+px(7)) return nullptr;
        const double angle=std::fmod(std::atan2(x,-y)*57.2957795+360.,360.);
        for (const auto& mark:spaceMarks) {
            const float pad=std::min(1.8f,mark.sweep*.15f);
            const float end=std::min(mark.start+mark.sweep,360*spaceMotion.value);
            if (angle>=mark.start+pad/2 && angle<end-pad/2) return &mark;
        }
        return nullptr;
    }
    for (const auto& mark:spaceMarks) {
        const auto r=reportFilter?mark.rect:spaceTileRect(mark.rect);
        if (!PtInRect(&r,pt)) continue;
        if (reportFilter) return &mark;
        const double radius=std::min({px(29),int(r.right-r.left),int(r.bottom-r.top)})*.5;
        const double dx=std::max(0.,radius-.5-std::min(pt.x-r.left,r.right-1-pt.x));
        const double dy=std::max(0.,radius-.5-std::min(pt.y-r.top,r.bottom-1-pt.y));
        if (dx*dx+dy*dy<=radius*radius) return &mark;
    }
    return nullptr;
}

void Window::trackSpace(int row,int count) {
    if ((spaceHot==row && spaceHotCount==count) || IsRectEmpty(&spacePlot)) return;
    if (spaceHot>=0) {
        if (!reportFilter) hint(ShowTool);
        ListView_RedrawItems(results,spaceHot,spaceHot+spaceHotCount-1);
    }
    spaceHot=row;
    spaceHotCount=count;
    if (row>=0) ListView_RedrawItems(results,row,row+count-1);
    spaceHover={};
    if (row>=0 && reportFilter==2 && !fileRanking()) play(spaceHover,150);
    InvalidateRect(hwnd,&spacePlot,FALSE);
    const RECT footer{content.left,content.bottom,content.right,content.bottom+px(32)};
    InvalidateRect(hwnd,&footer,FALSE);
}

void Window::stopSpaceSelection() {
    if (spaceNext<spaceEnd) KillTimer(hwnd,32);
    spaceNext=spaceEnd=0;
}

void Window::continueSpaceSelection() {
    selectingSpace=true;
    const int end=std::min(spaceEnd,spaceNext+192);
    for (;spaceNext<end;++spaceNext)
        ListView_SetItemState(results,spaceNext,LVIS_SELECTED,LVIS_SELECTED);
    selectingSpace=false;
    if (spaceNext==spaceEnd) KillTimer(hwnd,32);
}

void Window::selectSpace(const SpaceMark& mark) {
    const int row=mark.row;
    const DWORD now=GetMessageTime();
    const bool drill=spacePressed==row && now-spaceClick<=GetDoubleClickTime();
    if (drill && mark.count>1) return changeSpaceLevel(&mark);
    spacePressed=row;
    spaceClick=now;
    SetFocus(results);
    selectSpaceRows(row,mark.count);
    if (drill) toolCommand(SpaceDrill,0);
}

void Window::selectSpaceRows(int row,int length,int top) {
    stopSpaceSelection();
    const int count=ListView_GetItemCount(results);
    const int end=row+length;
    const bool invert=count-length<std::min(length,192);
    ListView_SetItemState(results,-1,invert?LVIS_SELECTED:0,LVIS_SELECTED|LVIS_FOCUSED);
    if (invert) {
        for (int i=0;i<row;++i) ListView_SetItemState(results,i,0,LVIS_SELECTED);
        for (int i=end;i<count;++i) ListView_SetItemState(results,i,0,LVIS_SELECTED);
    }
    ListView_SetItemState(results,row,LVIS_SELECTED|LVIS_FOCUSED,LVIS_SELECTED|LVIS_FOCUSED);
    ListView_SetSelectionMark(results,row);
    if (!invert && length>1) {
        spaceNext=row+1;
        spaceEnd=end;
        continueSpaceSelection();
        if (spaceNext<spaceEnd) SetTimer(hwnd,32,10,nullptr);
    }
    if (top>=0) {
        RECT box{};
        ListView_GetItemRect(results,row,&box,LVIR_BOUNDS);
        ListView_Scroll(results,0,(top-ListView_GetTopIndex(results))*(box.bottom-box.top));
    }
    if (top<0 && length>1 && length<=ListView_GetCountPerPage(results))
        ListView_EnsureVisible(results,end-1,FALSE);
    ListView_EnsureVisible(results,row,FALSE);
}

void Window::changeSpaceRoot(Path path) {
    spaceOrigin={};
    spaceReturn.clear();
    if (!reportFilter && motionLevel==2 && animate && !IsRectEmpty(&spacePlot)) {
        if (path==report->root.parent_path()) spaceReturn=report->root;
        for (const auto& mark:spaceMarks)
            if (mark.count==1 && report->rows[rowIndex[mark.row]].path==path) spaceOrigin=mark.rect;
    }
    const bool resetColumns=spaceGroup>=0;
    spaceGroup=-1;
    beginReport(std::move(path));
    if (resetColumns) layoutTool();
}

void Window::paintSpacePlot(HDC dc) {
    using namespace Gdiplus;
    RECT dirty;
    if (IsRectEmpty(&spacePlot) || !IntersectRect(&dirty,&bounds,&spacePlot)) return;
    const int w=spacePlot.right-spacePlot.left,h=spacePlot.bottom-spacePlot.top;
    const int x=spacePlot.left+w/2,y=spacePlot.top+h/2;
    const auto& job=*report;
    if ((scanning && !job.provisional) || spaceMarks.empty()) {
        glass(dc,spacePlot,Material::Card);
        const auto title=scanning?Text::Measuring:reportFilter?Text::SpaceEmpty:Text::NoUsage;
        if (!scanning) {
            label(dc,spacePlot,tr(title),strong,muted,DT_CENTER);
            return;
        }
        const int left=spacePlot.left+px(22),right=spacePlot.right-px(22);
        const int top=spacePlot.top+px(16);
        label(dc,{left,top,right,top+px(30)},tr(title),strong,ink);
        const auto progress=to_wstring(countedFolders)+L" / "+to_wstring(totalFolders)+tr(Text::FoldersDone);
        label(dc,{left,top+px(29),right,top+px(57)},progress,captionFont,muted);
        usageBar(dc,{left,top+px(60),right,top+px(67)},totalFolders?double(countedFolders)/totalFolders:0,selectionTint());
        const int count=std::min({int(job.rows.size()),(h-px(116))/px(44),6});
        for (int i=0;i<count;++i) {
            const auto& row=job.rows[i];
            const int start=top+px(85+i*44);
            const auto size=row.state==SizeState::Pending?wstring(tr(Text::Pending)):formatSize(row.size);
            label(dc,{left,start,right-px(85),start+px(26)},row.path.filename().native(),font,ink);
            label(dc,{right-px(85),start,right,start+px(26)},size,captionFont,muted,DT_RIGHT);
            usageBar(dc,{left,start+px(29),right,start+px(33)},job.total?double(row.size)/job.total:0,selectionTint());
        }
        return;
    }
    const int pick=spaceHot>=0?spaceHot:ListView_GetNextItem(results,-1,LVNI_SELECTED);
    const auto progress=spaceMotion.value;
    if (reportFilter==2 && !fileRanking()) {
        const auto radius=(spaceMarks.front().rect.right-spaceMarks.front().rect.left)*.5f;
        const float stroke=radius*.30f;
        for (const auto& m:spaceMarks) {
            const float pad=std::min(1.8f,m.sweep*.15f);
            const float arc=std::min(m.sweep,360*progress-m.start)-pad;
            if (arc<=0) continue;
            const float lift=pick==m.row?px(6)*(spaceHot>=0?spaceHover.value:1.f):0;
            const float r=radius-stroke/2+lift/2;
            Graphics g(dc);
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            Color tint;
            tint.SetFromCOLORREF(spaceColor(m.row));
            Pen pen(tint,stroke+lift);
            g.DrawArc(&pen,x-r,y-r,2*r,2*r,m.start-90+pad/2,arc);
        }
        const bool chosen=pick>=0 && pick<int(rowIndex.size());
        const auto bytes=chosen?job.stats.groups[rowIndex[pick]].bytes:job.total;
        const auto title=tr(chosen?groups[rowIndex[pick]]:Text::SpaceRoot);
        const int dx=int(radius*.63f);
        label(dc,{x-dx,y-px(47),x+dx,y-px(13)},title,font,muted,DT_CENTER);
        label(dc,{x-dx,y-px(19),x+dx,y+px(19)},formatSize(bytes),dx<px(85)?titleFont:spaceFont,ink,DT_CENTER);
        const auto summary=chosen?percent(bytes,job.total):to_wstring(job.stats.all.count)+tr(Text::FileCount);
        label(dc,{x-dx,y+px(17),x+dx,y+px(49)},summary,strong,muted,DT_CENTER);
        return;
    }
    if (fileRanking() || reportFilter==3) {
        for (const auto& m:spaceMarks) {
            const auto r=m.rect;
            const auto color=spaceColor(m.row);
            const bool hot=pick==m.row;
            const int left=r.left+px(14),right=r.right-px(14);
            const int mid=(r.top+r.bottom)/2;
            if (!fileRanking() || hot) glass(dc,r,hot?Material::Active:Material::Card);
            if (fileRanking()) {
                label(dc,{left,r.top,left+px(26),mid+px(9)},to_wstring(m.row+1),strong,muted);
                label(dc,{left+px(28),r.top,right-px(87),mid+px(9)},spaceFiles[m.row]->path.filename().native(),font,ink);
                const auto part=m.bytes?double(m.bytes)/spaceMarks.front().bytes:0.;
                usageBar(dc,{left+px(28),mid+px(7),right,mid+px(14)},part*progress,color);
            }
            if (!fileRanking()) {
                const auto id=rowIndex[m.row];
                const bool showRule=r.bottom-r.top>=px(47);
                const int edge=showRule?mid+px(5):r.bottom;
                label(dc,{left,r.top,left+px(22),edge},L"\uE9D9",icons,color);
                label(dc,{left+px(25),r.top,right-px(82),edge},tr(groups[id]),strong,ink);
                if (showRule) {
                    const auto rule=to_wstring(job.stats.groups[id].count)+tr(Text::FileCount)+L"   \u00b7   "+criteria(id);
                    label(dc,{left+px(25),mid-px(4),right,r.bottom},rule,captionFont,muted);
                }
                if (r.bottom-r.top>=px(80))
                    usageBar(dc,{left+px(25),r.bottom-px(12),right,r.bottom-px(8)},double(m.bytes)/job.total*progress,color);
            }
            label(dc,{right-px(90),r.top,right,r.bottom-px(10)},formatSize(m.bytes),strong,ink,DT_RIGHT);
        }
        return;
    }
    const int saved=SaveDC(dc);
    IntersectClipRect(dc,spacePlot.left,spacePlot.top,spacePlot.right,spacePlot.bottom);
    const bool zoom=progress<1 && !IsRectEmpty(&spaceOrigin) && motionLevel==2;
    SelectObject(dc,captionFont);
    TEXTMETRICW metrics{};
    GetTextMetricsW(dc,&metrics);
    const int stackHeight=2*metrics.tmHeight+px(2);
    const auto tile=[&](RECT r,const SpaceMark& mark,bool hot,float shown) {
        const auto base=spaceColor(mark.row);
        const float strength=shown*(hot?1.f:spaceHot!=-1?.52f:.85f);
        Graphics g(dc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        const int d=std::min({px(29),int(r.right-r.left),int(r.bottom-r.top)});
        GraphicsPath shape;
        shape.AddArc(r.left,r.top,d,d,180,90);
        shape.AddArc(r.right-d,r.top,d,d,270,90);
        shape.AddArc(r.right-d,r.bottom-d,d,d,0,90);
        shape.AddArc(r.left,r.bottom-d,d,d,90,90);
        shape.CloseFigure();
        Color a,b;
        a.SetFromCOLORREF(mixColor(white,base,strength*(night?.22f:.40f)));
        b.SetFromCOLORREF(mixColor(white,base,strength*(night?.55f:.82f)));
        LinearGradientBrush gradient(Point(r.left,r.top),Point(r.right,r.bottom),a,b);
        g.FillPath(&gradient,&shape);
        Pen rim(Color(hot?0xc0ffffff:0x55ffffff),float(px(1)));
        g.DrawPath(&rim,&shape);
    };
    for (int index=0;index<int(spaceMarks.size());++index) {
        const auto& m=spaceMarks[index];
        const auto r=spaceTileRect(m.rect);
        if (!IntersectRect(&dirty,&r,&spacePlot)) continue;
        const bool hot=pick>=m.row && pick<m.row+m.count;
        const float delay=.28f*index/spaceMarks.size();
        const float shown=zoom?1.f:.55f+.45f*std::clamp(progress*1.3f-delay,0.f,1.f);
        const int width=r.right-r.left,height=r.bottom-r.top;
        if (width<2 || height<2) continue;
        tile(r,m,hot,shown*(m.external && m.count==1?.28f:1.f));
        if (height<px(18)) continue;
        const auto text=mixColor(white,ink,shown);
        const auto& row=job.rows[rowIndex[m.row]];
        const auto name=m.count==1?row.path.filename().wstring():m.groupName();
        const auto size=formatSize(m.bytes);
        const auto ratio=percent(m.bytes,spaceTotal());
        const auto measure=[&](const wstring& value,HFONT face) {
            SelectObject(dc,face);
            SIZE extent{};
            GetTextExtentPoint32W(dc,value.c_str(),int(value.size()),&extent);
            return int(extent.cx);
        };
        const int sizeWidth=measure(size,captionFont);
        if (width<sizeWidth || height<metrics.tmHeight) continue;
        const bool stacked=height>=stackHeight;
        const int pad=std::min({px(12),width/(stacked?10:14),(width-sizeWidth)/2});
        const auto left=r.left+pad,right=r.right-pad;
        if (m.external && m.count>1) {
            const auto mid=(r.top+r.bottom)/2;
            label(dc,{left,r.top+px(5),right-px(76),mid},name,strong,text);
            label(dc,{right-px(76),r.top+px(5),right,mid},ratio,strong,text,DT_RIGHT);
            label(dc,{left,mid,right-px(188),r.bottom-px(5)},size,titleFont,text);
            label(dc,{right-px(188),mid,right-px(18),r.bottom-px(5)},tr(Text::SpaceExpand),font,text,DT_RIGHT);
            label(dc,{right-px(16),mid,right,r.bottom-px(5)},L"\uE76C",symbolSmall,text,DT_RIGHT);
            continue;
        }
        const auto drawName=[&](RECT box,HFONT face) {
            const int available=box.right-box.left;
            if (m.count==1 && !row.directory() && measure(name,face)>available) {
                const auto ext=row.path.extension().wstring();
                if (!ext.empty()) {
                    const auto suffix=L"\u2026"+ext;
                    const int room=available-measure(suffix,face);
                    if (room>=px(26)) {
                        int length=0;
                        SIZE extent{};
                        GetTextExtentExPointW(dc,name.c_str(),int(name.size()),room,&length,nullptr,&extent);
                        if (length && IS_HIGH_SURROGATE(name[length-1])) --length;
                        label(dc,box,name.substr(0,length)+suffix,face,text);
                        return;
                    }
                }
            }
            label(dc,box,name,face,text);
        };
        const int available=right-left;
        const int ratioWidth=measure(ratio,captionFont);
        const int gap=width<px(110)?px(6):px(8);
        if (!stacked) {
            const int start=left+(m.external?px(20):0);
            if (m.external) label(dc,{r.left,r.top,start,r.bottom},L"\u25cf",font,spaceColor(m.row),DT_CENTER);
            const int nameWidth=measure(name,captionFont);
            const int room=right-start-sizeWidth-gap;
            if (room<std::min(nameWidth,px(30))) {
                label(dc,{left,r.top,right,r.bottom},size,captionFont,text,DT_CENTER);
                continue;
            }
            const bool showRatio=room>=nameWidth+gap+ratioWidth;
            const int end=right-(showRatio?gap+ratioWidth:0);
            drawName({start,r.top,end-sizeWidth-gap,r.bottom},captionFont);
            label(dc,{end-sizeWidth,r.top,end,r.bottom},size,captionFont,text,DT_RIGHT);
            if (showRatio) label(dc,{end+gap,r.top,right,r.bottom},ratio,captionFont,text,DT_RIGHT);
            continue;
        }
        const bool large=width>=px(94) && height>=px(92);
        const bool bold=large && (measure(name,strong)<=available || measure(name,captionFont)>available);
        const auto middle=(r.top+r.bottom)/2;
        drawName({left,r.top,right,std::min(r.top+px(40),middle)},bold?strong:captionFont);
        const auto sizeTop=std::max(middle,r.bottom-px(42));
        const bool bigSize=large && measure(size,titleFont)<=available;
        label(dc,{left,sizeTop,right,r.bottom},size,bigSize?titleFont:captionFont,text);
        if (large) label(dc,{left,sizeTop-px(14),right,sizeTop+px(6)},ratio,captionFont,text);
        if (!large && available>=sizeWidth+gap+ratioWidth)
            label(dc,{left+sizeWidth+gap,sizeTop,right,r.bottom},ratio,captionFont,text,DT_RIGHT);
    }
    RestoreDC(dc,saved);
}

void Window::drawSpace(HDC dc) {
    const auto& job=*report;
    const int left=content.left+px(16), right=content.right-px(16);
    const int width=right-left;
    const bool wide=width>=px(780) && content.bottom-reportY>=px(274);
    glass(dc,{left,px(65),right,px(102)},Material::Input);
    button(dc,{left+px(2),px(66),left+px(40),px(101)},PickRoot,active,0,L"\uE8B7",L"");
    button(dc,{spacePathBox.right+px(3),px(67),right-px(2),px(100)},SpaceDrives,active,0,L"\uE70D",tr(Text::SpaceDrives));
    fill(dc,{spacePathBox.right,px(74),spacePathBox.right+1,px(93)},line);
    const bool entering=spaceAddress && GetFocus()==spaceAddress;
    if (entering) glass(dc,spacePathBox,Material::Focus,focusMotion.value);
    if (!entering) {
        vector<std::pair<wstring,int>> crumbs;
        int available=spacePathBox.right-spacePathBox.left;
        SelectObject(dc,font);
        for (auto path=job.root;;path=path.parent_path()) {
            const auto name=path.has_relative_path()?path.filename().wstring():path.native();
            SIZE extent;
            GetTextExtentPoint32W(dc,name.c_str(),int(name.size()),&extent);
            const int size=std::min(int(extent.cx)+px(18),int(spacePathBox.right-spacePathBox.left)/2);
            if (available<size+px(path.has_relative_path()?62:18)) {
                crumbs.emplace_back(L"\u2026",px(30));
                break;
            }
            crumbs.emplace_back(name,size);
            available-=size+px(16);
            if (!path.has_relative_path()) break;
        }
        int cursor=spacePathBox.left;
        for (int i=int(crumbs.size())-1;i>=0;--i) {
            const auto& [name,length]=crumbs[i];
            const int end=std::min(int(spacePathBox.right),cursor+length);
            button(dc,{cursor,px(68),end,px(99)},SpaceCrumb,active,i,L"",name);
            if (i) label(dc,{end,px(68),end+px(16),px(99)},L"\uE76C",symbolSmall,muted,DT_CENTER);
            cursor=end+px(16);
        }
        hits.push_back({spacePathBox,SpaceCrumb,active,0,true});
    }
    const auto shown=spaceLevels.empty()?spaceFrom+Bytes((job.total-spaceFrom)*double(spaceNumber.value)):spaceTotal();
    const auto scope=spaceLevels.empty()?Text::SpaceLogical:Text::SpaceGroupSize;
    const bool partial=job.cancelled || job.skipped>job.links;
    const auto heading=job.provisional?Text::Reconciling:scanning?Text::Scanning:partial?Text::SpacePartial:scope;
    label(dc,{left+px(3),px(104),left+width/2,px(126)},tr(heading),captionFont,muted);
    label(dc,{left+px(2),px(121),left+width/2,px(160)},formatSize(shown),spaceFont,ink);
    if (job.capacity) {
        const auto used=job.capacity-std::min(job.free,job.capacity);
        const double ratio=double(used)/job.capacity;
        const int x=right-px(26),y=px(132),r=px(19);
        {
            using namespace Gdiplus;
            Graphics g(dc);
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            Color track,a,b;
            track.SetFromCOLORREF(mixColor(white,muted,.18f));
            a.SetFromCOLORREF(ratio>.9?RGB(242,171,74):RGB(50,183,166));
            b.SetFromCOLORREF(ratio>.9?RGB(220,80,61):RGB(106,112,227));
            LinearGradientBrush gradient(Point(x-r,y-r),Point(x+r,y+r),a,b);
            Pen base(track,float(px(6))),arc(&gradient,float(px(6)));
            arc.SetLineCap(LineCapRound,LineCapRound,DashCapRound);
            g.DrawEllipse(&base,x-r,y-r,r*2,r*2);
            g.DrawArc(&arc,x-r,y-r,r*2,r*2,-90.f,float(ratio*360*graphMotion.value));
        }
        const int end=right-px(59);
        const auto usage=tr(Text::DiskUsed)+(width>=px(600)?formatSize(used)+L"  \u00b7  ":wstring{})+percent(used,job.capacity);
        label(dc,{left+width/3,px(109),end,px(133)},usage,strong,ink,DT_RIGHT);
        label(dc,{left+width/3,px(133),end,px(155)},tr(Text::Free)+formatSize(job.free)+L" / "+formatSize(job.capacity),captionFont,muted,DT_RIGHT);
    }
    if (!job.capacity) label(dc,{left+width/2,px(108),right,px(157)},tr(scanning?Text::Reading:Text::NoCapacity),font,muted,DT_RIGHT);
    if (IsRectEmpty(&spacePlot) && job.total && !spaceMarks.empty() && !fileRanking()) {
        int start=left;
        double offset=0;
        for (const auto& m:spaceMarks) {
            offset+=double(m.bytes)/spaceTotal();
            const int end=left+int(std::round(width*offset*spaceMotion.value));
            if (end-start>px(2)) fill(dc,{start,px(160),end-px(2),px(165)},spaceColor(m.row));
            start=end;
        }
    }
    const int slot=std::min(width/4,px(127));
    glass(dc,{left,px(173),left+slot*4,px(211)},Material::Input);
    const float position=filterFrom+(reportFilter-filterFrom)*filterMotion.value;
    const int x=left+int(slot*std::clamp(position,0.f,3.f));
    glass(dc,{x+px(2),px(175),x+slot-px(2),px(209)},Material::Active);
    for (int i=0;i<4;++i)
        button(dc,{left+slot*i,px(173),left+slot*(i+1),px(211)},FilterReport,active,i,L"",tr(tabs[i]),i==reportFilter);
    if (wide) {
        glass(dc,{right-px(168),px(173),right,px(211)},Material::Input);
        button(dc,{right-px(166),px(175),right-px(84),px(209)},SpaceView,active,0,L"\uECA5",tr(Text::SpaceMap),!spaceCompact);
        button(dc,{right-px(84),px(175),right-px(2),px(209)},SpaceView,active,1,L"\uEA37",tr(Text::ViewList),spaceCompact);
    }
    paintSpacePlot(dc);

    const auto selected=ListView_GetSelectedCount(results);
    const int picked=ListView_GetNextItem(results,-1,LVNI_SELECTED);
    const bool overview=reportFilter==0;
    const bool groupList=reportFilter>=2 && spaceGroup<0;
    const bool canEnter=selected==1 && (groupList || (overview && job.rows[rowIndex[picked]].directory()));
    const int top=px(218), bottom=px(252);
    if (overview || spaceGroup>=0) {
        button(dc,{left,top,left+px(106),bottom},SpaceUp,active,0,L"\uE74A",tr(overview?Text::Up:Text::SpaceBack),
               false,!overview || !spaceLevels.empty() || job.root.has_relative_path());
    }
    if (overview) button(dc,{left+px(114),top,left+px(234),bottom},SpaceDrill,active,0,L"\uE8B7",tr(Text::Enter),false,canEnter);
    if (!spaceLevels.empty()) {
        const auto& group=spaceLevels.back().group;
        label(dc,{left+px(246),top,right-px(110),bottom},group.groupName(),strong,ink);
    }
    if (spaceGroup>=0) {
        label(dc,{left+px(118),top,right-px(104),bottom},tr(groups[spaceGroup]),strong,ink);
    }
    if (reportFilter==1) {
        const int step=std::min(px(90),(width-px(102))/5);
        for (int i=0;i<5;++i) {
            const int start=left+i*step;
            button(dc,{start,top,start+step-px(3),bottom},SpaceThreshold,active,i,L"",i?filters[i]:tr(Text::All),threshold==i);
        }
    }
    if (groupList) {
        label(dc,{left,top,right-px(118),bottom},tr(reportFilter==2?Text::SpaceTypeTip:Text::SpaceReviewTip),captionFont,muted);
        button(dc,{right-px(106),top,right,bottom},SpaceDrill,active,0,L"",tr(Text::SpaceDetails),false,canEnter);
    }
    if (!groupList) button(dc,{right-px(98),top,right,bottom},LocateItem,active,0,L"\uE773",tr(Text::Locate),false,selected==1);

    wstring status=tr(scanning?Text::Scanning:job.cancelled?Text::StoppedTotal:Text::SpaceLogical)+formatSize(spaceTotal());
    if (scanning) {
        status+=L"    "+to_wstring(countedFolders)+L" / "+to_wstring(totalFolders)+tr(Text::FoldersDone);
        status+=L"    "+to_wstring(scanSeconds)+tr(Text::Seconds);
    }
    if (!scanning && !job.cancelled) {
        const auto files=spaceGroup>=0?job.stats.groups[spaceGroup].count:job.stats.all.count;
        status=to_wstring(files)+tr(Text::FileCount);
        if (!spaceLevels.empty()) status=to_wstring(rowIndex.size())+tr(Text::Items)+L"   \u00b7   "+formatSize(spaceTotal());
    }
    if (!scanning && !job.hidden) status+=wstring(L"    ")+tr(Text::SpaceHidden);
    if (!scanning && !job.cancelled && !job.issue.empty()) status=job.issue;
    if (spaceHotCount>1) {
        const auto& mark=*std::ranges::find(spaceMarks,spaceHot,&SpaceMark::row);
        status=mark.summary(spaceTotal());
    }
    if (spaceHotCount==1 && spaceHot>=0 && spaceHot<ListView_GetItemCount(results)) {
        NMLVDISPINFOW info{};
        info.hdr.code=LVN_GETDISPINFOW;
        wchar_t text[512];
        info.item={LVIF_TEXT,spaceHot};
        info.item.pszText=text;
        info.item.cchTextMax=std::size(text);
        status.clear();
        for (int col=0;col<(fileRanking()?2:3);++col) {
            info.item.iSubItem=col;
            spaceNotify(&info.hdr);
            if (*text && col) status+=L"   \u00b7   ";
            status+=text;
        }
    }
    const int footer=content.bottom;
    fill(dc,{content.left,footer,content.right,footer+1},line);
    int end=right;
    if (job.skipped) {
        end-=px(156);
        button(dc,{end,footer+px(2),right,footer+px(30)},SpaceSkipped,active,0,L"",
               wstring(tr(Text::Skipped))+L" "+to_wstring(job.skipped)+tr(job.skipped==1?Text::Item:Text::Items)+L"  ›");
        end-=px(12);
    }
    if (reportFilter==1 && spaceFiles.size()==SpaceStats::topLimit)
        status=wstring(tr(Text::SpaceTop))+L"    "+status;
    if (spaceGroup>=0 && job.stats.groups[spaceGroup].count>SpaceStats::groupLimit)
        status=wstring(tr(Text::SpaceGroupTop))+L"    "+status;
    if (!scanning && !job.cancelled && job.issue.empty()) {
        const auto& time=job.scannedAt;
        SYSTEMTIME today;
        GetLocalTime(&today);
        wchar_t date[16]{},clock[16];
        if (time.wYear!=today.wYear || time.wMonth!=today.wMonth || time.wDay!=today.wDay)
            swprintf_s(date,L"%04d/%02d/%02d ",time.wYear,time.wMonth,time.wDay);
        swprintf_s(clock,L"%02d:%02d:%02d",time.wHour,time.wMinute,time.wSecond);
        wstring scan=wstring(tr(Text::SpaceLastScan))+L" "+date+clock;
        if (end-left>=px(460)) scan+=wstring(L"  \u00b7  F5 ")+tr(Text::Refresh);
        SelectObject(dc,captionFont);
        SIZE extent;
        GetTextExtentPoint32W(dc,scan.c_str(),int(scan.size()),&extent);
        label(dc,{end-extent.cx,footer,end,footer+px(32)},scan,captionFont,muted,DT_RIGHT);
        end-=extent.cx+px(16);
    }
    label(dc,{left,footer,end,footer+px(32)},status,captionFont,muted);
}

LRESULT Window::spaceNotify(NMHDR* header) {
    const auto& job=*report;
    if (header->code==TTN_GETDISPINFOW) {
        const auto mark=spaceAt(pointer);
        if (!mark) return 0;
        const auto name=mark->count==1?job.rows[rowIndex[mark->row]].path.filename().wstring():mark->groupName();
        tip=name+L"\n"+formatSize(mark->bytes)+L"   \u00b7   "+percent(mark->bytes,spaceTotal());
        SendMessageW(tooltips,TTM_SETMAXTIPWIDTH,0,px(420));
        reinterpret_cast<NMTTDISPINFOW*>(header)->lpszText=tip.data();
        return 0;
    }
    if (header->code==NM_CUSTOMDRAW) {
        auto& draw=*reinterpret_cast<NMLVCUSTOMDRAW*>(header);
        const auto result=draw.nmcd.dwDrawStage==CDDS_POSTPAINT?LRESULT(CDRF_DODEFAULT):styleRows(draw);
        const auto& paint=draw.nmcd;
        if (paint.dwDrawStage==CDDS_PREPAINT) return result|CDRF_NOTIFYPOSTPAINT;
        if (paint.dwDrawStage!=CDDS_POSTPAINT) return result;
        const int count=ListView_GetItemCount(results);
        if (!count) {
            RECT box;
            GetClientRect(results,&box);
            const auto message=scanning?Text::Measuring:reportFilter==0?Text::NoUsage:Text::SpaceEmpty;
            label(paint.hdc,box,tr(message),font,muted,DT_CENTER);
            return result;
        }
        if (reportFilter || !job.total || !IsRectEmpty(&spacePlot)) return result;
        const int first=ListView_GetTopIndex(results);
        const int end=std::min(count,first+ListView_GetCountPerPage(results)+2);
        for (int i=first;i<end;++i) {
            RECT box;
            if (!ListView_GetSubItemRect(results,i,3,LVIR_BOUNDS,&box) || !RectVisible(paint.hdc,&box)) continue;
            const auto& row=job.rows[rowIndex[i]];
            const auto y=(box.top+box.bottom)/2;
            usageBar(paint.hdc,{box.left+px(6),y-px(3),box.right-px(14),y+px(3)},double(row.size)/spaceTotal(),spaceColor(i));
        }
        return result;
    }
    if (header->code==LVN_ITEMCHANGED || header->code==LVN_ODSTATECHANGED) {
        if (selectingSpace) return 0;
        stopSpaceSelection();
        const RECT dirty{content.left,px(214),content.right,content.bottom};
        InvalidateRect(hwnd,&dirty,FALSE);
    }
    if (header->code==NM_DBLCLK && reinterpret_cast<NMITEMACTIVATE*>(header)->iItem>=0) {
        toolCommand(SpaceDrill,0);
        return 0;
    }
    if (header->code==NM_RCLICK && fileRanking()) {
        const auto paths=toolSelection();
        if (paths.empty()) return 0;
        auto point=reinterpret_cast<NMITEMACTIVATE*>(header)->ptAction;
        ClientToScreen(results,&point);
        Popup popup;
        if (paths.size()==1) {
            popup.add(LocateItem,tr(Text::Reveal),L"\uE838",L"Enter");
            popup.add(SpacePreview,tr(Text::QuickPreview),L"\uE8A1",L"Space");
        }
        popup.add(CopyPath,tr(Text::CopyPath),L"\uE71B");
        tagChoices(popup.group(tr(Text::Tags),L"\uE8EC"),paths);
        popup.divider();
        popup.add(Recycle,tr(Text::Recycle),L"\uE74D");
        openMenu(std::move(popup),point,EditTags);
        return 0;
    }
    if (header->code==LVN_GETINFOTIPW) {
        auto& info=*reinterpret_cast<NMLVGETINFOTIPW*>(header);
        wstring hint;
        if (fileRanking()) hint=spaceFiles[info.iItem]->path.native();
        if (reportFilter==0) {
            const auto& row=job.rows[rowIndex[info.iItem]];
            hint=row.path.native();
            if (row.skipped) {
                hint+=wstring(L"\n")+tr(Text::SpaceLinks)+to_wstring(row.links);
                hint+=wstring(L"\n")+tr(Text::SpaceErrors)+to_wstring(row.skipped-row.links);
            }
        }
        if (reportFilter>=2 && spaceGroup<0) {
            const auto id=rowIndex[info.iItem];
            hint=reportFilter==3?criteria(id):tr(groups[id]);
            hint+=wstring(L"\n")+tr(Text::SpaceGroupTop);
        }
        lstrcpynW(info.pszText,hint.c_str(),info.cchTextMax);
        return 0;
    }
    if (header->code!=LVN_GETDISPINFOW) return 0;
    auto& item=reinterpret_cast<NMLVDISPINFOW*>(header)->item;
    const int i=item.iItem;
    wstring value;
    if (fileRanking()) {
        const auto& file=*spaceFiles[i];
        if (item.mask&LVIF_IMAGE) item.iImage=rowImage(file.path,FILE_ATTRIBUTE_NORMAL);
        switch (item.iSubItem) {
        case 0: value=file.path.filename().native(); break;
        case 1: value=formatSize(file.size); break;
        case 2: value=formatTime(file.modified); break;
        case 3: {
            const auto parent=file.path.parent_path();
            value=parent==job.root?tr(Text::SpaceRoot):parent.lexically_relative(job.root).native();
            break;
        }
        }
    }
    if (reportFilter==0) {
        const auto& row=job.rows[rowIndex[i]];
        if (item.mask&LVIF_IMAGE) item.iImage=IsRectEmpty(&spacePlot)?rowImage(row.path,row.attributes):I_IMAGENONE;
        const bool waiting=row.state==SizeState::Pending;
        const bool running=row.state==SizeState::Counting;
        switch (item.iSubItem) {
        case 0:
            value=row.path.filename().native();
            if (row.skipped) value+=L"  ⓘ";
            break;
        case 1:
            value=formatSize(row.size);
            if (waiting) value=tr(scanning?Text::Pending:Text::Stopped);
            if (running) value=tr(scanning?Text::Counting:Text::Stopped);
            if (running && scanning && row.size) value=L"≈ "+formatSize(row.size);
            if (row.state==SizeState::Partial && !row.size) value=tr(Text::Unavailable);
            break;
        case 2:
            if (row.size || row.state==SizeState::Complete) value=percent(row.size,spaceTotal());
            break;
        }
    }
    if (reportFilter>=2 && spaceGroup<0) {
        const auto id=rowIndex[i];
        const auto& group=job.stats.groups[id];
        if (item.mask&LVIF_IMAGE) item.iImage=I_IMAGENONE;
        switch (item.iSubItem) {
        case 0: value=tr(groups[id]); break;
        case 1: value=formatSize(group.bytes); break;
        case 2: value=percent(group.bytes,job.total); break;
        case 3:
            if (reportFilter==3) value=criteria(id);
            if (reportFilter==2) {
                const auto largest=std::max_element(group.ranked.begin(),group.ranked.end(),
                    [](const auto& a,const auto& b){return a->size<b->size;});
                value=(*largest)->path.filename().native();
            }
            break;
        }
    }
    if (item.mask&LVIF_TEXT) lstrcpynW(item.pszText,value.c_str(),item.cchTextMax);
    return 0;
}
