// «Обнаружено изменение, затрагивающее другие детали» in the real
// AssemblyState: when a change of a source sketch is found, that the part
// waits for a choice instead of following quietly, and what each choice does.
#include "../Fixtures.h"
#include "app/AssemblyState.h"
#include "app/Session.h"
#include "app/sketch/SketchRepair.h"
#include "document/BzcFile.h"
#include "document/EdgeFeature.h"
#include "document/Recompute.h"
#include "kernel/ContextProjection.h"
#include "render/ViewportBodies.h"

#include <doctest.h>
#include <imgui.h>

#include <cmath>
#include <filesystem>

using namespace bz;
using namespace bz::assembly;
using doctest::Approx;
using kernel::ChangeChoice;

namespace {

struct ImGuiContextForTests {
    ImGuiContextForTests() { ImGui::CreateContext(); }
    ~ImGuiContextForTests() { ImGui::DestroyContext(); }
};

/// «Основание» (a 40 x 40 x 10 plate) and «Короб» on its top, whose sketch
/// projects the plate's four top edges; both edited in this assembly.
struct Scene {
    ImGuiContextForTests  imgui;
    std::filesystem::path dir = std::filesystem::temp_directory_path() / "bz_change_queue";
    std::filesystem::path file = dir / "Узел.bza";
    const std::string     context = "Узел";
    app::Session          asmDoc;   // holds `st`: its undo is what the restore notice calls
    app::AssemblyState&   st;
    ObjectId              plate, box, right;

    app::Session& Add(const std::string& name, doc::Document doc, const Placement& at, ObjectId& id) {
        auto session = std::make_unique<app::Session>();
        session->path = dir / (name + ".bzc");
        session->doc = std::move(doc);
        Component& c = st.assembly.AddComponent(name + ".bzc", name, at);
        c.grounded = true;
        id = c.id;
        st.parts.push_back({session->path, std::move(session), true});
        app::Session& s = *st.parts.back().session;
        s.RebuildNow();
        st.geometry.UsePartInMemory(s.path, &s.doc, &s.model);
        return s;
    }

    Scene() : st(asmDoc.MakeAssembly()) {
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        doc::Document p;
        auto& sk = test::AddSketch(p);
        test::AddRect(p, sk, {0, 0}, {40, 40});
        test::AddExtrude(p, sk.id, "10");
        Add("Основание", std::move(p), {}, plate);
        doc::Document b;
        test::AddSketch(b);
        Add("Короб", std::move(b), {Rotation{}, {0, 0, 10}}, box);
        Frames();
        for (Vec3 at : {Vec3{20, 0, 10}, Vec3{40, 20, 10}, Vec3{20, 40, 10}, Vec3{0, 20, 10}}) {
            const ObjectId curve = Project(at);
            if (at.x == 40) right = curve;
        }
        Box().doc.MarkChanged(0);
        Frames();
        REQUIRE(st.changes.empty());
    }
    ~Scene() { std::filesystem::remove_all(dir); }

    app::Session& Plate() { return *st.EditOf(dir / "Основание.bzc")->session; }
    app::Session& Box() { return *st.EditOf(dir / "Короб.bzc")->session; }
    static doc::SketchFeature& SketchOf(app::Session& s) { return *dynamic_cast<doc::SketchFeature*>(s.doc.Features()[0].get()); }

    void Frames() {
        for (int i = 0; i < 40; ++i) {
            bool changed = false;
            for (app::AssemblyState::PartEdit& e : st.parts)
                if (e.session) changed = e.session->RebuildNow() || changed;
            changed = st.Update(file, context) || changed;
            if (!changed && i > 2) break;
        }
    }

    ObjectId Project(Vec3 world) {
        auto& sk = SketchOf(Box());
        const std::optional<doc::EdgeReference> edge = st.geometry.EdgeNear(st.assembly, plate, world, 1.0);
        REQUIRE(edge);
        doc::ContextProjection link{context, plate, *edge, {}, true, {}};
        const Expected<kernel::ProjectedCurve> pc = st.geometry.ProjectSourceEdge(st.assembly, box, link, sk.placement.frame);
        REQUIRE(pc);
        IdGenerator& ids = Box().doc.Ids();
        const ObjectId a = sk.sketch.AddPoint(ids, pc->start), b = sk.sketch.AddPoint(ids, pc->end);
        sk.sketch.FindPoint(a)->projected = sk.sketch.FindPoint(b)->projected = true;
        link.curve = sk.sketch.AddLine(ids, a, b);
        sk.sketch.FindLine(link.curve)->projected = true;
        sk.contextProjections.push_back(link);
        return link.curve;
    }

    /// The highest y of the box's right line (40 before the tab, 15 after following it).
    double RightTop() {
        const sketch::Sketch& s = SketchOf(Box()).sketch;
        const sketch::Line* l = s.FindLine(right);
        REQUIRE(l);
        return std::max(s.PositionOf(l->start).y, s.PositionOf(l->end).y);
    }

    /// A 10 x 10 tab on the plate's right side, drawn in its sketch (as an edit in place does).
    void AddTab() {
        sketch::Sketch& s = SketchOf(Plate()).sketch;
        IdGenerator& ids = Plate().doc.Ids();
        ObjectId top;
        for (const sketch::Point& p : s.points)
            if (std::abs(p.pos.x - 40) < 1e-9 && std::abs(p.pos.y - 40) < 1e-9) top = p.id;
        REQUIRE(top);
        const ObjectId cut = s.AddPoint(ids, {40, 15});
        for (sketch::Line& l : s.lines) {
            const bool vertical = std::abs(s.PositionOf(l.start).x - 40) < 1e-9 && std::abs(s.PositionOf(l.end).x - 40) < 1e-9;
            if (!vertical) continue;
            if (l.start == top) l.start = cut;
            else if (l.end == top) l.end = cut;
        }
        const ObjectId a1 = s.AddPoint(ids, {50, 15}), a2 = s.AddPoint(ids, {50, 25}), a3 = s.AddPoint(ids, {40, 25});
        s.AddLine(ids, cut, a1);
        s.AddLine(ids, a1, a2);
        s.AddLine(ids, a2, a3);
        s.AddLine(ids, a3, top);
        Plate().doc.MarkChanged(0);
    }
};

} // namespace

TEST_CASE("изменение эскиза источника: деталь ждёт решения, а не следует молча; скругление — молча") {
    Scene s;
    SUBCASE("скругление ребра основания: окна нет") {
        const std::optional<doc::EdgeReference> edge = s.st.geometry.EdgeNear(s.st.assembly, s.plate, {40, 20, 10}, 1.0);
        REQUIRE(edge);
        auto f = std::make_unique<doc::FilletFeature>();
        f->radius.expression = "3";
        f->id = s.Plate().doc.Ids().Next();
        f->name = "Скругление1";
        f->edges = {*edge};
        s.Plate().doc.Insert(std::move(f), s.Plate().doc.FeatureCount());
        s.Plate().doc.MarkChanged(1);
        s.Frames();
        CHECK(s.st.changes.empty());
        CHECK(s.RightTop() == Approx(40));
    }
    SUBCASE("выступ, пока основание правится на месте: решение ждёт конца правки") {
        s.st.inPlace = s.plate;
        s.AddTab();
        s.Frames();
        CHECK(s.st.changes.empty());
        CHECK(s.RightTop() == Approx(40));   // and the box does not follow meanwhile
        s.st.inPlace = {};
        s.Frames();
        REQUIRE(s.st.changes.size() == 1);
        const app::AssemblyState::SourceChange& ch = s.st.changes[0];
        CHECK(ch.component == s.box);
        CHECK(ch.part == "Короб");
        CHECK(ch.source == "Основание");
        CHECK(ch.sourceSketch == Scene::SketchOf(s.Plate()).name);
        REQUIRE(ch.sketches.size() == 1);
        CHECK(ch.sketches[0].curves == std::vector<ObjectId>{s.right});
        s.Frames();
        CHECK(s.st.changes.size() == 1);   // found once
        CHECK(s.RightTop() == Approx(40));
    }
}

TEST_CASE("решения окна: адаптировать, игнорировать, повторить контур, вручную; одна отмена") {
    Scene s;
    s.AddTab();
    s.Frames();
    REQUIRE(s.st.changes.size() == 1);
    const std::size_t undo = s.st.CanUndo() ? 1 : 0;
    (void)undo;

    SUBCASE("превью ничего не меняет") {
        const Expected<doc::Document> after = s.st.TryChange(0, ChangeChoice::Adapt, 0.2, s.context);
        REQUIRE(after);
        CHECK(s.RightTop() == Approx(40));
        CHECK(s.st.changes.size() == 1);
    }
    SUBCASE("автоадаптация, затем отмена") {
        CHECK(s.st.ResolveChange(0, ChangeChoice::Adapt, 0, true, s.file, s.context).empty());
        CHECK(s.st.changes.empty());
        CHECK(s.RightTop() == Approx(15));
        CHECK(s.st.UndoLabel().find("Автоматическое адаптирование") != std::string::npos);
        s.Frames();
        CHECK(s.st.changes.empty());
        REQUIRE(s.st.Undo());
        CHECK(s.RightTop() == Approx(40));
    }
    SUBCASE("игнорировать: остаётся как есть и больше не спрашивает") {
        CHECK(s.st.ResolveChange(0, ChangeChoice::Ignore, 0, true, s.file, s.context).empty());
        s.Frames();
        CHECK(s.st.changes.empty());
        CHECK(s.RightTop() == Approx(40));
        CHECK_FALSE(Scene::SketchOf(s.Box()).contextProjections[1].adaptive);
    }
    SUBCASE("мимикрирование с зазором") {
        CHECK(s.st.ResolveChange(0, ChangeChoice::Mimic, 0.2, true, s.file, s.context).empty());
        s.Frames();
        CHECK(s.st.changes.empty());
        CHECK(Scene::SketchOf(s.Box()).contextProjections.size() == 8);
        CHECK(s.Box().model.Bodies().empty());   // a sketch alone: nothing to build, nothing broken
    }
    SUBCASE("вручную: очередь эскизов") {
        CHECK(s.st.ResolveChange(0, ChangeChoice::Manual, 0, false, s.file, s.context).empty());
        CHECK(s.st.manual.component == s.box);
        CHECK(s.st.manual.sketches == std::vector<ObjectId>{Scene::SketchOf(s.Box()).id});
        CHECK_FALSE(s.st.manual.rollback);
    }
}

TEST_CASE("«Вернуть как было»: эскиз восстановлен одним шагом, отмена возвращает, повторной адаптации нет") {
    Scene s;
    s.AddTab();
    s.Frames();
    REQUIRE(s.st.changes.size() == 1);
    CHECK(s.st.UndoLabel().find("вернуть как было") == std::string::npos);

    SUBCASE("восстановление снимает изменение с шага, эскиз на месте, проекции отвязаны") {
        CHECK(s.st.RestoreChange(0, s.file, s.context).empty());
        CHECK(s.st.changes.empty());
        doc::SketchFeature& sk = Scene::SketchOf(s.Box());
        CHECK(sk.contextProjections.empty());
        CHECK(sk.projections.empty());
        CHECK_FALSE(sk.HasBrokenProjections());
        CHECK(s.RightTop() == Approx(40));
        CHECK(s.st.UndoLabel().find("вернуть как было") != std::string::npos);
        // За этим источником повторно не адаптируется: следить больше нечему.
        s.Frames();
        CHECK(s.st.changes.empty());
        CHECK(kernel::AdaptContextProjections(s.st.geometry, s.st.assembly, s.box, s.Box().doc, s.context).moved == 0);
    }
    SUBCASE("отмена возвращает прежнее состояние") {
        CHECK(s.st.RestoreChange(0, s.file, s.context).empty());
        REQUIRE(s.st.Undo());
        CHECK(Scene::SketchOf(s.Box()).contextProjections.size() == 4);
        CHECK(s.RightTop() == Approx(40));
    }
    SUBCASE("нечего восстанавливать: деталь без проекций — честная ошибка, изменение остаётся") {
        // У короба убираем все проекции: восстанавливать нечего.
        Scene::SketchOf(s.Box()).contextProjections.clear();
        CHECK_FALSE(s.st.RestoreChange(0, s.file, s.context).empty());
        CHECK(s.st.changes.size() == 1);
    }
    SUBCASE("панель «Эскиз восстановлен»: отмена через неё откатывает и не падает") {
        CHECK(s.st.RestoreChange(0, s.file, s.context).empty());
        app::RestoreNotice n;
        n.active = true;
        n.scope = &s.asmDoc;
        n.sketch = Scene::SketchOf(s.Box()).name;
        n.undoLabel = s.st.UndoLabel();
        REQUIRE(n.CanUndo());
        CHECK_NOTHROW(n.Undo());
        CHECK_FALSE(n.active);
        CHECK(Scene::SketchOf(s.Box()).contextProjections.size() == 4);
        CHECK_NOTHROW(n.Undo());   // второй клик по уже пустой панели: ничего, без падения
        // Честное выключение «Отменить»: шаг восстановления не стоит последним в документе.
        app::RestoreNotice wrong;
        wrong.active = true;
        wrong.scope = &s.Box();
        wrong.undoLabel = "Восстановление эскиза";
        CHECK_FALSE(wrong.CanUndo());
        CHECK_NOTHROW(wrong.Undo());
    }
}

TEST_SUITE_BEGIN("fast");

TEST_CASE("editing a sketch shows only preceding bodies without rolling back the part") {
    ImGuiContextForTests imgui;
    app::Session s;
    auto& a = test::AddSketch(s.doc);
    test::AddRect(s.doc, a, {-60, -40}, {60, 40});
    test::AddExtrude(s.doc, a.id, "30");
    auto& b = test::AddSketch(s.doc);
    test::AddRect(s.doc, b, {-5, -5}, {5, 5});
    const ObjectId pocket = test::AddExtrude(s.doc, b.id, "30", doc::BooleanOp::Cut).id;

    doc::EdgeReference edge;
    edge.curve = doc::CurveKind::Line;
    edge.direction = {1, 0, 0};
    edge.middle = {0, -40, 30};
    edge.faces = {{{doc::SurfaceKind::Plane, {0, -1, 0}}, {doc::SurfaceKind::Plane, {0, 0, 1}}}};
    auto fillet = std::make_unique<doc::FilletFeature>();
    fillet->id = s.doc.Ids().Next();
    const ObjectId first = a.id, second = b.id;
    fillet->name = "Fillet";
    fillet->edges = {edge};
    fillet->radius.expression = "5";
    s.Execute(doc::AddFeature(std::move(fillet), s.doc.FeatureCount()));
    s.RebuildNow();
    const double cut = (120 * 80 - 10 * 10) * 30;
    const double finished = cut - (1 - kPi / 4) * 25 * 120;
    REQUIRE(s.model.Volume() == Approx(finished).epsilon(1e-6));

    const auto checkView = [&](app::Session& part) {
        const auto mark = part.history.GetMark();
        const auto recipe = doc::DocumentToJson(part.doc);
        const auto revision = part.model.Revision();
        const Frame middle{{0, 0, 15}, {1, 0, 0}, {0, 0, 1}};
        // Probe the same cache step that the session supplies to ShowBodiesBefore.
        const auto section = [&] {
            return part.model.ProjectSection(middle, part.ViewBefore().value_or(part.doc.FeatureCount()));
        };
        REQUIRE(section().size() == 8);   // outer rectangle and through cut
        const auto view = [&] { return render::ViewportBodies{part.ViewBefore()}; };
        CHECK(view().CanPreview());
        CHECK(&view().Source(part.model) == &part.model.GetImpl().bodies);
        CHECK(render::ViewportBodies{99u}.Source(part.model).empty());
        CHECK(part.ViewBefore(pocket) == 3u);   // operation ghost without result preview
        part.mode = app::EditMode::Sketch;
        part.activeSketch = first;
        CHECK(part.ViewBefore() == 0u);
        CHECK(section().empty());
        CHECK(view().Source(part.model).empty());
        CHECK_FALSE(view().CanPreview());
        part.activeSketch = second;
        CHECK(part.ViewBefore() == 2u);
        CHECK(section().size() == 4);
        REQUIRE(view().Source(part.model).size() == 1);
        CHECK(&view().Source(part.model) == &part.model.GetImpl().bodiesAfter.at(1));
        CHECK_FALSE(view().CanPreview());
        CHECK_FALSE(view().IncludesDecoration(part.model, pocket));
        CHECK(part.model.ProjectEdge(edge, middle, part.ViewBefore().value_or(0)).HasValue());
        part.mode = app::EditMode::Model;
        part.activeSketch = {};
        CHECK_FALSE(part.ViewBefore().has_value());
        CHECK(view().CanPreview());
        CHECK(&view().Source(part.model) == &part.model.GetImpl().bodies);
        CHECK(section().size() == 8);
        CHECK(part.model.Revision() == revision);
        CHECK(part.history.GetMark() == mark);
        CHECK(doc::DocumentToJson(part.doc) == recipe);
    };
    checkView(s);
    s.Undo();
    s.RebuildNow();
    CHECK(s.model.Volume() == Approx(cut));
    s.Redo();
    s.RebuildNow();
    REQUIRE(s.model.Volume() == Approx(finished).epsilon(1e-6));

    const auto path = std::filesystem::temp_directory_path() / ("bz-sketch-" + s.autosaveKey + ".bzc");
    const std::vector<std::uint8_t> picture{137, 80, 78, 71};
    REQUIRE(s.WriteFile(path, "tests", picture));
    s.mode = app::EditMode::Sketch;
    s.activeSketch = second;
    REQUIRE(s.WriteFile(path, "tests"));   // no replacement from the intermediate view
    const auto kept = doc::ReadBzcPreview(path);
    REQUIRE(kept);
    CHECK(*kept == picture);
    auto loaded = doc::LoadBzc(path);
    std::filesystem::remove(path);
    REQUIRE(loaded);
    app::Session reopened;
    reopened.doc = std::move(*loaded);
    reopened.RebuildNow();
    REQUIRE(reopened.model.Volume() == Approx(finished).epsilon(1e-6));
    checkView(reopened);
}

TEST_SUITE_END();
