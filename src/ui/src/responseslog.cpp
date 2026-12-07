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
    auto& tab = tabs_[ name.toLower() ];
    // The first writer's spelling and source tab name the file and the window that opens it.
    if ( tab.name.isEmpty() ) {
        tab.name = name;
        tab.sourceFilePath = sourceFilePath;
    }
    tab.pending.append( lines );
    if ( !flushTimer_.isActive() ) {
        flushTimer_.start();
    }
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
    for ( const auto& [ path, source ] : std::as_const( createdFiles ) ) {
        Q_EMIT tabFileCreated( path, source );
    }
    for ( const auto& path : std::as_const( updatedFiles ) ) {
        Q_EMIT tabFileUpdated( path );
    }
}

QString ResponseOutputTabs::filePath( const QString& name ) const
{
    return tabs_.value( name.toLower() ).filePath;
}

void ResponseOutputTabs::setDirectory( const QString& directory )
{
    directory_ = directory;
}

void ResponseOutputTabs::reset()
{
    flushTimer_.stop();
    tabs_.clear();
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
    return QStringLiteral( "%1_%2.log" )
        .arg( stem, time.toString( QStringLiteral( "yyyy-MM-dd_HH-mm-ss" ) ) );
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
