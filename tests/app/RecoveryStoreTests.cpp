#include "app/AutosaveStore.h"
#include "document/BzcFile.h"
#include "assembly/AssemblyFile.h"
#include <doctest.h>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <random>
#include <format>
#include <sstream>
#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif
namespace fs=std::filesystem; using namespace bz; using namespace bz::app;
namespace {struct Folder{fs::path p;Folder(){p=fs::temp_directory_path()/std::format("bz-recovery-{}-{}",std::chrono::steady_clock::now().time_since_epoch().count(),std::random_device{}());REQUIRE(fs::create_directory(p));}~Folder(){std::error_code e;fs::remove_all(p,e);}};
std::string Name(const fs::path&p){auto d=doc::LoadBzc(p);REQUIRE(d);return d->info.name;}
void Put(const fs::path&p,std::string_view s){std::ofstream(p)<<s;}
std::string Get(const fs::path& p){std::ifstream in(p);REQUIRE(in);std::ostringstream s;s<<in.rdbuf();return s.str();}
Expected<RecoverableDocument> Write(const fs::path&p,std::string name){doc::Document d;d.info.name=name;RecoverableDocument rec;rec.title=name;rec.original=p.parent_path()/"original.bzc";rec.copy=p/"copy.bzc";rec.savedAt="QA";if(auto s=doc::SaveBzc(d,rec.copy,"qa");!s)return s.GetError();return rec;}}
TEST_CASE("A1 recovery store keeps previous committed generation on failed callback and missing manifest"){
 Folder f;auto p=f.p/"session";REQUIRE(CommitRecovery(p,[](auto x){return Write(x,"First");}));auto r=FindRecovery(p);REQUIRE(r);CHECK(Name(r->copy)=="First");auto prior=r->copy;
 CHECK_FALSE(CommitRecovery(p,[](auto x)->Expected<RecoverableDocument>{auto a=Write(x,"Failed");REQUIRE(a);return Error{"synthetic failure after local file"};}));r=FindRecovery(p);REQUIRE(r);CHECK(r->copy==prior);CHECK(Name(r->copy)=="First");
 CHECK_FALSE(CommitRecovery(p,[](auto x)->Expected<RecoverableDocument>{auto a=Write(x,"MetadataFail");REQUIRE(a);fs::create_directory(x/"info.json.saving");return a;}));r=FindRecovery(p);REQUIRE(r);CHECK(Name(r->copy)=="First");
 REQUIRE(CommitRecovery(p,[](auto x){return Write(x,"Second");}));r=FindRecovery(p);REQUIRE(r);CHECK(Name(r->copy)=="Second");Put(r->copy,"damaged");r=FindRecovery(p);REQUIRE(r);CHECK(Name(r->copy)=="First");CHECK(r->partial);
}
TEST_CASE("A1 recovery fallback from corrupt legacy manifest is unbound and preserves source"){
 Folder f;auto p=f.p;doc::Document d;d.info.name="Legacy";REQUIRE(doc::SaveBzc(d,p/"copy2.bzc","qa"));Put(p/"info.json","{");auto r=FindRecovery(p);REQUIRE(r);CHECK(r->metadataMissing);CHECK(r->original.empty());CHECK(Name(r->copy)=="Legacy");CHECK(fs::exists(p/"info.json"));
}
TEST_CASE("A1 committed recovery keeps at most three complete generations"){
 Folder f;for(int n=1;n<=5;++n)REQUIRE(CommitRecovery(f.p,[&](auto x){return Write(x,std::to_string(n));}));std::size_t count=0;for(auto& x:fs::directory_iterator(f.p))if(x.is_directory())++count;CHECK(count==3);auto r=FindRecovery(f.p);REQUIRE(r);CHECK(Name(r->copy)=="5");
}
TEST_CASE("A1 assembly generation keeps edited parts with its matching metadata and falls back on lost part"){
 Folder f;auto writer=[](const fs::path& stage,std::string name)->Expected<RecoverableDocument>{assembly::Assembly a;a.AddComponent("original.bzc","P");RecoverableDocument rec;rec.title=name;rec.original=stage.parent_path()/"a.bza";rec.copy=stage/"copy.bzc";rec.savedAt="QA";if(auto s=assembly::SaveAssembly(a,rec.copy,"qa");!s)return s.GetError();fs::create_directory(stage/"parts");doc::Document d;d.info.name=name;auto path=stage/"parts"/"part1.bzc";if(auto s=doc::SaveBzc(d,path,"qa");!s)return s.GetError();rec.parts.push_back({stage.parent_path()/"original.bzc",path,false});return rec;};
 REQUIRE(CommitRecovery(f.p,[&](auto x){return writer(x,"First");}));REQUIRE(CommitRecovery(f.p,[&](auto x){return writer(x,"Second");}));auto r=FindRecovery(f.p);REQUIRE(r);REQUIRE(r->parts.size()==1);CHECK(Name(r->parts[0].copy)=="Second");fs::remove(r->parts[0].copy);r=FindRecovery(f.p);REQUIRE(r);CHECK(r->partial);REQUIRE(r->parts.size()==1);CHECK(Name(r->parts[0].copy)=="First");CHECK(fs::exists(f.p/"gen-2"/"copy.bzc"));
}
TEST_CASE("A1 valid ZIP with lossy recipe or incomplete metadata never displaces a complete recovery"){
 Folder f;REQUIRE(CommitRecovery(f.p,[](auto x){return Write(x,"First");}));REQUIRE(CommitRecovery(f.p,[](auto x){return Write(x,"Second");}));auto r=FindRecovery(f.p);REQUIRE(r);auto newer=r->copy;
 REQUIRE(doc::WriteBzcArchive(newer,"part","qa","",R"({"part":{"name":"Damaged"},"features":[{"id":2,"type":"workplane"},{"id":3,"type":5}]})"));r=FindRecovery(f.p);REQUIRE(r);CHECK(Name(r->copy)=="First");CHECK(r->partial);CHECK(fs::exists(newer));
 REQUIRE(CommitRecovery(f.p,[](auto x){return Write(x,"Third");}));r=FindRecovery(f.p);REQUIRE(r);auto newest=r->copy.parent_path();Put(newest/"info.json",R"({"title":"Bad metadata","original":"not-bound.bzc","savedAt":"QA"})");r=FindRecovery(f.p);REQUIRE(r);CHECK(Name(r->copy)=="First");CHECK(r->partial);CHECK(fs::exists(newest/"copy.bzc"));
}
TEST_CASE("A1 repeated incomplete generations never evict last complete recovery"){
 Folder f;REQUIRE(CommitRecovery(f.p,[](auto x){return Write(x,"Complete");}));
 for(int n=1;n<=4;++n)REQUIRE(CommitRecovery(f.p,[&](const fs::path& stage)->Expected<RecoverableDocument>{auto rec=Write(stage,std::format("Partial {}",n));if(!rec)return rec.GetError();auto saved=doc::WriteBzcArchive(rec->copy,"part","qa","",R"({"part":{"name":"Partial"},"features":[{"id":2,"type":"workplane"},{"id":3,"type":5}]})");if(!saved)return saved.GetError();return rec;}));
 auto recovery=FindRecovery(f.p);REQUIRE(recovery);CHECK(Name(recovery->copy)=="Complete");CHECK(recovery->partial);CHECK(fs::exists(f.p/"gen-1"/"copy.bzc"));CHECK(fs::exists(f.p/"gen-5"/"copy.bzc"));CHECK(fs::exists(f.p/"gen-4"/"copy.bzc"));std::size_t count=0;for(auto& x:fs::directory_iterator(f.p))if(x.is_directory())++count;CHECK(count==3);
}
TEST_CASE("A1 recovery rejects valid but mismatched metadata and intact replacement payload"){
 Folder f;
 REQUIRE(CommitRecovery(f.p,[](auto x){return Write(x,"First");}));
 REQUIRE(CommitRecovery(f.p,[](auto x){return Write(x,"Second");}));
 // Real, syntactically valid metadata pointing to a different file.
 const auto fresh=f.p/"gen-2";
 auto info=Get(fresh/"info.json");
 const auto pos=info.find("original.bzc");REQUIRE(pos!=std::string::npos);info.replace(pos,12,"foreign.bzc");Put(fresh/"info.json",info);
 auto r=FindRecovery(f.p);REQUIRE(r);CHECK(Name(r->copy)=="First");CHECK(r->partial);
 REQUIRE(CommitRecovery(f.p,[](auto x){return Write(x,"Third");}));
 doc::Document wrong;wrong.info.name="Unrelated";REQUIRE(doc::SaveBzc(wrong,f.p/"gen-3"/"copy.bzc","qa"));
 r=FindRecovery(f.p);REQUIRE(r);CHECK(Name(r->copy)=="First");CHECK(r->partial);
}
TEST_CASE("A1 recovery does not bind a lone metadata mismatch to its original"){
 Folder f;REQUIRE(CommitRecovery(f.p,[](auto x){return Write(x,"Only");}));
 auto p=f.p/"gen-1"/"info.json";auto info=Get(p);
 const auto pos=info.find("original.bzc");REQUIRE(pos!=std::string::npos);info.replace(pos,12,"foreign.bzc");Put(p,info);
 auto r=FindRecovery(f.p);REQUIRE(r);CHECK(r->original.empty());CHECK(r->metadataMissing);CHECK(r->partial);CHECK(Name(r->copy)=="Only");
}
TEST_CASE("A1 recovery treats a missing seal or failed seal write as incomplete"){
 Folder f;
 REQUIRE(CommitRecovery(f.p,[](auto x){return Write(x,"First");}));
 REQUIRE(CommitRecovery(f.p,[](auto x){return Write(x,"Second");}));
 fs::remove(f.p/"gen-2"/"integrity.json");
 auto r=FindRecovery(f.p);REQUIRE(r);CHECK(Name(r->copy)=="First");CHECK(r->partial);
 CHECK_FALSE(CommitRecovery(f.p,[](auto x){auto rec=Write(x,"SealWriteFailed");fs::create_directory(x/"integrity.json.saving");return rec;}));
 CHECK_FALSE(fs::exists(f.p/"gen-3"));r=FindRecovery(f.p);REQUIRE(r);CHECK(Name(r->copy)=="First");
}
TEST_CASE("A1 recovery rejects an assembly edited-part replacement even when it is a valid BZC"){
 Folder f;
 auto writer=[](const fs::path& stage,std::string name)->Expected<RecoverableDocument>{
  assembly::Assembly a;a.AddComponent("original.bzc","P");RecoverableDocument rec;rec.title=name;rec.original=stage.parent_path()/"a.bza";rec.copy=stage/"copy.bzc";rec.savedAt="QA";
  if(auto s=assembly::SaveAssembly(a,rec.copy,"qa");!s)return s.GetError();
  fs::create_directory(stage/"parts");doc::Document d;d.info.name=name;auto path=stage/"parts"/"part1.bzc";if(auto s=doc::SaveBzc(d,path,"qa");!s)return s.GetError();rec.parts.push_back({stage.parent_path()/"original.bzc",path,false});return rec;
 };
 REQUIRE(CommitRecovery(f.p,[&](auto x){return writer(x,"First");}));
 REQUIRE(CommitRecovery(f.p,[&](auto x){return writer(x,"Second");}));
 doc::Document other;other.info.name="Unrelated";REQUIRE(doc::SaveBzc(other,f.p/"gen-2"/"parts"/"part1.bzc","qa"));
 auto r=FindRecovery(f.p);REQUIRE(r);CHECK(r->partial);REQUIRE(r->parts.size()==1);CHECK(Name(r->parts[0].copy)=="First");
 fs::remove_all(f.p/"gen-1");r=FindRecovery(f.p);REQUIRE(r);CHECK(r->partial);CHECK(r->parts.empty());
}
TEST_CASE("A1 recovery retains backward compatibility for older unsealed committed generations"){
 Folder f;auto p=f.p/"gen-1";REQUIRE(fs::create_directory(p));REQUIRE(Write(p,"Legacy committed"));
 auto info=R"({"title":"Legacy committed","original":"original.bzc","savedAt":"QA","parts":[]})";
 Put(p/"info.json",info);auto r=FindRecovery(f.p);REQUIRE(r);CHECK(r->partial);CHECK(r->sourceChanged);CHECK(Name(r->copy)=="Legacy committed");
}
#if !defined(_WIN32)
TEST_CASE("A1 recovery survives actual process death before manifest publication"){
 Folder f;
 REQUIRE(CommitRecovery(f.p,[](auto x){return Write(x,"First");}));
 auto child=::fork();REQUIRE(child>=0);
 if(child==0){CommitRecovery(f.p,[](auto x)->Expected<RecoverableDocument>{auto rec=Write(x,"Interrupted");if(!rec)::_exit(79);::_exit(77);});::_exit(78);}
 int status=0;REQUIRE(::waitpid(child,&status,0)==child);REQUIRE(WIFEXITED(status));CHECK(WEXITSTATUS(status)==77);
 CHECK(fs::exists(f.p/"gen-2.pending"/"copy.bzc"));CHECK_FALSE(fs::exists(f.p/"gen-2"));
 auto reader=::fork();REQUIRE(reader>=0);
 if(reader==0){auto rec=FindRecovery(f.p);if(!rec || !rec->partial || Name(rec->copy)!="First")::_exit(80);::_exit(0);}
 REQUIRE(::waitpid(reader,&status,0)==reader);REQUIRE(WIFEXITED(status));CHECK(WEXITSTATUS(status)==0);
 REQUIRE(CommitRecovery(f.p,[](auto x){return Write(x,"Retry");}));
 auto r=FindRecovery(f.p);REQUIRE(r);CHECK(Name(r->copy)=="Retry");
}
#endif

TEST_CASE("A1 cached recovery selection must be revalidated before opening") {
 Folder f;REQUIRE(CommitRecovery(f.p,[](auto x){return Write(x,"First");}));
 auto selected=FindRecovery(f.p);REQUIRE(selected);CHECK(RevalidateRecovery(*selected));
 doc::Document wrong;wrong.info.name="Replacement";REQUIRE(doc::SaveBzc(wrong,selected->copy,"qa"));
 CHECK_FALSE(RevalidateRecovery(*selected));
 auto fresh=FindRecovery(f.p);REQUIRE(fresh);CHECK(fresh->partial);CHECK(RevalidateRecovery(*fresh));
}
TEST_CASE("A1 persisted source changes prevent stale autosave binding") {
 Folder f;doc::Document original;original.info.name="Before";REQUIRE(doc::SaveBzc(original,f.p/"original.bzc","qa"));
 REQUIRE(CommitRecovery(f.p,[](auto x){return Write(x,"Unsaved work");}));
 auto selected=FindRecovery(f.p);REQUIRE(selected);CHECK_FALSE(selected->partial);
 original.info.name="Later committed save";REQUIRE(doc::SaveBzc(original,f.p/"original.bzc","qa"));
 CHECK_FALSE(RevalidateRecovery(*selected));auto fresh=FindRecovery(f.p);REQUIRE(fresh);CHECK(fresh->partial);
 CHECK(Name(f.p/"original.bzc")=="Later committed save");
}
TEST_CASE("A1 cached selection rejects changed metadata and newly committed generation") {
 Folder f;REQUIRE(CommitRecovery(f.p,[](auto x){return Write(x,"First");}));
 auto selected=FindRecovery(f.p);REQUIRE(selected);auto p=selected->copy.parent_path()/"info.json";
 auto info=Get(p);const auto pos=info.find("original.bzc");REQUIRE(pos!=std::string::npos);info.replace(pos,12,"foreign.bzc");Put(p,info);
 CHECK_FALSE(RevalidateRecovery(*selected));auto partial=FindRecovery(f.p);REQUIRE(partial);CHECK(partial->metadataMissing);CHECK(RevalidateRecovery(*partial));
 REQUIRE(CommitRecovery(f.p,[](auto x){return Write(x,"New generation");}));CHECK_FALSE(RevalidateRecovery(*partial));
}
TEST_CASE("A1 original source and edited part source versions are independently guarded") {
 Folder f;doc::Document base;base.info.name="Part base";REQUIRE(doc::SaveBzc(base,f.p/"part.bzc","qa"));
 REQUIRE(CommitRecovery(f.p,[&](const fs::path& stage)->Expected<RecoverableDocument>{
  assembly::Assembly a;a.AddComponent("part.bzc","P");RecoverableDocument rec;rec.title="Assembly";rec.original=f.p/"source.bza";rec.copy=stage/"copy.bzc";rec.savedAt="QA";
  if(auto s=assembly::SaveAssembly(a,rec.copy,"qa");!s)return s.GetError();
  fs::create_directory(stage/"parts");auto path=stage/"parts"/"part1.bzc";if(auto s=doc::SaveBzc(base,path,"qa");!s)return s.GetError();rec.parts.push_back({f.p/"part.bzc",path,false});return rec;
 }));
 auto selected=FindRecovery(f.p);REQUIRE(selected);CHECK_FALSE(selected->partial);
 base.info.name="Part newer on disk";REQUIRE(doc::SaveBzc(base,f.p/"part.bzc","qa"));
 CHECK_FALSE(RevalidateRecovery(*selected));auto partial=FindRecovery(f.p);REQUIRE(partial);CHECK(partial->sourceChanged);CHECK(partial->partial);CHECK(Name(f.p/"part.bzc")=="Part newer on disk");
}
TEST_CASE("A1 cached naked unbound copy cannot silently change to another valid copy") {
 Folder f;auto p=f.p/"copy2.bzc";doc::Document d;d.info.name="First";REQUIRE(doc::SaveBzc(d,p,"qa"));auto selected=FindRecovery(f.p);REQUIRE(selected);CHECK(selected->metadataMissing);CHECK(RevalidateRecovery(*selected));
 d.info.name="Changed";REQUIRE(doc::SaveBzc(d,p,"qa"));CHECK_FALSE(RevalidateRecovery(*selected));
}
