#include "app/Workspace.h"

#include "drawing/DrawingFile.h"
#include "drawing/DrawingDxf.h"
#include "drawing/DrawingPdf.h"

#include "app/Notifications.h"
#include "app/Settings.h"
#include "app/drawing/DrawingViews.h"
#include "app/assembly/InPlace.h"
#include "core/I18n.h"
#include "core/Log.h"
#include "core/Monitor.h"
#include "core/Version.h"
#include "core/PathText.h"
#include "assembly/AssemblyFile.h"
#include "document/BzcFile.h"
#include "document/DocumentTypes.h"
#include "document/ThreadFeature.h"
#include "platform/FileDialogs.h"
#include "platform/Paths.h"
#if defined(BZ_MOBILE)
#include "platform/Mobile.h"
#endif

#include <algorithm>
#include <chrono>
#include <format>
#include <map>
#include <optional>

namespace bz::app {
namespace {

const std::string kGenerator = std::string("BreezeCAD ") + Version();

/// Why there is nothing to export; empty when there is something.
std::string NothingToExport(const Session& session, ExportFormat format) {
    if (format == ExportFormat::Pdf) return session.drawing ? std::string{} : N_("В PDF выводится только чертёж");
    if (format == ExportFormat::Dxf) return session.drawing ? std::string{} : N_("В DXF выводится только чертёж");
    if (session.drawing) return N_("Чертёж выводится в PDF или DXF");
    if (!session.model.Bodies().empty()) return {};
    return session.assembly ? "В сборке ещё нет компонентов для экспорта" : "В детали ещё нет тел для экспорта";
}

/// Rebuild in isolation. The displayed model and its mass stay cosmetic.
Status PrepareThreadedPart(const doc::Document& source, std::optional<kernel::LoadedPart>& real) {
    bool needsCut = false;
    for (std::size_t i = 0; i < source.EndMarker(); ++i) {
        const auto* t = dynamic_cast<const doc::ThreadFeature*>(source.Features()[i].get());
        if (!t || t->suppressed) continue;
        if (t->status.state == doc::FeatureState::Error)
            return Error{Trf("{}: резьба для файла не построилась — {}", t->name, Tr(t->status.message))};
        needsCut |= t->cosmetic;
    }
    if (!needsCut) return Status::Ok();

    real.emplace(kernel::LoadedPart{source.Clone(), kernel::Model{}});
    auto& copy = real->doc;
    for (const auto& f : copy.Features())
        if (auto* t = dynamic_cast<doc::ThreadFeature*>(f.get())) t->cosmetic = false;
    copy.MarkChanged(0);
    real->model.Rebuild(copy);
    for (std::size_t i = 0; i < copy.EndMarker(); ++i) {
        const auto& f = copy.Features()[i];
        if (f->suppressed) continue;
        if (f->status.state == doc::FeatureState::Error)
            return Error{Trf("Не удалось перестроить «{}» для экспорта: {}", f->name, Tr(f->status.message))};
    }
    return Status::Ok();
}

/// Copy each unique threaded part once. Reuse the normal assembly placement
/// path so repeated instances retain their own names, positions and rotations.
Status PrepareExportModel(const Session& session, std::optional<kernel::Model>& output) {
    if (!session.assembly) {
        std::optional<kernel::LoadedPart> part;
        if (const Status s = PrepareThreadedPart(session.doc, part); !s) return s;
        if (part) output.emplace(std::move(part->model));
        return Status::Ok();
    }
    const auto& state = *session.assembly;
    std::map<const doc::Document*, std::optional<kernel::LoadedPart>> parts;
    kernel::AssemblyModel placed;
    bool changed = false;
    for (const auto& c : state.assembly.components) {
        if (!c.visible) continue;
        const auto* part = state.geometry.PartOf(c.id);
        const auto* model = state.geometry.PartModelOf(c.id);
        if (!part || !model)
            return Error{Trf("Компонент «{}» недоступен для экспорта", c.name)};
        auto [it, first] = parts.try_emplace(part);
        if (first) {
            if (const Status s = PrepareThreadedPart(*part, it->second); !s)
                return Error{Trf("Компонент «{}»: {}", c.name, s.GetError().message)};
        }
        if (const auto& cut = it->second) {
            part = &cut->doc;
            model = &cut->model;
            changed = true;
        }
        placed.UsePartInMemory(assembly::ResolvePartPath(session.path, c.path), part, model);
    }
    if (!changed) return Status::Ok();
    auto copy = state.assembly;
    std::erase_if(copy.components, [](const auto& c) { return !c.visible; });
    placed.ShowIn(output.emplace());
    placed.Update(copy, session.path);
    return Status::Ok();
}

/// The font of the PDF's texts: the interface's, with Cyrillic; read once.
const Expected<drawing::TrueTypeFont>& PdfFont() {
    static const Expected<drawing::TrueTypeFont> font =
        drawing::TrueTypeFont::FromFile(platform::AssetsDir() / "fonts" / "IBMPlexSans-Regular.ttf");
    return font;
}

/// The drawing as DXF (drawing/DrawingDxf.h): every view computed first, as for PDF.
bool ExportDxf(Workspace& ws, Session& session, const std::filesystem::path& target, Notifications& notes, std::string* error) {
    DrawingState& d = *session.drawing;
    DrawingViews& views = DrawingViews::Of(d);
    views.Finish(ws, d);
    const Status status = drawing::ExportDrawingDxf(d.drawing, target, views.Content(ws, d));
    if (!status || !platform::FileWritten(target)) {
        const std::string message = !status ? status.GetError().message : Trf("Не удалось записать «{}» в выбранную папку", ToUtf8(target.filename()));
        if (error) *error = message;
        notes.Error(Tr(message));
        return false;
    }
    notes.Success(Trf("Экспортировано: {}", ToUtf8(target.filename())));
    return true;
}

bool ExportPdf(Workspace& ws, Session& session, const std::filesystem::path& target, Notifications& notes, std::string* error) {
    const auto fail = [&](const std::string& message) {
        if (error) *error = message;
        notes.Error(Tr(message));
        return false;
    };
    const Expected<drawing::TrueTypeFont>& font = PdfFont();
    if (!font) return fail(font.GetError().message);
    // The views' lines, all of them computed first (a PDF is not drawn half done).
    DrawingState& d = *session.drawing;
    DrawingViews& views = DrawingViews::Of(d);
    views.Finish(ws, d);
    const Status status = drawing::ExportDrawingPdf(d.drawing, target, *font, std::format("BreezeCAD {}", Version()), views.Content(ws, d));
    if (!status) return fail(status.GetError().message);
    if (!platform::FileWritten(target)) {
        const std::string message = Trf("Не удалось записать «{}» в выбранную папку", ToUtf8(target.filename()));
        if (error) *error = message;
        notes.Error(message);
        return false;
    }
    notes.Success(Trf("Экспортировано: {}", ToUtf8(target.filename())));
    return true;
}

} // namespace

Session* Workspace::ActiveTab() {
    if (myActive < 0 || myActive >= static_cast<int>(sessions.size())) return nullptr;
    return sessions[static_cast<std::size_t>(myActive)].get();
}

Session* Workspace::Active() {
    Session* tab = ActiveTab();
    if (tab && tab->assembly)
        if (Session* part = tab->assembly->InPlaceSession()) return part;
    return tab;
}

bool Workspace::IsOpen(const Session* s) const {
    for (const auto& tab : sessions) {
        if (tab.get() == s) return true;
        if (tab->assembly)
            for (const AssemblyState::PartEdit& e : tab->assembly->parts)
                if (e.session.get() == s) return true;
    }
    return false;
}

void Workspace::Activate(int index) {
    if (index < 0 || index >= static_cast<int>(sessions.size())) return;
    myActive = index;
    myShowHome = false;
}

std::string Workspace::NextUntitledName(std::string_view base) const {
    for (int n = 1;; ++n) {
        const std::string name = std::format("{}{}", Tr(std::string(base)), n);
        const bool used = std::any_of(sessions.begin(), sessions.end(), [&](const auto& s) { return s->Title() == name; });
        if (!used) return name;
    }
}

Session& Workspace::NewPart() {
    auto session = std::make_unique<Session>();
    session->untitledName = NextUntitledName();
    sessions.push_back(std::move(session));
    Activate(static_cast<int>(sessions.size()) - 1);
    return *sessions.back();
}

Session& Workspace::NewAssembly() {
    auto session = std::make_unique<Session>();
    session->MakeAssembly();
    session->untitledName = NextUntitledName("Сборка");
    sessions.push_back(std::move(session));
    Activate(static_cast<int>(sessions.size()) - 1);
    return *sessions.back();
}

Session& Workspace::NewDrawing() {
    auto session = std::make_unique<Session>();
    session->MakeDrawing();
    session->untitledName = NextUntitledName("Чертёж");
    sessions.push_back(std::move(session));
    Activate(static_cast<int>(sessions.size()) - 1);
    return *sessions.back();
}

Expected<std::unique_ptr<Session>> Workspace::LoadSession(const std::filesystem::path& file,
                                                          std::vector<std::string>* warnings) {
    Expected<std::string> type = doc::ReadDocumentType(file);
    if (!type) return type.GetError();
    const doc::DocumentTypeInfo* info = doc::DocumentTypeRegistry::Default().Find(*type);
    if (!info || !info->canOpen)
        return Error{std::format("документы вида «{}» эта версия не открывает", info ? info->title : *type)};
    auto session = std::make_unique<Session>();
    if (*type == doc::kDrawingType) {
        drawing::ReadReport report;
        Expected<drawing::Drawing> loaded = drawing::LoadDrawing(file, &report);
        if (!loaded) return loaded.GetError();
        session->MakeDrawing().drawing = std::move(*loaded);
        session->drawing->savedAt = file;
        if (warnings) warnings->insert(warnings->end(), report.warnings.begin(), report.warnings.end());
    } else if (*type == doc::kAssemblyType) {
        Expected<assembly::Assembly> loaded = assembly::LoadAssembly(file, warnings);
        if (!loaded) return loaded.GetError();
        session->MakeAssembly().assembly = std::move(*loaded);
        session->assembly->MarkSaved();
    } else {
        doc::LoadReport report;
        Expected<doc::Document> loaded = doc::LoadBzc(file, &report);
        if (!loaded) return loaded.GetError();
        session->doc = std::move(*loaded);
        if (warnings) warnings->insert(warnings->end(), report.warnings.begin(), report.warnings.end());
    }
    return session;
}

bool Workspace::Open(const std::filesystem::path& file, Notifications& notes, Settings& settings) {
    for (std::size_t i = 0; i < sessions.size(); ++i) {
        if (!sessions[i]->path.empty() && SameFile(sessions[i]->path, file)) {
            Activate(static_cast<int>(i));
            return true;
        }
    }
    // A part some assembly holds edited in memory: two copies must not go on apart.
    const auto copies = CheckPartAccess(*this, notes, file);
    if (!copies) {
        lastOpenError = Tr("деталь правится в открытой сборке: сохраните сборку или закончите правку");
        return false;
    }
    std::vector<std::string> warnings;
    mon::Action("open", ToUtf8(file.filename()));
    const auto loadStart = std::chrono::steady_clock::now();
    Expected<std::unique_ptr<Session>> loaded = LoadSession(file, &warnings);
    mon::Timed("open", "чтение файла (геометрия — потом, в перестроении)",
               std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - loadStart).count());
    lastOpenError.clear();
    if (!loaded) {
        lastOpenError = Tr(loaded.GetError().message);
        log::Warn("Could not open {}: {}", ToUtf8(file), loaded.GetError().message);
        notes.Error(Trf("Не удалось открыть «{}»: {}", ToUtf8(file.filename()), Tr(loaded.GetError().message)));
        settings.RemoveRecent(file);
        return false;
    }
    ReleasePartCopies(*copies);
    (*loaded)->path = file;
    // Its parts as they are now in their folder (Android: fetched again from
    // the projects folder — they may come from a computer).
    if ((*loaded)->assembly)
        for (const assembly::Component& c : (*loaded)->assembly->assembly.components)
            platform::RefreshDocument(assembly::ResolvePartPath(file, c.path));
    sessions.push_back(std::move(*loaded));
    Activate(static_cast<int>(sessions.size()) - 1);
    settings.AddRecent(file);
    for (const auto& w : warnings) notes.Info(Tr(w));
    log::Info("Opened {}", ToUtf8(file));
    return true;
}

std::filesystem::path Workspace::SaveFolder(const Session& session, const Settings& settings) {
    // A saved document stays in its own folder ("Сохранить как"); a new one
    // goes where the last one went, while that folder is still there.
    if (!session.path.empty()) return session.path.parent_path();
    std::error_code ec;
    if (!settings.lastSaveFolder.empty() && std::filesystem::is_directory(settings.lastSaveFolder, ec)) return settings.lastSaveFolder;
    return platform::DocumentsDir();
}

bool Workspace::Save(Session& session, bool saveAs, Notifications& notes, Settings& settings) {
    // A part edited in an assembly is saved with it (into its copy beside it).
    if (session.host) return Save(*session.host, saveAs, notes, settings);
    std::filesystem::path target = session.path;
    if (target.empty() || saveAs) {
        if (const std::string problem = platform::FileDialogProblem(); !problem.empty()) {
            notes.Error(problem);
            return false;
        }
        const doc::DocumentTypeInfo* type = doc::DocumentTypeRegistry::Default().Find(session.DocumentType());
        const std::string ext = type ? type->extension : std::string(".bzc");
        const std::string name = session.assembly ? Tr("Сборка BreezeCAD") : Tr("Деталь BreezeCAD");
        const auto chosen = platform::ShowSaveDialog(Tr("Сохранить документ"), SaveFolder(session, settings) / PathFromUtf8(session.Title() + ext),
                                                     {{name, "*" + ext}}, ext);
        if (!chosen) return false;
        target = *chosen;
    }
    const bool asked = target != session.path;
    const bool saved = SaveTo(session, target, notes, settings);
    if (saved && asked) settings.lastSaveFolder = target.parent_path();
    return saved;
}

bool Workspace::GatherParts(Session& session, const std::filesystem::path& from, const std::filesystem::path& to,
                            Notifications& notes) {
    return !session.assembly || GatherAssemblyParts(session.assembly->assembly, from, to, notes);
}

bool Workspace::SaveTo(Session& session, const std::filesystem::path& requested, Notifications& notes, Settings& settings,
                       std::string* error) {
    // A part edited in an assembly: the assembly is saved, the part with it.
    if (session.host) return SaveTo(*session.host, session.host->path.empty() ? requested : session.host->path, notes, settings, error);
    // One tab owns its open file, including when the target is an alias.
    const auto isOpenElsewhere = [&](const std::filesystem::path& file) {
        for (const auto& other : sessions) {
            if (other.get() == &session || other->path.empty()) continue;
            if (other->path == file || SameFile(other->path, file)) {
                const std::string message = Trf("«{}» открыт в другой вкладке: закройте её или сохраните под другим именем",
                                                ToUtf8(file.filename()));
                if (error) *error = message;
                notes.Error(message);
                return true;
            }
        }
        return false;
    };
    if (isOpenElsewhere(requested)) return false;
    // Android: a projects-folder document whose copy lies apart from the
    // others (made by 0.2.3.x) is saved beside them from now on.
    const std::filesystem::path target = platform::SettledDocument(requested);
    if (target != requested && isOpenElsewhere(target)) return false;
    const auto copies = CheckPartAccess(*this, notes, target);
    if (!copies) {
        if (error) *error = Tr("деталь правится в открытой сборке: сохраните сборку или закончите правку");
        return false;
    }
#if defined(BZ_MOBILE)
    // The local copy of a document lives in the app's cache, which the system
    // may clear while the app is away: its folder made again.
    if (platform::mobile::IsImported(target)) {
        std::error_code ec;
        std::filesystem::create_directories(target.parent_path(), ec);
    }
#endif
    // The picture for the file manager, while the document is on the screen.
    std::vector<std::uint8_t> preview;
    // The picture of the 3D view; a drawing has none yet (its sheet comes later).
    if (previewMaker && ActiveTab() == &session && !session.drawing) preview = previewMaker();
    const Status status = session.assembly ? SaveAssemblyWithParts(session, target, kGenerator, preview, notes)
                                           : session.WriteFile(target, kGenerator, preview);
    if (!status) {
        if (error) *error = status.GetError().message;
        notes.Error(Trf("Не удалось сохранить: {}", Tr(status.GetError().message)));
        return false;
    }
    // Only a committed local write supersedes a clean in-place session and its undo data.
    ReleasePartCopies(*copies);
    // Assembly saves publish to the provider before adopting the new paths.
    // Other documents keep the local path for a write-back retry.
    session.path = target;
    if (!session.assembly && !platform::FileWritten(target)) {
        const std::string message = Trf("Не удалось записать «{}» в папку проектов: документ НЕ сохранён. "
                                        "Изменения не потеряны — документ открыт, сохраните его ещё раз",
                                        ToUtf8(target.filename()));
        if (error) *error = message;
        notes.Error(message);
        log::Error("Saved {} locally, but could not write it to its document", ToUtf8(target));
        return false;
    }
    session.MarkSaved();
    session.unsavedSince = -1.0;
    settings.AddRecent(target);
    notes.Success(Trf("Сохранено: {}", ToUtf8(target.filename())));
    log::Info("Saved {}", ToUtf8(target));
    return true;
}

bool Workspace::Export(Session& session, ExportFormat format, Notifications& notes) {
    struct Info {
        const char* name;
        const char* pattern;
        const char* ext;
    };
    const Info info = format == ExportFormat::Step ? Info{"STEP AP214", "*.step", ".step"}
                    : format == ExportFormat::Stl  ? Info{"STL", "*.stl", ".stl"}
                    : format == ExportFormat::Pdf  ? Info{"PDF", "*.pdf", ".pdf"}
                    : format == ExportFormat::Dxf  ? Info{"DXF", "*.dxf", ".dxf"}
                                                   : Info{Tr("3MF для 3D-печати"), "*.3mf", ".3mf"};
    if (const std::string empty = NothingToExport(session, format); !empty.empty()) {
        notes.Info(Tr(empty));
        return false;
    }
    if (const std::string problem = platform::FileDialogProblem(); !problem.empty()) {
        notes.Error(problem);
        return false;
    }
    const std::filesystem::path folder = session.path.empty() ? platform::DocumentsDir() : session.path.parent_path();
    const auto chosen = platform::ShowSaveDialog(Trf("Экспорт в {}", info.name),
                                                 folder / PathFromUtf8(session.Title() + info.ext), {{info.name, info.pattern}}, info.ext);
    if (!chosen) return false;
    return ExportTo(session, format, *chosen, notes);
}

bool Workspace::ExportTo(Session& session, ExportFormat format, const std::filesystem::path& target, Notifications& notes,
                         std::string* error) {
    if (const std::string empty = NothingToExport(session, format); !empty.empty()) {
        if (error) *error = empty;
        notes.Info(Tr(empty));
        return false;
    }
    if (format == ExportFormat::Pdf) return ExportPdf(*this, session, target, notes, error);
    if (format == ExportFormat::Dxf) return ExportDxf(*this, session, target, notes, error);
    // A long export (a threaded part as STEP on a phone) is work, not a hang: no hang
    // report, and on Android the watchdog does not offer to close the app meanwhile.
    const mon::Waiting waiting;
#if defined(BZ_MOBILE)
    struct Busy {
        Busy() { platform::mobile::SetWatchdogState("wait"); }
        ~Busy() { platform::mobile::SetWatchdogState("fg"); }
    } busy;
#endif
    session.RebuildNow();   // a rebuild may still be under way in slices
    std::optional<kernel::Model> real;
    if (const Status prepared = PrepareExportModel(session, real); !prepared) {
        if (error) *error = prepared.GetError().message;
        notes.Error(prepared.GetError().message);
        return false;
    }
    const kernel::Model& model = real ? *real : session.model;
    const Status status = format == ExportFormat::Step ? model.ExportStep(target)
                        : format == ExportFormat::Stl  ? model.ExportStl(target)
                                                       : model.Export3mf(target);
    if (!status) {
        if (error) *error = status.GetError().message;
        notes.Error(Tr(status.GetError().message));
        return false;
    }
    if (!platform::FileWritten(target)) {
        const std::string message = Trf("Не удалось записать «{}» в выбранную папку", ToUtf8(target.filename()));
        if (error) *error = message;
        notes.Error(message);
        return false;
    }
    notes.Success(Trf("Экспортировано: {}", ToUtf8(target.filename())));
    return true;
}

void Workspace::Close(int index) {
    if (index < 0 || index >= static_cast<int>(sessions.size())) return;
    sessions.erase(sessions.begin() + index);
    if (sessions.empty()) {
        myActive = -1;
        myShowHome = true;
    } else {
        myActive = std::clamp(myActive > index ? myActive - 1 : myActive, 0, static_cast<int>(sessions.size()) - 1);
    }
}

} // namespace bz::app
