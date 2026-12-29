#include "index.h"
#include "ids.h"
#include <regex>
#include <chrono>
#include <cmath>
#include <bit>
#if defined(_M_X64) || defined(_M_IX86)
#include <emmintrin.h>
#endif

namespace {
struct Characters {
    wchar_t folded[65536];
    char initials[65536]{};
    const char* syllables[65536]{};
    BYTE alternate[65536]{};
    struct Reading { wchar_t ch; const char* text; };
    static constexpr Reading readings[]{
        {0,nullptr},{L'辟',"bi"},{L'泊',"bo"},{L'长',"chang"},{L'匙',"chi"},{L'脯',"fu"},
        {L'蛤',"ge"},{L'槛',"jian"},{L'咯',"ka"},{L'咳',"ke"},{L'埔',"pu"},{L'茄',"qie"},
        {L'伺',"si"},{L'厦',"xia"},{L'畜',"xu"},{L'吁',"yu"},{L'曾',"zeng"},{L'轧',"zha"},
        {L'長',"chang"},{L'檻',"jian"},{L'廈',"xia"},{L'軋',"zha"},{L'重',"chong"},
        {L'行',"hang"},{L'乐',"yue"},{L'樂',"yue"}
    };

    Characters() {
        for (unsigned i=0; i<65536; ++i) folded[i]=wchar_t(i);
        CharLowerBuffW(folded,65536);
        // Unicode 17 Unihan kMandarin, U+3400..9FFF. Low bytes, high bits, then 7-byte syllables.
        const auto resource=FindResourceW(nullptr,MAKEINTRESOURCEW(ID_MANDARIN),RT_RCDATA);
        const auto codes=static_cast<const BYTE*>(LockResource(LoadResource(nullptr,resource)));
        constexpr unsigned count=0xa000-0x3400;
        const auto words=reinterpret_cast<const char*>(codes+count+count/8);
        for (unsigned i=0;i<count;++i) {
            const auto id=codes[i]+256*((codes[count+i/8]>>(i%8))&1);
            if (!id) continue;
            syllables[i+0x3400]=words+7*id;
            initials[i+0x3400]=words[7*id];
        }
        for (BYTE id=1;id<std::size(readings);++id) alternate[readings[id].ch]=id;
    }

    bool initial(wchar_t ch,wchar_t letter) const {
        return initials[ch]==letter || (alternate[ch] && *readings[alternate[ch]].text==letter);
    }

    template<class Append>
    void spell(std::wstring_view name,bool other,Append append) const {
        for (const auto ch:name) {
            const auto syllable=other && alternate[ch]?readings[alternate[ch]].text:syllables[ch];
            if (!syllable) {
                append(folded[ch]);
                continue;
            }
            for (auto p=syllable;*p;++p) append(*p);
        }
    }
};

const Characters& characters() {
    static const Characters table;
    return table;
}

uint32_t signature(std::wstring_view name,bool indexed=false) {
    const auto& table=characters();
    uint32_t mask=0,previous=0;
    const auto addPair=[&](uint32_t first,uint32_t second) {
        mask|=1u<<((((first<<16)|second)*2654435761u)>>27);
    };
    const auto append=[&](uint32_t current) {
        if (previous) addPair(previous,current);
        previous=current;
    };
    bool chinese=false;
    for (const auto ch:name) {
        chinese|=table.initials[ch]!=0;
        append(table.initials[ch]?table.initials[ch]:table.folded[ch]);
    }
    if (!indexed || !chinese) return mask;
    previous=0;
    table.spell(name,false,append);
    if (std::ranges::any_of(name,[&](wchar_t ch){return table.alternate[ch];})) {
        previous=0;
        table.spell(name,true,append);
        uint32_t last=0,other=0;
        for (const auto ch:name) {
            const auto current=table.initials[ch]?table.initials[ch]:table.folded[ch];
            const auto alternate=table.alternate[ch]?*table.readings[table.alternate[ch]].text:0;
            if (other) addPair(other,current);
            if (last && alternate) addPair(last,alternate);
            if (other && alternate) addPair(other,alternate);
            last=current;
            other=alternate;
        }
    }
    return mask;
}

struct Term {
    wstring word;
    bool exclude;
    bool initials;
    bool wildcard=false;
    bool fuzzy=false;
};

bool wildcardMatch(std::wstring_view name,std::wstring_view pattern,const Characters& table) {
    size_t pos=0,next=0,star=wstring::npos,retry=0;
    while (pos<name.size()) {
        if (next<pattern.size() && pattern[next]==L'*') {
            star=++next;
            retry=pos;
            continue;
        }
        if (next<pattern.size() && (pattern[next]==L'?' || pattern[next]==table.folded[name[pos]])) {
            ++pos;
            ++next;
            continue;
        }
        if (star==wstring::npos) return false;
        next=star;
        pos=++retry;
    }
    return pattern.find_first_not_of(L'*',next)==wstring::npos;
}

size_t drivePrefix(const wstring& token) {
    if (token.size()<2 || token[1]!=L':' || token[0]>127 || !iswalpha(token[0])) return 0;
    return token.size()>2 && token[2]==L'\\'?3:2;
}

void forSearchTokens(const wstring& query,const auto& visit) {
    bool quoted=false;
    wstring token;
    for (const auto c:std::wstring_view(query).substr(query.starts_with(L"'")?1:0)) {
        if (c==L'"') {
            quoted=!quoted;
            continue;
        }
        if (!quoted && iswspace(c)) {
            visit(std::move(token));
            token.clear();
            continue;
        }
        token+=c;
    }
    visit(std::move(token));
}

struct Expression {
    vector<Term> terms;
    vector<wstring> extensions;
    wstring drive,content;
    vector<std::wstring_view> kinds;
    bool exact=false;
    uint32_t mask=0;
    bool folders=false, files=false, includeFolders=false;
    Bytes minimum=0, maximum=ULLONG_MAX;
    FILETIME since{},until{};
    wstring parentText;
    unsigned colors=0;

    bool dateRange(const wstring& value) {
        using namespace std::chrono;
        SYSTEMTIME local{};
        GetLocalTime(&local);
        const sys_days today=year{local.wYear}/month{local.wMonth}/day{local.wDay};
        auto first=today,through=today;
        if (value.ends_with(L"d")) {
            if (value.size()<2 || value.size()>6 || value.find_first_not_of(L"0123456789")!=value.size()-1) return false;
            const auto count=wcstoul(value.c_str(),nullptr,10);
            if (!count) return false;
            first=today-days{int(count)-1};
        }
        if (value==L"yesterday") first=through=today-days{1};
        if (value==L"week") first=today-days{weekday{today}.iso_encoding()-1};
        if (value==L"month") first=sys_days{year{local.wYear}/month{local.wMonth}/1};
        if (!value.ends_with(L"d") && value!=L"today" && value!=L"yesterday" && value!=L"week" && value!=L"month") {
            const auto parseDay=[](std::wstring_view text,sys_days& result) {
                if (text.size()!=10 || text[4]!=L'-' || text[7]!=L'-') return false;
                unsigned fields[3]{};
                int field=0;
                for (size_t i=0;i<text.size();++i) {
                    if (i==4 || i==7) {++field;continue;}
                    if (text[i]<L'0' || text[i]>L'9') return false;
                    fields[field]=10*fields[field]+text[i]-L'0';
                }
                const auto date=year{int(fields[0])}/month{fields[1]}/day{fields[2]};
                if (!date.ok() || fields[0]<1601) return false;
                result=sys_days{date};
                return true;
            };
            const auto split=value.find(L"..");
            const std::wstring_view text=value;
            if (!parseDay(text.substr(0,split),first)) return false;
            through=first;
            if (split!=wstring::npos && !parseDay(text.substr(split+2),through)) return false;
            if (first>through) return false;
        }
        const auto midnight=[](sys_days date,FILETIME& output) {
            const year_month_day ymd{date};
            SYSTEMTIME time{},utc{};
            time.wYear=WORD(int(ymd.year()));
            time.wMonth=WORD(unsigned(ymd.month()));
            time.wDay=WORD(unsigned(ymd.day()));
            return TzSpecificLocalTimeToSystemTime(nullptr,&time,&utc) && SystemTimeToFileTime(&utc,&output);
        };
        return midnight(first,since) && midnight(through+days{1},until);
    }
    vector<std::wregex> patterns;
    wstring error;

    void term(wstring text, bool exclude) {
        if (text.find_first_of(L"*?")!=wstring::npos) {
            if (text==L"*.*") text=L"*";
            terms.push_back({std::move(text),exclude,false,true});
            return;
        }
        if (!exclude && text.size()>1 && text.front()==L'~') {
            terms.push_back({text.substr(1),false,false,false,true});
            return;
        }
        const bool initials=text.size()>=2 && text.find_first_of(L"abcdefghijklmnopqrstuvwxyz")!=wstring::npos;
        if (!exclude) mask|=signature(text);
        terms.push_back({std::move(text),exclude,initials});
    }

    void sizeFilter(const wstring& value) {
        const auto pos=value.find_first_not_of(L"<>=");
        if (pos==wstring::npos) {
            error=tr(Text::SizeRequired);
            return;
        }
        const auto op=value.substr(0,pos);
        wchar_t* end;
        const auto number=wcstod(value.c_str()+pos,&end);
        const wstring unit=end;
        Bytes multiplier=0;
        if (unit.empty() || unit==L"b") multiplier=1;
        if (unit==L"kb" || unit==L"k") multiplier=1024;
        if (unit==L"mb" || unit==L"m") multiplier=1024*1024;
        if (unit==L"gb" || unit==L"g") multiplier=1024*1024*1024;
        if (unit==L"tb" || unit==L"t") multiplier=1ULL<<40;
        if (end==value.c_str()+pos || !multiplier || !std::isfinite(number) || number<0 || number*multiplier>=double(LLONG_MAX)) {
            error=tr(Text::SizeInvalid);
            return;
        }
        files=true;
        const Bytes amount=Bytes(number*multiplier);
        if (op==L">" || op==L">=") {
            minimum=std::max(minimum,amount+(op==L">"));
            return;
        }
        if (op==L"<" || op==L"<=") {
            if (!amount && op==L"<") minimum=1;
            maximum=std::min(maximum,amount-(op==L"<" && amount>0));
            return;
        }
        if (!op.empty() && op!=L"=") error=tr(Text::SizeOperator);
        minimum=std::max(minimum,amount);
        maximum=std::min(maximum,amount);
    }

    void parse(wstring token) {
        if (token.empty()) return;
        if (lower(token.substr(0,6))==L"regex:") {
            if (token.size()==6) {
                error=tr(Text::EnterRegex);
                return;
            }
            patterns.emplace_back(token.substr(6),std::regex_constants::icase|std::regex_constants::nosubs);
            return;
        }
        token=lower(std::move(token));
        if (const auto prefix=drivePrefix(token)) {
            drive=token.substr(0,2);
            token.erase(0,prefix);
            if (token.empty()) return;
        }
        if (token.starts_with(L"content:")) {
            content=token.substr(8);
            if (content.empty()) error=tr(Text::ContentHint);
            files=true;
            return;
        }
        if (token.starts_with(L"type:")) {
            static constexpr std::pair<std::wstring_view,std::wstring_view> groups[]{
                {L"image",L".jpg.jpeg.png.gif.webp.bmp.ico.heic.heif.avif.jxl.tif.tiff.svg.dng.raw.cr2.cr3.nef.arw."},
                {L"video",L".mp4.mkv.mov.avi.webm.wmv.m4v.ts.mpg.mpeg.flv."},
                {L"audio",L".mp3.wav.ogg.flac.aac.m4a.wma.opus.mid."},
                {L"document",L".pdf.doc.docx.xls.xlsx.ppt.pptx.odt.ods.odp.txt.rtf.md.csv.epub."},
                {L"archive",L".zip.7z.rar.tar.gz.bz2.xz.zst.tgz.cab.iso."},
                {L"code",L".c.cpp.cc.h.hpp.cs.rs.go.py.java.kt.swift.js.ts.jsx.tsx.vue.php.html.css.json.xml.sql.sh.cmd.ps1."},
                {L"app",L".exe.msi.msix.appx.com.bat.cmd."}
            };
            for (size_t i=5;i<=token.size();) {
                const auto end=token.find_first_of(L",;，；",i);
                const auto value=token.substr(i,end-i);
                if (value==L"folder") includeFolders=true;
                if (value!=L"folder") {
                    const auto kind=std::ranges::find_if(groups,[&](auto group){return group.first==value;});
                    if (kind==std::end(groups)) {
                        error=tr(Text::TypeHint);
                        return;
                    }
                    kinds.push_back(kind->second);
                }
                if (end==wstring::npos) break;
                i=end+1;
            }
            return;
        }
        if (token.starts_with(L"ext:")) {
            files=true;
            size_t pos=4;
            while (pos<token.size()) {
                const auto end=token.find_first_of(L";,，；|",pos);
                auto part=token.substr(pos,end-pos);
                if (part.starts_with(L".")) part.erase(0,1);
                if (!part.empty()) extensions.push_back(std::move(part));
                if (end==wstring::npos) break;
                pos=end+1;
            }
            if (extensions.empty()) error=tr(Text::EnterExtension);
            return;
        }
        if (token.starts_with(L"size:")) {
            const auto split=token.find(L"..",5);
            if (split==wstring::npos) return sizeFilter(token.substr(5));
            const auto low=minimum,high=maximum;
            minimum=0;
            maximum=ULLONG_MAX;
            sizeFilter(L">="+token.substr(5,split-5));
            sizeFilter(L"<="+token.substr(split+2));
            if (minimum>maximum) error=tr(Text::SizeInvalid);
            minimum=std::max(minimum,low);
            maximum=std::min(maximum,high);
            return;
        }
        if (token.starts_with(L"dm:")) {
            if (!dateRange(token.substr(3))) error=tr(Text::ModifiedHint);
            return;
        }
        if (token.starts_with(L"path:")) {
            parentText=token.substr(5);
            std::replace(parentText.begin(),parentText.end(),L'/',L'\\');
            if (parentText.empty()) error=tr(Text::PathHint);
            return;
        }
        if (token.starts_with(L"tag:")) {
            constexpr LPCWSTR names[][3]={{L"red",L"红",L"紅"},{L"orange",L"橙",L"橙"},{L"yellow",L"黄",L"黃"},
                {L"green",L"绿",L"綠"},{L"blue",L"蓝",L"藍"},{L"purple",L"紫",L"紫"},{L"gray",L"灰",L"灰"}};
            auto color=token.substr(4);
            if (color.ends_with(L"色")) color.pop_back();
            for (unsigned i=0;i<std::size(names);++i) {
                if (std::ranges::find(names[i],color)!=std::end(names[i])) {
                    colors|=1u<<i;
                    return;
                }
            }
            error=tr(Text::TagHint);
            return;
        }
        if (token.starts_with(L"folder:")) {
            folders=true;
            token.erase(0,7);
        }
        if (token.starts_with(L"file:")) {
            files=true;
            token.erase(0,5);
        }
        const bool exclude=token.starts_with(L"!");
        if (exclude) token.erase(0,1);
        if (!token.empty()) term(std::move(token),exclude);
    }

    explicit Expression(const wstring& query) {
        exact=query.starts_with(L"'") || query.find(L'"')!=wstring::npos;
        forSearchTokens(query,[&](wstring token){parse(std::move(token));});
        if (includeFolders && kinds.empty()) folders=true;
        if (!includeFolders && !kinds.empty()) files=true;
        if (extensions.size()==1) mask|=signature(L"."+extensions.front());
        std::sort(terms.begin(),terms.end(),[](const Term& a,const Term& b) {
            return a.word.size()>b.word.size();
        });
    }

    bool matches(std::wstring_view name,const Characters& table,bool directory=false) const {
        if (!extensions.empty()) {
            const auto dot=extensions.size()==1?name.size()-extensions.front().size()-1:name.rfind(L'.');
            if (dot>=name.size() || name[dot]!=L'.') return false;
            const auto ext=name.substr(dot+1);
            const auto same=[&](const wstring& suffix) {
                if (suffix.size()!=ext.size()) return false;
                for (size_t i=0;i<ext.size();++i)
                    if (table.folded[ext[i]]!=suffix[i]) return false;
                return true;
            };
            if (std::none_of(extensions.begin(),extensions.end(),same)) return false;
        }
        if (!directory && !kinds.empty()) {
            const auto dot=name.rfind(L'.');
            if (dot==name.npos || dot+1==name.size()) return false;
            const auto length=name.size()-dot;
            if (length>8) return false;
            wchar_t suffix[9];
            for (size_t i=0;i<length;++i) suffix[i]=table.folded[name[dot+i]];
            suffix[length]=L'.';
            const std::wstring_view ext(suffix,length+1);
            if (std::ranges::none_of(kinds,[&](auto group){return group.find(ext)!=group.npos;})) return false;
        }
        for (const auto& term:terms) {
            const auto& word=term.word;
            if (term.wildcard) {
                if (wildcardMatch(name,word,table)==term.exclude) return false;
                continue;
            }
            if (term.fuzzy) {
                size_t matched=0;
                for (const auto c:name)
                    if (table.folded[c]==word[matched] && ++matched==word.size()) break;
                if (matched!=word.size()) return false;
                continue;
            }
            if (name.starts_with(word)) {
                if (term.exclude) return false;
                continue;
            }
            bool found=false;
            const auto firstLetter=word.front(),lastLetter=word.back();
            const bool firstInitial=term.initials && firstLetter>=L'a' && firstLetter<=L'z';
            const bool lastInitial=term.initials && lastLetter>=L'a' && lastLetter<=L'z';
            for (size_t end=word.size();end<=name.size();++end) {
#if defined(_M_X64) || defined(_M_IX86)
                // Skip eight ASCII endings at a time. Non-ASCII letters still need the pinyin table.
                if (end+7<=name.size() && lastLetter<128) {
                    const auto block=_mm_loadu_si128(reinterpret_cast<const __m128i*>(name.data()+end-1));
                    const auto ascii=_mm_cmpeq_epi16(_mm_srli_epi16(block,7),_mm_setzero_si128());
                    const auto folded=_mm_or_si128(block,_mm_set1_epi16(32));
                    const auto hits=_mm_cmpeq_epi16(folded,_mm_set1_epi16(short(lastLetter|32)));
                    const auto candidates=unsigned(_mm_movemask_epi8(hits)|(~_mm_movemask_epi8(ascii)&0xffff));
                    if (!candidates) {
                        end+=7;
                        continue;
                    }
                    end+=std::countr_zero(candidates)/2;
                }
#endif
                const auto last=name[end-1];
                if (table.folded[last]!=lastLetter && !(lastInitial && table.initial(last,lastLetter))) continue;
                const size_t i=end-word.size();
                const auto ch=name[i];
                if (table.folded[ch]!=firstLetter && !(firstInitial && table.initial(ch,firstLetter))) continue;
                size_t j=1;
                for (;j+1<word.size();++j) {
                    const auto next=name[i+j];
                    if (table.folded[next]!=word[j] && !(term.initials && table.initial(next,word[j]))) break;
                }
                if (j+1>=word.size()) {
                    found=true;
                    break;
                }
            }
            if (!found && term.initials && std::ranges::any_of(name,[&](wchar_t c){return table.syllables[c]!=nullptr;})) {
                thread_local wstring spelling;
                const auto matchesSpelling=[&](bool other) {
                    spelling.clear();
                    table.spell(name,other,[&](wchar_t ch){spelling+=ch;});
                    return spelling.find(word)!=wstring::npos;
                };
                found=matchesSpelling(false);
                if (!found && std::ranges::any_of(name,[&](wchar_t ch){return table.alternate[ch];}))
                    found=matchesSpelling(true);
            }
            if (found==term.exclude) return false;
        }
        for (const auto& pattern:patterns)
            if (!std::regex_search(name.begin(),name.end(),pattern)) return false;
        return true;
    }
};
}

void FolderIndex::add(std::wstring_view name,DWORD attributes,Bytes size,FILETIME modified) {
    items.push_back({size,modified,attributes,signature(name,true),uint32_t(names.size())});
    nameMask|=items.back().mask;
    names.insert(names.end(),name.begin(),name.end());
}

static wstring searchTime(std::chrono::steady_clock::time_point started) {
    const std::chrono::duration<double,std::milli> elapsed=std::chrono::steady_clock::now()-started;
    wchar_t timing[48];
    swprintf_s(timing,L"%.2f ms",elapsed.count());
    return timing;
}

namespace {
bool readAttributes(Entry& entry) {
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExW(entry.path().c_str(),GetFileExInfoStandard,&data)) return false;
    entry.size=(Bytes(data.nFileSizeHigh)<<32)|data.nFileSizeLow;
    entry.modified=data.ftLastWriteTime;
    entry.created=data.ftCreationTime;
    entry.attributes=data.dwFileAttributes;
    return true;
}

bool resolveRows(Batch& batch,const Scan& scan,const std::atomic_bool& stopping) {
    const auto unknown=std::ranges::find(batch.items,ULLONG_MAX,&Entry::size);
    if (unknown==batch.items.end()) return true;
    std::atomic_size_t next=unknown-batch.items.begin();
    runWorkers((batch.items.end()-unknown)/512,[&] {
        while (!stopping && !scan.stopSearch) {
            const auto start=next.fetch_add(32,std::memory_order_relaxed);
            if (start>=batch.items.size()) return;
            for (auto i=start;i<std::min(start+32,batch.items.size());++i) {
                if (stopping || scan.stopSearch) return;
                if (batch.items[i].size==ULLONG_MAX) readAttributes(batch.items[i]);
            }
        }
    });
    if (stopping || scan.stopSearch) return false;
    std::erase_if(batch.order,[](const Entry* row){return row->size==ULLONG_MAX;});
    return true;
}

bool sendPreview(Batch preview,const FastSearch::Client& client,const std::atomic_bool& stopping) {
    const auto& request=client.request;
    auto& scan=*request.scan;
    for (const auto& row:preview.items) preview.order.push_back(&row);
    if (!resolveRows(preview,scan,stopping) ||
        !sortRows(preview.order,request.column,request.descending,scan.cancelled)) return false;
    return preview.order.empty() || scan.send(client.window,client.side,std::move(preview));
}

// A sampled cutoff only reduces the work of the exact top-k heap. Keep the
// original bitmap for the next page and when the cutoff admits too few rows.
bool selectCandidates(const IndexMatches& matches,const vector<uint32_t>& words,vector<uint32_t>& candidates,
                      size_t limit,SearchPage& page,const std::atomic_bool& stopping) {
    size_t count=0;
    for (size_t i=0;i<words.size();++i) {
        if ((i&4095)==0 && (stopping || page.scan.stopSearch)) return false;
        count+=std::popcount(words[i]);
    }
    if (count>=searchPage) page.batch.items.reserve(std::min(limit,count));
    if (count<32768 || count<limit*3) return true;

    // Temporary keys borrow catalog paths. Only the final rows own a copy.
    const auto key=[](Entry& row,const IndexMatches::Group& part,size_t pos,unsigned bit) {
        const auto& folder=*part.folder;
        const auto& item=folder.items[(pos-part.first)*32+bit];
        row.folder=std::shared_ptr<const Path>(std::shared_ptr<void>{},&folder.path);
        row.name=folder.name(item);
        row.attributes=item.attributes;
        row.size=item.size;
        row.modified=item.modified;
    };
    constexpr size_t sampleLimit=4096;
    const auto stride=(count+sampleLimit-1)/sampleLimit;
    vector<Entry> sample;
    sample.reserve((count+stride-1)/stride);
    size_t group=0,seen=0,next=stride/2;
    for (size_t pos=0;pos<words.size();++pos) {
        if ((pos&1023)==0 && (stopping || page.scan.stopSearch)) return false;
        auto bits=words[pos];
        const auto end=seen+std::popcount(bits);
        while (next<end) {
            while (group+1<matches.groups.size() && matches.groups[group+1].first<=pos) ++group;
            for (;seen<next;++seen) bits&=bits-1;
            key(sample.emplace_back(),matches.groups[group],pos,std::countr_zero(bits));
            // Vary the offset so repeating file groups do not bias the sample.
            const auto jitter=uint32_t(sample.size()*2654435761u);
            next=sample.size()*stride+((uint64_t(jitter)*stride)>>32);
        }
        seen=end;
    }
    const auto estimate=limit/stride;
    const auto boundary=sample.begin()+estimate+size_t(3*std::sqrt(double(estimate)));
    std::nth_element(sample.begin(),boundary,sample.end(),[&](const Entry& a,const Entry& b) {
        return page.before(a,b);
    });

    vector<uint32_t> selected(words.size());
    std::atomic_size_t cursor=0;
    std::mutex merge;
    size_t kept=0;
    runWorkers<8>(count/32768,[&] {
        Batch skipped;
        SearchPage types{skipped,page.scan,0,page.descending,false};
        Entry candidate;
        size_t accepted=0;
        constexpr size_t block=512;
        while (!stopping && !page.scan.stopSearch) {
            const auto first=cursor.fetch_add(block,std::memory_order_relaxed);
            if (first>=words.size()) break;
            const auto end=std::min(first+block,words.size());
            auto part=std::upper_bound(matches.groups.begin(),matches.groups.end(),first,
                [](size_t word,const IndexMatches::Group& item){return word<item.first;})-1;
            for (size_t pos=first;pos<end;++pos) {
                if ((pos&31)==0 && (stopping || page.scan.stopSearch)) return;
                if (part+1!=matches.groups.end() && (part+1)->first==pos) ++part;
                auto hits=words[pos];
                for (auto bits=hits;bits;bits&=bits-1) {
                    const auto bit=std::countr_zero(bits);
                    key(candidate,*part,pos,bit);
                    if (!page.before(*boundary,candidate)) continue;
                    hits&=~(1u<<bit);
                    if (!candidate.directory()) types.noteType(candidate.name);
                }
                selected[pos]=hits;
                accepted+=std::popcount(hits);
            }
        }
        std::lock_guard guard(merge);
        kept+=accepted;
        for (const auto& type:skipped.otherTypes) {
            if (page.batch.otherTypes.size()>=2048) break;
            page.batch.otherTypes.insert(type);
        }
    });
    if (stopping || page.scan.stopSearch) return false;
    if (kept>limit) candidates=std::move(selected);
    return true;
}

Batch rankBatch(IndexMatches& matches,const SearchRequest& request,const std::atomic_bool& stopping,
                const FastSearch::Client* initial,const Expression* query,bool materialize,size_t limit,
                const vector<uint32_t>& remaining,vector<IndexMatches::Hit>& slots,bool track) {
    auto& scan=*request.scan;
    const auto& filters=scan.criteria.filters;
    const bool filtered=query && (!filters.empty() || !scan.criteria.filter.empty());
    const bool checkDate=materialize && query && (query->since.dwHighDateTime || query->since.dwLowDateTime);
    const bool readCreated=request.column==5 || filters.contains(5);
    const bool defer=!materialize && request.column==0;
    Batch result;
    SearchPage page{result,scan,request.column,request.descending,materialize && !matches.mft};
    const auto& available=remaining.empty()?matches.positions:remaining;
    vector<uint32_t> candidates;
    if (!materialize && !filtered && !selectCandidates(matches,available,candidates,limit,page,stopping)) return {};
    const auto& words=candidates.empty()?available:candidates;
    if (track) slots.reserve(result.items.capacity());
    Entry candidate;
    for (size_t g=0;g<matches.groups.size();++g) {
        const auto& group=matches.groups[g];
        const auto& folder=*group.folder;
        std::shared_ptr<const Path> parent;
        const auto end=g+1<matches.groups.size()?matches.groups[g+1].first:words.size();
        for (auto pos=group.first;pos<end;++pos) {
            if ((pos&31)==0 && (stopping || scan.stopSearch)) return {};
            for (auto bits=words[pos];bits;bits&=bits-1) {
                if (materialize && (stopping || scan.stopSearch)) return {};
                const auto offset=uint32_t((pos-group.first)*32+std::countr_zero(bits));
                const auto& item=folder.items[offset];
                const auto name=folder.name(item);
                if (result.limited && request.column==3 && item.size!=ULLONG_MAX && !filtered && !query &&
                    !(item.attributes&FILE_ATTRIBUTE_DIRECTORY) && !result.remainder && !materialize) {
                    const auto worst=result.order.front();
                    if (worst->directory() || (request.descending?item.size<worst->size:item.size>worst->size)) {
                        page.noteType(name);
                        continue;
                    }
                }
                if (!parent) parent=std::make_shared<const Path>(folder.path);
                candidate.name=name;
                if (candidate.folder!=parent) candidate.folder=parent;
                candidate.modified=item.modified;
                candidate.size=group.mft?ULLONG_MAX:item.size;
                candidate.attributes=item.attributes;
                candidate.created={};
                if ((readCreated || (!defer && candidate.size==ULLONG_MAX)) && !readAttributes(candidate)) continue;
                if (materialize && (candidate.size<query->minimum || candidate.size>query->maximum)) continue;
                if (checkDate && (CompareFileTime(&candidate.modified,&query->since)<0 ||
                                  CompareFileTime(&candidate.modified,&query->until)>=0)) continue;
                if (filtered && !page.accepts(candidate)) {
                    matches.positions[pos]&=~(1u<<(offset%32));
                    continue;
                }
                const IndexMatches::Hit hit{uint32_t(g),offset};
                if (result.items.size()>=limit) {
                    const auto replaced=page.consider(candidate);
                    if (track && replaced) slots[replaced-result.items.data()]=hit;
                    continue;
                }
                if (result.items.size()==256) result.items.reserve(std::min(limit,searchPage));
                result.items.push_back(std::move(candidate));
                if (track) slots.push_back(hit);
                if (initial && result.items.size()==1024 && limit==searchPage && request.column<7 && !scan.mediaFilter) {
                    Batch preview;
                    preview.items.assign(result.items.begin(),result.items.begin()+256);
                    if (!sendPreview(std::move(preview),*initial,stopping)) return {};
                }
            }
        }
    }
    if (!page.finish() || stopping || scan.stopSearch) return {};
    result.finished=true;
    return result;
}

Batch rankMatches(IndexMatches& matches,const SearchRequest& request,const std::atomic_bool& stopping,
                  const FastSearch::Client* initial,const Expression* query,bool materialize) {
    const auto& scan=*request.scan;
    if (stopping || scan.stopSearch) return {};
    // MFT pages must go through the worker even before pending directory notifications are applied.
    const auto limit=matches.mft?scan.resultLimit:scan.resultLimit+scan.lookahead;
    using Hit=IndexMatches::Hit;
    vector<Hit> slots;
    const bool cache=limit<=8*searchPage;
    if (materialize || request.column || (!cache && !matches.mft))
        return rankBatch(matches,request,stopping,initial,query,materialize,limit,{},slots,false);

    const bool reuse=matches.descending==request.descending && !matches.ranked.empty() && (!matches.mft || !query);
    const auto prefix=reuse?std::min(limit,matches.ranked.size()):0;
    Batch result;
    vector<Hit> ranked;
    vector<uint32_t> remaining;
    const auto exclude=[&](Hit hit) {
        remaining[matches.groups[hit.group].first+hit.offset/32]&=~(1u<<(hit.offset%32));
    };
    if (prefix) {
        result.limited=matches.limited || prefix<matches.ranked.size();
        result.otherTypes=matches.otherTypes;
        const auto capacity=std::min(limit,prefix+8*searchPage);
        result.items.reserve(capacity);
        result.order.reserve(capacity);
        std::unordered_map<uint32_t,std::shared_ptr<const Path>> parents;
        for (size_t i=0;i<prefix;++i) {
            if ((i&511)==0 && (stopping || scan.stopSearch)) return {};
            const auto hit=matches.ranked[i];
            const auto& group=matches.groups[hit.group];
            const auto& folder=*group.folder;
            auto& parent=parents[hit.group];
            if (!parent) parent=std::make_shared<const Path>(folder.path);
            const auto& item=folder.items[hit.offset];
            auto& row=result.items.emplace_back(wstring(folder.name(item)),parent,item.modified,
                                                group.mft?ULLONG_MAX:item.size,item.attributes);
            result.order.push_back(&row);
        }
        if (matches.mft && !resolveRows(result,scan,stopping)) return {};
        if (cache) {
            ranked.reserve(limit);
            for (const auto row:result.order) ranked.push_back(matches.ranked[row-result.items.data()]);
        }
        if (result.limited && result.order.size()<limit) {
            remaining=matches.positions;
            for (size_t i=0;i<prefix;++i) exclude(matches.ranked[i]);
        }
    }
    // Refill from the remaining bitmap. Grow the batch if an entire subtree disappeared.
    size_t refill=0;
    while (result.order.size()<limit && (!prefix || result.limited)) {
        const auto needed=limit-result.order.size();
        slots.clear();
        auto batch=rankBatch(matches,request,stopping,initial,query,false,std::max(needed,refill),
                             remaining,slots,true);
        initial=nullptr;
        if (!batch.finished || !resolveRows(batch,scan,stopping)) return {};
        const bool more=batch.limited || batch.order.size()>needed;
        if (batch.order.size()>needed) {
            for (size_t i=needed;i<batch.order.size();++i) {
                const auto row=batch.order[i];
                if (!row->directory() && *row->extension() && batch.otherTypes.size()<2048)
                    batch.otherTypes.insert(row->extension());
            }
            batch.order.resize(needed);
        }
        const auto total=result.order.size()+batch.order.size();
        if (cache) {
            ranked.reserve(total);
            for (auto row:batch.order) ranked.push_back(slots[row-batch.items.data()]);
        }
        if (more && total<limit) {
            if (remaining.empty()) remaining=matches.positions;
            for (auto hit:slots) exclude(hit);
            refill=std::min(searchPage,std::max<size_t>(64,refill*4));
        }
        if (result.order.empty()) {
            result=std::move(batch);
            result.limited=more;
            if (!more) break;
            continue;
        }
        if (result.items.size()!=result.order.size() || result.items.capacity()<total) {
            Batch combined;
            combined.items.reserve(std::min(limit,total+searchPage));
            for (auto row:result.order) combined.items.push_back(std::move(result.items[row-result.items.data()]));
            for (const auto& row:combined.items) combined.order.push_back(&row);
            result=std::move(combined);
        }
        for (auto row:batch.order) {
            const auto& item=result.items.emplace_back(std::move(batch.items[row-batch.items.data()]));
            result.order.push_back(&item);
        }
        result.otherTypes=std::move(batch.otherTypes);
        result.limited=more;
        if (!more) break;
    }
    if (stopping || scan.stopSearch) return {};
    if (cache && (!reuse || limit>=matches.ranked.size())) {
        matches.ranked=std::move(ranked);
        matches.descending=request.descending;
        matches.limited=result.limited;
        matches.otherTypes=result.otherTypes;
    }
    result.finished=true;
    return result;
}
}

Batch IndexMatches::page(const SearchRequest& request,const std::atomic_bool& stopping) {
    const auto started=std::chrono::steady_clock::now();
    auto result=rankMatches(*this,request,stopping,nullptr,nullptr,false);
    result.status=searchTime(started);
    return result;
}

bool SearchRequest::searchesContent() const {
    if (!StrStrIW(text.c_str(),L"content:")) return false;
    bool found=false;
    forSearchTokens(text,[&](const wstring& token) {
        if (!_wcsnicmp(token.c_str()+drivePrefix(token),L"content:",8)) found=true;
    });
    return found;
}

void searchContent(HWND window,int side,Path root,SearchRequest request) {
    auto& scan=*request.scan;
    if (scan.stopSearch) return;
    Batch invalid;
    invalid.finished=true;
    try {
        const Expression query(request.text);
        if (!query.error.empty() || query.content.empty()) {
            invalid.hint=query.error.empty()?tr(Text::ContentHint):query.error;
            scan.send(window,side,std::move(invalid));
            return;
        }
        if (query.minimum>query.maximum) {
            invalid.hint=tr(Text::NoMatch);
            scan.send(window,side,std::move(invalid));
            return;
        }
        const auto& table=characters();
        scan.contentFilter=[&](const Entry& entry) {
            if (entry.directory() || query.folders || entry.size<query.minimum || entry.size>query.maximum) return false;
            if (query.since.dwHighDateTime && (CompareFileTime(&entry.modified,&query.since)<0 ||
                CompareFileTime(&entry.modified,&query.until)>=0)) return false;
            if (!query.drive.empty() && lower(root.root_name().native())!=query.drive) return false;
            if (!query.parentText.empty() && !StrStrIW(entry.folder->c_str(),query.parentText.c_str())) return false;
            if (query.colors) {
                const auto group=scan.tagged.find(lower(entry.folder->native()));
                if (group==scan.tagged.end()) return false;
                const auto color=group->second.find(lower(entry.name));
                if (color==group->second.end() || (color->second&query.colors)!=query.colors) return false;
            }
            return query.matches(entry.name,table);
        };
        Query recursive;
        recursive.content=query.content;
        readDirectory(window,side,request.scan,root,request.hidden,request.column,request.descending,true,recursive,false);
        scan.contentFilter={};
    } catch (const std::regex_error&) {
        invalid.hint=tr(Text::InvalidRegex);
        scan.send(window,side,std::move(invalid));
    }
}

namespace {
bool matchNames(IndexMatches& matches,const vector<Catalog>& indexes,const Expression& query,
                const SearchRequest& request,const std::atomic_bool& stopping,const IndexMatches* narrow,
                const FastSearch::Client*& initial,bool early,bool prefilter) {
    const auto& table=characters();
    const auto& scan=*request.scan;
    const auto excluded=~request.hidden;
    const auto mask=query.mask;
    const bool dates=query.since.dwHighDateTime || query.since.dwLowDateTime;
    size_t count=0,entries=0;
    if (narrow) {
        matches.mft=narrow->mft;
        matches.groups=narrow->groups;
        count=narrow->positions.size();
        if (narrow->limited) {
            for (size_t i=0;i<count;++i) {
                if ((i&4095)==0 && (stopping || scan.stopSearch)) return false;
                entries+=std::popcount(narrow->positions[i]);
            }
        }
    }
    if (!narrow) {
        for (const auto& index:indexes) {
            if (!query.drive.empty() && lower(index.root.root_name().wstring())!=query.drive) continue;
            matches.mft|=index.mft;
            for (const auto& folder:index.folders) {
                if (stopping || scan.stopSearch) return false;
                if (folder.items.empty() || (folder.nameMask&mask)!=mask || (folder.hidden&excluded)) continue;
                if (!query.parentText.empty() && !StrStrIW(folder.path.c_str(),query.parentText.c_str())) continue;
                matches.groups.push_back({&folder,count,index.mft});
                entries+=folder.items.size();
                count+=(folder.items.size()+31)/32;
            }
        }
    }
    matches.positions.resize(count);
    // Each worker owns whole bitmap words, even for a single very large directory.
    constexpr size_t block=512;
    std::atomic_size_t next=0;
    const auto search=[&] {
        for (;;) {
            const auto first=next.fetch_add(block,std::memory_order_relaxed);
            if (first>=count || stopping || scan.stopSearch) return;
            const auto end=std::min(first+block,count);
            const bool collect=first==0 && early && initial && count>block;
            Batch preview;
            size_t total=0;
            auto group=std::upper_bound(matches.groups.begin(),matches.groups.end(),first,
                [](size_t word,const IndexMatches::Group& item){return word<item.first;})-1;
            for (;group!=matches.groups.end() && group->first<end;++group) {
                const auto& folder=*group->folder;
                const auto colors=query.colors?scan.tagged.find(lower(folder.path.native())):scan.tagged.end();
                if (query.colors && colors==scan.tagged.end()) continue;
                std::shared_ptr<const Path> parent;
                const auto from=std::max(first,group->first);
                const auto to=std::min(end,group->first+(folder.items.size()+31)/32);
                for (size_t pos=from;pos<to;++pos) {
                    if ((pos&31)==0 && (stopping || scan.stopSearch)) return;
                    const auto base=(pos-group->first)*32;
                    const auto length=std::min<size_t>(32,folder.items.size()-base);
                    auto pending=narrow?narrow->positions[pos]:UINT_MAX>>(32-length);
                    uint32_t hits=0;
                    for (;pending;pending&=pending-1) {
                        if (!query.patterns.empty() && (stopping || scan.stopSearch)) return;
                        const auto bit=std::countr_zero(pending);
                        const auto& item=folder.items[base+bit];
                        if ((item.mask&mask)!=mask || (visibilityOf(item.attributes)&excluded)) continue;
                        const bool directory=(item.attributes&FILE_ATTRIBUTE_DIRECTORY)!=0;
                        if ((query.files && directory) || (query.folders && !directory)) continue;
                        if (prefilter && (item.size<query.minimum || item.size>query.maximum ||
                            (dates && (CompareFileTime(&item.modified,&query.since)<0 ||
                                       CompareFileTime(&item.modified,&query.until)>=0)))) continue;
                        const auto name=folder.name(item);
                        if (!query.matches(name,table,directory)) continue;
                        if (query.colors) {
                            const auto color=colors->second.find(lower(wstring(name)));
                            if (color==colors->second.end() || (color->second&query.colors)!=query.colors) continue;
                        }
                        hits|=1u<<bit;
                    }
                    matches.positions[pos]=hits;
                    if (!collect || !hits) continue;
                    total+=std::popcount(hits);
                    while (hits && preview.items.size()<256) {
                        if (!parent) parent=std::make_shared<const Path>(folder.path);
                        const auto& item=folder.items[base+std::countr_zero(hits)];
                        preview.items.emplace_back(wstring(folder.name(item)),parent,item.modified,
                                                   group->mft?ULLONG_MAX:item.size,item.attributes);
                        hits&=hits-1;
                    }
                }
            }
            if (total>=1024) {
                if (!sendPreview(std::move(preview),*initial,stopping)) return;
                initial=nullptr;
            }
        }
    };
    runWorkers(query.patterns.empty()?entries/131072:1,search);
    if (stopping || scan.stopSearch) return false;
    // A refinement of a fully ranked result keeps the relative order of its surviving rows.
    if (narrow && !narrow->limited && narrow->descending==request.descending &&
        narrow->ranked.size()<=scan.resultLimit) {
        matches.descending=request.descending;
        for (const auto hit:narrow->ranked) {
            const auto word=matches.groups[hit.group].first+hit.offset/32;
            if (matches.positions[word]&(1u<<(hit.offset%32))) matches.ranked.push_back(hit);
        }
    }
    return true;
}
}

Batch findNames(const vector<Catalog>& indexes,const SearchRequest& request,const std::atomic_bool& stopping,
                const FastSearch::Client* initial,NarrowSearch* previous) {
    request.scan->matches.reset();
    if (stopping || request.scan->stopSearch) return {};
    Batch result;
    result.finished=true;
    if (request.text.find_first_not_of(L" \t")==wstring::npos) {
        result.hint=tr(Text::SearchHint);
        return result;
    }
    const auto started=std::chrono::steady_clock::now();
    try {
        const Expression query(request.text);
        if (!query.error.empty()) {
            result.hint=query.error;
            return result;
        }
        if (query.minimum>query.maximum) {
            result.hint=tr(Text::NoMatch);
            result.status=searchTime(started);
            return result;
        }
        auto& scan=*request.scan;
        const auto& filters=scan.criteria.filters;
        const bool filtered=!filters.empty() || !scan.criteria.filter.empty();
        const bool metadata=query.since.dwHighDateTime || query.since.dwLowDateTime ||
            query.minimum || query.maximum!=ULLONG_MAX;
        const bool materialize=request.column==5 || filters.contains(5) || request.column>=7 || scan.mediaFilter ||
            ((request.column!=0 || filtered || metadata) &&
             std::ranges::any_of(indexes,[](const Catalog& index){return index.mft;}));
        const bool reusable=previous && !materialize && !filtered && !metadata && !query.colors && !request.column;
        const bool prior=reusable && previous->matches && request.hidden==previous->hidden;
        const bool repeat=prior && previous->text==request.text &&
            previous->matches->descending==request.descending;
        const bool simple=prior && previous->text.size()>=2 && query.terms.size()==1 &&
            !query.terms.front().exclude && !query.terms.front().wildcard && query.terms.front().word==lower(request.text);
        const auto narrow=simple && request.text.starts_with(previous->text)?previous->matches.get():nullptr;
        auto matches=repeat?previous->matches:std::make_shared<IndexMatches>();
        const bool early=!filtered && !metadata && !materialize && scan.resultLimit==searchPage && !scan.lookahead;
        if (!repeat && !matchNames(*matches,indexes,query,request,stopping,narrow,initial,early,metadata && !materialize)) return {};
        result=rankMatches(*matches,request,stopping,initial,&query,materialize);
        if (!result.finished) return {};
        if (result.order.empty() && !stopping && !request.scan->stopSearch && !query.exact &&
            query.terms.size()==1 && !query.terms.front().wildcard && !query.terms.front().exclude &&
            request.text.size()>=3 && query.terms.front().word==lower(request.text)) {
            auto similar=request;
            similar.text=L"~"+request.text;
            auto fallback=findNames(indexes,similar,stopping,initial);
            if (!fallback.order.empty()) fallback.status=tr(Text::Similar)+wstring(L"    ")+fallback.status;
            return fallback;
        }
        if (reusable) *previous={request.text,request.hidden,matches};
        if (result.limited && !materialize) scan.matches=std::move(matches);
    } catch (const std::regex_error&) {
        result.items.clear();
        result.hint=tr(Text::InvalidRegex);
        return result;
    }
    result.status=searchTime(started);
    if (result.order.empty()) result.hint=tr(Text::NoMatch);
    return result;
}
