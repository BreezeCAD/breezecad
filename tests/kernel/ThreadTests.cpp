#include "../Fixtures.h"
#include "document/BzcFile.h"
#include "document/StandardParts.h"
#include "document/ThreadFeature.h"
#include "kernel/Model.h"
#include "kernel/ThreadMigration.h"
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRep_Builder.hxx>
#include <TopoDS_Compound.hxx>
#include <gp_Ax2.hxx>
#include "kernel/occt/ModelImpl.h"

#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>

#include <doctest.h>
#include <nlohmann/json.hpp>

#include <cmath>
#include <filesystem>

// The fast set: every pull request runs it (bz_tests -ts=fast, STAB-0 step 4).
TEST_SUITE_BEGIN("fast");

using namespace bz;
using namespace bz::test;
using doc::FeatureState;

namespace {

doc::ThreadFeature& AddThread(doc::Document& d, double radius, const std::string& pitch) {
    auto t = std::make_unique<doc::ThreadFeature>();
    t->id = d.Ids().Next();
    t->name = d.UniqueFeatureName("Резьба");
    t->face = doc::CylinderTouch{{0, 0, 0}, {0, 0, 1}, radius, {1, 0, 0}};
    t->pitch.expression = pitch;
    auto* raw = t.get();
    d.Insert(std::move(t), d.FeatureCount());
    return *raw;
}

} // namespace

TEST_CASE("migration refuses two coaxial thread faces of equal radius") {
    BRep_Builder builder;
    TopoDS_Compound stock;
    builder.MakeCompound(stock);
    const doc::CylinderTouch ref{{0, 0, 0}, {0, 0, 1}, 4, {1, 0, 0}};
    builder.Add(stock, BRepPrimAPI_MakeCylinder(4, 5).Shape());
    REQUIRE(kernel::UniqueThreadCylinder(stock, ref));
    builder.Add(stock, BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(0, 0, 6), gp_Dir(0, 0, 1)), 4, 5).Shape());
    CHECK_FALSE(kernel::UniqueThreadCylinder(stock, ref));
}

TEST_CASE("ISO 4017 migration accepts only roundoff of the driven hexagon X coordinates") {
    auto made = doc::parts::MakePart({"iso4017", "M8", 20, true});
    REQUIRE(made);
    kernel::Model model;
    model.Rebuild(made->doc);
    auto recipe = nlohmann::json::parse(doc::DocumentToJson(made->doc));
    recipe.at("features").back().erase("profile");
    auto& head = recipe.at("features").at(2);
    auto& points = head.at("points");
    REQUIRE(points.size() == 7);
    const double r = 13 / std::sqrt(3.0);
    // First X reported by the Windows 0.2.6.1 full-precision control.
    // The remaining vertices are synthetic, including negative coordinates.
    const double x = 7.505553499465673;
    REQUIRE(std::abs(x - r) < 1e-12);
    REQUIRE(points.at(1).at("pos").at(0).get<double>() != x);
    const double xs[] = {x, x / 2, -x / 2, -x, -x / 2, x / 2};
    for (std::size_t i = 1; i <= 6; ++i) points.at(i).at("pos").at(0) = xs[i - 1];
    const auto accepted = kernel::MeasureM8(recipe.dump());
    REQUIRE(accepted);
    CHECK(accepted->legacy);
    CHECK(accepted->external);

    // Keep the accepted noise present: it must not hide a second difference.
    const auto refuse = [&](const char* pointer, const nlohmann::json& value) {
        auto other = recipe;
        other.at(nlohmann::json::json_pointer(pointer)) = value;
        CAPTURE(pointer);
        CHECK_FALSE(kernel::MeasureM8(other.dump()));
    };
    refuse("/features/2/points/1/pos/0", r + 3e-12);
    refuse("/features/2/points/4/pos/0", -r + 0.001);
    refuse("/features/2/points/2/pos/1", 6.5 + 5e-13);
    refuse("/features/2/constraints/0/parameter/expression", "(s) / 1.73");
    refuse("/features/2/constraints/0/parameter/value", r + 5e-13);
    refuse("/features/2/constraints/0/refs/1", points.at(2).at("id"));
    refuse("/features/4/face/radius", 4.0 + 5e-13);
}

TEST_CASE("an external thread cuts a groove along the shaft") {
    doc::Document d;
    auto& sk = AddSketch(d);
    AddCircle(d, sk, {0, 0}, 4);
    AddExtrude(d, sk.id, "20");
    auto& thread = AddThread(d, 4, "1.25");
    kernel::Model model;
    model.Rebuild(d);
    REQUIRE(thread.status.state == FeatureState::Ok);
    const double shaft = kPi * 16 * 20;
    // Integrate r² over the pitch. A P/8 crest, a P/6 flat root, and two
    // linear flanks give the first and second moments of the radial depth.
    constexpr double h = 1.25 * 17 * 0.8660254037844386 / 24;
    const double cut = shaft - model.Volume();
    const double expected = kPi * 20 * (8 * h * (7.0 / 8 + 1.0 / 6) / 2 -
                                       h * h * (7.0 / 8 + 2.0 / 6) / 3);
    CHECK(cut == doctest::Approx(expected).epsilon(0.005));

    thread.fullLength = false;
    thread.length.expression = "10";
    d.MarkChanged(2);
    model.Rebuild(d);
    REQUIRE(thread.status.state == FeatureState::Ok);
    CHECK(shaft - model.Volume() == doctest::Approx(cut / 2).epsilon(0.15));
}

TEST_CASE("a legacy thread retains its sharp groove across save and open") {
    doc::Document d;
    auto& sk = AddSketch(d);
    AddCircle(d, sk, {0, 0}, 4);
    AddExtrude(d, sk.id, "20");
    auto& thread = AddThread(d, 4, "1.25");
    thread.legacyProfile = true;
    nlohmann::json fields;
    thread.SaveFields(fields);
    REQUIRE_FALSE(fields.contains("profile"));
    const auto file = std::filesystem::temp_directory_path() / "bz_thread_legacy_m8.bzc";
    REQUIRE(doc::SaveBzc(d, file, "tests"));
    auto opened = doc::LoadBzc(file);
    std::filesystem::remove(file);
    REQUIRE(opened);
    const auto* old = opened->FindAs<doc::ThreadFeature>(thread.id);
    REQUIRE(old);
    CHECK(old->legacyProfile);
    kernel::Model model;
    model.Rebuild(*opened);
    REQUIRE(old->status.state == FeatureState::Ok);
    REQUIRE(old->site);
    CHECK(old->site->external);
    CHECK(old->site->length == doctest::Approx(20));
    // Integrate the original triangular groove over 16 turns.
    constexpr double h = 0.6134 * 1.25;
    const double expected = kPi * 20 * 2 * h * h * (4 - h / 3) / (1.25 * std::sqrt(3.0));
    CHECK(kPi * 16 * 20 - model.Volume() == doctest::Approx(expected).epsilon(0.005));
}

TEST_CASE("an unknown thread profile cannot silently change the cut") {
    doc::ThreadFeature thread;
    nlohmann::json fields;
    thread.SaveFields(fields);
    REQUIRE(fields.at("profile") == "metric60");
    fields["profile"] = "future";
    CHECK_FALSE(thread.LoadFields(fields));

    doc::Document part;
    auto& t = AddThread(part, 4, "1.25");
    auto json = nlohmann::json::parse(doc::DocumentToJson(part));
    json.at("features").at(0)["profile"] = "future";
    doc::LoadReport report;
    auto opened = doc::DocumentFromJson(json.dump(), &report);
    REQUIRE(opened);
    CHECK_FALSE(report.warnings.empty());
    CHECK(opened->Find(t.id));
    CHECK_FALSE(opened->FindAs<doc::ThreadFeature>(t.id));
    const auto saved = nlohmann::json::parse(doc::DocumentToJson(*opened));
    CHECK(saved.at("features").at(0).at("profile") == "future");
}

TEST_CASE("a standard part cache requires an active real thread with the new profile") {
    const doc::parts::Request request{"iso4032", "M8", 0, true};
    const std::string designation = doc::parts::Designation(request);
    auto made = doc::parts::MakePart(request);
    REQUIRE(made);
    auto& d = made->doc;
    auto* thread = dynamic_cast<doc::ThreadFeature*>(d.Features().back().get());
    REQUIRE(thread);
    CHECK(doc::parts::MatchesMetricThreadCache(d, designation));
    auto current = doc::DocumentFromJson(doc::DocumentToJson(d));
    REQUIRE(current);
    CHECK(doc::parts::MatchesMetricThreadCache(*current, designation));
    CHECK_FALSE(doc::parts::MatchesMetricThreadCache(d, "different designation"));
    thread->legacyProfile = true;
    auto legacy = doc::DocumentFromJson(doc::DocumentToJson(d));
    REQUIRE(legacy);
    CHECK_FALSE(doc::parts::MatchesMetricThreadCache(*legacy, designation));
    thread->legacyProfile = false;
    thread->cosmetic = true;
    CHECK_FALSE(doc::parts::MatchesMetricThreadCache(d, designation));
    thread->cosmetic = false;
    thread->suppressed = true;
    CHECK_FALSE(doc::parts::MatchesMetricThreadCache(d, designation));
    thread->suppressed = false;
    d.SetEndMarker(d.FeatureCount() - 1);
    CHECK_FALSE(doc::parts::MatchesMetricThreadCache(d, designation));
}

TEST_CASE("the ISO 4032 M8 cut matches the analytic nut volume") {
    auto nut = doc::parts::MakePart({"iso4032", "M8", 0, true});
    REQUIRE(nut);
    kernel::Model model;
    model.Rebuild(nut->doc);
    const auto& bodies = model.GetImpl().bodies;
    REQUIRE(bodies.size() == 1);
    const auto properties = model.Properties();  // also reported by part.properties
    REQUIRE(properties);
    const Vec3 size = properties->bounds.max - properties->bounds.min;
    // The 13 mm across flats can be right even on a stretched hexagon.
    CHECK(std::abs(size.x - 26 / std::sqrt(3.0)) < 1e-5);
    CHECK(std::abs(size.y - 13) < 1e-5);
    GProp_GProps volume;
    const double estimatedError = BRepGProp::VolumeProperties(bodies.front().shape, volume, 1e-7, true);
    // A 13 AF by 6.8 mm hexagon minus the mean bore area integrated over
    // one pitch, from the 3.325 mm crest radius to the 4.0008 mm root.
    constexpr double expected = 713.8391748544291;
    MESSAGE("ISO 4032 M8 nut volume: ordinary=", properties->volume, ", adaptive=", volume.Mass(),
            ", estimate=", estimatedError, ", analytic=", expected);
    CHECK(std::abs(properties->volume - expected) < 0.05);
    CHECK(std::abs(volume.Mass() - expected) < 0.05);
}

TEST_CASE("an internal thread cuts into the hole wall") {
    doc::Document d;
    auto& sk = AddSketch(d);
    AddRect(d, sk, {-10, -10}, {10, 10});
    AddCircle(d, sk, {0, 0}, 3.4);
    AddExtrude(d, sk.id, "12");
    auto& thread = AddThread(d, 3.4, "1.25");
    thread.leftHanded = true;
    kernel::Model model;
    model.Rebuild(d);
    REQUIRE(thread.status.state == FeatureState::Ok);
    const double plate = (400 - kPi * 3.4 * 3.4) * 12;
    CHECK(plate - model.Volume() > 30);
    CHECK(plate - model.Volume() < 150);
    CHECK(doc::CoarsePitch(8) == 1.25);
    CHECK(doc::CoarsePitch(6.1) == 1.0);
    REQUIRE(thread.site);
    CHECK_FALSE(thread.site->external);
    CHECK(thread.site->nominal == 8);
    CHECK(doc::StandardSize(7.97) == 8);
    CHECK(doc::StandardSize(7) == 7);
}

TEST_CASE("a thread without a cylinder reports it") {
    doc::Document d;
    auto& sk = AddSketch(d);
    AddRect(d, sk, {-10, -10}, {10, 10});
    AddExtrude(d, sk.id, "12");
    auto& thread = AddThread(d, 4, "1.25");
    kernel::Model model;
    model.Rebuild(d);
    CHECK(thread.status.state == FeatureState::Error);
}

TEST_CASE("a thread survives saving and loading") {
    doc::Document d;
    auto& sk = AddSketch(d);
    AddCircle(d, sk, {0, 0}, 4);
    AddExtrude(d, sk.id, "20");
    auto& thread = AddThread(d, 4, "1.25");
    thread.fullLength = false;
    thread.fromOtherEnd = true;
    thread.leftHanded = true;
    thread.length.expression = "7";
    kernel::Model before;
    before.Rebuild(d);
    REQUIRE(thread.status.state == FeatureState::Ok);
    const auto file = std::filesystem::temp_directory_path() / "bz_thread_metric_m8.bzc";
    REQUIRE(doc::SaveBzc(d, file, "tests"));
    auto loaded = doc::LoadBzc(file);
    std::filesystem::remove(file);
    REQUIRE(loaded);
    kernel::Model after;
    after.Rebuild(*loaded);
    const auto* t = loaded->FindAs<doc::ThreadFeature>(thread.id);
    REQUIRE(t);
    REQUIRE(t->status.state == FeatureState::Ok);
    CHECK_FALSE(t->legacyProfile);
    REQUIRE(t->site);
    CHECK(t->site->external);
    CHECK(t->site->length == doctest::Approx(20));
    CHECK(after.Volume() == doctest::Approx(before.Volume()).epsilon(1e-6));
    REQUIRE(t->face);
    CHECK(t->face->radius == 4);
    CHECK_FALSE(t->fullLength);
    CHECK(t->fromOtherEnd);
    CHECK(t->leftHanded);
    CHECK(t->length.expression == "7");
}

TEST_CASE("a thread stops short of a shoulder and runs out of a free end") {
    const auto cutOf = [](bool onPlate) {
        doc::Document d;
        if (onPlate) {
            auto& plate = AddSketch(d);
            AddRect(d, plate, {-10, -10}, {10, 10});
            AddExtrude(d, plate.id, "5");
        }
        auto& sk = AddSketch(d);
        AddCircle(d, sk, {0, 0}, 4);
        AddExtrude(d, sk.id, onPlate ? "25" : "20", onPlate ? doc::BooleanOp::Join : doc::BooleanOp::NewBody);
        kernel::Model before;
        before.Rebuild(d);
        auto& thread = AddThread(d, 4, "1.25");
        kernel::Model model;
        model.Rebuild(d);
        REQUIRE(thread.status.state == FeatureState::Ok);
        return before.Volume() - model.Volume();
    };
    CHECK(cutOf(true) < cutOf(false) - 1);
}

TEST_CASE("a chosen standard size wins over the shaft, a cosmetic thread cuts nothing") {
    // An 8.6 mm shaft with M8 chosen: cut down to 8 mm, then threaded, so
    // it ends up the same as an M8 thread on an 8 mm shaft.
    const auto threaded = [](double radius, double size, bool cosmetic) {
        doc::Document d;
        auto& sk = AddSketch(d);
        AddCircle(d, sk, {0, 0}, radius);
        AddExtrude(d, sk.id, "20");
        auto& thread = AddThread(d, radius, "1.25");
        thread.size = size;
        thread.cosmetic = cosmetic;
        kernel::Model model;
        model.Rebuild(d);
        REQUIRE(thread.status.state == FeatureState::Ok);
        return model.Volume();
    };
    const double m8 = threaded(4, 0, false);
    CHECK(threaded(4.3, 8, false) == doctest::Approx(m8).epsilon(0.01));
    CHECK(threaded(4, 0, true) == doctest::Approx(kPi * 16 * 20).epsilon(1e-6));

    doc::Document d;
    auto& sk = AddSketch(d);
    AddCircle(d, sk, {0, 0}, 4);
    AddExtrude(d, sk.id, "20");
    auto& thread = AddThread(d, 4, "1.25");
    thread.size = 8;
    thread.cosmetic = true;
    const auto loaded = doc::DocumentFromJson(doc::DocumentToJson(d));
    REQUIRE(loaded);
    const auto* t = dynamic_cast<const doc::ThreadFeature*>(loaded->Features()[2].get());
    REQUIRE(t);
    CHECK(t->size == 8);
    CHECK_FALSE(t->legacyProfile);
    CHECK(t->cosmetic);
    CHECK(doc::StandardSizes().size() == 22);
}

TEST_CASE("an internal thread in a hole under a counterbore builds (made on an iPad)") {
    // The part from the iPad: a blind Ø6.6 hole under a Ø11 counterbore, an
    // M8 thread in it. On Windows (OCCT 7.9.3 of MSYS2) a classifier loaded
    // with the body and asked twice faulted inside OCCT, the thread got
    // "сбой внутри OpenCASCADE"; Linux and macOS built it.
    Expected<doc::Document> d = doc::LoadBzc(std::filesystem::path(BZ_SOURCE_DIR) / "tests" / "data" / "thread-counterbore.bzc");
    REQUIRE(d);
    kernel::Model model;
    model.Rebuild(*d);
    const doc::ThreadFeature* thread = nullptr;
    for (const auto& f : d->Features())
        if (const auto* t = dynamic_cast<const doc::ThreadFeature*>(f.get())) thread = t;
    REQUIRE(thread);
    CHECK(thread->legacyProfile);
    REQUIRE_MESSAGE(thread->status.state == FeatureState::Ok, thread->status.message);
    REQUIRE(thread->site);
    CHECK(thread->site->nominal == doctest::Approx(8));
    CHECK(thread->site->length == doctest::Approx(3.6));
    // The same on every system: Linux 8.0.1 / 7.6.3, macOS and Windows 7.9.3.
    CHECK(model.Volume() == doctest::Approx(14789.1).epsilon(1e-4));
}

TEST_SUITE_END();
