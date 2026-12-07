#include "responseslog.h"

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
                                 const QString& sourceFilePath )
{
    if ( name.isEmpty() || lines.isEmpty() ) {
        return;
    }
    const auto key = keyFor( name, sourceFilePath );
    const bool added = !tabs_.contains( key );
    auto& tab = tabs_[ key ];
    // The first writer's spelling names the file; the source names its folder and the window
    // that opens it.
    if ( added ) {
        tab.name = name;
        tab.sourceFilePath = sourceFilePath;
    }
    tab.pending.append( lines );
    tab.lastUse = ++uses_;
    if ( added ) {
        forgetOldTabs();
    }
    if ( !flushTimer_.isActive() ) {
        flushTimer_.start();
    }
}

QString ResponseOutputTabs::keyFor( const QString& name, const QString& sourceFilePath )
{
    const auto source = sourceFilePath.isEmpty()
                            ? QString{}
                            : QDir::cleanPath( QFileInfo( sourceFilePath ).absoluteFilePath() );
    return name.toLower() + QChar( QChar::Null ) + source;
}

void ResponseOutputTabs::forgetOldTabs()
{
    while ( tabs_.size() > MaxTabs ) {
        auto oldest = tabs_.end();
        for ( auto tab = tabs_.begin(); tab != tabs_.end(); ++tab ) {
            const bool older = oldest == tabs_.end() || tab->lastUse < oldest->lastUse;
            if ( tab->pending.isEmpty() && older ) {
                oldest = tab;
            }
        }
        // Every tab has lines queued: they are written first, and forgotten at the next flush.
        if ( oldest == tabs_.end() ) {
            return;
        }
        LOG_DEBUG << "Process output tab \"" << oldest->name.toStdString() << "\" ("
                  << oldest->filePath.toStdString() << ") is not followed any more";
        tabs_.erase( oldest );
    }
}

qsizetype ResponseOutputTabs::tabCount() const
{
    return tabs_.size();
}

void ResponseOutputTabs::flush()
{
    flushTimer_.stop();
    // Announced once every file is written: a receiver may queue more lines.
    QVector<std::pair<QString, QString>> createdFiles;
    QStringList updatedFiles;
    for ( auto tab = tabs_.begin(); tab != tabs_.end(); ++tab ) {
        if ( tab->pending.isEmpty() ) {
            continue;
        }
        const auto lines = tab->pending;
        tab->pending.clear();
        // A file that was deleted is made again, new, and opened again.
        if ( !tab->filePath.isEmpty() && !QFileInfo::exists( tab->filePath ) ) {
            LOG_INFO << "Process output tab file " << tab->filePath.toStdString()
                     << " is gone: a new one is made";
            tab->filePath.clear();
        }
        const bool created = tab->filePath.isEmpty();
        if ( created && !createFile( tab->name, &tab.value() ) ) {
            continue;
        }
        QFile file( tab->filePath );
        if ( !file.open( QIODevice::WriteOnly | QIODevice::Append ) ) {
            LOG_WARNING << "Process output tab file " << tab->filePath.toStdString()
                        << " cannot be written: " << file.errorString().toStdString();
            continue;
        }
        file.write( ( lines.join( QLatin1Char( '\n' ) ) + QLatin1Char( '\n' ) ).toUtf8() );
        file.close();
        if ( created ) {
            createdFiles.append( { tab->filePath, tab->sourceFilePath } );
        }
        updatedFiles.append( tab->filePath );
    }
    forgetOldTabs();
    for ( const auto& [ path, source ] : std::as_const( createdFiles ) ) {
        Q_EMIT tabFileCreated( path, source );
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
