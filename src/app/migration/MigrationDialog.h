#pragma once

namespace bz::app {

struct AppContext;
struct ShellState;

void StartMigration(AppContext& app);
void DrawMigration(AppContext& app);
bool MigrationBusy(const ShellState& shell);

} // namespace bz::app
