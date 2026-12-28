#include "assembly/SaveTransaction.h"
#include "assembly/Handoff.h"
#include "core/AtomicFile.h"
#include "core/PathText.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <fstream>
#include <optional>
#include <set>
#include <map>
#include <mutex>
#include <stdexcept>
#if defined(_WIN32)
#define NOMINMAX
#include <windows.h>
#else
#include <sys/file.h>
#include <sys/stat.h>
#if defined(__linux__)
#include <sys/syscall.h>
#include <linux/fs.h>
#endif
#endif
namespace bz::assembly {
namespace {
namespace fs=std::filesystem;
using Json=nlohmann::json;
using handoff::Sha256Hex;
using handoff::RandomHex;
constexpr const char* journalName="assembly-save.json";
const Error blocked{"Незавершённое сохранение сборки: требуется восстановление. Не изменяйте связанные файлы; резервные копии сохранены."};

bool absent(const fs::path& p) {
    std::error_code e; auto s=fs::symlink_status(p,e);
    return s.type()==fs::file_type::not_found && (!e||e==std::errc::no_such_file_or_directory);
}
bool regular(const fs::path& p) {
    std::error_code e;
    if(!fs::is_regular_file(fs::symlink_status(p,e))||e)return false;
    return fs::hard_link_count(p,e)==1 && !e;
}
std::optional<std::string> bytes(const fs::path& p) {
    if(!regular(p))return {};
    std::ifstream in(p,std::ios::binary);
    if(!in)return {};
    std::string b((std::istreambuf_iterator<char>(in)),{});
    if(in.bad())return {};
    return b;
}
std::optional<std::string> digest(const fs::path& p) {
    auto b=bytes(p); if(!b)return {}; return Sha256Hex(*b);
}
bool matches(const fs::path& p, const std::string& hash) {
    return hash.empty()?absent(p):digest(p)==hash;
}
bool syncDir(const fs::path& p) {
#if defined(_WIN32)
    // Windows directory FlushFileBuffers is not generally supported. The
    // replacements below use MOVEFILE_WRITE_THROUGH; native power-loss
    // durability is a separate acceptance gate.
    (void)p;return true;
#else
    const int fd=::open(p.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if(fd<0)return false;
    const bool ok=::fsync(fd)==0;
    ::close(fd);
    return ok;
#endif
}
bool move(const fs::path& from,const fs::path& to,bool replace) {
#if defined(_WIN32)
    return MoveFileExW(from.c_str(),to.c_str(),MOVEFILE_WRITE_THROUGH|(replace?MOVEFILE_REPLACE_EXISTING:0))!=0 && syncDir(to.parent_path());
#else
    if(replace) {
        if(::rename(from.c_str(),to.c_str())!=0)return false;
    } else {
        // A single exclusive rename, no window with two hardlinks.
#if defined(__linux__)
        if(::syscall(SYS_renameat2,AT_FDCWD,from.c_str(),AT_FDCWD,to.c_str(),RENAME_NOREPLACE)!=0)return false;
#elif defined(__APPLE__)
        if(::renamex_np(from.c_str(),to.c_str(),RENAME_EXCL)!=0)return false;
#else
        return false; // unsupported exclusive publication: fail closed
#endif
    }
    return syncDir(to.parent_path());
#endif
}
bool removeOwned(const fs::path& p) {
    if(absent(p))return true;
    if(!regular(p))return false;
    std::error_code e;return fs::remove(p,e)&&!e&&syncDir(p.parent_path());
}
class ProfileLock {
public:
 explicit ProfileLock(const fs::path& profile,const char* name="assembly-save.lock") {
    std::error_code ec;fs::create_directories(profile,ec);if(ec)return;
    const auto p=profile/name;
#if defined(_WIN32)
    h=CreateFileW(p.c_str(),GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if(h==INVALID_HANDLE_VALUE)return;
    BY_HANDLE_FILE_INFORMATION info{};OVERLAPPED o{};
    ok=GetFileInformationByHandle(h,&info) && !(info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)
        && info.nNumberOfLinks==1 && LockFileEx(h,LOCKFILE_EXCLUSIVE_LOCK|LOCKFILE_FAIL_IMMEDIATELY,0,1,0,&o);
#else
    fd=::open(p.c_str(),O_CREAT|O_RDWR|O_CLOEXEC|O_NOFOLLOW,0600);
    if(fd<0)return;
    struct stat s{};ok=::fstat(fd,&s)==0&&S_ISREG(s.st_mode)&&s.st_nlink==1&&::flock(fd,LOCK_EX|LOCK_NB)==0;
#endif
 }
 ~ProfileLock(){
#if defined(_WIN32)
    if(h!=INVALID_HANDLE_VALUE)CloseHandle(h);
#else
    if(fd>=0)::close(fd);
#endif
 }
 bool ok=false;
private:
#if defined(_WIN32)
 HANDLE h=INVALID_HANDLE_VALUE;
#else
 int fd=-1;
#endif
};
bool hex(const std::string& s,std::size_t n) {
    return s.size()==n && std::all_of(s.begin(),s.end(),[](char c){return(c>='0'&&c<='9')||(c>='a'&&c<='f');});
}
bool sameTarget(const fs::path& a,const fs::path& b) {
    std::error_code e;
    if(fs::equivalent(a,b,e)&&!e)return true;
#if defined(_WIN32)
    return CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_EQUAL;
#else
    return a==b;
#endif
}
bool under(const fs::path& root,const fs::path& child) {
    auto rel=child.lexically_relative(root);return !rel.empty()&&rel!="."&&!rel.is_absolute()&&*rel.begin()!="..";
}
// Existing parents must be canonical, no linked subdirectories or aliases.
bool safeTarget(const fs::path& root,const fs::path& target) {
    if(!under(root,target)||target!=target.lexically_normal())return false;
    std::error_code e;
    auto parent=fs::canonical(target.parent_path(),e);
    return !e&&parent==target.parent_path()&&(regular(target)||absent(target));
}
struct Row {fs::path target,stage,backup; std::string oldHash,newHash; bool stageOwned=true,backupOwned=true;};
Row row(const fs::path& target,const std::string& id,std::size_t i,std::string oldHash,std::string newHash) {
    // Derive sidecars; never accept arbitrary backup or staging paths from JSON.
    auto prefix=target.parent_path()/PathFromUtf8(".bz-save-"+id+"-"+std::to_string(i));
    auto stage=prefix;stage+=".new";auto backup=prefix;backup+=".old";
    return {target,stage,backup,std::move(oldHash),std::move(newHash)};
}
bool journalWrite(const fs::path& profile,const Json& data) {
    const auto path=profile/journalName;
    auto temp=path;temp+=PathFromUtf8("."+RandomHex(16)+".tmp");
    if(WriteExclusiveDurable(temp,data.dump())!=LocalWriteResult::Ok)return false;
    if(!move(temp,path,!absent(path))){if(matches(temp,Sha256Hex(data.dump())))removeOwned(temp);return false;}
    return syncDir(profile);
}
bool journalRemove(const fs::path& profile) {
    return removeOwned(profile/journalName);
}
bool cleanup(const std::vector<Row>& rows) {
    bool ok=true;
    for(const Row& r:rows){
        if(r.stageOwned&&!absent(r.stage)&&matches(r.stage,r.newHash))ok=removeOwned(r.stage)&&ok;
        if(r.backupOwned&&!absent(r.backup)&&!r.oldHash.empty()&&matches(r.backup,r.oldHash))ok=removeOwned(r.backup)&&ok;
    }
    return ok;
}
Status recoverLocked(const fs::path& profile) {
    auto path=profile/journalName;
    if(absent(path))return Status::Ok();
    try {
        auto raw=bytes(path);if(!raw)return blocked;
        Json wrapper=Json::parse(*raw);
        Json j=wrapper.at("data");
        if(wrapper.at("sha256")!=Sha256Hex(j.dump()))return blocked;
        if(j.at("version")!=1)return blocked;
        const auto id=j.at("id").get<std::string>();if(!hex(id,32))return blocked;
        bool committed=j.at("committed").get<bool>();
        const fs::path root=PathFromUtf8(j.at("root").get<std::string>());
        std::error_code e;if(!root.is_absolute()||fs::canonical(root,e)!=root||e)return blocked;
        std::vector<Row> rows;std::set<fs::path> targets;
        for(const auto& item:j.at("files")){
            const fs::path target=root/PathFromUtf8(item.at("relative").get<std::string>());
            auto old=item.at("old").get<std::string>(),now=item.at("new").get<std::string>();
            if(!safeTarget(root,target)||(!old.empty()&&!hex(old,64))||!hex(now,64)||std::ranges::any_of(targets,[&](const auto& other){return sameTarget(other,target);})||!targets.insert(target).second)return blocked;
            auto r=row(target,id,rows.size(),old,now);
            if(committed){if(!matches(target,now))return blocked;}
            else if((!matches(target,old)&&!matches(target,now))||(!old.empty()&&!matches(r.backup,old)))return blocked;
            rows.push_back(std::move(r));
        }
        if(rows.empty())return blocked;
        if(!committed){
            // Validate every member first. Never overwrite unknown external
            // modifications; keep every backup on any conflicting member.
            for(auto i=rows.rbegin();i!=rows.rend();++i){
                if(matches(i->target,i->oldHash))continue;
                if(!matches(i->target,i->newHash))return blocked;
                if(i->oldHash.empty()){if(!removeOwned(i->target))return blocked;}
                else {
                    auto data=bytes(i->backup);if(!data)return blocked;
                    auto tmp=i->backup;tmp+=".restore";
                    // A previous crash during rollback may have left this
                    // exact owned temporary; never consume foreign bytes.
                    if(!absent(tmp)&&!matches(tmp,i->oldHash))return blocked;
                    if(absent(tmp)&&WriteExclusiveDurable(tmp,*data)!=LocalWriteResult::Ok)return blocked;
                    if(!matches(i->target,i->newHash)||!move(tmp,i->target,true))return blocked;
                }
            }
            for(const Row& r:rows)if(!matches(r.target,r.oldHash))return blocked;
        }
        // Journal removed only after the consistency point; interrupted
        // cleanup leaves harmless sidecars rather than an ambiguous state.
        if(!journalRemove(profile))return blocked;
        cleanup(rows);return Status::Ok();
    }catch(...){return blocked;}
}
Json wrapped(const Json& j){return {{"data",j},{"sha256",Sha256Hex(j.dump())}};}
} // namespace
std::shared_ptr<void> AcquireAssemblyProfileLease(const fs::path& profile){
    static std::mutex mutex;static std::map<fs::path,std::weak_ptr<void>> leases;
    std::lock_guard guard(mutex);
    std::error_code e;auto key=fs::weakly_canonical(profile,e);if(e)return {};
    if(auto existing=leases[key].lock())return existing;
    auto lease=std::make_shared<ProfileLock>(profile,"assembly-profile.lock");
    if(!lease->ok)return {};
    leases[key]=lease;return lease;
}
Status RecoverAssemblySave(const fs::path& profile){
    ProfileLock lock(profile);if(!lock.ok)return blocked;return recoverLocked(profile);
}
Status SaveAssemblyImages(const fs::path& profile,const fs::path& assembly,const std::vector<SaveImage>& images,
                          const std::function<void(std::size_t)>& checkpoint) {
    ProfileLock lock(profile);if(!lock.ok)return blocked;
    if(auto recovered=recoverLocked(profile);!recovered)return recovered;
    std::vector<Row> rows;
    auto journal=profile/journalName;bool prepared=false, committed=false;
    const auto fail=[&]()->Status{
        if(committed)return Status::Ok();
        if(prepared||!absent(journal)){if(auto recovered=recoverLocked(profile);!recovered)return recovered;}
        else cleanup(rows);
        return Error{"Не удалось сохранить сборку: прежние файлы сохранены."};
    };
    try{
        std::error_code ec;const fs::path absoluteAssembly=fs::absolute(assembly,ec);
        if(ec)return fail();
        const fs::path root=fs::canonical(absoluteAssembly.parent_path(),ec);
        if(ec||images.empty())return fail();
        auto absolute=[&](const fs::path& p){
            auto raw=fs::absolute(p,ec).lexically_normal();if(ec)return fs::path{};
            auto parent=fs::canonical(raw.parent_path(),ec);
            return ec||parent!=raw.parent_path()?fs::path{}:parent/raw.filename();
        };
        if(absolute(images.back().target)!=absolute(assembly))return fail();
        const auto id=RandomHex(16);std::set<fs::path> seen;Json list=Json::array();
        for(const auto& image:images){
            const auto target=absolute(image.target);
            // Reject symlink aliases through parent instead of normalising them.
            if(target.empty()||!safeTarget(root,target)||std::ranges::any_of(seen,[&](const auto& other){return sameTarget(other,target);})||!seen.insert(target).second)return fail();
            const bool missing=absent(target);
            if(!image.replace&&!missing)return fail();
            auto old=missing?std::optional<std::string>{std::string{}}:bytes(target);
            if(!old)return fail();
            const auto original=missing?std::string{}:Sha256Hex(*old);
            if(image.expectedOld && *image.expectedOld!=original)return fail();
            if(!matches(target,original))return fail();
            Row r=row(target,id,rows.size(),original,Sha256Hex(image.bytes));
            r.stageOwned=r.backupOwned=false;
            if(!absent(r.stage)||!absent(r.backup))return fail();
            rows.push_back(r);
            if(!r.oldHash.empty()) {
                if(WriteExclusiveDurable(r.backup,*old)!=LocalWriteResult::Ok)return fail();
                rows.back().backupOwned=true;
            }
            if(WriteExclusiveDurable(r.stage,image.bytes)!=LocalWriteResult::Ok)return fail();
            rows.back().stageOwned=true;
            if(!syncDir(target.parent_path()))return fail();
            if(!matches(r.stage,r.newHash)||(!r.oldHash.empty()&&!matches(r.backup,r.oldHash)))return fail();
            list.push_back({{"relative",ToUtf8(target.lexically_relative(root))},{"old",r.oldHash},{"new",r.newHash}});
        }
        Json data={{"version",1},{"root",ToUtf8(root)},{"id",id},{"committed",false},{"files",list}};
        if(!journalWrite(profile,wrapped(data)))return fail();
        prepared=true;if(checkpoint)checkpoint(0);
        std::size_t n=0;
        for(const Row& r:rows){
            if(!matches(r.target,r.oldHash)||!matches(r.stage,r.newHash)||!move(r.stage,r.target,!r.oldHash.empty()))return fail();
            if(checkpoint)checkpoint(++n);
        }
        for(const auto& r:rows)if(!matches(r.target,r.newHash))return fail();
        data["committed"]=true;
        if(!journalWrite(profile,wrapped(data))){
            // If COMMITTED replacement occurred but its durability barrier
            // failed, retain journal and backups for the next recovery; never
            // claim that the old set was restored.
            if(auto raw=bytes(journal);raw&&*raw==wrapped(data).dump())return blocked;
            return fail();
        }
        committed=true;
        if(checkpoint)checkpoint(rows.size()+1);
        // Durable COMMITTED means save succeeded; a cleanup error cannot turn
        // it into a failed save and trigger duplicate publication.
        if(journalRemove(profile))cleanup(rows);
        return Status::Ok();
    }catch(...){return fail();}
}
}
