#include "ui/window.h"
#include "filesystem/remote.h"

struct RemoteSources {
    struct Version {
        FileIdentity file;
        Bytes size;
        FILETIME modified;
        bool directory;
        std::string tag;

        bool operator==(const Version& other) const {
            return file==other.file && size==other.size && directory==other.directory &&
                   !CompareFileTime(&modified,&other.modified) && tag==other.tag;
        }
    };
    std::map<Path,Version> entries;
    std::map<Path,vector<wstring>> children;

    void remember(const Path& path,const Version& version) {
        const auto [saved,added]=entries.try_emplace(path,version);
        if (!added && saved->second!=version) throw RemoteError{tr(Text::SourceChanged)};
    }
};

namespace {
using FileHandle=std::unique_ptr<void,decltype(&CloseHandle)>;

struct LocalInfo {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    bool exists;
    explicit LocalInfo(const Path& path):exists(GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&data)!=FALSE) {
        if (!exists) {
            const auto error=GetLastError();
            if (error==ERROR_FILE_NOT_FOUND || error==ERROR_PATH_NOT_FOUND) return;
            throw RemoteError{errorText(error)};
        }
        if (data.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) throw RemoteError{tr(Text::RemoteUnsupported)};
    }
    bool directory() const {return data.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY;}
    Bytes size() const {return (Bytes(data.nFileSizeHigh)<<32)|data.nFileSizeLow;}
};

struct RemoteCopy {
    Remote& client;
    Transfer& transfer;
    bool retry;
    RemoteSources sources;
    using Folder=std::map<wstring,RemoteEntry>;
    std::map<Path,Folder> folders;

    Folder& listing(const Path& folder) {
        const auto cached=folders.find(folder);
        if (cached!=folders.end()) return cached->second;
        Folder entries;
        for (auto& entry:client.list(folder)) entries.emplace(lower(entry.name),std::move(entry));
        return folders.emplace(folder,std::move(entries)).first->second;
    }

    const RemoteEntry* find(const Path& path) {
        const auto& entries=listing(path.parent_path());
        const auto name=path.filename().native();
        const auto it=entries.find(lower(name));
        if (it==entries.end()) return nullptr;
        if (it->second.name!=name) throw RemoteError{tr(Text::RemoteCollision)+name};
        return &it->second;
    }

    void remember(const Path& path,DWORD attributes,Bytes size) {
        const auto name=path.filename().native();
        auto& entry=folders.at(path.parent_path())[lower(name)];
        entry.name=name;
        entry.attributes=attributes;
        entry.size=size;
    }

    void ensureFolder(const Path& path) {
        if (!isRemote(path)) {
            const LocalInfo info(path);
            if (info.directory()) return;
            if (!info.exists && CreateDirectoryW(path.c_str(),nullptr)) return;
            throw RemoteError{tr(Text::NameTaken)+path.native()};
        }
        const auto prior=find(path);
        if (prior && prior->directory()) return;
        if (prior) throw RemoteError{tr(Text::NameTaken)+path.native()};
        client.mkdir(path);
        remember(path,FILE_ATTRIBUTE_DIRECTORY,0);
        folders[path]={};
    }

    void copy(const Path& source,const Path& target,const FolderSync::Item* expected) {
        if (!transfer.proceed()) throw RemoteError{tr(Text::Cancelled)};
        transfer.showFile(source.c_str());
        const bool upload=isRemote(target);
        const auto& local=upload?source:target;
        const auto& remote=upload?target:source;
        const LocalInfo info(local);
        FileIdentity localFile;
        if (upload && !expected) {
            if (!identity(local,localFile.volume,localFile.id)) throw RemoteError{tr(Text::SourceChanged)};
            sources.remember(source,{localFile,info.size(),info.data.ftLastWriteTime,info.directory()});
        }
        const auto item=find(remote);
        if ((upload && !info.exists) || (!upload && !item)) throw RemoteError{tr(Text::SourceChanged)};
        const bool folder=upload?info.directory():item->directory();
        const bool exists=upload?item!=nullptr:info.exists;
        const auto size=upload?info.size():item->size;
        const bool replace=expected && expected->replace;
        if (!upload && !expected) sources.remember(source,{{},size,item->modified,folder,item->etag});
        if (expected) {
            if (!folder && !upload && expected->remoteTag!=item->etag) throw RemoteError{tr(Text::SyncChanged)};
            const auto modified=upload?info.data.ftLastWriteTime:item->modified;
            if (folder!=expected->directory || (!folder && (size!=expected->size ||
                CompareFileTime(&modified,&expected->modified)))) throw RemoteError{tr(Text::SyncChanged)};
            if (replace) {
                if (!exists || (upload?item->directory():info.directory())) throw RemoteError{tr(Text::SyncChanged)};
                if (upload && expected->remoteTag!=item->etag) throw RemoteError{tr(Text::SyncChanged)};
                const auto previous=upload?item->modified:info.data.ftLastWriteTime;
                if (expected->oldSize!=(upload?item->size:info.size()) ||
                    CompareFileTime(&previous,&expected->oldModified)) throw RemoteError{tr(Text::SyncChanged)};
            }
        }
        if (folder) {
            ensureFolder(target);
            if (expected) return;
            // Retry the original directory listing, including children after the interrupted file.
            auto saved=sources.children.find(source);
            if (saved==sources.children.end()) {
                vector<wstring> names;
                if (upload) {
                    std::error_code ec;
                    std::filesystem::directory_iterator it(source,ec);
                    for (;!ec && it!=std::filesystem::directory_iterator{};it.increment(ec)) {
                        if (!transfer.proceed()) throw RemoteError{tr(Text::Cancelled)};
                        names.push_back(it->path().filename().native());
                    }
                    if (ec) throw RemoteError{errorText(ec.value())};
                }
                if (!upload) {
                    const auto& children=listing(source);
                    names.reserve(children.size());
                    for (const auto& [key,child]:children) {
                        if (!transfer.proceed()) throw RemoteError{tr(Text::Cancelled)};
                        names.push_back(child.name);
                        sources.remember(source/child.name,{{},child.size,child.modified,child.directory(),child.etag});
                    }
                }
                saved=sources.children.emplace(source,std::move(names)).first;
            }
            for (const auto& name:saved->second) copy(source/name,target/name,nullptr);
            return;
        }
        if (exists && !replace && (!retry || item->directory() || info.directory() || item->size!=info.size()))
            throw RemoteError{tr(Text::NameTaken)+target.native()};
        if (!expected) transfer.total+=size;
        if (upload || (exists && !replace)) {
            const auto input=CreateFileW(local.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                                         FILE_FLAG_SEQUENTIAL_SCAN|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
            if (input==INVALID_HANDLE_VALUE) throw RemoteError{errorText(GetLastError())};
            FileHandle handle(input,CloseHandle);
            if (upload) {
                const auto& file=expected?expected->sourceFile:localFile;
                BY_HANDLE_FILE_INFORMATION opened{};
                if (!GetFileInformationByHandle(input,&opened) ||
                    opened.dwVolumeSerialNumber!=file.volume ||
                    ((Bytes(opened.nFileIndexHigh)<<32)|opened.nFileIndexLow)!=file.id ||
                    ((Bytes(opened.nFileSizeHigh)<<32)|opened.nFileSizeLow)!=size ||
                    CompareFileTime(&opened.ftLastWriteTime,&info.data.ftLastWriteTime))
                    throw RemoteError{tr(expected?Text::SyncChanged:Text::SourceChanged)};
            }
            if (exists && !replace) {
                if (!client.matches(remote,input,size,item->etag)) throw RemoteError{tr(Text::NameTaken)+target.native()};
                transfer.bytes+=size;
                return;
            }
            client.put(remote,input,size,transfer,item);
            remember(remote,FILE_ATTRIBUTE_NORMAL,size);
            return;
        }
        GUID id;
        CoCreateGuid(&id);
        wchar_t uuid[40];
        StringFromGUID2(id,uuid,40);
        const auto pending=local.parent_path()/(wstring(uuid)+L".tmp");
        const auto output=CreateFileW(pending.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
        if (output==INVALID_HANDLE_VALUE) throw RemoteError{errorText(GetLastError())};
        struct Pending {
            Path path;
            ~Pending(){if (!path.empty()) DeleteFileW(path.c_str());}
        } cleanup{pending};
        FileHandle handle(output,CloseHandle);
        client.fetch(remote,output,transfer,*item,expected || retry);
        LARGE_INTEGER received;
        if (!GetFileSizeEx(output,&received) || Bytes(received.QuadPart)!=size) throw RemoteError{errorText(ERROR_HANDLE_EOF)};
        if (item->modified.dwHighDateTime) SetFileTime(output,nullptr,nullptr,&item->modified);
        handle.reset();
        if (!transfer.proceed()) throw RemoteError{tr(Text::Cancelled)};
        if (replace) {
            const LocalInfo current(local);
            FileIdentity actual;
            if (!identity(local,actual.volume,actual.id) || actual!=expected->targetFile ||
                !current.exists || current.size()!=info.size() ||
                CompareFileTime(&info.data.ftLastWriteTime,&current.data.ftLastWriteTime)) throw RemoteError{tr(Text::SyncChanged)};
        }
        if (!MoveFileExW(pending.c_str(),local.c_str(),replace?MOVEFILE_REPLACE_EXISTING:0))
            throw RemoteError{errorText(GetLastError())};
        cleanup.path.clear();
    }

    void run(const Job& job,size_t index,Result& row) {
        const auto& source=row.source;
        if (job.action==Copy) {
            const auto relative=job.sync?source.lexically_relative(job.sync->root):source.filename();
            auto parent=job.target;
            for (const auto& part:relative.parent_path()) {
                parent/=part;
                ensureFolder(parent);
            }
            copy(source,job.target/relative,job.sync?&job.sync->items[index]:nullptr);
            row.actual=job.target/relative;
            return;
        }
        if (job.action==PermanentDelete || job.action==Rename) {
            const auto prior=find(source);
            if (!prior) throw RemoteError{tr(Text::SourceChanged)};
            if (job.action==PermanentDelete) {
                client.erase(source,prior->directory());
                folders.erase(source.parent_path());
                return;
            }
            if (find(job.target)) throw RemoteError{tr(Text::NameTaken)+job.target.native()};
            client.rename(source,job.target,prior->directory(),prior->etag);
            row.actual=job.target;
            return;
        }
        if (find(source)) throw RemoteError{tr(Text::NameTaken)+source.native()};
        if (job.action==NewFolder) client.mkdir(source);
        if (job.action==NewFile) client.put(source,nullptr,0,transfer);
        row.actual=source;
    }
};
}

void remoteTransfer(const Job& job,Transfer& transfer) {
    transfer.work=unsigned(job.sources.size());
    if (job.sync) transfer.total=job.sync->bytes;
    for (const auto& path:job.sources) transfer.results.emplace_back(Text::Cancelled,path);
    try {
        Remote client(isRemote(job.target)?job.target:job.sources.front(),[&]{return transfer.proceed();});
        if (job.remoteRevision && client.revision()!=job.remoteRevision) throw RemoteError{tr(Text::RemoteChanged)};
        RemoteCopy copy{client,transfer,!job.remoteRetries.empty()};
        for (size_t i=0;i<job.sources.size() && transfer.proceed();++i) {
            auto& row=transfer.results[i];
            if (copy.retry) copy.sources=std::move(*job.remoteRetries[i]);
            try {
                copy.run(job,i,row);
                row.state=Text::Completed;
                copy.sources={};
            } catch (const RemoteError& error) {
                row.detail=error.message;
                if (transfer.cancelled) break;
                row.state=Text::Failed;
                if (!copy.sources.entries.empty())
                    row.remoteSources=std::make_shared<RemoteSources>(std::move(copy.sources));
            }
            ++transfer.done;
            ++transfer.completedWork;
        }
    } catch (const RemoteError& error) {
        for (auto& row:transfer.results) {
            row.state=Text::Failed;
            row.detail=error.message;
        }
    }
}
