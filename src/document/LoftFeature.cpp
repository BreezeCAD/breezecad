#include "document/LoftFeature.h"

#include "document/JsonIO.h"

namespace bz::doc {

using json_io::Json;
using json_io::ReadMember;

std::vector<ObjectId> LoftFeature::Dependencies() const {
    auto ids = sections;
    ids.insert(ids.end(), guides.begin(), guides.end());
    return ids;
}

void LoftFeature::SaveFields(Json& out) const {
    Json ids = Json::array();
    for (ObjectId s : sections) ids.push_back(json_io::ToJson(s));
    out["sections"]  = std::move(ids);
    if (!guides.empty()) {
        Json guideIds = Json::array();
        for (ObjectId g : guides) guideIds.push_back(json_io::ToJson(g));
        out["guides"] = std::move(guideIds);
    }
    out["operation"] = BooleanOpId(operation);
    out["ruled"]     = ruled;
}

Status LoftFeature::LoadFields(const Json& in) {
    std::vector<ObjectId> ids;
    for (const Json& j : in.value("sections", Json::array())) {
        ObjectId section;
        if (!json_io::Read(j, section)) return Error{"Лофт: повреждён список сечений"};
        ids.push_back(section);
    }
    std::vector<ObjectId> guideIds;
    if (const auto it = in.find("guides"); it != in.end()) {
        if (!it->is_array()) return Error{"Лофт: повреждён список направляющих"};
        for (const Json& j : *it) {
            ObjectId id;
            if (!json_io::Read(j, id)) return Error{"Лофт: повреждён список направляющих"};
            guideIds.push_back(id);
        }
    }
    if (const auto type = in.find("type"); type != in.end() &&
        *type == kGuidedType && guideIds.empty())
        return Error{"Лофт с направляющими: отсутствуют направляющие"};
    std::string op = std::string(BooleanOpId(operation));
    bool r = false;
    BooleanOp parsed = BooleanOp::NewBody;
    if (!ReadMember(in, "operation", op) || !BooleanOpFromId(op, parsed) || !ReadMember(in, "ruled", r))
        return Error{"Лофт: повреждены параметры"};
    sections = std::move(ids);
    guides = std::move(guideIds);
    operation = parsed;
    ruled = r;
    return Status::Ok();
}

} // namespace bz::doc
