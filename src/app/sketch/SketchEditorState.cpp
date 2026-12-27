#include "app/sketch/SketchEditor.h"

namespace bz::app {

void SketchEditor::Reset() {
    myTool = SketchTool::Select;
    myOptions.style = LineStyle::Normal;   // every new editing session starts with основной
    myClicks.clear();
    myPicks.clear();
    mySelection.clear();
    myHover = {};
    myLineContext = {};
    myDragBefore.reset();
    myDragging = false;
    myPressedOnEntity = false;
    myEditDimension = {};
    myLabelGrab = {};
    myLabelMoved = false;
}

} // namespace bz::app
