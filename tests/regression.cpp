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
    std::puts("Passed: synchronization, cancellation, multi-window conflicts, retry, undo/redo, content search, parallel matching, MFT refill, filtered pagination, settings merging, index limits and cleanup, folder size priorities, deduplication and refill");
    return 0;
}
