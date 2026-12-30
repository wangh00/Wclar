#include "ui/window.h"
#include <set>

void Window::transferProgress() {
    if (!taskbar) return;
    if (!transfer || transfer->cancelled) {
        taskbar->SetProgressState(hwnd,TBPF_NOPROGRESS);
        return;
    }
    const Bytes total=transfer->total;
    const Bytes scale=total?total:transfer->work.load();
    const Bytes done=total?transfer->bytes.load():transfer->completedWork.load();
    if (scale) taskbar->SetProgressValue(hwnd,std::min(done,scale),scale);
    const auto state=scale?TBPF_NORMAL:TBPF_INDETERMINATE;
    taskbar->SetProgressState(hwnd,transfer->paused?TBPF_PAUSED:state);
}

void Window::displayTasks() {
    ListView_SetItemCount(log,0);
    taskRows.clear();
    int retryRow=-1;
    for (size_t i=0;i<history.size();++i) {
        const auto& row=history[i];
        if (failuresOnly && row.outcome()!=Result::Failure) continue;
        if (row.retry) retryRow=int(taskRows.size());
        taskRows.push_back(i);
    }
    ListView_SetItemCount(log,int(taskRows.size()));
    if (retryRow>=0)
        ListView_SetItemState(log,retryRow,LVIS_SELECTED|LVIS_FOCUSED,LVIS_SELECTED|LVIS_FOCUSED);
    if (!taskRows.empty()) ListView_EnsureVisible(log,retryRow>=0?retryRow:int(taskRows.size())-1,FALSE);
    InvalidateRect(hwnd,nullptr,FALSE);
}

void Window::recordResults(const Job& job,vector<Result>& incoming) {
    std::array<size_t,3> counts{};
    for (const auto& row:history) ++counts[row.outcome()];
    for (const auto& row:incoming) {
        ++counts[row.outcome()];
        ++taskTotals[row.outcome()];
    }
    // Evict oldest successes first, then skips, and only then failures.
    const auto historyLimit=std::max<size_t>(1000,taskTotals[Result::Failure]);
    const auto total=history.size()+incoming.size();
    size_t discard=total>historyLimit?total-historyLimit:0;
    for (auto& count:counts) {
        count=std::min(count,discard);
        discard-=count;
    }
    const auto evict=[&](const Result& row) {
        auto& remaining=counts[row.outcome()];
        if (!remaining) return false;
        --remaining;
        return true;
    };
    std::erase_if(history,evict);
    std::shared_ptr<Result::Retry> retry;
    for (auto& row:incoming) {
        if (evict(row)) continue;
        if ((row.id || row.remoteSources) && (job.action==Copy || job.action==Cut) && !job.playback && !job.disconnected &&
            (row.state==Text::Failed || row.state==Text::PathBusy)) {
            if (!retry) retry=std::make_shared<Result::Retry>(job.action,job.target,job.remoteRevision);
            row.retry=retry;
        }
        history.push_back(std::move(row));
    }
    if (taskTotals[Result::Failure] || taskTotals[Result::Skipped]) tasks=true;
    displayTasks();
}

void Window::retryTask(bool all) {
    if (transfer || (!all && ListView_GetSelectedCount(log)!=1)) return;
    const auto selected=all?history.size():taskRows[ListView_GetNextItem(log,-1,LVNI_SELECTED)];
    struct RetryGroup {
        std::shared_ptr<const Result::Retry> retry;
        Job job;
    };
    vector<RetryGroup> groups;
    for (size_t i=0;i<history.size();++i) {
        const auto& row=history[i];
        const auto& retry=row.retry;
        if (!retry || (!all && selected!=i)) continue;
        if (groups.empty() || groups.back().retry!=retry) {
            groups.push_back({retry,Job{retry->action,{},retry->target}});
            auto& job=groups.back().job;
            job.remoteRevision=retry->remoteRevision;
            if (retry->action==Cut) syncCutPaths();
        }
        auto& job=groups.back().job;
        job.sources.push_back(row.source);
        if (row.remoteSources) job.remoteRetries.push_back(row.remoteSources);
        if (!row.remoteSources) job.retryFiles.push_back({row.volume,row.id});
        if (retry->action==Cut && std::binary_search(cutPaths.begin(),cutPaths.end(),row.source,PathOrder{}))
            job.clipboardSequence=GetClipboardSequenceNumber();
    }
    // Enqueuing can display a conflict dialog and dispatch completions from earlier groups.
    for (auto& group:groups) {
        const auto previous=nextJob;
        queue(std::move(group.job));
        if (previous==nextJob) continue;
        for (auto& row:history) {
            if (row.retry!=group.retry || (!all && &row!=&history[selected])) continue;
            row.retry.reset();
            row.remoteSources.reset();
        }
    }
}

static Path chooseArchiveTarget(HWND owner,const Job& job) {
    const auto desktop=knownFolder(FOLDERID_Desktop);
    const auto prompt=job.action==Extract?tr(Text::OtherExtract):tr(Text::OtherZip);
    auto title=tr(Text::WriteError)+job.target.parent_path().native()+prompt;
    for (;;) {
        const auto folder=chooseFolder(owner,title.c_str(),desktop);
        if (folder.empty()) return {};
        if (job.action==Extract) return folder/job.target.filename();
        const bool insideSource=std::ranges::any_of(job.sources,[&](const Path& source) {
            return PathIsPrefixW(source.c_str(),folder.c_str());
        });
        if (!insideSource) return folder/job.target.filename();
        title=tr(Text::ZipOutside);
    }
}

void Window::transferNotice(bool show) {
    NOTIFYICONDATAW notice{sizeof(notice)};
    notice.hWnd=hwnd;
    notice.uID=1;
    if (!show) {
        if (KillTimer(hwnd,101)) Shell_NotifyIconW(NIM_DELETE,&notice);
        return;
    }
    notice.uFlags=NIF_ICON|NIF_INFO;
    notice.hIcon=reinterpret_cast<HICON>(GetClassLongPtrW(hwnd,GCLP_HICONSM));
    notice.dwInfoFlags=queueErrors?NIIF_WARNING:NIIF_INFO;
    wcscpy_s(notice.szInfoTitle,L"Wclar");
    wcscpy_s(notice.szInfo,tr(queueErrors?Text::QueueIssues:Text::QueueDone));
    if (!Shell_NotifyIconW(NIM_ADD,&notice)) Shell_NotifyIconW(NIM_MODIFY,&notice);
    SetTimer(hwnd,101,14000,nullptr);
}

void Window::finishJob(unsigned number) {
    auto& job=*std::ranges::find(jobs,number,&Job::number);
    const auto completedJob=job.progress;
    std::unordered_map<wstring,wstring> renamed;
    spacePrefetch.clear();
    {
        std::unique_lock guard(completedJob->lock);
        if (job.action==CompressZip || job.action==Extract) {
            auto& result=completedJob->results.front();
            if (result.createError==ERROR_ACCESS_DENIED || result.createError==ERROR_WRITE_PROTECT) {
                guard.unlock();
                job.target=chooseArchiveTarget(hwnd,job);
                if (!job.target.empty() && !job.disconnected) {
                    if (!conflicts(job,this)) {
                        completedJob->reservation.reset();
                        job.started=false;
                        job.progress=std::make_shared<Transfer>();
                        return runNext();
                    }
                    showError(hwnd,tr(Text::PathBusy));
                }
                result.state=job.action==Extract?Text::ExtractCanceled:Text::ZipCanceled;
                result.detail.clear();
            }
        }
        const auto completed=std::count_if(completedJob->results.begin(),completedJob->results.end(),
            [](const Result& row){return row.state==Text::Completed;});
        if (size_t(completed)!=completedJob->results.size()) queueErrors=true;
        if (completed) {
            FileEdit inverse{Recycle,std::move(completedJob->created)};
            if (job.localRename()) {
                if (job.action==Rename && tool==Tool::Browse) {
                    for (const auto& row:completedJob->results)
                        renamed.emplace(row.source.native(),row.actual.native());
                }
                updateTagPaths(job.expected,job.playback==Undo);
                inverse={job.action,std::move(job.expected)};
            }
            if (job.action==Cut && !job.playback) inverse={Cut,std::move(completedJob->moves)};
            if (job.action==Recycle) inverse.action=Restore;
            if ((job.action==Cut && !job.playback) || job.action==Recycle || job.action==PermanentDelete) {
                Changes moved;
                for (auto& row:completedJob->results) {
                    if (row.state!=Text::Completed) continue;
                    if (job.action==Recycle && row.recycled) {
                        Change deleted{row.source};
                        deleted.recycled=std::move(row.recycled);
                        inverse.changes.push_back(std::move(deleted));
                    }
                    if (job.action!=Cut || !row.actual.empty()) moved.push_back({row.source,row.actual});
                }
                if (job.action==Recycle && !tags.empty()) inverse.tags=tags;
                updateTagPaths(moved,false);
                for (auto& [path,records]:inverse.tags) {
                    const auto kept=tags.find(path);
                    if (kept==tags.end()) continue;
                    std::erase_if(records,[&](const FileTag& tag){return std::ranges::find(kept->second,tag)!=kept->second.end();});
                }
                std::erase_if(inverse.tags,[](const auto& pair){return pair.second.empty();});
            }
            if (job.action==Restore && !job.savedTags.empty()) {
                std::unordered_set<wstring> restoredPaths;
                for (const auto& row:completedJob->results)
                    if (row.state==Text::Completed) restoredPaths.insert(lower(row.source.native()));
                saveSettings(L"tags",{},[&] {
                    std::erase_if(job.savedTags,[&](const auto& pair) {
                        const auto& [path,records]=pair;
                        auto parent=path;
                        while (parent.has_relative_path() && !restoredPaths.contains(lower(parent.native())))
                            parent=parent.parent_path();
                        if (!parent.has_relative_path()) return false;
                        auto& restored=tags[path];
                        for (auto record:records) {
                            record.id=0;
                            restored.push_back(record);
                        }
                        return true;
                    });
                    return true;
                });
            }
            if (inverse.changes.size()!=size_t(completed)) inverse.changes.clear();
            if (!job.playback) recordEdit(std::move(inverse));
            inverse.origin=hwnd;
            if (job.playback && inverse.changes.empty()) {
                auto& stack=job.playback==Undo?redo:undo;
                if (!stack.empty()) stack.back().gap=true;
            }
            if (job.playback==Redo && !inverse.changes.empty()) {
                if (undo.size()<32) undo.insert(undo.begin()+job.undoDepth,std::move(inverse));
            }
            if (job.playback==Undo && job.revision==editRevision && !inverse.changes.empty()) {
                if (redo.size()>=32) redo.pop_front();
                redo.push_back(std::move(inverse));
            }
        }
        if (job.playback && size_t(completed)!=job.sources.size()) {
            FileEdit remaining{job.action,{},std::move(job.savedTags)};
            for (size_t i=0;i<job.expected.size();++i) {
                const auto state=completedJob->results[i].state;
                if (state==Text::Completed) continue;
                remaining.changes.push_back(std::move(job.expected[i]));
                if (state==Text::Failed || state==Text::NameTaken || state==Text::SourceChanged || state==Text::RecycleFailed)
                    remaining.blocked=true;
            }
            remaining.origin=hwnd;
            auto& stack=job.playback==Undo?undo:redo;
            if (job.revision==editRevision) stack.push_back(std::move(remaining));
            if (job.revision!=editRevision && job.playback==Undo && stack.size()<32)
                stack.insert(stack.begin()+job.undoDepth,std::move(remaining));
        }
        if (job.clipboardSequence && completed && GetClipboardSequenceNumber()==job.clipboardSequence) {
            pendingClipboard=job.clipboardSequence;
            remainingCut.clear();
            if (!job.retryFiles.empty()) {
                const std::set<Path,PathOrder> attempted(job.sources.begin(),job.sources.end());
                for (const auto& path:cutPaths)
                    if (!attempted.contains(path)) remainingCut.push_back(path);
            }
            for (const auto& row:completedJob->results)
                if (row.state!=Text::Completed) remainingCut.push_back(row.source);
            updateCutClipboard();
        }
        recordResults(job,completedJob->results);
    }
    completedJob->reservation.reset();
    const bool primary=transfer==completedJob;
    jobs.erase(std::ranges::find(jobs,number,&Job::number));
    if (primary) {
        KillTimer(hwnd,68);
        transfer.reset();
        transferProgress();
        const auto activeJob=std::ranges::find(jobs,true,&Job::started);
        if (activeJob!=jobs.end()) std::rotate(jobs.begin(),activeJob,activeJob+1);
    }
    if (jobs.empty()) {
        folderSizes.transfer(false);
        if (notifyTransfers) transferNotice(true);
        queueErrors=false;
    }
    for (auto window:liveWindows) window->runNext();
    layout();
    if (tool!=Tool::Browse) return;
    for (int i=0;i<=int(dual);++i) {
        if (editing || (!jobs.empty() && renamed.empty())) {
            SetTimer(hwnd,10+i,240,nullptr);
            continue;
        }
        refresh(i);
        if (renamed.empty()) continue;
        auto& selection=panes[i].current().selection;
        std::unordered_set<wstring> updated;
        for (const auto& path:selection) {
            const auto found=renamed.find(path);
            updated.insert(found==renamed.end()?path:found->second);
        }
        selection.swap(updated);
    }
}
