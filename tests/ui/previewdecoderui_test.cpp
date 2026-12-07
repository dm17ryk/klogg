// SPDX-License-Identifier: GPL-3.0-or-later
#include "previewdecodersettings.h"
#include "previewmanager.h"
#include "previewservice.h"
#include <QComboBox>
#include <QDir>
#include <QDialogButtonBox>
#include <QFile>
#include <QCoreApplication>
#include <QSpinBox>
#include <QTableWidget>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QTest>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <catch2/catch.hpp>
#ifndef Q_OS_MACOS
#include "mainwindow.h"
#include "sessioninfo.h"
#include <QAction>
#include <QMenu>
#include <QToolBar>
#endif
#include "previewdecodersettingsdialog.h"
#include "previewmessagetab.h"
#include "tsharkpreviewclient.h"

namespace {
struct RestoreDecoder {
    QVariantMap config = PreviewDecoderSettings::instance().configuration();
    ~RestoreDecoder()
    {
        PreviewDecoderSettings::instance().setConfiguration( config );
    }
};
} // namespace

TEST_CASE( "Preview exposes independent decoder modes and cancellation", "[ui][previewdecoderui]" )
{
    // Known settings: the saved ones (the portable cilogg.conf next to the tests) may be what an
    // aborted earlier run left, an enabled decoder among them (#173).
    RestoreDecoder restore;
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration( {} ) );
    {
        PreviewMessageTab tab( "01020304", "Auto", 1 );
        auto* mode = tab.findChild<QComboBox*>( "previewDecoderMode" );
        REQUIRE( mode );
        CHECK( mode->findData( "auto" ) >= 0 );
        CHECK( mode->findData( "json" ) >= 0 );
        CHECK( mode->findData( "tshark" ) >= 0 );
        REQUIRE( tab.findChild<QPushButton*>( "previewRun" ) );
        REQUIRE( tab.findChild<QPushButton*>( "previewCancel" ) );
        REQUIRE( tab.findChild<QTreeWidget*>( "previewFields" ) );
        mode->setCurrentIndex( mode->findData( "tshark" ) );
        tab.findChild<QPushButton*>( "previewRun" )->click();
        QTest::mouseClick( tab.findChild<QPushButton*>( "previewCancel" ), Qt::LeftButton );
        CHECK( tab.findChild<QLabel*>( "previewStatus" )
                   ->text()
                   .contains( "cancel", Qt::CaseInsensitive ) );
    }
    // A cancelled request keeps its place until the event loop reaps its worker. Leaving them
    // behind made the next preview tab's request "preview_busy" (#173).
    REQUIRE( QTest::qWaitFor( [] { return PreviewService::activeRequestCount() == 0; }, 10000 ) );
}

namespace {
struct RestorePreviews {
    QByteArray bytes = PreviewRepository::serialize( PreviewManager::instance().all(),
                                                     PreviewManager::instance().blocks() );
    ~RestorePreviews()
    {
        auto& manager = PreviewManager::instance();
        manager.clearAll();
        QTemporaryFile file;
        if ( file.open() && file.write( bytes ) == bytes.size() && file.flush() )
            manager.importFromFile( file.fileName() );
    }
};
void loadCarrier()
{
    QTemporaryFile file;
    REQUIRE( file.open() );
    const QByteArray definition
        = R"({"version":1,"previews":[{"name":"Carrier","regex":"^prefix:(?<bytes>.*)$","bufferCapture":"bytes","type":"hexString","fields":[{"name":"Byte","type":"uint8","offset":0}]}]})";
    REQUIRE( file.write( definition ) == definition.size() );
    REQUIRE( file.flush() );
    PreviewManager::instance().clearAll();
    REQUIRE( PreviewManager::instance().importFromFile( file.fileName() ).ok );
}
} // namespace

TEST_CASE( "Preview dialog rejects invalid settings atomically", "[ui][previewdecoderui]" )
{
    RestoreDecoder restore;
    const auto revision = PreviewDecoderSettings::instance().revision();
    PreviewDecoderSettingsDialog dialog;
    auto* defaultDissector = dialog.findChild<QComboBox*>( "decoderDefaultDissector" );
    REQUIRE( defaultDissector );
    REQUIRE( defaultDissector->isEditable() );
    defaultDissector->setEditText( "bad\n" );
    dialog.findChild<QDialogButtonBox*>()->button( QDialogButtonBox::Apply )->click();
    CHECK( PreviewDecoderSettings::instance().revision() == revision );
    CHECK( dialog.findChild<QLabel*>( "decoderValidationError" )
               ->text()
               .contains( "invalid_dissector" ) );
}

TEST_CASE( "Preview dialog edits the assembly HTTP host list", "[ui][previewdecoderui]" )
{
    RestoreDecoder restore;
    auto& settings = PreviewDecoderSettings::instance();
    REQUIRE( settings.setConfiguration(
        { { "assemblyHttpHosts", QVariantList{ "first.example", "second.example" } } } ) );
    PreviewDecoderSettingsDialog dialog;
    auto* hosts = dialog.findChild<QLineEdit*>( "decoderAssemblyHttpHosts" );
    REQUIRE( hosts );
    CHECK( hosts->text() == "first.example, second.example" );
    auto* apply = dialog.findChild<QDialogButtonBox*>()->button( QDialogButtonBox::Apply );
    hosts->setText( " one.example ,,two.example:8080, " );
    apply->click();
    CHECK( settings.configuration().value( "assemblyHttpHosts" )
           == QVariantList{ "one.example", "two.example:8080" } );
    const auto revision = settings.revision();
    hosts->setText( "two words" );
    apply->click();
    CHECK( settings.revision() == revision );
    CHECK( dialog.findChild<QLabel*>( "decoderValidationError" )
               ->text()
               .contains( "invalid_assembly_host" ) );
    hosts->clear();
    apply->click();
    CHECK( settings.configuration().value( "assemblyHttpHosts" ).toList().isEmpty() );
}

TEST_CASE( "JSON pane uses supervised carrier selection and rejects stale delivery",
           "[ui][previewdecoderui]" )
{
    RestoreDecoder restore;
    RestorePreviews definitions;
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration( {} ) );
    loadCarrier();
    // An earlier test's cancelled requests keep their places until their workers are reaped and
    // would make this one "preview_busy" (#173); one that never ends fails here.
    REQUIRE( QTest::qWaitFor( [] { return PreviewService::activeRequestCount() == 0; }, 10000 ) );
    {
        PreviewMessageTab tab( "prefix:0102", "Auto", 1 );
        REQUIRE( QTest::qWaitFor( [ & ] { return !tab.result().isEmpty(); }, 10000 ) );
        INFO( "reason: " << tab.result().value( "reason" ).toString().toStdString() );
        CHECK( tab.result().value( "backend" ) == "json_preview" );
        CHECK( tab.result().value( "previewName" ) == "Carrier" );
        CHECK( tab.findChild<QTreeWidget*>( "previewFields" )->columnCount() == 5 );
        tab.findChild<QPushButton*>( "previewRun" )->click();
        tab.findChild<QComboBox*>( "previewDecoderMode" )->setCurrentIndex( 2 );
        QTest::qWait( 100 );
        CHECK( tab.result().isEmpty() );
        CHECK( tab.findChild<QLabel*>( "previewStatus" )->text().contains( "Options changed" ) );
    }
    // Like the cancellation test, this one leaves no request for the next test.
    REQUIRE( QTest::qWaitFor( [] { return PreviewService::activeRequestCount() == 0; }, 10000 ) );
    CHECK( PreviewService::tooltipHtml( { { "backend", "json_preview" },
                                          { "available", false },
                                          { "reason", "no_match" },
                                          { "fallbackReason", "no_applicable_decoder" } } )
               .isEmpty() );
    const auto tooltip = PreviewService::tooltipHtml( { { "backend", "json_preview" },
                                                        { "available", true },
                                                        { "fallbackReason", "<unsafe>" } } );
    CHECK( tooltip.contains( "JSON preview" ) );
    CHECK( tooltip.contains( "&lt;unsafe&gt;" ) );
}

TEST_CASE( "Incomplete assembly is explicit in the manual pane", "[ui][previewdecoderui]" )
{
    PreparedPreview prepared;
    prepared.text = "0102";
    prepared.assembly
        = { { "protocol", "EHCI" }, { "state", "incomplete" }, { "reason", "more_data_required" } };
    PreviewMessageTab tab( prepared, "Auto", 1 );
    CHECK( tab.result().value( "state" ) == "incomplete" );
    CHECK_FALSE( tab.result().value( "complete" ).toBool() );
    CHECK_FALSE( tab.result().value( "available" ).toBool() );
}

TEST_CASE( "Real TShark Lua preview renders direct and mapped fields",
           "[.][previewdecoderengineui]" )
{
    REQUIRE_FALSE( qEnvironmentVariable( "CILOGG_TSHARK" ).isEmpty() );
    REQUIRE_FALSE( qEnvironmentVariable( "CILOGG_TEXT2PCAP" ).isEmpty() );
    const auto lua = qEnvironmentVariable( "CILOGG_PREVIEW_PUBLIC_LUA" );
    REQUIRE_FALSE( lua.isEmpty() );
    RestoreDecoder restore;
    RestorePreviews definitions;
    loadCarrier();
    const QVariantMap route{ { "dissector", "cilogg_md01_probe" } };
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "enabled", true },
          { "allowExternalLua", true },
          { "tshark", qEnvironmentVariable( "CILOGG_TSHARK" ) },
          { "text2pcap", qEnvironmentVariable( "CILOGG_TEXT2PCAP" ) },
          { "lua", QVariantList{ lua } },
          { "inputEncoding", "hex" },
          { "previewRoutes", QVariantMap{ { "Carrier", route } } },
          { "protocolRoutes", QVariantMap{ { "EHCI", route } } } } ) );
    PreparedPreview prepared;
    prepared.text = "01020304";
    prepared.assembly = { { "protocol", "EHCI" }, { "state", "complete" } };
    PreviewMessageTab direct( prepared, "Auto", 1 );
    direct.resize( 1100, 650 );
    direct.show();
    REQUIRE( QTest::qWaitFor( [ & ] { return !direct.result().isEmpty(); }, 15000 ) );
    INFO( direct.findChild<QLabel*>( "previewStatus" )->text().toStdString() );
    REQUIRE( direct.result().value( "available" ).toBool() );
    CHECK( direct.result().value( "backend" ) == "tshark_lua" );
    auto* tree = direct.findChild<QTreeWidget*>( "previewFields" );
    REQUIRE( tree->topLevelItemCount() > 0 );
    CHECK( tree->headerItem()->text( 3 ).contains( "decoded buffer" ) );
    QVector<QTreeWidgetItem*> ordered;
    std::function<void( QTreeWidgetItem* )> append = [ & ]( QTreeWidgetItem* parent ) {
        for ( int i = 0; i < parent->childCount(); ++i ) {
            auto* child = parent->child( i );
            ordered.push_back( child );
            append( child );
        }
    };
    append( tree->invisibleRootItem() );
    const auto fields = direct.result().value( "fields" ).toList();
    REQUIRE( ordered.size() == fields.size() );
    int repeated = 0;
    for ( int i = 0; i < ordered.size(); ++i ) {
        const auto field = fields[ i ].toMap();
        const auto columns = field.value( "columns" ).toList();
        for ( int column = 0; column < 5; ++column )
            CHECK( ordered[ i ]->text( column ) == columns[ column ].toString() );
        CHECK_FALSE( ordered[ i ]->data( 0, Qt::UserRole ).isValid() );
        if ( columns[ 0 ] == "cilogg_md01_probe.item" )
            ++repeated;
    }
    CHECK( repeated == 4 );
    direct.findChild<QComboBox*>( "previewDecoderMode" )->setCurrentIndex( 1 );
    direct.findChild<QLineEdit*>( "previewDissector" )->setText( "cilogg_md01_probe" );
    auto* encoding = direct.findChild<QComboBox*>( "previewInputEncoding" );
    encoding->setCurrentIndex( encoding->findData( "hex" ) );
    direct.findChild<QPushButton*>( "previewRun" )->click();
    REQUIRE( QTest::qWaitFor( [ & ] { return !direct.result().isEmpty(); }, 15000 ) );
    REQUIRE( direct.result().value( "available" ).toBool() );
    CHECK( direct.result().value( "backend" ) == "tshark_lua" );
    CHECK( PreviewDecoderSettings::instance()
               .configuration()
               .value( "defaultDissector" )
               .toString()
               .isEmpty() );
    const auto capture = qEnvironmentVariable( "CILOGG_PREVIEW_PANE_SCREENSHOT" );
    if ( !capture.isEmpty() )
        REQUIRE( direct.grab().save( capture ) );
    PreviewMessageTab mapped( "prefix:01020304", "Carrier", 2 );
    REQUIRE( QTest::qWaitFor( [ & ] { return !mapped.result().isEmpty(); }, 15000 ) );
    REQUIRE( mapped.result().value( "available" ).toBool() );
    CHECK( mapped.result().value( "backend" ) == "tshark_lua" );
    auto* modes = mapped.findChild<QComboBox*>( "previewDecoderMode" );
    modes->setCurrentIndex( modes->findData( "json" ) );
    mapped.findChild<QPushButton*>( "previewRun" )->click();
    REQUIRE( QTest::qWaitFor( [ & ] { return !mapped.result().isEmpty(); }, 10000 ) );
    CHECK( mapped.result().value( "backend" ) == "json_preview" );
}

TEST_CASE( "Real EHCI partial and binary capabilities render exact preview fields",
           "[.][previewehcicapabilitiesui]" )
{
    const auto script = qEnvironmentVariable( "CILOGG_EHCI_CAPABILITIES_LUA" );
    const auto fixtures = qEnvironmentVariable( "CILOGG_EHCI_CAPABILITY_FIXTURES" );
    REQUIRE_FALSE( script.isEmpty() );
    REQUIRE_FALSE( fixtures.isEmpty() );
    REQUIRE_FALSE( qEnvironmentVariable( "CILOGG_TSHARK" ).isEmpty() );
    REQUIRE_FALSE( qEnvironmentVariable( "CILOGG_TEXT2PCAP" ).isEmpty() );
    RestoreDecoder restore;
    RestorePreviews definitions;
    PreviewManager::instance().clearAll();
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "enabled", true },
          { "allowExternalLua", true },
          { "tshark", qEnvironmentVariable( "CILOGG_TSHARK" ) },
          { "text2pcap", qEnvironmentVariable( "CILOGG_TEXT2PCAP" ) },
          { "lua", QVariantList{ script } },
          { "defaultDissector", "ehci" },
          { "inputEncoding", "hex" } } ) );
    for ( const auto* name : { "ehci-partial.hex", "ehci-nul.hex",
                              "ehci-crc-in-value-partial.hex" } ) {
        INFO( name );
        QFile input( QDir( fixtures ).filePath( QString::fromLatin1( name ) ) );
        REQUIRE( input.open( QIODevice::ReadOnly ) );
        PreviewMessageTab tab( QString::fromLatin1( input.readAll() ).trimmed(), "Auto", 1 );
        tab.resize( 1150, 760 );
        tab.show();
        auto* timeout = tab.findChild<QSpinBox*>( "previewTimeoutMs" );
        REQUIRE( timeout );
        timeout->setValue( 10000 );
        tab.findChild<QPushButton*>( "previewRun" )->click();
        REQUIRE( QTest::qWaitFor( [ & ] { return !tab.result().isEmpty(); }, 15000 ) );
        const auto result = tab.result();
        INFO( tab.findChild<QLabel*>( "previewStatus" )->text().toStdString() );
        REQUIRE( result.value( "available" ).toBool() );
        CHECK( result.value( "backend" ) == "tshark_lua" );
        CHECK( result.value( "offsetSpace" ) == "engine_data_source_unresolved" );
        CHECK( result.value( "messageCompleteness" ) == "not_reported" );
        const auto fields = result.value( "fields" ).toList();
        auto* tree = tab.findChild<QTreeWidget*>( "previewFields" );
        REQUIRE( tree );
        QVector<QTreeWidgetItem*> ordered;
        for ( QTreeWidgetItemIterator item( tree ); *item; ++item )
            ordered.push_back( *item );
        REQUIRE( ordered.size() == fields.size() );
        int checksums = 0;
        bool rawNul = false;
        bool followingValue = false;
        for ( int index = 0; index < ordered.size(); ++index ) {
            const auto field = fields[ index ].toMap();
            const auto columns = field.value( "columns" ).toList();
            REQUIRE( columns.size() == 5 );
            for ( int column = 0; column < 5; ++column )
                CHECK( ordered[ index ]->text( column ) == columns[ column ].toString() );
            CHECK_FALSE( ordered[ index ]->data( 0, Qt::UserRole ).isValid() );
            const auto attributes = field.value( "attributes" ).toMap();
            const auto fieldName = attributes.value( "name" ).toString();
            if ( fieldName == "ehci.checksum.valid" )
                ++checksums;
            if ( fieldName == "ehci.map.value_raw" )
                rawNul = rawNul || attributes.value( "value" ) == "780079";
            if ( fieldName == "ehci.map.value" )
                followingValue = followingValue || columns[ 1 ] == "after";
        }
        const bool nulFixture = QString::fromLatin1( name ) == "ehci-nul.hex";
        CHECK( checksums == ( nulFixture ? 1 : 0 ) );
        if ( nulFixture ) {
            CHECK( rawNul );
            CHECK( followingValue );
        }
        CHECK_FALSE( PreviewService::tooltipHtml( result ).isEmpty() );
        const auto screenshots = qEnvironmentVariable( "CILOGG_EHCI_CAPABILITY_SCREENSHOTS" );
        if ( !screenshots.isEmpty() ) {
            REQUIRE( QDir().mkpath( screenshots ) );
            REQUIRE( tab.grab().save( QDir( screenshots ).filePath(
                QString::fromLatin1( name ) + ".png" ) ) );
        }
    }
}

#ifndef Q_OS_MACOS
TEST_CASE( "Decoder commands share trusted settings and visible menu toolbar dialog",
           "[ui][previewdecoderui][previewdecoderwindow]" )
{
    RestoreDecoder restore;
    auto session = std::make_shared<Session>();
    auto& sessions = SessionInfo::getSynced();
    const QString id = "DecoderSettingsIntegration";
    sessions.add( id );
    sessions.save();
    MainWindow window( WindowSession{ session, id, 0 } );
    auto* action = window.findChild<QAction*>( "previewDecoderSettingsAction" );
    REQUIRE( action );
    CHECK_FALSE( action->icon().isNull() );
    CHECK_FALSE( action->toolTip().isEmpty() );
    bool menu = false;
    bool toolbar = false;
    for ( auto* candidate : window.findChildren<QMenu*>() )
        menu = menu || candidate->actions().contains( action );
    for ( auto* candidate : window.findChildren<QToolBar*>() )
        toolbar = toolbar || candidate->actions().contains( action );
    CHECK( menu );
    CHECK( toolbar );
    CommanderRequest request;
    request.action = CommanderAction::SetPreviewDecoder;
    request.analysisArguments = { { "enabled", false }, { "defaultDissector", "data" } };
    auto result = window.executeCommanderRequest( request );
    REQUIRE( result.ok() );
    const auto config = result.payload.value( "configuration" );
    const auto revision = result.payload.value( "revision" );
    CHECK( result.payload.value( "status" ) == "disabled" );
    request.analysisArguments = { { "enabled", "true" } };
    CHECK_FALSE( window.executeCommanderRequest( request ).ok() );
    request.action = CommanderAction::GetPreviewDecoder;
    request.analysisArguments.clear();
    result = window.executeCommanderRequest( request );
    CHECK( result.payload.value( "configuration" ) == config );
    CHECK( result.payload.value( "revision" ) == revision );
    request.action = CommanderAction::ShowPreviewDecoderSettings;
    REQUIRE( window.executeCommanderRequest( request ).ok() );
    auto* dialog
        = window.findChild<PreviewDecoderSettingsDialog*>( "previewDecoderSettingsDialog" );
    REQUIRE( dialog );
    CHECK( dialog->isVisible() );
    CHECK_FALSE( dialog->isModal() );
    CHECK( window.executeCommanderRequest( request ).ok() );
    CHECK( window.findChildren<PreviewDecoderSettingsDialog*>().size() == 1 );
    dialog->hide();
    request.action = CommanderAction::PreviewMessage;
    for ( const auto& args :
          { QVariantMap{ { "text", "0102" }, { "decoder", true } },
            QVariantMap{ { "text", "0102" }, { "inputEncoding", "HEX" } },
            QVariantMap{ { "text", "0102" }, { "dissector", "data\n" } },
            QVariantMap{ { "text", "0102" }, { "decoder", "json" }, { "dissector", "data" } },
            QVariantMap{ { "text", "0102" }, { "timeoutMs", true } },
            QVariantMap{ { "text", "0102" }, { "lua", QVariantList{} } },
            QVariantMap{ { "text", "0102" }, { "requestRevision", 2 } } } ) {
        request.analysisArguments = args;
        CHECK( window.executeCommanderRequest( request ).code
               == CommanderResultCode::InvalidRequest );
    }
    request.analysisArguments = { { "text", "0102" },
                                  { "decoder", "tshark" },
                                  { "requestRevision", "9007199254740993" } };
    result = window.executeCommanderRequest( request );
    CHECK( result.code == CommanderResultCode::ExecutionFailed );
    CHECK( result.payload.value( "reason" ) == "decoder_disabled" );
    CHECK( result.payload.value( "requestRevision" ) == "9007199254740993" );
    request.analysisArguments
        = { { "text", QString( 70000, QChar( '\n' ) ) }, { "decoder", "json" } };
    result = window.executeCommanderRequest( request );
    CHECK( result.code == CommanderResultCode::ExecutionFailed );
    CHECK( result.payload.value( "reason" ) == "input_limit" );
    CHECK( result.payload.value( "inputTextOmitted" ).toBool() );
    CHECK_FALSE( result.payload.contains( "inputText" ) );
    CHECK( QJsonDocument::fromVariant( result.payload ).toJson( QJsonDocument::Compact ).size()
           < 4096 );
}
#endif

TEST_CASE( "Decoder settings use structured controls", "[ui][previewdecoderui]" )
{
    PreviewDecoderSettingsDialog dialog;
    CHECK_FALSE( dialog.isModal() );
    CHECK( dialog.findChild<QWidget*>( "decoderEnabled" ) );
    CHECK( dialog.findChild<QWidget*>( "decoderAllowExternalLua" ) );
    CHECK( dialog.findChild<QWidget*>( "decoderPreviewRoutes" ) );
    CHECK( dialog.findChild<QWidget*>( "decoderProtocolRoutes" ) );
}

TEST_CASE( "Automatic assembly route forwards the visible budget across decoder modes",
           "[ui][previewdecoderui][previewbudget]" )
{
    RestoreDecoder restore;
    RestorePreviews definitions;
    const auto savedPython = qgetenv( "CILOGG_SCRIPT_PYTHON" );
    const auto savedMode = qgetenv( "CILOGG_PREVIEW_FIXTURE_MODE" );
    const auto savedPid = qgetenv( "CILOGG_PREVIEW_FIXTURE_PID" );
    struct RestoreEnv {
        QByteArray python, mode, pid;
        ~RestoreEnv()
        {
            for ( const auto& item : { qMakePair( "CILOGG_SCRIPT_PYTHON", python ),
                                       qMakePair( "CILOGG_PREVIEW_FIXTURE_MODE", mode ),
                                       qMakePair( "CILOGG_PREVIEW_FIXTURE_PID", pid ) } ) {
                if ( item.second.isNull() )
                    qunsetenv( item.first );
                else
                    qputenv( item.first, item.second );
            }
        }
    } environment{ savedPython, savedMode, savedPid };
    const auto fixture = QString::fromUtf8( PREVIEW_DECODER_FIXTURE_PATH );
    REQUIRE( QFile::exists( fixture ) );
    qputenv( "CILOGG_SCRIPT_PYTHON", fixture.toUtf8() );
    qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "budget" );
    qputenv( "CILOGG_PREVIEW_FIXTURE_PID",
             QByteArray::number( QCoreApplication::applicationPid() ) );
    PreviewManager::instance().clearAll();
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "enabled", true },
          { "tshark", QCoreApplication::applicationFilePath() },
          { "text2pcap", QCoreApplication::applicationFilePath() },
          { "protocolRoutes",
            QVariantMap{ { "EHCI", QVariantMap{ { "dissector", "data" },
                                                { "inputEncoding", "hex" } } } } } } ) );
    PreparedPreview prepared;
    prepared.text = "01020304";
    prepared.assembly = { { "protocol", "EHCI" }, { "state", "complete" } };
    PreviewMessageTab tab( prepared, "Auto", 1 );
    auto* mode = tab.findChild<QComboBox*>( "previewDecoderMode" );
    auto* timeout = tab.findChild<QSpinBox*>( "previewTimeoutMs" );
    REQUIRE( mode );
    REQUIRE( timeout );
    CHECK( timeout->value() == 3000 );
    CHECK( timeout->maximum() == 10000 );
    CHECK( timeout->isEnabled() );
    mode->setCurrentIndex( mode->findData( "tshark" ) );
    timeout->setValue( 10000 );
    mode->setCurrentIndex( mode->findData( "json" ) );
    CHECK( timeout->isEnabled() );
    CHECK( timeout->value() == 10000 );
    mode->setCurrentIndex( mode->findData( "auto" ) );
    CHECK( timeout->isEnabled() );
    CHECK_FALSE( tab.findChild<QLineEdit*>( "previewDissector" )->isEnabled() );
    CHECK_FALSE( tab.findChild<QComboBox*>( "previewInputEncoding" )->isEnabled() );
    tab.findChild<QPushButton*>( "previewRun" )->click();
    REQUIRE( QTest::qWaitFor( [ & ] { return !tab.result().isEmpty(); }, 10000 ) );
    INFO( tab.result().value( "reason" ).toString().toStdString() );
    REQUIRE( tab.result().value( "available" ).toBool() );
    CHECK( tab.result().value( "backend" ) == "tshark_lua" );
    CHECK( tab.result().value( "assembly" ).toMap().value( "protocol" ) == "EHCI" );
    CHECK_FALSE( tab.result().contains( "fallbackReason" ) );
    const auto fields = tab.result().value( "fields" ).toList();
    REQUIRE( fields.size() == 1 );
    const auto forwarded = fields.front().toMap().value( "columns" ).toList().at( 1 ).toInt();
    // The worker receives the displayed total minus selection time, never the old 3000.
    CHECK( forwarded > 3000 );
    CHECK( forwarded <= timeout->value() );
    CHECK( forwarded + tab.result().value( "elapsedMs" ).toLongLong() >= timeout->value() );
}

TEST_CASE( "The preview pane's result limit reaches the worker and a cut-off names its limit",
           "[ui][previewdecoderui]" )
{
    RestoreDecoder restore;
    RestorePreviews definitions;
    struct RestoreEnv {
        QByteArray python = qgetenv( "CILOGG_SCRIPT_PYTHON" ),
                   mode = qgetenv( "CILOGG_PREVIEW_FIXTURE_MODE" ),
                   pid = qgetenv( "CILOGG_PREVIEW_FIXTURE_PID" );
        ~RestoreEnv()
        {
            for ( const auto& item : { qMakePair( "CILOGG_SCRIPT_PYTHON", python ),
                                       qMakePair( "CILOGG_PREVIEW_FIXTURE_MODE", mode ),
                                       qMakePair( "CILOGG_PREVIEW_FIXTURE_PID", pid ) } ) {
                if ( item.second.isNull() )
                    qunsetenv( item.first );
                else
                    qputenv( item.first, item.second );
            }
        }
    } environment;
    qputenv( "CILOGG_SCRIPT_PYTHON", QByteArray( PREVIEW_DECODER_FIXTURE_PATH ) );
    qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "result_limit" );
    qputenv( "CILOGG_PREVIEW_FIXTURE_PID",
             QByteArray::number( QCoreApplication::applicationPid() ) );
    PreviewManager::instance().clearAll();
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "enabled", true },
          { "tshark", QCoreApplication::applicationFilePath() },
          { "text2pcap", QCoreApplication::applicationFilePath() },
          { "protocolRoutes",
            QVariantMap{ { "EHCI", QVariantMap{ { "dissector", "data" },
                                                { "inputEncoding", "hex" } } } } } } ) );
    PreparedPreview prepared;
    prepared.text = "01020304";
    prepared.assembly = { { "protocol", "EHCI" }, { "state", "complete" } };
    PreviewMessageTab tab( prepared, "Auto", 1 );
    auto* limit = tab.findChild<QSpinBox*>( "previewResultLimitKiB" );
    REQUIRE( limit );
    CHECK( limit->value() == 1024 );
    CHECK( limit->minimum() == 128 );
    CHECK( limit->maximum() == 4096 );
    // Issue #183: raising the limit for one run reaches the worker.
    limit->setValue( 2048 );
    tab.findChild<QPushButton*>( "previewRun" )->click();
    REQUIRE( QTest::qWaitFor( [ & ] { return !tab.result().isEmpty(); }, 10000 ) );
    INFO( tab.result().value( "reason" ).toString().toStdString() );
    REQUIRE( tab.result().value( "available" ).toBool() );
    CHECK( tab.result().value( "fields" ).toList().value( 0 ).toMap().value( "columns" ).toList()
               .value( 1 )
           == "2097152" );
    // A cut-off result's status names the limit and how much was shown.
    qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "limited_bytes" );
    TsharkPreviewClient::instance().reset();
    tab.findChild<QPushButton*>( "previewRun" )->click();
    REQUIRE( QTest::qWaitFor(
        [ & ] { return tab.result().value( "limited" ).toBool(); }, 10000 ) );
    CHECK( tab.findChild<QLabel*>( "previewStatus" )->text().contains( "1 of 769 rows" ) );
    TsharkPreviewClient::instance().reset();
}

TEST_CASE( "The preview pane shows Lua display text and the whole Name, Value and Raw as tooltips",
           "[ui][previewdecoderui]" )
{
    RestoreDecoder restore;
    RestorePreviews definitions;
    struct RestoreEnv {
        QByteArray python = qgetenv( "CILOGG_SCRIPT_PYTHON" ),
                   mode = qgetenv( "CILOGG_PREVIEW_FIXTURE_MODE" ),
                   pid = qgetenv( "CILOGG_PREVIEW_FIXTURE_PID" );
        ~RestoreEnv()
        {
            for ( const auto& item : { qMakePair( "CILOGG_SCRIPT_PYTHON", python ),
                                       qMakePair( "CILOGG_PREVIEW_FIXTURE_MODE", mode ),
                                       qMakePair( "CILOGG_PREVIEW_FIXTURE_PID", pid ) } ) {
                if ( item.second.isNull() )
                    qunsetenv( item.first );
                else
                    qputenv( item.first, item.second );
            }
        }
    } environment;
    qputenv( "CILOGG_SCRIPT_PYTHON", QByteArray( PREVIEW_DECODER_FIXTURE_PATH ) );
    qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "display" );
    qputenv( "CILOGG_PREVIEW_FIXTURE_PID",
             QByteArray::number( QCoreApplication::applicationPid() ) );
    PreviewManager::instance().clearAll();
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "enabled", true },
          { "tshark", QCoreApplication::applicationFilePath() },
          { "text2pcap", QCoreApplication::applicationFilePath() },
          { "protocolRoutes",
            QVariantMap{ { "EHCI", QVariantMap{ { "dissector", "data" },
                                                { "inputEncoding", "hex" } } } } } } ) );
    PreparedPreview prepared;
    prepared.text = "01020304";
    prepared.assembly = { { "protocol", "EHCI" }, { "state", "complete" } };
    PreviewMessageTab tab( prepared, "Auto", 1 );
    tab.findChild<QPushButton*>( "previewRun" )->click();
    REQUIRE( QTest::qWaitFor( [ & ] { return !tab.result().isEmpty(); }, 10000 ) );
    INFO( tab.result().value( "reason" ).toString().toStdString() );
    REQUIRE( tab.result().value( "available" ).toBool() );
    auto* tree = tab.findChild<QTreeWidget*>( "previewFields" );
    REQUIRE( tree->topLevelItemCount() == 2 );
    auto* header = tree->topLevelItem( 0 );
    REQUIRE( header->childCount() == 3 );
    auto* status = header->child( 0 );
    // Issue #181: the label of a text-only subtree, and a value string's text.
    CHECK( header->text( 0 ) == "Header: two bytes" );
    CHECK( status->text( 0 ) == "probe.status" );
    CHECK( status->text( 1 ) == "Battery OK (0)" );
    CHECK( status->text( 2 ) == "00" );
    // The whole text first, then the item's attributes; an empty cell keeps the attributes.
    CHECK( header->toolTip( 0 ).contains( "Header: two bytes" ) );
    CHECK( status->toolTip( 1 ).startsWith( "<p" ) );
    CHECK( status->toolTip( 1 ).contains( "Battery OK (0)" ) );
    CHECK( status->toolTip( 1 ).contains( "showname" ) );
    CHECK( header->toolTip( 1 ).startsWith( "<pre>" ) );
    // Pos and Size are short numbers: their tooltip is the attributes alone.
    CHECK( status->toolTip( 3 ).startsWith( "<pre>" ) );
    CHECK( status->toolTip( 4 ).startsWith( "<pre>" ) );
}

TEST_CASE( "The previewer uses a route's budget and remembers the one set for the route",
           "[ui][previewdecoderui][issue291]" )
{
    RestoreDecoder restore;
    RestorePreviews definitions;
    struct RestoreState {
        QByteArray python = qgetenv( "CILOGG_SCRIPT_PYTHON" ),
                   mode = qgetenv( "CILOGG_PREVIEW_FIXTURE_MODE" ),
                   pid = qgetenv( "CILOGG_PREVIEW_FIXTURE_PID" );
        QVariantMap remembered = PreviewMessageTab::rememberedBudgets();
        ~RestoreState()
        {
            PreviewMessageTab::setRememberedBudgets( remembered );
            for ( const auto& item : { qMakePair( "CILOGG_SCRIPT_PYTHON", python ),
                                       qMakePair( "CILOGG_PREVIEW_FIXTURE_MODE", mode ),
                                       qMakePair( "CILOGG_PREVIEW_FIXTURE_PID", pid ) } ) {
                if ( item.second.isNull() )
                    qunsetenv( item.first );
                else
                    qputenv( item.first, item.second );
            }
        }
    } state;
    PreviewMessageTab::setRememberedBudgets( {} );
    qputenv( "CILOGG_SCRIPT_PYTHON", QByteArray( PREVIEW_DECODER_FIXTURE_PATH ) );
    qputenv( "CILOGG_PREVIEW_FIXTURE_MODE", "budget" );
    qputenv( "CILOGG_PREVIEW_FIXTURE_PID",
             QByteArray::number( QCoreApplication::applicationPid() ) );
    PreviewManager::instance().clearAll();
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "enabled", true },
          { "tshark", QCoreApplication::applicationFilePath() },
          { "text2pcap", QCoreApplication::applicationFilePath() },
          { "protocolRoutes",
            QVariantMap{ { "EHCI", QVariantMap{ { "dissector", "data" },
                                                { "inputEncoding", "hex" },
                                                { "timeoutMs", 7000 } } } } } } ) );
    PreparedPreview prepared;
    prepared.text = "01020304";
    prepared.assembly = { { "protocol", "EHCI" }, { "state", "complete" } };
    const auto runIn = []( PreviewMessageTab& tab ) {
        tab.findChild<QPushButton*>( "previewRun" )->click();
        REQUIRE( QTest::qWaitFor( [ & ] { return !tab.result().isEmpty(); }, 15000 ) );
        INFO( QJsonDocument::fromVariant( tab.result() )
                  .toJson( QJsonDocument::Compact )
                  .toStdString() );
        REQUIRE( tab.result().value( "backend" ) == "tshark_lua" );
        return tab.result();
    };
    const auto forwarded = []( const QVariantMap& result ) {
        return result.value( "fields" )
            .toList()
            .value( 0 )
            .toMap()
            .value( "columns" )
            .toList()
            .value( 1 )
            .toInt();
    };
    {
        PreviewMessageTab tab( prepared, "Auto", 1 );
        auto* timeout = tab.findChild<QSpinBox*>( "previewTimeoutMs" );
        REQUIRE( timeout );
        // Untouched, the route's timeout applies, and the spin box shows it.
        auto result = runIn( tab );
        CHECK( result.value( "budget" ).toMap().value( "source" ) == "route" );
        // The route's budget less the selection reaches the worker (not 3000 less it).
        CHECK( forwarded( result ) <= 7000 );
        CHECK( forwarded( result ) + result.value( "elapsedMs" ).toLongLong() >= 7000 );
        CHECK( timeout->value() == 7000 );
        CHECK( PreviewMessageTab::rememberedBudgets().isEmpty() );
        // A value the user sets is used as it is and remembered for the route.
        timeout->setValue( 5000 );
        result = runIn( tab );
        CHECK( result.value( "budget" ).toMap().value( "source" ) == "request" );
        CHECK( forwarded( result ) <= 5000 );
        CHECK( PreviewMessageTab::rememberedBudgets()
                   .value( "protocol:EHCI" )
                   .toMap()
                   .value( "timeoutMs" )
               == 5000 );
    }
    // A new previewer (as after a restart: the value is in the settings) starts the route from it.
    PreviewMessageTab again( prepared, "Auto", 2 );
    auto* timeout = again.findChild<QSpinBox*>( "previewTimeoutMs" );
    REQUIRE( timeout );
    const auto result = runIn( again );
    CHECK( result.value( "budget" ).toMap().value( "source" ) == "remembered" );
    CHECK( result.value( "budget" ).toMap().value( "timeoutMs" ) == 5000 );
    CHECK( forwarded( result ) <= 5000 );
    CHECK( forwarded( result ) + result.value( "elapsedMs" ).toLongLong() >= 5000 );
    CHECK( timeout->value() == 5000 );
}

TEST_CASE( "Route budgets are edited in their own columns and checked on Apply",
           "[ui][previewdecoderui][issue291]" )
{
    RestoreDecoder restore;
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "previewRoutes", QVariantMap{ { "Carrier", QVariantMap{ { "dissector", "data" } } } } },
          { "protocolRoutes",
            QVariantMap{ { "EHCI", QVariantMap{ { "dissector", "data" },
                                                { "timeoutMs", 8000 } } } } } } ) );
    const auto header = []( QTableWidget* table, int column ) {
        return table->horizontalHeaderItem( column )->text();
    };
    {
        PreviewDecoderSettingsDialog dialog;
        auto* previews = dialog.findChild<QTableWidget*>( "decoderPreviewRoutes" );
        auto* protocols = dialog.findChild<QTableWidget*>( "decoderProtocolRoutes" );
        auto* status = dialog.findChild<QLabel*>( "decoderValidationError" );
        auto* buttons = dialog.findChild<QDialogButtonBox*>();
        REQUIRE( previews );
        REQUIRE( protocols );
        REQUIRE( status );
        REQUIRE( buttons );
        REQUIRE( previews->columnCount() == 5 );
        REQUIRE( protocols->columnCount() == 6 );
        CHECK( header( previews, 3 ) == "Timeout (ms)" );
        CHECK( header( previews, 4 ) == "Max size (KiB)" );
        CHECK( header( protocols, 4 ) == "Timeout (ms)" );
        CHECK( header( protocols, 5 ) == "Max size (KiB)" );
        // The saved budget is shown; an empty cell is the default.
        CHECK( protocols->item( 0, 4 )->text() == "8000" );
        CHECK( protocols->item( 0, 5 )->text().isEmpty() );
        CHECK( previews->item( 0, 3 )->text().isEmpty() );
        // A value out of range is refused with a message, and nothing is saved.
        previews->item( 0, 3 )->setText( "50" );
        buttons->button( QDialogButtonBox::Apply )->click();
        CHECK( status->text().contains( "Route Carrier: Timeout (ms) must be 100 to 10000" ) );
        CHECK_FALSE( PreviewDecoderSettings::instance()
                         .configuration()
                         .value( "previewRoutes" )
                         .toMap()
                         .value( "Carrier" )
                         .toMap()
                         .contains( "timeoutMs" ) );
        previews->item( 0, 3 )->setText( "6000" );
        previews->item( 0, 4 )->setText( "2048" );
        protocols->item( 0, 4 )->setText( "" );
        buttons->button( QDialogButtonBox::Apply )->click();
        CHECK( status->text() == "Settings applied." );
    }
    const auto saved = PreviewDecoderSettings::instance().configuration();
    const auto carrier = saved.value( "previewRoutes" ).toMap().value( "Carrier" ).toMap();
    CHECK( carrier.value( "timeoutMs" ) == 6000 );
    CHECK( carrier.value( "resultLimitKiB" ) == 2048 );
    CHECK_FALSE(
        saved.value( "protocolRoutes" ).toMap().value( "EHCI" ).toMap().contains( "timeoutMs" ) );
    // Opened again, the dialog shows what was saved.
    PreviewDecoderSettingsDialog reopened;
    auto* reopenedPreviews = reopened.findChild<QTableWidget*>( "decoderPreviewRoutes" );
    REQUIRE( reopenedPreviews );
    CHECK( reopenedPreviews->item( 0, 3 )->text() == "6000" );
    CHECK( reopenedPreviews->item( 0, 4 )->text() == "2048" );
}
