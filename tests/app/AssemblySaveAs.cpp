#include "app/AppContext.h"
#include "app/Application.h"
#include "app/assembly/InPlace.h"
#include "app/Operations.h"
#include "app/features/OperationEditors.h"
#include "assembly/AssemblyFile.h"
#include "app/sketch/SketchEditor.h"
#include "app/scripting/Scripting.h"
#include <cmath>
#include "document/BzcFile.h"
#include "document/Commands.h"
#include "document/Origin.h"
#include "document/SketchFeature.h"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace bz;
using namespace bz::app;
namespace fs = std::filesystem;

struct Fixture {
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
    AppContext app{ui, settings, workspace, actions, notes, autosave, viewport, sketch, ops, shell, deferred};
    explicit Fixture(const fs::path& root) : autosave(root / "recovery") {}
};

template<class T>
void Require(const T& ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

std::string Bytes(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read " + file.string());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void AddContextSketch(doc::Document& part, ObjectId component) {
    auto sketch = std::make_unique<doc::SketchFeature>();
    sketch->id = part.Ids().Next();
    sketch->placement = {doc::origin::kPlaneXY, *doc::origin::PlaneFrame(doc::origin::kPlaneXY), false, {}};
    const ObjectId a = sketch->sketch.AddPoint(part.Ids(), {0, 0});
    const ObjectId b = sketch->sketch.AddPoint(part.Ids(), {10, 0});
    const ObjectId c = sketch->sketch.AddPoint(part.Ids(), {10, 10});
    const ObjectId d = sketch->sketch.AddPoint(part.Ids(), {0, 10});
    const ObjectId first = sketch->sketch.AddLine(part.Ids(), a, b);
    const ObjectId second = sketch->sketch.AddLine(part.Ids(), b, c);
    sketch->sketch.AddLine(part.Ids(), c, d);
    sketch->sketch.AddLine(part.Ids(), d, a);
    for (const auto& [name, curve] : {std::pair{"source", first}, std::pair{"destination", second}}) {
        doc::ContextProjection projection{};
        projection.assembly = name;
        projection.component = component;
        projection.curve = curve;
        projection.adaptive = false;
        sketch->contextProjections.push_back(projection);
    }
    part.Insert(std::move(sketch), part.FeatureCount());
}

bz::doc::ExtrudeFeature& AddBox(Session& s, double x, const char* height) {
    auto& d = s.doc;
    auto sketch = std::make_unique<doc::SketchFeature>();
    sketch->id = d.Ids().Next();
    sketch->placement = {doc::origin::kPlaneXY, *doc::origin::PlaneFrame(doc::origin::kPlaneXY), false, {}};
    auto& sk = sketch->sketch;
    const ObjectId a = sk.AddPoint(d.Ids(), {x, 0}), b = sk.AddPoint(d.Ids(), {x + 10, 0});
    const ObjectId c = sk.AddPoint(d.Ids(), {x + 10, 10}), e = sk.AddPoint(d.Ids(), {x, 10});
    sk.AddLine(d.Ids(), a, b);
    sk.AddLine(d.Ids(), b, c);
    sk.AddLine(d.Ids(), c, e);
    sk.AddLine(d.Ids(), e, a);
    auto feature = std::make_unique<doc::ExtrudeFeature>();
    feature->id = d.Ids().Next();
    feature->sketch = sketch->id;
    feature->operation = doc::BooleanOp::NewBody;
    feature->distance.expression = height;
    auto& box = *feature;
    d.Insert(std::move(sketch), d.FeatureCount());
    d.Insert(std::move(feature), d.FeatureCount());
    return box;
}

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    try {
        const fs::path root = argv[2];
        fs::create_directories(root);
        const std::string scenario = argv[1];
        const bool otherFolder = scenario == "cross-folder" || scenario == "undo";
        const bool useContext = scenario == "context";
        const bool aliasScenario = scenario == "alias";
        const bool combined = scenario == "combined" || aliasScenario;
        const bool depthChanged = combined || scenario == "changed-depth";
        Fixture f(root);
        const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
        RegisterActions(f.app);
        const fs::path from = root / "source";
        const fs::path to = otherFolder ? root / "target" : from;
        fs::create_directories(from);
        fs::create_directories(to);

        const fs::path original = from / "source.bza";
        const fs::path partFile = from / "part.bzc";
        const fs::path untouchedFile = from / "base.bzc";
        const bool secondRefused = scenario == "second-refused";
        const fs::path target = to / "destination.bza";
        fs::path obstruction = target;
        if (scenario == "write-refused") obstruction += ".saving";
        if (secondRefused) obstruction = to / "part - destination.bzc.saving";
        fs::create_directory(obstruction);
        doc::Document base;
        base.info.name = "Assembly datum";
        Require(doc::SaveBzc(base, untouchedFile, "tests"), "seed base");
        assembly::Assembly seed;
        const ObjectId datum = seed.AddComponent("base.bzc", "datum").id;
        const ObjectId id = seed.AddComponent("part.bzc", "first placement").id;
        const ObjectId repeated = seed.AddComponent("part.bzc", "second placement").id;
        doc::Document part;
        part.info.name = "Original";
        if (useContext) AddContextSketch(part, datum);
        if (depthChanged) {
            Session seedPart;
            AddBox(seedPart, 0.0, "4");
            seedPart.RebuildNow();
            part = std::move(seedPart.doc);
        }
        Require(doc::SaveBzc(part, partFile, "tests"), "seed part");
        Require(assembly::SaveAssembly(seed, original, "tests"), "seed assembly");
        const auto source = Bytes(original);
        const auto details = Bytes(partFile);
        const auto untouched = Bytes(untouchedFile);
        Session* other = nullptr;
        const fs::path occupied = from / "occupied.bza";
        std::string occupiedBytes;
        if (combined) {
            Require(assembly::SaveAssembly(seed, occupied, "tests"), "seed occupied assembly");
            occupiedBytes = Bytes(occupied);
            Require(f.workspace.Open(occupied, f.notes, f.settings), "open occupied assembly");
            other = f.app.Doc();
            other->assembly->MarkUnsaved();
        }
        Require(f.workspace.Open(original, f.notes, f.settings), "open assembly");
        Session& assembly = *f.app.Doc();
        assembly.hasCamera = true;
        if (secondRefused || scenario == "ordinary-second-refused") {
            Require(EditInPlace(f.app, assembly, datum), "edit the first detail");
            auto first = f.app.Doc()->doc.info;
            first.name = "Another unsaved edit";
            f.app.Doc()->Execute(doc::SetPartInfo(first));
            ReturnToAssembly(f.app);
        }
        Require(EditInPlace(f.app, assembly, id), "begin in-place edit via actual handler");
        Session& edited = *f.app.Doc();
        auto changed = edited.doc.info;
        changed.name = "Unsaved edit";
        changed.designation = "edit-only-marker-011";
        edited.Execute(doc::SetPartInfo(changed));
        if (depthChanged) {
            auto altered = edited.doc.Features().back()->Clone();
            static_cast<doc::ExtrudeFeature&>(*altered).distance.expression = "9";
            edited.Execute(doc::ReplaceFeature(std::move(altered), "controller changed depth"));
        }
        const auto componentPath = assembly.assembly->assembly.FindComponent(id)->path;
        auto inPlaceSnapshot = assembly.assembly->inPlaceStart.part;

        // Exercise cancellation through the registered action and native-dialog adapter.
        unsetenv("BZ_TEST_SAVE_PATH");
        Require(f.actions.Run("file.saveAs"), "run registered Save As for cancellation");
        Require(assembly.path == original && edited.path == partFile && edited.IsModified(), "cancel retains document paths and edit");
        Require(Bytes(original) == source && Bytes(partFile) == details, "cancel retains source bytes");

        if (scenario == "ordinary-refused" || scenario == "ordinary-second-refused") {
            fs::path blocked = scenario == "ordinary-refused" ? original : partFile;
            blocked += ".saving";
            Require(fs::create_directory(blocked), "block ordinary archive write");
            Require(f.actions.Run("file.save"), "dispatch regular Save");
            const auto notes = f.notes.Current();
            const bool rejected = !notes.empty() && notes.back().kind == Notifications::Kind::Error;
            const bool dirty = edited.IsModified() && assembly.IsModified();
            const bool sourceIntact = Bytes(original) == source && Bytes(partFile) == details
                && Bytes(untouchedFile) == untouched;
            const bool pathsIntact = assembly.path == original && edited.path == partFile
                && assembly.assembly->InPlaceSession() == &edited;
            bool noBackups = true;
            for (const auto& entry : fs::directory_iterator(from))
                if (entry.path().extension() == ".save-backup") noBackups = false;
            std::cout << "regular Save refusal: rejected=" << rejected << " dirty=" << dirty
                      << " sourceIntact=" << sourceIntact << " pathsIntact=" << pathsIntact
                      << " noBackups=" << noBackups << '\n';

            Require(fs::remove(blocked), "remove write refusal");
            Require(f.actions.Run("file.save"), "retry ordinary Save");
            const auto reopened = assembly::LoadAssembly(original);
            const auto detail = doc::LoadBzc(partFile);
            const bool saved = reopened && detail && detail->info.name == "Unsaved edit"
                && assembly::ResolvePartPath(original, reopened->FindComponent(id)->path) == partFile
                && !assembly.IsModified() && !edited.IsModified();
            const auto first = doc::LoadBzc(untouchedFile);
            const bool earlierPartSaved = scenario != "ordinary-second-refused"
                || (first && first->info.name == "Another unsaved edit");
            std::cout << "regular Save retry: saved=" << saved << " earlierPartSaved=" << earlierPartSaved << '\n';
            return rejected && dirty && sourceIntact && pathsIntact && noBackups && saved && earlierPartSaved ? 0 : 1;
        }

        bool conflictRejected = true;
        if (combined) {
            // Use the public command while the assembly itself is the current document.
            ReturnToAssembly(f.app);
            const auto beforeCommand = doc::DocumentToJson(edited.doc);
            fs::path requested = occupied;
            if (aliasScenario) {
                requested = from / "alias.bza";
                fs::create_symlink(occupied.filename(), requested);
            }
            const auto response = scripting::Run(f.app,
                nlohmann::json{{"command", "doc.save"}, {"args", {{"path", requested.string()}}}}.dump());
            conflictRejected = !nlohmann::json::parse(response).value("ok", true)
                && Bytes(occupied) == occupiedBytes && Bytes(original) == source && Bytes(partFile) == details
                && other->IsModified() && assembly.path == original && edited.path == partFile && edited.IsModified()
                && doc::DocumentToJson(edited.doc) == beforeCommand
                && (!aliasScenario || fs::read_symlink(requested) == occupied.filename());
            std::cout << "shared destination rejected without mutation=" << conflictRejected << '\n';
            if (!conflictRejected) return 1; // do not run the remaining phases on a corrupt fixture
            Require(EditInPlace(f.app, assembly, id), "resume editing after rejection");
            inPlaceSnapshot = assembly.assembly->inPlaceStart.part;
        }

        // Returning to the assembly legitimately evaluates the active feature.
        // Compare with the state immediately before the failing Save As.
        const auto editDoc = doc::DocumentToJson(edited.doc);
        setenv("BZ_TEST_SAVE_PATH", target.c_str(), 1);
        Require(f.actions.Run("file.saveAs"), "run registered Save As for failure");
        const bool sourceBytesOk = Bytes(original) == source && Bytes(partFile) == details && Bytes(untouchedFile) == untouched;
        const bool linksOk = assembly.path == original && edited.path == partFile &&
            assembly.assembly->assembly.FindComponent(id)->path == componentPath && assembly.assembly->InPlaceSession() == &edited;
        const bool dirtyOk = edited.IsModified() && assembly.IsModified() && doc::DocumentToJson(edited.doc) == editDoc &&
            assembly.assembly->inPlaceStart.part == inPlaceSnapshot;
        bool noOrphanParts = true;
        for (const auto& entry : fs::directory_iterator(to)) {
            const auto& file = entry.path();
            if (file.extension() == ".bzc" && file != partFile && file != untouchedFile)
                noOrphanParts = false;
        }
        const auto notes = f.notes.Current();
        const bool errorOk = !notes.empty() && notes.back().kind == Notifications::Kind::Error;
        std::cout << "failure: sourceBytes=" << sourceBytesOk << " links=" << linksOk << " dirty=" << dirtyOk
                  << " status=" << errorOk << " no orphan parts=" << noOrphanParts << '\n';

        // Screen result on retries even on faulty baselines so we can distinguish failures.
        Require(fs::remove(obstruction), "remove real filesystem barrier");
        Require(f.actions.Run("file.saveAs"), "run registered Save As for retry");
        auto reopened = assembly::LoadAssembly(target);
        Require(reopened, "reopen actual destination assembly");
        const auto finalPart = assembly::ResolvePartPath(target, reopened->FindComponent(id)->path);
        const auto otherPart = assembly::ResolvePartPath(target, reopened->FindComponent(repeated)->path);
        auto saved = doc::LoadBzc(finalPart);
        if (secondRefused) {
            const auto first = assembly::ResolvePartPath(target, reopened->FindComponent(datum)->path);
            auto savedFirst = doc::LoadBzc(first);
            Require(savedFirst && savedFirst->info.name == "Another unsaved edit", "retry also writes the first edit");
        }
        const bool successOk = finalPart != partFile && finalPart == otherPart && saved &&
            saved->info.name == "Unsaved edit" && saved->info.designation == "edit-only-marker-011" &&
            assembly.path == target && edited.path == finalPart && !assembly.IsModified() &&
            Bytes(original) == source && Bytes(partFile) == details && Bytes(untouchedFile) == untouched;
        const auto* sketch = saved && saved->FeatureCount() == 1
            ? dynamic_cast<const doc::SketchFeature*>(saved->Features().front().get()) : nullptr;
        const bool cacheOk = !depthChanged || (saved && saved->FeatureCount() == 2 &&
            static_cast<const doc::ExtrudeFeature&>(*saved->Features().back()).distance.expression == "9" &&
            static_cast<const doc::ExtrudeFeature&>(*saved->Features().back()).distance.value == 9.0);
        bool geometryOk = true;
        if (combined && saved) {
            kernel::Model rebuilt;
            rebuilt.Rebuild(*saved);
            geometryOk = std::abs(rebuilt.Volume() - 900.0) < 1e-6
                && other->IsModified() && Bytes(occupied) == occupiedBytes;
            std::cout << "volume after reopen=" << rebuilt.Volume() << '\n';
        }
        std::cout << "evaluated on disk=" << cacheOk << '\n';
        const bool referencesOk = !useContext || (sketch && sketch->contextProjections.size() == 2 &&
            sketch->contextProjections[0].assembly == "destination" && sketch->contextProjections[1].assembly == "destination");
        std::cout << "retry: saved=" << successOk << " refs=" << referencesOk << " component=" << finalPart << '\n';

        if (scenario == "undo") {
            ReturnToAssembly(f.app);
            const bool hadUndo = assembly.assembly->Undo();
            const bool undoPath = assembly::ResolvePartPath(target, assembly.assembly->assembly.FindComponent(id)->path) == finalPart;
            const bool hadRedo = hadUndo && assembly.assembly->Redo();
            std::cout << "undo: available=" << hadUndo << " keeps path=" << undoPath << " redo=" << hadRedo << '\n';
            if (!hadUndo || !undoPath || !hadRedo) return 1;
        }

        auto subsequent = edited.doc.info;
        subsequent.name = "Written by regular Save";
        edited.Execute(doc::SetPartInfo(subsequent));
        Require(f.actions.Run("file.save"), "run regular Save");
        auto regular = doc::LoadBzc(finalPart);
        const bool regularOk = regular && regular->info.name == "Written by regular Save" &&
            Bytes(original) == source && Bytes(partFile) == details;
        std::cout << "regular save=" << regularOk << '\n';
        return conflictRejected && sourceBytesOk && linksOk && dirtyOk && errorOk && noOrphanParts
            && successOk && referencesOk && cacheOk && geometryOk && regularOk ? 0 : 1;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 2;
    }
}
