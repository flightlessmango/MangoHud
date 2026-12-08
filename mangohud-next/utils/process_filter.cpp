#include "process_filter.h"
#include "file_utils.h"
#include "string_utils.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <link.h>
#include <sstream>

namespace mangohud_filter {
namespace {

std::string ascii_lower(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (unsigned char ch : sv)
        out.push_back(static_cast<char>(std::tolower(ch)));
    return out;
}

std::string strip_yaml_quotes(std::string_view sv) {
    std::string trimmed = trim_copy(std::string(sv));
    if (trimmed.size() >= 2) {
        if ((trimmed.front() == '"' && trimmed.back() == '"') ||
            (trimmed.front() == '\'' && trimmed.back() == '\'')) {
            return trimmed.substr(1, trimmed.size() - 2);
        }
    }
    return trimmed;
}

std::string strip_yaml_comment(std::string_view line) {
    bool in_single = false;
    bool in_double = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char ch = line[i];
        if (ch == '\'' && !in_double)
            in_single = !in_single;
        else if (ch == '"' && !in_single)
            in_double = !in_double;
        else if (ch == '#' && !in_single && !in_double)
            return std::string(line.substr(0, i));
    }
    return std::string(line);
}

bool glob_match_ci(std::string_view pattern, std::string_view text) {
    size_t pi = 0;
    size_t ti = 0;
    size_t star_pi = std::string_view::npos;
    size_t star_ti = 0;

    while (ti < text.size()) {
        if (pi < pattern.size() &&
            (std::tolower(static_cast<unsigned char>(pattern[pi])) ==
             std::tolower(static_cast<unsigned char>(text[ti])))) {
            ++pi;
            ++ti;
        } else if (pi < pattern.size() && pattern[pi] == '*') {
            star_pi = pi++;
            star_ti = ti;
        } else if (star_pi != std::string_view::npos) {
            pi = star_pi + 1;
            ti = ++star_ti;
        } else {
            return false;
        }
    }
    while (pi < pattern.size() && pattern[pi] == '*')
        ++pi;
    return pi == pattern.size();
}

bool pattern_matches_identity(std::string_view pattern, const ProcessIdentity& id) {
    if (pattern.empty())
        return false;
    if (pattern.find('/') != std::string_view::npos)
        return !id.exe_path.empty() && glob_match_ci(pattern, id.exe_path);
    if (!id.proc_name.empty() && glob_match_ci(pattern, id.proc_name))
        return true;
    if (!id.host_exe.empty() && glob_match_ci(pattern, id.host_exe))
        return true;
    return false;
}

bool parse_yaml_bool(std::string_view value, bool fallback) {
    const auto lower = ascii_lower(strip_yaml_quotes(value));
    if (lower == "true" || lower == "1" || lower == "yes")
        return true;
    if (lower == "false" || lower == "0" || lower == "no")
        return false;
    return fallback;
}

void parse_inline_yaml_list(std::string_view raw, std::vector<std::string>& out) {
    auto s = trim_copy(std::string(raw));
    if (s.size() < 2 || s.front() != '[' || s.back() != ']')
        return;
    s = s.substr(1, s.size() - 2);
    std::stringstream ss(s);
    std::string item;
    while (std::getline(ss, item, ',')) {
        auto cleaned = strip_yaml_quotes(item);
        if (!cleaned.empty())
            out.push_back(std::move(cleaned));
    }
}

int count_indent(std::string_view line) {
    int count = 0;
    while (count < static_cast<int>(line.size()) && line[count] == ' ')
        ++count;
    return count;
}

static constexpr std::array kDefaultBlacklist = {
    // Classic MangoHud defaults (launchers, Steam helpers, VR, probes)
    "Amazon Games UI.exe",
    "Battle.net.exe",
    "BethesdaNetLauncher.exe",
    "CypressLauncher.exe",
    "EADesktop.exe",
    "EACefSubProcess.exe",
    "EALauncher.exe",
    "EALaunchHelper.exe",
    "EpicGamesLauncher.exe",
    "EpicWebHelper.exe",
    "explorer.exe",
    "ffxivlauncher.exe",
    "ffxivlauncher64.exe",
    "FrostyModManager.exe",
    "GalaxyClient.exe",
    "gamescope",
    "GardenGate_Launcher.exe",
    "gldriverquery",
    "halloy",
    "IGOProxy.exe",
    "IGOProxy64.exe",
    "iexplore.exe",
    "InsurgencyEAC.exe",
    "KanvasLauncher.exe",
    "LanSlayer_Launcher.exe",
    "Launcher",
    "LeagueClient.exe",
    "LeagueClientUxRender.exe",
    "MarneLauncher.exe",
    "MarvelRivals_Launcher.exe",
    "monado-service",
    "Origin.exe",
    "OriginThinSetupInternal.exe",
    "plutonium.exe",
    "plutonium-launcher-win32.exe",
    "REDlauncher.exe",
    "REDprelauncher.exe",
    "RSI Launcher.exe",
    "rundll32.exe",
    "SocialClubHelper.exe",
    "StarCitizen_Launcher.exe",
    "steam",
    "Steam.exe",
    "steamwebhelper",
    "steamwebhelper.exe",
    "tabtip.exe",
    "UplayWebCore.exe",
    "vrcompositor",
    "vulkandriverquery",

    // CachyOS / Package Managers / App Stores
    "cachyos-pi",
    "cachyos-hello",
    "cachyos-kernel-manager",
    "cachyos-rate-mirrors",
    "octopi",
    "pamac-manager",
    "pamac-installer",
    "discover",
    "plasma-discover",
    "bauh",
    "yumex",
    "bazzar",
    "gnome-software",
    "synaptic",
    "dnfdragora",
    "apper",

    // Overlay / GPU / Wine Control Utilities & Linux Launchers
    "goverlay",
    "lact",
    "lact-gui",
    "corectrl",
    "coolercontrol",
    "coolercontrold",
    "mangohud-server",
    "lsfg-vk-ui",
    "protonplus",
    "protonup-qt",
    "pupgui2",
    "qt6ct",
    "qt5ct",
    "nwg-look",
    "lxappearance",
    "lutris",
    "heroic",
    "bottles",
    "com.usebottles.bottles",
    "prismlauncher",
    "atlauncher",
    "modrinth-app",
    "r2modman",
    "minigalaxy",
    "rare",
    "cartridges",
    "faugus-launcher",
    "zenity",
    "kdialog",
    "yad",
    "mangoplot",

    // KDE Desktop Components & Apps
    "plasmashell",
    "kwin*",
    "krunner",
    "kded5",
    "kded6",
    "ksmserver",
    "ksplashqml",
    "kscreenlocker_greet",
    "systemsettings",
    "dolphin",
    "konsole",
    "kate",
    "kwrite",
    "okular",
    "gwenview",
    "ark",
    "spectacle",
    "elisa",
    "kcalc",
    "kwalletmanager5",
    "kwalletd6",
    "kinfocenter",
    "ksysguard",
    "plasma-*",
    "polkit-kde-authentication-agent-1",
    "xdg-desktop-portal*",
    "drkonqi",
    "kactivitymanagerd",
    "neochat",
    "akregator",
    "kmail",
    "kontact",
    "partitionmanager",
    "kcmshell*",
    "kioworker",

    // GNOME / XFCE / Desktop Utilities & Terminals
    "nautilus",
    "nemo",
    "thunar",
    "pcmanfm",
    "gnome-shell",
    "gnome-control-center",
    "gnome-terminal",
    "gnome-calculator",
    "gnome-system-monitor",
    "ptyxis",
    "kgx",
    "loupe",
    "eog",
    "evince",
    "totem",
    "file-roller",
    "pavucontrol",
    "easyeffects",
    "helvum",
    "qpwgraph",
    "alacritty",
    "kitty",
    "wezterm",
    "wezterm-gui",
    "ghostty",
    "xfce4-terminal",
    "foot",

    // Web Browsers & WebView Processes
    "firefox",
    "firefox-bin",
    "librewolf",
    "zen",
    "zen-bin",
    "floorp",
    "waterfox",
    "thunderbird",
    "chromium",
    "chrome",
    "google-chrome",
    "google-chrome-stable",
    "brave",
    "brave-bin",
    "vivaldi-bin",
    "opera",
    "microsoft-edge",
    "epiphany",
    "falkon",
    "qutebrowser",
    "tor-browser",
    "WebKitWebProcess",
    "WebKitNetworkProcess",
    "QtWebEngineProcess",

    // Desktop Electron / Chat / Media / Productivity
    "electron*",
    "discord",
    "vesktop",
    "vencorddesktop",
    "armcord",
    "slack",
    "teams-for-linux",
    "telegram-desktop",
    "telegram",
    "signal-desktop",
    "element-desktop",
    "obsidian",
    "code",
    "code-oss",
    "codium",
    "vscodium",
    "cursor",
    "zed",
    "zed-editor",
    "spotify",
    "vlc",
    "libreoffice",
    "soffice.bin",
    "gimp",
    "inkscape",
    "krita",
    "bitwig-studio",
    "ghb",
    "audacity",
    "kdenlive",
    "shotcut",
};

static constexpr std::array kDesktopToolkitPrefixes = {
    "libkf6",
    "libkf5",
    "libappstreamqt",
    "libappstream",
    "libpackagekit",
    "libalpm",
    "libadwaita-1",
    "libgtk-4",
    "libqt6webenginecore",
    "libqt5webenginecore",
    "libwebkit2gtk",
    "libwebkitgtk",
    "libqt6pas",
};

bool has_desktop_toolkit_library(const ProcessIdentity& id) {
    if (id.is_wine)
        return false;
    for (const auto& soname : id.loaded_sonames) {
        const auto lower = ascii_lower(soname);
        for (const auto prefix : kDesktopToolkitPrefixes) {
            if (lower.rfind(prefix, 0) == 0)
                return true;
        }
    }
    return false;
}

bool is_browser_or_cef_subprocess(const ProcessIdentity& id) {
    if (id.is_wine)
        return false;
    for (const auto& arg : id.cmdline_args) {
        if (arg == "--type=gpu-process" || arg == "--type=renderer" ||
            arg == "--type=utility" || arg == "--type=zygote" ||
            arg == "--type=broker" || arg == "--type=ppapi") {
            return true;
        }
    }
    return false;
}

int collect_phdr_cb(struct dl_phdr_info* info, size_t, void* data) {
    if (!info || !info->dlpi_name || !info->dlpi_name[0])
        return 0;
    auto* out = static_cast<std::vector<std::string>*>(data);
    std::string_view path(info->dlpi_name);
    const auto slash = path.find_last_of('/');
    if (slash != std::string_view::npos)
        path.remove_prefix(slash + 1);
    if (!path.empty())
        out->emplace_back(path);
    return 0;
}

} // namespace

std::string default_yaml_config_path() {
    const std::string dir = get_config_dir();
    if (dir.empty())
        return {};
    return dir + "/MangoHud/MangoHud.yml";
}

ProcessIdentity collect_self_identity() {
    ProcessIdentity id;
    id.exe_path = get_exe_path();
    id.host_exe = get_basename(std::string(id.exe_path));
    const auto wine_name = get_wine_exe_name(true);
    if (!wine_name.empty()) {
        id.is_wine = true;
        id.proc_name = wine_name;
    } else {
        id.proc_name = id.host_exe;
    }

    std::ifstream cmd("/proc/self/cmdline");
    if (cmd) {
        std::string arg;
        while (id.cmdline_args.size() < 32 && std::getline(cmd, arg, '\0')) {
            if (!arg.empty())
                id.cmdline_args.push_back(std::move(arg));
        }
    }

    if (!id.is_wine) {
        const auto host_lower = ascii_lower(id.host_exe);
        if (host_lower == "wine" || host_lower == "wine64") {
            for (const auto& arg : id.cmdline_args) {
                if (ends_with(arg, ".exe", true)) {
                    id.is_wine = true;
                    break;
                }
            }
        }
    }

    if (!id.is_wine)
        dl_iterate_phdr(collect_phdr_cb, &id.loaded_sonames);

    return id;
}

FilterOptions load_yaml_filter_options(const std::string& yaml_path) {
    FilterOptions opts;
    if (yaml_path.empty())
        return opts;

    std::ifstream in(yaml_path);
    if (!in)
        return opts;

    bool in_options = false;
    int options_indent = -1;
    std::string active_list_key;
    int active_list_indent = -1;

    std::string raw_line;
    while (std::getline(in, raw_line)) {
        const std::string line = strip_yaml_comment(raw_line);
        const std::string trimmed = trim_copy(line);
        if (trimmed.empty())
            continue;

        const int indent = count_indent(line);

        if (!in_options) {
            if (indent == 0 && (trimmed == "options:" || trimmed.rfind("options:", 0) == 0)) {
                in_options = true;
                options_indent = indent;
            }
            continue;
        }

        if (indent <= options_indent) {
            in_options = false;
            active_list_key.clear();
            continue;
        }

        if (!active_list_key.empty()) {
            if (indent > active_list_indent && trimmed.rfind("- ", 0) == 0) {
                auto val = strip_yaml_quotes(trimmed.substr(2));
                if (!val.empty()) {
                    if (active_list_key == "blacklist")
                        opts.blacklist.push_back(std::move(val));
                    else if (active_list_key == "allowlist")
                        opts.allowlist.push_back(std::move(val));
                }
                continue;
            }
            if (indent == active_list_indent && trimmed.rfind("- ", 0) == 0) {
                auto val = strip_yaml_quotes(trimmed.substr(2));
                if (!val.empty()) {
                    if (active_list_key == "blacklist")
                        opts.blacklist.push_back(std::move(val));
                    else if (active_list_key == "allowlist")
                        opts.allowlist.push_back(std::move(val));
                }
                continue;
            }
            active_list_key.clear();
        }

        const auto colon = trimmed.find(':');
        if (colon == std::string::npos)
            continue;

        const std::string key = trim_copy(trimmed.substr(0, colon));
        const std::string val = trim_copy(trimmed.substr(colon + 1));

        if (key == "blacklist" || key == "allowlist") {
            auto& target = (key == "blacklist") ? opts.blacklist : opts.allowlist;
            if (!val.empty()) {
                parse_inline_yaml_list(val, target);
            } else {
                active_list_key = key;
                active_list_indent = indent;
            }
        } else if (key == "allowlist_only" && !val.empty()) {
            opts.allowlist_only = parse_yaml_bool(val, opts.allowlist_only);
        } else if (key == "desktop_blacklist" && !val.empty()) {
            opts.desktop_blacklist = parse_yaml_bool(val, opts.desktop_blacklist);
        }
    }

    return opts;
}

bool matches_pattern_list(const ProcessIdentity& id, const std::vector<std::string>& patterns) {
    for (const auto& pattern : patterns) {
        if (pattern_matches_identity(pattern, id))
            return true;
    }
    return false;
}

bool matches_default_blacklist(std::string_view name) {
    if (name.empty())
        return false;
    for (const auto pattern : kDefaultBlacklist) {
        if (glob_match_ci(pattern, name))
            return true;
    }
    return false;
}

bool is_engine_blacklisted(std::string_view engine_name) {
    if (engine_name.empty())
        return false;
    return ascii_lower(engine_name) == "gtk";
}

FilterDecision evaluate_process_filter(const ProcessIdentity& id, const FilterOptions& opts, bool check_env) {
    FilterDecision out;
    bool forced = false;
    bool env_allowed = false;
    if (check_env) {
        if (const char* disable_env = std::getenv("DISABLE_MANGOHUD_NEXT");
            disable_env && std::strcmp(disable_env, "1") == 0) {
            out.disabled = true;
            out.reason = "DISABLE_MANGOHUD_NEXT=1";
            return out;
        }

        const char* force_env = std::getenv("MANGOHUD_NEXT_FORCE");
        forced = force_env && std::strcmp(force_env, "1") == 0;
        const char* allow_env = std::getenv("MANGOHUD_NEXT_ALLOW");
        env_allowed = forced || (allow_env && std::strcmp(allow_env, "1") == 0);
    }

    if (!forced && matches_pattern_list(id, opts.blacklist)) {
        out.disabled = true;
        out.reason = "user blacklist";
        return out;
    }

    const bool in_allowlist = matches_pattern_list(id, opts.allowlist);
    out.allowlisted = in_allowlist || env_allowed;

    if (opts.allowlist_only && !out.allowlisted) {
        out.disabled = true;
        out.reason = "not in allowlist (allowlist_only)";
        return out;
    }

    if (out.allowlisted) {
        out.disabled = false;
        out.reason = env_allowed ? "MANGOHUD_NEXT_ALLOW=1" : "user allowlist";
        return out;
    }

    if (opts.desktop_blacklist) {
        if (matches_default_blacklist(id.proc_name) || matches_default_blacklist(id.host_exe)) {
            out.disabled = true;
            out.reason = "default desktop/launcher blacklist";
            return out;
        }
        if (has_desktop_toolkit_library(id)) {
            out.disabled = true;
            out.reason = "desktop toolkit library heuristic";
            return out;
        }
        if (is_browser_or_cef_subprocess(id)) {
            out.disabled = true;
            out.reason = "browser/CEF subprocess heuristic";
            return out;
        }
    }

    return out;
}

bool is_process_allowlisted_local() {
    if (const char* allow_env = std::getenv("MANGOHUD_NEXT_ALLOW");
        allow_env && std::strcmp(allow_env, "1") == 0)
        return true;
    if (const char* force_env = std::getenv("MANGOHUD_NEXT_FORCE");
        force_env && std::strcmp(force_env, "1") == 0)
        return true;

    const auto id = collect_self_identity();
    const auto opts = load_yaml_filter_options(default_yaml_config_path());
    return matches_pattern_list(id, opts.allowlist);
}

} // namespace mangohud_filter
