#include "Device.h"
#include <TimelineTree.h>
#include "Show.h"

#include <pxs/core/tree/parameter.h>

#include "Destinations.h"

#include <pxs/Convert.h>

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QCoreApplication>
#include <QSettings>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <set>

using namespace pxs::core;
using namespace pxs::core::tree;
using CoreParameter = pxs::core::tree::Parameter;

namespace {

constexpr double kTau = 6.283185307179586;

ArgRange range(double lo, double hi)
{
    ArgRange r;
    r.min = Value(lo);
    r.max = Value(hi);
    return r;
}

void assign(double &target, const Value &v) { target = v.number().value_or(target); }
void assign(float &target, const Value &v) { target = float(v.number().value_or(target)); }
void assign(int &target, const Value &v) { target = int(v.number().value_or(target)); }
void assign(bool &target, const Value &v) { target = v.truthy(); }
void assign(std::string &target, const Value &v) { target = v.text(); }

std::size_t arity(const std::string &type) { return type == "N" ? 0 : type.size(); }

} // namespace

Node &Device::group(const char *path, const char *label, const char *description)
{
    m_declared.push_back(path);
    Node &n = m_tree.add(path);
    n.label = label;
    n.description = description;
    return n;
}

// A parameter whose value lives in `ref`
template <class T, class Configure>
Node &Device::bound(const char *path, const char *label, CoreParameter::Type type, T &ref, Configure configure)
{
    const std::string full = path;
    auto p = std::make_unique<CoreParameter>(full.substr(full.rfind('/') + 1), label, type);
    p->byDefault(Value(ref));
    p->bind([&ref] { return Value(ref); }, [&ref](const Value &v) { assign(ref, v); });
    configure(*p);
    m_declared.push_back(path);
    return m_tree.add(path, std::move(p));
}

void Device::action(const char *path, const char *type, const char *label, const char *description, std::function<bool(const ValueList &)> handler)
{
    const std::string full = path;
    const std::size_t needed = arity(type);
    m_declared.push_back(path);
    Node &n = m_tree.addAction(path, type, [this, full, needed, handler = std::move(handler)](const ValueList &v) {
        if (v.size() < needed) return false;
        if (handler && !handler(v)) return false;
        said(full, v);
        return true;
    }, description);
    n.label = label;
}

Node &Device::signal(const char *path, const char *type, const char *label, const char *description, std::vector<ArgRange> ranges,
                     std::vector<std::string> extendedType)
{
    m_declared.push_back(path);
    Node &n = m_tree.addSignal(path, type, description);
    n.label = label;
    n.range = std::move(ranges);
    n.extendedType = std::move(extendedType);
    return n;
}

void Device::said(const std::string &path, const ValueList &args)
{
    std::string text = path;
    for (const Value &v : args) text += ' ' + (v.is<Blob>() ? std::string("<blob>") : v.text());
    m_tree.fire("/timelines/last-action", {Value(text)});
}

// ---- the interactions' host: what is at an address, and how a value is written there. Holder 0 is OSCQlock's own tree (a path with or
// without its first slash: "timelines/timeline/tracks/dimmer/output"), the others the devices of Destinations

class Device::InteractionsHost final : public InteractionHost
{
public:
    explicit InteractionsHost(Device &device) : m_d(device) {}

    bool parameterInfo(quint64 holder, const QString &path, ::ParamInfo *info) const override
    {
        if (!holder) {
            const auto *p = own(path);
            if (!p) return false;
            *info = ::ParamInfo::fromCore(p->info());
            return true;
        }
        if (!m_d.m_destinations) return false;
        for (const ::ParamInfo &p : m_d.m_destinations->params(holder))
            if (p.path == path) {
                *info = p;
                return true;
            }
        return false;
    }
    bool readNumber(quint64 holder, const QString &path, double *value) const override
    {
        if (!holder) {
            const auto *p = own(path);
            if (!p || !(p->info().access & pxs::core::tree::ParamInfo::Read)) return false;
            const double v = p->asNumber();
            if (!std::isfinite(v)) return false;
            *value = v;
            return true;
        }
        return m_d.m_destinations && m_d.m_destinations->value(holder, path, value);
    }
    bool writeValue(quint64 holder, const QString &path, const QVariant &value) override
    {
        if (!holder) {
            auto *p = own(path);
            return p && p->setValue(pxs::convert::toValue(value));
        }
        if (!m_d.m_destinations) return false;
        if (!value.isValid()) return m_d.m_destinations->sendEvent(holder, path, {}); // an action
        double number = 0;
        if (value.typeId() == QMetaType::QString) { // a choice: its index among the keys the device declares
            ::ParamInfo info;
            if (!parameterInfo(holder, path, &info)) return false;
            const int index = info.choices.indexOf(value.toString());
            if (index < 0) return false;
            number = index;
        } else {
            number = value.toDouble();
        }
        return m_d.m_destinations->send(holder, path, number);
    }

private:
    pxs::core::tree::Parameter *own(const QString &path) const
    {
        const std::string p = path.startsWith(QLatin1Char('/')) ? path.toStdString() : '/' + path.toStdString();
        const pxs::core::tree::Node *n = m_d.m_tree.find(p);
        return n ? n->parameter() : nullptr;
    }
    Device &m_d;
};

QJsonObject Device::interactionsJson() const
{
    return QJsonDocument::fromJson(m_interactions->toJson()).object();
}

// The show's interactions, all or nothing: a show whose interactions are not right is refused before anything of it is taken
bool Device::readInteractions(const QJsonObject &show, QString *error)
{
    QJsonObject document;
    for (const char *key : {"interactions", "interaction_groups", "interaction_graph"})
        if (show.contains(QLatin1String(key))) document[QLatin1String(key)] = show.value(QLatin1String(key));
    QString why;
    if (m_interactions->load(QJsonDocument(document).toJson(QJsonDocument::Compact), &why)) return true;
    if (error) *error = QStringLiteral("its interactions: ") + why;
    return false;
}

void Device::interactionsEdited()
{
    m_stale = true;
    save();
}


Device::Device(QObject *parent, bool persistent) : QObject(parent), m_persistent(persistent), m_sequencer(*this, m_lock, this)
{
    m_tabs = {"timelines", "sequence", "presets"};
    m_interactionHost = std::make_unique<InteractionsHost>(*this);
    m_interactions = std::make_unique<InteractionRunner>(*m_interactionHost);
    if (m_persistent) {
        m_saveTimer.setSingleShot(true);
        m_saveTimer.setInterval(400);
        connect(&m_saveTimer, &QTimer::timeout, this, [this] { writeSettings(); });
        load();
        connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, this, &Device::writeSettings);
    }
    buildTimelines();
    buildSequence();
    buildUi();
    m_clock.start();
    connect(&m_timer, &QTimer::timeout, this, [this] { tick(); });
    m_timer.start(20); // 50 Hz
}

// ---- /timelines: the timelines

namespace {

// A track of a sine of a second between 0 and 1 on OSCQlock's own output, as a new timeline starts with
AnimTrack firstTrack()
{
    AnimTrack t;
    t.layer = 0;
    t.param = "output";
    t.oscillator = true;
    t.wave = AnimWave::Sine;
    t.period = 1;
    t.center = 0.5;
    t.amplitude = 0.5;
    t.keys = {AnimKey{0, 0, 3}, AnimKey{2, 1, 3}, AnimKey{4, 0, 3}}; // what Keys starts from
    return t;
}

} // namespace

void Device::buildTimelines()
{
    group("/timelines", "Timelines",
          "The timelines, as NyxMap's: each a sub-tab, its tracks driving OSCQlock's own outputs or the devices of the network, through filters. "
          "A node that holds nodes that hold parameters, actions, signals, or a mix");
    action("/timelines/new", "N", "New timeline", "A timeline more, shown", [this](const ValueList &) {
        show(addTimeline());
        return true;
    });
    action("/timelines/new-named", "s", "New timeline, named", "A timeline more, of that name, shown", [this](const ValueList &v) {
        show(addTimeline(QString::fromStdString(v.at(0).text())));
        return true;
    });
    action("/timelines/remove", "s", "Remove a timeline", "Remove the named timeline (the last one stays)", [this](const ValueList &v) {
        for (const Timeline &t : m_timelines)
            if (t.slug == v.at(0).text()) return removeTimeline(t.anim.id);
        return false;
    });
    signal("/timelines/last-action", "s", "Last action", "The last action received, with its address and arguments");
    if (m_timelines.empty()) addTimeline();
    buildShown();
}

void Device::buildShown()
{
    std::vector<std::string> slugs;
    for (const Timeline &t : m_timelines) slugs.push_back(t.slug);
    if (std::find(slugs.begin(), slugs.end(), s.shown) == slugs.end()) s.shown = slugs.empty() ? std::string() : slugs.front();
    // Already there: its choices are changed where it is (a client that listens to it keeps listening)
    if (Node *shown = m_tree.find("/timelines/shown"); shown && shown->parameter()) {
        shown->parameter()->choices(slugs);
        ArgRange keys;
        for (const std::string &slug : slugs) keys.vals.emplace_back(slug);
        shown->range = {keys};
        m_tree.changed("/timelines/shown");
        return;
    }
    auto p = std::make_unique<CoreParameter>("shown", "Shown", CoreParameter::Type::Choice);
    p->choices(slugs).byDefault(Value(slugs.empty() ? std::string() : slugs.front())).transient();
    p->bind([this] { return Value(s.shown); },
            [this](const Value &v) {
                for (const Timeline &t : m_timelines)
                    if (t.slug == v.text()) {
                        s.shown = t.slug;
                        tellTimelines();
                    }
            });
    Node &n = m_tree.add("/timelines/shown", std::move(p));
    n.description = "The timeline the window shows (its sub-tab), by its slug. A parameter that holds actions";
    auto move = [this](int by) {
        if (m_timelines.empty()) return false;
        int at = 0;
        for (size_t i = 0; i < m_timelines.size(); ++i)
            if (m_timelines[i].slug == s.shown) at = int(i);
        const int n = int(m_timelines.size());
        s.shown = m_timelines[size_t((at + by + n) % n)].slug;
        m_tree.changed("/timelines/shown");
        tellTimelines();
        return true;
    };
    m_tree.addAction("/timelines/shown/next", "N", [move](const ValueList &) { return move(1); }, "The timeline after, round").label = "Next timeline";
    m_tree.addAction("/timelines/shown/previous", "N", [move](const ValueList &) { return move(-1); }, "The timeline before, round").label =
        "Previous timeline";
    m_tree.changed("/timelines/shown");
}

void Device::timelinesChanged()
{
    updateDeviceReferences();
    buildShown();
    tellTimelines();
    save();
}

Device::Timeline *Device::find(quint64 id)
{
    for (Timeline &t : m_timelines)
        if (t.anim.id == id) return &t;
    return nullptr;
}

const Device::Timeline *Device::timeline(quint64 id) const
{
    for (const Timeline &t : m_timelines)
        if (t.anim.id == id) return &t;
    return nullptr;
}

std::string Device::claimTimelineName(const QString &name, bool reservePresetScopes) const
{
    std::set<std::string> used{"new", "new-named", "remove", "shown", "last-action"};
    for (const auto &timeline : m_timelines) used.insert(timeline.slug);
    if (reservePresetScopes) {
        const std::string prefix = "/timelines/";
        const auto reserve = [&](const std::string &path) {
            if (path.rfind(prefix, 0) == 0) used.insert(path.substr(prefix.size(), path.find('/', prefix.size()) - prefix.size()));
        };
        for (const auto &preset : m_presets) {
            reserve(preset.scope);
            for (const auto &value : preset.values) reserve(value.first);
        }
    }
    return pxs::timeline::claimSegment(name.toStdString(), used);
}

quint64 Device::addTimeline(const QString &name)
{
    Timeline t;
    t.anim.id = m_nextTimeline++;
    t.anim.name = name.trimmed().isEmpty() ? QStringLiteral("Timeline") : name.trimmed();
    t.slug = claimTimelineName(t.anim.name, true);
    if (name.trimmed().isEmpty() && t.slug != "timeline")
        t.anim.name += QStringLiteral(" ") + QString::fromStdString(t.slug.substr(t.slug.rfind('-') + 1)).toUpper();
    t.anim.duration = 4;
    t.anim.setLoop(AnimLoop::Loop, 0);
    t.anim.tracks = {firstTrack()};
    pxs::timeline::nameTracks(t.anim);
    m_timelines.push_back(std::move(t));
    buildTimeline(m_timelines.back());
    if (m_tree.find("/timelines/shown")) timelinesChanged();
    return m_timelines.back().anim.id;
}

void Device::restoreTimeline(const Animation &timeline, const std::string &slug, int index)
{
    if (!timeline.id || this->timeline(timeline.id)) return;
    Timeline t;
    t.anim = timeline;
    pxs::timeline::nameTracks(t.anim);
    t.anim.state = AnimState::Stopped;
    t.anim.clock = 0;
    t.slug = claimTimelineName(QString::fromStdString(slug));
    m_nextTimeline = std::max(m_nextTimeline, t.anim.id + 1);
    const auto at = m_timelines.begin() + std::clamp(index, 0, int(m_timelines.size()));
    buildTimeline(*m_timelines.insert(at, std::move(t)));
    timelinesChanged();
}

bool Device::removeTimeline(quint64 id)
{
    if (m_timelines.size() <= 1) return false;
    const auto it = std::find_if(m_timelines.begin(), m_timelines.end(), [id](const Timeline &t) { return t.anim.id == id; });
    if (it == m_timelines.end()) return false;
    m_tree.remove(base(*it));
    m_player.clearHistory(0, id);
    m_timelines.erase(it);
    timelinesChanged();
    return true;
}

void Device::renameTimeline(quint64 id, const QString &name)
{
    Timeline *t = find(id);
    if (!t || name.trimmed().isEmpty() || t->anim.name == name.trimmed()) return;
    const Said before = said(*t);
    t->anim.name = name.trimmed();
    if (Node *n = m_tree.find(base(*t))) n->label = t->anim.name.toStdString();
    tell(*t, before);
    tellTimelines();
    save();
}

quint64 Device::shown() const
{
    for (const Timeline &t : m_timelines)
        if (t.slug == s.shown) return t.anim.id;
    return m_timelines.empty() ? 0 : m_timelines.front().anim.id;
}

void Device::show(quint64 id)
{
    const Timeline *t = timeline(id);
    if (!t || t->slug == s.shown) return;
    s.shown = t->slug;
    m_tree.changed("/timelines/shown");
    tellTimelines();
}

void Device::buildTimeline(Timeline &tl)
{
    const quint64 id = tl.anim.id;
    const std::string b = base(tl);
    // A parameter of this timeline, read and written through two functions; whatever it changes beside itself is told
    const auto param = [this, id](const std::string &path, const char *label, CoreParameter::Type type, std::function<Value(const Timeline &)> get,
                                  std::function<void(Timeline &, const Value &)> set, std::function<void(CoreParameter &)> configure) -> Node & {
        auto p = std::make_unique<CoreParameter>(path.substr(path.rfind('/') + 1), label, type);
        p->bind([this, id, get = std::move(get)] {
                    const Timeline *t = timeline(id);
                    return t ? get(*t) : Value();
                },
                [this, id, set = std::move(set)](const Value &v) {
                    Timeline *t = find(id);
                    if (!t) return;
                    const Said before = said(*t);
                    set(*t, v);
                    tell(*t, before);
                    save();
                });
        configure(*p);
        return m_tree.add(path, std::move(p));
    };
    const auto act = [this](const std::string &path, const char *type, const char *label, const char *description, std::function<bool(const ValueList &)> run) {
        m_tree.addAction(path, type, [this, path, type, run = std::move(run)](const ValueList &v) {
            if (v.size() < arity(type) || !run(v)) return false;
            said(path, v);
            return true;
        }, description).label = label;
    };

    Node &top = m_tree.add(b);
    top.label = tl.anim.name.toStdString();
    top.description = "A timeline: its transport, its passes, its tracks (each the value it says, after its filters)";
    param(b + "/name", "Name", CoreParameter::Type::Text, [](const Timeline &t) { return Value(t.anim.name.toStdString()); },
          [this](Timeline &t, const Value &v) {
              if (v.text().empty()) return;
              t.anim.name = QString::fromStdString(v.text());
              if (Node *n = m_tree.find(base(t))) n->label = v.text();
              tellTimelines();
          },
          [](CoreParameter &p) { p.byDefault(Value("Timeline")); });

    m_tree.add(b + "/transport").label = "Transport";
    param(b + "/transport/playing", "Playing", CoreParameter::Type::Bool, [](const Timeline &t) { return Value(t.anim.state == AnimState::Playing); },
          [](Timeline &t, const Value &v) { t.anim.control(v.truthy() ? AnimAction::Play : AnimAction::Pause); },
          [](CoreParameter &p) { p.transient().presetValue(false).byDefault(Value(false)); }).description = "On: it plays (from where it is). Off: it pauses";
    act(b + "/transport/play", "N", "Play", "Start or resume this timeline", [this, id](const ValueList &) {
        control(id, AnimAction::Play);
        return true;
    });
    act(b + "/transport/pause", "N", "Pause", "Pause this timeline", [this, id](const ValueList &) {
        control(id, AnimAction::Pause);
        return true;
    });
    param(b + "/transport/state", "State", CoreParameter::Type::Choice,
          [](const Timeline &t) {
              return Value(t.anim.state == AnimState::Playing ? "playing" : t.anim.state == AnimState::Paused ? "paused" : "stopped");
          }, [](Timeline &t, const Value &v) {
              t.anim.state = v.text() == "playing" ? AnimState::Playing : v.text() == "paused" ? AnimState::Paused : AnimState::Stopped;
          }, [](CoreParameter &p) { p.choices({"playing", "paused", "stopped"}).transient().presetValue(true); });
    param(b + "/transport/position", "Position", CoreParameter::Type::Float,
          [](const Timeline &t) { return Value(t.anim.position()); },
          [](Timeline &t, const Value &v) {
              t.anim.control(AnimAction::Seek, t.anim.clockAt(std::clamp(v.number().value_or(0.0), 0.0, t.anim.passDuration())));
          }, [](CoreParameter &p) { p.range(0, 3600).byDefault(Value(0.0)).transient().presetValue(true).unit("time.second"); });
    param(b + "/transport/played", "Played", CoreParameter::Type::Float,
          [](const Timeline &t) { return Value(t.anim.played()); }, [](Timeline &, const Value &) {},
          [](CoreParameter &p) { p.range(0, 360000).readOnly().transient().unit("time.second"); });
    act(b + "/transport/stop", "N", "Stop", "Stops, back to the start", [this, id](const ValueList &) {
        control(id, AnimAction::Stop);
        return true;
    });
    act(b + "/transport/rewind", "N", "Rewind", "Back to the start of the first pass", [this, id](const ValueList &) {
        control(id, AnimAction::Rewind);
        return true;
    });
    act(b + "/transport/seek", "f", "Seek", "Seek within the current pass, in seconds", [this, id](const ValueList &v) {
        const Timeline *t = timeline(id);
        if (!t) return false;
        control(id, AnimAction::Seek, t->anim.clockAt(std::clamp(v.at(0).number().value_or(0.0), 0.0, t->anim.passDuration())));
        return true;
    });

    m_tree.add(b + "/settings").label = "Settings";
    param(b + "/settings/duration", "Duration", CoreParameter::Type::Float, [](const Timeline &t) { return Value(t.anim.duration); },
          [](Timeline &t, const Value &v) { t.anim.duration = std::clamp(v.number().value_or(4.0), pxs::core::timeline::Transport::kMinDuration, 3600.0); },
          [](CoreParameter &p) { p.range(0.05, 60).limits(0.05, 3600).step(0.05).unit("time.second").byDefault(Value(4.0)); }).description =
        "Seconds of one pass (what the keys are drawn over)";
    param(b + "/settings/loop", "Loop", CoreParameter::Type::Choice, [](const Timeline &t) { return Value(animLoopKey(t.anim.loop).toStdString()); },
          [](Timeline &t, const Value &v) { t.anim.setLoop(animLoopFromKey(QString::fromStdString(v.text())), t.anim.repeat); },
          [](CoreParameter &p) { p.choices({"once", "loop", "pingpong"}).byDefault(Value("loop")); }).description = "Once, in a loop, or back and forth";
    param(b + "/settings/passes", "Passes (0: endless)", CoreParameter::Type::Int, [](const Timeline &t) { return Value(t.anim.repeat); },
          [](Timeline &t, const Value &v) { t.anim.setLoop(t.anim.loop, int(v.number().value_or(0.0))); },
          [](CoreParameter &p) { p.range(0, 100).step(1).byDefault(Value(0)); });
    param(b + "/settings/speed", "Speed", CoreParameter::Type::Float, [](const Timeline &t) { return Value(t.anim.speed); },
          [](Timeline &t, const Value &v) { t.anim.control(AnimAction::Speed, v.number().value_or(1.0)); },
          [](CoreParameter &p) { p.range(0, 10).step(0.01).byDefault(Value(1.0)); }).description = "0: frozen where it is";
    param(b + "/transport/passes-done", "Passes done", CoreParameter::Type::Int, [](const Timeline &t) { return Value(t.passesDone); },
          [](Timeline &, const Value &) {}, [](CoreParameter &p) { p.readOnly().range(0, 100000); });

    m_tree.add(b + "/signals").label = "Signals";
    m_tree.addSignal(b + "/signals/cycle", "N", "N: a pass starts (an impulse, no value)").label = "Pass";
    m_tree.addSignal(b + "/signals/done", "N", "N: the passes asked for are done").label = "Done";
    Node &progress = m_tree.addSignal(b + "/signals/progress", "f", "f: where it is in the pass (0 to 1)");
    progress.label = "Progress";
    progress.range = {range(0, 1)};
    m_tree.addSignal(b + "/signals/seconds", "d", "d: seconds played, across the passes").label = "Played";
    act(b + "/remove", "N", "Remove", "Remove this timeline (the last one stays)", [this, id](const ValueList &) {
        if (m_timelines.size() <= 1) return false;
        QTimer::singleShot(0, this, [this, id] { removeTimeline(id); });
        return true;
    });
    buildTracks(tl);
}

void Device::buildTracks(Timeline &t)
{
    const std::string b = base(t) + "/tracks";
    m_tree.remove(b);
    t.values.resize(t.anim.tracks.size(), std::numeric_limits<double>::quiet_NaN());
    const auto id = t.anim.id;
    t.trackOutputs = pxs::timeline::declareTrackTree(m_tree, b, t.anim, [this, id]() -> const Animation * {
        const auto *timeline = this->timeline(id);
        return timeline ? &timeline->anim : nullptr;
    }, [this, id](size_t index, AnimTrack track) {
        const auto *timeline = this->timeline(id);
        if (!timeline || index >= timeline->anim.tracks.size()) return;
        auto edited = timeline->anim;
        edited.tracks[index] = std::move(track);
        setTimeline(id, edited, true);
    }, [this, id](size_t index) {
        const auto *timeline = this->timeline(id);
        return timeline && index < timeline->values.size() ? timeline->values[index] : std::numeric_limits<double>::quiet_NaN();
    });
}

void Device::setDestinations(Destinations *destinations)
{
    if (m_destinations) disconnect(m_destinations, nullptr, this, nullptr);
    m_destinations = destinations;
    updateDeviceReferences();
    for (Timeline &t : m_timelines) buildTracks(t);
    if (destinations) connect(destinations, &Destinations::changed, this, [this] {
        m_stale = true;
    }); // a device made, edited: the show too
}

void Device::updateDeviceReferences()
{
    if (!m_destinations) return;
    std::set<quint64> references;
    for (const auto &timeline : m_timelines)
        for (const auto &track : timeline.anim.tracks)
            if (track.layer) references.insert(track.layer);
    m_destinations->manager().setReferencedDevices(std::move(references));
}

// ---- the timelines: the editor's, the transport

Device::Said Device::said(const Timeline &t) const
{
    Said d;
    d.state = t.anim.state;
    d.position = t.anim.position();
    d.played = t.anim.played();
    d.duration = t.anim.duration;
    d.loop = int(t.anim.loop);
    d.repeat = t.anim.repeat;
    d.speed = t.anim.speed;
    d.passesDone = passesDone(t);
    d.name = t.anim.name.toStdString();
    return d;
}

void Device::tell(const Timeline &t, const Said &before)
{
    const Said now = said(t);
    if (Timeline *x = find(t.anim.id)) x->passesDone = now.passesDone;
    const std::string b = base(t);
    const auto told = [this, &b](bool differs, const char *path) {
        if (differs) m_tree.changed(b + path);
    };
    told((before.state == AnimState::Playing) != (now.state == AnimState::Playing), "/transport/playing");
    told(before.state != now.state, "/transport/state");
    told(before.position != now.position, "/transport/position");
    told(before.played != now.played, "/transport/played");
    told(before.duration != now.duration, "/settings/duration");
    told(before.loop != now.loop, "/settings/loop");
    told(before.repeat != now.repeat, "/settings/passes");
    told(before.speed != now.speed, "/settings/speed");
    told(before.passesDone != now.passesDone, "/transport/passes-done");
    told(before.name != now.name, "/name");
}

int Device::passesDone(const Timeline &t) const
{
    if (t.anim.state == AnimState::Stopped && t.anim.clock <= 0) return 0;
    return int(std::floor(std::min(t.anim.clock, t.anim.length()) / t.anim.passDuration() + 1e-9));
}

void Device::setTimeline(quint64 id, const Animation &edited, bool deferTrackTree)
{
    Timeline *t = find(id);
    if (!t) return;
    const Said before = said(*t);
    // What it is comes from the editor, where it is stays (as NyxMap keeps a timeline that is edited while it plays)
    Animation next = edited;
    next.id = t->anim.id;
    next.state = t->anim.state;
    next.clock = t->anim.clock;
    next.oscillatorOffset = t->anim.oscillatorOffset;
    next.reversed = t->anim.reversed;
    next.loop = t->anim.loop;
    next.repeat = t->anim.repeat;
    next.setLoop(edited.loop, edited.repeat);
    for (auto &track : next.tracks) {
        for (auto &key : track.keys) key.t = std::clamp(key.t, 0.0, next.duration);
        for (auto &axis : track.axes)
            for (auto &key : axis.keys) key.t = std::clamp(key.t, 0.0, next.duration);
        sortAnimKeys(track);
    }
    const auto trackPrefix = base(*t) + "/tracks/";
    std::set<std::string> reserved;
    if (std::any_of(next.tracks.begin(), next.tracks.end(), [](const auto &track) { return track.slug.empty(); }))
        for (const auto &preset : m_presets)
            for (const auto &value : preset.values)
                if (value.first.rfind(trackPrefix, 0) == 0)
                    reserved.insert(value.first.substr(trackPrefix.size(), value.first.find('/', trackPrefix.size()) - trackPrefix.size()));
    pxs::timeline::nameTracks(next, reserved);
    const bool rebuild = !pxs::timeline::sameTrackTree(next, t->anim);
    t->anim = std::move(next);
    if (auto *node = m_tree.find(base(*t))) node->label = t->anim.name.toStdString();
    if (rebuild && deferTrackTree) {
        QTimer::singleShot(0, this, [this, id] { if (auto *timeline = find(id)) buildTracks(*timeline); });
    } else if (rebuild) {
        buildTracks(*t);
    }
    if (rebuild) updateDeviceReferences();
    tell(*t, before);
    save();
}

// The playback's answers (AnimPlayer writes through them): the devices of the network, their current values
class Device::TimelineSink final : public AnimSink
{
public:
    explicit TimelineSink(Device &device) : m_d(device) {}
    bool setNumber(quint64 holder, const QString &path, double value) override
    {
        return holder && m_d.m_destinations && m_d.m_destinations->send(holder, path, value);
    }
    bool setColor(quint64 holder, const QString &path, const std::array<double, 3> &rgb) override
    {
        bool wrote = true;
        for (int c = 0; c < 3; ++c) wrote = setNumber(holder, path + '/' + QChar("rgb"[c]), rgb[size_t(c)]) && wrote;
        return wrote;
    }
    bool setPoint(quint64 holder, const QString &path, double x, double y) override
    {
        bool wrote = true;
        if (std::isfinite(x)) wrote = setNumber(holder, path + "/x", x) && wrote;
        if (std::isfinite(y)) wrote = setNumber(holder, path + "/y", y) && wrote;
        return wrote;
    }
    // A flag fires once: its typed arguments go out as they are, or its number as a switch, a choice or a number takes it
    bool setEvent(quint64 holder, const QString &path, const pxs::core::timeline::Key &key) override
    {
        if (!holder || !m_d.m_destinations) return false;
        if (!key.args.empty()) return m_d.m_destinations->sendEvent(holder, path, key.args);
        return m_d.m_destinations->send(holder, path, key.v, true); // a number too: sent each time the flag fires, even the same
    }
    bool currentNumber(quint64 holder, const QString &path, double *value) const override { return m_d.animParamValue(holder, path, value); }
    bool currentColor(quint64 holder, const QString &path, std::array<double, 3> *rgb) const override
    {
        if (!holder || !m_d.m_destinations) return false;
        for (int c = 0; c < 3; ++c)
            if (!m_d.m_destinations->value(holder, path + '/' + QChar("rgb"[c]), &(*rgb)[size_t(c)])) return false;
        return true;
    }

private:
    Device &m_d;
};

void Device::control(quint64 id, AnimAction action, double time)
{
    Timeline *t = find(id);
    if (!t) return;
    const Said before = said(*t);
    TimelineSink sink(*this);
    std::vector<double> values;
    m_player.control(t->anim, action, time, t->anim.loop, t->anim.repeat, sink, &values);
    publishValues(*t, values);
    tell(*t, before);
    save();
}

AnimationPlayback Device::playback(quint64 id) const
{
    AnimationPlayback p;
    const Timeline *t = timeline(id);
    if (!t) return p;
    const Animation &a = t->anim;
    p.id = a.id;
    p.name = a.name;
    p.state = a.state;
    p.loop = a.loop;
    p.position = a.position();
    p.duration = a.duration;
    p.clock = a.clock;
    p.played = a.played();
    p.speed = a.speed;
    p.length = a.length();
    p.backwards = a.backwardsAt(a.clock);
    p.tracks = int(a.tracks.size());
    p.pass = a.pass();
    p.captured.assign(a.tracks.size(), std::numeric_limits<double>::quiet_NaN());
    p.capturedRgb.assign(a.tracks.size(), {0, 0, 0});
    p.capturedXy.assign(a.tracks.size(), {0, 0});
    return p;
}

std::vector<::ParamInfo> Device::animatableParams(quint64 holder) const
{
    if (holder && m_destinations) return m_destinations->params(holder);
    ::ParamInfo p;
    p.path = "output";
    p.label = "Output (its own signal, /timelines/<timeline>/tracks/<n>)";
    p.min = 0;
    p.max = 1;
    p.lo = -1;
    p.hi = 2;
    p.animatable = true;
    return {p};
}

bool Device::animParamValue(quint64 holder, const QString &path, double *value) const
{
    if (holder) return m_destinations && m_destinations->value(holder, path, value);
    if (path != "output") return false;
    *value = 0.5;
    return true;
}

bool Device::animationFilterSignal(quint64 holder, quint64 timeline, const QString &path, double *input, std::vector<double> *stages) const
{
    return m_player.signal(holder, timeline, path, input, stages);
}

void Device::buildSequence()
{
    if (m_sequencer.count() == 0) {
        Sequencer::Sequence first;
        first.name = QStringLiteral("Sequence 1");
        m_sequencer.add(first);
    }
    if (m_sequencer.current() < 0) m_sequencer.setCurrent(0);
    group("/sequence", "Sequence", "The cue list (NyxMap's): GO plays the next step, after its pre-wait; a step that follows gives the next one its GO");
    action("/sequence/go", "N", "GO", "Plays the step on standby", [this](const ValueList &) { return m_sequencer.go(); });
    action("/sequence/back", "N", "GO BACK", "Plays the step before, at once", [this](const ValueList &) { return m_sequencer.back(); });
    action("/sequence/stop", "N", "Stop", "The waits and follows of the sequence stopped (the timelines go on)", [this](const ValueList &) {
        m_sequencer.stop();
        return true;
    });
    action("/sequence/stop_all", "N", "Stop all", "Every wait and follow stopped, and every timeline", [this](const ValueList &) {
        stopAll();
        return true;
    });
    action("/sequence/step", "i", "Step", "Plays the step of that number (1: the first)", [this](const ValueList &v) {
        return m_sequencer.goTo(int(v.at(0).number().value_or(0.0)) - 1);
    });
    const auto readOnly = [this](const char *path, const char *label, CoreParameter::Type type, std::function<Value()> get, const char *description) {
        auto p = std::make_unique<CoreParameter>(std::string(path).substr(std::string(path).rfind('/') + 1), label, type);
        p->readOnly().bind(std::move(get), [](const Value &) {});
        if (type == CoreParameter::Type::Int) p->range(0, 10000);
        m_declared.push_back(path);
        m_tree.add(path, std::move(p)).description = description;
    };
    readOnly("/sequence/position", "Played", CoreParameter::Type::Int, [this] { return Value(m_sequencer.position() + 1); },
             "The number of the step played last (0: none yet)");
    readOnly("/sequence/next", "Next", CoreParameter::Type::Text, [this] {
        const int n = m_sequencer.next();
        const Sequencer::Sequence s = m_sequencer.sequence(std::max(0, m_sequencer.current()));
        return Value(n >= 0 && n < int(s.steps.size()) ? s.steps[size_t(n)].description.toStdString() : std::string());
    }, "The step GO plays (its text; empty: none)");
    readOnly("/sequence/steps", "Steps", CoreParameter::Type::Int, [this] {
        return Value(int(m_sequencer.sequence(std::max(0, m_sequencer.current())).steps.size()));
    }, "How many steps");
    signal("/sequence/played", "s", "Played", "s: the text of a step that was played");
    connect(&m_sequencer, &Sequencer::positionChanged, this, [this] {
        sequenceChanged();
        const Sequencer::Sequence s = m_sequencer.sequence(std::max(0, m_sequencer.current()));
        const int at = m_sequencer.position();
        if (at >= 0 && at < int(s.steps.size())) m_tree.fire("/sequence/played", {Value(s.steps[size_t(at)].description.toStdString())});
    });
    connect(&m_sequencer, &Sequencer::changed, this, [this] {
        sequenceChanged();
        save();
    });
}

void Device::sequenceChanged()
{
    m_tree.changed("/sequence/position");
    m_tree.changed("/sequence/next");
    m_tree.changed("/sequence/steps");
}

void Device::stopAll()
{
    m_presetPlayback.clear();
    m_sequencer.stopAll();
    for (Timeline &t : m_timelines)
        if (t.anim.state != AnimState::Stopped) control(t.anim.id, AnimAction::Stop);
}

void Device::controlAnimation(quint64 id, AnimAction action, double value, AnimLoop loop, int repeat)
{
    Timeline *t = find(id);
    if (!t) return;
    if (action == AnimAction::LoopMode) {
        const Said before = said(*t);
        t->anim.setLoop(loop, repeat);
        tell(*t, before);
        return;
    }
    control(id, action, value);
}

// What Play plays, in seconds: its passes from where it is (0: endless, nothing to wait for; infinity: frozen, speed 0)
double Device::animationPlayTime(quint64 id) const
{
    const Timeline *t = timeline(id);
    if (!t) return 0;
    const double length = t->anim.length();
    if (!std::isfinite(length)) return 0;
    if (t->anim.speed <= 1e-9) return std::numeric_limits<double>::infinity();
    return (t->anim.state == AnimState::Stopped ? length : std::max(0.0, length - t->anim.clock)) / t->anim.speed;
}

// What a timeline told to play still plays: 0 once over (or stopped, gone, endless), infinity while it does not move
double Device::animationRemaining(quint64 id) const
{
    const Timeline *t = timeline(id);
    if (!t) return 0;
    const double length = t->anim.length();
    if (t->anim.state == AnimState::Stopped || !std::isfinite(length)) return 0;
    if (t->anim.state == AnimState::Paused || t->anim.speed <= 1e-9) return std::numeric_limits<double>::infinity();
    return std::max(0.0, length - t->anim.clock) / t->anim.speed;
}

// ---- a show, and what is kept between launches: the timelines (their transport, their tracks and what each drives) and the cues

QJsonArray Device::timelinesJson(bool includeTransport) const
{
    QJsonArray list;
    for (const Timeline &t : m_timelines) {
        auto data = includeTransport ? animationSnapshotToJson(t.anim) : animationDefinitionToJson(t.anim);
        data["slug"] = QString::fromStdString(t.slug);
        list.append(data);
    }
    return list;
}

void Device::readTimelines(const QJsonArray &list)
{
    for (const QJsonValue &v : list) {
        const auto animation = animationSnapshotFromJson(v.toObject());
        if (!animation || timeline(animation->id)) continue;
        Timeline t;
        t.anim = *animation;
        pxs::timeline::nameTracks(t.anim);
        t.slug = claimTimelineName(v.toObject().value("slug").toString());
        m_nextTimeline = std::max(m_nextTimeline, t.anim.id + 1);
        m_timelines.push_back(std::move(t));
        buildTimeline(m_timelines.back());
    }
}


void Device::readSequence(const QJsonObject &o)
{
    m_sequencer.fromJson(o.value("sequences").toArray(), std::max(0, o.value("sequence").toInt()));
    if (m_sequencer.count() == 0) {
        Sequencer::Sequence first;
        first.name = QStringLiteral("Sequence 1");
        m_sequencer.add(first);
    }
    m_sequencer.setCurrent(std::clamp(m_sequencer.current(), 0, m_sequencer.count() - 1));
}

QJsonArray Device::presetsJson() const
{
    QJsonArray presetsArr;
    for (const auto &p : m_presets) presetsArr.append(QString::fromStdString(p.toJson()));
    return presetsArr;
}

QJsonObject Device::show() const
{
    QJsonObject o{{"timelines", timelinesJson()}, {"sequences", m_sequencer.toJson()}, {"sequence", m_sequencer.current()},
                  {"shown", QString::fromStdString(s.shown)}, {"presets", presetsJson()}};
    const QJsonObject interactions = interactionsJson();
    for (auto it = interactions.begin(); it != interactions.end(); ++it) o.insert(it.key(), it.value());
    return o;
}

void Device::setPresets(const std::vector<pxs::core::tree::Preset> &presets)
{
    m_presets = presets;
    updateDeviceReferences();
    save();
    tellPresets();
}

void Device::readPresets(const QJsonArray &presets)
{
    m_presets.clear();
    for (const auto &value : presets) {
        auto preset = pxs::core::tree::Preset::fromJson(value.toString().toStdString());
        if (preset.id.empty()) continue;
        m_presets.push_back(std::move(preset));
    }
}


int Device::indexOfPreset(quint64 id) const
{
    if (!id) return -1;
    const auto key = std::to_string(id);
    const auto it = std::find_if(m_presets.begin(), m_presets.end(), [&](const auto &p) { return p.id == key; });
    return it == m_presets.end() ? -1 : int(it - m_presets.begin());
}

void Device::recallPreset(int index, double fade)
{
    recallPreset(index, fade, {});
}

void Device::recallPreset(int index, double fade, const pxs::core::tree::Preset &overrides)
{
    applyPreset(index, fade, overrides);
}

bool Device::applyPreset(int index, double fade, const pxs::core::tree::Preset &overrides)
{
    if (index < 0 || index >= int(m_presets.size())) return false;
    const auto preset = m_presets[index].resolved(overrides, fade);
    const auto reject = [&](const std::string &path) {
        const auto message = QStringLiteral("Preset %1 · unavailable target %2")
                                 .arg(QString::fromStdString(preset.name), QString::fromStdString(path));
        if (m_presetRejected) m_presetRejected(message);
        qWarning().noquote() << message;
    };
    if (!isInPresetScope(preset.scope, "/timelines") || !preset.actions.empty()) {
        reject(preset.scope);
        return false;
    }
    for (const auto &[path, value] : preset.values) {
        const auto *node = m_tree.find(path);
        if (!isInPresetScope(path, preset.scope) || !node || node->locked || !isPresetParameter(*node)) {
            reject(path);
            return false;
        }
    }
    m_presetPlayback.start(m_tree, preset);
    return true;
}

double Device::presetDuration(quint64 id, double fade, const pxs::core::tree::Preset &overrides) const
{
    const int index = indexOfPreset(id);
    return index < 0 ? 0 : m_presets[index].resolved(overrides, fade).duration();
}

bool Device::loadShow(const QJsonObject &show, QString *error)
{
    if (!show.value("timelines").isArray()) {
        if (error) *error = QStringLiteral("no timelines in it");
        return false;
    }
    if (!readInteractions(show, error)) return false;
    for (const Timeline &t : m_timelines) m_tree.remove(base(t));
    m_timelines.clear();
    m_player.clear();
    m_sequencer.stopAll();
    readTimelines(show.value("timelines").toArray());
    if (m_timelines.empty()) addTimeline();
    s.shown = show.value("shown").toString().toStdString();
    readSequence(show);
    m_presetPlayback.clear();
    readPresets(show.value("presets").toArray());
    timelinesChanged();
    sequenceChanged();
    tellPresets();
    writeSettings();
    setSaved();
    return true;
}

QByteArray Device::snapshot() const
{
    return QJsonDocument(QJsonObject{{"timelines", timelinesJson(false)},
                                     {"sequences", m_sequencer.toJson()},
                                     {"presets", presetsJson()},
                                     {"interactions", interactionsJson()},
                                     {"devices", m_destinations ? m_destinations->showJson() : QJsonArray()}})
        .toJson(QJsonDocument::Compact);
}

bool Device::modified() const
{
    if (m_stale) {
        m_differs = snapshot() != m_saved;
        m_stale = false;
    }
    return m_differs;
}

void Device::setSaved()
{
    m_saved = snapshot();
    m_stale = true;
}

void Device::save()
{
    m_stale = true;
    if (m_persistent) m_saveTimer.start();
}

void Device::writeSettings()
{
    if (!m_persistent) return;
    QSettings settings;
    settings.beginGroup(show::settingsGroup());
    settings.setValue(QStringLiteral("timelines"), QJsonDocument(timelinesJson()).toJson(QJsonDocument::Compact));
    settings.setValue(QStringLiteral("sequences"), QJsonDocument(m_sequencer.toJson()).toJson(QJsonDocument::Compact));
    settings.setValue(QStringLiteral("presets"), QJsonDocument(presetsJson()).toJson(QJsonDocument::Compact));
    settings.setValue(QStringLiteral("shown"), QString::fromStdString(s.shown));
    settings.setValue(QStringLiteral("interactions"), m_interactions->toJson());
}

void Device::load()
{
    QSettings settings;
    settings.beginGroup(show::settingsGroup());
    readTimelines(QJsonDocument::fromJson(settings.value(QStringLiteral("timelines")).toByteArray()).array());
    QJsonObject kept{{"sequences", QJsonDocument::fromJson(settings.value(QStringLiteral("sequences")).toByteArray()).array()}};
    readPresets(QJsonDocument::fromJson(settings.value(QStringLiteral("presets")).toByteArray()).array());
    readSequence(kept);
    s.shown = settings.value(QStringLiteral("shown")).toString().toStdString();
    m_interactions->load(settings.value(QStringLiteral("interactions")).toByteArray()); // none, or not right: none
}

// ---- /ui: the window's own state

void Device::buildUi()
{
    group("/ui", "Interface", "What the window shows: the tab and the drawer of the signals are parameters like the others, and move by OSC");
    auto &tab = bound("/ui/tab", "Tab", CoreParameter::Type::Choice, s.tab, [this](CoreParameter &p) { p.choices(m_tabs); });
    tab.description = "The active section of the window";
    auto move = [this](int by) {
        const auto at = std::find(m_tabs.begin(), m_tabs.end(), s.tab);
        const int n = int(m_tabs.size());
        s.tab = m_tabs[std::size_t((int(at - m_tabs.begin()) + by + n) % n)];
        m_tree.changed("/ui/tab");
        return true;
    };
    action("/ui/tab/next", "N", "Next tab", "The tab after, round", [move](const ValueList &) { return move(1); });
    action("/ui/tab/previous", "N", "Previous tab", "The tab before, round", [move](const ValueList &) { return move(-1); });
}

// ---- timeline playback

void Device::publishValues(Timeline &t, const std::vector<double> &values)
{
    if (t.trackOutputs.size() != t.anim.tracks.size()) buildTracks(t);
    for (size_t i = 0; i < values.size() && i < t.values.size(); ++i) {
        if (!std::isfinite(values[i]) || t.values[i] == values[i]) continue;
        t.values[i] = values[i];
        m_tree.changed(t.trackOutputs[i]);
    }
}

void Device::tick()
{
    const double dt = m_clock.restart() / 1000.0;
    m_up += dt;
    m_presetPlayback.advance(m_tree, dt);
    m_sequencer.advance(dt); // its waits, on this thread (fadesManual)
    TimelineSink sink(*this);
    for (Timeline &t : m_timelines) {
        const std::string b = base(t);
        if (t.anim.state == AnimState::Playing) { // a timeline not playing holds its values
            const Said before = said(t);
            const int pass = t.anim.pass();
            std::vector<double> values;
            const bool more = m_player.advance(t.anim, dt, sink, &values);
            if (more && t.anim.pass() != pass) m_tree.fire(b + "/signals/cycle"); // a new pass
            if (!more) m_tree.fire(b + "/signals/done"); // its passes are done: it stopped at its start, its last values held
            tell(t, before);
            publishValues(t, values);
        }
        m_tree.fire(b + "/signals/progress", {Value(t.anim.progress())});
        m_tree.fire(b + "/signals/seconds", {Value(t.anim.played())});
    }
    m_interactions->step(dt); // after the timelines: what their tracks published this frame goes on in this frame
    if (m_ticked) m_ticked();
}

Device::~Device()
{
    if (m_saveTimer.isActive()) { // an edit not kept yet
        m_saveTimer.stop();
        writeSettings();
    }
}
