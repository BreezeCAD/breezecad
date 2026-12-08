#include "app/Session.h"

#include <imgui.h>

#include "assembly/AssemblyFile.h"
#include "core/FaultGuard.h"
#include "core/Log.h"
#include "core/Monitor.h"
#include "document/BzcFile.h"
#include "document/DocumentTypes.h"
#include "drawing/DrawingFile.h"
#include "kernel/Model.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>
#include <thread>

namespace bz::app {
namespace {

/// A rebuild expected to take longer than this goes to another thread.
constexpr double kBackgroundAfterMs = 60.0;

std::string NewAutosaveKey() {
    static std::atomic<int> counter{0};   // unique within this process
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::format("{}-{}", std::chrono::duration_cast<std::chrono::milliseconds>(now).count(), ++counter);
}

} // namespace

struct Session::Background {
    doc::Document              doc;     ///< a copy, rebuilt on the other thread
    kernel::Model              model;   ///< a fork of the session's model
    std::size_t                start = 0;
    RebuildTarget              target;
    std::atomic<std::size_t>   done{0}, total{0};
    std::atomic<bool>          finished{false};
    std::atomic<bool>          cancel{false};   ///< asked to stop: after the operation under way
    std::thread                thread;
    std::chrono::steady_clock::time_point began = std::chrono::steady_clock::now();
    double                     rebuildMs = 0, meshMs = 0;   ///< for the monitor
    bool                       resultReady = false;     ///< read by the window only after joining
    bool                       decisionPending = false;  ///< only the window thread reads or writes this

    bool DrawWaitFrame(const std::function<bool()>& alive) {
        struct ResetDecision {
            bool& pending;
            ~ResetDecision() { pending = false; }
        };
        decisionPending = true;
        const ResetDecision reset{decisionPending};
        return alive();
    }
};

Session::Session() : autosaveKey(NewAutosaveKey()) {}

Session::~Session() {
    if (myBackground && myBackground->thread.joinable()) myBackground->thread.join();
}

void Session::RememberPartInput(const std::filesystem::path& file) {
    myPartInput.reset();
#if !defined(BZ_MOBILE)
    if (assembly || drawing || doc.FeatureCount() == 0) return;
    std::error_code error;
    auto absolute = std::filesystem::absolute(file, error);
    if (error) return;
    try {
        auto recipe = doc::DocumentToJson(doc);
        constexpr std::size_t kMaxRecipeBytes = 4 * 1024 * 1024;
        if (recipe.size() <= kMaxRecipeBytes)
            myPartInput.emplace(PartInput{std::move(absolute), std::move(recipe), doc.Revision()});
    } catch (const std::exception&) {
        // An optional cache must not prevent opening or saving the actual file.
    }
#else
    (void)file;
#endif
}

bool Session::HasReusablePart() const {
    // Only a complete build of the last loaded/saved inputs, never a partial
    // preview, a failed operation, or an edit discarded when closing the tab.
    return myPartInput && myPartInput->revision == doc.Revision() &&
           !IsModified() && !recoveredSinceSave && !importing && mode == EditMode::Model &&
           !myBackground && !myRebuilding && myBuiltRevision == doc.Revision() &&
           myRebuildTarget == RebuildTarget{} && myBuiltTarget == RebuildTarget{} &&
           doc.DirtyFrom() >= doc.FeatureCount() && !model.Bodies().empty() &&
           std::ranges::none_of(doc.Features(), [](const auto& feature) {
               return feature->status.state == doc::FeatureState::Error;
           });
}

Session::PartBuild Session::TakePartBuild() {
    // The new tab reads its own appearance and textures from the file.
    doc.look.pictures.clear();
    return {std::move(*myPartInput), std::move(doc), std::move(model), myLastRebuildSeconds};
}

void Session::ReusePart(PartBuild&& previous) {
    // Read the file first, then transfer results only. Keep the newly
    // loaded document metadata, undo history, camera and editing state.
    doc.TakeRebuilt(previous.rebuilt);
    model = std::move(previous.model);
    myBuiltRevision = doc.Revision();
    myBuiltFeatureCount = doc.FeatureCount();
    myLastRebuildSeconds = previous.rebuildSeconds;
}

kernel::Model::Progress Session::RebuildProgress() const {
    if (myBackground) return {myBackground->done.load(), myBackground->total.load()};
    return model.RebuildProgress();
}

void Session::StartBackground() {
    auto job = std::make_unique<Background>();
    job->doc = doc.Clone();
    job->start = model.FirstToRebuild(doc);
    job->model = model.Fork(job->start);
    job->target = myRebuildTarget;
    Background* b = job.get();
    b->thread = std::thread([b, quality = myMeshQuality] {
        // RebuildSlice keeps every OCCT error inside the operation that
        // caused it; anything else must not leave this thread — not even a
        // crash (meshing a degenerate shape): this thread is guarded too
        // (core/FaultGuard.h), the window's thread never sees it.
        std::string fault;
        const bool survived = guard::RunGuarded(
            [b, quality] {
                try {
                    while (!b->model.RebuildSlice(b->doc, b->target.last, b->target.shown, 0.0)) {
                        const kernel::Model::Progress p = b->model.RebuildProgress();
                        b->total = p.total;
                        b->done = p.done;
                        if (b->cancel) return;   // one operation cannot be stopped; the rest is not begun
                    }
                    if (b->cancel) return;
                    const auto rebuilt = std::chrono::steady_clock::now();
                    b->rebuildMs = std::chrono::duration<double, std::milli>(rebuilt - b->began).count();
                    render::Viewport::PrepareMeshes(b->model, quality);
                    b->meshMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - rebuilt).count();
                    b->resultReady = true;
                } catch (const std::exception& e) {
                    log::Error("Background rebuild failed: {}", e.what());
                } catch (...) {   // an OCCT failure outside an operation (meshing)
                    log::Error("Background rebuild failed");
                }
            },
            &fault);
        if (!survived) log::Error("Background rebuild stopped by a crash ({}): discarding the unfinished model", fault);
        mon::WorkDone();
        b->finished = true;
    });
    myBackground = std::move(job);
}

bool Session::AdoptBackground() {
    std::unique_ptr<Background> job = std::move(myBackground);
    job->thread.join();
    myRebuilding = false;
    if (!job->resultReady) return false;

    // The part's revision does not change just because editing moves the
    // preview stop. Geometry for the previous stop cannot be published.
    if (job->target != myRebuildTarget) return false;

    if (mon::Enabled())
        mon::Timed("rebuild", std::format("в фоне, операции {}..{}, сетка {:.0f} мс, всего до показа {:.0f} мс", job->start, doc.FeatureCount(),
                                          job->meshMs,
                                          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - job->began).count()),
                   job->rebuildMs);
    // Made for the document as it is now: take everything. The document
    // changed meanwhile (a value dragged on): still show the shape it got
    // to, the features themselves stay to be rebuilt again.
    const bool current = job->doc.Revision() == doc.Revision();
    if (current) doc.TakeRebuilt(job->doc);
    // What is shown now is built for the job's operations. Counted from the
    // job, not the document: an operation cancelled while the job ran (its
    // preview) left the document one shorter, and the count compared with
    // the document's would say "nothing to rebuild" — the cancelled preview
    // stayed on screen.
    myBuiltFeatureCount = job->doc.FeatureCount();
    model.Adopt(std::move(job->model), job->start);
    myBuiltTarget = job->target;
    if (current) {
        myBuiltRevision = doc.Revision();
        myBuiltFeatureCount = doc.FeatureCount();
    }
    return true;
}

std::string Session::Title() const {
    if (assembly && !assembly->assembly.info.name.empty()) return assembly->assembly.info.name;
    if (!doc.info.name.empty()) return doc.info.name;
    if (path.empty()) return untitledName;
    const std::u8string stem = path.stem().u8string();
    return {stem.begin(), stem.end()};
}

std::string Session::ContextName() const {
    if (path.empty()) return untitledName;
    const std::u8string stem = path.stem().u8string();
    return {stem.begin(), stem.end()};
}

void Session::Execute(std::unique_ptr<doc::Command> command) {
    mon::Action("command", command->Label());
    history.Execute(doc, std::move(command));
}
void Session::Undo() {
    mon::Action("undo", UndoLabel());
    if (drawing) drawing->Undo();
    else if (assembly) assembly->Undo();
    else history.Undo(doc);
}
void Session::Redo() {
    mon::Action("redo", "");
    if (drawing) drawing->Redo();
    else if (assembly) assembly->Redo();
    else history.Redo(doc);
}

AssemblyState& Session::MakeAssembly() {
    assembly = std::make_unique<AssemblyState>();
    assembly->geometry.ShowIn(model);
    return *assembly;
}

std::string_view Session::DocumentType() const {
    return drawing ? doc::kDrawingType : assembly ? doc::kAssemblyType : doc::kPartType;
}

DrawingState& Session::MakeDrawing() {
    drawing = std::make_unique<DrawingState>();
    return *drawing;
}

std::uint64_t Session::ContentRevision() const {
    if (drawing) return drawing->Revision();
    if (!assembly) return doc.Revision();
    // Its parts edited in it count too (they are saved with it).
    std::uint64_t parts = assembly->parts.size();
    for (const AssemblyState::PartEdit& e : assembly->parts)
        if (e.session) parts += e.session->doc.Revision();
    return assembly->assembly.Revision() + assembly->assembly.LookRevision() + parts;
}

Status Session::WriteFile(const std::filesystem::path& target, std::string_view generator,
                          std::span<const std::uint8_t> preview) const {
    if (drawing) {
        // Its models are relative to it: written elsewhere, a copy points at the same files.
        drawing::Drawing copy = drawing->drawing;
        DrawingState::RebasePaths(copy, drawing->savedAt, target);
        return drawing::SaveDrawing(copy, target, generator, kernel::GeometryKernelVersion(), preview);
    }
    // The kernel goes into the manifest next to the generator (document/ does not know OCCT).
    if (!assembly) return doc::SaveBzc(doc, target, generator, kernel::GeometryKernelVersion(), preview);
    if (path == target) return assembly::SaveAssembly(assembly->assembly, target, generator, kernel::GeometryKernelVersion(), preview);
    Expected<assembly::Assembly> copy = assembly::AssemblyFromJson(assembly::AssemblyToJson(assembly->assembly));
    if (!copy) return copy.GetError();
    copy->look.pictures = assembly->assembly.look.pictures;   // not in the JSON
    assembly::RebasePaths(*copy, path, target);
    return assembly::SaveAssembly(*copy, target, generator, kernel::GeometryKernelVersion(), preview);
}

bool Session::IsModified() const {
    if (drawing) return drawing->IsModified();
    if (!assembly) return history.IsModified();
    return assembly->IsModified() || assembly->PartsModified();
}

void Session::MarkSaved() {
    recoveredSinceSave = false;
    if (drawing) {
        // Saved to `path`: from now on its models are relative to it.
        const auto target = DrawingState::AbsoluteFilePath(path);
        DrawingState::RebasePaths(drawing->drawing, drawing->savedAt, target);
        drawing->savedAt = target;
        drawing->MarkSaved();
    } else if (assembly) assembly->MarkSaved();
    else history.MarkSaved();
}

void Session::CommitInPlaceEdit(std::unique_ptr<doc::Feature> before, std::string label) {
    mon::Action("edit", label);
    // Put the old version back and take the edited one, then run the edit
    // as a normal command so undo/redo and the saved-state marker work.
    std::unique_ptr<doc::Feature> edited = doc.Replace(std::move(before));
    if (!edited) return;
    history.Execute(doc, doc::ReplaceFeature(std::move(edited), std::move(label)));
}

bool Session::RebuildIfNeeded() { return Rebuild(40.0); }

bool Session::RebuildNow() { return Rebuild(-1.0); }

bool Session::RebuildWaiting(const std::function<bool()>& alive) {
    if (myBackground && myBackground->decisionPending) return false;
    using Clock = std::chrono::steady_clock;
    if (assembly || !alive) {
        RebuildNow();
        return true;
    }
    // A rebuild started for an older state of the document (a value dragged
    // by hand a moment ago) is waited for and taken, then the rest gets a
    // rebuild of its own: twice is enough, the third time is RebuildNow.
    for (int round = 0; round < 2; ++round) {
        if (!myBackground) {
            if (!myBackgroundAllowed || model.EstimateRebuildMs(doc, myRebuildTarget.last) <= kBackgroundAfterMs) break;
            StartBackground();
            myRebuilding = true;
        }
        // A re-entrant frame can display progress, but cannot take the job
        // while it is still collecting the decision to accept or cancel it.
        const Clock::time_point began = Clock::now();
        while (!myBackground->finished) {
            mon::Beat();
            if (std::chrono::duration<double>(Clock::now() - began).count() < 0.1) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            const Clock::time_point frame = Clock::now();
            if (!myBackground->DrawWaitFrame(alive)) {
                log::Info("Rebuild: cancelled by the user while a command waited for it");
                auto cancelled = std::move(myBackground);
                cancelled->cancel = true;
                cancelled->thread.join();
                myRebuilding = false;
                return false;
            }
            // A frame that was not drawn (the window is hidden) must not spin.
            if (std::chrono::duration<double>(Clock::now() - frame).count() < 0.004)
                std::this_thread::sleep_for(std::chrono::milliseconds(8));
        }
        if (!AdoptBackground()) break;   // retry on the window thread
    }
    RebuildNow();
    return true;
}

bool Session::Rebuild(double budgetMs) {
    if (myBackground && myBackground->decisionPending) return false;
    if (assembly) {
        // Parts are rebuilt as they load; what is left is cheap (placing).
        prof::Scope scope("assembly");
        const bool changed = assembly->Update(path, ContextName());
        myRebuilding = false;
        return changed;
    }
    bool adopted = false;
    bool retryOnWindowThread = false;
    if (myBackground) {
        if (budgetMs >= 0 && !myBackground->finished) return false;   // still at it; the window goes on
        adopted = AdoptBackground();
        retryOnWindowThread = !adopted;
    }
    const RebuildTarget target = myRebuildTarget;
    const bool targetChanged = target != myBuiltTarget;
    // A previous slice can have seen this revision without reaching the requested stop.
    const std::size_t dirtyFrom = doc.DirtyFrom();
    const bool workBeforeStop = dirtyFrom < doc.FeatureCount() && dirtyFrom <= target.last;
    if (!targetChanged && doc.Revision() == myBuiltRevision && !workBeforeStop) return adopted;
    if (targetChanged && doc.Revision() == myBuiltRevision && !myRebuilding &&
        model.TryShowCached(doc, target.last, target.shown)) {
        myBuiltTarget = target;
        return true;
    }
    // A change that needs no rebuild (the look of the part). Not when the
    // last operation went away (undo, delete): nothing after it is dirty,
    // yet the part shown still has it.
    if (!targetChanged && dirtyFrom >= doc.FeatureCount() && model.Revision() > 0 &&
        doc.FeatureCount() == myBuiltFeatureCount) {
        myBuiltRevision = doc.Revision();
        return adopted;
    }
    // While a handle or a value is being dragged, a part that takes long to
    // rebuild is rebuilt at most every so often, and once more on release:
    // the drag stays smooth instead of waiting for every step.
    const double now = ImGui::GetTime();
    if (!retryOnWindowThread && budgetMs >= 0 && !myRebuilding && ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
        myLastRebuildSeconds > 0.04 && now - myLastRebuildAt < std::max(0.25, 3 * myLastRebuildSeconds))
        return false;
    // Long work (a heavy boolean, a part just opened) goes to another
    // thread: one operation alone can take seconds and cannot be sliced.
    if (budgetMs >= 0 && myBackgroundAllowed && !retryOnWindowThread &&
        model.EstimateRebuildMs(doc, target.last) > kBackgroundAfterMs) {
        StartBackground();
        myRebuilding = true;
        return adopted;
    }
    const auto start = std::chrono::steady_clock::now();
    if (!myRebuilding) {
        myRebuildBeganAt = ImGui::GetTime();
        myRebuildWorkMs = 0;
    }
    // A slice at a time: the window keeps answering while a large part
    // rebuilds; the part shown changes when the rebuild is done.
    const bool done = model.RebuildSlice(doc, target.last, target.shown, budgetMs);
    if (done) myBuiltTarget = target;
    myLastRebuildSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    myLastRebuildAt = ImGui::GetTime();
    myBuiltRevision = doc.Revision();
    myBuiltFeatureCount = doc.FeatureCount();
    myRebuilding = !done;
    myRebuildWorkMs += myLastRebuildSeconds * 1000.0;
    if (done && mon::Enabled())
        mon::Timed("rebuild", std::format("в окне{}, от начала до конца {:.0f} мс", budgetMs < 0 ? " сразу" : " кусками",
                                          (myLastRebuildAt - myRebuildBeganAt) * 1000.0),
                   myRebuildWorkMs);
    return done;
}

} // namespace bz::app
