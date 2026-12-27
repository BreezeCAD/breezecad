#include "app/DesktopScale.h"
#include "app/Settings.h"
#include "core/PathText.h"

#include <doctest.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>

using namespace bz;
using namespace bz::app;

namespace {

std::filesystem::path WriteSettings(const std::string& text) {
    const auto dir = std::filesystem::temp_directory_path() / PathFromUtf8("bz_settings_Настройки");
    std::filesystem::create_directories(dir);
    std::filesystem::remove(dir / "settings.json.bak");
    std::ofstream(dir / "settings.json", std::ios::trunc) << text;
    return dir / "settings.json";
}

std::string ReadText(const std::filesystem::path& file) {
    std::ifstream in(file);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

} // namespace

TEST_CASE("B-11: a settings field of another type gives the defaults, not a crash at start") {
    // Audit 2026-10-13: {"uiScale":"1,25"} closed the program before the window on every start.
    const char* samples[] = {
        R"({"uiScale":"1,25"})",
        R"({"theme":5})",
        R"({"mouse":{"orbit":["middle",1]}})",
        R"({"window":{"x":"left"}})",
    };
    for (const std::string text : samples) {
        CAPTURE(text);
        const auto file = WriteSettings(text);
        Settings s;
        CHECK_NOTHROW(s = Settings::Load(file));
        CHECK(s.uiScale == 0.0);
        CHECK_FALSE(s.loadProblem.empty());
        CHECK(ReadText(file.parent_path() / "settings.json.bak") == text);   // kept for the user
    }
}

TEST_CASE("B-11: a good settings file still loads, and loadProblem is not saved") {
    const auto file = WriteSettings(R"({"uiScale":1.25,"theme":"dark","language":"en","shortcuts":[1,2]})");
    Settings s = Settings::Load(file);
    CHECK(s.uiScale == doctest::Approx(1.25));
    CHECK(s.theme == ThemeChoice::Dark);
    CHECK(s.language == "en");
    CHECK(s.loadProblem.empty());
    CHECK_FALSE(std::filesystem::exists(file.parent_path() / "settings.json.bak"));

    s.loadProblem = "x";
    REQUIRE(s.Save(file));
    CHECK(ReadText(file).find("loadProblem") == std::string::npos);
    std::filesystem::remove_all(file.parent_path());
}

TEST_CASE("Mobile settings: saved and read back, out-of-range values clamped") {
    const auto file = WriteSettings("{}");
    Settings s = Settings::Load(file);
    CHECK(s.mobile.layout == 0);
    CHECK(s.mobile.leftWidth == 20);
    s.mobile.layout = 2;
    s.mobile.leftHanded = true;
    s.mobile.iconsOnly = true;
    s.mobile.rightWidth = 10;
    s.mobile.hotbar = {"view.section", "tools.measure"};
    REQUIRE(s.Save(file));
    const Settings back = Settings::Load(file);
    CHECK(back.mobile.layout == 2);
    CHECK(back.mobile.leftHanded);
    CHECK(back.mobile.iconsOnly);
    CHECK(back.mobile.rightWidth == 10);
    CHECK(back.mobile.hotbar == std::vector<std::string>{"view.section", "tools.measure"});

    const Settings wild = Settings::Load(WriteSettings(R"({"mobile":{"layout":9,"leftWidth":95,"labelScale":0}})"));
    CHECK(wild.mobile.layout == 2);
    CHECK(wild.mobile.leftWidth == 40);
    CHECK(wild.mobile.labelScale == doctest::Approx(0.6));
    std::filesystem::remove_all(file.parent_path());
}

TEST_CASE("Mobile settings: the gesture sets and sensitivity are saved") {
    using bz::app::mobile::FingerDrag;
    const auto file = WriteSettings("{}");
    Settings s = Settings::Load(file);
    // Defaults: with the cursor on two fingers move, three turn.
    CHECK(s.mobile.gesturesOn.drags.two == FingerDrag::Pan);
    CHECK(s.mobile.gesturesOn.drags.three == FingerDrag::Orbit);
    CHECK(s.mobile.gesturesOff.drags.one == FingerDrag::Orbit);
    s.mobile.gesturesOff.drags.two = FingerDrag::Zoom;
    s.mobile.gesturesOff.drags.pinch = false;
    s.mobile.gesturesOn.tap2 = bz::app::FingerTap::Fit;
    s.mobile.fingerPan = 1.75;
    REQUIRE(s.Save(file));
    const Settings back = Settings::Load(file);
    CHECK(back.mobile.gesturesOff.drags.two == FingerDrag::Zoom);
    CHECK_FALSE(back.mobile.gesturesOff.drags.pinch);
    CHECK(back.mobile.gesturesOn.tap2 == bz::app::FingerTap::Fit);
    CHECK(back.mobile.gesturesOn.drags.three == FingerDrag::Orbit);
    CHECK(back.mobile.fingerPan == doctest::Approx(1.75));
    std::filesystem::remove_all(file.parent_path());
}

TEST_CASE("the last save folder is remembered") {
    Settings s;
    s.lastSaveFolder = std::filesystem::temp_directory_path() / PathFromUtf8("Проект кронштейна");
    const auto file = WriteSettings("{}");
    REQUIRE(s.Save(file));
    CHECK(Settings::Load(file).lastSaveFolder == s.lastSaveFolder);
}

TEST_CASE("settings go to another computer whole, without what belongs to this one") {
    Settings mine;
    mine.theme = ThemeChoice::Dark;
    mine.autosaveMinutes = 2;
    mine.mousePreset = "inventor";
    mine.mouse.invertWheel = true;
    mine.touch.speed = 1.7;
    mine.shortcuts = {{"view.home", "F6"}};
    mine.language = "en";
    mine.windowW = 1234;
    mine.recentFiles = {"/home/misha/a.bzc"};
    mine.lastSaveFolder = "/home/misha/projects";
    mine.backgroundPicture = "/home/misha/sky.jpg";
    const auto file = std::filesystem::temp_directory_path() / PathFromUtf8("bz-настройки-экспорт.json");
    REQUIRE(mine.Export(file, "0.2.5-Beta"));
    const std::string text = ReadText(file);
    CHECK(text.find("a.bzc") == std::string::npos);        // recent files stay here
    CHECK(text.find("/home/misha/projects") == std::string::npos);
    CHECK(text.find("sky.jpg") == std::string::npos);

    Settings theirs;
    theirs.windowW = 800;
    theirs.recentFiles = {"C:/work/b.bzc"};
    theirs.lastSaveFolder = "C:/work";
    const auto got = Settings::Import(file, theirs);
    REQUIRE(got);
    CHECK(got->theme == ThemeChoice::Dark);
    CHECK(got->autosaveMinutes == 2);
    CHECK(got->mousePreset == "inventor");
    CHECK(got->mouse.invertWheel);
    CHECK(got->touch.speed == doctest::Approx(1.7));
    CHECK(got->language == "en");
    REQUIRE(got->shortcuts.size() == 1);
    CHECK(got->shortcuts[0].second == "F6");
    CHECK(got->windowW == 800);                              // theirs
    CHECK(got->recentFiles == theirs.recentFiles);
    CHECK(got->lastSaveFolder == theirs.lastSaveFolder);

    // Anything else is refused, not half-read.
    CHECK_FALSE(Settings::Import(WriteSettings(R"({"theme":"dark"})"), theirs));   // a settings.json, not an export
    CHECK_FALSE(Settings::Import(WriteSettings("not json"), theirs));
    CHECK_FALSE(Settings::Import(std::filesystem::temp_directory_path() / "no-such-file.json", theirs));
}

TEST_CASE("Desktop Auto scale uses available screen space" * doctest::test_suite("fast")) {
    const float standard = DesktopScale(0, 1, 1, 1600, 900);
    CHECK(DesktopScale(0, 1, 1, 2400, 1350) >= standard * 1.12f);

    const float compact = DesktopScale(0, 1, 1, 1320, 730);
    CHECK(compact > 1.02f);
    CHECK(compact <= 1320.0f / 1280.0f);
    CHECK(DesktopScale(0, 1, 1, 1024, 640) == doctest::Approx(0.8f));
}

TEST_CASE("Desktop scale distinguishes manual scale, system DPI and backing density" * doctest::test_suite("fast")) {
    CHECK(DesktopScale(1, 2, 1, 2400, 1350) == doctest::Approx(1.0f));
    CHECK(DesktopScale(1.25, 1, 1, 1320, 730) == doctest::Approx(1.25f));
    CHECK(DesktopScale(0, 1.5f, 1, 2400, 1350) == doctest::Approx(1.5f));
    CHECK(DesktopScale(0, 2, 2, 2400, 1350) == doctest::Approx(DesktopScale(0, 1, 1, 2400, 1350)));
}

TEST_CASE("Desktop Auto preserves room for a document in a small client" * doctest::test_suite("fast")) {
    CHECK(DesktopScale(0, 1, 1, 5120, 2880, 800, 500) == doctest::Approx(1.0f));
    CHECK(DesktopScale(0, 2, 2, 5120, 2880, 800, 500) == doctest::Approx(1.0f));
    CHECK(DesktopScale(0, 1, 1, 5120, 2880, 800, 1000) == doctest::Approx(1.0f));
    CHECK(DesktopScale(0, 1, 1, 5120, 2880, 2600, 1600) == doctest::Approx(2.25f));
    CHECK(DesktopScale(0, 1, 1, 2400, 1350, 1200, 700) == doctest::Approx(DesktopScale(0, 1, 1, 2400, 1350)));
    CHECK(DesktopScale(1.25, 1, 1, 5120, 2880, 800, 500) == doctest::Approx(1.25f));
}

TEST_CASE("Customization preferences survive old files, save and export" * doctest::test_suite("fast")) {
    const auto file = WriteSettings(R"({"language":"en","panelWidth":345})");
    const Settings old = Settings::Load(file);
    CHECK(old.language == "en");
    CHECK(old.panelWidth == 345);
    CHECK(old.ToJson().value("panelDock", std::string{}) == "left");
    CHECK(old.ToJson().value("panelHeight", -1.0) == 0.0);

    const auto loaded = Settings::Load(WriteSettings(R"({"language":"en","panelDock":"bottom","panelWidth":321,"panelHeight":210,"geometryPalette":{"light":{"body":1122867,"bodyEdges":5596791,"sketchFree":1193046},"dark":{"surface":10526880,"surfaceEdges":16711680}}})"));
    const auto data = loaded.ToJson();
    CHECK(loaded.language == "en");
    CHECK(data.value("panelDock", std::string{}) == "bottom");
    CHECK(data.value("panelHeight", -1.0) == 210.0);
    const auto palette = data.value("geometryPalette", nlohmann::json::object());
    CHECK(palette.value("light", nlohmann::json::object()).value("body", 0) == 1122867);
    CHECK(palette.value("light", nlohmann::json::object()).value("bodyEdges", 0) == 5596791);
    CHECK(palette.value("dark", nlohmann::json::object()).value("surface", 0) == 10526880);
    REQUIRE(loaded.Save(file));
    CHECK(Settings::Load(file).ToJson() == data);
    const auto out = file.parent_path() / "export.json";
    REQUIRE(loaded.Export(out, "0.2.6.2"));
    const auto imported = Settings::Import(out, old);
    REQUIRE(imported);
    CHECK(imported->ToJson().value("geometryPalette", nlohmann::json::object()) == palette);
    CHECK(imported->ToJson().value("panelDock", std::string{}) == "bottom");
    std::filesystem::remove_all(file.parent_path());
}

TEST_CASE("Customization invalid new keys keep unrelated older settings" * doctest::test_suite("fast")) {
    const auto file = WriteSettings(R"({"language":"en","panelDock":["top"],"panelHeight":"tall","geometryPalette":{"light":{"body":-1,"bodyEdges":16777216,"surface":"bad","sketchFree":1193046},"dark":false}})");
    const auto s = Settings::Load(file);
    CHECK(s.loadProblem.empty());
    CHECK(s.language == "en");
    CHECK(s.panelDock == PanelDock::Left);
    CHECK(s.panelHeight == 0);
    CHECK_FALSE(s.lightPalette.body);
    CHECK_FALSE(s.lightPalette.bodyEdges);
    CHECK_FALSE(s.lightPalette.surface);
    CHECK(s.lightPalette.sketchFree == 1193046);
    CHECK(s.darkPalette == GeometryPalette{});
    std::filesystem::remove_all(file.parent_path());
}

TEST_CASE("Desktop model panel docks to four edges without covering the view" * doctest::test_suite("fast")) {
    const DockRect area{10, 178, 800, 600};
    for (PanelDock dock : {PanelDock::Left, PanelDock::Right, PanelDock::Top, PanelDock::Bottom}) {
        const auto l = LayoutPanel(area, dock, 1, 48, 296, 0, 0);
        CAPTURE(static_cast<int>(dock));
        CHECK(l.visible);
        CHECK(l.panel.w > 0);
        CHECK(l.panel.h > 0);
        CHECK(l.view.w > 0);
        CHECK(l.view.h > 0);
        CHECK(l.panel.w * l.panel.h + l.view.w * l.view.h == doctest::Approx(area.w * area.h));
        if (HorizontalDock(dock)) {
            CHECK(l.panel.w == area.w);
            CHECK(l.panel.h + l.view.h == doctest::Approx(area.h));
            if (dock == PanelDock::Top) CHECK(l.panel.y + l.panel.h == l.view.y);
            else CHECK(l.view.y + l.view.h == l.panel.y);
        } else {
            CHECK(l.panel.h == area.h);
            CHECK(l.panel.w + l.view.w == doctest::Approx(area.w));
            if (dock == PanelDock::Left) CHECK(l.panel.x + l.panel.w == l.view.x);
            else CHECK(l.view.x + l.view.w == l.panel.x);
        }
        // Huge remembered sizes, high DPI and very small client: still a view.
        const auto small = LayoutPanel({0, 0, 180, 90}, dock, 2.25f, 48, 296, 1200, 1200);
        CHECK_FALSE(small.visible);
        CHECK(small.view.w == 180);
        CHECK(small.view.h == 90);
    }
    CHECK(AvailableDock({10, 178, 800, 262}, PanelDock::Bottom, 1) == PanelDock::Left);
    CHECK(AvailableDock(area, PanelDock::Bottom, 1) == PanelDock::Bottom);
    CHECK(AvailableDock({0, 0, 1200, 600}, PanelDock::Bottom, 1) == PanelDock::Bottom);
    CHECK(AvailableDock({0, 0, 1200, 600}, PanelDock::Right, 2) == PanelDock::Right);
    const auto left = LayoutPanel(area, PanelDock::Left, 1, 48, 296, 0, 0);
    CHECK(left.panel.w == doctest::Approx(288));  // exact previous default
    const auto right = LayoutPanel({0, 0, 1600, 600}, PanelDock::Right, 1.25f, 48, 296, 320, 200);
    CHECK(right.panel.w == doctest::Approx(460));
    const auto top = LayoutPanel({0, 0, 1600, 800}, PanelDock::Top, 1.25f, 48, 296, 320, 1);
    CHECK(top.visible);
    CHECK(top.panel.h == doctest::Approx(310));
    CHECK(top.extent == 200);
    CHECK(top.extent - 48 - 62 - 14 >= 28);  // feature header/footer, field and padding
    CHECK(top.view.h / 1.25f >= 100);
    const auto minimum = LayoutPanel({0, 0, 800, 420}, PanelDock::Bottom, 1, 48, 296, 0, 5);
    CHECK(minimum.visible);
    CHECK(minimum.panel.h == 248);
    CHECK(minimum.view.h >= 100);
}

TEST_CASE("Palette changes fill and contour independently without recolouring selection or warnings" * doctest::test_suite("fast")) {
    ui::ThemeColors c;
    c.body = Color::Hex(0xCCCCCC);
    c.bodyEdges = Color::Hex(0x333333);
    c.regionFill = Color::Hex(0xABCDEF, 0.27f);
    c.sketchSelected = Color::Hex(0x124567);
    c.sketchHover = Color::Hex(0xADDECB);
    c.constraintGlyph = Color::Hex(0x12BEEF);
    c.danger = Color::Hex(0xFF0000);
    const auto before = c;
    GeometryPalette p;
    p.body = 0x115577;
    p.sketchFill = 0xDDBBCC;
    ApplyGeometryPalette(c, p);
    CHECK(c.body == Color::Hex(0x115577));
    CHECK(c.bodyEdges == before.bodyEdges);
    CHECK(c.regionFill == Color::Hex(0xDDBBCC, before.regionFill.a));
    p.bodyEdges = 0x223344;
    ApplyGeometryPalette(c, p);
    CHECK(c.body == Color::Hex(0x115577));
    CHECK(c.bodyEdges == Color::Hex(0x223344));
    CHECK(c.sketchSelected == before.sketchSelected);
    CHECK(c.sketchHover == before.sketchHover);
    CHECK(c.constraintGlyph == before.constraintGlyph);
    CHECK(c.danger == before.danger);
    CHECK(PaletteRgb(Color::Hex(0xA18FBD)) == 0xA18FBD);
}
