#pragma once
// The pictures saved inside BreezeCAD files (preview.png, written on saving:
// see document/BzcFile.h) as textures for the home page's recent files.
//
// A file is read in the background, one at a time, so a large assembly
// never holds the frame; until it is ready (or when the file has no
// picture) the texture is 0 and the caller draws the kind's icon. The
// picture is read again when the file changes on disk.

#include <filesystem>
#include <cstddef>

namespace bz::app {

struct FilePreview {
    unsigned texture = 0;        ///< GL texture, 0: none (yet)
    int      width = 0, height = 0;
    bool     loading = false;    ///< being read now
    bool     missing = false;    ///< no such file (as of the last look, at most a second ago)
    long long modified = 0;      ///< when the file was last written, ms since 1970 (0: unknown)
};

/// Call once before constructing UI draw commands, with the GL context current.
/// Completed jobs replace textures here; earlier draw commands can never
/// reference a texture deleted halfway through the frame.
void BeginFilePreviewFrame();

/// The picture of `file` (0 texture while it loads or when there is none).
/// Call from a frame begun by BeginFilePreviewFrame (the GL thread).
FilePreview FilePreviewOf(const std::filesystem::path& file);

/// Pictures were read in the background since the last frame: draw another.
bool FilePreviewsBusy();

/// Release cached GL objects before destroying the owning context. Pass false
/// only if that context has already been lost (numeric names are then stale).
void ClearFilePreviews(bool contextValid = true);

struct FilePreviewCacheStats { std::size_t entries=0, textures=0, bytes=0; };
FilePreviewCacheStats GetFilePreviewCacheStats(); ///< nominal level-zero RGBA bytes, not measured VRAM

} // namespace bz::app
