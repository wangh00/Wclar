#include "ui/glass.h"
#include "ids.h"
#include <unordered_map>
#include <regex>

struct Input {
    LPCWSTR title;
    wstring value;
    DialogShade shade;
};

static INT_PTR CALLBACK inputProc(HWND dialog, UINT msg, WPARAM w, LPARAM l) {
    if (msg==WM_INITDIALOG) {
        SetWindowLongPtrW(dialog,DWLP_USER,l);
        auto& input=*reinterpret_cast<Input*>(l);
        input.shade.open(dialog);
        SetWindowTextW(dialog,input.title);
        SetDlgItemTextW(dialog,IDOK,tr(Text::Ok));
        SetDlgItemTextW(dialog,IDCANCEL,tr(Text::Cancel));
        SetDlgItemTextW(dialog,ID_NAME,input.value.c_str());
        return TRUE;
    }
    if (msg!=WM_COMMAND) return FALSE;
    if (LOWORD(w)==IDCANCEL) EndDialog(dialog,IDCANCEL);
    if (LOWORD(w)==IDOK) {
        auto& input=*reinterpret_cast<Input*>(GetWindowLongPtrW(dialog,DWLP_USER));
        input.value=controlText(GetDlgItem(dialog,ID_NAME));
        if (!input.value.empty()) EndDialog(dialog,IDOK);
    }
    return TRUE;
}

wstring prompt(HWND parent,LPCWSTR caption,const wstring& initial) {
    Input input{caption,initial};
    const auto status=DialogBoxParamW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(ID_PROMPT),parent,
                                      inputProc,reinterpret_cast<LPARAM>(&input));
    return status==IDOK?input.value:L"";
}

bool validName(const wstring& name) {
    if (name.empty() || name.size()>255 || name.back()==L'.' || name.back()==L' ') return false;
    if (name.find_first_of(L"<>:\"/\\|?*")!=wstring::npos) return false;
    if (std::any_of(name.begin(),name.end(),[](auto c){return c<32;})) return false;
    auto base=lower(name.substr(0,name.find(L'.')));
    while (base.ends_with(L' ')) base.pop_back();
    if (base==L"con" || base==L"prn" || base==L"aux" || base==L"nul" || base==L"conin$" || base==L"conout$") return false;
    return !(base.size()==4 && (base.starts_with(L"com") || base.starts_with(L"lpt")) &&
             wcschr(L"123456789¹²³",base[3]));
}

bool identity(const Path& path,DWORD& volume,Bytes& id,BY_HANDLE_FILE_INFORMATION* details,LONGLONG* changed) {
    const auto file=CreateFileW(path.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
        nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if (file==INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION info{};
    const auto ok=GetFileInformationByHandle(file,&info);
    if (changed && ok && !(info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)) {
        FILE_BASIC_INFO basic{};
        if (GetFileInformationByHandleEx(file,FileBasicInfo,&basic,sizeof(basic)))
            *changed=basic.ChangeTime.QuadPart;
    }
    CloseHandle(file);
    if (details) *details=info;
    volume=info.dwVolumeSerialNumber;
    id=(Bytes(info.nFileIndexHigh)<<32)|info.nFileIndexLow;
    return ok && id;
}

struct RenameDialog {
    Changes& changes;
    Window& owner;
    DialogShade shade;
    wstring date;
    bool ready=false;

    struct Preview {
        Changes rows;
        vector<wstring> statuses;
        wstring hint;
        bool valid=false,superseded=false;
        std::atomic_bool done=false,cancelled=false;
    };
    std::shared_ptr<Preview> preview;

    void schedule(HWND dialog) {
        if (preview) preview->superseded=true;
        EnableWindow(GetDlgItem(dialog,IDOK),FALSE);
        SetDlgItemTextW(dialog,ID_HINT,tr(Text::Processing));
        SetTimer(dialog,1,90,nullptr);
    }

    void update(HWND dialog) {
        const auto field=[&](int control){return controlText(GetDlgItem(dialog,control));};
        const auto find=field(ID_FROM), replace=field(ID_TO), prefix=field(ID_PREFIX), suffix=field(ID_SUFFIX);
        const bool pattern=IsDlgButtonChecked(dialog,ID_REGEX) && !find.empty();
        const auto remove=field(ID_DROP_CHARS);
        const auto extension=field(ID_NEW_EXT);
        const auto mode=SendDlgItemMessageW(dialog,ID_CASE,CB_GETCURSEL,0,0);
        const bool numbered=IsDlgButtonChecked(dialog,ID_NUMBER);
        const bool dated=IsDlgButtonChecked(dialog,ID_DATE);
        const auto start=GetDlgItemInt(dialog,ID_START,nullptr,FALSE);
        const auto digits=std::clamp(GetDlgItemInt(dialog,ID_DIGITS,nullptr,FALSE),1u,10u);
        preview=std::make_shared<Preview>();
        preview->rows=changes;
        SetTimer(dialog,2,30,nullptr);
        std::thread([=,work=preview,date=date] {
            auto& rows=work->rows;
            std::unordered_set<wstring> originals;
            for (auto& row:rows) {
                if (work->cancelled) return;
                if (!row.id) {
                    BY_HANDLE_FILE_INFORMATION info;
                    if (!identity(row.before,row.volume,row.id,&info)) {
                        work->hint=tr(Text::IdentityError)+row.before.wstring();
                        work->done=true;
                        return;
                    }
                    row.directory=(info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)!=0;
                }
                originals.insert(lower(row.before.native()));
            }
            std::unordered_map<wstring,unsigned> targets;
            std::wregex expression;
            try {
                if (pattern) expression.assign(find);
                for (size_t i=0;i<rows.size();++i) {
                    if (work->cancelled) return;
                    auto& change=rows[i];
                    const auto name=change.before.filename();
                    wstring stem=change.directory?name.wstring():name.stem().wstring();
                    if (pattern) stem=std::regex_replace(stem,expression,replace);
                    if (!pattern && !find.empty()) {
                        size_t pos=0;
                        while ((pos=stem.find(find,pos))!=wstring::npos) {
                            stem.replace(pos,find.size(),replace);
                            pos+=replace.size();
                        }
                    }
                    if (!remove.empty()) std::erase_if(stem,[&](wchar_t c){return remove.find(c)!=wstring::npos;});
                    if (mode==1) CharUpperBuffW(stem.data(),DWORD(stem.size()));
                    if (mode==2) CharLowerBuffW(stem.data(),DWORD(stem.size()));
                    auto next=prefix+stem+suffix;
                    if (dated) next+=date;
                    if (numbered) {
                        const auto number=to_wstring(start+i);
                        next+=L"_"+wstring(digits>number.size()?digits-number.size():0,L'0')+number;
                    }
                    if (!change.directory && extension.empty()) next+=name.extension().wstring();
                    if (!change.directory && !extension.empty() && extension!=L".")
                        next+=(extension.front()==L'.'?L"":L".")+extension;
                    change.after=validName(next)?change.before.parent_path()/next:Path{};
                    ++targets[lower(change.after.wstring())];
                }
            } catch (const std::regex_error&) {
                work->hint=tr(Text::InvalidRegex);
                work->done=true;
                return;
            }
            int errors=0,changed=0;
            work->statuses.resize(rows.size());
            for (size_t i=0;i<rows.size();++i) {
                if (work->cancelled) return;
                const auto& row=rows[i];
                const auto key=lower(row.after.native());
                auto& status=work->statuses[i];
                if (row.after.empty()) status=tr(Text::InvalidName);
                if (!key.empty() && targets[key]>1) status=tr(Text::DuplicateTarget);
                if (!key.empty() && !originals.contains(key) && GetFileAttributesW(row.after.c_str())!=INVALID_FILE_ATTRIBUTES)
                    status=tr(Text::Exists);
                if (!status.empty()) ++errors;
                if (row.after!=row.before) ++changed;
            }
            work->hint=errors?to_wstring(errors)+tr(Text::Conflicts):
                tr(Text::Renaming)+to_wstring(changed)+(extension.empty()?tr(Text::KeepExtensions):L"");
            work->valid=!errors && changed;
            work->done=true;
        }).detach();
    }

    void display(HWND dialog) {
        if (!preview->done) return;
        KillTimer(dialog,2);
        const auto result=std::move(preview);
        changes=std::move(result->rows);
        if (result->superseded) return;
        SetDlgItemTextW(dialog,ID_HINT,result->hint.c_str());
        if (result->statuses.empty()) return;
        const auto list=GetDlgItem(dialog,ID_ROWS);
        SendMessageW(list,WM_SETREDRAW,FALSE,0);
        for (int i=0;i<int(changes.size());++i) {
            auto name=changes[i].after.filename().wstring();
            ListView_SetItemText(list,i,1,name.data());
            ListView_SetItemText(list,i,2,result->statuses[i].data());
        }
        SendMessageW(list,WM_SETREDRAW,TRUE,0);
        InvalidateRect(list,nullptr,TRUE);
        EnableWindow(GetDlgItem(dialog,IDOK),result->valid);
    }
};

static INT_PTR CALLBACK renameProc(HWND dialog,UINT msg,WPARAM w,LPARAM l) {
    if (msg==WM_INITDIALOG) {
        SetWindowLongPtrW(dialog,DWLP_USER,l);
        auto& plan=*reinterpret_cast<RenameDialog*>(l);
        plan.shade.open(dialog);
        SetWindowTextW(dialog,tr(Text::BatchRename));
        SetDlgItemTextW(dialog,ID_LABEL_FIND,tr(Text::Find));
        SetDlgItemTextW(dialog,ID_LABEL_REPLACE,tr(Text::Replace));
        SetDlgItemTextW(dialog,ID_LABEL_PREFIX,tr(Text::Prefix));
        SetDlgItemTextW(dialog,ID_LABEL_SUFFIX,tr(Text::Suffix));
        SetDlgItemTextW(dialog,ID_LABEL_START,tr(Text::Start));
        SetDlgItemTextW(dialog,ID_LABEL_DIGITS,tr(Text::Digits));
        SetDlgItemTextW(dialog,ID_DATE,tr(Text::AddDate));
        SetDlgItemTextW(dialog,ID_NUMBER,tr(Text::Numbering));
        SetDlgItemTextW(dialog,ID_REGEX,tr(Text::PatternMode));
        SetDlgItemTextW(dialog,ID_DROP_LABEL,tr(Text::RemoveChars));
        SetDlgItemTextW(dialog,ID_EXT_LABEL,tr(Text::NewExt));
        SendDlgItemMessageW(dialog,ID_NEW_EXT,EM_SETCUEBANNER,TRUE,LPARAM(tr(Text::ExtTip)));
        for (auto key:{Text::MatchCaseKeep,Text::ToUpperCase,Text::ToLowerCase})
            SendDlgItemMessageW(dialog,ID_CASE,CB_ADDSTRING,0,LPARAM(tr(key)));
        SendDlgItemMessageW(dialog,ID_CASE,CB_SETCURSEL,0,0);
        plan.owner.preset(dialog,0,true);
        SetDlgItemTextW(dialog,IDOK,tr(Text::Apply));
        SetDlgItemTextW(dialog,IDCANCEL,tr(Text::Cancel));
        SetDlgItemInt(dialog,ID_START,1,FALSE);
        SetDlgItemInt(dialog,ID_DIGITS,3,FALSE);
        const auto list=GetDlgItem(dialog,ID_ROWS);
        ListView_SetExtendedListViewStyle(list,LVS_EX_FULLROWSELECT|LVS_EX_DOUBLEBUFFER|LVS_EX_LABELTIP);
        int n=0;
        for (auto title:{tr(Text::OriginalName),tr(Text::NewName),tr(Text::Conflict),tr(Text::ParentFolder)}) {
            LVCOLUMNW col{LVCF_WIDTH|LVCF_TEXT};
            col.pszText=const_cast<LPWSTR>(title);
            col.cx=MulDiv(n==2?86:174,GetDpiForWindow(dialog),96);
            ListView_InsertColumn(list,n++,&col);
        }
        for (auto& change:plan.changes) {
            auto name=change.before.filename().wstring();
            auto folder=change.before.parent_path().wstring();
            LVITEMW item{LVIF_TEXT};
            item.iItem=ListView_GetItemCount(list);
            item.pszText=name.data();
            ListView_InsertItem(list,&item);
            ListView_SetItemText(list,item.iItem,3,folder.data());
        }
        plan.ready=true;
        plan.schedule(dialog);
        return TRUE;
    }
    if (msg!=WM_COMMAND && msg!=WM_TIMER) return FALSE;
    auto& plan=*reinterpret_cast<RenameDialog*>(GetWindowLongPtrW(dialog,DWLP_USER));
    if (msg==WM_TIMER) {
        if (w==1 && !plan.preview) {
            KillTimer(dialog,1);
            plan.update(dialog);
        }
        if (w==2 && plan.preview) plan.display(dialog);
        return TRUE;
    }
    if (LOWORD(w)==IDOK && !IsWindowEnabled(GetDlgItem(dialog,IDOK))) return TRUE;
    if (LOWORD(w)==IDCANCEL || LOWORD(w)==IDOK) {
        EndDialog(dialog,LOWORD(w));
        return TRUE;
    }
    if (!plan.ready) return TRUE;
    const int id=LOWORD(w);
    if ((id==ID_RULES && HIWORD(w)==CBN_SELCHANGE) || id==ID_RULE_SAVE || id==ID_RULE_DELETE) {
        plan.ready=false;
        plan.owner.preset(dialog,id,true);
        plan.ready=true;
    }
    if (HIWORD(w)==EN_CHANGE || HIWORD(w)==BN_CLICKED || HIWORD(w)==CBN_SELCHANGE) plan.schedule(dialog);
    return TRUE;
}

static bool editNames(HWND parent,const vector<Path>& paths,Changes& changes) {
    RenameDialog plan{changes,*reinterpret_cast<Window*>(GetWindowLongPtrW(parent,GWLP_USERDATA))};
    SYSTEMTIME time;
    GetLocalTime(&time);
    wchar_t date[24];
    swprintf_s(date,L"_%04d%02d%02d",time.wYear,time.wMonth,time.wDay);
    plan.date=date;
    for (const auto& path:paths) changes.push_back({path});
    if (paths.size()==1) {
        auto& row=changes.front();
        if (!identity(row.before,row.volume,row.id)) {
            showError(parent,tr(Text::IdentityError)+row.before.wstring());
            return false;
        }
        const auto name=prompt(parent,tr(Text::Rename),paths.front().filename().wstring());
        if (name.empty()) return false;
        if (!validName(name)) {
            showError(parent,tr(Text::InvalidFilename));
            return false;
        }
        changes.front().after=paths.front().parent_path()/name;
        return changes.front().after!=paths.front();
    }
    const auto result=DialogBoxParamW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(ID_RENAME),parent,
                                       renameProc,reinterpret_cast<LPARAM>(&plan));
    if (plan.preview) plan.preview->cancelled=true;
    std::erase_if(changes,[](const auto& row){return row.before==row.after;});
    return result==IDOK && !changes.empty();
}

void Window::renameSelection(const vector<Path>& paths) {
    Changes changes;
    editing=true;
    const bool accepted=editNames(hwnd,paths,changes);
    editing=false;
    if (!accepted) return;
    if (paths.size()>1) {
        Job job{Rename};
        for (const auto& row:changes) job.sources.push_back(row.before);
        job.expected=std::move(changes);
        return queue(std::move(job));
    }
    if (!applyNames(hwnd,changes,false)) return;
    const bool browse=tool==Tool::Browse;
    if (browse) {
        auto& current=tab();
        current.selection.clear();
        current.top.clear();
        for (const auto& row:changes) current.selection.insert(row.after.native());
    }
    updateTagPaths(changes,false);
    recordEdit({Rename,std::move(changes)});
    if (browse) start(active);
}

bool applyNames(HWND parent,Changes& changes,bool reverse) {
    Job job{Rename};
    job.playback=reverse?Undo:Command{};
    job.expected=changes;
    for (const auto& row:changes) job.sources.push_back(reverse?row.after:row.before);
    if (Window::conflicts(job,nullptr)) {
        showError(parent,tr(Text::PathBusy));
        return false;
    }
    Transfer transfer;
    transfer.reservation=job.reserve();
    const auto error=transfer.reservation?runNames(job,transfer):wstring(tr(Text::PathBusy));
    if (error.empty()) return true;
    showError(parent,error);
    return false;
}

wstring runNames(const Job& job,Transfer& transfer) {
    const auto& changes=job.expected;
    const auto& sources=job.sources;
    vector<Path> targets;
    std::unordered_set<wstring> names;
    for (size_t i=0;i<changes.size();++i) {
        if (!transfer.proceed()) return tr(Text::Cancelled);
        const auto& from=sources[i];
        const auto& change=changes[i];
        DWORD volume;
        Bytes id;
        if (!identity(from,volume,id) || volume!=change.volume || id!=change.id)
            return tr(Text::SourceChanged)+from.wstring();
        names.insert(lower(from.wstring()));
        targets.push_back(job.playback==Undo?change.before:change.after);
    }
    bool staging=false;
    for (const auto& target:targets) {
        if (!transfer.proceed()) return tr(Text::Cancelled);
        if (names.contains(lower(target.wstring()))) {
            staging=true;
            continue;
        }
        if (GetFileAttributesW(target.c_str())!=INVALID_FILE_ATTRIBUTES)
            return tr(Text::NameTaken)+target.wstring();
    }
    for (const auto& source:sources) {
        for (auto path=source.parent_path();path.has_relative_path();path=path.parent_path()) {
            if (!names.contains(lower(path.wstring()))) continue;
            return tr(Text::RenameSeparately)+source.wstring();
        }
    }
    vector<Path> intermediate;
    Path journal;
    if (staging) {
        GUID guid;
        CoCreateGuid(&guid);
        wchar_t key[40];
        StringFromGUID2(guid,key,40);
        const auto& data=Window::data;
        CreateDirectoryW(data.c_str(),nullptr);
        CreateDirectoryW((data/L"Recovery").c_str(),nullptr);
        journal=data/L"Recovery"/(wstring(key)+L".tsv");
        wstring lines=L"\ufeff原路径\t临时路径\t目标路径\t卷号\t文件 ID\r\n";
        for (size_t i=0;i<sources.size();++i) {
            intermediate.push_back(sources[i].parent_path()/(wstring(key)+to_wstring(i)+L".tmp"));
            lines+=sources[i].wstring()+L"\t"+intermediate[i].wstring()+L"\t"+targets[i].wstring()+
                   L"\t"+to_wstring(changes[i].volume)+L"\t"+to_wstring(changes[i].id)+L"\r\n";
        }
        const HANDLE file=CreateFileW(journal.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
        DWORD written=0;
        const DWORD length=DWORD(lines.size()*sizeof(wchar_t));
        const bool saved=file!=INVALID_HANDLE_VALUE && WriteFile(file,lines.data(),length,&written,nullptr) &&
                         written==length && FlushFileBuffers(file);
        if (file!=INVALID_HANDLE_VALUE) CloseHandle(file);
        if (!saved) return tr(Text::JournalError)+journal.wstring();
    }
    struct Step { Path from,to; size_t index; };
    vector<Step> done;
    const auto move=[&](const Path& from,const Path& to,size_t i) {
        DWORD volume;
        Bytes id;
        if (!identity(from,volume,id) || volume!=changes[i].volume || id!=changes[i].id) {
            SetLastError(ERROR_FILE_INVALID);
            return false;
        }
        return !!MoveFileExW(from.c_str(),to.c_str(),MOVEFILE_WRITE_THROUGH);
    };
    transfer.work=unsigned(sources.size())*(staging?2:1);
    for (int phase=staging?0:1;phase<=1;++phase) {
        const auto& from=staging && phase==1?intermediate:sources;
        const auto& to=phase==0?intermediate:targets;
        for (size_t i=0;i<sources.size();++i) {
            transfer.showFile(sources[i].c_str());
            const bool proceed=transfer.proceed();
            if (proceed && move(from[i],to[i],i)) {
                done.push_back({from[i],to[i],i});
                ++transfer.completedWork;
                continue;
            }
            const auto error=proceed?errorText(GetLastError()):wstring(tr(Text::Cancelled));
            wstring failed;
            for (auto it=done.rbegin();it!=done.rend();++it)
                if (!move(it->to,it->from,it->index)) failed+=tr(Text::NotRestored)+it->to.wstring();
            if (staging && failed.empty()) DeleteFileW(journal.c_str());
            if (!failed.empty()) transfer.cancelled=false;
            return to[i].wstring()+L"\n"+error+failed;
        }
    }
    if (staging) DeleteFileW(journal.c_str());
    return {};
}
