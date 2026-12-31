#pragma once
#include "filesystem/directory.h"
#include <functional>

enum class Tool { Browse, Compare, Space, Computer, Tags, Shell, TextDiff };
enum class Difference { Equal, Left, Right, Content, Type, Unreadable };

enum class SizeState { Pending, Counting, Complete, Partial };

struct FileIdentity {
    DWORD volume=0;
    Bytes id=0;
    bool operator==(const FileIdentity&) const = default;
};

struct ToolRow {
    Path path, other;
    Bytes size=0, second=0;
    DWORD attributes=0;
    unsigned skipped=0;
    Difference difference=Difference::Equal;
    SizeState state=SizeState::Complete;
    unsigned links=0;
    FILETIME modified{},otherModified{};
    FileIdentity leftFile,rightFile;

    bool directory() const { return (attributes&FILE_ATTRIBUTE_DIRECTORY)!=0; }
};

struct SpaceUpdate {
    size_t index;
    Bytes bytes=0;
    unsigned files=0;
    size_t skipped=0;
    SizeState state=SizeState::Counting;
    size_t links=0;
};

enum class SpaceKind {
    Video, Image, Audio, Archive, Installer, Document, Code, Program, Other,
    OldInstaller, LargeArchive, OldLarge, Temporary, Logs, OldDownload, Dependencies, Count
};

struct SpaceFile {
    Path path;
    Bytes size;
    FILETIME modified;
};
using RankedFiles=vector<std::shared_ptr<const SpaceFile>>;

struct SpaceGroup {
    Bytes bytes=0;
    size_t count=0;
    RankedFiles ranked;
    void add(const std::shared_ptr<const SpaceFile>& file,size_t limit);
    void merge(const SpaceGroup& group,size_t limit);
};

struct SpaceStats {
    static constexpr size_t topLimit=200, groupLimit=50;
    SpaceGroup all;
    std::array<SpaceGroup,size_t(SpaceKind::Count)> groups;
    void merge(const SpaceStats& stats);
};

struct SpaceCollector;
constexpr UINT SpaceBatchReady=WM_APP+36;
bool lowSeekCost(const Path& root);
std::mutex* diskReadGate(const Path& path);

struct SkippedPath {
    Path path;
    DWORD error=0, tag=0;
    bool partial=false;
};

struct SkipDetails {
    static constexpr size_t limit=8192;
    vector<std::shared_ptr<const SkippedPath>> items;
    void append(const SkipDetails& other);
};

struct SpaceBatch {
    vector<ToolRow> added;
    vector<SpaceUpdate> changes;
    size_t skipped=0;
    Bytes capacity=0, free=0;
    SpaceStats stats;
    SkipDetails details;
};

enum class DiffMode { Smart, Characters, Bytes, Json };

struct DiffOptions {
    bool operator==(const DiffOptions&) const = default;
    bool ignoreCase=false,ignoreTrailing=false,ignoreSpace=false,ignoreBlank=false;
    bool compareEol=false,compareEncoding=false;
    DiffMode mode=DiffMode::Smart;
};

struct TextComparison {
    struct File {
        std::string bytes;
        UINT code=CP_UTF8;
        int bom=0;
    };
    using Files=std::array<std::shared_ptr<const File>,2>;
    struct Range {
        int from=0,to=0;
        int start=0,end=0;
        int offset=0,length=0;
    };
    struct Change {
        int row;
        Range part[2];
        bool eol=false;
    };
    struct Position {
        int editor=0,raw=0;
    };
    struct Cursor {
        Position pos;
        int column=0;
    };
    DiffOptions options;
    Files files;
    vector<Change> changes;
    vector<int> endings[2];
    bool encodingChanged=false,coarse=false;
    int traceBudget=6000000;
    wstring encoding(int side) const;
    wstring ending(int side) const;
    std::string bytes(int side,const Change& change) const;
    void pairLines(int left,int right,int stopLeft,int stopRight,const std::atomic_bool& cancelled);
    void refine(const std::atomic_bool& cancelled,const TextComparison* previous);
    void compareBytes(const std::atomic_bool& cancelled);
    int convertOffset(int side,int position,bool toEditor,bool roundUp=false,Cursor* resume=nullptr) const;
    static std::optional<std::string> encode(std::wstring_view text,const File* format);
    vector<Position> positions[2];
    static constexpr size_t maxBytes=8*1024*1024;
    static constexpr size_t maxPaste=32*1024*1024;
    using Inputs=std::array<std::shared_ptr<const wstring>,2>;
    struct Row {
        int left,right;
        bool changed;
        int moved=-1;
        int number(int side) const { return side?right:left; }
        int category() const { return (left<0)==(right<0)?3:left<0?1:2; }
    };
    struct Json {
        wstring formatted[2];
        vector<wstring> paths;
        Files sources;
        int errorSide=-1,errorPosition=0;
    };
    std::unique_ptr<Json> json;
    void compareJson(const Inputs& inputs,const std::atomic_bool& cancelled,wstring& issue);
    void indexChanges(const std::atomic_bool& cancelled);
    std::string diffReport(int format,std::wstring_view left,std::wstring_view right) const;
    Inputs content;
    vector<std::wstring_view> lines[2];
    vector<Row> rows;
    int inserted=0,removed=0,modified=0;

    Text read(int side,const Path& path,const std::atomic_bool& cancelled);
    Text split(int side,std::wstring_view value,const std::atomic_bool& cancelled);
    void align(const std::atomic_bool& cancelled,const TextComparison* previous=nullptr);
};

struct DiffBook {
    struct Position {
        Bytes raw=0,unit=0,line=0,column=0;
    };
    using Start=std::array<Position,2>;
    vector<Start> starts;
    vector<int> changed;
    UINT code[2]{CP_UTF8,CP_UTF8};
    bool preview=false;
    int count() const { return int(starts.size())-1; }
};

struct ProfileScan {
    Path file;
    bool force=false;
    std::atomic_bool background=false;
    inline static std::atomic<ULONGLONG> deferUntil=0;
    inline static std::atomic_uint activeScans=0;
    std::atomic_size_t reused=0,completed=0,folders=0;
    std::shared_ptr<struct Analysis> preview;
    void activate() {
        background=false;
        background.notify_one();
    }
};

struct Analysis {
    std::shared_ptr<ProfileScan> profile;
    bool provisional=false;
    std::shared_ptr<const DiffBook> book;
    int page=-1;
    bool previewLarge=false;
    Text comparePages();
    std::unique_ptr<TextComparison> text;
    std::shared_ptr<const Analysis> previousDiff;
    TextComparison::Inputs inputs;
    TextComparison::Files files;
    DiffOptions options;
    bool hasText(int side) const {return inputs[side] || !(side?right:root).empty();}
    Tool tool;
    Path root, right;
    bool quick=false;
    wstring exclude;
    Bytes remoteRevision=0;
    std::unordered_map<Path,std::string> remoteTags;
    unsigned hidden=0;
    std::atomic_bool cancelled=false, ready=false;
    std::atomic_bool interrupted=false;
    std::atomic_size_t scanned=0, checked=0;
    vector<ToolRow> rows;
    size_t skipped=0, differences=0;
    Bytes total=0, capacity=0, free=0;
    wstring issue;
    std::mutex batchLock;
    std::atomic<HWND> spaceTarget=nullptr;
    void notifySpace() const;
    SpaceBatch pending;
    SpaceStats stats;
    vector<size_t> spaceOrder;
    vector<Bytes> spaceEnds;
    std::atomic_bool ordering=false;
    bool superseded=false;
    size_t historyBytes=0;
    void orderSpace();
    SkipDetails details;
    size_t links=0;
    SYSTEMTIME scannedAt{};
    bool matchesSpace(const Path& path,unsigned visibility) const {
        return hidden==visibility && !_wcsicmp(root.c_str(),path.c_str());
    }
    vector<std::shared_ptr<Analysis>> children;

    void measure(const Path& startFolder,SpaceUpdate& update,const std::function<void()>& send,SpaceCollector* collector=nullptr);
    void retryFolders(vector<Path> paths);
    void run();
};
