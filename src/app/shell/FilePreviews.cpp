#include "app/shell/FilePreviews.h"

#include "core/Image.h"
#include "core/PathText.h"
#include "document/BzcFile.h"
#include "ui/Gl.h"

#include <chrono>
#include <cstdint>
#include <future>
#include <optional>
#include <string>
#include <unordered_map>

#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F   // OpenGL 1.2; Windows headers stop at 1.1
#endif

namespace bz::app {
namespace {

constexpr int kSide = 320;   ///< the largest side kept (a card is about 200 px; sharp on 150 % screens)
constexpr std::size_t kMaxEntries=32; // recent list <=24; eight extra module/project previews
// Every texture fits kSide²×4, so the worst-case nominal RGBA budget is 12.5 MiB.
using Clock = std::chrono::steady_clock;

struct Entry {
    std::filesystem::file_time_type stamp{};
    bool          read = false;     ///< this stamp was read (with or without a picture)
    Clock::time_point checked{};    ///< the file's date was looked at (not every frame)
    FilePreview   picture;
    std::uint64_t frame=0, used=0;
    bool retire=false; // an async launch failed after a texture may already be queued
};

std::unordered_map<std::string, Entry> gEntries;
std::uint64_t gFrame=0, gUsed=0;

// One file in the background at a time.
struct Job {
    std::string key;
    std::filesystem::file_time_type stamp{};
    std::future<std::optional<Image>> result;
};
std::optional<Job> gJob;
Clock::time_point gAsked{};

/// file_clock -> ms since 1970, by the two clocks' "now" (clock_cast is missing in libc++).
long long SystemMs(std::filesystem::file_time_type t) {
    const auto sys = std::chrono::system_clock::now() +
                     std::chrono::duration_cast<std::chrono::system_clock::duration>(t - std::filesystem::file_time_type::clock::now());
    return std::chrono::duration_cast<std::chrono::milliseconds>(sys.time_since_epoch()).count();
}

std::optional<Image> ReadPicture(const std::filesystem::path& file) {
    const Expected<std::vector<std::uint8_t>> png = doc::ReadBzcPreview(file);
    if (!png) return std::nullopt;
    Expected<Image> image = DecodeImage(*png);
    if (!image || image->width <= 0 || image->height <= 0) return std::nullopt;
    return FitWithin(*image, kSide);
}

void Drop(FilePreview& p,bool contextValid=true) {
    if (p.texture && contextValid) glDeleteTextures(1,&p.texture);
    p.texture=0;
    p.width=p.height=0;
}

bool Upload(FilePreview& p,const Image& image) {
    if (image.width<=0 || image.height<=0 || image.width>kSide || image.height>kSide ||
        image.rgba.size()!=static_cast<std::size_t>(image.width)*static_cast<std::size_t>(image.height)*4) return false;
    // A replacement is uploaded between frames. If the driver cannot allocate
    // the new texture, discard it instead of leaving a false valid-looking ID.
    Drop(p);
    // The calling context is shared with the draw loop. Bound clearing old
    // errors (a lost context can keep reporting an error).
    for (int i=0;i<8 && glGetError()!=GL_NO_ERROR;++i) {}
    glGenTextures(1,&p.texture);
    if (!p.texture) return false;
    glBindTexture(GL_TEXTURE_2D,p.texture);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT,4);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,image.width,image.height,0,GL_RGBA,GL_UNSIGNED_BYTE,image.rgba.data());
    glBindTexture(GL_TEXTURE_2D,0);
    if (glGetError()!=GL_NO_ERROR) { Drop(p); return false; }
    p.width=image.width;
    p.height=image.height;
    return true;
}

/// Consume the job before calling the potentially throwing future::get().
/// A failed stamp becomes a non-loading icon until changed or evicted.
void TakeResult() {
    if (!gJob) return;
    if (gJob->result.valid() && gJob->result.wait_for(std::chrono::seconds(0))!=std::future_status::ready) return;
    Job completed=std::move(*gJob);
    gJob.reset();
    auto found=gEntries.find(completed.key);
    if (found==gEntries.end()) return;
    Entry& e=found->second;
    e.picture.loading=false;
    if (e.stamp!=completed.stamp || e.picture.missing) return;
    e.read=true;
    try {
        std::optional<Image> image=completed.result.get();
        if (image && Upload(e.picture,*image)) return;
    } catch (...) { /* a worker failure becomes the generic icon */ }
    Drop(e.picture);
}

/// Admit an entry without invalidating texture names already queued in the
/// current ImGui frame. If every cached entry is pinned, return the generic
/// icon for the extra card; no unbounded growth or same-frame visual alias.
Entry* FindOrAdmit(const std::string& key) {
    if (auto found=gEntries.find(key);found!=gEntries.end()) return &found->second;
    if (gEntries.size()>=kMaxEntries) {
        auto oldest=gEntries.end();
        for (auto it=gEntries.begin();it!=gEntries.end();++it) {
            if (it->second.frame==gFrame || (gJob && gJob->key==it->first)) continue;
            if (oldest==gEntries.end() || it->second.used<oldest->second.used) oldest=it;
        }
        if (oldest==gEntries.end()) return nullptr;
        Drop(oldest->second.picture);
        gEntries.erase(oldest);
    }
    return &gEntries.try_emplace(key).first->second;
}

} // namespace

void BeginFilePreviewFrame() {
    ++gFrame;
    for (auto& [key,entry]:gEntries) if (entry.retire) { Drop(entry.picture); entry.retire=false; }
    TakeResult();
}

FilePreview FilePreviewOf(const std::filesystem::path& file) {
    try {
        const Clock::time_point now=Clock::now();
        gAsked=now;
        const std::string key=ToUtf8(file);
        Entry* cached=FindOrAdmit(key);
        if (!cached) return {};
        Entry& e=*cached;
        e.frame=gFrame;
        e.used=++gUsed;
        // The disk is asked about the file's date at most once a second.
        if (now-e.checked>std::chrono::seconds(1)) {
            e.checked=now;
            std::error_code ec;
            const auto stamp=std::filesystem::last_write_time(file,ec);
            e.picture.missing=static_cast<bool>(ec);
            if (ec) return e.picture; // gone: dim its old image until eviction
            if (stamp!=e.stamp) {
                e.stamp=stamp;
                e.read=false;
                e.picture.modified=SystemMs(stamp);
            }
        }
        if (!e.read && !e.picture.loading && !e.picture.missing && !gJob) {
            try {
                // Publish loading only after async launch and Job creation succeed.
                gJob=Job{key,e.stamp,std::async(std::launch::async,[file] { return ReadPicture(file); })};
                e.picture.loading=true;
            } catch (...) {
                e.picture.loading=false;
                e.read=true;
                e.retire=true;
            }
        }
        if (e.retire) {
            FilePreview icon=e.picture; icon.texture=0; icon.width=icon.height=0; return icon;
        }
        return e.picture;
    } catch (const std::exception&) {
        // Even a lookup allocation/path conversion failure cannot poison the
        // persistent job state or the entire Home frame.
        return {};
    }
}

bool FilePreviewsBusy() {
    // Only while the home page asks: a job finished meanwhile waits for it.
    return gJob.has_value() && Clock::now() - gAsked < std::chrono::seconds(1);
}

void ClearFilePreviews(bool contextValid) {
    // std::async's pending result owns its file/path; on shutdown, finish it
    // without touching the old context or publishing a texture.
    gJob.reset();
    for (auto& [key,entry]:gEntries) Drop(entry.picture,contextValid);
    gEntries.clear();
    gAsked={};
}

FilePreviewCacheStats GetFilePreviewCacheStats() {
    FilePreviewCacheStats out;
    out.entries=gEntries.size();
    for (const auto& [key,e]:gEntries) if (e.picture.texture) {
        ++out.textures;
        out.bytes+=static_cast<std::size_t>(e.picture.width)*static_cast<std::size_t>(e.picture.height)*4;
    }
    return out;
}

} // namespace bz::app
