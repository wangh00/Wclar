#include "space_cache.h"
#include <winioctl.h>

namespace {
constexpr size_t budget=2*1024*1024;
constexpr DWORD version=0x32535057;

DWORD checksum(const vector<BYTE>& bytes) {
    DWORD value=2166136261u;
    for (size_t i=sizeof(DWORD);i<bytes.size();++i) value=(value^bytes[i])*16777619u;
    return value;
}

struct Input {
    const vector<BYTE>& bytes;
    size_t offset=0;
    struct Invalid {};
    template<class T> T get() {
        if (sizeof(T)>bytes.size()-offset) throw Invalid{};
        T value;
        memcpy(&value,bytes.data()+offset,sizeof(T));
        offset+=sizeof(T);
        return value;
    }
    Path path() {
        const auto n=get<unsigned>();
        if (!n || n>32767 || n>(bytes.size()-offset)/sizeof(wchar_t)) throw Invalid{};
        wstring value(n,0);
        memcpy(value.data(),bytes.data()+offset,n*sizeof(wchar_t));
        offset+=n*sizeof(wchar_t);
        if (value.find(L'\0')!=wstring::npos) throw Invalid{};
        return value;
    }
};
}

SpaceCache::SpaceCache(Analysis& scan,Bytes rules):job(scan),journal{scan.root.root_path()},stamp(rules) {
    watch.filter|=FILE_NOTIFY_CHANGE_SECURITY;
    watch.open(job.root);
    if (!identity(job.root,serial,rootId)) return;
    volume=CreateFileW(journal.root.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
        nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS,nullptr);
    if (volume!=INVALID_HANDLE_VALUE) beginJournal(volume,journal);
    valid=true;
    if (job.profile->force) return;
    try {
        load();
    } catch (Input::Invalid) {
        branches.clear();
    }
}

SpaceCache::~SpaceCache() {
    if (volume!=INVALID_HANDLE_VALUE) CloseHandle(volume);
}

void SpaceCache::load() {
    const auto file=CreateFileW(job.profile->file.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_DELETE,
                                nullptr,OPEN_EXISTING,FILE_FLAG_SEQUENTIAL_SCAN,nullptr);
    if (file==INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER size{};
    GetFileSizeEx(file,&size);
    vector<BYTE> bytes;
    if (size.QuadPart>0 && size.QuadPart<=budget) bytes.resize(size_t(size.QuadPart));
    DWORD read=0;
    const bool ok=!bytes.empty() && ReadFile(file,bytes.data(),DWORD(bytes.size()),&read,nullptr);
    CloseHandle(file);
    if (!ok || read!=bytes.size()) return;
    Input in{bytes};
    if (in.get<DWORD>()!=checksum(bytes) || in.get<DWORD>()!=version || in.get<DWORD>()!=serial ||
        in.get<Bytes>()!=rootId || in.get<unsigned>()!=job.hidden || in.path()!=job.root) return;
    const auto rules=in.get<Bytes>();
    Catalog saved{journal.root};
    saved.journal=in.get<Bytes>();
    saved.cursor=in.get<LONGLONG>();
    auto preview=std::make_shared<Analysis>();
    const auto count=in.get<unsigned>();
    if (count>4096) return;
    for (unsigned i=0;i<count;++i) {
        const auto name=in.path();
        if (name!=name.filename() || name==L"." || name==L".." || name.native().find(L':')!=wstring::npos) return;
        const auto length=in.get<Bytes>();
        preview->rows.push_back({job.root/name,{},length,0,in.get<DWORD>()});
        preview->total+=length;
    }
    {
        std::lock_guard guard(job.batchLock);
        streaming=false;
        job.profile->preview=std::make_shared<Analysis>();
        job.profile->preview->provisional=true;
        job.profile->preview->rows=preview->rows;
        job.profile->preview->total=preview->total;
    }
    job.notifySpace();
    if (!indexed() || saved.journal!=journal.journal || rules!=stamp || saved.cursor<0 ||
        saved.cursor>journal.cursor || journal.cursor-saved.cursor>32*1024*1024) return;
    std::unordered_set<Bytes> touched;
    const auto record=[&](Bytes parent,Bytes id,LONGLONG,DWORD,DWORD) {
        touched.insert(parent);
        touched.insert(id);
    };
    if (!readJournal(volume,saved,record,[&](size_t){return !job.cancelled && touched.size()<131072;})) return;
    FILETIME clock;
    GetSystemTimeAsFileTime(&clock);
    const Bytes now=(Bytes(clock.dwHighDateTime)<<32)|clock.dwLowDateTime;
    while (in.offset<bytes.size() && !job.cancelled) {
        const auto index=in.get<unsigned>();
        if (index>=count || !preview->rows[index].directory()) throw Input::Invalid{};
        const auto& row=preview->rows[index];
        auto& branch=branches[row.path];
        branch.expires=in.get<Bytes>();
        const auto dirs=in.get<unsigned>();
        if (!dirs || dirs>budget/sizeof(Bytes)) throw Input::Invalid{};
        bool dirty=now>=branch.expires;
        for (unsigned i=0;i<dirs;++i) {
            const auto id=in.get<Bytes>();
            branch.directories.push_back(id);
            if (touched.contains(id)) dirty=true;
        }
        const auto relativePath=[&] {
            const auto relative=in.path();
            if (relative.has_root_path() || relative.native().find(L':')!=wstring::npos ||
                relative.lexically_normal()!=relative || *relative.begin()==L"..") throw Input::Invalid{};
            return row.path/relative;
        };
        branch.skipped=branch.links=in.get<unsigned>();
        if (branch.links>SkipDetails::limit) throw Input::Invalid{};
        for (size_t i=0;i<branch.links;++i) {
            const auto path=relativePath();
            branch.details.items.push_back(std::make_shared<SkippedPath>(path,0,in.get<DWORD>()));
        }
        RankedFiles files;
        const auto group=[&](SpaceGroup& g,size_t limit) {
            g.bytes=in.get<Bytes>();
            g.count=in.get<size_t>();
            const auto ranked=in.get<unsigned>();
            if (ranked!=std::min(limit,g.count)) throw Input::Invalid{};
            for (unsigned i=0;i<ranked;++i) {
                const auto key=in.get<unsigned>();
                if (key>files.size()) throw Input::Invalid{};
                if (key==files.size()) {
                    const auto path=relativePath();
                    const auto length=in.get<Bytes>();
                    files.push_back(std::make_shared<SpaceFile>(path,length,in.get<FILETIME>()));
                }
                g.add(files[key],limit);
            }
        };
        group(branch.stats.all,SpaceStats::topLimit);
        for (auto& g:branch.stats.groups) group(g,SpaceStats::groupLimit);
        DWORD disk;
        Bytes id;
        if (dirty || branch.stats.all.bytes!=row.size || !identity(row.path,disk,id) ||
            disk!=serial || id!=branch.directories.front()) branches.erase(row.path);
    }
    retained=bytes.size();
}

void SpaceCache::keep(const Path& path,ProfileBranch branch) {
    size_t bytes=sizeof(branch)+branch.directories.size()*sizeof(Bytes);
    for (const auto& item:branch.details.items) bytes+=sizeof(SkippedPath)+item->path.native().size()*sizeof(wchar_t);
    const auto add=[&](const SpaceGroup& g) {
        for (const auto& f:g.ranked) bytes+=sizeof(SpaceFile)+f->path.native().size()*sizeof(wchar_t);
    };
    add(branch.stats.all);
    for (const auto& g:branch.stats.groups) add(g);
    std::lock_guard guard(lock);
    if (retained+bytes>budget*4) return;
    retained+=bytes;
    branches.emplace(path,std::move(branch));
}

void SpaceCache::resume() {
    FILETIME clock;
    GetSystemTimeAsFileTime(&clock);
    const Bytes now=(Bytes(clock.dwHighDateTime)<<32)|clock.dwLowDateTime;
    std::erase_if(branches,[&](const auto& item) {
        const auto& branch=item.second;
        return !watch.active || branch.skipped!=branch.links || branch.expires<=now;
    });
}

bool SpaceCache::changed() {
    ChangedPaths paths;
    // 一次完成只包含首批通知，后续写入可能仍排在目录句柄的队列里。
    unsigned batches=0;
    while (watch.active && WaitForSingleObject(watch.operation.hEvent,1)==WAIT_OBJECT_0) {
        if (watch.collect(job.root,{},paths) && ++batches<16 && paths.size()<4096 && !job.cancelled) continue;
        branches.clear();
        retained=0;
        return true;
    }
    bool dirty=false;
    for (const auto& path:paths) {
        if (!(job.hidden&HiddenFiles) && (path==job.profile->file.native() || path==job.profile->file.native()+L".tmp")) continue;
        const auto relative=Path(path).lexically_relative(job.root);
        const auto folder=job.root/(*relative.begin());
        const auto flags=GetFileAttributesW(folder.c_str());
        if (flags!=INVALID_FILE_ATTRIBUTES && (visibilityOf(flags)&~job.hidden)) continue;
        dirty=true;
        std::erase_if(branches,[&](const auto& item){return !_wcsicmp(item.first.c_str(),folder.c_str());});
    }
    return dirty;
}

void SpaceCache::save(const SpaceBatch& batch) {
    if (!valid || !cacheWriter || batch.added.size()>4096) return;
    vector<BYTE> bytes;
    const auto put=[&](auto value) {
        const auto p=reinterpret_cast<const BYTE*>(&value);
        bytes.insert(bytes.end(),p,p+sizeof(value));
    };
    const auto path=[&](const Path& name) {
        put(unsigned(name.native().size()));
        const auto p=reinterpret_cast<const BYTE*>(name.c_str());
        bytes.insert(bytes.end(),p,p+name.native().size()*sizeof(wchar_t));
    };
    put(DWORD{});
    put(version);
    put(serial);
    put(rootId);
    put(job.hidden);
    path(job.root);
    put(stamp);
    put(journal.journal);
    put(journal.cursor);
    put(unsigned(batch.added.size()));
    vector<unsigned> order;
    for (unsigned i=0;i<batch.added.size();++i) {
        const auto& row=batch.added[i];
        path(row.path.filename());
        put(row.size);
        put(row.attributes);
        if (bytes.size()>budget) return;
        if (indexed() && branches.contains(row.path)) order.push_back(i);
    }
    std::sort(order.begin(),order.end(),[&](unsigned a,unsigned b) {
        return branches.at(batch.added[a].path).directories.size()>branches.at(batch.added[b].path).directories.size();
    });
    for (const auto index:order) {
        const auto& root=batch.added[index].path;
        const auto& branch=branches.at(root);
        if (branch.directories.empty() || !branch.expires || branch.skipped!=branch.links ||
            branch.details.items.size()!=branch.links) continue;
        const auto before=bytes.size();
        put(index);
        put(branch.expires);
        put(unsigned(branch.directories.size()));
        for (auto id:branch.directories) put(id);
        put(unsigned(branch.links));
        for (const auto& item:branch.details.items) {
            if (bytes.size()>budget) break;
            path(item->path.lexically_relative(root));
            put(item->tag);
        }
        std::unordered_map<const SpaceFile*,unsigned> files;
        const auto group=[&](const SpaceGroup& g) {
            put(g.bytes);
            put(g.count);
            put(unsigned(g.ranked.size()));
            for (const auto& f:g.ranked) {
                if (bytes.size()>budget) return;
                const auto [it,added]=files.emplace(f.get(),unsigned(files.size()));
                put(it->second);
                if (!added) continue;
                path(f->path.lexically_relative(root));
                put(f->size);
                put(f->modified);
            }
        };
        group(branch.stats.all);
        for (const auto& g:branch.stats.groups) group(g);
        if (bytes.size()>budget) bytes.resize(before);
    }
    const auto hash=checksum(bytes);
    memcpy(bytes.data(),&hash,sizeof(hash));
    const auto& target=job.profile->file;
    const auto temp=target.native()+L".tmp";
    const auto file=CreateFileW(temp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_HIDDEN,nullptr);
    if (file==INVALID_HANDLE_VALUE) return;
    DWORD written=0;
    const bool ok=WriteFile(file,bytes.data(),DWORD(bytes.size()),&written,nullptr) && written==bytes.size();
    CloseHandle(file);
    if (ok && !job.cancelled && MoveFileExW(temp.c_str(),target.c_str(),MOVEFILE_REPLACE_EXISTING)) return;
    DeleteFileW(temp.c_str());
}
