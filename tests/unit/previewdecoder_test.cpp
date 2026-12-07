// SPDX-License-Identifier: GPL-3.0-or-later
#include "previewdecodersettings.h"
#include "previewmessagetab.h"
#include "previewservice.h"
#include "previewsource.h"
#include "previewtree.h"
#include "tsharkpreviewclient.h"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QProcess>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimer>
#include <catch2/catch.hpp>
#include <memory>

namespace {
// The overdue tests block the event loop past a request's budget, then deliver the warm engine's
// success ahead of the overdue timers. The budget starts with evaluate() and also covers the
// selector, a cold start of this application (`--internal-preview-worker`). A busy machine held
// that start up past a 1 s budget: the request then timed out before it reached the warm engine,
// and the ordering under test was never made (#164).
constexpr int OverdueBudgetMs = 5000;
// Ends at the engine's readable output; only an engine that never answers reaches it.
constexpr int OverdueDeliveryWaitMs = 15000;

// Sleeps until the budget that started with `sinceEvaluate` has passed, then waits for the
// engine's output: true once it is readable.
bool deliverAfterBudget( QProcess& worker, const QElapsedTimer& sinceEvaluate, int budgetMs )
{
    const auto left = budgetMs + 50 - sinceEvaluate.elapsed();
    if ( left > 0 ) {
        QThread::msleep( static_cast<unsigned long>( left ) );
    }
    return worker.waitForReadyRead( OverdueDeliveryWaitMs );
}

struct RestoreDecoder {
    QVariantMap saved = PreviewDecoderSettings::instance().configuration();
    ~RestoreDecoder()
    {
        PreviewDecoderSettings::instance().setConfiguration( saved );
    }
};
struct RestoreEnvironment {
    QByteArray name, saved;
    explicit RestoreEnvironment( const char* key )
        : name( key )
        , saved( qgetenv( key ) )
    {
    }
    ~RestoreEnvironment()
    {
        if ( saved.isNull() )
            qunsetenv( name.constData() );
        else
            qputenv( name.constData(), saved );
    }
};
PreviewEvaluationRequest directRequest( const QString& text, const QString& encoding )
{
    PreviewEvaluationRequest request;
    request.text = text;
    request.decoder = "tshark";
    request.inputEncoding = encoding;
    request.dissector = "data";
    request.timeoutMs = 10000;
    request.executable = QString::fromUtf8( PREVIEW_APP_PATH );
    return request;
}
} // namespace

#ifdef Q_OS_WIN
TEST_CASE( "PATH runtime discovery prefers native Windows Python over batch shims",
           "[previewdecoder][previewpython]" )
{
    QTemporaryDir sandbox;
    REQUIRE( sandbox.isValid() );
    const auto shimDirectory = sandbox.filePath( "shim" );
    const auto nativeDirectory = sandbox.filePath( "native" );
    REQUIRE( QDir().mkpath( shimDirectory ) );
    REQUIRE( QDir().mkpath( nativeDirectory ) );
    const auto shimPath = QDir( shimDirectory ).filePath( "python3.bat" );
    QFile shim( shimPath );
    REQUIRE( shim.open( QIODevice::WriteOnly ) );
    const QByteArray batch = "@echo off\r\nexit /b 73\r\n";
    REQUIRE( shim.write( batch ) == batch.size() );
    shim.close();
    const auto nativePath = QDir( nativeDirectory ).filePath( "python.exe" );
    REQUIRE( QFile::copy( QString::fromUtf8( PREVIEW_DECODER_FIXTURE_PATH ), nativePath ) );
    RestoreEnvironment path( "PATH" );
    qputenv( "PATH", ( shimDirectory + QDir::listSeparator() + nativeDirectory ).toUtf8() );
    REQUIRE( QFileInfo( QStandardPaths::findExecutable( "python3" ) ).canonicalFilePath()
             == QFileInfo( shimPath ).canonicalFilePath() );

    SECTION( "Native executable takes precedence over an earlier batch shim" )
    {
        CHECK( QFileInfo( cilogg::preview::detail::findPythonOnPath() ).canonicalFilePath()
               == QFileInfo( nativePath ).canonicalFilePath() );
    }
    SECTION( "Batch shim remains a fallback when no native executable is on PATH" )
    {
        REQUIRE( QFile::remove( nativePath ) );
        CHECK( QFileInfo( cilogg::preview::detail::findPythonOnPath() ).canonicalFilePath()
               == QFileInfo( shimPath ).canonicalFilePath() );
    }
}
#endif

TEST_CASE( "Decoder settings replace atomically with strict trusted types", "[previewdecoder]" )
{
    RestoreDecoder restore;
    auto& settings = PreviewDecoderSettings::instance();
    REQUIRE( settings.setConfiguration( {} ) );
    CHECK_FALSE( settings.configuration().value( "enabled" ).toBool() );
    const auto original = settings.configuration();
    const auto revision = settings.revision();
    QString error;
    for ( const QVariantMap& invalid :
          { QVariantMap{ { "enabled", "true" } }, QVariantMap{ { "unknown", true } },
            QVariantMap{ { "enabled", true } }, QVariantMap{ { "inputEncoding", "unknown" } },
            QVariantMap{ { "defaultDissector", "data;system()" } },
            QVariantMap{ { "defaultDissector", "data\n" } },
            QVariantMap{
                { "previewRoutes",
                  QVariantMap{ { "Carrier", QVariantMap{ { "dissector", "data\n" } } } } } },
            QVariantMap{ { "lua", QVariantList{ "relative.lua" } } } } ) {
        CHECK_FALSE( settings.setConfiguration( invalid, &error ) );
        CHECK_FALSE( error.isEmpty() );
        CHECK( settings.configuration() == original );
        CHECK( settings.revision() == revision );
    }
    QVariantList tooManyScripts;
    for ( int i = 0; i < 9; ++i )
        tooManyScripts << "irrelevant.lua";
    CHECK_FALSE( settings.setConfiguration( { { "lua", tooManyScripts } }, &error ) );
    CHECK( error == "script_limit" );
    for ( const auto& key : { QString( "previewRoutes" ), QString( "protocolRoutes" ) } ) {
        QVariantMap routes;
        const int count = key == "previewRoutes" ? 129 : 33;
        for ( int i = 0; i < count; ++i )
            routes[ QString::number( i ) ] = QVariantMap{};
        CHECK_FALSE( settings.setConfiguration( { { key, routes } }, &error ) );
        CHECK( error == "route_limit" );
    }
    QVariantMap largeRoutes;
    for ( int i = 0; i < 20; ++i )
        largeRoutes[ QString( 4000, 'x' ) + QString::number( i ) ]
            = QVariantMap{ { "dissector", "data" } };
    CHECK_FALSE( settings.setConfiguration( { { "previewRoutes", largeRoutes } }, &error ) );
    CHECK( error == "configuration_limit" );
    CHECK( settings.configuration() == original );
    REQUIRE( settings.setConfiguration(
        { { "previewRoutes",
            QVariantMap{
                { "Carrier", QVariantMap{ { "dissector", "data" }, { "protocol", "" } } } } } } ) );
    CHECK( settings.revision() != revision );
    CHECK_FALSE( settings.setConfiguration(
        { { "protocolRoutes",
            QVariantMap{
                { "P", QVariantMap{ { "dissector", "data" }, { "tool", "untrusted" } } } } } } ) );
}

TEST_CASE( "Configured scripts need approval and file changes invalidate revisions",
           "[previewdecoder]" )
{
    QTemporaryDir directory;
    RestoreDecoder restore;
    REQUIRE( directory.isValid() );
    const auto script = directory.filePath( "probe.lua" );
    QFile file( script );
    REQUIRE( file.open( QIODevice::WriteOnly ) );
    file.write( "-- public test" );
    file.close();
    auto& settings = PreviewDecoderSettings::instance();
    REQUIRE( settings.setConfiguration( { { "lua", QVariantList{ script } } } ) );
    auto approved = settings.configuration();
    approved[ "enabled" ] = true;
    approved[ "tshark" ] = QCoreApplication::applicationFilePath();
    approved[ "text2pcap" ] = QCoreApplication::applicationFilePath();
    QString approvalError;
    CHECK_FALSE( settings.setConfiguration( approved, &approvalError ) );
    CHECK( approvalError == "external_lua_not_approved" );
    approved[ "allowExternalLua" ] = true;
    REQUIRE( settings.setConfiguration( approved ) );
    const auto revision = settings.revision();
    QSignalSpy changed( &settings, &PreviewDecoderSettings::changed );
    QFile sibling( directory.filePath( "unrelated.log" ) );
    REQUIRE( sibling.open( QIODevice::WriteOnly ) );
    sibling.write( "unrelated directory activity" );
    sibling.close();
    QEventLoop unrelated;
    QTimer::singleShot( 200, &unrelated, &QEventLoop::quit );
    unrelated.exec();
    CHECK( settings.revision() == revision );
    CHECK( changed.count() == 0 );
    REQUIRE( file.open( QIODevice::Append ) );
    file.write( "\n-- change" );
    file.close();
    QEventLoop loop;
    QObject::connect( &settings, &PreviewDecoderSettings::changed, &loop, &QEventLoop::quit );
    QTimer::singleShot( 2000, &loop, &QEventLoop::quit );
    loop.exec();
    CHECK( changed.count() >= 1 );
    CHECK( settings.revision() != revision );
    const auto beforeReplacement = settings.revision();
    QEventLoop replaced;
    QObject::connect( &settings, &PreviewDecoderSettings::changed, &replaced, &QEventLoop::quit );
    REQUIRE( QFile::remove( script ) );
    REQUIRE( file.open( QIODevice::WriteOnly ) );
    file.write( "-- replacement" );
    file.close();
    if ( settings.revision() == beforeReplacement ) {
        QTimer::singleShot( 5000, &replaced, &QEventLoop::quit );
        replaced.exec();
    }
    CHECK( settings.revision() != beforeReplacement );
}

TEST_CASE( "Decoder watch rearming preserves changes before delayed notifications",
           "[previewdecoder][previewwatchrearm]" )
{
    QTemporaryDir directory;
    RestoreDecoder restore;
    REQUIRE( directory.isValid() );
    const auto script = directory.filePath( "probe.lua" );
    QFile file( script );
    REQUIRE( file.open( QIODevice::WriteOnly ) );
    REQUIRE( file.write( "-- initial" ) == 10 );
    file.close();
    auto& settings = PreviewDecoderSettings::instance();
    REQUIRE( settings.setConfiguration( { { "lua", QVariantList{ script } } } ) );
    auto* watcher = settings.findChild<QFileSystemWatcher*>( "previewDecoderFileWatcher" );
    auto* debounce = settings.findChild<QTimer*>( "previewDecoderWatchDebounce" );
    REQUIRE( watcher );
    REQUIRE( debounce );
    QSignalSpy changed( &settings, &PreviewDecoderSettings::changed );
    REQUIRE( QMetaObject::invokeMethod( watcher, "fileChanged", Qt::DirectConnection,
                                       Q_ARG( QString, script ) ) );
    REQUIRE( debounce->isActive() );
    const auto beforeRearm = settings.revision();
    const auto changesBeforeRearm = changed.count();

    SECTION( "Replacement before rearming invalidates once" )
    {
        REQUIRE( QFile::remove( script ) );
        REQUIRE( file.open( QIODevice::WriteOnly ) );
        REQUIRE( file.write( "-- replacement" ) == 14 );
        file.close();
        debounce->stop();
        REQUIRE( QMetaObject::invokeMethod( debounce, "timeout", Qt::DirectConnection ) );
        CHECK( settings.revision() != beforeRearm );
        CHECK( changed.count() == changesBeforeRearm + 1 );
    }
    SECTION( "Unrelated sibling activity during rearming preserves the revision" )
    {
        QFile sibling( directory.filePath( "unrelated.log" ) );
        REQUIRE( sibling.open( QIODevice::WriteOnly ) );
        REQUIRE( sibling.write( "unrelated" ) == 9 );
        sibling.close();
        debounce->stop();
        REQUIRE( QMetaObject::invokeMethod( debounce, "timeout", Qt::DirectConnection ) );
        CHECK( settings.revision() == beforeRearm );
        CHECK( changed.count() == changesBeforeRearm );
    }
    const auto afterRearm = settings.revision();
    const auto changesAfterRearm = changed.count();
    REQUIRE( QMetaObject::invokeMethod( watcher, "directoryChanged", Qt::DirectConnection,
                                       Q_ARG( QString, directory.path() ) ) );
    CHECK( settings.revision() == afterRearm );
    CHECK( changed.count() == changesAfterRearm );
}

TEST_CASE( "Shared preview carrier retains capture and initial byte offset", "[previewdecoder]" )
{
    PreviewDefinition definition;
    definition.name = "Carrier";
    definition.compiled = QRegularExpression( "^prefix:(?<bytes>[0-9a-f ]+)$" );
    definition.bufferCapture = { true, false, 0, "bytes" };
    definition.type = PreviewBufferType::HexString;
    definition.offset = { true, true, 1, {} };
    const auto carrier = preparePreviewBuffer( "prefix:aa 01 02", definition );
    REQUIRE( carrier.ok );
    CHECK( carrier.bytes.mid( carrier.initialOffset ) == QByteArray::fromHex( "0102" ) );
    CHECK_FALSE( preparePreviewBuffer( "unmatched", definition ).ok );
    definition.offset.literalValue = 100;
    CHECK_FALSE( preparePreviewBuffer( "prefix:aa 01 02", definition ).ok );
    CHECK_FALSE( preparePreviewInput( "QUJD$", "base64" ).ok );
    CHECK_FALSE( preparePreviewInput( "QQ", "base64" ).ok );
    CHECK_FALSE( preparePreviewInput( "QR==", "base64" ).ok );
    CHECK( preparePreviewInput( "QUJD", "base64" ).bytes == "ABC" );
    definition.offset.literalValue = 1;
    CHECK( preparePreviewBuffer( "prefix:aa 01 02", definition, "utf8" ).bytes == "aa 01 02" );
}

TEST_CASE( "Disabled explicit native decoder is visible and JSON override stays legacy",
           "[previewdecoder]" )
{
    RestoreDecoder restore;
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration( {} ) );
    auto request = directRequest( "0102", "hex" );
    CHECK( PreviewService::evaluateAndWait( request ).value( "reason" ) == "decoder_disabled" );
    request.decoder = "json";
    request.definitions = R"({"version":1,"previews":[]})";
    CHECK( PreviewService::evaluateAndWait( request ).value( "backend" ) == "json_preview" );
    CHECK( PreviewService::evaluateAndWait( request ).value( "reason" )
           == "unsupported_decoder_options" );
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "enabled", true },
          { "tshark", QCoreApplication::applicationFilePath() },
          { "text2pcap", QCoreApplication::applicationFilePath() } } ) );
    request.decoder = "tshark";
    request.dissector.clear();
    request.definitions = R"({"version":1,"previews":[]})";
    CHECK( PreviewService::evaluateAndWait( request ).value( "reason" ) == "no_dissector" );
    // Definitions explicit TShark cannot use leave it the default dissector, as before it looked
    // up routes (#182 review): here none, so no dissector applies (#228).
    request.definitions = QByteArray( 1024 * 1024 + 1, 'x' );
    CHECK( PreviewService::evaluateAndWait( request ).value( "reason" ) == "no_dissector" );
    request.dissector = "data";
    request.executable = "must-not-launch";
    CHECK( PreviewService::evaluateAndWait( request ).value( "reason" ) != "definitions_limit" );
}

TEST_CASE( "Decoder revisions belong only to internal snapshots", "[previewdecoder]" )
{
    RestoreDecoder restore;
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration( {} ) );
    const auto first = PreviewService::definitions();
    auto config = PreviewDecoderSettings::instance().configuration();
    config[ "defaultDissector" ] = "ip";
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration( config ) );
    const auto second = PreviewService::definitions();
    CHECK( first != second );
    CHECK( QJsonDocument::fromJson( second ).object().value( "_decoderRuntimeRevision" ).toString()
           == PreviewDecoderSettings::instance().revision() );
}

TEST_CASE( "Assembly HTTP hosts are validated and select carriers for text previews",
           "[previewdecoder][previewassembly]" )
{
    RestoreDecoder restore;
    auto& settings = PreviewDecoderSettings::instance();
    REQUIRE( settings.setConfiguration( {} ) );
    CHECK( settings.configuration().value( "assemblyHttpHosts" ).toList().isEmpty() );
    QString error;
    CHECK_FALSE( settings.setConfiguration( { { "assemblyHttpHosts", "assembly.example" } }, &error ) );
    CHECK( error == "invalid_type" );
    for ( const auto& host : { QVariant( "two words" ), QVariant( "a,b" ), QVariant( "" ),
                               QVariant( 7 ), QVariant( QString( 256, QLatin1Char( 'x' ) ) ) } ) {
        CHECK_FALSE(
            settings.setConfiguration( { { "assemblyHttpHosts", QVariantList{ host } } }, &error ) );
        CHECK( error == "invalid_assembly_host" );
    }
    QVariantList many;
    for ( int i = 0; i < 17; ++i )
        many << QString( "host%1.example" ).arg( i );
    CHECK_FALSE( settings.setConfiguration( { { "assemblyHttpHosts", many } }, &error ) );
    CHECK( error == "assembly_host_limit" );
    CHECK( settings.configuration().value( "assemblyHttpHosts" ).toList().isEmpty() );

    const QString body = "EHCI001INF00000004TESTCRC0000";
    QStringList rows{ "PUT sample.dat HTTP/1.1", "Host: assembly.example",
                      QString( "Content-Length: %1" ).arg( body.size() ),
                      "Content-Type: application/octet-stream", "" };
    const auto bytes = rows.join( "\r\n" ).toUtf8().size() + 2 + body.toUtf8().size();
    rows << body << "#12 1 INFO:NET Send message command: 5975"
         << QString( "#12 2 DETAILS:NET SendTCPData Len(%1) Port(5975)" ).arg( bytes );
    const auto text = rows.join( '\n' );
    CHECK( preparePreviewText( text ).text == body );
    REQUIRE( settings.setConfiguration(
        { { "assemblyHttpHosts", QVariantList{ "first.example", "Assembly.Example:80" } } } ) );
    CHECK( preparePreviewText( text ).assembly.value( "state" ) == "unavailable" );
    REQUIRE( settings.setConfiguration(
        { { "assemblyHttpHosts", QVariantList{ "first.example", "Assembly.Example" } } } ) );
    const auto prepared = preparePreviewText( text );
    CHECK( prepared.assembly.value( "state" ) == "complete" );
    CHECK( prepared.text == body );
}

namespace {
QVariantMap sampleCarrier( const QString& name = QStringLiteral( "stream" ) )
{
    return { { "name", name },
             { "start", R"(@(?<writer>[0-9]+) (?<request>.*))" },
             { "writeMarker", R"(@(?<writer>[0-9]+) ?)" },
             { "protocol", "SAMPLE" },
             { "bodyPrefix", "MSG" },
             { "trailer", "END[0-9]{4}" } };
}
} // namespace

TEST_CASE( "Assembly carriers are validated", "[previewdecoder][previewassembly]" )
{
    RestoreDecoder restore;
    auto& settings = PreviewDecoderSettings::instance();
    REQUIRE( settings.setConfiguration( {} ) );
    CHECK( settings.configuration().value( "assemblyCarriers" ).toList().isEmpty() );
    QString error;
    REQUIRE( settings.setConfiguration( { { "assemblyCarriers", QVariantList{ sampleCarrier() } } },
                                        &error ) );
    CHECK( settings.configuration().value( "assemblyCarriers" ).toList()
           == QVariantList{ sampleCarrier() } );
    auto minimal = sampleCarrier();
    minimal.remove( "bodyPrefix" );
    minimal.remove( "trailer" );
    CHECK(
        settings.setConfiguration( { { "assemblyCarriers", QVariantList{ minimal } } }, &error ) );

    CHECK_FALSE( settings.setConfiguration( { { "assemblyCarriers", sampleCarrier() } }, &error ) );
    CHECK( error == "invalid_type" );
    QVariantList many;
    for ( int i = 0; i < 9; ++i )
        many << sampleCarrier( QString( "stream%1" ).arg( i ) );
    CHECK_FALSE( settings.setConfiguration( { { "assemblyCarriers", many } }, &error ) );
    CHECK( error == "assembly_carrier_limit" );
    CHECK_FALSE( settings.setConfiguration(
        { { "assemblyCarriers", QVariantList{ sampleCarrier(), sampleCarrier() } } }, &error ) );
    CHECK( error == "invalid_assembly_carrier" );

    const auto with = []( const QString& key, const QVariant& value ) {
        auto carrier = sampleCarrier();
        if ( value.isValid() )
            carrier[ key ] = value;
        else
            carrier.remove( key );
        return carrier;
    };
    const QVector<QVariant> bad{
        QVariant( "not a carrier" ),
        with( "unknown", "x" ),
        with( "name", QVariant() ),
        with( "name", "" ),
        with( "name", QString( 65, QLatin1Char( 'n' ) ) ),
        with( "name", "tab\there" ),
        with( "name", 7 ),
        with( "start", QVariant() ),
        with( "start", "(unclosed" ),
        with( "start", "@(?<writer>[0-9]+) .*" ),
        with( "start", "(?<request>.*)" ),
        with( "start",
              QString( "(?<writer>x)(?<request>y)" ) + QString( 500, QLatin1Char( 'z' ) ) ),
        with( "writeMarker", QVariant() ),
        with( "writeMarker", "@[0-9]+ " ),
        with( "writeMarker", "(?:@(?<writer>[0-9]*))?" ),
        with( "writeMarker", "(?x)(?=@(?<writer>[0-9]+)) # marker" ),
        with( "writeMarker", "(?<writer>" ),
        with( "protocol", QVariant() ),
        with( "protocol", "1bad" ),
        with( "bodyPrefix", QString( 65, QLatin1Char( 'p' ) ) ),
        with( "trailer", "(unclosed" ),
        with( "trailer", QString( 513, QLatin1Char( 't' ) ) ),
    };
    for ( const auto& carrier : bad ) {
        INFO( QJsonDocument::fromVariant( carrier ).toJson().toStdString() );
        CHECK_FALSE( settings.setConfiguration( { { "assemblyCarriers", QVariantList{ carrier } } },
                                                &error ) );
        CHECK( error == "invalid_assembly_carrier" );
    }
    CHECK( settings.configuration().value( "assemblyCarriers" ).toList()
           == QVariantList{ minimal } );
}

TEST_CASE( "A configured stream carrier assembles text previews",
           "[previewdecoder][previewassembly]" )
{
    RestoreDecoder restore;
    auto& settings = PreviewDecoderSettings::instance();
    const QString body = "MSG001 first partsecondEND1234";
    const QStringList rows{ "@3 PUT file.dat HTTP/1.1",
                            "Host: example.host",
                            QString( "Content-Length: %1" ).arg( body.size() ),
                            "",
                            "MSG001 first part",
                            "@9 unrelated diagnostic",
                            "@3 second@9 x",
                            "@3 END1234@5" };
    const auto text = rows.join( '\n' );
    REQUIRE( settings.setConfiguration( {} ) );
    CHECK( preparePreviewText( text ).assembly.value( "state" ) == "unavailable" );
    REQUIRE(
        settings.setConfiguration( { { "assemblyCarriers", QVariantList{ sampleCarrier() } } } ) );
    // Without a line the target is the first body row of an assembled carrier message.
    const auto prepared = preparePreviewText( text );
    CHECK( prepared.assembly.value( "state" ) == "complete" );
    CHECK( prepared.assembly.value( "protocol" ) == "SAMPLE" );
    CHECK( prepared.text == body );

    // Also when the body's first row starts with the writer's marker, with envelopes.
    QStringList marked;
    for ( auto row : rows ) {
        if ( row == "MSG001 first part" )
            row = "@3 MSG001 first part";
        marked << "01/11/2026 09:51:00.175 [RX] - " + row;
    }
    const auto fromMarker = preparePreviewText( marked.join( '\n' ) );
    CHECK( fromMarker.assembly.value( "state" ) == "complete" );
    CHECK( fromMarker.text == body );
}

TEST_CASE( "An incomplete carrier message is not sent to its decoder",
           "[previewdecoder][previewassembly]" )
{
    PreparedPreview prepared;
    prepared.text = "@3 MSG001 first part";
    prepared.assembly = { { "protocol", "SAMPLE" },
                          { "state", "incomplete" },
                          { "reason", "invalid_message_trailer" } };
    PreviewMessageTab tab( prepared, "Auto", 1 );
    CHECK( tab.result().value( "state" ) == "incomplete" );
    CHECK( tab.result().value( "reason" ) == "invalid_message_trailer" );
    CHECK_FALSE( tab.result().value( "available" ).toBool() );
    CHECK( PreviewService::activeRequestCount() == 0 );
    // Nothing is left running for the next test, also when the guard let the request through.
    REQUIRE( QTest::qWaitFor( [] { return PreviewService::activeRequestCount() == 0; }, 10000 ) );
}

TEST_CASE( "Native decoder routes retain named carrier precedence", "[previewdecoder]" )
{
    if ( qEnvironmentVariable( "CILOGG_TSHARK" ).isEmpty()
         || qEnvironmentVariable( "CILOGG_TEXT2PCAP" ).isEmpty() ) {
        WARN( "Actual route test skipped: explicit engine paths absent" );
        return;
    }
    RestoreDecoder restore;
    QVariantMap config{
        { "enabled", true },
        { "tshark", qEnvironmentVariable( "CILOGG_TSHARK" ) },
        { "text2pcap", qEnvironmentVariable( "CILOGG_TEXT2PCAP" ) },
        { "previewRoutes", QVariantMap{ { "Carrier", QVariantMap{ { "dissector", "data" } } } } },
        { "protocolRoutes",
          QVariantMap{
              { "Assembly", QVariantMap{ { "dissector", "data" }, { "inputEncoding", "hex" } } } } }
    };
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration( config ) );
    auto request = directRequest( "prefix:aa 01 02", "" );
    request.decoder = "auto";
    request.dissector.clear();
    request.previewName = "Carrier";
    request.assemblyProtocol = "Assembly";
    request.definitions
        = R"({"version":1,"previews":[{"name":"Carrier","regex":"^prefix:(?<bytes>.*)$","bufferCapture":"bytes","type":"hexString","offset":1,"fields":[]}]})";
    auto result = PreviewService::evaluateAndWait( request );
    INFO( result.value( "reason" ).toString().toStdString() );
    REQUIRE( result.value( "available" ).toBool() );
    CHECK( result.value( "backend" ) == "tshark_lua" );
    CHECK( result.value( "previewName" ) == "Carrier" );
    bool exact = false;
    for ( const auto& field : result.value( "fields" ).toList() )
        if ( field.toMap().value( "attributes" ).toMap().value( "value" ) == "0102" )
            exact = true;
    CHECK( exact );
    request.previewName.clear();
    request.text = "0304";
    result = PreviewService::evaluateAndWait( request );
    REQUIRE( result.value( "available" ).toBool() );
    CHECK( result.value( "previewName" ) == "Assembly" );
    request.decoder = "json";
    request.text = "prefix:aa 01 02";
    CHECK( PreviewService::evaluateAndWait( request ).value( "backend" ) == "json_preview" );
    config[ "enabled" ] = false;
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration( config ) );
    request.decoder = "auto";
    CHECK( PreviewService::evaluateAndWait( request ).value( "backend" ) == "json_preview" );
    request.inputEncoding = "hex";
    CHECK( PreviewService::evaluateAndWait( request ).value( "reason" )
           == "unsupported_decoder_options" );
}

TEST_CASE( "Cancellation after selector exit releases the native channel", "[previewdecoder]" )
{
    if ( qEnvironmentVariable( "CILOGG_TSHARK" ).isEmpty()
         || qEnvironmentVariable( "CILOGG_TEXT2PCAP" ).isEmpty() ) {
        WARN( "Actual cancellation test skipped: explicit engine paths absent" );
        return;
    }
    RestoreDecoder restore;
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "enabled", true },
          { "tshark", qEnvironmentVariable( "CILOGG_TSHARK" ) },
          { "text2pcap", qEnvironmentVariable( "CILOGG_TEXT2PCAP" ) } } ) );
    QObject channel;
    auto request = directRequest( "01020304", "hex" );
    request.sessionOwner = &channel;
    for ( const bool changeConfig : { false, true } ) {
        QEventLoop loop;
        int completions = 0;
        QVariantMap result;
        QPointer<QProcess> token
            = PreviewService::evaluate( &loop, request, [ & ]( QVariantMap value ) {
                  ++completions;
                  result = std::move( value );
                  loop.quit();
              } );
        REQUIRE( token );
        QObject::connect( token, QOverload<int, QProcess::ExitStatus>::of( &QProcess::finished ),
                          &loop, [ token, changeConfig ]( int, QProcess::ExitStatus ) {
                              if ( changeConfig ) {
                                  auto config = PreviewDecoderSettings::instance().configuration();
                                  config[ "inputEncoding" ]
                                      = config.value( "inputEncoding" ) == "hex" ? "utf8" : "hex";
                                  PreviewDecoderSettings::instance().setConfiguration( config );
                              }
                              else
                                  PreviewService::cancel( token );
                          } );
        QTimer::singleShot( 12000, &loop, &QEventLoop::quit );
        loop.exec();
        REQUIRE( completions == 1 );
        CHECK( result.value( "reason" )
               == ( changeConfig ? "configuration_changed" : "cancelled" ) );
        CHECK( PreviewService::evaluateAndWait( request ).value( "available" ).toBool() );
    }
}

TEST_CASE( "Native embedded worker reuses an actual public engine", "[previewdecoder]" )
{
    if ( qEnvironmentVariable( "CILOGG_TSHARK" ).isEmpty()
         || qEnvironmentVariable( "CILOGG_TEXT2PCAP" ).isEmpty() ) {
        WARN( "Actual engine test skipped: set CILOGG_TSHARK and CILOGG_TEXT2PCAP" );
        return;
    }
    QTemporaryDir selectedScripts;
    RestoreDecoder restore;
    REQUIRE( selectedScripts.isValid() );
    const auto publicLua = selectedScripts.filePath( "public_probe.lua" );
    REQUIRE( QFile::copy( QString::fromUtf8( PREVIEW_PUBLIC_LUA_PATH ), publicLua ) );
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "enabled", true },
          { "tshark", qEnvironmentVariable( "CILOGG_TSHARK" ) },
          { "text2pcap", qEnvironmentVariable( "CILOGG_TEXT2PCAP" ) },
          { "defaultDissector", "cilogg_md01_probe" },
          { "allowExternalLua", true },
          { "lua", QVariantList{ publicLua } } } ) );
    QObject channel;
    auto request = directRequest( "01020304", "hex" );
    request.sessionOwner = &channel;
    request.dissector = "cilogg_md01_probe";
    request.text = "0102";
    const auto first = PreviewService::evaluateAndWait( request );
    INFO( first.value( "reason" ).toString().toStdString() );
    REQUIRE( first.value( "available" ).toBool() );
    REQUIRE( first.value( "enginePid" ).toLongLong() > 0 );
    const auto runtimeRevision = PreviewDecoderSettings::instance().revision();
    QFile unrelated( selectedScripts.filePath( "unrelated.log" ) );
    REQUIRE( unrelated.open( QIODevice::WriteOnly ) );
    unrelated.write( "selected-script sibling activity" );
    unrelated.close();
    QEventLoop unrelatedLoop;
    QTimer::singleShot( 200, &unrelatedLoop, &QEventLoop::quit );
    unrelatedLoop.exec();
    CHECK( PreviewDecoderSettings::instance().revision() == runtimeRevision );
    request.definitions = QByteArray( 1024 * 1024 + 1, 'x' );
    request.text = "AwQ=";
    request.inputEncoding = "base64";
    const auto second = PreviewService::evaluateAndWait( request );
    REQUIRE( second.value( "available" ).toBool() );
    CHECK( second.value( "enginePid" ) == first.value( "enginePid" ) );
    CHECK( second.value( "offsetSpace" ) == "engine_data_source_unresolved" );
    CHECK( second.value( "messageCompleteness" ) == "not_reported" );
    CHECK( PreviewService::tooltipHtml( second ).contains( "TShark" ) );
    const auto items = []( const QVariantMap& result ) {
        QStringList values;
        for ( const auto& field : result.value( "fields" ).toList() ) {
            const auto entry = field.toMap();
            if ( entry.value( "attributes" ).toMap().value( "name" ) == "cilogg_md01_probe.item" )
                values << entry.value( "columns" ).toList().at( 1 ).toString();
        }
        return values;
    };
    CHECK( items( first ) == QStringList{ "1", "2" } );
    CHECK( items( second ) == QStringList{ "3", "4" } );
    request.text = "!not base64!";
    CHECK( PreviewService::evaluateAndWait( request ).value( "reason" ) == "invalid_base64" );
    request.inputEncoding = "hex";
    request.text = "0g";
    CHECK( PreviewService::evaluateAndWait( request ).value( "reason" ) == "invalid_hex" );
}

TEST_CASE( "Native owner and token destruction and deadline recover cleanly", "[previewdecoder]" )
{
    if ( qEnvironmentVariable( "CILOGG_TSHARK" ).isEmpty()
         || qEnvironmentVariable( "CILOGG_TEXT2PCAP" ).isEmpty() ) {
        WARN( "Actual lifecycle test skipped: explicit engine paths absent" );
        return;
    }
    RestoreDecoder restore;
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "enabled", true },
          { "tshark", qEnvironmentVariable( "CILOGG_TSHARK" ) },
          { "text2pcap", qEnvironmentVariable( "CILOGG_TEXT2PCAP" ) } } ) );
    for ( const bool destroyToken : { false, true } ) {
        QEventLoop loop;
        auto channel = std::make_unique<QObject>();
        auto request = directRequest( "0102", "hex" );
        request.sessionOwner = channel.get();
        int completions = 0;
        QVariantMap result;
        QPointer<QProcess> token
            = PreviewService::evaluate( &loop, request, [ & ]( QVariantMap value ) {
                  ++completions;
                  result = std::move( value );
                  loop.quit();
              } );
        REQUIRE( token );
        QObject::connect( token, QOverload<int, QProcess::ExitStatus>::of( &QProcess::finished ),
                          &loop, [ &channel, token, destroyToken ]( int, QProcess::ExitStatus ) {
                              if ( destroyToken )
                                  token->deleteLater();
                              else
                                  channel.reset();
                          } );
        QTimer::singleShot( 12000, &loop, &QEventLoop::quit );
        loop.exec();
        CHECK( completions == 1 );
        CHECK( result.value( "reason" ) == "cancelled" );
        request.sessionOwner = nullptr;
        REQUIRE( PreviewService::evaluateAndWait( request ).value( "available" ).toBool() );
    }
    QObject coldChannel;
    auto request = directRequest( "0102", "hex" );
    request.sessionOwner = &coldChannel;
    request.timeoutMs = 100;
    const auto timed = PreviewService::evaluateAndWait( request );
    // The selector's deadline, or the cold engine's: it goes on starting (#268), and the next
    // request on the channel finds it.
    CHECK( ( timed.value( "reason" ) == "timeout" || timed.value( "reason" ) == "execution_timeout"
             || timed.value( "reason" ) == "engine_starting" ) );
    request.timeoutMs = 10000;
    REQUIRE( PreviewService::evaluateAndWait( request ).value( "available" ).toBool() );
}

TEST_CASE( "Automatic TShark prioritizes mapped carriers and configured defaults before JSON",
           "[previewdecoder]" )
{
    if ( qEnvironmentVariable( "CILOGG_TSHARK" ).isEmpty()
         || qEnvironmentVariable( "CILOGG_TEXT2PCAP" ).isEmpty() ) {
        WARN( "Actual automatic priority test skipped: explicit engine paths absent" );
        return;
    }
    RestoreDecoder restore;
    QVariantMap config{ { "enabled", true },
                        { "tshark", qEnvironmentVariable( "CILOGG_TSHARK" ) },
                        { "text2pcap", qEnvironmentVariable( "CILOGG_TEXT2PCAP" ) },
                        { "previewRoutes",
                          QVariantMap{ { "Mapped", QVariantMap{ { "dissector", "data" } } } } } };
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration( config ) );
    auto request = directRequest( "prefix:aa 01 02", "" );
    request.decoder = "auto";
    request.dissector.clear();
    request.definitions = R"({"version":1,"previews":[
        {"name":"Earlier JSON","regex":"^(?<value>.*)$","fields":[{"name":"Message","source":"capture","capture":"value","type":"string","format":"string"}]},
        {"name":"Mapped","regex":"^prefix:(?<bytes>.*)$","bufferCapture":"bytes","type":"hexString","offset":1,"fields":[]}]})";
    auto result = PreviewService::evaluateAndWait( request );
    INFO( result.value( "reason" ).toString().toStdString() );
    REQUIRE( result.value( "available" ).toBool() );
    CHECK( result.value( "backend" ) == "tshark_lua" );
    CHECK( result.value( "previewName" ) == "Mapped" );
    // A route-only configuration leaves unrelated legacy previews useful.
    request.text = "ordinary text";
    result = PreviewService::evaluateAndWait( request );
    CHECK( result.value( "backend" ) == "json_preview" );
    CHECK( result.value( "fallbackReason" ) == "no_applicable_decoder" );
    CHECK( result.value( "decoderAttempts" ).toList() == QVariantList{ "json_preview" } );
    config[ "defaultDissector" ] = "data";
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration( config ) );
    result = PreviewService::evaluateAndWait( request );
    REQUIRE( result.value( "available" ).toBool() );
    CHECK( result.value( "backend" ) == "tshark_lua" );
    CHECK( result.value( "previewName" ) == "Earlier JSON" );
    request.definitions = R"({"version":1,"previews":[]})";
    result = PreviewService::evaluateAndWait( request );
    REQUIRE( result.value( "available" ).toBool() );
    CHECK( result.value( "backend" ) == "tshark_lua" );
    request.previewName = "missing carrier";
    CHECK( PreviewService::evaluateAndWait( request ).value( "reason" ) == "no_match" );
}

TEST_CASE( "Native framed client rejects malformed output and recovers within bounded resources",
           "[previewdecoder]" )
{
    RestoreEnvironment python( "CILOGG_SCRIPT_PYTHON" ), mode( "CILOGG_PREVIEW_FIXTURE_MODE" ),
        pid( "CILOGG_PREVIEW_FIXTURE_PID" ), start( "CILOGG_PREVIEW_START_TIMEOUT_MS" );
    qputenv( "CILOGG_SCRIPT_PYTHON", QByteArray( PREVIEW_DECODER_FIXTURE_PATH ) );
    qputenv( "CILOGG_PREVIEW_FIXTURE_PID",
             QByteArray::number( QCoreApplication::applicationPid() ) );
    // A stalled worker at its first request is retired at the deadline here: without a start
    // budget (#268), as before it.
    qputenv( "CILOGG_PREVIEW_START_TIMEOUT_MS", "0" );
    auto& client = TsharkPreviewClient::instance();
    const QVariantMap profile{ { "tshark", QCoreApplication::applicationFilePath() },
                               { "text2pcap", QCoreApplication::applicationFilePath() },
                               { "lua", QVariantList{} },
                               { "dissector", "data" },
                               { "protocol", "" } };
    const QMap<QString, QString> cases{
        { "metadata", "worker_protocol_error" }, { "flags", "worker_protocol_error" },
        { "hash", "worker_protocol_error" },     { "hash_newline", "worker_protocol_error" },
        { "crash", "worker_failure" },           { "id", "worker_protocol_error" },
        { "version", "worker_protocol_error" },  { "attributes", "worker_protocol_error" },
        { "depth", "worker_protocol_error" },    { "count", "worker_protocol_error" },
        { "surplus", "worker_protocol_error" },  { "large", "result_limit" },
        { "stderr", "diagnostic_limit" },        { "stall", "timeout" },
        { "bad_limit", "worker_protocol_error" }, { "unnamed_limit", "worker_protocol_error" },
        { "limit_reason", "worker_protocol_error" }, { "limit_needed", "worker_protocol_error" },
        { "limit_rows", "worker_protocol_error" },
        // A PDML limit that contradicts its result (#198).
        { "pdml_read", "worker_protocol_error" }, { "pdml_maximum", "worker_protocol_error" },
        { "pdml_reason", "worker_protocol_error" }, { "pdml_tree", "worker_protocol_error" },
        { "pdml_bytes_rows", "worker_protocol_error" },
        { "pdml_tree_rows", "worker_protocol_error" },
        { "limit_low", "worker_protocol_error" }, { "limit_row_max", "worker_protocol_error" },
        { "limit_failed", "worker_protocol_error" }, { "limit_extra", "worker_protocol_error" },
        { "limit_missing", "worker_protocol_error" }
    };
    int counter = 0;
    const auto run = [ & ]( QObject* channel, int timeoutMs = 5000 ) {
        QEventLoop loop;
        struct Reply {
            QVariantMap value;
            bool received = false;
        };
        const auto reply = std::make_shared<Reply>();
        const QPointer<QEventLoop> waiter( &loop );
        const auto fixtureRequestId = QString( "fixture-%1" ).arg( ++counter );
        client.evaluate( channel, profile, QByteArray::fromHex( "0102" ), timeoutMs,
                         fixtureRequestId, [ reply, waiter ]( QVariantMap value ) {
                             reply->value = std::move( value );
                             reply->received = true;
                             if ( waiter )
                                 waiter->quit();
                         } );
        QTimer::singleShot( timeoutMs + 2000, &loop, &QEventLoop::quit );
        if ( !reply->received )
            loop.exec();
        if ( !reply->received ) {
            client.cancel( fixtureRequestId );
            return QVariantMap{ { QStringLiteral( "reason" ),
                                  QStringLiteral( "test_completion_guard_timeout" ) } };
        }
        return reply->value;
    };
    for ( auto item = cases.begin(); item != cases.end(); ++item ) {
        INFO( item.key().toStdString() );
        client.reset();
        qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", item.key().toLatin1() );
        QObject channel;
        // These cases test protocol validation; the stall case retains its short deadline.
        const auto rejected = run( &channel, item.key() == "stall" ? 200 : 5000 );
        INFO(
            QJsonDocument::fromVariant( rejected ).toJson( QJsonDocument::Compact ).toStdString() );
        CHECK( rejected.value( "reason" ) == item.value() );
        qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "valid" );
        const auto recovered = run( &channel );
        REQUIRE( recovered.value( "available" ).toBool() );
        CHECK( recovered.value( "enginePid" ).toLongLong() == QCoreApplication::applicationPid() );
        const auto columns
            = recovered.value( "fields" ).toList().front().toMap().value( "columns" ).toList();
        CHECK( columns.at( 1 ).toString().isEmpty() );
        CHECK( columns.at( 3 ).toString() == "9007199254740993" );
    }
    client.reset();
    qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "stall" );
    QObject firstOwner, secondOwner, thirdOwner;
    QStringList reasons;
    const auto completed
        = [ & ]( QVariantMap result ) { reasons << result.value( "reason" ).toString(); };
    client.evaluate( &firstOwner, profile, "a", 1000, "busy-first", completed );
    client.evaluate( &firstOwner, profile, "a", 1000, "busy-same-owner", completed );
    client.evaluate( &secondOwner, profile, "a", 1000, "busy-second", completed );
    client.evaluate( &thirdOwner, profile, "a", 1000, "busy-third", completed );
    CHECK( reasons.count( "preview_busy" ) == 2 );
    client.cancel( "busy-first" );
    CHECK( reasons.count( "cancelled" ) == 1 );
    CHECK( reasons.size() == 3 ); // Cancelling one channel leaves the other request active.
    client.cancel( "busy-second" );
    CHECK( reasons.count( "cancelled" ) == 2 );
    // Cancel before started delivery: a late-starting process must still be reaped.
    qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "stall" );
    QObject channel;
    QVariantMap cancelled;
    client.evaluate( &channel, profile, "a", 1000, "startup-cancel",
                     [ & ]( QVariantMap result ) { cancelled = std::move( result ); } );
    client.cancel( "startup-cancel" );
    CHECK( cancelled.value( "reason" ) == "cancelled" );
    QEventLoop cleanup;
    QTimer poll;
    QObject::connect( &poll, &QTimer::timeout, &cleanup, [ & ] {
        if ( client.findChildren<QProcess*>().isEmpty() )
            cleanup.quit();
    } );
    poll.start( 10 );
    QTimer::singleShot( 3000, &cleanup, &QEventLoop::quit );
    cleanup.exec();
    CHECK( client.findChildren<QProcess*>().isEmpty() );
    client.reset();
}

TEST_CASE( "TShark results fit 2048 rows, take the request's result limit and name a cut-off",
           "[previewdecoder]" )
{
    RestoreDecoder restore;
    RestoreEnvironment python( "CILOGG_SCRIPT_PYTHON" ), mode( "CILOGG_PREVIEW_FIXTURE_MODE" ),
        pid( "CILOGG_PREVIEW_FIXTURE_PID" );
    qputenv( "CILOGG_SCRIPT_PYTHON", QByteArray( PREVIEW_DECODER_FIXTURE_PATH ) );
    qputenv( "CILOGG_PREVIEW_FIXTURE_PID",
             QByteArray::number( QCoreApplication::applicationPid() ) );
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "enabled", true },
          { "tshark", QCoreApplication::applicationFilePath() },
          { "text2pcap", QCoreApplication::applicationFilePath() } } ) );
    QObject channel;
    auto request = directRequest( "0102", "hex" );
    request.sessionOwner = &channel;
    const auto run = [ & ]( const QByteArray& fixtureMode ) {
        TsharkPreviewClient::instance().reset();
        qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", fixtureMode );
        return PreviewService::evaluateAndWait( request );
    };
    // Issue #183: a large tree is no longer cut at 512 rows; 2048 is the row limit.
    auto result = run( "rows" );
    INFO( result.value( "reason" ).toString().toStdString() );
    REQUIRE( result.value( "available" ).toBool() );
    CHECK( result.value( "fields" ).toList().size() == 2048 );
    // The worker gets the request's result limit: 1 MiB unless the request chooses.
    CHECK( run( "result_limit" ).value( "fields" ).toList().value( 0 ).toMap().value( "columns" )
               .toList()
               .value( 1 )
           == "1048576" );
    request.resultLimitKiB = 4096;
    CHECK( run( "result_limit" ).value( "fields" ).toList().value( 0 ).toMap().value( "columns" )
               .toList()
               .value( 1 )
           == "4194304" );
    for ( const int invalid : { 127, 4097 } ) {
        request.resultLimitKiB = invalid;
        CHECK( run( "result_limit" ).value( "reason" ) == "invalid_result_limit" );
    }
    request.resultLimitKiB = 1024;
    // A result cut off at its limit says which limit and by how much.
    result = run( "limited_bytes" );
    REQUIRE( result.value( "available" ).toBool() );
    CHECK( result.value( "limited" ).toBool() );
    CHECK( result.value( "limit" ).toMap().value( "totalRows" ) == 769 );
    CHECK( PreviewService::limitText( result )
           == "1 of 769 rows: result limit 128 KiB, the whole result needs 262 KiB." );
    CHECK( PreviewService::tooltipHtml( result ).contains( "the whole result needs 262 KiB" ) );
    // A tree cut at the row limit, through the host's check (review).
    result = run( "limited_rows" );
    REQUIRE( result.value( "available" ).toBool() );
    CHECK( result.value( "fields" ).toList().size() == 2048 );
    CHECK( PreviewService::limitText( result ) == "2048 of 2400 rows: the row limit is 2048." );
    // Issue #198: a tree past the worker's PDML limits shows its first rows and names the limit.
    result = run( "pdml_items" );
    REQUIRE( result.value( "available" ).toBool() );
    CHECK( result.value( "reason" ) == "pdml_item_limit" );
    CHECK( result.value( "fields" ).toList().size() == 2048 );
    CHECK( PreviewService::limitText( result )
           == "2048 of at least 7900 rows: the worker reads 8192 items of TShark's output." );
    result = run( "pdml_bytes" );
    REQUIRE( result.value( "available" ).toBool() );
    CHECK( PreviewService::limitText( result )
           == "2048 of at least 7900 rows: the worker reads 4 MiB of TShark's output." );
    // Cut again at the result limit, it keeps the PDML limit.
    result = run( "pdml_then_bytes" );
    REQUIRE( result.value( "available" ).toBool() );
    CHECK( PreviewService::limitText( result )
           == "1 of at least 7900 rows: result limit 128 KiB, the first 2048 rows need 2637 KiB; "
              "the worker reads 8192 items of TShark's output." );
    // A PDML read with no row fails at its limit, and the other limit failures say theirs.
    result = run( "pdml_items_failed" );
    CHECK( result.value( "reason" ) == "pdml_item_limit" );
    CHECK( PreviewService::limitText( result )
           == "No row to show in the 8192 items of TShark's output the worker reads." );
    const auto failed = []( const char* reason ) {
        return PreviewService::limitText( { { "backend", "tshark_lua" },
                                            { "state", "failed" },
                                            { "reason", reason },
                                            { "limited", true } } );
    };
    CHECK( failed( "pdml_byte_limit" )
           == "No row to show in the 4 MiB of TShark's output the worker reads." );
    CHECK( failed( "depth_limit" ) == "TShark's tree is deeper than the worker's limit of 32 levels." );
    CHECK( failed( "diagnostic_limit" )
           == "A Wireshark tool's diagnostics passed the worker's limit of 64 KiB." );
    CHECK( failed( "output_limit" )
           == "A Wireshark tool's output passed the worker's limit of 4 MiB." );
    CHECK( failed( "lua_failure" ).isEmpty() );
    CHECK( PreviewService::limitText( { { "limited", true },
                                        { "limit", QVariantMap{ { "name", "rows" },
                                                                 { "maximum", 2048 },
                                                                 { "shownRows", 2048 },
                                                                 { "totalRows", 2400 } } } } )
           == "2048 of 2400 rows: the row limit is 2048." );
    CHECK( PreviewService::limitText( {} ).isEmpty() );
    // Only a result still cut off names its limit (review).
    CHECK( PreviewService::limitText( { { "limit", QVariantMap{ { "name", "rows" },
                                                                 { "maximum", 2048 },
                                                                 { "shownRows", 2048 },
                                                                 { "totalRows", 2400 } } } } )
               .isEmpty() );
    // A tree past the row limit and then the byte limit: the bytes are the first rows' (review).
    CHECK( PreviewService::limitText( { { "limited", true },
                                        { "limit", QVariantMap{ { "name", "bytes" },
                                                                 { "maximum", 131072 },
                                                                 { "shownRows", 300 },
                                                                 { "totalRows", 5000 },
                                                                 { "neededBytes", 921600 } } } } )
           == "300 of 5000 rows: result limit 128 KiB, the first 2048 rows need 900 KiB." );
    TsharkPreviewClient::instance().reset();
}

TEST_CASE( "Direct decoder display names never select colliding carrier routes",
           "[previewdecoder]" )
{
    if ( qEnvironmentVariable( "CILOGG_TSHARK" ).isEmpty()
         || qEnvironmentVariable( "CILOGG_TEXT2PCAP" ).isEmpty() ) {
        WARN( "Actual direct route identity test skipped: explicit engine paths absent" );
        return;
    }
    RestoreDecoder restore;
    QVariantMap config{ { "enabled", true },
                        { "tshark", qEnvironmentVariable( "CILOGG_TSHARK" ) },
                        { "text2pcap", qEnvironmentVariable( "CILOGG_TEXT2PCAP" ) },
                        { "defaultDissector", "data" } };
    QObject channel;
    for ( const auto& protocol : { QString{}, QString( "ip" ) } ) {
        config[ "previewRoutes" ]
            = QVariantMap{ { "EHCI",
                             QVariantMap{ { "dissector", "ip" }, { "protocol", protocol } } } };
        REQUIRE( PreviewDecoderSettings::instance().setConfiguration( config ) );
        for ( const auto& decoder : { QString( "tshark" ), QString( "auto" ) } ) {
            for ( const auto& override : { QString{}, QString( "data" ) } ) {
                INFO( "decoder=" << decoder.toStdString() << " protocol=" << protocol.toStdString()
                                 << " override=" << override.toStdString() );
                auto request = directRequest( "01020304", "hex" );
                request.decoder = decoder;
                request.dissector = override;
                request.assemblyProtocol = "EHCI";
                request.sessionOwner = &channel;
                request.definitions = R"({"version":1,"previews":[]})";
                const auto result = PreviewService::evaluateAndWait( request );
                INFO( result.value( "reason" ).toString().toStdString() );
                REQUIRE( result.value( "available" ).toBool() );
                CHECK( result.value( "backend" ) == "tshark_lua" );
                CHECK( result.value( "previewName" ) == "EHCI" );
                bool exactData = false;
                for ( const auto& field : result.value( "fields" ).toList() ) {
                    const auto attributes = field.toMap().value( "attributes" ).toMap();
                    CHECK( attributes.value( "name" ) != "ip" );
                    if ( attributes.value( "name" ) == "data.data" )
                        exactData = attributes.value( "value" ) == "01020304";
                }
                CHECK( exactData );
            }
        }
    }
}

TEST_CASE( "Dissector overrides reject terminal newlines before worker startup",
           "[previewdecoder]" )
{
    RestoreDecoder restore;
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "enabled", true },
          { "tshark", QCoreApplication::applicationFilePath() },
          { "text2pcap", QCoreApplication::applicationFilePath() } } ) );
    auto request = directRequest( "0102", "hex" );
    request.dissector = "data\n";
    request.executable = "must-not-launch-newline-dissector";
    CHECK( PreviewService::evaluateAndWait( request ).value( "reason" ) == "invalid_dissector" );
}

// The detail of a no_dissector failure (#228): explicit TShark names TShark routes only.
const QString NoDissectorDetail
    = "No dissector applies: the line was not assembled into a message with a TShark protocol "
      "route, no TShark preview route matches it (Python routes do not apply to TShark), and no "
      "default dissector is set.";

TEST_CASE( "Explicit TShark with no dissector to apply says what would apply (#228)",
           "[previewdecoder]" )
{
    RestoreDecoder restore;
    // A preview route exists, but its preview does not match the line; no default dissector.
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "enabled", true },
          { "tshark", QCoreApplication::applicationFilePath() },
          { "text2pcap", QCoreApplication::applicationFilePath() },
          { "previewRoutes",
            QVariantMap{ { "Mapped carrier", QVariantMap{ { "dissector", "data" } } } } } } ) );
    auto request = directRequest( "0102", "hex" );
    request.dissector.clear(); // "Dissector from route / settings"
    request.definitions = R"({"version":1,"previews":[{"name":"Mapped carrier",)"
                          R"("regex":"^carrier:(?<payload>.*)$","bufferCapture":"payload",)"
                          R"("type":"string","fields":[]}]})";
    auto result = PreviewService::evaluateAndWait( request );
    INFO( QJsonDocument::fromVariant( result ).toJson( QJsonDocument::Compact ).toStdString() );
    CHECK( result.value( "state" ) == "failed" );
    CHECK( result.value( "backend" ) == "tshark_lua" );
    CHECK( result.value( "reason" ) == "no_dissector" );
    CHECK( result.value( "detail" ) == NoDissectorDetail );
    // The hover, and the MCP/CLI result's tooltipHtml, show the reason and the whole detail.
    const auto tooltip = PreviewService::tooltipHtml( result );
    CHECK( tooltip.contains( "no_dissector" ) );
    CHECK( tooltip.contains( NoDissectorDetail.toHtmlEscaped() ) );
    // A line no definition is given for is not assembled and matches no route either.
    request.definitions = R"({"version":1,"previews":[]})";
    result = PreviewService::evaluateAndWait( request );
    CHECK( result.value( "reason" ) == "no_dissector" );
    // A malformed dissector named by the request is still invalid_dissector.
    for ( const auto* named : { "1bad", "bad name", "data\n" } ) {
        request.dissector = QString::fromLatin1( named );
        result = PreviewService::evaluateAndWait( request );
        CHECK( result.value( "reason" ) == "invalid_dissector" );
        CHECK_FALSE( result.contains( "detail" ) );
    }
    // So is a malformed default dissector, and a route never names an empty or malformed one.
    auto config = PreviewDecoderSettings::instance().configuration();
    QString error;
    config[ "defaultDissector" ] = "bad name";
    CHECK_FALSE( PreviewDecoderSettings::instance().check( config, &error ) );
    CHECK( error == "invalid_dissector" );
    config = PreviewDecoderSettings::instance().configuration();
    for ( const auto* named : { "", "bad name" } ) {
        config[ "previewRoutes" ]
            = QVariantMap{ { "Mapped carrier", QVariantMap{ { "dissector", named } } } };
        CHECK_FALSE( PreviewDecoderSettings::instance().check( config, &error ) );
        CHECK( error == "invalid_route" );
    }
}

TEST_CASE( "Explicit TShark names no dissector when only Python routes match (#228)",
           "[previewdecoder]" )
{
    RestoreDecoder restore;
    struct RestorePacks {
        PreviewDecoderPacks saved = PreviewDecoderSettings::instance().packs();
        ~RestorePacks()
        {
            PreviewDecoderSettings::instance().setPacks( saved );
        }
    } restorePacks;
    // A loaded Python decoder routes both the matching preview and the assembled protocol; TShark
    // has no route and no default dissector.
    const QVariantMap python{ { "python", "org.example.alpha/summary" } };
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "enabled", true },
          { "tshark", QCoreApplication::applicationFilePath() },
          { "text2pcap", QCoreApplication::applicationFilePath() },
          { "previewRoutes", QVariantMap{ { "Python carrier", python } } },
          { "protocolRoutes", QVariantMap{ { "SYNTH", python } } } } ) );
    PreviewDecoderPacks packs;
    packs.python = { QVariantMap{
        { "id", "org.example.alpha" },
        { "root", QDir::tempPath() },
        { "decoders", QVariantList{ QVariantMap{ { "id", "summary" },
                                                 { "module", "python/summary.py" } } } } } };
    PreviewDecoderSettings::instance().setPacks( packs );
    auto request = directRequest( "0102", "hex" );
    request.dissector.clear(); // "Dissector from route / settings"
    request.definitions = R"({"version":1,"previews":[{"name":"Python carrier",)"
                          R"("regex":"^(?<payload>.*)$","bufferCapture":"payload",)"
                          R"("type":"hexString","fields":[]}]})";
    // The matching preview has a Python route only.
    auto result = PreviewService::evaluateAndWait( request );
    INFO( QJsonDocument::fromVariant( result ).toJson( QJsonDocument::Compact ).toStdString() );
    CHECK( result.value( "backend" ) == "tshark_lua" );
    CHECK( result.value( "reason" ) == "no_dissector" );
    CHECK( result.value( "detail" ) == NoDissectorDetail );
    // So has the assembled message's protocol.
    request.assemblyProtocol = "SYNTH";
    result = PreviewService::evaluateAndWait( request );
    INFO( QJsonDocument::fromVariant( result ).toJson( QJsonDocument::Compact ).toStdString() );
    CHECK( result.value( "backend" ) == "tshark_lua" );
    CHECK( result.value( "reason" ) == "no_dissector" );
    CHECK( result.value( "detail" ) == NoDissectorDetail );
}

TEST_CASE( "Destroyed callback owners suppress delivery and release the compatibility token",
           "[previewdecoder]" )
{
    RestoreDecoder restore;
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration( {} ) );
    PreviewEvaluationRequest request;
    request.text = "stall";
    request.definitions = R"({"version":1,"previews":[]})";
    request.executable = QString::fromUtf8( PREVIEW_FIXTURE_PATH );
    request.timeoutMs = 10000;
    auto owner = std::make_unique<QObject>();
    int callbacks = 0;
    QPointer<QProcess> token
        = PreviewService::evaluate( owner.get(), request, [ & ]( QVariantMap ) { ++callbacks; } );
    REQUIRE( token );
    owner.reset();
    QEventLoop loop;
    if ( token )
        QObject::connect( token, &QObject::destroyed, &loop, &QEventLoop::quit );
    QTimer::singleShot( 3000, &loop, &QEventLoop::quit );
    if ( token )
        loop.exec();
    CHECK_FALSE( token );
    CHECK( callbacks == 0 );
    request.text = "ok";
    CHECK( PreviewService::evaluateAndWait( request ).value( "state" ) == "completed" );
}

TEST_CASE( "Automatic TShark failures fall back to supervised JSON", "[previewdecoder]" )
{
    if ( qEnvironmentVariable( "CILOGG_TSHARK" ).isEmpty()
         || qEnvironmentVariable( "CILOGG_TEXT2PCAP" ).isEmpty() ) {
        WARN( "Actual fallback test skipped: explicit engine paths absent" );
        return;
    }
    RestoreDecoder restore;
    QVariantMap config{ { "enabled", true },
                        { "tshark", qEnvironmentVariable( "CILOGG_TSHARK" ) },
                        { "text2pcap", qEnvironmentVariable( "CILOGG_TEXT2PCAP" ) },
                        { "defaultDissector", "cilogg_absent_entrypoint" } };
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration( config ) );
    auto request = directRequest( "0102", "hex" );
    request.decoder = "auto";
    request.dissector.clear();
    request.definitions
        = R"({"version":1,"previews":[{"name":"JSON","regex":"^(?<value>.*)$","fields":[{"name":"Message","source":"capture","capture":"value","type":"string","format":"string"}]}]})";
    auto result = PreviewService::evaluateAndWait( request );
    INFO( result.value( "reason" ).toString().toStdString() );
    REQUIRE( result.value( "available" ).toBool() );
    CHECK( result.value( "backend" ) == "json_preview" );
    CHECK( result.value( "preferredBackend" ) == "tshark_lua" );
    CHECK( result.value( "fallbackReason" ) == "dissector_not_dispatched" );
    CHECK( result.value( "decoderAttempts" ).toList()
           == QVariantList{ "tshark_lua", "json_preview" } );
    CHECK( result.value( "fields" ).toList().front().toMap().value( "columns" ).toList().at( 1 )
           == "0102" );
    request.decoder = "tshark";
    result = PreviewService::evaluateAndWait( request );
    CHECK( result.value( "reason" ) == "dissector_not_dispatched" );
    CHECK_FALSE( result.contains( "fallbackReason" ) );
    // Input the route cannot carry, and a protocol the dissector does not produce, are TShark/Lua
    // failures too: Automatic shows the JSON preview and names the failure (#182).
    request.decoder = "auto";
    request.text = "invalid hex";
    result = PreviewService::evaluateAndWait( request );
    CHECK( result.value( "backend" ) == "json_preview" );
    CHECK( result.value( "fallbackReason" ) == "invalid_hex" );
    config[ "defaultDissector" ] = "data";
    config[ "previewRoutes" ] = QVariantMap{
        { "JSON", QVariantMap{ { "dissector", "data" }, { "protocol", "absent exact selector" } } }
    };
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration( config ) );
    request.text = "0102";
    result = PreviewService::evaluateAndWait( request );
    CHECK( result.value( "backend" ) == "json_preview" );
    CHECK( result.value( "fallbackReason" ) == "protocol_not_found" );
    request.decoder = "tshark";
    result = PreviewService::evaluateAndWait( request );
    CHECK( result.value( "reason" ) == "protocol_not_found" );
    CHECK_FALSE( result.contains( "fallbackReason" ) );
}

TEST_CASE( "TShark rows carry the dissector's display text, derived from their attributes",
           "[previewdecoder]" )
{
    RestoreDecoder restore;
    RestoreEnvironment python( "CILOGG_SCRIPT_PYTHON" ), mode( "CILOGG_PREVIEW_FIXTURE_MODE" ),
        pid( "CILOGG_PREVIEW_FIXTURE_PID" );
    qputenv( "CILOGG_SCRIPT_PYTHON", QByteArray( PREVIEW_DECODER_FIXTURE_PATH ) );
    qputenv( "CILOGG_PREVIEW_FIXTURE_PID",
             QByteArray::number( QCoreApplication::applicationPid() ) );
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "enabled", true },
          { "tshark", QCoreApplication::applicationFilePath() },
          { "text2pcap", QCoreApplication::applicationFilePath() } } ) );
    QObject channel;
    auto request = directRequest( "0102", "hex" );
    request.sessionOwner = &channel;
    // Issue #181: a Lua value string shows its text, a text-only subtree its label.
    TsharkPreviewClient::instance().reset();
    qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "display" );
    const auto result = PreviewService::evaluateAndWait( request );
    INFO( QJsonDocument::fromVariant( result ).toJson( QJsonDocument::Compact ).toStdString() );
    REQUIRE( result.value( "available" ).toBool() );
    const auto fields = result.value( "fields" ).toList();
    REQUIRE( fields.size() == 5 );
    CHECK( fields.at( 0 ).toMap().value( "columns" ).toList()
           == QVariantList{ "Header: two bytes", "", "", "0", "2" } );
    CHECK( fields.at( 1 ).toMap().value( "columns" ).toList()
           == QVariantList{ "probe.status", "Battery OK (0)", "00", "0", "1" } );
    // Wireshark's truncation mark in a value is the dissector's appended text, not a cut label.
    CHECK( fields.at( 2 ).toMap().value( "columns" ).toList().value( 1 )
           == QStringLiteral( "Battery OK (0) [" ) + QChar( 0x2026 ) + QLatin1Char( ']' ) );
    // A value Wireshark cut off keeps the whole show value; bare text has no Value or Raw.
    CHECK( fields.at( 3 ).toMap().value( "columns" ).toList()
           == QVariantList{ "probe.long", "abcdefghij", "abcdefghij", "0", "1" } );
    CHECK( fields.at( 4 ).toMap().value( "columns" ).toList()
           == QVariantList{ "Bare legacy text", "", "", "0", "0" } );
    // A display text the attributes do not hold is a protocol error, as before.
    TsharkPreviewClient::instance().reset();
    qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "forged" );
    CHECK( PreviewService::evaluateAndWait( request ).value( "reason" ) == "worker_protocol_error" );
    TsharkPreviewClient::instance().reset();
}

namespace {
// A route-mapped carrier whose JSON definition decodes the same text (#182).
const QByteArray MappedCarrierDefinitions
    = R"({"version":1,"previews":[{"name":"Mapped carrier","regex":"^(?<payload>.*)$","bufferCapture":"payload","type":"string","fields":[{"name":"Message","source":"capture","capture":"payload","type":"string","format":"string"}]}]})";
struct FixtureEngine {
    RestoreDecoder restore;
    RestoreEnvironment python{ "CILOGG_SCRIPT_PYTHON" }, mode{ "CILOGG_PREVIEW_FIXTURE_MODE" },
        pid{ "CILOGG_PREVIEW_FIXTURE_PID" }, start{ "CILOGG_PREVIEW_START_TIMEOUT_MS" },
        firstDelay{ "CILOGG_PREVIEW_FIXTURE_FIRST_DELAY_MS" },
        secondDelay{ "CILOGG_PREVIEW_FIXTURE_SECOND_DELAY_MS" };
    // `startBudget`: the engine's start budget (#268); none unless a test is about it, so that a
    // stalled first request ends at its deadline.
    explicit FixtureEngine( QVariantMap config, const QByteArray& startBudget = "0" )
    {
        qputenv( "CILOGG_SCRIPT_PYTHON", QByteArray( PREVIEW_DECODER_FIXTURE_PATH ) );
        qputenv( "CILOGG_PREVIEW_FIXTURE_PID",
                 QByteArray::number( QCoreApplication::applicationPid() ) );
        qputenv( "CILOGG_PREVIEW_START_TIMEOUT_MS", startBudget );
        qunsetenv( "CILOGG_PREVIEW_FIXTURE_FIRST_DELAY_MS" );
        qunsetenv( "CILOGG_PREVIEW_FIXTURE_SECOND_DELAY_MS" );
        config[ "enabled" ] = true;
        config[ "tshark" ] = QCoreApplication::applicationFilePath();
        config[ "text2pcap" ] = QCoreApplication::applicationFilePath();
        TsharkPreviewClient::instance().reset();
        REQUIRE( PreviewDecoderSettings::instance().setConfiguration( config ) );
    }
    ~FixtureEngine()
    {
        TsharkPreviewClient::instance().reset();
    }
};
QString firstValue( const QVariantMap& result )
{
    return result.value( "fields" )
        .toList()
        .value( 0 )
        .toMap()
        .value( "columns" )
        .toList()
        .value( 1 )
        .toString();
}
} // namespace

TEST_CASE( "Automatic falls back to JSON after any TShark/Lua failure", "[previewdecoder]" )
{
    FixtureEngine engine( { { "previewRoutes", QVariantMap{ { "Mapped carrier",
                                                              QVariantMap{ { "dissector",
                                                                             "synthetic" } } } } } } );
    QObject channel;
    auto request = directRequest( "AB", "" );
    request.decoder = "auto";
    request.dissector.clear();
    request.sessionOwner = &channel;
    request.definitions = MappedCarrierDefinitions;
    // A failure the engine reports, one it reports as its own deadline, a crash and a stall
    // that only the host deadline ends: each leaves room for the JSON preview.
    const QList<QPair<QString, QString>> failures{ { "lua_failure", "lua_failure" },
                                                   { "reported_timeout", "timeout" },
                                                   { "crash", "" },
                                                   { "stall", "timeout" } };
    for ( const auto& [ mode, reason ] : failures ) {
        INFO( "mode=" << mode.toStdString() );
        TsharkPreviewClient::instance().reset();
        qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", mode.toLatin1() );
        request.timeoutMs = 4000;
        const auto result = PreviewService::evaluateAndWait( request );
        INFO( QJsonDocument::fromVariant( result ).toJson( QJsonDocument::Compact ).toStdString() );
        CHECK( result.value( "state" ) == "completed" );
        REQUIRE( result.value( "available" ).toBool() );
        CHECK( result.value( "backend" ) == "json_preview" );
        CHECK( result.value( "preferredBackend" ) == "tshark_lua" );
        CHECK( result.value( "decoderAttempts" ).toList()
               == QVariantList{ "tshark_lua", "json_preview" } );
        if ( reason.isEmpty() )
            CHECK_FALSE( result.value( "fallbackReason" ).toString().isEmpty() );
        else
            CHECK( result.value( "fallbackReason" ) == reason );
        // The JSON preview of the same carrier, within the budget or, after a stall that used it
        // all, the fallback's own 3 s (a later one would be a timeout, not this result).
        CHECK( result.value( "previewName" ) == "Mapped carrier" );
        CHECK( firstValue( result ) == "AB" );
        CHECK( result.value( "elapsedMs" ).toLongLong() < request.timeoutMs + 3000 );
    }
    // Explicit TShark never falls back: the failure is the result.
    qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "lua_failure" );
    request.decoder = "tshark";
    const auto failed = PreviewService::evaluateAndWait( request );
    CHECK( failed.value( "state" ) == "failed" );
    CHECK( failed.value( "reason" ) == "lua_failure" );
    CHECK( failed.value( "backend" ) == "tshark_lua" );
    CHECK_FALSE( failed.contains( "fallbackReason" ) );
    // A cancelled request is not a decoder failure and does not fall back.
    request.decoder = "auto";
    qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "stall" );
    QVariantMap cancelled;
    {
        QEventLoop loop;
        QPointer<QProcess> token = PreviewService::evaluate( &loop, request, [ & ]( QVariantMap value ) {
            cancelled = std::move( value );
            loop.quit();
        } );
        REQUIRE( token );
        QObject::connect( token, QOverload<int, QProcess::ExitStatus>::of( &QProcess::finished ),
                          &loop, [ token ]( int, QProcess::ExitStatus ) {
                              QTimer::singleShot( 200, [ token ] {
                                  if ( token )
                                      PreviewService::cancel( token );
                              } );
                          } );
        QTimer::singleShot( 5000, &loop, &QEventLoop::quit );
        loop.exec();
    }
    CHECK( cancelled.value( "reason" ) == "cancelled" );
    CHECK_FALSE( cancelled.contains( "fallbackReason" ) );
    // Input the mapped carrier's route cannot carry falls back to that carrier's JSON preview,
    // even when an earlier JSON-only definition matches the line too.
    request.definitions
        = R"({"version":1,"previews":[{"name":"Earlier JSON","regex":"^(?<payload>.*)$","fields":[{"name":"Earlier","source":"capture","capture":"payload","type":"string","format":"string"}]},{"name":"Mapped carrier","regex":"^(?<payload>.*)$","bufferCapture":"payload","type":"string","fields":[{"name":"Message","source":"capture","capture":"payload","type":"string","format":"string"}]}]})";
    request.text = "invalid hex";
    request.inputEncoding = "hex";
    const auto selector = PreviewService::evaluateAndWait( request );
    INFO( QJsonDocument::fromVariant( selector ).toJson( QJsonDocument::Compact ).toStdString() );
    CHECK( selector.value( "backend" ) == "json_preview" );
    CHECK( selector.value( "fallbackReason" ) == "invalid_hex" );
    CHECK( selector.value( "previewName" ) == "Mapped carrier" );
    CHECK( firstValue( selector ) == "invalid hex" );
    CHECK_FALSE( selector.contains( "carrierName" ) );
    // Explicit TShark shows the failure, without the internal carrier name.
    request.decoder = "tshark";
    const auto explicitFailure = PreviewService::evaluateAndWait( request );
    CHECK( explicitFailure.value( "reason" ) == "invalid_hex" );
    CHECK_FALSE( explicitFailure.contains( "carrierName" ) );
}

TEST_CASE( "A settings change during an Automatic engine run is not a decoder failure",
           "[previewdecoder]" )
{
    const QVariantMap config{ { "previewRoutes",
                                QVariantMap{ { "Mapped carrier",
                                               QVariantMap{ { "dissector", "synthetic" } } } } } };
    FixtureEngine engine( config );
    QObject channel;
    auto request = directRequest( "AB", "" );
    request.decoder = "auto";
    request.dissector.clear();
    request.sessionOwner = &channel;
    request.definitions = MappedCarrierDefinitions;
    request.timeoutMs = 8000;
    // The client exists before the request (FixtureEngine resets it), so it follows settings
    // changes before the request does. The engine stalls until the change retires it.
    qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "stall" );
    QVariantMap result;
    QEventLoop loop;
    QPointer<QProcess> token = PreviewService::evaluate( &loop, request, [ & ]( QVariantMap value ) {
        result = std::move( value );
        loop.quit();
    } );
    REQUIRE( token );
    // Once the engine runs, a settings change retires its channel (#182 review).
    QObject::connect( token, QOverload<int, QProcess::ExitStatus>::of( &QProcess::finished ),
                      &loop, [ & ]( int, QProcess::ExitStatus ) {
                          QTimer::singleShot( 300, &loop, [ & ] {
                              auto changed = PreviewDecoderSettings::instance().configuration();
                              changed[ "defaultDissector" ] = "changed";
                              PreviewDecoderSettings::instance().setConfiguration( changed );
                          } );
                      } );
    QTimer::singleShot( 7000, &loop, &QEventLoop::quit );
    loop.exec();
    INFO( QJsonDocument::fromVariant( result ).toJson( QJsonDocument::Compact ).toStdString() );
    CHECK( result.value( "reason" ) == "configuration_changed" );
    CHECK( result.value( "backend" ) == "tshark_lua" );
    CHECK_FALSE( result.contains( "fallbackReason" ) );
    CHECK_FALSE( result.value( "decoderAttempts" ).toList().contains( "json_preview" ) );
}

TEST_CASE( "An Automatic engine result after the deadline gives way to the JSON fallback",
           "[previewdecoder][previewdeadline]" )
{
    FixtureEngine engine( { { "previewRoutes",
                              QVariantMap{ { "Mapped carrier",
                                             QVariantMap{ { "dissector", "synthetic" } } } } } } );
    qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "valid" );
    auto& client = TsharkPreviewClient::instance();
    QObject channel;
    auto request = directRequest( "AB", "" );
    request.decoder = "auto";
    request.dissector.clear();
    request.sessionOwner = &channel;
    request.definitions = MappedCarrierDefinitions;
    REQUIRE( PreviewService::evaluateAndWait( request ).value( "backend" ) == "tshark_lua" );
    const auto processes = client.findChildren<QProcess*>();
    REQUIRE( processes.size() == 1 );
    QPointer<QProcess> worker = processes.front();
    request.timeoutMs = OverdueBudgetMs;
    QVariantMap result;
    QEventLoop loop;
    QElapsedTimer sinceEvaluate;
    sinceEvaluate.start();
    auto* token = PreviewService::evaluate( &loop, request, [ & ]( QVariantMap value ) {
        result = std::move( value );
        loop.quit();
    } );
    REQUIRE( token );
    bool forcedDelivery = false;
    // As in the explicit overdue test: block the loop past the budget, then deliver the engine's
    // success ahead of the overdue timers (#182 review, #164).
    QObject::connect( token, QOverload<int, QProcess::ExitStatus>::of( &QProcess::finished ), &loop,
                      [ & ]( int, QProcess::ExitStatus ) {
                          if ( !result.isEmpty() || !worker )
                              return;
                          forcedDelivery
                              = deliverAfterBudget( *worker, sinceEvaluate, request.timeoutMs );
                      } );
    QTimer::singleShot( OverdueBudgetMs + OverdueDeliveryWaitMs + 5000, &loop, &QEventLoop::quit );
    if ( result.isEmpty() )
        loop.exec();
    REQUIRE( forcedDelivery );
    INFO( QJsonDocument::fromVariant( result ).toJson( QJsonDocument::Compact ).toStdString() );
    CHECK( result.value( "backend" ) == "json_preview" );
    CHECK( result.value( "state" ) == "completed" );
    CHECK( result.value( "fallbackReason" ) == "timeout" );
    CHECK( result.value( "previewName" ) == "Mapped carrier" );
}

TEST_CASE( "Explicit TShark resolves its dissector from the route Automatic would use",
           "[previewdecoder]" )
{
    FixtureEngine engine(
        { { "previewRoutes",
            QVariantMap{ { "Mapped carrier", QVariantMap{ { "dissector", "carrier_entry" },
                                                          { "protocol", "carrier_proto" } } } } },
          { "protocolRoutes",
            QVariantMap{ { "SYNTH", QVariantMap{ { "dissector", "protocol_entry" },
                                                 { "inputEncoding", "utf8" } } } } } } );
    qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "profile" );
    QObject channel;
    auto request = directRequest( "AB", "" );
    request.dissector.clear(); // "Dissector from route / settings"
    request.sessionOwner = &channel;
    request.definitions = MappedCarrierDefinitions;
    // The line's preview route, with no default dissector.
    auto result = PreviewService::evaluateAndWait( request );
    INFO( QJsonDocument::fromVariant( result ).toJson( QJsonDocument::Compact ).toStdString() );
    REQUIRE( result.value( "available" ).toBool() );
    CHECK( result.value( "backend" ) == "tshark_lua" );
    CHECK( result.value( "previewName" ) == "Mapped carrier" );
    CHECK( firstValue( result ) == "carrier_entry|carrier_proto" );
    // An assembled message takes its protocol's route first, as in Automatic mode.
    request.assemblyProtocol = "SYNTH";
    result = PreviewService::evaluateAndWait( request );
    INFO( QJsonDocument::fromVariant( result ).toJson( QJsonDocument::Compact ).toStdString() );
    REQUIRE( result.value( "available" ).toBool() );
    CHECK( result.value( "previewName" ) == "SYNTH" );
    CHECK( firstValue( result ) == "protocol_entry|" );
    // A named dissector still decodes the whole input directly.
    request.dissector = "data";
    result = PreviewService::evaluateAndWait( request );
    REQUIRE( result.value( "available" ).toBool() );
    CHECK( firstValue( result ) == "data|" );
    // With no route for the line and no default dissector, there is nothing to run.
    request.dissector.clear();
    request.assemblyProtocol.clear();
    request.text = "AB";
    request.definitions = R"({"version":1,"previews":[]})";
    CHECK( PreviewService::evaluateAndWait( request ).value( "reason" ) == "no_dissector" );
    // Definitions it cannot parse leave explicit TShark the default dissector on the input, as
    // before it looked up routes (#182 review).
    auto withDefault = PreviewDecoderSettings::instance().configuration();
    withDefault[ "defaultDissector" ] = "fallback_entry";
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration( withDefault ) );
    request.definitions = "{ not json";
    const auto unparsed = PreviewService::evaluateAndWait( request );
    INFO( QJsonDocument::fromVariant( unparsed ).toJson( QJsonDocument::Compact ).toStdString() );
    REQUIRE( unparsed.value( "available" ).toBool() );
    CHECK( firstValue( unparsed ) == "fallback_entry|" );
}

TEST_CASE( "Native stop and worker timeout failures retain the same required envelope",
           "[previewdecoder]" )
{
    RestoreDecoder restore;
    RestoreEnvironment python( "CILOGG_SCRIPT_PYTHON" ), mode( "CILOGG_PREVIEW_FIXTURE_MODE" ),
        pid( "CILOGG_PREVIEW_FIXTURE_PID" ), start( "CILOGG_PREVIEW_START_TIMEOUT_MS" );
    qputenv( "CILOGG_SCRIPT_PYTHON", QByteArray( PREVIEW_DECODER_FIXTURE_PATH ) );
    qputenv( "CILOGG_PREVIEW_FIXTURE_PID",
             QByteArray::number( QCoreApplication::applicationPid() ) );
    // The stall is a timeout without a start budget (#268); with one it is `engine_starting`
    // (tested below, "A cold TShark ...").
    qputenv( "CILOGG_PREVIEW_START_TIMEOUT_MS", "0" );
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "enabled", true },
          { "tshark", QCoreApplication::applicationFilePath() },
          { "text2pcap", QCoreApplication::applicationFilePath() },
          { "previewRoutes",
            QVariantMap{ { "Mapped carrier", QVariantMap{ { "dissector", "data" } } } } } } ) );
    QObject channel;
    auto request = directRequest( "AB", "" );
    request.previewName = "Mapped carrier";
    request.sessionOwner = &channel;
    request.dissector.clear();
    request.definitions
        = R"({"version":1,"previews":[{"name":"Mapped carrier","regex":"^(?<payload>.*)$","bufferCapture":"payload","type":"string","fields":[]}]})";
    for ( const auto& producer :
          { QString( "cancel" ), QString( "reported_timeout" ), QString( "stall" ) } ) {
        INFO( producer.toStdString() );
        TsharkPreviewClient::instance().reset();
        qputenv( "CILOGG_PREVIEW_FIXTURE_MODE",
                 producer == "cancel" ? QByteArray( "stall" ) : producer.toLatin1() );
        request.timeoutMs = producer == "reported_timeout" ? 5000 : 1500;
        QVariantMap result;
        if ( producer == "cancel" ) {
            QEventLoop loop;
            QPointer<QProcess> token
                = PreviewService::evaluate( &loop, request, [ & ]( QVariantMap value ) {
                      result = std::move( value );
                      loop.quit();
                  } );
            REQUIRE( token );
            QObject::connect(
                token, QOverload<int, QProcess::ExitStatus>::of( &QProcess::finished ), &loop,
                [ token ]( int, QProcess::ExitStatus ) { PreviewService::cancel( token ); } );
            QTimer::singleShot( 5000, &loop, &QEventLoop::quit );
            loop.exec();
        }
        else
            result = PreviewService::evaluateAndWait( request );
        INFO( QJsonDocument::fromVariant( result ).toJson( QJsonDocument::Compact ).toStdString() );
        CHECK( result.value( "state" ) == "failed" );
        CHECK( result.value( "reason" ) == ( producer == "cancel" ? "cancelled" : "timeout" ) );
        CHECK( result.value( "backend" ) == "tshark_lua" );
        CHECK_FALSE( result.value( "available" ).toBool() );
        CHECK_FALSE( result.value( "complete" ).toBool() );
        CHECK_FALSE( result.value( "limited" ).toBool() );
        CHECK( result.contains( "fields" ) );
        CHECK( result.value( "fields" ).userType() == QMetaType::QVariantList );
        CHECK( result.value( "fields" ).toList().isEmpty() );
        CHECK( result.value( "previewName" ) == "Mapped carrier" );
        CHECK_FALSE( result.contains( "id" ) ); // requestId is the public authoritative identifier.
        CHECK_FALSE( result.value( "requestId" ).toString().isEmpty() );
        if ( producer == "reported_timeout" ) {
            CHECK( result.value( "enginePid" ).toLongLong() == QCoreApplication::applicationPid() );
            CHECK( result.contains( "scriptSha256" ) );
        }
    }
    TsharkPreviewClient::instance().reset();
}

TEST_CASE( "A warmed real Lua stall retains its carrier and recovers after restoring public Lua",
           "[previewdecoder]" )
{
    if ( qEnvironmentVariable( "CILOGG_TSHARK" ).isEmpty()
         || qEnvironmentVariable( "CILOGG_TEXT2PCAP" ).isEmpty() ) {
        WARN( "Actual warmed stall recovery test skipped: explicit engine paths absent" );
        return;
    }
    QTemporaryDir scripts;
    RestoreDecoder restore;
    REQUIRE( scripts.isValid() );
    const auto stalledLua = scripts.filePath( "conditional_stall.lua" );
    const auto publicLua = scripts.filePath( "public_probe.lua" );
    REQUIRE( QFile::copy( QString::fromUtf8( PREVIEW_PUBLIC_LUA_PATH ), publicLua ) );
    QFile file( stalledLua );
    REQUIRE( file.open( QIODevice::WriteOnly ) );
    const QByteArray body = "local p=Proto(\"cilogg_native_timeout\",\"Native timeout\")\n"
                            "function p.dissector(tvb,pinfo,tree) "
                            "if tvb(0,1):uint()==65 then while true do end end; "
                            "tree:add(p,tvb()); return tvb:len() end\n";
    REQUIRE( file.write( body ) == body.size() );
    file.close();
    QVariantMap config{
        { "enabled", true },
        { "allowExternalLua", true },
        { "tshark", qEnvironmentVariable( "CILOGG_TSHARK" ) },
        { "text2pcap", qEnvironmentVariable( "CILOGG_TEXT2PCAP" ) },
        { "lua", QVariantList{ stalledLua } },
        { "previewRoutes",
          QVariantMap{
              { "Mapped carrier", QVariantMap{ { "dissector", "cilogg_native_timeout" },
                                               { "protocol", "cilogg_native_timeout" } } } } }
    };
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration( config ) );
    QObject channel;
    auto request = directRequest( "Z", "" );
    request.decoder = "auto";
    request.dissector.clear();
    request.previewName = "Mapped carrier";
    request.sessionOwner = &channel;
    request.definitions
        = R"({"version":1,"previews":[{"name":"Mapped carrier","regex":"^(?<payload>.*)$","bufferCapture":"payload","type":"string","fields":[]}]})";
    const auto warmed = PreviewService::evaluateAndWait( request );
    INFO( warmed.value( "reason" ).toString().left( 128 ).toStdString() );
    REQUIRE( warmed.value( "available" ).toBool() );
    REQUIRE( warmed.value( "enginePid" ).toLongLong() > 0 );
    request.text = "AB";
    request.timeoutMs = 4000;
    const auto isTimeout = []( const QVariant& reason ) {
        return reason == "timeout" || reason == "execution_timeout";
    };
    // Automatic mode shows the carrier's JSON preview and names the stall (#182); the stall used
    // the whole budget, so the fallback has its own 3 s.
    const auto fallback = PreviewService::evaluateAndWait( request );
    INFO( QJsonDocument::fromVariant( fallback ).toJson( QJsonDocument::Compact ).toStdString() );
    CHECK( fallback.value( "backend" ) == "json_preview" );
    CHECK( fallback.value( "state" ) == "completed" );
    CHECK( isTimeout( fallback.value( "fallbackReason" ) ) );
    CHECK( fallback.value( "previewName" ) == "Mapped carrier" );
    CHECK( fallback.value( "elapsedMs" ).toLongLong() < request.timeoutMs + 3000 );
    // Explicit TShark shows the stall itself.
    request.decoder = "tshark";
    const auto timed = PreviewService::evaluateAndWait( request );
    INFO( timed.value( "reason" ).toString().left( 128 ).toStdString() );
    CHECK( timed.value( "state" ) == "failed" );
    CHECK( isTimeout( timed.value( "reason" ) ) );
    CHECK( timed.value( "previewName" ) == "Mapped carrier" );
    CHECK( timed.contains( "fields" ) );
    CHECK( timed.value( "fields" ).toList().isEmpty() );
    CHECK_FALSE( timed.value( "available" ).toBool() );
    CHECK_FALSE( timed.value( "complete" ).toBool() );
    request.decoder = "auto";
    config[ "lua" ] = QVariantList{ publicLua };
    config[ "previewRoutes" ]
        = QVariantMap{ { "Mapped carrier", QVariantMap{ { "dissector", "cilogg_md01_probe" },
                                                        { "protocol", "cilogg_md01_probe" } } } };
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration( config ) );
    request.text = "0102";
    request.inputEncoding = "hex";
    request.timeoutMs = 10000;
    const auto recovered = PreviewService::evaluateAndWait( request );
    INFO( recovered.value( "reason" ).toString().left( 128 ).toStdString() );
    REQUIRE( recovered.value( "available" ).toBool() );
    request.text = "0304";
    const auto reused = PreviewService::evaluateAndWait( request );
    REQUIRE( reused.value( "available" ).toBool() );
    CHECK( reused.value( "enginePid" ) == recovered.value( "enginePid" ) );
    const auto items = []( const QVariantMap& result ) {
        QStringList values;
        for ( const auto& field : result.value( "fields" ).toList() ) {
            const auto entry = field.toMap();
            if ( entry.value( "attributes" ).toMap().value( "name" ) == "cilogg_md01_probe.item" )
                values << entry.value( "columns" ).toList().at( 1 ).toString();
        }
        return values;
    };
    CHECK( items( recovered ) == QStringList{ "1", "2" } );
    CHECK( items( reused ) == QStringList{ "3", "4" } );
}

TEST_CASE( "Overdue successful delivery times out and retires only its owned channel",
           "[previewdecoder][previewdeadline]" )
{
    RestoreDecoder restore;
    RestoreEnvironment python( "CILOGG_SCRIPT_PYTHON" ), mode( "CILOGG_PREVIEW_FIXTURE_MODE" ),
        pid( "CILOGG_PREVIEW_FIXTURE_PID" );
    qputenv( "CILOGG_SCRIPT_PYTHON", QByteArray( PREVIEW_DECODER_FIXTURE_PATH ) );
    // A result cut off at its limit: after the deadline it keeps no limit either (#183 review).
    qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "limited_bytes" );
    qputenv( "CILOGG_PREVIEW_FIXTURE_PID",
             QByteArray::number( QCoreApplication::applicationPid() ) );
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "enabled", true },
          { "tshark", QCoreApplication::applicationFilePath() },
          { "text2pcap", QCoreApplication::applicationFilePath() } } ) );
    auto& client = TsharkPreviewClient::instance();
    client.reset();
    QObject channel;
    auto request = directRequest( "0102", "hex" );
    request.sessionOwner = &channel;
    REQUIRE( PreviewService::evaluateAndWait( request ).value( "limit" ).toMap().size() == 5 );
    const auto processes = client.findChildren<QProcess*>();
    REQUIRE( processes.size() == 1 );
    QPointer<QProcess> worker = processes.front();
    const auto originalPid = worker->processId();
    REQUIRE( originalPid > 0 );
    QObject unrelatedChannel;
    auto unrelatedRequest = request;
    unrelatedRequest.sessionOwner = &unrelatedChannel;
    REQUIRE( PreviewService::evaluateAndWait( unrelatedRequest ).value( "available" ).toBool() );
    QPointer<QProcess> unrelatedWorker;
    for ( auto* process : client.findChildren<QProcess*>() )
        if ( process != worker )
            unrelatedWorker = process;
    REQUIRE( unrelatedWorker );
    const auto unrelatedPid = unrelatedWorker->processId();
    request.timeoutMs = OverdueBudgetMs;
    QVariantMap result;
    int callbacks = 0;
    QEventLoop loop;
    QElapsedTimer sinceEvaluate;
    sinceEvaluate.start();
    auto* token = PreviewService::evaluate( &loop, request, [ & ]( QVariantMap value ) {
        ++callbacks;
        result = std::move( value );
        loop.quit();
    } );
    REQUIRE( token );
    bool forcedDelivery = false;
    // Selection's handler submits to the warm native process before this connection runs.
    // Block the application loop beyond the original budget, then synchronously dispatch
    // readable output. This orders success ahead of both overdue QTimer events, without
    // changing timers or injecting a production completion hook.
    QObject::connect( token, QOverload<int, QProcess::ExitStatus>::of( &QProcess::finished ), &loop,
                      [ & ]( int, QProcess::ExitStatus ) {
                          if ( !result.isEmpty() || !worker )
                              return;
                          forcedDelivery
                              = deliverAfterBudget( *worker, sinceEvaluate, request.timeoutMs );
                      } );
    QTimer::singleShot( OverdueBudgetMs + OverdueDeliveryWaitMs + 5000, &loop, &QEventLoop::quit );
    if ( result.isEmpty() )
        loop.exec();
    REQUIRE( forcedDelivery );
    REQUIRE_FALSE( result.isEmpty() );
    CHECK( callbacks == 1 );
    CHECK( result.value( "reason" ) == "timeout" );
    CHECK( result.value( "state" ) == "failed" );
    CHECK( result.value( "backend" ) == "tshark_lua" );
    CHECK_FALSE( result.value( "available" ).toBool() );
    CHECK_FALSE( result.value( "complete" ).toBool() );
    CHECK_FALSE( result.value( "limited" ).toBool() );
    CHECK( result.value( "fields" ).toList().isEmpty() );
    CHECK_FALSE( result.contains( "limit" ) );
    CHECK( PreviewService::limitText( result ).isEmpty() );
    CHECK_FALSE( result.contains( "fallbackReason" ) );
    CHECK_FALSE( result.contains( "id" ) );
    CHECK( result.value( "enginePid" ).toLongLong() == QCoreApplication::applicationPid() );
    CHECK( result.contains( "scriptSha256" ) );
    CHECK( result.value( "elapsedMs" ).toLongLong() >= request.timeoutMs );
    CHECK_FALSE( result.value( "requestId" ).toString().isEmpty() );
    CHECK( result.value( "offsetSpace" ) == "engine_data_source_unresolved" );
    CHECK( result.value( "messageCompleteness" ) == "not_reported" );
    CHECK( result.value( "messageIntegrity" ) == "not_reported" );
    request.timeoutMs = 10000;
    const auto recovered = PreviewService::evaluateAndWait( request );
    REQUIRE( recovered.value( "available" ).toBool() );
    CHECK( callbacks == 1 );
    CHECK( ( !worker || worker->state() == QProcess::NotRunning ) );
    bool replacement = false;
    for ( auto* process : client.findChildren<QProcess*>() )
        replacement
            = replacement
              || ( process->state() == QProcess::Running && process->processId() != originalPid );
    CHECK( replacement );
    REQUIRE( unrelatedWorker );
    CHECK( unrelatedWorker->state() == QProcess::Running );
    CHECK( unrelatedWorker->processId() == unrelatedPid );
    REQUIRE( PreviewService::evaluateAndWait( unrelatedRequest ).value( "available" ).toBool() );
    CHECK( unrelatedWorker->processId() == unrelatedPid );
    client.reset();
}

TEST_CASE( "External EHCI recovers exact fields after entered Lua timeout and cancellation",
           "[.][previewehcirecovery]" )
{
    RestoreDecoder restore;
    const auto script = qEnvironmentVariable( "CILOGG_EHCI_CAPABILITIES_LUA" );
    const auto fixtures = qEnvironmentVariable( "CILOGG_EHCI_CAPABILITY_FIXTURES" );
    REQUIRE_FALSE( script.isEmpty() );
    REQUIRE_FALSE( fixtures.isEmpty() );
    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    const auto marker = directory.filePath( "entered" );
    QFile fault( directory.filePath( "fault.lua" ) );
    REQUIRE( fault.open( QIODevice::WriteOnly ) );
    const auto body = QByteArray( "local p=Proto('cilogg_recovery_fault','Recovery fault')\n"
                                  "function p.dissector(tvb,pinfo,tree)\n"
                                  "local f=assert(io.open([=[" )
                      + marker.toUtf8()
                      + "]=], 'wb')); f:write('entered'); f:close(); while true do end end\n";
    REQUIRE( fault.write( body ) == body.size() );
    fault.close();
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "enabled", true }, { "allowExternalLua", true },
          { "tshark", qEnvironmentVariable( "CILOGG_TSHARK" ) },
          { "text2pcap", qEnvironmentVariable( "CILOGG_TEXT2PCAP" ) },
          { "lua", QVariantList{ script, fault.fileName() } },
          { "defaultDissector", "ehci" }, { "inputEncoding", "hex" } } ) );
    QFile fixture( fixtures + "/ehci-nul.hex" );
    REQUIRE( fixture.open( QIODevice::ReadOnly ) );
    auto request = directRequest( QString::fromLatin1( fixture.readAll() ), "hex" );
    request.dissector = "ehci";
    QObject channel;
    request.sessionOwner = &channel;
    auto& client = TsharkPreviewClient::instance();
    const auto initial = PreviewService::evaluateAndWait( request );
    REQUIRE( initial.value( "available" ).toBool() );
    const auto fields = initial.value( "fields" ).toList();
    REQUIRE_FALSE( fields.isEmpty() );
    bool nul = false;
    for ( const auto& field : fields ) {
        const auto attributes = field.toMap().value( "attributes" ).toMap();
        nul = nul || ( attributes.value( "name" ) == "ehci.map.value_raw"
                       && attributes.value( "value" ) == "780079" );
    }
    REQUIRE( nul );
    QList<PreviewEvaluationRequest> samples{ request };
    QList<QVariantList> expectedFields{ fields };
    const auto privateSample = qEnvironmentVariable( "CILOGG_PREVIEW_PRIVATE_LOG_SAMPLE" );
    if ( !privateSample.isEmpty() ) {
        QFile sample( privateSample );
        REQUIRE( sample.open( QIODevice::ReadOnly ) );
        const auto bytes = sample.read( 1024 * 1024 + 1 );
        REQUIRE( bytes.size() <= 1024 * 1024 );
        const auto prepared = preparePreviewText( QString::fromUtf8( bytes ) );
        REQUIRE( prepared.error.isEmpty() );
        REQUIRE( prepared.assembly.value( "protocol" ) == "EHCI" );
        REQUIRE( prepared.assembly.value( "state" ) == "complete" );
        REQUIRE( prepared.assembly.value( "physicalLinesOneBased" ).toList().size() > 1 );
        auto actual = request;
        actual.text = prepared.text;
        actual.inputEncoding = "utf8";
        const auto decoded = PreviewService::evaluateAndWait( actual );
        REQUIRE( decoded.value( "available" ).toBool() );
        REQUIRE_FALSE( decoded.value( "fields" ).toList().isEmpty() );
        samples << actual;
        expectedFields << decoded.value( "fields" ).toList();
    }
    for ( const bool cancel : { false, true } ) {
        INFO( ( cancel ? "cancel after observed Lua entry" : "timeout after observed Lua entry" ) );
        QFile::remove( marker );
        REQUIRE_FALSE( QFile::exists( marker ) );
        const auto oldProcesses = client.findChildren<QProcess*>();
        QList<QPointer<QProcess>> owned;
        for ( auto* process : oldProcesses )
            owned << process;
        auto stalled = request;
        stalled.text = "41";
        stalled.dissector = "cilogg_recovery_fault";
        stalled.timeoutMs = 3000;
        QEventLoop loop;
        QVariantMap stopped;
        bool entered = false;
        QPointer<QProcess> token;
        QTimer poll;
        poll.setInterval( 10 );
        QObject::connect( &poll, &QTimer::timeout, &loop, [ & ] {
            QFile entry( marker );
            if ( !entry.open( QIODevice::ReadOnly ) || entry.readAll() != "entered" )
                return;
            entered = true;
            poll.stop();
            if ( cancel )
                PreviewService::cancel( token );
        } );
        token = PreviewService::evaluate( &loop, stalled, [ & ]( QVariantMap value ) {
            stopped = std::move( value );
            loop.quit();
        } );
        poll.start();
        QTimer::singleShot( 10000, &loop, &QEventLoop::quit );
        if ( stopped.isEmpty() )
            loop.exec();
        REQUIRE( entered );
        REQUIRE_FALSE( stopped.isEmpty() );
        if ( cancel )
            CHECK( stopped.value( "reason" ) == "cancelled" );
        else
            CHECK( ( stopped.value( "reason" ) == "timeout"
                     || stopped.value( "reason" ) == "execution_timeout" ) );
        CHECK( stopped.value( "state" ) == "failed" );
        CHECK( stopped.value( "backend" ) == "tshark_lua" );
        CHECK_FALSE( stopped.value( "available" ).toBool() );
        CHECK( stopped.value( "fields" ).toList().isEmpty() );
        CHECK_FALSE( stopped.contains( "fallbackReason" ) );
        for ( int index = 0; index < samples.size(); ++index ) {
            const auto recovered = PreviewService::evaluateAndWait( samples[ index ] );
            REQUIRE( recovered.value( "available" ).toBool() );
            // Keep optional private fields out of assertion diagnostics.
            CHECK( bool( recovered.value( "fields" ).toList() == expectedFields[ index ] ) );
            const auto repeated = PreviewService::evaluateAndWait( samples[ index ] );
            REQUIRE( repeated.value( "available" ).toBool() );
            CHECK( bool( repeated.value( "fields" ).toList() == expectedFields[ index ] ) );
            CHECK( recovered.value( "enginePid" ) == repeated.value( "enginePid" ) );
        }
        for ( const auto& process : owned )
            CHECK( ( !process || process->state() == QProcess::NotRunning ) );
    }
}

namespace {
QVariantMap fixtureProfile()
{
    return { { "tshark", QCoreApplication::applicationFilePath() },
             { "text2pcap", QCoreApplication::applicationFilePath() },
             { "lua", QVariantList{} },
             { "dissector", "data" },
             { "protocol", "" } };
}
// One TShark client request on `channel`, not waited for: its result lands in `result`.
void submitOn( QObject* channel, const QString& id, int timeoutMs,
               const std::shared_ptr<QVariantMap>& result )
{
    TsharkPreviewClient::instance().evaluate(
        channel, fixtureProfile(), QByteArray::fromHex( "0102" ), timeoutMs, id,
        [ result ]( QVariantMap value ) { *result = std::move( value ); } );
}
// One TShark client request on `channel`, waited for (at most its timeout and 3 s).
QVariantMap evaluateOn( QObject* channel, const QString& id, int timeoutMs )
{
    const auto profile = fixtureProfile();
    QEventLoop loop;
    auto reply = std::make_shared<QVariantMap>();
    const QPointer<QEventLoop> waiter( &loop );
    TsharkPreviewClient::instance().evaluate( channel, profile, QByteArray::fromHex( "0102" ),
                                              timeoutMs, id,
                                              [ reply, waiter ]( QVariantMap value ) {
                                                  *reply = std::move( value );
                                                  if ( waiter )
                                                      waiter->quit();
                                              } );
    QTimer::singleShot( timeoutMs + 3000, &loop, &QEventLoop::quit );
    if ( reply->isEmpty() )
        loop.exec();
    return *reply;
}
} // namespace

TEST_CASE( "A cold TShark that answers late says it is starting and is warm for the next request",
           "[previewdecoder][issue268]" )
{
    // Issue #268: Python, TShark and its Lua starting cold took 11 s; at the request's deadline
    // the worker was killed, so every retry started cold again and fell back with "timeout".
    // The budgets leave room for a slow start of the fixture process itself (seconds on a busy
    // computer): only the fixture's own delays decide what a request gets.
    FixtureEngine engine( {}, "30000" );
    qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "start_budget" );
    auto& client = TsharkPreviewClient::instance();
    // The one running worker (a retired one may linger until it has ended).
    const auto worker = [ &client ]() -> QProcess* {
        QList<QProcess*> running;
        for ( auto* process : client.findChildren<QProcess*>() ) {
            if ( process->state() != QProcess::NotRunning )
                running << process;
        }
        return running.size() == 1 ? running.front() : nullptr;
    };
    SECTION( "the request that starts it carries the start budget" )
    {
        QObject channel;
        const auto first = evaluateOn( &channel, "budget-first", 10000 );
        INFO( QJsonDocument::fromVariant( first ).toJson( QJsonDocument::Compact ).toStdString() );
        REQUIRE( first.value( "state" ) == "completed" );
        CHECK( firstValue( first ) == "30000" );
        // The request of a warm worker has none.
        CHECK( firstValue( evaluateOn( &channel, "budget-second", 10000 ) ) == "none" );
    }
    SECTION( "past its deadline the request fails with engine_starting; the worker goes on and a "
             "request made meanwhile waits for it" )
    {
        qputenv( "CILOGG_PREVIEW_FIXTURE_FIRST_DELAY_MS", "1500" );
        QObject channel;
        QElapsedTimer requestTime;
        requestTime.start();
        const auto first = evaluateOn( &channel, "cold-first", 300 );
        const auto requestMs = requestTime.elapsed();
        INFO( QJsonDocument::fromVariant( first ).toJson( QJsonDocument::Compact ).toStdString() );
        CHECK( first.value( "state" ) == "failed" );
        CHECK( first.value( "reason" ) == "engine_starting" );
        CHECK( first.value( "stage" ) == "session_start" );
        // How long it has been starting (#285 review): part of the request's own time, which the
        // test measures around it (no fixed bound: the launch begins after the resources are
        // copied, which takes its own time on a slow runner).
        // On a slow runner the deadline can pass while the files are copied, before the launch:
        // the start time may then be 0.
        const auto timings = first.value( "timings" ).toMap();
        CHECK( timings.value( "coldStart" ).toBool() );
        CHECK( timings.contains( "startMs" ) );
        const auto startMs = timings.value( "startMs" ).toLongLong();
        CHECK( startMs >= 0 );
        CHECK( startMs <= requestMs );
        const QPointer<QProcess> started = worker();
        REQUIRE( started );
        // Made while the worker still starts: sent once its late answer (dropped) came.
        const auto second = evaluateOn( &channel, "cold-second", 10000 );
        INFO( QJsonDocument::fromVariant( second ).toJson( QJsonDocument::Compact ).toStdString() );
        CHECK( second.value( "state" ) == "completed" );
        // The same worker, warm now: a short request is answered.
        CHECK( worker() == started.data() );
        const auto third = evaluateOn( &channel, "cold-third", 2000 );
        INFO( QJsonDocument::fromVariant( third ).toJson( QJsonDocument::Compact ).toStdString() );
        CHECK( third.value( "state" ) == "completed" );
        CHECK( firstValue( third ) == "none" );
        CHECK( worker() == started.data() );
    }
    SECTION( "a Lua error answered after the deadline reaches the next request, with its details" )
    {
        // Review of #285: the late answer was dropped when it was a failure, so the Lua error was
        // never shown and every preview started TShark cold again.
        qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "lua_details" );
        qputenv( "CILOGG_PREVIEW_FIXTURE_FIRST_DELAY_MS", "1500" );
        QObject channel;
        CHECK( evaluateOn( &channel, "lua-first", 300 ).value( "reason" ) == "engine_starting" );
        // A request made meanwhile waits and gets the engine's failure, with its details.
        const auto waited = evaluateOn( &channel, "lua-waited", 10000 );
        INFO( QJsonDocument::fromVariant( waited ).toJson( QJsonDocument::Compact ).toStdString() );
        CHECK( waited.value( "reason" ) == "lua_failure" );
        CHECK( waited.value( "stage" ) == "session_start" );
        CHECK( waited.value( "diagnostics" ).toString().endsWith( "same description" ) );
        CHECK( QTest::qWaitFor( [ & ] { return worker() == nullptr; }, 5000 ) );
        // No request waiting: the owner's next request gets it, once, without a new start.
        CHECK( evaluateOn( &channel, "lua-again", 300 ).value( "reason" ) == "engine_starting" );
        REQUIRE( QTest::qWaitFor( [ & ] { return worker() == nullptr; }, 10000 ) );
        const auto kept = evaluateOn( &channel, "lua-kept", 10000 );
        INFO( QJsonDocument::fromVariant( kept ).toJson( QJsonDocument::Compact ).toStdString() );
        CHECK( kept.value( "reason" ) == "lua_failure" );
        CHECK( kept.value( "timings" ).toMap().value( "startMs" ).toInt() == 11400 );
        CHECK( worker() == nullptr );
        // The request after that tries again.
        qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "start_budget" );
        qunsetenv( "CILOGG_PREVIEW_FIXTURE_FIRST_DELAY_MS" );
        CHECK( evaluateOn( &channel, "lua-retry", 10000 ).value( "state" ) == "completed" );
    }
    SECTION( "a user's cancellation does not end a worker that starts" )
    {
        // Review of #285: selecting another line (or leaving a hovered one) cancels the request;
        // that retired the starting worker, so the next preview started cold again.
        qputenv( "CILOGG_PREVIEW_FIXTURE_FIRST_DELAY_MS", "1500" );
        QObject channel;
        auto first = std::make_shared<QVariantMap>();
        submitOn( &channel, "cancel-first", 10000, first );
        client.cancel( "cancel-first" );
        CHECK( first->value( "reason" ) == "cancelled" );
        // The previous section's worker may still be ending (no event loop has run yet).
        REQUIRE( QTest::qWaitFor( [ & ] { return worker() != nullptr; }, 5000 ) );
        const QPointer<QProcess> started = worker();
        // A request waiting for the start, cancelled too: never sent, the worker goes on.
        auto second = std::make_shared<QVariantMap>();
        submitOn( &channel, "cancel-second", 10000, second );
        client.cancel( "cancel-second" );
        CHECK( second->value( "reason" ) == "cancelled" );
        CHECK( worker() == started.data() );
        // The next request is answered by the same worker.
        const auto third = evaluateOn( &channel, "cancel-third", 10000 );
        INFO( QJsonDocument::fromVariant( third ).toJson( QJsonDocument::Compact ).toStdString() );
        CHECK( third.value( "state" ) == "completed" );
        CHECK( worker() == started.data() );
    }
    SECTION( "an overdue delivery of a request sent behind the start keeps the worker" )
    {
        // Review of #285: its answer came just after its deadline; the overdue cancellation
        // retired the worker just warmed.
        qputenv( "CILOGG_PREVIEW_FIXTURE_FIRST_DELAY_MS", "1500" );
        QObject channel;
        CHECK( evaluateOn( &channel, "late-sent-first", 300 ).value( "reason" ) == "engine_starting" );
        const QPointer<QProcess> started = worker();
        REQUIRE( started );
        CHECK( evaluateOn( &channel, "late-sent", 10000 ).value( "state" ) == "completed" );
        // What PreviewService::finish() does for an answer past its deadline.
        CHECK( client.cancel( "late-sent", "timeout" ) == "timeout" );
        CHECK( worker() == started.data() );
        CHECK( evaluateOn( &channel, "late-sent-next", 2000 ).value( "state" ) == "completed" );
        CHECK( worker() == started.data() );
    }
    SECTION( "a drained answer that never comes retires the worker" )
    {
        // Review of #285: the host waits for it the request's budget and a grace period, then
        // takes the worker as hung.
        qputenv( "CILOGG_PREVIEW_FIXTURE_FIRST_DELAY_MS", "1500" );
        qputenv( "CILOGG_PREVIEW_FIXTURE_SECOND_DELAY_MS", "60000" );
        QObject channel;
        CHECK( evaluateOn( &channel, "hung-first", 300 ).value( "reason" ) == "engine_starting" );
        CHECK( evaluateOn( &channel, "hung-drained", 8000 ).value( "reason" ) == "timeout" );
        REQUIRE( worker() );
        // 8 s budget and 5 s grace from the drain.
        CHECK( QTest::qWaitFor( [ & ] { return worker() == nullptr; }, 20000 ) );
        qunsetenv( "CILOGG_PREVIEW_FIXTURE_SECOND_DELAY_MS" );
    }
    SECTION( "a late failure of the first message's own decode is not handed on" )
    {
        // Review of #285: only a failure of the session's start says something about the next
        // request; "no dissector for that line" does not.
        qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "decode_failure" );
        qputenv( "CILOGG_PREVIEW_FIXTURE_FIRST_DELAY_MS", "1500" );
        QObject channel;
        CHECK( evaluateOn( &channel, "own-first", 300 ).value( "reason" ) == "engine_starting" );
        // A request made meanwhile does not get the first message's failure.
        const auto waited = evaluateOn( &channel, "own-waited", 10000 );
        INFO( QJsonDocument::fromVariant( waited ).toJson( QJsonDocument::Compact ).toStdString() );
        CHECK( waited.value( "reason" ) == "worker_failure" );
        CHECK_FALSE( waited.contains( "diagnostics" ) );
        CHECK( QTest::qWaitFor( [ & ] { return worker() == nullptr; }, 5000 ) );
        // Nor does the owner's next request: it starts a new worker.
        qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "start_budget" );
        qunsetenv( "CILOGG_PREVIEW_FIXTURE_FIRST_DELAY_MS" );
        const auto next = evaluateOn( &channel, "own-next", 10000 );
        CHECK( next.value( "state" ) == "completed" );
    }
    SECTION( "a request sent behind the start that passes its deadline keeps the worker" )
    {
        // Review of #285: its deadline came while the worker, warm by then, decoded it; the worker
        // was retired and the next request started cold again.
        // The waiting request's deadline (8 s) comes after the worker is warm (its start and first
        // answer within ~6 s, a slow process launch included) and before its own answer (9 s
        // later).
        qputenv( "CILOGG_PREVIEW_FIXTURE_FIRST_DELAY_MS", "1500" );
        qputenv( "CILOGG_PREVIEW_FIXTURE_SECOND_DELAY_MS", "9000" );
        QObject channel;
        CHECK( evaluateOn( &channel, "drain-first", 300 ).value( "reason" ) == "engine_starting" );
        const QPointer<QProcess> started = worker();
        REQUIRE( started );
        const auto waited = evaluateOn( &channel, "drain-waited", 8000 );
        INFO( QJsonDocument::fromVariant( waited ).toJson( QJsonDocument::Compact ).toStdString() );
        CHECK( waited.value( "reason" ) == "timeout" );
        CHECK( worker() == started.data() );
        // A short request queued behind that answer ends at its deadline; the worker stays.
        CHECK( evaluateOn( &channel, "drain-short", 1000 ).value( "reason" ) == "timeout" );
        CHECK( worker() == started.data() );
        // The next request waits for that answer (dropped) and is answered by the same worker.
        const auto next = evaluateOn( &channel, "drain-next", 10000 );
        INFO( QJsonDocument::fromVariant( next ).toJson( QJsonDocument::Compact ).toStdString() );
        CHECK( next.value( "state" ) == "completed" );
        CHECK( firstValue( next ) == "none" );
        CHECK( worker() == started.data() );
        qunsetenv( "CILOGG_PREVIEW_FIXTURE_SECOND_DELAY_MS" );
    }
    SECTION( "a deadline before the worker process started still sends its request" )
    {
        // Review of #285: the deadline came before the process had started (its `started` is
        // asynchronous outside Windows), so the request's frame was never sent and the worker
        // could not answer it: every request waited for the start budget.
        QObject channel;
        const auto first = evaluateOn( &channel, "unsent-first", 1 );
        INFO( QJsonDocument::fromVariant( first ).toJson( QJsonDocument::Compact ).toStdString() );
        CHECK( first.value( "reason" ) == "engine_starting" );
        const auto second = evaluateOn( &channel, "unsent-second", 10000 );
        INFO( QJsonDocument::fromVariant( second ).toJson( QJsonDocument::Compact ).toStdString() );
        CHECK( second.value( "state" ) == "completed" );
        const QPointer<QProcess> started = worker();
        REQUIRE( started );
        // Warm: a short request is answered by the same worker.
        const auto third = evaluateOn( &channel, "unsent-third", 2000 );
        CHECK( third.value( "state" ) == "completed" );
        CHECK( firstValue( third ) == "none" );
        CHECK( worker() == started.data() );
    }
    SECTION( "a first answer delivered after its deadline keeps the worker" )
    {
        // Review of #285: the answer that starts the worker can be read just after the request's
        // deadline; the service then ends the request with a timeout (cancel "timeout"). The worker
        // is warm by then and stays, or the next request would start cold again.
        QObject channel;
        const auto first = evaluateOn( &channel, "late-first", 10000 );
        REQUIRE( first.value( "state" ) == "completed" );
        const QPointer<QProcess> started = worker();
        REQUIRE( started );
        CHECK( client.cancel( "late-first", "timeout" ) == "timeout" );
        CHECK( worker() == started.data() );
        const auto second = evaluateOn( &channel, "late-second", 2000 );
        CHECK( second.value( "state" ) == "completed" );
        CHECK( firstValue( second ) == "none" );
        CHECK( worker() == started.data() );
        // A later request's overdue answer retires it, as before (a warm worker's answer that
        // came late says nothing about starting).
        client.cancel( "late-second", "timeout" );
        CHECK( QTest::qWaitFor( [ & ] { return worker() == nullptr; }, 5000 ) );
    }
    SECTION( "one that never answers within its start budget is retired, and the next one starts" )
    {
        qputenv( "CILOGG_PREVIEW_START_TIMEOUT_MS", "1000" );
        qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "stall" );
        QObject channel;
        CHECK( evaluateOn( &channel, "stall-first", 200 ).value( "reason" ) == "engine_starting" );
        const QPointer<QProcess> stalled = worker();
        REQUIRE( stalled );
        // A request made while it still starts: past the start budget it fails with it.
        const auto waited = evaluateOn( &channel, "stall-second", 3000 );
        CHECK( waited.value( "reason" ) == "start_timeout" );
        qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "start_budget" );
        const auto fresh = evaluateOn( &channel, "stall-third", 10000 );
        INFO( QJsonDocument::fromVariant( fresh ).toJson( QJsonDocument::Compact ).toStdString() );
        CHECK( fresh.value( "state" ) == "completed" );
        // A new worker.
        CHECK( worker() != nullptr );
        CHECK( worker() != stalled.data() );
    }
}

TEST_CASE( "Explicit TShark past its deadline while TShark starts says engine_starting",
           "[previewdecoder][issue268]" )
{
    // Review of #285: the request's own deadline ended it with a bare "timeout", although the
    // engine said it was still starting (and went on).
    FixtureEngine engine( {}, "30000" );
    qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "start_budget" );
    // Longer than the request's whole budget, which also covers the selector's start.
    qputenv( "CILOGG_PREVIEW_FIXTURE_FIRST_DELAY_MS", "12000" );
    QObject channel;
    auto request = directRequest( "0102", "hex" );
    request.sessionOwner = &channel;
    const auto result = PreviewService::evaluateAndWait( request );
    INFO( QJsonDocument::fromVariant( result ).toJson( QJsonDocument::Compact ).toStdString() );
    CHECK( result.value( "backend" ) == "tshark_lua" );
    CHECK( result.value( "state" ) == "failed" );
    CHECK( result.value( "reason" ) == "engine_starting" );
    CHECK( result.value( "engineDetails" ).toMap().value( "stage" ) == "session_start" );
    CHECK( PreviewService::engineDetailLine( result ).startsWith( "TShark is still starting" ) );
    // With how long it has been starting.
    CHECK( PreviewService::engineDetailLine( result ).contains( "(cold start, start " ) );
    // The worker went on starting.
    CHECK( TsharkPreviewClient::instance().findChildren<QProcess*>().size() == 1 );
}

TEST_CASE( "A TShark failure shows its stage, stage times and Lua error", "[previewdecoder][issue268]" )
{
    FixtureEngine engine( { { "previewRoutes", QVariantMap{ { "Mapped carrier",
                                                              QVariantMap{ { "dissector",
                                                                             "synthetic" } } } } } } );
    QObject channel;
    auto request = directRequest( "AB", "" );
    request.decoder = "auto";
    request.dissector.clear();
    request.sessionOwner = &channel;
    request.definitions = MappedCarrierDefinitions;
    // The details are under test, not the budget: room for a slow start of the selector process.
    request.timeoutMs = 10000;
    qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "lua_details" );
    const auto result = PreviewService::evaluateAndWait( request );
    INFO( QJsonDocument::fromVariant( result ).toJson( QJsonDocument::Compact ).toStdString() );
    // Automatic shows the JSON preview, and why TShark/Lua failed.
    CHECK( result.value( "backend" ) == "json_preview" );
    CHECK( result.value( "fallbackReason" ) == "lua_failure" );
    const auto details = result.value( "engineDetails" ).toMap();
    CHECK( details.value( "stage" ) == "session_start" );
    CHECK( details.value( "timings" ).toMap().value( "startMs" ).toInt() == 11400 );
    CHECK( details.value( "diagnostics" ).toString().endsWith( "same description" ) );
    const auto line = PreviewService::engineDetailLine( result );
    CHECK( line.toStdString()
           == "Lua error while TShark started (cold start, start 11.4 s): probe.lua:3: Proto_new: "
              "there cannot be two protocols with the same description" );
    CHECK( PreviewService::tooltipHtml( result ).contains( "<pre>Lua: Error during loading:" ) );
    // #290: the TShark / Lua dialog gets the failure of the current settings.
    CHECK( PreviewDecoderSettings::instance().luaFailure()
           == details.value( "diagnostics" ).toString() );
    // Explicit TShark: the failure itself carries them.
    TsharkPreviewClient::instance().reset();
    request.decoder = "tshark";
    const auto failed = PreviewService::evaluateAndWait( request );
    CHECK( failed.value( "reason" ) == "lua_failure" );
    CHECK( failed.value( "engineDetails" ).toMap().value( "stage" ) == "session_start" );
    // A completed result names no stage, and stage times are whole milliseconds.
    for ( const auto* mode : { "details_completed", "details_timing" } ) {
        INFO( mode );
        TsharkPreviewClient::instance().reset();
        qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", mode );
        QObject other;
        CHECK( evaluateOn( &other, QString( "details-%1" ).arg( mode ), 5000 ).value( "reason" )
               == "worker_protocol_error" );
    }
}

TEST_CASE( "A route may set its own budget, a whole number in the request's bounds",
           "[previewdecoder][issue291]" )
{
    RestoreDecoder restore;
    auto& settings = PreviewDecoderSettings::instance();
    const auto route = []( QVariantMap budget ) {
        budget[ "dissector" ] = "data";
        return QVariantMap{ { "previewRoutes", QVariantMap{ { "Carrier", budget } } } };
    };
    const auto saved = [ &settings ] {
        return settings.configuration().value( "previewRoutes" ).toMap().value( "Carrier" ).toMap();
    };
    // A JSON number (a double) with no fraction is kept as an integer, as an int is.
    REQUIRE( settings.setConfiguration(
        route( { { "timeoutMs", 5000.0 }, { "resultLimitKiB", 2048 } } ) ) );
    CHECK( saved().value( "timeoutMs" ).userType() == QMetaType::Int );
    CHECK( saved().value( "timeoutMs" ).toInt() == 5000 );
    CHECK( saved().value( "resultLimitKiB" ).toInt() == 2048 );
    // Python routes and protocol routes take one too; the bounds are inclusive.
    REQUIRE( settings.setConfiguration(
        { { "protocolRoutes", QVariantMap{ { "EHCI", QVariantMap{ { "dissector", "data" },
                                                                  { "timeoutMs", 100 },
                                                                  { "resultLimitKiB", 4096 } } } } } } ) );
    // A route without one keeps none: the request's value applies.
    REQUIRE( settings.setConfiguration( route( {} ) ) );
    CHECK_FALSE( saved().contains( "timeoutMs" ) );
    CHECK_FALSE( saved().contains( "resultLimitKiB" ) );
    const QList<QVariantMap> invalid{
        { { "timeoutMs", 99 } },        { { "timeoutMs", 10001 } },
        { { "timeoutMs", 2500.5 } },    { { "timeoutMs", "5000" } },
        { { "timeoutMs", true } },      { { "resultLimitKiB", 127 } },
        { { "resultLimitKiB", 4097 } }, { { "resultLimitKiB", QVariantList{} } } };
    for ( const auto& budget : invalid ) {
        INFO( QJsonDocument::fromVariant( budget ).toJson( QJsonDocument::Compact ).toStdString() );
        QString error;
        CHECK_FALSE( settings.check( route( budget ), &error ) );
        CHECK( error == "invalid_route_budget" );
    }
    // The saved route is untouched by the refused ones.
    CHECK_FALSE( saved().contains( "timeoutMs" ) );
}

TEST_CASE( "A route's budget applies to its previews unless the request sets one",
           "[previewdecoder][issue291]" )
{
    FixtureEngine engine(
        { { "previewRoutes",
            QVariantMap{ { "Mapped carrier", QVariantMap{ { "dissector", "synthetic" },
                                                          { "timeoutMs", 6000 },
                                                          { "resultLimitKiB", 2048 } } } } },
          { "protocolRoutes",
            QVariantMap{ { "EHCI", QVariantMap{ { "dissector", "synthetic" },
                                                { "inputEncoding", "utf8" } } } } } } );
    auto request = directRequest( "AB", "" );
    request.decoder = "auto";
    request.dissector.clear();
    request.definitions = MappedCarrierDefinitions;
    request.timeoutMs = 3000;
    const auto run = [ &request ]( const char* mode ) {
        qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", mode );
        QObject channel;
        request.sessionOwner = &channel;
        const auto result = PreviewService::evaluateAndWait( request );
        INFO( QJsonDocument::fromVariant( result ).toJson( QJsonDocument::Compact ).toStdString() );
        CHECK( result.value( "backend" ) == "tshark_lua" );
        return result;
    };

    SECTION( "the route's own" )
    {
        auto result = run( "budget" );
        auto budget = result.value( "budget" ).toMap();
        CHECK( budget.value( "timeoutMs" ) == 6000 );
        CHECK( budget.value( "source" ) == "route" );
        CHECK( budget.value( "route" ) == "preview:Mapped carrier" );
        // The worker gets the route's budget less the selection, not the request's 3000 less it
        // (the selection's own time varies with the machine's load).
        const auto forwarded = firstValue( result ).toInt();
        CHECK( forwarded <= 6000 );
        CHECK( forwarded + result.value( "elapsedMs" ).toLongLong() >= 6000 );
        result = run( "result_limit" );
        budget = result.value( "budget" ).toMap();
        CHECK( budget.value( "resultLimitKiB" ) == 2048 );
        CHECK( budget.value( "resultLimitSource" ) == "route" );
        CHECK( firstValue( result ) == "2097152" );
    }
    SECTION( "a value the request sets wins" )
    {
        request.timeoutMs = 4000;
        request.timeoutFixed = true;
        request.resultLimitKiB = 512;
        request.resultLimitFixed = true;
        auto result = run( "budget" );
        const auto budget = result.value( "budget" ).toMap();
        CHECK( budget.value( "timeoutMs" ) == 4000 );
        CHECK( budget.value( "source" ) == "request" );
        CHECK( firstValue( result ).toInt() <= 4000 );
        result = run( "result_limit" );
        CHECK( firstValue( result ) == "524288" );
    }
    SECTION( "the previewer's remembered value comes before the route's" )
    {
        request.rememberedBudgets
            = { { "preview:Mapped carrier", QVariantMap{ { "timeoutMs", 5000 } } },
                // Another route's remembered value does not apply here.
                { "protocol:EHCI", QVariantMap{ { "timeoutMs", 9000 } } } };
        const auto result = run( "budget" );
        const auto budget = result.value( "budget" ).toMap();
        CHECK( budget.value( "timeoutMs" ) == 5000 );
        CHECK( budget.value( "source" ) == "remembered" );
        // The result limit was not remembered: the route's applies.
        CHECK( budget.value( "resultLimitKiB" ) == 2048 );
        CHECK( budget.value( "resultLimitSource" ) == "route" );
        const auto forwarded = firstValue( result ).toInt();
        CHECK( forwarded <= 5000 );
        CHECK( forwarded + result.value( "elapsedMs" ).toLongLong() >= 5000 );
    }
    SECTION( "a route without one takes the request's" )
    {
        // The assembled protocol's route comes first and sets no budget.
        request.assemblyProtocol = "EHCI";
        const auto result = run( "budget" );
        const auto budget = result.value( "budget" ).toMap();
        CHECK( budget.value( "timeoutMs" ) == 3000 );
        CHECK( budget.value( "source" ) == "default" );
        CHECK( budget.value( "resultLimitKiB" ) == 1024 );
        CHECK( budget.value( "route" ) == "protocol:EHCI" );
        CHECK( firstValue( result ).toInt() <= 3000 );
    }
}
