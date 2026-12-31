#include "folder_sizes.h"
#include "size_tree.h"
#include "filesystem/watch.h"
#include <winioctl.h>

FolderSizes folderSizes;

constexpr DWORD offline=FILE_ATTRIBUTE_OFFLINE|FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS|FILE_ATTRIBUTE_RECALL_ON_OPEN;

struct SizeScan {
    HANDLE volume;
    Analysis& job;
    const std::function<void()> yieldToTransfer;
    std::mutex* gate=nullptr;
    const IndexedSizes* sizes;
    vector<BYTE> buffer;
    ULONGLONG last=GetTickCount64();

    bool proceed() {
        const auto now=GetTickCount64();
        if (now-last>=100) {
            last=now;
            yieldToTransfer();
        }
        return !job.cancelled && !job.interrupted;
    }

    struct Frame {
        Bytes id,parent,direct=0,sum=0;
        vector<Bytes> children;
        size_t next=0;
        bool partial=false;
    };
    bool read(Frame& frame);
    bool measure(SizeTree& tree,Bytes root,const CachedDirectory& cachedRoot,bool force,FolderTotal& result,
                 std::unique_lock<std::mutex>& transaction);
};

bool SizeScan::read(Frame& frame) {
    if (buffer.empty()) buffer.resize(64*1024);
    std::unique_lock<std::mutex> turn;
    if (gate) turn=std::unique_lock(*gate);
    FILE_ID_DESCRIPTOR descriptor{};
    descriptor.dwSize=sizeof(descriptor);
    descriptor.Type=FileIdType;
    descriptor.FileId.QuadPart=frame.id;
    const auto dir=OpenFileById(volume,&descriptor,FILE_LIST_DIRECTORY|FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,
        FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT);
    if (dir==INVALID_HANDLE_VALUE) {
        if (GetLastError()!=ERROR_ACCESS_DENIED) return false;
        frame.partial=true;
        return true;
    }
    DWORD error=ERROR_CANCELLED;
    while (!job.cancelled && !job.interrupted) {
        if (!GetFileInformationByHandleEx(dir,FileIdBothDirectoryInfo,buffer.data(),DWORD(buffer.size()))) {
            error=GetLastError();
            break;
        }
        DWORD offset=0;
        DWORD next;
        do {
            const auto& entry=*reinterpret_cast<const FILE_ID_BOTH_DIR_INFO*>(buffer.data()+offset);
            next=entry.NextEntryOffset;
            offset+=next;
            const auto flags=entry.FileAttributes;
            if (visibilityOf(flags)&~job.hidden) continue;
            if (flags&FILE_ATTRIBUTE_DIRECTORY) {
                const std::wstring_view name(entry.FileName,entry.FileNameLength/sizeof(wchar_t));
                if (name==L"." || name==L"..") continue;
            }
            if (flags&(FILE_ATTRIBUTE_REPARSE_POINT|offline)) {
                frame.partial=true;
                continue;
            }
            job.scanned.fetch_add(1,std::memory_order_relaxed);
            if (!(flags&FILE_ATTRIBUTE_DIRECTORY)) frame.direct+=entry.EndOfFile.QuadPart;
            if (flags&FILE_ATTRIBUTE_DIRECTORY) frame.children.push_back(entry.FileId.QuadPart);
        } while (next);
        if (GetTickCount64()-last<100) continue;
        if (gate) turn.unlock();
        if (!proceed()) break;
        if (gate) turn.lock();
    }
    CloseHandle(dir);
    return !job.cancelled && (error==ERROR_NO_MORE_FILES || error==ERROR_FILE_NOT_FOUND);
}


bool SizeScan::measure(SizeTree& tree,Bytes root,const CachedDirectory& cachedRoot,bool force,FolderTotal& result,
                 std::unique_lock<std::mutex>& transaction) {
    vector<Frame> stack;
    const auto start=[&](Bytes id,Bytes parent,const CachedDirectory& cached) {
        auto& frame=stack.emplace_back(Frame{id,parent});
        if (!force && cached.state==CachedDirectory::Descendants) {
            frame.direct=cached.direct;
            tree.children(id,frame.children);
            if (cached.parent!=parent) tree.attach(id,parent);
            return true;
        }
        const IndexedSizes::Directory* source=nullptr;
        if (!force && sizes) {
            const auto found=sizes->nodes.find(id);
            if (found!=sizes->nodes.end()) source=&found->second;
        }
        if (source) {
            frame.direct=source->direct;
            frame.children=source->children;
        }
        if (!source) {
            // Only directory reads can overlap. Both walks share one SQLite transaction.
            transaction.unlock();
            const bool complete=read(frame);
            transaction.lock();
            if (!complete || job.interrupted || job.cancelled) return false;
        }
        if (cached.state!=CachedDirectory::Missing) std::sort(frame.children.begin(),frame.children.end());
        tree.prepare(id,parent,cached,frame.children);
        return true;
    };
    const auto parent=cachedRoot.parent;
    if (!start(root,parent,cachedRoot)) return false;
    while (!stack.empty() && proceed()) {
        auto& frame=stack.back();
        if (frame.next<frame.children.size()) {
            const auto child=frame.children[frame.next++];
            const auto cached=tree.get(child);
            if (!force && cached.state==CachedDirectory::Clean) {
                if (cached.parent!=frame.id) tree.attach(child,frame.id);
                frame.sum+=cached.total;
                continue;
            }
            if (!start(child,frame.id,cached)) return false;
            continue;
        }
        const auto bytes=frame.direct+frame.sum;
        const auto partial=frame.partial;
        if (!partial) tree.put(frame.id,frame.parent,frame.direct,bytes);
        stack.pop_back();
        if (stack.empty()) {
            result.bytes=bytes;
            result.partial=partial;
            if (!partial) tree.propagate(parent);
            return true;
        }
        stack.back().sum+=bytes;
        stack.back().partial|=partial;
    }
    return false;
}

namespace {
enum class Policy { Visible, Hover, Manual };

Policy policy(const SizeRequest& request) {
    if (request.work!=SizeWork::Automatic && request.work!=SizeWork::Selection && request.work!=SizeWork::Sort)
        return Policy::Visible;
    const auto root=request.job->root.root_path();
    if (root.empty()) return Policy::Hover;
    const auto drive=GetDriveTypeW(root.c_str());
    if (drive==DRIVE_REMOTE || PathIsNetworkPathW(root.c_str()))
        return request.allowNetwork && request.mode<=SizeMode::Automatic?Policy::Visible:Policy::Manual;
    if (drive!=DRIVE_FIXED) return Policy::Manual;
    if (request.mode==SizeMode::Hover) return Policy::Hover;
    if (request.mode==SizeMode::Automatic || request.allowHdd) return Policy::Visible;
    return diskReadGate(root)?Policy::Hover:Policy::Visible;
}
}

std::mutex* diskReadGate(const Path& path) {
    const int drive=PathGetDriveNumberW(path.c_str());
    if (drive<0) return nullptr;
    struct Drive {
        std::mutex gate;
        std::atomic<ULONGLONG> checked{};
        std::atomic_bool slow{};
    };
    static Drive drives[26];
    auto& state=drives[drive];
    const auto now=GetTickCount64();
    if (now>=state.checked) {
        const auto root=path.root_path();
        const auto type=GetDriveTypeW(root.c_str());
        state.slow=(type==DRIVE_FIXED && !lowSeekCost(root)) || type==DRIVE_REMOVABLE;
        state.checked=now+30000;
    }
    return state.slow?&state.gate:nullptr;
}

bool lowSeekCost(const Path& root) {
    const auto volume=CreateFileW((L"\\\\.\\"+root.root_name().wstring()).c_str(),0,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,0,nullptr);
    if (volume==INVALID_HANDLE_VALUE) return false;
    STORAGE_PROPERTY_QUERY query{StorageDeviceSeekPenaltyProperty,PropertyStandardQuery};
    DEVICE_SEEK_PENALTY_DESCRIPTOR info{};
    DWORD bytes;
    const auto ok=DeviceIoControl(volume,IOCTL_STORAGE_QUERY_PROPERTY,&query,sizeof(query),
                                  &info,sizeof(info),&bytes,nullptr);
    CloseHandle(volume);
    return ok && bytes>=sizeof(info) && !info.IncursSeekPenalty;
}


void FolderSizes::open(const Path& data) {
    if (worker.joinable()) return;
    file=data/L"FolderSize"/L"tree.db";
    hasTree=true;
    worker=std::thread(&FolderSizes::run,this);
}

FolderSizes::~FolderSizes() {
    if (!worker.joinable()) return;
    {
        std::lock_guard guard(lock);
        stopping=true;
        for (auto& request:batch) request.job->cancelled=true;
    }
    wake.notify_one();
    worker.join();
}

void FolderSizes::offer(IndexedSizes sizes) {
    auto snapshot=std::make_shared<IndexedSizes>(std::move(sizes));
    std::lock_guard guard(lock);
    indexed.swap(snapshot);
}

void FolderSizes::submit(SizeRequest request) {
    std::lock_guard guard(lock);
    std::erase_if(requests,[](const auto& item){return item.job->cancelled.load();});
    request.generation=generation;
    for (const auto& active:batch)
        if (active.work>request.work) active.job->interrupted=true;
    requests.push_back(std::move(request));
    wake.notify_one();
}

void FolderSizes::transfer(bool started) {
    std::lock_guard guard(lock);
    if (started) ++transfers;
    if (!started) --transfers;
    wake.notify_one();
}

FolderTotal FolderSizes::get(const Path& path,unsigned hidden) {
    std::lock_guard guard(lock);
    const auto it=totals.find(path);
    if (it==totals.end() || it->second.hidden!=hidden) return {};
    return it->second;
}

static size_t totalCost(const Path& key) {
    return key.native().size()*sizeof(wchar_t)+sizeof(FolderTotal)+sizeof(Path)+64;
}

void FolderSizes::put(const Path& path,FolderTotal total) {
    total.generation=++generation;
    if (totals.insert_or_assign(path,total).second) cacheBytes+=totalCost(path);
    constexpr size_t mib=1024*1024;
    const auto now=GetTickCount64();
    if (now>=nextBudget || cacheBytes>budget) {
        MEMORYSTATUSEX memory{sizeof(memory)};
        GlobalMemoryStatusEx(&memory);
        const auto limit=std::clamp<size_t>(memory.ullAvailPhys/(512*mib),1,8)*mib;
        if (cacheBytes>budget) budget*=2;
        budget=std::min(budget,limit);
        nextBudget=now+5000;
    }
    if (cacheBytes>budget) trim(budget*3/4);
}

void FolderSizes::trim(size_t target) {
    vector<Totals::iterator> oldest;
    oldest.reserve(totals.size());
    for (auto i=totals.begin();i!=totals.end();++i) oldest.push_back(i);
    std::sort(oldest.begin(),oldest.end(),[](auto a,auto b){return a->second.generation<b->second.generation;});
    for (auto i:oldest) {
        if (cacheBytes<=target) break;
        cacheBytes-=totalCost(i->first);
        totals.erase(i);
    }
}

void FolderSizes::shrink() {
    std::lock_guard guard(lock);
    budget=1024*1024;
    indexed.reset();
    if (cacheBytes>budget) trim(budget);
}

void FolderSizes::remember(const Path& path,FolderTotal total) {
    std::lock_guard guard(lock);
    put(path,total);
}

void FolderSizes::invalidate(const Path& path,bool removed) {
    std::lock_guard guard(lock);
    if (removed) {
        for (auto& request:batch)
            if (under(request.job->root,path)) request.job->cancelled=true;
        for (auto& request:requests)
            if (under(request.job->root,path)) request.job->cancelled=true;
        wake.notify_one();
    }
    // A single journal checkpoint covers all panes, including rows still waiting their turn.
    for (const auto& request:batch) {
        for (auto& row:request.job->rows) {
            if (under(path,row.path) || under(row.path,path)) row.state=SizeState::Pending;
        }
    }
    for (auto& [key,total]:totals) {
        if (under(path,key) || under(key,path)) total.measured=removed?0:1;
    }
}

void FolderSizes::invalidateBatch(const ChangedPaths& changes) {
    if (changes.size()==1) return invalidate(*changes.begin());
    vector<wstring> paths;
    paths.reserve(changes.size());
    for (const auto& path:changes) {
        paths.push_back(path);
        if (path.back()!=L'\\') paths.back()+=L'\\';
    }
    const auto less=[](const wstring& a,const wstring& b) {return _wcsicmp(a.c_str(),b.c_str())<0;};
    const auto within=[](const wstring& path,const wstring& parent) {
        return path.size()>=parent.size() && !_wcsnicmp(path.c_str(),parent.c_str(),parent.size());
    };
    std::sort(paths.begin(),paths.end(),less);
    // Trailing separators keep each subtree contiguous, even beside names such as "foo-1".
    size_t count=0;
    for (size_t i=0;i<paths.size();++i) {
        if (count && within(paths[i],paths[count-1])) continue;
        if (count!=i) paths[count]=std::move(paths[i]);
        ++count;
    }
    paths.resize(count);
    wstring key;
    const auto affected=[&](const Path& path) {
        key=path.native();
        if (key.back()!=L'\\') key+=L'\\';
        const auto it=std::lower_bound(paths.begin(),paths.end(),key,less);
        return (it!=paths.end() && within(*it,key)) || (it!=paths.begin() && within(key,*std::prev(it)));
    };
    std::lock_guard guard(lock);
    for (const auto& request:batch)
        for (auto& row:request.job->rows)
            if (affected(row.path)) row.state=SizeState::Pending;
    for (auto& [path,total]:totals)
        if (affected(path)) total.measured=1;
}

void FolderSizes::measureCache() {
    std::lock_guard guard(lock);
    if (cacheState==CacheState::Clearing) return;
    cacheState=CacheState::Measuring;
    wake.notify_one();
}

void FolderSizes::clear() {
    std::lock_guard guard(lock);
    if (!cacheWriter) return;
    for (auto& request:batch) request.job->cancelled=true;
    for (auto& request:requests) request.job->cancelled=true;
    requests.clear();
    totals.clear();
    indexed.reset();
    cacheBytes=0;
    cacheState=CacheState::Clearing;
    wake.notify_one();
}

void FolderSizes::putVisible(const SizeRequest& request,size_t row,FolderTotal total) {
    std::lock_guard guard(lock);
    if (request.job->cancelled) return;
    total.hidden=request.job->hidden;
    const auto& item=request.job->rows[row];
    total.measured=item.state==SizeState::Pending?1:GetTickCount64();
    put(item.path,total);
}

void FolderSizes::process(SizeTree* tree,HANDLE volume,DWORD serial,const IndexedSizes* sizes) {
    std::mutex database;
    for (const auto& request:batch) {
        auto& job=*request.job;
        if (job.ready || job.cancelled || job.interrupted) continue;
        const auto pause=[&] {
            std::unique_lock guard(lock);
            while (transfers && !job.cancelled && !job.interrupted) wake.wait_for(guard,std::chrono::milliseconds(200));
        };
        const auto plan=policy(request);
        const bool check=request.work==SizeWork::CheckCache;
        const bool manual=request.work==SizeWork::Manual;
        if (plan==Policy::Manual || (check && !tree)) {
            job.ready=true;
            continue;
        }
        const auto gate=diskReadGate(job.root);
        std::atomic_size_t next=0;
        const auto consume=[&] {
            SizeScan scan{volume,job,pause,gate,sizes};
            while (!job.cancelled && !job.interrupted) {
                const auto i=next.fetch_add(1);
                if (i>=job.rows.size()) return;
                if (plan==Policy::Hover && request.hovered!=int(i)) continue;
                pause();
                if (job.cancelled || job.interrupted) return;
                const auto& path=job.rows[i].path;
                const auto previous=get(path,job.hidden);
                if (!previous.partial && previous.currentAt(GetTickCount64(),request.opened) &&
                    (!manual || previous.generation>request.generation)) continue;
                ++job.checked;
                FolderTotal total;
                DWORD drive;
                Bytes id;
                if (tree && identity(path,drive,id) && drive==serial) {
                    std::unique_lock transaction(database);
                    const auto node=tree->get(id);
                    if (!check || node.state!=CachedDirectory::Missing) tree->visit(id,node.parent);
                    if (!manual && node.state==CachedDirectory::Clean) {
                        total.bytes=node.total;
                        putVisible(request,i,total);
                        continue;
                    }
                    if (check) continue;
                    if (scan.measure(*tree,id,node,manual,total,transaction)) {
                        putVisible(request,i,total);
                        continue;
                    }
                }
                if (check || job.cancelled || job.interrupted) continue;
                SpaceUpdate update{i};
                job.measure(path,update,pause);
                if (job.interrupted || job.cancelled) return;
                total.bytes=update.bytes;
                total.partial=update.skipped!=0;
                putVisible(request,i,total);
            }
        };
        std::exception_ptr failure;
        std::jthread helper;
        if (!check && !gate && plan==Policy::Visible && job.rows.size()>1 &&
            GetDriveTypeW(job.root.root_path().c_str())==DRIVE_FIXED) {
            helper=std::jthread([&] {
                SetThreadPriority(GetCurrentThread(),THREAD_MODE_BACKGROUND_BEGIN);
                try {
                    consume();
                } catch (SizeTree::Error) {
                    failure=std::current_exception();
                }
            });
        }
        consume();
        if (helper.joinable()) helper.join();
        if (failure) std::rethrow_exception(failure);
        if (!job.interrupted) job.ready=true;
    }
}

void FolderSizes::run() {
    SetThreadPriority(GetCurrentThread(),THREAD_MODE_BACKGROUND_BEGIN);
    SizeTree tree;
    const auto legacy=file.parent_path()/L"totals.bin";
    const auto updateBytes=[&] {
        bool readable=true;
        const auto bytes=[&](const Path& path) -> Bytes {
            std::error_code error;
            const auto size=std::filesystem::file_size(path,error);
            if (error && error!=std::errc::no_such_file_or_directory) readable=false;
            return error?0:size;
        };
        const auto treeBytes=bytes(file);
        hasTree=treeBytes!=0;
        diskBytes=treeBytes+bytes(legacy);
        return readable;
    };
    updateBytes();
    bool maintenance=hasTree;
    const auto work=[&] {
        return stopping || cacheState==CacheState::Clearing || cacheState==CacheState::Measuring ||
               (!requests.empty() && !transfers);
    };
    const auto idle=[&] {
        std::lock_guard guard(lock);
        return !work() && !transfers && cacheWriter && !ProfileScan::activeScans &&
               GetTickCount64()>=ProfileScan::deferUntil;
    };
    std::unique_lock guard(lock);
    auto delay=std::chrono::seconds(15);
    for (;;) {
        if (!maintenance) wake.wait(guard,work);
        if (maintenance && !wake.wait_for(guard,delay,work)) {
            guard.unlock();
            if (idle()) {
                try {
                    maintenance=tree.maintain(file,idle);
                    delay=std::chrono::seconds(2);
                } catch (SizeTree::Error) {
                    tree.close();
                    maintenance=false;
                }
                updateBytes();
            }
            guard.lock();
            continue;
        }
        delay=std::chrono::seconds(15);
        const auto action=cacheState.load();
        if (action==CacheState::Clearing || action==CacheState::Measuring) {
            guard.unlock();
            bool ok=true;
            if (action==CacheState::Clearing) {
                maintenance=false;
                tree.close();
                for (const auto& path:{file,legacy}) {
                    if (DeleteFileW(path.c_str())) continue;
                    const auto error=GetLastError();
                    if (error!=ERROR_FILE_NOT_FOUND && error!=ERROR_PATH_NOT_FOUND) ok=false;
                }
            }
            const bool readable=updateBytes();
            guard.lock();
            if (cacheState==action) cacheState=ok && readable?CacheState::Ready:CacheState::Failed;
            continue;
        }
        if (stopping) break;
        std::stable_sort(requests.begin(),requests.end(),[](const auto& a,const auto& b){return a.work<b.work;});
        const auto root=requests.front().job->root.root_path();
        const auto hidden=requests.front().job->hidden;
        const auto priority=requests.front().work;
        for (auto it=requests.begin();it!=requests.end();) {
            if (it->work!=priority || hidden!=it->job->hidden || root!=it->job->root.root_path()) {
                ++it;
                continue;
            }
            for (auto& row:it->job->rows) row.state=SizeState::Complete;
            batch.push_back(std::move(*it));
            it=requests.erase(it);
        }
        auto sizes=indexed;
        guard.unlock();
        const auto pending=[&](size_t) {
            return std::any_of(batch.begin(),batch.end(),[](const SizeRequest& r) {
                return !r.job->cancelled && !r.job->ready;
            });
        };
        Catalog journal{root};
        const auto close=[](HANDLE handle){CloseHandle(handle);};
        std::unique_ptr<void,decltype(close)> volume(nullptr,close);
        if (cacheWriter && pending(0) && root.root_name().native().size()==2 &&
            GetDriveTypeW(root.c_str())==DRIVE_FIXED) {
            const auto handle=CreateFileW(root.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS,nullptr);
            if (handle!=INVALID_HANDLE_VALUE) volume.reset(handle);
        }
        BY_HANDLE_FILE_INFORMATION info{};
        LONGLONG first;
        if (volume && GetFileInformationByHandle(volume.get(),&info) && beginJournal(volume.get(),journal,&first)) {
            try {
                tree.begin(file,info.dwVolumeSerialNumber,hidden);
                const auto synced=tree.sync(volume.get(),journal,first,pending);
                if (!synced) tree.rollback();
                if (synced) {
                    if (!tree.linkedParents.empty()) {
                        std::lock_guard cacheGuard(lock);
                        for (const auto& parent:tree.linkedParents) {
                            for (auto path=parent;path.has_relative_path();path=path.parent_path()) {
                                auto found=totals.find(path);
                                if (found==totals.end()) continue;
                                found->second.measured=1;
                                linksChanged=true;
                            }
                        }
                    }
                    hasTree=true;
                    if (sizes && (sizes->hidden!=hidden || sizes->serial!=info.dwVolumeSerialNumber ||
                        sizes->journal!=journal.journal || sizes->cursor<first || sizes->cursor>journal.cursor))
                        sizes.reset();
                    if (sizes && sizes->cursor<journal.cursor) {
                        Catalog delta{root};
                        delta.journal=sizes->journal;
                        delta.cursor=sizes->cursor;
                        const auto changed=[&](Bytes parent,Bytes id,LONGLONG,DWORD,DWORD reason) {
                            sizes->nodes.erase(parent);
                            sizes->nodes.erase(id);
                            if (reason&USN_REASON_HARD_LINK_CHANGE) sizes->nodes.clear();
                        };
                        if (!tree.linkedParents.empty() || journal.cursor-delta.cursor>32*1024*1024 ||
                            !readJournal(volume.get(),delta,changed,pending)) sizes->nodes.clear();
                        sizes->cursor=delta.cursor;
                    }
                    process(&tree,volume.get(),info.dwVolumeSerialNumber,sizes.get());
                    tree.commit(journal);
                    maintenance=tree.maintenance;
                }
            } catch (SizeTree::Error) {
                tree.close();
            }
            updateBytes();
        }
        if (pending(0)) process(nullptr,INVALID_HANDLE_VALUE,0,nullptr);
        guard.lock();
        for (auto& request:batch) {
            auto& job=*request.job;
            if (job.interrupted.exchange(false) && !job.cancelled && !job.ready) requests.push_back(std::move(request));
        }
        batch.clear();
    }
}
