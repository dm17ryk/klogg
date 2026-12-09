#pragma once

#include <deque>

#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVector>

// #259c: one entry of the Responses log, one line of text.
struct ResponsesLogEntry {
    QDateTime time;
    int responseId = -1;
    QString responseName;
    QString text;
    // A kept output line of a process step, not an event of the run.
    bool output = false;
};

// The Responses log (#259c): what automatic responses did, as it happens: each run (fired,
// skipped, not run), each step (a send, a program started, its exit code), and every output line
// a process step kept. The Responses window shows it; each entry also goes to the debug log (an
// event at INFO, an output line at DEBUG). It keeps the last MaxEntries entries in memory; it is
// not saved.
class ResponsesLog : public QObject {
    Q_OBJECT
  public:
    static constexpr qsizetype MaxEntries = 5000;
    // A longer entry is cut, and marked.
    static constexpr qsizetype MaxEntryChars = 1000;

    static ResponsesLog& instance();

    void append( int responseId, const QString& responseName, const QString& text,
                 bool output = false );
    // The entries kept, oldest first.
    QVector<ResponsesLogEntry> entries() const;
    // How many entries were dropped to keep the last MaxEntries since the last clear().
    qint64 droppedEntries() const;
    void clear();

    // An entry as the Responses window shows it: its time, the response and the text.
    static QString format( const ResponsesLogEntry& entry );

  Q_SIGNALS:
    void entryAdded( const ResponsesLogEntry& entry );
    void cleared();

  private:
    ResponsesLog() = default;

    std::deque<ResponsesLogEntry> entries_;
    qint64 dropped_ = 0;
};

// The CILogg tabs process steps write their kept output to ("output_tab", #259c). A tab is a
// file CILogg writes and a tab follows, as a COM capture is: "<name>_<date>_<time>.log", made on
// the first write to that name from a source capture file in this run of CILogg, in the folder
// of that capture file (or the folder setDirectory names). Each source capture file gets its own
// file for a name (two boards writing "Process output" get one each, and a reconnect, which
// starts a new capture file, starts a new one), so each window opens what its own tab wrote.
// Writes are gathered and flushed every FlushIntervalMs (and by flush()), so a chatty program
// does not open the file for every line. The main window opens the tab when its file is made
// (tabFileCreated) and reloads it on each flush (tabFileUpdated). At most MaxTabs files are
// followed at once: past it, the one written to longest ago is forgotten (a later write to it
// makes a new file), and a file that was deleted is made again, new, on the next write; either
// way the old file is retired (tabFileRetired), and the main window closes the view it opened of
// it (ResponseOutputViews), so the bound holds for the views too (#259c review round 3).
// A write that fails (a full disk, a quota, a folder that cannot be made) is announced as nothing
// else: a warning in the debug log and an entry in the Responses log, once until the tab's file
// can be written again. Its lines stay queued, the last MaxPendingLines of them, and are written
// again every RetryIntervalMs and with each later write to the tab; how many were dropped past
// that cap is written to the file, as one line, when it can be written again.
class ResponseOutputTabs : public QObject {
    Q_OBJECT
  public:
    static constexpr int FlushIntervalMs = 100;
    static constexpr int RetryIntervalMs = 2000;
    static constexpr qsizetype MaxTabs = 64;
    // The most lines a tab whose file cannot be written keeps queued.
    static constexpr qsizetype MaxPendingLines = 5000;
    // The longest file name stem, in UTF-8 bytes: with the "_<date>_<time>.log" ending (24
    // bytes) and a uniqueness suffix ("_2", ...) a file name stays well within the 255 bytes
    // ext4 and APFS allow, whatever script the tab name is in.
    static constexpr qsizetype MaxFileNameStemBytes = 200;

    static ResponseOutputTabs& instance();

    // Queues `lines` for the tab `name` (a valid output tab name); `sourceFilePath` is the capture
    // file of the tab whose line fired. `responseId` and `responseName`: the response whose step
    // wrote them, which a Responses log entry about a failed write names.
    void append( const QString& name, const QStringList& lines, const QString& sourceFilePath,
                 int responseId = -1, const QString& responseName = {} );
    // Writes what is queued now.
    void flush();
    // The file of the tab `name` written from `sourceFilePath` in this run of CILogg, or an empty
    // string before its first write.
    QString filePath( const QString& name, const QString& sourceFilePath ) const;
    // How many tab files are followed now.
    qsizetype tabCount() const;
    // The folder new tab files go to; empty (the default) for the source tab's capture folder.
    void setDirectory( const QString& directory );
    // Forgets every tab file (the next write to a name makes a new one): for tests.
    void reset();

    // The file name for the tab `name` made at `time`: the name with each character a file name
    // may not hold replaced by '_', cut on a character boundary to MaxFileNameStemBytes UTF-8
    // bytes, then the date and time.
    static QString fileNameFor( const QString& name, const QDateTime& time );

  Q_SIGNALS:
    // The tab's file was made: the window that shows `sourceFilePath` opens it.
    void tabFileCreated( const QString& filePath, const QString& sourceFilePath );
    // The tab's file grew.
    void tabFileUpdated( const QString& filePath );
    // The tab's file is not written any more (its tab was forgotten past MaxTabs, or the file was
    // deleted and a new one is made): a view that follows it may be closed.
    void tabFileRetired( const QString& filePath );

  private:
    ResponseOutputTabs();

    struct Tab {
        QString name;
        QString filePath;
        QStringList pending;
        QString sourceFilePath;
        // When it was last appended to (a counter), to forget the oldest past MaxTabs.
        quint64 lastUse = 0;
        // tabFileCreated was emitted for filePath (its first write succeeded).
        bool announced = false;
        // The last write failed (announced once, until a write succeeds).
        bool failing = false;
        // Lines dropped past MaxPendingLines while the file could not be written.
        qint64 lostLines = 0;
        // The response that wrote to it last.
        int responseId = -1;
        QString responseName;
    };
    // Picks the tab's file (makes its folder); false when it cannot.
    bool createFile( const QString& name, Tab* tab );
    // Writes the tab's queued lines to its file (making it first); false with `error` when they
    // could not all be written, and they stay queued.
    bool writePending( Tab* tab, QString* error );
    // A write of the tab failed: its queue is cut to MaxPendingLines, and the first failure of a
    // run of them is logged.
    void writeFailed( Tab* tab, const QString& error );
    // Cuts the tab's queue to its last MaxPendingLines lines, counting the others lost.
    static void trimPending( Tab* tab );
    // Forgets the tabs written to longest ago until at most MaxTabs remain: one with nothing
    // queued, else one whose file cannot be written (its queued lines are lost). Returns the files
    // of the forgotten tabs that were announced, to retire.
    QStringList forgetOldTabs();
    // A tab's key: the name's lower case (one tab whatever case a step spells it in) and the
    // source capture file.
    static QString keyFor( const QString& name, const QString& sourceFilePath );

    QHash<QString, Tab> tabs_;
    quint64 uses_ = 0;
    QString directory_;
    QTimer flushTimer_;
};

// The views of output tab files the main windows opened by themselves (#259c review round 3),
// so that the MaxTabs bound of ResponseOutputTabs bounds the open views, their crawlers and their
// file watches too. The main window records each view it opens (opened), each view that closes
// (closed), and asks what to do with the view of a retired file (retire): a view CILogg opened is
// closed, unless its window shows it now (the user is looking at it), where it stays open and
// stops following; a view the user opened, or one already retired, is left as it is. At most
// MaxViews views are tracked: opening one more retires the one opened longest ago. The main
// window keeps the decisions here and only applies them, so they are tested without a window.
class ResponseOutputViews {
  public:
    static constexpr qsizetype MaxViews = ResponseOutputTabs::MaxTabs;

    enum class Retire {
        Keep,          // Not a view CILogg opened (or one already retired): left as it is.
        Close,         // Closed.
        StopFollowing, // Its window shows it: kept open, not following any more.
    };

    // CILogg opened a view of `filePath` (again, if it was opened before: it is now the newest).
    // Returns the files opened longest ago past MaxViews, oldest first: the caller retires each.
    QStringList opened( const QString& filePath );
    // The view of `filePath` closed: it is not tracked any more.
    void closed( const QString& filePath );
    // What to do with the view of the retired file `filePath`; `shown`: its window shows it now.
    // It is not tracked any more.
    Retire retire( const QString& filePath, bool shown );
    bool contains( const QString& filePath ) const;
    qsizetype count() const;

  private:
    static QString keyFor( const QString& filePath );

    // Opened longest ago first.
    QStringList files_;
};
