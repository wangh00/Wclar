#include "ui/window.h"
#include "ui/glass.h"
#include "operations/size_tree.h"
#include <Scintilla.h>
#include <cstdio>
#include <fstream>

namespace fs=std::filesystem;

#define CHECK(test) do { if (!(test)) { std::fprintf(stderr,"Line %d: %s\n",__LINE__,#test); return false; } } while (0)

static bool spaceMap(HWND parent,const Path& base) {
    Window view;
    view.hwnd=parent;
    view.results=CreateWindowW(WC_LISTVIEWW,L"",WS_CHILD|LVS_REPORT|LVS_OWNERDATA,0,0,460,440,
                               parent,nullptr,nullptr,nullptr);
    CHECK(view.results);
    view.content={0,0,1000,728};
    view.tool=Tool::Space;
    view.report=std::make_shared<Analysis>();
    auto& job=*view.report;
    job.tool=Tool::Space;
    job.root=L"C:\\";
    for (const auto size:{45600,23400,19200,10600,7300,1600,428,85,1,1,0}) {
        const auto path=job.root/to_wstring(job.rows.size());
        job.rows.push_back({path,{},Bytes(size)*1024*1024});
        job.total+=job.rows.back().size;
    }
    const auto checkMap=[&]() {
        int first=0;
        Bytes bytes=0;
        for (const auto& mark:view.spaceMarks) {
            CHECK(mark.row==first && mark.count>0 && mark.bytes>0);
            CHECK(mark.count==1 || mark.count<int(view.rowIndex.size()));
            if (mark.count>1) {
                CHECK(&mark==&view.spaceMarks.back());
                CHECK(mark.groupName()==wstring(tr(Text::Other))+L" \u00b7 "+to_wstring(mark.count)+tr(Text::Items));
                CHECK(mark.summary(view.spaceTotal()).find(L'#')==wstring::npos);
            }
            const auto& r=mark.rect;
            CHECK(r.right-r.left>=view.px(44) && r.bottom-r.top>=view.px(18));
            CHECK(r.left>=view.spacePlot.left && r.top>=view.spacePlot.top);
            CHECK(r.right<=view.spacePlot.right && r.bottom<=view.spacePlot.bottom);
            if (mark.external) {
                CHECK(r.top>=view.spacePlot.bottom-(view.spacePlot.bottom-view.spacePlot.top)/3);
            }
            const auto x=(r.left+r.right)/2,y=(r.top+r.bottom)/2;
            CHECK(view.spaceAt({x,y})==&mark);
            CHECK(!view.spaceAt({r.left,r.top}) && !view.spaceAt({x,r.bottom}));
            for (const auto& other:view.spaceMarks) {
                RECT overlap;
                CHECK(&other==&mark || !IntersectRect(&overlap,&r,&other.rect));
            }
            Bytes group=0;
            for (int i=0;i<mark.count;++i) {
                const auto& row=view.report->rows[view.rowIndex[first+i]];
                CHECK(row.size && view.spaceColor(first+i)==view.spaceColor(first));
                group+=row.size;
            }
            CHECK(group==mark.bytes);
            first+=mark.count;
            bytes+=group;
        }
        CHECK(bytes==view.spaceTotal());
        for (int i=first;i<int(view.rowIndex.size());++i) CHECK(view.report->rows[view.rowIndex[i]].size==0);
        return true;
    };
    view.displaySpace(true);
    CHECK(checkMap());
    view.spaceMotion.value=.12f;
    CHECK(checkMap());
    view.spaceOrigin=view.spaceMarks.back().rect;
    const auto& firstTile=view.spaceMarks.front();
    const auto scaled=view.spaceTileRect(firstTile.rect);
    CHECK(view.spaceAt({(scaled.left+scaled.right)/2,(scaled.top+scaled.bottom)/2})==&firstTile);
    CHECK(!view.spaceAt({firstTile.rect.left+20,firstTile.rect.top+20}));
    view.spaceOrigin={};
    view.spaceMotion={};
    for (int height:{264,400,454,600}) {
        int named=0;
        for (int width=360;width<=850;++width) {
            view.spacePlot={0,0,width,height};
            view.arrangeSpace();
            CHECK(checkMap());
            const int singles=int(std::ranges::count(view.spaceMarks,1,&Window::SpaceMark::count));
            CHECK(singles>=named);
            named=singles;
        }
    }
    view.content.bottom=674;
    view.layoutTool();
    CHECK(checkMap());
    CHECK(view.spaceMarks.size()>=6 && view.spaceMarks[5].row==5 && view.spaceMarks[5].count==1);
    const auto tail=view.spaceMarks.back();
    CHECK(tail.count>=2 && tail.row+tail.count==10);
    const auto& box=tail.rect;
    view.pointer={(box.left+box.right)/2,(box.top+box.bottom)/2};
    const auto mark=view.spaceAt(view.pointer);
    CHECK(mark==&view.spaceMarks.back());
    view.animate=true;
    view.trackSpace(mark->row,mark->count);
    CHECK(!view.spaceHover.duration);
    view.animate=false;
    CHECK(view.spaceHot==tail.row && view.spaceHotCount==tail.count);
    NMTTDISPINFOW tooltip{};
    tooltip.hdr.code=TTN_GETDISPINFOW;
    view.notify(&tooltip.hdr);
    CHECK(view.tip.starts_with(tail.groupName()) && view.tip.find(formatSize(tail.bytes))!=wstring::npos);
    view.trackSpace(mark->row);
    CHECK(view.spaceHotCount==1);
    view.selectSpace(*mark);
    CHECK(!view.spaceCompact && ListView_GetSelectedCount(view.results)==unsigned(tail.count));
    for (int i=tail.row;i<10;++i) CHECK(ListView_GetItemState(view.results,i,LVIS_SELECTED));
    view.selectSpace(*mark);
    CHECK(view.spaceLevels.size()==1 && view.spaceTotal()==tail.bytes && !view.spaceCompact);
    CHECK(view.rowIndex.front()==size_t(tail.row) && ListView_GetItemCount(view.results)==tail.count);
    CHECK(checkMap());
    view.toolCommand(SpaceUp,0);
    CHECK(view.spaceLevels.empty() && view.spaceTotal()==job.total && view.rowIndex.size()==11);
    view.selectSpace(view.spaceMarks.front());
    CHECK(ListView_GetSelectedCount(view.results)==1 && !view.spaceCompact);
    auto folder=std::make_shared<Analysis>();
    job.rows.front().attributes=FILE_ATTRIBUTE_DIRECTORY;
    folder->root=job.rows.front().path;
    folder->tool=Tool::Space;
    folder->hidden=job.hidden=view.hidden;
    Window::spaceHistory={view.report};
    Window::spacePrefetch={folder};
    view.selectSpace(view.spaceMarks.front());
    CHECK(view.report==folder && view.cachedSpace);
    CHECK(Window::spacePrefetch.empty() && Window::spaceHistory.front()==folder);
    view.toolCommand(SpaceUp,0);
    CHECK(view.report.get()==&job && checkMap());
    job.rows[tail.row].attributes=FILE_ATTRIBUTE_DIRECTORY;
    folder->root=job.rows[tail.row].path;
    view.selectSpace(view.spaceMarks.back());
    view.selectSpace(view.spaceMarks.back());
    view.selectSpace(view.spaceMarks.front());
    view.selectSpace(view.spaceMarks.front());
    CHECK(view.report==folder);
    view.content.bottom=1200;
    view.layoutTool();
    view.toolCommand(SpaceUp,0);
    CHECK(view.spaceLevels.size()==1 && view.spaceTotal()==tail.bytes);
    CHECK(view.rowIndex.front()==size_t(tail.row) && ListView_GetNextItem(view.results,-1,LVNI_SELECTED)==0);
    CHECK(checkMap());

    view.releaseReport();
    view.report=std::make_shared<Analysis>();
    auto& project=*view.report;
    project.tool=Tool::Space;
    project.root=base;
    project.rows={{base/L"empty"},{base/L"skipped"}};
    project.rows.back().state=SizeState::Partial;
    view.displaySpace(true);
    CHECK(view.spaceMarks.empty() && view.rowIndex.size()==2);
    project.rows.push_back({base/L"ghidra_12.2_PUBLIC",{},908591104});
    project.total=908591104;
    project.orderSpace();
    view.displaySpace(true);
    CHECK(checkMap() && view.spaceMarks.size()==1 && !view.spaceMarks.front().external);
    project.rows.push_back({base/L"LOCAL-SETUP.md",{},5530});
    project.total+=5530;
    project.orderSpace();
    view.displaySpace(true);
    CHECK(checkMap() && view.spaceMarks.size()==2);
    CHECK(view.spaceMarks.back().external && view.spaceMarks.back().count==1);
    view.selectSpace(view.spaceMarks.back());
    CHECK(ListView_GetSelectedCount(view.results)==1 && ListView_GetNextItem(view.results,-1,LVNI_SELECTED)==1);
    project.rows.push_back({base/L".venv",{},71722598});
    project.total+=71722598;
    project.orderSpace();
    view.displaySpace(true);
    for (int dpi:{96,120,144,192}) {
        view.dpi=dpi;
        view.captionFont=CreateFontW(-view.px(13),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
                                    OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
        for (const auto plot:{SIZE{360,264},SIZE{499,454},SIZE{800,454}}) {
            view.spacePlot={0,0,view.px(plot.cx),view.px(plot.cy)};
            view.arrangeSpace();
            CHECK(checkMap() && view.spaceMarks.size()==3 && view.spaceMarks.back().external);
            const auto& second=view.spaceMarks[1];
            CHECK(second.count==1 && second.row==1);
            if (plot.cx==499) CHECK(!second.external && second.rect.right-second.rect.left>view.px(400));
        }
        DeleteObject(std::exchange(view.captionFont,nullptr));
    }
    view.dpi=96;
    view.content={0,0,1000,728};
    view.releaseReport();
    view.report=std::make_shared<Analysis>();
    auto& modules=*view.report;
    modules.tool=Tool::Space;
    modules.root=base;
    modules.rows.push_back({base/L"node_modules",{},52953088});
    for (int i=0;i<12;++i) modules.rows.push_back({base/to_wstring(i),{},33860});
    modules.total=52953088+406320;
    view.displaySpace(true);
    CHECK(checkMap() && view.spaceMarks.size()==2);
    const auto& card=view.spaceMarks.back();
    CHECK(card.external && card.count==12 && card.bytes==406320);
    CHECK(card.rect.bottom-card.rect.top==68);
    view.selectSpace(card);
    view.selectSpace(card);
    CHECK(checkMap() && view.spaceTotal()==406320 && view.rowIndex.size()==12);
    view.toolCommand(SpaceView,1);
    CHECK(IsRectEmpty(&view.spacePlot) && view.rowIndex.size()==12);
    view.toolCommand(SpaceView,0);
    CHECK(checkMap() && view.spaceTotal()==406320);
    view.toolCommand(SpaceUp,0);
    CHECK(checkMap() && view.spaceTotal()==modules.total && ListView_GetSelectedCount(view.results)==12);

    view.releaseReport();
    view.report=std::make_shared<Analysis>();
    auto& adaptive=*view.report;
    adaptive.tool=Tool::Space;
    adaptive.root=base;
    for (int i=0;i<50;++i) adaptive.rows.push_back({base/(L"Folder "+to_wstring(i)),{},1024});
    const wstring longName=L".doubaowork-"+wstring(96,L'x');
    adaptive.rows.front().path=base/longName;
    adaptive.total=50*1024;
    view.displaySpace(true);
    for (int dpi:{96,144,192}) {
        view.dpi=dpi;
        view.captionFont=CreateFontW(-view.px(13),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
                                    OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
        view.content={0,0,view.px(812),view.px(540)};
        view.layoutTool();
        const auto narrowCount=view.spaceMarks.size();
        CHECK(checkMap() && narrowCount>1 && narrowCount<50);
        const auto& tile=view.spaceMarks.front().rect;
        view.pointer={(tile.left+tile.right)/2,(tile.top+tile.bottom)/2};
        view.trackSpace(0);
        view.notify(&tooltip.hdr);
        const wstring text=tooltip.lpszText;
        CHECK(text.starts_with(longName) && text.find(L"1.0 KB")!=wstring::npos && text.ends_with(L"2.0%"));
        view.content={0,0,view.px(1150),view.px(1120)};
        view.layoutTool();
        CHECK(checkMap() && view.spaceMarks.size()==50);
        for (int i=0;i<50;++i) {
            const auto& item=view.spaceMarks[i];
            const auto& rect=item.rect;
            CHECK(item.row==i && item.count==1 && item.bytes==1024);
            CHECK(view.spaceAt({(rect.left+rect.right)/2,(rect.top+rect.bottom)/2})==&item);
        }
        view.selectSpace(view.spaceMarks.back());
        view.content={0,0,view.px(812),view.px(540)};
        view.layoutTool();
        CHECK(checkMap() && view.spaceMarks.size()==narrowCount);
        CHECK(ListView_GetNextItem(view.results,-1,LVNI_SELECTED)==49);
        DeleteObject(std::exchange(view.captionFont,nullptr));
    }
    view.dpi=96;
    view.content={0,0,1000,728};
    for (int i=0;i<50;++i) adaptive.rows[i].size=10000000/(1+i);
    adaptive.orderSpace();
    adaptive.total=adaptive.spaceEnds.back();
    view.displaySpace(true);
    CHECK(checkMap() && view.spaceMarks.front().count==1 && view.spaceMarks.back().count>1);
    for (int height=264;height<=680;height+=4) {
        view.spacePlot={0,0,480,height};
        view.arrangeSpace();
        CHECK(checkMap());
    }
    view.releaseReport();
    view.report=std::make_shared<Analysis>();
    auto& large=*view.report;
    large.tool=Tool::Space;
    large.root=base;
    large.rows.push_back({base/L"large",{},1000000});
    for (int i=10000;i>0;--i) large.rows.push_back({base/to_wstring(i),{},1});
    large.rows.push_back({base/L"empty",{},0});
    large.stats.all.bytes=1010000;
    large.ready=true;
    Window::spaceWindows.push_back(&view);
    view.scanning=true;
    view.displaySpace(true);
    view.updateSpace();
    CHECK(view.scanning);
    const auto deadline=GetTickCount64()+5000;
    while (large.ordering && GetTickCount64()<deadline) Sleep(1);
    view.updateSpace();
    CHECK(!view.scanning && view.spaceMarks.size()==2 && view.spaceMarks.back().count==10000);
    CHECK(large.scannedAt.wYear>0);
    large.scannedAt.wYear=2001;
    CHECK(large.rows[view.rowIndex[1]].path==base/L"1");
    view.selectSpace(view.spaceMarks.back());
    CHECK(ListView_GetSelectedCount(view.results)==10000);
    CHECK(!ListView_GetItemState(view.results,0,LVIS_SELECTED));
    CHECK(!ListView_GetItemState(view.results,10001,LVIS_SELECTED));
    view.selectSpace(view.spaceMarks.back());
    CHECK(checkMap() && view.spaceTotal()==10000 && view.spaceMarks.size()>1);
    CHECK(view.spaceMarks.front().count==1 && view.spaceMarks.back().count>192);
    const auto middle=view.spaceMarks.back();
    view.selectSpace(middle);
    while (view.spaceNext<view.spaceEnd) view.continueSpaceSelection();
    CHECK(ListView_GetSelectedCount(view.results)==unsigned(middle.count));
    CHECK(ListView_GetNextItem(view.results,-1,LVNI_SELECTED)==middle.row);
    view.selectSpace(middle);
    CHECK(checkMap() && view.spaceTotal()==middle.bytes && view.spaceLevels.size()==2);
    view.toolCommand(SpaceUp,0);
    CHECK(checkMap() && view.spaceTotal()==10000);
    view.toolCommand(SpaceUp,0);
    CHECK(checkMap() && view.spaceLevels.empty() && view.spaceTotal()==large.total);

    const auto root=base/L"space";
    fs::create_directory(root);
    std::ofstream(root/L"zero.jpg");
    std::ofstream(root/L"note.txt")<<"abc";
    Window peer;
    peer.hwnd=parent;
    peer.results=CreateWindowW(WC_LISTVIEWW,L"",WS_CHILD|LVS_REPORT|LVS_OWNERDATA,0,0,460,440,
                               parent,nullptr,nullptr,nullptr);
    peer.tool=Tool::Space;
    peer.content=view.content;
    peer.beginReport(root);
    view.beginReport(root);
    CHECK(view.report==peer.report);
    view.toolCommand(ScanAgain,0);
    CHECK(view.report!=peer.report && !peer.report->cancelled);
    const auto until=GetTickCount64()+5000;
    while ((!view.report->ready || !peer.report->ready) && GetTickCount64()<until) Sleep(1);
    CHECK(view.report->ready && peer.report->ready);
    view.message(SpaceBatchReady,reinterpret_cast<WPARAM>(peer.report.get()),0);
    CHECK(view.scanning && view.rowIndex.empty());
    MSG msg{};
    while (PeekMessageW(&msg,parent,SpaceBatchReady,SpaceBatchReady,PM_REMOVE)) {
        view.message(msg.message,msg.wParam,msg.lParam);
        peer.message(msg.message,msg.wParam,msg.lParam);
    }
    CHECK(!view.scanning && !peer.scanning);
    CHECK(Window::spaceHistory.front()==view.report && view.report->total==3);
    CHECK(view.report->scannedAt.wYear>2001);
    peer.changeSpaceRoot(root);
    CHECK(peer.cachedSpace && peer.report==view.report && peer.rowIndex.size()==2);
    view.changeSpaceRoot(root);
    CHECK(view.cachedSpace && !view.scanning && checkMap());
    view.toolCommand(FilterReport,2);
    CHECK(view.rowIndex.size()==2 && view.rowIndex.back()==size_t(SpaceKind::Image));
    ListView_SetItemState(view.results,1,LVIS_SELECTED,LVIS_SELECTED);
    view.toolCommand(SpaceDrill,0);
    CHECK(view.spaceFiles.size()==1 && view.spaceFiles.front()->size==0);
    peer.releaseReport();
    view.pane().tabs.emplace_back(base);
    view.places.push_back({Text::Home,L"",root});
    const auto completed=view.report;
    view.showTool(Tool::Computer);
    CHECK(Window::spaceWindows.empty());
    view.showTool(Tool::Space);
    CHECK(view.report==completed && view.cachedSpace && !view.scanning);
    CHECK(view.report->root==root && view.rowIndex.size()==2);
    view.showTool(Tool::Computer);
    view.showTool(Tool::Space,base);
    CHECK(view.report->root==base && view.cachedSpace && !view.scanning);
    CHECK(view.rowIndex.size()==10002 && view.report->scannedAt.wYear==2001);
    view.showTool(Tool::Computer);
    view.showTool(Tool::Space);
    CHECK(view.report==completed && view.report->root==root);
    view.showTool(Tool::Computer);
    view.pane().list=CreateWindowW(WC_LISTVIEWW,L"",WS_CHILD|LVS_REPORT|LVS_OWNERDATA,0,0,460,440,
                                   parent,reinterpret_cast<HMENU>(200),nullptr,nullptr);
    CHECK(view.pane().list);
    view.tool=Tool::Browse;
    view.tab().setPath(base.root_path());
    view.toolCommand(ShowTool,int(Tool::Space));
    CHECK(view.report==completed && view.report->root==root && view.cachedSpace);
    CHECK(view.tab().path==base.root_path());
    view.drives.push_back({base,std::make_shared<Volume>()});
    view.chooseMenu(SpaceDrives,base.native().front(),{});
    CHECK(view.tool==Tool::Space && view.report->root==base && view.tab().path==base.root_path());
    view.tree.push_back({root});
    view.command(TreeOpen,0);
    CHECK(view.tool==Tool::Browse && view.tab().path==root && !view.report && !view.scanning);
    view.showTool(Tool::Space);
    view.command(DriveOpen,0);
    CHECK(view.tool==Tool::Browse && view.tab().path==base && !view.report && !view.scanning);
    view.showTool(Tool::Space);
    CHECK(view.report==completed && view.report->root==root);
    view.command(SpaceCrumb,1);
    CHECK(view.tool==Tool::Space && view.report->root==base);
    view.changeSpaceRoot(root);
    DestroyWindow(view.pane().list);
    view.pane().list=nullptr;
    const auto waitForScan=[&] {
        const auto end=GetTickCount64()+5000;
        while (view.scanning && GetTickCount64()<end) {
            view.updateSpace();
            if (view.scanning) Sleep(1);
        }
        return !view.scanning && view.report->issue.empty();
    };
    for (int i=0;i<10;++i) {
        const auto path=root/to_wstring(i);
        fs::create_directories(path/L"child");
        std::ofstream(path/L"child"/L"file")<<"x";
        view.changeSpaceRoot(path);
        CHECK(view.scanning && waitForScan());
        CHECK(view.report->total==1 && Window::spacePrefetch.size()<=7);
    }
    CHECK(Window::spacePrefetch.size()==7);
    view.changeSpaceRoot(root/L"0");
    CHECK(view.cachedSpace && !view.scanning);
    view.changeSpaceRoot(root/L"9"/L"child");
    CHECK(view.cachedSpace && view.report->total==1);
    const auto child=view.report;
    std::ofstream(child->root/L"file")<<"changed";
    view.changeSpaceRoot(root/L"9");
    view.toolCommand(ScanAgain,0);
    CHECK(view.scanning && waitForScan() && view.report->total==7);
    view.changeSpaceRoot(child->root);
    CHECK(view.cachedSpace && view.report!=child && view.report->total==7);
    view.toolCommand(ScanAgain,0);
    CHECK(view.scanning && waitForScan() && view.report->total==7 && view.report!=child);
    view.changeSpaceRoot(root);
    CHECK(view.report==completed && view.cachedSpace && view.report->total==3);
    view.hidden=HiddenFiles;
    view.changeSpaceRoot(root);
    CHECK(view.scanning && waitForScan() && view.report->total==19);
    view.hidden=0;
    view.changeSpaceRoot(base/L"SPACE");
    CHECK(view.cachedSpace && view.report==completed);
    view.changeSpaceRoot(base);
    CHECK(view.cachedSpace && view.rowIndex.size()==10002 && view.report->scannedAt.wYear==2001);
    view.releaseReport();
    DestroyWindow(peer.results);
    DestroyWindow(view.results);
    fs::remove_all(root);
    return true;
}

static bool textComparison(const Path& base,HWND parent) {
    const auto file=base/L"diff.txt";
    std::ofstream(file,std::ios::binary)<<"start\r\nbefore\r\nend";
    const auto before=std::make_shared<const wstring>(L"start\nbefore\nend");
    const auto after=std::make_shared<const wstring>(L"start\r修改🙂\rend\rnew");
    Analysis single;
    single.tool=Tool::TextDiff;
    single.right=file;
    single.run();
    CHECK(single.issue.empty() && single.text->rows.empty());
    CHECK(*single.text->content[1]==L"start\r\nbefore\r\nend");
    Analysis pasted;
    pasted.tool=Tool::TextDiff;
    pasted.inputs={before,after};
    pasted.run();
    CHECK(pasted.ready && pasted.issue.empty() && pasted.hasText(0) && pasted.hasText(1));
    CHECK(pasted.text->modified==1 && pasted.text->inserted==1 && !pasted.text->removed);
    CHECK(pasted.text->lines[1][1]==L"修改🙂" && pasted.text->rows[3].left==-1);
    for (int side:{0,1}) {
        Analysis mixed;
        mixed.tool=Tool::TextDiff;
        mixed.inputs[side]=before;
        CHECK(mixed.hasText(side) && !mixed.hasText(1-side));
        (side?mixed.root:mixed.right)=file;
        mixed.run();
        CHECK(mixed.issue.empty() && mixed.text->rows.size()==3);
        CHECK(!mixed.text->modified && !mixed.text->inserted && !mixed.text->removed);
    }
    Analysis files;
    files.tool=Tool::TextDiff;
    files.root=files.right=file;
    files.run();
    CHECK(files.issue.empty() && files.text->rows.size()==3 && !files.text->modified);
    Analysis oversized;
    oversized.tool=Tool::TextDiff;
    oversized.inputs={before,std::make_shared<const wstring>(200000,L'\n')};
    oversized.run();
    CHECK(oversized.issue.empty() && oversized.book && oversized.book->count()>1);
    CHECK(oversized.book->starts.back()[1].line==200000 && !oversized.book->changed.empty());
    wstring logRows;
    for (int i=0;i<10000;++i) logRows+=to_wstring(100000+i)+wstring(72,L'x')+L"\n";
    Analysis shifted;
    shifted.tool=Tool::TextDiff;
    shifted.inputs[0]=std::make_shared<const wstring>(logRows);
    shifted.inputs[1]=std::make_shared<const wstring>(L"added\n"+logRows);
    shifted.text=std::make_unique<TextComparison>();
    CHECK(shifted.comparePages()==Text::Completed);
    CHECK(shifted.book->count()>1 && shifted.book->changed==vector<int>{0});
    Analysis wrapped;
    wrapped.tool=Tool::TextDiff;
    wrapped.inputs[0]=std::make_shared<const wstring>(wstring(600000,L'A')+L"中");
    wrapped.inputs[1]=std::make_shared<const wstring>(wstring(600000,L'A')+L"串");
    wrapped.options.mode=DiffMode::Bytes;
    wrapped.run();
    CHECK(wrapped.book && wrapped.book->changed.size()==1 && wrapped.page>0);
    CHECK(wrapped.text->changes.size()==1);
    const auto& pageStart=wrapped.book->starts[wrapped.page][0];
    CHECK(pageStart.raw+wrapped.text->changes[0].part[0].offset==600002);
    CHECK(pageStart.column+wrapped.text->changes[0].part[0].start==600000);
    const auto compare=[](wstring a,wstring b,DiffOptions options={}) {
        auto job=std::make_shared<Analysis>();
        job->tool=Tool::TextDiff;
        job->inputs={std::make_shared<const wstring>(std::move(a)),std::make_shared<const wstring>(std::move(b))};
        job->options=options;
        job->run();
        return job;
    };
    const auto sample=compare(L"{\n\"tip1\": \"支持python dict\",\n\"tip2\"\n当前节点\njson格式化，可直接\n}",
        L"{\n\n\"tip1\": \"支持python tuple\",\n\n \n\"tip2\"\n节点\njson格式化报错，可直接\n}");
    const auto& result=*sample->text;
    CHECK(result.inserted==3 && result.modified==3 && !result.removed);
    CHECK(result.rows[2].left==1 && result.rows[2].right==2);
    CHECK(result.changes.size()==6);
    CHECK(result.bytes(1,result.changes[0])=="\n");
    CHECK(result.bytes(0,result.changes[1])=="dict" && result.bytes(1,result.changes[1])=="tuple");
    CHECK(result.bytes(0,result.changes[4])=="当前" && result.changes[4].part[0].length==6);
    CHECK(result.bytes(1,result.changes[5])=="报错");
    Window view;
    view.hwnd=parent;
    view.content={0,0,1000,720};
    view.tool=Tool::TextDiff;
    view.report=sample;
    view.layoutDiff();
    CHECK(view.diffEdit[0] && view.diffEdit[1]);
    for (int side=0;side<2;++side) view.loadDiff(side,*sample->inputs[side]);
    view.applyDiff();
    CHECK(view.diffView.current==0);
    const auto edit=view.diffEdit[0];
    CHECK(SendMessageW(edit,SCI_ANNOTATIONGETLINES,0,0)==1);
    CHECK(SendMessageW(edit,SCI_ANNOTATIONGETLINES,1,0)==2);
    CHECK(SendMessageW(edit,SCI_INDICATORVALUEAT,8,result.changes[1].part[0].start)==2);
    view.diffCommand(LocateRight,0);
    CHECK(view.diffView.current==1 && view.diffView.detail[0].find(L"64 69 63 74")!=wstring::npos);
    CHECK(controlText(edit)==*sample->inputs[0]);
    SendMessageW(edit,SCI_REPLACESEL,0,LPARAM("新增"));
    CHECK(SendMessageW(edit,SCI_CANUNDO,0,0));
    SendMessageW(edit,SCI_UNDO,0,0);
    CHECK(controlText(edit)==*sample->inputs[0]);
    view.report=compare(L"a\nb\nc\nd\ne\nold",L"a\nb\nc\nd\ne\nnew");
    for (int side=0;side<2;++side) view.loadDiff(side,*view.report->inputs[side]);
    view.diffCommand(FilterReport,1);
    CHECK(!SendMessageW(edit,SCI_GETLINEVISIBLE,2,0));
    view.diffCommand(FilterReport,0);
    CHECK(SendMessageW(edit,SCI_GETLINEVISIBLE,2,0));
    for (int theme:{2,1}) {
        applyTheme(theme);
        view.content.right=theme==2?540:1000;
        view.diffView.split=theme==2?35:65;
        view.layoutDiff();
        CHECK(SendMessageW(edit,SCI_STYLEGETBACK,STYLE_DEFAULT,0)==white);
        CHECK(SendMessageW(edit,SCI_STYLEGETFORE,STYLE_DEFAULT,0)==ink);
        CHECK(view.diffBox[0].right<view.diffBox[1].left);
        CHECK(view.diffBox[0].right-view.diffBox[0].left>140);
    }
    for (int dpi:{120,144,168,192,96}) {
        view.dpi=dpi;
        view.layoutDiff();
        for (const auto editor:view.diffEdit)
            CHECK(SendMessageW(editor,SCI_GETMARGINWIDTHN,1,0)==view.px(14));
    }
    view.diffMenu(9);
    CHECK(SendMessageW(edit,SCI_GETWRAPMODE,0,0)==SC_WRAP_WORD);
    view.diffMenu(9);
    view.diffMenu(10);
    CHECK(SendMessageW(edit,SCI_GETVIEWEOL,0,0));
    view.diffMenu(10);
    KillTimer(parent,34);
    view.report=compare(L"same\nend",L"intro\nsame\nend");
    for (int side=0;side<2;++side) view.loadDiff(side,*view.report->inputs[side]);
    view.applyDiff();
    CHECK(view.diffView.leading[0]==1 && view.diffView.inset[0]>0);
    CHECK(controlText(edit)==L"same\nend");
    wstring many;
    for (int i=0;i<199999;++i) many+=L"same\n";
    view.report=compare(many+L"before",many+L"after");
    CHECK(view.report->text->rows.size()==200000 && view.report->text->modified==1);
    for (int side=0;side<2;++side) view.loadDiff(side,*view.report->inputs[side]);
    view.applyDiff();
    CHECK(!view.diffView.inset[0]);
    view.diffCommand(LocateRight,0);
    CHECK(SendMessageW(edit,SCI_GETFIRSTVISIBLELINE,0,0)>199900);
    CHECK(SendMessageW(edit,SCI_GETFIRSTVISIBLELINE,0,0)==SendMessageW(view.diffEdit[1],SCI_GETFIRSTVISIBLELINE,0,0));
    CHECK(controlText(edit)==*view.report->inputs[0]);
    view.report=compare(L"one\nold A B\nend",L"one\nnew A C\nend");
    for (int side=0;side<2;++side) view.loadDiff(side,*view.report->inputs[side]);
    view.applyDiff();
    view.diffCommand(DiffKind,3);
    CHECK(view.diffView.navigation.size()==2);
    view.diffMenu(11);
    CHECK(view.diffView.navigation.size()==1);
    view.diffMenu(11);
    view.diffCommand(DiffBytes,0);
    CHECK(view.diffView.details && view.diffBox[0].bottom<view.content.bottom-100);
    view.diffCommand(DiffBytes,0);
    view.diffView.side=0;
    view.jumpDiff(L"2:2");
    CHECK(SendMessageW(edit,SCI_GETSELECTIONSTART,0,0)==5);
    view.diffView.query=L"old";
    view.diffView.searchScope=2;
    view.findDiff(false);
    CHECK(SendMessageW(edit,SCI_GETSELECTIONSTART,0,0)==4 && SendMessageW(edit,SCI_GETSELECTIONEND,0,0)==7);
    view.mergeDiff(0,0);
    CHECK(controlText(edit)==L"one\nnew A B\nend");
    const auto waitDiff=[&] {
        const auto until=GetTickCount64()+5000;
        while (!view.report->ready && GetTickCount64()<until) Sleep(1);
        if (!view.report->ready) return false;
        view.message(WM_TIMER,30,0);
        return !view.scanning;
    };
    CHECK(waitDiff());
    SendMessageW(edit,SCI_UNDO,0,0);
    CHECK(controlText(edit)==L"one\nold A B\nend");
    view.report=compare(L"a\r\nb",L"a\r\nb\r\nc");
    for (int side=0;side<2;++side) view.loadDiff(side,*view.report->inputs[side]);
    view.applyDiff();
    view.mergeDiff(0,1);
    CHECK(controlText(edit)==L"a\r\nb\r\nc" && waitDiff());
    CHECK(view.report->text->changes.empty());
    view.report=compare(L"x🙂\nkeep\nlast",L"y🙃\nkeep\nleft\nextra");
    for (int side=0;side<2;++side) view.loadDiff(side,*view.report->inputs[side]);
    view.applyDiff();
    view.mergeDiff(1,2);
    CHECK(controlText(view.diffEdit[1])==L"x🙂\nkeep\nlast" && waitDiff());
    CHECK(view.report->text->changes.empty());
    SendMessageW(view.diffEdit[1],SCI_UNDO,0,0);
    CHECK(controlText(view.diffEdit[1])==L"y🙃\nkeep\nleft\nextra");
    for (const auto pane:view.diffEdit) DestroyWindow(pane);
    const DiffOptions jsonMode{.mode=DiffMode::Json};
    const auto ordered=compare(LR"({"b":[1.0,{"x":"\u4e2d"}],"a":null})",
        LR"({ "a":null, "b":[10e-1,{"x":"中"}] })",jsonMode);
    CHECK(ordered->issue.empty() && ordered->text->changes.empty());
    const auto fields=compare(LR"({"a.b":true,"user":{"age":25},"tags":["a","b"]})",
        LR"({"user":{"age":26},"tags":["a","new","b"],"other":1})",jsonMode);
    CHECK(fields->issue.empty() && fields->text->modified==1 && fields->text->inserted==2 && fields->text->removed==1);
    const auto& paths=fields->text->json->paths;
    CHECK(paths.size()==4 && paths[0]==LR"($["a.b"])" && paths[2]==L"$.tags[1]" && paths[3]==L"$.user.age");
    CHECK(fields->text->bytes(0,fields->text->changes.back())=="25");
    CHECK(fields->text->bytes(1,fields->text->changes.back())=="26");
    CHECK(fields->text->diffReport(1,L"a",L"b").find("$.user.age")!=std::string::npos);
    const auto escaped=compare(LR"({"x":"<script>&"})",LR"({"x":"<p>"})",jsonMode);
    const auto html=escaped->text->diffReport(0,L"a",L"b");
    CHECK(html.find("<script>")==std::string::npos && html.find("&lt;script&gt;&amp;")!=std::string::npos);
    CHECK(compare(L"9007199254740992",L"9007199254740993",jsonMode)->text->modified==1);
    CHECK(compare(L"true",LR"("true")",jsonMode)->text->modified==1);
    CHECK(compare(L"[1,2]",L"[2,1]",jsonMode)->text->modified==2);
    CHECK(compare(LR"({"a":1,"\u0061":2})",L"{}",jsonMode)->issue.find(tr(Text::JsonDuplicate))!=wstring::npos);
    const auto invalid=compare(L"{}",L"{\r\n\"x\": ]}",jsonMode);
    CHECK(invalid->text->json->errorSide==1 && invalid->text->json->errorPosition==8);
    CHECK(invalid->issue.find(L"2:6")!=wstring::npos);
    for (const auto token:{L"01",L"1.",L"1e",L"[1,]",L"true false",LR"("\u00G0")",L"{"})
        CHECK(!compare(token,L"null",jsonMode)->issue.empty());
    const auto patch=compare(L"a\nb\n",L"a\nc\n")->text->diffReport(2,L"x",L"x");
    CHECK(patch=="--- a/x\n+++ b/x\n@@ -1,2 +1,2 @@\n a\n-b\n+c\n");
    const auto exact=compare(L"abc",L"xby",{.mode=DiffMode::Characters});
    CHECK(exact->text->changes.size()==2 && exact->text->changes.back().part[0].offset==2);
    const auto raw=compare(L"中文",L"串文",{.mode=DiffMode::Bytes});
    CHECK(raw->text->changes.size()==1);
    const auto& byte=raw->text->changes[0];
    CHECK(raw->text->bytes(0,byte)=="\xad" && raw->text->bytes(1,byte)=="\xb2");
    CHECK(byte.part[0].start==0 && byte.part[0].end==3 && byte.part[0].offset==2);
    const auto rawEnd=compare(L"x\r\n",L"x\n",{.mode=DiffMode::Bytes});
    CHECK(rawEnd->text->changes.size()==1 && rawEnd->text->changes[0].part[0].offset==1);
    CHECK(rawEnd->text->bytes(0,rawEnd->text->changes[0])=="\r");
    const auto moved=compare(L"start\nmoved line\nmiddle\nrest",L"start\nmiddle\nrest\nmoved line");
    CHECK(moved->text->rows[1].moved==4 && moved->text->rows[4].moved==1);
    const auto large=compare(wstring(5000,L'a')+L"A"+wstring(6000,L'b')+L"B",wstring(5000,L'a')+L"X"+wstring(6000,L'b')+L"Y");
    CHECK(large->text->changes.size()==2 && !large->text->coarse);
    const auto inlineJob=compare(L"张三 | 25 | 北京 | 🙂",L"李四 | 26 | 上海 | 🙃");
    CHECK(inlineJob->text->changes.size()==4);
    CHECK(inlineJob->text->bytes(0,inlineJob->text->changes.back())=="🙂");
    CHECK(inlineJob->text->bytes(1,inlineJob->text->changes.back())=="🙃");
    const auto longJob=compare(wstring(95000,L'中')+L"A-tail",wstring(95000,L'中')+L"B-tail");
    CHECK(longJob->text->changes.size()==1 && longJob->text->changes.front().part[0].offset==285000);
    CHECK(compare(L"Ab c\n\nx",L"abC\nx",{true,false,true,true})->text->changes.empty());
    CHECK(compare(L"test  ",L"test",{false,true})->text->changes.empty());
    const auto eol=compare(L"a\r\nb",L"a\nb",{.compareEol=true});
    CHECK(eol->text->changes.size()==1 && eol->text->bytes(0,eol->text->changes[0])=="\r\n");
    CHECK(compare(L"",L"新增")->text->inserted==1);
    std::ofstream(file,std::ios::binary)<<"\xef\xbb\xbf" "a\r\n🙂当前";
    Analysis encoded;
    encoded.tool=Tool::TextDiff;
    encoded.root=file;
    encoded.inputs[1]=std::make_shared<const wstring>(L"a\r\n🙂");
    encoded.run();
    CHECK(encoded.text->encodingChanged && encoded.text->changes.size()==1);
    const auto& deletion=encoded.text->changes[0];
    CHECK(deletion.part[0].offset==10 && deletion.part[0].start==7 && encoded.text->bytes(0,deletion)=="当前");
    std::ofstream(file,std::ios::binary).write("\xff\xfe\x41\0\x42\0",6);
    Analysis utf16;
    utf16.tool=Tool::TextDiff;
    utf16.root=file;
    utf16.inputs[1]=std::make_shared<const wstring>(L"AC");
    utf16.run();
    CHECK(utf16.text->changes.size()==1 && utf16.text->changes[0].part[0].offset==4);
    CHECK(utf16.text->bytes(0,utf16.text->changes[0])==std::string("B\0",2));
    CHECK(TextComparison::encode(L"AB",utf16.text->files[0].get())==std::string("\xff\xfe\x41\0\x42\0",6));
    CHECK(utf16.text->convertOffset(0,1,false)==4 && utf16.text->convertOffset(0,4,true)==1);
    Analysis edited;
    edited.tool=Tool::TextDiff;
    edited.files[0]=utf16.text->files[0];
    edited.inputs[0]=std::make_shared<const wstring>(L"A中B");
    edited.inputs[1]=std::make_shared<const wstring>(L"A中C");
    edited.run();
    CHECK(edited.text->changes.size()==1 && edited.text->changes[0].part[0].offset==6);
    CHECK(edited.text->bytes(0,edited.text->changes[0])==std::string("B\0",2));
    std::ofstream(file,std::ios::binary)<<"\xef\xbb\xbf" "A";
    Analysis bom;
    bom.tool=Tool::TextDiff;
    bom.root=file;
    bom.options.mode=DiffMode::Bytes;
    bom.inputs[1]=std::make_shared<const wstring>(L"A");
    bom.run();
    CHECK(bom.text->changes.size()==1 && bom.text->bytes(0,bom.text->changes.front())=="\xef\xbb\xbf");
    CHECK(bom.text->changes.front().part[0].end==0);
    fs::remove(file);
    return true;
}

static bool firstDirectory(const Path& base) {
    Window view;
    view.hwnd=CreateWindowW(WC_STATICW,L"",WS_POPUP,0,0,1200,760,nullptr,nullptr,nullptr,nullptr);
    view.tool=Tool::Computer;
    auto& pane=view.pane();
    pane.tabs.emplace_back(base);
    pane.list=CreateWindowW(WC_LISTVIEWW,L"",WS_CHILD|LVS_REPORT|LVS_OWNERDATA,0,0,0,0,
                            view.hwnd,reinterpret_cast<HMENU>(200),nullptr,nullptr);
    for (int i=0;i<columnCount;++i) column(pane.list,i,L"",0);
    pane.address=CreateWindowW(WC_EDITW,L"",WS_CHILD,0,0,0,0,view.hwnd,nullptr,nullptr,nullptr);
    pane.filter=CreateWindowW(WC_EDITW,L"",WS_CHILD,0,0,0,0,view.hwnd,nullptr,nullptr,nullptr);
    pane.empty=CreateWindowW(WC_STATICW,L"",WS_CHILD,0,0,0,0,view.hwnd,nullptr,nullptr,nullptr);
    view.launchMotion.duration=320;
    view.message(WM_TIMER,35,0);
    CHECK(view.launchMotion.duration==320);
    view.launchMotion={};
    CHECK(view.tool==Tool::Computer && !pane.scan && !pane.addressReady);
    for (auto control:{pane.list,pane.address,pane.filter,pane.empty}) {
        RECT r{};
        CHECK(GetClientRect(control,&r) && !IsRectEmpty(&r));
        CHECK(!(GetWindowLongPtrW(control,GWL_STYLE)&WS_VISIBLE));
    }
    CHECK(pane.width>0 && ListView_GetColumnWidth(pane.list,0)>0);

    const auto root=base/L"first-directory";
    fs::create_directory(root);
    std::ofstream(root/L"z.txt")<<"z";
    std::ofstream(root/L"a.txt")<<"a";
    view.tool=Tool::Browse;
    view.animate=true;
    view.enteringList=pane.list;
    view.navigationTick=animationTime()-100;
    view.treeMotion={view.navigationTick,300,0};
    view.pathMotion={view.navigationTick,235,0};
    view.reveal=view.pathMotion;
    view.tick();
    CHECK(view.treeMotion.value>0 && view.treeMotion.value<.20f);
    CHECK(view.reveal.value==view.pathMotion.value && view.reveal.value<.25f);
    view.animate=false;
    view.tick();
    CHECK(!view.navigationTick && !view.ticking && !view.firstBrowsePaint);
    view.endListMotion();

    view.tab().setPath(root);
    pane.loading=true;
    pane.scan=std::make_shared<Scan>();
    std::thread reader(readDirectory,view.hwnd,0,pane.scan,root,0,0,false,false,Query{},false);
    const auto end=GetTickCount64()+5000;
    while (GetTickCount64()<end) {
        {
            std::lock_guard guard(pane.scan->lock);
            if (!pane.scan->pending.empty() && pane.scan->pending.back().finished) break;
        }
        Sleep(1);
    }
    pane.scan->cancel();
    reader.join();
    CHECK(pane.scan->pending.size()>=2);
    pane.consume();
    CHECK(!pane.loading && !pane.failed && pane.visible.size()==2 && ListView_GetItemCount(pane.list)==2);
    CHECK(pane.visible.front()->path()==root/L"a.txt" && pane.visible.back()->path()==root/L"z.txt");

    const auto folder=std::make_shared<const Path>(root);
    auto& rows=pane.scan->storage.emplace_back();
    for (int i=0;i<20000;++i) rows.emplace_back(to_wstring(i)+L".txt",folder,FILETIME{},0,FILE_ATTRIBUTE_NORMAL);
    for (const auto& row:rows) pane.order.push_back(&row);
    pane.rebuild(false);
    const auto filter=[&](LPCWSTR pattern) {
        SetWindowTextW(pane.filter,pattern);
        view.message(WM_COMMAND,MAKEWPARAM(220,EN_CHANGE),LPARAM(pane.filter));
        view.message(WM_TIMER,112,0);
    };
    filter(L"*1*");
    const auto old=pane.pendingFilter;
    filter(L"19999");
    CHECK(old && old->cancelled && pane.pendingFilter);
    const auto until=GetTickCount64()+5000;
    while (!pane.pendingFilter->ready && GetTickCount64()<until) Sleep(1);
    view.message(FilterReady,0,0);
    CHECK(!pane.pendingFilter && pane.visible.size()==1 && pane.visible.front()->name==L"19999.txt");
    filter(L"");
    CHECK(pane.visible.size()==pane.order.size());

    const auto other=std::make_shared<const Path>(base/L"other");
    auto& duplicate=pane.scan->storage.emplace_back();
    duplicate.emplace_back(L"a.txt",other,FILETIME{},0,FILE_ATTRIBUTE_NORMAL);
    pane.order.insert(pane.order.begin()+500,&duplicate.front());
    view.tab().top=duplicate.front().path();
    view.tab().selection={view.tab().top.native(),pane.order.back()->path().native()};
    pane.rebuild(true);
    CHECK(pane.firstVisible()==500 && ListView_GetSelectedCount(pane.list)==2);
    CHECK(ListView_GetNextItem(pane.list,-1,LVNI_SELECTED)==500);
    CHECK(ListView_GetNextItem(pane.list,500,LVNI_SELECTED)==int(pane.order.size())-1);

    view.showTool(Tool::TextDiff);
    const auto route=[](HWND hwnd,UINT msg,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR data)->LRESULT {
        if (msg==WM_COMMAND || msg==WM_NOTIFY) return reinterpret_cast<Window*>(data)->message(msg,w,l);
        return DefSubclassProc(hwnd,msg,w,l);
    };
    CHECK(SetWindowSubclass(view.hwnd,route,1,DWORD_PTR(&view)));
    const auto edit=view.diffEdit[0];
    SendMessageW(edit,SCI_REPLACESEL,0,LPARAM("draft"));
    view.compareEdits();
    const auto finish=GetTickCount64()+5000;
    while (!view.report->ready && GetTickCount64()<finish) Sleep(1);
    view.message(WM_TIMER,30,0);
    CHECK(!view.scanning && !view.diffDirty && view.diffView.unsaved==1);
    view.showTool(Tool::Computer);
    CHECK(view.diffDraft && !view.report);
    view.showTool(Tool::TextDiff);
    CHECK(view.diffEdit[0]==edit && controlText(edit)==L"draft");
    CHECK(SendMessageW(edit,SCI_GETSELECTIONSTART,0,0)==5);
    SendMessageW(edit,SCI_UNDO,0,0);
    CHECK(!view.diffView.unsaved && controlText(edit).empty());
    RemoveWindowSubclass(view.hwnd,route,1);
    DestroyWindow(view.hwnd);
    fs::remove_all(root);
    return true;
}

static bool profileSpace(HWND parent,const Path& base) {
    const auto root=base/L"profile";
    Window::data=root/L".wclar";
    fs::create_directories(Window::data);
    const auto file=Window::data/L"space.cache";
    const auto nested=root/L"Downloads"/L"deep";
    fs::create_directories(nested);
    fs::create_directory(root/L"工作");
    std::ofstream(nested/L"note.txt")<<"abc";
    std::ofstream(root/L"工作"/L"x.jpg")<<"12345";
    Window view;
    view.hwnd=parent;
    view.places.push_back({Text::Home,L"",root});
    view.results=CreateWindowW(WC_LISTVIEWW,L"",WS_CHILD|LVS_REPORT|LVS_OWNERDATA,0,0,460,440,parent,nullptr,nullptr,nullptr);
    view.tool=Tool::Space;
    view.content={0,0,1000,720};
    const auto finish=[&] {
        const auto limit=GetTickCount64()+10000;
        while (view.scanning && GetTickCount64()<limit) {
            view.updateSpace();
            if (view.scanning) Sleep(1);
        }
        return !view.scanning && !view.report->provisional && view.report->issue.empty();
    };
    cacheWriter=true;
    view.beginReport(root);
    CHECK(finish() && view.report->total==8 && view.report->stats.all.count==2);
    CHECK(fs::file_size(file)>0 && fs::file_size(file)<=2*1024*1024);
    view.releaseReport();
    Window::spaceHistory.clear();
    Window::spacePrefetch.clear();
    std::ofstream(nested/L"note.txt")<<"changed";
    fs::rename(root/L"工作",root/L"资料");
    view.beginReport(root);
    CHECK(finish() && view.report->total==12 && view.report->stats.all.count==2);
    CHECK(view.report->stats.groups[size_t(SpaceKind::Image)].ranked.front()->path==root/L"资料"/L"x.jpg");
    auto warm=view.startProfile(true,false);
    Window::warmSpace=warm;
    const auto deadline=GetTickCount64()+10000;
    while (!warm->ready && GetTickCount64()<deadline) {
        std::unique_lock guard(warm->batchLock);
        if (warm->profile->preview && warm->profile->preview->stats.all.count==2) break;
        guard.unlock();
        Sleep(1);
    }
    CHECK(!warm->ready && warm->profile->completed==warm->profile->folders);
    fs::remove_all(root/L"资料");
    std::ofstream(nested/L"note.txt")<<"a";
    std::ofstream(root/L"new.mp4")<<"new";
    view.beginReport(root);
    CHECK(view.report==warm && !Window::warmSpace);
    CHECK(finish());
    CHECK(view.report->total==4 && view.report->stats.all.count==2);
    CHECK(!view.report->stats.groups[size_t(SpaceKind::Image)].count);
    view.toolCommand(ScanAgain,0);
    CHECK(finish() && view.report->total==4 && view.report->profile->force);
    CHECK(SetFileAttributesW(file.c_str(),FILE_ATTRIBUTE_NORMAL));
    std::ofstream(file,std::ios::binary|std::ios::trunc)<<"bad";
    std::ofstream(nested/L"note.txt")<<"123456";
    view.beginReport(root);
    CHECK(finish() && view.report->total==9 && fs::file_size(file)>3);
    view.hidden=HiddenFiles;
    view.beginReport(root);
    CHECK(finish() && view.report->total==9+fs::file_size(file));
    view.releaseReport();
    Window::spaceHistory.clear();
    Window::spacePrefetch.clear();
    cacheWriter=false;
    Window::data=base;
    DestroyWindow(view.results);
    return true;
}

static bool directoryCache(const Path& base) {
    const auto file=base/L"tree-test.db";
    constexpr Bytes root=0xFEDC123456789ABC,child=0xABCD123456789ABC;
    constexpr DWORD serial=0xffffabcd;
    SizeTree tree;
    Catalog journal{};
    journal.journal=317;
    journal.cursor=12;
    tree.begin(file,serial,0);
    tree.prepare(root,0,{},{child});
    tree.prepare(child,root,{},{});
    tree.put(child,root,123,123);
    tree.put(root,0,4,127);
    tree.commit(journal);
    tree.close();
    tree.begin(file,serial,HiddenFiles);
    CHECK(tree.get(root).state==CachedDirectory::Missing);
    tree.prepare(root,0,{},{});
    tree.put(root,0,1024,1024);
    tree.commit(journal);
    tree.begin(file,serial,0);
    CHECK(tree.get(child).parent==root && tree.get(child).total==123);
    CHECK(tree.get(root).direct==4 && tree.get(root).total==127);
    vector<Bytes> children;
    tree.children(root,children);
    CHECK(children.size()==1 && children[0]==child);
    tree.prepare(child,root,tree.get(child),{});
    CHECK(tree.get(root).state==CachedDirectory::Descendants);
    tree.commit(journal);
    tree.begin(file,serial,0);
    tree.propagate(root);
    CHECK(tree.get(root).state==CachedDirectory::Descendants);
    tree.put(child,root,456,456);
    tree.propagate(root);
    CHECK(tree.get(root).state==CachedDirectory::Clean && tree.get(root).total==460);
    tree.prepare(root,0,tree.get(root),{});
    CHECK(!tree.get(child).parent);
    tree.rollback();
    CHECK(tree.get(child).parent==root && tree.get(root).state==CachedDirectory::Descendants);
    tree.begin(file,serial,0);
    CHECK(tree.sync(INVALID_HANDLE_VALUE,journal,13,[](size_t){return true;}));
    tree.commit(journal);
    CHECK(tree.get(root).state==CachedDirectory::Missing);
    tree.begin(file,serial,HiddenFiles);
    CHECK(tree.get(root).total==1024);
    tree.rollback();
    return true;
}

static bool regression(const Path& base) {
    Window::data=base;
    Window window;
    window.hwnd=CreateWindowW(L"STATIC",L"",0,0,0,0,0,HWND_MESSAGE,nullptr,nullptr,nullptr);
    window.log=CreateWindowW(WC_LISTVIEWW,L"",WS_CHILD|LVS_REPORT|LVS_OWNERDATA,0,0,600,150,
                             window.hwnd,nullptr,nullptr,nullptr);
    CHECK(window.log);
    CHECK(firstDirectory(base));
    CHECK(directoryCache(base));
    CHECK(spaceMap(window.hwnd,base));
    CHECK(profileSpace(window.hwnd,base));
    CHECK(textComparison(base,window.hwnd));
    const auto left=base/L"left",right=base/L"right";
    fs::create_directory(left);
    fs::create_directory(right);
    const auto source=left/L"report.txt",target=right/source.filename();
    std::ofstream(source)<<"AAAA";
    std::ofstream(target)<<"BBBB";
    const auto compare=[&] {
        Analysis report{};
        report.tool=Tool::Compare;
        report.root=left;
        report.right=right;
        report.run();
        return planSync(report,{0},true,true);
    };
    const auto execute=[&](const Job& job) {
        auto task=std::make_shared<Transfer>();
        runTransfer(window.hwnd,job,task);
        task->reservation.reset();
        return task;
    };
    for (const auto& path:{target,source}) {
        const auto plan=compare();
        CHECK(plan.sync->replacements==1);
        const auto time=fs::last_write_time(path);
        fs::rename(path,base/L"previous");
        std::ofstream(path)<<"CCCC";
        fs::last_write_time(path,time);
        CHECK(execute(plan)->results.front().state==Text::SyncChanged);
        CHECK(std::ifstream(path).peek()=='C');
        fs::remove(path);
        fs::rename(base/L"previous",path);
    }
    CHECK(execute(compare())->results.front().state==Text::Completed);
    CHECK(std::ifstream(target).peek()=='A');
    fs::remove(target);
    Job copy{Copy,{source},right};
    auto cancelled=std::make_shared<Transfer>();
    cancelled->cancelled=true;
    runTransfer(window.hwnd,copy,cancelled);
    CHECK(!fs::exists(target) && cancelled->results.front().state==Text::Cancelled);
    cancelled.reset();

    Window second;
    Window::liveWindows={&window,&second};
    window.jobs.push_back(copy);
    CHECK(Window::conflicts({Cut,{source},base},&second));
    CHECK(!Window::conflicts({Copy,{source},base},&second));
    window.jobs.clear();
    Window::liveWindows.clear();

    window.places.push_back({Text::Home,{},base});
    second.places=window.places;
    second.hwnd=window.hwnd;
    const auto mutex=CreateMutexW(nullptr,FALSE,L"Local\\Wclar.Settings");
    CHECK(WaitForSingleObject(mutex,2000)==WAIT_OBJECT_0);
    const auto started=GetTickCount64();
    window.pendingViews[left].sort=2;
    window.flushViews();
    Sleep(80);
    second.pendingViews[right].grid=3;
    second.flushViews();
    window.pendingViews[left].sort=4;
    window.compact=true;
    window.saveSettings(L"compact");
    second.saveSettings(L"addresses",right.native());
    window.saveSettings(L"addresses",left.native());
    window.saveSettings(L"tags",{},[&] {
        window.tags[source].push_back({1});
        return true;
    });
    second.saveSettings(L"tags",{},[&] {
        second.tags[source].push_back({2});
        return true;
    });
    CHECK(GetTickCount64()-started<1500 && !fs::exists(base/L"settings.json"));
    ReleaseMutex(mutex);
    CloseHandle(mutex);
    window.flushViews(true);
    second.loadSettings();
    CHECK(second.configError.empty() && second.compact && second.views.at(left).sort==4);
    CHECK(second.views.at(right).grid==3 && second.tags.at(source).front().mask==3);
    CHECK(second.addresses.size()==2 && second.addresses[0]==left && second.addresses[1]==right);
    CHECK(!fs::exists(base/L"settings.tmp"));
    window.loadSettings();
    window.saveSettings(L"tags",{},[&] {
        window.tags[source].front().mask=2;
        return true;
    });
    second.saveSettings(L"tags",{},[&] {
        second.tags[source].front().mask=7;
        return true;
    });
    window.pins.push_back(left);
    window.saveSettings(L"pins",left.native());
    second.pins.push_back(right);
    second.saveSettings(L"pins",right.native());
    second.flushViews(true);
    window.loadSettings();
    CHECK(window.tags.at(source).front().mask==6);
    CHECK(window.pins.size()==3 && window.pins[1]==left && window.pins[2]==right);
    window.togglePin(base/L"LEFT");
    window.flushViews(true);
    window.loadSettings();
    CHECK(window.pinAt(left)==window.pins.end() && window.pinAt(right)!=window.pins.end());

    const auto locked=CreateFileW((base/L"settings.tmp").c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,0,nullptr);
    CHECK(locked!=INVALID_HANDLE_VALUE);
    window.pendingViews[left].sort=1;
    window.pendingViews[right].sort=2;
    window.compact=false;
    window.saveSettings(L"compact");
    MSG failed{};
    const auto timeout=GetTickCount64()+5000;
    while (GetTickCount64()<timeout && !PeekMessageW(&failed,window.hwnd,SettingsFailed,SettingsFailed,PM_REMOVE))
        Sleep(5);
    CloseHandle(locked);
    CHECK(failed.message==SettingsFailed);
    second.pendingViews[left].sort=3;
    second.checkItems=true;
    second.saveSettings(L"checkItems");
    second.flushViews(true);
    window.loadSettings();
    CHECK(!window.compact && window.checkItems);
    CHECK(window.views.at(left).sort==3 && window.views.at(right).sort==2);
    std::ofstream(base/L"settings.json")<<R"({"hidden":false,"extensions":true,"compact":false,"pins":[],"workspaces":[],)"
        <<R"("indexLimitMiB":128,"indexExclusions":" node_modules ; ; D:\\Cache\\ "})";
    window.loadSettings();
    CHECK(window.configError.empty() && window.indexExclusions.size()==2);
    CHECK(window.indexExclusions[0]==L"node_modules" && window.indexExclusions[1]==L"D:\\Cache");
    window.indexExclusions.push_back(right/L"build;test");
    window.saveSettings(L"indexExclusions");
    window.flushViews(true);
    second.loadSettings();
    CHECK(second.indexExclusions==window.indexExclusions);
    Catalog exclusions{base};
    exclusions.exclusions=second.indexExclusions;
    CHECK(exclusions.skips(left/L"NODE_MODULES") && exclusions.skips(right/L"build;test"/L"child"));
    CHECK(!exclusions.skips(left/L"build;test") && !exclusions.skips(right/L"build;test2"));

    const auto another=left/L"other.txt";
    std::ofstream(another)<<"other";
    Job batch{Copy,{},right};
    for (int i=0;i<1200;++i) {
        const auto path=i==0?source:i==1?another:left/(to_wstring(i)+L".txt");
        if (i>=2) std::ofstream(path)<<"connection timeout";
        batch.sources.push_back(path);
    }
    const auto first=CreateFileW(source.c_str(),GENERIC_WRITE,0,nullptr,OPEN_EXISTING,0,nullptr);
    const auto next=CreateFileW(another.c_str(),GENERIC_WRITE,0,nullptr,OPEN_EXISTING,0,nullptr);
    CHECK(first!=INVALID_HANDLE_VALUE && next!=INVALID_HANDLE_VALUE);
    auto copied=execute(batch);
    CloseHandle(first);
    CloseHandle(next);
    window.recordResults(batch,copied->results);
    CHECK(window.taskTotals[Result::Failure]==2 && window.taskTotals[Result::Success]==1198);
    CHECK(window.tasks && window.history.size()==1000 && window.history.front().retry);
    window.failuresOnly=true;
    window.displayTasks();
    CHECK(window.taskRows.size()==2 && ListView_GetItemCount(window.log)==2);
    window.retryTask(true);
    CHECK(window.jobs.size()==1 && window.jobs.front().sources.size()==2);
    MSG msg{};
    bool finished=false;
    const auto until=GetTickCount64()+10000;
    while (GetTickCount64()<until) {
        if (PeekMessageW(&msg,window.hwnd,TransferReady,TransferReady,PM_REMOVE)) {
            if (msg.wParam==window.jobs.front().number) {
                finished=true;
                break;
            }
            continue;
        }
        Sleep(10);
    }
    CHECK(finished && fs::exists(target) && fs::exists(right/another.filename()));
    {
        std::lock_guard guard(window.transfer->lock);
        CHECK(window.transfer->done==2);
    }
    window.transfer.reset();
    window.jobs.clear();
    const auto moved=execute({Cut,{another},base});
    CHECK(moved->moves.size()==1 && !fs::exists(another));
    CHECK(applyNames(window.hwnd,moved->moves,true) && fs::exists(another));
    CHECK(applyNames(window.hwnd,moved->moves,false) && !fs::exists(another));

    const auto copiedFile=base/source.filename();
    auto snapshot=execute({Copy,{source},base});
    CHECK(snapshot->created.size()==1 && snapshot->created.front().contents==4);
    Job undoCopy{Recycle,{copiedFile}};
    undoCopy.playback=Undo;
    undoCopy.expected=snapshot->created;
    const auto written=fs::last_write_time(copiedFile);
    std::ofstream(copiedFile,std::ios::app)<<"12345";
    fs::last_write_time(copiedFile,written);
    CHECK(execute(undoCopy)->results.front().state==Text::SourceChanged && fs::file_size(copiedFile)==9);
    if (snapshot->created.front().changed) {
        Sleep(20);
        std::ofstream(copiedFile)<<"ZZZZ";
        fs::last_write_time(copiedFile,written);
        CHECK(execute(undoCopy)->results.front().state==Text::SourceChanged && fs::exists(copiedFile));
    }

    const auto alpha=base/L"alpha",beta=base/L"beta";
    std::ofstream(alpha)<<"a";
    std::ofstream(beta)<<"b";
    Job swap{Rename,{alpha,beta}};
    swap.expected={{alpha,beta},{beta,alpha}};
    for (auto& row:swap.expected) CHECK(identity(row.before,row.volume,row.id));
    CHECK(execute(swap)->completedWork==4 && std::ifstream(alpha).peek()=='b');
    swap.playback=Undo;
    swap.sources={beta,alpha};
    CHECK(execute(swap)->completedWork==4 && std::ifstream(alpha).peek()=='a');
    swap.playback=Redo;
    swap.sources={alpha,beta};
    swap.expected.back().after=base/L"missing"/L"file";
    CHECK(execute(swap)->results.front().state==Text::Failed);
    CHECK(std::ifstream(alpha).peek()=='a' && std::ifstream(beta).peek()=='b');
    CHECK(fs::is_empty(base/L"Recovery"));

    const auto search=std::make_shared<Scan>();
    std::jthread reader([&] {
        searchContent(window.hwnd,0,left,{search,L"content:\"connection timeout\" ext:txt",0,false,0});
    });
    while (true) {
        std::unique_lock guard(search->lock);
        if (search->pending.empty()) {
            guard.unlock();
            Sleep(5);
            continue;
        }
        auto batchResult=std::move(search->pending.front());
        search->pending.pop_front();
        search->space.notify_one();
        if (batchResult.finished) {
            CHECK(batchResult.order.size()==1198);
            break;
        }
        search->storage.push_back(std::move(batchResult.items));
    }
    reader.join();
    CHECK(search->excerpts.size()==1198);
    vector<Catalog> catalogs{Catalog{left}};
    auto& folder=catalogs.front().folders.emplace_back(left);
    folder.add(L"项目合同.pdf",0,1024,{});
    folder.add(L"IMG_0001.jpg",0,2048,{});
    std::atomic_bool stop=false;
    for (const auto query:{L"size:>1kb size:=1kb",L"size:=1kb size:>1kb",L"size:1kb size:2kb",
                          L"size:2kb size:1kb",L"size:2kb size:0..1kb",L"size:<0b size:0b"}) {
        const auto empty=findNames(catalogs,{std::make_shared<Scan>(),query,0,false,0},stop);
        CHECK(empty.finished && empty.order.empty() && empty.hint==tr(Text::NoMatch));
    }
    CHECK(!findNames(catalogs,{std::make_shared<Scan>(),L"size:2kb..1kb",0,false,0},stop).hint.empty());
    for (const auto query:{L"size:1kb..2kb size:=2kb",L"size:>=1kb size:1kb",L"xmht",L"xiangmu ext:pdf",L"IMG_????.jpg",L"type:image"})
        CHECK(findNames(catalogs,{std::make_shared<Scan>(),query,0,false,0},stop).order.size()==1);

    folder.add(L"abcdefghijklmnop_MiXeD_项目.TXT",0,4096,{});
    for (const auto query:{L"mixed",L"ed_xm",L"'p_mixed",L"xiangmu.txt"})
        CHECK(findNames(catalogs,{std::make_shared<Scan>(),query,0,false,0},stop).order.size()==1);

    vector<Catalog> disk{Catalog{left}};
    disk.front().mft=true;
    auto& names=disk.front().folders.emplace_back(left);
    for (const auto name:{L"0-missing.txt",L"10.txt",L"2.txt",L"report.txt"})
        names.add(name,FILE_ATTRIBUTE_NORMAL,ULLONG_MAX,{});
    SearchRequest files{std::make_shared<Scan>(),L"*.txt",0,false,0};
    files.scan->resultLimit=2;
    const auto resolved=findNames(disk,files,stop);
    CHECK(resolved.limited && resolved.order.size()==2);
    CHECK(resolved.order[0]->name==L"2.txt" && resolved.order[1]->name==L"10.txt");
    CHECK(resolved.order[0]->size==18 && resolved.order[1]->modified.dwHighDateTime);
    CHECK(!resolved.remainder && files.scan->matches && files.scan->matches->ranked.size()==2);
    files.scan->resultLimit=3;
    const auto complete=files.scan->matches->page(files,stop);
    CHECK(!complete.limited && complete.order.size()==3 && complete.order[2]->name==L"report.txt");
    files.text=L"size:4b";
    const auto sized=findNames(disk,files,stop);
    CHECK(sized.order.size()==1 && sized.order.front()->name==source.filename());

    for (int n=0;n<400;++n) names.add(L"0-missing"+to_wstring(n)+L".txt",0,ULLONG_MAX,{});
    for (int n=11;n<=250;++n) names.add(to_wstring(n)+L".txt",0,ULLONG_MAX,{});
    files.text=L"*.txt";
    files.scan->resultLimit=8;
    const auto refill=findNames(disk,files,stop);
    CHECK(refill.limited && refill.order.size()==8 && refill.order[7]->name==L"16.txt");
    fs::remove(left/L"2.txt");
    std::ofstream(left/L"10.txt")<<"new";
    files.scan->resultLimit=12;
    files.scan->lookahead=12;
    const auto refreshed=files.scan->matches->page(files,stop);
    CHECK(refreshed.limited && refreshed.order.size()==12);
    CHECK(refreshed.order.front()->size==3);
    for (size_t i=0;i<refreshed.order.size();++i) CHECK(refreshed.order[i]->name==to_wstring(i+10)+L".txt");
    files.scan->resultLimit=300;
    const auto restored=files.scan->matches->page(files,stop);
    CHECK(!restored.limited && restored.order.size()==242 && restored.order.back()->name==L"report.txt");

    disk.emplace_back(right).folders.emplace_back(right).add(L"1.txt",FILE_ATTRIBUTE_NORMAL,42,{});
    files.scan->resultLimit=2;
    const auto mixedDrives=findNames(disk,files,stop);
    CHECK(mixedDrives.order.size()==2 && mixedDrives.order.front()->size==42 && files.scan->matches);
    files.scan->resultLimit=3;
    const auto mixedPage=files.scan->matches->page(files,stop);
    CHECK(mixedPage.order.size()==3 && mixedPage.order.front()->size==42 && mixedPage.order[1]->size==3);

    vector<Catalog> large{Catalog{base}};
    auto& many=large.front().folders.emplace_back(base);
    FILETIME today;
    GetSystemTimeAsFileTime(&today);
    for (int n=270003;n>0;--n)
        many.add(L"sample-"+to_wstring(n)+L".dat",FILE_ATTRIBUTE_NORMAL,n,n%2?today:FILETIME{});
    NarrowSearch previous;
    SearchRequest broad{std::make_shared<Scan>(),L"sample",0,false,0};
    FastSearch::Client client{nullptr,window.hwnd,0,broad,true};
    const auto ranked=findNames(large,broad,stop,&client,&previous);
    CHECK(ranked.limited && ranked.order.size()==searchPage && broad.scan->matches);
    CHECK(broad.scan->pending.size()==1 && broad.scan->pending.front().order.size()==256);
    CHECK(!broad.scan->pending.front().finished);
    broad.scan->resultLimit=2*searchPage;
    const auto more=broad.scan->matches->page(broad,stop);
    CHECK(more.limited && more.order.size()==2*searchPage);
    for (size_t i=0;i<more.order.size();++i) CHECK(more.order[i]->size==i+1);
    broad.scan=std::make_shared<Scan>();
    const auto repeated=findNames(large,broad,stop,nullptr,&previous);
    CHECK(repeated.limited && repeated.order.size()==searchPage && repeated.order.back()->size==searchPage);
    broad.text=L"sample-27000";
    const auto narrowed=findNames(large,broad,stop,nullptr,&previous);
    CHECK(narrowed.order.size()==5 && narrowed.order.back()->size==270003);
    broad.text=L"sample-270002";
    const auto exact=findNames(large,broad,stop,nullptr,&previous);
    CHECK(exact.order.size()==1 && exact.order.front()->size==270002);
    broad.text=L"size:269990b..270000b";
    broad.descending=true;
    broad.scan->resultLimit=3;
    const auto subset=findNames(large,broad,stop,nullptr,&previous);
    CHECK(subset.limited && subset.order.size()==3 && subset.order.front()->size==270000);
    broad.scan->resultLimit=12;
    const auto tail=broad.scan->matches->page(broad,stop);
    CHECK(!tail.limited && tail.order.size()==11 && tail.order.back()->size==269990);
    broad.text=L"ext:dat size:1000b..200000b dm:today";
    broad.descending=false;
    broad.scan->resultLimit=searchPage;
    const auto filtered=findNames(large,broad,stop);
    CHECK(filtered.limited && filtered.order.size()==searchPage);
    for (size_t i=0;i<filtered.order.size();++i) CHECK(filtered.order[i]->size==1001+2*i);
    broad.scan->cancel();
    CHECK(!findNames(large,broad,stop).finished);

    // Compare sampled pages and parallel merges with a full serial sort of the same rows.
    vector<Catalog> mixed{Catalog{base}};
    vector<Entry> rows;
    for (unsigned group=0;group<67;++group) {
        const auto parent=std::make_shared<const Path>(base/to_wstring(group));
        auto& part=mixed.front().folders.emplace_back(*parent);
        for (unsigned i=0;i<991;++i) {
            const auto n=i*307%991;
            const auto flags=n%17==0?FILE_ATTRIBUTE_DIRECTORY:FILE_ATTRIBUTE_ARCHIVE;
            const auto name=(n%3?L"项目":L"Report")+to_wstring(n)+(n%2?L".txt":L".png");
            const FILETIME modified{n%71,1};
            const auto size=group*1000+n;
            part.add(name,flags,size,modified);
            rows.emplace_back(name,parent,modified,size,flags);
        }
    }
    for (const int column:{0,1,2,3,4,6}) {
        SearchRequest query{std::make_shared<Scan>(),L"*",column,column%2!=0,0};
        vector<const Entry*> sorted;
        for (const auto& row:rows) sorted.push_back(&row);
        CHECK(sortRows(sorted,column,query.descending,query.scan->cancelled));
        const auto firstPage=findNames(mixed,query,stop);
        CHECK(firstPage.limited && firstPage.order.size()==searchPage && query.scan->matches);
        query.scan->resultLimit=3*searchPage;
        const auto extended=query.scan->matches->page(query,stop);
        CHECK(extended.limited && extended.order.size()==3*searchPage);
        for (size_t i=0;i<extended.order.size();++i) {
            CHECK(extended.order[i]->size==sorted[i]->size);
            if (i<searchPage) CHECK(firstPage.order[i]->size==sorted[i]->size);
        }
    }

    const auto cache=base/L"Index";
    fs::create_directory(cache);
    std::ofstream(cache/L"12.mfi")<<"bad";
    std::ofstream(cache/L"unrelated.mfi")<<"keep";
    CHECK(manageIndexes(cache,IndexAction::Clean).bytes==0 && !fs::exists(cache/L"12.mfi"));
    CHECK(fs::exists(cache/L"unrelated.mfi"));
    const auto old=cache/L"42.mfi";
    std::ofstream(old)<<"obsolete";
    const auto handle=CreateFileW(old.c_str(),FILE_WRITE_ATTRIBUTES,0,nullptr,OPEN_EXISTING,0,nullptr);
    const FILETIME early{0,0x01d00000};
    CHECK(SetFileTime(handle,nullptr,&early,&early));
    CloseHandle(handle);
    CHECK(manageIndexes(cache,IndexAction::Trim).bytes==0 && !fs::exists(old));
    std::ofstream(cache/L"17.mfi")<<"current";
    CHECK(manageIndexes(cache,IndexAction::Measure).bytes==7);
    CHECK(manageIndexes(cache,IndexAction::Clear).bytes==0 && fs::exists(cache/L"unrelated.mfi"));
    constexpr Bytes mib=1ULL<<20;
    CHECK(indexBudget(2000*mib,100*mib)==100*mib);
    CHECK(indexBudget(50000*mib,10*mib)==512*mib);
    CHECK(indexBudget(50000*mib,640*mib)==1280*mib);
    CHECK(indexBudget(50000*mib,1500*mib)==2048*mib);
    fs::create_directory(left/L"node_modules");
    std::ofstream(left/L"node_modules"/L"report-copy.txt")<<"excluded";
    const auto engine=FastSearch::acquire(cache/L"unrelated.mfi",{left},window.indexExclusions);
    const auto scan=std::make_shared<Scan>();
    cacheWriter=true;
    engine->submit(&window.panes[0],window.hwnd,0,{scan,L"report",0,false,0},true);
    bool memoryOnly=false;
    const auto deadline=GetTickCount64()+15000;
    while (!memoryOnly && GetTickCount64()<deadline) {
        Sleep(10);
        std::lock_guard guard(scan->lock);
        for (const auto& item:scan->pending)
            if (item.finished && item.order.size()==1 && item.status.find(tr(Text::MemoryOnly))!=wstring::npos)
                memoryOnly=true;
        scan->pending.clear();
        scan->space.notify_one();
    }
    scan->cancel();
    engine->detach(&window.panes[0]);
    while (engine.use_count()>1 && GetTickCount64()<deadline) Sleep(10);
    cacheWriter=false;
    CHECK(memoryOnly && engine.use_count()==1 && manageIndexes(cache,IndexAction::Measure).bytes==0);

    const auto a=base/L"folder-a",b=base/L"folder-b";
    fs::create_directory(a);
    fs::create_directories(b/L"child");
    std::ofstream(a/L"one")<<"123";
    std::ofstream(b/L"child"/L"two")<<"12345";
    FolderSizes sizes;
    sizes.open(base);
    sizes.transfer(true);
    const auto submit=[&](SizeWork work) {
        auto job=std::make_shared<Analysis>();
        job->tool=Tool::Browse;
        job->root=base;
        job->hidden=0;
        job->rows={{a},{b}};
        sizes.submit({job,SizeMode::Automatic,true,false,work,-1});
        return job;
    };
    const auto background=submit(SizeWork::Sort);
    const auto selected=submit(SizeWork::Selection);
    const auto peer=submit(SizeWork::Selection);
    sizes.transfer(false);
    const auto wait=[](const auto& job) {
        const auto end=GetTickCount64()+5000;
        while (!job->ready && GetTickCount64()<end) Sleep(5);
        return job->ready.load();
    };
    CHECK(wait(background) && wait(selected) && wait(peer));
    CHECK(selected->checked==2 && !peer->checked && !background->checked);
    CHECK(sizes.get(a,0).bytes==3 && sizes.get(b,0).bytes==5 && !sizes.get(a,HiddenFiles).measured);
    sizes.invalidate(b/L"child"/L"two");
    const auto stale=sizes.get(b,0);
    CHECK(stale.bytes==5 && !stale.currentAt(GetTickCount64(),0));
    std::ofstream(b/L"child"/L"two")<<"1234567";
    const auto missingOnly=submit(SizeWork::Missing);
    CHECK(wait(missingOnly) && missingOnly->checked==1 && sizes.get(b,0).bytes==7);
    sizes.invalidate(b,true);
    CHECK(!sizes.get(b,0).measured && sizes.get(a,0).measured>1);
    const auto branch=base/L"branch";
    for (const auto& path:{base,branch,branch/L"sub",base/L"branch-old",base/L"branch2"})
        sizes.remember(path,{15,100});
    sizes.invalidateBatch({branch.native(),(branch/L"sub").native(),(base/L"BRANCH").native(),(b/L"x").native()});
    CHECK(sizes.get(base,0).measured==1 && sizes.get(branch,0).measured==1 && sizes.get(branch/L"sub",0).measured==1);
    CHECK(sizes.get(base/L"branch-old",0).measured==100 && sizes.get(base/L"branch2",0).measured==100);

    const auto sizeFile=base/L"FolderSize"/L"tree.db";
    fs::create_directories(sizeFile.parent_path());
    std::ofstream(sizeFile)<<"cache";
    sizes.clear();
    CHECK(fs::exists(sizeFile) && sizes.get(a,0).measured>1);
    const auto idle=[&] {
        const auto end=GetTickCount64()+5000;
        while (sizes.cacheState==FolderSizes::CacheState::Clearing && GetTickCount64()<end) Sleep(5);
        return sizes.cacheState.load();
    };
    cacheWriter=true;
    const auto held=CreateFileW(sizeFile.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
    CHECK(held!=INVALID_HANDLE_VALUE);
    sizes.clear();
    CHECK(idle()==FolderSizes::CacheState::Failed && sizes.diskBytes==5 && fs::exists(sizeFile));
    CloseHandle(held);
    sizes.clear();
    CHECK(idle()==FolderSizes::CacheState::Ready && !sizes.diskBytes && !fs::exists(sizeFile));
    cacheWriter=false;
    DestroyWindow(window.hwnd);
    return true;
}

int wmain() {
    OleInitialize(nullptr);
    InitCommonControls();
    const auto base=fs::temp_directory_path()/(L"WclarTests-"+to_wstring(GetCurrentProcessId())+L"-"+to_wstring(GetTickCount64()));
    if (!fs::create_directory(base)) return 1;
    const bool passed=regression(base);
    fs::remove_all(base);
    OleUninitialize();
    if (!passed) return 1;
    std::puts("Passed: first directory layout and listing, text comparison, byte offsets, Unicode highlighting, editor undo and folding, space map grouping and navigation, profile cache and warm handoff, session results and rescan, synchronization, cancellation, multi-window conflicts, retry, undo/redo, content search, parallel matching, MFT refill, filtered pagination, settings merging, index limits and cleanup, compact directory cache, folder size priorities, deduplication and refill");
    return 0;
}
