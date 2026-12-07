// Setup: the checkout whose tools run, and what this computer has for each
// part of the work (the engine's doctor), with how to get what is missing.
// Ready items fold into one line per group.
#include <map>
#include <memory>
#include <set>
#include <vector>

#include "desk.hpp"
#include "engine.hpp"
#include "pick.hpp"
#include "screens.hpp"
#include "widgets.hpp"

namespace o2n::gui
{
namespace
{
using namespace o2n::desk;

struct Group
{
    const char* title;
    const char* about;
    std::vector<std::string> ids;
};

const std::vector<Group>& groups()
{
    static const std::vector<Group> g = {
        { "Build a game's title", "What makes the NSP you install on the console.",
          { "keys", "runtime", "hacbrewpack", "switch_tools" } },
        { "Copy to the console", "", { "console", "settings_app", "usb" } },
        { "Build shader packs", "The game's shaders, translated for the Switch 1 GPU.",
          { "shader_tools", "dotnet", "shader_python", "memory" } },
        { "Re-encode movies", "", { "ffmpeg" } },
        { "Where files go", "Titles and shader packs, and the room to build packs in.",
          { "output", "work" } },
        { "Build Ounce2NX itself",
          "The runtime and the settings app from source, instead of the prebuilt tools.",
          { "devkitpro", "make", "cmake", "ninja" } },
    };
    return g;
}

std::string checkWord(const std::string& s)
{
    if (s == "ok") {
        return "Ready";
    }
    if (s == "missing") {
        return "Missing";
    }
    if (s == "warn") {
        return "Low";
    }
    return "Not installed";
}

NVGcolor checkColor(const std::string& s)
{
    if (s == "ok") {
        return color::ok();
    }
    if (s == "missing") {
        return color::bad();
    }
    if (s == "warn") {
        return color::warn();
    }
    return color::text3();
}

uint32_t checkGlyph(const std::string& s)
{
    if (s == "ok") {
        return glyph::CHECK;
    }
    if (s == "missing") {
        return glyph::ERROR;
    }
    if (s == "warn") {
        return glyph::WARN;
    }
    return glyph::TODO;
}

void afterTools()
{
    refreshDoctor();
    refreshGames();
}

bool checkOk(const std::string& id)
{
    const json::Value& c = task("doctor").result["checks"];
    for (size_t i = 0; i < c.size(); i++) {
        if (c[i]["id"].str() == id) {
            return c[i]["status"].str() == "ok";
        }
    }
    return false;
}

// The engine builds Ounce2NX from source (protocol 1.3, not on Windows),
// and devkitPro and the build tools are here.
bool canBuildApp()
{
    return protocolMinor() >= 3 && hello()["platform"].str() != "windows" &&
           checkOk("devkitpro") && checkOk("make") && checkOk("cmake") && checkOk("ninja");
}

void startBuildApp()
{
    // Every button that starts it: not twice, not under a title build
    // (it reads the runtime this rewrites).
    if (running("build-app") || anyRunning("nsp:")) {
        return;
    }
    startTask("build-app", { "build-app" }, [](const Task&) { afterTools(); });
}

// Choose folder…, and Use the default once one is chosen.
brls::View* folderActions(std::string* value, const std::string& title)
{
    auto row = hbox();
    row->addView(button("Choose folder…", Kind::Secondary, [value, title] {
        pickFolder(title, *value, [value](const std::string& p) {
            if (!p.empty()) {
                *value = p;
                saveSettings();
                afterTools();
            }
        });
    }));
    if (!value->empty()) {
        auto d = button("Use the default", Kind::Secondary, [value] {
            value->clear();
            saveSettings();
            afterTools();
        });
        d->setMarginLeft(gap::s);
        row->addView(d);
    }
    return row;
}

void setPython(const std::string& p)
{
    if (!p.empty()) {
        settings().python = p;
        saveSettings();
        afterTools();
    }
}

Text* sectionTitle(const std::string& s)
{
    auto t = heading(s);
    t->setMarginTop(gap::xxl);
    t->setMarginBottom(gap::m);
    return t;
}

class SetupTab : public brls::Box
{
  public:
    // A file dialog answers on its own time: after a tab change this page
    // is gone, and only the parts without it run.
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
    ~SetupTab() override { *alive = false; }

    SetupTab()
        : Box(brls::Axis::COLUMN)
        , listener([this](const std::string& key) {
            if (key.empty() || key == "doctor" || key == "setup-python") {
                fillChecks();
            }
            if (key == "build-app" || key.rfind("nsp:", 0) == 0) {
                fillBuild();
            }
            if (key.empty() || key == "doctor" || key == "games" || key == "bundled") {
                fillRepo();
            }
        })
    {
        Page p = page();
        p.root->setGrow(1);
        addView(p.root);
        brls::Box* col = p.column;
        PageHead h = pageHead(p.header, "Setup");
        again      = button("Refresh", Kind::Secondary, [] { refreshDoctor(); });
        h.actions->addView(again);

        // --- the checkout ---
        auto t1 = sectionTitle("Checkout");
        t1->setMarginTop(0);
        col->addView(t1);
        auto c = panel();
        repo = pathField(
            "The folder of an Ounce2NX clone",
            [](std::function<void(const std::string&)> done) {
                pickFolder("The Ounce2NX folder", settings().repo, done);
            },
            [this, a = alive](const std::string& path) {
                if (*a) {
                    setRepo(path);
                } else if (!path.empty()) {
                    std::string why;
                    useRepo(path, why);
                }
            });
        c->addView(repo.box);
        repoNote = caption("");
        repoNote->setTextColor(color::text2());
        repoNote->setIsWrapping(true);
        repoNote->setMarginTop(gap::s);
        c->addView(repoNote);
        // The version this app carries (the AppImage): one line, the
        // button keeps its place while it is set up.
        appBox = vbox();
        appBox->setMarginTop(gap::m);
        auto appLine = hbox();
        appLine->setHeight(CONTROL_HEIGHT);
        appNote = new StatusLine();
        appNote->setGrow(1);
        appLine->addView(appNote);
        appUse = button("Use it", Kind::Secondary, [] { useBundled(); });
        appUse->setMarginLeft(gap::m);
        appLine->addView(appUse);
        appBox->addView(appLine);
        appProblem = new Problem();
        appProblem->setMarginTop(gap::s);
        appBox->addView(appProblem);
        c->addView(appBox);
        col->addView(c);

        // --- this computer ---
        auto head = hbox();
        head->setHeight(LINE_HEIGHT + 2);
        head->setMarginTop(gap::xxl);
        head->setMarginBottom(gap::m);
        head->addView(heading("This computer"));
        status = caption("");
        status->setMarginLeft(gap::m);
        head->addView(status);
        col->addView(head);
        checks = vbox();
        col->addView(checks);
        fillRepo();
        fillChecks();
    }

  private:
    TaskListener listener;
    PathField repo;
    Text* repoNote;
    brls::Box* appBox;
    StatusLine* appNote;
    Button* appUse;
    Problem* appProblem;
    Text* status;
    Button* again;
    brls::Box* checks;
    std::string checksFor; // the doctor answer the rows were made for
    // Build Ounce2NX itself: its button, progress and result (made again
    // with the rows).
    Button* buildButton = nullptr;
    std::vector<Button*> buildIts; // "Build it" on the runtime and settings app rows
    StatusLine* buildLine = nullptr; // progress, then the result
    Problem* buildProblem = nullptr;
    Button* buildStop = nullptr;

    void fillBuild()
    {
        if (!buildButton) {
            return;
        }
        const Task& t = task("build-app");
        bool can      = canBuildApp();
        // A title build reads the runtime that this build rewrites.
        bool titles = anyRunning("nsp:");
        enable(buildButton, can && !t.running && !titles);
        for (auto* b : buildIts) {
            enable(b, !t.running && !titles);
        }
        // Stop takes the button's place; the line under them never moves.
        buildButton->setVisibility(t.running ? brls::Visibility::GONE : brls::Visibility::VISIBLE);
        buildButton->setKind(can && (!checkOk("runtime") || !checkOk("settings_app"))
                                 ? Kind::Primary
                                 : Kind::Secondary);
        buildStop->setVisibility(t.running ? brls::Visibility::VISIBLE : brls::Visibility::GONE);
        bool stopped = t.ran && !t.running && !t.ok && t.code == "stopped";
        // A failure stays while the build runs again, until its result.
        if (!t.running) {
            buildProblem->set(t.ran && !t.ok && !stopped ? &t : nullptr);
        }
        if (t.running) {
            buildLine->setProgress(progressFraction(t), t.text.empty() ? "Starting…" : t.text);
        } else {
            std::string note = titles             ? "Waits for the title build."
                               : !t.ran          ? ""
                               : stopped         ? "Stopped."
                               : t.ok            ? "Built."
                                                 : "";
            buildLine->setText(note, t.ok && !titles ? color::ok() : color::text2());
        }
    }

    brls::View* buildBox()
    {
        auto b = vbox();
        b->setMarginTop(gap::s);
        b->setMarginBottom(gap::l);
        auto row = hbox();
        row->setHeight(CONTROL_HEIGHT);
        buildButton = button("Build Ounce2NX", Kind::Secondary,
                             [] { startBuildApp(); });
        row->addView(buildButton);
        buildStop = button("Stop", Kind::Danger, [] { stopTask("build-app"); });
        row->addView(buildStop);
        b->addView(row);
        buildLine = new StatusLine();
        buildLine->setMarginTop(gap::s);
        b->addView(buildLine);
        buildProblem = new Problem();
        buildProblem->setMarginTop(gap::s);
        b->addView(buildProblem);
        return b;
    }

    void setRepo(const std::string& path)
    {
        if (path.empty()) {
            return;
        }
        std::string why;
        bool ok = useRepo(path, why);
        // The field shows the checkout in use (a question may still be
        // open; its yes fills it again).
        fillRepo();
        if (!ok) {
            repoNote->setText(tidy(why));
            repoNote->setTextColor(color::bad());
        }
    }

    void fillApp()
    {
        std::string commit = payloadCommit();
        const Task& b      = task("bundled");
        bool show          = !commit.empty() && (b.running || (b.ran && !b.ok) || !usingBundled());
        appBox->setVisibility(show ? brls::Visibility::VISIBLE : brls::Visibility::GONE);
        if (!show) {
            return;
        }
        enable(appUse, !b.running);
        if (!b.running) { // a failure stays until the next result
            appProblem->set(b.ran && !b.ok ? &b : nullptr);
        }
        if (b.running) {
            appNote->setProgress(progressFraction(b),
                                 b.text.empty() && b.total <= 0 ? "Setting up this app's version…"
                                                                : progressText(b));
        } else {
            appNote->setText("This app's version: commit " + commit.substr(0, 12) + ".",
                             color::text2());
        }
    }

    void fillRepo()
    {
        fillApp();
        const std::string& r = settings().repo;
        repo.field->setText(r);
        repoNote->setTextColor(color::text2());
        repo.browse->setKind(r.empty() ? Kind::Primary : Kind::Secondary);
        if (r.empty()) {
            repoNote->setText("Choose the folder of an Ounce2NX checkout (a git clone).");
            return;
        }
        const json::Value& h = hello();
        if (h["repo"].str().empty()) {
            repoNote->setText("");
            return;
        }
        std::string s       = "Runtime " + h["version"].str("?");
        const json::Value& src = h["source"];
        if (!src.isNull() && src["origin"].str() == "app") {
            std::string c = src["commit"].str();
            s += (c == payloadCommit() ? ", this app's version (commit "
                                       : ", from another version of the app (commit ") +
                 c.substr(0, 12) + ")";
        } else if (!src.isNull()) {
            s += ", downloaded from " + src["owner"].str("?") + "/" + src["repo"].str("?") + " (" +
                 src["ref"].str("?") + ", commit " + src["commit"].str().substr(0, 12) + ")";
        } else if (!h["commit"].str().empty()) {
            s += ", commit " + h["commit"].str();
        }
        repoNote->setText(s + ".");
    }

    // --- the checks ---------------------------------------------------

    brls::View* actionFor(const std::string& id, const std::string& st)
    {
        if (id == "output") {
            return folderActions(&settings().output, "Where titles and shader packs go");
        }
        if ((id == "runtime" || id == "settings_app") && st != "ok" && canBuildApp()) {
            auto b = button("Build it", Kind::Secondary, [] { startBuildApp(); });
            enable(b, !running("build-app") && !anyRunning("nsp:"));
            buildIts.push_back(b);
            return b;
        }
        if (id == "keys") {
            return button("Choose keyset…", Kind::Secondary, [] {
                pickFile("Your console's keyset (prod.keys)", settings().keys, { "Keyset", "*.keys" },
                         [](const std::string& p) {
                             if (!p.empty()) {
                                 settings().keys = p;
                                 saveSettings();
                                 refreshDoctor();
                             }
                         });
            });
        }
        if (id == "work") {
            return folderActions(&settings().work, "Where shader packs are built");
        }
        if (id == "shader_python" && st != "ok") {
            return button("Set it up", Kind::Secondary, [] {
                startTask("setup-python", { "setup-python" }, [](const Task&) { afterTools(); });
            });
        }
        if (id == "console" && st != "ok") {
            return button("Open Console", Kind::Secondary, [] { goTo(Screen::Console); });
        }
        return nullptr;
    }

    brls::Box* checkRow(const json::Value& c, bool first)
    {
        std::string id = c["id"].str();
        std::string st = c["status"].str();
        std::string detail = tidy(capital(c["detail"].str()));
        std::string fix    = tidy(sentence(c["fix"].str()));
        if (id == "console" && st != "ok") {
            fix = "Enter it under Console.";
        }
        const Task& sp = task("setup-python");
        bool busy      = id == "shader_python" && sp.running;
        if (id == "shader_python" && !busy && sp.ran && !sp.ok) {
            fix = errorText(sp);
            st  = "missing";
        }
        auto row = hbox();
        row->setAlignItems(brls::AlignItems::FLEX_START);
        row->setPadding(gap::m, 0, gap::m, 0);
        if (!first) {
            row->setLineTop(1);
            row->setLineColor(color::line());
        }
        auto icon = new Icon(busy ? glyph::BUSY : checkGlyph(st), 18,
                             busy ? color::accent() : checkColor(st));
        icon->setMarginTop(1);
        row->addView(icon);
        auto texts = vbox();
        texts->setGrow(1);
        texts->setShrink(1);
        texts->setMinWidth(0);
        texts->setMarginLeft(gap::m);
        auto top = hbox();
        top->addView(text(c["title"].str(id), size::body, color::text(), Face::SemiBold));
        top->addView(spacer());
        top->addView(text(busy ? "Setting up" : checkWord(st), 13,
                          busy ? color::accent() : checkColor(st)));
        texts->addView(top);
        std::string shownDetail =
            busy ? "Making the extractor's Python and fetching its packages." : detail;
        if (!shownDetail.empty()) {
            auto d = body(shownDetail);
            d->setFontSize(13);
            d->setMarginTop(2);
            texts->addView(d);
        }
        // While it is set up the row keeps its lines and its button
        // (waiting), so it keeps its height.
        if (!fix.empty() && st != "ok") {
            auto f = body(fix);
            f->setFontSize(13);
            f->setTextColor(st == "missing" && !busy ? color::text() : color::text2());
            f->setMarginTop(gap::xs);
            texts->addView(f);
        }
        if (brls::View* b = actionFor(id, st)) {
            b->setAlignSelf(brls::AlignSelf::FLEX_START);
            b->setMarginTop(gap::m);
            if (busy) {
                enable(dynamic_cast<Button*>(b), false);
            }
            texts->addView(b);
        }
        row->addView(texts);
        return row;
    }

    void failureCard(const Task& t)
    {
        auto c = panel();
        c->addView(text("The check could not run", size::lead, color::bad(), Face::SemiBold));
        auto e = new Problem();
        e->set(&t);
        e->setMarginTop(gap::s);
        c->addView(e);
        if (t.code == "no_python") {
            auto f = pathField(
                "Python 3.10 or newer",
                [](std::function<void(const std::string&)> done) {
                    pickFile("Python 3", "", { "Python", "python*" }, done);
                },
                [](const std::string& p) { setPython(p); });
            f.field->setText(settings().python);
            f.browse->setKind(Kind::Primary);
            f.box->setMarginTop(gap::m);
            c->addView(f.box);
        }
        if (t.code == "untrusted") {
            auto ok = button("Confirm…", Kind::Primary,
                             [] { askTrust(settings().repo, [] { afterTools(); }); });
            ok->setAlignSelf(brls::AlignSelf::FLEX_START);
            ok->setMarginTop(gap::m);
            c->addView(ok);
        }
        checks->addView(c);
    }

    void fillChecks()
    {
        const Task& t = task("doctor");
        const json::Value& list = t.result["checks"];
        int missing = 0;
        for (size_t i = 0; i < list.size(); i++) {
            missing += list[i]["status"].str() == "missing";
        }
        status->setText(t.running              ? "Checking…"
                        : !t.ok                ? ""
                        : missing == 1         ? "1 missing"
                        : missing              ? std::to_string(missing) + " missing"
                                               : "Everything needed is here");
        status->setTextColor(missing ? color::warn() : color::text3());
        // An empty label breaks the row's layout (borealis): hidden instead.
        status->setVisibility(status->getFullText().empty() ? brls::Visibility::GONE
                                                            : brls::Visibility::VISIBLE);
        enable(again, !t.running && !settings().repo.empty());

        // Rebuilt when the answer changed (statuses fold and unfold rows).
        std::string key = t.ran && !t.ok ? "!" + t.code + t.error : "";
        for (size_t i = 0; i < list.size(); i++) {
            key += list[i]["id"].str() + "=" + list[i]["status"].str() + list[i]["detail"].str() +
                   ";";
        }
        const Task& sp = task("setup-python");
        key += sp.running ? "sp+" : sp.ran && !sp.ok ? "sp!" : "";
        key += "|p" + std::to_string(protocolMinor());
        if (key == checksFor) {
            fillBuild();
            return;
        }
        checksFor = key;
        buildButton = nullptr;
        clear(checks);
        buildIts.clear();
        if (t.ran && !t.ok && t.code == "no_repo") {
            // Nothing is wrong yet: the checkout comes first.
            auto c = panel();
            auto n = body("Choose a checkout first.");
            n->setTextColor(color::text2());
            c->addView(n);
            checks->addView(c);
            return;
        }
        if (t.ran && !t.ok) {
            failureCard(t);
            return;
        }
        if (list.size() == 0) {
            return;
        }
        std::map<std::string, const json::Value*> byId;
        for (size_t i = 0; i < list.size(); i++) {
            byId[list[i]["id"].str()] = &list[i];
        }
        std::vector<Group> all = groups();
        Group other{ "Other", "", {} };
        for (size_t i = 0; i < list.size(); i++) {
            std::string id = list[i]["id"].str();
            bool known     = id == "python";
            for (const auto& g : all) {
                for (const auto& k : g.ids) {
                    known = known || k == id;
                }
            }
            if (!known) {
                other.ids.push_back(id);
            }
        }
        if (!other.ids.empty()) {
            all.push_back(other);
        }
        // Side by side on a wide window: the first half of the groups left,
        // the rest right (stacked, they keep their order).
        size_t shown = 0;
        for (const auto& g : all) {
            for (const auto& id : g.ids) {
                if (byId.count(id)) {
                    shown++;
                    break;
                }
            }
        }
        auto cols = new Columns(1000, 0, 0);
        checks->addView(cols);
        size_t placed = 0;
        for (const auto& g : all) {
            // Rows keep the group's order whatever their state: a row that
            // gets ready stays where it is.
            std::vector<const json::Value*> rowsOf;
            bool allOk = true;
            for (const auto& id : g.ids) {
                auto it = byId.find(id);
                if (it == byId.end()) {
                    continue;
                }
                bool ok = (*it->second)["status"].str() == "ok" &&
                          !(id == "shader_python" && (sp.running || (sp.ran && !sp.ok)));
                allOk = allOk && ok;
                rowsOf.push_back(it->second);
            }
            if (rowsOf.empty()) {
                continue;
            }
            std::string title = g.title;
            auto p            = panel();
            p->setMarginBottom(gap::m);
            p->setPadding(gap::l, gap::xl, gap::xs, gap::xl);
            auto head = hbox();
            head->addView(heading(g.title));
            head->addView(spacer());
            if (allOk) {
                auto okText = text("Ready", 13, color::ok());
                head->addView(okText);
            }
            p->addView(head);
            if (*g.about) {
                auto a = caption(g.about);
                a->setTextColor(color::text2());
                a->setMarginTop(2);
                p->addView(a);
            }
            auto rows = vbox();
            rows->setMarginTop(gap::s);
            bool first = true;
            for (auto* c : rowsOf) {
                rows->addView(checkRow(*c, first));
                first = false;
            }
            p->addView(rows);
            if (title == "Build Ounce2NX itself" && protocolMinor() >= 3) {
                p->addView(buildBox());
            }
            (placed++ < (shown + 1) / 2 ? cols->mainCol : cols->side)->addView(p);
        }
        fillBuild();
    }
};
} // namespace

brls::View* makeSetupTab()
{
    return new SetupTab();
}
} // namespace o2n::gui
