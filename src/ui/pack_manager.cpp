#include "pack_manager.hpp"


#include <bbn/chart/palette.hpp>
#include <bbn/chart/language.hpp>
#include <bbn/chart/drawing.hpp>
#include "../ui_widgets/overlay_painter.hpp"
#include "../ui_widgets/pointer.hpp"

#include <SDL.h>


#include <atomic>
#include <cstdlib>
#include <format>
#include <functional>
#include <iterator>
#include <limits>
#include <mutex>
#include <sstream>
#include <thread>
#include <utility>

namespace chart::app {
namespace {

namespace api = bbn::chart;
using api::PackAction;
using api::PackRequest;
using Request = std::optional<PackRequest>;
using Ring = std::vector<Point>;

// Outlines of the bundled base map, see the comment in the file.
constexpr short worldOverview[] = {
#include "world_overview.inc"
};

struct Item {
    std::string id, name, type, installed, revision, date, terrain;
    std::uint64_t download{}, size{};
    bool localOnly{}, outdated{}, expired{}, offerExpired{};
    std::vector<std::vector<Ring>> coverage;

    explicit Item(api::PackInfo p)
        : id(std::move(p.id)), name(ui::packLabel(id, p.name)), type(std::move(p.type)),
          installed(std::move(p.installedRevision)), revision(std::move(p.revision)),
          date(std::move(p.generatedUtc)), terrain(std::move(p.terrain)), download(p.compressedBytes),
          size(p.installedBytes), localOnly(p.installedOnly), outdated(p.outdated),
          expired(p.installedExpired), offerExpired(p.offerExpired), coverage(std::move(p.coverage)) {}

    bool update() const { return !installed.empty() && !revision.empty() && installed != revision; }

    bool covers(GeoPoint point) const {
        for (const auto& polygon : coverage) {
            bool inside = false;
            for (const auto& ring : polygon) {
                if (ring.empty()) continue;
                auto a = ring.back();
                for (auto b : ring) {
                    if ((a.y > point.latitude) != (b.y > point.latitude) &&
                        point.longitude < a.x + (b.x - a.x) * (point.latitude - a.y) / (b.y - a.y))
                        inside = !inside;
                    a = b;
                }
            }
            if (inside) return true;
        }
        return false;
    }

    // A region can cross the date line. Test each split exterior in the
    // nearest projected world copy, never the union's longitude envelope.
    bool intersects(Bounds viewport) const {
        if (covers(toGeographic(viewport.center()))) return true;
        for (const auto& polygon : coverage) {
            if (polygon.empty() || polygon.front().empty()) continue;
            auto previous = toProjected({polygon.front().back().x, polygon.front().back().y});
            for (const auto p : polygon.front()) {
                auto current = toProjected({p.x, p.y});
                Bounds edge;
                edge.include(previous);
                edge.include(current);
                const double shift = nearestWorldCopy(edge.center(), viewport.center().x).x - edge.center().x;
                edge.west += shift;
                edge.east += shift;
                if (edge.intersects(viewport)) return true;
                previous = current;
            }
        }
        return false;
    }
};

std::string bytes(std::uint64_t n) {
    return n >= 1073741824 ? std::format("{:.2f} GiB", n / 1073741824.) :
           n ? std::format("{:.1f} MiB", n / 1048576.) : "—";
}

// Retain just one status line even over a multi-hour download.
class Progress : public std::streambuf {
public:
    std::function<void(std::string)> publish;
    std::string latest;
    int_type overflow(int_type ch) override {
        if (traits_type::eq_int_type(ch, traits_type::eof())) return sync();
        if (ch == '\r' || ch == '\n') return sync();
        if (line_.size() < 512) line_ += traits_type::to_char_type(ch);
        return ch;
    }
    int sync() override {
        if (!line_.empty()) {
            latest = std::exchange(line_, {});
            publish(latest);
        }
        return 0;
    }
private:
    std::string line_;
};

struct Catalogue {
    std::vector<Item> items;
    std::uint64_t available{};
};

struct Result {
    std::optional<Catalogue> catalogue;
    std::string message;
    bool retry{}, agreement{};
};

enum class Filter { all, installed, viewport, center, boat };

} // namespace

struct PackManager::Panel {
    Panel(bool offline, Process handler, std::string_view text)
        : process(std::move(handler)), notice(text), offline(offline), wake(SDL_RegisterEvents(1)) {}
    Process process;
    std::string notice;
    ~Panel() { cancel = true; }

    bool offline{}, visible{}, dirty{}, busy{}, confirm{}, retry{};
    bool agreement{};
    std::vector<std::size_t> offsets{0};
    Filter filter{};
    ChartPalette palette{};
    Point size{};
    std::optional<GeoPoint> boat;
    View view{};
    std::size_t page{};
    widgets::OverlayBlock overlays{std::numeric_limits<OverlayId>::max() - 10000};
    bool touch{};
    std::string selected, status, local;
    Catalogue catalogue;
    Request previous;

    struct Button { Bounds box; std::string title; std::function<void()> action; };
    std::vector<Button> controls;
    struct Press {
        std::size_t index;
        std::string title;
        std::optional<widgets::Finger> finger;
    };
    std::optional<Press> pressed;

    // Only these fields are shared. The worker joins before their destruction.
    const Uint32 wake;
    std::atomic_bool cancel{};
    std::mutex mutex;
    std::optional<Result> completed;
    std::string progress;
    std::jthread worker;

    void notify() const {
        SDL_Event event{};
        event.type = wake;
        SDL_PushEvent(&event);
    }

    void launch(Request args = {}) {
        if (busy) return;
        status = !args ? "Reading pack catalogue…" : "Working…";
        previous = args;
        agreement = false;
        retry = cancel = false;
        confirm = false;
        busy = dirty = true;
        if (wake == Uint32(-1)) {
            busy = false;
            status = "Unable to register pack events";
            return;
        }
        worker = std::jthread([this, args = std::move(args)](std::stop_token stop) mutable {
            SDL_SetThreadPriority(SDL_THREAD_PRIORITY_LOW);
            Result result;
            Progress lines;
            lines.publish = [this, last = Uint32{}](std::string text) mutable {
                const auto now = SDL_GetTicks();
                // Long steps print nothing more. Their name must not get lost
                // behind the last byte count.
                const bool step = text.starts_with("Checking ") || text.starts_with("Saving ");
                if (!step && now - last < 200) return;
                last = now;
                {
                    std::lock_guard lock(mutex);
                    progress = std::move(text);
                }
                notify();
            };
            std::ostream log(&lines);
            try {
                if (args) {
                    args->onProgress=[this](const api::PackInstallProgress& event) {
                        static constexpr const char* stages[]={"Queued","Resolving","Checking storage","Downloading",
                            "Verifying","Extracting","Validating","Registering","Installed","Paused","Cancelled","Failed",
                            "Ready to install"};
                        static_assert(std::size(stages)==int(api::PackInstallStage::waitingForInstall)+1);
                        std::lock_guard lock(mutex);
                        progress=ui::packLabel(event.packId, event.packId)+" · "+stages[int(event.stage)];
                        if(event.overallFraction)progress+=std::format(" {:.0f}%",100 * *event.overallFraction);
                        notify();
                    };
                    auto report = process(*args, stop, log);
                    if (!report && report.error().code == api::ErrorCode::agreementRequired) {
                        result.agreement = true;
                    } else if (!report) {
                        result.retry = true;
                        log.flush();
                        result.message = report.error().message;
                    } else {
                        result.message = args->action == PackAction::verify ? "Verified" :
                            "Done. Pack inventory refreshed.";
                    }
                }
                if (!cancel && !result.retry && !result.agreement) {
                    auto read = [&](bool localOnly) {
                        PackRequest query;
                        query.action = localOnly ? PackAction::installed : PackAction::available;
                        std::ostringstream out;
                        auto report = process(query, stop, out);
                        if (!report) throw std::runtime_error(report.error().message);
                        Catalogue data;
                        data.available = report.value().availableBytes;
                        for (auto& p : report.value().packs) {
                            auto& item = data.items.emplace_back(std::move(p));
                            if (localOnly) {
                                item.localOnly = true;
                                if (item.installed.empty()) item.installed = item.revision;
                            }
                        }
                        result.catalogue = std::move(data);
                    };
                    try {
                        read(offline || (args && args->action == PackAction::installMedia));
                    } catch (const std::exception&) {
                        if (offline || cancel) throw;
                        read(true);
                        if (result.message.empty()) result.message = "Showing installed packs. Tap Refresh to reconnect.";
                    }
                }
            } catch (const std::exception& e) {
                result.message = e.what();
                result.retry = true;
            }
            {
                std::lock_guard lock(mutex);
                if (cancel && (!args || result.retry)) {
                    result.message = "Paused";
                    result.retry = true;
                }
                completed = std::move(result);
            }
            notify();
        });
    }

    void receive() {
        std::lock_guard lock(mutex);
        dirty = true;
        if (!progress.empty()) status = std::exchange(progress, {});
        if (!completed) return;
        if (completed->catalogue) catalogue = std::move(*completed->catalogue);
        status = completed->message;
        retry = completed->retry;
        agreement = completed->agreement && !cancel;
        offsets.assign(1,0);
        completed.reset();
        busy = false;
    }

    bool back() {
        confirm = false;
        if (agreement) {
            agreement = false;
            previous.reset();
            status = "NOAA agreement declined. Installation cancelled.";
        } else if (!local.empty()) local.clear();
        else if (!selected.empty()) selected.clear();
        else visible = false;
        dirty = true;
        return true;
    }

    bool input(const SDL_Event&, Point);
    void paint(bbn::chart::ScreenCanvas&);
};

PackManager::PackManager(bool offline, Process process, std::string_view text)
    : panel_(std::make_unique<Panel>(offline, std::move(process), text)) {}
PackManager::~PackManager() = default;
bool PackManager::open() const { return panel_->visible; }

void PackManager::showViewport() {
    auto& p=*panel_;
    p.filter=Filter::viewport;
    p.selected.clear();
    p.offsets.assign(1,0);
    p.page=0;
    show();
}

void PackManager::show() {
    auto& p = *panel_;
    p.visible = p.dirty = true;
    if (!p.busy && !p.retry && p.catalogue.items.empty()) p.launch();
}

bool PackManager::handle(const SDL_Event& event, Point size) {
    if (event.type == panel_->wake) {
        panel_->receive();
        return true;
    }
    if (event.type == SDL_KEYDOWN && !event.key.repeat && event.key.keysym.sym == SDLK_k &&
            (event.key.keysym.mod & KMOD_CTRL)) {
        if (open()) panel_->back();
        else show();
        return true;
    }
    if (event.type == SDL_DROPFILE && event.drop.file) {
        std::unique_ptr<char, decltype(&SDL_free)> file(event.drop.file, SDL_free);
        if (panel_->busy || panel_->agreement) return true;
        panel_->visible = true;
        panel_->local = file.get();
        panel_->dirty = true;
        return true;
    }
    return open() && panel_->input(event, size);
}

bool PackManager::Panel::input(const SDL_Event& e, Point logical) {
    if (e.type == SDL_WINDOWEVENT) {
        pressed.reset();
        return false;
    }
    if (e.type == SDL_KEYDOWN) {
        if (!e.key.repeat && e.key.keysym.sym == SDLK_ESCAPE) return back();
        return true;
    }
    if (!widgets::isPointerEvent(e)) return false;
    const auto input = widgets::pointerEvent(e, logical);
    // Only a finger or the left button has a press to follow.
    if (!input || !input->primary() || input->phase == widgets::PointerEvent::Phase::move) return true;
    const auto at = input->position;
    const bool down = input->phase == widgets::PointerEvent::Phase::down;
    const auto start = std::exchange(pressed, {});
    for (std::size_t i = 0; i < controls.size(); ++i) {
        if (!controls[i].box.contains({at.x, at.y, at.x, at.y})) continue;
        if (down && !start) pressed = Press{i, controls[i].title, input->finger};
        else if (!down && start && start->finger == input->finger && start->index == i &&
                 start->title == controls[i].title) {
            controls[i].action();
            dirty = true;
        }
        break;
    }
    return true;
}

void PackManager::setTouch(bool touch) {
    if (std::exchange(panel_->touch, touch) != touch) panel_->dirty = true;
}

void PackManager::draw(bbn::chart::ScreenCanvas& renderer, Point size, ChartPalette palette, const View& view,
                       std::optional<GeoPoint> boat) {
    auto& p = *panel_;
    if (!p.visible && p.overlays.empty()) return;
    if (p.size != size || p.palette != palette || (p.filter == Filter::boat && p.boat != boat) ||
        ((p.filter == Filter::viewport || p.filter == Filter::center) && p.view != view)) p.dirty = true;
    p.size = size;
    p.palette = palette;
    p.view = view;
    p.boat = boat;
    if (p.dirty) p.paint(renderer);
}

void PackManager::Panel::paint(bbn::chart::ScreenCanvas& renderer) {
    dirty = false;
    controls.clear();
    auto paint = overlays.painter();
    const bool night = palette == ChartPalette::night;
    const bool dusk = palette == ChartPalette::dusk;
    const auto base = night ? color(31,15,21) : dusk ? color(16,27,41) : color(11,34,49);
    const auto row = night ? color(54,25,31) : dusk ? color(31,46,61) : color(25,56,74);
    const auto land = night ? color(92,45,47) : dusk ? color(66,83,95) : color(74,104,114);
    const auto accent = night ? color(223,124,103) : dusk ? color(127,193,190) : color(112,223,217);
    const auto ink = night ? color(237,167,146) : dusk ? color(240,217,189) : color(239,247,252);
    const auto w = std::min(560., size.x - 8.), h = std::min(650., size.y - 8.);
    const auto l = (size.x - w)/2., t = (size.y - h)/2.;
    const auto unit = std::min(48., h/7.);
    const auto font = std::min(15., unit * .4);
    auto box = [&](Bounds b, unsigned fill, unsigned border, int z) { paint.box(b, {border,fill,1}, z); };
    auto label = [&](Bounds b, const std::string& text, unsigned tint, double height) {
        if (!text.empty() && b.east - b.west > 8)
            paint.text(b.center(), text, b.east - b.west - 8, height, tint, 253);
    };
    auto area = [&](double y, int col = 0, int cols = 1) -> Bounds {
        const auto dx = (w-12)/cols;
        return {l+8+col*dx, t+y+2, l+4+(col+1)*dx, t+y+unit-2};
    };
    auto button = [&](Bounds b, const std::string& title, std::function<void()> act, bool primary = false) {
        box(b, row, primary ? accent : row, 251);
        label(b, title, primary ? accent : ink, font);
        controls.push_back({b, title, std::move(act)});
    };
    if (visible && w >= 160 && h >= 120 && agreement) {
        box({l,t,l+w,t+h},base,accent,250);
        // Track offsets, so a resize never advances past unread text.
        const auto bodyFont = std::min(font,14.);
        const auto lineHeight = bodyFont * 1.45;
        const auto columns = static_cast<std::size_t>((w-28)/bodyFont);
        const std::string_view text = notice;
        auto pos = offsets.back();
        label(area(0),"NOAA ENC agreement",accent,font);
        for (double y=unit; pos<text.size() && y+lineHeight<=h-unit; y+=lineHeight) {
            auto end = std::min(pos+columns,text.size());
            const auto newline = text.find('\n',pos);
            if (newline<=end) end = newline;
            else if (end<text.size()) {
                const auto space = text.rfind(' ',end);
                if (space!=text.npos && space>pos) end = space;
            }
            label({l+8,t+y,l+w-8,t+y+lineHeight},std::string(text.substr(pos,end-pos)),ink,bodyFont);
            pos = end;
            if (pos<text.size() && (text[pos]==' ' || text[pos]=='\n')) ++pos;
        }
        button(area(h-unit,0,3),"Decline",[this]{back();});
        if (offsets.size()>1) button(area(h-unit,1,3),"Previous",[this]{offsets.pop_back();});
        if (pos<text.size())
            button(area(h-unit,2,3),"Next",[this,pos]{offsets.push_back(pos);},true);
        else button(area(h-unit,2,3),"I agree",[this]{
            auto args=previous;
            args->acceptNoaaAgreement = true;
            launch(std::move(args));
        },true);
    } else if (visible && w >= 160 && h >= 120) {
        box({l,t,l+w,t+h},base,accent,250);
        button(area(0,0,4), selected.empty() && local.empty() ? "Close" : "Back", [this]{ back(); });
        label({l+w/4,t,l+3*w/4,t+unit}, offline ? "Offline packs" : "Chart packs", ink, font+2);
        if (busy) button(area(0,3,4), cancel ? "Pausing…" : "Pause", [this]{ cancel = true; worker.request_stop(); });
        else if (retry) button(area(0,3,4), status == "Paused" ? "Resume" : "Retry", [this]{ launch(previous); }, true);
        else button(area(0,3,4), "Refresh", [this]{ launch(); });
        const auto footer = h - unit;
        label(area(footer),status.empty() ? bytes(catalogue.available) + (touch ? " free" : " free · Drop a pack here to install") : status,
              accent,font-1);
        const auto found = std::ranges::find(catalogue.items, selected, &Item::id);
        if (!local.empty()) {
            label(area(unit),"Install a local pack from this file?",ink,font);
            label(area(2*unit),local,accent,font);
            if (!busy) button(area(footer-unit),"Install", [this]{
                PackRequest request;
                request.action = PackAction::installMedia;
                request.media.emplace_back(std::filesystem::u8path(std::exchange(local,{})));
                launch(std::move(request));
            }, true);
        } else if (found != catalogue.items.end()) {
            const Item& p = *found;
            label(area(unit), p.name + " · " + p.type, ink, font+1);
            label(area(2*unit), p.revision + "  " + p.date.substr(0,10) +
                  (p.expired ? " · Installed predictions expired" : p.offerExpired ? " · Predictions expired" :
                   p.outdated ? " · Installed pack needs an update" :
                   p.installed.empty() ? "" : " · Installed " + p.installed), accent,font-1);
            label(area(3*unit), bytes(p.download)+" download · "+bytes(p.size)+" installed · "+
                  bytes(catalogue.available)+" free", ink,font-1);
            // Equirectangular overview of the catalogue polygons. Keep it
            // separate from navigation overlays and the real chart camera.
            const auto mapH = std::min(footer - 6*unit - 8, (w - 20)/2);
            if (mapH > 10) {
                const auto cx = size.x/2;
                const auto cy = t+(footer+2*unit)/2;
                box({cx-mapH,cy-mapH/2,cx+mapH,cy+mapH/2},row,row,251);
                // Land from the bundled base map, below the grid and the footprint.
                for (auto it = std::begin(worldOverview); it != std::end(worldOverview);) {
                    const int count = *it++;
                    OverlayScreenPath shape{{},true};
                    for (int i=0; i<std::abs(count); ++i, it+=2)
                        shape.points.push_back({cx+it[0]*mapH/1800,cy-it[1]*mapH/1800});
                    paint.add(std::move(shape), {0,count>0 ? land : row,0},251);
                }
                paint.add(OverlayScreenPath{{{cx-mapH,cy},{cx+mapH,cy}},false},{base,0,1},252);
                paint.add(OverlayScreenPath{{{cx,cy-mapH/2},{cx,cy+mapH/2}},false},{base,0,1},252);
                for (const auto& polygon : p.coverage) for (const auto& ring : polygon) {
                    if (ring.size()<3 || paint.size()>800) continue;
                    OverlayScreenPath line;
                    for (auto xy : ring)
                        line.points.push_back({cx+xy.x*mapH/180,cy-xy.y*mapH/180});
                    paint.add(std::move(line), {accent,0,1.5},253);
                }
                const auto here = filter == Filter::boat && boat ? *boat : toGeographic(view.center);
                paint.add(OverlayAnnotation{{cx+here.longitude*mapH/180,cy-here.latitude*mapH/180},
                    "location-generic",false,0,OverlayAnnotation::Style::openBridge}, {ink,0,1,14},254);
            }
            if (!busy) {
                if (!offline && !p.localOnly && !p.offerExpired && !p.revision.empty()) {
                    if (p.installed.empty() || p.update())
                        button(area(footer-2*unit,0,2), p.update() ? "Update" : "Download", [this]{
                            launch(PackRequest{PackAction::install, {selected}});
                        },true);
                    if (!p.terrain.empty())
                        button(area(footer-2*unit,1,2),"Charts + 3D",[this]{
                            PackRequest request{PackAction::install, {selected}};
                            request.matchingTerrain = true;
                            launch(std::move(request));
                        },true);
                }
                if (!p.installed.empty()) {
                    button(area(footer-unit,0,2),"Verify",[this]{ launch(PackRequest{PackAction::verify, {selected}}); });
                    button(area(footer-unit,1,2),confirm ? "Confirm removal" : "Remove",[this]{
                        if (confirm) {
                            launch(PackRequest{PackAction::remove, {selected}});
                            selected.clear();
                        } else confirm = true;
                    },confirm);
                }
            }
        } else {
            selected.clear();
            constexpr std::array names{"All","Saved","View","Center","Boat"};
            for (int i=0; i<5; ++i)
                button(area(unit,i,5),names[i],[this,i]{ filter = Filter(i); page = 0; },filter == Filter(i));
            std::vector<const Item*> matches;
            for (const auto& p : catalogue.items) {
                if (filter == Filter::installed && p.installed.empty()) continue;
                if (filter == Filter::viewport && !p.intersects(viewportBounds(view,size))) continue;
                if (filter == Filter::center && !p.covers(toGeographic(view.center))) continue;
                if (filter == Filter::boat && (!boat || !p.covers(*boat))) continue;
                matches.push_back(&p);
            }
            const auto rows = std::size_t(std::max(1., std::floor(h/unit)-4));
            const auto pages = std::max<std::size_t>(1, (matches.size()+rows-1)/rows);
            page = std::min(page,pages-1);
            for (auto i=page*rows; i<std::min(matches.size(),(page+1)*rows); ++i) {
                const auto& p = *matches[i];
                const auto info = p.expired || p.offerExpired ? "Predictions expired" : p.update() ? "Update" :
                    p.outdated ? "Needs update" : p.installed.empty() ? bytes(p.download) : "Saved";
                button(area((2+i%rows)*unit),p.name+" · "+info,[this,id=p.id]{ selected = id; confirm = false; });
            }
            if (matches.empty() && !busy) label(area(2*unit),
                filter == Filter::boat && !boat ? "No current boat position" : "No matching packs",ink,font);
            if (page) button(area(footer-unit,0,3),"Previous",[this]{ --page; });
            label(area(footer-unit,1,3),std::format("{} / {}",page+1,pages),ink,font);
            if (page+1<pages) button(area(footer-unit,2,3),"Next",[this]{ ++page; });
        }
    }
    if (!renderer.applyUiBatch(overlays.replace(std::move(paint))).rejected.empty()) {
        renderer.applyUiBatch(overlays.clear());
        visible = false;
        controls.clear();
    }
}

} // namespace chart::app
