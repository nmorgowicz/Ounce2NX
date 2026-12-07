// Remove: a game's files on the SD card by part (Remove files), or all of
// them (Uninstall game). What may go and in which order is o2n/remove.h;
// this file only draws it. The deletes run off the UI thread.
#include <atomic>
#include <deque>
#include <memory>

#include "games.hpp"
#include "kit.hpp"
#include "screens.hpp"

extern "C" {
#include "o2n/remove.h"
}

namespace o2n::ui
{
namespace
{
std::string titleOf(const Game& g)
{
    if (!g.hasInfo) {
        return "";
    }
    char t[O2N_NAME_MAX];
    o2n_title_file_name(g.info->name, g.folder.c_str(), t, sizeof(t));
    return t;
}

// A target's path as the player reads it: from the game's folder, or
// install/<file>.
std::string shortPath(const Game& g, const std::string& path)
{
    std::string game = g.dir() + "/";
    std::string install = root() + "/";
    if (path.rfind(game, 0) == 0) {
        return path.substr(game.size());
    }
    if (path.rfind(install, 0) == 0) {
        return path.substr(install.size());
    }
    return path;
}

struct Job
{
    std::string folder, title;
    O2nRemovePlan plan;
    std::atomic<uint32_t> removed{0};
    std::atomic<bool> finished{false}; // set before the dialog closes
    bool ok = false;
    char err[O2N_PATH_MAX + 64] = "";
};

void tick(std::shared_ptr<Job> job, brls::Label* line);

// Runs the job with a dialog that counts the files, then `after` on the UI
// thread once the dialog has closed.
void runJob(std::shared_ptr<Job> job, std::function<void(Job&)> after)
{
    auto box = column();
    box->setPadding(40, 40, 40, 40);
    auto line = text("Removing", 22);
    box->addView(line);
    auto d = new brls::Dialog(box);
    d->setCancelable(false);
    d->open();
    brls::async([job, line, d, after] {
        job->ok = o2n_remove_run(
                      root().c_str(), job->folder.c_str(), job->title.c_str(), &job->plan,
                      [](void* ctx, uint32_t n) {
                          auto j = static_cast<Job*>(ctx);
                          j->removed = n;
                      },
                      job.get(), job->err, sizeof(job->err)) == 0;
        job->finished = true;
        brls::sync([job, d, after] { d->close([job, after] { after(*job); }); });
    });
    tick(job, line);
}

// The count, every 200 ms while the job runs (delays run on the UI thread,
// so the label is still there while `finished` is false).
void tick(std::shared_ptr<Job> job, brls::Label* line)
{
    brls::delay(200, [job, line] {
        if (job->finished) {
            return;
        }
        line->setText("Removing (" + std::to_string(job->removed.load()) + ")");
        tick(job, line);
    });
}

class RemovePage : public Page
{
  public:
    explicit RemovePage(int index) : index(index)
    {
        Game& g = games()[index];
        title = titleOf(g);
        content->addView(section("On the SD card"));
        // A plan for each part: the shader pack's list holds the fix pack
        // too, and the fix pack still gets its own row.
        static O2nRemovePlan plan;
        char err[256];
        for (unsigned part = 0; part < O2N_RM_PARTS; part++) {
            if (o2n_remove_plan(root().c_str(), g.folder.c_str(), title.c_str(),
                                O2N_RM_BIT(part), &plan, err, sizeof(err)) != 0) {
                content->addView(text(err, 19));
                return;
            }
            std::vector<std::string> names;
            for (uint32_t k = 0; k < plan.count; k++) {
                names.push_back(shortPath(g, plan.t[k].path));
            }
            if (!names.empty()) {
                addRow(part, names);
            }
        }
        if (settings.empty()) {
            content->addView(note("Nothing to remove", 17));
            return;
        }
        auto buttons = row();
        buttons->setMarginTop(24);
        auto b = button("Remove", ButtonKind::Danger, [this] { ask(); });
        b->setWidth(240);
        buttons->addView(b);
        content->addView(buttons);
    }

  private:
    int index;
    std::string title;
    uint32_t chosen = 0;
    std::deque<Setting> settings;

    void addRow(unsigned part, const std::vector<std::string>& names)
    {
        settings.emplace_back();
        Setting& s = settings.back();
        auto cell = new brls::BooleanCell();
        cell->init(o2n_remove_title(part), false, [this, part](bool on) {
            chosen = on ? chosen | O2N_RM_BIT(part) : chosen & ~O2N_RM_BIT(part);
        });
        s.cell = cell;
        addSetting(content, s);
        std::string n;
        for (size_t k = 0; k < names.size() && k < 4; k++) {
            n += (k ? ", " : "") + names[k];
        }
        if (names.size() > 4) {
            n += " and " + std::to_string(names.size() - 4) + " more";
        }
        setNote(s, n);
    }

    void ask()
    {
        if (!chosen) {
            toast("Choose what to remove");
            return;
        }
        Game& g = games()[index];
        std::string list;
        for (unsigned part = 0; part < O2N_RM_PARTS; part++) {
            if (chosen & O2N_RM_BIT(part)) {
                list += std::string("\n") + o2n_remove_title(part);
            }
        }
        int at = index;
        uint32_t parts = chosen;
        confirm("Remove from " + g.displayName() + "?\n" + list, "Remove",
                [at, parts] { removeParts(at, parts); }, true);
    }

    static void removeParts(int index, uint32_t parts)
    {
        Game& g = games()[index];
        auto job = std::make_shared<Job>();
        job->folder = g.folder;
        job->title = titleOf(g);
        if (o2n_remove_plan(root().c_str(), job->folder.c_str(), job->title.c_str(), parts,
                            &job->plan, job->err, sizeof(job->err)) != 0) {
            alert("Couldn't remove", job->err);
            return;
        }
        runJob(job, [index](Job& j) {
            bool ok = j.ok;
            std::string err = j.err;
            // Back to the game's tab, read again from the card.
            brls::Application::popActivity(brls::TransitionAnimation::FADE, [index, ok, err] {
                reloadTabs(index);
                if (ok) {
                    toast("Removed");
                } else {
                    alert("Couldn't remove everything", err + "\n\nRemove again to go on.");
                }
            });
        });
    }
};

void uninstall(int index)
{
    Game& g = games()[index];
    auto job = std::make_shared<Job>();
    job->folder = g.folder;
    job->title = titleOf(g);
    if (o2n_remove_plan(root().c_str(), job->folder.c_str(), job->title.c_str(),
                        O2N_RM_BIT(O2N_RM_GAME), &job->plan, job->err, sizeof(job->err)) != 0) {
        alert("Couldn't uninstall", job->err);
        return;
    }
    std::string what;
    for (uint32_t k = 0; k < job->plan.count; k++) {
        what += (k ? " and " : "") + shortPath(g, job->plan.t[k].path);
    }
    if (what == "") {
        what = "games/" + g.folder;
    }
    confirm("Uninstall " + g.displayName() + "?\n\nDeletes " + what + " on the SD card.",
            "Uninstall", [index, job] {
                runJob(job, [index](Job& j) {
                    reloadTabs(index);
                    if (j.ok) {
                        alert("Uninstalled",
                              "Delete the title in System Settings > Data Management.");
                    } else {
                        alert("Couldn't uninstall everything",
                              std::string(j.err) + "\n\nUninstall again to go on.");
                    }
                });
            },
            true);
}
}

brls::View* removeCard(int index)
{
    auto c = card();
    c->addView(note("Delete this game's files on the SD card", 17));
    auto buttons = row();
    buttons->setMarginTop(14);
    auto files = button("Remove files", ButtonKind::Plain, [index] {
        auto page = new RemovePage(index);
        auto frame = new brls::AppletFrame(page);
        frame->setTitle("Remove from " + games()[index].displayName());
        brls::Application::pushActivity(new brls::Activity(frame));
    });
    files->setWidth(240);
    buttons->addView(files);
    auto all = button("Uninstall game", ButtonKind::Danger, [index] { uninstall(index); });
    all->setWidth(240);
    all->setMarginLeft(16);
    buttons->addView(all);
    c->addView(buttons);
    return c;
}
}
