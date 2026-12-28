#include "../Fixtures.h"
#include "core/PathText.h"
#include "kernel/Model.h"
#include "kernel/Import.h"
#include <doctest.h>
#include <miniz.h>
#include <memory>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#if defined(__linux__) && !defined(__ANDROID__)
#include <csignal>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs=std::filesystem;
using namespace bz;
namespace {
struct ExportFolder {
    fs::path dir;
    ExportFolder() {
        const auto id=std::chrono::steady_clock::now().time_since_epoch().count();
        dir=fs::temp_directory_path()/ ("bz-mesh-export-"+std::to_string(id));
        REQUIRE(fs::create_directory(dir));
    }
    ~ExportFolder() { std::error_code ec; fs::remove_all(dir,ec); }
};
void SaveText(const fs::path& path,const char* text) {
    std::ofstream out(path,std::ios::binary); out<<text; out.close(); REQUIRE(out.good());
}
std::string ReadText(const fs::path& path) {
    std::ifstream in(path,std::ios::binary); return {std::istreambuf_iterator<char>(in),{}};
}
void Box(doc::Document& d, kernel::Model& m) {
    auto& sk=test::AddSketch(d); test::AddRect(d,sk,{0,0},{20,10}); test::AddExtrude(d,sk.id,"5"); m.Rebuild(d);
    REQUIRE(m.Bodies().size()==1); CHECK(m.Volume()==doctest::Approx(1000));
}
}
TEST_SUITE_BEGIN("fast");
TEST_CASE("mesh export replaces a previous complete file only with complete valid output") {
    ExportFolder folder;
    doc::Document d; kernel::Model m; Box(d,m);
    auto stl=folder.dir/PathFromUtf8("деталь.stl"), mf=folder.dir/PathFromUtf8("деталь.3mf");
    SaveText(stl,"old STL"); SaveText(mf,"old 3MF");
    REQUIRE(m.ExportStl(stl)); REQUIRE(m.Export3mf(mf));
    CHECK(fs::file_size(stl)==684); CHECK(fs::file_size(mf)>200);
    auto loaded=kernel::ImportFile(stl); REQUIRE(loaded);
    auto info=kernel::SummarizeImported(loaded->feature); REQUIRE(info);
    CHECK(info->triangles==12); CHECK(info->volume==doctest::Approx(1000));
    const std::string zipBytes=ReadText(mf);
    CHECK(zipBytes.starts_with("PK"));
    struct Reader {
        mz_zip_archive zip{};
        bool open=false;
        ~Reader(){if(open)mz_zip_reader_end(&zip);}
    } reader;
    reader.open=mz_zip_reader_init_mem(&reader.zip,zipBytes.data(),zipBytes.size(),0)!=0;
    REQUIRE(reader.open);
    std::size_t modelSize=0;
    const std::unique_ptr<void,decltype(&mz_free)> xml(mz_zip_reader_extract_file_to_heap(&reader.zip,"3D/3dmodel.model",&modelSize,0),mz_free);
    REQUIRE(xml);
    const std::string_view model(static_cast<const char*>(xml.get()),modelSize);
    auto count=[&](std::string_view needle){std::size_t n=0,pos=0; while((pos=model.find(needle,pos))!=model.npos){++n;pos+=needle.size();} return n;};
    CHECK(model.find("unit=\"millimeter\"")!=model.npos);
    CHECK(count("<triangle ")==12);
    CHECK(count("<vertex ")==8);
    CHECK_FALSE(m.ExportStl(folder.dir/"missing"/"new.stl"));
    CHECK_FALSE(m.Export3mf(folder.dir));
    CHECK(std::distance(fs::directory_iterator(folder.dir),fs::directory_iterator{})==2);
}
#if defined(__linux__) && !defined(__ANDROID__)
TEST_CASE("late buffered mesh export error preserves old destination and does not create new files") {
    ExportFolder folder; doc::Document d; kernel::Model m; Box(d,m);
    const auto stl=folder.dir/"old.stl", mf=folder.dir/"old.3mf";
    const auto freshStl=folder.dir/"fresh.stl", freshMf=folder.dir/"fresh.3mf";
    SaveText(stl,"known complete STL"); SaveText(mf,"known complete 3MF");
    // Only the child is limited. Do not induce a disk-full failure for the suite
    // or other applications. A small STL/ZIP is buffered until flush/close.
    const auto pid=fork(); REQUIRE(pid>=0);
    if (pid==0) {
        std::signal(SIGXFSZ,SIG_IGN);
        std::signal(SIGALRM,SIG_DFL); alarm(15);
        rlimit limit{}; if(getrlimit(RLIMIT_FSIZE,&limit)!=0) _exit(100);
        limit.rlim_cur=0; if(setrlimit(RLIMIT_FSIZE,&limit)!=0) _exit(101);
        int falseSuccess=0;
        if(m.ExportStl(stl)) falseSuccess|=1;
        if(m.Export3mf(mf)) falseSuccess|=2;
        if(m.ExportStl(freshStl)) falseSuccess|=4;
        if(m.Export3mf(freshMf)) falseSuccess|=8;
        _exit(falseSuccess);
    }
    int status=0; REQUIRE(waitpid(pid,&status,0)==pid); REQUIRE(WIFEXITED(status));
    CHECK(WEXITSTATUS(status)==0);
    CHECK(ReadText(stl)=="known complete STL"); CHECK(ReadText(mf)=="known complete 3MF");
    CHECK_FALSE(fs::exists(freshStl)); CHECK_FALSE(fs::exists(freshMf));
    CHECK(std::distance(fs::directory_iterator(folder.dir),fs::directory_iterator{})==2);
    REQUIRE(m.ExportStl(stl)); REQUIRE(m.Export3mf(mf));
    CHECK(fs::file_size(stl)==684); CHECK(fs::file_size(mf)>200);
}
#endif
TEST_SUITE_END();
