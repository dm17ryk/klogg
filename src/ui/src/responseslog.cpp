#include "responseslog.h"

#include <algorithm>
#include <utility>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include "log.h"

namespace {
QString cutEntryText( const QString& text )
{
    // One line: a line break would read as another entry.
    auto line = text;
    line.replace( QLatin1Char( '\r' ), QLatin1Char( ' ' ) );
    line.replace( QLatin1Char( '\n' ), QLatin1Char( ' ' ) );
    if ( line.size() <= ResponsesLog::MaxEntryChars ) {
        return line;
    }
    return line.left( ResponsesLog::MaxEntryChars )
           + QStringLiteral( "... (%1 characters)" ).arg( line.size() );
}

// The longest start of `text` that is at most `maxBytes` bytes in UTF-8, cut between code
// points (a surrogate pair is never split).
QString leftUtf8Bytes( const QString& text, qsizetype maxBytes )
{
    qsizetype bytes = 0;
    qsizetype index = 0;
    while ( index < text.size() ) {
        const auto unit = text.at( index ).unicode();
        qsizetype units = 1;
        qsizetype unitBytes = 3;
        if ( unit < 0x80 ) {
            unitBytes = 1;
        }
        else if ( unit < 0x800 ) {
            unitBytes = 2;
        }
        else if ( QChar::isHighSurrogate( unit ) && index + 1 < text.size()
                  && text.at( index + 1 ).isLowSurrogate() ) {
            units = 2;
            unitBytes = 4;
        }
        if ( bytes + unitBytes > maxBytes ) {
            break;
        }
        bytes += unitBytes;
        index += units;
    }
    return text.left( index );
}
} // namespace

ResponsesLog& ResponsesLog::instance()
{
    static ResponsesLog log;
    return log;
}

void ResponsesLog::append( int responseId, const QString& responseName, const QString& text,
                           bool output )
{
    ResponsesLogEntry entry;
    entry.time = QDateTime::currentDateTime();
    entry.responseId = responseId;
    entry.responseName = responseName;
    entry.text = cutEntryText( text );
    entry.output = output;
    if ( output ) {
        LOG_DEBUG << "Responses log: response " << responseId << " \""
                  << responseName.toStdString() << "\": " << entry.text.toStdString();
    }
    else {
        LOG_INFO << "Responses log: response " << responseId << " \""
                 << responseName.toStdString() << "\": " << entry.text.toStdString();
    }
    entries_.push_back( entry );
    while ( static_cast<qsizetype>( entries_.size() ) > MaxEntries ) {
        entries_.pop_front();
        ++dropped_;
    }
    Q_EMIT entryAdded( entry );
}

QVector<ResponsesLogEntry> ResponsesLog::entries() const
{
    return QVector<ResponsesLogEntry>( entries_.cbegin(), entries_.cend() );
}

qint64 ResponsesLog::droppedEntries() const
{
    return dropped_;
}

void ResponsesLog::clear()
{
    entries_.clear();
    dropped_ = 0;
    Q_EMIT cleared();
}

QString ResponsesLog::format( const ResponsesLogEntry& entry )
{
    return QStringLiteral( "%1 [%2 \"%3\"]%4 %5" )
        .arg( entry.time.toString( QStringLiteral( "HH:mm:ss.zzz" ) ),
              QString::number( entry.responseId ), entry.responseName,
              entry.output ? QStringLiteral( " |" ) : QString{}, entry.text );
}

ResponseOutputTabs::ResponseOutputTabs()
{
    flushTimer_.setSingleShot( true );
    flushTimer_.setInterval( FlushIntervalMs );
    connect( &flushTimer_, &QTimer::timeout, this, &ResponseOutputTabs::flush );
    // What is queued when CILogg quits is written, and no timer outlives the application.
    if ( auto* application = QCoreApplication::instance() ) {
        connect( application, &QCoreApplication::aboutToQuit, this, &ResponseOutputTabs::flush );
    }
}

ResponseOutputTabs& ResponseOutputTabs::instance()
{
    static ResponseOutputTabs tabs;
    return tabs;
}

void ResponseOutputTabs::append( const QString& name, const QStringList& lines,
                                 const QString& sourceFilePath, int responseId,
                                 const QString& responseName )
{
    if ( name.isEmpty() || lines.isEmpty() ) {
        return;
    }
    const auto key = keyFor( name, sourceFilePath );
    const bool added = !tabs_.contains( key );
    QStringList retired;
    {
        auto& tab = tabs_[ key ];
        // The first writer's spelling names the file; the source names its folder and the window
        // that opens it.
        if ( added ) {
            tab.name = name;
            tab.sourceFilePath = sourceFilePath;
        }
        if ( responseId >= 0 || !responseName.isEmpty() ) {
            tab.responseId = responseId;
            tab.responseName = responseName;
        }
        tab.pending.append( lines );
        // A file that cannot be written keeps a bounded queue between its retries.
        if ( tab.failing ) {
            trimPending( &tab );
        }
        tab.lastUse = ++uses_;
    }
    // `tab` may not be used past here: forgetting tabs erases from tabs_.
    if ( added ) {
        retired = forgetOldTabs();
    }
    if ( !flushTimer_.isActive() ) {
        flushTimer_.start( FlushIntervalMs );
    }
    for ( const auto& path : std::as_const( retired ) ) {
        Q_EMIT tabFileRetired( path );
    }
}

QString ResponseOutputTabs::keyFor( const QString& name, const QString& sourceFilePath )
{
    const auto source = sourceFilePath.isEmpty()
                            ? QString{}
                            : QDir::cleanPath( QFileInfo( sourceFilePath ).absoluteFilePath() );
    return name.toLower() + QChar( QChar::Null ) + source;
}

QStringList ResponseOutputTabs::forgetOldTabs()
{
    QStringList retired;
    while ( tabs_.size() > MaxTabs ) {
        auto oldest = tabs_.end();
        auto oldestFailing = tabs_.end();
        for ( auto tab = tabs_.begin(); tab != tabs_.end(); ++tab ) {
            if ( tab->pending.isEmpty() ) {
                if ( oldest == tabs_.end() || tab->lastUse < oldest->lastUse ) {
                    oldest = tab;
                }
            }
            else if ( tab->failing ) {
                if ( oldestFailing == tabs_.end() || tab->lastUse < oldestFailing->lastUse ) {
                    oldestFailing = tab;
                }
            }
        }
        // A tab whose file cannot be written would keep its queue, and its view, for ever: past
        // MaxTabs it goes too, with what it queued.
        if ( oldest == tabs_.end() ) {
            oldest = oldestFailing;
            if ( oldest != tabs_.end() ) {
                LOG_WARNING << "Process output tab \"" << oldest->name.toStdString() << "\" ("
                            << oldest->filePath.toStdString() << ") is not followed any more: "
                            << oldest->pending.size() << " line(s) it could not write are lost";
            }
        }
        // Every other tab has lines queued that are not known to fail: they are written first,
        // and forgotten at the next flush.
        if ( oldest == tabs_.end() ) {
            break;
        }
        LOG_DEBUG << "Process output tab \"" << oldest->name.toStdString() << "\" ("
                  << oldest->filePath.toStdString() << ") is not followed any more";
        if ( oldest->announced ) {
            retired.append( oldest->filePath );
        }
        tabs_.erase( oldest );
    }
    return retired;
}

void ResponseOutputTabs::trimPending( Tab* tab )
{
    const auto excess = tab->pending.size() - MaxPendingLines;
    if ( excess > 0 ) {
        tab->pending = tab->pending.mid( excess );
        tab->lostLines += excess;
    }
}

bool ResponseOutputTabs::writePending( Tab* tab, QString* error )
{
    if ( tab->filePath.isEmpty() && !createFile( tab->name, tab ) ) {
        *error = QStringLiteral( "its folder cannot be made" );
        return false;
    }
    QStringList lines;
    if ( tab->lostLines > 0 ) {
        lines.append( QStringLiteral( "--- %1 line(s) lost: this file could not be written ---" )
                          .arg( tab->lostLines ) );
    }
    lines.append( tab->pending );
    const auto data = ( lines.join( QLatin1Char( '\n' ) ) + QLatin1Char( '\n' ) ).toUtf8();
    QFile file( tab->filePath );
    if ( !file.open( QIODevice::WriteOnly | QIODevice::Append ) ) {
        *error = file.errorString();
        return false;
    }
    // As the capture worker does: every byte written, and flushed, or it failed (a full disk, a
    // quota). A batch written in part is written again whole.
    const auto written = file.write( data );
    if ( written != static_cast<qint64>( data.size() ) || !file.flush() ) {
        *error = file.errorString();
        return false;
    }
    file.close();
    tab->pending.clear();
    tab->lostLines = 0;
    if ( tab->failing ) {
        tab->failing = false;
        LOG_INFO << "Process output tab \"" << tab->name.toStdString() << "\" writes to "
                 << tab->filePath.toStdString() << " again";
        ResponsesLog::instance().append(
            tab->responseId, tab->responseName,
            QStringLiteral( "output tab \"%1\" is written again (%2)" )
                .arg( tab->name, QDir::toNativeSeparators( tab->filePath ) ) );
    }
    return true;
}

void ResponseOutputTabs::writeFailed( Tab* tab, const QString& error )
{
    trimPending( tab );
    if ( tab->failing ) {
        return;
    }
    tab->failing = true;
    const auto file = tab->filePath.isEmpty() ? QStringLiteral( "no file" )
                                              : QDir::toNativeSeparators( tab->filePath );
    LOG_WARNING << "Process output tab \"" << tab->name.toStdString() << "\" cannot write to "
                << file.toStdString() << ": " << error.toStdString() << "; its last "
                << MaxPendingLines << " line(s) are kept and written again";
    ResponsesLog::instance().append(
        tab->responseId, tab->responseName,
        QStringLiteral( "output tab \"%1\" cannot be written (%2): %3; its last %4 line(s) are "
                        "kept and written when it can be" )
            .arg( tab->name, file, error, QString::number( MaxPendingLines ) ) );
}

qsizetype ResponseOutputTabs::tabCount() const
{
    return tabs_.size();
}

void ResponseOutputTabs::flush()
{
    flushTimer_.stop();
    // Announced once every file is written: a receiver may queue more lines.
    struct Created {
        QString path;
        QString source;
        quint64 lastUse = 0;
    };
    QVector<Created> createdFiles;
    QStringList updatedFiles;
    QStringList retiredFiles;
    bool retry = false;
    for ( auto tab = tabs_.begin(); tab != tabs_.end(); ++tab ) {
        if ( tab->pending.isEmpty() ) {
            continue;
        }
        // A file that was deleted is made again, new, and opened again; the old one is retired.
        // (A file that was never announced, its first write having failed, keeps its name.)
        if ( tab->announced && !QFileInfo::exists( tab->filePath ) ) {
            LOG_INFO << "Process output tab file " << tab->filePath.toStdString()
                     << " is gone: a new one is made";
            retiredFiles.append( tab->filePath );
            tab->filePath.clear();
            tab->announced = false;
        }
        QString error;
        if ( !writePending( &tab.value(), &error ) ) {
            // Not announced as written: the lines stay queued for the retry.
            writeFailed( &tab.value(), error );
            retry = true;
            continue;
        }
        if ( !tab->announced ) {
            tab->announced = true;
            createdFiles.append( { tab->filePath, tab->sourceFilePath, tab->lastUse } );
        }
        updatedFiles.append( tab->filePath );
    }
    // A file made in this flush and forgotten in it too (more than MaxTabs new tabs before one
    // flush) is announced neither way: no view of it is open yet, and none should open.
    for ( const auto& path : forgetOldTabs() ) {
        const auto made = std::find_if( createdFiles.begin(), createdFiles.end(),
                                        [ &path ]( const Created& file ) { return file.path == path; } );
        if ( made != createdFiles.end() ) {
            createdFiles.erase( made );
        }
        else {
            retiredFiles.append( path );
        }
    }
    // Opened in the order they were written to, so the view bound (which closes the one opened
    // longest ago) closes the least recently used, as the tab bound does; not in hash order.
    std::sort( createdFiles.begin(), createdFiles.end(),
               []( const Created& left, const Created& right ) { return left.lastUse < right.lastUse; } );
    if ( retry ) {
        flushTimer_.start( RetryIntervalMs );
    }
    for ( const auto& path : std::as_const( retiredFiles ) ) {
        Q_EMIT tabFileRetired( path );
    }
    for ( const auto& file : std::as_const( createdFiles ) ) {
        Q_EMIT tabFileCreated( file.path, file.source );
    }
    for ( const auto& path : std::as_const( updatedFiles ) ) {
        Q_EMIT tabFileUpdated( path );
    }
}

QString ResponseOutputTabs::filePath( const QString& name, const QString& sourceFilePath ) const
{
    return tabs_.value( keyFor( name, sourceFilePath ) ).filePath;
}

void ResponseOutputTabs::setDirectory( const QString& directory )
{
    directory_ = directory;
}

void ResponseOutputTabs::reset()
{
    flushTimer_.stop();
    tabs_.clear();
    uses_ = 0;
}

QString ResponseOutputTabs::fileNameFor( const QString& name, const QDateTime& time )
{
    QString stem;
    stem.reserve( name.size() );
    for ( const auto character : name.trimmed() ) {
        static const QString forbidden = QStringLiteral( "<>:\"/\\|?*" );
        const bool unsafe = character.unicode() < 0x20 || forbidden.contains( character );
        stem.append( unsafe ? QChar( QLatin1Char( '_' ) ) : character );
    }
    // A name of 100 CJK or astral characters is 300 or 400 bytes: too long for one file name.
    return QStringLiteral( "%1_%2.log" )
        .arg( leftUtf8Bytes( stem, MaxFileNameStemBytes ),time.toString( QStringLiteral( "yyyy-MM-dd_HH-mm-ss" ) ) );
}

bool ResponseOutputTabs::createFile( const QString& name, Tab* tab )
{
    const auto folder = !directory_.isEmpty() ? directory_
                        : !tab->sourceFilePath.isEmpty()
                            ? QFileInfo( tab->sourceFilePath ).absolutePath()
                            : QDir::currentPath();
    QDir dir( folder );
    if ( !dir.exists() && !dir.mkpath( QStringLiteral( "." ) ) ) {
        LOG_WARNING << "Process output tab folder " << folder.toStdString() << " cannot be made";
        return false;
    }
    const auto base = fileNameFor( name, QDateTime::currentDateTime() );
    auto path = dir.absoluteFilePath( base );
    for ( int suffix = 2; QFileInfo::exists( path ); ++suffix ) {
        path = dir.absoluteFilePath( QStringLiteral( "%1_%2.log" )
                                         .arg( base.chopped( 4 ), QString::number( suffix ) ) );
    }
    tab->filePath = path;
    LOG_INFO << "Process output tab \"" << name.toStdString() << "\" writes to "
             << path.toStdString();
    return true;
}

QString ResponseOutputViews::keyFor( const QString& filePath )
{
    return QDir::cleanPath( QFileInfo( filePath ).absoluteFilePath() );
}

QStringList ResponseOutputViews::opened( const QString& filePath )
{
    const auto key = keyFor( filePath );
    files_.removeAll( key );
    files_.append( key );
    // Retired by the caller, which takes each out of files_ (retire).
    return files_.mid( 0, std::max<qsizetype>( 0, files_.size() - MaxViews ) );
}

void ResponseOutputViews::closed( const QString& filePath )
{
    files_.removeAll( keyFor( filePath ) );
}

ResponseOutputViews::Retire ResponseOutputViews::retire( const QString& filePath, bool shown )
{
    if ( files_.removeAll( keyFor( filePath ) ) == 0 ) {
        return Retire::Keep;
    }
    return shown ? Retire::StopFollowing : Retire::Close;
}

bool ResponseOutputViews::contains( const QString& filePath ) const
{
    return files_.contains( keyFor( filePath ) );
}

qsizetype ResponseOutputViews::count() const
{
    return files_.size();
}
