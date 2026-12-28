#include "assembly/SaveTransaction.h"
#include <doctest.h>
#include <fstream>
#include <chrono>
#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif
namespace {
namespace fs=std::filesystem;
using namespace bz::assembly;
struct Files {
 fs::path home=fs::temp_directory_path()/("bz-pers03-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
 fs::path profile=home/"profile", project=home/"project", a=project/"a.bzc", b=project/"b.bzc", z=project/"assembly.bza";
 Files(){fs::create_directories(profile);fs::create_directories(project);write(a,"old-a");write(b,"old-b");write(z,"old-z");}
 ~Files(){std::error_code e;fs::remove_all(home,e);}
 static void write(fs::path p,std::string s){std::ofstream(p,std::ios::binary)<<s;}
 static std::string read(fs::path p){std::ifstream f(p,std::ios::binary);return {std::istreambuf_iterator<char>(f),{}};}
 auto images(){return std::vector<SaveImage>{{a,"new-a",true},{b,"new-b",true},{z,"new-z",true}};}
 void old(){CHECK(read(a)=="old-a");CHECK(read(b)=="old-b");CHECK(read(z)=="old-z");}
 void newer(){CHECK(read(a)=="new-a");CHECK(read(b)=="new-b");CHECK(read(z)=="new-z");}
};
}
TEST_CASE("PERS03 publishes exact images and commits all") {
 Files f; REQUIRE(SaveAssemblyImages(f.profile,f.z,f.images()));f.newer();REQUIRE(RecoverAssemblySave(f.profile));f.newer();
}
TEST_CASE("PERS03 ordinary second publication failure preserves old bytes") {
 Files f; auto result=SaveAssemblyImages(f.profile,f.z,f.images(),[](std::size_t n){if(n==1)throw std::runtime_error("injected");});CHECK_FALSE(result);f.old();CHECK(RecoverAssemblySave(f.profile));
}
#if !defined(_WIN32)
TEST_CASE("PERS03 fresh child rollback before commit and preserve committed") {
 for(unsigned point=0;point<=4;++point){
  Files f; auto pid=fork();REQUIRE(pid>=0);
  if(pid==0){auto result=SaveAssemblyImages(f.profile,f.z,f.images(),[point](std::size_t n){if(n==point)_Exit(77);});_Exit(result?0:1);}
  int status=0; REQUIRE(waitpid(pid,&status,0)==pid); REQUIRE(WIFEXITED(status)); REQUIRE(WEXITSTATUS(status)==77);
  REQUIRE(RecoverAssemblySave(f.profile)); if(point==4)f.newer();else f.old();
  REQUIRE(RecoverAssemblySave(f.profile));if(point==4)f.newer();else f.old();
 }
}
TEST_CASE("PERS03 external modification after crash blocks recovery without overwrite") {
 Files f;auto pid=fork();REQUIRE(pid>=0);if(pid==0){SaveAssemblyImages(f.profile,f.z,f.images(),[](std::size_t n){if(n==1)_Exit(77);});_Exit(1);}
 int status=0; REQUIRE(waitpid(pid,&status,0)==pid); REQUIRE(WIFEXITED(status)); REQUIRE(WEXITSTATUS(status)==77);
 Files::write(f.a,"external");CHECK_FALSE(RecoverAssemblySave(f.profile));CHECK(Files::read(f.a)=="external");CHECK(Files::read(f.b)=="old-b");
}
#endif
TEST_CASE("PERS03 no overwrite of occupied new destination") {
 Files f; auto images=f.images();images[0].replace=false;CHECK_FALSE(SaveAssemblyImages(f.profile,f.z,images));f.old();
}
TEST_CASE("PERS03 expected old hash prevents replacing a newer edit") {
 Files f;auto images=f.images();images[0].expectedOld=std::string(64,'0');
 CHECK_FALSE(SaveAssemblyImages(f.profile,f.z,images));f.old();
}
#if !defined(_WIN32)
TEST_CASE("PERS03 first save removes owned new files after crash") {
 Files f;fs::remove(f.a);fs::remove(f.z);auto images=f.images();images[0].replace=false;images[2].replace=false;
 auto pid=fork();REQUIRE(pid>=0);
 if(pid==0){SaveAssemblyImages(f.profile,f.z,images,[](std::size_t n){if(n==1)_Exit(77);});_Exit(1);}
 int status=0;REQUIRE(waitpid(pid,&status,0)==pid);REQUIRE(WIFEXITED(status));REQUIRE(WEXITSTATUS(status)==77);
 REQUIRE(fs::exists(f.a));REQUIRE(RecoverAssemblySave(f.profile));CHECK_FALSE(fs::exists(f.a));CHECK_FALSE(fs::exists(f.z));CHECK(Files::read(f.b)=="old-b");
}
TEST_CASE("PERS03 damaged backup blocks entire recovery") {
 Files f;auto pid=fork();REQUIRE(pid>=0);
 if(pid==0){SaveAssemblyImages(f.profile,f.z,f.images(),[](std::size_t n){if(n==1)_Exit(77);});_Exit(1);}
 int status=0;REQUIRE(waitpid(pid,&status,0)==pid);REQUIRE(WIFEXITED(status));REQUIRE(WEXITSTATUS(status)==77);
 unsigned altered=0;for(auto& path:fs::directory_iterator(f.project))if(path.path().extension()==".old"){Files::write(path.path(),"damaged");++altered;}
 REQUIRE(altered==3);CHECK_FALSE(RecoverAssemblySave(f.profile));CHECK(Files::read(f.a)=="new-a");CHECK(Files::read(f.b)=="old-b");CHECK(Files::read(f.z)=="old-z");
}
TEST_CASE("PERS03 corrupt journal cannot authorize overwrite") {
 Files f;auto pid=fork();REQUIRE(pid>=0);
 if(pid==0){SaveAssemblyImages(f.profile,f.z,f.images(),[](std::size_t n){if(n==1)_Exit(77);});_Exit(1);}
 int status=0;REQUIRE(waitpid(pid,&status,0)==pid);REQUIRE(WIFEXITED(status));REQUIRE(WEXITSTATUS(status)==77);
 Files::write(f.profile/"assembly-save.json",R"({"data":{}})");CHECK_FALSE(RecoverAssemblySave(f.profile));CHECK(Files::read(f.a)=="new-a");
}
TEST_CASE("PERS03 concurrent recovery refuses while writer holds lock") {
 Files f;auto result=SaveAssemblyImages(f.profile,f.z,f.images(),[&](std::size_t n){
  if(n==1){CHECK_FALSE(RecoverAssemblySave(f.profile));CHECK(Files::read(f.a)=="new-a");}});
 REQUIRE(result);f.newer();
}
#endif
