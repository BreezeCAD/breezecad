#include "assembly/ProjectPack.h"

#include "assembly/AssemblyFile.h"
#include "core/PathText.h"
#include "core/AtomicFile.h"
#include "document/BzcFile.h"

#include <miniz.h>
#include <nlohmann/json.hpp>

#include <format>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <random>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <sstream>

namespace bz::assembly {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;
constexpr const char* kInstruction = "project.json";

Expected<std::string> ReadBytes(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);   // a wide path on Windows: names are often Cyrillic
    if (!in) return Error{std::format("Не удалось прочитать {}", ToUtf8(file.filename()))};
    return std::string(std::istreambuf_iterator<char>(in), {});
}

struct Zip {
    mz_zip_archive z{};
    bool           open = false;
    ~Zip() {
        if (open) mz_zip_reader_end(&z);
    }
};

} // namespace

namespace {
std::string FoldAscii(std::string value) {
    for (char& c : value) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return value;
}
bool SafeComponent(const std::string& part) {
    if (part.empty() || part == "." || part == ".." || part.back() == '.' || part.back() == ' ') return false;
    for (unsigned char c : part) if (c < 32 || c == 127 || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') return false;
    const auto stem = FoldAscii(part.substr(0, part.find('.')));
    if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul") return false;
    if (stem.size() == 4 && (stem.starts_with("com") || stem.starts_with("lpt")) && stem.back() >= '1' && stem.back() <= '9') return false;
    return true;
}
bool NameTaken(const std::string& value,const std::set<std::string>& taken) {
    const auto folded=FoldAscii(value);
    for(const auto& item:taken)
        if(item==folded || item.starts_with(folded+"/") || folded.starts_with(item+"/")) return true;
    return false;
}
std::string FreeName(const std::string& wanted,const std::set<std::string>& taken) {
    if(!SafeComponent(wanted))return {};
    if(!NameTaken(wanted,taken))return wanted;
    const auto p=PathFromUtf8(wanted);
    const auto stem=ToUtf8(p.stem()),ext=ToUtf8(p.extension());
    for(int n=2;n<100000;++n){const auto name=std::format("{} ({}){}",stem,n,ext);if(!NameTaken(name,taken))return name;}
    return {};
}
struct Staging {
    fs::path path;
    ~Staging(){ if (!path.empty()) { std::error_code ec; fs::remove_all(path,ec); } }
    bool Make(const fs::path& parent) {
        static std::atomic<unsigned long long> serial{0};
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        for (int tries=0; tries<32; ++tries) {
            const auto candidate = parent / std::format(".breeze-project-{}-{}", now, serial.fetch_add(1));
            std::error_code ec;
            if (fs::create_directory(candidate,ec)) { path = candidate; return true; }
            if (ec && ec != std::errc::file_exists) return false;
        }
        return false;
    }
};
bool SameTarget(const fs::path& a,const fs::path& b) {
    if (SameFile(a,b)) return true;
    std::error_code e1,e2;
    const auto x=fs::weakly_canonical(a,e1), y=fs::weakly_canonical(b,e2);
    return !e1 && !e2 && x==y;
}
// Check without following a link in any archive-relative path component.
// A missing parent will be created during commit; an existing one must be a directory.
bool FreeBelow(const fs::path& root,const fs::path& relative) {
    auto path=root;
    for(auto it=relative.begin();it!=relative.end();++it){
        path/=*it; auto next=it; ++next;
        std::error_code ec; const auto type=fs::symlink_status(path,ec).type();
        if(type==fs::file_type::not_found && (!ec || ec==std::errc::no_such_file_or_directory)) continue;
        if(ec || next==relative.end() || type!=fs::file_type::directory) return false;
    }
    return true;
}
struct Published {
    std::vector<fs::path> files,dirs;
    bool committed=false;
    ~Published(){if(committed)return;std::error_code ec;for(auto it=files.rbegin();it!=files.rend();++it)fs::remove(*it,ec);for(auto it=dirs.rbegin();it!=dirs.rend();++it)fs::remove(*it,ec);}
    bool Directory(const fs::path& path) {
        std::error_code ec; const auto type=fs::symlink_status(path,ec).type();
        if(!ec && type==fs::file_type::directory) return true;
        if(type!=fs::file_type::not_found || (ec && ec!=std::errc::no_such_file_or_directory))return false;
        if(!path.parent_path().empty() && !fs::is_directory(path.parent_path(),ec) && !Directory(path.parent_path()))return false;
        if(!fs::create_directory(path,ec))return false;
        dirs.push_back(path);return true;
    }
    bool ParentsBelow(const fs::path& root,const fs::path& relative) {
        auto p=root;
        for(const auto& part:relative.parent_path()){p/=part;if(!Directory(p))return false;}
        return true;
    }
};
} // namespace
bool SafeArchivePath(const std::string& path) {
    if (path.empty() || path.back() == '/') return false;
    std::stringstream parts(path);
    for (std::string part; std::getline(parts, part, '/');)
        if (!SafeComponent(part)) return false;
    return true;
}

Expected<PackReport> PackProject(const fs::path& assemblyFile, const fs::path& out, std::string_view version) {
    if (SameTarget(assemblyFile,out)) return Error{"Нельзя заменить исходную сборку архивом проекта"};
    if(FoldAscii(ToUtf8(out.extension()))!=".bzp")return Error{"Архив проекта должен иметь расширение .bzp"};
    std::error_code targetError;
    const auto targetType=fs::symlink_status(out,targetError).type();
    if(targetType!=fs::file_type::not_found && (targetError || targetType!=fs::file_type::regular || !ReadProject(out)))
        return Error{"Нельзя заменить файл другого типа архивом проекта"};
    Expected<Assembly> loaded = LoadAssembly(assemblyFile);
    if (!loaded) return loaded.GetError();
    Assembly a = std::move(*loaded);
    const std::string mainName = ToUtf8(assemblyFile.filename());
    if(!SafeComponent(mainName)||!SafeComponent(ToUtf8(assemblyFile.stem())))return Error{"Небезопасное имя исходной сборки"};

    // Where each part goes: as the assembly refers to it when that is inside
    // its folder, else next to it (renamed when the name is taken).
    PackReport report;
    std::set<std::string> taken{FoldAscii(mainName), kInstruction, "preview.png"};
    std::map<std::string, std::string> inside;   // part file (absolute, generic) → path in the archive
    std::map<std::string, ProjectFile> files;
    std::vector<std::pair<std::string, fs::path>> toPack;
    for (Component& c : a.components) {
        const fs::path file = ResolvePartPath(assemblyFile, c.path);
        if (SameTarget(file,out)) return Error{"Нельзя заменить деталь сборки архивом проекта"};
        std::error_code ec;
        const std::string key = fs::weakly_canonical(file, ec).generic_string();
        auto it = inside.find(key);
        if (it == inside.end()) {
            if (!fs::exists(file, ec)) {
                report.missing.push_back(c.name);
                continue;
            }
            std::string where = c.path;
            for (char& ch : where)
                if (ch == '\\') ch = '/';
            if (!SafeArchivePath(where) || NameTaken(where,taken)) where = FreeName(ToUtf8(file.filename()), taken);
            if(where.empty())return Error{"Не удалось выбрать безопасное имя детали в архиве"};
            taken.insert(FoldAscii(where));
            it = inside.emplace(key, where).first;
            toPack.emplace_back(where, file);
            report.packed.push_back({where, file, c.path});
            files[where] = ProjectFile{where, "part", {}};
            ++report.parts;
        }
        c.path = it->second;
        files[it->second].components.push_back(c.name);
    }

    // The assembly with its paths as they are in the archive (and its picture).
    Staging staging;
    if (!staging.Make(out.parent_path().empty() ? fs::path(".") : out.parent_path())) return Error{"Не удалось создать временную папку проекта"};
    const fs::path temp = staging.path / "assembly.bza";
    std::vector<std::uint8_t> preview;
    if (auto p = doc::ReadBzcPreview(assemblyFile); p) preview = std::move(*p);
    // Only its paths change: the kernel it was saved with stays.
    std::string kernel;
    if (auto archive = doc::ReadBzcArchive(assemblyFile); archive) kernel = archive->kernel;
    if (Status s = SaveAssembly(a, temp, "BreezeCAD project", kernel, preview); !s) return s.GetError();
    Expected<std::string> assemblyBytes = ReadBytes(temp);
    std::error_code ec;
    fs::remove(temp, ec);
    if (!assemblyBytes) return assemblyBytes.GetError();

    Json list = Json::array();
    list.push_back({{"path", mainName}, {"role", "assembly"}});
    for (const auto& [path, f] : files) list.push_back({{"path", f.path}, {"role", f.role}, {"components", f.components}});
    const Json instruction{{"format", "bzp"},
                           {"version", kProjectFormatVersion},
                           {"createdBy", std::string(version)},
                           {"name", ToUtf8(assemblyFile.stem())},
                           {"main", mainName},
                           {"files", list}};
    const std::string text = instruction.dump(1, '\t');

    mz_zip_archive zip{};
    if (!mz_zip_writer_init_heap(&zip, 0, 1 << 20)) return Error{"Не удалось подготовить архив"};
    bool ok = mz_zip_writer_add_mem(&zip, kInstruction, text.data(), text.size(), MZ_BEST_COMPRESSION) &&
              mz_zip_writer_add_mem(&zip, mainName.c_str(), assemblyBytes->data(), assemblyBytes->size(), MZ_NO_COMPRESSION);
    // The assembly's picture at the top too: file managers show it for the project.
    if (!preview.empty()) ok = ok && mz_zip_writer_add_mem(&zip, "preview.png", preview.data(), preview.size(), MZ_NO_COMPRESSION);
    for (const auto& [where, file] : toPack) {
        Expected<std::string> bytes = ReadBytes(file);
        if (!bytes) {
            mz_zip_writer_end(&zip);
            return bytes.GetError();
        }
        // Documents are ZIPs already: stored as they are.
        ok = ok && mz_zip_writer_add_mem(&zip, where.c_str(), bytes->data(), bytes->size(), MZ_NO_COMPRESSION);
    }
    void* buffer = nullptr;
    std::size_t size = 0;
    ok = ok && mz_zip_writer_finalize_heap_archive(&zip, &buffer, &size);
    mz_zip_writer_end(&zip);
    if (!ok) return Error{"Не удалось упаковать проект"};
    const std::unique_ptr<void, decltype(&mz_free)> archive(buffer, mz_free);
    if (ReplaceLocalFile(out,{static_cast<const char*>(archive.get()),size}) != LocalWriteResult::Ok)
        return Error{std::format("Не удалось записать {}", ToUtf8(out.filename()))};
    return report;
}

Expected<ProjectManifest> ReadProject(const fs::path& bzp) {
    Expected<std::string> bytes = ReadBytes(bzp);
    if (!bytes) return bytes.GetError();
    Zip zip;
    if (!mz_zip_reader_init_mem(&zip.z, bytes->data(), bytes->size(), 0)) return Error{"Это не проект BreezeCAD: файл не ZIP-архив"};
    zip.open = true;
    const int index = mz_zip_reader_locate_file(&zip.z, kInstruction, nullptr, 0);
    if (index < 0) return Error{"Это не проект BreezeCAD: в архиве нет project.json"};
    std::size_t size = 0;
    void* data = mz_zip_reader_extract_to_heap(&zip.z, static_cast<mz_uint>(index), &size, 0);
    if (!data) return Error{"Проект повреждён: не читается project.json"};
    const std::string text(static_cast<const char*>(data), size);
    mz_free(data);
    try {
        const Json j = Json::parse(text);
        if (j.value("format", std::string{}) != "bzp") return Error{"Это не проект BreezeCAD"};
        ProjectManifest m;
        m.name = j.value("name", std::string{});
        if (!SafeComponent(m.name.empty()?ToUtf8(bzp.stem()):m.name)) return Error{"Недопустимое имя проекта"};
        std::set<std::string> paths;
        m.main = j.value("main", std::string{});
        m.createdBy = j.value("createdBy", std::string{});
        if (!j.contains("files") || !j["files"].is_array())return Error{"Повреждён список файлов проекта"};
        for (const Json& f : j["files"]) {
            ProjectFile pf;
            pf.path = f.value("path", std::string{});
            pf.role = f.value("role", std::string{});
            for (const Json& c : f.value("components", Json::array()))
                if (c.is_string()) pf.components.push_back(c.get<std::string>());
            if (!SafeArchivePath(pf.path)) return Error{std::format("Проект небезопасен: путь «{}» ведёт за пределы папки", pf.path)};
            const auto folded=FoldAscii(pf.path);
            if (!paths.insert(folded).second) return Error{"Неоднозначные имена файлов проекта"};
            m.files.push_back(std::move(pf));
        }
        if (!SafeArchivePath(m.main) || std::none_of(m.files.begin(),m.files.end(),[&](const auto& f){return f.path==m.main;})) return Error{"Проект повреждён: не указана главная сборка"};
        for(const auto& path:paths) for(auto pos=path.find('/');pos!=std::string::npos;pos=path.find('/',pos+1))
            if(paths.contains(path.substr(0,pos)))return Error{"Файл проекта совпадает с именем каталога"};
        if (j.value("version", 0) > kProjectFormatVersion && m.files.empty()) return Error{"Проект создан более новой версией BreezeCAD"};
        return m;
    } catch (const Json::exception&) {
        return Error{"Проект повреждён: project.json не читается"};
    }
}

Expected<fs::path> UnpackProject(const fs::path& bzp, const fs::path& folder) {
    Expected<ProjectManifest> m = ReadProject(bzp);
    if (!m) return m.GetError();
    Expected<std::string> bytes = ReadBytes(bzp);
    if (!bytes) return bytes.GetError();
    Zip zip;
    if (!mz_zip_reader_init_mem(&zip.z, bytes->data(), bytes->size(), 0)) return Error{"Проект повреждён"};
    zip.open = true;
    std::error_code ec;
    const auto rootType=fs::symlink_status(folder,ec).type();
    if(rootType!=fs::file_type::directory && (rootType!=fs::file_type::not_found || (ec && ec!=std::errc::no_such_file_or_directory)))
        return Error{"Недопустимая папка для распаковки проекта"};
    std::map<std::string,unsigned> indices;
    // ZIP lookups are case-insensitive by default. Require exactly one actual
    // member per manifest entry, with identical spelling.
    for(unsigned i=0;i<mz_zip_reader_get_num_files(&zip.z);++i){
        mz_zip_archive_file_stat stat{};
        if(!mz_zip_reader_file_stat(&zip.z,i,&stat)) return Error{"Повреждённый архив проекта"};
        if(mz_zip_reader_is_file_a_directory(&zip.z,i))continue;
        if(!indices.emplace(stat.m_filename,i).second)return Error{"Дублирующиеся файлы архива"};
    }
    for(const ProjectFile& f:m->files){
        if(!indices.contains(f.path))return Error{std::format("Проект повреждён: в архиве нет «{}»",f.path)};
        if(!FreeBelow(folder,PathFromUtf8(f.path)))return Error{std::format("Небезопасный или занятый путь «{}»",f.path)};
    }
    Published published;
    if(!published.Directory(folder))return Error{"Не удалось создать папку проекта"};
    Staging staging;
    if(!staging.Make(folder))return Error{"Не удалось подготовить временную папку проекта"};
    for(const ProjectFile& f:m->files){
        const auto relative=PathFromUtf8(f.path);
        const auto target=staging.path/relative;
        fs::create_directories(target.parent_path(),ec);
        if(ec)return Error{"Не удалось подготовить каталог проекта"};
        std::size_t size=0;
        std::unique_ptr<void,decltype(&mz_free)> data(mz_zip_reader_extract_to_heap(&zip.z,indices.at(f.path),&size,0),mz_free);
        if(!data)return Error{std::format("Не удалось распаковать «{}»",f.path)};
        if(WriteExclusiveDurable(target,{static_cast<const char*>(data.get()),size})!=LocalWriteResult::Ok)return Error{"Не удалось записать временную копию проекта"};
    }
    // Commit complete files without replacing any pre-existing target.
    for(const ProjectFile& f:m->files){
        const auto relative=PathFromUtf8(f.path); const auto target=folder/relative;
        if(!published.ParentsBelow(folder,relative) || !FreeBelow(folder,relative))return Error{"Путь проекта занят или изменён"};
        fs::create_hard_link(staging.path/relative,target,ec);
        if(ec){ // FAT/other providers may not support hard links: exclusive create.
            const auto data=ReadBytes(staging.path/relative);
            if(!data || WriteExclusiveDurable(target,*data)!=LocalWriteResult::Ok)return Error{"Не удалось записать проект"};
        }
        published.files.push_back(target);
    }
    published.committed=true;
    return folder / PathFromUtf8(m->main);
}

} // namespace bz::assembly
