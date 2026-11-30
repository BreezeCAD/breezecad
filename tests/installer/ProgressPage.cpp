#define main setup_program_main
#include "../../installer/setup/main.cpp"
#undef main

void DrawFrame(float delta = 0.1f) {
    ImGui::GetIO().DeltaTime = delta;
    ImGui::NewFrame();
    Frame();
    ImGui::Render();
}

void Click(float x, float y) {
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(x, y);
    DrawFrame();
    io.AddMouseButtonEvent(0, true);
    DrawFrame();
    io.AddMouseButtonEvent(0, false);
    DrawFrame();
}

int main() {
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.DisplaySize = {820, 540};
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    auto* font = io.Fonts->AddFontDefault();
    F.body = F.medium = F.small = F.h2 = F.slide = F.hero = F.eyebrow = F.mono = font;
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    io.Fonts->SetTexID(1);
    UseLanguage("en");
    W.screen = Screen::Progress;
    W.work.status = "Installing";
    W.work.running = true;
    W.work.fraction = 0.95f;
    DrawFrame();
    Click(771, 513);
    const bool waitsWhileRunning = W.screen == Screen::Progress && W.dialog == Dialog::None;
    W.work.running = false;
    W.work.finished = true;
    W.work.fraction = 1.0f;
    DrawFrame();
    const bool staysOnSuccess = W.screen == Screen::Progress;
    for (int i = 0; i < 100; ++i) DrawFrame();
    const bool stillOnSuccess = W.screen == Screen::Progress;
    Click(304, 435);
    const bool tipsSelectable = W.screen == Screen::Progress && W.slide == 2;
    Click(770, 513);
    const bool userContinues = W.screen == Screen::Done && !W.quit;
    W.screen = Screen::Progress;
    W.work.finished = false;
    W.work.failed = true;
    W.work.error = "Independent failure fixture";
    DrawFrame();
    const bool errorStays = W.screen == Screen::Progress && W.dialog == Dialog::Error;
    W.dialog = Dialog::None;
    W.work.failed = false;
    W.work.cancelled = true;
    DrawFrame();
    const bool cancelGoesBack = W.screen == Screen::Options;
    W.screen = Screen::Progress;
    W.work.cancelled = false;
    W.work.finished = true;
    W.dialog = Dialog::Cancel;
    DrawFrame();
    const bool staleCancelDismissed = W.dialog == Dialog::None && W.screen == Screen::Progress;
    gCloseAsked = true;
    DrawFrame();
    const bool closeDoesNotCancel = W.quit && W.dialog == Dialog::None && !W.cancel;
    std::printf("running=%d success_stays=%d stays_after_10s=%d tips_selectable=%d explicit_continue=%d error=%d cancel=%d stale_cancel_dismissed=%d closes_without_cancel=%d\n",
                waitsWhileRunning, staysOnSuccess, stillOnSuccess, tipsSelectable, userContinues, errorStays,
                cancelGoesBack, staleCancelDismissed, closeDoesNotCancel);
    ImGui::DestroyContext();
    return !(waitsWhileRunning && staysOnSuccess && stillOnSuccess && tipsSelectable && userContinues && errorStays &&
             cancelGoesBack && staleCancelDismissed && closeDoesNotCancel);
}
