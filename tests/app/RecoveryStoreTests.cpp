#include "app/AutosaveStore.h"
#include "document/BzcFile.h"
#include "assembly/AssemblyFile.h"
#include <doctest.h>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <random>
#include <format>
namespace fs=std::filesystem; using namespace bz; using namespace bz::app;
namespace {struct Folder{fs::path p;Folder(){p=fs::temp_directory_path()/std::format("bz-recovery-{}-{}",std::chrono::steady_clock::now().time_since_epoch().count(),std::random_device{}());REQUIRE(fs::create_directory(p));}~Folder(){std::error_code e;fs::remove_all(p,e);}};
std::string Name(const fs::path&p){auto d=doc::LoadBzc(p);REQUIRE(d);return d->info.name;}
void Put(const fs::path&p,std::string_view s){std::ofstream(p)<<s;}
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
