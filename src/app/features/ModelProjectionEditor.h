#pragma once
#include "app/features/ModelProjection.h"
#include "app/features/OperationEditor.h"

namespace bz::app {

/// A quick projection without opening the full sketch editor. Selection
/// and projected curves stay in this tool until the user presses Done.
class ModelProjectionEditor final : public OperationEditor {
public:
    void Start(AppContext& app, Session& session);

    bool IsOpen() const override { return myOpen; }
    ObjectId EditedFeature() const override { return myTarget.sketch; }
    bool CanEdit(const doc::Feature&) const override { return false; }
    void EditExisting(AppContext&, Session&, ObjectId) override {}
    void Apply(AppContext& app, Session& session) override { Done(app, session); }
    bool HasApply() const override { return false; }
    bool Ready(Session& session) const override;
    void Done(AppContext& app, Session& session) override;
    void Cancel(AppContext& app, Session&) override { Drop(app); }
    void Drop(AppContext& app) override;
    bool StepBack(AppContext&, Session&) override;
    void DrawPanel(AppContext& app, Session& session) override;
    void DrawInViewport(AppContext& app, Session& session, const ViewportFrame& vf) override;
    bool PicksOriginal() const override { return true; }
    const char* Title() const override { return Tr("Проецирование"); }
    const char* Icon() const override { return "sk-project"; }
    std::string Hint() const override;

private:
    void ClearPicks();
    void ClearHover();

    bool myOpen = false;
    bool myLinked = true;
    bool myHoles = false;
    bool myTargetChanged = false;
    std::uint64_t myDocumentRevision = 0;
    ModelProjectionTarget myTarget;
    std::optional<doc::SketchPlacement> myFaceTarget;
    std::vector<doc::EdgeReference> mySelected, myHot;
    std::vector<kernel::ProjectedCurve> mySelectedCurves, myHotCurves;
    std::vector<std::size_t> myBatches;
    std::string myProblem;
    std::optional<Vec2> myLastPixel;
    ViewProjection myLastView;
    std::uint64_t myLastModelRevision = 0;
};

} // namespace bz::app
