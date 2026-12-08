#include "app/AppContext.h"
#include "app/Operations.h"
#include "app/drawing/DrawingViews.h"
#include "app/features/OperationEditors.h"
#include "app/scripting/Scripting.h"
#include "app/sketch/SketchEditor.h"
#include "drawing/DrawingFile.h"
#include "document/BzcFile.h"
#include "document/Commands.h"
#include "document/SketchFeature.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace {
namespace fs = std::filesystem;
using namespace bz;

void Check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

using namespace bz::app;

struct RecoveryApp {
    ui::Theme theme = ui::Theme::Light();
    ui::Fonts fonts;
    ui::Icons icons;
    ui::Ui ui{theme, fonts, icons};
    Settings settings;
    Workspace workspace;
    ActionRegistry actions;
    Notifications notes;
    Autosave autosave;
    render::Viewport viewport;
    SketchEditor sketch;
    OperationEditors ops;
    ShellState shell;
    std::vector<std::function<void()>> deferred;
    AppContext app{ui, settings, workspace, actions, notes, autosave, viewport, sketch, ops, shell, deferred, 0.0, {}, {}, {}, nullptr, nullptr, {}};

    explicit RecoveryApp(const fs::path& recovery) : autosave(recovery) {}

    Session& RecoverDrawing() {
        shell.recoverable = autosave.FindRecoverable();
        Check(shell.recoverable.size() == 1, "expected exactly one recovery slot at startup");
        const auto candidate = shell.recoverable.front();
        RecoverDocument(app, candidate);
        Check(workspace.ActiveTab() && workspace.ActiveTab()->drawing, "recovery did not open a drawing");
        Check(shell.recoverable.empty(), "the recovered copy is still offered in this run");
        return *workspace.ActiveTab();
    }
};

std::string FileBytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    Check(in.good(), "could not read original drawing");
    std::ostringstream bytes;
    bytes << in.rdbuf();
    return bytes.str();
}

void RecoverDrawingAfterCloseRequest(const fs::path& root, bool named) {
    const auto recovery = root / "autosave";
    const auto project = root / "project";
    const auto original = project / "Sheet.bzd";
    const auto part = project / "Part.bzc";
    fs::create_directories(project);
    doc::Document model;
    model.info.name = "Original model";
    Check(bool(doc::SaveBzc(model, part, "BreezeCAD test")), "create the linked part");
    ObjectId modelId;
    std::string originalBytes;
    {
        RecoveryApp before(recovery);
        Session& draft = before.workspace.NewDrawing();
        auto& drawing = *draft.drawing;
        drawing.Change("Link model", [&](drawing::Drawing& d) {
            modelId = d.Ids().Next();
            d.models.push_back({modelId, DrawingState::StoredPath(part)});
        });
        if (named) {
            Check(before.workspace.SaveTo(draft, original, before.notes, before.settings), "save the original A3");
            originalBytes = FileBytes(original);
        }
        drawing.Change("Resize sheet", [](drawing::Drawing& d) { d.sheets.front().size = drawing::SheetSize::A1; });
        Check(before.autosave.WriteNow(draft, 1.0), "capture the edited drawing before restart");
    }
    {
        RecoveryApp reopened(recovery);
        Session& draft = reopened.RecoverDrawing();
        Check(draft.drawing->Sheet().size == drawing::SheetSize::A1, "the resized sheet did not recover");
        Check(draft.path == (named ? original : fs::path{}), "unexpected save destination after recovery");
        const auto linked = DrawingViews::ModelFile(*draft.drawing, modelId);
        Check(linked == part, "the drawing switched linked parts");
        const auto resolved = doc::LoadBzc(linked);
        Check(resolved && resolved->info.name == "Original model", "cannot read properties from the original part");
        if (named) Check(FileBytes(original) == originalBytes, "recovery overwrote the original");
        else Check(!fs::exists(original), "recovery wrote an untitled drawing");
        const bool dirty = draft.IsModified();
        RequestClose(reopened.app, reopened.workspace.ActiveIndex());
        std::cout << "recovered dirty=" << dirty << ", close prompt=" << reopened.shell.closeRequest.has_value()
                  << ", persistent copies=" << reopened.autosave.FindRecoverable().size() << '\n';
        Check(dirty && reopened.shell.closeRequest == 0 && reopened.workspace.ActiveTab(), "closing silently lost the recovered A1");
        Check(!reopened.autosave.WriteNow(draft, 2.0), "unmodified recovery needlessly rewrote the copy");
        // End the process before the user answers the close question.
    }
    RecoveryApp again(recovery);
    Session& draft = again.RecoverDrawing();
    Check(draft.IsModified() && draft.drawing->Sheet().size == drawing::SheetSize::A1, "the second restart lost A1");
    Check(DrawingViews::ModelFile(*draft.drawing, modelId) == part, "a second recovery switched the linked part");
    draft.drawing->Change("Change title", [](drawing::Drawing& d) {
        d.sheets.front().title.fields[drawing::field::kName] = "Recovered";
    });
    Check(again.autosave.WriteNow(draft, 3.0), "edits after recovery cannot be autosaved");
    const auto copies = again.autosave.FindRecoverable();
    Check(copies.size() == 1, "autosave duplicated the recovered document");
    const auto latest = drawing::LoadDrawing(copies.front().copy);
    Check(latest && latest->sheets.front().title.fields.at(drawing::field::kName) == "Recovered", "wrong slot after new edit");
    if (!named) {
        // Keep the untitled recovery until a destination has really been written.
        const auto refused = root / "not-a-file.bzd";
        fs::create_directory(refused);
        setenv("BZ_TEST_SAVE_PATH", refused.c_str(), 1);
        SaveDocument(again.app, false);
        Check(fs::is_directory(refused) && draft.path.empty(), "saving onto a directory unexpectedly succeeded");
        Check(draft.IsModified() && again.autosave.FindRecoverable().size() == 1, "failed save lost recovery");
        setenv("BZ_TEST_SAVE_PATH", original.c_str(), 1);
    }
    SaveDocument(again.app, false);
    Check(!draft.IsModified() && draft.path == original, "successful Save did not make recovery clean");
    Check(again.autosave.FindRecoverable().empty(), "successful Save left a stale recovery slot");
    RequestClose(again.app, again.workspace.ActiveIndex());
    Check(!again.shell.closeRequest && !again.workspace.ActiveTab(), "a saved drawing should close immediately");
    Check(again.workspace.Open(original, again.notes, again.settings), "reopen the saved drawing");
    const auto& saved = *again.workspace.ActiveTab()->drawing;
    Check(saved.Sheet().size == drawing::SheetSize::A1, "A1 did not survive saving");
    Check(saved.Sheet().title.fields.at(drawing::field::kName) == "Recovered", "edited title did not survive saving");
    Check(DrawingViews::ModelFile(saved, modelId) == part, "the saved drawing switched parts");
}

void SaveRecoveredDrawingByCommand(const fs::path& root) {
    const auto recovery = root / "autosave";
    {
        RecoveryApp before(recovery);
        Session& draft = before.workspace.NewDrawing();
        draft.drawing->Change("Resize sheet", [](drawing::Drawing& d) { d.sheets.front().size = drawing::SheetSize::A1; });
        Check(before.autosave.WriteNow(draft, 1.0), "capture the edited drawing before restart");
    }
    RecoveryApp reopened(recovery);
    Session& draft = reopened.RecoverDrawing();
    draft.drawing->Change("Resize again", [](drawing::Drawing& d) { d.sheets.front().size = drawing::SheetSize::A2; });
    const auto file = root / "final.bzd";
    const auto refused = root / "refused.bzd";
    fs::create_directory(refused);
    const auto save = [&](const fs::path& destination) {
        const nlohmann::json request = {{"command", "doc.save"}, {"args", {{"path", destination.string()}}}};
        return nlohmann::json::parse(scripting::Run(reopened.app, request.dump())).value("ok", false);
    };
    Check(!save(refused) && reopened.autosave.FindRecoverable().size() == 1, "failed command discarded the recovery slot");
    Check(save(file) && !draft.IsModified(), "doc.save did not save the recovered drawing");
    const auto saved = drawing::LoadDrawing(file);
    Check(saved && saved->sheets.front().size == drawing::SheetSize::A2, "wrong revision written by doc.save");
    Check(reopened.autosave.FindRecoverable().empty(), "doc.save left stale A1 for the next start");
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
        else if (scenario == "drawing-named") RecoverDrawingAfterCloseRequest(argv[2], true);
        else if (scenario == "drawing-untitled") RecoverDrawingAfterCloseRequest(argv[2], false);
        else if (scenario == "drawing-command-save") SaveRecoveredDrawingByCommand(argv[2]);
        else return 2;
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
