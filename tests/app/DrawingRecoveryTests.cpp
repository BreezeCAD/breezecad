#include "app/drawing/DrawingState.h"
#include "core/PathText.h"
#include <doctest.h>
#include <filesystem>
namespace fs=std::filesystem;using namespace bz;using namespace bz::app;
TEST_CASE("A1 recovered drawing dirty flag and model identity in both undo and redo survive Save As"){
 const auto root=fs::temp_directory_path()/"bz-drawing-identity";DrawingState d;const auto from=root/"d.bzd",to=root/"nested"/"copy.bzd";d.savedAt=from;d.drawing.models.push_back({d.drawing.Ids().Next(),"model.bzc"});d.MarkUnsaved();CHECK(d.IsModified());d.MarkSaved();CHECK_FALSE(d.IsModified());d.Change("field",[](auto&x){x.sheets.front().title.fields["name"]="change";});d.Change("field2",[](auto&x){x.sheets.front().title.fields["name"]="change2";});d.Undo();d.RebaseSavedPaths(to);d.MarkSaved();CHECK(d.savedAt==to);auto resolve=[&]{return (d.savedAt.parent_path()/PathFromUtf8(d.drawing.models.front().path)).lexically_normal();};CHECK(resolve()==root/"model.bzc");d.Undo();CHECK(resolve()==root/"model.bzc");d.Redo();CHECK(resolve()==root/"model.bzc");d.Redo();CHECK(resolve()==root/"model.bzc");
}
