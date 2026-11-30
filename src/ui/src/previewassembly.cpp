// SPDX-License-Identifier: GPL-3.0-or-later
#include "previewassembly.h"
#include "log.h"
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <optional>

namespace {
constexpr int MaxRows = 1024;
constexpr int MaxBodyBytes = 64 * 1024;
constexpr int MaxContextBytes = 1024 * 1024;
const QString EhciProtocol = QStringLiteral( "EHCI" );
struct Operation {
    QString flow;
    QStringList lines;
    QVector<int> rows;
};
struct Frame {
    PreviewAssembly result;
    QByteArray body;
};
QString trimRecordEnd( QString line )
{
    while ( line.endsWith( '\r' ) )
        line.chop( 1 );
    return line;
}
bool acceptedHost( const QString& header, const QStringList& hosts )
{
    static const QRegularExpression field( R"(^Host:[ \t]*(\S+)[ \t]*$)",
                                           QRegularExpression::CaseInsensitiveOption );
    const auto host = field.match( header );
    return host.hasMatch()
           && ( hosts.isEmpty() || hosts.contains( host.captured( 1 ), Qt::CaseInsensitive ) );
}

constexpr int MaxFrames = 64;
constexpr int MaxCarrierPatternLength = 512;
constexpr int MaxCarrierNameLength = 64;
constexpr int MaxCarrierPrefixLength = 64;
const QStringList CarrierKeys{ "name",     "start",      "writeMarker",
                               "protocol", "bodyPrefix", "trailer" };

// A stream carrier with its regular expressions compiled (validAssemblyCarrier).
struct Carrier {
    QString name;
    QString protocol;
    QByteArray bodyPrefix;
    QRegularExpression start;   // anchored: matches a whole row payload
    QRegularExpression marker;  // a write marker inside a row payload
    QRegularExpression trailer; // anchored at the end of the body
    bool hasTrailer = false;
};

bool compiledPattern( const QVariant& value, QRegularExpression* compiled )
{
    const auto pattern = value.toString();
    if ( pattern.isEmpty() || pattern.size() > MaxCarrierPatternLength )
        return false;
    const QRegularExpression expression( pattern );
    if ( !expression.isValid() )
        return false;
    *compiled = expression;
    return true;
}

bool printableName( const QString& name )
{
    if ( name.isEmpty() || name.size() > MaxCarrierNameLength )
        return false;
    return std::all_of( name.cbegin(), name.cend(), []( QChar c ) { return c.isPrint(); } );
}

// The protocol route names (PreviewDecoderSettings::isDissectorName).
bool protocolName( const QString& value )
{
    static const QRegularExpression pattern( "\\A[A-Za-z][A-Za-z0-9_.-]{0,127}\\z" );
    return pattern.match( value ).hasMatch();
}

std::optional<Carrier> parseCarrier( const QVariant& value )
{
    if ( value.userType() != QMetaType::QVariantMap )
        return std::nullopt;
    const auto map = value.toMap();
    for ( auto item = map.cbegin(); item != map.cend(); ++item ) {
        if ( !CarrierKeys.contains( item.key() ) || item.value().userType() != QMetaType::QString )
            return std::nullopt;
    }
    Carrier carrier;
    carrier.name = map.value( "name" ).toString();
    carrier.protocol = map.value( "protocol" ).toString();
    const auto prefix = map.value( "bodyPrefix" ).toString();
    carrier.bodyPrefix = prefix.toUtf8();
    QRegularExpression start;
    if ( !printableName( carrier.name ) || !protocolName( carrier.protocol )
         || prefix.size() > MaxCarrierPrefixLength || !compiledPattern( map.value( "start" ), &start )
         || !compiledPattern( map.value( "writeMarker" ), &carrier.marker ) )
        return std::nullopt;
    const auto startGroups = start.namedCaptureGroups();
    if ( !startGroups.contains( "writer" ) || !startGroups.contains( "request" )
         || !carrier.marker.namedCaptureGroups().contains( "writer" )
         || carrier.marker.match( QString() ).hasMatch() )
        return std::nullopt;
    carrier.start
        = QRegularExpression( QRegularExpression::anchoredPattern( start.pattern() ) );
    if ( map.contains( "trailer" ) ) {
        QRegularExpression trailer;
        if ( !compiledPattern( map.value( "trailer" ), &trailer ) )
            return std::nullopt;
        carrier.trailer = QRegularExpression( "(?:" + trailer.pattern() + ")\\z" );
        carrier.hasTrailer = true;
    }
    if ( !carrier.start.isValid() || ( carrier.hasTrailer && !carrier.trailer.isValid() ) )
        return std::nullopt;
    return carrier;
}

QVector<Carrier> parseCarriers( const QVariantList& values )
{
    QVector<Carrier> carriers;
    for ( const auto& value : values ) {
        if ( carriers.size() >= MaxAssemblyCarriers )
            break;
        if ( auto carrier = parseCarrier( value ) )
            carriers.push_back( *carrier );
        else
            LOG_DEBUG << "Preview assembly carrier skipped: invalid definition";
    }
    return carriers;
}

// A row of the snapshot: its direction (RX, TX, or raw without the envelope) and payload.
struct Row {
    QString direction;
    QString payload;
};

// One write of a row: the writer that wrote it and its text (markers removed).
struct Write {
    QString writer;
    QString text;
};

// Splits a row payload at the write markers. Text before the first marker continues the write
// of `last` (the writer that wrote last); `last` becomes the writer of the row's last write.
QVector<Write> splitWrites( const QString& payload, const QRegularExpression& marker,
                            QString* last )
{
    QVector<Write> writes;
    QString writer = *last;
    qsizetype position = 0;
    bool marked = false;
    auto matches = marker.globalMatch( payload );
    while ( matches.hasNext() ) {
        const auto match = matches.next();
        if ( match.capturedLength() == 0 )
            continue;
        if ( marked || match.capturedStart() > 0 )
            writes.push_back( { writer, payload.mid( position, match.capturedStart() - position ) } );
        marked = true;
        writer = match.captured( "writer" );
        position = match.capturedEnd();
    }
    writes.push_back( { writer, payload.mid( position ) } );
    *last = writer;
    return writes;
}

// The messages of one stream carrier in `rows`, appended to `frames`. False at the frame limit.
bool scanCarrier( const Carrier& carrier, const QVector<Row>& rows, quint64 firstPhysicalLine,
                  const QStringList& httpHosts, QVector<Frame>& frames )
{
    static const QRegularExpression requestLine( R"(^[A-Z]+ \S+ HTTP/1\.[01]$)" );
    static const QRegularExpression contentLength( R"(^Content-Length:\s*([0-9]{1,8})\s*$)",
                                                   QRegularExpression::CaseInsensitiveOption );
    bool active = false;
    bool inBody = false;
    int frame = -1;
    QString writer;
    QString direction;
    QString last;
    QString flow;
    QStringList header;
    const auto stop = [ & ]( const QString& reason ) {
        if ( frame >= 0 )
            frames[ frame ].result.reason = reason;
        LOG_DEBUG << "Preview assembly stream stopped flow=" << flow << " reason=" << reason;
        active = false;
    };
    for ( int row = 0; row < rows.size(); ++row ) {
        const auto& payload = rows[ row ].payload;
        const auto start = carrier.start.match( payload );
        if ( start.hasMatch() && requestLine.match( start.captured( "request" ) ).hasMatch() ) {
            if ( active )
                stop( "new_message" );
            active = true;
            inBody = false;
            frame = -1;
            writer = start.captured( "writer" );
            last = writer;
            direction = rows[ row ].direction;
            flow = carrier.name + ":" + writer;
            header = QStringList{ start.captured( "request" ) };
            continue;
        }
        // A stream continues only in its own direction; other rows are interleaved.
        if ( !active || rows[ row ].direction != direction )
            continue;
        bool involved = false;
        QString text;
        for ( const auto& write : splitWrites( payload, carrier.marker, &last ) ) {
            if ( write.writer == writer ) {
                involved = true;
                text += write.text;
            }
        }
        if ( !involved )
            continue;
        if ( !inBody ) {
            const auto line = trimRecordEnd( text );
            if ( !line.isEmpty() ) {
                header << line;
                continue;
            }
            qint64 expected = -1;
            int lengths = 0;
            bool host = false;
            for ( int i = 1; i < header.size(); ++i ) {
                const auto field = contentLength.match( header[ i ] );
                if ( field.hasMatch() ) {
                    ++lengths;
                    expected = field.captured( 1 ).toLongLong();
                }
                host = host || acceptedHost( header[ i ], httpHosts );
            }
            if ( lengths == 0 ) {
                stop( "missing_content_length" );
                continue;
            }
            if ( lengths > 1 || expected <= 0 ) {
                stop( "invalid_content_length" );
                continue;
            }
            if ( !host ) {
                stop( "host_not_accepted" );
                continue;
            }
            if ( frames.size() >= MaxFrames )
                return false;
            Frame created;
            created.result.state = "incomplete";
            created.result.protocol = carrier.protocol;
            created.result.flow = flow;
            created.result.expectedBytes = expected;
            frames.push_back( created );
            frame = static_cast<int>( frames.size() ) - 1;
            inBody = true;
            if ( expected > MaxBodyBytes ) {
                frames[ frame ].result.state = "limited";
                stop( "message_limit" );
            }
            continue;
        }
        if ( text.isEmpty() )
            continue;
        auto& current = frames[ frame ];
        current.body += text.toUtf8();
        current.result.physicalLines << firstPhysicalLine + static_cast<quint64>( row );
        current.result.receivedBytes = current.body.size();
        current.result.text = QString::fromUtf8( current.body );
        if ( current.result.receivedBytes > current.result.expectedBytes ) {
            stop( "message_overrun" );
        }
        else if ( current.result.receivedBytes == current.result.expectedBytes ) {
            if ( !current.body.startsWith( carrier.bodyPrefix ) )
                stop( "invalid_message_prefix" );
            else if ( carrier.hasTrailer
                      && !carrier.trailer.match( current.result.text ).hasMatch() )
                stop( "invalid_message_trailer" );
            else {
                current.result.state = "complete";
                LOG_DEBUG << "Preview assembly stream complete flow=" << flow
                          << " bytes=" << current.body.size();
                active = false;
            }
        }
    }
    if ( active )
        stop( inBody ? "message_incomplete" : "header_incomplete" );
    return true;
}
} // namespace

QStringList assembledPreviewProtocols()
{
    return { EhciProtocol };
}

QStringList assembledPreviewProtocols( const QVariantList& carriers )
{
    auto protocols = assembledPreviewProtocols();
    for ( const auto& carrier : parseCarriers( carriers ) ) {
        if ( !protocols.contains( carrier.protocol ) )
            protocols << carrier.protocol;
    }
    return protocols;
}

bool validAssemblyCarrier( const QVariant& carrier )
{
    return parseCarrier( carrier ).has_value();
}

QVariantMap PreviewAssembly::metadata() const
{
    QVariantList rows;
    for ( const auto line : physicalLines )
        rows.push_back( QString::number( line + 1 ) );
    return { { "state", state },
             { "reason", reason },
             { "protocol", protocol },
             { "flow", flow },
             { "physicalLinesOneBased", rows },
             { "expectedBytes", expectedBytes },
             { "receivedBytes", receivedBytes },
             { "excludedPrefixRows", excludedPrefixRows },
             { "checksumVerified", false },
             { "origin", "decoded_log_text_utf8" },
             { "deliveryVerified", false } };
}

PreviewAssembly assemblePreviewMessage( const QStringList& lines, int targetIndex,
                                        quint64 firstPhysicalLine, const QStringList& httpHosts,
                                        const QVariantList& carriers )
{
    PreviewAssembly unavailable;
    if ( lines.size() > MaxRows ) {
        unavailable.state = "limited";
        unavailable.reason = "context_limit";
        return unavailable;
    }
    if ( targetIndex < 0 || targetIndex >= lines.size() )
        return unavailable;
    int bytes = 0;
    for ( const auto& line : lines ) {
        if ( line.size() > MaxContextBytes || line.toUtf8().size() > MaxContextBytes - bytes ) {
            unavailable.state = "limited";
            unavailable.reason = "context_limit";
            return unavailable;
        }
        bytes += static_cast<int>( line.toUtf8().size() );
    }
    static const QRegularExpression envelope(
        R"(^[0-9]{2}/[0-9]{2}/[0-9]{4} [0-9]{2}:[0-9]{2}:[0-9]{2}\.[0-9]{3} \[(RX|TX)\] - (.*)$)" );
    static const QRegularExpression diagnostic(
        R"(^#([0-9]+)\s+[0-9]+\s+(?:TRACE|DEBUG|DETAILS|INFO|WARNING|WARN|ERROR|CRITICAL):(.*)$)" );
    static const QRegularExpression send( R"(^NET Send message command: ([0-9]{1,5})$)" );
    static const QRegularExpression httpRequest( R"(^PUT \S+ HTTP/1\.[01]$)" );
    static const QRegularExpression length( R"(\bLen\(([0-9]{1,7})\))" );
    static const QRegularExpression port( R"(\bPort\(([0-9]{1,5})\))" );
    static const QRegularExpression connect( R"(^NET TCP connect Lport:([0-9]{1,5}) Rport:)" );
    static const QRegularExpression contentLength( R"(^Content-Length:\s*([0-9]{1,8})\s*$)",
                                                   QRegularExpression::CaseInsensitiveOption );
    static const QRegularExpression trailer( R"(^CRC[0-9A-Fa-f]{4}$)" );
    QVector<Frame> frames;
    QMap<QString, int> active;
    QMap<QString, Operation> operations;
    QStringList pending;
    QVector<int> pendingRows;
    QString pendingDirection;
    const auto stop = [ & ]( const QString& flow, const QString& reason ) {
        const auto found = active.find( flow );
        if ( found == active.end() )
            return;
        auto& result = frames[ found.value() ].result;
        result.reason = reason;
        LOG_DEBUG << "Preview assembly stopped flow=" << flow << " reason=" << reason
                  << " received=" << result.receivedBytes << " expected=" << result.expectedBytes;
        active.erase( found );
    };
    for ( int row = 0; row < lines.size(); ++row ) {
        QString text = trimRecordEnd( lines[ row ] );
        const auto wrapper = envelope.match( text );
        const QString direction = wrapper.hasMatch() ? wrapper.captured( 1 ) : "raw";
        if ( wrapper.hasMatch() )
            text = wrapper.captured( 2 );
        const auto info = diagnostic.match( text );
        if ( !info.hasMatch() ) {
            if ( direction != pendingDirection || httpRequest.match( text ).hasMatch() ) {
                pending.clear();
                pendingRows.clear();
            }
            pendingDirection = direction;
            pending << text;
            pendingRows << row;
            continue;
        }
        const auto task = direction + ":" + info.captured( 1 );
        const auto message = info.captured( 2 );
        const auto sending = send.match( message );
        const auto connecting = connect.match( message );
        if ( connecting.hasMatch() )
            stop( task + ":" + connecting.captured( 1 ), "connection_changed" );
        if ( sending.hasMatch() ) {
            while ( !pending.isEmpty() && pending.front().isEmpty() ) {
                pending.removeFirst();
                pendingRows.removeFirst();
            }
            while ( !pending.isEmpty() && pending.back().isEmpty() ) {
                pending.removeLast();
                pendingRows.removeLast();
            }
            operations[ task ]
                = { task + ":" + sending.captured( 1 ),
                    direction == pendingDirection ? pending : QStringList{}, pendingRows };
        }
        else if ( message.startsWith( "NET SendTCPData " ) && operations.contains( task ) ) {
            const auto operation = operations.take( task );
            const auto count = length.match( message );
            const auto dataPort = port.match( message );
            if ( !count.hasMatch()
                 || ( dataPort.hasMatch()
                      && operation.flow != task + ":" + dataPort.captured( 1 ) ) ) {
                stop( operation.flow, "fragment_identity_mismatch" );
                pending.clear();
                pendingRows.clear();
                continue;
            }
            const int declared = count.captured( 1 ).toInt();
            QStringList payload = operation.lines;
            QVector<int> payloadRows = operation.rows;
            QByteArray header;
            bool isHttp = !payload.isEmpty() && httpRequest.match( payload.front() ).hasMatch();
            if ( isHttp ) {
                stop( operation.flow, "new_message" );
                int body = -1;
                qint64 expected = -1;
                bool host = false;
                for ( int i = 1; i < payload.size(); ++i ) {
                    if ( payload[ i ].isEmpty() ) {
                        body = i + 1;
                        break;
                    }
                    const auto field = contentLength.match( payload[ i ] );
                    if ( field.hasMatch() ) {
                        if ( expected >= 0 ) {
                            expected = -1;
                            break;
                        }
                        expected = field.captured( 1 ).toLongLong();
                    }
                    host = host || acceptedHost( payload[ i ], httpHosts );
                }
                if ( host && expected > 0 && body > 0 && body < payload.size()
                     && payload[ body ].startsWith( "EHCI" ) ) {
                    if ( frames.size() >= 64 ) {
                        unavailable.state = "limited";
                        unavailable.reason = "message_count_limit";
                        return unavailable;
                    }
                    Frame frame;
                    frame.result.state = "incomplete";
                    frame.result.protocol = EhciProtocol;
                    frame.result.flow = operation.flow;
                    frame.result.expectedBytes = expected;
                    for ( int i = body; i < payloadRows.size(); ++i )
                        frame.result.physicalLines
                            << firstPhysicalLine + static_cast<quint64>( payloadRows[ i ] );
                    if ( expected > MaxBodyBytes ) {
                        frame.result.state = "limited";
                        frame.result.reason = "message_limit";
                    }
                    frames.push_back( frame );
                    if ( expected <= MaxBodyBytes )
                        active[ operation.flow ] = static_cast<int>( frames.size() ) - 1;
                    header = ( payload.mid( 0, body - 1 ).join( "\r\n" ) + "\r\n\r\n" ).toUtf8();
                    payload = payload.mid( body );
                    payloadRows = payloadRows.mid( body );
                    // Rows are appended only after byte-count validation below.
                    if ( expected <= MaxBodyBytes )
                        frames.back().result.physicalLines.clear();
                }
            }
            if ( active.contains( operation.flow ) && !payload.isEmpty() ) {
                auto& frame = frames[ active.value( operation.flow ) ];
                QMap<QByteArray, int> candidates;
                bool ambiguousRows = false;
                QVector<QByteArray> encoded;
                for ( const auto& part : payload )
                    encoded << part.toUtf8();
                for ( const auto& separator : { QString(), QString( "\n" ), QString( "\r\n" ) } ) {
                    const auto between = separator.toUtf8();
                    qint64 size = header.size();
                    for ( int first = static_cast<int>( encoded.size() ) - 1; first >= 0;
                          --first ) {
                        size += encoded[ first ].size();
                        if ( first + 1 < encoded.size() )
                            size += between.size();
                        if ( size > declared )
                            break;
                        if ( size != declared || ( !header.isEmpty() && first != 0 ) )
                            continue;
                        QByteArray candidate;
                        for ( int part = first; part < encoded.size(); ++part ) {
                            if ( part != first )
                                candidate += between;
                            candidate += encoded[ part ];
                        }
                        if ( candidates.contains( candidate )
                             && candidates.value( candidate ) != first )
                            ambiguousRows = true;
                        candidates[ candidate ] = first;
                    }
                }
                const int first = candidates.size() == 1 && !ambiguousRows
                                      ? candidates.constBegin().value()
                                      : 0;
                for ( const auto physical : payloadRows.mid( first ) )
                    frame.result.physicalLines
                        << firstPhysicalLine + static_cast<quint64>( physical );
                if ( candidates.size() != 1 || ambiguousRows ) {
                    stop( operation.flow, candidates.isEmpty() ? "fragment_length_mismatch"
                                                               : "ambiguous_fragment" );
                }
                else if ( frame.body.size() + candidates.constBegin().key().size()
                          > MaxBodyBytes ) {
                    frame.result.state = "limited";
                    stop( operation.flow, "message_limit" );
                }
                else {
                    frame.result.excludedPrefixRows += first;
                    if ( first > 0 ) {
                        LOG_DEBUG << "Preview assembly excluded prefix flow=" << operation.flow
                                  << " rows=" << first << " declared_bytes=" << declared;
                    }
                    frame.body += candidates.constBegin().key();
                    frame.result.receivedBytes = frame.body.size();
                    frame.result.text = QString::fromUtf8( frame.body );
                    LOG_DEBUG << "Preview assembly fragment flow=" << operation.flow
                              << " rows=" << payloadRows.size() << " received=" << frame.body.size()
                              << " expected=" << frame.result.expectedBytes;
                    if ( frame.result.receivedBytes > frame.result.expectedBytes ) {
                        stop( operation.flow, "message_overrun" );
                    }
                    else if ( frame.result.receivedBytes == frame.result.expectedBytes ) {
                        if ( frame.body.startsWith( "EHCI" )
                             && trailer.match( QString::fromLatin1( frame.body.right( 7 ) ) )
                                    .hasMatch() ) {
                            frame.result.state = "complete";
                            LOG_DEBUG << "Preview assembly complete flow=" << operation.flow
                                      << " bytes=" << frame.body.size();
                            active.remove( operation.flow );
                        }
                        else
                            stop( operation.flow, "invalid_message_trailer" );
                    }
                }
            }
        }
        pending.clear();
        pendingRows.clear();
    }
    const auto streamCarriers = parseCarriers( carriers );
    if ( !streamCarriers.isEmpty() ) {
        QVector<Row> rows;
        rows.reserve( lines.size() );
        for ( const auto& line : lines ) {
            const auto text = trimRecordEnd( line );
            const auto wrapper = envelope.match( text );
            rows.push_back( wrapper.hasMatch() ? Row{ wrapper.captured( 1 ), wrapper.captured( 2 ) }
                                               : Row{ QStringLiteral( "raw" ), text } );
        }
        for ( const auto& carrier : streamCarriers ) {
            if ( !scanCarrier( carrier, rows, firstPhysicalLine, httpHosts, frames ) ) {
                unavailable.state = "limited";
                unavailable.reason = "message_count_limit";
                return unavailable;
            }
        }
    }
    const auto target = firstPhysicalLine + static_cast<quint64>( targetIndex );
    for ( const auto& frame : frames ) {
        if ( frame.result.physicalLines.contains( target ) )
            return frame.result;
    }
    return unavailable;
}
