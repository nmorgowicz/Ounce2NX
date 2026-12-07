#include "games.hpp"

#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define o2n_mkdir(path) _mkdir(path)
#else
#include <unistd.h>
#define o2n_mkdir(path) mkdir((path), 0777)
#endif

#include <cstdio>

extern "C" {
#include "o2n/dump.h"
}

namespace o2n::ui
{
namespace
{
std::vector<Game> g_games;
O2nUiApp g_app;
int g_appGame = -1;
}

std::string Game::displayName() const
{
    return hasInfo && info->name[0] ? std::string(info->name) : folder;
}

std::string Game::dir() const
{
    return root() + "/games/" + folder;
}

std::string Game::settingsPath() const
{
    return dir() + "/" + O2N_SETTINGS_NAME;
}

std::string root()
{
    return o2n_ui_root();
}

std::string logDir()
{
    return root() + "/logs";
}

void loadGames()
{
    o2n_mkdir(root().c_str());
    std::string games = root() + "/games";
    o2n_mkdir(games.c_str());
    static char names[32][O2N_NAME_MAX];
    int n = o2n_dump_list(games.c_str(), names, 32);
    g_games.clear();
    for (int k = 0; k < n; k++) {
        Game g;
        g.folder = names[k];
        g.info = std::make_unique<O2nGameInfo>();
        std::string p = g.dir() + "/" + O2N_GAME_INFO_NAME;
        g.hasInfo = o2n_game_info_load(g.info.get(), p.c_str());
        g_games.push_back(std::move(g));
    }
    refreshApp();
}

std::vector<Game>& games()
{
    return g_games;
}

const O2nUiApp& runningApp()
{
    return g_app;
}

void refreshApp()
{
    o2n_ui_running_app(&g_app);
    g_appGame = -1;
    for (size_t k = 0; k < g_games.size(); k++) {
        if (g_app.tid && g_games[k].hasInfo && g_games[k].info->title_id == g_app.tid) {
            g_appGame = (int)k;
        }
    }
}

int runningGame()
{
    return g_app.self ? -1 : g_appGame;
}

std::string readText(const std::string& path, size_t limit)
{
    FILE* f = std::fopen(path.c_str(), "r");
    if (!f) {
        return "";
    }
    std::string s(limit, '\0');
    size_t n = std::fread(&s[0], 1, limit, f);
    std::fclose(f);
    s.resize(n);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) {
        s.pop_back();
    }
    return s;
}

std::string hex16(uint64_t v)
{
    char b[24];
    std::snprintf(b, sizeof(b), "%016llX", (unsigned long long)v);
    return b;
}
}
