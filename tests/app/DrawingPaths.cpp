#include "../Fixtures.h"
#include "app/Autosave.h"
#include "app/Notifications.h"
#include "app/Settings.h"
#include "app/Workspace.h"
#include "app/drawing/DrawingViews.h"
#include "document/BzcFile.h"
#include "drawing/DrawingFile.h"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
namespace fs = std::filesystem;
using namespace bz;
using namespace bz::app;

template<class T>
void Check(const T& ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void WritePart(const fs::path& file, const char* height) {
    doc::Document part;
    auto& sketch = test::AddSketch(part);
    test::AddRect(part, sketch, {0, 0}, {10, 10});
    test::AddExtrude(part, sketch.id, height);
    Check(doc::SaveBzc(part, file, "drawing paths test"), "could not write fixture part");
}

double Volume(const fs::path& file) {
    auto part = doc::LoadBzc(file);
    Check(part, "the linked model is not a readable part");
    kernel::Model model;
    model.Rebuild(*part);
    return model.Volume();
}

void CheckSaveAs(const fs::path& root, bool relativeInput, bool relativeTarget, bool basenameInput) {
    const auto source = root / "old" / "Sheet.bzd";
    const auto target = root / "new" / "Sheet.bzd";
    const auto part = source.parent_path() / "Part.bzc";
    const auto decoy = target.parent_path() / part.filename();
    fs::create_directories(source.parent_path());
    fs::create_directories(target.parent_path());
    WritePart(part, "10");
    WritePart(decoy, "20");
    Check(std::abs(Volume(decoy) - 2000.0) < 1e-6, "wrong control model volume");

    drawing::Drawing drawing;
    const auto id = drawing.Ids().Next();
    drawing.models.push_back({id, "Part.bzc", {}});
    Check(drawing::SaveDrawing(drawing, source, "drawing paths test"), "could not write original drawing");

    Workspace workspace;
    Notifications notes;
    Settings settings;
    const auto start = basenameInput ? source.parent_path() : root;
    fs::current_path(start);
    const auto openPath = relativeInput ? source.lexically_relative(start) : source;
    Check(workspace.Open(openPath, notes, settings),
          "could not open original drawing");
    auto& session = *workspace.ActiveTab();
    const auto modelFile = [&](const Session& doc) { return DrawingViews::ModelFile(*doc.drawing, id); };
    Check(std::abs(Volume(modelFile(session)) - 1000.0) < 1e-6, "wrong initial model");
    const auto inputPath = session.path;
    const auto inputModel = modelFile(session);
    session.drawing->Change("Change sheet size", [](drawing::Drawing& d) { d.sheets.front().size = drawing::SheetSize::A1; });

    // Drive the real Save As route; the runner supplies the named dialog result.
    const auto saveAs = relativeTarget ? target.lexically_relative(start) : target;
    Check(::setenv("BZ_TEST_SAVE_PATH", saveAs.c_str(), 1) == 0, "could not set dialog fixture");
    Check(workspace.Save(session, true, notes, settings), "could not save the copy");
    const auto savedPath = session.path;
    const auto savedModel = modelFile(session);
    session.Undo();
    Check(session.drawing->Sheet().size == drawing::SheetSize::A3 && modelFile(session) == part,
          "Undo restored links against the wrong drawing base");
    session.Redo();
    Check(session.drawing->Sheet().size == drawing::SheetSize::A1 && modelFile(session) == part,
          "Redo restored links against the wrong drawing base");

    workspace.Close(workspace.ActiveIndex());
    Check(workspace.Open(saveAs, notes, settings),
          "could not reopen the saved copy");
    auto& reopened = *workspace.ActiveTab();
    const auto reopenedModel = modelFile(reopened);
    const double volume = Volume(reopenedModel);
    std::cout << "reopened model: " << reopenedModel << ", volume=" << volume << '\n';
    Check(std::abs(volume - 1000.0) < 1e-6, "Save As linked the drawing to the same-name decoy");
    Check(reopened.drawing->drawing.models.at(0).path == "../old/Part.bzc", "the saved link is not portable");

    // Existing sessions must not reinterpret paths if the working directory changes.
    fs::current_path(target.parent_path());
    Check(inputPath == source && inputModel == part, "relative open did not anchor the drawing and its references");
    Check(savedPath.lexically_normal() == target && savedModel == part, "relative save did not anchor the drawing and its references");
    Check(reopened.path.lexically_normal() == target && modelFile(reopened) == part, "reopened drawing depends on the working directory");
    Check(reopened.drawing->Sheet().size == drawing::SheetSize::A1, "wrong sheet size after reopening");
    reopened.drawing->Change("Change sheet size", [](drawing::Drawing& d) { d.sheets.front().size = drawing::SheetSize::A3; });
    Autosave autosave(root / "autosave");
    Check(autosave.WriteNow(reopened, 1.0), "could not autosave the drawing");
    const auto recoverable = autosave.FindRecoverable();
    Check(recoverable.size() == 1 && recoverable.front().original.lexically_normal() == target,
          "autosave did not retain the absolute Save destination");
    const auto copy = Workspace::LoadSession(recoverable.front().copy, nullptr);
    Check(copy && modelFile(**copy) == part, "autosave changed the linked model");
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    try {
        const std::string_view scenario = argv[1];
        const bool basenameInput = scenario == "basename-relative";
        CheckSaveAs(argv[2], basenameInput || scenario.starts_with("relative"), scenario.ends_with("relative"), basenameInput);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
