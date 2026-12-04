#include "app/Autosave.h"
#include "document/BzcFile.h"
#include "document/Commands.h"
#include "document/SketchFeature.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
namespace fs = std::filesystem;
using namespace bz;

void Check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void SetName(app::Session& session, const char* name) {
    auto info = session.doc.info;
    info.name = name;
    session.Execute(doc::SetPartInfo(info));
    Check(session.IsModified(), "fixture must be dirty");
}

void CheckRecovery(const app::Autosave& autosave, const char* name) {
    const auto recovered = autosave.FindRecoverable();
    Check(recovered.size() == 1, "expected exactly one recoverable copy");
    const auto document = doc::LoadBzc(recovered.front().copy);
    Check(document && document->info.name == name, "wrong revision available for recovery");
}

void IndexDestinationRefused(const fs::path& root) {
    app::Session session;
    app::Autosave autosave(root);
    SetName(session, "first edit");
    const fs::path index = root / session.autosaveKey / "info.json";
    Check(fs::create_directories(index), "block metadata destination with a real directory");

    const auto previous = session.autosavedRevision;
    const bool saved = autosave.WriteNow(session, 1.0);
    std::cout << "blocked index: success=" << saved
              << " revision retained=" << (session.autosavedRevision == previous) << '\n';
    Check(!saved && session.autosavedRevision == previous, "failed index was treated as successful");
    Check(autosave.FindRecoverable().empty(), "published recovery despite index failure");

    Check(fs::remove(index), "remove directory barrier");
    Check(autosave.WriteNow(session, 2.0), "retry the exact same edit");
    CheckRecovery(autosave, "first edit");
}

void PreservePreviousIndex(const fs::path& root) {
    app::Session session;
    app::Autosave autosave(root);
    SetName(session, "previous copy");
    Check(autosave.WriteNow(session, 1.0), "publish a recoverable baseline");
    CheckRecovery(autosave, "previous copy");
    const auto previous = session.autosavedRevision;

    const fs::path temporary = root / session.autosaveKey / "info.json.saving";
    Check(fs::create_directory(temporary), "block metadata staging");
    SetName(session, "latest draft");
    Check(!autosave.WriteNow(session, 2.0), "staging failure must not report success");
    Check(session.autosavedRevision == previous, "failed staging consumed an edit revision");
    CheckRecovery(autosave, "previous copy");

    Check(fs::remove(temporary), "remove metadata staging barrier");
    Check(autosave.WriteNow(session, 3.0), "retry latest draft");
    CheckRecovery(autosave, "latest draft");
}

void UnreadableIndexKeepsPublishedSlot(const fs::path& root) {
    app::Session session;
    app::Autosave autosave(root);
    SetName(session, "first published copy");
    Check(autosave.WriteNow(session, 1.0), "seed slot one");
    const auto revision = session.autosavedRevision;
    const auto index = root / session.autosaveKey / "info.json";
    const auto originalPermissions = fs::status(index).permissions();
    fs::permissions(index, fs::perms::none);
    const bool restricted = !std::ifstream(index);
    SetName(session, "next edit");
    const bool saved = restricted && autosave.WriteNow(session, 2.0);
    fs::permissions(index, originalPermissions);

    Check(restricted, "run permission fixture without root privileges");
    Check(!saved && session.autosavedRevision == revision, "unreadable index must not consume the revision");
    CheckRecovery(autosave, "first published copy");
    Check(autosave.WriteNow(session, 3.0), "retry after restoring read permission");
    CheckRecovery(autosave, "next edit");
}

void RetainAssemblyWithEditedPart(const fs::path& root) {
    app::Session assembly;
    auto& state = assembly.MakeAssembly();
    assembly.path = root / "assembly.bza";
    const auto partPath = root / "part.bzc";
    state.assembly.AddComponent("part.bzc", "component");
    auto part = std::make_unique<app::Session>();
    SetName(*part, "previous part");
    auto& edit = state.parts.emplace_back(app::AssemblyState::PartEdit{partPath, std::move(part), true});
    app::Autosave autosave(root / "recovery");

    auto checkPart = [&](const char* name) {
        const auto recoverable = autosave.FindRecoverable();
        Check(recoverable.size() == 1 && recoverable.front().parts.size() == 1, "assembly recovery bundle incomplete");
        const auto& member = recoverable.front().parts.front();
        Check(member.file == partPath && member.created, "recovery part source and created flag changed");
        const auto saved = doc::LoadBzc(member.copy);
        Check(saved && saved->info.name == name, "wrong part in recovery bundle");
    };

    Check(autosave.WriteNow(assembly, 1.0), "publish assembly bundle");
    checkPart("previous part");
    const auto staging = root / "recovery" / assembly.autosaveKey / "info.json.saving";
    std::ofstream(staging) << "unrelated staging entry";
    SetName(*edit.session, "latest part");
    Check(!autosave.WriteNow(assembly, 2.0), "occupied staging entry must block publication");
    std::string contents;
    std::getline(std::ifstream(staging), contents);
    Check(contents == "unrelated staging entry", "overwrote a staging entry not reserved by this write");
    checkPart("previous part");
    Check(fs::remove(staging), "unblock staging path");
    Check(autosave.WriteNow(assembly, 3.0), "retry assembly publication");
    checkPart("latest part");
}

void MetadataOnlyRevision(const fs::path& root) {
    app::Session session;
    auto sketch = std::make_unique<doc::SketchFeature>();
    sketch->id = session.doc.Ids().Next();
    session.doc.Insert(std::move(sketch), 0);
    session.doc.info.name = "original";
    session.doc.ClearDirty();
    session.MarkSaved();
    session.autosavedRevision = session.ContentRevision();

    app::Autosave autosave(root);
    auto info = session.doc.info;
    info.name = "edited name";
    session.Execute(doc::SetPartInfo(info));
    Check(session.IsModified(), "metadata command must mark the session dirty");
    Check(session.doc.DirtyFrom() == session.doc.FeatureCount(), "metadata must not dirty geometry");
    Check(autosave.WriteNow(session, 1.0), "metadata alone must be autosaved");
    CheckRecovery(autosave, "edited name");

    session.Undo();
    Check(!session.IsModified(), "undo returned to the file revision");
    session.Redo();
    Check(session.doc.DirtyFrom() == session.doc.FeatureCount(), "metadata redo must not dirty geometry");
    Check(autosave.WriteNow(session, 2.0), "metadata redo must become a new autosave revision");
    CheckRecovery(autosave, "edited name");
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    try {
        const std::string scenario = argv[1];
        if (scenario == "index-refused") IndexDestinationRefused(argv[2]);
        else if (scenario == "retain-index") PreservePreviousIndex(argv[2]);
        else if (scenario == "index-unreadable") UnreadableIndexKeepsPublishedSlot(argv[2]);
        else if (scenario == "assembly-bundle") RetainAssemblyWithEditedPart(argv[2]);
        else if (scenario == "metadata-only") MetadataOnlyRevision(argv[2]);
        else return 2;
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
