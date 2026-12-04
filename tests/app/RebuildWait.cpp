#include "app/AppContext.h"
#include "app/AssemblyState.h"
#include "app/features/OperationEditors.h"
#include "app/sketch/SketchEditor.h"
#include "app/scripting/Scripting.h"
#include "document/Commands.h"
#include "document/ExtrudeFeature.h"
#include "document/Origin.h"
#include "document/SketchFeature.h"
#include "document/ThreadFeature.h"
#include "kernel/occt/ModelImpl.h"

#include <cmath>
#include <filesystem>
#include <future>
#include <iostream>
#include <latch>
#include <stdexcept>

using namespace bz;
using namespace bz::app;
namespace fs = std::filesystem;

namespace {
std::latch atMesh{1};
std::latch releaseMesh{1};
std::promise<void> threadExited;
int published = 0;
bool failWorker = false;
} // namespace

// Linux integration fixture. Wrap the actual worker's meshing call only;
// after it returns, Session sets its normal finished flag. The callback
// waits for thread exit, so the order never depends on model timing.
extern "C" void __real__ZN2bz6render8Viewport13PrepareMeshesERKNS_6kernel5ModelEi(const kernel::Model&, int);
extern "C" void __wrap__ZN2bz6render8Viewport13PrepareMeshesERKNS_6kernel5ModelEi(const kernel::Model& model, int quality) {
    __real__ZN2bz6render8Viewport13PrepareMeshesERKNS_6kernel5ModelEi(model, quality);
    threadExited.set_value_at_thread_exit();
    atMesh.count_down();
    releaseMesh.wait();
    if (failWorker) throw std::runtime_error("controlled mesh worker failure");
}

extern "C" void __real__ZN2bz6kernel5Model5AdoptEOS1_m(kernel::Model*, kernel::Model&&, std::size_t);
extern "C" void __wrap__ZN2bz6kernel5Model5AdoptEOS1_m(kernel::Model* model, kernel::Model&& fork, std::size_t from) {
    ++published;
    __real__ZN2bz6kernel5Model5AdoptEOS1_m(model, std::move(fork), from);
}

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

doc::SketchFeature& Rectangle(doc::Document& doc, double x = 0.0) {
    auto sketch = std::make_unique<doc::SketchFeature>();
    sketch->id = doc.Ids().Next();
    sketch->placement = {doc::origin::kPlaneXY, *doc::origin::PlaneFrame(doc::origin::kPlaneXY), false, {}};
    ObjectId points[4];
    const Vec2 corners[4] = {{x, 0}, {x + 10, 0}, {x + 10, 10}, {x, 10}};
    for (int i = 0; i < 4; ++i) points[i] = sketch->sketch.AddPoint(doc.Ids(), corners[i]);
    for (int i = 0; i < 4; ++i) sketch->sketch.AddLine(doc.Ids(), points[i], points[(i + 1) % 4]);
    auto& result = *sketch;
    doc.Insert(std::move(sketch), doc.FeatureCount());
    return result;
}

void CheckFailedFrame(Session& session, ObjectId sketch, std::future<void>& workerExited) {
    auto feature = std::make_unique<doc::ExtrudeFeature>();
    feature->id = session.doc.Ids().Next();
    const ObjectId built = feature->id;
    feature->sketch = sketch;
    feature->distance.expression = "9";
    session.Execute(doc::AddFeature(std::move(feature), session.doc.EndMarker()));

    Require(!session.RebuildIfNeeded() && session.RebuildingInBackground(), "frame must start worker without publishing");
    atMesh.wait();
    releaseMesh.count_down();
    workerExited.wait();
    Require(session.model.Volume() == 0.0, "failed worker changed the visible model before the next frame");

    Require(session.RebuildIfNeeded(), "failed worker did not fall back within the frame");
    Require(published == 0, "frame published a failed worker result");
    Require(!session.RebuildingInBackground(), "frame retried the same failing background route immediately");
    const auto* rebuilt = session.doc.Find(built);
    Require(rebuilt && rebuilt->status.state == doc::FeatureState::Ok, "synchronous rebuild did not finish the feature");
    Require(std::abs(session.model.Volume() - 900.0) < 1e-6, "wrong fallback geometry");
    std::cout << "frame failure: published=" << published << " fallbackVolume=" << session.model.Volume() << '\n';
}

void CheckChangedPreviewLimit(Session& session, ObjectId sketch, std::future<void>& workerExited, bool modeOnly) {
    auto feature = std::make_unique<doc::ExtrudeFeature>();
    feature->id = session.doc.Ids().Next();
    feature->sketch = sketch;
    feature->distance.expression = "9";
    session.Execute(doc::AddFeature(std::move(feature), session.doc.EndMarker()));
    if (modeOnly) {
        Rectangle(session.doc); // keep another feature beyond the chosen preview stop
        session.LimitRebuild(1, true);
    }

    Require(!session.RebuildIfNeeded() && session.RebuildingInBackground(), "frame must start worker without publishing");
    atMesh.wait();
    releaseMesh.count_down();
    workerExited.wait();
    // Change exactly one member of the request without changing the document.
    session.LimitRebuild(modeOnly ? 1 : 0, false);
    session.RebuildIfNeeded();
    std::cout << "changed preview: published=" << published << " volume=" << session.model.Volume() << '\n';
    Require(published == 0 && session.model.Volume() == 0.0, "frame published geometry outside the requested preview");
    Require(!session.RebuildingInBackground(), "preview wait left an unrelated background job");

    session.LimitRebuild(std::nullopt, false);
    session.RebuildNow();
    Require(std::abs(session.model.Volume() - 900.0) < 1e-6, "full rebuild did not follow after leaving preview");
}

void CheckCachedPreview(Session& session, ObjectId sketch, bool modeOnly) {
    auto* profile = session.doc.FindAs<doc::SketchFeature>(sketch);
    Require(profile, "sketch missing from history");
    // Its remembered attachment face no longer exists, but its XY profile is valid.
    profile->placement.onFace = true;
    profile->placement.face.normal = {0, 0, 1};
    session.doc.MarkChanged(0);
    Rectangle(session.doc); // keep a valid feature between the preview stop and the edited extrusion
    auto feature = std::make_unique<doc::ExtrudeFeature>();
    feature->id = session.doc.Ids().Next();
    const ObjectId extrusion = feature->id;
    feature->sketch = sketch;
    feature->distance.expression = "9";
    session.Execute(doc::AddFeature(std::move(feature), session.doc.EndMarker()));
    session.AllowBackground(false);
    Require(session.RebuildNow() && std::abs(session.model.Volume() - 900.0) < 1e-6,
            "test did not start with the whole model visible");
    Require(profile->status.state == doc::FeatureState::Warning, "missing attachment did not raise a warning");
    const auto warning = profile->status.message;
    const auto revision = session.doc.Revision();
    const auto count = session.doc.FeatureCount();
    if (modeOnly) {
        session.LimitRebuild(0, false);
        session.RebuildIfNeeded();
        Require(std::abs(session.model.Volume() - 900.0) < 1e-6,
                "sketch editing should keep the last shown geometry");
    }

    session.LimitRebuild(0, true);
    const bool shown = session.RebuildIfNeeded();
    std::cout << "cached preview: shown=" << shown << " volume=" << session.model.Volume()
              << " dirtyFrom=" << session.doc.DirtyFrom() << '\n';
    Require(shown && session.model.Volume() == 0.0 && session.model.Bodies().empty(),
            "a cached sketch preview still shows the following extrusion");
    Require(session.doc.Revision() == revision && session.doc.DirtyFrom() == count,
            "showing a cached prefix changed or invalidated the document");
    Require(profile->status.state == doc::FeatureState::Warning && profile->status.message == warning,
            "cached preview lost the warning about the missing attachment");
    Require(!session.RebuildIfNeeded(), "an unchanged preview was published twice");

    session.LimitRebuild(std::nullopt, false);
    Require(session.RebuildIfNeeded() && std::abs(session.model.Volume() - 900.0) < 1e-6,
            "leaving the preview did not restore the full solid");
    Require(session.doc.Revision() == revision && session.doc.DirtyFrom() == count,
            "restoring cached geometry changed the document");
    Require(profile->status.state == doc::FeatureState::Warning && profile->status.message == warning,
            "leaving preview lost the warning about the missing attachment");

    // An actual edit beyond the preview stop still needs a rebuild on exit.
    auto* edited = dynamic_cast<doc::ExtrudeFeature*>(session.doc.Find(extrusion));
    Require(edited, "extrusion missing from history");
    edited->distance.expression = "6";
    const auto editedIndex = count - 1;
    session.doc.MarkChanged(editedIndex);
    session.LimitRebuild(0, true);
    Require(session.RebuildIfNeeded() && session.model.Volume() == 0.0 && session.doc.DirtyFrom() <= editedIndex,
            "the preview lost the pending edit beyond its limit");
    session.LimitRebuild(std::nullopt, false);
    Require(session.RebuildIfNeeded() && std::abs(session.model.Volume() - 600.0) < 1e-6,
            "leaving preview did not apply the pending edit");
}

constexpr double kShaftVolume = kPi * 16 * 20;

ObjectId AddCosmeticThread(Session& session) {
    auto sketch = std::make_unique<doc::SketchFeature>();
    const ObjectId sketchId = sketch->id = session.doc.Ids().Next();
    sketch->placement = {doc::origin::kPlaneXY, *doc::origin::PlaneFrame(doc::origin::kPlaneXY), false, {}};
    sketch->sketch.AddCircle(session.doc.Ids(), sketch->sketch.AddPoint(session.doc.Ids(), {0, 0}), 4);
    session.doc.Insert(std::move(sketch), 0);

    auto shaft = std::make_unique<doc::ExtrudeFeature>();
    shaft->id = session.doc.Ids().Next();
    shaft->sketch = sketchId;
    shaft->distance.expression = "20";
    session.doc.Insert(std::move(shaft), 1);

    auto thread = std::make_unique<doc::ThreadFeature>();
    const ObjectId threadId = thread->id = session.doc.Ids().Next();
    thread->face = doc::CylinderTouch{{0, 0, 0}, {0, 0, 1}, 4, {1, 0, 0}};
    thread->pitch.expression = "1.25";
    thread->size = 8;
    thread->cosmetic = true;
    session.doc.Insert(std::move(thread), 2);
    return threadId;
}

ObjectId BuildCosmeticThread(Session& session) {
    const ObjectId threadId = AddCosmeticThread(session);

    Require(session.RebuildNow() && session.doc.Find(threadId)->status.state == doc::FeatureState::Ok,
            "control: the cosmetic thread must build");
    Require(std::abs(session.model.Volume() - kShaftVolume) < 1e-6, "control: wrong shaft geometry");
    Require(session.model.GetImpl().DecorationsForDisplay().size() == 1, "control: the thread must be shown");
    return threadId;
}

void CheckCachedCosmeticPreview(Session& session) {
    const ObjectId threadId = BuildCosmeticThread(session);
    session.AllowBackground(false);
    const auto revision = session.doc.Revision();
    const auto shownCount = [&] {
        Require(std::abs(session.model.Volume() - kShaftVolume) < 1e-6, "the preview changed shaft volume");
        Require(session.doc.Revision() == revision && session.doc.EndMarker() == 3, "the preview changed document history");
        Require(session.model.GetImpl().decorations.contains(threadId), "view switch invalidated the calculated decoration");
        return session.model.GetImpl().DecorationsForDisplay().size();
    };
    const auto full = shownCount();
    session.LimitRebuild(1, false);
    session.RebuildIfNeeded();
    const auto keepFull = shownCount();
    session.LimitRebuild(1, true);
    session.RebuildIfNeeded();
    const auto preview = shownCount();
    session.LimitRebuild(1, false);
    session.RebuildIfNeeded();
    const auto keepPreview = shownCount();
    session.LimitRebuild(std::nullopt, false);
    session.RebuildIfNeeded();
    const auto restored = shownCount();

    std::cout << "cosmetic thread at renderer input: " << full << ' ' << keepFull << ' '
              << preview << ' ' << keepPreview << ' ' << restored << "; volume=" << session.model.Volume() << '\n';
    Require(full == 1 && keepFull == 1 && preview == 0 && keepPreview == 0 && restored == 1,
            "the renderer must see only the decorations of the shown history");
}

void CheckComputedCosmeticPreview(Session& session) {
    const ObjectId threadId = BuildCosmeticThread(session);
    const auto shown = session.model.GetImpl().DecorationsForDisplay().at(threadId);
    session.AllowBackground(false);
    Rectangle(session.doc, 30.0);
    auto* thread = session.doc.FindAs<doc::ThreadFeature>(threadId);
    Require(thread != nullptr, "the computed thread disappeared from history");
    thread->pitch.expression = "0";
    session.doc.MarkChanged(2);
    session.LimitRebuild(2, false);
    Require(session.RebuildIfNeeded(), "the limited rebuild did not finish");
    const auto& inEditor = session.model.GetImpl();
    Require(thread->status.state == doc::FeatureState::Error && !inEditor.decorations.contains(threadId),
            "the failed thread still has computed decoration");
    Require(inEditor.DecorationsForDisplay().size() == 1 && inEditor.DecorationsForDisplay().at(threadId).IsEqual(shown),
            "KeepShown must retain the previous view even when its cache entry changed");

    session.LimitRebuild(std::nullopt, false);
    Require(session.RebuildNow(), "the full rebuild did not finish");
    Require(session.model.GetImpl().DecorationsForDisplay().empty(), "the failed thread survived full publication");
    Require(std::abs(session.model.Volume() - kShaftVolume) < 1e-6, "the failed operation changed shaft volume");
}

void CheckCosmeticBeforeFirstPublication(Session& session) {
    const ObjectId threadId = AddCosmeticThread(session);
    Rectangle(session.doc, 30.0);
    session.AllowBackground(false);
    session.LimitRebuild(2, false);
    Require(session.RebuildNow() && session.doc.Find(threadId)->status.state == doc::FeatureState::Ok,
            "limited first rebuild did not calculate the thread");
    const auto& unpublished = session.model.GetImpl();
    Require(unpublished.decorations.contains(threadId), "test must have a calculated decoration to hide");
    Require(unpublished.DecorationsForDisplay().empty() && session.model.Bodies().empty(),
            "a decoration appeared before the first body publication");

    session.LimitRebuild(std::nullopt, false);
    Require(session.RebuildNow() && session.model.GetImpl().DecorationsForDisplay().contains(threadId),
            "the thread was not published with the body");
}

void CheckAssemblyCosmeticDisplay(Session& part, Workspace& workspace, const fs::path& root) {
    BuildCosmeticThread(part);
    Session& session = workspace.NewAssembly();
    session.path = root / "assembly.bza";
    auto& assembly = *session.assembly;
    const auto partPath = root / "shaft.bzc";
    assembly.geometry.UsePartInMemory(partPath, &part.doc, &part.model);
    const auto component = assembly.assembly.AddComponent("shaft.bzc", "Shaft").id;

    Require(session.RebuildNow() && session.model.Bodies().size() == 1, "assembly did not show the shaft");
    const auto& shown = session.model.GetImpl().DecorationsForDisplay();
    Require(shown.size() == 1 && shown.contains(component) && !shown.at(component).IsNull(),
            "the assembly lost the placed cosmetic thread");
}

void CheckBackgroundCosmeticPreview(Session& session, std::future<void>& workerExited) {
    const ObjectId threadId = BuildCosmeticThread(session);
    const auto shown = session.model.GetImpl().DecorationsForDisplay().at(threadId);
    const ObjectId sketch = Rectangle(session.doc, 30.0).id;
    auto laterExtrusion = std::make_unique<doc::ExtrudeFeature>();
    laterExtrusion->id = session.doc.Ids().Next();
    laterExtrusion->sketch = sketch;
    laterExtrusion->distance.expression = "5";
    session.doc.Insert(std::move(laterExtrusion), 4);
    session.LimitRebuild(3, true);

    Require(session.model.FirstToRebuild(session.doc) == 3, "the thread must be earlier than the worker start");
    Require(!session.RebuildIfNeeded() && session.RebuildingInBackground(), "the dirty suffix must go to the worker");
    atMesh.wait();
    releaseMesh.count_down();
    workerExited.wait();
    Require(session.RebuildIfNeeded() && published == 1, "the worker result must be published once");
    const auto& prefix = session.model.GetImpl();
    Require(prefix.decorations.contains(threadId), "worker publication lost the unchanged decoration cache");
    Require(prefix.DecorationsForDisplay().size() == 1 && prefix.DecorationsForDisplay().at(threadId).IsEqual(shown),
            "worker publication did not include the decoration from the unchanged prefix");
    Require(std::abs(session.model.Volume() - kShaftVolume) < 1e-6, "the later extrusion was shown too early");

    session.AllowBackground(false);
    session.LimitRebuild(std::nullopt, false);
    Require(session.RebuildNow() && std::abs(session.model.Volume() - (kShaftVolume + 500.0)) < 1e-6,
            "the later extrusion did not build after leaving preview");
    Require(session.model.GetImpl().DecorationsForDisplay().size() == 1, "the thread was lost after leaving preview");
}

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    try {
        Fixture f(argv[2]);
        const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(ImGui::CreateContext(), ImGui::DestroyContext);
        Session& session = f.workspace.NewPart();
        const std::string scenario = argv[1];
        auto workerExited = threadExited.get_future();
        if (scenario == "cached-cosmetic-preview" || scenario == "computed-cosmetic-preview" ||
            scenario == "background-cosmetic-preview" || scenario == "unpublished-cosmetic-preview" ||
            scenario == "assembly-cosmetic") {
            if (scenario == "cached-cosmetic-preview") CheckCachedCosmeticPreview(session);
            if (scenario == "computed-cosmetic-preview") CheckComputedCosmeticPreview(session);
            if (scenario == "background-cosmetic-preview") CheckBackgroundCosmeticPreview(session, workerExited);
            if (scenario == "unpublished-cosmetic-preview") CheckCosmeticBeforeFirstPublication(session);
            if (scenario == "assembly-cosmetic") CheckAssemblyCosmeticDisplay(session, f.workspace, argv[2]);
            return 0;
        }
        const ObjectId sketch = Rectangle(session.doc).id;
        session.RebuildNow();
        const auto initialRevision = session.model.Revision();
        Require(session.model.Volume() == 0, "initial sketch should not create a solid");
        failWorker = scenario == "worker-failure" || scenario == "worker-failure-frame";
        const bool cancel = scenario == "cancel-frame" || scenario == "cancel-sync";
        if (scenario == "preview-limit-changed" || scenario == "preview-mode-changed") {
            CheckChangedPreviewLimit(session, sketch, workerExited, scenario == "preview-mode-changed");
            return 0;
        }
        if (scenario == "cached-preview-limit" || scenario == "cached-preview-mode") {
            CheckCachedPreview(session, sketch, scenario == "cached-preview-mode");
            return 0;
        }
        if (scenario == "worker-failure-frame") {
            CheckFailedFrame(session, sketch, workerExited);
            return 0;
        }
        int callbackCount = 0;
        bool rebuiltInCallback = false;
        double volumeInCallback = -1;
        f.app.keepAlive = [&] {
            ++callbackCount;
            atMesh.wait();
            releaseMesh.count_down();
            workerExited.wait();
            rebuiltInCallback = scenario == "cancel-sync" ? session.RebuildNow() : session.RebuildIfNeeded();
            volumeInCallback = session.model.Volume();
            return !cancel;
        };

        const auto request = nlohmann::json{{"command", "feature.extrude"},
            {"args", {{"sketch", sketch.value}, {"distance", 9.0}, {"operation", "new_body"}}}};
        const auto response = nlohmann::json::parse(scripting::Run(f.app, request.dump()));
        const double finalVolume = session.model.Volume();
        const bool ok = response.value("ok", false);
        const bool cancelled = response.value("cancelled", false);
        std::cout << "rebuild: callbacks=" << callbackCount << " reentrant=" << rebuiltInCallback
                  << " intermediate=" << volumeInCallback << " ok=" << ok << " cancelled=" << cancelled
                  << " finalVolume=" << finalVolume << " features=" << session.doc.FeatureCount()
                  << " published=" << published << '\n';

        Require(callbackCount == 1, "expected exactly one callback");
        Require(!rebuiltInCallback && volumeInCallback == 0.0, "did not preserve the last accepted geometry during callback");
        Require(!session.RebuildingInBackground(), "wait left a background job");
        Require(published == ((cancel || failWorker) ? 0 : 1), "wrong number of published worker models");
        if (cancel) {
            Require(!ok && cancelled && finalVolume == 0.0, "cancellation returned success or changed geometry");
            Require(session.doc.FeatureCount() == 1 && session.model.Revision() == initialRevision, "cancel left an edit or published revision");
        } else {
            Require(ok && !cancelled && std::abs(finalVolume - 900.0) < 1e-6, "successful command lost the accepted result");
            Require(session.doc.FeatureCount() == 2, "accepted extrusion missing from history");
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
