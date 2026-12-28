// Linux native PERS03 probe, linked to exact application objects, no window.
// Test-only --wrap=rename faults the real filesystem publication of a BZC.
// Usage: pers03_workspace_probe /absolute/fresh/test/folder
#include "../Fixtures.h"
#include "app/Workspace.h"
#include "app/Notifications.h"
#include "app/Settings.h"
#include "assembly/AssemblyFile.h"
#include "assembly/Handoff.h"
#include "assembly/SaveTransaction.h"
#include "platform/Paths.h"
#include "document/BzcFile.h"
#include <imgui.h>
#include <unistd.h>
#include <sys/wait.h>
#include <cerrno>
#include <cmath>
#include <fstream>
#include <iostream>
namespace fs=std::filesystem;
using namespace bz;
namespace {
int fault=0; fs::path first,second,assemblyFile;
std::string hash(const fs::path& p) {
 std::ifstream f(p,std::ios::binary);if(!f)throw std::runtime_error("missing "+p.string());
 std::string b((std::istreambuf_iterator<char>(f)),{});return assembly::handoff::Sha256Hex(b);
}
void require(bool ok,const char* what){if(!ok)throw std::runtime_error(what);}
doc::Document shape(double w){doc::Document d;auto& sk=test::AddSketch(d);test::AddRect(d,sk,{0,0},{w,10});test::AddExtrude(d,sk.id,"10");return d;}
struct Paths {
 fs::path root,config,a,b,z;
 Paths(fs::path p):root(std::move(p)),config(root/"config"),a(root/"a.bzc"),b(root/"b.bzc"),z(root/"assembly.bza"){}
};
void seed(const Paths& p){
 fs::create_directories(p.root);
 require(doc::SaveBzc(shape(10),p.a,"PERS03").IsOk(),"seed a");
 require(doc::SaveBzc(shape(10),p.b,"PERS03").IsOk(),"seed b");
 assembly::Assembly as;as.AddComponent("a.bzc","A");as.AddComponent("b.bzc","B",{assembly::Rotation{}, {30,0,0}});
 require(assembly::SaveAssembly(as,p.z,"PERS03").IsOk(),"seed assembly");
}
void edit(app::Session& s,const fs::path& path,double width){
 auto part=std::make_unique<app::Session>();part->path=path;part->doc=shape(width);part->history.MarkUnsaved();part->RebuildNow();
 s.assembly->geometry.UsePartInMemory(path,&part->doc,&part->model);
 s.assembly->parts.push_back({path,std::move(part),false});
}
double volume(const doc::Document& d){auto copy=d.Clone();kernel::Model model;model.Rebuild(copy);auto prop=model.Properties();require(prop.has_value(),"volume exists");return prop->volume;}
int worker(const Paths& p,const std::string& mode){
 setenv("XDG_CONFIG_HOME",p.config.c_str(),1);
 ImGui::CreateContext();
 app::Workspace workspace;app::Notifications notes;app::Settings settings;
 if(mode=="blocked"){
  require(!workspace.Open(p.z,notes,settings),"normal Open refuses unresolved state");
  require(workspace.sessions.empty(),"no mixed document displayed");ImGui::DestroyContext();return 0;
 }
 if(mode=="first"){
  auto& session=workspace.NewAssembly();
  auto scratch=platform::AutosaveDir()/"new-parts"/session.autosaveKey/"scratch.bzc";
  fs::create_directories(scratch.parent_path());
  require(doc::SaveBzc(shape(12),scratch,"PERS03").IsOk(),"seed owned scratch");
  auto original=hash(scratch);
  session.assembly->assembly.AddComponent(scratch.string(),"created");
  edit(session,scratch,16);session.assembly->parts.back().created=true;
  const auto target=p.z;fs::create_directory(target); // actual invalid BZA target
  std::string err;require(!workspace.SaveTo(session,target,notes,settings,&err),"first-save refuses occupied BZA");
  require(session.path.empty()&&session.assembly->parts.back().file==scratch&&session.assembly->parts.back().created
      &&session.assembly->parts.back().session->IsModified(),"first-save failure keeps state");
  require(hash(scratch)==original,"scratch old unchanged");
  fs::remove(target);if(!workspace.SaveTo(session,target,notes,settings,&err))throw std::runtime_error("first-save retry: "+err);
  require(!fs::exists(scratch),"scratch removed only after commit");
  require(session.path==target&&!session.assembly->parts.back().created&&!session.assembly->parts.back().session->IsModified(),"first-save adopted");
  ImGui::DestroyContext();return 0;
 }
 require(workspace.Open(p.z,notes,settings),"normal Workspace Open");
 auto& s=*workspace.ActiveTab();
 if(mode=="old"||mode=="new"){
  s.RebuildNow();unsigned count=0;
  for(const auto& c:s.assembly->assembly.components){
   const auto* part=s.assembly->geometry.PartOf(c.id);require(part!=nullptr,"resolved component after normal Open");
   const double v=volume(*part),expected=mode=="old"?1000.0:count==0?1600.0:1800.0;
   std::cout<<"fresh normal Open "<<c.name<<": "<<v<<" expected "<<expected<<std::endl;
   require(std::abs(v-expected)<1e-6,"consistent volume");++count;
  }
  require(count==2,"two parts");
 } else {
  edit(s,p.a,16);edit(s,p.b,18);first=p.a;second=p.b;
  const auto oldA=hash(p.a),oldB=hash(p.b),oldZ=hash(p.z);
  assemblyFile=p.z;fault=mode=="crash"?1:mode=="fail"?2:mode=="bza-fail"?3:0;
  std::string error;bool saved=workspace.SaveTo(s,p.z,notes,settings,&error);
  fault=0;
  if(mode=="fail"||mode=="bza-fail"){
   require(!saved,"ordinary failure expected");require(hash(p.a)==oldA&&hash(p.b)==oldB&&hash(p.z)==oldZ,"all disk files old");
   require(s.path==p.z&&s.assembly->parts[0].file==p.a&&s.assembly->parts[1].file==p.b,"live paths unchanged");
   require(s.assembly->parts[0].session->IsModified()&&s.assembly->parts[1].session->IsModified(),"dirty after failed save");
   require(workspace.SaveTo(s,p.z,notes,settings,&error),"retry good after rollback");
  } else require(saved,"save success");
  require(!s.assembly->parts[0].session->IsModified()&&!s.assembly->parts[1].session->IsModified(),"parts clean after commit");
 }
 ImGui::DestroyContext();return 0;
}
int run(const char* exe,const Paths& p,const char* mode){
 auto pid=fork();require(pid>=0,"fork");if(pid==0){execl(exe,exe,p.root.c_str(),mode,nullptr);_Exit(111);}
 int status=0;require(waitpid(pid,&status,0)==pid&&WIFEXITED(status),"child normal exit");return WEXITSTATUS(status);
}
}
extern "C" int __real_rename(const char*,const char*);
extern "C" int __wrap_rename(const char* src,const char* dst){
 if((fault==2&&fs::path(dst)==second)||(fault==3&&fs::path(dst)==assemblyFile)){fault=0;errno=EIO;return -1;}
 int result=__real_rename(src,dst);
 if(fault==1&&result==0&&fs::path(dst)==first)_Exit(77);
 return result;
}
int main(int argc,char** argv){
 try{
  require(argc==2||argc==3,"usage");
  if(argc==3)return worker(Paths(argv[1]),argv[2]);
  fs::path root=fs::absolute(argv[1]);require(!fs::exists(root),"fresh folder required");
  Paths a(root/"crash");seed(a);auto a0=hash(a.a),b0=hash(a.b),z0=hash(a.z);
  require(run(argv[0],a,"crash")==77,"actual process exited after first BZC");
  require(hash(a.a)!=a0&&hash(a.b)==b0&&hash(a.z)==z0,"actual mixed disk before recovery");
  require(run(argv[0],a,"old")==0,"fresh process normal Open recovers old volumes");
  require(hash(a.a)==a0&&hash(a.b)==b0&&hash(a.z)==z0,"all SHA preserved");
  require(run(argv[0],a,"old")==0,"idempotent fresh Open");
  Paths b(root/"fail");seed(b);require(run(argv[0],b,"fail")==0,"ordinary second BZC fault and retry");
  require(run(argv[0],b,"new")==0,"fresh process sees consistent committed new volumes");
  Paths c(root/"bza-fail");seed(c);require(run(argv[0],c,"bza-fail")==0,"BZA fault rollback and retry");
  require(run(argv[0],c,"new")==0,"fresh process sees new after BZA retry");
  Paths d(root/"first");fs::create_directories(d.root);require(run(argv[0],d,"first")==0,"first-save scratch failure and retry");
  Paths e(root/"conflict");seed(e);require(run(argv[0],e,"crash")==77,"conflict crash");
  {std::ofstream f(e.a,std::ios::binary|std::ios::trunc);f<<"external";}
  auto external=hash(e.a);require(run(argv[0],e,"blocked")==0,"fresh normal Open explicitly blocked");require(hash(e.a)==external,"external bytes preserved");
  Paths f(root/"lease");seed(f);auto lease=assembly::AcquireAssemblyProfileLease(f.config/"breezecad");
  require(bool(lease),"parent process holds profile lease");require(run(argv[0],f,"blocked")==0,"fresh process refused while parent uses profile");
  lease.reset();require(run(argv[0],f,"old")==0,"fresh process can open after lease released");
  std::cout<<"PERS03 actual Workspace probe PASS"<<std::endl;return 0;
 }catch(const std::exception& e){std::cerr<<"PERS03 FAIL "<<e.what()<<std::endl;return 1;}
}
