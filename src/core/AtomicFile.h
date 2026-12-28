#pragma once
// Local files only: a temporary name is reserved exclusively, never opened
// through another file's alias. Failed writes remove only our own new file.
#include <filesystem>
#include <string_view>
#include <cstdio>
#include <chrono>
#include <thread>
#include <fcntl.h>
#if defined(_WIN32)
#include <io.h>
#include <sys/stat.h>
#else
#include <unistd.h>
#endif
namespace bz {
enum class LocalWriteResult { Ok, CannotCreate, Failed, CannotReplace };
inline LocalWriteResult WriteExclusiveDurable(const std::filesystem::path& path, std::string_view bytes) {
#if defined(_WIN32)
    const int fd = _wopen(path.c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0666);
#endif
    if (fd < 0) return LocalWriteResult::CannotCreate;
#if defined(_WIN32)
    std::FILE* f = _fdopen(fd, "wb");
    if (!f) _close(fd);
#else
    std::FILE* f = ::fdopen(fd, "wb");
    if (!f) ::close(fd);
#endif
    bool ok = false;
    if (f) {
        ok = bytes.empty() || std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
        ok = std::fflush(f) == 0 && ok;
#if defined(_WIN32)
        ok = _commit(fd) == 0 && ok;
#else
        ok = ::fsync(fd) == 0 && ok;
#endif
        ok = std::fclose(f) == 0 && ok;
    }
    if (!ok) { std::error_code ec; std::filesystem::remove(path, ec); }
    return ok ? LocalWriteResult::Ok : LocalWriteResult::Failed;
}
inline LocalWriteResult ReplaceLocalFile(const std::filesystem::path& path, std::string_view bytes) {
    auto temp = path; temp += ".saving";
    const auto written = WriteExclusiveDurable(temp, bytes);
    if (written != LocalWriteResult::Ok) return written;
    std::error_code ec;
    // Antivirus/cloud clients can briefly hold the target on Windows.
    for (int attempt=0;;++attempt) {
        std::filesystem::rename(temp,path,ec);
        if (!ec || attempt==4) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (ec) { std::filesystem::remove(temp,ec); return LocalWriteResult::CannotReplace; }
    return LocalWriteResult::Ok;
}
} // namespace bz
