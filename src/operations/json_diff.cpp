#include "analysis.h"
#include <winrt/base.h>

namespace {
using View=std::wstring_view;

struct Value {
    View key,raw;
    wstring field,decoded;
    vector<Value> children;
};

// Numbers stay decimal so neighbouring 64-bit identifiers cannot round to the same double.
wstring decimal(View token) {
    const auto marker=token.find_first_of(L"eE");
    auto mantissa=token.substr(0,marker);
    const bool negative=mantissa.front()==L'-';
    if (negative) mantissa.remove_prefix(1);
    long long exponent=0;
    if (marker!=View::npos) {
        auto digits=token.substr(marker+1);
        const bool minus=digits.front()==L'-';
        if (minus || digits.front()==L'+') digits.remove_prefix(1);
        for (const auto c:digits) {
            if (exponent>10000000000000000LL) return wstring(token);
            exponent=10*exponent+(c-L'0');
        }
        if (minus) exponent=-exponent;
    }
    wstring significant(mantissa);
    const auto dot=significant.find(L'.');
    if (dot!=View::npos) {
        exponent-=static_cast<long long>(significant.size()-dot-1);
        significant.erase(dot,1);
    }
    significant.erase(0,significant.find_first_not_of(L'0'));
    if (significant.empty()) return L"0";
    while (significant.back()==L'0') {
        significant.pop_back();
        ++exponent;
    }
    return (negative?L"-":L"")+significant+L"e"+to_wstring(exponent);
}

struct Parser {
    View source;
    const std::atomic_bool& cancelled;
    size_t at=0;
    int nodes=0;
    Text error=Text::JsonInvalid;

    wchar_t peek() const { return at<source.size()?source[at]:0; }
    bool take(wchar_t c) {
        if (peek()!=c) return false;
        ++at;
        return true;
    }
    void spaces() {
        while (peek()==L' ' || peek()==L'\t' || peek()==L'\n' || peek()==L'\r') ++at;
    }
    bool digits() {
        const auto start=at;
        while (peek()>=L'0' && peek()<=L'9') ++at;
        return at!=start;
    }
    bool quoted(wstring& decoded) {
        if (!take(L'"')) return false;
        while (peek()>=32) {
            if (take(L'"')) return true;
            if (!take(L'\\')) {
                decoded+=source[at++];
                continue;
            }
            if (take(L'u')) {
                int value=0;
                for (int i=0;i<4;++i) {
                    const auto c=peek();
                    const bool numeric=c>=L'0' && c<=L'9';
                    if (!numeric && !((c>=L'a' && c<=L'f') || (c>=L'A' && c<=L'F'))) return false;
                    const int digit=numeric?c-L'0':(c|32)-L'a'+10;
                    value=16*value+digit;
                    ++at;
                }
                decoded+=wchar_t(value);
                continue;
            }
            const auto escape=View(L"\"\\/bfnrt").find(peek());
            if (escape==View::npos) return false;
            decoded+=L"\"\\/\b\f\n\r\t"[escape];
            ++at;
        }
        return false;
    }
    bool parse(Value& result,int depth=0) {
        if (cancelled) return false;
        if (++nodes>160000 || depth>128) {
            error=Text::JsonLimit;
            return false;
        }
        spaces();
        const auto start=at;
        const auto kind=peek();
        if (kind==L'{' || kind==L'[') {
            const bool object=kind==L'{';
            const auto close=object?L'}':L']';
            ++at;
            spaces();
            if (!take(close)) {
                for (;;) {
                    auto& child=result.children.emplace_back();
                    if (object) {
                        const auto key=at;
                        if (!quoted(child.field)) return false;
                        child.key=source.substr(key,at-key);
                        spaces();
                        if (!take(L':')) return false;
                    }
                    if (!parse(child,depth+1)) return false;
                    spaces();
                    if (take(close)) break;
                    if (!take(L',')) return false;
                    spaces();
                }
                if (object) {
                    auto& members=result.children;
                    std::ranges::sort(members,{},&Value::field);
                    for (size_t i=1;i<members.size();++i) {
                        if (members[i-1].field!=members[i].field) continue;
                        at=std::max(members[i-1].key.data(),members[i].key.data())-source.data();
                        error=Text::JsonDuplicate;
                        return false;
                    }
                }
            }
            result.raw=source.substr(start,at-start);
            return true;
        }
        if (kind==L'"') {
            if (!quoted(result.decoded)) return false;
            result.raw=source.substr(start,at-start);
            return true;
        }
        for (const View literal:{L"true",L"false",L"null"}) {
            if (!source.substr(at).starts_with(literal)) continue;
            result.raw=literal;
            at+=literal.size();
            return true;
        }
        take(L'-');
        if (!take(L'0') && !digits()) return false;
        if (take(L'.') && !digits()) return false;
        if (take(L'e') || take(L'E')) {
            if (!take(L'-')) take(L'+');
            if (!digits()) return false;
        }
        result.raw=source.substr(start,at-start);
        result.decoded=decimal(result.raw);
        return true;
    }
};

bool same(const Value& left,const Value& right) {
    if (left.raw==right.raw) return true;
    const auto kind=left.raw.front();
    if (kind==L'{' || kind==L'[') {
        if (kind!=right.raw.front() || left.children.size()!=right.children.size()) return false;
        for (size_t i=0;i<left.children.size();++i) {
            const auto& a=left.children[i];
            const auto& b=right.children[i];
            if (a.field!=b.field || !same(a,b)) return false;
        }
        return true;
    }
    if (kind==L'"') return right.raw.front()==L'"' && left.decoded==right.decoded;
    return !left.decoded.empty() && right.raw.front()!=L'"' && left.decoded==right.decoded;
}

struct JsonView {
    TextComparison& diff;
    const std::atomic_bool& cancelled;
    int line[2]{};
    size_t pathSize=0;
    wstring path=L"$";

    bool render(const Value* left,const Value* right,int depth,bool commaLeft,bool commaRight) {
        if (cancelled || diff.rows.size()>=199999 || pathSize>TextComparison::maxBytes) return false;
        const Value* nodes[]{left,right};
        const bool comma[]{commaLeft,commaRight};
        const auto kind=(left?left:right)->raw.front();
        const bool group=left && right && (kind==L'{' || kind==L'[') && right->raw.front()==kind;
        const bool changed=!group && (!left || !right || !same(*left,*right));
        TextComparison::Change change{int(diff.rows.size()),{}};
        diff.rows.push_back({left?line[0]++:-1,right?line[1]++:-1,changed});
        for (int side=0;side<2;++side) {
            if (!nodes[side]) continue;
            auto& out=diff.json->formatted[side];
            if (!out.empty()) out+=L'\n';
            const auto start=out.size();
            out.append(depth*2,L' ');
            const auto& node=*nodes[side];
            if (!node.key.empty()) {
                out+=node.key;
                out+=L": ";
            }
            auto& part=change.part[side];
            part.from=int(out.size()-start);
            if (group) out+=kind;
            if (!group) {
                for (const wchar_t c:node.raw) if (c!=L'\r' && c!=L'\n') out+=c;
            }
            part.to=int(out.size()-start);
            if (!group && comma[side]) out+=L',';
            if (out.size()>TextComparison::maxBytes || out.size()-start>512*1024) return false;
        }
        if (changed) {
            diff.changes.push_back(change);
            diff.json->paths.push_back(path);
            pathSize+=path.size();
            diff.inserted+=!left;
            diff.removed+=!right;
            diff.modified+=left && right;
        }
        if (!group) return true;
        const auto& a=left->children;
        const auto& b=right->children;
        size_t i=0,j=0,suffix=0;
        if (kind==L'[' && a.size()!=b.size()) {
            while (suffix<std::min(a.size(),b.size()) && same(a[a.size()-1-suffix],b[b.size()-1-suffix])) ++suffix;
        }
        while (i<a.size() || j<b.size()) {
            const auto saved=path.size();
            const Value* x=i<a.size()?&a[i]:nullptr;
            const Value* y=j<b.size()?&b[j]:nullptr;
            if (kind==L'{') {
                if (x && y && x->field<y->field) y=nullptr;
                if (x && y && y->field<x->field) x=nullptr;
                const auto& member=x?*x:*y;
                const auto& name=member.field;
                const bool simple=!name.empty() && !(name[0]>=L'0' && name[0]<=L'9') &&
                    std::ranges::all_of(name,[](wchar_t c){return iswalnum(c) || c==L'_';});
                if (simple) path+=L"."+name;
                if (!simple) path+=L"["+wstring(member.key)+L"]";
            }
            if (kind==L'[') {
                if (i==a.size()-suffix && j<b.size()-suffix) x=nullptr;
                if (j==b.size()-suffix && i<a.size()-suffix) y=nullptr;
                path+=L"["+to_wstring(y?j:i)+L"]";
            }
            if (x) ++i;
            if (y) ++j;
            if (!render(x,y,depth+1,i<a.size(),j<b.size())) return false;
            path.resize(saved);
        }
        diff.rows.push_back({line[0]++,line[1]++,false});
        for (int side=0;side<2;++side) {
            auto& out=diff.json->formatted[side];
            out+=L'\n';
            out.append(depth*2,L' ');
            out+=kind==L'{'?L'}':L']';
            if (comma[side]) out+=L',';
        }
        return true;
    }
};
}

void TextComparison::compareJson(const Inputs& inputs,const std::atomic_bool& cancelled,wstring& issue) {
    json=std::make_unique<Json>();
    Value roots[2];
    for (int side=0;side<2;++side) {
        const auto& input=inputs[side]?*inputs[side]:*content[side];
        Parser parser{input,cancelled};
        const bool parsed=parser.parse(roots[side]);
        if (parsed) parser.spaces();
        if (cancelled) return;
        if (parsed && parser.at==input.size()) continue;
        if (parser.error==Text::JsonLimit) {
            issue=tr(parser.error);
            return;
        }
        int number=1,column=1;
        for (size_t i=0;i<parser.at;++i) {
            if (input[i]==L'\r' || input[i]==L'\n') {
                if (input[i]!=L'\n' || !i || input[i-1]!=L'\r') ++number;
                column=1;
                continue;
            }
            column+=!IS_LOW_SURROGATE(input[i]);
        }
        json->errorSide=side;
        json->errorPosition=WideCharToMultiByte(CP_UTF8,0,input.data(),int(parser.at),nullptr,0,nullptr,nullptr);
        issue=wstring(tr(side?Text::DiffRight:Text::DiffLeft))+L"   "+to_wstring(number)+L":"+
            to_wstring(column)+L"   "+tr(parser.error);
        return;
    }
    JsonView view{*this,cancelled};
    if (!view.render(&roots[0],&roots[1],0,false,false)) {
        issue=tr(Text::JsonLimit);
        return;
    }
    for (int side=0;side<2;++side) {
        if (split(side,json->formatted[side],cancelled)!=Text::Completed) {
            issue=tr(Text::JsonLimit);
            return;
        }
    }
    json->sources=std::move(files);
    indexChanges(cancelled);
}

std::string TextComparison::diffReport(int format,View left,View right) const {
    if (format==2) {
        // Unified diff needs actual lines, including punctuation and final newline changes.
        std::string out="--- a/"+winrt::to_string(left)+"\n+++ b/"+winrt::to_string(right)+"\n";
        const auto exists=[&](int side,int index) {
            return index>=0 && (!lines[side][index].empty() || endings[side][index]);
        };
        const auto changed=[&](const Row& row) {
            if (!exists(0,row.left)) return exists(1,row.right);
            if (!exists(1,row.right)) return true;
            return lines[0][row.left]!=lines[1][row.right] || endings[0][row.left]!=endings[1][row.right];
        };
        const auto emit=[&](char sign,int side,int index) {
            if (!exists(side,index)) return;
            out+=sign;
            out+=winrt::to_string(lines[side][index]);
            const int ending=endings[side][index];
            if (ending==2 || ending==3) out+='\r';
            out+='\n';
            if (!ending) out+="\\ No newline at end of file\n";
        };
        int position[2]{};
        const int count=int(rows.size());
        bool written=false;
        for (int first=0;first<count;) {
            int next=first;
            while (next<count && !changed(rows[next])) ++next;
            if (next==count) break;
            const int start=std::max(first,next-3);
            int end=next+1;
            for (int i=end;i<count && i<end+6;++i) if (changed(rows[i])) end=i+1;
            end=std::min(end+3,count);
            out+="@@";
            for (int side=0;side<2;++side) {
                for (int i=first;i<start;++i) position[side]+=exists(side,rows[i].number(side));
                int length=0;
                for (int i=start;i<end;++i) length+=exists(side,rows[i].number(side));
                out+=side?" +":" -";
                out+=std::to_string(position[side]+int(length>0))+","+std::to_string(length);
                position[side]+=length;
            }
            out+=" @@\n";
            written=true;
            for (int i=start;i<end;) {
                if (!changed(rows[i])) {
                    emit(' ',0,rows[i++].left);
                    continue;
                }
                const int from=i;
                while (i<end && changed(rows[i])) emit('-',0,rows[i++].left);
                for (int j=from;j<i;++j) emit('+',1,rows[j].right);
            }
            first=end;
        }
        if (!written) out.clear();
        return out;
    }

    const bool html=format==0;
    std::string out=html?"<!doctype html><meta charset=utf-8><title>Wclar</title>"
        "<style>body{font:15px system-ui;margin:3%}table{border-collapse:collapse;width:100%;table-layout:fixed}"
        "td,th{text-align:left;padding:9px;vertical-align:top;white-space:pre-wrap;overflow-wrap:anywhere;border-bottom:1px solid #ddd}"
        "th{background:#edf1f5}td{font:14px Consolas,monospace}td:nth-child(2){background:#fff1ef}td:last-child{background:#edf9f1}</style>"
        "<table>":"\xef\xbb\xbf";
    const auto cell=[&](View value,bool title=false) {
        const auto utf8=winrt::to_string(value);
        if (!html) { out+=utf8; return; }
        out+=title?"<th>":"<td>";
        for (char c:utf8) {
            if (c=='&') {out+="&amp;";continue;}
            if (c=='<') {out+="&lt;";continue;}
            if (c=='>') {out+="&gt;";continue;}
            out+=c;
        }
        out+=title?"</th>":"</td>";
    };
    if (html) out+="<tr>";
    cell(json?L"JSONPath":tr(Text::DiffAt),true);
    if (!html) out+="\t";
    cell(left,true);
    if (!html) out+="\t";
    cell(right,true);
    out+=html?"</tr>":"\r\n";
    int previous=-1;
    for (size_t i=0;i<changes.size();++i) {
        const auto& change=changes[i];
        const auto& row=rows[change.row];
        if (options.mode!=DiffMode::Bytes && change.row==previous) continue;
        previous=change.row;
        if (html) out+="<tr>";
        const auto location=[&](int side) {
            if (options.mode==DiffMode::Bytes) return L"@"+to_wstring(change.part[side].offset);
            return row.number(side)<0?wstring(L"—"):to_wstring(row.number(side)+1);
        };
        cell(json?json->paths[i]:location(0)+L" → "+location(1));
        for (int side=0;side<2;++side) {
            if (!html) out+=side?"\r\n+ ":"\r\n- ";
            if (options.mode==DiffMode::Bytes) {
                wstring hex;
                constexpr wchar_t alphabet[]=L"0123456789ABCDEF";
                for (BYTE c:bytes(side,change)) {
                    hex+=alphabet[c>>4];
                    hex+=alphabet[c&15];
                    hex+=L' ';
                }
                cell(hex);
                continue;
            }
            const auto index=row.number(side);
            if (index<0) {cell(L"∅");continue;}
            const auto value=lines[side][index];
            const auto& part=change.part[side];
            if (json) {cell(value.substr(part.from,part.to-part.from));continue;}
            if (options.compareEol || value.empty()) {
                constexpr LPCWSTR names[]{L"EOF",L"LF",L"CRLF",L"CR"};
                cell(wstring(value)+L"  ["+names[endings[side][index]]+L"]");
                continue;
            }
            cell(value);
        }
        out+=html?"</tr>":"\r\n";
    }
    if (html) out+="</table>";
    return out;
}
