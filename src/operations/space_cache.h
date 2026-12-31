#pragma once
#include "analysis.h"
#include "search/index.h"
#include "filesystem/watch.h"

struct ProfileBranch {
    SpaceStats stats;
    SkipDetails details;
    size_t skipped=0,links=0;
    vector<Bytes> directories;
    Bytes expires=ULLONG_MAX;
};

class SpaceCache {
    Analysis& job;
    HANDLE volume=INVALID_HANDLE_VALUE;
    Catalog journal;
    DWORD serial=0;
    Bytes rootId=0;
    Watch watch;
    size_t retained=0;
    std::mutex lock;
    Bytes stamp;
    bool valid=false;
    void load();
public:
    std::unordered_map<Path,ProfileBranch> branches;
    bool streaming=true;
    SpaceCache(Analysis& scan,Bytes rules);
    ~SpaceCache();
    void resume();
    bool indexed() const { return journal.journal!=0; }
    void keep(const Path& path,ProfileBranch branch);
    bool changed();
    void save(const SpaceBatch& batch);
};
