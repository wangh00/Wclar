#include "ui/window.h"
#include <cstdio>
#include <fstream>

namespace fs=std::filesystem;

#define CHECK(test) do { if (!(test)) { std::fprintf(stderr,"Line %d: %s\n",__LINE__,#test); return false; } } while (0)

static bool regression(const Path& base) {
    Window::data=base;
    Window window;
    window.hwnd=CreateWindowW(L"STATIC",L"",0,0,0,0,0,HWND_MESSAGE,nullptr,nullptr,nullptr);
    window.log=CreateWindowW(WC_LISTVIEWW,L"",WS_CHILD|LVS_REPORT|LVS_OWNERDATA,0,0,600,150,
                             window.hwnd,nullptr,nullptr,nullptr);
    CHECK(window.log);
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
    for (const auto query:{L"xmht",L"xiangmu ext:pdf",L"IMG_????.jpg",L"type:image"})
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
    files.text=L"size:4b";
    const auto sized=findNames(disk,files,stop);
    CHECK(sized.order.size()==1 && sized.order.front()->name==source.filename());

    vector<Catalog> large{Catalog{base}};
    auto& many=large.front().folders.emplace_back(base);
    for (int n=270003;n>0;--n)
        many.add(L"sample-"+to_wstring(n)+L".dat",FILE_ATTRIBUTE_NORMAL,n,{});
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
    std::puts("Passed: synchronization, cancellation, multi-window conflicts, retry, undo/redo, content search, parallel matching, MFT attributes, pagination and cleanup");
    return 0;
}
