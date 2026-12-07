#include "games.hpp"

#include <dirent.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define o2n_mkdir(path) _mkdir(path)
#else
#include <unistd.h>
#define o2n_mkdir(path) mkdir((path), 0777)
#endif

#include <cstdio>
#include <ctime>
#include <utility>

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

std::string Game::logDir() const
{
    return dir() + "/" + O2N_GAME_LOG_DIR;
}

std::string logDir()
{
    return root() + "/logs";
}

bool lastRun(std::string& summary, std::string& dir, std::string& game)
{
    std::vector<std::pair<std::string, std::string>> dirs = { { logDir(), "" } };
    for (const Game& g : g_games) {
        dirs.push_back({ g.logDir(), g.displayName() });
    }
    // A card without file times gives 0 for each: then the last game found.
    time_t newest = 0;
    bool found = false;
    for (auto& [d, name] : dirs) {
        struct stat st;
        if (stat((d + "/last-summary.txt").c_str(), &st) == 0 &&
            (!found || st.st_mtime >= newest)) {
            newest = st.st_mtime;
            dir = d;
            game = name;
            found = true;
        }
    }
    if (!found) {
        return false;
    }
    summary = readText(dir + "/last-summary.txt", 600);
    return true;
}

int deleteLogs()
{
    std::vector<std::string> dirs = { logDir() };
    for (const Game& g : g_games) {
        dirs.push_back(g.logDir());
    }
    int left = 0;
    for (const std::string& d : dirs) {
        DIR* dp = opendir(d.c_str());
        if (!dp) {
            continue;
        }
        std::vector<std::string> files;
        while (struct dirent* e = readdir(dp)) {
            std::string p = d + "/" + e->d_name;
            struct stat st;
            if (stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
                files.push_back(p);
            }
        }
        closedir(dp);
        for (const std::string& p : files) {
            left += std::remove(p.c_str()) != 0;
        }
    }
    return left;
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
