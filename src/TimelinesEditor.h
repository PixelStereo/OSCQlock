#pragma once
// The first tab: the timelines, a sub-tab each (+ makes one, double-click renames, ✕ removes; the sub-tab shown is /timelines/shown, so
// OSC moves it too), and the one shown in pxs-qt's editor (NyxMap's): its transport, its passes, and its tracks, each with what it drives
// (OSCQlock's own output, or a number of a device of the network: Destinations.h) and its filters. The editor edits the Device's
// timeline, and the Device tells the tree what changed: an edit here is an OSC feedback like any other.
#include "Device.h"

#include <pxs/TimelineEditor.h>

class QUndoStack;
class QTabBar;

class TimelineEditor : public pxs::timelineview::AnimEditor
{
public:
    TimelineEditor(Device *device, QUndoStack *undo, QWidget *parent = nullptr);
    ~TimelineEditor() override;
    void setTimeline(quint64 id); // the one shown
    quint64 timelineId() const { return m_id; }
    Device *device() const { return m_device; }
    void deleteTrack(int index);
    // A track chosen (a click in its row, the + Track button): the window shows its filters in the inspector
    void onTrackChosen(std::function<void()> f) { m_trackChosen = std::move(f); }
    void showSelection(); // the selected track's row stands out (cheap when nothing changed: the window calls it each step)

protected:
    bool fetchPlayback(AnimationPlayback *a) const override;
    bool fetch(Animation *a) const override;
    void store(const Animation &before, const Animation &after, const QString &text, const QString &mergeKey) override;
    void control(AnimAction action, double time) override;
    QString trackLabel(const AnimTrack &track) const override;
    // The devices a track can drive (its Add Target menu, and the names of its targets)
    std::vector<std::pair<quint64, QString>> targetHolders() const override;
    pxs::timelineview::TrackRow *makeRow(int index) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    Device *m_device;
    quint64 m_id = 0;
    int m_observer = 0;
    std::function<void()> m_trackChosen;
    int m_shownSelected = -1;
    const void *m_shownRows = nullptr; // the first row when it was shown (rows rebuilt: shown again)
    size_t m_shownCount = 0;
};

class TimelinesPage : public QWidget
{
public:
    TimelinesPage(Device *device, QUndoStack *undo, QWidget *parent = nullptr);
    ~TimelinesPage() override;
    void setInspectorSink(std::function<void(quint64)> sink) { m_inspectorSink = std::move(sink); }
    // The inspector's panel: the selected track's shared filters and targets, with a track picker
    QWidget *filterPanel() const { return m_editor->filterPanel(); }
    void tick(); // a step of the device (the window calls it)

private:
    void sync(); // the sub-tabs from the Device's timelines, the one shown in the editor

    Device *m_device;
    QUndoStack *m_undo;
    QTabBar *m_tabs;
    TimelineEditor *m_editor;
    bool m_syncing = false;
    int m_listener = 0;
    std::function<void(quint64)> m_inspectorSink;
};
