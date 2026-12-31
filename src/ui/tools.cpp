#include "glass.h"
#include "ids.h"
#include "menu.h"
#include "filesystem/watch.h"
#include "filesystem/remote.h"
#include <wrl.h>
#include <commdlg.h>
#include <unordered_map>

namespace {
constexpr Text titles[]{Text::App,Text::Compare,Text::Space,Text::Computer,Text::Tags,Text::Bin,Text::TextDiff};
constexpr Text differences[]{Text::Equal,Text::LeftOnly,Text::RightOnly,Text::ContentDiff,Text::TypeDiff,Text::Unreadable};
constexpr Text columns[][4]{
    {},
    {Text::RelativePath,Text::Comparison,Text::LeftSize,Text::RightSize},
    {Text::Name,Text::SpaceMeasured,Text::SpaceShare,Text::SpaceChart},
    {},
    {Text::Name,Text::Type,Text::Size,Text::ParentFolder}
};

}

Path chooseFolder(HWND owner,LPCWSTR title,const Path& initial) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IFileOpenDialog> dialog;
    auto hr=CoCreateInstance(CLSID_FileOpenDialog,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&dialog));
    if (SUCCEEDED(hr)) {
        dialog->SetTitle(title);
        hr=dialog->SetOptions(FOS_PICKFOLDERS|FOS_FORCEFILESYSTEM|FOS_PATHMUSTEXIST|FOS_DONTADDTORECENT);
    }
    if (SUCCEEDED(hr) && !initial.empty()) {
        ComPtr<IShellItem> folder;
        if (SUCCEEDED(SHCreateItemFromParsingName(initial.c_str(),nullptr,IID_PPV_ARGS(&folder))))
            dialog->SetFolder(folder.Get());
    }
    if (SUCCEEDED(hr)) hr=dialog->Show(owner);
    if (hr==HRESULT_FROM_WIN32(ERROR_CANCELLED)) return {};
    ComPtr<IShellItem> item;
    if (SUCCEEDED(hr)) hr=dialog->GetResult(&item);
    PWSTR path{};
    if (SUCCEEDED(hr)) hr=item->GetDisplayName(SIGDN_FILESYSPATH,&path);
    if (FAILED(hr)) {
        showError(owner,errorText(hr));
        return {};
    }
    Path result=path;
    CoTaskMemFree(path);
    return result;
}

void Window::hint(Command action) {
    SendMessageW(tooltips,TTM_POP,0,0);
    switch (action) {
    case TreeOpen: tip=tree[hits[hover].index].path.native(); break;
    case DriveOpen: tip=drives[hits[hover].index].path.native(); break;
    case Cut: tip=tr(Text::CutTip); break;
    case Copy: tip=tr(Text::CopyTip); break;
    case Paste: tip=tr(Text::PasteTip); break;
    case Rename:
    case Fast:
    case Search: {
        const auto& option=*std::ranges::find(commands,action,&CommandOption::action);
        tip=tr(option.label);
        if (option.key) tip+=L"  "+shortcutName(option.key);
        break;
    }
    case Recycle: tip=tr(Text::RecycleTip); break;
    case EditQuickAccess: tip=tr(Text::EditQuickAccess); break;
    case Settings: tip=wstring(tr(Text::Settings))+L"  Ctrl+,"; break;
    case More: tip=tr(Text::More); break;
    case NewMenu: tip=tr(Text::New); break;
    case Preview: tip=tr(Text::Preview); break;
    case OriginalImage: tip=tr(Text::OriginalSize); break;
    case RotateImage: tip=tr(Text::TurnImage); break;
    case TextOptions: tip=tr(Text::PreviewMenu); break;
    case CompareOptions: tip=tr(Text::CompareTitle); break;
    case CopyAcross: tip=wstring(tr(active?Text::FromRight:Text::FromLeft))+L"  Ctrl+Shift+C"; break;
    case Dual: tip=tr(Text::Split); break;
    case Tasks: tip=tr(Text::FileTasks); break;
    case QueueMenu: tip=tr(Text::QueueMenu); break;
    case Pin: tip=tr(Text::PinTip); break;
    case History: tip=wstring(tr(Text::AddressHistory))+L"  Alt+↓"; break;
    case SpaceView: tip=tr(hits[hover].index?Text::ViewList:Text::SpaceMap); break;
    case SpaceDrives: tip=wstring(tr(Text::SpaceDrives))+L"  Alt+\u2193"; break;
    case SpaceCrumb: {
        const int levels=hits[hover].index;
        auto path=report->root;
        for (int i=0;i<levels;++i) path=path.parent_path();
        tip=levels?path.native():wstring(tr(Text::SpacePath))+L"  Ctrl+L";
        break;
    }
    case DiffMenu: tip=tr(Text::DiffSettings); break;
    case DiffCopyPath: tip=tr(Text::JsonCopyPath); break;
    case DiffOriginal: tip=tr(Text::JsonOriginal); break;
    case DiffExport: tip=tr(Text::DiffExportTitle); break;
    case DiffBlock: tip=tr(Text::DiffByBlock); break;
    case DiffList: tip=tr(Text::DiffListTitle); break;
    case DiffSelect:
        if (!scanning && !diffDirty && diffView.current>=0) tip=diffSummary(hits[hover].index);
        break;
    case DiffChapter: tip=tr(hits[hover].index<0?Text::DiffBackPage:Text::DiffNextPage); break;
    case DiffSkip: tip=tr(hits[hover].index<0?Text::DiffBackChange:Text::DiffNextChange); break;
    case DiffOpen: tip=tr(Text::DiffLocal); break;
    case DiffSwap: tip=tr(Text::SwapViews); break;
    case DiffBytes: tip=tr(Text::DiffDetail); break;
    case DiffApply: tip=tr(hits[hover].index%2?Text::DiffTakeLeft:Text::DiffTakeRight); break;
    case DiffModeMenu: tip=tr(Text::DiffMode); break;
    case DiffSave: tip=tr(diffView.formatted?Text::JsonSaveSource:hits[hover].index?Text::DiffSaveRight:Text::DiffSaveLeft); break;
    case DiffFind: tip=tr(Text::DiffFind); break;
    case DiffPage: tip=tr(hits[hover].index<0?Text::DiffPagePrev:Text::DiffPageNext); break;
    case PickRoot:
    case PickRight: {
        const bool right=action==PickRight;
        tip=(right?report->right:report->root).native();
        if (tool==Tool::Space) tip=tr(Text::ChooseScan);
        if (tool==Tool::TextDiff && tip.empty()) tip=tr(right?Text::PickRightFile:Text::PickLeftFile);
        break;
    }
    default: tip.clear();
    }
}

void Window::showTool(Tool next,Path left,Path right) {
    if (tool==next && !left.empty()) {
        if (tool==Tool::TextDiff && !discardDiff()) return;
        return beginReport(left,right);
    }
    if (tool==next) return;
    networkRequest.reset();
    if (next==Tool::Compare && left.empty()) {
        right=dual?panes[1].current().path:chooseFolder(hwnd,tr(Text::RightPrompt));
        if (right.empty()) return;
        if (isRemote(panes[0].current().path) && isRemote(right)) return showError(hwnd,tr(Text::RemoteLocal));
        quickCompare=false;
        exclusions.clear();
    }
    if (next==Tool::TextDiff && !diffDraft && tool==Tool::Browse && left.empty() && right.empty()) {
        for (int i=0;i<=int(dual);++i) {
            auto& p=panes[i];
            if (isRemote(p.current().path) || ListView_GetSelectedCount(p.list)>2) continue;
            const auto files=p.selected(true);
            if (files.size()==2 && i==active) {
                left=files[0];
                right=files[1];
                break;
            }
            if (files.size()==1) (i?right:left)=files.front();
        }
    }
    if (next==Tool::Space) {
        if (left.empty()) left=places.front().path;
        if (isRemote(left)) return showError(hwnd,tr(Text::RemoteUnsupported));
    }
    const bool fromComputer=tool==Tool::Computer && next==Tool::Browse;
    firstBrowsePaint=fromComputer && animate;
    navigationTick=firstBrowsePaint?animationTime():0;
    if (fromComputer) {
        KillTimer(hwnd,35);
        if (launchMotion.duration) finishLaunch(true);
        pressMotion={};
    }
    if (tool==Tool::Shell) closeShell();
    if (tool==Tool::Browse) {
        paired=false;
        for (int i=0;i<=int(dual);++i) {
            panes[i].remember();
            panes[i].stop();
            KillTimer(hwnd,10+i);
        }
        KillTimer(hwnd,20);
        stopMedia();
        detail.reset();
    }
    previousHover=-1;
    hover=-1;
    resetTabInteraction();
    hint(ShowTool);
    if (tool==Tool::TextDiff) {
        KillTimer(hwnd,33);
        KillTimer(hwnd,34);
        if (diffView.unsaved) {
            KillTimer(hwnd,30);
            diffView.filter=reportFilter;
            diffView.comparing=std::exchange(scanning,false);
            for (auto edit:diffEdit) ShowWindow(edit,SW_HIDE);
            diffDraft=std::move(report);
        }
        if (!diffView.unsaved) {
            diffDirty=0;
            diffView={};
            for (auto& edit:diffEdit) DestroyWindow(std::exchange(edit,nullptr));
        }
    }
    if (tool==Tool::Space) {
        ListView_SetItemCount(results,0);
        spaceFiles.clear();
        spaceGroup=-1;
        threshold=0;
        if (spaceAddress) ShowWindow(spaceAddress,SW_HIDE);
        spacePlot=spaceOrigin={};
        spaceReturn.clear();
        spaceMarks.clear();
        spaceLevels.clear();
        spaceVisits.clear();
        spaceHot=spacePressed=-1;
        spaceMotion=spaceHover=spaceNumber=graphMotion={};
    }
    sidebarFocus=false;
    cardCursor=-1;
    revealTree.clear();
    tool=next;
    if (tool==Tool::TextDiff && diffDraft) {
        KillTimer(hwnd,30);
        ListView_SetItemCount(results,0);
        rowIndex.clear();
        releaseReport();
        report=std::move(diffDraft);
        reportFilter=diffView.filter;
        filterFrom=0;
        scanning=diffView.comparing;
        if (scanning) SetTimer(hwnd,30,100,nullptr);
        if (diffDirty && !diffView.manual) SetTimer(hwnd,33,180,nullptr);
        layout();
        SetFocus(diffEdit[diffView.side]);
        return;
    }
    if (tool==Tool::TextDiff) {
        static_cast<DiffSettings&>(diffView)=diffSettings;
        diffView.details=diffView.options.mode==DiffMode::Bytes;
    }
    reportFilter=0;
    filterFrom=0;
    if (tool==Tool::Browse || tool==Tool::Computer || tool==Tool::Shell) {
        KillTimer(hwnd,30);
        ListView_SetItemCount(results,0);
        rowIndex.clear();
        releaseReport();
        if (tool==Tool::Shell) return layout();
        if (tool==Tool::Computer) {
            computerScroll=0;
            if (ejecting.empty() && (!firstFrame || liveWindows.size()>1)) refreshDrives();
            layout();
            SetFocus(hwnd);
            return;
        }
        panes[0].width=0;
        for (int i=0;i<=int(dual);++i) {
            panes[i].entering=true;
            start(i);
        }
        SetFocus(pane().list);
        return;
    }
    const auto& root=tool==Tool::Compare?panes[0].current().path:tab().path;
    beginReport(left.empty() && tool!=Tool::TextDiff?root:left,right);
    layout();
    if (tool==Tool::TextDiff) {
        SetFocus(diffEdit[report->hasText(0) && !report->hasText(1)]);
        return;
    }
    SetFocus(results);
}

void Window::releaseReport() {
    if (!report) return;
    if (report->tool==Tool::Space) {
        stopSpaceSelection();
        if (skippedDialog) EndDialog(std::exchange(skippedDialog,nullptr),IDCANCEL);
        std::erase(spaceWindows,this);
    }
    if (scanning) {
        const auto next=std::ranges::find(spaceWindows,report,&Window::report);
        if (next==spaceWindows.end()) report->cancelled=true;
        report->spaceTarget=next==spaceWindows.end()?nullptr:(*next)->hwnd;
    }
    scanning=false;
    report.reset();
}

bool Window::discardDiff(unsigned sides) const {
    return !(diffView.unsaved&sides) ||
        MessageBoxW(hwnd,tr(Text::DiffDiscard),L"Wclar",MB_ICONQUESTION|MB_YESNO|MB_DEFBUTTON2)==IDYES;
}

void Window::compareEdits(bool reload,int picked,Path file) {
    if (picked>=0 && !discardDiff(1u<<picked)) return;
    KillTimer(hwnd,33);
    const bool formatted=diffView.formatted;
    if (formatted) jsonView(false);
    if (picked>=0) diffView.anchor=-1;
    if (picked<0 && !formatted && !scanning && report->text && diffView.current>=0) {
        const auto& change=report->text->changes[diffView.current];
        diffView.anchor=change.part[diffView.side].start;
    }
    Path paths[]{report->root,report->right};
    auto inputs=report->inputs;
    for (int side=0;side<2;++side) {
        if (side==picked) {
            diffView.unsaved&=~(1u<<side);
            diffView.source[side].clear();
            paths[side]=std::move(file);
            inputs[side].reset();
            diffView.files[side].reset();
            loadDiff(side,L"");
            continue;
        }
        if (diffDirty&(1u<<side)) {
            paths[side].clear();
            auto value=controlText(diffEdit[side]);
            inputs[side]=std::make_shared<const wstring>(std::move(value));
            continue;
        }
        if (reload && !paths[side].empty()) inputs[side].reset();
    }
    diffDirty=0;
    if (picked>=0) reportFilter=0;
    beginReport(std::move(paths[0]),std::move(paths[1]),false,std::move(inputs),-1,!reload && (!diffView.book || diffView.book->preview));
}

std::shared_ptr<Analysis> Window::startProfile(bool background,bool force) {
    auto job=std::make_shared<Analysis>();
    job->tool=Tool::Space;
    job->root=places.front().path;
    job->hidden=hidden;
    job->profile=std::make_shared<ProfileScan>();
    job->profile->file=data/L"space.cache";
    job->profile->background=background;
    job->profile->force=force;
    if (!background) job->spaceTarget=hwnd;
    std::thread([job]{job->run();}).detach();
    return job;
}

void Window::beginReport(Path root,Path right,bool forceSpace,TextComparison::Inputs inputs,int page,bool previewLarge) {
    KillTimer(hwnd,30);
    if (tool==Tool::TextDiff && diffView.formatted) jsonView(false);
    const auto previous=tool==Tool::TextDiff && !scanning && report && report->text &&
        !report->cancelled && report->issue.empty()?report:nullptr;
    ListView_SetItemCount(results,0);
    releaseReport();
    rowIndex.clear();
    spaceFiles.clear();
    cachedSpace=false;
    countedFolders=totalFolders=0;
    if (tool==Tool::Space) {
        spaceHot=spacePressed=-1;
        spaceHotCount=1;
        scanSeconds=0;
        spaceLevels.clear();
        while (!spaceVisits.empty() && root!=spaceVisits.back().folder.parent_path() &&
               !under(root,spaceVisits.back().folder)) spaceVisits.pop_back();
        spaceFrom=0;
        spaceMarks.clear();
        spaceWindows.push_back(this);
        for (const auto peer:spaceWindows) {
            if (!peer->scanning || peer->report->superseded || peer->report->hidden!=hidden) continue;
            if (forceSpace && under(peer->report->root,root)) {
                peer->report->superseded=true;
                continue;
            }
            if (!peer->report->matchesSpace(root,hidden)) continue;
            report=peer->report;
            scanning=true;
            scanStarted=peer->scanStarted;
            scanSeconds=peer->scanSeconds;
            countedFolders=peer->countedFolders;
            totalFolders=peer->totalFolders;
            displaySpace(false);
            refreshReport();
            SetTimer(hwnd,30,100,nullptr);
            return;
        }
        if (forceSpace) {
            std::erase_if(spacePrefetch,[&](const auto& previous) {
                return under(previous->root,root) || under(root,previous->root);
            });
        }
        const bool home=!places.empty() && data.parent_path()==places.front().path &&
            !_wcsicmp(root.c_str(),places.front().path.c_str());
        if (home) {
            for (auto window:liveWindows) KillTimer(window->hwnd,114);
            if (warmSpace && (forceSpace || !warmSpace->matchesSpace(root,hidden))) {
                warmSpace->cancelled=true;
                warmSpace->profile->activate();
                warmSpace.reset();
            }
            report=warmSpace?std::move(warmSpace):startProfile(false,forceSpace);
            report->spaceTarget=hwnd;
            report->profile->activate();
            scanning=true;
            scanStarted=GetTickCount64();
            SetTimer(hwnd,30,100,nullptr);
            refreshReport();
            return;
        }
        if (!forceSpace) {
            const auto matches=[&](const auto& previous){return previous->matchesSpace(root,hidden);};
            const auto child=std::ranges::find_if(spacePrefetch,matches);
            if (child!=spacePrefetch.end()) {
                report=std::move(*child);
                spacePrefetch.erase(child);
                rememberSpace();
            }
            const auto saved=std::ranges::find_if(spaceHistory,matches);
            if (saved!=spaceHistory.end()) {
                report=*saved;
                std::rotate(spaceHistory.begin(),saved,saved+1);
            }
        }
        if (report) {
            cachedSpace=true;
            play(graphMotion,550);
            play(spaceNumber,430);
            play(spaceMotion,220);
            displaySpace(false);
            if (ListView_GetItemCount(results)) enterList(results);
            refreshReport();
            return;
        }
    }
    report=std::make_shared<Analysis>();
    report->tool=tool;
    report->root=std::move(root);
    report->right=std::move(right);
    report->hidden=hidden;
    if (tool==Tool::TextDiff) {
        diffView.load.reset();
        if (page>=0) report->book=diffView.book;
        report->page=page;
        report->previewLarge=previewLarge;
        if (!diffView.book) report->previousDiff=previous;
        report->inputs=std::move(inputs);
        report->options=diffView.options;
        report->files=diffView.files;
        diffView.current=-1;
        const bool loadFile=(!report->root.empty() && !report->inputs[0]) || (!report->right.empty() && !report->inputs[1]);
        if (!loadFile && !report->inputs[0] && !report->inputs[1]) {
            report->previousDiff.reset();
            return applyDiff();
        }
    }
    if (tool==Tool::Compare) {
        report->quick=quickCompare;
        report->exclude=exclusions;
    }
    if (tool==Tool::Tags) {
        for (const auto& [path,records]:tags) {
            const auto mask=tagMask(path);
            if (mask && (tagFilter==allTags || (mask&(1u<<tagFilter)))) report->rows.push_back({path});
        }
    }
    scanning=true;
    displayedScanned=displayedChecked=0;
    if (tool==Tool::Space) report->spaceTarget=hwnd;
    scanStarted=GetTickCount64();
    std::thread([job=report,window=hwnd] {
        job->run();
        if (job->tool==Tool::TextDiff) PostMessageW(window,DiffReady,reinterpret_cast<WPARAM>(job.get()),0);
    }).detach();
    SetTimer(hwnd,30,100,nullptr);
    refreshReport();
}

void Window::refreshReport() {
    const RECT area{content.left,0,content.right,content.bottom+px(32)};
    InvalidateRect(hwnd,&area,FALSE);
}

void Window::displayRows() {
    ListView_SetItemCount(results,0);
    rowIndex.clear();
    if (tool==Tool::TextDiff) {
        if (!report->cancelled && report->text) {
            const auto& diff=*report->text;
            const bool paged=bool(diffView.book);
            diffView.book=report->book;
            diffView.chapter=std::max(0,report->page);
            for (int side=0;side<2;++side) {
                diffView.origin[side]=diffView.lineBase[side]=0;
                if (report->book) {
                    const auto start=report->book->starts[report->page][side];
                    diffView.origin[side]=start.raw;
                    diffView.lineBase[side]=start.line;
                    diffView.source[side]=side?report->right:report->root;
                    if (diff.content[side]) loadDiff(side,*diff.content[side]);
                    continue;
                }
                if (paged && report->inputs[side]) loadDiff(side,*report->inputs[side]);
                if (!diff.content[side]) continue;
                report->inputs[side]=diff.content[side];
                diffView.files[side]=diff.json && report->issue.empty()?diff.json->sources[side]:diff.files[side];
                diffView.source[side]=side?report->right:report->root;
                loadDiff(side,*diff.content[side],diffView.files[side].get());
            }
            if (diff.json && report->issue.empty()) jsonView(true);
            if (paged!=bool(diffView.book)) layoutDiff();
            if (diff.changes.empty()) reportFilter=0;
        }
        diffView.load.reset();
        applyDiff();
        if (report->cancelled || !report->issue.empty()) diffView.jump.clear();
        if (!report->cancelled && report->text && report->text->json) {
            if (diffView.current>=0) selectChange(diffView.current,true);
        }
        if (!diffView.jump.empty()) return jumpDiff(std::exchange(diffView.jump,{}));
        if (diffView.book && diffView.current>=0) selectChange(diffView.current,true);
        return;
    }
    for (size_t i=0;i<report->rows.size();++i) {
        const auto diff=report->rows[i].difference;
        if (reportFilter==1 && diff==Difference::Equal) continue;
        if (reportFilter==2 && diff!=Difference::Left) continue;
        if (reportFilter==3 && diff!=Difference::Right) continue;
        if (reportFilter==4 && diff!=Difference::Equal) continue;
        rowIndex.push_back(i);
    }
    if (!rowIndex.empty()) enterList(results);
    ListView_SetItemCount(results,int(rowIndex.size()));
    refreshReport();
}

void Window::layoutTool() {
    const auto name=tool==Tool::Shell?shellTitle():wstring(tr(titles[int(tool)]));
    const auto title=name+L"  —  Wclar";
    if (controlText(hwnd)!=title) SetWindowTextW(hwnd,title.c_str());
    if (tool==Tool::Shell) {
        ShowWindow(results,SW_HIDE);
        RECT area{content.left+px(8),px(110),content.right-px(8),content.bottom};
        browser->SetRect(nullptr,area);
        return;
    }
    if (tool==Tool::Computer) {
        ShowWindow(results,SW_HIDE);
        return;
    }
    reportY=px(tool==Tool::Space?264:198);
    if (tool==Tool::Tags) reportY=px(132);
    const int span=content.right-content.left-px(32);
    if (tool==Tool::TextDiff) return layoutDiff();
    const bool showChart=tool==Tool::Space && !spaceCompact && span>=px(780) && content.bottom-reportY>=px(274);
    const int chart=showChart?std::min(span*53/100,span-px(fileRanking()?466:404)):0;
    const int width=span-chart;
    if (tool==Tool::Space) {
        spacePathBox={content.left+px(60),px(66),content.right-px(131),px(101)};
        if (spaceAddress) {
            SendMessageW(spaceAddress,WM_SETFONT,WPARAM(font),FALSE);
            MoveWindow(spaceAddress,spacePathBox.left+px(4),px(73),spacePathBox.right-spacePathBox.left-px(8),px(22),TRUE);
        }
        spacePlot=showChart?RECT{content.left+px(16),reportY,content.left+chart,content.bottom-px(10)}:RECT{};
        arrangeSpace();
    }
    MoveWindow(results,content.left+px(16)+chart,reportY,width,content.bottom-reportY,TRUE);
    const int available=width-px(20);
    const bool stats=tool==Tool::Compare || tool==Tool::Space;
    const int last=stats?px(110):std::max(px(132),available*40/100);
    int sizes[]{available-last-px(202),px(98),px(104),last};
    const auto* headers=columns[int(tool)];
    if (tool==Tool::Space) {
        static constexpr Text files[]{Text::Name,Text::Size,Text::Modified,Text::ParentFolder};
        static constexpr Text types[]{Text::Type,Text::SpaceMeasured,Text::SpaceShare,Text::SpaceLargestName};
        static constexpr Text review[]{Text::SpaceReview,Text::SpaceMeasured,Text::SpaceShare,Text::SpaceRule};
        if (reportFilter==2) headers=types;
        if (reportFilter==3) headers=review;
        if (fileRanking()) headers=files;
        sizes[1]=px(114);
        sizes[2]=px(fileRanking()?165:86);
        if (reportFilter>=2 && !fileRanking() && available>=px(700)) sizes[2]=px(160);
        sizes[3]=(available-sizes[1]-sizes[2])*(reportFilter==3 && !fileRanking()?55:45)/100;
        if (showChart) {
            sizes[1]=px(98);
            sizes[2]=px(fileRanking()?148:79);
            const int extra=available-px(fileRanking()?495:428);
            sizes[3]=extra>=px(110)?extra:0;
        }
        sizes[0]=available-sizes[1]-sizes[2]-sizes[3];
    }
    for (int i=0;i<4;++i) {
        LVCOLUMNW col{LVCF_TEXT|LVCF_WIDTH};
        col.pszText=const_cast<LPWSTR>(tr(headers[i]));
        col.cx=sizes[i];
        col.mask|=LVCF_FMT;
        col.fmt=tool==Tool::Space && (i==1 || (i==2 && !fileRanking()))?LVCFMT_RIGHT:LVCFMT_LEFT;
        ListView_SetColumn(results,i,&col);
    }
    ListView_SetExtendedListViewStyleEx(results,LVS_EX_INFOTIP,tool==Tool::Space?LVS_EX_INFOTIP:0);
    ShowWindow(results,SW_SHOWNA);
}


void Window::drawTool(HDC dc) {
    const int left=content.left+px(16), right=content.right-px(16);
    const int width=right-left;
    glass(dc,{left,px(10),left+px(116),px(48)},Material::Glass);
    if (tool==Tool::Shell) {
        const auto back=shellPage==RecyclePage?ShellBack:ShowTool;
        button(dc,{left,px(10),left+px(116),px(48)},back,active,int(shellReturn),L"\uE72B",tr(Text::BackToFiles));
        const bool network=shellPage==NetworkPage;
        label(dc,{left+px(130),0,right-px(network?310:124),px(58)},shellTitle(),titleFont,ink);
        if (network) button(dc,{right-px(306),px(10),right-px(132),px(48)},NetworkPlaces,active,0,L"\uE840",tr(Text::NetworkPlaces));
        int x=left;
        const auto item=[&](Command cmd,Text text,LPCWSTR icon,int size) {
            button(dc,{x,px(62),x+px(size),px(102)},cmd,active,0,icon,tr(text));
            x+=px(size+4);
        };
        item(ShellRefresh,Text::Refresh,L"\uE72C",94);
        if (shellPage!=RecyclePage) {
            item(ZipCopy,Text::CopyTo,L"\uE8C8",120);
            if (shellPage==NetworkPage) {
                item(UsePane,Text::UsePane,L"\uE8B7",146);
                item(MapDrive,Text::MapDrive,L"\uE8CE",std::min(192,MulDiv(right-x,96,dpi)));
            }
            return;
        }
        if (!archivePath.empty()) {
            item(ZipCopy,Text::ExtractSelected,L"\uE8B7",192);
            return;
        }
        item(BinRestore,Text::RestoreItems,L"\uE777",94);
        item(BinDelete,Text::DeleteForever,L"\uE74D",156);
        item(BinEmpty,Text::EmptyBin,L"\uE894",156);
        return;
    }
    button(dc,{left,px(10),left+px(116),px(48)},ShowTool,active,0,L"\uE72B",tr(Text::BackToFiles));
    const int edge=content.right-px(142);
    const bool tagged=tool==Tool::Tags;
    const bool colored=tagged && tagFilter!=allTags;
    if (colored) tagDot(dc,left+px(140),px(29),px(18),tagFilter);
    const bool compare=tool==Tool::Compare;
    const bool compactHeader=(compare || tool==Tool::TextDiff) && width<px(650);
    const int scanWidth=px(compactHeader?40:108);
    const int titleRight=edge-scanWidth-px(compare?110:tool==Tool::TextDiff?58:8);
    if (compare)
        button(dc,{left+px(120),px(10),titleRight,px(48)},CompareOptions,active,0,L"\uE713",
               tr(quickCompare?Text::QuickCompare:Text::DeepCompare));
    if (!compare) label(dc,{left+px(colored?158:130),0,titleRight,px(58)},tr(tagged?tagNames[tagFilter]:titles[int(tool)]),titleFont,ink);
    if (tool==Tool::Computer) {
        button(dc,{edge-px(108),px(10),edge,px(48)},RefreshDrives,active,0,L"\uE72C",tr(Text::Refresh));
        return drawComputer(dc);
    }
    const auto& job=*report;
    if (tool==Tool::TextDiff) return drawDiff(dc);
    const auto selected=ListView_GetSelectedCount(results);
    const auto scanLabel=tagged?tr(Text::Refresh):tr(Text::Rescan);
    const auto scanTitle=scanning?tr(Text::Stop):scanLabel;
    button(dc,{edge-scanWidth,px(10),edge,px(48)},scanning?CancelScan:ScanAgain,active,0,
           scanning?L"\uE711":L"\uE72C",compactHeader?L"":scanTitle);
    if (tool==Tool::Space) return drawSpace(dc);
    int y=px(66);
    if (!tagged) {
        const int mid=left+width/2;
        const int pathEnd=compare?mid-px(4):right;
        button(dc,{left,y,pathEnd,y+px(38)},PickRoot,active,0,L"\uE8B7",
            (compare?tr(Text::Left):L"")+job.root.wstring());
        if (compare) button(dc,{mid+px(4),y,right,y+px(38)},PickRight,active,0,L"\uE8B7",tr(Text::Right)+job.right.wstring());
        y=px(122);
    }
    int x=left;
    const auto action=[&](Command cmd,LPCWSTR name,int size,bool enabled) {
        button(dc,{x,y,x+px(size),y+px(34)},cmd,active,0,L"",name,false,enabled);
        x+=px(size+8);
    };
    const bool ready=!scanning && !job.cancelled && job.issue.empty();
    if (tagged) {
        action(OpenTagged,tr(Text::Open),82,selected==1);
        action(LocateItem,tr(Text::Reveal),148,selected==1);
        action(EditTags,tr(Text::EditTags),110,selected);
        action(RemoveTag,tr(colored?Text::RemoveTag:Text::ClearTags),118,selected);
    }
    if (tool==Tool::Compare) {
        button(dc,{titleRight+px(8),px(10),edge-scanWidth-px(8),px(48)},SyncFolders,active,0,L"\uE895",
               tr(Text::SyncFolders),false,ready && job.differences && !rowIndex.empty());
        const bool wide=width>=px(640);
        const int slot=px(wide?86:67);
        glass(dc,{x,y,x+slot*5,y+px(34)},Material::Input);
        const int position=x+int(slot*(filterFrom+(reportFilter-filterFrom)*filterMotion.value));
        glass(dc,{position,y,position+slot,y+px(34)},Material::Active);
        int i=0;
        for (auto name:{tr(Text::All),tr(Text::Changed),tr(Text::LeftOnly),tr(Text::RightOnly),tr(Text::Equal)}) {
            button(dc,{x,y,x+slot,y+px(34)},FilterReport,active,i,L"",name,i==reportFilter,ready);
            x+=slot;
            ++i;
        }
        x+=px(10);
        const auto row=selected==1?&job.rows[rowIndex[ListView_GetNextItem(results,-1,LVNI_SELECTED)]]:nullptr;
        action(LocateItem,tr(Text::LocateLeft),wide?84:75,row && !row->path.empty());
        action(LocateRight,tr(Text::LocateRight),wide?84:75,row && !row->other.empty());
    }
    wstring status;
    if (scanning) {
        status=job.cancelled?tr(Text::Stopping):tr(Text::Scanned)+to_wstring(job.scanned.load())+tr(Text::Items);
        if (job.checked) status+=tr(Text::Verifying)+to_wstring(job.checked.load())+tr(Text::FileCount);
    }
    if (!scanning && job.cancelled) status=tr(Text::ScanStopped);
    if (!scanning && !job.cancelled && !job.issue.empty()) status=job.issue;
    if (ready) {
        if (tagged && rowIndex.empty()) status=tr(Text::TagsEmpty);
        if (tool==Tool::Compare) status=to_wstring(job.differences)+tr(Text::DiffCount)+
            to_wstring(job.rows.size()-job.differences)+tr(Text::SameCount);
        if (job.skipped) status+=tr(Text::SkippedCount)+to_wstring(job.skipped)+tr(Text::Items);
    }
    label(dc,{left,y+px(36),right,reportY},status,font,muted);
    fill(dc,{content.left,content.bottom,content.right,content.bottom+1},line);
    const auto footer=to_wstring(rowIndex.size())+tr(Text::ItemsSelected)+to_wstring(selected)+tr(Text::Items);
    label(dc,{left,content.bottom,right,content.bottom+px(32)},footer,captionFont,muted);
}

LRESULT Window::toolNotify(NMHDR* header) {
    if (tool==Tool::Space) return spaceNotify(header);
    if (tool==Tool::TextDiff) return 0;
    if (header->code==NM_CUSTOMDRAW) {
        auto& draw=*reinterpret_cast<NMLVCUSTOMDRAW*>(header);
        const auto result=styleRows(draw);
        if (draw.nmcd.dwDrawStage==(CDDS_SUBITEM|CDDS_ITEMPREPAINT) && draw.iSubItem==1) {
            const auto& row=report->rows[rowIndex[draw.nmcd.dwItemSpec]];
            if (row.difference!=Difference::Equal) draw.clrText=ink;
        }
        return result;
    }
    if (header->code==LVN_ITEMCHANGED || header->code==LVN_ODSTATECHANGED) {
        const RECT controls{content.left,px(60),content.right,reportY};
        InvalidateRect(hwnd,&controls,FALSE);
    }
    if (tool==Tool::Tags && header->code==NM_RCLICK) {
        auto point=reinterpret_cast<NMITEMACTIVATE*>(header)->ptAction;
        ClientToScreen(results,&point);
        tagMenu(point,true);
        return 0;
    }
    if (header->code==NM_DBLCLK && reinterpret_cast<NMITEMACTIVATE*>(header)->iItem>=0)
        toolCommand(tool==Tool::Tags?OpenTagged:LocateItem,0);
    if (header->code!=LVN_GETDISPINFOW) return 0;
    auto& item=reinterpret_cast<NMLVDISPINFOW*>(header)->item;
    const auto& row=report->rows[rowIndex[item.iItem]];
    const auto& path=row.path.empty()?row.other:row.path;
    if (item.mask&LVIF_IMAGE) item.iImage=rowImage(path,row.attributes);
    if (!(item.mask&LVIF_TEXT)) return 0;
    wstring value;
    const bool tagged=tool==Tool::Tags;
    switch (item.iSubItem) {
    case 0:
        value=tool==Tool::Compare?path.lexically_relative(row.path.empty()?report->right:report->root).wstring():
            path.has_filename()?path.filename().wstring():path.native();
        break;
    case 1:
        if (tool==Tool::Compare) value=tr(differences[int(row.difference)]);
        if (tagged) value=row.difference==Difference::Unreadable?tr(Text::Unavailable):typeName(path,row.attributes);
        break;
    case 2:
        if (row.path.empty() || (tagged && row.difference==Difference::Unreadable)) break;
        if (tool==Tool::Tags && row.directory()) break;
        value=row.directory()?tr(Text::Folder):formatSize(row.size);
        break;
    case 3:
        if (tagged) value=path.parent_path().wstring();
        if (tool==Tool::Compare && !row.other.empty()) {
            const bool dir=row.difference==Difference::Type?!row.directory():row.directory();
            value=dir?tr(Text::Folder):formatSize(row.second);
        }
        break;
    }
    lstrcpynW(item.pszText,value.c_str(),item.cchTextMax);
    return 0;
}


vector<Path> Window::toolSelection(bool right) const {
    vector<Path> paths;
    for (int i=ListView_GetNextItem(results,-1,LVNI_SELECTED);i>=0;i=ListView_GetNextItem(results,i,LVNI_SELECTED)) {
        if (tool==Tool::Space && fileRanking()) {
            paths.push_back(spaceFiles[i]->path);
            continue;
        }
        if (tool==Tool::Space && reportFilter!=0) continue;
        const auto& row=report->rows[rowIndex[i]];
        paths.push_back(right || row.path.empty()?row.other:row.path);
    }
    return paths;
}

void Window::scheduleTags() {
    if ((tags.empty() && pins.empty()) || liveWindows.empty()) return;
    SetTimer(liveWindows.front()->hwnd,83,450,nullptr);
}

static Path resolveTag(const Path& root,Bytes id) {
    constexpr auto share=FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE;
    const auto directory=CreateFileW(root.c_str(),FILE_READ_ATTRIBUTES,share,nullptr,OPEN_EXISTING,
                                     FILE_FLAG_BACKUP_SEMANTICS,nullptr);
    if (directory==INVALID_HANDLE_VALUE) return {};
    FILE_ID_DESCRIPTOR descriptor{};
    descriptor.dwSize=sizeof(descriptor);
    descriptor.Type=FileIdType;
    descriptor.FileId.QuadPart=id;
    const auto file=OpenFileById(directory,&descriptor,FILE_READ_ATTRIBUTES,share,nullptr,
                                 FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT);
    CloseHandle(directory);
    if (file==INVALID_HANDLE_VALUE) return {};
    wstring path(32768,L'\0');
    const auto length=GetFinalPathNameByHandleW(file,path.data(),DWORD(path.size()),VOLUME_NAME_DOS);
    CloseHandle(file);
    if (!length || length>=path.size()) return {};
    path.resize(length);
    if (path.starts_with(L"\\\\?\\")) path.erase(0,4);
    if (StrStrIW(path.c_str(),L"\\$Recycle.Bin\\")) return {};
    return path;
}

void Window::reviewTags() {
    if (tags.empty() && pins.empty()) return;
    if (tagReview || std::ranges::any_of(liveWindows,[](Window* w){return bool(w->transfer);})) {
        scheduleTags();
        return;
    }
    std::map<Path,DWORD,PathOrder> volumes;
    for (const auto& drive:drives) {
        if (!drive.volume->ready || !drive.volume->serial || drive.volume->kind==DRIVE_REMOTE) continue;
        volumes.emplace(drive.path,drive.volume->serial);
    }
    tagReview=std::make_shared<TagReview>();
    tagReview->before=tags;
    tagReview->pins=pins;
    tagReview->ids=pinIDs;
    std::thread([work=tagReview,volumes=std::move(volumes),hints=std::move(tagRenames),window=hwnd] {
        SetThreadPriority(GetCurrentThread(),THREAD_MODE_BACKGROUND_BEGIN);
        SetThreadErrorMode(SEM_FAILCRITICALERRORS,nullptr);
        const auto resolve=[&](const Path& path,FileTag& tag)->Path {
            Path hinted;
            if (!hints.empty()) {
                for (auto parent=path;parent.has_relative_path();parent=parent.parent_path()) {
                    const auto moved=hints.find(parent);
                    if (moved==hints.end()) continue;
                    hinted=moved->second;
                    if (parent!=path) hinted/=path.lexically_relative(parent);
                    break;
                }
            }
            auto drive=volumes.find(path.root_path());
            if (tag.serial && (drive==volumes.end() || drive->second!=tag.serial)) {
                const auto sameVolume=[&](const auto& volume){return volume.second==tag.serial;};
                if (std::ranges::count_if(volumes,sameVolume)!=1) return path;
                drive=std::ranges::find_if(volumes,sameVolume);
            }
            if (drive==volumes.end()) return !tag.serial && !hinted.empty()?hinted:path;
            const auto next=drive->first/path.relative_path();
            DWORD serial{};
            Bytes id{};
            if (!hinted.empty() && hinted.root_name()==next.root_name() && !StrStrIW(hinted.c_str(),L"\\$Recycle.Bin\\") &&
                identity(hinted,serial,id) && drive->second==serial &&
                (!tag.id || id==tag.id || GetFileAttributesW(next.c_str())==INVALID_FILE_ATTRIBUTES)) {
                tag={tag.mask,serial,id};
                return hinted;
            }
            const bool found=identity(next,serial,id);
            if (found && serial==drive->second && (!tag.id || tag.id==id)) {
                tag={tag.mask,serial,id};
                return next;
            }
            if (!tag.id) return next;
            const auto moved=resolveTag(drive->first,tag.id);
            tag.replaced=found;
            if (moved.empty() || !identity(moved,serial,id) || serial!=tag.serial || id!=tag.id) return next;
            tag.replaced=false;
            return moved;
        };
        for (const auto& [path,records]:work->before) {
            if (work.use_count()==1) return;
            for (auto tag:records) {
                const auto next=resolve(path,tag);
                work->after[next].push_back(tag);
            }
        }
        for (const auto& path:work->pins) {
            if (work.use_count()==1) return;
            const auto old=work->ids.find(path);
            auto file=old==work->ids.end()?FileTag{}:old->second;
            const auto next=resolve(path,file);
            work->updated.push_back(next);
            if (file.serial) work->resolved.emplace(next,file);
        }
        work->ready=true;
        PostMessageW(window,TagsReviewed,0,0);
    }).detach();
}

void Window::finishTags() {
    if (!tagReview || !tagReview->ready) return;
    const auto work=std::move(tagReview);
    if (work->pins==pins && work->ids==pinIDs && (work->pins!=work->updated || work->ids!=work->resolved)) {
        pins=std::move(work->updated);
        pinIDs=std::move(work->resolved);
        saveSettings(L"pinPaths");
    }
    if (work->before==work->after) return;
    saveSettings(L"tags",{},[&] {
        if (tags!=work->before) {
            scheduleTags();
            return false;
        }
        tags=std::move(work->after);
        return true;
    });
    refreshTagSearch();
    for (auto& p:panes) InvalidateRect(p.list,nullptr,FALSE);
    if (tool==Tool::Tags) beginReport(tab().path);
}

void Window::updateTagPaths(const Changes& changes,bool reverse) {
    if (changes.empty() || (tags.empty() && pins.empty())) return;
    std::unordered_map<wstring,Path> moved;
    for (const auto& change:changes) {
        const auto& from=reverse?change.after:change.before;
        moved.emplace(lower(from.native()),reverse?change.before:change.after);
    }
    bool pinsChanged=false;
    PinIDs identities;
    for (auto& pin:pins) {
        const auto old=pinIDs.find(pin);
        for (auto parent=pin;parent.has_relative_path();parent=parent.parent_path()) {
            const auto found=moved.find(lower(parent.native()));
            if (found==moved.end()) continue;
            if (found->second.empty() || pinUnavailable(pin)) break;
            const auto suffix=parent==pin?Path{}:pin.lexically_relative(parent);
            pin=found->second;
            if (!suffix.empty()) pin/=suffix;
            pinsChanged=true;
            break;
        }
        if (old!=pinIDs.end() && old->first.root_name()==pin.root_name()) identities.emplace(pin,old->second);
    }
    if (pinsChanged) {
        pinIDs=std::move(identities);
        saveSettings(L"pinPaths");
        scheduleTags();
    }
    if (tags.empty()) return;
    saveSettings(L"tags",{},[&] {
        TagMap updated;
        bool changed=false;
        for (const auto& [path,records]:tags) {
            auto next=path;
            for (auto parent=path;parent.has_relative_path();parent=parent.parent_path()) {
                const auto found=moved.find(lower(parent.native()));
                if (found==moved.end()) continue;
                changed=true;
                next=found->second;
                if (!next.empty() && parent!=path) next/=path.lexically_relative(parent);
                break;
            }
            const auto serial=tagVolume(path);
            for (auto record:records) {
                if (record.serial && record.serial!=serial) {
                    updated[path].push_back(record);
                    continue;
                }
                if (next.empty()) continue;
                if (path.root_name()!=next.root_name()) {
                    record.serial=tagVolume(next);
                    record.id=0;
                }
                updated[next].push_back(record);
            }
        }
        if (!changed) return false;
        tags=std::move(updated);
        return true;
    });
    if (tool==Tool::Tags) beginReport(tab().path);
}

Job planSync(const Analysis& report,const vector<size_t>& rows,bool toRight,bool replace) {
    Job job{Copy,{},toRight?report.right:report.root};
    job.remoteRevision=report.remoteRevision;
    job.sync=std::make_shared<FolderSync>();
    auto& plan=*job.sync;
    plan.root=toRight?report.root:report.right;
    const auto missing=toRight?Difference::Left:Difference::Right;
    std::unordered_set<wstring> conflicts;
    for (const auto& row:report.rows) {
        if (row.difference==Difference::Type)
            conflicts.insert(lower((toRight?row.path:row.other).native()));
    }
    for (const auto i:rows) {
        const auto& row=report.rows[i];
        const bool changed=row.difference==Difference::Content;
        if (row.difference!=missing && !(replace && changed)) continue;
        const auto& source=toRight?row.path:row.other;
        if (!conflicts.empty()) {
            auto parent=source.parent_path();
            while (parent.has_relative_path() && parent!=plan.root && !conflicts.contains(lower(parent.native())))
                parent=parent.parent_path();
            if (parent!=plan.root && parent.has_relative_path()) continue;
        }
        const auto size=toRight?row.size:row.second;
        job.sources.push_back(source);
        plan.items.push_back({size,toRight?row.second:row.size,toRight?row.modified:row.otherModified,
                              toRight?row.otherModified:row.modified,row.directory(),changed});
        auto& item=plan.items.back();
        item.sourceFile=toRight?row.leftFile:row.rightFile;
        item.targetFile=toRight?row.rightFile:row.leftFile;
        if (report.remoteRevision) {
            const auto tag=report.remoteTags.find(isRemote(row.path)?row.path:row.other);
            if (tag!=report.remoteTags.end()) item.remoteTag=tag->second;
        }
        plan.bytes+=size;
        if (changed) ++plan.replacements;
    }
    return job;
}

static INT_PTR CALLBACK compareProc(HWND dialog,UINT msg,WPARAM w,LPARAM l) {
    if (msg==WM_INITDIALOG) {
        SetWindowLongPtrW(dialog,DWLP_USER,l);
        auto& owner=*reinterpret_cast<Window*>(l);
        SetWindowTextW(dialog,tr(Text::CompareTitle));
        SetDlgItemTextW(dialog,ID_LABEL_LEFT,tr(Text::LeftPath));
        SetDlgItemTextW(dialog,ID_LABEL_RIGHT,tr(Text::RightPath));
        const bool comparing=owner.tool==Tool::Compare;
        SetDlgItemTextW(dialog,ID_COMPARE_LEFT,(comparing?owner.report->root:owner.panes[0].current().path).c_str());
        SetDlgItemTextW(dialog,ID_COMPARE_RIGHT,(comparing?owner.report->right:owner.panes[1].current().path).c_str());
        SetDlgItemTextW(dialog,ID_COMPARE_SKIP,owner.exclusions.c_str());
        SendDlgItemMessageW(dialog,ID_COMPARE_SKIP,EM_SETCUEBANNER,TRUE,LPARAM(L"*.tmp;*.log;node_modules;.git"));
        SetDlgItemTextW(dialog,ID_MODE_HINT,tr(Text::QuickHint));
        SetDlgItemTextW(dialog,ID_SKIP_HINT,tr(Text::OmitPatterns));
        SetDlgItemTextW(dialog,IDOK,tr(Text::Compare));
        SetDlgItemTextW(dialog,IDCANCEL,tr(Text::Cancel));
        for (auto key:{Text::DeepCompare,Text::QuickCompare})
            SendDlgItemMessageW(dialog,ID_COMPARE_MODE,CB_ADDSTRING,0,LPARAM(tr(key)));
        SendDlgItemMessageW(dialog,ID_COMPARE_MODE,CB_SETCURSEL,owner.quickCompare,0);
        owner.preset(dialog,0,false);
        return TRUE;
    }
    if (msg!=WM_COMMAND) return FALSE;
    auto& owner=*reinterpret_cast<Window*>(GetWindowLongPtrW(dialog,DWLP_USER));
    const int id=LOWORD(w);
    if ((id==ID_RULES && HIWORD(w)==CBN_SELCHANGE) || id==ID_RULE_SAVE || id==ID_RULE_DELETE)
        owner.preset(dialog,id,false);
    if (id==IDCANCEL) EndDialog(dialog,id);
    if (id!=IDOK) return TRUE;
    const Path left=controlText(GetDlgItem(dialog,ID_COMPARE_LEFT));
    const Path right=controlText(GetDlgItem(dialog,ID_COMPARE_RIGHT));
    if ((!isRemote(left) && !left.is_absolute()) || (!isRemote(right) && !right.is_absolute())) {
        showError(dialog,tr(Text::UnsupportedLink));
        return TRUE;
    }
    if (isRemote(left) && isRemote(right)) {
        showError(dialog,tr(Text::RemoteLocal));
        return TRUE;
    }
    owner.quickCompare=SendDlgItemMessageW(dialog,ID_COMPARE_MODE,CB_GETCURSEL,0,0)==1;
    owner.exclusions=controlText(GetDlgItem(dialog,ID_COMPARE_SKIP));
    EndDialog(dialog,id);
    owner.showTool(Tool::Compare,left,right);
    return TRUE;
}

void Window::compareOptions() {
    DialogBoxParamW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(ID_COMPARE_OPTS),hwnd,compareProc,LPARAM(this));
}

void Window::toolCommand(Command action,int index) {
    if (action==SpaceView) {
        if (spaceCompact==(index!=0)) return;
        spaceCompact=index!=0;
        layoutTool();
        play(spaceMotion,260);
        const RECT view{content.left,px(156),content.right,content.bottom+px(32)};
        InvalidateRect(hwnd,&view,FALSE);
        return;
    }
    if (action==SpaceDrives) {
        SetFocus(results);
        Popup menu;
        const auto root=report->root.root_path();
        for (const auto& drive:drives)
            menu.add(drive.path.native().front(),drive.title(),L"\uEDA2",L"",!_wcsicmp(root.c_str(),drive.path.c_str()));
        POINT point{spacePathBox.right,spacePathBox.bottom+px(4)};
        ClientToScreen(hwnd,&point);
        return openMenu(std::move(menu),point,SpaceDrives);
    }
    if (action==SpaceCrumb && index) {
        auto path=report->root;
        for (int i=0;i<index;++i) path=path.parent_path();
        return changeSpaceRoot(std::move(path));
    }
    if (action==SpaceCrumb) {
        if (!spaceAddress) {
            spaceAddress=CreateWindowExW(0,WC_EDITW,L"",WS_CHILD|ES_AUTOHSCROLL,
                0,0,0,0,hwnd,nullptr,GetModuleHandleW(nullptr),nullptr);
            layoutTool();
        }
        sidebarFocus=false;
        SendMessageW(tooltips,TTM_POP,0,0);
        if (GetFocus()!=spaceAddress) SetWindowTextW(spaceAddress,report->root.c_str());
        ShowWindow(spaceAddress,SW_SHOWNA);
        SetFocus(spaceAddress);
        SendMessageW(spaceAddress,EM_SETSEL,0,-1);
        play(focusMotion,150);
        InvalidateRect(hwnd,&spacePathBox,FALSE);
        return;
    }
    if (action==SyncFolders) {
        if (tool!=Tool::Compare || scanning || report->cancelled || !report->issue.empty()) return;
        if (!index) {
            Popup menu;
            menu.add(1,tr(Text::FillRight),L"\uE72A");
            menu.add(2,tr(Text::SyncRight),L"\uE72A");
            menu.divider();
            menu.add(3,tr(Text::FillLeft),L"\uE72B");
            menu.add(4,tr(Text::SyncLeft),L"\uE72B");
            POINT point;
            GetCursorPos(&point);
            return openMenu(std::move(menu),point,SyncFolders);
        }
        if (under(report->root,report->right) || under(report->right,report->root))
            return showError(hwnd,tr(Text::SyncOverlap));
        const bool toRight=index<=2;
        const bool replace=index==2 || index==4;
        const bool selected=ListView_GetSelectedCount(results)!=0;
        vector<size_t> chosen;
        if (selected) {
            for (int i=ListView_GetNextItem(results,-1,LVNI_SELECTED);i>=0;) {
                const auto& row=report->rows[rowIndex[i]];
                chosen.push_back(rowIndex[i]);
                const auto& path=toRight?row.path:row.other;
                if (row.directory() && !path.empty()) {
                    while (i+1<int(rowIndex.size())) {
                        const auto& next=report->rows[rowIndex[i+1]];
                        if (!under(toRight?next.path:next.other,path)) break;
                        chosen.push_back(rowIndex[++i]);
                    }
                }
                i=ListView_GetNextItem(results,i,LVNI_SELECTED);
            }
        }
        auto job=planSync(*report,selected?chosen:rowIndex,toRight,replace);
        if (job.sources.empty()) {
            MessageBoxW(hwnd,tr(Text::SyncEmpty),tr(Text::SyncFolders),MB_OK|MB_ICONINFORMATION);
            return;
        }
        const auto& plan=*job.sync;
        wstring message=tr(selected?Text::SyncSelection:Text::SyncVisible);
        message+=L"\n\n"+plan.root.native()+L"\n→ "+job.target.native()+L"\n\n";
        message+=tr(Text::SyncNew)+to_wstring(job.sources.size()-plan.replacements)+L"    "+
            tr(Text::SyncReplace)+to_wstring(plan.replacements)+L"    "+formatSize(plan.bytes);
        if (report->quick) message+=L"\n"+wstring(tr(Text::QuickHint));
        if (plan.replacements) message+=L"\n"+wstring(tr(Text::SyncOverwrite));
        message+=L"\n\n"+wstring(tr(Text::SyncKeep));
        if (MessageBoxW(hwnd,message.c_str(),tr(Text::SyncFolders),MB_YESNO|MB_DEFBUTTON2|MB_ICONQUESTION)!=IDYES) return;
        tasks=true;
        showTool(Tool::Browse);
        return queue(std::move(job));
    }
    if (action==ShowTag) {
        scheduleTags();
        tagFilter=index;
        if (tool==Tool::Tags) return beginReport(tab().path);
        return showTool(Tool::Tags);
    }
    if (action==RemoveTag) return changeTags(tagFilter,true);
    if (action==EditTags) {
        POINT point;
        GetCursorPos(&point);
        return tagMenu(point,false);
    }
    if (action==ShowTool) return showTool(Tool(index));
    if (tool==Tool::TextDiff && (action==LocateItem || action==LocateRight || action==FilterReport))
        return diffCommand(action,index);
    if (action==PickRoot || action==PickRight) {
        if (tool==Tool::TextDiff) {
            const bool left=action==PickRoot;
            const auto& previous=left?report->root:report->right;
            const auto folder=previous.empty()?panes[!left && dual].current().path:previous.parent_path();
            wchar_t file[32768]{};
            OPENFILENAMEW picker{sizeof(picker)};
            picker.hwndOwner=hwnd;
            picker.lpstrTitle=tr(left?Text::PickLeftFile:Text::PickRightFile);
            picker.lpstrFile=file;
            picker.nMaxFile=ARRAYSIZE(file);
            picker.lpstrInitialDir=isRemote(folder)?nullptr:folder.c_str();
            picker.Flags=OFN_NOCHANGEDIR|OFN_FILEMUSTEXIST|OFN_PATHMUSTEXIST|OFN_EXPLORER;
            if (!GetOpenFileNameW(&picker)) return;
            return compareEdits(false,left?0:1,file);
        }
        const auto path=chooseFolder(hwnd,action==PickRight?tr(Text::ChooseRight):tr(Text::ChooseScan));
        if (path.empty()) return;
        if (tool==Tool::Space) return changeSpaceRoot(path);
        return beginReport(action==PickRoot?path:report->root,action==PickRight?path:report->right);
    }
    if (action==ScanAgain) {
        if (tool==Tool::Tags) scheduleTags();
        if (tool==Tool::TextDiff) return compareEdits(true);
        return beginReport(report->root,report->right,tool==Tool::Space);
    }
    if (action==CancelScan) {
        if (!scanning) return;
        if (tool==Tool::Space && report->ready) return updateSpace();
        if (tool==Tool::Space) separateSpaceResult();
        report->cancelled=true;
        if (tool==Tool::Space) return updateSpace();
        const RECT status{content.left,reportY-px(54),content.right,reportY};
        InvalidateRect(hwnd,&status,FALSE);
        return;
    }
    if (action==SpaceUp) {
        if (!spaceLevels.empty()) return changeSpaceLevel(nullptr);
        if (spaceGroup>=0) {
            spaceGroup=-1;
            return displaySpace(true);
        }
        if (reportFilter!=0) return toolCommand(FilterReport,0);
        if (report->root.has_relative_path()) changeSpaceRoot(report->root.parent_path());
        return;
    }
    if (action==SpaceThreshold) {
        if (threshold==index) return;
        threshold=index;
        return displaySpace(true);
    }
    if (action==SpaceSkipped) return skippedItems();
    if (action==SpaceDrill && reportFilter>=2 && spaceGroup<0) {
        const int selected=ListView_GetNextItem(results,-1,LVNI_SELECTED);
        if (selected<0) return;
        spaceGroup=int(rowIndex[selected]);
        return displaySpace(true);
    }
    if (action==FilterReport) {
        if (scanning && tool!=Tool::Space) return;
        if (index==reportFilter && (tool!=Tool::Space || (spaceGroup<0 && spaceLevels.empty()))) return;
        filterFrom+=(reportFilter-filterFrom)*filterMotion.value;
        reportFilter=index;
        play(filterMotion,350);
        if (tool==Tool::Space) {
            spaceGroup=-1;
            return displaySpace(true);
        }
        return displayRows();
    }
    if (action==SpaceDrill && ListView_GetSelectedCount(results)!=1) return;
    auto paths=toolSelection(action==LocateRight);
    if (paths.empty()) return;
    if (action==OpenTagged) {
        const auto& path=paths.front();
        const auto flags=GetFileAttributesW(path.c_str());
        if (flags==INVALID_FILE_ATTRIBUTES) return showError(hwnd,errorText(GetLastError()));
        if (flags&FILE_ATTRIBUTE_DIRECTORY) {
            showTool(Tool::Browse);
            return navigate(path);
        }
        SHELLEXECUTEINFOW info{sizeof(info)};
        info.hwnd=hwnd;
        info.lpFile=path.c_str();
        info.nShow=SW_SHOWNORMAL;
        info.fMask=SEE_MASK_FLAG_NO_UI;
        if (!ShellExecuteExW(&info)) showError(hwnd,errorText(GetLastError()));
        return;
    }
    if (action==SpacePreview) {
        navigate(paths.front().parent_path(),false,paths.front());
        if (!preview) command(Preview);
        return;
    }
    if (action==SpaceDrill && !fileRanking() && report->rows[rowIndex[ListView_GetNextItem(results,-1,LVNI_SELECTED)]].directory()) {
        auto& visit=spaceVisits.emplace_back(paths.front(),report,report->total,ListView_GetTopIndex(results));
        for (const auto& level:spaceLevels) visit.groups.emplace_back(level.group,level.top);
        return changeSpaceRoot(paths.front());
    }
    if (action==LocateItem || action==LocateRight || action==SpaceDrill) {
        const bool compare=tool==Tool::Compare && dual;
        const auto& path=paths.front();
        const bool right=compare && path==report->rows[rowIndex[ListView_GetNextItem(results,-1,LVNI_SELECTED)]].other;
        if (tool==Tool::Space) return navigate(path.parent_path(),false,path);
        showTool(Tool::Browse);
        if (compare) focus(int(right));
        return navigate(path.parent_path(),false,path);
    }
    if (action==RenameTagged) return renameSelection(paths);
    if (action==CopyTagged || action==MoveTagged) {
        const auto target=chooseFolder(hwnd,action==MoveTagged?tr(Text::MoveSelected):tr(Text::CopySelected));
        if (target.empty()) return;
        if (action==MoveTagged && MessageBoxW(hwnd,(tr(Text::MovePrefix)+to_wstring(paths.size())+tr(Text::MoveSuffix)+
            target.wstring()+tr(Text::Question)).c_str(),tr(Text::MoveFiles),MB_OKCANCEL|MB_ICONQUESTION)!=IDOK) return;
        tasks=true;
        showTool(Tool::Browse);
        queue({action==MoveTagged?Cut:Copy,std::move(paths),target});
    }
}
