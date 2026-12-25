#include "../Fixtures.h"
#include "document/BzcFile.h"
#include "document/ThreadFeature.h"
#include "kernel/Model.h"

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
