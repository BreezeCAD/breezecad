#include "app/AutosaveStore.h"
#include "assembly/AssemblyFile.h"
#include "core/AtomicFile.h"
#include "core/Folders.h"
#include "core/PathText.h"
#include "document/BzcFile.h"
#include "document/DocumentTypes.h"
#include "document/JsonIO.h"
#include "drawing/Drawing.h"
#include <miniz.h>
#include <array>
#include <algorithm>
#include <charconv>
#include <fstream>
#include <format>
#include <limits>

namespace bz::app {
namespace {
namespace fs=std::filesystem;
using Json=nlohmann::json;
struct Generation { std::uint64_t number; fs::path path; bool pending; };
std::vector<Generation> Generations(const fs::path& folder) {
    std::vector<Generation> out;
    for (const auto& entry:FolderEntries(folder)) {
        std::error_code ec;
        if(entry.symlink_status(ec).type()!=fs::file_type::directory || ec)continue;
        auto name=ToUtf8(entry.path().filename());
        if(!name.starts_with("gen-"))continue;
        const bool pending=name.ends_with(".pending");
        if(pending)name.resize(name.size()-8);
        std::uint64_t n=0;
        auto [ptr,error]=std::from_chars(name.data()+4,name.data()+name.size(),n);
        if(error!=std::errc{} || ptr!=name.data()+name.size() || n==0 || name != std::format("gen-{}",n))continue;
        out.push_back({n,entry.path(),pending});
    }
    std::ranges::sort(out,[](const auto& a,const auto& b){return a.number>b.number;});
    return out;
}
bool ValidFile(const fs::path& file,bool partOnly=false,bool* partial=nullptr) {
    std::error_code ec;
    if(fs::symlink_status(file,ec).type()!=fs::file_type::regular || ec)return false;
    auto archive=doc::ReadBzcArchive(file); if(!archive)return false;
    const Json root=Json::parse(archive->documentJson,nullptr,false);
    if(!root.is_object())return false;
    bool questionable=archive->formatVersion>doc::kBzcFormatVersion;
    bool ok=false;
    if(archive->documentType==doc::kPartType){
        if(!root.contains("features") || !root["features"].is_array())return false;
        doc::LoadReport report;ok=static_cast<bool>(doc::DocumentFromJson(archive->documentJson,&report));
        questionable=questionable||!report.warnings.empty();
    }else if(!partOnly && archive->documentType==doc::kDrawingType){
        drawing::ReadReport report;ok=static_cast<bool>(drawing::FromJson(archive->documentJson,&report));
        questionable=questionable||!root.contains("sheets")||!root["sheets"].is_array()||!report.warnings.empty();
    }else if(!partOnly && archive->documentType==doc::kAssemblyType){
        if(!root.contains("components")||!root["components"].is_array())return false;
        std::vector<std::string> warnings;ok=static_cast<bool>(assembly::AssemblyFromJson(archive->documentJson,&warnings));
        questionable=questionable||!warnings.empty();
    }
    if(partial)*partial=*partial||questionable;
    return ok;
}
bool SafePartPath(const fs::path& base,const fs::path& relative) {
    if(relative.empty()||relative.is_absolute()||relative.has_root_path())return false;
    auto current=base;
    for(auto it=relative.begin();it!=relative.end();++it){
        if(*it=="."||*it==".."||it->empty())return false;
        current/=*it; auto next=it; ++next;
        std::error_code ec;const auto type=fs::symlink_status(current,ec).type();
        if(ec || (next==relative.end()?type!=fs::file_type::regular:type!=fs::file_type::directory))return false;
    }
    return true;
}
// Accidental corruption/mismatched snapshots, not authentication. Read in
// bounded chunks: large CAD projects must not require another full file copy.
std::optional<Json> Fingerprint(const fs::path& file) {
    std::error_code ec;
    if (fs::symlink_status(file,ec).type()!=fs::file_type::regular || ec) return {};
    std::ifstream in(file,std::ios::binary);
    if(!in)return {};
    std::array<unsigned char,65536> buffer{};
    std::uint64_t size=0;
    mz_ulong crc=MZ_CRC32_INIT;
    while(in) {
        in.read(reinterpret_cast<char*>(buffer.data()),static_cast<std::streamsize>(buffer.size()));
        const auto count=static_cast<std::size_t>(in.gcount());
        crc=mz_crc32(crc,buffer.data(),count);size+=count;
    }
    if(!in.eof() || in.bad())return {};
    return Json{{"size",size},{"crc32",static_cast<std::uint32_t>(crc)}};
}
// Record the on-disk base which this autosave may replace. Unknown sources
// (including symlinks and inaccessible paths) are never verified as unchanged.
Json SourceState(const fs::path& path) {
    if(path.empty())return Json{{"unbound",true}};
    if(!path.is_absolute())return nullptr;
    std::error_code ec;
    const auto type=fs::symlink_status(path,ec).type();
    if(type==fs::file_type::not_found && (!ec || ec==std::errc::no_such_file_or_directory))
        return Json{{"absent",true}};
    if(auto fingerprint=Fingerprint(path))return *fingerprint;
    return nullptr;
}
Json SourceStates(const RecoverableDocument& rec) {
    Json parts=Json::array();
    for(const auto& part:rec.parts)parts.push_back(SourceState(part.file));
    return Json{{"original",SourceState(rec.original)},{"parts",parts}};
}
bool KnownSourceStates(const Json& state) {
    return !state["original"].is_null() &&
        std::ranges::none_of(state["parts"],[](const Json& part){return part.is_null();});
}
bool Stamp(RecoverableDocument& rec, const fs::path& metadata={}) {
    const auto main=Fingerprint(rec.copy);if(!main)return false;
    Json stamp{{"main",*main},{"parts",Json::array()}};
    if(!metadata.empty()){
        const auto info=Fingerprint(metadata);if(!info)return false;stamp["info"]=*info;
    }
    for(const auto& part:rec.parts){auto fingerprint=Fingerprint(part.copy);if(!fingerprint)return false;stamp["parts"].push_back(*fingerprint);}
    rec.snapshot=stamp.dump();return true;
}
bool MatchesFingerprint(const fs::path& file,const Json& fingerprint) {
    const auto actual=Fingerprint(file);
    return actual && *actual==fingerprint;
}
bool ReadRegularJson(const fs::path& file,Json& json) {
    std::error_code ec;
    if(fs::symlink_status(file,ec).type()!=fs::file_type::regular || ec)return false;
    std::ifstream in(file,std::ios::binary);
    if(!in)return false;
    json=Json::parse(in,nullptr,false);return json.is_object();
}
std::optional<RecoverableDocument> ReadRecord(const fs::path& folder,const fs::path& base,bool legacy) {
    Json info;
    if(!ReadRegularJson(base/"info.json",info))return {};
    Json seal;
    // Old generations had no seal; keep their existing compatibility checks.
    // Once a new-format marker is present, losing either side is not safe.
    std::error_code ec;
    const auto sealType=fs::symlink_status(base/"integrity.json",ec).type();
    const bool sealed=info.contains("integrityVersion") || sealType!=fs::file_type::not_found;
    if(sealed) {
        if(legacy || !info.contains("integrityVersion") || info["integrityVersion"]!=1 ||
           !ReadRegularJson(base/"integrity.json",seal) || !seal.contains("info") ||
           !seal.contains("main") || !seal.contains("parts") || !seal["parts"].is_array() ||
           !MatchesFingerprint(base/"info.json",seal["info"]))return {};
    }
    std::string original,title,savedAt;
    using doc::json_io::ReadMember;
    if(!info.contains("original")||!info.contains("title")||!info.contains("savedAt")||!ReadMember(info,"original",original)||!ReadMember(info,"title",title)||!ReadMember(info,"savedAt",savedAt))return {};
    if(!legacy && (!info.contains("parts") || !info["parts"].is_array()))return {};
    RecoverableDocument rec;rec.folder=folder;rec.title=title;rec.original=PathFromUtf8(original);rec.savedAt=savedAt;
    if(legacy){int slot=0;if(!ReadMember(info,"slot",slot)||slot<1||slot>3)return {};rec.copy=base/std::format("copy{}.bzc",slot);}
    else rec.copy=base/"copy.bzc";
    if(!ValidFile(rec.copy,false,&rec.partial) || (sealed && !MatchesFingerprint(rec.copy,seal["main"])))return {};
    RecoverableDocument sourceTargets;sourceTargets.original=rec.original;
    if(const auto parts=info.find("parts");parts!=info.end()){
        if(!parts->is_array() || (sealed && seal["parts"].size()!=parts->size()))return {};
        std::size_t index=0;
        for(const auto& part:*parts){
            const auto partIndex=index++;

            std::string file,copy;bool created=false;
            if(!part.is_object()||!part.contains("file")||!part.contains("copy")||!part.contains("created")||!ReadMember(part,"file",file)||!ReadMember(part,"copy",copy)||!ReadMember(part,"created",created)||file.empty()) {rec.partial=true;continue;}
            sourceTargets.parts.push_back({PathFromUtf8(file),{},created});
            const auto relative=PathFromUtf8(copy);
            if(!SafePartPath(base,relative) || !ValidFile(base/relative,true,&rec.partial) ||
               (sealed && !MatchesFingerprint(base/relative,seal["parts"][partIndex]))){rec.partial=true;continue;}
            if(std::ranges::any_of(rec.parts,[&](const auto& p){return p.file==PathFromUtf8(file)||p.copy==base/relative;})){rec.partial=true;continue;}
            rec.parts.push_back({PathFromUtf8(file),base/relative,created});
        }
    }else rec.partial=true; // old metadata may omit edited assembly parts
    if(!Stamp(rec,base/"info.json"))return {};
    // New seals include the original version as well as payloads. A complete
    // older autosave must never replace a newer completed ordinary save.
    if(!sourceTargets.original.empty() || !sourceTargets.parts.empty()) {
        const auto sources=SourceStates(sourceTargets);
        rec.sourceChanged=!info.contains("sources") || !sealed ||
            !KnownSourceStates(sources) || sources!=info["sources"];
        if(rec.sourceChanged)rec.partial=true;
    }
    return rec;
}
struct Stage {fs::path path; ~Stage(){if(!path.empty()){std::error_code ec;fs::remove_all(path,ec);}}};
} // namespace
Status CommitRecovery(const fs::path& folder,const RecoveryWriter& write) {
    std::error_code ec;fs::create_directories(folder,ec);
    if(ec||fs::symlink_status(folder,ec).type()!=fs::file_type::directory||ec)return Error{"Не удалось создать папку автосохранения"};
    const auto generations=Generations(folder);
    const auto last=generations.empty()?0:generations.front().number;
    if(last==std::numeric_limits<std::uint64_t>::max())return Error{"Номер копии автосохранения исчерпан"};
    const auto final=folder/std::format("gen-{}",last+1);
    auto temp=final;temp+=".pending";
    if(!fs::create_directory(temp,ec))return Error{"Не удалось создать временную папку автосохранения"};
    Stage cleanup{temp};
    auto recorded=write(temp); if(!recorded)return recorded.GetError();
    if(recorded->copy!=temp/"copy.bzc" || !ValidFile(recorded->copy))return Error{"Не удалось проверить автосохранённый документ"};
    Json parts=Json::array(), fingerprints=Json::array();
    for(const auto& part:recorded->parts){
        const auto relative=part.copy.lexically_relative(temp);
        if(!SafePartPath(temp,relative)||!ValidFile(part.copy,true))return Error{"Не удалось проверить автосохранённую деталь"};
        const auto fingerprint=Fingerprint(part.copy);
        if(!fingerprint)return Error{"Не удалось проверить автосохранённую деталь"};
        fingerprints.push_back(*fingerprint);
        parts.push_back({{"file",ToUtf8(part.file)},{"copy",ToUtf8(relative)},{"created",part.created}});
    }
    const Json info{{"title",recorded->title},{"original",ToUtf8(recorded->original)},{"savedAt",recorded->savedAt},{"parts",parts},{"integrityVersion",1},{"sources",SourceStates(*recorded)}};
    if(ReplaceLocalFile(temp/"info.json",info.dump(1))!=LocalWriteResult::Ok)return Error{"Не удалось записать сведения об автосохранении"};
    const auto metaFingerprint=Fingerprint(temp/"info.json"), mainFingerprint=Fingerprint(recorded->copy);
    if(!metaFingerprint || !mainFingerprint)return Error{"Не удалось проверить целостность автосохранения"};
    const Json seal{{"info",*metaFingerprint},{"main",*mainFingerprint},{"parts",fingerprints}};
    if(ReplaceLocalFile(temp/"integrity.json",seal.dump(1))!=LocalWriteResult::Ok)
        return Error{"Не удалось записать контрольные суммы автосохранения"};
    if(fs::exists(final,ec)||ec)return Error{"Папка автосохранения занята"};
    fs::rename(temp,final,ec); if(ec)return Error{"Не удалось принять новое поколение автосохранения"};
    cleanup.path.clear();
    // Keep at most three committed generations, but never let newer lossy
    // snapshots displace the last complete one. Keep the two newest raw
    // snapshots as well when the complete generation is older than them.
    auto committed=Generations(folder);
    std::erase_if(committed,[](const Generation& gen){return gen.pending;});
    if(committed.size()>3){
        std::size_t keepComplete=committed.size();
        for(std::size_t i=0;i<committed.size();++i){
            const auto rec=ReadRecord(folder,committed[i].path,false);
            if(rec && !rec->partial){keepComplete=i;break;}
        }
        const bool reserve=keepComplete>=3 && keepComplete<committed.size();
        for(std::size_t i=reserve?2:3;i<committed.size();++i)
            if(i!=keepComplete)fs::remove_all(committed[i].path,ec);
    }
    return Status::Ok();
}
std::optional<RecoverableDocument> FindRecovery(const fs::path& folder) {
    const auto generations=Generations(folder);
    std::optional<RecoverableDocument> incomplete;
    bool skipped=false;
    for(const auto& gen:generations) {
        if(gen.pending) {skipped=true;continue;}
        auto rec=ReadRecord(folder,gen.path,false);
        if(!rec) {skipped=true;continue;}
        if(rec->partial){if(!incomplete)incomplete=std::move(rec);skipped=true;continue;}
        rec->partial=skipped;return rec;
    }
    if(auto rec=ReadRecord(folder,folder,true);rec&&!rec->partial){rec->partial=skipped;return rec;}
    if(incomplete)return incomplete;
    if(auto rec=ReadRecord(folder,folder,true))return rec;
    // Legacy metadata was a single overwriteable file. A readable naked
    // copy is recoverable only as a new independent document; never guess
    // the original name or overwrite it. Keep the old folder for inspection.
    std::vector<fs::path> raw;
    for(const auto& gen:generations)raw.push_back(gen.path/"copy.bzc");
    std::vector<std::pair<fs::file_time_type,fs::path>> legacy;
    for(int i=1;i<=3;++i){auto path=folder/std::format("copy{}.bzc",i);std::error_code ec;auto t=fs::last_write_time(path,ec);if(!ec)legacy.emplace_back(t,path);}
    std::ranges::sort(legacy,[](const auto&a,const auto&b){return a.first>b.first;});
    for(auto&[time,path]:legacy)raw.push_back(path);
    for(const auto& file:raw)if(ValidFile(file)){
        RecoverableDocument rec;rec.folder=folder;rec.copy=file;rec.title="Восстановленная копия";rec.metadataMissing=true;rec.partial=true;if(Stamp(rec))return rec;
    }
    return {};
}
bool RevalidateRecovery(const RecoverableDocument& selected) {
    if(selected.snapshot.empty())return false;
    const auto current=FindRecovery(selected.folder);
    return current && *current==selected;
}
} // namespace bz::app
