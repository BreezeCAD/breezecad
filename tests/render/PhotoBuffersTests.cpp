#include "render/PhotoBuffers.h"
#include <doctest.h>
#include <limits>
#if defined(__linux__) && !defined(__ANDROID__)
#include <csignal>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include <fstream>
#endif

using namespace bz::render;
TEST_SUITE_BEGIN("fast");
TEST_CASE("photo buffers cap dimensions and allocate only active passes") {
    CHECK(PhotoBuffers::Accepts(3840,2160));
    CHECK(PhotoBuffers::Accepts(7680,4320));
    CHECK_FALSE(PhotoBuffers::Accepts(15,480));
    CHECK_FALSE(PhotoBuffers::Accepts(7680,7680));
    CHECK_FALSE(PhotoBuffers::Accepts(std::numeric_limits<int>::max(),std::numeric_limits<int>::max()));
    PhotoBuffers p;
    REQUIRE(p.Prepare(64,48,false));
    CHECK_FALSE(p.pictures[0].IsEmpty()); CHECK(p.pictures[1].IsEmpty());
    CHECK(p.result.rgba.size()==64*48*4);
    // Opaque control resets alpha and retains color.
    auto* a=p.pictures[0].ChangeRow(0);
    const bool bgra=p.pictures[0].Format()==Image_Format_BGRA;
    a[bgra?2:0]=23; a[1]=45; a[bgra?0:2]=67; a[3]=0;
    auto image=p.Finish(false); REQUIRE(image);
    CHECK(image->rgba[0]==23); CHECK(image->rgba[1]==45); CHECK(image->rgba[2]==67); CHECK(image->rgba[3]==255);
    REQUIRE(p.Prepare(64,48,true));
    CHECK_FALSE(p.pictures[1].IsEmpty());
    auto* black=p.pictures[0].ChangeRow(0); auto* white=p.pictures[1].ChangeRow(0);
    for (int c=0;c<3;++c) { black[c]=50; white[c]=177; }
    auto alpha=p.Finish(true); REQUIRE(alpha);
    CHECK(alpha->rgba[0]==99); CHECK(alpha->rgba[3]==128);
    REQUIRE(p.Prepare(32,32,true));
    CHECK_FALSE(p.Prepare(99999,32,true));
    CHECK(p.pictures[0].IsEmpty()); CHECK(p.pictures[1].IsEmpty()); CHECK(p.result.rgba.empty());
}
// ASan reserves enormous virtual address ranges; RLIMIT_AS is not a suitable
// deterministic fault injector in that configuration. The ordinary buffer and
// alpha tests still run under ASan.
#if defined(__has_feature)
# if __has_feature(address_sanitizer)
#  define BZ_PHOTO_ASAN 1
# endif
#endif
#if defined(__linux__) && !defined(__ANDROID__) && !defined(__SANITIZE_ADDRESS__) && !defined(BZ_PHOTO_ASAN)
TEST_CASE("4K photo buffer allocation rejects isolated memory shortage and supports retry") {
    struct LimitCase {unsigned allowance; bool transparent;};
    for (auto [allowance,transparent]:{LimitCase{24,false},LimitCase{40,false},LimitCase{24,true},LimitCase{40,true},LimitCase{75,true}}) {
        const auto pid=fork(); REQUIRE(pid>=0);
        if(pid==0) {
            std::signal(SIGALRM,SIG_DFL); alarm(15);
            // Reduce only the child VM allowance; never consume all system RAM.
            std::ifstream stat("/proc/self/statm"); unsigned long pages=0; stat>>pages;
            const auto vm=pages*static_cast<unsigned long>(sysconf(_SC_PAGESIZE));
            rlimit limit{}; if(!vm || getrlimit(RLIMIT_AS,&limit)!=0) _exit(100);
            const auto saved=limit; limit.rlim_cur=vm+(static_cast<rlim_t>(allowance)<<20);
            if(setrlimit(RLIMIT_AS,&limit)!=0) _exit(101);
            PhotoBuffers p;
            const bool began=p.Prepare(3840,2160,transparent);
            const bool discarded=p.pictures[0].IsEmpty() && p.pictures[1].IsEmpty() && p.result.rgba.empty();
            if(setrlimit(RLIMIT_AS,&saved)!=0) _exit(102);
            const bool retry=p.Prepare(640,480,false) && bool(p.Finish(false));
            _exit((began?1:0) | (discarded?0:2) | (retry?0:4));
        }
        int status=0; REQUIRE(waitpid(pid,&status,0)==pid); REQUIRE(WIFEXITED(status)); CHECK(WEXITSTATUS(status)==0);
    }
    // Ordinary 4K CPU buffer control, in a separate short-lived process.
    const auto pid=fork(); REQUIRE(pid>=0);
    if(pid==0) {
        std::signal(SIGALRM,SIG_DFL); alarm(15);
        PhotoBuffers p;
        if(!p.Prepare(3840,2160,false)) _exit(1);
        auto image=p.Finish(false);
        _exit(image && image->rgba.size()==3840u*2160u*4u && image->rgba[3]==255 ? 0 : 2);
    }
    int status=0; REQUIRE(waitpid(pid,&status,0)==pid); REQUIRE(WIFEXITED(status)); CHECK(WEXITSTATUS(status)==0);
}
#endif

TEST_SUITE_END();
