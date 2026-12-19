/* BreezeCAD module interface (C ABI).
 *
 * A module is a shared library (.dll / .so / .dylib) next to a module.json
 * manifest. BreezeCAD loads it, calls bz_module_entry() to get the module's
 * table of functions, checks abi_version and calls init() with the host's
 * table. Only C types cross the boundary, so a module can be written in C,
 * C++ (any compiler), Rust... and does not break when BreezeCAD is rebuilt.
 *
 * Rules:
 *  - Strings are UTF-8 and owned by whoever returns them. A string the host
 *    returns stays valid until the next call into the same host function or
 *    until the module returns from the call it is running in, whichever is first.
 *  - Functions return 0 (BZ_OK) on success, a negative BZ_E* code otherwise.
 *  - The module never throws across the boundary and never keeps host
 *    pointers after shutdown().
 *  - Both tables start with abi_version and struct_size: a newer host may
 *    append functions, a module checks struct_size before using them.
 *  - The read API is read-only. A module changes documents only through
 *    execute() (JSON commands, the same undoable steps as the user's own).
 *  - Threads: a module may run its own threads, but calls into the host
 *    (except log and request_main) happen on the program's main thread, in
 *    callbacks such as init, main_tick or a command handler. A thread asks
 *    for a main_tick with request_main().
 *
 * A crash inside a module is noted: the next start of BreezeCAD turns that
 * module off and tells the user why.
 */
#ifndef BZ_MODULE_H
#define BZ_MODULE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BZ_MODULE_ABI_VERSION 1u

/* This header has module windows: menu items and panels (add_action ...
 * on_panel_event). Same ABI version: the fields are appended, an older
 * host simply has a shorter table (check with BZ_HAS). */
#define BZ_MODULE_PANELS 1

#if defined(_WIN32)
#define BZ_MODULE_EXPORT __declspec(dllexport)
#else
#define BZ_MODULE_EXPORT __attribute__((visibility("default")))
#endif

enum {
    BZ_OK         = 0,
    BZ_EFAIL      = -1, /* the module could not do what was asked */
    BZ_ENOTFOUND  = -2, /* no such object (index out of range, unknown id) */
    BZ_ENODATA    = -3, /* nothing to read (no assembly open, no geometry) */
    BZ_EARGUMENT  = -4  /* a null pointer or a bad value was passed */
};

enum {
    BZ_LOG_DEBUG   = 0,
    BZ_LOG_INFO    = 1,
    BZ_LOG_WARNING = 2,
    BZ_LOG_ERROR   = 3
};

/* One component of the open assembly, as the user sees it in the tree:
 * properties already take the part's values where the component leaves
 * them empty. Placement maps part coordinates to assembly coordinates (mm). */
typedef struct BzComponentInfo {
    uint64_t    id;
    const char* tree_name;    /* "Кронштейн:1" */
    const char* path;         /* part file, relative to the assembly, '/' separators */
    const char* designation;
    const char* name;
    const char* material;
    int32_t     quantity;
    int32_t     grounded;     /* 0 / 1 */
    int32_t     visible;      /* 0 / 1 */
    int32_t     has_geometry; /* 0 when the part file is missing or broken */
    double      origin[3];
    double      x_axis[3];
    double      z_axis[3];
} BzComponentInfo;

/* Command handler: returns BZ_OK with an envelope in reply_json:
 * {"ok":true,"result":...} or {"ok":false,"error":"..."}.
 * The host copies the UTF-8 reply after the call. Keep it valid until the
 * next call to the handler. args_json is borrowed for this call only.
 * Runs on the main thread. Can use the read API and execute() for built-in
 * commands. Delegate document changes to the host's undoable operations. */
typedef int32_t (*BzCommandFn)(const char* args_json, const char** reply_json);

/* What BreezeCAD offers a module. */
typedef struct BzHostApi {
    uint32_t abi_version; /* BZ_MODULE_ABI_VERSION of the host */
    uint32_t struct_size; /* sizeof(BzHostApi) of the host */

    /* "0.2.0" */
    const char* (*host_version)(void);
    /* Writes to BreezeCAD's log (never leaves the computer). */
    void (*log)(int32_t level, const char* message);

    /* Read API for the active assembly; BZ_ENODATA when none is open. */
    int32_t (*assembly_name)(const char** name, const char** designation);
    int32_t (*component_count)(int32_t* count);
    int32_t (*component_at)(int32_t index, BzComponentInfo* out);
    /* Box of the component in assembly coordinates, mm. */
    int32_t (*component_bounds)(uint64_t id, double min_xyz[3], double max_xyz[3]);

    /* --- added later: check with BZ_HAS(host, field) before use ---------- */

    /* Any thread: asks the host to call main_tick() of every module soon,
     * on the main thread (wakes the program up when it is idle). */
    void (*request_main)(void);
    /* Main thread only. Runs one command on the open documents:
     *   request: {"command": "part.tree", "args": {...}}
     *   reply:   {"ok": true, "result": ...} | {"ok": false, "error": "..."}
     * "commands.list" describes every command (name, description, JSON
     * schema of args). Changes are undo steps of the active document.
     * Returns BZ_OK when a reply was written (also for {"ok": false});
     * the reply lives until the next execute(). */
    int32_t (*execute)(const char* request_json, const char** reply_json);
    /* The user's settings folder of BreezeCAD (UTF-8, '/' separators); a
     * module keeps its own files in a subfolder named after its id. */
    const char* (*config_dir)(void);

    /* --- module windows (BZ_MODULE_PANELS); main thread only ------------
     * The module's texts are shown as given (the module translates them).
     * Ids are the module's own: the host keeps them apart per module. */

    /* A command of the module in the File menu, the command search (Ctrl+K)
     * and, with "ribbon", on the ribbon:
     *   {"id": "start", "label": "Продолжить на устройстве",
     *    "tooltip": "...", "icon": "export", "menu": "file",
     *    "ribbon": {"tab": "model", "group": "BreezCONN"}}
     * Ribbon tab: "model" (the «3D-модель» tab of a part and of an assembly),
     * "part" or "assembly" only; the group goes at the end of it.
     * Use menu "settings" for the gear beside this module in Settings.
     * The same id again replaces the item. Choosing it calls on_action(id).
     * BZ_EARGUMENT: not JSON, or no id / label. */
    int32_t (*add_action)(const char* action_json);
    /* Greys an item out (0) or back (1). BZ_ENOTFOUND: no such item. */
    int32_t (*enable_action)(const char* id, int32_t enabled);
    /* Shows a panel, or redraws it with the same id (the host keeps no
     * state of its own: send the whole panel each time):
     *   {"id": "send", "title": "Продолжить на устройстве", "badge": "BreezCONN",
     *    "width": 440, "items": [
     *      {"type": "text", "text": "...", "secondary": 1},
     *      {"type": "mono", "text": "192.168.1.5:50213"},
     *      {"type": "note", "text": "...", "icon": "ui-info"},
     *      {"type": "status", "text": "Жду устройство…", "busy": 1},
     *      {"type": "link", "id": "help", "label": "Как это работает"},
     *      {"type": "button", "id": "copy", "label": "...", "style": "link"},
     *      {"type": "bitmap", "modules": ["1010...", ...], "size": 220},
     *      {"type": "image", "png": "<base64>", "width": 200},
     *      {"type": "choice", "id": "f1", "label": "Вал.bzc", "preview": "<path>",
     *       "options": ["С устройства", "Своё", "Оба"], "value": 0},
     *      {"type": "buttons", "items": [{"id": "ok", "label": "Применить",
     *       "style": "primary", "key": "Enter"}, ...]}]}
     * sdk/bz_panel.h of the module template writes it. A redraw keeps what the
     * user chose unless the module sends another "value".
     * BZ_EARGUMENT: not JSON or no id. */
    int32_t (*show_panel)(const char* panel_json);
    /* Closes a panel (no event). BZ_ENOTFOUND: not shown. */
    int32_t (*close_panel)(const char* id);

    /* During init() only, on the main thread. Copies the UTF-8 descriptor:
     * {"name":"example.inspect","description":"...","inputSchema":{"type":"object"},"changes":false}
     * Names are unique (also after MCP maps dots to underscores).
     * BZ_EARGUMENT: invalid descriptor, null handler or conflicting name.
     * Commands are removed on init failure or module unload. */
    int32_t (*register_command)(const char* descriptor_json, BzCommandFn handler);
    /* Publishes or replaces this module's single embedded Settings panel.
     * Main thread, during a host callback. Same JSON/items and button events
     * as show_panel. A number item (id, label, value) submits a numeric value.
     * Changing selection or leaving Settings does not send a close event.
     * The host removes the panel on unload. Check BZ_HAS before calling. */
    int32_t (*show_settings_panel)(const char* panel_json);
} BzHostApi;

/* Is `field` of a table there? (A table from an older build is shorter.)
 *   if (BZ_HAS(host, execute)) host->execute(...);                        */
#ifdef __cplusplus
#define BZ_HAS(table, field)                                                                                       \
    ((table)->struct_size >= static_cast<uint32_t>(                                                                \
                                 static_cast<size_t>(reinterpret_cast<const char*>(&(table)->field) -              \
                                                     reinterpret_cast<const char*>(table)) +                       \
                                 sizeof((table)->field)) &&                                                        \
     (table)->field != nullptr)
#else
#define BZ_HAS(table, field) \
    ((table)->struct_size >= (uint32_t)((size_t)((const char*)&(table)->field - (const char*)(table)) + sizeof((table)->field)) && \
     (table)->field != 0)
#endif

/* What a module offers BreezeCAD. */
typedef struct BzModuleApi {
    uint32_t abi_version; /* BZ_MODULE_ABI_VERSION the module was built with */
    uint32_t struct_size; /* sizeof(BzModuleApi) */

    /* Called once after loading. Non-zero: the module is not used and is
     * unloaded (the user sees it as failed). The host table stays valid
     * until shutdown. */
    int32_t (*init)(const BzHostApi* host);
    /* Called once before unloading (switching the module off, closing the program). */
    void (*shutdown)(void);

    /* --- added later; NULL or a shorter struct_size: not offered --------- */

    /* Main thread, after the module (or any module) called request_main(). */
    void (*main_tick)(void);

    /* --- module windows (BZ_MODULE_PANELS) ------------------------------- */

    /* Main thread: the user chose the module's item `id` (add_action). */
    void (*on_action)(const char* id);
    /* Main thread: something happened in a panel of the module:
     *   {"panel": "send", "id": "ok", "values": {"f1": 0}}
     * id: the button or link pressed; "close" when the user closed the panel
     * (Esc, the cross; the panel is gone then). values: every choice. */
    void (*on_panel_event)(const char* event_json);
} BzModuleApi;

/* The one symbol every module exports. */
typedef const BzModuleApi* (*BzModuleEntryFn)(void);
#define BZ_MODULE_ENTRY_NAME "bz_module_entry"

#ifdef __cplusplus
}
#endif

#endif /* BZ_MODULE_H */
