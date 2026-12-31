#include "size_tree.h"
// Early 26100 SDK headers use this type but hide its declaration for Windows 10 targets.
using sqlite3_filename = const char*;
#include <winsqlite/winsqlite3.h>
#include <winioctl.h>
#include <bit>

namespace {
constexpr int maxRoots=30000;
constexpr int highWater=30*256,lowWater=28*256;
constexpr int reclaimPages=512;

void checkSql(int code) {
    if (code!=SQLITE_OK) throw SizeTree::Error{code};
}

struct TreeQuery {
    sqlite3_stmt* stmt;
    TreeQuery(sqlite3_stmt* statement,std::initializer_list<Bytes> values={}):stmt(statement) {
        int i=0;
        for (const auto value:values) checkSql(sqlite3_bind_int64(stmt,++i,sqlite3_int64(value)));
    }
    ~TreeQuery() { sqlite3_reset(stmt); }
    bool next() {
        const auto code=sqlite3_step(stmt);
        if (code==SQLITE_ROW) return true;
        if (code!=SQLITE_DONE) throw SizeTree::Error{code};
        return false;
    }
    Bytes value(int i=0) const { return Bytes(sqlite3_column_int64(stmt,i)); }
};
}

SizeTree::~SizeTree() { close(); }

void SizeTree::close() {
    for (auto& entry:statements) sqlite3_finalize(entry.second);
    statements.clear();
    cursors.clear();
    recent.clear();
    maintenance=false;
    if (db) sqlite3_close(db);
    db=nullptr;
}

void SizeTree::exec(const char* sql) {
    checkSql(sqlite3_exec(db,sql,nullptr,nullptr,nullptr));
}

sqlite3_stmt* SizeTree::statement(const char* sql) {
    auto& stmt=statements[sql];
    if (!stmt) checkSql(sqlite3_prepare_v2(db,sql,-1,&stmt,nullptr));
    return stmt;
}

int SizeTree::scalar(const char* sql) {
    TreeQuery row(statement(sql));
    row.next();
    return int(row.value());
}

int SizeTree::usedPages() {
    const int free=scalar("PRAGMA freelist_count");
    if (free>=reclaimPages) maintenance=true;
    return scalar("PRAGMA page_count")-free;
}

void SizeTree::open(const Path& file) {
    checkSql(sqlite3_open16(file.c_str(),&db));
    exec("PRAGMA page_size=4096; PRAGMA cache_size=-1024; PRAGMA temp_store=MEMORY; PRAGMA synchronous=NORMAL;");
    if (scalar("PRAGMA page_size")!=4096 || scalar("PRAGMA max_page_count=8192")!=8192) throw Error{SQLITE_FULL};
    if (!scalar("PRAGMA page_count")) {
        exec("PRAGMA auto_vacuum=INCREMENTAL; BEGIN IMMEDIATE;"
             "CREATE TABLE volumes(scope INTEGER PRIMARY KEY,tag INTEGER UNIQUE,journal INTEGER,cursor INTEGER);"
             "CREATE TABLE dirs(scope INTEGER,id INTEGER,parent INTEGER,direct INTEGER,"
             "total INTEGER,state INTEGER,PRIMARY KEY(scope,id)) WITHOUT ROWID;"
             "CREATE INDEX lineage ON dirs(scope,parent);"
             "CREATE TABLE roots(scope INTEGER,id INTEGER,PRIMARY KEY(scope,id));"
             "PRAGMA user_version=1; COMMIT;");
    }
    const int version=scalar("PRAGMA user_version");
    if (version>1) throw Error{SQLITE_SCHEMA};
    compact=version==1;
    maintenance=!compact || scalar("PRAGMA freelist_count")>=reclaimPages;
}

// NTFS puts the sequence number in the high 16 bits. Rotate, never truncate, even for negative SQLite integers.
Bytes SizeTree::key(Bytes id) const {
    return compact?std::rotl(id,16):id;
}

void SizeTree::begin(const Path& file,DWORD serial,unsigned hidden) {
    if (!db) {
        std::error_code error;
        std::filesystem::create_directories(file.parent_path(),error);
        if (error) throw Error{SQLITE_CANTOPEN};
        open(file);
    }
    exec("BEGIN IMMEDIATE");
    ++batch;
    inserted=0;
    saturated=false;
    const Bytes tag=(Bytes(serial)<<8)|hidden;
    scope=tag;
    if (compact) {
        TreeQuery row(statement("SELECT scope FROM volumes WHERE tag=?"),{tag});
        const bool found=row.next();
        if (found) scope=row.value();
        if (!found) {
            TreeQuery(statement("INSERT INTO volumes(tag,journal,cursor) VALUES(?,0,0)"),{tag}).next();
            scope=sqlite3_last_insert_rowid(db);
        }
    }
    const int pages=usedPages();
    if (pages>=highWater-256) {
        const int roots=scalar("SELECT count(*) FROM roots");
        if (roots>1) trim(pages,roots);
    }
    if (recent.size()>2048) std::erase_if(recent,[&](const auto& entry){return batch-entry.second>32;});
}

void SizeTree::rollback() {
    if (db && !sqlite3_get_autocommit(db)) sqlite3_exec(db,"ROLLBACK",nullptr,nullptr,nullptr);
}

CachedDirectory SizeTree::get(Bytes id) {
    TreeQuery row(statement("SELECT parent,direct,coalesce(total,direct),state FROM dirs WHERE scope=? AND id=?"),{scope,key(id)});
    if (!row.next()) return {};
    const auto parent=row.value();
    return {compact?std::rotr(parent,16):parent,row.value(1),row.value(2),CachedDirectory::State(row.value(3))};
}

void SizeTree::children(Bytes id,vector<Bytes>& result) {
    TreeQuery rows(statement("SELECT id FROM dirs INDEXED BY lineage WHERE scope=? AND parent=?"),{scope,key(id)});
    while (rows.next()) result.push_back(compact?std::rotr(rows.value(),16):rows.value());
}

void SizeTree::invalidate(Bytes id,CachedDirectory::State state) {
    while (id) {
        const auto node=get(id);
        if (node.state>=state) return;
        TreeQuery(statement("UPDATE dirs SET state=? WHERE scope=? AND id=?"),{Bytes(state),scope,key(id)}).next();
        id=node.parent;
        state=CachedDirectory::Descendants;
    }
}

bool SizeTree::sync(HANDLE volume,Catalog& journal,LONGLONG first,const Pulse& proceed) {
    linkedParents.clear();
    Bytes version=0;
    LONGLONG start=0;
    {
        TreeQuery row(statement("SELECT journal,cursor FROM volumes WHERE scope=?"),{scope});
        if (row.next()) {
            version=row.value();
            start=LONGLONG(row.value(1));
        }
    }
    const auto end=journal.cursor;
    before=sqlite3_total_changes(db);
    persisted=start;
    if (version==journal.journal) start=std::max(start,cursors[scope]);
    bool covered=version==journal.journal && start>=first && start<=end;
    if (covered && start!=end) {
        journal.cursor=start;
        std::unordered_set<Bytes> parents,checked;
        const auto links=[&](Bytes id) {
            if (checked.size()>=2048) checked.clear();
            if (!checked.insert(id).second) return;
            FILE_ID_DESCRIPTOR key{};
            key.dwSize=sizeof(key);
            key.Type=FileIdType;
            key.FileId.QuadPart=id;
            const auto file=OpenFileById(volume,&key,FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                                         nullptr,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS);
            if (file==INVALID_HANDLE_VALUE) return;
            BY_HANDLE_FILE_INFORMATION info{};
            const bool multiple=GetFileInformationByHandle(file,&info) && info.nNumberOfLinks>1;
            if (!multiple) {
                CloseHandle(file);
                return;
            }
            wstring name(32768,0);
            const auto length=GetFinalPathNameByHandleW(file,name.data(),DWORD(name.size()),0);
            CloseHandle(file);
            if (!length || length>=name.size()) return;
            DWORD size=DWORD(name.size());
            vector<wchar_t> link(size);
            const auto search=FindFirstFileNameW(name.c_str(),0,&size,link.data());
            if (search==INVALID_HANDLE_VALUE) return;
            do {
                size=DWORD(link.size());
                const Path filePath=journal.root.root_name().native()+link.data();
                DWORD serial;
                Bytes current;
                // Open each name before enumerating its directory. NTFS can retain the old length on other links.
                if (!identity(filePath,serial,current) || serial!=info.dwVolumeSerialNumber || current!=id) continue;
                const auto path=filePath.parent_path();
                Bytes parent;
                if (!identity(path,serial,parent) || !parents.insert(parent).second) continue;
                invalidate(parent,CachedDirectory::Contents);
                linkedParents.push_back(path);
            } while (FindNextFileNameW(search,&size,link.data()));
            FindClose(search);
        };
        const auto note=[&](Bytes parent,Bytes id,LONGLONG,DWORD attributes,DWORD reason) {
            if (parents.size()>=2048) parents.clear();
            if (parents.insert(parent).second) invalidate(parent,CachedDirectory::Contents);
            constexpr DWORD changed=USN_REASON_FILE_DELETE|USN_REASON_REPARSE_POINT_CHANGE|USN_REASON_SECURITY_CHANGE;
            if (!(attributes&FILE_ATTRIBUTE_DIRECTORY)) {
                constexpr DWORD data=USN_REASON_DATA_EXTEND|USN_REASON_DATA_TRUNCATION|USN_REASON_DATA_OVERWRITE;
                if ((reason&USN_REASON_HARD_LINK_CHANGE) || ((reason&data) && !(reason&USN_REASON_FILE_CREATE)))
                    links(id);
                return;
            }
            if (reason&changed) invalidate(id,CachedDirectory::Contents);
            if (reason&(USN_REASON_RENAME_OLD_NAME|USN_REASON_RENAME_NEW_NAME|USN_REASON_FILE_DELETE)) {
                const auto node=get(id);
                if (node.parent) {
                    invalidate(node.parent,CachedDirectory::Contents);
                    attach(id,0);
                }
            }
        };
        covered=readJournal(volume,journal,note,proceed);
        if (!proceed(0)) return false;
    }
    if (!covered) {
        TreeQuery(statement("DELETE FROM dirs WHERE scope=?"),{scope}).next();
        TreeQuery(statement("DELETE FROM roots WHERE scope=?"),{scope}).next();
        journal.cursor=end;
        persisted=-1;
    }
    return true;
}

void SizeTree::visit(Bytes id,Bytes parent) {
    while (parent) {
        id=parent;
        parent=get(id).parent;
    }
    recent[{scope,key(id)}]=batch;
}

void SizeTree::attach(Bytes id,Bytes parent) {
    if (saturated) return;
    TreeQuery(statement("UPDATE dirs SET parent=? WHERE scope=? AND id=?"),{key(parent),scope,key(id)}).next();
    if (parent) {
        TreeQuery(statement("DELETE FROM roots WHERE scope=? AND id=?"),{scope,key(id)}).next();
        return;
    }
    TreeQuery(statement("INSERT OR IGNORE INTO roots VALUES(?,?)"),{scope,key(id)}).next();
}

void SizeTree::prepare(Bytes id,Bytes parent,const CachedDirectory& previous,const vector<Bytes>& current) {
    // Pending parents stay dirty across cancellation. Completed children can still be reused.
    if (saturated) return;
    if (previous.state==CachedDirectory::Missing) {
        // Once the reserve is reached, finish measuring without marking incomplete ancestors clean.
        if (inserted++%2048==0 && usedPages()>=highWater) {
            saturated=true;
            return;
        }
        TreeQuery(statement("INSERT INTO dirs VALUES(?,?,?,0,0,2)"),{scope,key(id),key(parent)}).next();
        if (!parent) TreeQuery(statement("INSERT INTO roots VALUES(?,?)"),{scope,key(id)}).next();
        return;
    }
    invalidate(id,CachedDirectory::Contents);
    if (parent!=previous.parent) attach(id,parent);
    vector<Bytes> old;
    children(id,old);
    for (const auto child:old) {
        if (!std::binary_search(current.begin(),current.end(),child)) attach(child,0);
    }
}

void SizeTree::put(Bytes id,Bytes parent,Bytes direct,Bytes total) {
    if (saturated) return;
    const auto sql=compact?"INSERT OR REPLACE INTO dirs VALUES(?1,?2,?3,?4,nullif(?5,?4),0)":
                           "INSERT OR REPLACE INTO dirs VALUES(?,?,?,?,?,0)";
    TreeQuery(statement(sql),{scope,key(id),key(parent),direct,total}).next();
}

void SizeTree::propagate(Bytes parent) {
    while (parent && !saturated) {
        const auto node=get(parent);
        if (node.state!=CachedDirectory::Descendants) return;
        Bytes total=node.direct;
        {
            TreeQuery rows(statement("SELECT coalesce(total,direct),state FROM dirs INDEXED BY lineage WHERE scope=? AND parent=?"),{scope,key(parent)});
            while (rows.next()) {
                if (rows.value(1)!=CachedDirectory::Clean) return;
                total+=rows.value();
            }
        }
        put(parent,node.parent,node.direct,total);
        parent=node.parent;
    }
}

void SizeTree::trim(int used,int roots) {
    struct Candidate {
        Bytes volume,id;
        unsigned last;
        bool branch,clean;
    };
    vector<Candidate> candidates;
    {
        TreeQuery list(statement("SELECT r.scope,r.id,d.state,EXISTS(SELECT 1 FROM dirs c INDEXED BY lineage "
                                 "WHERE c.scope=r.scope AND c.parent=r.id) FROM roots r "
                                 "JOIN dirs d ON d.scope=r.scope AND d.id=r.id ORDER BY r.rowid"));
        while (list.next()) {
            const auto seen=recent.find({list.value(),list.value(1)});
            const auto last=seen==recent.end()?0:seen->second;
            candidates.push_back({list.value(),list.value(1),last,list.value(3)!=0,list.value(2)==0});
        }
    }
    std::stable_sort(candidates.begin(),candidates.end(),[](const Candidate& a,const Candidate& b) {
        return std::tie(a.last,a.branch,a.clean)<std::tie(b.last,b.branch,b.clean);
    });
    const int target=std::min(used,lowWater);
    const int targetRoots=roots>maxRoots?maxRoots-2048:maxRoots;
    int leaves=0;
    for (const auto& item:candidates) {
        if (item.branch || leaves==128) {
            used=usedPages();
            leaves=0;
        }
        if (roots<=targetRoots && used<=target) break;
        if (roots==1 && item.branch && item.last==batch) break;
        if (!item.branch) {
            TreeQuery(statement("DELETE FROM dirs WHERE scope=? AND id=?"),{item.volume,item.id}).next();
            ++leaves;
        }
        if (item.branch) {
            TreeQuery(statement("WITH RECURSIVE old(id) AS (SELECT ?2 UNION ALL "
                                "SELECT d.id FROM dirs d INDEXED BY lineage JOIN old ON d.parent=old.id WHERE d.scope=?1) "
                                "DELETE FROM dirs WHERE scope=?1 AND id IN (SELECT id FROM old)"),
                      {item.volume,item.id}).next();
            used=usedPages();
        }
        TreeQuery(statement("DELETE FROM roots WHERE scope=? AND id=?"),{item.volume,item.id}).next();
        recent.erase({item.volume,item.id});
        --roots;
    }
}

void SizeTree::commit(const Catalog& journal) {
    if (persisted<0 || sqlite3_total_changes(db)!=before || journal.cursor-persisted>=4*1024*1024) {
        const auto sql=compact?"UPDATE volumes SET journal=?2,cursor=?3 WHERE scope=?1":
                               "INSERT OR REPLACE INTO volumes VALUES(?,?,?)";
        TreeQuery(statement(sql),{scope,journal.journal,Bytes(journal.cursor)}).next();
    }
    const auto roots=scalar("SELECT count(*) FROM roots");
    const auto pages=usedPages();
    if (roots>maxRoots || pages>=highWater) trim(pages,roots);
    exec("COMMIT");
    cursors[scope]=journal.cursor;
}

bool SizeTree::maintain(const Path& file,std::function<bool()> idle) {
    if (!db) open(file);
    if (compact) {
        if (!maintenance || !idle()) return maintenance;
        exec("PRAGMA incremental_vacuum(128)");
        maintenance=scalar("PRAGMA freelist_count")>=128;
        return maintenance;
    }
    // Build beside the old database. A foreground request can interrupt the copy without touching the original.
    close();
    const Path staging=file.native()+L".compact";
    DeleteFileW(staging.c_str());
    try {
        SizeTree next;
        next.open(staging);
        {
            TreeQuery attach(next.statement("ATTACH DATABASE ? AS prior"));
            checkSql(sqlite3_bind_text16(attach.stmt,1,file.c_str(),-1,SQLITE_TRANSIENT));
            attach.next();
        }
        sqlite3_progress_handler(next.db,8192,[](void* context)->int {
            return !(*static_cast<decltype(idle)*>(context))();
        },&idle);
        next.exec("BEGIN; DROP INDEX main.lineage;"
                  "INSERT INTO volumes(tag,journal,cursor) SELECT scope,journal,cursor FROM prior.volumes ORDER BY scope;"
                  "INSERT INTO dirs SELECT v.scope,(d.id<<16)|((d.id>>48)&65535),"
                  "(d.parent<<16)|((d.parent>>48)&65535),d.direct,nullif(d.total,d.direct),d.state "
                  "FROM prior.dirs d JOIN volumes v ON v.tag=d.scope ORDER BY 1,2;"
                  "CREATE INDEX main.lineage ON dirs(scope,parent);"
                  "INSERT INTO roots(rowid,scope,id) SELECT r.rowid,v.scope,(r.id<<16)|((r.id>>48)&65535) "
                  "FROM prior.roots r JOIN volumes v ON v.tag=r.scope ORDER BY r.rowid;"
                  "COMMIT;");
        if (next.scalar("SELECT (SELECT count(*) FROM dirs)!=(SELECT count(*) FROM prior.dirs) OR "
                        "(SELECT count(*) FROM roots)!=(SELECT count(*) FROM prior.roots)")) throw Error{SQLITE_CORRUPT};
        next.close();
        if (idle() && MoveFileExW(staging.c_str(),file.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) return false;
    } catch (Error error) {
        DeleteFileW(staging.c_str());
        if (error.code==SQLITE_INTERRUPT) return true;
        throw;
    }
    DeleteFileW(staging.c_str());
    return true;
}
