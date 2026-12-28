#include "assembly/ProjectPack.h"
#include "assembly/AssemblyFile.h"
#include "document/BzcFile.h"
#include <doctest.h>
#include <miniz.h>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <format>
#include <random>
#include <string>
namespace fs=std::filesystem;
using namespace bz;
namespace {
struct Folder{fs::path p;
 Folder(){p=fs::temp_directory_path()/std::format("bz-a1-{}-{}",std::chrono::steady_clock::now().time_since_epoch().count(),std::random_device{}());REQUIRE(fs::create_directory(p));}
 ~Folder(){std::error_code ec;fs::remove_all(p,ec);}};
std::string Read(const fs::path&p){std::ifstream in(p,std::ios::binary);return {std::istreambuf_iterator<char>(in),{}};}
void Put(const fs::path&p,std::string_view s){std::ofstream(p,std::ios::binary)<<s;}
void Zip(const fs::path&p,const std::vector<std::pair<std::string,std::string>>& files){mz_zip_archive z{};REQUIRE(mz_zip_writer_init_heap(&z,0,0));for(auto&[name,data]:files)REQUIRE(mz_zip_writer_add_mem(&z,name.c_str(),data.data(),data.size(),0));void*b=nullptr;size_t n=0;REQUIRE(mz_zip_writer_finalize_heap_archive(&z,&b,&n));std::ofstream(p,std::ios::binary).write(static_cast<const char*>(b),static_cast<std::streamsize>(n));mz_free(b);mz_zip_writer_end(&z);}
std::string Manifest(std::string_view name,std::string_view entries,std::string_view main="a.bza"){return std::format(R"({{"format":"bzp","version":1,"name":"{}","main":"{}","files":{}}})",name,main,entries);}
}
TEST_CASE("A1 occupied save temp never overwrites unrelated bytes (including aliases)"){
 Folder f;auto dest=f.p/"part.bzc",other=f.p/"other.bzc",temp=f.p/"part.bzc.saving";doc::Document a,b;a.info.name="original";b.info.name="changed";REQUIRE(doc::SaveBzc(a,dest,"qa"));REQUIRE(doc::SaveBzc(a,other,"qa"));auto old=Read(dest),oldOther=Read(other);
 Put(temp,"owned elsewhere");CHECK_FALSE(doc::SaveBzc(b,dest,"qa"));CHECK(Read(temp)=="owned elsewhere");CHECK(Read(dest)==old);fs::remove(temp);
 std::error_code ec;fs::create_hard_link(other,temp,ec);if(!ec){CHECK_FALSE(doc::SaveBzc(b,dest,"qa"));CHECK(Read(other)==oldOther);CHECK(Read(dest)==old);fs::remove(temp);}else MESSAGE("hardlink unavailable, alias subcase skipped: ",ec.message());
 fs::create_symlink(other,temp,ec);if(!ec){CHECK_FALSE(doc::SaveBzc(b,dest,"qa"));CHECK(Read(other)==oldOther);CHECK(Read(dest)==old);CHECK(fs::is_symlink(temp));fs::remove(temp);}else MESSAGE("symlink unavailable, alias subcase skipped: ",ec.message());
 REQUIRE(doc::SaveBzc(b,dest,"qa"));auto d=doc::LoadBzc(dest);REQUIRE(d);CHECK(d->info.name=="changed");CHECK(Read(other)==oldOther);
}
TEST_CASE("A1 malformed structural arrays fail closed while valid empty lists still load"){
 CHECK_FALSE(doc::DocumentFromJson(R"({"features":{}})"));CHECK_FALSE(doc::DocumentFromJson(R"({"features":null})"));CHECK_FALSE(assembly::AssemblyFromJson(R"({"components":5})"));CHECK_FALSE(assembly::AssemblyFromJson(R"({"components":{}})"));CHECK(doc::DocumentFromJson(R"({"features":[]})"));CHECK(assembly::AssemblyFromJson(R"({"components":[]})"));
}
TEST_CASE("A1 project packing refuses source and component output, preserves owned temp and normal export"){
 Folder f;auto as=f.p/"a.bza",part=f.p/"p.bzc",out=f.p/"a.bzp";doc::Document d;d.info.name="part";REQUIRE(doc::SaveBzc(d,part,"qa"));assembly::Assembly a;a.AddComponent("p.bzc","P");REQUIRE(assembly::SaveAssembly(a,as,"qa"));auto old=Read(as),oldP=Read(part);
 CHECK_FALSE(assembly::PackProject(as,as,"qa"));CHECK(Read(as)==old); // restore only test fixture after a RED write
 if(Read(as)!=old)Put(as,old);
 CHECK_FALSE(assembly::PackProject(as,part,"qa"));CHECK(Read(part)==oldP);if(Read(part)!=oldP)Put(part,oldP);
 std::error_code ec;auto alias=f.p/"alias.bzp";fs::create_hard_link(part,alias,ec);if(!ec){CHECK_FALSE(assembly::PackProject(as,alias,"qa"));CHECK(Read(part)==oldP);fs::remove(alias);if(Read(part)!=oldP)Put(part,oldP);}
 auto temp=f.p/".a.bzp.assembly";Put(temp,"foreign temp");REQUIRE(assembly::PackProject(as,out,"qa"));CHECK(Read(temp)=="foreign temp");CHECK(Read(as)==old);CHECK(Read(part)==oldP);CHECK(assembly::ReadProject(out));CHECK(assembly::UnpackProject(out,f.p/"unpacked"));
}
TEST_CASE("A1 invalid project manifest name and ambiguous archive paths are refused"){
 Folder f;auto p=f.p/"p.bzp";for(auto name:{"../sibling","/root","a/b","a\\b",".. ","CON"}){CAPTURE(name);Zip(p,{{"project.json",Manifest(name,R"([{"path":"a.bza","role":"assembly"}])")},{"a.bza","qa"}});CHECK_FALSE(assembly::ReadProject(p));}
 CHECK_FALSE(assembly::SafeArchivePath("folder/.. /file.bzc"));CHECK_FALSE(assembly::SafeArchivePath("folder/name."));CHECK_FALSE(assembly::SafeArchivePath("folder/CON.bzc"));CHECK_FALSE(assembly::SafeArchivePath("trailing/"));
 Zip(p,{{"project.json",Manifest("valid",R"([{"path":"a.bza"},{"path":"A.BZA"}])")},{"a.bza","qa"},{"A.BZA","qa"}});CHECK_FALSE(assembly::ReadProject(p));
}
TEST_CASE("A1 package extraction preflights missing members, conflicts and parent link before creating anything"){
 Folder f;auto p=f.p/"p.bzp",out=f.p/"out",outside=f.p/"outside";fs::create_directory(out);fs::create_directory(outside);Put(out/"keep","keep");
 Zip(p,{{"project.json",Manifest("valid",R"([{"path":"a.bza"},{"path":"missing.bzc"}])")},{"a.bza","qa"}});CHECK_FALSE(assembly::UnpackProject(p,out));CHECK_FALSE(fs::exists(out/"a.bza"));CHECK(Read(out/"keep")=="keep");fs::remove(out/"a.bza");
 std::error_code ec;fs::create_directory_symlink(outside,out/"sub",ec);if(!ec){Zip(p,{{"project.json",Manifest("valid",R"([{"path":"a.bza"},{"path":"sub/b.bzc"}])")},{"a.bza","qa"},{"sub/b.bzc","qa"}});CHECK_FALSE(assembly::UnpackProject(p,out));CHECK_FALSE(fs::exists(outside/"b.bzc"));CHECK_FALSE(fs::exists(out/"a.bza"));CHECK(fs::is_symlink(out/"sub"));fs::remove(out/"sub");fs::remove(out/"a.bza");}else MESSAGE("symlink unavailable: ",ec.message());
 Zip(p,{{"project.json",Manifest("valid",R"([{"path":"a.bza"},{"path":"sub/b.bzc"}])")},{"a.bza","qa"},{"sub/b.bzc","part"}});REQUIRE(assembly::UnpackProject(p,out));CHECK(Read(out/"a.bza")=="qa");CHECK(Read(out/"sub/b.bzc")=="part");CHECK(Read(out/"keep")=="keep");
}
TEST_CASE("A1 pack creates portable distinct entries for case-fold clashes"){
 Folder f;fs::create_directories(f.p/"left");fs::create_directories(f.p/"right");auto p1=f.p/"left"/"bolt.bzc", p2=f.p/"right"/"Bolt.bzc",as=f.p/"a.bza",out=f.p/"a.bzp";doc::Document a,b;a.info.name="L";b.info.name="R";REQUIRE(doc::SaveBzc(a,p1,"qa"));REQUIRE(doc::SaveBzc(b,p2,"qa"));assembly::Assembly d;d.AddComponent(fs::absolute(p1).generic_string(),"L");d.AddComponent(fs::absolute(p2).generic_string(),"R");REQUIRE(assembly::SaveAssembly(d,as,"qa"));auto old1=Read(p1),old2=Read(p2);REQUIRE(assembly::PackProject(as,out,"qa"));auto m=assembly::ReadProject(out);REQUIRE(m);auto unpacked=assembly::UnpackProject(out,f.p/"out");REQUIRE(unpacked);auto opened=assembly::LoadAssembly(*unpacked);REQUIRE(opened);REQUIRE(opened->components.size()==2);CHECK(Read(assembly::ResolvePartPath(*unpacked,opened->components[0].path))==old1);CHECK(Read(assembly::ResolvePartPath(*unpacked,opened->components[1].path))==old2);
}
TEST_CASE("A1 unnamed project fallback cannot be a parent path"){
 Folder f;auto p=f.p/"...bzp";Zip(p,{{"project.json",Manifest("",R"([{"path":"a.bza"}])")},{"a.bza","qa"}});CHECK_FALSE(assembly::ReadProject(p));
}
TEST_CASE("A1 corrupt second archive member leaves no partially published project"){
 Folder f;auto p=f.p/"p.bzp",out=f.p/"out";fs::create_directory(out);Put(out/"keep","keep");Zip(p,{{"project.json",Manifest("valid",R"([{"path":"a.bza"},{"path":"b.bzc"}])")},{"a.bza","valid"},{"b.bzc","UNIQUE_SECOND_PAYLOAD"}});auto bytes=Read(p);auto offset=bytes.find("UNIQUE_SECOND_PAYLOAD");REQUIRE(offset!=std::string::npos);bytes[offset]='X';Put(p,bytes);CHECK_FALSE(assembly::UnpackProject(p,out));CHECK_FALSE(fs::exists(out/"a.bza"));CHECK_FALSE(fs::exists(out/"b.bzc"));CHECK(Read(out/"keep")=="keep");CHECK(std::distance(fs::directory_iterator(out),fs::directory_iterator())==1);
}
TEST_CASE("A1 project export cannot replace unrelated CAD or other non-project files"){
 Folder f;auto as=f.p/"a.bza",unrelated=f.p/"unrelated.bzc",renamed=f.p/"different.bzp";assembly::Assembly a;REQUIRE(assembly::SaveAssembly(a,as,"qa"));doc::Document d;d.info.name="unrelated";REQUIRE(doc::SaveBzc(d,unrelated,"qa"));auto old=Read(unrelated);Put(renamed,old);CHECK_FALSE(assembly::PackProject(as,unrelated,"qa"));CHECK(Read(unrelated)==old);CHECK_FALSE(assembly::PackProject(as,renamed,"qa"));CHECK(Read(renamed)==old);auto valid=f.p/"valid.bzp";REQUIRE(assembly::PackProject(as,valid,"qa"));CHECK(assembly::PackProject(as,valid,"qa"));
}
TEST_CASE("A1 persisted documents with missing recipe roots cannot open as empty replacements"){
 Folder f;auto p=f.p/"part.bzc",a=f.p/"assembly.bza";REQUIRE(doc::WriteBzcArchive(p,"part","qa","",R"({"part":{"name":"old"}})"));REQUIRE(doc::WriteBzcArchive(a,"assembly","qa","",R"({"assembly":{"name":"old"}})"));CHECK_FALSE(doc::LoadBzc(p));CHECK_FALSE(assembly::LoadAssembly(a));
 REQUIRE(doc::SaveBzc(doc::Document{},p,"qa"));REQUIRE(assembly::SaveAssembly(assembly::Assembly{},a,"qa"));CHECK(doc::LoadBzc(p));CHECK(assembly::LoadAssembly(a));
}
