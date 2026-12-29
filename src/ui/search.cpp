#include "glass.h"
#include "filesystem/remote.h"
#include "app/update.h"
#include "ids.h"
#include <windowsx.h>
#include <commdlg.h>
#include <dlgs.h>
#include <objidl.h>
#include <gdiplus.h>
#include <uxtheme.h>
#include <optional>

namespace {
constexpr int presets[]{0,1,7,30};
constexpr int fields[]{ID_NAME,ID_TYPES,ID_MIN,ID_MAX,ID_DAYS,ID_QUERY_CONTENT};
constexpr Text regions[]{Text::SideBar,Text::TopBar,Text::MainArea};
constexpr Text levels[]{Text::OffSizes,Text::MotionLow,Text::MotionNormal};
constexpr LPCWSTR developerFolders[]{L"node_modules",L".git",L"__pycache__",L".pnpm-store",L".cache",L"target"};

wstring skipReason(const SkippedPath& item) {
    if (item.tag==IO_REPARSE_TAG_SYMLINK) return tr(Text::SkipSymlink);
    if (item.tag==IO_REPARSE_TAG_MOUNT_POINT) return tr(Text::SkipJunction);
    if (!item.error) {
        if (!item.tag) return tr(Text::SkipReparse);
        wchar_t tag[16];
        swprintf_s(tag,L"  0x%08X",item.tag);
        return tr(Text::SkipReparse)+wstring(tag);
    }
    wstring reason;
    switch (item.error) {
    case ERROR_ACCESS_DENIED: reason=tr(Text::SkipDenied); break;
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND: reason=tr(Text::SkipMissing); break;
    case ERROR_SHARING_VIOLATION: reason=tr(Text::SkipBusy); break;
    default:
        reason=errorText(item.error);
        reason.resize(reason.find_last_not_of(L"\r\n ")+1);
    }
    if (item.partial) reason=wstring(tr(Text::SkipInterrupted))+L" · "+reason;
    return reason+L"  ("+to_wstring(item.error)+L")";
}

struct SkipList {
    Window& owner;
    HWND dialog{},list{};
    int filter=ID_SKIP_ALL;
    size_t loaded=0;
    bool scanning=false;
    vector<size_t> rows,targets;
    std::shared_ptr<Analysis> retry;
    wstring status;
    RECT statusBox{};

    ~SkipList() {
        if (retry) retry->cancelled=true;
    }

    bool retryable(const SkippedPath& item) const {
        return item.error && !item.partial && item.path!=owner.report->root;
    }

    void changed() {
        const auto& items=owner.report->details.items;
        const int first=ListView_GetNextItem(list,-1,LVNI_SELECTED);
        const auto* item=first<0?nullptr:items[rows[first]].get();
        ShowWindow(GetDlgItem(dialog,ID_SKIP_PATH),item?SW_SHOWNA:SW_HIDE);
        if (item) SetDlgItemTextW(dialog,ID_SKIP_PATH,item->path.c_str());
        EnableWindow(GetDlgItem(dialog,ID_SKIP_COPY),item!=nullptr);
        SetDlgItemTextW(dialog,ID_SKIP_RETRY,tr(item?Text::SkipRetryPick:Text::SkipRetry));
        bool enabled=false;
        if (!item) enabled=std::ranges::any_of(rows,[&](size_t i){return retryable(*items[i]);});
        for (int i=first;i>=0 && !enabled;i=ListView_GetNextItem(list,i,LVNI_SELECTED))
            enabled=retryable(*items[rows[i]]);
        EnableWindow(GetDlgItem(dialog,ID_SKIP_RETRY),enabled && !owner.scanning && !retry);
        EnableWindow(GetDlgItem(dialog,ID_SKIP_RESCAN),!retry);
        status.clear();
        const auto selected=ListView_GetSelectedCount(list);
        if (selected>1) status=tr(Text::Selected)+to_wstring(selected)+tr(Text::Items);
        if (selected==1 && !item->error) status=tr(Text::SkipLinkHint);
        if (selected==1 && item->error && !retryable(*item)) status=tr(Text::SkipFullHint);
        InvalidateRect(dialog,&statusBox,FALSE);
    }

    void refresh(bool reset) {
        const auto& job=*owner.report;
        const auto& items=job.details.items;
        if (reset) {
            ListView_SetItemCount(list,0);
            rows.clear();
            loaded=0;
        }
        for (;loaded<items.size();++loaded) {
            const bool link=!items[loaded]->error;
            if (filter==ID_SKIP_ERRORS && link) continue;
            if (filter==ID_SKIP_LINKS && !link) continue;
            rows.push_back(loaded);
        }
        scanning=owner.scanning;
        ListView_SetItemCountEx(list,int(rows.size()),LVSICF_NOSCROLL);
        InvalidateRect(list,nullptr,FALSE);
        SetDlgItemTextW(dialog,ID_SKIP_ALL,(tr(Text::All)+wstring(L"  ")+to_wstring(job.skipped)).c_str());
        SetDlgItemTextW(dialog,ID_SKIP_ERRORS,(tr(Text::Unreadable)+wstring(L"  ")+to_wstring(job.skipped-job.links)).c_str());
        SetDlgItemTextW(dialog,ID_SKIP_LINKS,(tr(Text::SkipLinks)+wstring(L"  ")+to_wstring(job.links)).c_str());
        changed();
        const RECT limit{owner.px(400),owner.px(14),owner.px(649),owner.px(49)};
        InvalidateRect(dialog,&limit,FALSE);
    }

    void copy() {
        vector<Path> paths;
        for (int i=ListView_GetNextItem(list,-1,LVNI_SELECTED);i>=0;i=ListView_GetNextItem(list,i,LVNI_SELECTED))
            paths.push_back(owner.report->details.items[rows[i]]->path);
        if (paths.empty() || !clipboard(dialog,CopyPath,paths)) return;
        status=tr(Text::SkipCopied)+wstring(L"  ·  ")+to_wstring(paths.size());
        InvalidateRect(dialog,&statusBox,FALSE);
    }

    void startRetry() {
        vector<Path> paths;
        targets.clear();
        const bool selected=ListView_GetSelectedCount(list)!=0;
        for (int i=0;i<int(rows.size());++i) {
            if (selected && !ListView_GetItemState(list,i,LVIS_SELECTED)) continue;
            const auto& item=*owner.report->details.items[rows[i]];
            if (!retryable(item)) continue;
            paths.push_back(item.path);
            targets.push_back(rows[i]);
        }
        retry=std::make_shared<Analysis>();
        retry->tool=Tool::Space;
        retry->hidden=owner.report->hidden;
        std::thread(&Analysis::retryFolders,retry,std::move(paths)).detach();
        changed();
        SetTimer(dialog,2,100,nullptr);
    }

    void tick() {
        if (retry && !retry->ready) {
            InvalidateRect(dialog,&statusBox,FALSE);
            return;
        }
        if (retry) {
            const auto failed=std::ranges::count_if(retry->pending.changes,[](const auto& change) {
                return change.skipped!=0;
            });
            ListView_SetItemCount(list,0);
            owner.applySpaceRetry(*retry,targets);
            retry.reset();
            refresh(true);
            status=tr(Text::SkipSuccess)+to_wstring(targets.size()-failed)+L"     "+tr(Text::SkipFailed)+to_wstring(failed);
        }
        if (scanning!=owner.scanning || loaded!=owner.report->details.items.size()) refresh(false);
        if (!owner.scanning) KillTimer(dialog,2);
    }

    void notify(NMHDR& header) {
        if (header.code==LVN_ITEMCHANGED || header.code==LVN_ODSTATECHANGED) {
            changed();
            return;
        }
        if (header.code==LVN_KEYDOWN) {
            const auto key=reinterpret_cast<const NMLVKEYDOWN&>(header).wVKey;
            if (GetKeyState(VK_CONTROL)>=0) return;
            if (key=='C') copy();
            if (key=='A') ListView_SetItemState(list,-1,LVIS_SELECTED,LVIS_SELECTED);
            return;
        }
        if (header.code==LVN_GETDISPINFOW) {
            const auto& view=reinterpret_cast<const NMLVDISPINFOW&>(header).item;
            if (!(view.mask&LVIF_TEXT)) return;
            const auto& item=*owner.report->details.items[rows[view.iItem]];
            const auto value=view.iSubItem==0?item.path.native():skipReason(item);
            lstrcpynW(view.pszText,value.c_str(),view.cchTextMax);
            return;
        }
        if (header.code!=NM_CUSTOMDRAW) return;
        const auto& paint=reinterpret_cast<const NMCUSTOMDRAW&>(header);
        if (paint.dwDrawStage==CDDS_PREPAINT) {
            SetWindowLongPtrW(dialog,DWLP_MSGRESULT,CDRF_NOTIFYITEMDRAW|CDRF_NOTIFYPOSTPAINT);
            return;
        }
        if (paint.dwDrawStage==CDDS_POSTPAINT && rows.empty()) {
            RECT area;
            GetClientRect(list,&area);
            label(paint.hdc,area,tr(Text::SkipNoItems),owner.font,muted,DT_CENTER);
        }
        if (paint.dwDrawStage!=CDDS_ITEMPREPAINT) return;
        const int i=int(paint.dwItemSpec);
        const auto& item=*owner.report->details.items[rows[i]];
        const bool selected=ListView_GetItemState(list,i,LVIS_SELECTED)!=0;
        const bool hot=ListView_GetHotItem(list)==i;
        RECT box;
        ListView_GetItemRect(list,i,&box,LVIR_BOUNDS);
        const auto shade=i%2?panel:white;
        fill(paint.hdc,box,selected?line:hot?pale:shade);
        SetBkMode(paint.hdc,TRANSPARENT);
        const int split=ListView_GetColumnWidth(list,0);
        const auto color=night?muted:item.error?RGB(146,87,37):RGB(85,102,128);
        const auto icon=item.error?L"\uE7BA":L"\uE71B";
        label(paint.hdc,{0,box.top,owner.px(34),box.bottom},selected?L"\uE73E":icon,owner.symbolSmall,selected?ink:color,DT_CENTER);
        RECT pathBox{owner.px(36),box.top,split-owner.px(14),box.bottom};
        SelectObject(paint.hdc,owner.font);
        SIZE size;
        GetTextExtentPoint32W(paint.hdc,item.path.c_str(),int(item.path.native().size()),&size);
        const auto name=size.cx<=pathBox.right-pathBox.left?item.path.native():
            L"…\\"+item.path.lexically_relative(owner.report->root).native();
        label(paint.hdc,pathBox,name,owner.font,ink,DT_PATH_ELLIPSIS);
        label(paint.hdc,{split,box.top,box.right-owner.px(7),box.bottom},skipReason(item),owner.captionFont,color);
        SetWindowLongPtrW(dialog,DWLP_MSGRESULT,CDRF_SKIPDEFAULT);
    }
};

struct QuickList {
    HWND list{};
    vector<Path> paths;
    size_t pinnedCount=0;
    vector<size_t> changed;

    auto find(const Path& path) const {
        return std::ranges::find_if(paths,[&](const Path& item){return !_wcsicmp(item.c_str(),path.c_str());});
    }

    void add(const Path& path,bool checked) {
        const auto index=paths.size();
        paths.push_back(path);
        SendMessageW(list,LB_ADDSTRING,0,reinterpret_cast<LPARAM>(path.c_str()));
        if (checked) SendMessageW(list,LB_SETSEL,TRUE,index);
    }

    void choose(HWND dialog) {
        const auto path=chooseFolder(dialog,tr(Text::AddFolder));
        if (path.empty()) return;
        const auto found=find(path);
        const auto index=found-paths.begin();
        if (found==paths.end()) add(path,false);
        SendMessageW(list,LB_SETSEL,TRUE,index);
        SendMessageW(list,LB_SETCARETINDEX,index,FALSE);
        SetFocus(list);
    }
};

struct DialogPanel {
    Window& owner;
    Query* query=nullptr;
    SkipList* skipped=nullptr;
    QuickList* quick=nullptr;
    static constexpr int rail=172;
    static constexpr int sections[]{ID_GENERAL_PAGE,ID_APPEARANCE,ID_FILES_PAGE,ID_SIZE_PAGE,
                                    ID_SEARCH_PAGE,ID_NETWORK_PAGE,ID_CUSTOMIZE,ID_UPDATES,ID_ABOUT_PAGE};
    static constexpr Text pages[]{Text::GeneralPage,Text::StylePage,Text::FilesPage,Text::FolderSizes,
                                  Text::Search,Text::BrowseNetwork,Text::KeysPage,Text::Updates,Text::AboutPage};
    static constexpr Command actions[]{Fast,Search,SearchHelp,RemoteConnections,NetworkPlaces,MapDrive};
    static constexpr int languages[]{ID_SYSTEM,ID_SIMPLIFIED,ID_TRADITIONAL,ID_ENGLISH};
    static constexpr int railStep=45,languageStep=44,sizeStep=40,updateStep=33;
    int page=ID_GENERAL_PAGE;
    int inset=0;
    int commandRow=0;
    bool styleChanged=false;
    static constexpr int sliderTop(int index) { return 194+index*34; }
    static constexpr int themeWidth=129,motionWidth=86;
    Transition styleMotion;
    ListSnapshot cleanPanel,controlBuffer;
    ListSnapshot previousTheme;
    BYTE themeOpacity=0,pageOpacity=0;
    int movingGroup=0;
    float previousChoice=0;
    struct IndexWork {
        IndexUsage usage;
        std::atomic_bool ready=false;
    };
    std::shared_ptr<IndexWork> indexWork;
    IndexUsage indexUsage;
    HWND dialog{};
    DialogShade shade;
    HDC background{};
    HBITMAP bitmap{};
    HICON aboutIcon{},updateIcon{};
    RECT frame{};
    RECT inputs[std::size(fields)]{};
    double start=0;
    float visibility=1,closeFrom=1;
    int result=0;
    LPCWSTR error=nullptr;

    ~DialogPanel() {
        if (aboutIcon) DestroyIcon(aboutIcon);
        if (updateIcon) DestroyIcon(updateIcon);
        DeleteDC(background);
        DeleteObject(bitmap);
    }

    int px(int value) const { return owner.px(value); }
    RECT box(int left,int top,int right,int bottom) const {
        return {px(left+inset),px(top),px(right+inset),px(bottom)};
    }

    void drawLogo(HDC dc) {
        const bool about=page==ID_ABOUT_PAGE;
        auto& icon=about?aboutIcon:updateIcon;
        const int pixels=px(about?96:48);
        if (!icon && FAILED(LoadIconWithScaleDown(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(ID_APP_ICON),
                                                pixels,pixels,&icon))) return;
        DrawIconEx(dc,px(inset+216)-pixels/2,px(about?144:133)-pixels/2,icon,pixels,pixels,0,nullptr,DI_NORMAL);
    }

    enum class Finish { Panel, Raised, Track, Field };

    void material(Gdiplus::Graphics& g,RECT r,int radius,Finish finish=Finish::Panel) const {
        using namespace Gdiplus;
        const bool raised=finish==Finish::Raised;
        const bool recessed=finish==Finish::Track || finish==Finish::Field;
        const float x=r.left+.5f,y=r.top+.5f,w=float(r.right-r.left-1),h=float(r.bottom-r.top-1);
        const float d=std::min({w,h,float(px(2*radius))});
        GraphicsPath path;
        path.AddArc(x,y,d,d,180,90);
        path.AddArc(x+w-d,y,d,d,270,90);
        path.AddArc(x+w-d,y+h-d,d,d,0,90);
        path.AddArc(x,y+h-d,d,d,90,90);
        path.CloseFigure();
        if (!recessed) {
            g.TranslateTransform(0,float(px(1)));
            Pen shadow(Color(raised?0x25304058:0x12304058),float(px(3)));
            g.DrawPath(&shadow,&path);
            g.TranslateTransform(0,-float(px(1)));
        }
        const ARGB top=night?(raised?0xc5919bad:0x25ffffff):(raised?0xffffffff:0xaeffffff);
        const ARGB bottom=night?(raised?0xb64f5868:0x0cffffff):(raised?0xd6ffffff:0x4cffffff);
        LinearGradientBrush surface(PointF(x,y),PointF(x,y+h),
            Color(recessed?0x23304159:top),Color(recessed?0x11304159:bottom));
        SolidBrush field(night?Color(0xff1c1d20):Color(0xffffffff));
        if (finish==Finish::Field) g.FillPath(&field,&path);
        if (finish!=Finish::Field) g.FillPath(&surface,&path);
        LinearGradientBrush shine(PointF(x,y),PointF(x,y+h),
            Color(night?0x65ffffff:0xffffffff),Color(night?0x18ffffff:0x7fffffff));
        Pen rim(&shine,float(px(1)));
        g.DrawPath(&rim,&path);
    }

    RECT pageBody() const { return box(16,48,416,450); }

    void paintPage(bool refresh=false) {
        const auto body=pageBody();
        const int w=body.right-body.left,h=body.bottom-body.top;
        if (refresh || !cleanPanel.dc) {
            for (int id:{ID_COMMAND_LIST,ID_INDEX_LIST,ID_UPDATE_NOTES})
                SetWindowTheme(GetDlgItem(dialog,id),night?L"DarkMode_Explorer":nullptr,nullptr);
            cleanPanel.allocate(background,{0,0,w,h});
            if (cleanPanel.dc) BitBlt(cleanPanel.dc,0,0,w,h,background,body.left,body.top,SRCCOPY);
        }
        if (!refresh && cleanPanel.dc) BitBlt(background,body.left,body.top,w,h,cleanPanel.dc,0,0,SRCCOPY);
        using namespace Gdiplus;
        Graphics g(background);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        Pen divider(Color(night?0x22ffffff:0x19304159));
        const auto group=[&](int top,int bottom,std::initializer_list<int> lines={}) {
            material(g,box(22,top,410,bottom),20);
            for (int y:lines) g.DrawLine(&divider,px(inset+38),px(y),px(inset+394),px(y));
        };
        switch (page) {
        case ID_GENERAL_PAGE:
            group(78,254);
            group(270,420,{320,370});
            break;
        case ID_APPEARANCE:
            material(g,box(22,53,409,97),22,Finish::Track);
            group(106,160);
            group(169,299);
            group(308,444,{352,397});
            material(g,box(140,313,398,349),18,Finish::Track);
            break;
        case ID_FILES_PAGE: group(54,258,{105,156,207}); break;
        case ID_SIZE_PAGE:
            group(82,282);
            group(296,440,{344,392});
            break;
        case ID_SEARCH_PAGE: group(234,290); [[fallthrough]];
        case ID_NETWORK_PAGE: group(54,222,{110,166}); break;
        case ID_INDEX_CACHE:
            group(60,156,{108});
            group(168,218);
            group(230,330,{280});
            break;
        case ID_INDEX_SKIP:
            material(g,box(22,96,296,136),19,Finish::Field);
            group(214,390);
            break;
        case ID_CUSTOMIZE:
            group(73,321);
            material(g,box(22,347,294,387),19,Finish::Track);
            group(396,438);
            break;
        case ID_UPDATES:
            group(53,205);
            group(215,347,{314});
            break;
        case ID_ABOUT_PAGE: group(261,420,{314,367}); break;
        }
    }

    void paintGlass(int width,int height) {
        owner.frostBackdrop(background,frame);
        using namespace Gdiplus;
        Graphics g(background);
        LinearGradientBrush tint(Point(0,0),Point(0,height),Color(night?0xce252830:0xace6ebf1),Color(night?0xf21d1e22:0xe5f7f7f8));
        g.FillRectangle(&tint,0,0,width,height);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        GraphicsPath rim;
        const int d=px(44);
        rim.AddArc(1,1,d,d,180,90);
        rim.AddArc(width-d-2,1,d,d,270,90);
        rim.AddArc(width-d-2,height-d-2,d,d,0,90);
        rim.AddArc(1,height-d-2,d,d,90,90);
        rim.CloseFigure();
        Pen shadow(Color(0x6632363b),3.f);
        Pen light(Color(night?0x60ffffff:0xf4ffffff),1.6f);
        g.DrawPath(&shadow,&rim);
        g.DrawPath(&light,&rim);
        SetBkMode(background,TRANSPARENT);
    }

    void setup() {
        if (!skipped && !quick && !query) inset=rail;
        const int width=px(skipped?720:query?520:432+inset),height=px(skipped?488:query?442:512);
        frame=centerDialog(dialog,width,height);
        SetWindowRgn(dialog,CreateRoundRectRgn(0,0,width+1,height+1,px(44),px(44)),FALSE);
        const auto dc=GetDC(dialog);
        background=CreateCompatibleDC(dc);
        bitmap=CreateCompatibleBitmap(dc,width,height);
        SelectObject(background,bitmap);
        ReleaseDC(dialog,dc);
        paintGlass(width,height);
        start=animationTime();
        visibility=owner.animate?0.f:1.f;
        shade.open(dialog,visibility);
        SetLayeredWindowAttributes(dialog,0,owner.animate?1:255,LWA_ALPHA);
        if (owner.animate) SetTimer(dialog,1,15,nullptr);
        if (quick) {
            SetWindowTextW(dialog,tr(Text::EditQuickAccess));
            SetDlgItemTextW(dialog,ID_QUERY_CLOSE,tr(Text::Close));
            SetDlgItemTextW(dialog,ID_ADD_PIN,tr(Text::AddFolder));
            SetDlgItemTextW(dialog,IDCANCEL,tr(Text::Cancel));
            SetDlgItemTextW(dialog,IDOK,tr(Text::Done));
            button(ID_QUERY_CLOSE,box(377,15,410,48));
            button(ID_ADD_PIN,box(22,454,188,494));
            button(IDCANCEL,box(212,454,306,494));
            button(IDOK,box(316,454,410,494));
            quick->list=GetDlgItem(dialog,ID_ROWS);
            const int rowHeight=px(54);
            SendMessageW(quick->list,LB_SETITEMHEIGHT,0,rowHeight);
            MoveWindow(quick->list,px(22),px(60),px(388),7*rowHeight,FALSE);
            for (const auto& path:owner.pins) quick->add(path,true);
            quick->pinnedCount=quick->paths.size();
            for (const auto& place:owner.places)
                if (!place.path.empty() && quick->find(place.path)==quick->paths.end()) quick->add(place.path,false);
            return;
        }
        if (skipped) {
            skipped->dialog=dialog;
            skipped->statusBox=box(28,402,693,431);
            skipped->list=GetDlgItem(dialog,ID_ROWS);
            SetWindowTextW(dialog,tr(Text::SpaceSkipTitle));
            SetDlgItemTextW(dialog,ID_QUERY_CLOSE,tr(Text::Close));
            SetDlgItemTextW(dialog,ID_SKIP_COPY,tr(Text::CopyPath));
            SetDlgItemTextW(dialog,ID_SKIP_RESCAN,tr(Text::SkipRescan));
            label(background,box(26,14,470,49),tr(Text::SpaceSkipTitle),owner.titleFont,ink);
            button(ID_QUERY_CLOSE,box(663,15,696,48));
            owner.glass(background,box(24,58,632,96),Material::Input);
            button(ID_SKIP_ALL,box(26,60,156,94));
            button(ID_SKIP_ERRORS,box(156,60,368,94));
            button(ID_SKIP_LINKS,box(368,60,630,94));
            owner.glass(background,box(22,106,698,359),Material::Panel);
            label(background,box(42,106,457,136),tr(Text::SkipPath),owner.captionFont,muted);
            label(background,box(456,106,690,136),tr(Text::SkipReason),owner.captionFont,muted);
            const auto list=skipped->list;
            button(ID_ROWS,box(28,136,692,350));
            ListView_SetExtendedListViewStyle(list,LVS_EX_FULLROWSELECT|LVS_EX_DOUBLEBUFFER|LVS_EX_LABELTIP);
            ListView_SetImageList(list,owner.images,LVSIL_SMALL);
            SendMessageW(list,WM_SETFONT,reinterpret_cast<WPARAM>(owner.font),FALSE);
            column(list,0,tr(Text::SkipPath),px(428));
            column(list,1,tr(Text::SkipReason),px(214));
            owner.glass(background,box(24,368,696,402),Material::Input);
            button(ID_SKIP_PATH,box(37,374,683,396));
            SendDlgItemMessageW(dialog,ID_SKIP_PATH,WM_SETFONT,reinterpret_cast<WPARAM>(owner.captionFont),FALSE);
            label(background,box(37,368,683,402),tr(Text::SkipChoose),owner.captionFont,muted);
            button(ID_SKIP_COPY,box(24,432,184,471));
            button(ID_SKIP_RETRY,box(382,432,530,471));
            button(ID_SKIP_RESCAN,box(540,432,696,471));
            skipped->refresh(true);
            if (owner.scanning) SetTimer(dialog,2,150,nullptr);
            return;
        }
        if (!query) {
            paintPage(true);
            controlBuffer.allocate(background,{0,0,px(400),px(60)});
            for (int i=0;i<int(std::size(sections));++i) {
                const int top=58+i*railStep;
                button(sections[i],box(9-rail,top,-7,top+railStep));
            }
            for (int i=0;i<4;++i) {
                const int y=78+i*languageStep;
                button(languages[i],box(22,y,410,y+languageStep));
            }
            button(ID_REOPEN,box(22,270,410,320));
            button(ID_TAB_DEFAULT,box(22,321,410,370));
            button(ID_START_SPACE,box(22,371,410,420));
            const int files[]{ID_HIDDEN,ID_PROTECTED,ID_EXTENSIONS,ID_COMPACT};
            for (int i=0;i<4;++i) {
                const int y=54+i*51;
                button(files[i],box(22,y,410,y+50));
            }
            for (int id=ID_FIND_FAST;id<=ID_MAP_SHARE;++id) {
                const int y=54+((id-ID_FIND_FAST)%3)*56;
                button(id,box(22,y,410,y+55));
            }
            button(ID_INDEX_CACHE,box(22,234,410,290));
            button(ID_INDEX_BACK,box(22,15,56,49));
            button(ID_INDEX_SKIP,box(22,168,410,218));
            button(ID_INDEX_REBUILD,box(22,230,410,280));
            button(ID_INDEX_CLEAR,box(22,281,410,330));
            button(ID_INDEX_NAME,box(35,105,284,128));
            SendDlgItemMessageW(dialog,ID_INDEX_NAME,EM_SETLIMITTEXT,255,0);
            button(ID_INDEX_ADD,box(306,96,410,136));
            button(ID_INDEX_FOLDER,box(22,146,212,184));
            button(ID_INDEX_DEV,box(220,146,410,184));
            SendDlgItemMessageW(dialog,ID_INDEX_LIST,LB_SETITEMHEIGHT,0,px(32));
            button(ID_INDEX_REMOVE,box(22,396,212,434));
            button(ID_INDEX_RESET,box(220,396,410,434));
            for (int id=ID_HISTORY_PAGE;id<=ID_WEBSITE;++id) {
                const int top=261+(id-ID_HISTORY_PAGE)*53;
                button(id,box(22,top,410,top+52));
            }
            for (int i=0;i<3;++i) {
                button(ID_THEME_SYSTEM+i,box(22+i*themeWidth,53,22+(i+1)*themeWidth,97));
                button(ID_MOTION_OFF+i,box(140+i*motionWidth,313,140+(i+1)*motionWidth,349));
            }
            for (int i=0;i<4;++i) button(ID_TINT_SLATE+i,box(230+i*42,354,272+i*42,396));
            button(ID_UI_FONT,box(30,399,294,440));
            button(ID_DEFAULT_FONT,box(298,402,398,437));
            button(ID_QUERY_CLOSE,box(377,15,410,48));
            const auto list=GetDlgItem(dialog,ID_COMMAND_LIST);
            SendMessageW(list,LB_SETITEMHEIGHT,0,px(34));
            MoveWindow(list,px(rail+30),px(78),px(372),px(34)*7,FALSE);
            SetWindowSubclass(GetDlgItem(dialog,ID_SHORTCUT),paintShortcut,1,reinterpret_cast<DWORD_PTR>(this));
            button(ID_SHORTCUT,box(22,347,294,387));
            button(ID_BIND,box(302,348,410,386));
            button(ID_CONTEXT,box(22,396,410,438));
            button(ID_RESET_KEYS,box(220,458,410,496));
            button(ID_WALLPAPER,box(235,115,354,151));
            button(ID_CLEAR_WALL,box(362,115,398,151));
            button(ID_RESET_STYLE,box(22,458,126,496));
            for (int i=0;i<3;++i) {
                const int y=sliderTop(i);
                button(ID_SIDE_ALPHA+i,box(110,y,342,y+34));
                SendDlgItemMessageW(dialog,ID_SIDE_ALPHA+i,TBM_SETRANGE,FALSE,MAKELONG(0,100));
            }
            for (int i=0;i<5;++i) {
                const int top=82+i*sizeStep;
                button(ID_SMART+i,box(22,top,410,top+sizeStep));
            }
            button(ID_SIZE_HDD,box(22,296,410,344));
            button(ID_SIZE_NETWORK,box(22,345,410,392));
            button(ID_CLEAR_SIZE,box(22,393,410,440));
            button(IDOK,box(306,458,410,496));
            button(ID_UPDATE_NOTES,box(39,112,393,193));
            for (int id=ID_UPDATE_OFF;id<=ID_UPDATE_EXIT;++id) {
                const int top=215+(id-ID_UPDATE_OFF)*updateStep;
                button(id,box(22,top,410,top+updateStep));
            }
            button(ID_UPDATE_ROUTE,box(22,315,410,347));
            button(ID_UPDATE_HISTORY,box(22,355,212,392));
            button(ID_UPDATE_CHECK,box(220,355,410,392));
            button(ID_UPDATE_SKIP,box(22,399,212,436));
            button(ID_UPDATE_LATER,box(220,399,410,436));
            button(ID_UPDATE_ACTION,box(220,458,410,496));
            updates.panel=dialog;
            updateSettings(true);
            return;
        }
        SetWindowTextW(dialog,tr(Text::Advanced));
        SetDlgItemTextW(dialog,ID_QUERY_CLOSE,tr(Text::Close));
        SetDlgItemTextW(dialog,ID_QUERY_RESET,tr(Text::Reset));
        SetDlgItemTextW(dialog,IDCANCEL,tr(Text::Cancel));
        SetDlgItemTextW(dialog,IDOK,tr(Text::Search));
        SetDlgItemTextW(dialog,ID_TIME_ALL,tr(Text::AnyTime));
        SetDlgItemTextW(dialog,ID_TIME_DAY,tr(Text::Day));
        SetDlgItemTextW(dialog,ID_TIME_WEEK,tr(Text::Week));
        SetDlgItemTextW(dialog,ID_TIME_MONTH,tr(Text::Month));
        label(background,box(26,15,450,45),tr(Text::Advanced),owner.titleFont,ink);
        int cellWidth,cellHeight;
        ImageList_GetIconSize(owner.images,&cellWidth,&cellHeight);
        ImageList_Draw(owner.images,0,background,px(26),px(58)-cellHeight/2,ILD_TRANSPARENT);
        label(background,box(54,47,402,69),owner.tab().path.native(),owner.captionFont,muted,DT_PATH_ELLIPSIS);
        label(background,box(411,47,493,69),tr(Text::Recursive),owner.captionFont,muted,DT_RIGHT);
        label(background,box(27,148,112,188),tr(Text::Extension),owner.font,ink);
        label(background,box(27,200,112,240),tr(Text::FileSize),owner.font,ink);
        label(background,box(27,252,112,292),tr(Text::Modified),owner.font,ink);
        label(background,box(27,304,112,344),tr(Text::FileContent),owner.font,ink);
        label(background,box(286,200,324,240),tr(Text::RangeTo),owner.captionFont,muted,DT_CENTER);
        const auto field=[&](int id,RECT r,LPCWSTR hint,int left,int right) {
            inputs[id-ID_NAME]=r;
            owner.glass(background,r,Material::Input);
            const auto edit=GetDlgItem(dialog,id);
            SendMessageW(edit,WM_SETFONT,reinterpret_cast<WPARAM>(owner.font),FALSE);
            SendMessageW(edit,EM_SETCUEBANNER,TRUE,reinterpret_cast<LPARAM>(hint));
            const int heightEdit=px(22);
            MoveWindow(edit,r.left+px(left),(r.top+r.bottom-heightEdit)/2,
                       r.right-r.left-px(left+right),heightEdit,FALSE);
        };
        field(ID_NAME,box(24,83,496,131),tr(Text::SearchName),44,16);
        label(background,box(32,83,65,131),L"\uE721",owner.icons,ink,DT_CENTER);
        field(ID_TYPES,box(116,148,496,188),tr(Text::ExtensionsExample),14,14);
        field(ID_MIN,box(116,200,286,240),tr(Text::Min),14,42);
        field(ID_MAX,box(324,200,496,240),tr(Text::Max),14,42);
        label(background,box(248,200,273,240),L"KB",owner.captionFont,muted,DT_RIGHT);
        label(background,box(458,200,483,240),L"KB",owner.captionFont,muted,DT_RIGHT);
        field(ID_DAYS,box(397,252,496,292),tr(Text::Custom),9,39);
        label(background,box(455,252,489,292),tr(Text::Days),owner.captionFont,muted,DT_RIGHT);
        owner.glass(background,box(116,252,387,292),Material::Input);
        field(ID_QUERY_CONTENT,box(116,304,496,344),tr(Text::ContentHint),14,14);
        fill(background,{px(24),px(367),px(496),px(367)+1},RGB(218,221,225));
        button(ID_TIME_ALL,box(119,255,174,289));
        button(ID_TIME_DAY,box(174,255,241,289));
        button(ID_TIME_WEEK,box(241,255,308,289));
        button(ID_TIME_MONTH,box(308,255,384,289));
        button(ID_QUERY_CLOSE,box(463,15,496,48));
        button(ID_QUERY_RESET,box(20,383,104,423));
        button(IDCANCEL,box(282,383,374,423));
        button(IDOK,box(384,383,496,423));
        SetDlgItemTextW(dialog,ID_NAME,query->name.c_str());
        SetDlgItemTextW(dialog,ID_TYPES,query->extensions.c_str());
        SetDlgItemTextW(dialog,ID_QUERY_CONTENT,query->content.c_str());
        if (query->minimum) SetDlgItemInt(dialog,ID_MIN,UINT(query->minimum/1024),FALSE);
        if (query->maximum) SetDlgItemInt(dialog,ID_MAX,UINT(query->maximum/1024),FALSE);
        if (query->days) SetDlgItemInt(dialog,ID_DAYS,query->days,FALSE);
        SendMessageW(dialog,DM_SETDEFID,IDOK,0);
    }

    void button(int id,RECT r) {
        MoveWindow(GetDlgItem(dialog,id),r.left,r.top,r.right-r.left,r.bottom-r.top,FALSE);
    }

    int selectedUpdateMode() const {
        if (!updates.automatic) return ID_UPDATE_OFF;
        return updates.onExit?ID_UPDATE_EXIT:ID_UPDATE_AUTO;
    }

    void updateControls() {
        const bool available=updates.latest.size!=0;
        const bool busy=updates.busy;
        if (page!=ID_UPDATES) return;
        SetDlgItemTextW(dialog,ID_UPDATE_OFF,tr(Text::UpdateOff));
        SetDlgItemTextW(dialog,ID_UPDATE_AUTO,tr(Text::UpdateAuto));
        SetDlgItemTextW(dialog,ID_UPDATE_EXIT,tr(Text::UpdateExit));
        SetDlgItemTextW(dialog,ID_UPDATE_ROUTE,tr(Text::UpdateRoute));
        SetDlgItemTextW(dialog,ID_UPDATE_HISTORY,tr(Text::UpdateHistory));
        SetDlgItemTextW(dialog,ID_UPDATE_SKIP,tr(Text::UpdateSkip));
        SetDlgItemTextW(dialog,ID_UPDATE_LATER,tr(Text::UpdateLater));
        SetDlgItemTextW(dialog,ID_UPDATE_CHECK,tr(busy?Text::Cancel:Text::UpdateCheck));
        SetDlgItemTextW(dialog,ID_UPDATE_ACTION,tr(updates.ready?Text::UpdateRestart:Text::UpdateDownload));
        for (int id=ID_UPDATE_CHECK;id<=ID_UPDATE_EXIT;++id)
            EnableWindow(GetDlgItem(dialog,id),cacheWriter);
        for (const auto id:{ID_UPDATE_ROUTE,ID_UPDATE_SKIP,ID_UPDATE_LATER,ID_UPDATE_ACTION})
            EnableWindow(GetDlgItem(dialog,id),cacheWriter && !busy);
        if (available) {
            const auto& notes=displayLanguage()==Language::English?updates.latest.en:updates.latest.zh;
            if (controlText(GetDlgItem(dialog,ID_UPDATE_NOTES))!=notes)
                SetDlgItemTextW(dialog,ID_UPDATE_NOTES,notes.c_str());
        }
    }

    void paintUpdate(HDC dc) {
        label(dc,box(210,15,362,46),L"Wclar  "+wstring(currentVersion()),owner.captionFont,muted,DT_RIGHT);
        auto status=cacheWriter?updates.status:Text::UpdateOther;
        if (status==Text::UpdateFound || status==Text::UpdateReady) {
            if (updates.later>std::time(nullptr)) status=Text::UpdateLaterStatus;
            if (updates.skipped==updates.latest.version) status=Text::UpdateSkipped;
        }
        wstring text=tr(status);
        if (status==Text::UpdateDownloading) text+=L"  "+to_wstring(updates.progress())+L"%";
        if (status==Text::UpdateReady || status==Text::UpdateFound || status==Text::UpdateDownloading)
            text+=L"   v"+updates.latest.version+L"  ·  "+formatSize(updates.latest.size);
        label(dc,box(38,57,394,84),text,owner.strong,ink);
        if (updates.checked) {
            std::tm local{};
            localtime_s(&local,&updates.checked);
            wchar_t time[32];
            wcsftime(time,32,L"  %Y-%m-%d  %H:%M",&local);
            label(dc,box(38,82,394,106),tr(Text::UpdateLast)+wstring(time),owner.captionFont,muted);
        }
        if (updates.latest.size) {
            Gdiplus::Graphics g(dc);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            material(g,box(29,106,403,199),12,Finish::Field);
            return;
        }
        drawLogo(dc);
        label(dc,box(30,160,402,195),tr(Text::UpdateHint),owner.captionFont,muted,DT_CENTER);
    }

    void updateAction(int id) {
        if (id==ID_UPDATE_CHECK) {
            if (updates.busy) return updates.cancel();
            return updates.run(false,true);
        }
        if (id>=ID_UPDATE_OFF && id<=ID_UPDATE_EXIT) {
            if (id==selectedUpdateMode()) return;
            moveChoice(ID_UPDATE_OFF,selectedUpdateMode()-ID_UPDATE_OFF);
            updates.automatic=id!=ID_UPDATE_OFF;
            updates.onExit=id==ID_UPDATE_EXIT;
        }
        if (id==ID_UPDATE_ROUTE) updates.route=(updates.route+1)%3;
        if (id==ID_UPDATE_SKIP || id==ID_UPDATE_LATER) {
            updates.skipped=id==ID_UPDATE_SKIP?updates.latest.version:L"";
            updates.later=id==ID_UPDATE_LATER?std::time(nullptr)+86400:0;
            updates.save();
            return close(IDCANCEL);
        }
        if (id==ID_UPDATE_ACTION) {
            updates.skipped.clear();
            updates.later=0;
            updates.save();
            if (!updates.ready) return updates.run(true,true);
            if (updates.install(owner,true)) return close(ID_UPDATE_ACTION);
            InvalidateRect(dialog,nullptr,FALSE);
            return;
        }
        updates.save();
        if (id==ID_UPDATE_EXIT && !updates.busy && updates.notify() && !updates.ready)
            updates.run(true,false);
    }

    void selectCommand() {
        commandRow=int(SendDlgItemMessageW(dialog,ID_COMMAND_LIST,LB_GETCURSEL,0,0));
        SendDlgItemMessageW(dialog,ID_SHORTCUT,HKM_SETHOTKEY,owner.commands[commandRow].key,0);
        InvalidateRect(GetDlgItem(dialog,ID_CONTEXT),nullptr,FALSE);
    }

    static LRESULT CALLBACK paintShortcut(HWND field,UINT msg,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR data) {
        if (msg==WM_NCCALCSIZE || msg==WM_NCPAINT) return 0;
        if (msg==WM_ERASEBKGND) return 1;
        if (msg!=WM_PAINT) {
            const auto result=DefSubclassProc(field,msg,w,l);
            if (msg==WM_SETFOCUS) HideCaret(field);
            if (msg==WM_SETFOCUS || msg==WM_KILLFOCUS || msg==HKM_SETHOTKEY)
                InvalidateRect(field,nullptr,FALSE);
            return result;
        }
        const auto& sheet=*reinterpret_cast<DialogPanel*>(data);
        PAINTSTRUCT ps;
        const auto target=BeginPaint(field,&ps);
        const auto dc=sheet.controlBuffer.dc?sheet.controlBuffer.dc:target;
        RECT r;
        GetClientRect(field,&r);
        POINT origin{};
        MapWindowPoints(field,sheet.dialog,&origin,1);
        sheet.drawBackdrop(dc,r,origin);
        SetBkMode(dc,TRANSPARENT);
        const auto key=WORD(SendMessageW(field,HKM_GETHOTKEY,0,0));
        if (GetFocus()==field) sheet.owner.glass(dc,r,Material::Focus,.5f);
        label(dc,{sheet.px(10),0,sheet.px(40),r.bottom},L"\uE765",sheet.owner.icons,sheet.owner.selectionTint(),DT_CENTER);
        label(dc,{sheet.px(45),0,r.right-sheet.px(12),r.bottom},key?shortcutName(key):tr(Text::NoDefault),
              sheet.owner.font,key?ink:muted);
        if (dc!=target) BitBlt(target,0,0,r.right,r.bottom,dc,0,0,SRCCOPY);
        EndPaint(field,&ps);
        return 0;
    }

    void editCommand(int id) {
        if (id==ID_RESET_KEYS) {
            if (MessageBoxW(dialog,tr(Text::ResetCommandsPrompt),tr(Text::Customize),MB_YESNO|MB_DEFBUTTON2)!=IDYES) return;
            owner.commands=defaultCommands;
            owner.saveSettings(L"commands");
            selectCommand();
            InvalidateRect(GetDlgItem(dialog,ID_COMMAND_LIST),nullptr,FALSE);
            return;
        }
        auto& option=owner.commands[commandRow];
        if (id==ID_CONTEXT) option.hidden=!option.hidden;
        if (id==ID_BIND) {
            const WORD key=WORD(SendDlgItemMessageW(dialog,ID_SHORTCUT,HKM_GETHOTKEY,0,0))&0x07ff;
            if (!shortcutAllowed(key)) return showError(dialog,tr(Text::ReservedKey));
            const auto other=std::ranges::find(owner.commands,key,&CommandOption::key);
            if (key && other!=owner.commands.end() && other->action!=option.action)
                return showError(dialog,wstring(tr(Text::KeyInUse))+tr(other->label));
            option.key=key;
        }
        owner.saveSettings(L"commands",option.name);
        InvalidateRect(GetDlgItem(dialog,ID_COMMAND_LIST),nullptr,FALSE);
        InvalidateRect(GetDlgItem(dialog,ID_CONTEXT),nullptr,FALSE);
    }

    vector<Path> indexRules;
    bool rulesEdited=false;
    bool indexPage() const { return page==ID_INDEX_CACHE || page==ID_INDEX_SKIP; }
    int section() const { return indexPage()?ID_SEARCH_PAGE:page; }
    int sectionRow() const { return int(std::ranges::find(sections,section())-sections); }
    int languageRow() const { return int(std::ranges::find(languages,ID_SIMPLIFIED+int(preference()))-languages); }

    void readIndexUsage(IndexAction action) {
        if (indexWork) return;
        indexWork=std::make_shared<IndexWork>();
        std::thread([work=indexWork,action,cache=Window::data/L"Index"] {
            work->usage=manageIndexes(cache,action);
            work->ready=true;
        }).detach();
        SetTimer(dialog,3,100,nullptr);
    }

    void saveIndexRules() {
        if (!rulesEdited) return;
        rulesEdited=false;
        if (owner.indexExclusions==indexRules) return;
        owner.indexExclusions=indexRules;
        owner.saveSettings(L"indexExclusions");
        if (owner.tool!=Tool::Browse) return;
        for (int side=0;side<=int(owner.dual);++side)
            if (owner.panes[side].current().fast) owner.refresh(side);
    }

    void showRules(int selection) {
        const auto list=GetDlgItem(dialog,ID_INDEX_LIST);
        const int rows=std::min(5,int(indexRules.size()));
        MoveWindow(list,px(rail+30),px(222),px(372),rows*px(32),FALSE);
        SendMessageW(list,LB_RESETCONTENT,0,0);
        for (const auto& rule:indexRules)
            SendMessageW(list,LB_ADDSTRING,0,reinterpret_cast<LPARAM>(rule.c_str()));
        SendMessageW(list,LB_SETCURSEL,std::min(selection,int(indexRules.size())-1),0);
        EnableWindow(GetDlgItem(dialog,ID_INDEX_RESET),!indexRules.empty());
        EnableWindow(GetDlgItem(dialog,ID_INDEX_REMOVE),!indexRules.empty());
    }

    void editRules(int id) {
        const auto list=GetDlgItem(dialog,ID_INDEX_LIST);
        int selected=int(SendMessageW(list,LB_GETCURSEL,0,0));
        const auto add=[&](const Path& path) {
            const auto found=std::ranges::find_if(indexRules,[&](const Path& rule){
                return !_wcsicmp(rule.c_str(),path.c_str());
            });
            selected=int(found-indexRules.begin());
            if (found==indexRules.end()) indexRules.push_back(path);
        };
        if (id==ID_INDEX_FOLDER) {
            const auto path=chooseFolder(dialog,tr(Text::PickPath));
            if (path.empty()) return;
            add(path);
        }
        if (id==ID_INDEX_ADD) {
            const auto field=GetDlgItem(dialog,ID_INDEX_NAME);
            const auto name=controlText(field);
            if (!validName(name)) {
                SetFocus(field);
                return showError(dialog,tr(Text::InvalidName));
            }
            add(name);
            SetWindowTextW(field,L"");
            SetFocus(field);
        }
        if (id==ID_INDEX_DEV)
            for (const auto name:developerFolders) add(name);
        if (id==ID_INDEX_REMOVE) {
            if (selected==LB_ERR) return;
            indexRules.erase(indexRules.begin()+selected);
        }
        if (id==ID_INDEX_RESET) {
            if (MessageBoxW(dialog,tr(Text::IndexResetAsk),tr(Text::IndexSkip),
                            MB_YESNO|MB_DEFBUTTON2|MB_ICONQUESTION)!=IDYES) return;
            indexRules.clear();
        }
        rulesEdited=true;
        showRules(selected);
        syncPageControls();
        redrawPage();
    }

    void indexControls() {
        const bool manage=page==ID_INDEX_CACHE;
        if (page==ID_SEARCH_PAGE) SetDlgItemTextW(dialog,ID_INDEX_CACHE,tr(Text::IndexManage));
        if (!indexPage()) return;
        SetWindowTextW(dialog,tr(manage?Text::IndexManage:Text::IndexSkip));
        SetDlgItemTextW(dialog,ID_INDEX_BACK,tr(Text::IndexBack));
        if (manage) {
            const bool browse=owner.tool==Tool::Browse;
            const bool fast=browse && owner.tab().fast;
            const bool canBuild=browse && !isRemote(owner.tab().path) &&
                !(fast && owner.pane().scan && owner.pane().scan->textQuery);
            SetDlgItemTextW(dialog,ID_INDEX_SKIP,tr(Text::IndexSkip));
            SetDlgItemTextW(dialog,ID_INDEX_REBUILD,tr(fast?Text::Rebuild:Text::IndexRebuildFolder));
            SetDlgItemTextW(dialog,ID_INDEX_CLEAR,tr(Text::IndexClear));
            EnableWindow(GetDlgItem(dialog,ID_INDEX_REBUILD),canBuild && !indexWork);
            EnableWindow(GetDlgItem(dialog,ID_INDEX_CLEAR),!indexWork && indexUsage.bytes>0);
            return;
        }
        SetDlgItemTextW(dialog,ID_INDEX_ADD,tr(Text::IndexAdd));
        SetDlgItemTextW(dialog,ID_INDEX_FOLDER,tr(Text::AddFolder));
        SetDlgItemTextW(dialog,ID_INDEX_DEV,tr(Text::IndexDev));
        SetDlgItemTextW(dialog,ID_INDEX_REMOVE,tr(Text::IndexRemove));
        SetDlgItemTextW(dialog,ID_INDEX_RESET,tr(Text::IndexReset));
        SendDlgItemMessageW(dialog,ID_INDEX_NAME,EM_SETCUEBANNER,TRUE,reinterpret_cast<LPARAM>(tr(Text::IndexRuleHint)));
        showRules(0);
    }

    wstring startValue(int id) const {
        if (id==ID_START_SPACE) return owner.startSpace.empty()?tr(Text::NoDefault):owner.startSpace;
        if (owner.newTabPath.empty()) return tr(Text::Current);
        return owner.newTabPath==L"computer:"?tr(Text::Computer):owner.newTabPath.native();
    }

    void cacheControl(bool polling=false) {
        using State=FolderSizes::CacheState;
        const auto state=folderSizes.cacheState.load();
        const bool busy=state==State::Clearing || state==State::Measuring;
        if (polling && busy) return;
        if (!busy) KillTimer(dialog,5);
        const auto control=GetDlgItem(dialog,ID_CLEAR_SIZE);
        EnableWindow(control,cacheWriter && !busy);
        auto label=cacheWriter?Text::ClearSizes:Text::SizeCacheOther;
        if (busy) label=Text::Processing;
        if (cacheWriter && state==State::Failed) label=Text::SizeCacheError;
        SetWindowTextW(control,tr(label));
        InvalidateRect(control,nullptr,FALSE);
        if (busy) SetTimer(dialog,5,80,nullptr);
    }

    void redrawPage() const {
        const auto area=box(0,0,432,512);
        RedrawWindow(dialog,&area,nullptr,RDW_INVALIDATE|RDW_ALLCHILDREN);
    }

    void syncPageControls() {
        const bool appearance=page==ID_APPEARANCE;
        const bool rules=page==ID_INDEX_SKIP;
        auto batch=BeginDeferWindowPos(32);
        const auto show=[&](int id,bool visible) {
            const auto child=GetDlgItem(dialog,id);
            if (bool(GetWindowLongPtrW(child,GWL_STYLE)&WS_VISIBLE)==visible) return;
            constexpr UINT flags=SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE|SWP_NOZORDER|SWP_NOREDRAW;
            batch=DeferWindowPos(batch,child,nullptr,0,0,0,0,flags|(visible?SWP_SHOWWINDOW:SWP_HIDEWINDOW));
        };
        for (int id=ID_FIND_FAST;id<=ID_WEBSITE;++id) {
            const int section=id<ID_SERVERS?ID_SEARCH_PAGE:id<ID_HISTORY_PAGE?ID_NETWORK_PAGE:ID_ABOUT_PAGE;
            show(id,page==section);
        }
        show(ID_INDEX_CACHE,page==ID_SEARCH_PAGE);
        show(ID_INDEX_BACK,indexPage());
        for (int id:{ID_INDEX_SKIP,ID_INDEX_REBUILD,ID_INDEX_CLEAR}) show(id,page==ID_INDEX_CACHE);
        for (int id:{ID_INDEX_NAME,ID_INDEX_ADD,ID_INDEX_FOLDER,ID_INDEX_DEV,ID_INDEX_REMOVE,ID_INDEX_RESET})
            show(id,rules);
        show(ID_INDEX_LIST,rules && !indexRules.empty());
        for (int id=ID_MOTION_OFF;id<=ID_TINT_PURPLE;++id) show(id,appearance);
        for (int id:{ID_UI_FONT,ID_DEFAULT_FONT}) show(id,appearance);
        for (int id=ID_WALLPAPER;id<=ID_RESET_STYLE;++id) show(id,appearance);
        for (int id=ID_THEME_SYSTEM;id<=ID_THEME_DARK;++id) show(id,appearance);
        for (int id=ID_COMMAND_LIST;id<=ID_RESET_KEYS;++id) show(id,page==ID_CUSTOMIZE);
        for (int id=ID_UPDATE_CHECK;id<=ID_UPDATE_NOTES;++id)
            show(id,page==ID_UPDATES && (id<ID_UPDATE_SKIP || updates.latest.size));
        for (int id:{ID_REOPEN,ID_TAB_DEFAULT,ID_START_SPACE}) show(id,page==ID_GENERAL_PAGE);
        for (int id=ID_SIMPLIFIED;id<=ID_SYSTEM;++id) show(id,page==ID_GENERAL_PAGE);
        for (int id:{ID_HIDDEN,ID_PROTECTED,ID_EXTENSIONS,ID_COMPACT}) show(id,page==ID_FILES_PAGE);
        for (int id=ID_SMART;id<=ID_CLEAR_SIZE;++id) show(id,page==ID_SIZE_PAGE);
        show(IDOK,page!=ID_UPDATES && page!=ID_CUSTOMIZE);
        EndDeferWindowPos(batch);
    }

    void updateSettings(bool translate=false) {
        const bool main=page==ID_GENERAL_PAGE;
        const bool appearance=page==ID_APPEARANCE;
        const bool customize=page==ID_CUSTOMIZE;
        if (translate) {
            for (int i=0;i<int(std::size(sections));++i) SetDlgItemTextW(dialog,sections[i],tr(pages[i]));
            const Text links[]{Text::QuickSearch,Text::Advanced,Text::Syntax,Text::RemoteConnections,
                               Text::NetworkPlaces,Text::MapDrive,Text::UpdateHistory,Text::AboutRepository,Text::AboutWebsite};
            for (int id=ID_FIND_FAST;id<=ID_WEBSITE;++id) SetDlgItemTextW(dialog,id,tr(links[id-ID_FIND_FAST]));
            const Text tints[]{Text::TintSlate,Text::Blue,Text::TintGreen,Text::Purple};
            for (int id=ID_MOTION_OFF;id<=ID_TINT_PURPLE;++id) {
                const bool motion=id<ID_TINT_SLATE;
                const auto name=motion?levels[id-ID_MOTION_OFF]:tints[id-ID_TINT_SLATE];
                SetDlgItemTextW(dialog,id,(wstring(tr(motion?Text::MotionLabel:Text::TintLabel))+L" "+tr(name)).c_str());
            }
            SetDlgItemTextW(dialog,ID_WALLPAPER,tr(Text::PickWallpaper));
            SetDlgItemTextW(dialog,ID_CLEAR_WALL,tr(Text::ClearWallpaper));
            SetDlgItemTextW(dialog,ID_RESET_STYLE,tr(Text::Reset));
            constexpr Text themes[]{Text::FollowSystem,Text::Light,Text::Dark};
            for (int i=0;i<3;++i) {
                SetDlgItemTextW(dialog,ID_THEME_SYSTEM+i,tr(themes[i]));
                SetDlgItemTextW(dialog,ID_SIDE_ALPHA+i,tr(regions[i]));
            }
            const Text labels[]{Text::SmartSizes,Text::AutoSizes,Text::HoverSizes,Text::ManualSizes,
                                Text::OffSizes,Text::HddSizes,Text::NetworkSizes};
            for (int i=0;i<int(std::size(labels));++i) SetDlgItemTextW(dialog,ID_SMART+i,tr(labels[i]));
            SetDlgItemTextW(dialog,ID_SYSTEM,tr(Text::System));
            SetDlgItemTextW(dialog,ID_PROTECTED,tr(Text::ShowProtected));
            SetDlgItemTextW(dialog,ID_HIDDEN,tr(Text::ShowHidden));
            SetDlgItemTextW(dialog,ID_EXTENSIONS,tr(Text::ShowExtensions));
            SetDlgItemTextW(dialog,ID_COMPACT,tr(Text::Compact));
            SetDlgItemTextW(dialog,ID_REOPEN,tr(Text::ReopenWindows));
            SetDlgItemTextW(dialog,IDOK,tr(Text::Done));
            SetDlgItemTextW(dialog,ID_QUERY_CLOSE,tr(Text::Close));
        }
        if (!indexPage()) SetWindowTextW(dialog,tr(pages[sectionRow()]));
        if (page==ID_INDEX_SKIP || customize || page==ID_UPDATES) {
            const int edit=customize?ID_SHORTCUT:page==ID_UPDATES?ID_UPDATE_NOTES:ID_INDEX_NAME;
            const auto font=page==ID_UPDATES?owner.captionFont:owner.font;
            SendDlgItemMessageW(dialog,edit,WM_SETFONT,reinterpret_cast<WPARAM>(font),FALSE);
        }
        if (page==ID_SEARCH_PAGE)
            for (int id:{ID_FIND_FAST,ID_FIND_QUERY}) EnableWindow(GetDlgItem(dialog,id),owner.tool==Tool::Browse);
        indexControls();
        if (appearance) {
            LOGFONTW current{};
            GetObjectW(owner.font,sizeof(current),&current);
            SetDlgItemTextW(dialog,ID_UI_FONT,(wstring(tr(Text::FontLabel))+L"   "+current.lfFaceName).c_str());
            SetDlgItemTextW(dialog,ID_DEFAULT_FONT,tr(Text::DefaultFont));
            EnableWindow(GetDlgItem(dialog,ID_DEFAULT_FONT),!owner.fontFamily.empty());
        }
        if (customize) {
            SetWindowTextW(dialog,tr(Text::Customize));
            SetDlgItemTextW(dialog,ID_BIND,tr(Text::Apply));
            SetDlgItemTextW(dialog,ID_CONTEXT,tr(Text::ShowInMenu));
            SetDlgItemTextW(dialog,ID_RESET_KEYS,tr(Text::ResetCommands));
            const auto list=GetDlgItem(dialog,ID_COMMAND_LIST);
            SendMessageW(list,LB_RESETCONTENT,0,0);
            for (const auto& option:owner.commands)
                SendMessageW(list,LB_ADDSTRING,0,reinterpret_cast<LPARAM>(tr(option.label)));
            SendMessageW(list,LB_SETCURSEL,commandRow,0);
            selectCommand();
        }
        updateControls();
        if (main) for (int id:{ID_TAB_DEFAULT,ID_START_SPACE}) {
            const auto name=tr(id==ID_TAB_DEFAULT?Text::TabStart:Text::StartSpace);
            SetDlgItemTextW(dialog,id,(wstring(name)+L"    "+startValue(id)).c_str());
        }
        if (appearance) {
            EnableWindow(GetDlgItem(dialog,ID_CLEAR_WALL),bool(owner.wallpaper));
            EnableWindow(GetDlgItem(dialog,ID_CONTENT_ALPHA),bool(owner.wallpaper));
            for (int i=0;i<3;++i)
                SendDlgItemMessageW(dialog,ID_SIDE_ALPHA+i,TBM_SETPOS,TRUE,owner.transparency[i]);
        }
        if (page==ID_SIZE_PAGE) {
            EnableWindow(GetDlgItem(dialog,ID_SIZE_HDD),owner.sizeMode==SizeMode::Smart);
            EnableWindow(GetDlgItem(dialog,ID_SIZE_NETWORK),owner.sizeMode<=SizeMode::Automatic);
            cacheControl();
        }
        syncPageControls();
        if (!translate) return redrawPage();
        RedrawWindow(dialog,nullptr,nullptr,RDW_INVALIDATE|RDW_ALLCHILDREN);
    }

    void choose(int id) {
        if (id==ID_INDEX_ADD || id==ID_INDEX_FOLDER || id==ID_INDEX_DEV ||
            id==ID_INDEX_REMOVE || id==ID_INDEX_RESET) return editRules(id);
        if (id==ID_INDEX_BACK) id=page==ID_INDEX_SKIP?ID_INDEX_CACHE:ID_SEARCH_PAGE;
        if (id==ID_INDEX_REBUILD) return close(id);
        if (id==ID_INDEX_CLEAR) {
            if (MessageBoxW(dialog,tr(Text::IndexClearAsk),tr(Text::IndexUsage),
                            MB_YESNO|MB_DEFBUTTON2|MB_ICONQUESTION)!=IDYES) return;
            readIndexUsage(IndexAction::Clear);
        }
        if (std::ranges::find(sections,id)!=std::end(sections) || id==ID_INDEX_CACHE || id==ID_INDEX_SKIP) {
            saveIndexRules();
            if (page!=id) {
                const int old=sectionRow();
                page=id;
                paintPage();
                moveChoice(ID_SETTINGS,old);
            }
            if (page==ID_INDEX_CACHE) readIndexUsage(IndexAction::Measure);
            if (page==ID_INDEX_SKIP) {
                indexRules=owner.indexExclusions;
                SetDlgItemTextW(dialog,ID_INDEX_NAME,L"");
            }
        }
        if (id==ID_SIZE_PAGE) {
            folderSizes.open(Window::data);
            folderSizes.measureCache();
        }
        if (id==ID_UPDATE_HISTORY) id=ID_HISTORY_PAGE;
        if (id>=ID_HISTORY_PAGE && id<=ID_WEBSITE) {
            constexpr LPCWSTR urls[]{L"https://github.com/wangh00/Wclar/releases",
                                     L"https://github.com/wangh00/Wclar",L"https://wclar.whyyzs.de/"};
            ShellExecuteW(dialog,L"open",urls[id-ID_HISTORY_PAGE],nullptr,nullptr,SW_SHOWNORMAL);
            return;
        }
        if (id==ID_FIND_HELP) {
            MessageBoxW(dialog,tr(Text::SyntaxHelp),tr(Text::QuickSearch),MB_OK);
            return;
        }
        if (id>=ID_FIND_FAST && id<=ID_MAP_SHARE) return close(id);
        if (id>=ID_MOTION_OFF && id<=ID_MOTION_NORMAL) {
            const int level=id-ID_MOTION_OFF;
            if (level==owner.motionLevel) return;
            const int old=owner.motionLevel;
            owner.motionLevel=level;
            owner.setMotion();
            styleChanged=true;
            return moveChoice(ID_MOTION_OFF,old);
        }
        if (id>=ID_TINT_SLATE && id<=ID_TINT_PURPLE) {
            const int tint=id-ID_TINT_SLATE;
            if (tint==owner.accentIndex) return;
            const int old=owner.accentIndex;
            owner.accentIndex=tint;
            owner.refreshBackground();
            styleChanged=true;
            return moveChoice(ID_TINT_SLATE,old);
        }
        const auto toggle=toggleState(id);
        if (toggle) moveChoice(id,*toggle);
        if (id>=ID_BIND && id<=ID_RESET_KEYS) return editCommand(id);
        if (id>=ID_THEME_SYSTEM && id<=ID_THEME_DARK) {
            if (Window::theme==id-ID_THEME_SYSTEM) return;
            const int old=Window::theme;
            const bool wasDark=night;
            applyTheme(id-ID_THEME_SYSTEM);
            owner.saveSettings(L"theme");
            if (wasDark!=night) {
                if (owner.animate && owner.motionLevel==2) {
                    RECT area;
                    GetClientRect(dialog,&area);
                    previousTheme.allocate(background,area);
                    if (previousTheme.dc) BitBlt(previousTheme.dc,0,0,area.right,area.bottom,background,0,0,SRCCOPY);
                }
                paintGlass(px(rail+432),px(512));
                paintPage(true);
            }
            return moveChoice(ID_THEME_SYSTEM,old);
        }
        if (id>=ID_UPDATE_CHECK && id<=ID_UPDATE_ACTION) return updateAction(id);
        if (id==ID_UI_FONT || id==ID_DEFAULT_FONT || id==ID_RESET_STYLE) {
            LOGFONTW selected{};
            if (id==ID_UI_FONT) {
                GetObjectW(owner.font,sizeof(selected),&selected);
                CHOOSEFONTW picker{sizeof(picker)};
                picker.hwndOwner=dialog;
                picker.lpLogFont=&selected;
                picker.Flags=CF_SCREENFONTS|CF_INITTOLOGFONTSTRUCT|CF_FORCEFONTEXIST|CF_NOVERTFONTS|
                             CF_NOSCRIPTSEL|CF_ENABLEHOOK;
                picker.lpfnHook=[](HWND pickerWindow,UINT msg,WPARAM,LPARAM) -> UINT_PTR {
                    if (msg==WM_INITDIALOG)
                        for (int control:{cmb2,cmb3}) EnableWindow(GetDlgItem(pickerWindow,control),FALSE);
                    return 0;
                };
                if (!ChooseFontW(&picker)) return;
            }
            if (owner.fontFamily!=selected.lfFaceName) {
                owner.fontFamily=selected.lfFaceName;
                owner.setFonts();
                owner.layout();
                styleChanged=true;
            }
        }
        if (id==ID_WALLPAPER) {
            wchar_t path[32768]{};
            OPENFILENAMEW picker{sizeof(picker)};
            picker.hwndOwner=dialog;
            picker.lpstrTitle=tr(Text::PickWallpaper);
            picker.lpstrFile=path;
            picker.nMaxFile=ARRAYSIZE(path);
            picker.lpstrFilter=L"PNG, JPEG, BMP, TIFF, GIF\0*.png;*.jpg;*.jpeg;*.bmp;*.tif;*.tiff;*.gif\0";
            picker.Flags=OFN_FILEMUSTEXIST|OFN_PATHMUSTEXIST|OFN_DONTADDTORECENT|OFN_NOCHANGEDIR;
            if (!GetOpenFileNameW(&picker)) return;
            if (!owner.setWallpaper(path)) return showError(dialog,tr(Text::WallpaperError));
            styleChanged=true;
        }
        if (id==ID_CLEAR_WALL || id==ID_RESET_STYLE) {
            if (id==ID_RESET_STYLE) {
                KillTimer(dialog,4);
                movingGroup=0;
                pageOpacity=0;
                previousTheme.reset();
                owner.transparency=Window::defaultTransparency;
                owner.accentIndex=0;
                owner.motionLevel=2;
                owner.setMotion();
            }
            owner.setWallpaper({});
            styleChanged=true;
        }
        if (id>=ID_SMART && id<=ID_SIZE_NETWORK) {
            if (id<=ID_OFF) {
                moveChoice(ID_SMART,int(owner.sizeMode));
                owner.sizeMode=SizeMode(id-ID_SMART);
                owner.saveSettings(L"folderSizes");
            }
            if (id==ID_SIZE_HDD) {
                owner.sizeHdd=!owner.sizeHdd;
                owner.saveSettings(L"sizeHdd");
                const auto hint=box(29,53,410,83);
                InvalidateRect(dialog,&hint,FALSE);
            }
            if (id==ID_SIZE_NETWORK) {
                owner.sizeNetwork=!owner.sizeNetwork;
                owner.saveSettings(L"sizeNetwork");
            }
            owner.resetSizes(false);
        }
        if (id==ID_CLEAR_SIZE) {
            owner.resetSizes(true);
            return cacheControl();
        }
        if (id>=ID_SIMPLIFIED && id<=ID_SYSTEM) {
            moveChoice(ID_SYSTEM,languageRow());
            selectLanguage(Language(id-ID_SIMPLIFIED));
            owner.saveSettings(L"language");
            updateWindowsLanguage();
        }
        if (id==ID_PROTECTED) owner.command(ShowProtected);
        if (id==ID_HIDDEN) owner.command(Hidden);
        if (id==ID_EXTENSIONS) owner.command(Extensions);
        if (id==ID_COMPACT) owner.command(Compact);
        if (id==ID_TAB_DEFAULT || id==ID_START_SPACE) {
            const auto menu=CreatePopupMenu();
            const bool tab=id==ID_TAB_DEFAULT;
            if (tab) {
                AppendMenuW(menu,MF_STRING,1,tr(Text::Current));
                AppendMenuW(menu,MF_STRING,2,tr(Text::Computer));
                AppendMenuW(menu,MF_STRING,3,tr(Text::PickPath));
            }
            if (!tab) {
                AppendMenuW(menu,MF_STRING,1,tr(Text::NoDefault));
                for (size_t i=0;i<owner.spaces.size();++i)
                    AppendMenuW(menu,MF_STRING,i+2,owner.spaces[i].name.c_str());
            }
            RECT box;
            GetWindowRect(GetDlgItem(dialog,id),&box);
            const int chosen=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_NONOTIFY,box.left,box.bottom,0,dialog,nullptr);
            DestroyMenu(menu);
            if (!chosen) return;
            if (tab) {
                const auto path=chosen==3?chooseFolder(dialog,tr(Text::PickPath)):Path{};
                if (chosen==3 && path.empty()) return;
                owner.newTabPath=chosen==2?Path(L"computer:"):path;
                owner.saveSettings(L"newTabPath");
            }
            if (!tab) {
                owner.startSpace=chosen==1?L"":owner.spaces[chosen-2].name;
                if (chosen>1) owner.reopenWindows=false;
                owner.saveSettings(L"startupSpace");
            }
        }
        if (id==ID_REOPEN) {
            if (!owner.reopenWindows) owner.startSpace.clear();
            owner.reopenWindows=!owner.reopenWindows;
            owner.saveSettings(L"reopenWindows");
        }
        if (toggle && id!=ID_REOPEN) return;
        updateSettings(id>=ID_SIMPLIFIED && id<=ID_SYSTEM);
        if (id==ID_INDEX_SKIP) SetFocus(GetDlgItem(dialog,ID_INDEX_NAME));
        if (id==ID_INDEX_CACHE) SetFocus(GetDlgItem(dialog,ID_INDEX_BACK));
        if (id==ID_CUSTOMIZE) SetFocus(GetDlgItem(dialog,ID_COMMAND_LIST));
        if (id==ID_APPEARANCE) SetFocus(GetDlgItem(dialog,ID_THEME_SYSTEM+Window::theme));
        if (id==ID_UPDATES) SetFocus(GetDlgItem(dialog,ID_UPDATE_CHECK));
    }

    float position(int group,int selected) const {
        if (group!=movingGroup) return float(selected);
        return previousChoice+(selected-previousChoice)*styleMotion.value;
    }

    int choiceEdge(int top,int step,float row) const {
        return int(std::round((top+step*row)*owner.dpi/96.f));
    }

    void redrawRail(float from,float to) const {
        const auto edge=[&](float row) {return choiceEdge(58,railStep,row);};
        const int oldTop=edge(from),oldBottom=edge(from+1);
        const int newTop=edge(to),newBottom=edge(to+1);
        if (oldTop==newTop && oldBottom==newBottom) return;
        for (int i=0;i<int(std::size(sections));++i) {
            const int top=edge(float(i)),bottom=edge(float(i+1));
            if ((top<oldBottom && bottom>oldTop) || (top<newBottom && bottom>newTop))
                InvalidateRect(GetDlgItem(dialog,sections[i]),nullptr,FALSE);
        }
    }

    void moveChoice(int group,int old) {
        const bool local=toggleState(group) && (!movingGroup || movingGroup==group);
        const bool changingTheme=previousTheme.dc!=nullptr;
        previousChoice=position(group,old);
        if (group!=ID_THEME_SYSTEM) previousTheme.reset();
        themeOpacity=150;
        movingGroup=owner.animate?group:0;
        styleMotion={animationTime(),owner.motionLevel==1?145:295,0};
        if (movingGroup) SetTimer(dialog,4,15,nullptr);
        if (!movingGroup) KillTimer(dialog,4);
        pageOpacity=movingGroup==ID_SETTINGS?105:0;
        if (group==ID_SETTINGS && !changingTheme) {
            redrawRail(float(old),float(sectionRow()));
            return;
        }
        if (local) {
            InvalidateRect(GetDlgItem(dialog,group),nullptr,FALSE);
            return;
        }
        RedrawWindow(dialog,nullptr,nullptr,RDW_INVALIDATE|RDW_ALLCHILDREN);
    }

    void animateChoice() {
        const float oldPosition=position(ID_SETTINGS,sectionRow());
        const float t=std::min(1.f,float((animationTime()-styleMotion.start)/styleMotion.duration));
        const int group=movingGroup;
        styleMotion.value=owner.motionLevel==1?1-(1-t)*(1-t)*(1-t):
            1-std::exp(-7*t)*(std::cos(7*t)+std::sin(7*t));
        if (t>=1) {
            movingGroup=0;
            KillTimer(dialog,4);
        }
        if (previousTheme.dc) {
            themeOpacity=BYTE(150*std::max(0.f,1-1.45f*t));
            if (!themeOpacity) previousTheme.reset();
            RedrawWindow(dialog,nullptr,nullptr,RDW_INVALIDATE|RDW_ALLCHILDREN);
            return;
        }
        const auto redraw=[&](int id) { InvalidateRect(GetDlgItem(dialog,id),nullptr,FALSE); };
        if (group==ID_SETTINGS) {
            const float current=position(ID_SETTINGS,sectionRow());
            redrawRail(oldPosition,current);
            // The glass fades in once, independent of the selection spring's overshoot.
            const float fade=std::max(0.f,1-2*t);
            const BYTE opacity=BYTE(105*fade*fade);
            if (opacity==pageOpacity) return;
            pageOpacity=opacity;
            const auto body=pageBody();
            RedrawWindow(dialog,&body,nullptr,RDW_INVALIDATE|RDW_ALLCHILDREN);
            return;
        }
        if (group==ID_SYSTEM) {
            for (int id:languages) redraw(id);
            return;
        }
        int count=1;
        if (group==ID_SMART) count=5;
        if (group==ID_THEME_SYSTEM || group==ID_MOTION_OFF || group==ID_UPDATE_OFF) count=3;
        if (group==ID_TINT_SLATE) {
            count=4;
            for (int id=ID_SIDE_ALPHA;id<=ID_CONTENT_ALPHA;++id) redraw(id);
        }
        for (int i=0;i<count;++i) redraw(group+i);
    }

    void drawBackdrop(HDC dc,RECT area,POINT origin) const {
        const int w=area.right-area.left,h=area.bottom-area.top;
        BitBlt(dc,area.left,area.top,w,h,background,origin.x,origin.y,SRCCOPY);
        if (previousTheme.dc)
            GdiAlphaBlend(dc,area.left,area.top,w,h,previousTheme.dc,origin.x,origin.y,w,h,{AC_SRC_OVER,0,themeOpacity,0});
        if (!pageOpacity || !cleanPanel.dc) return;
        const auto body=pageBody();
        const RECT source{origin.x,origin.y,origin.x+w,origin.y+h};
        RECT part;
        if (!IntersectRect(&part,&body,&source)) return;
        const int width=part.right-part.left,height=part.bottom-part.top;
        GdiAlphaBlend(dc,area.left+part.left-origin.x,area.top+part.top-origin.y,width,height,
                      cleanPanel.dc,part.left-body.left,part.top-body.top,width,height,{AC_SRC_OVER,0,pageOpacity,0});
    }

    void drawSlider(const NMCUSTOMDRAW& draw) {
        const auto track=draw.hdr.hwndFrom;
        POINT origin{};
        MapWindowPoints(track,dialog,&origin,1);
        RECT thumb;
        const auto box=draw.rc;
        SendMessageW(track,TBM_GETTHUMBRECT,0,reinterpret_cast<LPARAM>(&thumb));
        drawBackdrop(draw.hdc,box,origin);
        const int x=(thumb.left+thumb.right)/2,y=box.bottom/2;
        const int margin=(thumb.right-thumb.left)/2+px(2);
        const bool enabled=IsWindowEnabled(track);
        using namespace Gdiplus;
        Graphics g(draw.hdc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        Pen trackPen(Color(night?0x38ffffff:0x22313843),float(px(6)));
        trackPen.SetLineCap(LineCapRound,LineCapRound,DashCapFlat);
        g.DrawLine(&trackPen,margin,y,int(box.right)-margin,y);
        auto tint=owner.selectionTint();
        if (movingGroup==ID_TINT_SLATE)
            tint=mixColor(Window::accentColor(int(std::round(previousChoice))),tint,std::min(1.f,styleMotion.value));
        trackPen.SetColor(Color(enabled?255:72,GetRValue(tint),GetGValue(tint),GetBValue(tint)));
        if (x>margin) g.DrawLine(&trackPen,margin,y,x,y);
        const int radius=px(GetCapture()==track?11:10);
        const int center=std::clamp(x,radius+px(2),int(box.right)-radius-px(2));
        const int left=center-radius,top=y-radius,d=radius*2;
        SolidBrush shadow(Color(0x2b162238));
        g.FillEllipse(&shadow,left,top+px(2),d,d);
        SolidBrush knob(Color(enabled?0xfaffffff:0xaccdd3dd));
        g.FillEllipse(&knob,left,top,d,d);
        Pen edge(Color(GetFocus()==track?0xab447dbb:0x24223344),float(px(1)));
        g.DrawEllipse(&edge,left,top,d,d);
    }

    void drawPlace(const DRAWITEMSTRUCT& draw) {
        if (draw.itemID==UINT(-1)) return;
        const auto dc=draw.hDC;
        auto r=draw.rcItem;
        BitBlt(dc,0,r.top,r.right,r.bottom-r.top,background,px(22),px(60)+r.top,SRCCOPY);
        SetBkMode(dc,TRANSPARENT);
        InflateRect(&r,-px(1),-px(2));
        const bool checked=draw.itemState&ODS_SELECTED;
        if (checked) owner.glass(dc,r,Material::Active);
        if ((draw.itemState&ODS_FOCUS) && !(draw.itemState&ODS_NOFOCUSRECT))
            owner.glass(dc,r,Material::Focus);
        const auto& path=quick->paths[draw.itemID];
        const auto place=owner.placeAt(path);
        const bool known=place!=owner.places.end();
        const auto name=known?tr(place->name):path.has_filename()?path.filename().native():path.native();
        label(dc,{px(4),r.top,px(41),r.bottom},known?place->icon:L"\uE8B7",owner.icons,ink,DT_CENTER);
        label(dc,{px(44),r.top+px(3),r.right-px(40),r.top+px(27)},name,owner.strong,ink);
        label(dc,{px(44),r.top+px(25),r.right-px(40),r.bottom-px(3)},path.native(),owner.captionFont,muted,DT_PATH_ELLIPSIS);
        label(dc,{r.right-px(38),r.top,r.right-px(6),r.bottom},checked?L"\uE73D":L"\uE739",owner.icons,checked?ink:muted,DT_CENTER);
    }

    void drawListRow(const DRAWITEMSTRUCT& draw) {
        const auto dc=draw.hDC;
        auto row=draw.rcItem;
        POINT origin{row.left,row.top};
        MapWindowPoints(draw.hwndItem,dialog,&origin,1);
        drawBackdrop(dc,row,origin);
        SetBkMode(dc,TRANSPARENT);
        InflateRect(&row,-px(2),-px(2));
        if (draw.itemState&ODS_SELECTED) {
            Gdiplus::Graphics g(dc);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            material(g,row,16,Finish::Raised);
        }
        if ((draw.itemState&ODS_FOCUS) && !(draw.itemState&ODS_NOFOCUSRECT))
            owner.glass(dc,row,Material::Focus,.42f);
    }

    void drawCommand(const DRAWITEMSTRUCT& draw) {
        if (draw.itemID==UINT(-1)) return;
        const auto& option=owner.commands[draw.itemID];
        const auto dc=draw.hDC;
        auto r=draw.rcItem;
        drawListRow(draw);
        if (!option.hidden) label(dc,{0,r.top,px(30),r.bottom},L"\uE73E",owner.symbolSmall,ink,DT_CENTER);
        label(dc,{px(32),r.top,r.right-px(130),r.bottom},tr(option.label),owner.font,ink);
        label(dc,{r.right-px(130),r.top,r.right-px(12),r.bottom},shortcutName(option.key),owner.captionFont,muted,DT_RIGHT);
    }

    void drawStyleButton(const DRAWITEMSTRUCT& draw,POINT origin) {
        using namespace Gdiplus;
        const int id=draw.CtlID;
        const auto dc=draw.hDC;
        const bool pressed=draw.itemState&ODS_SELECTED;
        const bool disabled=draw.itemState&ODS_DISABLED;
        const bool hot=(SendMessageW(draw.hwndItem,BM_GETSTATE,0,0)&BST_HOT)!=0;
        auto r=draw.rcItem;
        const bool theme=id>=ID_THEME_SYSTEM && id<=ID_THEME_DARK;
        const bool motion=id>=ID_MOTION_OFF && id<=ID_MOTION_NORMAL;
        const bool tint=id>=ID_TINT_SLATE && id<=ID_TINT_PURPLE;
        const int group=theme?ID_THEME_SYSTEM:motion?ID_MOTION_OFF:ID_TINT_SLATE;
        const int selected=theme?Window::theme:motion?owner.motionLevel:owner.accentIndex;
        const int index=id-group;
        const bool active=index==selected;
        const auto color=disabled?muted:ink;
        if (theme || motion || tint) {
            const int width=theme?themeWidth:motion?motionWidth:42;
            const int left=inset+(theme?22:motion?140:230);
            const float choice=position(group,selected);
            const int startX=px(left)-origin.x;
            const int x=startX+int(std::round(width*choice*owner.dpi/96.f));
            Graphics g(dc);
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            if (tint) {
                const auto rgb=Window::accentColor(index);
                const int cx=r.right/2,cy=r.bottom/2;
                const int radius=px(pressed?10:hot?14:12);
                const BYTE red=GetRValue(rgb),green=GetGValue(rgb),blue=GetBValue(rgb);
                LinearGradientBrush swatch(Point(cx,cy-radius),Point(cx,cy+radius),
                    Color(224,red,green,blue),Color(255,red,green,blue));
                g.FillEllipse(&swatch,cx-radius,cy-radius,radius*2,radius*2);
                const auto ring=owner.selectionTint();
                Pen border(Color(255,GetRValue(ring),GetGValue(ring),GetBValue(ring)),float(px(2)));
                g.DrawEllipse(&border,x+px(5),cy-px(16),px(32),px(32));
            }
            if (!tint) {
                const int margin=px(theme?4:3);
                const float travel=std::abs(selected-choice);
                const float distance=std::abs(choice-previousChoice);
                const int stretch=owner.motionLevel==2?int(px(12)*std::min({1.f,travel*2,distance*2})):0;
                const int endX=px(left+3*width)-origin.x;
                RECT lens{std::max(startX,x-stretch)+margin,margin,
                          std::min(endX,x+px(width)+stretch)-margin,r.bottom-margin};
                material(g,lens,22,Finish::Raised);
            }
        }
        if (!tint) {
            const int margin=px(pressed?5:3);
            InflateRect(&r,-margin,-margin);
            if (id!=ID_UI_FONT && !theme && !motion && !disabled) {
                Graphics g(dc);
                g.SetSmoothingMode(SmoothingModeAntiAlias);
                material(g,r,18,Finish::Raised);
            }
            if (hot || pressed) owner.glass(dc,r,Material::Hover,pressed?1.f:.48f);
        }
        if ((draw.itemState&ODS_FOCUS) && !(draw.itemState&ODS_NOFOCUSRECT))
            owner.glass(dc,r,Material::Focus,.42f);
        if (tint) return;
        if (theme) {
            constexpr LPCWSTR symbols[]{L"\uE770",L"\uE706",L"\uE708"};
            const auto name=controlText(draw.hwndItem);
            const auto font=active?owner.strong:owner.font;
            SelectObject(dc,font);
            SIZE size{};
            GetTextExtentPoint32W(dc,name.c_str(),int(name.size()),&size);
            const int x=std::max(px(8),int(r.right-size.cx-px(22))/2);
            label(dc,{x,0,x+px(18),r.bottom+r.top},symbols[index],owner.symbolSmall,active?owner.selectionTint():muted,DT_CENTER);
            r.left=x+px(23);
            label(dc,r,name,font,active?ink:muted);
            return;
        }
        if (motion) {
            label(dc,r,tr(levels[index]),owner.captionFont,active?ink:muted,DT_CENTER);
            return;
        }
        if (id==ID_UI_FONT) {
            LOGFONTW font{};
            GetObjectW(owner.font,sizeof(font),&font);
            label(dc,{px(8),0,px(82),draw.rcItem.bottom},tr(Text::FontLabel),owner.font,ink);
            label(dc,{px(84),0,r.right-px(21),draw.rcItem.bottom},font.lfFaceName,owner.captionFont,muted,DT_RIGHT);
            label(dc,{r.right-px(18),0,r.right,draw.rcItem.bottom},L"\uE76C",owner.symbolSmall,muted,DT_CENTER);
            return;
        }
        if (id==ID_CLEAR_WALL) {
            label(dc,r,L"\uE74D",owner.symbolSmall,color,DT_CENTER);
            return;
        }
        label(dc,r,controlText(draw.hwndItem),id==ID_RESET_STYLE?owner.font:owner.captionFont,color,DT_CENTER);
    }

    std::optional<bool> toggleState(int id) const {
        switch (id) {
        case ID_REOPEN: return owner.reopenWindows;
        case ID_HIDDEN: return (owner.hidden&HiddenFiles)!=0;
        case ID_PROTECTED: return (owner.hidden&ProtectedFiles)!=0;
        case ID_EXTENSIONS: return owner.extensions;
        case ID_COMPACT: return owner.compact;
        case ID_SIZE_HDD: return owner.sizeHdd;
        case ID_SIZE_NETWORK: return owner.sizeNetwork;
        case ID_CONTEXT: return !owner.commands[commandRow].hidden;
        }
        return std::nullopt;
    }

    void drawToggle(HDC dc,RECT r,int id,bool on,bool disabled,bool pressed) {
        using namespace Gdiplus;
        const float amount=std::clamp(position(id,on),0.f,1.f);
        const auto off=mixColor(white,ink,.19f);
        const auto tint=mixColor(off,owner.selectionTint(),disabled?amount*.32f:amount);
        const int x=r.right-px(42),y=(r.top+r.bottom)/2;
        Graphics g(dc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        Pen track(Color(255,GetRValue(tint),GetGValue(tint),GetBValue(tint)),float(px(24)));
        track.SetLineCap(LineCapRound,LineCapRound,DashCapFlat);
        g.DrawLine(&track,x+px(12),y,x+px(30),y);
        const int stretch=pressed?px(3):int(px(12)*amount*(1-amount));
        const int left=x+px(2)+int((px(18)-stretch)*amount);
        const int d=px(20);
        SolidBrush shadow(Color(0x33152842));
        SolidBrush knob(Color(disabled?0xb0ffffff:0xffffffff));
        g.FillEllipse(&shadow,left,y-d/2+px(1),d+stretch,d);
        g.FillEllipse(&knob,left,y-d/2,d+stretch,d);
    }

    void drawSetting(const DRAWITEMSTRUCT& draw,POINT origin) {
        const int id=draw.CtlID;
        const auto dc=draw.hDC;
        const bool disabled=draw.itemState&ODS_DISABLED;
        const bool pressed=draw.itemState&ODS_SELECTED;
        const bool hot=SendMessageW(draw.hwndItem,BM_GETSTATE,0,0)&BST_HOT;
        const bool focus=(draw.itemState&ODS_FOCUS) && !(draw.itemState&ODS_NOFOCUSRECT);
        const auto color=disabled?muted:ink;
        const auto tint=disabled?muted:owner.selectionTint();
        const auto text=controlText(draw.hwndItem);
        auto r=draw.rcItem;
        const bool primary=id==IDOK || (id==ID_UPDATE_ACTION && !updates.busy) ||
            (id==ID_UPDATE_CHECK && !updates.latest.size);
        const bool action=primary || id==ID_QUERY_CLOSE || id==ID_INDEX_BACK ||
            id==ID_BIND || id==ID_RESET_KEYS || id==ID_UPDATE_CHECK ||
            (id>=ID_UPDATE_HISTORY && id<=ID_UPDATE_ACTION) ||
            (id>=ID_INDEX_ADD && id<=ID_INDEX_DEV) || id==ID_INDEX_REMOVE || id==ID_INDEX_RESET;
        auto face=r;
        const int margin=px(pressed?5:3);
        InflateRect(&face,-margin,-margin);
        if (action) {
            if (primary) owner.glass(dc,face,Material::MenuHighlight);
            if (!primary) {
                Gdiplus::Graphics g(dc);
                g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                material(g,face,18,Finish::Raised);
            }
        }
        if (!disabled && (pressed || hot)) owner.glass(dc,face,Material::Hover,pressed?1.f:.48f);
        if (focus) owner.glass(dc,r,Material::Focus,.42f);
        if (action) {
            if (id==ID_QUERY_CLOSE || id==ID_INDEX_BACK)
                return label(dc,r,id==ID_QUERY_CLOSE?L"\uE711":L"\uE72B",owner.symbolSmall,color,DT_CENTER);
            return label(dc,r,text,primary?owner.strong:owner.font,primary?white:color,DT_CENTER);
        }

        const auto choice=[&](int group,int selected,bool active,int top,int step,int last) {
            const bool nav=group==ID_SETTINGS;
            const float row=std::clamp(position(group,selected),0.f,float(last));
            const int y=choiceEdge(top,step,row)-origin.y;
            const int bottom=choiceEdge(top,step,row+1)-origin.y;
            if (y<r.bottom && bottom>0) {
                Gdiplus::Graphics g(dc);
                g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                const int insetY=px(group==ID_UPDATE_OFF?2:3);
                material(g,{px(4),y+insetY,r.right-px(4),bottom-insetY},20,Finish::Raised);
            }
            const bool notify=id==ID_UPDATES && updates.notify();
            if (notify) tagDot(dc,r.right-px(15),r.bottom/2,px(8),0);
            if (!nav && active) label(dc,{r.right-px(42),0,r.right-px(9),r.bottom},L"\uE73E",owner.icons,tint,DT_CENTER);
            r.left+=px(16);
            r.right-=px(notify?24:nav?9:39);
            const auto font=active?owner.strong:owner.font;
            label(dc,r,text,notify && displayLanguage()==Language::English?owner.captionFont:font,nav && !active?muted:color);
        };
        if (std::ranges::find(sections,id)!=std::end(sections))
            return choice(ID_SETTINGS,sectionRow(),id==section(),58,railStep,int(std::size(sections))-1);
        if (id>=ID_SIMPLIFIED && id<=ID_SYSTEM) {
            const int selected=languageRow();
            return choice(ID_SYSTEM,selected,id==languages[selected],78,languageStep,int(std::size(languages))-1);
        }
        if (id>=ID_SMART && id<=ID_OFF)
            return choice(ID_SMART,int(owner.sizeMode),id==ID_SMART+int(owner.sizeMode),82,sizeStep,ID_OFF-ID_SMART);
        if (id>=ID_UPDATE_OFF && id<=ID_UPDATE_EXIT)
            return choice(ID_UPDATE_OFF,selectedUpdateMode()-ID_UPDATE_OFF,id==selectedUpdateMode(),215,updateStep,ID_UPDATE_EXIT-ID_UPDATE_OFF);

        r.left+=px(16);
        r.right-=px(16);
        if (const auto on=toggleState(id)) {
            drawToggle(dc,r,id,*on,disabled,pressed);
            r.right-=px(52);
            return label(dc,r,text,owner.font,color);
        }
        if (id==ID_TAB_DEFAULT || id==ID_START_SPACE || id==ID_UPDATE_ROUTE) {
            const bool route=id==ID_UPDATE_ROUTE;
            const auto name=tr(route?Text::UpdateRoute:id==ID_TAB_DEFAULT?Text::TabStart:Text::StartSpace);
            const int split=px(id==ID_TAB_DEFAULT?140:182);
            wstring value;
            if (route) {
                const wstring routes[]{tr(Text::UpdateDefault),L"GitHub",L"gh-proxy.com · "+wstring(tr(Text::UpdateProxy))};
                value=routes[updates.route];
            }
            if (!route) value=startValue(id);
            label(dc,{r.left,0,split,r.bottom},name,owner.font,color);
            label(dc,{split,0,r.right-px(24),r.bottom},value,owner.captionFont,muted,DT_RIGHT);
            return label(dc,{r.right-px(18),0,r.right,r.bottom},route?L"\uE8AB":L"\uE70D",owner.symbolSmall,tint,DT_CENTER);
        }
        if (id==ID_CLEAR_SIZE) {
            label(dc,r,formatSize(folderSizes.diskBytes.load()),owner.captionFont,muted,DT_RIGHT);
            return label(dc,r,text,owner.font,color);
        }
        constexpr LPCWSTR symbols[]{L"\uE945",L"\uE71C",L"\uE897",L"\uE968",L"\uE774",L"\uE8CE",L"\uE81C",L"\uE943",L"\uE774"};
        LPCWSTR symbol=L"\uE8B7";
        if (id>=ID_FIND_FAST && id<=ID_WEBSITE) symbol=symbols[id-ID_FIND_FAST];
        if (id==ID_INDEX_CACHE) symbol=L"\uE950";
        if (id==ID_INDEX_REBUILD) symbol=L"\uE72C";
        if (id==ID_INDEX_CLEAR) symbol=L"\uE74D";
        label(dc,{r.left,0,r.left+px(22),r.bottom},symbol,owner.icons,tint,DT_CENTER);
        r.left+=px(35);
        if (id!=ID_INDEX_REBUILD && id!=ID_INDEX_CLEAR) {
            const bool web=id>=ID_HISTORY_PAGE && id<=ID_WEBSITE;
            label(dc,{r.right-px(18),0,r.right,r.bottom},web?L"\uE8A7":L"\uE76C",owner.symbolSmall,muted,DT_CENTER);
            r.right-=px(24);
        }
        if (id==ID_INDEX_SKIP) {
            label(dc,r,to_wstring(owner.indexExclusions.size()),owner.captionFont,muted,DT_RIGHT);
            r.right-=px(40);
        }
        label(dc,r,text,owner.font,color);
    }

    void drawButton(const DRAWITEMSTRUCT& draw) {
        const auto dc=draw.hDC;
        const int id=draw.CtlID;
        auto r=draw.rcItem;
        POINT origin{};
        MapWindowPoints(draw.hwndItem,dialog,&origin,1);
        drawBackdrop(dc,r,origin);
        SetBkMode(dc,TRANSPARENT);
        if (page==ID_APPEARANCE && ((id>=ID_THEME_SYSTEM && id<=ID_THEME_DARK) ||
            (id>=ID_MOTION_OFF && id<=ID_TINT_PURPLE) || id==ID_UI_FONT || id==ID_DEFAULT_FONT ||
            id==ID_WALLPAPER || id==ID_CLEAR_WALL || id==ID_RESET_STYLE))
            return drawStyleButton(draw,origin);
        if (inset) return drawSetting(draw,origin);
        const bool preset=id>=ID_TIME_ALL && id<=ID_TIME_MONTH;
        const bool selected=preset && GetDlgItemInt(dialog,ID_DAYS,nullptr,FALSE)==UINT(presets[id-ID_TIME_ALL]);
        const bool active=skipped && skipped->filter==id;
        const bool dark=id==IDOK || selected || (id==ID_SKIP_RETRY && !(draw.itemState&ODS_DISABLED));
        const bool pressed=draw.itemState&ODS_SELECTED;
        const bool focus=(draw.itemState&ODS_FOCUS) && !(draw.itemState&ODS_NOFOCUSRECT);
        if (pressed || focus) InflateRect(&r,-px(2),-px(2));
        if (dark) owner.glass(dc,r,Material::MenuHighlight);
        if (active) owner.glass(dc,r,Material::Active);
        if (id==ID_SKIP_COPY || id==ID_SKIP_RESCAN || (id==ID_SKIP_RETRY && !dark))
            owner.glass(dc,r,Material::Input);
        if (id==IDCANCEL || id==ID_QUERY_CLOSE || id==ID_ADD_PIN) owner.glass(dc,r,Material::Input);
        if (!dark && (pressed || (SendMessageW(draw.hwndItem,BM_GETSTATE,0,0)&BST_HOT)))
            owner.glass(dc,r,Material::Hover);
        if (focus) owner.glass(dc,draw.rcItem,Material::Focus);
        if (id==ID_QUERY_CLOSE) {
            label(dc,r,L"\uE711",owner.symbolSmall,ink,DT_CENTER);
            return;
        }
        if (skipped) {
            const auto color=draw.itemState&ODS_DISABLED?RGB(145,145,145):dark?white:ink;
            label(dc,r,controlText(draw.hwndItem),active || dark?owner.strong:owner.font,color,DT_CENTER);
            return;
        }
        if (query && (id==ID_QUERY_RESET || id==IDOK)) {
            const int x=id==IDOK?px(12):px(8);
            label(dc,{x,r.top,x+px(18),r.bottom},id==IDOK?L"\uE721":L"\uE72C",owner.icons,dark?white:muted,DT_CENTER);
            r.left+=px(30);
        }
        const auto font=preset?owner.captionFont:id==IDOK?owner.strong:owner.font;
        label(dc,r,controlText(draw.hwndItem),font,dark?white:ink,DT_CENTER);
    }

    void close(int code) {
        saveIndexRules();
        if (skipped) KillTimer(dialog,2);
        if (styleChanged) {
            owner.saveSettings(L"appearance");
            styleChanged=false;
        }
        if (!owner.animate || !visibility) {
            EndDialog(dialog,code);
            return;
        }
        result=code;
        closeFrom=visibility;
        start=animationTime();
        SetTimer(dialog,1,15,nullptr);
    }

    void animate() {
        const float t=std::min(1.f,float((animationTime()-start)/(result?125:185)));
        const float remaining=(1-t)*(1-t)*(1-t);
        visibility=result?closeFrom*(1-t*t):1-remaining;
        SetWindowPos(dialog,nullptr,frame.left,frame.top+int(px(9)*(1-visibility)),
                     0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
        shade.fade(visibility);
        SetLayeredWindowAttributes(dialog,0,BYTE(1+254*visibility),LWA_ALPHA);
        if (t<1) return;
        KillTimer(dialog,1);
        if (result) EndDialog(dialog,result);
    }

    void submit() {
        Query next;
        next.name=controlText(GetDlgItem(dialog,ID_NAME));
        next.extensions=controlText(GetDlgItem(dialog,ID_TYPES));
        next.content=controlText(GetDlgItem(dialog,ID_QUERY_CONTENT));
        const auto reject=[&](int id,LPCWSTR reason) {
            error=reason;
            SetFocus(GetDlgItem(dialog,id));
            SendDlgItemMessageW(dialog,id,EM_SETSEL,0,-1);
            InvalidateRect(dialog,nullptr,FALSE);
        };
        for (const int id:{ID_MIN,ID_MAX,ID_DAYS}) {
            if (!GetWindowTextLengthW(GetDlgItem(dialog,id))) continue;
            BOOL valid;
            const auto value=GetDlgItemInt(dialog,id,&valid,FALSE);
            if (id==ID_DAYS) {
                if (!valid || value>36500) return reject(id,tr(Text::DaysMax));
                next.days=value;
                continue;
            }
            if (!valid) return reject(id,tr(Text::SizeError));
            const Bytes bytes=1024ULL*value;
            if (id==ID_MIN) next.minimum=bytes;
            if (id==ID_MAX) next.maximum=bytes;
        }
        if (next.maximum && next.minimum>next.maximum)
            return reject(ID_MAX,tr(Text::RangeError));
        *query=std::move(next);
        close(IDOK);
    }
};

INT_PTR CALLBACK panelProc(HWND dialog,UINT msg,WPARAM w,LPARAM l) {
    if (msg==WM_INITDIALOG) {
        SetWindowLongPtrW(dialog,DWLP_USER,l);
        auto& sheet=*reinterpret_cast<DialogPanel*>(l);
        sheet.dialog=dialog;
        if (sheet.skipped) sheet.owner.skippedDialog=dialog;
        sheet.setup();
        return TRUE;
    }
    auto* state=reinterpret_cast<DialogPanel*>(GetWindowLongPtrW(dialog,DWLP_USER));
    if (!state) return FALSE;
    auto& sheet=*state;
    if (sheet.skipped && sheet.owner.skippedDialog!=dialog) return FALSE;
    switch (msg) {
    case Updates::changed:
        if (sheet.result) return TRUE;
        if (w) {
            const auto progress=sheet.box(38,57,394,84);
            if (sheet.page==ID_UPDATES) InvalidateRect(dialog,&progress,FALSE);
            return TRUE;
        }
        InvalidateRect(GetDlgItem(dialog,ID_UPDATES),nullptr,FALSE);
        if (sheet.page!=ID_UPDATES) return TRUE;
        sheet.updateControls();
        sheet.syncPageControls();
        sheet.redrawPage();
        return TRUE;
    case WM_NOTIFY: {
        if (sheet.skipped && w==ID_ROWS) {
            SetWindowLongPtrW(dialog,DWLP_MSGRESULT,0);
            sheet.skipped->notify(*reinterpret_cast<NMHDR*>(l));
            return TRUE;
        }
        const auto& header=*reinterpret_cast<NMHDR*>(l);
        if (header.code!=NM_CUSTOMDRAW || header.idFrom<ID_SIDE_ALPHA || header.idFrom>ID_CONTENT_ALPHA)
            return FALSE;
        const auto& draw=*reinterpret_cast<NMCUSTOMDRAW*>(l);
        if (draw.dwDrawStage!=CDDS_PREPAINT) return FALSE;
        auto slider=draw;
        // Trackbar prepaint can supply an empty rc even on a full repaint.
        GetClientRect(slider.hdr.hwndFrom,&slider.rc);
        if (sheet.controlBuffer.dc) slider.hdc=sheet.controlBuffer.dc;
        sheet.drawSlider(slider);
        if (slider.hdc!=draw.hdc) BitBlt(draw.hdc,0,0,slider.rc.right,slider.rc.bottom,slider.hdc,0,0,SRCCOPY);
        SetWindowLongPtrW(dialog,DWLP_MSGRESULT,CDRF_SKIPDEFAULT);
        return TRUE;
    }
    case WM_HSCROLL: {
        const auto track=reinterpret_cast<HWND>(l);
        const int index=GetDlgCtrlID(track)-ID_SIDE_ALPHA;
        if (index<0 || index>=3) return FALSE;
        // The native thumb's dirty rectangle is narrower than the custom circle.
        InvalidateRect(track,nullptr,FALSE);
        const int value=int(SendMessageW(track,TBM_GETPOS,0,0));
        if (value==sheet.owner.transparency[index]) return TRUE;
        sheet.owner.transparency[index]=value;
        sheet.styleChanged=true;
        sheet.owner.refreshBackground();
        const int y=sheet.sliderTop(index);
        const auto percent=sheet.box(343,y,394,y+34);
        InvalidateRect(dialog,&percent,FALSE);
        return TRUE;
    }
    case WM_TIMER:
        if (w==5) {
            if (sheet.page!=ID_SIZE_PAGE) KillTimer(dialog,5);
            if (sheet.page==ID_SIZE_PAGE) sheet.cacheControl(true);
            return TRUE;
        }
        if (w==4 && sheet.movingGroup) {
            sheet.animateChoice();
            return TRUE;
        }
        if (w==3 && sheet.indexWork && sheet.indexWork->ready) {
            KillTimer(dialog,3);
            sheet.indexUsage=sheet.indexWork->usage;
            sheet.indexWork.reset();
            if (sheet.page==ID_INDEX_CACHE) {
                sheet.indexControls();
                sheet.redrawPage();
            }
            if (sheet.indexUsage.errors) showError(dialog,tr(Text::IndexCleanError));
            return TRUE;
        }
        if (w==2 && sheet.skipped && !sheet.result) {
            sheet.skipped->tick();
            return TRUE;
        }
        if (w!=1) return FALSE;
        sheet.animate();
        return TRUE;
    case WM_CLOSE:
        if (!sheet.result) sheet.close(IDCANCEL);
        return TRUE;
    case WM_ERASEBKGND: return TRUE;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        const auto target=BeginPaint(dialog,&ps);
        const auto r=ps.rcPaint;
        HDC buffer{};
        const auto paint=BeginBufferedPaint(target,&r,BPBF_COMPATIBLEBITMAP,nullptr,&buffer);
        const auto dc=paint?buffer:target;
        sheet.drawBackdrop(dc,r,{r.left,r.top});
        if (sheet.skipped) {
            const auto& view=*sheet.skipped;
            SetBkMode(dc,TRANSPARENT);
            wstring status=view.status;
            if (sheet.owner.scanning) status=tr(Text::Scanning)+formatSize(sheet.owner.report->total);
            if (view.retry) status=tr(Text::SkipWait)+to_wstring(view.retry->checked.load())+L" / "+to_wstring(view.targets.size());
            label(dc,view.statusBox,status,sheet.owner.captionFont,muted);
            if (sheet.owner.report->skipped>SkipDetails::limit)
                label(dc,sheet.box(400,14,649,49),tr(Text::SkipLimit),sheet.owner.captionFont,muted,DT_RIGHT);
            if (paint) EndBufferedPaint(paint,TRUE);
            EndPaint(dialog,&ps);
            return TRUE;
        }
        if (!sheet.query) {
            SetBkMode(dc,TRANSPARENT);
            label(dc,sheet.box(sheet.indexPage()?66:26,15,370,47),controlText(dialog),sheet.owner.titleFont,ink);
            if (sheet.page==ID_SIZE_PAGE) {
                const auto mode=sheet.owner.sizeMode;
                auto hint=Text::ModeInfo;
                if (mode==SizeMode::Smart && !sheet.owner.sizeHdd) hint=Text::SmartInfo;
                if (mode==SizeMode::Hover) hint=Text::HoverInfo;
                if (mode==SizeMode::Manual) hint=Text::ManualInfo;
                if (mode!=SizeMode::Off) label(dc,sheet.box(29,53,410,83),tr(hint),sheet.owner.captionFont,muted);
            }
        }
        if (sheet.page==ID_INDEX_CACHE) {
            const auto usage=sheet.indexWork?L"…":formatSize(sheet.indexUsage.bytes);
            label(dc,sheet.box(38,60,242,108),tr(Text::IndexUsage),sheet.owner.font,ink);
            label(dc,sheet.box(242,60,394,108),usage,sheet.owner.strong,ink,DT_RIGHT);
            label(dc,sheet.box(38,108,300,156),tr(Text::IndexAutomatic),sheet.owner.font,ink);
            label(dc,sheet.box(300,108,394,156),tr(Text::IndexEnabled),sheet.owner.font,muted,DT_RIGHT);
            if (!sheet.indexWork && !IsWindowEnabled(GetDlgItem(dialog,ID_INDEX_REBUILD)))
                label(dc,sheet.box(24,346,410,380),tr(Text::IndexUnavailable),sheet.owner.captionFont,muted,DT_CENTER);
        }
        if (sheet.page==ID_INDEX_SKIP) {
            label(dc,sheet.box(25,54,410,88),tr(Text::IndexExplain),sheet.owner.captionFont,muted);
            static const auto names=[] {
                wstring text;
                for (const auto name:developerFolders) {
                    if (!text.empty()) text+=L", ";
                    text+=name;
                }
                return text;
            }();
            label(dc,sheet.box(22,186,410,214),names,sheet.owner.captionFont,muted,DT_CENTER);
            if (sheet.indexRules.empty())
                label(dc,sheet.box(22,222,410,382),tr(Text::IndexEmpty),sheet.owner.font,muted,DT_CENTER);
        }
        if (sheet.page==ID_APPEARANCE) {
            const auto& window=sheet.owner;
            label(dc,sheet.box(38,111,231,134),tr(Text::Wallpaper),window.font,ink);
            label(dc,sheet.box(38,133,231,155),window.wallpaper?window.wallpaperFile.filename().wstring():tr(Text::NoWallpaper),window.captionFont,muted);
            label(dc,sheet.box(38,173,394,197),tr(Text::Transparency),window.captionFont,muted);
            for (int i=0;i<3;++i) {
                const int y=sheet.sliderTop(i);
                const auto color=i==2 && !window.wallpaper?muted:ink;
                label(dc,sheet.box(38,y,110,y+34),tr(regions[i]),window.font,color);
                label(dc,sheet.box(343,y,394,y+34),to_wstring(window.transparency[i])+L"%",window.captionFont,color,DT_RIGHT);
            }
            label(dc,sheet.box(38,309,138,353),tr(Text::MotionLabel),window.font,ink);
            label(dc,sheet.box(38,353,228,397),tr(Text::TintLabel),window.font,ink);
        }
        if (sheet.page==ID_UPDATES) sheet.paintUpdate(dc);
        if (sheet.page==ID_CUSTOMIZE) {
            label(dc,sheet.box(28,46,406,71),tr(Text::MenuHint),sheet.owner.captionFont,muted);
            label(dc,sheet.box(28,321,406,347),tr(Text::ShortcutHint),sheet.owner.captionFont,muted);
        }
        if (sheet.inset) {
            const int rail=sheet.px(sheet.inset);
            fill(dc,{rail,sheet.px(20),rail+1,sheet.px(492)},line);
            label(dc,sheet.box(22-sheet.inset,15,-8,45),tr(Text::Settings),sheet.owner.titleFont,ink);
            if (sheet.page==ID_GENERAL_PAGE)
                label(dc,sheet.box(29,51,410,80),tr(Text::Language),sheet.owner.captionFont,muted);
            if (sheet.page==ID_ABOUT_PAGE) {
                sheet.drawLogo(dc);
                label(dc,sheet.box(22,207,410,242),L"Wclar   v"+wstring(currentVersion()),sheet.owner.titleFont,ink,DT_CENTER);
            }
        }
        const int id=GetDlgCtrlID(GetFocus());
        if (id>=ID_NAME && id<=ID_QUERY_CONTENT)
            sheet.owner.glass(dc,sheet.inputs[id-ID_NAME],Material::Focus);
        if (sheet.error) {
            SetBkMode(dc,TRANSPARENT);
            label(dc,sheet.box(26,344,494,367),sheet.error,sheet.owner.captionFont,RGB(172,46,36),DT_RIGHT);
        }
        if (paint) EndBufferedPaint(paint,TRUE);
        EndPaint(dialog,&ps);
        return TRUE;
    }
    case WM_LBUTTONDOWN: {
        const POINT point{GET_X_LPARAM(l),GET_Y_LPARAM(l)};
        for (int id:fields) {
            if (!PtInRect(&sheet.inputs[id-ID_NAME],point)) continue;
            SetFocus(GetDlgItem(dialog,id));
            return TRUE;
        }
        return FALSE;
    }
    case WM_DRAWITEM:
        if (w==ID_INDEX_LIST) {
            const auto& draw=*reinterpret_cast<DRAWITEMSTRUCT*>(l);
            if (draw.itemID>=sheet.indexRules.size()) return TRUE;
            const auto dc=draw.hDC;
            auto row=draw.rcItem;
            sheet.drawListRow(draw);
            const auto& path=sheet.indexRules[draw.itemID];
            label(dc,{0,row.top,sheet.px(36),row.bottom},path.is_absolute()?L"\uE8B7":L"\uE8EC",sheet.owner.symbolSmall,muted,DT_CENTER);
            row.left+=sheet.px(38);
            row.right-=sheet.px(8);
            label(dc,row,path.native(),sheet.owner.font,ink,DT_PATH_ELLIPSIS);
            return TRUE;
        }
        if (w==ID_COMMAND_LIST) {
            sheet.drawCommand(*reinterpret_cast<DRAWITEMSTRUCT*>(l));
            return TRUE;
        }
        if (sheet.quick && w==ID_ROWS) {
            sheet.drawPlace(*reinterpret_cast<DRAWITEMSTRUCT*>(l));
            return TRUE;
        }
        {
            auto draw=*reinterpret_cast<DRAWITEMSTRUCT*>(l);
            const auto target=draw.hDC;
            if (sheet.controlBuffer.dc) draw.hDC=sheet.controlBuffer.dc;
            sheet.drawButton(draw);
            if (target!=draw.hDC)
                BitBlt(target,0,0,draw.rcItem.right,draw.rcItem.bottom,draw.hDC,0,0,SRCCOPY);
            return TRUE;
        }
    case WM_CTLCOLORLISTBOX:
        if (GetDlgCtrlID(reinterpret_cast<HWND>(l))==ID_INDEX_LIST) return reinterpret_cast<INT_PTR>(GetStockObject(NULL_BRUSH));
        return FALSE;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
        SetTextColor(reinterpret_cast<HDC>(w),ink);
        SetBkColor(reinterpret_cast<HDC>(w),white);
        SetDCBrushColor(reinterpret_cast<HDC>(w),white);
        return reinterpret_cast<INT_PTR>(GetStockObject(DC_BRUSH));
    case WM_COMMAND: {
        if (sheet.result) return TRUE;
        const int id=LOWORD(w);
        if (id==ID_COMMAND_LIST && HIWORD(w)==LBN_SELCHANGE) {
            sheet.selectCommand();
            return TRUE;
        }
        if (id==IDOK) {
            if (sheet.page==ID_INDEX_SKIP && GetFocus()==GetDlgItem(dialog,ID_INDEX_NAME) &&
                GetWindowTextLengthW(GetFocus())) {
                sheet.editRules(ID_INDEX_ADD);
                return TRUE;
            }
            if (sheet.page==ID_CUSTOMIZE) {
                sheet.editCommand(ID_BIND);
                return TRUE;
            }
            if (sheet.quick) {
                auto& view=*sheet.quick;
                for (size_t i=0;i<view.paths.size();++i) {
                    const bool checked=SendMessageW(view.list,LB_GETSEL,i,0)>0;
                    if (checked!=(i<view.pinnedCount)) view.changed.push_back(i);
                }
            }
            if (sheet.query) sheet.submit();
            if (!sheet.query) sheet.close(IDOK);
            return TRUE;
        }
        if (id==IDCANCEL || id==ID_QUERY_CLOSE) {
            sheet.close(IDCANCEL);
            return TRUE;
        }
        if (sheet.quick) {
            if (id==ID_ADD_PIN) sheet.quick->choose(dialog);
            return TRUE;
        }
        if (sheet.skipped) {
            auto& view=*sheet.skipped;
            if (HIWORD(w)!=BN_CLICKED) return FALSE;
            if (id==ID_SKIP_RESCAN) sheet.close(ID_SKIP_RESCAN);
            if (id==ID_SKIP_COPY) view.copy();
            if (id==ID_SKIP_RETRY) view.startRetry();
            if (id>=ID_SKIP_ALL && id<=ID_SKIP_LINKS) {
                view.filter=id;
                view.refresh(true);
                SetFocus(view.list);
            }
            return TRUE;
        }
        if (!sheet.query) {
            if (HIWORD(w)==BN_CLICKED) sheet.choose(id);
            return TRUE;
        }
        if (id==ID_QUERY_RESET) {
            for (const int field:fields) SetDlgItemTextW(dialog,field,L"");
            SetFocus(GetDlgItem(dialog,ID_NAME));
            return TRUE;
        }
        if (id>=ID_TIME_ALL && id<=ID_TIME_MONTH) {
            const auto days=presets[id-ID_TIME_ALL];
            if (days) SetDlgItemInt(dialog,ID_DAYS,days,FALSE);
            if (!days) SetDlgItemTextW(dialog,ID_DAYS,L"");
            return TRUE;
        }
        if (HIWORD(w)==EN_CHANGE) {
            if (sheet.error) {
                sheet.error=nullptr;
                const auto errorBox=sheet.box(26,344,494,367);
                InvalidateRect(dialog,&errorBox,FALSE);
            }
            if (id==ID_DAYS)
                for (int button=ID_TIME_ALL;button<=ID_TIME_MONTH;++button)
                    InvalidateRect(GetDlgItem(dialog,button),nullptr,FALSE);
        }
        if ((HIWORD(w)==EN_SETFOCUS || HIWORD(w)==EN_KILLFOCUS) && id>=ID_NAME && id<=ID_QUERY_CONTENT) {
            auto field=sheet.inputs[id-ID_NAME];
            InflateRect(&field,2,2);
            InvalidateRect(dialog,&field,FALSE);
        }
        return TRUE;
    }
    }
    return FALSE;
}
}

bool Window::editQuery(Query& query) {
    DialogPanel sheet{*this,&query};
    return DialogBoxParamW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(ID_QUERY),hwnd,panelProc,
                            reinterpret_cast<LPARAM>(&sheet))==IDOK;
}

void Window::editQuickAccess() {
    QuickList view;
    DialogPanel sheet{*this};
    sheet.quick=&view;
    const auto result=DialogBoxParamW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(ID_QUICK_ACCESS),hwnd,panelProc,
                                     reinterpret_cast<LPARAM>(&sheet));
    if (result!=IDOK || view.changed.empty()) return;
    loadSettings(true);
    for (const auto i:view.changed) {
        const auto found=pinAt(view.paths[i]);
        if (i<view.pinnedCount && found!=pins.end()) pins.erase(found);
        if (i>=view.pinnedCount && found==pins.end()) pins.push_back(view.paths[i]);
    }
    hits.clear();
    previousHover=hover=-1;
    saveSettings(L"pins");
}

void Window::settings() {
    if (updates.panel) {
        SetForegroundWindow(updates.panel);
        return;
    }
    DialogPanel sheet{*this};
    const auto result=DialogBoxParamW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(ID_SETTINGS),hwnd,panelProc,
                    reinterpret_cast<LPARAM>(&sheet));
    updates.panel=nullptr;
    if (result==ID_INDEX_REBUILD) return command(Reindex);
    if (result>=ID_FIND_FAST && result<=ID_MAP_SHARE) return command(DialogPanel::actions[result-ID_FIND_FAST]);
    if (result==ID_UPDATE_ACTION) {
        updates.onExit=false;
        PostMessageW(hwnd,WM_CLOSE,0,0);
    }
}

void Window::skippedItems() {
    SkipList view{*this};
    DialogPanel sheet{*this,nullptr,&view};
    const auto result=DialogBoxParamW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(ID_SKIPPED),hwnd,panelProc,
                                     reinterpret_cast<LPARAM>(&sheet));
    skippedDialog=nullptr;
    if (result==ID_SKIP_RESCAN) command(ScanAgain);
}
