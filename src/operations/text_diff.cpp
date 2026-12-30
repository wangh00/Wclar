#include "analysis.h"
#include <cwctype>
#include <winrt/base.h>

namespace {
using View=std::wstring_view;
using Change=TextComparison::Change;
constexpr View eols[]{L"",L"\n",L"\r\n",L"\r"};
constexpr LPCWSTR names[]{L"",L"LF",L"CRLF",L"CR"};

int similarity(View a,View b) {
    if (a==b) return 100;
    const auto start=a.find_first_not_of(L" \t"),other=b.find_first_not_of(L" \t");
    if (start==View::npos || other==View::npos) return 0;
    a.remove_prefix(start);
    b.remove_prefix(other);
    const auto length=std::min(a.size(),b.size());
    size_t prefix=0,suffix=0;
    while (prefix<length && a[prefix]==b[prefix]) ++prefix;
    while (prefix+suffix<length && a[a.size()-1-suffix]==b[b.size()-1-suffix]) ++suffix;
    const auto key=a.find_first_of(L":=");
    const int bonus=key!=View::npos && key<prefix?40:0;
    return std::min(99,bonus+int(160*(prefix+suffix)/(a.size()+b.size())));
}

bool continuation(View text,int i) {
    if (i==0 || i==int(text.size())) return false;
    const wchar_t c=text[i];
    return IS_LOW_SURROGATE(c) || (c>=0x300 && c<=0x36f) || (c>=0xfe00 && c<=0xfe0f)
        || c==0x200d || text[i-1]==0x200d || (c==0xd83c && i+1<int(text.size()) &&
            text[i+1]>=0xdffb && text[i+1]<=0xdfff);
}

struct Line {
    View original;
    wstring normalized;
    vector<int> columns;
    View key;
    Line(View value,const DiffOptions& options):original(value),key(value) {
        if (options.ignoreTrailing) key=key.substr(0,key.find_last_not_of(L" \t")+1);
        if (!options.ignoreSpace && !options.ignoreCase) return;
        normalized.reserve(key.size());
        for (int i=0;i<int(key.size());++i) {
            const auto c=key[i];
            if (options.ignoreSpace && iswspace(c)) continue;
            if (options.ignoreSpace) columns.push_back(i);
            normalized.push_back(c);
        }
        if (options.ignoreCase) CharLowerBuffW(normalized.data(),DWORD(normalized.size()));
        key=normalized;
    }
    int column(int i) const {
        if (columns.empty()) return i;
        return i==int(columns.size())?columns.back()+1:columns[i];
    }
};

// Trace only the active diagonals. Bound memory even for unrelated minified lines.
using Match=std::pair<int,int>;
template<class T>
bool myers(T a,T b,vector<Match>& matches,const std::atomic_bool& cancelled,int& budget) {
    const int n=int(a.size()),m=int(b.size());
    const int limit=std::min(n+m,192);
    if (abs(n-m)>limit) return false;
    vector<vector<int>> trace;
    vector<int> reach(limit*2+3);
    const int middle=limit+1;
    for (int d=0;d<=limit && !cancelled;++d) {
        if (d>16) {
            if (budget<d) return false;
            budget-=d;
        }
        trace.push_back(reach);
        for (int k=-d;k<=d;k+=2) {
            const int index=middle+k;
            const bool down=k==-d || (k!=d && reach[index-1]<reach[index+1]);
            int x=down?reach[index+1]:reach[index-1]+1;
            int y=x-k;
            while (x<n && y<m && a[x]==b[y]) { ++x; ++y; }
            reach[index]=x;
            if (x<n || y<m) continue;
            for (int depth=d;depth>0;--depth) {
                const auto& before=trace[depth];
                const int delta=x-y;
                const int offset=middle+delta;
                const bool insert=delta==-depth || (delta!=depth && before[offset-1]<before[offset+1]);
                const int previous=delta+(insert?1:-1);
                const int px=before[middle+previous],py=px-previous;
                while (x>px && y>py) matches.emplace_back(--x,--y);
                x=px;
                y=py;
            }
            std::reverse(matches.begin(),matches.end());
            return true;
        }
    }
    return false;
}

struct InlineDiff {
    TextComparison& result;
    const std::atomic_bool& cancelled;
    int row;
    const Line& left;
    const Line& right;

    void emit(int x,int y,int endX,int endY) {
        const auto a=left.key,b=right.key;
        while (x>0 && continuation(a,x)) --x;
        while (y>0 && continuation(b,y)) --y;
        while (endX<int(a.size()) && continuation(a,endX)) ++endX;
        while (endY<int(b.size()) && continuation(b,endY)) ++endY;
        Change change{row,{{left.column(x),left.column(endX)},{right.column(y),right.column(endY)}}};
        auto& changes=result.changes;
        if (!changes.empty() && changes.back().row==row) {
            auto& prev=changes.back();
            const int gap=change.part[0].from-prev.part[0].to;
            const auto between=left.original.substr(prev.part[0].to,size_t(std::max(0,gap)));
            const int otherGap=change.part[1].from-prev.part[1].to;
            const bool shortWord=result.options.mode==DiffMode::Smart && gap==1 && otherGap==1 && iswalpha(between[0]) && between[0]<128;
            if (gap<=0 || otherGap<=0 || shortWord) {
                for (int side=0;side<2;++side)
                    prev.part[side].to=std::max(prev.part[side].to,change.part[side].to);
                return;
            }
        }
        changes.push_back(change);
    }

    void compare(int x,int y,int stopX,int stopY,int depth=0) {
        const auto a=left.key,b=right.key;
        while (x<stopX && y<stopY && a[x]==b[y]) { ++x; ++y; }
        while (x<stopX && y<stopY && a[stopX-1]==b[stopY-1]) { --stopX; --stopY; }
        if (cancelled || (x==stopX && y==stopY)) return;
        if (x==stopX || y==stopY) return emit(x,y,stopX,stopY);
        const auto first=a.substr(x,stopX-x),second=b.substr(y,stopY-y);
        // Split large edits around a shared interior run before using the bounded trace.
        const size_t length=std::min(first.size(),second.size());
        if (length>256 && depth<16) {
            const size_t width=length>4096?48:16;
            for (const int step:{2,1,3,4}) {
                const auto at=first.size()*step/5;
                const auto block=first.substr(at,width);
                const auto match=second.substr(std::min(at,second.size()),width)==block?at:second.find(block);
                if (match==View::npos) continue;
                compare(x,y,x+int(at),y+int(match),depth+1);
                return compare(x+int(at+width),y+int(match+width),stopX,stopY,depth+1);
            }
        }
        vector<Match> matches;
        if (!myers(first,second,matches,cancelled,result.traceBudget)) {
            result.coarse=true;
            return emit(x,y,stopX,stopY);
        }
        const int baseX=x,baseY=y;
        for (const auto& [i,j]:matches) {
            if (x<baseX+i || y<baseY+j) emit(x,y,baseX+i,baseY+j);
            x=baseX+i+1;
            y=baseY+j+1;
        }
        if (x<stopX || y<stopY) emit(x,y,stopX,stopY);
    }
};
}

void TextComparison::pairLines(int left,int right,int stopLeft,int stopRight,const std::atomic_bool& cancelled) {
    const int n=stopLeft-left,m=stopRight-right;
    if (size_t(n)*m>16384) {
        // Unique field names make stable anchors even when every value changed.
        const auto key=[](View line) {
            const auto start=line.find_first_not_of(L" \t");
            const auto end=line.find_first_of(L":=",start);
            return end==View::npos || end==start?View{}:line.substr(start,end-start);
        };
        std::unordered_map<View,int> fields;
        for (int j=right;j<stopRight;++j) {
            const auto field=key(lines[1][j]);
            if (!field.empty() && !fields.emplace(field,j).second) fields[field]=-1;
        }
        int previous=right-1;
        for (int i=left;i<stopLeft && !cancelled;++i) {
            const auto found=fields.find(key(lines[0][i]));
            if (found==fields.end() || found->second<=previous) continue;
            const int j=found->second;
            if (size_t(i-left)*(j-right)>16384) continue;
            if (left<i || right<j) pairLines(left,right,i,j,cancelled);
            rows.push_back({i,j,lines[0][i]!=lines[1][j]});
            left=i+1;
            right=j+1;
            previous=j;
        }
        while (left<stopLeft && right<stopRight && !cancelled) {
            const auto a=lines[0][left],b=lines[1][right];
            if (stopRight-right>stopLeft-left && similarity(a,lines[1][right+1])>similarity(a,b)) {
                rows.push_back({-1,right++,true});
                continue;
            }
            if (stopLeft-left>stopRight-right && similarity(lines[0][left+1],b)>similarity(a,b)) {
                rows.push_back({left++,-1,true});
                continue;
            }
            rows.push_back({left++,right++,a!=b});
        }
        while (left<stopLeft) rows.push_back({left++,-1,true});
        while (right<stopRight) rows.push_back({-1,right++,true});
        return;
    }
    const int width=m+1;
    vector<int> scores((n+1)*width);
    vector<char> choices(scores.size());
    for (int i=1;i<=n && !cancelled;++i) {
        for (int j=1;j<=m;++j) {
            const int here=i*width+j;
            const int weight=similarity(lines[0][left+i-1],lines[1][right+j-1]);
            const int pair=scores[here-width-1]+weight-20;
            const auto best=std::max(scores[here-1],scores[here-width]);
            choices[here]=pair>best?'=':scores[here-1]>=scores[here-width]?'+':'-';
            scores[here]=std::max(pair,best);
        }
    }
    if (cancelled) return;
    const auto first=rows.size();
    while (stopLeft>left || stopRight>right) {
        const auto choice=choices[(stopLeft-left)*width+stopRight-right];
        if (stopLeft==left || choice=='+') {
            rows.push_back({-1,--stopRight,true});
            continue;
        }
        if (stopRight==right || choice=='-') {
            rows.push_back({--stopLeft,-1,true});
            continue;
        }
        --stopLeft;
        --stopRight;
        rows.push_back({stopLeft,stopRight,lines[0][stopLeft]!=lines[1][stopRight]});
    }
    std::reverse(rows.begin()+first,rows.end());
}

wstring TextComparison::encoding(int side) const {
    if (!files[side]) return L"UTF-8";
    const auto code=files[side]->code;
    if (code==CP_UTF8) return files[side]->bom?L"UTF-8 BOM":L"UTF-8";
    if (code==54936) return L"GB18030";
    if (code==1200 || code==1201)
        return wstring(code==1200?L"UTF-16 LE":L"UTF-16 BE")+(files[side]->bom?L" BOM":L"");
    return L"CP"+to_wstring(code);
}

wstring TextComparison::ending(int side) const {
    int kind=0;
    for (const auto eol:endings[side]) {
        if (!eol) continue;
        if (kind && kind!=eol) return tr(Text::DiffMixed);
        kind=eol;
    }
    return names[kind];
}

std::string TextComparison::bytes(int side,const Change& change) const {
    const auto& part=change.part[side];
    if (files[side]) return files[side]->bytes.substr(part.offset,part.length);
    if (!part.length) return {};
    const auto& row=rows[change.row];
    const int line=side?row.right:row.left;
    if (change.eol) return winrt::to_string(eols[endings[side][line]]);
    return winrt::to_string(lines[side][line].substr(part.from,part.to-part.from));
}

void TextComparison::refine(const std::atomic_bool& cancelled,const TextComparison* previous) {
    const bool rawMode=options.mode==DiffMode::Bytes;
    const bool reuse=previous && previous->options==options && !previous->coarse && !rawMode;
    size_t prior=0;
    inserted=removed=modified=0;
    encodingChanged=encoding(0)!=encoding(1);
    for (int index=0;index<int(rows.size()) && !cancelled;++index) {
        auto& row=rows[index];
        if (rawMode) continue;
        const auto a=row.left<0?View{}:lines[0][row.left];
        const auto b=row.right<0?View{}:lines[1][row.right];
        const auto before=changes.size();
        if (row.left<0 || row.right<0) {
            row.changed=!options.ignoreBlank || (row.left<0?b:a).find_first_not_of(L" \t")!=View::npos;
            if (!row.changed) continue;
            Change change{index,{{0,int(a.size())},{0,int(b.size())}}};
            if (a.empty() && b.empty()) {
                const int side=row.left<0;
                const int number=side?row.right:row.left;
                change.eol=true;
                change.part[side].to=int(eols[endings[side][number]].size());
            }
            changes.push_back(change);
            inserted+=row.left<0;
            removed+=row.right<0;
            continue;
        }
        if (reuse && row.changed && index<int(previous->rows.size())) {
            const auto& old=previous->rows[index];
            if (old.left>=0 && old.right>=0 && a==previous->lines[0][old.left] && b==previous->lines[1][old.right] &&
                endings[0][row.left]==previous->endings[0][old.left] && endings[1][row.right]==previous->endings[1][old.right]) {
                while (prior<previous->changes.size() && previous->changes[prior].row<index) ++prior;
                while (prior<previous->changes.size() && previous->changes[prior].row==index)
                    changes.push_back(previous->changes[prior++]);
                row.changed=changes.size()!=before;
                modified+=row.changed;
                continue;
            }
        }
        if (row.changed) {
            const Line left(a,options),right(b,options);
            if (before<250000) InlineDiff{*this,cancelled,index,left,right}.compare(0,0,int(left.key.size()),int(right.key.size()));
            if (before>=250000 || changes.size()-before>4096) {
                changes.resize(before);
                changes.push_back({index,{{0,int(a.size())},{0,int(b.size())}}});
                coarse=true;
            }
        }
        if (options.compareEol && endings[0][row.left]!=endings[1][row.right]) {
            Change change{index,{},true};
            for (int side=0;side<2;++side) {
                const int line=side?row.right:row.left;
                const int start=int(lines[side][line].size());
                change.part[side]={start,start+int(eols[endings[side][line]].size())};
            }
            changes.push_back(change);
        }
        row.changed=changes.size()!=before;
        modified+=row.changed;
    }

    indexChanges(cancelled);
    if (cancelled) return;
    if (rawMode) compareBytes(cancelled);
    if (!inserted || !removed) return;
    std::unordered_map<View,int> deleted;
    for (int i=0;i<int(rows.size());++i) {
        const auto& row=rows[i];
        if (!row.changed || row.left<0 || row.right>=0) continue;
        const auto text=lines[0][row.left];
        if (text.size()>=4 && !deleted.emplace(text,i).second) deleted[text]=-1;
    }
    for (int i=0;i<int(rows.size());++i) {
        auto& row=rows[i];
        if (!row.changed || row.left>=0 || row.right<0) continue;
        const auto match=deleted.find(lines[1][row.right]);
        if (match==deleted.end() || match->second<0) continue;
        row.moved=match->second;
        rows[row.moved].moved=i;
        deleted.erase(match);
    }
}

void TextComparison::indexChanges(const std::atomic_bool& cancelled) {
    // Scintilla uses UTF-8 offsets. Advance through the original byte stream separately.
    for (int side=0;side<2 && !cancelled;++side) {
        auto& offsets=positions[side];
        offsets.reserve(rows.size()+1);
        const auto& file=files[side];
        const auto code=file?file->code:CP_UTF8;
        int raw=file?file->bom:0,editor=0;
        size_t current=0;
        const auto advance=[&](View text) {
            if (text.empty()) return;
            const int count=WideCharToMultiByte(CP_UTF8,0,text.data(),int(text.size()),nullptr,0,nullptr,nullptr);
            editor+=count;
            if (code==CP_UTF8) { raw+=count; return; }
            if (code==1200 || code==1201) { raw+=int(text.size())*2; return; }
            for (const auto c:text) {
                if (IS_LOW_SURROGATE(c)) continue;
                const auto first=BYTE(file->bytes[raw]);
                if (code==54936 && first>=0x81 && first<=0xfe) {
                    const auto next=file->bytes[raw+1];
                    raw+=next>='0' && next<='9'?4:2;
                    continue;
                }
                raw+=IsDBCSLeadByteEx(code,first)?2:1;
            }
        };
        for (int index=0;index<int(rows.size()) && !cancelled;++index) {
            offsets.push_back({editor,raw});
            const int line=side?rows[index].right:rows[index].left;
            const auto value=line<0?View{}:lines[side][line];
            const auto eol=line<0?View{}:eols[endings[side][line]];
            int cursor=0;
            while (current<changes.size() && changes[current].row==index) {
                auto& change=changes[current++];
                auto& part=change.part[side];
                advance(value.substr(cursor,part.from-cursor));
                part.start=editor;
                part.offset=raw;
                advance(change.eol?eol:value.substr(part.from,part.to-part.from));
                part.end=editor;
                part.length=raw-part.offset;
                cursor=part.to;
            }
            if (cursor<=int(value.size())) {
                advance(value.substr(cursor));
                advance(eol);
            }
        }
        offsets.push_back({editor,raw});
    }
}

std::optional<std::string> TextComparison::encode(View text,const File* format) {
    if (!format) return winrt::to_string(text);
    std::string bytes=format->bytes.substr(0,format->bom);
    if (text.empty()) return bytes;
    const auto code=format->code;
    if (code==1200 || code==1201) {
        bytes.append(reinterpret_cast<const char*>(text.data()),text.size()*2);
        if (code==1201) {
            for (size_t i=format->bom;i<bytes.size();i+=2) std::swap(bytes[i],bytes[i+1]);
        }
        return bytes;
    }
    if (code==CP_UTF8) return bytes+winrt::to_string(text);
    BOOL replaced=FALSE;
    const auto flags=code==54936?WC_ERR_INVALID_CHARS:WC_NO_BEST_FIT_CHARS;
    BOOL* lossy=code==54936?nullptr:&replaced;
    const int length=WideCharToMultiByte(code,flags,text.data(),int(text.size()),nullptr,0,nullptr,lossy);
    if (!length || replaced) return std::nullopt;
    bytes.resize(format->bom+length);
    if (!WideCharToMultiByte(code,flags,text.data(),int(text.size()),bytes.data()+format->bom,length,nullptr,lossy) || replaced)
        return std::nullopt;
    return bytes;
}

int TextComparison::convertOffset(int side,int position,bool toEditor,bool roundUp,Cursor* resume) const {
    const auto& file=files[side];
    if (!file) return position;
    if (file->code==CP_UTF8) {
        if (!toEditor) return position+file->bom;
        position=std::max(position,file->bom);
        while (position<int(file->bytes.size()) && (BYTE(file->bytes[position])&0xc0)==0x80)
            position+=roundUp?1:-1;
        return position-file->bom;
    }
    const auto& offsets=positions[side];
    const auto field=toEditor?&Position::raw:&Position::editor;
    const auto found=std::ranges::upper_bound(offsets,position,{},field);
    if (found==offsets.begin()) return 0;
    const int index=int(found-offsets.begin())-1;
    auto cursor=offsets[index];
    if (cursor.*field==position || index==int(rows.size())) return toEditor?cursor.editor:cursor.raw;
    const int line=rows[index].number(side);
    const auto text=lines[side][line];
    const auto ending=eols[endings[side][line]];
    const View full(text.data(),text.size()+ending.size());
    int column=0;
    if (resume && resume->pos.raw>=cursor.raw && resume->pos.raw<=position) {
        column=resume->column;
        cursor=resume->pos;
    }
    for (;column<int(full.size());++column) {
        const auto c=full[column];
        if (IS_LOW_SURROGATE(c)) continue;
        const auto before=cursor;
        cursor.editor+=c<128?1:c<2048?2:IS_HIGH_SURROGATE(c)?4:3;
        const BYTE lead=BYTE(file->bytes[cursor.raw]);
        if (file->code==1200 || file->code==1201) cursor.raw+=IS_HIGH_SURROGATE(c)?4:2;
        if (file->code==54936) cursor.raw+=lead<0x81 || lead>0xfe?1:IS_HIGH_SURROGATE(c) ||
            (file->bytes[cursor.raw+1]>='0' && file->bytes[cursor.raw+1]<='9')?4:2;
        if (file->code!=1200 && file->code!=1201 && file->code!=54936)
            cursor.raw+=IsDBCSLeadByteEx(file->code,lead)?2:1;
        if (cursor.*field<position) continue;
        if (resume) *resume={before,column};
        const auto boundary=roundUp || cursor.*field==position?cursor:before;
        return toEditor?boundary.editor:boundary.raw;
    }
    return toEditor?cursor.editor:cursor.raw;
}

void TextComparison::compareBytes(const std::atomic_bool& cancelled) {
    if (rows.empty() && files[0]->bytes!=files[1]->bytes) {
        rows.push_back({-1,-1,true});
        for (auto& offsets:positions) offsets.push_back(offsets.front());
    }
    for (int i=0;i<int(rows.size()) && !cancelled;++i) {
        auto& row=rows[i];
        const auto start=changes.size();
        const auto run=[&](int side) {
            const auto& offsets=positions[side];
            const int from=i?offsets[i].raw:0;
            return std::string_view(files[side]->bytes).substr(from,offsets[i+1].raw-from);
        };
        const auto left=run(0),right=run(1);
        Cursor resume[2]{};
        const auto emit=[&](int x,int y,int endX,int endY) {
            Change change{i,{}};
            for (int side=0;side<2;++side) {
                auto& part=change.part[side];
                part.offset=(i?positions[side][i].raw:0)+(side?y:x);
                part.length=side?endY-y:endX-x;
                part.start=convertOffset(side,part.offset,true,false,&resume[side]);
                part.end=convertOffset(side,part.offset+part.length,true,part.length>0,&resume[side]);
            }
            changes.push_back(change);
        };
        const auto compare=[&](auto&& self,int x,int y,int endX,int endY,int depth)->void {
            while (x<endX && y<endY && left[x]==right[y]) { ++x; ++y; }
            while (x<endX && y<endY && left[endX-1]==right[endY-1]) { --endX; --endY; }
            if (cancelled || (x==endX && y==endY)) return;
            if (x==endX || y==endY) return emit(x,y,endX,endY);
            if (depth<14 && std::min(endX-x,endY-y)>512) {
                const int mid=x+(endX-x)/2;
                const auto key=left.substr(mid,32);
                const auto other=right.substr(y,endY-y);
                const auto p=other.substr(std::min(size_t(mid-x),other.size()),32)==key?size_t(mid-x):other.find(key);
                if (p!=std::string_view::npos) {
                    self(self,x,y,mid,y+int(p),depth+1);
                    return self(self,mid+32,y+int(p)+32,endX,endY,depth+1);
                }
            }
            vector<Match> matches;
            if (!myers(left.substr(x,endX-x),right.substr(y,endY-y),matches,cancelled,traceBudget)) {
                coarse=true;
                return emit(x,y,endX,endY);
            }
            const int baseX=x,baseY=y;
            for (const auto& [a,b]:matches) {
                if (x<baseX+a || y<baseY+b) emit(x,y,baseX+a,baseY+b);
                x=baseX+a+1;
                y=baseY+b+1;
            }
            if (x<endX || y<endY) emit(x,y,endX,endY);
        };
        if (start<250000 || left==right) compare(compare,0,0,int(left.size()),int(right.size()),0);
        if ((start>=250000 && left!=right) || changes.size()-start>4096) {
            changes.resize(start);
            emit(0,0,int(left.size()),int(right.size()));
            coarse=true;
        }
        row.changed=start!=changes.size();
        if (!row.changed) continue;
        if (row.left<0 && row.right>=0) ++inserted;
        if (row.right<0 && row.left>=0) ++removed;
        if ((row.left<0)==(row.right<0)) ++modified;
    }
}
