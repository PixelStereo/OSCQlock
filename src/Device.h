#pragma once
// OSCQlock: timelines that drive the devices of the network (OSC and OSCQuery), played by hand, by a cue list or by OSC. Everything it is
// and does is a node of its own tree (an OSCQuery device itself), so that a controller drives it as it drives anything else:
//
//   /timelines   the timelines: as many as one wants, each a sub-tab of the first tab and a node /timelines/<slug> (its name, transport,
//                passes, tracks, signals). /timelines/shown is the sub-tab shown; /timelines/new, new-named, remove make and remove them.
//                Their tracks drive OSCQlock's own outputs or the devices of the network (Destinations.h), through the filters of pxs-core
//   /sequence    the cue list, NyxMap's sequencer (pxs/Sequencer.h): go, back, stop, stop_all, step (a step by its number); where it is,
//                the step GO plays next, how many steps
//   /ui          the window's own state: its tab (and the actions that move it)
//
// A track drives its destination through its filters, and its value is at its own address (/timelines/<slug>/tracks/<slug>/output).
// What a track drives beyond that, shared filters and several targets, is an interaction (pxs-core's, through pxs-qt's InteractionRunner)
// whose Internal source is that address: holder 0 is OSCQlock's own tree, the other holders are the devices of Destinations.
//
// A show (the timelines, the sequence, the devices made by hand) is saved in a file (show()/loadShow()) and kept between launches.
#include <pxs/TimelineHost.h>
#include <Interactions.h>
#include <AnimPlayer.h>
#include <pxs/InteractionRunner.h>
#include <pxs/Sequencer.h>
#include <pxs/core/tree/preset.h>
#include <pxs/core/tree/tree.h>

#include <QElapsedTimer>
#include <QObject>
#include <QTimer>

#include <random>
#include <string>
#include <vector>

#include <QJsonArray>
#include <QByteArray>
#include <QJsonObject>
#include <QStringList>

#include <algorithm>
#include <functional>
#include <map>
#include <memory>

class Destinations;

// The timelines are NyxMap's (pxs-core's logic, pxs-qt's editor). Each is a node of /timelines with its settings and its transport as
// parameters, and the editor of the window edits the same timeline: both say every change to the tree.
class Device : public QObject, public TimelineHost, public SequencerHost
{
public:
    // `persistent`: the timelines are read from the settings and kept there (the window's; --check runs without)
    explicit Device(QObject *parent = nullptr, bool persistent = false);
    ~Device() override;

    struct Timeline {
        Animation anim;             // its id, name, transport and tracks
        std::string slug;           // its node: /timelines/<slug>
        std::vector<double> values; // each track's value now, after its filters
        int passesDone = 0;
        std::vector<std::string> trackOutputs;
    };
    const std::vector<Timeline> &timelines() const { return m_timelines; }
    const Timeline *timeline(quint64 id) const;
    quint64 addTimeline(const QString &name = {}); // with a track of a sine on its own output; its id
    bool removeTimeline(quint64 id);               // the last one stays
    void restoreTimeline(const Animation &timeline, const std::string &slug, int index); // one removed, back at its place (undo), with its id
    void renameTimeline(quint64 id, const QString &name);
    quint64 shown() const; // the sub-tab shown (/timelines/shown)
    void show(quint64 id);
    // The list changed (added, removed, renamed, another shown): the window's sub-tabs, the cues' timelines. An id for forgetTimelinesListener
    int addTimelinesListener(std::function<void()> callback)
    {
        m_timelinesListeners.emplace_back(++m_lastListener, std::move(callback));
        return m_lastListener;
    }
    void forgetTimelinesListener(int id)
    {
        m_timelinesListeners.erase(std::remove_if(m_timelinesListeners.begin(), m_timelinesListeners.end(), [id](const auto &l) { return l.first == id; }),
                                   m_timelinesListeners.end());
    }

    // A timeline as the editor reads it and writes it back (it keeps where it is: its state, its clock)
    void setTimeline(quint64 id, const Animation &edited, bool deferTrackTree = false);
    void control(quint64 id, AnimAction action, double time = 0);
    AnimationPlayback playback(quint64 id) const;
    // Told after each step (the window's playhead)
    void onTick(std::function<void()> callback) { m_ticked = std::move(callback); }
    void setDestinations(Destinations *destinations); // the track nodes say the devices' names
    Destinations *destinations() const { return m_destinations; }

    // TimelineHost: what a track drives. Holder 0 is OSCQlock's own output (its signal /timelines/<slug>/tracks/<n>/value), the others are
    // the devices of Destinations
    std::vector<ParamInfo> animatableParams(quint64 holder) const override;
    bool animParamValue(quint64 holder, const QString &path, double *value) const override;
    bool animationFilterSignal(quint64 holder, quint64 timeline, const QString &path, double *input, std::vector<double> *stages) const override;

    // ---- the cue list: NyxMap's sequencer (pxs-qt), its steps driving the timelines. The Device is its host, and moves its waits
    // with its own clock (on this thread: fadesManual)

    // The presets of the show: captures of the tree state
    const std::vector<pxs::core::tree::Preset> &presets() const { return m_presets; }
    void setPresets(const std::vector<pxs::core::tree::Preset> &presets);
    int addPresetsListener(std::function<void()> callback)
    {
        m_presetsListeners.emplace_back(++m_lastPresetsListener, std::move(callback));
        return m_lastPresetsListener;
    }
    void forgetPresetsListener(int id)
    {
        m_presetsListeners.erase(std::remove_if(m_presetsListeners.begin(), m_presetsListeners.end(), [id](const auto &l) { return l.first == id; }),
                                 m_presetsListeners.end());
    }

    Sequencer &sequencer() { return m_sequencer; }
    const Sequencer &sequencer() const { return m_sequencer; }

    // SequencerHost: the timelines a step drives, the musical clock
    void controlAnimation(quint64 id, AnimAction action, double value, AnimLoop loop, int repeat) override;
    double animationPlayTime(quint64 id) const override;
    double animationRemaining(quint64 id) const override;
    int indexOfPreset(quint64 id) const override;
    void onPresetRejected(std::function<void(const QString &)> fn) { m_presetRejected = std::move(fn); }
    bool applyPreset(int index, double fade = -1, const pxs::core::tree::Preset &overrides = {});
    void recallPreset(int index, double fade) override;
    void recallPreset(int index, double fade, const pxs::core::tree::Preset &overrides) override;
    double presetDuration(quint64 id, double fade, const pxs::core::tree::Preset &overrides) const override;
    void finishRecalls() override { m_presetPlayback.finish(m_tree); }
    const BeatClock &beatClock() const override { return m_beat; }
    bool fadesManual() const override { return true; }
    void stopAll(); // every wait and follow of the sequences stopped, and every timeline

    // ---- a show: the timelines, the sequence, and (with Destinations) the devices made by hand

    QJsonObject show() const;
    QJsonArray presetsJson() const;
    bool loadShow(const QJsonObject &show, QString *error = nullptr); // replaces the timelines and the sequence
    // What a show file holds (the timelines, the sequence, the devices) differs from when it was last saved or opened: a play or a seek does
    // not count
    bool modified() const;
    void setSaved(); // what it holds now is what is saved

    // ---- the interactions: a track's address (or any value of the tree) to targets, through shared filters and the graph. Stepped each
    // frame after the timelines. An edit of the list or of the graph is said with interactionsEdited() (saved, the show modified)
    InteractionRunner &interactions() { return *m_interactions; }
    const InteractionRunner &interactions() const { return *m_interactions; }
    void interactionsEdited();

    pxs::core::tree::Tree &tree() { return m_tree; }
    // The top-level nodes that are tabs, in order (the signals are in a drawer of their own, not in a tab)
    const std::vector<std::string> &tabs() const { return m_tabs; }
    // Every node's address in the order it was declared: how the window orders what a node holds (the tree itself is sorted by name)
    const std::vector<std::string> &declared() const { return m_declared; }

private:
    // Each timeline owns its parameters under /timelines
    struct State {
        std::string tab = "timelines";
        std::string shown; // the timeline shown, its slug
    };

    void buildTimelines();
    void buildSequence();
    void buildUi();

    // A container, said: its label and what it is for
    pxs::core::tree::Node &group(const char *path, const char *label, const char *description = "");
    template <class T, class Configure>
    pxs::core::tree::Node &bound(const char *path, const char *label, pxs::core::tree::Parameter::Type type, T &ref, Configure configure);
    pxs::core::tree::Node &signal(const char *path, const char *type, const char *label, const char *description, std::vector<pxs::core::tree::ArgRange> ranges = {},
                                  std::vector<std::string> extendedType = {});
    void action(const char *path, const char *type, const char *label, const char *description, std::function<bool(const pxs::core::ValueList &)> handler);
    void said(const std::string &path, const pxs::core::ValueList &args); // the last action, on /timelines/last-action

    // What the parameters of a timeline say, to tell the tree which changed
    struct Said {
        AnimState state = AnimState::Stopped;
        int loop = 0, repeat = 0, passesDone = 0;
        double duration = 0, speed = 0, position = 0, played = 0;
        std::string name;
    };
    Timeline *find(quint64 id);
    Said said(const Timeline &t) const;
    void tell(const Timeline &t, const Said &before); // the tree told of what differs from `before`
    int passesDone(const Timeline &t) const;
    std::string base(const Timeline &t) const { return "/timelines/" + t.slug; }
    std::string claimTimelineName(const QString &name, bool reservePresetScopes = false) const;
    void buildTimeline(Timeline &t);  // its nodes
    void buildTracks(Timeline &t);    // its tracks' nodes, made again when they are not as many
    void buildShown();                // /timelines/shown: a choice of the timelines, made again when they change
    void timelinesChanged();
    void updateDeviceReferences();
    // Each track's value now (the editor and the tree show it): the values the playback computed
    void publishValues(Timeline &t, const std::vector<double> &values);
    class TimelineSink;
    void tick();
    void sequenceChanged(); // the nodes of /sequence told, the settings
    QJsonArray timelinesJson(bool includeTransport = true) const;
    void readTimelines(const QJsonArray &list);
    void readSequence(const QJsonObject &o);
    void load();
    void save();          // soon (the settings are written a moment after the last edit)
    void writeSettings(); // now

    pxs::core::tree::Tree m_tree;
    std::vector<std::string> m_tabs, m_declared;
    State s;
    std::vector<Timeline> m_timelines;
    quint64 m_nextTimeline = 1;
    AnimPlayer m_player; // the timelines' playback, the one NyxMap has (pxs-qt)
    class InteractionsHost;
    std::unique_ptr<InteractionsHost> m_interactionHost;
    std::unique_ptr<InteractionRunner> m_interactions;
    QJsonObject interactionsJson() const; // the show's "interactions", "interaction_groups", "interaction_graph"
    bool readInteractions(const QJsonObject &show, QString *error);
    Destinations *m_destinations = nullptr;
    bool m_persistent = false;
    QTimer m_saveTimer;
    std::function<void()> m_ticked;
    std::vector<std::pair<int, std::function<void()>>> m_timelinesListeners;
    int m_lastListener = 0;
    void tellTimelines() const
    {
        for (const auto &l : std::vector(m_timelinesListeners)) l.second();
    }
    void readPresets(const QJsonArray &presets);
    pxs::core::tree::PresetPlayback m_presetPlayback;
    std::function<void(const QString &)> m_presetRejected;
    std::vector<pxs::core::tree::Preset> m_presets;
    std::vector<std::pair<int, std::function<void()>>> m_presetsListeners;
    int m_lastPresetsListener = 0;
    void tellPresets() const
    {
        for (const auto &l : std::vector(m_presetsListeners)) l.second();
    }
    pxs::Annotated<QRecursiveMutex> m_lock; // the sequencer's (everything here is on one thread: fadesManual)
    BeatClock m_beat;
    Sequencer m_sequencer;
    QByteArray snapshot() const; // what a show file holds, compact
    QByteArray m_saved;          // the snapshot when it was last saved or opened
    mutable bool m_stale = true, m_differs = false;
    QTimer m_timer;
    QElapsedTimer m_clock;
    std::mt19937 m_rng{std::random_device{}()};
    double m_up = 0; // seconds since it started
};
