#include "app/Autosave.h"

#include "app/AssemblyState.h"
#include "app/Settings.h"
#include "core/I18n.h"
#include "core/Folders.h"
#include "core/Log.h"
#include "core/PathText.h"
#include "document/BzcFile.h"
#include "document/JsonIO.h"
#include "kernel/Model.h"

#include <nlohmann/json.hpp>

#include <ctime>
#include <format>
#include <fstream>

namespace bz::app {
namespace {

constexpr double kIdleBeforeWrite = 2.5;   // seconds without input

std::string NowText() {
    const std::time_t t = std::time(nullptr);
    const std::tm* local = std::localtime(&t);   // only called from the UI thread
    return local ? std::format("{:02}.{:02} {:02}:{:02}", local->tm_mday, local->tm_mon + 1, local->tm_hour, local->tm_min)
                 : std::string{};
}

} // namespace

bool Autosave::Update(Session& session, const Settings& settings, double now, double idleSeconds) {
    if (!session.IsModified()) {
        session.unsavedSince = -1.0;
        return false;
    }
    if (session.unsavedSince < 0) session.unsavedSince = now;
    if (settings.autosaveMinutes <= 0) return false;
    if (session.autosavedRevision == session.ContentRevision()) return false;
    if (now - session.unsavedSince < settings.autosaveMinutes * 60.0) return false;
    if (idleSeconds < kIdleBeforeWrite) return false;
    return Write(session, now);
}

bool Autosave::WriteNow(Session& session, double now) {
    if (!session.IsModified() || session.autosavedRevision == session.ContentRevision()) return false;
    return Write(session, now);
}

bool Autosave::Write(Session& session, double now) {
    const std::filesystem::path folder = myRoot / session.autosaveKey;
    const Status committed = CommitRecovery(folder,[&](const std::filesystem::path& stage)->Expected<RecoverableDocument> {
        RecoverableDocument rec;
        rec.copy=stage/"copy.bzc";rec.original=session.path;rec.title=session.Title();rec.savedAt=NowText();
        if(const Status status=session.WriteFile(rec.copy,"BreezeCAD autosave");!status)return status.GetError();
        if(session.assembly){
            const auto parts=stage/"parts";
            int n=0;
            for(const AssemblyState::PartEdit& e:session.assembly->parts){
                if(!e.session || !(e.created || e.session->IsModified()))continue;
                std::error_code ec;std::filesystem::create_directories(parts,ec);
                if(ec)return Error{"Не удалось создать папку автосохранения деталей"};
                const auto copy=parts/std::format("part{}.bzc",++n);
                if(const auto status=doc::SaveBzc(e.session->doc,copy,"BreezeCAD autosave",kernel::GeometryKernelVersion());!status)return status.GetError();
                rec.parts.push_back({e.file,copy,e.created});
            }
        }
        return rec;
    });
    if(!committed){log::Warn("Autosave failed: {}",committed.GetError().message);session.unsavedSince=now;return false;}
    session.autosavedRevision = session.ContentRevision();
    session.unsavedSince = now;   // next copy after another interval of changes
    log::Info("Autosaved {}", session.Title());
    return true;
}

void Autosave::Discard(const Session& session) const {
    std::error_code ec;
    std::filesystem::remove_all(myRoot / session.autosaveKey, ec);
}

std::vector<RecoverableDocument> Autosave::FindRecoverable() const {
    std::vector<RecoverableDocument> found;
    for(const auto& entry:FolderEntries(myRoot)) {
        std::error_code ec;if(entry.symlink_status(ec).type()!=std::filesystem::file_type::directory||ec)continue;
        if(auto rec=FindRecovery(entry.path()))found.push_back(std::move(*rec));
    }
    return found;
}

void Autosave::Remove(const RecoverableDocument& doc) const {
    std::error_code ec;
    std::filesystem::remove_all(doc.folder, ec);
}

} // namespace bz::app
