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
// makes a new file), and a file that was deleted is made again, new, on the next write.
class ResponseOutputTabs : public QObject {
    Q_OBJECT
  public:
    static constexpr int FlushIntervalMs = 100;
    static constexpr qsizetype MaxTabs = 64;
    // The longest file name stem, in UTF-8 bytes: with the "_<date>_<time>.log" ending (24
    // bytes) and a uniqueness suffix ("_2", ...) a file name stays well within the 255 bytes
    // ext4 and APFS allow, whatever script the tab name is in.
    static constexpr qsizetype MaxFileNameStemBytes = 200;

    static ResponseOutputTabs& instance();

    // Queues `lines` for the tab `name` (a valid output tab name); `sourceFilePath` is the capture
    // file of the tab whose line fired.
    void append( const QString& name, const QStringList& lines, const QString& sourceFilePath );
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

  private:
    ResponseOutputTabs();

    struct Tab {
        QString name;
        QString filePath;
        QStringList pending;
        QString sourceFilePath;
        // When it was last appended to (a counter), to forget the oldest past MaxTabs.
        quint64 lastUse = 0;
    };
    // Makes the tab's file (its folder too); false when it cannot.
    bool createFile( const QString& name, Tab* tab );
    // Forgets the tabs written to longest ago, with nothing queued, until at most MaxTabs remain.
    void forgetOldTabs();
    // A tab's key: the name's lower case (one tab whatever case a step spells it in) and the
    // source capture file.
    static QString keyFor( const QString& name, const QString& sourceFilePath );

    QHash<QString, Tab> tabs_;
    quint64 uses_ = 0;
    QString directory_;
    QTimer flushTimer_;
};
