#include "../Fixtures.h"
#include "app/Notifications.h"
#include "app/Settings.h"
#include "app/Workspace.h"
#include "document/BzcFile.h"
#include <imgui.h>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
namespace fs = std::filesystem;
using namespace bz;
using namespace bz::app;
using Clock = std::chrono::steady_clock;

void Check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void WritePart(const fs::path& file, const char* height) {
    doc::Document part;
    auto& sketch = test::AddSketch(part);
    test::AddRect(part, sketch, {0, 0}, {10, 10});
    test::AddExtrude(part, sketch.id, height);
    Check(static_cast<bool>(doc::SaveBzc(part, file, "reopen test")), "could not write fixture");
}

void CheckVolume(const Session& session, double volume) {
    Check(std::abs(session.model.Volume() - volume) < 1e-6, "wrong visible volume");
}

void Test(std::string_view scenario, const fs::path& root) {
    fs::create_directories(root);
    const auto file = root / "Part.bzc";
    WritePart(file, "10");
    Workspace workspace;
    Notifications notes;
    Settings settings;
    const auto open = [&](const fs::path& path) -> Session& {
        Check(workspace.Open(path, notes, settings), "could not open part");
        return *workspace.ActiveTab();
    };
    Session& first = open(file);
    Check(first.model.Bodies().empty(), "first open should still be cold");
    if (scenario == "unbuilt") {
        workspace.Close(workspace.ActiveIndex());
        Check(open(file).model.Bodies().empty(), "unfinished model was used");
        return;
    }
    if (scenario == "preview") {
        first.LimitRebuild(0, true);
        first.RebuildNow();
    } else {
        if (scenario == "background") {
            first.RebuildIfNeeded();
            Check(first.RebuildingInBackground(), "fixture did not start background build");
            Check(first.RebuildWaiting([] { return true; }), "background build did not finish");
        } else {
            Check(first.RebuildNow(), "cold build did not finish");
        }
        CheckVolume(first, 1000.0);
    }
    if (scenario == "edited") {
        auto after = first.doc.Features().back()->Clone();
        static_cast<doc::ExtrudeFeature&>(*after).distance.expression = "30";
        first.Execute(doc::ReplaceFeature(std::move(after), "edit"));
        first.RebuildNow();
        CheckVolume(first, 3000.0);
    }
    if (scenario == "saved") {
        auto after = first.doc.Features().back()->Clone();
        static_cast<doc::ExtrudeFeature&>(*after).distance.expression = "30";
        first.Execute(doc::ReplaceFeature(std::move(after), "edit"));
        first.RebuildNow();
        Check(workspace.SaveTo(first, file, notes, settings), "could not save changed part");
    }
    const auto before = fs::last_write_time(file);
    workspace.Close(workspace.ActiveIndex());
    if (scenario == "replaced") {
        WritePart(file, "20");
        fs::last_write_time(file, before);
    }
    if (scenario == "corrupt") {
        std::ofstream(file, std::ios::binary | std::ios::trunc) << "not a BreezeCAD file";
        Check(!workspace.Open(file, notes, settings) && !workspace.ActiveTab(),
              "cached part opened instead of reporting corrupt file");
        return;
    }
    if (scenario == "new-workspace") {
        Workspace fresh;
        Check(fresh.Open(file, notes, settings) && fresh.ActiveTab()->model.Bodies().empty(),
              "closed part was unexpectedly shared with a new workspace");
        return;
    }
    if (scenario == "identical-other-file") fs::copy_file(file, root / "Other.bzc");
    Session& second = open(scenario == "identical-other-file" ? root / "Other.bzc" : file);
    if (scenario == "hit" || scenario == "saved" || scenario == "background" || scenario == "background") {
        const double savedVolume = scenario == "saved" ? 3000.0 : 1000.0;
        CheckVolume(second, savedVolume);
        Check(!second.IsModified(), "reopened part must not be dirty");
        Check(second.UndoLabel().empty(), "reopened part inherited undo history");
        Check(!second.RebuildNow(), "unchanged part was rebuilt again");
        auto after = second.doc.Features().back()->Clone();
        static_cast<doc::ExtrudeFeature&>(*after).distance.expression = "40";
        second.Execute(doc::ReplaceFeature(std::move(after), "edit"));
        Check(second.RebuildNow(), "edit did not trigger a new build");
        CheckVolume(second, 4000.0);
        second.Undo();
        second.RebuildNow();
        CheckVolume(second, savedVolume);
    } else {
        Check(second.model.Bodies().empty(), "unsafe cache hit");
        Check(second.RebuildNow(), "cold rebuild did not finish");
        CheckVolume(second, scenario == "replaced" ? 2000.0 : 1000.0);
    }
}

void Bench(const fs::path& root) {
    fs::create_directories(root);
    const auto file = root / "Bench.bzc";
    doc::Document part;
    // Disjoint solids avoid base/cut merge changing the independent oracle.
    for (int i = 0; i < 80; ++i) {
        auto& sketch = test::AddSketch(part);
        test::AddRect(part, sketch, {15.0 * i, 0}, {15.0 * i + 10, 10});
        test::AddExtrude(part, sketch.id, "10");
    }
    Check(static_cast<bool>(doc::SaveBzc(part, file, "benchmark")), "could not write benchmark");
    Workspace workspace;
    Notifications notes;
    Settings settings;
    for (int i = 0; i < 7; ++i) {
        const auto start = Clock::now();
        Check(workspace.Open(file, notes, settings), "could not open benchmark");
        Session& session = *workspace.ActiveTab();
        const bool ran = session.RebuildNow();
        const auto elapsed = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        CheckVolume(session, 80000.0);
        std::cout << "open+ready " << i << ": " << elapsed << " ms; rebuild=" << ran << '\n';
        workspace.Close(workspace.ActiveIndex());
    }
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    ImGui::CreateContext();
    int result = 0;
    try {
        if (std::string_view(argv[1]) == "bench") Bench(argv[2]);
        else Test(argv[1], argv[2]);
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        result = 1;
    }
    ImGui::DestroyContext();
    return result;
}
