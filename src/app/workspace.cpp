#include "ui/glass.h"
#include "filesystem/watch.h"
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <fstream>
#include <sstream>
#include "ids.h"

using namespace winrt::Windows::Data::Json;

namespace {
void readView(const JsonObject& obj,FolderView& view) {
    view.sort=std::clamp(int(obj.GetNamedNumber(L"sort")),0,columnCount-1);
    view.descending=obj.GetNamedBoolean(L"descending");
    view.grid=std::clamp(int(obj.GetNamedNumber(L"grid",0)),0,7);
    const int previous=obj.GetNamedBoolean(L"groupDates",view.group==2)?2:0;
    view.group=std::clamp(int(obj.GetNamedNumber(L"group",previous)),0,5);
    for (const auto& key:obj.GetNamedArray(L"collapsed",JsonArray()))
        view.collapsed.emplace(key.GetString().c_str());
    view.columns=std::clamp(int(obj.GetNamedNumber(L"columns",7)),0,2*pathColumnBit-1);
    const auto positions=obj.GetNamedArray(L"positions",nullptr);
    if (positions && positions.Size()<=view.positions.size()) {
        auto order=view.positions;
        for (unsigned i=0;i<positions.Size();++i) order[i]=int(positions.GetNumberAt(i));
        if (std::ranges::is_permutation(order,view.positions)) view.positions=order;
    }
    const auto widths=obj.GetNamedArray(L"widths",nullptr);
    if (widths && widths.Size()<=view.widths.size())
        for (unsigned i=0;i<widths.Size();++i)
            view.widths[i]=std::clamp(int(widths.GetNumberAt(i)),0,4096);
}

JsonObject writeView(const FolderView& view) {
    JsonObject value;
    value.SetNamedValue(L"grid",JsonValue::CreateNumberValue(view.grid));
    value.SetNamedValue(L"columns",JsonValue::CreateNumberValue(view.columns));
    value.SetNamedValue(L"group",JsonValue::CreateNumberValue(view.group));
    if (!view.collapsed.empty()) {
        JsonArray collapsed;
        for (const auto& key:view.collapsed) collapsed.Append(JsonValue::CreateStringValue(key));
        value.SetNamedValue(L"collapsed",collapsed);
    }
    if (!std::ranges::is_sorted(view.positions)) {
        JsonArray positions;
        for (int column:view.positions) positions.Append(JsonValue::CreateNumberValue(column));
        value.SetNamedValue(L"positions",positions);
    }
    if (std::ranges::any_of(view.widths,[](int n){return n>0;})) {
        JsonArray widths;
        for (int width:view.widths) widths.Append(JsonValue::CreateNumberValue(width));
        value.SetNamedValue(L"widths",widths);
    }
    value.SetNamedValue(L"sort",JsonValue::CreateNumberValue(view.sort));
    value.SetNamedValue(L"descending",JsonValue::CreateBooleanValue(view.descending));
    return value;
}

Tab readTab(const JsonObject& t) {
    Tab saved(t.GetNamedString(L"path").c_str());
    saved.pinned=t.GetNamedBoolean(L"pinned",false);
    saved.filter=t.GetNamedString(L"filter").c_str();
    readView(t,saved);
    saved.fast=t.HasKey(L"expression");
    if (saved.fast) {
        saved.expression=t.GetNamedString(L"expression").c_str();
        const int scope=int(t.GetNamedNumber(L"scope"));
        if (scope==1 || (scope>='A' && scope<='Z')) saved.scope=scope;
    }
    saved.recursive=t.HasKey(L"query");
    if (saved.recursive) {
        const auto query=t.GetNamedArray(L"query");
        saved.query={query.GetStringAt(0).c_str(),query.GetStringAt(1).c_str(),
            Bytes(query.GetNumberAt(2)),Bytes(query.GetNumberAt(3)),unsigned(query.GetNumberAt(4))};
        saved.query.flat=t.GetNamedBoolean(L"flat",false);
        saved.query.content=t.GetNamedString(L"content",L"").c_str();
    }
    if (saved.searching()) {
        const auto limit=t.GetNamedNumber(L"resultLimit",searchPage);
        if (limit>=searchPage && limit<=INT_MAX) saved.resultLimit=size_t(limit);
    }
    for (const auto& value:t.GetNamedArray(L"filters",JsonArray())) {
        const auto filter=value.GetArray();
        const int column=int(filter.GetNumberAt(0)),option=int(filter.GetNumberAt(1));
        constexpr int lastOption[]{5,6,INT_MAX,9,3,6,11,8,8,8,5,5,5,5,5,10,5,9,12};
        if (column<0 || column>=columnCount || option<3 || option>lastOption[column]) continue;
        saved.filters[column]={option,filter.GetStringAt(2).c_str()};
    }
    saved.top=t.GetNamedString(L"top",L"").c_str();
    for (const auto& path:t.GetNamedArray(L"selection",JsonArray()))
        saved.selection.emplace(path.GetString().c_str());
    const DWORD serial=DWORD(t.GetNamedNumber(L"volume",0));
    if (serial) saved.offline=std::make_shared<OfflineDrive>(Path(t.GetNamedString(L"root").c_str()),serial);
    saved.viewLoaded=true;
    return saved;
}

JsonObject writeTab(const Tab& tab) {
    auto t=writeView(tab);
    if (tab.pinned) t.SetNamedValue(L"pinned",JsonValue::CreateBooleanValue(true));
    t.SetNamedValue(L"path",JsonValue::CreateStringValue(tab.path.c_str()));
    t.SetNamedValue(L"filter",JsonValue::CreateStringValue(tab.filter));
    if (tab.fast) {
        t.SetNamedValue(L"expression",JsonValue::CreateStringValue(tab.expression));
        t.SetNamedValue(L"scope",JsonValue::CreateNumberValue(tab.scope));
    }
    if (tab.recursive) {
        if (tab.query.flat) t.SetNamedValue(L"flat",JsonValue::CreateBooleanValue(true));
        JsonArray query;
        query.Append(JsonValue::CreateStringValue(tab.query.name));
        query.Append(JsonValue::CreateStringValue(tab.query.extensions));
        query.Append(JsonValue::CreateNumberValue(double(tab.query.minimum)));
        query.Append(JsonValue::CreateNumberValue(double(tab.query.maximum)));
        query.Append(JsonValue::CreateNumberValue(tab.query.days));
        t.SetNamedValue(L"query",query);
        if (!tab.query.content.empty()) t.SetNamedValue(L"content",JsonValue::CreateStringValue(tab.query.content));
    }
    if (tab.searching() && tab.resultLimit>searchPage)
        t.SetNamedValue(L"resultLimit",JsonValue::CreateNumberValue(double(tab.resultLimit)));
    if (!tab.filters.empty()) {
        JsonArray filters;
        for (const auto& [column,rule]:tab.filters) {
            JsonArray filter;
            filter.Append(JsonValue::CreateNumberValue(column));
            filter.Append(JsonValue::CreateNumberValue(rule.option));
            filter.Append(JsonValue::CreateStringValue(rule.value));
            filters.Append(filter);
        }
        t.SetNamedValue(L"filters",filters);
    }
    if (!tab.top.empty()) t.SetNamedValue(L"top",JsonValue::CreateStringValue(tab.top.c_str()));
    if (!tab.selection.empty() && tab.selection.size()<=256) {
        JsonArray selection;
        for (const auto& path:tab.selection) selection.Append(JsonValue::CreateStringValue(path));
        t.SetNamedValue(L"selection",selection);
    }
    if (tab.offline) {
        t.SetNamedValue(L"volume",JsonValue::CreateNumberValue(tab.offline->serial));
        t.SetNamedValue(L"root",JsonValue::CreateStringValue(tab.offline->root.c_str()));
    }
    return t;
}

Workspace readSpace(const JsonObject& object) {
    Workspace space;
    space.computer=object.GetNamedBoolean(L"computer",false);
    space.active=object.GetNamedNumber(L"active",0)==1?1:0;
    space.name=object.GetNamedString(L"name").c_str();
    space.dual=object.GetNamedBoolean(L"dual");
    space.split=std::clamp(int(object.GetNamedNumber(L"split")),35,65);
    for (int i=0;i<2;++i) {
        for (auto record:object.GetNamedArray(i?L"right":L"left"))
            space.tabs[i].push_back(readTab(record.GetObject()));
        if (space.tabs[i].empty()) throw winrt::hresult_invalid_argument();
        space.index[i]=std::clamp(int(object.GetNamedNumber(i?L"rightIndex":L"leftIndex")),0,int(space.tabs[i].size())-1);
    }
    return space;
}

JsonObject writeSpace(const Workspace& space) {
    JsonObject object;
    object.SetNamedValue(L"computer",JsonValue::CreateBooleanValue(space.computer));
    object.SetNamedValue(L"active",JsonValue::CreateNumberValue(space.active));
    object.SetNamedValue(L"name",JsonValue::CreateStringValue(space.name));
    object.SetNamedValue(L"dual",JsonValue::CreateBooleanValue(space.dual));
    object.SetNamedValue(L"split",JsonValue::CreateNumberValue(space.split));
    for (int i=0;i<2;++i) {
        JsonArray tabs;
        for (const auto& tab:space.tabs[i]) tabs.Append(writeTab(tab));
        object.SetNamedValue(i?L"right":L"left",tabs);
        object.SetNamedValue(i?L"rightIndex":L"leftIndex",JsonValue::CreateNumberValue(space.index[i]));
    }
    return object;
}

TagMap readTags(const JsonObject& config) {
    TagMap tags;
    if (config.HasKey(L"tags")) {
        for (const auto& item:config.GetNamedObject(L"tags")) {
            const int mask=int(item.Value().GetNumber());
            if (mask>0 && mask<(1<<allTags)) tags[item.Key().c_str()].push_back({unsigned(mask)});
        }
    }
    if (config.HasKey(L"tagFiles")) {
        for (const auto& item:config.GetNamedArray(L"tagFiles")) {
            const auto fields=item.GetArray();
            const auto code=fields.GetStringAt(3);
            wchar_t* end{};
            const auto id=wcstoull(code.c_str(),&end,10);
            const int mask=int(fields.GetNumberAt(1));
            const auto serial=DWORD(fields.GetNumberAt(2));
            if (*end || !serial || mask<=0 || mask>=(1<<allTags)) continue;
            tags[fields.GetStringAt(0).c_str()].push_back({unsigned(mask),serial,id,fields.GetBooleanAt(4)});
        }
    }
    return tags;
}

void mergeTags(JsonObject& config,const TagMap& before,const TagMap& changed) {
    auto latest=readTags(config);
    // Merge changed color bits without undoing concurrent edits to the same file.
    for (const auto& [path,records]:before) {
        auto& current=latest[path];
        for (const auto& old:records) {
            const auto found=std::ranges::find_if(current,[&](const FileTag& tag) {
                return tag.serial==old.serial && tag.id==old.id;
            });
            if (found==current.end()) continue;
            const auto updated=changed.find(path);
            unsigned keep=0;
            if (updated!=changed.end()) {
                for (const auto& tag:updated->second)
                    if (tag.serial==old.serial && tag.id==old.id) keep=tag.mask;
            }
            found->mask&=~(old.mask&~keep);
            if (!found->mask) current.erase(found);
        }
        if (current.empty()) latest.erase(path);
    }
    for (const auto& [path,records]:changed) {
        auto& current=latest[path];
        const auto prior=before.find(path);
        for (auto record:records) {
            if (prior!=before.end()) {
                for (const auto& old:prior->second)
                    if (old.serial==record.serial && old.id==record.id) record.mask&=~old.mask;
            }
            const auto existing=std::ranges::find(current,record.serial,&FileTag::serial);
            if (existing==current.end()) {
                if (record.mask) current.push_back(record);
                continue;
            }
            if (record.id!=existing->id) continue;
            existing->mask|=record.mask;
            existing->replaced=record.replaced;
        }
    }
    JsonObject colors;
    JsonArray files;
    for (const auto& [path,records]:latest) {
        for (const auto& record:records) {
            if (!record.serial) {
                colors.SetNamedValue(path.c_str(),JsonValue::CreateNumberValue(record.mask));
                continue;
            }
            JsonArray fields;
            fields.Append(JsonValue::CreateStringValue(path.c_str()));
            fields.Append(JsonValue::CreateNumberValue(record.mask));
            fields.Append(JsonValue::CreateNumberValue(record.serial));
            fields.Append(JsonValue::CreateStringValue(to_wstring(record.id)));
            fields.Append(JsonValue::CreateBooleanValue(record.replaced));
            files.Append(fields);
        }
    }
    config.SetNamedValue(L"tags",colors);
    config.SetNamedValue(L"tagFiles",files);
}

vector<Path> readPins(const JsonObject& config,const Path& home) {
    vector<Path> pins;
    const bool implicitHome=!config.GetNamedBoolean(L"customQuickAccess",false);
    if (implicitHome) pins.push_back(home);
    for (auto pin:config.GetNamedArray(L"pins")) {
        const auto path=pin.GetString();
        if (implicitHome && !_wcsicmp(path.c_str(),home.c_str())) continue;
        pins.emplace_back(path.c_str());
    }
    return pins;
}

PinIDs readPinIDs(const JsonObject& config) {
    PinIDs ids;
    for (const auto item:config.GetNamedArray(L"pinFiles",JsonArray())) {
        const auto fields=item.GetArray();
        const auto serial=DWORD(fields.GetNumberAt(1));
        const auto id=wcstoull(fields.GetStringAt(2).c_str(),nullptr,10);
        if (serial) ids.emplace(fields.GetStringAt(0).c_str(),FileTag{0,serial,id,fields.GetBooleanAt(3)});
    }
    return ids;
}

void readLists(const JsonObject& config,Window& window) {
    auto pins=readPins(config,window.places.front().path);
    vector<Workspace> spaces;
    for (auto item:config.GetNamedArray(L"workspaces")) {
        const auto object=item.GetObject();
        spaces.push_back(readSpace(object));
    }
    const auto previous=std::move(window.views);
    window.views.clear();
    if (config.HasKey(L"views")) {
        for (const auto& pair:config.GetNamedObject(L"views"))
            readView(pair.Value().GetObject(),window.views[Path(pair.Key().c_str())]);
    }
    for (const auto& [path,view]:window.pendingViews) window.views[path]=view;
    window.applyViews(previous);
    window.addresses.clear();
    for (const auto& entry:config.GetNamedArray(L"addresses",JsonArray())) {
        if (window.addresses.size()==16) break;
        window.addresses.emplace_back(entry.GetString().c_str());
    }
    window.pins=std::move(pins);
    window.savedPins=window.pins;
    window.pinIDs=readPinIDs(config);
    window.spaces=std::move(spaces);
    window.searches.clear();
    for (const auto& item:config.GetNamedArray(L"searches",JsonArray())) {
        const auto saved=item.GetObject();
        window.searches.emplace_back(saved.GetNamedString(L"name").c_str(),readTab(saved));
    }
    auto tags=readTags(config);
    if (window.tags!=tags) {
        window.tags=std::move(tags);
        if (!window.panes[0].tabs.empty()) window.refreshTagSearch();
        if (window.tool==Tool::Tags) window.beginReport(window.tab().path);
    }
}

JsonObject readConfig(const Path& file) {
    winrt::file_handle input(CreateFileW(file.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_DELETE,
                                        nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));
    if (!input && GetLastError()==ERROR_FILE_NOT_FOUND) return nullptr;
    if (!input) winrt::throw_last_error();
    LARGE_INTEGER size;
    if (!GetFileSizeEx(input.get(),&size)) winrt::throw_last_error();
    if (size.HighPart) throw winrt::hresult_error(E_FAIL);
    std::string bytes(size.LowPart,'\0');
    DWORD count;
    if (!ReadFile(input.get(),bytes.data(),size.LowPart,&count,nullptr)) winrt::throw_last_error();
    bytes.resize(count);
    return JsonObject::Parse(winrt::to_hstring(bytes));
}

void mergeItem(JsonObject& latest,const JsonArray& source,std::wstring_view key,const wstring& name) {
    const auto target=latest.GetNamedArray(key);
    const auto matches=[&](const auto& item) {
        return item.GetObject().GetNamedString(L"name")==name;
    };
    const auto updated=std::find_if(source.begin(),source.end(),matches);
    for (uint32_t i=0;i<target.Size();++i) {
        if (!matches(target.GetAt(i))) continue;
        if (updated==source.end()) return target.RemoveAt(i);
        return target.SetAt(i,*updated);
    }
    if (updated!=source.end()) target.Append(*updated);
}

using SettingsEdit=std::function<void(JsonObject&)>;

struct SettingsBatch {
    HWND source{};
    vector<SettingsEdit> edits;
    std::map<Path,FolderView,PathOrder> views;

    bool commit(const Path& data) {
        winrt::handle mutex(CreateMutexW(nullptr,FALSE,L"Local\\Wclar.Settings"));
        const auto wait=WaitForSingleObject(mutex.get(),2000);
        if (wait!=WAIT_OBJECT_0 && wait!=WAIT_ABANDONED) return false;
        const auto unlock=[](HANDLE handle){ReleaseMutex(handle);};
        const std::unique_ptr<void,decltype(unlock)> owner(mutex.get(),unlock);
        const auto file=data/L"settings.json";
        try {
            auto config=readConfig(file);
            if (!config) {
                CreateDirectoryW(data.c_str(),nullptr);
                config=JsonObject::Parse(LR"({"hidden":false,"extensions":true,"compact":false,"pins":[],"workspaces":[]})");
            }
            for (const auto& edit:edits) edit(config);
            if (config.HasKey(L"indexLimitMiB")) config.Remove(L"indexLimitMiB");
            if (!views.empty()) {
                auto folders=config.GetNamedObject(L"views",JsonObject());
                for (const auto& [path,view]:views) folders.SetNamedValue(path.c_str(),writeView(view));
                config.SetNamedValue(L"views",folders);
            }
            const auto tmp=data/L"settings.tmp";
            std::ofstream output(tmp,std::ios::binary);
            output<<winrt::to_string(config.Stringify());
            output.close();
            if (output && MoveFileExW(tmp.c_str(),file.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
                return true;
            DeleteFileW(tmp.c_str());
            return false;
        } catch (const winrt::hresult_error&) {
            return false;
        }
    }
};

struct SettingsWriter {
    std::mutex lock;
    SettingsBatch pending;
    std::atomic_bool active=false,failed=false;
    std::jthread worker;

    void enqueue(HWND window,SettingsEdit edit,std::map<Path,FolderView,PathOrder> views) {
        std::lock_guard guard(lock);
        pending.source=window;
        if (edit) pending.edits.push_back(std::move(edit));
        for (auto& [path,view]:views) pending.views.insert_or_assign(path,std::move(view));
        if (active.exchange(true)) return;
        worker=std::jthread([this,data=Window::data] {
            winrt::init_apartment();
            for (;;) {
                Sleep(50);
                SettingsBatch batch;
                {
                    std::lock_guard guard(lock);
                    batch=std::exchange(pending,{});
                }
                const bool saved=batch.commit(data);
                std::unique_lock guard(lock);
                if (!saved) {
                    // Replay older edits first. More recent folder views take precedence.
                    pending.edits.insert(pending.edits.begin(),std::make_move_iterator(batch.edits.begin()),
                                         std::make_move_iterator(batch.edits.end()));
                    pending.views.merge(batch.views);
                    if (pending.source) continue;
                    pending.source=batch.source;
                    active=false;
                    failed=true;
                    PostMessageW(batch.source,SettingsFailed,0,0);
                    break;
                }
                failed=false;
                if (pending.source) continue;
                active=false;
                guard.unlock();
                notifySettings(HWND_BROADCAST);
                break;
            }
            winrt::uninit_apartment();
        });
    }
};
SettingsWriter settingsWriter;
}

bool Window::initializeData(const Path& profile) {
    namespace fs=std::filesystem;
    data=profile/L".wclar";
    if (GetFileAttributesW(data.c_str())!=INVALID_FILE_ATTRIBUTES) return true;

    const auto local=[](const Path& path) {
        const auto flags=GetFileAttributesW(path.c_str());
        return flags!=INVALID_FILE_ATTRIBUTES && !(flags&FILE_ATTRIBUTE_REPARSE_POINT);
    };
    wchar_t exe[32768];
    GetModuleFileNameW(nullptr,exe,ARRAYSIZE(exe));
    const auto previous=profile/L".panescout";
    const bool fromProfile=local(previous);
    const auto legacy=fromProfile?previous:Path(exe).parent_path()/L"Data";
    if (!local(legacy)) {
        if (CreateDirectoryW(data.c_str(),nullptr)) return true;
        showError(nullptr,tr(Text::SettingsWrite)+data.wstring());
        return false;
    }

    // Publish the new profile only after its user data is complete.
    const auto staging=profile/(L".wclar.import-"+to_wstring(GetCurrentProcessId()));
    if (!CreateDirectoryW(staging.c_str(),nullptr)) {
        showError(nullptr,tr(Text::SettingsWrite)+staging.wstring());
        return false;
    }
    const auto copy=[&](const Path& relative) {
        const auto target=staging/relative;
        fs::create_directories(target.parent_path());
        fs::copy_file(legacy/relative,target);
    };
    try {
        const auto settings=legacy/L"settings.json";
        if (local(settings)) {
            const auto config=readConfig(settings);
            if (config && config.HasKey(L"pins") && config.HasKey(L"workspaces"))
                copy(L"settings.json");
        }
        if (fromProfile && local(legacy/L"windows.json")) copy(L"windows.json");
        if (fromProfile && local(legacy/L"Updates")) {
            if (local(legacy/L"Updates/options.json")) copy(L"Updates/options.json");
            if (local(legacy/L"Updates/update.json")) copy(L"Updates/update.json");
            if (resume && local(legacy/L"Updates/session.json")) copy(L"Updates/session.json");
        }
        for (const Path dir:{L"Recovery",L"Index"}) {
            if (!local(legacy/dir)) continue;
            for (const auto& entry:fs::directory_iterator(legacy/dir)) {
                const auto& path=entry.path();
                const auto name=path.stem().wstring();
                if (dir==L"Index" && (path.extension()!=L".mfi" || name.empty() ||
                    name.find_first_not_of(L"0123456789")!=wstring::npos)) continue;
                GUID guid;
                if (dir==L"Recovery" && (path.extension()!=L".tsv" || FAILED(IIDFromString(name.c_str(),&guid)))) continue;
                if (!local(path) || !entry.is_regular_file()) continue;
                if (dir==L"Index" && fromProfile) {
                    // Index snapshots are replaced atomically. Reuse the bytes without copying a whole drive index.
                    fs::create_directories(staging/dir);
                    CreateHardLinkW((staging/dir/path.filename()).c_str(),path.c_str(),nullptr);
                    continue;
                }
                copy(dir/path.filename());
            }
        }
        fs::rename(staging,data);
        const auto sizes=legacy/L"FolderSize";
        if (fromProfile && local(sizes) && local(sizes/L"tree.db") &&
            !local(sizes/L"tree.db-journal") && !local(sizes/L"tree.db-wal")) {
            CreateDirectoryW((data/L"FolderSize").c_str(),nullptr);
            MoveFileW((sizes/L"tree.db").c_str(),(data/L"FolderSize/tree.db").c_str());
        }
        return true;
    } catch (const fs::filesystem_error& error) {
        showError(nullptr,tr(Text::MigrationError)+legacy.wstring()+L"\n"+errorText(error.code().value()));
    } catch (const winrt::hresult_error&) {
        showError(nullptr,tr(Text::MigrationError)+legacy.wstring());
    }
    std::error_code ignored;
    fs::remove_all(staging,ignored);
    return false;
}

void Window::loadSettings(bool refreshSettings) {
    if (refreshSettings && settingsWriter.active) return;
    const auto file=data/L"settings.json";
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (!GetFileAttributesExW(file.c_str(),GetFileExInfoStandard,&info) && GetLastError()==ERROR_FILE_NOT_FOUND) return;
    if (refreshSettings && CompareFileTime(&settingsModified,&info.ftLastWriteTime)==0) return;
    try {
        const auto config=readConfig(file);
        if (!config) return;
        readLists(config,*this);
        const auto oldFont=fontFamily;
        if (config.HasKey(L"appearance")) {
            const auto style=config.GetNamedObject(L"appearance");
            fontFamily=style.GetNamedString(L"font",L"").c_str();
            motionLevel=std::clamp(int(style.GetNamedNumber(L"motion",2)),0,2);
            accentIndex=std::clamp(int(style.GetNamedNumber(L"accent",0)),0,3);
            if (refreshSettings) setMotion();
            const auto values=style.GetNamedArray(L"transparency");
            if (values.Size()==transparency.size()) {
                for (int i=0;i<3;++i) transparency[i]=std::clamp(int(values.GetNumberAt(i)),0,100);
            }
            const Path image(style.GetNamedString(L"wallpaper").c_str());
            if (image!=wallpaperFile && !setWallpaper(image)) setWallpaper({});
            backdropLayout={};
        }
        settingsModified=info.ftLastWriteTime;
        const auto oldLanguage=preference();
        const auto oldTheme=theme;
        const auto oldCompact=compact;
        const auto oldHidden=hidden;
        const auto oldSizes=std::tuple(sizeMode,sizeHdd,sizeNetwork);
        loadLanguage(config.GetNamedString(L"language",L"system").c_str());
        sizeMode=SizeMode(std::clamp(int(config.GetNamedNumber(L"folderSizes",0)),0,4));
        sizeHdd=config.GetNamedBoolean(L"sizeHdd",false);
        sizeNetwork=config.GetNamedBoolean(L"sizeNetwork",false);
        hidden=unsigned(config.GetNamedBoolean(L"hidden")) |
               (config.GetNamedBoolean(L"showProtected",false)?2u:0u);
        extensions=config.GetNamedBoolean(L"extensions");
        compact=config.GetNamedBoolean(L"compact");
        diffSettings.restore(unsigned(std::clamp(config.GetNamedNumber(L"diffOptions",0),0.,65535.)));
        theme=std::clamp(int(config.GetNamedNumber(L"theme",0)),0,2);
        const auto presets=[&](LPCWSTR key,Presets& items,size_t fields) {
            items.clear();
            for (const auto& item:config.GetNamedObject(key,JsonObject())) {
                const auto values=item.Value().GetArray();
                if (values.Size()!=fields) continue;
                auto& rule=items[item.Key().c_str()];
                for (const auto& value:values) rule.emplace_back(value.GetString().c_str());
            }
        };
        presets(L"renameRules",renameRules,12);
        presets(L"compareRules",compareRules,4);
        notifyTransfers=config.GetNamedBoolean(L"notifyTransfers",false);
        startSpace=config.GetNamedString(L"startupSpace",L"").c_str();
        vector<Path> rules;
        const auto savedRules=config.GetNamedValue(L"indexExclusions",nullptr);
        if (savedRules && savedRules.ValueType()==JsonValueType::String) {
            std::wistringstream input(savedRules.GetString().c_str());
            for (wstring item;std::getline(input,item,L';');) {
                const auto begin=item.find_first_not_of(L" \t");
                if (begin==item.npos) continue;
                auto path=Path(item.substr(begin,item.find_last_not_of(L" \t")-begin+1)).lexically_normal();
                if (!path.has_filename() && path.has_relative_path()) path=path.parent_path();
                rules.push_back(std::move(path));
            }
        }
        if (savedRules && savedRules.ValueType()==JsonValueType::Array)
            for (const auto& rule:savedRules.GetArray()) rules.emplace_back(rule.GetString().c_str());
        const bool rulesChanged=rules!=indexExclusions;
        indexExclusions=std::move(rules);
        newTabPath=config.GetNamedString(L"newTabPath",L"").c_str();
        reopenWindows=config.GetNamedBoolean(L"reopenWindows",false);
        checkItems=config.GetNamedBoolean(L"checkItems",false);
        commands=defaultCommands;
        const auto bindings=config.GetNamedObject(L"commands",JsonObject());
        std::unordered_set<WORD> shortcuts;
        for (auto& option:commands) {
            const auto saved=bindings.GetNamedObject(option.name,JsonObject());
            const auto key=saved.GetNamedNumber(L"key",option.key);
            option.hidden=saved.GetNamedBoolean(L"hidden",false);
            if (key>=0 && key<=65535 && key==WORD(key) && shortcutAllowed(WORD(key))) option.key=WORD(key);
            if (option.key && !shortcuts.insert(option.key).second) option.key=0;
        }
        if (!refreshSettings) return;
        const auto dialog=GetLastActivePopup(hwnd);
        if (GetDlgItem(dialog,ID_RULES)) preset(dialog,0,GetDlgItem(dialog,ID_CASE)!=nullptr);
        if (rulesChanged && tool==Tool::Browse)
            for (int side=0;side<=int(dual);++side) if (panes[side].current().fast) refresh(side);
        if (oldTheme!=theme) applyTheme(theme);
        if (oldLanguage!=preference()) updateWindowsLanguage();
        if (oldCompact!=compact || oldFont!=fontFamily) {
            setFonts();
            layout();
        }
        if (oldSizes!=std::tuple(sizeMode,sizeHdd,sizeNetwork)) resetSizes(false);
        if (oldHidden!=hidden) {
            resetTree();
            if (tool==Tool::Browse)
                for (int side=0;side<=int(dual);++side) refresh(side);
        }
        hits.clear();
        RedrawWindow(hwnd,nullptr,nullptr,RDW_INVALIDATE|RDW_ALLCHILDREN);
    } catch (const winrt::hresult_error&) {
        configError=tr(Text::SettingsRead)+file.wstring();
    }
}

void Window::applyViews(const std::map<Path,FolderView,PathOrder>& previous) {
    for (int side=0;side<2;++side) {
        auto& p=panes[side];
        for (auto& t:p.tabs) {
            if (t.searching() || !t.viewLoaded || t.suspended) continue;
            const auto found=views.find(t.path);
            if (found==views.end() || found->second==static_cast<const FolderView&>(t)) continue;
            const auto old=previous.find(t.path);
            if (!pendingViews.contains(t.path) && old!=previous.end() && old->second==found->second) continue;
            static_cast<FolderView&>(t)=found->second;
            std::erase_if(t.filters,[&](const auto& filter) {
                const auto column=filter.first;
                if (!column) return false;
                const int bit=column==4?pathColumnBit:1<<(column>=5?column-2:column-1);
                return !(t.columns&bit);
            });
            if (&t!=&p.current() || tool!=Tool::Browse || (side && !dual)) continue;
            p.width=0;
            PostMessageW(hwnd,ViewChanged,side,0);
        }
    }
}

void Window::saveView(Pane* changed) {
    const auto& current=changed?changed->current():tab();
    if (current.searching()) return;
    const auto saved=views.find(current.path);
    if (saved!=views.end() && saved->second==current) return;
    views[current.path]=current;
    pendingViews[current.path]=current;
    if (!SetTimer(hwnd,73,600,nullptr)) flushViews();
}

void Window::flushViews(bool wait) {
    if (!pendingViews.empty()) saveSettings(L"views");
    if (!wait) return;
    if (settingsWriter.worker.joinable()) settingsWriter.worker.join();
    if (settingsWriter.pending.source) {
        settingsWriter.enqueue(hwnd,{},{});
        settingsWriter.worker.join();
    }
    settingsFailed();
}

void Window::settingsFailed() {
    if (settingsWriter.failed.exchange(false)) showError(hwnd,tr(Text::SettingsWrite)+data.wstring());
}

void Window::saveSettings(std::wstring_view key,const wstring& name,const std::function<bool()>& editTags) {
    KillTimer(hwnd,73);
    if (!configError.empty()) return;
    SettingsEdit edit;
    if (key==L"addresses") {
        if (name.empty()) addresses.clear();
        if (!name.empty()) {
            std::erase_if(addresses,[&](const Path& path){return !_wcsicmp(path.c_str(),name.c_str());});
            addresses.insert(addresses.begin(),name);
            if (addresses.size()>16) addresses.resize(16);
        }
        edit=[name](JsonObject& config) {
            JsonArray paths;
            if (!name.empty()) {
                paths.Append(JsonValue::CreateStringValue(name));
                for (const auto& entry:config.GetNamedArray(L"addresses",JsonArray())) {
                    if (paths.Size()==16) break;
                    if (_wcsicmp(entry.GetString().c_str(),name.c_str())) paths.Append(entry);
                }
            }
            config.SetNamedValue(L"addresses",paths);
        };
    }
    if (editTags) {
        auto before=tags;
        if (editTags()) {
            TagMap changed;
            for (const auto& [path,records]:tags) {
                const auto prior=before.find(path);
                if (prior!=before.end() && prior->second==records) {
                    before.erase(prior);
                    continue;
                }
                changed.emplace(path,records);
            }
            edit=[before=std::move(before),changed=std::move(changed)](JsonObject& config) {
                mergeTags(config,before,changed);
            };
        }
    }
    if (key==L"pins" || key==L"pinPaths") {
        PinIDs current;
        for (const auto& path:pins) {
            const auto saved=pinIDs.find(path);
            const auto id=saved!=pinIDs.end()?saved->second:FileTag{0,tagVolume(path)};
            if (id.serial) current.emplace(path,id);
        }
        pinIDs=std::move(current);
        edit=[pins=pins,ids=pinIDs,before=savedPins,home=places.front().path,name](JsonObject& config) {
            auto latest=readPins(config,home);
            auto known=readPinIDs(config);
            const auto contains=[](const vector<Path>& list,const Path& path) {
                return pinAt(list,path)!=list.end();
            };
            if (!name.empty()) {
                const auto found=pinAt(latest,name);
                const bool pinned=contains(pins,name);
                if (!pinned && found!=latest.end()) latest.erase(found);
                if (pinned && found==latest.end()) latest.emplace_back(name);
            }
            if (name.empty()) {
                auto ordered=pins;
                std::erase_if(ordered,[&](const Path& path){return contains(before,path) && !contains(latest,path);});
                for (const auto& path:latest)
                    if (!contains(before,path) && !contains(ordered,path)) ordered.push_back(path);
                latest=std::move(ordered);
            }
            JsonArray favorites,files;
            for (const auto& path:latest) {
                favorites.Append(JsonValue::CreateStringValue(path.c_str()));
                const auto updated=ids.find(path);
                if (updated!=ids.end()) known[path]=updated->second;
                const auto saved=known.find(path);
                if (saved==known.end()) continue;
                JsonArray fields;
                fields.Append(JsonValue::CreateStringValue(path.c_str()));
                fields.Append(JsonValue::CreateNumberValue(saved->second.serial));
                fields.Append(JsonValue::CreateStringValue(to_wstring(saved->second.id)));
                fields.Append(JsonValue::CreateBooleanValue(saved->second.replaced));
                files.Append(fields);
            }
            config.SetNamedValue(L"pins",favorites);
            config.SetNamedValue(L"customQuickAccess",JsonValue::CreateBooleanValue(true));
            config.SetNamedValue(L"pinFiles",files);
        };
        savedPins=pins;
        hits.clear();
        if (key==L"pins") scheduleTags();
    }
    if (key==L"workspaces" || key==L"searches") {
        JsonArray list;
        if (key==L"workspaces")
            for (const auto& space:spaces) if (space.name==name) list.Append(writeSpace(space));
        if (key==L"searches") {
            for (const auto& [title,search]:searches) {
                if (title!=name) continue;
                auto item=writeTab(search);
                item.SetNamedValue(L"name",JsonValue::CreateStringValue(title));
                list.Append(item);
            }
        }
        edit=[field=wstring(key),name,value=list.Stringify()](JsonObject& config) {
            if (!config.HasKey(field)) config.SetNamedValue(field,JsonArray());
            mergeItem(config,JsonArray::Parse(value),field,name);
        };
    }
    if (key==L"renameRules" || key==L"compareRules") {
        const auto& rules=key==L"renameRules"?renameRules:compareRules;
        const auto found=rules.find(name);
        edit=[field=wstring(key),name,rule=found!=rules.end()?found->second:vector<wstring>{}](JsonObject& config) {
            auto items=config.GetNamedObject(field,JsonObject());
            if (!rule.empty()) {
                JsonArray values;
                for (const auto& value:rule) values.Append(JsonValue::CreateStringValue(value));
                items.SetNamedValue(name,values);
            }
            if (rule.empty() && items.HasKey(name)) items.Remove(name);
            config.SetNamedValue(field,items);
        };
    }
    if (key==L"commands") {
        edit=[options=commands,name](JsonObject& config) {
            auto choices=config.GetNamedObject(L"commands",JsonObject());
            for (const auto& option:options) {
                if (!name.empty() && name!=option.name) continue;
                JsonObject saved;
                saved.SetNamedValue(L"key",JsonValue::CreateNumberValue(option.key));
                saved.SetNamedValue(L"hidden",JsonValue::CreateBooleanValue(option.hidden));
                choices.SetNamedValue(option.name,saved);
            }
            config.SetNamedValue(L"commands",choices);
        };
    }
    if (!edit && !editTags && key!=L"views") {
        JsonObject config;
        if (key==L"language")
            config.SetNamedValue(L"language",JsonValue::CreateStringValue(languageCodes[int(preference())]));
        if (key==L"folderSizes")
            config.SetNamedValue(L"folderSizes",JsonValue::CreateNumberValue(int(sizeMode)));
        const auto flag=[&](std::wstring_view field,bool value) {
            if (key==field) config.SetNamedValue(field,JsonValue::CreateBooleanValue(value));
        };
        flag(L"sizeHdd",sizeHdd);
        flag(L"sizeNetwork",sizeNetwork);
        flag(L"hidden",hidden&1);
        flag(L"showProtected",hidden&2);
        flag(L"extensions",extensions);
        flag(L"compact",compact);
        if (key==L"diffOptions") config.SetNamedValue(key,JsonValue::CreateNumberValue(diffSettings.flags()));
        flag(L"checkItems",checkItems);
        if (key==L"reopenWindows" || key==L"startupSpace") {
            config.SetNamedValue(L"reopenWindows",JsonValue::CreateBooleanValue(reopenWindows));
            config.SetNamedValue(L"startupSpace",JsonValue::CreateStringValue(startSpace));
        }
        flag(L"notifyTransfers",notifyTransfers);
        if (key==L"indexExclusions") {
            JsonArray rules;
            for (const auto& rule:indexExclusions) rules.Append(JsonValue::CreateStringValue(rule.c_str()));
            config.SetNamedValue(key,rules);
        }
        if (key==L"newTabPath") config.SetNamedValue(key,JsonValue::CreateStringValue(newTabPath.c_str()));
        if (key==L"theme") config.SetNamedValue(L"theme",JsonValue::CreateNumberValue(theme));
        if (key==L"appearance") {
            JsonObject style;
            JsonArray values;
            for (const int value:transparency) values.Append(JsonValue::CreateNumberValue(value));
            style.SetNamedValue(L"transparency",values);
            style.SetNamedValue(L"motion",JsonValue::CreateNumberValue(motionLevel));
            style.SetNamedValue(L"accent",JsonValue::CreateNumberValue(accentIndex));
            style.SetNamedValue(L"font",JsonValue::CreateStringValue(fontFamily));
            style.SetNamedValue(L"wallpaper",JsonValue::CreateStringValue(wallpaperFile.c_str()));
            config.SetNamedValue(L"appearance",style);
        }
        edit=[values=config.Stringify()](JsonObject& target) {
            for (const auto& pair:JsonObject::Parse(values)) target.SetNamedValue(pair.Key(),pair.Value());
        };
    }
    if (!edit && pendingViews.empty()) return;
    if (!pendingViews.empty()) applyViews(views);
    settingsWriter.enqueue(hwnd,std::move(edit),std::exchange(pendingViews,{}));
    if ((key==L"reopenWindows" || key==L"startupSpace") && !reopenWindows) DeleteFileW((data/L"windows.json").c_str());
    if (key!=L"views") InvalidateRect(hwnd,nullptr,FALSE);
}

Workspace Window::captureSpace() const {
    Workspace space;
    space.computer=tool==Tool::Computer;
    space.active=active;
    space.dual=dual;
    space.split=split;
    for (int i=0;i<2;++i) {
        space.index[i]=panes[i].index;
        for (const auto& t:panes[i].tabs) {
            Tab saved(t.path);
            static_cast<Location&>(saved)=t.suspended?t.suspended->location:static_cast<const Location&>(t);
            saved.viewLoaded=true;
            saved.pinned=t.pinned;
            const auto& pane=panes[i];
            if (!t.suspended && pane.scan && !pane.failed && !pane.loading && &t==&pane.tabs[pane.index])
                pane.snapshot(saved);
            if (t.suspended) {
                saved.offline=std::make_shared<OfflineDrive>(t.suspended->root,t.suspended->serial);
                if (t.suspended->reopen) space.computer=false;
            }
            for (const auto& drive:drives) {
                if (saved.offline) break;
                if (!drive.volume->ready || !drive.volume->serial) continue;
                if (!drive.volume->usb && drive.volume->kind!=DRIVE_REMOVABLE) continue;
                if (!under(saved.path,drive.path) && !(saved.fast && saved.scope==drive.path.native().front())) continue;
                saved.offline=std::make_shared<OfflineDrive>(drive.path,drive.serial());
                break;
            }
            space.tabs[i].push_back(std::move(saved));
        }
    }
    return space;
}

bool Window::saveSession() const {
    const auto session=writeSpace(captureSpace());
    std::ofstream stream(data/L"Updates"/L"session.json",std::ios::binary);
    stream<<winrt::to_string(session.Stringify());
    stream.close();
    return bool(stream);
}

bool Window::restoreSession() {
    const auto path=data/L"Updates"/L"session.json";
    try {
        const auto session=readConfig(path);
        if (!session) return false;
        auto space=readSpace(session);
        const bool browse=!space.computer;
        applyWorkspace(std::move(space));
        return browse;
    } catch (const winrt::hresult_error&) {
        return false;
    }
}

void Window::applyWorkspace(Workspace space) {
    resetTabInteraction();
    paired=false;
    dual=space.dual;
    active=dual?space.active:0;
    split=space.split;
    for (int i=0;i<2;++i) {
        for (auto& t:space.tabs[i]) {
            if (!t.offline) continue;
            const auto drive=std::move(t.offline);
            auto location=std::move(static_cast<Location&>(t));
            static_cast<Location&>(t)=Location{};
            t.setPath(places.front().path);
            t.suspended=std::make_shared<SuspendedLocation>(std::move(location),drive->root,drive->serial,false);
            PostMessageW(hwnd,DriveReady,0,0);
        }
        panes[i].width=0;
        panes[i].tabs=std::move(space.tabs[i]);
        panes[i].index=space.index[i];
    }
}

void Window::saveWindows(bool shutdown) {
    if (independent || !reopenWindows) return;
    static vector<Workspace> exiting;
    static ULONGLONG lastClose=0;
    const auto now=GetTickCount64();
    if (shutdown || now-lastClose>10000) exiting.clear();
    lastClose=now;
    if (shutdown) {
        if (this!=liveWindows.front()) return;
        for (const auto window:liveWindows) exiting.push_back(window->captureSpace());
    }
    if (!shutdown) {
        exiting.push_back(captureSpace());
        if (liveWindows.size()>1) return;
    }
    JsonArray windows;
    for (const auto& space:exiting) windows.Append(writeSpace(space));
    exiting.clear();
    JsonObject document;
    document.SetNamedValue(L"windows",windows);
    const auto temp=data/L"windows.tmp";
    std::ofstream out(temp,std::ios::binary);
    out<<winrt::to_string(document.Stringify());
    out.close();
    if (!out || !MoveFileExW(temp.c_str(),(data/L"windows.json").c_str(),MOVEFILE_REPLACE_EXISTING))
        showError(hwnd,tr(Text::SettingsWrite)+data.wstring());
}

void Window::loadWindows() {
    if (!reopenWindows) return;
    try {
        const auto document=readConfig(data/L"windows.json");
        if (!document) return;
        for (const auto& item:document.GetNamedArray(L"windows")) startup.push_back(readSpace(item.GetObject()));
    } catch (const winrt::hresult_error&) {
        startup.clear();
    }
}

void Window::preset(HWND dialog,int action,bool rename) {
    auto& rules=rename?renameRules:compareRules;
    const auto combo=GetDlgItem(dialog,ID_RULES);
    const auto key=rename?L"renameRules":L"compareRules";
    const auto title=controlText(combo);
    const int selection=int(SendMessageW(combo,CB_GETCURSEL,0,0));
    const int mode=rename?ID_CASE:ID_COMPARE_MODE;
    const int fields[]{ID_FROM,ID_TO,ID_PREFIX,ID_SUFFIX,ID_START,ID_DIGITS,ID_DROP_CHARS,ID_NEW_EXT,
                       ID_DATE,ID_NUMBER,ID_REGEX,ID_CASE,ID_COMPARE_LEFT,ID_COMPARE_RIGHT,ID_COMPARE_SKIP,ID_COMPARE_MODE};
    const int first=rename?0:12,last=rename?12:16;
    if (action==ID_RULES) {
        EnableWindow(GetDlgItem(dialog,ID_RULE_DELETE),selection>0);
        if (selection<=0) return;
        const auto found=rules.find(title);
        if (found==rules.end()) return preset(dialog,0,rename);
        const auto& rule=found->second;
        for (int i=first;i<last;++i) {
            const auto& value=rule[i-first];
            const auto id=fields[i];
            if (id==mode) {
                SendDlgItemMessageW(dialog,id,CB_SETCURSEL,_wtoi(value.c_str()),0);
                continue;
            }
            if (i>=8 && i<=10) {
                CheckDlgButton(dialog,id,value==L"1"?BST_CHECKED:BST_UNCHECKED);
                continue;
            }
            SetDlgItemTextW(dialog,id,value.c_str());
        }
        return;
    }
    if (action==ID_RULE_DELETE) {
        if (MessageBoxW(dialog,title.c_str(),tr(Text::RuleRemove),MB_YESNO|MB_DEFBUTTON2)!=IDYES) return;
        rules.erase(title);
        saveSettings(key,title);
    }
    wstring saved=selection>0?title:L"";
    if (action==ID_RULE_SAVE) {
        saved=prompt(dialog,tr(Text::RuleName),saved);
        if (saved.empty()) return;
        if (rules.contains(saved) && MessageBoxW(dialog,tr(Text::RuleReplace),saved.c_str(),MB_YESNO)!=IDYES) return;
        auto& rule=rules[saved];
        rule.clear();
        for (int i=first;i<last;++i) {
            const int id=fields[i];
            if (id==mode) rule.push_back(to_wstring(SendDlgItemMessageW(dialog,id,CB_GETCURSEL,0,0)));
            if (i>=8 && i<=10) rule.push_back(to_wstring(IsDlgButtonChecked(dialog,id)));
            if (i<8 || (i>=12 && id!=mode)) rule.push_back(controlText(GetDlgItem(dialog,id)));
        }
        saveSettings(key,saved);
    }
    SetDlgItemTextW(dialog,ID_RULE_SAVE,tr(Text::RuleSave));
    SetDlgItemTextW(dialog,ID_RULE_DELETE,tr(Text::RuleRemove));
    SendMessageW(combo,CB_RESETCONTENT,0,0);
    SendMessageW(combo,CB_ADDSTRING,0,LPARAM(tr(Text::RuleSelect)));
    int selected=0;
    for (const auto& [name,values]:rules) {
        const int row=int(SendMessageW(combo,CB_ADDSTRING,0,LPARAM(name.c_str())));
        if (name==saved) selected=row;
    }
    SendMessageW(combo,CB_SETCURSEL,selected,0);
    EnableWindow(GetDlgItem(dialog,ID_RULE_DELETE),selected>0);
}

void Window::workspace(Command action,int index) {
    if (action==LoadSearch) {
        auto& p=pane();
        p.tabs.push_back(searches[index].second);
        return selectTab(int(p.tabs.size())-1,true);
    }
    if (action==RemoveSearch) {
        const auto name=searches[index].first;
        if (MessageBoxW(hwnd,tr(Text::RemoveSearchPrompt),name.c_str(),MB_YESNO|MB_DEFBUTTON2)!=IDYES) return;
        if (!std::erase_if(searches,[&](const auto& item){return item.first==name;})) return;
        return saveSettings(L"searches",name);
    }
    if (action==SaveSearch) {
        const auto& current=tab();
        const auto& term=current.query.name.empty()?current.query.content:current.query.name;
        const auto& hint=current.recursive?term:current.filter;
        const auto& title=current.fast?current.expression:hint;
        const auto name=prompt(hwnd,tr(Text::SaveSearch),title.empty()?current.path.filename().native():title);
        if (name.empty()) return;
        const auto named=[&](const auto& item){return item.first==name;};
        if (std::ranges::any_of(searches,named) &&
            MessageBoxW(hwnd,tr(Text::UpdateSearch),name.c_str(),MB_YESNO)!=IDYES) return;
        Tab saved(current.path);
        static_cast<Location&>(saved)=current;
        saved.selection.clear();
        saved.top.clear();
        saved.viewLoaded=true;
        const auto same=std::ranges::find_if(searches,named);
        if (same!=searches.end()) same->second=std::move(saved);
        if (same==searches.end()) searches.emplace_back(name,std::move(saved));
        return saveSettings(L"searches",name);
    }
    if (action==LoadSpace) {
        for (int i=0;i<2;++i) {
            panes[i].stop();
            KillTimer(hwnd,10+i);
        }
        applyWorkspace(spaces[index]);
        layout();
        for (int i=0;i<=int(dual);++i) start(i);
        focus(active);
        return;
    }
    if (action==RemoveSpace) {
        const auto name=spaces[index].name;
        spaces.erase(spaces.begin()+index);
        if (name==startSpace) {
            startSpace.clear();
            saveSettings(L"startupSpace");
        }
        scroll=0;
        return saveSettings(L"workspaces",name);
    }
    if (action==SaveSpace) {
        auto space=captureSpace();
        space.name=prompt(hwnd,tr(Text::SaveWorkspace),tab().path.filename().wstring());
        if (space.name.empty()) return;
        const auto named=[&](const Workspace& item){return item.name==space.name;};
        if (std::ranges::any_of(spaces,named) &&
            MessageBoxW(hwnd,tr(Text::UpdateWorkspace),space.name.c_str(),MB_YESNO)!=IDYES) return;
        const auto same=std::ranges::find_if(spaces,named);
        auto& target=same==spaces.end()?spaces.emplace_back():*same;
        target=std::move(space);
        saveSettings(L"workspaces",target.name);
    }
}
