// Linux native EGL regression; run as an isolated QA process. See README in audit.
#include "app/shell/FilePreviews.h"
#include "../Fixtures.h"
#include "document/BzcFile.h"
#include <GL/gl.h>
#include <EGL/egl.h>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <new>
#include <set>
#include <stdexcept>
#include <thread>
#include <vector>
using namespace bz;
namespace fs=std::filesystem;
static std::atomic<bool> inject{false};
static std::atomic<int> injected{0};
void* operator new(std::size_t n) {
    if(inject && n==64u*1024u*1024u && injected.fetch_add(1)==0) throw std::bad_alloc();
    if(void* p=std::malloc(n?n:1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p,std::size_t) noexcept { std::free(p); }
static void check(bool v,const char* s) { if(!v) throw std::runtime_error(s); }
static void beginFrame() {
#ifdef BZ_PREVIEW_FIXED
    app::BeginFilePreviewFrame();
#endif
}
static app::FilePreview request(const fs::path& path) {
    auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    app::FilePreview pic;
    do {
        beginFrame(); pic=app::FilePreviewOf(path);
        if(pic.texture) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    } while(std::chrono::steady_clock::now()<deadline);
    return pic;
}
static std::vector<std::uint8_t> Read(const char* name) {
    std::ifstream in(name,std::ios::binary); return {std::istreambuf_iterator<char>(in),{}};
}
int main(int argc,char** argv) try {
    check(argc==2,"mode: poison or cache");
    EGLDisplay display=eglGetPlatformDisplay(0x31DD,nullptr,nullptr);
    check(display && eglInitialize(display,nullptr,nullptr) && eglBindAPI(EGL_OPENGL_API),"EGL display");
    EGLConfig cfg; EGLint n=0;
    const EGLint attr[]={EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_BIT,EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_NONE};
    check(eglChooseConfig(display,attr,&cfg,1,&n)&&n>0,"EGL config");
    const EGLint pb[]={EGL_WIDTH,64,EGL_HEIGHT,64,EGL_NONE};
    const EGLint ca[]={EGL_CONTEXT_MAJOR_VERSION,3,EGL_CONTEXT_MINOR_VERSION,3,EGL_CONTEXT_OPENGL_PROFILE_MASK,EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT,EGL_NONE};
    const EGLSurface surface=eglCreatePbufferSurface(display,cfg,pb);
    const EGLContext ctx=eglCreateContext(display,cfg,EGL_NO_CONTEXT,ca);
    check(surface!=EGL_NO_SURFACE&&ctx!=EGL_NO_CONTEXT&&eglMakeCurrent(display,surface,surface,ctx),"EGL context");
    std::cout<<"GL "<<glGetString(GL_VERSION)<<" / "<<glGetString(GL_RENDERER)<<"\n";
    doc::Document doc; auto& sketch=test::AddSketch(doc);
    test::AddRect(doc,sketch,{0,0},{20,10}); test::AddExtrude(doc,sketch.id,"5");
    const auto small=Read("thumbnail.png"); check(!small.empty(),"small preview fixture");
    const std::string mode=argv[1];
    if(mode=="poison") {
        auto large=Read("solid4096.png"); check(!large.empty(),"large preview fixture");
        const auto bad=fs::absolute("large-preview.bzc"), good=fs::absolute("small-preview.bzc");
        check(bool(bz::doc::SaveBzc(doc,bad,"QA","OCCT",large)),"write preview");
        check(bool(bz::doc::SaveBzc(doc,good,"QA","OCCT",small)),"write good preview");
        inject=true; int exceptions=0; auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        do {
            try { beginFrame(); app::FilePreviewOf(bad); }
            catch(...) {++exceptions; break;}
            if(injected.load()>0 && !app::FilePreviewsBusy()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        } while(std::chrono::steady_clock::now()<deadline);
        inject=false; check(injected==1,"one controlled 64MiB allocation failure");
        for(int i=0;i<8;++i) {
            try { beginFrame(); app::FilePreviewOf(good); }
            catch(...) {++exceptions;}
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        std::cout<<"injected="<<injected<<" escaped exceptions="<<exceptions<<"\n";
        check(exceptions==0,"failure must never poison the next eight preview requests");
        const auto picture=request(good); check(picture.texture&&glIsTexture(picture.texture),"unrelated good preview rendered after failure");
        const auto failed=app::FilePreviewOf(bad); check(!failed.loading&&!failed.texture,"failed stamp uses placeholder");
        // A new stamp for the same document may retry and replace the old failure.
        check(bool(bz::doc::SaveBzc(doc,bad,"QA","OCCT",small)),"new preview replaces failed stamp");
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        check(request(bad).texture!=0,"same file can retry after changed stamp");
    } else if(mode=="cache") {
        std::vector<fs::path> paths; std::vector<GLuint> ids;
        for(int i=0;i<48;++i) {
            auto path=fs::absolute("fixture-"+std::to_string(i)+".bzc");
            check(bool(bz::doc::SaveBzc(doc,path,"QA","OCCT",small)),"write cache fixture"); paths.push_back(path);
            auto pic=request(path); check(pic.texture&&glIsTexture(pic.texture)&&pic.width==320&&pic.height==240,"native GL preview"); ids.push_back(pic.texture);
        }
        std::set<GLuint> uniqueLive; for(auto id:ids) if(glIsTexture(id)) uniqueLive.insert(id);
        std::cout<<"48 requested, distinct live GL names="<<uniqueLive.size()<<"\n";
#ifdef BZ_PREVIEW_FIXED
        const auto stat=app::GetFilePreviewCacheStats();
        std::cout<<"entries="<<stat.entries<<" textures="<<stat.textures<<" bytes="<<stat.bytes<<"\n";
        check(stat.entries<=32&&stat.textures<=32&&stat.bytes<=32u*320u*320u*4u,"cache entry and byte bound");
        // All 32 most recent entries are pinned in one frame. A 33rd request
        // must not delete any texture referenced by an earlier ImGui command.
        beginFrame(); std::vector<GLuint> pinned;
        for(int i=16;i<48;++i) {auto pic=app::FilePreviewOf(paths[i]); check(pic.texture,"recent returned texture"); pinned.push_back(pic.texture);}
        check(!app::FilePreviewOf(paths[0]).texture,"over-budget same-frame request uses icon");
        for(auto id:pinned) check(glIsTexture(id),"same-frame texture preserved");
        auto resumed=request(paths[0]); check(resumed.texture&&glIsTexture(resumed.texture),"old card reloads when requested in a later frame");
        app::ClearFilePreviews(); check(app::GetFilePreviewCacheStats().entries==0,"cache cleared before context release");
        check(!glIsTexture(resumed.texture),"GL texture released on clear");
#else
        check(uniqueLive.size()<=32,"GL texture count exceeds LRU bound");
#endif
    } else throw std::runtime_error("unknown mode");
    check(glGetError()==GL_NO_ERROR,"GL error");
#ifdef BZ_PREVIEW_FIXED
    app::ClearFilePreviews();
#endif
    eglMakeCurrent(display,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT); eglDestroyContext(display,ctx); eglDestroySurface(display,surface);eglTerminate(display);
    return 0;
} catch(const std::exception& e){std::cerr<<"FAIL "<<e.what()<<"\n";return 2;}
