#include "process_filter.h"

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <unistd.h>

using namespace mangohud_filter;

int main() {
    // 1. cachyos-pi and common desktop/GPU control apps are blocked by default
    {
        FilterOptions opts;
        ProcessIdentity pi;
        pi.proc_name = "cachyos-pi";
        pi.host_exe = "cachyos-pi";
        pi.exe_path = "/usr/bin/cachyos-pi";
        assert(evaluate_process_filter(pi, opts).disabled);

        for (const char* app : {"goverlay", "lact", "corectrl", "dolphin", "konsole",
                                "plasmashell", "firefox", "chromium", "discord", "steam"}) {
            ProcessIdentity desktop;
            desktop.proc_name = app;
            desktop.host_exe = app;
            assert(evaluate_process_filter(desktop, opts).disabled);
        }
    }

    // 2. Real games, Wine games, benchmarks, and Qt emulators are NOT blocked
    {
        FilterOptions opts;
        for (const char* game : {"vkcube", "glxgears", "ClassifiedFrance44.exe",
                                 "rpcs3", "pcsx2-qt", "dolphin-emu", "cs2"}) {
            ProcessIdentity id;
            id.proc_name = game;
            id.host_exe = game;
            assert(!evaluate_process_filter(id, opts).disabled);
        }

        // Emulators use Qt6Widgets/Qt6Gui, not KDE Frameworks
        ProcessIdentity emu;
        emu.proc_name = "pcsx2-qt";
        emu.host_exe = "pcsx2-qt";
        emu.loaded_sonames = {"libQt6Widgets.so.6", "libQt6Gui.so.6", "libSDL2-2.0.so.0"};
        assert(!evaluate_process_filter(emu, opts).disabled);
    }

    // 3. Desktop toolkit library heuristic catches renamed KDE/GTK4/AppStream/Qt6Pas apps
    {
        FilterOptions opts;
        ProcessIdentity kde_app;
        kde_app.proc_name = "custom-kde-tool";
        kde_app.host_exe = "custom-kde-tool";
        kde_app.loaded_sonames = {"libKF6WidgetsAddons.so.6", "libQt6Widgets.so.6"};
        assert(evaluate_process_filter(kde_app, opts).disabled);

        ProcessIdentity gtk4_app;
        gtk4_app.proc_name = "custom-gtk4-tool";
        gtk4_app.host_exe = "custom-gtk4-tool";
        gtk4_app.loaded_sonames = {"libadwaita-1.so.0", "libgtk-4.so.1"};
        assert(evaluate_process_filter(gtk4_app, opts).disabled);

        // Wine games ignore native toolkit heuristics
        ProcessIdentity wine_app = kde_app;
        wine_app.is_wine = true;
        assert(!evaluate_process_filter(wine_app, opts).disabled);
    }

    // 4. Allowlist rescues built-in/heuristic desktop apps; allowlist_only blocks non-listed apps
    {
        FilterOptions opts;
        opts.allowlist = {"cachyos-pi"};
        ProcessIdentity pi;
        pi.proc_name = "cachyos-pi";
        pi.host_exe = "cachyos-pi";
        pi.loaded_sonames = {"libAppStreamQt.so.3"};
        assert(!evaluate_process_filter(pi, opts).disabled);

        opts.allowlist_only = true;
        ProcessIdentity game;
        game.proc_name = "vkcube";
        game.host_exe = "vkcube";
        assert(evaluate_process_filter(game, opts).disabled);
    }

    // 5. YAML parser parses inline & block lists + booleans under options
    {
        const std::string tmp = "/tmp/mangohud-filter-test-" + std::to_string(getpid()) + ".yml";
        {
            std::ofstream out(tmp);
            out << "options:\n"
                << "  desktop_blacklist: true\n"
                << "  allowlist_only: false\n"
                << "  blacklist:\n"
                << "    - my-custom-app\n"
                << "    - \"another-app\"\n"
                << "  allowlist: [vkcube, my-allowed-qt]\n"
                << "hud_table:\n"
                << "  rows: []\n";
        }
        const auto parsed = load_yaml_filter_options(tmp);
        std::filesystem::remove(tmp);
        assert(parsed.desktop_blacklist == true);
        assert(parsed.allowlist_only == false);
        assert(parsed.blacklist.size() == 2);
        assert(parsed.blacklist[0] == "my-custom-app");
        assert(parsed.blacklist[1] == "another-app");
        assert(parsed.allowlist.size() == 2);
        assert(parsed.allowlist[0] == "vkcube");
        assert(parsed.allowlist[1] == "my-allowed-qt");
    }

    assert(is_engine_blacklisted("GTK"));
    assert(!is_engine_blacklisted("DXVK"));

    // 6. Server-side evaluation (check_env = false) ignores DISABLE_MANGOHUD_NEXT=1 in server env
    {
        setenv("DISABLE_MANGOHUD_NEXT", "1", 1);
        FilterOptions opts;
        ProcessIdentity game;
        game.proc_name = "vkcube";
        game.host_exe = "vkcube";
        assert(!evaluate_process_filter(game, opts, false).disabled);
        assert(evaluate_process_filter(game, opts, true).disabled);
        unsetenv("DISABLE_MANGOHUD_NEXT");
    }
    return 0;
}
