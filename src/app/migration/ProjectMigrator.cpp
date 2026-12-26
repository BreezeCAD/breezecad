#include "app/migration/ProjectMigrator.h"

#include "assembly/AssemblyFile.h"
#include "assembly/Handoff.h"
#include "assembly/ProjectPack.h"
#include "core/I18n.h"
#include "core/PathText.h"
#include "core/Version.h"
#include "document/BzcFile.h"
#include "document/DocumentTypes.h"
#include "drawing/DrawingFile.h"
#include "drawing/DrawingView.h"
#include "drawing/Specification.h"
#include "kernel/AssemblyModel.h"
#include "kernel/ThreadMigration.h"

#include <Standard_Failure.hxx>
#include <miniz.h>

#include <algorithm>
#include <array>
#include <csignal>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <stdexcept>

#if defined(_WIN32)
#include <windows.h>
#elif defined(__linux__)
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/syscall.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <stdio.h>
#endif

namespace bz::app::migration {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

template<class T>
T Take(Expected<T> value) {
    if (!value) throw std::runtime_error(value.GetError().message);
    return std::move(*value);
}

struct File {
    fs::path source, relative;
    std::string sha;
    doc::BzcArchive archive;
    Json recipe;
    std::vector<std::uint8_t> preview;
};

std::string Bytes(const fs::path& path) {
    Require(fs::is_regular_file(path), Trf("Нет файла {}", ToUtf8(path)));
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    const auto size = in.tellg();
    Require(size > 0, Trf("Не удалось прочитать {}", ToUtf8(path)));
    std::string bytes(static_cast<std::size_t>(size), '\0');
    in.seekg(0);
    in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    Require(in.good(), Trf("Ошибка чтения {}", ToUtf8(path)));
    return bytes;
}

std::string Hash(const fs::path& path) { return assembly::handoff::Sha256Hex(Bytes(path)); }

Json Parse(std::string_view text) {
    std::vector<std::set<std::string>> keys;
    return Json::parse(text, [&](int, Json::parse_event_t event, Json& value) {
        if (event == Json::parse_event_t::object_start) keys.emplace_back();
        if (event == Json::parse_event_t::key)
            Require(keys.back().insert(value.get<std::string>()).second, Tr("Повтор ключа в рецепте"));
        if (event == Json::parse_event_t::object_end) keys.pop_back();
        return true;
    });
}

// ReadBzcArchive tolerates a broken picture and ignores unknown ZIP members.
// A migration may never silently lose them or pick one of two recipes.
bool CheckMembers(const std::string& bytes, const doc::BzcArchive& archive) {
    mz_zip_archive zip{};
    Require(mz_zip_reader_init_mem(&zip, bytes.data(), bytes.size(), 0) != 0, Tr("Повреждён ZIP"));
    struct Close {
        mz_zip_archive* zip;
        ~Close() { mz_zip_reader_end(zip); }
    } close{&zip};
    std::set<std::string> names;
    for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&zip); ++i) {
        mz_zip_archive_file_stat stat{};
        Require(mz_zip_reader_file_stat(&zip, i, &stat) != 0, Tr("Повреждена запись ZIP"));
        const std::string name = stat.m_filename;
        Require(names.insert(name).second, Trf("Повтор записи {}", name));
        Require(name == "manifest.json" || name == "document.json" || name == "preview.png" ||
                (name.starts_with("pictures/") && archive.pictures.contains(name.substr(9))),
                Trf("Неизвестная или повреждённая запись {}", name));
        if (name == "manifest.json") {
            std::string raw(static_cast<std::size_t>(stat.m_uncomp_size), '\0');
            Require(mz_zip_reader_extract_to_mem(&zip, i, raw.data(), raw.size(), 0) != 0, Tr("Ошибка manifest.json"));
            const auto manifest = Parse(raw);
            Require(manifest.contains("documentType"), Tr("В manifest.json отсутствует тип документа"));
            for (const auto& [key, value] : manifest.items()) {
                const bool valid = (key == "format" && value == "bzc") ||
                    (key == "formatVersion" && value.is_number_integer() && value == doc::kBzcFormatVersion) ||
                    (key == "documentType" && value == archive.documentType) ||
                    ((key == "generator" || key == "kernel" || key == "modified") && value.is_string()) ||
                    (key == "internalUnits" && value == Json{{"length", "mm"}, {"angle", "rad"}}) ||
                    (key == "content" && value == Json{{"document", "document.json"}});
                Require(valid, Trf("Неподдерживаемое поле manifest.json — {}", key));
            }
        }
    }
    Require(names.contains("manifest.json") && names.contains("document.json"), Tr("Неполный архив"));
    return names.contains("preview.png");
}

File Read(const fs::path& source, const fs::path& relative, std::string_view type) {
    const auto bytes = Bytes(source);
    File f{source, relative, assembly::handoff::Sha256Hex(bytes), Take(doc::ReadBzcArchive(source)), {}, {}};
    Require(f.sha == Hash(source), Trf("Файл изменился при чтении {}", ToUtf8(source)));
    if (CheckMembers(bytes, f.archive)) f.preview = Take(doc::ReadBzcPreview(source));
    Require(f.archive.documentType == type && f.archive.formatVersion == doc::kBzcFormatVersion,
            Trf("Неподдерживаемый тип или версия архива {}", ToUtf8(source)));
    f.recipe = Parse(f.archive.documentJson);
    return f;
}

struct Rule {
    const char* id;
    int version;
    std::string_view featureType;
    const char* marker;
    const char* target;
    Expected<kernel::ThreadMeasure> (*measure)(std::string_view);
};

constexpr std::array rules{Rule{"thread.m8.metric60", 2, doc::ThreadFeature::kType, "profile", "metric60", kernel::MeasureM8}};

std::map<fs::path, std::string> DrawingIndex(const fs::path& root, const fs::path& skip = {}) {
    std::map<fs::path, std::string> result;
    for (auto it = fs::recursive_directory_iterator(root); it != fs::recursive_directory_iterator{}; ++it) {
        if (it->path() == skip) {
            it.disable_recursion_pending();
            continue;
        }
        auto ext = ToUtf8(it->path().extension());
        std::ranges::transform(ext, ext.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (ext != ".bzd") continue;
        Require(!it->is_symlink(), Tr("Ссылка на чертёж требует ручной проверки"));
        result.emplace(it->path(), Hash(it->path()));
    }
    return result;
}

struct Plan {
    File main;
    assembly::Assembly model;
    std::vector<File> parts, drawings;
    std::map<fs::path, fs::path> targets;
    bool changed = false;
    std::map<fs::path, std::string> drawingIndex;

    void CheckSources() const {
        const auto check = [](const File& f) {
            Require(Hash(f.source) == f.sha, Trf("Исходник изменился {}", ToUtf8(f.source)));
        };
        check(main);
        for (const auto& f : parts) check(f);
        for (const auto& f : drawings) check(f);
    }
};

void Record(Json& report, const File& f) {
    report["files"].push_back({{"path", ToUtf8(f.source)}, {"relative", ToUtf8(f.relative)}, {"sha256", f.sha}});
}

void InspectDrawing(Plan& plan, File f, Json& report) {
    drawing::ReadReport read;
    auto d = Take(drawing::FromJson(f.archive.documentJson, &read));
    Require(read.warnings.empty() && Json::parse(drawing::ToJson(d)) == f.recipe,
            Trf("Чертёж не читается без потерь {}", ToUtf8(f.source)));
    std::set<ObjectId> ids, models, assemblies;
    std::size_t linked = 0;
    for (std::size_t i = 0; i < d.models.size(); ++i) {
        const auto& ref = d.models[i];
        Require(ref.id && ids.insert(ref.id).second && !ref.path.empty(), Tr("Повреждена ссылка чертежа"));
        models.insert(ref.id);
        const auto path = fs::weakly_canonical(assembly::ResolvePartPath(f.source, ref.path));
        const auto target = plan.targets.find(path);
        if (target == plan.targets.end()) continue;
        ++linked;
        if (path == plan.main.source) assemblies.insert(ref.id);
        f.recipe["models"][i]["path"] = assembly::RelativePartPath(f.relative, target->second);
    }
    if (!linked) return;
    Require(linked == models.size(), Trf("Чертёж ссылается на модель вне проекта {}", ToUtf8(f.source)));
    for (const auto& sheet : d.sheets) {
        Require(sheet.id && ids.insert(sheet.id).second && sheet.annotations.empty() && sheet.extra.empty(),
                Tr("Нельзя подтвердить привязки листа или аннотаций"));
        if (sheet.kind == drawing::SheetKind::Specification)
            Require(assemblies.contains(sheet.model), Tr("Потеряна ссылка спецификации на сборку"));
        else Require(!sheet.model || models.contains(sheet.model), Tr("Потеряна модель листа"));
        for (const auto& item : sheet.views) {
            const auto view = drawing::ReadView(item);
            Require(view && ids.insert(view->id).second && models.contains(view->model) && !view->section && !view->parent,
                    Tr("Не подтверждена ссылка вида чертежа"));
        }
    }
    Record(report, f);
    plan.drawings.push_back(std::move(f));
}

// Analyse the proposed pair even for a dry run or a repeat migration.
// Keep both documents and models alive for the lifetime of AssemblyModel.
void VerifyProposed(const Plan& plan) {
    auto copy = Take(assembly::AssemblyFromJson(plan.main.recipe.dump()));
    std::array<doc::Document, 2> docs;
    std::array<kernel::Model, 2> models;
    kernel::AssemblyModel rebuilt;
    for (std::size_t i = 0; i < plan.parts.size(); ++i) {
        const auto& file = plan.parts[i];
        docs[i] = Take(doc::DocumentFromJson(file.recipe.dump()));
        models[i].Rebuild(docs[i]);
        for (const auto& feature : docs[i].Features())
            Require(feature->status.state == doc::FeatureState::Ok, Trf("Ошибка операции {}", feature->id.value));
        rebuilt.UsePartInMemory(plan.main.source.parent_path() / file.relative, &docs[i], &models[i]);
    }
    std::vector<std::string> warnings;
    rebuilt.Update(copy, plan.main.source, &warnings);
    Require(warnings.empty(), warnings.empty() ? "" : warnings.front());
    if (const auto valid = kernel::VerifyThreadAssembly(rebuilt.Shown(), copy.components.size()); !valid)
        throw std::runtime_error(valid.GetError().message);
}

void Inspect(Plan& plan, Json& report) {
    Record(report, plan.main);
    const auto& path = plan.main.source;
    plan.targets.emplace(path, path.filename());
    std::vector<std::string> warnings;
    plan.model = Take(assembly::AssemblyFromJson(plan.main.archive.documentJson, &warnings));
    Require(warnings.empty(), warnings.empty() ? "" : warnings.front());
    Require(Json::parse(assembly::AssemblyToJson(plan.model)) == plan.main.recipe, Tr("Сборка не читается без потерь"));
    Require(plan.model.look.faces.empty(), Tr("Не подтверждена привязка оформления грани сборки"));
    Require(plan.model.constraints.empty() && plan.model.patterns.empty(), Tr("Требуется проверка сопряжений или массива"));
    std::set<fs::path> names{path.filename()};
    std::map<fs::path, std::string> rawPaths;
    for (std::size_t i = 0; i < plan.model.components.size(); ++i) {
        const auto& component = plan.model.components[i];
        Require(component.visible && component.path.find('\0') == std::string::npos, Tr("Скрытый компонент или неверный путь"));
        const auto original = assembly::ResolvePartPath(path, component.path);
        Require(fs::is_regular_file(original), Trf("Отсутствует деталь {}", ToUtf8(original)));
        const auto source = fs::canonical(original);
        const auto [raw, inserted] = rawPaths.emplace(source, component.path);
        Require(inserted || raw->second == component.path, Tr("Разные ссылки на одну деталь изменят группировку спецификации"));
        Require(source != path, Tr("Сборка ссылается на себя"));
        if (!plan.targets.contains(source)) {
            const auto relative = assembly::SafeArchivePath(component.path) ? PathFromUtf8(component.path) : source.filename();
            Require(names.insert(relative).second, Trf("Конфликт имён {}", ToUtf8(relative)));
            plan.targets.emplace(source, relative);
            plan.parts.push_back(Read(source, relative, doc::kPartType));
            Record(report, plan.parts.back());
        }
        const auto dest = assembly::RelativePartPath(path.filename(), plan.targets.at(source));
        Require(drawing::SectionOf({.path = component.path}) == drawing::SectionOf({.path = dest}),
                Tr("Изменится раздел спецификации"));
        plan.main.recipe["components"][i]["path"] = dest;
    }
    Require(plan.parts.size() == 2, Tr("Ожидались две разные детали пары M8"));
    plan.drawingIndex = DrawingIndex(path.parent_path());
    for (const auto& [location, sha] : plan.drawingIndex) {
        auto file = Read(location, location.lexically_relative(path.parent_path()), doc::kDrawingType);
        Require(file.sha == sha, Tr("Чертёж изменился во время анализа"));
        InspectDrawing(plan, std::move(file), report);
    }

    const Rule* selected = nullptr;
    for (const auto& candidate : rules) {
        const auto accepts = [&](const File& f) {
            const auto& features = f.recipe.at("features");
            return features.is_array() && !features.empty() &&
                   features.back().at("type").get<std::string>() == candidate.featureType;
        };
        if (!std::ranges::all_of(plan.parts, accepts)) continue;
        Require(!selected, Tr("Подходит несколько правил миграции"));
        selected = &candidate;
    }
    Require(selected != nullptr, Tr("Нет правила для этой пары операций"));
    const Rule& rule = *selected;
    std::set<bool> sides, profiles;
    for (auto& f : plan.parts) {
        report["checking"] = ToUtf8(f.source);
        const auto before = Take(rule.measure(f.archive.documentJson));
        sides.insert(before.external);
        profiles.insert(before.legacy);
        if (before.legacy) f.recipe.at("features").back()[rule.marker] = rule.target;
        const auto after = before.legacy ? Take(rule.measure(f.recipe.dump())) : before;
        Require(!after.legacy && before.external == after.external && before.feature == after.feature &&
                std::abs(before.length - after.length) < 1e-7, Tr("После перестроения изменилась посадка резьбы"));
        report["operations"].push_back({{"rule", rule.id}, {"version", rule.version}, {"path", ToUtf8(f.source)},
            {"from", before.legacy ? "legacy" : rule.target}, {"to", rule.target},
            {"feature", before.feature.value}, {"external", before.external}, {"leftHanded", false},
            {"size_mm", 8}, {"pitch_mm", 1.25}, {"length_mm", before.length}, {"change", before.legacy},
            {"before_mm3", before.volume}, {"after_mm3", after.volume}});
    }
    report.erase("checking");
    Require(sides.size() == 2 && profiles.size() == 1, Tr("Нужны наружная и внутренняя резьба с одинаковым профилем"));
    VerifyProposed(plan);
    plan.changed = *profiles.begin();
    report["changes"] = plan.changed ? 2 : 0;
    plan.CheckSources();
    report["verified"] = {"recipes", "unique_cylinders", "brep", "volumes", "assembly_common", "source_sha256"};
}

struct Stage {
    fs::path dir;
    fs::path& leftover;

    explicit Stage(const fs::path& parent, fs::path& cleanup) : leftover(cleanup) {
        auto candidate = parent / (".bz-migrate-" + std::to_string(std::random_device{}()));
        Require(fs::create_directory(candidate), Tr("Не создана временная папка"));
        dir = std::move(candidate);
    }
    ~Stage() {
        std::error_code ec;
        if (dir.empty()) return;
        fs::remove_all(dir, ec);
        if (ec) leftover = std::move(dir);
    }

    // Checking for existence then calling filesystem::rename would replace
    // an empty directory created by another writer in the meantime.
    void Publish(const fs::path& target) {
#if defined(_WIN32)
        const bool ok = MoveFileW(dir.c_str(), target.c_str()) != 0;
#elif defined(__linux__) && defined(SYS_renameat2)
        const bool ok = syscall(SYS_renameat2, AT_FDCWD, dir.c_str(), AT_FDCWD, target.c_str(), RENAME_NOREPLACE) == 0;
#elif defined(__APPLE__)
        const bool ok = renamex_np(dir.c_str(), target.c_str(), RENAME_EXCL) == 0;
#else
        const bool ok = false;
#endif
        Require(ok, Trf("Нельзя атомарно создать папку без замены {}", ToUtf8(target)));
        dir.clear();
    }
};

void Write(const File& file, const fs::path& folder) {
    const auto path = folder / file.relative;
    fs::create_directories(path.parent_path());
    const auto result = doc::WriteBzcArchive(path, file.archive.documentType, std::string("BreezeCAD ") + Version(),
        kernel::GeometryKernelVersion(), file.recipe.dump(1, '\t'), file.archive.pictures,
        file.preview);
    if (!result) throw std::runtime_error(result.GetError().message);
    const auto reopened = Read(path, file.relative, file.archive.documentType);
    Require(reopened.recipe == file.recipe && reopened.archive.pictures == file.archive.pictures &&
            reopened.preview == file.preview,
            Trf("Не совпали данные после записи {}", ToUtf8(path)));
}

struct Cancelled {};

void Copy(const Plan& plan, const fs::path& destination, const std::function<bool()>& cancelled,
          fs::path& leftover) {
    const auto check = [&] { if (cancelled && cancelled()) throw Cancelled{}; };
    check();
    Require(!destination.filename().empty() && destination.filename() != "." && destination.filename() != "..",
            Tr("Укажите имя новой папки"));
    const auto target = fs::canonical(fs::absolute(destination).parent_path()) / destination.filename();
    Require(fs::symlink_status(target).type() == fs::file_type::not_found, Tr("Папка назначения уже существует"));
    Stage stage(target.parent_path(), leftover);
    fs::permissions(stage.dir, fs::perms::owner_all, fs::perm_options::replace);
    const auto main = stage.dir / plan.main.relative;
    auto assemblyCopy = plan.model;
    std::size_t next = 0;
    assembly::PartFolder folder;
    folder.newFile = [&](const std::string&) {
        const auto name = stage.dir / plan.parts.at(next++).relative;
        fs::create_directories(name.parent_path());
        Require(!fs::exists(name), Tr("Конфликт имён деталей"));
        return name;
    };
    const auto gathered = assembly::GatherParts(assemblyCopy, plan.main.source, main, folder);
    Require(gathered.ok && gathered.problems.empty() && next == plan.parts.size(),
            gathered.problems.empty() ? Tr("Не удалось собрать детали") : gathered.problems.front());
    Require(Json::parse(assembly::AssemblyToJson(assemblyCopy)) == plan.main.recipe, Tr("Пути деталей не совпали с планом"));
    for (const auto& file : plan.parts) {
        check();
        Require(Hash(stage.dir / file.relative) == file.sha, Tr("Копия детали отличается от источника"));
        Write(file, stage.dir);
    }
    Write(plan.main, stage.dir);
    for (const auto& f : plan.drawings) {
        check();
        Write(f, stage.dir);
        const auto path = stage.dir / f.relative;
        const auto drawing = Take(drawing::LoadDrawing(path));
        for (const auto& model : drawing.models) {
            const auto part = assembly::ResolvePartPath(path, model.path);
            Require(assembly::LiesWith(main, part, true) && fs::is_regular_file(part), Tr("Потеряна модель чертежа"));
        }
    }
    check();
    std::vector<std::string> warnings;
    auto reopened = Take(assembly::LoadAssembly(main, &warnings));
    kernel::AssemblyModel rebuilt;
    rebuilt.SetParallelPartLoad(false);
    rebuilt.Update(reopened, main, &warnings);
    Require(warnings.empty(), warnings.empty() ? "" : warnings.front());
    Require(Json::parse(assembly::AssemblyToJson(reopened)) == plan.main.recipe, Tr("Изменились компоненты сборки"));
    for (const auto& c : reopened.components) {
        const auto* part = rebuilt.PartOf(c.id);
        Require(part && assembly::LiesWith(main, assembly::ResolvePartPath(main, c.path), true),
                Trf("Потерян компонент {}", c.id.value));
        for (const auto& feature : part->Features())
            Require(feature->status.state == doc::FeatureState::Ok, Trf("Ошибка компонента {}", c.id.value));
    }
    check();
    if (const auto valid = kernel::VerifyThreadAssembly(rebuilt.Shown(), reopened.components.size()); !valid)
        throw std::runtime_error(valid.GetError().message);
    Require(DrawingIndex(plan.main.source.parent_path(), stage.dir) == plan.drawingIndex,
            Tr("Состав чертежей изменился во время миграции"));
    plan.CheckSources();
    check();
    stage.Publish(target);
}

volatile std::sig_atomic_t interrupted = 0;
void Interrupt(int) { interrupted = 1; }

} // namespace

Json Run(const fs::path& project, const std::optional<fs::path>& destination, const std::function<bool()>& cancelled,
         const Json* reviewedFiles) {
    Json report{{"ok", false}, {"published", false}, {"changes", 0}, {"files", Json::array()},
                {"operations", Json::array()}, {"warnings", Json::array()}};
    fs::path leftover;
    try {
        Plan plan;
        Require(!fs::is_symlink(project), Tr("Выберите исходную сборку напрямую"));
        const auto source = fs::canonical(project);
        plan.main = Read(source, source.filename(), doc::kAssemblyType);
        Inspect(plan, report);
        if (cancelled && cancelled()) throw Cancelled{};
        if (reviewedFiles && report.at("files") != *reviewedFiles) {
            report["reason"] = "source_changed";
            throw std::runtime_error(Tr("После анализа исходные файлы изменились. Повторите анализ."));
        }
        if (destination && plan.changed) {
            Copy(plan, *destination, cancelled, leftover);
            report["published"] = true;
        }
        report["ok"] = true;
    } catch (const Cancelled&) {
        report["reason"] = "cancelled";
        report["error"] = Tr("Миграция прервана");
    } catch (const Standard_Failure& failure) {
        report["error"] = Trf("Ошибка геометрического ядра — {}", failure.GetMessageString());
    } catch (const std::exception& failure) {
        report["error"] = failure.what();
    }
    if (!leftover.empty()) {
        report["warnings"].push_back(Trf("Не удалось удалить временную папку {}", ToUtf8(leftover)));
        report["cleanupPath"] = ToUtf8(leftover);
    }
    return report;
}

int Command(const std::vector<fs::path>& args) {
    const bool analyze = args.front() == "--project-analyze";
    if (args.size() != (analyze ? 2u : 3u)) {
        std::puts(R"({"ok":false,"error":"--project-analyze PROJECT | --project-migrate PROJECT NEW_DIRECTORY"})");
        return 2;
    }
    std::signal(SIGINT, Interrupt);
    std::signal(SIGTERM, Interrupt);
    const auto report = Run(args[1], analyze ? std::nullopt : std::optional{args[2]}, [] { return interrupted != 0; });
    std::puts(report.dump(-1, ' ', false, Json::error_handler_t::replace).c_str());
    return report.at("ok").get<bool>() ? 0 : 1;
}

} // namespace bz::app::migration
