#include "glass.h"

vector<Path> Pane::selected(bool filesOnly) const {
    if (snapshotOnly) return {};
    vector<Path> result;
    for (int i = ListView_GetNextItem(list, -1, LVNI_SELECTED); i >= 0; i = ListView_GetNextItem(list, i, LVNI_SELECTED))
        if (visible[i]->folder && (!filesOnly || !visible[i]->directory())) result.push_back(visible[i]->path());
    return result;
}

void Pane::countSelection(bool restart) {
    const auto owner=GetParent(list);
    const auto timer=75+GetDlgCtrlID(list)-200;
    if (restart) {
        selectionBytes=0;
        lastCounted=-1;
        counted=0;
        missingSizes=measurableSizes=0;
        KillTimer(owner,timer);
        const int count=ListView_GetSelectedCount(list);
        if (!count) return;
        if (count==1) {
            const int row=ListView_GetNextItem(list,-1,LVNI_SELECTED);
            if (!visible[row]->directory()) {
                lastCounted=row;
                counted=1;
                selectionBytes=visible[row]->size;
                return;
            }
        }
        SetTimer(owner,timer,16,nullptr);
        return;
    }
    const auto& window=*reinterpret_cast<Window*>(GetWindowLongPtrW(owner,GWLP_USERDATA));
    const auto until=animationTime()+1.2;
    const int count=ListView_GetSelectedCount(list);
    while (counted<count) {
        lastCounted=ListView_GetNextItem(list,lastCounted,LVNI_SELECTED);
        if (lastCounted<0) break;
        const auto& item=*visible[lastCounted];
        ++counted;
        if (!item.directory()) selectionBytes+=item.size;
        if (item.directory()) {
            const auto size=folderSizes.get(item.path(),window.hidden);
            const bool known=window.sizeMode!=SizeMode::Off && size.visibleIn(*scan,item);
            if (!known) {
                ++missingSizes;
                if (item.canMeasure()) ++measurableSizes;
            }
            if (known) selectionBytes+=size.bytes;
        }
        if (counted%32==0 && animationTime()>=until) return;
    }
    KillTimer(owner,timer);
    RECT status{};
    GetClientRect(owner,&status);
    status.left=window.sidebar.right;
    status.top=status.bottom-window.px(32);
    InvalidateRect(owner,&status,FALSE);
}

void Pane::checkpoint() {
    auto& t=current();
    if (scan) remember();
    if (t.previous.size()>=64) t.previous.pop_front();
    t.previous.push_back(t);
    t.next.clear();
}

void Pane::remember() {
    if (!failed) snapshot(current());
}

void Pane::snapshot(Location& tab) const {
    tab.selection.clear();
    for (auto& path : selected()) tab.selection.insert(path.native());
    int top=firstVisible();
    while (top<int(visible.size()) && !visible[top]->folder) ++top;
    tab.top=top<int(visible.size())?visible[top]->path():Path{};
}

void Pane::stopIndex() {
    if (!engine) return;
    engine->detach(this);
    engine.reset();
}

void Pane::cancelFilter() {
    if (!pendingFilter) return;
    pendingFilter->cancelled=true;
    pendingFilter.reset();
}

void Pane::stop(bool keepIndex) {
    cancelFilter();
    appliedFilter.clear();
    if (!keepIndex) stopIndex();
    if (sizing) sizing->cancelled=true;
    sizing.reset();
    sortCursor=0;
    keepSizeTop=false;
    if (scan) scan->cancel();
    rebuilding = true;
    ListView_SetItemCount(list, 0);
    countSelection(true);
    visible.clear();
    order.clear();
    nextPage.clear();
    remainder.reset();
    otherTypes.clear();
    media.clear();
    groupRows.clear();
    headings.clear();
    restoringResults=false;
    scan.reset();
    scanned=skipped=0;
    stopped=limited=failed=false;
    rebuilding = false;
    loading = false;
}

void Pane::rebuild(bool restore,vector<const Entry*>* filtered) {
    cancelFilter();
    rebuilding = true;
    auto& tab = current();
    const bool replacing=ListView_GetItemCount(list)>0 || (restore && !tab.selection.empty());
    if (replacing) {
        SendMessageW(list, WM_SETREDRAW, FALSE, 0);
        ListView_SetItemState(list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    }
    populateRows(filtered);
    appliedFilter=tab.filter;
    ListView_SetItemCountEx(list, static_cast<int>(visible.size()), LVSICF_NOSCROLL);
    int top = -1, first = -1;
    if (restore && (!tab.selection.empty() || !tab.top.empty())) {
        auto remaining=tab.selection.size();
        const auto topName=tab.top.filename();
        const auto selectedName=remaining==1?Path(*tab.selection.begin()).filename():Path{};
        std::unordered_set<std::wstring_view> names;
        if (remaining>1 && remaining<visible.size()) {
            names.reserve(remaining);
            for (const auto& path:tab.selection) {
                const std::wstring_view full=path;
                names.insert(full.substr(full.find_last_of(L"\\/")+1));
            }
        }
        for (int i = 0; i < static_cast<int>(visible.size()); ++i) {
            if (!remaining && (tab.top.empty() || top>=0)) break;
            const auto& row=*visible[i];
            if (!row.folder) continue;
            if (top<0 && row.name==topName.native() && row.path()==tab.top) top=i;
            if (!remaining || (!selectedName.empty() && row.name!=selectedName.native())) continue;
            if (!names.empty() && !names.contains(row.name)) continue;
            if (!tab.selection.contains(row.path().native())) continue;
            --remaining;
            const UINT state = LVIS_SELECTED | (first < 0 ? LVIS_FOCUSED : 0);
            ListView_SetItemState(list, i, state, state);
            if (first < 0) first = i;
        }
    }
    if (tab.fast) restoringResults=(!tab.selection.empty() && first<0) || (!tab.top.empty() && top<0);
    if (first >= 0) ListView_SetSelectionMark(list, first);
    if (replacing) SendMessageW(list, WM_SETREDRAW, TRUE, 0);
    if (keepSizeTop && !visible.empty()) top=0;
    keepSizeTop=false;
    if (top>0 && !visible[top-1]->folder) --top;
    if (top>=0 && tab.grid) {
        RECT box{};
        ListView_GetItemRect(list,top,&box,LVIR_BOUNDS);
        ListView_Scroll(list,0,box.top);
    }
    if (top>=0 && !tab.grid) {
        RECT rect{};
        ListView_GetItemRect(list, 0, &rect, LVIR_BOUNDS);
        ListView_Scroll(list, 0, (top - ListView_GetTopIndex(list)) * (rect.bottom - rect.top));
    }
    if (top < 0 && first >= 0) ListView_EnsureVisible(list, first, FALSE);
    InvalidateRect(list, nullptr, TRUE);
    if (!failed && !tab.filters.empty() && visible.empty()) SetWindowTextW(empty,tr(Text::NoMatch));
    ShowWindow(empty, visible.empty() ? SW_SHOWNA : SW_HIDE);
    rebuilding = false;
    countSelection(true);
}

void Pane::takeResults(Batch& batch) {
    remainder=std::move(batch.remainder);
    order=std::move(batch.order);
    otherTypes=std::move(batch.otherTypes);
    media=std::move(batch.media);
    const auto& tab=current();
    nextPage.clear();
    beyondPage=batch.limited;
    limited=batch.limited;
    if (!tab.searching() || order.size()<=tab.resultLimit) return;
    nextPage.assign(order.begin()+tab.resultLimit,order.end());
    order.resize(tab.resultLimit);
    limited=true;
}

void Pane::appendPage() {
    const auto end=nextPage.begin()+std::min(nextPage.size(),searchPage);
    order.insert(order.end(),nextPage.begin(),end);
    const bool append=!grouped() && scan->criteria==current();
    if (append) {
        visible.insert(visible.end(),nextPage.begin(),end);
        ListView_SetItemCountEx(list,int(visible.size()),LVSICF_NOSCROLL|LVSICF_NOINVALIDATEALL);
    }
    if (!append) {
        remember();
        rebuild(true);
    }
    nextPage.erase(nextPage.begin(),end);
    limited=!nextPage.empty() || beyondPage;
}

void Pane::consume() {
    std::deque<Batch> batches;
    {
        std::lock_guard guard(scan->lock);
        batches.swap(scan->pending);
    }
    scan->space.notify_one();
    auto& tab = current();
    if (loading && order.empty() && batches.empty() && scan->unreachable.exchange(false)) {
        Batch cached;
        snapshotOnly=true;
        summary=tr(Text::ShareSlow);
        if (networkSnapshot(tab.path,scan->hidden,ERROR_BAD_NETPATH,&cached)) {
            scan->storage.push_back(std::move(cached.items));
            for (const auto& item:scan->storage.back()) order.push_back(&item);
            summary=tr(Text::OfflineSnapshot)+wstring(tr(Text::Reconnecting));
            rebuild(true);
        }
        SetWindowTextW(empty,summary.c_str());
        EnableWindow(list,FALSE);
        InvalidateRect(GetParent(list),nullptr,FALSE);
    }
    if (loading && snapshotOnly && !batches.empty()) {
        ListView_SetItemCount(list,0);
        visible.clear();
        order.clear();
        scan->storage.clear();
        summary.clear();
        snapshotOnly=false;
        EnableWindow(list,TRUE);
        InvalidateRect(GetParent(list),nullptr,FALSE);
    }
    for (auto& batch : batches) {
        if (!batch.replaced.empty()) {
            remember();
            mergeChanges(order,batch,tab.sort,tab.descending,tab.downloads && tab.sort==1);
            if (!batch.items.empty()) scan->storage.push_back(std::move(batch.items));
            scanned=order.size();
            rebuild(true);
            continue;
        }
        if (!batch.finished && batch.remainder) {
            if (batch.remainder!=remainder) continue;
            scan->storage.push_back(std::move(remainder->items));
            media.merge(remainder->media);
            nextPage=std::move(remainder->order);
            remainder.reset();
            loading=false;
            beyondPage=false;
            appendPage();
            continue;
        }
        if (tab.fast && (!scan->textQuery || !batch.hint.empty())) {
            for (const auto& [path,bytes]:batch.folderTotals)
                folderSizes.remember(path,{bytes,GetTickCount64(),batch.includeHidden});
            summary=std::move(batch.status);
            if (!batch.finished && batch.items.empty()) continue;
            if (!visible.empty()) {
                if (!restoringResults && (!loading || ListView_GetSelectedCount(list) || firstVisible()>0)) remember();
                rebuilding=true;
                ListView_SetItemCount(list,0);
                visible.clear();
            }
            scan->storage.clear();
            scan->storage.push_back(std::move(batch.items));
            takeResults(batch);
            loading=!batch.finished;
            if (order.empty()) SetWindowTextW(empty,batch.hint.c_str());
            if (grouped() || !tab.selection.empty() || !tab.top.empty()) {
                rebuild(true);
                continue;
            }
            groupRows.clear();
            headings.clear();
            visible=order;
            rebuilding=false;
            ListView_SetItemCountEx(list,int(visible.size()),LVSICF_NOSCROLL);
            ShowWindow(empty,visible.empty()?SW_SHOWNA:SW_HIDE);
            continue;
        }
        scanned=batch.scanned;
        skipped=batch.skipped;
        limited=batch.limited;
        stopped=batch.stopped;
        if (!batch.finished) {
            if (batch.items.empty()) continue;
            scan->storage.push_back(std::move(batch.items));
            // 同一批消息已包含排序结果，只保留行指针依赖的存储。
            if (!tab.searching() && batches.back().finished) continue;
            const bool prefiltered=tab.searching() && scan->criteria==tab;
            for (auto& item : scan->storage.back()) {
                if (tab.searching() && order.size()>=tab.resultLimit) break;
                order.push_back(&item);
                if (prefiltered || (tab.filters.empty() && (tab.filter.empty() || matchesName(item.name,tab.filter))))
                    visible.push_back(&item);
            }
            ListView_SetItemCountEx(list, static_cast<int>(visible.size()), LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL);
            if (!visible.empty()) ShowWindow(empty, SW_HIDE);
            continue;
        }
        loading = false;
        if (batch.error) summary=batch.status.empty()?errorText(batch.error):std::move(batch.status);
        if (batch.error && scan->network && !tab.searching() && batch.error!=ERROR_ACCESS_DENIED &&
            batch.error!=ERROR_NETWORK_ACCESS_DENIED && batch.error!=ERROR_LOGON_FAILURE)
            summary+=tr(Text::Reconnecting);
        failed = batch.error != 0;
        snapshotOnly=batch.offline;
        if (snapshotOnly) {
            tab.selection.clear();
            EnableWindow(list,FALSE);
        }
        SetWindowTextW(empty, failed ? summary.c_str() :
            (tab.searching() || !tab.filter.empty() ? tr(Text::NoMatch) : tr(Text::EmptyFolder)));
        if (ListView_GetSelectedCount(list) || ListView_GetTopIndex(list) > 0) remember();
        if (!batch.items.empty()) {
            // The worker has finished. Rows outside the reserved replacement buffer belong to our mutable storage.
            for (auto& row:batch.order) {
                if (batch.owns(row)) continue;
                auto& slot=batch.items.emplace_back(std::move(*const_cast<Entry*>(row)));
                if (!batch.media.empty()) batch.relocateColumn(row,&slot,batch.media);
                row=&slot;
            }
            scan->storage.clear();
            scan->storage.push_back(std::move(batch.items));
        }
        takeResults(batch);
        rebuild(true);
    }
}

void Window::refreshTagSearch() {
    if (tool!=Tool::Browse) return;
    for (int side=0;side<=int(dual);++side) {
        const auto& current=panes[side].current();
        if (current.fast && StrStrIW(current.expression.c_str(),L"tag:")) refresh(side);
    }
}

void Window::prepareScan(Pane& p) {
    const auto& t=p.current();
    p.scan=std::make_shared<Scan>();
    auto& scan=*p.scan;
    if (t.searching()) scan.criteria=t;
    if (!t.searching() && !t.filters.empty()) scan.criteria.filters.insert(t.filters.lower_bound(9),t.filters.end());
    scan.hidden=hidden;
    scan.mediaFilter=t.sort==7 || t.sort==8 || t.filters.contains(7) || t.filters.contains(8);
    scan.resultLimit=t.resultLimit;
    if (t.recursive || (t.fast && t.resultLimit>searchPage))
        scan.lookahead=std::min(t.resultLimit,8*searchPage);
    scan.useSizeTotals=sizeMode!=SizeMode::Off;
    if (scan.useSizeTotals && (!t.fast || t.scope==0)) scan.sizeCache=data/L"FolderSize";
}

void Window::queryIndex(int side,bool rebuild) {
    KillTimer(hwnd,106+side);
    auto& p=panes[side];
    const auto& t=p.current();
    prepareScan(p);
    if (StrStrIW(t.expression.c_str(),L"tag:")) {
        for (const auto& [path,records]:tags) {
            const auto mask=tagMask(path);
            if (mask) p.scan->tagged[lower(path.parent_path().native())][lower(path.filename().native())]=mask;
        }
    }
    SearchRequest request{p.scan,t.expression,t.sort,t.descending,hidden};
    if (request.searchesContent()) {
        if (t.scope) {
            p.loading=false;
            SetWindowTextW(p.empty,tr(Text::ContentScope));
            ShowWindow(p.empty,SW_SHOWNA);
            return;
        }
        p.scan->textQuery=true;
        if (!SetTimer(hwnd,106+side,300,nullptr))
            std::thread(searchContent,hwnd,side,t.path,std::move(request)).detach();
        return;
    }
    p.engine->submit(&p,hwnd,side,std::move(request),rebuild);
}
