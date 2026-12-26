#include "app/migration/MigrationDialog.h"

#include "app/AppContext.h"
#include "app/Format.h"
#include "app/Operations.h"
#include "app/migration/ProjectMigrator.h"
#include "core/I18n.h"
#include "core/PathText.h"
#include "platform/FileDialogs.h"
#include "platform/Launch.h"

#include <imgui_stdlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <memory>

namespace bz::app {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

enum class Step { Analyze, Report, Folder, Copy, Done, Current, Failed };

struct Job {
    std::atomic_bool cancel{false};
    Json result;
};

} // namespace

struct MigrationState {
    fs::path source, parent, target;
    std::string name, error;
    Step step = Step::Analyze;
    Json report;
    std::shared_ptr<Job> job;
    std::future<void> work;

    ~MigrationState() {
        if (job) job->cancel = true;
        // The async future joins before the job goes away.
    }
};

bool MigrationBusy(const ShellState& shell) {
    return shell.migration && shell.migration->work.valid();
}

namespace {

void Fail(MigrationState& d, std::string why) {
    d.error = std::move(why);
    d.step = Step::Failed;
}

bool Saved(AppContext& app, MigrationState& d) {
    const auto* active = app.workspace.ActiveTab();
    if (!active || !active->assembly || active->path.empty() || active->path != d.source || active->IsModified()) {
        Fail(d, Tr("Сохраните сборку и её детали перед обновлением."));
        return false;
    }
    if (!d.report.contains("files")) return true;
    for (const auto& file : d.report.at("files")) {
        const auto path = PathFromUtf8(file.at("path").get<std::string>());
        for (const auto& tab : app.workspace.sessions) {
            bool dirty = !tab->path.empty() && SameFile(tab->path, path) && tab->IsModified();
            if (tab->assembly)
                if (auto* part = tab->assembly->EditOf(path); part && !part->unused && part->session)
                    dirty |= part->session->IsModified();
            if (dirty) {
                Fail(d, Trf("Сохраните изменения в документе «{}» и повторите анализ.", ToUtf8(path)));
                return false;
            }
        }
    }
    return true;
}

void Launch(AppContext& app, MigrationState& d, bool copy) {
    if (!copy) d.report = nullptr;
    if (!Saved(app, d)) return;
    d.error.clear();
    d.step = copy ? Step::Copy : Step::Analyze;
    try {
        d.job = std::make_shared<Job>();
        const std::optional<fs::path> output = copy ? std::optional{d.target} : std::nullopt;
        auto task = i18n::WithWorkerLanguage([job = d.job, source = d.source, output,
                                              files = copy ? d.report.at("files") : Json{}] {
            job->result = migration::Run(source, output, [&] { return job->cancel.load(); }, output ? &files : nullptr);
        });
        d.work = std::async(std::launch::async, std::move(task));
    } catch (const std::exception& e) {
        Fail(d, e.what());
    }
}

void Collect(AppContext& app, MigrationState& d) {
    if (!d.work.valid() || d.work.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    try {
        d.work.get();
        d.report = std::move(d.job->result);
        if (!d.report.at("ok").get<bool>()) {
            Fail(d, d.report.at("error").get<std::string>());
        } else if (d.report.at("published").get<bool>()) {
            d.step = Step::Done;
        } else if (Saved(app, d)) {
            d.step = d.report.at("changes") == 0 ? Step::Current : Step::Report;
        }
    } catch (const std::exception& e) {
        Fail(d, e.what());
    }
}

void Text(const std::string& value) {
    ImGui::TextWrapped("%s", value.c_str());
}

void Report(const Json& report) {
    const auto& files = report.at("files");
    const auto& ops = report.at("operations");
    Text(Trf("Деталей — {}  ·  Связанных чертежей — {}", ops.size(), files.size() - ops.size() - 1));
    Text(Tr("В копии изменится профиль двух резьб M8×1,25. Размеры и положения компонентов сохранятся."));
    if (ImGui::BeginTable("##threads", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
        ImGui::TableSetupColumn(Tr("Деталь"));
        ImGui::TableSetupColumn(Tr("Резьба"), ImGuiTableColumnFlags_WidthStretch, 1.4f);
        ImGui::TableSetupColumn(Tr("Длина, мм"));
        ImGui::TableSetupColumn(Tr("Было, мм³"));
        ImGui::TableSetupColumn(Tr("Станет, мм³"));
        ImGui::TableHeadersRow();
        for (const auto& op : ops) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            Text(ToUtf8(PathFromUtf8(op.at("path").get<std::string>()).filename()));
            ImGui::TableNextColumn();
            Text(Trf("{} · №{}", op.at("external").get<bool>() ? Tr("Наружная") : Tr("Внутренняя"),
                     op.at("feature").get<std::uint64_t>()));
            for (const char* key : {"length_mm", "before_mm3", "after_mm3"}) {
                ImGui::TableNextColumn();
                Text(FormatNumber(op.at(key).get<double>()));
            }
        }
        ImGui::EndTable();
    }
    Text(Tr("Пересечений нет. Чертежи проверены в папке сборки и её подпапках. Внешние чертежи сюда не входят."));
    if (ImGui::CollapsingHeader(Tr("Файлы, ссылки и контрольные суммы"))) {
        for (const auto& f : files) {
            Text(Trf("{} → {}", f.at("path").get<std::string>(), f.at("relative").get<std::string>()));
            Text(Trf("SHA-256  {}", f.at("sha256").get<std::string>()));
            ImGui::Spacing();
        }
    }
    const auto& rule = ops.front();
    if (ImGui::CollapsingHeader(Trf("Правило {} · версия {}", rule.at("rule").get<std::string>(),
                                  rule.at("version").get<int>()).c_str()))
        Text(Tr("У обеих операций старый V-профиль сменится на metric60. Сверены идентификаторы, грани, тела и объёмы."));
}

void Choose(MigrationState& d) {
    if (auto folder = platform::ShowFolderDialog(Tr("Выберите папку для новой копии"), d.parent)) {
        d.parent = *folder;
        d.step = Step::Folder;
    } else if (auto problem = platform::FileDialogProblem(); !problem.empty()) {
        Fail(d, Tr(problem));
    }
}

bool Folder(ui::Ui& ui, MigrationState& d) {
    Text(Tr("Новая копия"));
    if (ui::SecondaryButton(ui, "##migrate-change", Tr("Изменить…"), nullptr, ui.S(120, 30))) Choose(d);
    ImGui::SameLine();
    Text(ToUtf8(d.parent));
    ImGui::TextUnformatted(Tr("Имя новой папки"));
    ImGui::SetNextItemWidth(-1);
    ImGui::InputText("##migrate-name", &d.name);
    if (d.name.empty() || d.name.find_first_of("\\/:*?\"<>|") != std::string::npos ||
        d.name.back() == '.' || d.name.back() == ' ') {
        Text(Tr("Введите имя одной папки без разделителей пути, точки или пробела в конце."));
        return false;
    }
    d.target = d.parent / PathFromUtf8(d.name);
    Text(Trf("Сборка  {}", ToUtf8(d.target / d.source.filename())));
    std::error_code ec;
    if (fs::symlink_status(d.target, ec).type() != fs::file_type::not_found) {
        Text(Tr("Папка уже существует или недоступна. Выберите другое имя."));
        return false;
    }
    Text(Tr("Исходные файлы останутся на месте."));
    return true;
}

} // namespace

void StartMigration(AppContext& app) {
    if (app.shell.migration) return;
    auto* active = app.workspace.ActiveTab();
    if (!active || !active->assembly) return;
    if (active->path.empty() || active->IsModified()) {
        app.notes.Error(Tr("Сохраните сборку и её детали перед обновлением."));
        return;
    }
    auto& d = *(app.shell.migration = std::make_shared<MigrationState>());
    d.source = active->path;
    d.parent = d.source.parent_path();
    d.name = Trf("{} — обновлённый", ToUtf8(d.source.stem()));
    Launch(app, d, false);
}

void DrawMigration(AppContext& app) {
    if (!app.shell.migration) return;
    auto& d = *app.shell.migration;
    if (app.shell.quitRequested && d.work.valid()) {
        d.job->cancel = true;
        Collect(app, d);
        // A publish may have won the race. Keep the outcome or a cleanup warning visible.
        if (!d.work.valid() && (d.step == Step::Done || d.report.contains("cleanupPath")))
            app.shell.quitRequested = false;
    } else {
        Collect(app, d);
    }
    auto& ui = app.ui;
    const auto display = ImGui::GetIO().DisplaySize;
    const auto id = "##project-migration";
    if (!ImGui::IsPopupOpen(id)) ImGui::OpenPopup(id);
    ImGui::SetNextWindowPos({display.x / 2, display.y / 2}, ImGuiCond_Always, {0.5f, 0.5f});
    ImGui::SetNextWindowSize({std::min(ui.S(740), display.x - ui.S(24)), std::min(ui.S(420), display.y - ui.S(24))});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ui.S(24, 22));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, ui.S(14));
    const bool visible = ImGui::BeginPopupModal(id, nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar(2);
    if (!visible) return;

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ui.S(8, 10));
    {
        ui::FontScope font(ui.fonts.title);
        ImGui::TextUnformatted(Tr("Обновить проект до актуальной версии"));
    }
    ImGui::Separator();
    const auto step = d.step;
    const bool busy = MigrationBusy(app.shell);
    bool canCopy = false;
    ImGui::PushID(static_cast<int>(step));
    if (ImGui::BeginChild("##details", {0, -ui.S(60)})) {
        ImGui::TextColored(ui::ToVec4(ui.C().textSecondary), "%s", ToUtf8(d.source.filename()).c_str());
        if (busy) {
            Text(d.job->cancel ? Tr("Ожидание остановки…") :
                 step == Step::Analyze ? Tr("Проверяем файлы, резьбы и пересечения…") :
                                         Tr("Повторно проверяем проект, создаём и открываем копию…"));
        } else if (step == Step::Failed) {
            ImGui::TextColored(ui::ToVec4(ui.C().danger), "%s", Tr("Копия не создана"));
            if (d.report.contains("checking")) Text(d.report.at("checking").get<std::string>());
            Text(d.error);
            if (d.report.contains("warnings"))
                for (const auto& warning : d.report.at("warnings")) Text(warning.get<std::string>());
        } else if (step == Step::Done) {
            ImGui::TextColored(ui::ToVec4(ui.C().success), "%s", Tr("Копия создана"));
            Text(Trf("Обновлено операций — {}. Копия проверена перед публикацией. Контрольные суммы исходных файлов совпали ({})",
                     d.report.at("changes").get<int>(), d.report.at("files").size()));
            Text(ToUtf8(d.target / d.source.filename()));
        } else if (step == Step::Current) {
            Text(Tr("Обновление не требуется"));
        } else if (step == Step::Report) {
            Report(d.report);
        } else if (step == Step::Folder) {
            canCopy = Folder(ui, d);
        }
    }
    ImGui::EndChild();
    ImGui::Separator();
    const int count = busy || step == Step::Current ? 1 : step == Step::Folder || step == Step::Done ? 3 : 2;
    const float width = (ImGui::GetContentRegionAvail().x - ui.S(8) * (count - 1)) / count;
    const auto button = [&](const char* key, const char* label, bool primary = false, bool enabled = true) {
        const ImVec2 size{width, ui.S(36)};
        const bool clicked = primary ? ui::PrimaryButton(ui, key, label, nullptr, size, enabled)
                                     : ui::SecondaryButton(ui, key, label, nullptr, size, enabled);
        if (ui::probeName && enabled) ui::probeName("migration", key + 2);
        return clicked;
    };
    bool close = app.shell.quitRequested || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    if (busy) {
        if (button("##migrate-stop", Tr("Отменить"), false, !d.job->cancel) || close) d.job->cancel = true;
        close = false;
    } else if (step == Step::Done) {
        const auto file = d.target / d.source.filename();
        if (button("##migrate-open", Tr("Открыть копию"), true)) {
            app.Later([&app, file] { OpenDocument(app, file); });
            close = true;
        }
        ImGui::SameLine();
        if (button("##migrate-reveal", Tr("Показать в папке")) && !platform::ShowInFolder(file))
            app.notes.Error(Tr("Не удалось открыть папку"));
        ImGui::SameLine();
        close |= button("##migrate-close", Tr("Закрыть"));
    } else if (step == Step::Current) {
        close |= button("##migrate-current", Tr("Закрыть"), true);
    } else {
        if (step == Step::Failed) {
            const auto reason = d.report.is_object() ? d.report.value("reason", "") : std::string{};
            const auto idRetry = reason == "source_changed" ? "##migrate-retry|migrate-source-changed" :
                                 reason == "cancelled" ? "##migrate-retry|migrate-cancelled" : "##migrate-retry";
            if (button(idRetry, Tr("Повторить анализ"), true)) Launch(app, d, false);
        } else if (step == Step::Folder) {
            if (button("##migrate-create", Tr("Создать копию"), true, canCopy)) Launch(app, d, true);
            ImGui::SameLine();
            if (button("##migrate-back", Tr("Назад"))) d.step = Step::Report;
        } else if (button("##migrate-folder", Tr("Выбрать папку…"), true)) {
            Choose(d);
        }
        ImGui::SameLine();
        close |= button("##migrate-cancel", Tr("Отмена"));
    }
    ImGui::PopID();
    ImGui::PopStyleVar();
    if (close && !MigrationBusy(app.shell)) {
        ImGui::CloseCurrentPopup();
        app.shell.migration.reset();
    }
    ImGui::EndPopup();
}

} // namespace bz::app
