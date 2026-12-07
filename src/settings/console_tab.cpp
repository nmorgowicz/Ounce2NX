// The System tab: the last run, what is running (and ending it), and the
// HOME menu's icon cache. Also the About tab and the tab shown without games.
#include <cstdio>

#include "games.hpp"
#include "kit.hpp"
#include "screens.hpp"

namespace o2n::ui
{
namespace
{
std::string code(uint32_t rc)
{
    char t[16];
    std::snprintf(t, sizeof(t), "0x%x", rc);
    return t;
}

class ConsoleTab : public Page
{
  public:
    ConsoleTab()
    {
        content->addView(section("Last run"));
        content->addView(lastRun());
        content->addView(section("Running now"));
        appCard = card();
        content->addView(appCard);
        buildApp();
        fillApp();
        content->addView(section("HOME menu icons"));
        content->addView(icons());
        content->addView(section("Logs"));
        content->addView(logs());
    }

  private:
    brls::Box* appCard;

    brls::Label* lastLine;
    brls::Label* lastLog;

    brls::View* lastRun()
    {
        auto c = card();
        lastLine = text("", 19);
        c->addView(lastLine);
        lastLog = note("", 16);
        lastLog->setMarginTop(4);
        c->addView(lastLog);
        showLastRun();
        return c;
    }

    // Read again after Delete logs.
    void showLastRun()
    {
        std::string s, dir, game;
        if (!o2n::ui::lastRun(s, dir, game) || s.empty()) {
            lastLine->setText("No game has run yet.");
            lastLog->setVisibility(brls::Visibility::GONE);
            return;
        }
        lastLine->setText(game.empty() ? s : game + ": " + s);
        lastLog->setText("Log: " + dir + "/last.log");
        lastLog->setVisibility(brls::Visibility::VISIBLE);
    }

    brls::View* logs()
    {
        auto c = card();
        c->addView(note("Each game keeps its logs in its folder", 17));
        auto buttons = row();
        buttons->setMarginTop(14);
        auto b = button("Delete logs", ButtonKind::Danger, [this] {
            confirm("Delete the logs of every game?", "Delete", [this] {
                int left = deleteLogs();
                showLastRun();
                if (left) {
                    alert("Couldn't delete every log",
                          std::to_string(left) + (left == 1 ? " file" : " files") +
                              " could not be deleted.");
                } else {
                    toast("Logs deleted");
                }
            }, true);
        });
        b->setWidth(240);
        buttons->addView(b);
        c->addView(buttons);
        return c;
    }

    // The card's views are made once and updated in place: a dialog gives
    // focus back to the button that opened it, so none may be deleted.
    brls::Label* appLine = nullptr;
    brls::Label* appSub = nullptr;
    brls::Button* appEnd = nullptr;
    brls::Button* appRefresh = nullptr;

    void buildApp()
    {
        appLine = text("", 20);
        appCard->addView(appLine);
        appSub = note("", 16);
        appSub->setMarginTop(4);
        appCard->addView(appSub);
        auto buttons = row();
        buttons->setMarginTop(16);
        appEnd = button("End game", ButtonKind::Danger, [this] { endGame(); });
        appEnd->setWidth(240);
        appEnd->setMarginRight(16);
        buttons->addView(appEnd);
        appRefresh = button("Refresh", ButtonKind::Plain, [this] {
            refreshApp();
            fillApp();
        });
        appRefresh->setWidth(240);
        buttons->addView(appRefresh);
        appCard->addView(buttons);
    }

    void fillApp()
    {
        const O2nUiApp& a = runningApp();
        int g = runningGame();
        if (!a.pid) {
            appLine->setText("Nothing");
            appSub->setText("No game or app is open.");
        } else if (a.self) {
            appLine->setText("This app");
            appSub->setText("It runs in place of a game (title ID " + hex16(a.tid) + ").");
        } else if (g >= 0) {
            appLine->setText(games()[g].displayName());
            appSub->setText("Changes to its settings apply after a restart.");
        } else {
            appLine->setText("Another game or app");
            appSub->setText("Title ID " + hex16(a.tid) + ". Not an Ounce2NX game.");
        }
        bool canEnd = g >= 0;
        if (!canEnd && brls::Application::getCurrentFocus() == appEnd) {
            brls::Application::giveFocus(appRefresh);
        }
        appEnd->setVisibility(canEnd ? brls::Visibility::VISIBLE : brls::Visibility::GONE);
    }

    void endGame()
    {
        int g = runningGame();
        if (g < 0) {
            return;
        }
        confirm("End " + games()[g].displayName() + "?\n\nUnsaved progress is lost.", "End game",
                [this] {
                    uint32_t rc = o2n_ui_end_app(runningApp().pid);
                    refreshApp();
                    if (rc) {
                        alert("Couldn't end the game", "pm:shell answered " + code(rc) + ".");
                    } else {
                        toast("Game ended");
                    }
                    fillApp();
                },
                true);
    }

    brls::View* icons()
    {
        auto c = card();
        c->addView(note("Old icon or name after a reinstall? Empty the icon cache, then restart",
                        17));
        auto buttons = row();
        buttons->setMarginTop(14);
        auto b = button("Check icons", ButtonKind::Plain, [] { checkIcons(); });
        b->setWidth(240);
        buttons->addView(b);
        c->addView(buttons);
        return c;
    }

    static void checkIcons()
    {
        std::string report;
        for (Game& g : games()) {
            if (!g.hasInfo) {
                continue;
            }
            O2nUiIcon ic;
            uint32_t rc = o2n_ui_icon_compare(g.info->title_id, &ic);
            report += g.displayName() + ": ";
            if (rc) {
                report += "can't check (ns " + code(rc) + ")";
            } else if (!ic.cache_bytes || !ic.storage_bytes) {
                report += "an icon is missing";
            } else {
                report += ic.same ? "up to date" : "OLD ICON";
            }
            report += "\n";
        }
        if (report.empty()) {
            report = "No installed games to check.\n";
        }
        confirm(report + "\nEmpty the icon cache? Icons reload after a restart",
                "Empty cache", [] {
                    uint32_t rc = o2n_ui_icon_cache_clear();
                    if (rc) {
                        alert("Couldn't empty the cache", "ns answered " + code(rc) + ".");
                    } else {
                        alert("Cache emptied", "Restart the console to see the new icons.");
                    }
                });
    }
};

class AboutTab : public Page
{
  public:
    AboutTab()
    {
        auto c = card();
        c->addView(text("Ounce2NX " O2N_UI_VERSION, 28));
        auto n = note("Runs Switch 2 games on a Switch 1. Start games from the HOME menu; this "
                      "app only changes settings",
                      18);
        n->setMarginTop(4);
        c->addView(n);
        content->addView(c);
        content->addView(section("Files"));
        auto f = card();
        f->addView(note("Games: " + root() + "/games\nSettings: settings.ini in each game "
                        "folder\nLogs: logs in each game folder",
                        17));
        content->addView(f);
        content->addView(section("Open source"));
        auto l = card();
        l->addView(note("Ounce2NX: MIT\nborealis: Apache 2.0, with nanovg (zlib), yoga (MIT), "
                        "fmt (MIT), tinyxml2 (zlib), tweeny (MIT) and libpulsar (MIT)\n"
                        "Material icons: Apache 2.0\nlibnx: ISC\ndeko3d: zlib\nThe full "
                        "licence texts are in this app's romfs, in the folder licenses.",
                        17));
        content->addView(l);
    }
};

class NoGamesTab : public Page
{
  public:
    NoGamesTab()
    {
        auto c = card();
        c->addView(text("No games yet", 26));
        auto n = note("Upload a game with sdftp.py push-game, install its NSP, then reopen this "
                      "app. Games folder: " + root() + "/games",
                      18);
        n->setMarginTop(4);
        c->addView(n);
        content->addView(c);
    }
};
}

brls::View* makeConsoleTab()
{
    return new ConsoleTab();
}

brls::View* makeAboutTab()
{
    return new AboutTab();
}

brls::View* makeNoGamesTab()
{
    return new NoGamesTab();
}

namespace
{
brls::TabFrame* g_tabs = nullptr;

void fillTabs(brls::TabFrame* tabs)
{
    if (games().empty()) {
        tabs->addTab("Games", [] { return makeNoGamesTab(); });
    }
    for (size_t k = 0; k < games().size(); k++) {
        tabs->addTab(games()[k].displayName(), [k] { return makeGameTab((int)k); });
    }
    tabs->addSeparator();
    tabs->addTab("System", [] { return makeConsoleTab(); });
    tabs->addTab("About", [] { return makeAboutTab(); });
}
}

void reloadTabs(int focus)
{
    loadGames();
    refreshApp();
    g_tabs->clearTabs();
    fillTabs(g_tabs);
    int last = games().empty() ? 0 : (int)games().size() - 1;
    g_tabs->focusTab(focus < 0 ? 0 : focus > last ? last : focus);
}

brls::Activity* mainActivity()
{
    auto tabs = new brls::TabFrame();
    g_tabs = tabs;
    fillTabs(tabs);
    tabs->getAppletFrameItem()->title = "Ounce2NX";
    tabs->getAppletFrameItem()->setIconFromRes("img/o2n_icon.png");
    auto frame = new brls::AppletFrame(tabs);
    return new brls::Activity(frame);
}
}
