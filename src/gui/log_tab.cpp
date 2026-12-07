// Activity: what the engine commands printed, newest last. Addresses,
// serials and title IDs are already replaced, so it can be shared as it is.
#include <fstream>
#include <memory>

#include "desk.hpp"
#include "engine.hpp"
#include "pick.hpp"
#include "screens.hpp"

namespace o2n::gui
{
namespace
{
using namespace o2n::desk;

const size_t SHOWN = 300;

std::string prefix(LogLevel l)
{
    switch (l) {
    case LogLevel::Command:
        return "> ";
    case LogLevel::Error:
        return "error: ";
    case LogLevel::Warn:
        return "warning: ";
    case LogLevel::Fix:
        return "fix: ";
    default:
        return "";
    }
}

class LogTab : public brls::Box
{
  public:
    LogTab()
        : Box(brls::Axis::COLUMN)
    {
        Page p = page(true);
        p.root->setGrow(1);
        addView(p.root);
        PageHead h = pageHead(p.header, "Activity");
        // Where the log went, beside the buttons (nothing moves).
        saved = new StatusLine();
        saved->setWidth(320);
        saved->setShrink(1); // a narrow window cuts the path, not the buttons
        saved->setMinWidth(0);
        saved->setMarginRight(gap::m);
        h.actions->setShrink(1);
        h.actions->setMinWidth(0);
        h.title->setShrink(0);
        h.actions->addView(saved);
        auto save = button("Save…", Kind::Secondary, [this] {
            pickSaveFile("Save the activity", "ounce2nx-activity.txt", [this, a = alive](const std::string& f) {
                if (f.empty()) {
                    return;
                }
                std::ofstream out(u8Path(f));
                for (const auto& l : logLines()) {
                    out << (l.level == LogLevel::Command ? l.when + " " : "") << prefix(l.level)
                        << l.text << "\n";
                }
                if (*a) { // the page may be gone (a tab change while the dialog was open)
                    saved->setText(out ? "Saved to " + homeShort(f) : "Could not write " + homeShort(f),
                                   out ? color::text3() : color::bad());
                }
            });
        });
        h.actions->addView(save);
        auto clr = button("Clear", Kind::Secondary, [] { clearLog(); });
        clr->setMarginLeft(gap::s);
        h.actions->addView(clr);
        auto box = panel();
        empty = text("Nothing yet.", size::body, color::text3());
        box->addView(empty);
        lines = vbox();
        box->addView(lines);
        p.column->addView(box);
        for (const auto& l : logLines()) {
            addLine(l);
        }
        sync();
        setLogListener([this] {
            const auto& all = logLines();
            if (all.empty()) {
                clear(lines);
            } else {
                addLine(all.back());
            }
            sync();
        });
    }

    ~LogTab() override
    {
        *alive = false;
        setLogListener(nullptr);
    }
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);

  private:
    brls::Box* lines;
    Text* empty;
    StatusLine* saved;

    void addLine(const LogLine& l)
    {
        NVGcolor c = color::text2();
        if (l.level == LogLevel::Command) {
            c = color::text();
        } else if (l.level == LogLevel::Error) {
            c = color::bad();
        } else if (l.level == LogLevel::Warn || l.level == LogLevel::Fix) {
            c = color::warn();
        }
        auto t = text((l.level == LogLevel::Command ? l.when + "  " : "") + prefix(l.level) +
                          l.text,
                      12.5f, c, Face::Mono);
        t->setIsWrapping(true);
        t->setLineHeight(1.45f);
        // A command starts a group; its output lines sit close under it.
        if (!lines->getChildren().empty()) {
            t->setMarginTop(l.level == LogLevel::Command ? gap::m : gap::xs);
        }
        lines->addView(t);
        while (lines->getChildren().size() > SHOWN) {
            lines->removeView(lines->getChildren().front(), true);
        }
    }

    void sync()
    {
        empty->setVisibility(lines->getChildren().empty() ? brls::Visibility::VISIBLE
                                                          : brls::Visibility::GONE);
    }
};
} // namespace

brls::View* makeLogTab()
{
    return new LogTab();
}
} // namespace o2n::gui
