#include "glass.h"
#include "menu.h"
#include "app/update.h"
#include <commdlg.h>
#include <Scintilla.h>
#include <ILoader.h>
#include <winrt/base.h>

namespace {
constexpr int tint=0,edge=1,fold=2,focusMarker=3,changeIndicator=8,activeIndicator=9;
constexpr int paddingStyle=40,modifiedTint=4,movedTint=5;
constexpr int contexts[]{1,3,5,10};
constexpr Text modes[]{Text::DiffSmart,Text::DiffExact,Text::DiffRaw,Text::DiffJson};
constexpr wchar_t jsonSource[]=L"Wclar.JsonSource";
constexpr LPCWSTR invisible[]{L"\u200b",L"\u200c",L"\u200d",L"\ufeff",L"\u00a0"};
constexpr const char* representations[]{"ZWSP","ZWNJ","ZWJ","BOM","NBSP"};

int sci(HWND edit,UINT msg,WPARAM w=0,LPARAM l=0) {
    return int(SendMessageW(edit,msg,w,l));
}

COLORREF color(int side) {
    if (side) return night?RGB(92,218,163):RGB(12,136,83);
    return night?RGB(255,144,146):RGB(203,59,69);
}

LRESULT CALLBACK editProc(HWND edit,UINT msg,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR data) {
    auto& owner=*reinterpret_cast<Window*>(data);
    const int side=edit==owner.diffEdit[1];
    if (msg==WM_DESTROY) {
        const auto source=RemovePropW(edit,jsonSource);
        if (source) sci(edit,SCI_RELEASEDOCUMENT,0,LPARAM(source));
    }
    if (owner.tool!=Tool::TextDiff) return DefSubclassProc(edit,msg,w,l);
    if (msg==WM_PASTE) {
        if (owner.diffView.formatted) return 0;
        if (!OpenClipboard(owner.hwnd)) {
            showError(owner.hwnd,tr(Text::ClipboardBusy));
            return 0;
        }
        auto value=readOpenClipboardText(TextComparison::maxPaste+1);
        CloseClipboard();
        const int length=WideCharToMultiByte(CP_UTF8,0,value.data(),int(value.size()),nullptr,0,nullptr,nullptr);
        const int retained=sci(edit,SCI_GETLENGTH)-sci(edit,SCI_GETSELECTIONEND)+sci(edit,SCI_GETSELECTIONSTART);
        if (sci(edit,SCI_GETREADONLY)) {
            if (!retained && length && length<=TextComparison::maxPaste) owner.pasteLarge(side,std::move(value));
            return 0;
        }
        if (!retained && length>TextComparison::maxBytes && length<=TextComparison::maxPaste) {
            owner.pasteLarge(side,std::move(value));
            return 0;
        }
        if (retained+length>TextComparison::maxBytes) {
            showError(owner.hwnd,tr(Text::DiffLimit));
            return 0;
        }
        const auto utf8=winrt::to_string(value);
        if (!value.empty()) sci(edit,SCI_REPLACESEL,0,LPARAM(utf8.c_str()));
        return 0;
    }
    if ((msg==WM_LBUTTONDOWN || msg==WM_MOUSEMOVE) && !owner.scanning && !owner.diffDirty &&
        !owner.report->cancelled && owner.report->text && owner.diffView.current>=0) {
        const int pos=sci(edit,SCI_POSITIONFROMPOINTCLOSE,LOWORD(l),HIWORD(l));
        const int index=pos<0?0:sci(edit,SCI_INDICATORVALUEAT,changeIndicator,pos);
        if (msg==WM_LBUTTONDOWN && index>0) owner.selectChange(index-1,false);
        if (msg==WM_MOUSEMOVE && owner.diffView.hoverChange!=index) {
            owner.diffView.hoverChange=index;
            SendMessageW(owner.tooltips,TTM_POP,0,0);
            owner.tip=index>0?owner.diffSummary(index-1):L"";
            if (index>0 && owner.diffView.formatted)
                owner.tip=owner.report->text->json->paths[index-1]+L"    "+owner.tip;
        }
    }
    const auto result=DefSubclassProc(edit,msg,w,l);
    if ((msg==WM_PAINT || msg==WM_PRINTCLIENT) && !sci(edit,SCI_GETLENGTH) && !owner.report->hasText(side)) {
        const auto dc=msg==WM_PRINTCLIENT?HDC(w):GetDC(edit);
        RECT area;
        GetClientRect(edit,&area);
        area.left=sci(edit,SCI_GETMARGINWIDTHN,0)+owner.px(19);
        area.bottom=owner.px(27);
        SetBkMode(dc,TRANSPARENT);
        label(dc,area,tr(side?Text::DiffInputRight:Text::DiffInputLeft),owner.font,muted);
        if (msg==WM_PAINT) ReleaseDC(edit,dc);
    }
    return result;
}

void style(HWND edit,int side) {
    sci(edit,SCI_STYLESETFONT,STYLE_DEFAULT,LPARAM("Consolas"));
    sci(edit,SCI_STYLESETSIZE,STYLE_DEFAULT,11);
    sci(edit,SCI_STYLESETFORE,STYLE_DEFAULT,ink);
    sci(edit,SCI_STYLESETBACK,STYLE_DEFAULT,white);
    sci(edit,SCI_STYLECLEARALL);
    sci(edit,SCI_STYLESETFORE,STYLE_LINENUMBER,muted);
    sci(edit,SCI_STYLESETBACK,STYLE_LINENUMBER,panel);
    sci(edit,SCI_STYLESETBACK,paddingStyle,panel);
    sci(edit,SCI_SETCARETFORE,ink);
    sci(edit,SCI_SETSELBACK,TRUE,night?RGB(56,84,118):RGB(191,221,251));
    sci(edit,SCI_MARKERDEFINE,tint,SC_MARK_BACKGROUND);
    sci(edit,SCI_MARKERSETBACK,tint,mixColor(white,color(side),night?.16f:.09f));
    sci(edit,SCI_MARKERDEFINE,modifiedTint,SC_MARK_BACKGROUND);
    sci(edit,SCI_MARKERSETBACK,modifiedTint,mixColor(white,RGB(215,153,42),night?.14f:.08f));
    sci(edit,SCI_MARKERDEFINE,movedTint,SC_MARK_BACKGROUND);
    sci(edit,SCI_MARKERSETBACK,movedTint,mixColor(white,RGB(128,115,227),night?.22f:.13f));
    sci(edit,SCI_MARKERDEFINE,edge,SC_MARK_LEFTRECT);
    sci(edit,SCI_MARKERSETBACK,edge,color(side));
    sci(edit,SCI_MARKERDEFINE,fold,SC_MARK_PLUS);
    sci(edit,SCI_MARKERSETFORE,fold,white);
    sci(edit,SCI_MARKERSETBACK,fold,muted);
    sci(edit,SCI_MARKERDEFINE,focusMarker,SC_MARK_SHORTARROW);
    sci(edit,SCI_MARKERSETBACK,focusMarker,ink);
    sci(edit,SCI_MARKERSETFORE,focusMarker,ink);
    sci(edit,SCI_INDICSETSTYLE,changeIndicator,INDIC_FULLBOX);
    sci(edit,SCI_INDICSETFORE,changeIndicator,color(side));
    sci(edit,SCI_INDICSETALPHA,changeIndicator,night?130:95);
    sci(edit,SCI_INDICSETOUTLINEALPHA,changeIndicator,65);
    sci(edit,SCI_INDICSETUNDER,changeIndicator,1);
    sci(edit,SCI_INDICSETSTYLE,activeIndicator,INDIC_ROUNDBOX);
    sci(edit,SCI_INDICSETFORE,activeIndicator,color(side));
    sci(edit,SCI_INDICSETALPHA,activeIndicator,65);
    sci(edit,SCI_INDICSETOUTLINEALPHA,activeIndicator,240);
}

void clearIndicator(HWND edit,int indicator) {
    sci(edit,SCI_SETINDICATORCURRENT,indicator);
    sci(edit,SCI_INDICATORCLEARRANGE,0,sci(edit,SCI_GETLENGTH));
}

int number(const TextComparison::Row& row,int side) {
    return side?row.right:row.left;
}
}

unsigned Window::DiffSettings::flags() const {
    const auto& o=options;
    const bool bits[]{o.ignoreCase,o.ignoreTrailing,o.ignoreSpace,o.ignoreBlank,o.compareEol,o.compareEncoding,
        !highlight,!linked,wrap,visible,byBlock,manual};
    unsigned value=unsigned(o.mode)<<12;
    for (int i=0;i<int(std::size(bits));++i) value|=unsigned(bits[i])<<i;
    for (int i=0;i<4;++i) if (context==contexts[i]) value|=unsigned(i)<<14;
    return value;
}

void Window::DiffSettings::restore(unsigned value) {
    const auto bit=[&](int i){return (value&(1u<<i))!=0;};
    options={bit(0),bit(1),bit(2),bit(3),bit(4),bit(5),DiffMode((value>>12)&3)};
    highlight=!bit(6);
    linked=!bit(7);
    wrap=bit(8);
    visible=bit(9);
    byBlock=bit(10);
    manual=bit(11);
    context=contexts[(value>>14)&3];
}

void Window::jsonView(bool formatted) {
    if (formatted==diffView.formatted) return;
    diffView.formatted=formatted;
    diffView.anchor=-1;
    diffView.drawing=true;
    for (int side=0;side<2;++side) {
        const auto edit=diffEdit[side];
        if (formatted) {
            const auto document=SendMessageW(edit,SCI_GETDOCPOINTER,0,0);
            sci(edit,SCI_ADDREFDOCUMENT,0,document);
            SetPropW(edit,jsonSource,HANDLE(document));
            sci(edit,SCI_SETDOCPOINTER);
            sci(edit,SCI_SETCODEPAGE,SC_CP_UTF8);
            loadDiff(side,report->text->json->formatted[side]);
            sci(edit,SCI_SETREADONLY,1);
            continue;
        }
        const auto document=LPARAM(RemovePropW(edit,jsonSource));
        sci(edit,SCI_SETDOCPOINTER,0,document);
        sci(edit,SCI_RELEASEDOCUMENT,0,document);
    }
    diffView.drawing=false;
    layoutDiff();
}

struct DiffLoad {
    Scintilla::ILoader* documents[2]{};
    std::atomic_bool ready=false;
    ~DiffLoad() {
        for (auto doc:documents) if (doc) doc->Release();
    }
};

bool Window::prepareDiff() {
    if (diffView.load) return diffView.load->ready;
    if (report->book || !report->issue.empty()) return true;
    const auto& contents=report->text->content;
    constexpr size_t loadThreshold=512*1024;
    if (std::ranges::none_of(contents,[](const auto& value){return value && value->size()>=loadThreshold;})) return true;

    // SCI_CREATELOADER resets the host's folding state. Leave both live editors untouched.
    const auto host=CreateWindowW(L"Scintilla",L"",WS_CHILD,0,0,0,0,hwnd,nullptr,GetModuleHandleW(nullptr),nullptr);
    if (!host) return true;
    auto load=std::make_shared<DiffLoad>();
    for (int side=0;side<2;++side) {
        if (!contents[side] || contents[side]->size()<loadThreshold) continue;
        load->documents[side]=reinterpret_cast<Scintilla::ILoader*>(
            SendMessageW(host,SCI_CREATELOADER,contents[side]->size(),SC_DOCUMENTOPTION_STYLES_NONE));
    }
    DestroyWindow(host);
    diffView.load=load;
    std::thread([load,job=report,window=hwnd] {
        const auto& diff=*job->text;
        for (int side=0;side<2 && !job->cancelled;++side) {
            auto& doc=load->documents[side];
            if (!doc) continue;
            const auto& file=diff.json?diff.json->sources[side]:diff.files[side];
            const bool utf8=file && file->code==CP_UTF8;
            const auto converted=utf8?std::string{}:winrt::to_string(*diff.content[side]);
            const auto bytes=utf8?std::string_view(file->bytes).substr(file->bom):std::string_view(converted);
            if (doc->AddData(bytes.data(),bytes.size())!=SC_STATUS_OK) std::exchange(doc,nullptr)->Release();
        }
        load->ready=true;
        PostMessageW(window,DiffReady,reinterpret_cast<WPARAM>(job.get()),0);
    }).detach();
    return false;
}

void Window::loadDiff(int side,const wstring& value,const TextComparison::File* file) {
    const auto edit=diffEdit[side];
    syncing=true;
    sci(edit,SCI_SETREADONLY,0);
    const auto document=file && diffView.load?std::exchange(diffView.load->documents[side],nullptr):nullptr;
    if (document) {
        sci(edit,SCI_SETDOCPOINTER,0,LPARAM(document->ConvertToDocument()));
        document->Release();
        sci(edit,SCI_SETCODEPAGE,SC_CP_UTF8);
    }
    if (!document) {
        const bool utf8=file && file->code==CP_UTF8;
        const auto text=utf8?std::string{}:winrt::to_string(value);
        sci(edit,SCI_SETUNDOCOLLECTION,0);
        sci(edit,SCI_SETTEXT,0,LPARAM(utf8?file->bytes.c_str()+file->bom:text.c_str()));
    }
    sci(edit,SCI_SETUNDOCOLLECTION,1);
    sci(edit,SCI_EMPTYUNDOBUFFER);
    sci(edit,SCI_SETSAVEPOINT);
    sci(edit,SCI_GOTOPOS);
    syncing=false;
}

void Window::positionDiff(int side,int top) {
    const auto edit=diffEdit[side];
    const auto& box=diffBox[side];
    const int height=box.bottom-box.top-px(16);
    const int extra=std::max(0,diffView.leading[side]-top)*sci(edit,SCI_TEXTHEIGHT);
    diffView.inset[side]=std::min(extra,std::max(0,height-px(42)));
    SetWindowPos(edit,nullptr,box.left+px(6),box.top+px(8)+diffView.inset[side],
        box.right-box.left-px(12),height-diffView.inset[side],SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOCOPYBITS);
}

void Window::layoutDiff() {
    static const auto registered=Scintilla_RegisterClasses(GetModuleHandleW(nullptr));
    ShowWindow(results,SW_HIDE);
    reportY=px(diffView.book || diffView.formatted?188:151);
    const int left=content.left+px(16),right=content.right-px(16);
    const int listWidth=diffView.list?std::clamp((right-left)/4,px(162),px(270)):0;
    const int editorRight=right-listWidth;
    diffView.listBox={editorRight+px(6),reportY,right,content.bottom-px(6)};
    const int mid=left+(editorRight-left)*diffView.split/100;
    const int lower=content.bottom-px(diffView.details?142:6);
    diffView.map={editorRight-px(13),reportY+px(7),editorRight,lower-px(6)};
    if (!registered) return;
    diffView.drawing=true;
    const bool restyle=diffView.styleDpi!=dpi || diffView.styleNight!=night;
    for (int side=0;side<2;++side) {
        auto& edit=diffEdit[side];
        const bool creating=!edit;
        if (creating) {
            edit=CreateWindowExW(0,L"Scintilla",L"",WS_CHILD|WS_TABSTOP|WS_CLIPCHILDREN,
                0,0,0,0,hwnd,HMENU(INT_PTR(250+side)),GetModuleHandleW(nullptr),nullptr);
            RevokeDragDrop(edit);
            TOOLINFOW info{sizeof(info)};
            info.uFlags=TTF_IDISHWND|TTF_SUBCLASS;
            info.hwnd=hwnd;
            info.uId=UINT_PTR(edit);
            info.lpszText=LPSTR_TEXTCALLBACKW;
            SendMessageW(tooltips,TTM_ADDTOOLW,0,LPARAM(&info));
            SetWindowSubclass(edit,editProc,0,DWORD_PTR(this));
            sci(edit,SCI_SETCODEPAGE,SC_CP_UTF8);
            sci(edit,SCI_SETTECHNOLOGY,SC_TECHNOLOGY_DIRECTWRITE);
            sci(edit,SCI_SETIMEINTERACTION,SC_IME_INLINE);
            sci(edit,SCI_SETTABWIDTH,4);
            sci(edit,SCI_SETPASTECONVERTENDINGS,0);
            sci(edit,SCI_SETSCROLLWIDTH,1);
            sci(edit,SCI_SETSCROLLWIDTHTRACKING,1);
            sci(edit,SCI_SETENDATLASTLINE,0);
            sci(edit,SCI_SETMARGINS,2);
            sci(edit,SCI_SETMARGINTYPEN,0,SC_MARGIN_NUMBER);
            sci(edit,SCI_SETMARGINTYPEN,1,SC_MARGIN_SYMBOL);
            sci(edit,SCI_SETMARGINMASKN,1,(1<<edge)|(1<<fold)|(1<<focusMarker));
            sci(edit,SCI_SETMARGINSENSITIVEN,1,1);
            sci(edit,SCI_ANNOTATIONSETVISIBLE,ANNOTATION_STANDARD);
            sci(edit,SCI_SETEOLMODE,SC_EOL_CRLF);
            sci(edit,SCI_SETMODEVENTMASK,SC_MOD_INSERTTEXT|SC_MOD_DELETETEXT);
        }
        if (creating || restyle) {
            style(edit,side);
            sci(edit,SCI_SETMARGINWIDTHN,1,px(14));
            sci(edit,SCI_SETMARGINLEFT,0,px(5));
            sci(edit,SCI_SETEXTRAASCENT,px(3));
            sci(edit,SCI_SETEXTRADESCENT,px(2));
        }
        const int digits=int(std::to_string(diffView.lineBase[side]+sci(edit,SCI_GETLINECOUNT)).size());
        const int margin=std::max(px(39),sci(edit,SCI_TEXTWIDTH,STYLE_LINENUMBER,LPARAM("9"))*(digits+1));
        if (sci(edit,SCI_GETMARGINWIDTHN,0)!=margin) sci(edit,SCI_SETMARGINWIDTHN,0,margin);
        auto& box=diffBox[side];
        box={side?mid+px(20):left,reportY,side?editorRight-px(18):mid-px(20),lower};
        positionDiff(side,sci(edit,SCI_GETFIRSTVISIBLELINE));
        ShowWindow(edit,SW_SHOWNA);
    }
    diffView.styleDpi=dpi;
    diffView.styleNight=night;
    diffView.drawing=false;
    if (diffView.wrap && !scanning && !diffDirty && report->text) SetTimer(hwnd,34,120,nullptr);
}

void Window::diffNotify(NMHDR* header) {
    if (diffView.drawing || syncing) return;
    const int side=header->hwndFrom==diffEdit[1];
    const auto edit=diffEdit[side],peer=diffEdit[!side];
    const auto& note=*reinterpret_cast<const SCNotification*>(header);
    if (header->code==SCN_SAVEPOINTLEFT) diffView.unsaved|=1u<<side;
    if (header->code==SCN_SAVEPOINTREACHED) diffView.unsaved&=~(1u<<side);
    if (header->code==SCN_ZOOM && peer) {
        const int zoom=sci(edit,SCI_GETZOOM);
        diffView.drawing=true;
        sci(peer,SCI_SETZOOM,zoom);
        diffView.drawing=false;
        layoutDiff();
        refreshReport();
    }
    if (header->code==SCN_FOCUSIN) {
        if (diffView.side!=side) diffView.selectedFrom=-1;
        diffView.side=side;
        sidebarFocus=false;
    }
    if (header->code==SCN_FOCUSIN || header->code==SCN_FOCUSOUT) InvalidateRect(hwnd,&diffBox[side],FALSE);
    if (header->code==SCN_UPDATEUI && diffView.linked && peer && GetFocus()==edit) {
        if (note.updated&SC_UPDATE_V_SCROLL) {
            const int top=sci(edit,SCI_GETFIRSTVISIBLELINE)+diffView.leading[side];
            if (diffView.leading[!side]) positionDiff(!side,top);
            if (diffView.inset[side] && top>diffView.leading[side]) positionDiff(side,top);
            const int next=std::max(0,top-diffView.leading[!side]);
            if (next!=sci(peer,SCI_GETFIRSTVISIBLELINE)) sci(peer,SCI_SETFIRSTVISIBLELINE,next);
        }
        if (note.updated&SC_UPDATE_H_SCROLL)
            sci(peer,SCI_SETXOFFSET,sci(edit,SCI_GETXOFFSET));
    }
    if (scanning || diffDirty || !report->text || report->cancelled || !report->issue.empty()) return;
    if (header->code==SCN_UPDATEUI && (note.updated&SC_UPDATE_V_SCROLL)) {
        paintDiffRange();
        InvalidateRect(hwnd,&diffView.map,FALSE);
        const RECT gutter{diffBox[0].right,reportY,diffBox[1].left,diffBox[0].bottom};
        InvalidateRect(hwnd,&gutter,FALSE);
    }
    if (header->code==SCN_UPDATEUI && (note.updated&SC_UPDATE_SELECTION) && GetFocus()==edit) {
        diffView.selectedFrom=sci(edit,SCI_GETSELECTIONSTART);
        diffView.selectedTo=sci(edit,SCI_GETSELECTIONEND);
        diffView.page=0;
        if (diffView.details) refreshReport();
    }
    if (header->code==SCN_MARGINCLICK && reportFilter) {
        const int lineIndex=sci(edit,SCI_LINEFROMPOSITION,note.position);
        for (size_t i=0;i<diffView.folds[side].size();++i) {
            if (diffView.folds[side][i].first!=lineIndex+1) continue;
            for (int pane=0;pane<2;++pane) {
                const auto [first,last]=diffView.folds[pane][i];
                sci(diffEdit[pane],SCI_SHOWLINES,first,last);
                sci(diffEdit[pane],SCI_MARKERDELETE,first-1,fold);
                sci(diffEdit[pane],SCI_EOLANNOTATIONSETTEXT,first-1,0);
            }
            break;
        }
    }
}

void Window::applyDiff() {
    auto& view=diffView;
    view.drawing=true;
    view.marks.clear();
    view.hoverChange=-1;
    view.listTop=0;
    view.selectedFrom=-1;
    view.navigation.clear();
    const auto* result=report->cancelled || !report->issue.empty()?nullptr:report->text.get();
    for (int side=0;side<2;++side) {
        const auto edit=diffEdit[side];
        sci(edit,SCI_SETREADONLY,view.formatted || (view.book && report->hasText(side)));
        view.folds[side].clear();
        view.detail[side].clear();
        view.format[side].clear();
        view.leading[side]=0;
        if (view.inset[side]) positionDiff(side,0);
        const int count=sci(edit,SCI_GETLINECOUNT);
        const int digits=int(std::to_string(view.lineBase[side]+count).size());
        sci(edit,SCI_SETMARGINWIDTHN,0,std::max(px(39),sci(edit,SCI_TEXTWIDTH,STYLE_LINENUMBER,LPARAM("9"))*(digits+1)));
        sci(edit,SCI_SETMARGINTYPEN,0,view.book?SC_MARGIN_RTEXT:SC_MARGIN_NUMBER);
        view.paintedFrom[side]=view.paintedTo[side]=0;
        view.marginFrom[side]=view.marginTo[side]=0;
        sci(edit,SCI_SHOWLINES,0,count-1);
        sci(edit,SCI_MARKERDELETEALL,WPARAM(-1));
        sci(edit,SCI_ANNOTATIONCLEARALL);
        sci(edit,SCI_EOLANNOTATIONCLEARALL);
        sci(edit,SCI_EOLANNOTATIONSETVISIBLE,EOLANNOTATION_STANDARD);
        clearIndicator(edit,activeIndicator);
        clearIndicator(edit,changeIndicator);
        sci(edit,SCI_SETWRAPMODE,view.wrap?SC_WRAP_WORD:SC_WRAP_NONE);
        sci(edit,SCI_SETVIEWWS,view.visible?SCWS_VISIBLEALWAYS:SCWS_INVISIBLE);
        sci(edit,SCI_SETVIEWEOL,view.visible || view.options.compareEol || view.options.mode==DiffMode::Bytes);
        for (size_t i=0;i<std::size(invisible);++i) {
            const auto key=winrt::to_string(invisible[i]);
            if (view.visible) sci(edit,SCI_SETREPRESENTATION,WPARAM(key.c_str()),LPARAM(representations[i]));
            if (!view.visible) sci(edit,SCI_CLEARREPRESENTATION,WPARAM(key.c_str()));
        }
        if (!result || !report->hasText(side)) continue;
        const auto ending=result->ending(side);
        view.format[side]=view.formatted?L"JSON":result->encoding(side)+L"   "+ending;
        if (view.book) view.format[side]+=L"   @"+to_wstring(view.origin[side]);
        if (!result->endings[side].empty()) {
            constexpr int eolModes[]{SC_EOL_CRLF,SC_EOL_LF,SC_EOL_CRLF,SC_EOL_CR};
            sci(edit,SCI_SETEOLMODE,eolModes[result->endings[side][0]]);
        }
    }
    if (!result && !report->cancelled && report->text && report->text->json) {
        const auto& json=*report->text->json;
        if (json.errorSide>=0) {
            const auto edit=diffEdit[json.errorSide];
            const int row=sci(edit,SCI_LINEFROMPOSITION,json.errorPosition);
            sci(edit,SCI_MARKERADDSET,row,(1<<modifiedTint)|(1<<focusMarker));
            const int end=sci(edit,SCI_POSITIONAFTER,json.errorPosition);
            sci(edit,SCI_SETINDICATORCURRENT,activeIndicator);
            if (end>json.errorPosition) sci(edit,SCI_INDICATORFILLRANGE,json.errorPosition,end-json.errorPosition);
            sci(edit,SCI_GOTOPOS,json.errorPosition);
            sci(edit,SCI_SCROLLCARET);
        }
    }
    if (!result || result->changes.empty()) {
        view.current=-1;
        view.drawing=false;
        if (result && view.book) paintDiffRange();
        return refreshReport();
    }
    const auto& rows=result->rows;
    const auto matches=[&](const auto& row) {return row.changed && (!view.category || row.category()==view.category);};
    if (view.category && std::ranges::none_of(rows,matches)) view.category=0;
    int previous=-2;
    for (int i=0;i<int(result->changes.size());++i) {
        const int row=result->changes[i].row;
        if (!matches(rows[row])) continue;
        if (view.formatted || !view.byBlock || row>previous+1) view.navigation.push_back(i);
        previous=row;
    }
    int last[]{-1,-1},padding[2]{},same=0;
    const auto pad=[&](int side) {
        if (last[side]<0 && padding[side] && !result->lines[side].empty()) {
            view.leading[side]=padding[side];
            positionDiff(side,sci(diffEdit[!side],SCI_GETFIRSTVISIBLELINE));
        }
        if (last[side]>=0 && padding[side]) {
            std::string blank(size_t(padding[side]),'\n');
            blank.back()=' ';
            sci(diffEdit[side],SCI_ANNOTATIONSETTEXT,last[side],LPARAM(blank.c_str()));
            sci(diffEdit[side],SCI_ANNOTATIONSETSTYLE,last[side],paddingStyle);
        }
        padding[side]=0;
    };
    const auto collapse=[&](int end) {
        if (!reportFilter || end-same<2*view.context+2) return;
        for (int side=0;side<2;++side) {
            const int first=number(rows[same],side)+view.context;
            const int final=number(rows[end-1],side)-view.context;
            view.folds[side].emplace_back(first,final);
            const auto edit=diffEdit[side];
            sci(edit,SCI_HIDELINES,first,final);
            sci(edit,SCI_MARKERADD,first-1,fold);
            const auto message="  ···  "+std::to_string(final-first+1)+"  ···  ";
            sci(edit,SCI_EOLANNOTATIONSETTEXT,first-1,LPARAM(message.c_str()));
            sci(edit,SCI_EOLANNOTATIONSETSTYLE,first-1,paddingStyle);
        }
    };
    for (int i=0;i<int(rows.size());++i) {
        const auto& row=rows[i];
        const bool changed=matches(row);
        if (changed || row.left<0 || row.right<0) {
            collapse(i);
            same=i+1;
        }
        if (changed) {
            const auto shade=row.moved>=0?RGB(128,115,227):row.left<0?color(1):row.right<0?color(0):RGB(211,145,36);
            const int position=MulDiv(i,10000,int(rows.size()));
            if (view.marks.empty() || view.marks.back().first!=position) view.marks.emplace_back(position,shade);
        }
        if (!view.wrap && row.left>=0 && row.right>=0 && !padding[0] && !padding[1]) {
            last[0]=row.left;
            last[1]=row.right;
            continue;
        }
        int heights[2]{};
        for (int side=0;side<2;++side) {
            const int lineIndex=number(row,side);
            if (lineIndex<0) continue;
            const auto edit=diffEdit[side];
            pad(side);
            last[side]=lineIndex;
            heights[side]=1;
            if (!view.wrap) continue;
            const auto text=result->lines[side][lineIndex];
            const int width=diffBox[side].right-diffBox[side].left-px(94);
            const bool fits=int(text.size())*px(18)<width && text.find(L'\t')==std::wstring_view::npos;
            if (!fits) heights[side]=sci(edit,SCI_WRAPCOUNT,lineIndex);
        }
        padding[0]+=std::max(0,heights[1]-heights[0]);
        padding[1]+=std::max(0,heights[0]-heights[1]);
    }
    collapse(int(rows.size()));
    pad(0);
    pad(1);
    view.drawing=false;
    paintDiffRange();
    const auto& nav=view.navigation;
    const auto target=std::ranges::lower_bound(nav,view.anchor,{},[&](int i) {
        return result->changes[i].part[view.side].start;
    });
    const int selected=view.anchor>=0?(target==nav.end()?nav.back():*target):
        std::binary_search(nav.begin(),nav.end(),view.current)?view.current:nav.front();
    view.anchor=-1;
    selectChange(selected,false);
}

void Window::paintDiffRange() {
    auto& view=diffView;
    const auto& diff=*report->text;
    view.drawing=true;
    for (int side=0;side<2;++side) {
        const auto edit=diffEdit[side];
        const int top=sci(edit,SCI_GETFIRSTVISIBLELINE);
        const int bottom=top+sci(edit,SCI_LINESONSCREEN)+2;
        const int startLine=sci(edit,SCI_DOCLINEFROMVISIBLE,top);
        const int endLine=sci(edit,SCI_DOCLINEFROMVISIBLE,bottom);
        const int count=sci(edit,SCI_GETLINECOUNT);
        const int stop=endLine<0?count:std::min(count,endLine+1);
        if (view.book && (startLine<view.marginFrom[side] || stop>view.marginTo[side])) {
            const int from=std::max(0,startLine-32),to=std::min(count,stop+32);
            for (int i=from;i<to;++i) {
                if (i>=view.marginFrom[side] && i<view.marginTo[side]) continue;
                const auto label=std::to_string(view.lineBase[side]+i+1);
                sci(edit,SCI_MARGINSETTEXT,i,LPARAM(label.c_str()));
                sci(edit,SCI_MARGINSETSTYLE,i,STYLE_LINENUMBER);
            }
            view.marginFrom[side]=from;
            view.marginTo[side]=to;
        }
        const auto& changes=diff.changes;
        if (changes.empty()) continue;
        auto& oldFirst=view.paintedFrom[side];
        auto& oldLast=view.paintedTo[side];
        int first=0,last=int(diff.rows.size());
        if (changes.size()>800) {
            const auto& offsets=diff.positions[side];
            const int pos=sci(edit,SCI_POSITIONFROMLINE,startLine);
            first=std::max(0,int(std::ranges::upper_bound(offsets,pos,{},&TextComparison::Position::editor)-offsets.begin())-1);
            if (stop<count) {
                const int end=sci(edit,SCI_POSITIONFROMLINE,stop);
                last=int(std::ranges::lower_bound(offsets,end,{},&TextComparison::Position::editor)-offsets.begin());
            }
            if (first>=oldFirst && last<=oldLast) continue;
            first=std::max(0,first-48);
            last=std::min(int(diff.rows.size()),last+48);
        }
        if (oldFirst==first && oldLast==last) continue;
        if (view.highlight) sci(edit,SCI_SETINDICATORCURRENT,changeIndicator);
        const auto render=[&](int begin,int end,bool add) {
            if (begin>=end) return;
            auto it=std::ranges::lower_bound(changes,begin,{},&TextComparison::Change::row);
            int previous=-1;
            for (;it!=changes.end() && it->row<end;++it) {
                const auto& row=diff.rows[it->row];
                const int lineIndex=row.number(side);
                if (lineIndex<0 || (view.category && row.category()!=view.category)) continue;
                const int mark=row.moved>=0?movedTint:row.category()==3?modifiedTint:tint;
                if (previous!=it->row && add) sci(edit,SCI_MARKERADDSET,lineIndex,(1<<mark)|(1<<edge));
                if (previous!=it->row && !add) {
                    sci(edit,SCI_MARKERDELETE,lineIndex,mark);
                    sci(edit,SCI_MARKERDELETE,lineIndex,edge);
                }
                previous=it->row;
                const auto& part=it->part[side];
                if (!view.highlight || part.start==part.end) continue;
                if (add) sci(edit,SCI_SETINDICATORVALUE,int(it-changes.begin())+1);
                sci(edit,add?SCI_INDICATORFILLRANGE:SCI_INDICATORCLEARRANGE,part.start,part.end-part.start);
            }
        };
        render(oldFirst,std::min(first,oldLast),false);
        render(std::max(last,oldFirst),oldLast,false);
        render(first,std::min(last,oldFirst),true);
        render(std::max(first,oldLast),last,true);
        oldFirst=first;
        oldLast=last;
    }
    view.drawing=false;
}

void Window::selectChange(int index,bool jump) {
    const auto& diff=*report->text;
    const auto& change=diff.changes[index];
    const auto& row=diff.rows[change.row];
    auto& view=diffView;
    view.current=index;
    if (view.list) {
        const int visible=std::max(1,int(view.listBox.bottom-view.listBox.top-px(78))/px(50));
        const int at=int(std::ranges::lower_bound(view.navigation,index)-view.navigation.begin());
        view.listTop=std::clamp(view.listTop,at-visible+1,at);
    }
    view.page=0;
    view.selectedFrom=-1;
    view.drawing=true;
    for (int side=0;side<2;++side) {
        const auto edit=diffEdit[side];
        const auto& part=change.part[side];
        bool whitespace=false;
        if (part.end>part.start && part.end-part.start<=256) {
            const auto value=reinterpret_cast<const char*>(SendMessageW(edit,SCI_GETRANGEPOINTER,part.start,part.end-part.start));
            const std::string_view token(value,part.end-part.start);
            whitespace=token.find_first_not_of(" \t")==token.npos;
        }
        sci(edit,SCI_SETVIEWWS,view.visible || whitespace?SCWS_VISIBLEALWAYS:SCWS_INVISIBLE);
        const int lineIndex=number(row,side);
        clearIndicator(edit,activeIndicator);
        sci(edit,SCI_MARKERDELETEALL,focusMarker);
        if (lineIndex>=0) sci(edit,SCI_MARKERADD,lineIndex,focusMarker);
        if (part.end>part.start) sci(edit,SCI_INDICATORFILLRANGE,part.start,part.end-part.start);
        if (jump && lineIndex<0 && row.number(!side)>=0) {
            const int top=sci(diffEdit[!side],SCI_VISIBLEFROMDOCLINE,row.number(!side))+view.leading[!side];
            const int first=std::max(0,top-sci(edit,SCI_LINESONSCREEN)/3);
            if (view.leading[side]) positionDiff(side,first);
            sci(edit,SCI_SETFIRSTVISIBLELINE,std::max(0,first-view.leading[side]));
        }
        if (jump && lineIndex>=0) {
            const int position=sci(edit,SCI_VISIBLEFROMDOCLINE,lineIndex);
            sci(edit,SCI_SETFIRSTVISIBLELINE,std::max(0,position-sci(edit,SCI_LINESONSCREEN)/3));
            const int x=sci(edit,SCI_POINTXFROMPOSITION,0,part.start);
            const int width=diffBox[side].right-diffBox[side].left;
            if (!view.wrap && (x<px(72) || x>width-px(50))) {
                const int offset=std::max(0,sci(edit,SCI_GETXOFFSET)+x-width/3);
                sci(edit,SCI_SETSCROLLWIDTH,std::max(sci(edit,SCI_GETSCROLLWIDTH),offset+width));
                sci(edit,SCI_SETXOFFSET,offset);
            }
            sci(edit,SCI_SCROLLRANGE,part.start,part.start);
        }
        const auto columnBase=view.book && lineIndex==0?view.book->starts[view.chapter][side].column:0;
        const auto col=lineIndex<0?0:columnBase+sci(edit,SCI_COUNTCHARACTERS,sci(edit,SCI_POSITIONFROMLINE,lineIndex),part.start)+1;
        const int count=sci(edit,SCI_COUNTCHARACTERS,part.start,part.end);
        auto& infoText=view.detail[side];
        infoText=lineIndex<0?L"—":to_wstring(view.lineBase[side]+lineIndex+1)+L":"+to_wstring(col);
        if (view.formatted) continue;
        infoText+=L"   "+to_wstring(count)+L" "+tr(Text::DiffChars)+L"   "+tr(Text::DiffOffset)+L" "+
            to_wstring(view.origin[side]+part.offset)+L"   "+to_wstring(part.length)+L" "+tr(Text::DiffBytes);
        if (row.moved>=0) infoText+=L"   "+wstring(tr(Text::DiffMoved))+L" ↔ "+to_wstring(diff.rows[row.moved].number(!side)+1);
        if (part.length && part.length<=12) {
            constexpr wchar_t hex[]=L"0123456789ABCDEF";
            infoText+=L"   ";
            for (const BYTE byte:diff.bytes(side,change)) {
                infoText+=L" ";
                infoText+=hex[byte>>4];
                infoText+=hex[byte&15];
            }
        }
    }
    view.drawing=false;
    if (jump) paintDiffRange();
    refreshReport();
}

wstring Window::diffSummary(int index) const {
    const auto& diff=*report->text;
    const auto& change=diff.changes[index];
    const auto& row=diff.rows[change.row];
    const auto snippet=[&](int side) -> wstring {
        const auto& part=change.part[side];
        if (row.number(side)<0 && !part.length) return L"∅";
        if (diff.options.mode==DiffMode::Bytes) {
            const auto& data=diff.files[side]->bytes;
            wstring hex;
            for (int i=0;i<std::min(6,part.length);++i) {
                wchar_t code[4];
                swprintf_s(code,L"%02X",unsigned(BYTE(data[part.offset+i])));
                if (i) hex+=L" ";
                hex+=code;
            }
            if (part.length>6) hex+=L"…";
            return hex.empty()?L"∅":hex;
        }
        if (part.end==part.start) return row.category()==3?L"∅":tr(Text::DiffBlankLine);
        const auto edit=diffEdit[side];
        const auto count=std::min(48,part.end-part.start);
        const auto bytes=reinterpret_cast<const char*>(SendMessageW(edit,SCI_GETRANGEPOINTER,part.start,count));
        int length=count;
        if (length<part.end-part.start) {
            while (length && (sci(edit,SCI_GETCHARAT,part.start+length)&0xc0)==0x80) --length;
        }
        const auto value=winrt::to_hstring(std::string_view(bytes,length));
        if (value==L"\r\n") return L"CRLF";
        if (value==L"\n") return L"LF";
        if (value==L"\r") return L"CR";
        if (value==L"\t") return L"Tab";
        if (value.size() && std::wstring_view(value).find_first_not_of(L" ")==std::wstring_view::npos)
            return L"SP × "+to_wstring(part.length);
        if (value==L"\u00a0") return L"NBSP";
        wstring out;
        for (const auto c:value) {
            if (c==L' ') { out+=L'·'; continue; }
            if (c==L'\t') { out+=L'⇥'; continue; }
            if (c==L'\u00a0') { out+=L"⍽"; continue; }
            if (c==L'\u200b') { out+=L"ZWSP"; continue; }
            out+=c;
        }
        if (length<part.end-part.start) out+=L"…";
        return out;
    };
    return snippet(0)+L"  →  "+snippet(1);
}

void Window::drawDiffList(HDC dc) {
    const auto& box=diffView.listBox;
    const int left=box.left,right=box.right,top=box.top;
    glass(dc,box,Material::Input,1,px(12));
    label(dc,{left+px(12),top,right-px(34),top+px(38)},tr(Text::DiffListTitle),strong,ink);
    button(dc,{right-px(34),top,right,top+px(36)},DiffList,active,0,L"\uE711",L"");
    if (scanning || diffDirty || diffView.current<0 || report->cancelled) return;
    const auto& view=diffView;
    const auto& diff=*report->text;
    const int count=int(view.navigation.size());
    const int visible=std::max(1,int(box.bottom-top-px(78))/px(50));
    const int first=std::min(view.listTop,std::max(0,count-visible));
    const int end=std::min(first+visible,count);
    for (int i=first;i<end;++i) {
        const int index=view.navigation[i];
        const auto& row=diff.rows[diff.changes[index].row];
        const int y=top+px(38+50*(i-first));
        const RECT item{left+px(4),y,right-px(4),y+px(49)};
        const bool selected=index==view.current;
        if (selected || hover==int(hits.size())) glass(dc,item,selected?Material::Active:Material::Hover,1,px(7));
        const auto shade=row.moved>=0?RGB(128,115,227):row.category()==3?RGB(203,137,28):color(row.left<0);
        fill(dc,{left+px(8),y+px(6),left+px(11),y+px(44)},shade);
        const auto location=[&](int side) {
            return row.number(side)<0?L"—":to_wstring(view.lineBase[side]+row.number(side)+1);
        };
        label(dc,{left+px(18),y,right-px(8),y+px(22)},view.formatted?diff.json->paths[index]:location(0)+L"  →  "+location(1),captionFont,muted);
        label(dc,{left+px(18),y+px(20),right-px(8),y+px(47)},diffSummary(index),captionFont,ink);
        hits.push_back({item,DiffSelect,active,index,true});
    }
    if (visible>=count) return;
    const int y=box.bottom-px(37);
    button(dc,{left+px(4),y,left+px(40),box.bottom},DiffListScroll,active,-visible,L"\uE70E",L"",false,first>0);
    button(dc,{right-px(40),y,right-px(4),box.bottom},DiffListScroll,active,visible,L"\uE70D",L"",false,end<count);
    label(dc,{left+px(40),y,right-px(40),box.bottom},to_wstring(first+1)+L"–"+to_wstring(end),captionFont,muted,DT_CENTER);
}

void Window::pasteLarge(int side,wstring value) {
    if (!discardDiff(1u<<side)) return;
    diffView.unsaved|=1u<<side;
    auto inputs=report->inputs;
    Path paths[]{report->root,report->right};
    inputs[side]=std::make_shared<const wstring>(std::move(value));
    paths[side].clear();
    diffView.files[side].reset();
    diffView.source[side].clear();
    if (diffDirty&(1u<<(1-side))) {
        paths[!side].clear();
        diffView.files[!side].reset();
        inputs[!side]=std::make_shared<const wstring>(controlText(diffEdit[!side]));
    }
    KillTimer(hwnd,33);
    diffDirty=0;
    beginReport(std::move(paths[0]),std::move(paths[1]),false,std::move(inputs));
}

void Window::openDiffPage(int page) {
    diffView.anchor=-1;
    beginReport(report->root,report->right,false,report->inputs,page);
}

void Window::drawDiff(HDC dc) {
    const auto& view=diffView;
    const int left=content.left+px(16),right=content.right-px(16);
    const int end=content.right-px(142),middle=(diffBox[0].right+diffBox[1].left)/2;
    const bool narrow=right-left<px(680);
    const bool chosen=report->hasText(0) && report->hasText(1);
    const bool pending=view.book && view.book->preview;
    const bool ready=!scanning && !diffDirty && !report->cancelled && report->issue.empty() && chosen && report->text && !pending;
    const int total=ready?int(view.navigation.size()):0;
    const bool busy=scanning && !diffDirty;
    const int rightTools=end-px(narrow?88:158);
    const int modeWidth=px(narrow?64:94);
    button(dc,{rightTools-modeWidth,px(10),rightTools,px(48)},DiffModeMenu,active,0,L"",
        tr(modes[int(view.options.mode)]),view.options.mode!=DiffMode::Smart);
    if (rightTools-modeWidth-left>px(317))
        button(dc,{rightTools-modeWidth-px(86),px(10),rightTools-modeWidth-px(44),px(48)},DiffList,active,0,L"\uE8FD",L"",view.list);
    if (rightTools-modeWidth-left>px(265))
        button(dc,{rightTools-modeWidth-px(42),px(10),rightTools-modeWidth,px(48)},DiffFind,active,0,L"\uE721",L"",!view.query.empty());
    button(dc,{end-px(narrow?86:156),px(10),end-px(46),px(48)},busy?CancelScan:ScanAgain,active,0,
        scanning?L"\uE711":L"\uE72C",narrow?L"":tr(busy?Text::Stop:Text::DiffAgain),false,scanning || chosen || diffDirty);
    button(dc,{end-px(42),px(10),end,px(48)},DiffMenu,active,0,L"\uE713",L"");
    for (int side=0;side<2;++side) {
        const auto& path=side?report->right:report->root;
        const RECT header{side?middle+px(24):left,px(62),side?right:middle-px(24),px(100)};
        const bool edited=view.unsaved&(1u<<side);
        const auto& name=path.empty()?view.source[side]:path;
        const bool filled=report->hasText(side) || (diffDirty&(1u<<side));
        const int saveWidth=filled && (!view.book || edited)?px(38):0;
        const auto caption=name.empty()?wstring(tr(filled?(side?Text::DiffRight:Text::DiffLeft):
            (side?Text::PickRightFile:Text::PickLeftFile))):name.filename().native();
        button(dc,{header.left,header.top,header.right-saveWidth,header.bottom},side?PickRight:PickRoot,active,0,L"\uE8A5",
            (edited?L"• ":L"")+caption);
        if (saveWidth) button(dc,{header.right-saveWidth,header.top,header.right,header.bottom},DiffSave,active,side,L"\uE792",L"",false,!scanning && (report->inputs[side] || (diffDirty&(1u<<side))));
        const auto& box=diffBox[side];
        glass(dc,box,Material::Input,1,px(12));
        if (GetFocus()==diffEdit[side]) glass(dc,box,Material::Focus,.8f,px(12));
        const RECT footer{box.left,content.bottom,box.right,content.bottom+px(32)};
        if (!diffDirty && !scanning) {
            const wstring value=view.format[side]+L"    "+view.detail[side];
            label(dc,footer,value,captionFont,muted);
            if (ready && !view.formatted) hits.push_back({footer,DiffBytes,active,0,true});
        }
    }
    button(dc,{middle-px(20),px(62),middle+px(20),px(100)},DiffSwap,active,0,L"\uE8AB",L"",false,!scanning);
    const int top=px(106),bottom=px(142);
    const int counterWidth=px(total>9999?116:total>999?96:total>99?78:62);
    const int prev=right-counterWidth-px(72);
    const int controls=prev-px(narrow?100:204);
    if (view.list) drawDiffList(dc);
    if (view.book && !pending && !scanning) {
        const auto& book=*view.book;
        const int y=px(146),h=px(34);
        const int start=right-px(266);
        const auto caption=wstring(tr(Text::DiffPaged))+L"    "+tr(Text::DiffChangedPages)+L" "+to_wstring(book.changed.size());
        label(dc,{left,y,start,y+h},caption,captionFont,muted);
        button(dc,{start,y,start+px(36),y+h},DiffSkip,active,-1,L"\uE892",L"",false,!book.changed.empty());
        button(dc,{start+px(38),y,start+px(74),y+h},DiffChapter,active,-1,L"\uE76B",L"",false,view.chapter>0);
        const RECT counter{start+px(74),y,right-px(74),y+h};
        label(dc,counter,to_wstring(view.chapter+1)+L"/"+to_wstring(book.count()),captionFont,ink,DT_CENTER);
        hits.push_back({counter,DiffOpen,active,0,true});
        button(dc,{right-px(74),y,right-px(38),y+h},DiffChapter,active,1,L"\uE76C",L"",false,view.chapter+1<book.count());
        button(dc,{right-px(36),y,right,y+h},DiffSkip,active,1,L"\uE893",L"",false,!book.changed.empty());
    }
    if (ready && view.formatted) {
        const int y=px(146),h=px(34);
        button(dc,{right-px(116),y,right,y+h},DiffOriginal,active,0,L"\uE72B",tr(Text::JsonOriginal));
        const RECT path{left,y,right-px(160),y+h};
        label(dc,path,total?report->text->json->paths[view.current]:wstring(tr(Text::JsonView)),mono,ink);
        if (total) button(dc,{right-px(158),y,right-px(120),y+h},DiffCopyPath,active,0,L"\uE8C8",L"");
    }
    if (ready && view.details && !view.formatted) drawDiffDetails(dc);
    if (total) {
        const auto& diff=*report->text;
        drawDiffGutter(dc);
        const int counts[]{diff.inserted,diff.removed,diff.modified};
        const Text captions[]{Text::DiffAdded,Text::DiffRemoved,Text::DiffModified};
        constexpr LPCWSTR symbols[]{L"+",L"−",L"~"};
        const COLORREF shades[]{color(1),color(0),ink};
        const int width=std::min(px(narrow?57:102),(controls-left)/3);
        for (int i=0;i<3;++i) {
            const auto title=wstring(narrow?symbols[i]:tr(captions[i]))+L" "+to_wstring(counts[i]);
            const RECT badge{left+i*width,top,left+(i+1)*width,bottom};
            if (view.category==i+1) glass(dc,badge,Material::Active,1,px(8));
            label(dc,badge,title,captionFont,counts[i]?shades[i]:muted,DT_CENTER);
            hits.push_back({badge,DiffKind,active,i+1,counts[i]>0});
        }
        const int endCounts=left+3*width+px(6);
        const auto& opt=diff.options;
        const bool ignored=opt.ignoreCase || opt.ignoreSpace || opt.ignoreBlank || opt.ignoreTrailing;
        if (controls-endCounts>=px(80) && (!view.query.empty() || !(diff.coarse || ignored || (opt.compareEncoding && diff.encodingChanged))))
            label(dc,{endCounts,top,controls,bottom},view.query.empty()?diffSummary(view.current):view.query,captionFont,ink);
        if (controls-endCounts>=px(80) && view.query.empty() && (diff.coarse || ignored || (opt.compareEncoding && diff.encodingChanged)))
            label(dc,{endCounts,top,controls,bottom},tr(diff.coarse?Text::DiffCoarse:ignored?Text::DiffFiltered:Text::DiffFormat),captionFont,muted);
        button(dc,{controls,top,controls+px(100),bottom},FilterReport,active,!reportFilter,reportFilter?L"\uE73E":L"",tr(Text::DiffOnly),reportFilter);
        button(dc,{prev,top,prev+px(36),bottom},LocateItem,active,0,L"\uE70E",L"");
        const auto pos=std::upper_bound(view.navigation.begin(),view.navigation.end(),view.current)-view.navigation.begin();
        const RECT counter{prev+px(36),top,right-px(36),bottom};
        label(dc,counter,to_wstring(pos)+L"/"+to_wstring(total),captionFont,ink,DT_CENTER);
        hits.push_back({counter,DiffBlock,active,0,true});
        button(dc,{right-px(36),top,right,bottom},LocateRight,active,0,L"\uE70D",L"");
        if (!narrow) button(dc,{controls+px(106),top,prev-px(2),bottom},view.formatted?DiffExport:DiffBytes,active,0,L"",tr(view.formatted?Text::DiffExportTitle:Text::DiffDetail));
        const auto& map=view.map;
        const auto edit=diffEdit[view.side];
        const auto& offsets=diff.positions[view.side];
        const auto at=[&](int visible) {
            const int number=sci(edit,SCI_DOCLINEFROMVISIBLE,visible);
            const int pos=sci(edit,SCI_POSITIONFROMLINE,number);
            if (pos<0) return int(diff.rows.size());
            return int(std::ranges::lower_bound(offsets,pos,{},&TextComparison::Position::editor)-offsets.begin());
        };
        const int first=sci(edit,SCI_GETFIRSTVISIBLELINE);
        const int height=map.bottom-map.top;
        const int y1=map.top+MulDiv(at(first),height,int(diff.rows.size()));
        const int y2=map.top+MulDiv(at(first+sci(edit,SCI_LINESONSCREEN)),height,int(diff.rows.size()));
        const RECT viewport{map.left,y1,map.right,std::min(int(map.bottom),std::max(y1+px(9),y2))};
        fill(dc,viewport,mixColor(white,muted,.14f));
        for (const auto& [position,shade]:view.marks) {
            const int y=map.top+MulDiv(position,map.bottom-map.top,10000);
            fill(dc,{map.left,y,map.right,y+px(3)},shade);
        }
        SetDCBrushColor(dc,muted);
        FrameRect(dc,&viewport,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        const int marker=map.top+MulDiv(diff.changes[view.current].row,height,int(diff.rows.size()));
        fill(dc,{map.left-px(2),marker,map.right,marker+px(3)},ink);
        hits.push_back({map,DiffMap,active,0,true});
    }
    if (!total) {
        wstring status;
        if (report->hasText(0)!=report->hasText(1)) status=tr(Text::DiffHint);
        if (pending && chosen) status=tr(Text::DiffPreview);
        if (scanning) {
            status=tr(Text::Reading);
            const auto progress=report->scanned.load();
            if (progress) status=wstring(tr(Text::DiffScanning))+L"   "+to_wstring(progress/(1024*1024))+L" MiB";
        }
        if (diffDirty && view.manual) status=tr(Text::DiffPending);
        if (report->cancelled && !diffDirty) status=tr(Text::ScanStopped);
        if (!scanning && !report->issue.empty()) status=report->issue;
        if (ready) {
            const auto& opt=report->text->options;
            const bool encoding=report->text->encodingChanged;
            status=tr(encoding && opt.compareEncoding?Text::DiffFormat:view.book && !view.book->changed.empty()?Text::DiffPageSame:Text::DiffSame);
            if ((encoding && !opt.compareEncoding) || (!encoding && report->text->ending(0)!=report->text->ending(1)))
                status+=wstring(L"   ·   ")+tr(Text::DiffFormat);
            if (opt.ignoreCase || opt.ignoreSpace || opt.ignoreTrailing || opt.ignoreBlank)
                status+=wstring(L"   ·   ")+tr(Text::DiffFiltered);
        }
        if (ready && view.formatted) status=tr(Text::JsonMatch);
        label(dc,{left,top,right,bottom},status,captionFont,ink);
    }
    hits.push_back({{diffBox[0].right,reportY,diffBox[1].left,diffBox[0].bottom},DiffSplit,active,0,true});
    if (!total) {
        const int center=(reportY+diffBox[0].bottom)/2;
        fill(dc,{middle-1,center-px(17),middle+1,center+px(17)},line);
    }
    fill(dc,{left,content.bottom,right,content.bottom+1},line);
}

void Window::drawDiffGutter(HDC dc) {
    const auto& view=diffView;
    const auto& diff=*report->text;
    const int left=diffBox[0].right,right=diffBox[1].left;
    const int top=reportY+px(7),bottom=diffBox[0].bottom-px(6);
    const int height=sci(diffEdit[0],SCI_TEXTHEIGHT);
    const int activeRow=diff.changes[view.current].row;
    const int saved=SaveDC(dc);
    IntersectClipRect(dc,left,top,right,bottom);
    SelectObject(dc,GetStockObject(NULL_PEN));
    SelectObject(dc,GetStockObject(DC_BRUSH));
    int first=0;
    const int lineIndex=sci(diffEdit[0],SCI_DOCLINEFROMVISIBLE,sci(diffEdit[0],SCI_GETFIRSTVISIBLELINE));
    if (lineIndex>0) {
        const auto& offsets=diff.positions[0];
        const int start=sci(diffEdit[0],SCI_POSITIONFROMLINE,lineIndex);
        first=std::max(0,int(std::ranges::lower_bound(offsets,start,{},&TextComparison::Position::editor)-offsets.begin())-2);
    }
    int arrows=-1;
    const auto begin=std::ranges::lower_bound(diff.changes,first,{},&TextComparison::Change::row);
    int previous=-1;
    for (auto it=begin;it!=diff.changes.end();++it) {
        const int index=it->row;
        if (previous==index) continue;
        previous=index;
        const auto& row=diff.rows[index];
        if (view.category && row.category()!=view.category) continue;
        int y[2]{};
        for (int side=0;side<2;++side) {
            if (row.number(side)<0) continue;
            const auto edit=diffEdit[side];
            const int pos=diff.positions[side][index].editor;
            y[side]=reportY+px(8)+view.inset[side]+sci(edit,SCI_POINTYFROMPOSITION,0,pos);
        }
        if (row.left<0) y[0]=y[1]+height/2;
        if (row.right<0) y[1]=y[0]+height/2;
        if (std::min(y[0],y[1])>bottom) break;
        if (std::max(y[0],y[1])+height<top) continue;
        const int low=y[0]+(row.left<0?0:height),high=y[1]+(row.right<0?0:height);
        const int middle=(left+right)/2;
        const auto shade=row.moved>=0?RGB(128,115,227):row.category()==3?RGB(215,153,42):color(row.left<0);
        SetDCBrushColor(dc,mixColor(white,shade,index==activeRow?.32f:.13f));
        BeginPath(dc);
        MoveToEx(dc,left,y[0],nullptr);
        const POINT upper[]{{middle,y[0]},{middle,y[1]},{right,y[1]}};
        PolyBezierTo(dc,upper,3);
        LineTo(dc,right,high);
        const POINT lower[]{{middle,high},{middle,low},{left,low}};
        PolyBezierTo(dc,lower,3);
        CloseFigure(dc);
        EndPath(dc);
        FillPath(dc);
        if (index==activeRow && bottom-top>=px(60)) arrows=std::clamp((y[0]+low+y[1]+high)/4,top+px(30),bottom-px(30));
    }
    RestoreDC(dc,saved);
    if (arrows<0 || view.book || view.formatted || view.options.mode==DiffMode::Bytes) return;
    glass(dc,{left+px(2),arrows-px(31),right-px(2),arrows+px(31)},Material::Glass,1,px(10));
    button(dc,{left,arrows-px(30),right,arrows},DiffApply,active,1,L"\uE72A",L"");
    button(dc,{left,arrows,right,arrows+px(30)},DiffApply,active,0,L"\uE72B",L"");
}

void Window::drawDiffDetails(HDC dc) {
    auto& view=diffView;
    const auto& diff=*report->text;
    const int top=diffBox[0].bottom+px(6);
    const int right=view.map.right;
    const bool selection=view.selectedFrom>=0 && view.selectedTo>view.selectedFrom;
    const auto* change=view.current<0?nullptr:&diff.changes[view.current];
    const auto& sideBox=diffBox[0];
    const auto width=std::min(sideBox.right-sideBox.left,diffBox[1].right-diffBox[1].left);
    const bool ascii=width>=px(380);
    const int columns=std::clamp((width-px(90))/px(ascii?36:26),2L,16L);
    const int perPage=columns*4;
    int offsets[2]{},lengths[2]{},begin[2]{},end[2]{};
    for (int side=0;side<2;++side) {
        if (selection) {
            if (side!=view.side) continue;
            offsets[side]=diff.convertOffset(side,view.selectedFrom,false);
            lengths[side]=diff.convertOffset(side,view.selectedTo,false)-offsets[side];
            continue;
        }
        if (!change) continue;
        const auto& part=change->part[side];
        begin[side]=part.offset;
        end[side]=part.offset+part.length;
        offsets[side]=part.offset;
        lengths[side]=part.length;
    }
    if (!selection && change && lengths[0]<perPage && lengths[1]<perPage) {
        const int before=std::min({columns/2,begin[0],begin[1]});
        for (int side=0;side<2;++side) {
            offsets[side]-=before;
            const int available=diff.positions[side].back().raw-offsets[side];
            lengths[side]=std::min(available,before+lengths[side]+columns/2);
        }
    }
    const int pages=std::max(1,(std::max(lengths[0],lengths[1])+perPage-1)/perPage);
    view.page=std::clamp(view.page,0,pages-1);
    fill(dc,{sideBox.left,top,right,top+1},line);
    wstring title=tr(selection?Text::DiffSelection:Text::DiffDetail);
    if (selection) title+=L"   "+to_wstring(lengths[view.side])+L" "+tr(Text::DiffBytes);
    label(dc,{sideBox.left,top,right-px(190),top+px(34)},title,strong,ink);
    if (pages>1) {
        button(dc,{right-px(176),top,right-px(140),top+px(34)},DiffPage,active,-1,L"\uE70E",L"",false,view.page>0);
        label(dc,{right-px(140),top,right-px(72),top+px(34)},to_wstring(view.page+1)+L" / "+to_wstring(pages),captionFont,ink,DT_CENTER);
        button(dc,{right-px(72),top,right-px(36),top+px(34)},DiffPage,active,1,L"\uE70D",L"",false,view.page+1<pages);
    }
    button(dc,{right-px(36),top,right,top+px(34)},DiffBytes,active,0,L"\uE711",L"");
    std::string_view page[2];
    for (int side=0;side<2;++side) {
        const int skip=view.page*perPage;
        const int count=std::min(perPage,lengths[side]-skip);
        const auto& box=diffBox[side];
        if (count<=0) {
            label(dc,{box.left,top+px(38),box.right,top+px(60)},L"—",mono,muted);
            continue;
        }
        const int offset=offsets[side]+skip;
        if (diff.files[side]) page[side]=std::string_view(diff.files[side]->bytes).substr(offset,count);
        if (!diff.files[side]) {
            const auto bytes=reinterpret_cast<const char*>(SendMessageW(diffEdit[side],SCI_GETRANGEPOINTER,offset,count));
            page[side]={bytes,size_t(count)};
        }
    }
    for (int side=0;side<2;++side) {
        const auto& box=diffBox[side];
        for (int i=0;i<int(page[side].size());++i) {
            const int y=top+px(36+23*(i/columns));
            wchar_t text[16];
            if (i%columns==0) {
                swprintf_s(text,L"%08llX",static_cast<unsigned long long>(view.origin[side]+offsets[side]+view.page*perPage+i));
                label(dc,{box.left,y,box.left+px(80),y+px(22)},text,mono,muted);
            }
            const int x=box.left+px(80+26*(i%columns));
            const RECT cell{x,y,x+px(24),y+px(22)};
            const int offset=offsets[side]+view.page*perPage+i;
            const bool different=offset>=begin[side] && offset<end[side];
            if (different) fill(dc,cell,mixColor(white,color(side),.16f));
            swprintf_s(text,L"%02X",unsigned(BYTE(page[side][i])));
            label(dc,cell,text,mono,different?color(side):ink,DT_CENTER);
            if (ascii) {
                const int column=box.left+px(88+26*columns+10*(i%columns));
                const auto byte=BYTE(page[side][i]);
                label(dc,{column,y,column+px(10),y+px(22)},wstring(1,byte>=32 && byte<=126?byte:L'·'),
                    mono,different?color(side):muted,DT_CENTER);
            }
        }
    }
}

void Window::diffCommand(Command action,int index) {
    auto& view=diffView;
    if (action==DiffMenu) return diffMenu(0);
    if (action==DiffOriginal) return diffMenu(30);
    if (action==DiffExport) return exportDiff();
    if (action==DiffCopyPath && view.current>=0 && view.formatted) {
        const auto path=winrt::to_string(report->text->json->paths[view.current]);
        sci(diffEdit[view.side],SCI_COPYTEXT,path.size(),LPARAM(path.c_str()));
        return;
    }
    if (action==DiffCopyPath) return;
    if (action==DiffList) {
        view.list=!view.list;
        layoutDiff();
        if (!scanning && !diffDirty && view.current>=0) return selectChange(view.current,false);
        return refreshReport();
    }
    if (action==DiffListScroll && !scanning) {
        const int visible=std::max(1,int(view.listBox.bottom-view.listBox.top-px(78))/px(50));
        view.listTop=std::clamp(view.listTop+index,0,std::max(0,int(view.navigation.size())-visible));
        return refreshReport();
    }
    if (!scanning && view.book) {
        if (action==DiffChapter) return openDiffPage(view.chapter+index);
        if (action==DiffOpen) {
            const auto input=prompt(hwnd,tr(Text::DiffLocal),to_wstring(view.chapter+1));
            const int page=_wtoi(input.c_str());
            if (page>0 && page<=view.book->count()) openDiffPage(page-1);
            return;
        }
        if (action==DiffSkip && !view.book->changed.empty()) {
            const auto& pages=view.book->changed;
            const auto next=std::ranges::upper_bound(pages,view.chapter);
            const auto prior=std::ranges::lower_bound(pages,view.chapter);
            if (index>0) return openDiffPage(next==pages.end()?pages.front():*next);
            return openDiffPage(prior==pages.begin()?pages.back():prior[-1]);
        }
    }
    if (action==DiffModeMenu) {
        Popup menu;
        for (int i=0;i<int(std::size(modes));++i) menu.add(30+i,tr(modes[i]),L"",L"",int(view.options.mode)==i);
        POINT point;
        GetCursorPos(&point);
        return openMenu(std::move(menu),point,DiffMenu);
    }
    if (action==DiffBytes) {
        view.details=!view.details;
        view.page=0;
        layoutDiff();
        return refreshReport();
    }
    if (action==DiffPage) {
        view.page+=index;
        return refreshReport();
    }
    if (action==DiffSave) return saveDiff(index);
    if (action==DiffFind) return findDiff(true);
    if (action==DiffJump) return jumpDiff(prompt(hwnd,tr(Text::DiffGo),L""));
    if (action==DiffBlock) return diffMenu(11);
    if (action==DiffApply) return mergeDiff(index,view.byBlock?1:0);
    if (action==DiffSwap) {
        if (scanning) return;
        std::swap(diffEdit[0],diffEdit[1]);
        std::swap(view.files[0],view.files[1]);
        std::swap(view.source[0],view.source[1]);
        std::swap(report->inputs[0],report->inputs[1]);
        std::swap(report->root,report->right);
        view.side=1-view.side;
        view.unsaved=(view.unsaved>>1)|((view.unsaved&1)<<1);
        diffDirty=(diffDirty>>1)|((diffDirty&1)<<1);
        compareEdits();
        return layoutDiff();
    }
    if (scanning || diffDirty || !report->text || report->cancelled) return;
    const auto& diff=*report->text;
    const auto& nav=view.navigation;
    const int count=int(nav.size());
    if (!count) return;
    if (action==DiffSelect) return selectChange(index,true);
    if (action==DiffKind) {
        view.category=view.category==index?0:index;
        applyDiff();
        return selectChange(view.current,true);
    }
    if (action==FilterReport) {
        reportFilter=index;
        applyDiff();
        return selectChange(view.current,true);
    }
    if (action==DiffMap) {
        POINT point;
        GetCursorPos(&point);
        ScreenToClient(hwnd,&point);
        const auto& map=view.map;
        const int row=MulDiv(point.y-map.top,int(diff.rows.size()),map.bottom-map.top);
        const auto at=[&](int i){return diff.changes[i].row;};
        auto pos=std::ranges::lower_bound(nav,row,{},at);
        if (pos!=nav.begin() && (pos==nav.end() || row-at(pos[-1])<at(*pos)-row)) --pos;
        return selectChange(*pos,true);
    }
    const auto next=std::upper_bound(nav.begin(),nav.end(),view.current);
    const int current=std::max(0,int(next-nav.begin())-1);
    const int step=action==LocateItem?-1:1;
    selectChange(nav[(current+count+step)%count],true);
}

void Window::diffMenu(int choice) {
    auto& view=diffView;
    auto& opt=view.options;
    struct Item { Text title; bool* flag; };
    const Item items[]{
        {Text::DiffCase,&opt.ignoreCase},{Text::DiffTrailing,&opt.ignoreTrailing},
        {Text::DiffSpace,&opt.ignoreSpace},{Text::DiffBlank,&opt.ignoreBlank},
        {Text::DiffEol,&opt.compareEol},{Text::DiffEncoding,&opt.compareEncoding},
        {Text::DiffInline,&view.highlight},{Text::DiffSync,&view.linked},
        {Text::WordWrap,&view.wrap},{Text::DiffInvisible,&view.visible},
        {Text::DiffByBlock,&view.byBlock},{Text::DiffManual,&view.manual}
    };
    constexpr int copy=20,copyLine=21,copyAll=22;
    if (!choice) {
        Popup menu;
        auto& mode=menu.group(tr(Text::DiffMode),L"\uE8AB");
        for (int i=0;i<int(std::size(modes));++i) mode.add(30+i,tr(modes[i]),L"",L"",int(opt.mode)==i);
        if (opt.mode!=DiffMode::Bytes && opt.mode!=DiffMode::Json) {
            auto& rules=menu.group(tr(Text::DiffIgnore),L"\uE71C");
            for (int i=0;i<6;++i) rules.add(i+1,tr(items[i].title),L"",L"",*items[i].flag);
        }
        auto& display=menu.group(tr(Text::DiffDisplay),L"\uE7F4");
        for (int i=6;i<11;++i) display.add(i+1,tr(items[i].title),L"",L"",*items[i].flag);
        auto& context=display.group(tr(Text::DiffContext),L"");
        for (int i=0;i<4;++i) context.add(40+i,to_wstring(contexts[i]),L"",L"",view.context==contexts[i]);
        menu.add(12,tr(Text::DiffManual),L"\uE72C",L"F5",view.manual);
        menu.divider();
        menu.add(50,tr(Text::DiffFind),L"\uE721",L"Ctrl+F");
        auto& scope=menu.group(tr(Text::DiffFindIn),L"");
        const Text areas[]{Text::DiffBoth,Text::DiffCurrent,Text::DiffOnly};
        for (int i=0;i<3;++i) scope.add(51+i,tr(areas[i]),L"",L"",view.searchScope==i);
        if (!view.query.empty()) menu.add(54,tr(Text::DiffClearSearch),L"",L"Esc");
        menu.add(55,tr(Text::DiffGo),L"\uE751",L"Ctrl+G");
        if (!view.formatted) menu.add(56,tr(Text::DiffDetail),L"\uE943",L"",view.details);
        menu.add(58,tr(Text::DiffListTitle),L"\uE8FD",L"",view.list);
        if (!view.book || (view.unsaved&(1u<<view.side))) menu.add(57,tr(view.formatted?Text::JsonSaveSource:Text::DiffSaveAs),L"\uE792",L"Ctrl+S");
        if (view.current>=0 && !scanning && !diffDirty) {
            menu.add(59,tr(view.book?Text::DiffPageExport:Text::DiffExportTitle),L"\uEDE1");
            if (view.formatted) menu.add(66,tr(Text::JsonCopyPath),L"\uE8C8");
            menu.divider();
            if (!view.book && !view.formatted && opt.mode!=DiffMode::Bytes) {
                for (int side:{1,0}) {
                    auto& apply=menu.group(tr(side?Text::DiffTakeLeft:Text::DiffTakeRight),side?L"\uE72A":L"\uE72B");
                    apply.add(60+side,tr(Text::DiffPiece),L"",side?L"Alt+→":L"Alt+←");
                    apply.add(62+side,tr(Text::DiffChunk),L"",side?L"Alt+Shift+→":L"Alt+Shift+←");
                    apply.add(64+side,tr(Text::DiffEvery),L"");
                }
            }
            auto& clips=menu.group(tr(Text::DiffCopied),L"\uE8C8");
            clips.add(copy,tr(Text::DiffCopy),L"");
            clips.add(copyLine,tr(Text::DiffCopyLine),L"");
            clips.add(copyAll,tr(Text::DiffCopyAll),L"");
        }
        POINT point;
        GetCursorPos(&point);
        return openMenu(std::move(menu),point,DiffMenu);
    }
    if (choice==59) return exportDiff();
    if (choice==66) return diffCommand(DiffCopyPath,0);
    if (choice>=60) return mergeDiff(choice%2,(choice-60)/2);
    if (choice==58) return diffCommand(DiffList,0);
    if (choice==57) return saveDiff(view.side);
    if (choice==56) return diffCommand(DiffBytes,0);
    if (choice==55) return diffCommand(DiffJump,0);
    if (choice==54) {view.query.clear();return refreshReport();}
    if (choice>=51) {view.searchScope=choice-51;return;}
    if (choice==50) return findDiff(true);
    if (choice<copy || choice>=30) {
        if (choice>=40) view.context=contexts[choice-40];
        if (choice>=30 && choice<40) {
            opt.mode=DiffMode(choice-30);
            if (opt.mode==DiffMode::Json) {
                view.details=false;
                view.category=0;
                if (content.right-content.left>=px(900)) view.list=true;
                layoutDiff();
            }
            if (opt.mode==DiffMode::Bytes && !view.details) diffCommand(DiffBytes,0);
        }
        if (choice<copy) {
            auto& flag=*items[choice-1].flag;
            flag=!flag;
        }
        diffSettings=view;
        if (!data.empty() && !liveWindows.empty()) saveSettings(L"diffOptions");
        if (choice==12 && view.manual) {
            KillTimer(hwnd,33);
            return refreshReport();
        }
        if (choice<=6 || (choice>=30 && choice<40) || diffDirty) return compareEdits();
        if (!scanning) applyDiff();
        if (choice==9 && view.wrap) SetTimer(hwnd,34,120,nullptr);
        return;
    }
    if (view.current<0 || scanning || diffDirty) return;
    const auto& diff=*report->text;
    const auto& current=diff.changes[view.current];
    const auto& row=diff.rows[current.row];
    const int side=number(row,view.side)<0?1-view.side:view.side;
    wstring text;
    if (choice==copyAll) {
        for (const auto& pair:diff.rows) {
            if (!pair.changed) continue;
            for (int pane=0;pane<2;++pane) {
                const int lineIndex=number(pair,pane);
                if (lineIndex<0) continue;
                text+=pane?L"+ ":L"- ";
                text+=diff.lines[pane][lineIndex];
                text+=L"\r\n";
            }
        }
    }
    if (choice==copyLine && number(row,side)>=0) text=diff.lines[side][number(row,side)];
    if (choice==copy) {
        const auto& part=current.part[side];
        const int pane=part.length?side:1-side;
        const auto& range=current.part[pane];
        if (range.end>range.start) sci(diffEdit[pane],SCI_COPYRANGE,range.start,range.end);
        return;
    }
    const auto utf8=winrt::to_string(text);
    sci(diffEdit[side],SCI_COPYTEXT,utf8.size(),LPARAM(utf8.c_str()));
}

void Window::mergeDiff(int target,int scope) {
    auto& view=diffView;
    if (scanning || diffDirty || view.book || view.formatted || view.current<0 || view.options.mode==DiffMode::Bytes) return;
    const auto& diff=*report->text;
    const auto& change=diff.changes[view.current];
    const int source=1-target;
    int first=change.row,last=first+1;
    if (scope==1) {
        while (first && diff.rows[first-1].changed) --first;
        while (last<int(diff.rows.size()) && diff.rows[last].changed) ++last;
    }
    const auto destination=diffEdit[target];
    int from=change.part[target].start,to=change.part[target].end;
    std::string replacement;
    if (!scope && diff.rows[first].category()==3) {
        const auto& part=change.part[source];
        const auto edit=diffEdit[source];
        if (part.end>part.start) {
            const auto bytes=SendMessageW(edit,SCI_GETRANGEPOINTER,part.start,part.end-part.start);
            replacement.assign(reinterpret_cast<const char*>(bytes),part.end-part.start);
        }
    }
    if (scope || diff.rows[first].category()!=3) {
        // Join logical lines so an insertion or deletion at EOF owns exactly one separator.
        constexpr std::wstring_view breaks[]{L"",L"\n",L"\r\n",L"\r"};
        const auto& endings=diff.endings[target];
        const int fallback=endings.empty()?0:endings.front();
        const int sourceBreak=diff.endings[source].empty()?0:diff.endings[source].front();
        const int separator=fallback?fallback:sourceBreak?sourceBreak:2;
        wstring merged;
        int previous=-1;
        for (int i=0;i<int(diff.rows.size());++i) {
            const auto& row=diff.rows[i];
            const bool take=row.changed && (scope==2 || (i>=first && i<last));
            const int side=take?source:target;
            const int index=row.number(side);
            if (index<0) continue;
            const int ending=diff.endings[side][index];
            if (previous>=0) merged+=breaks[previous?previous:separator];
            merged+=diff.lines[side][index];
            previous=ending;
            if (!take || diff.options.compareEol) continue;
            const int old=row.number(target);
            if (old>=0 && endings[old]) previous=endings[old];
            if (old<0 && fallback) previous=fallback;
        }
        replacement=winrt::to_string(merged);
        const int length=sci(destination,SCI_GETLENGTH);
        const auto buffer=SendMessageW(destination,SCI_GETCHARACTERPOINTER,0,0);
        const std::string_view original(reinterpret_cast<const char*>(buffer),length);
        if (replacement==original) return;
        from=0;
        while (from<length && from<int(replacement.size()) && original[from]==replacement[from]) ++from;
        while (from>0 && from<length && (BYTE(original[from])&0xc0)==0x80) --from;
        to=length;
        int end=int(replacement.size());
        while (to>from && end>from && original[to-1]==replacement[end-1]) { --to; --end; }
        while (to<length && (BYTE(original[to])&0xc0)==0x80) { ++to; ++end; }
        replacement=replacement.substr(from,end-from);
    }
    if (sci(destination,SCI_GETLENGTH)-(to-from)+replacement.size()>TextComparison::maxBytes)
        return showError(hwnd,tr(Text::DiffLimit));
    SetFocus(destination);
    sci(destination,SCI_BEGINUNDOACTION);
    sci(destination,SCI_SETTARGETRANGE,from,to);
    sci(destination,SCI_REPLACETARGET,replacement.size(),LPARAM(replacement.data()));
    sci(destination,SCI_ENDUNDOACTION);
    sci(destination,SCI_GOTOPOS,from+replacement.size());
    diffDirty|=1u<<target;
    compareEdits();
}

void Window::exportDiff() {
    if (scanning || diffDirty || diffView.current<0) return;
    const auto& view=diffView;
    const auto& diff=*report->text;
    const bool patch=!view.book && diff.options.mode!=DiffMode::Bytes &&
        !std::ranges::count(diff.endings[0],3) && !std::ranges::count(diff.endings[1],3);
    wstring filter;
    for (const auto item:{L"HTML (*.html)",L"*.html",L"TXT (*.txt)",L"*.txt"}) {
        filter+=item;
        filter+=L'\0';
    }
    if (patch) {
        filter+=tr(Text::DiffPatch);
        if (view.formatted) filter+=L" · "+wstring(tr(Text::DiffPatchNote));
        filter+=L" (*.diff)";
        filter+=L'\0';
        filter+=L"*.diff";
        filter+=L'\0';
    }
    wchar_t name[32768]=L"Wclar";
    OPENFILENAMEW picker{sizeof(picker)};
    picker.hwndOwner=hwnd;
    picker.lpstrTitle=tr(view.book?Text::DiffPageExport:Text::DiffExportTitle);
    picker.lpstrFilter=filter.c_str();
    picker.nFilterIndex=1;
    picker.lpstrDefExt=L"html";
    picker.lpstrFile=name;
    picker.nMaxFile=ARRAYSIZE(name);
    picker.Flags=OFN_NOCHANGEDIR|OFN_PATHMUSTEXIST|OFN_OVERWRITEPROMPT|OFN_EXPLORER;
    if (!GetSaveFileNameW(&picker)) return;
    const Path file=name;
    const auto extension=lower(file.extension().native());
    const int format=extension==L".txt"?1:patch && extension==L".diff"?2:int(picker.nFilterIndex)-1;
    const auto title=[&](int side) {
        const auto& source=view.source[side];
        wstring label=source.empty()?tr(side?Text::DiffRight:Text::DiffLeft):source.filename().native();
        if (format!=2 && view.book) label+=L"  @"+to_wstring(view.origin[side]);
        if (format==2 && view.formatted) label+=L".formatted.json";
        return label;
    };
    ++shellWorkers;
    std::thread([owner=hwnd,job=report,file,format,left=title(0),right=title(1)] {
        const auto output=job->text->diffReport(format,left,right);
        auto issue=new wstring;
        if (!storeFile(file,output)) *issue=wstring(tr(Text::WriteError))+file.native();
        PostMessageW(owner,FileActionDone,0,LPARAM(issue));
    }).detach();
}

void Window::saveDiff(int side) {
    const bool dirty=(diffDirty&(1u<<side))!=0;
    if (scanning || (!dirty && !report->inputs[side])) return;
    if (diffView.book && !(diffView.unsaved&(1u<<side))) return;
    auto& view=diffView;
    const auto& path=view.source[side];
    wchar_t name[32768]{};
    const auto directory=path.parent_path();
    if (!path.empty()) wcscpy_s(name,path.filename().c_str());
    OPENFILENAMEW picker{sizeof(picker)};
    picker.hwndOwner=hwnd;
    picker.lpstrTitle=tr(view.formatted?Text::JsonSaveSource:side?Text::DiffSaveRight:Text::DiffSaveLeft);
    picker.lpstrInitialDir=directory.c_str();
    picker.lpstrFile=name;
    picker.nMaxFile=ARRAYSIZE(name);
    picker.Flags=OFN_NOCHANGEDIR|OFN_PATHMUSTEXIST|OFN_OVERWRITEPROMPT|OFN_EXPLORER;
    if (!GetSaveFileNameW(&picker)) return;
    auto inputs=report->inputs;
    Path paths[]{report->root,report->right};
    for (int pane=0;pane<2;++pane) {
        if (!(diffDirty&(1u<<pane))) continue;
        inputs[pane]=std::make_shared<const wstring>(controlText(diffEdit[pane]));
        paths[pane].clear();
    }
    auto& file=view.files[side];
    auto output=file;
    if (dirty || paths[side].empty()) {
        auto bytes=TextComparison::encode(*inputs[side],file.get());
        if (!bytes) {
            if (MessageBoxW(hwnd,tr(Text::DiffEncodingLoss),L"Wclar",MB_ICONQUESTION|MB_YESNO)!=IDYES) return;
            output=std::make_shared<TextComparison::File>(winrt::to_string(*inputs[side]));
        }
        if (bytes) output=std::make_shared<TextComparison::File>(
            std::move(*bytes),file?file->code:CP_UTF8,file?file->bom:0);
    }
    if (!storeFile(name,output->bytes)) return showError(hwnd,wstring(tr(Text::WriteError))+name);
    file=std::move(output);
    paths[side]=name;
    view.source[side]=name;
    diffDirty=0;
    KillTimer(hwnd,33);
    if (view.formatted) jsonView(false);
    sci(diffEdit[side],SCI_SETSAVEPOINT);
    view.unsaved&=~(1u<<side);
    beginReport(std::move(paths[0]),std::move(paths[1]),false,std::move(inputs));
}

void Window::findDiff(bool promptUser,bool reverse) {
    auto& view=diffView;
    if (promptUser) {
        const auto value=prompt(hwnd,tr(Text::DiffFind),view.query);
        if (value.empty()) return;
        view.query=value;
        refreshReport();
    }
    if (view.query.empty()) return;
    const auto needle=winrt::to_string(view.query);
    const int primary=view.side;
    const int cursor=sci(diffEdit[primary],reverse?SCI_GETSELECTIONSTART:SCI_GETSELECTIONEND);
    for (int pass=0;pass<3;++pass) {
        if (pass==1 && view.searchScope==1) continue;
        const int side=pass==1?1-primary:primary;
        const auto edit=diffEdit[side];
        const int size=sci(edit,SCI_GETLENGTH);
        const int start=pass==0 && !reverse?cursor:0;
        const int stop=pass==0 && reverse?cursor:size;
        const auto buffer=SendMessageW(edit,SCI_GETCHARACTERPOINTER,0,0);
        const std::string_view bytes(reinterpret_cast<const char*>(buffer),size);
        int found=-1,selected=-1;
        const auto match=[&](int begin,int end) {
            begin=std::max(begin,start);
            end=std::min(end,stop);
            if (end<=begin) return false;
            const auto range=bytes.substr(begin,end-begin);
            const auto at=reverse?range.rfind(needle):range.find(needle);
            if (at==std::string_view::npos) return false;
            found=begin+int(at);
            return true;
        };
        if (view.searchScope!=2) match(0,size);
        if (view.searchScope==2 && !diffDirty && !scanning && report->text && !report->cancelled && report->issue.empty()) {
            const auto& diff=*report->text;
            const int count=int(diff.changes.size());
            for (int n=0;n<count;++n) {
                const int index=reverse?count-1-n:n;
                const auto& change=diff.changes[index];
                if (view.category && diff.rows[change.row].category()!=view.category) continue;
                const auto& part=change.part[side];
                if (!match(part.start,part.end)) continue;
                selected=index;
                break;
            }
        }
        if (found<0) continue;
        if (selected>=0) selectChange(selected,true);
        const int row=sci(edit,SCI_LINEFROMPOSITION,found);
        if (!sci(edit,SCI_GETLINEVISIBLE,row)) diffCommand(FilterReport,0);
        SetFocus(edit);
        sci(edit,SCI_SETSEL,found,found+needle.size());
        sci(edit,SCI_SCROLLRANGE,found,found+needle.size());
        return;
    }
    showError(hwnd,tr(Text::NoMatch));
}

void Window::jumpDiff(const wstring& location) {
    if (location.empty()) return;
    const int side=diffView.side;
    const auto edit=diffEdit[side];
    const bool bytes=location.front()==L'@';
    const auto start=location.c_str()+int(bytes);
    wchar_t* end{};
    const auto requested=wcstoll(start,&end,10);
    if (start==end || requested<0) return showError(hwnd,tr(Text::DiffBadPosition));
    auto column=!bytes && *end==L':'?wcstoll(end+1,&end,10):1;
    if (*end || column<=0) return showError(hwnd,tr(Text::DiffBadPosition));
    auto local=requested;
    if (diffView.book && !diffView.book->preview && !scanning && (bytes || requested>0)) {
        const auto& starts=diffView.book->starts;
        const auto address=[&](const DiffBook::Start& offset) {
            const auto& at=offset[side];
            return bytes?std::pair{at.raw,Bytes(0)}:std::pair{at.line,at.column};
        };
        const auto target=std::pair{Bytes(requested-!bytes),Bytes(column-1)};
        if (target>address(starts.back())) return showError(hwnd,tr(Text::DiffBadPosition));
        const auto found=std::ranges::upper_bound(starts,target,{},address);
        const int page=std::min(diffView.book->count()-1,int(found-starts.begin())-1);
        if (page!=diffView.chapter) {
            diffView.jump=location;
            return openDiffPage(page);
        }
        local-=address(starts[page]).first;
        if (!bytes && local==1) column-=starts[page][side].column;
    }
    if (local>INT_MAX || column>INT_MAX) return showError(hwnd,tr(Text::DiffBadPosition));
    const int value=int(local);
    int pos=-1;
    if (bytes && !*end && !diffDirty && !scanning && report->text && !report->cancelled) {
        const auto& diff=*report->text;
        if (!diff.positions[side].empty() && value<=diff.positions[side].back().raw)
            pos=diff.convertOffset(side,value,true);
        if (pos>=0 && !diff.files[side]) {
            while (pos>0 && (sci(edit,SCI_GETCHARAT,pos)&0xc0)==0x80) --pos;
        }
    }
    if (!bytes && value>=1 && value<=sci(edit,SCI_GETLINECOUNT)) {
        const int begin=sci(edit,SCI_POSITIONFROMLINE,value-1);
        const int stop=sci(edit,SCI_GETLINEENDPOSITION,value-1);
        if (!*end && column>0 && column-1<=sci(edit,SCI_COUNTCHARACTERS,begin,stop))
            pos=sci(edit,SCI_POSITIONRELATIVE,begin,column-1);
    }
    if (pos<0) return showError(hwnd,tr(Text::DiffBadPosition));
    if (!sci(edit,SCI_GETLINEVISIBLE,sci(edit,SCI_LINEFROMPOSITION,pos))) diffCommand(FilterReport,0);
    SetFocus(edit);
    sci(edit,SCI_GOTOPOS,pos);
}
