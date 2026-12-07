// SPDX-License-Identifier: GPL-3.0-or-later
// Issue #180: the TShark / Lua preview decoder settings offer the known route values (previews,
// assembled protocols, Lua dissectors, pack Python decoders, TShark protocols) and warn on Apply
// about a dissector nothing declares. The Lua here is synthetic: no real protocol is described.
#include <catch2/catch.hpp>

#include <QAbstractItemView>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QScreen>
#include <QTest>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QStyle>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTemporaryFile>

#include "previewconfigparser.h"
#include "previewdecodersettings.h"
#include "previewdecodersettingsdialog.h"
#include "previewmanager.h"
#include "previewrepository.h"
#include "previewroutechoices.h"

namespace {
constexpr auto SyntheticLua = R"lua(-- Proto("line_comment", "not a declaration")
--[[ Proto("block_comment", "not a declaration") ]]
--[==[ Proto("level_comment", "not a declaration")
]] still inside ]==]
local alpha = Proto("Alpha", "Alpha protocol")
local beta = Proto ( 'beta_x' , "Beta protocol" )
local gamma = Proto.new("gamma.v2", 'Gamma protocol')
local quoted = "Proto('in_string', \"not a declaration\")"
local long = [[ Proto("in_long_string", "not a declaration") ]]
local again = Proto("alpha", "the same dissector again")
local spaced = Proto("bad name", "not a valid dissector name")
local other = MyProto("my_proto_call", "another function")
local field = tools.Proto("field_call", "a table field")
)lua";

// Restores the decoder settings, the pack contributions and the previews a test changes.
struct RestoreState {
    QVariantMap configuration = PreviewDecoderSettings::instance().configuration();
    PreviewDecoderPacks packs = PreviewDecoderSettings::instance().packs();
    QByteArray previews = PreviewRepository::serialize( PreviewManager::instance().all(),
                                                        PreviewManager::instance().blocks() );
    ~RestoreState()
    {
        PreviewDecoderSettings::instance().setConfiguration( configuration );
        PreviewDecoderSettings::instance().setPacks( packs );
        auto& manager = PreviewManager::instance();
        manager.setPackPreviews( {} );
        manager.clearAll();
        QTemporaryFile file;
        if ( file.open() && file.write( previews ) == previews.size() && file.flush() )
            manager.importFromFile( file.fileName() );
    }
};

QString writeFile( const QTemporaryDir& dir, const QString& name, const QByteArray& body )
{
    const auto path = dir.filePath( name );
    QFile file( path );
    REQUIRE( file.open( QIODevice::WriteOnly ) );
    REQUIRE( file.write( body ) == body.size() );
    return path;
}

QByteArray previewsJson( const QString& name )
{
    return QStringLiteral(
               R"({"version":1,"previews":[{"name":"%1","regex":"^x:(?<b>.*)$",)"
               R"("bufferCapture":"b","type":"hexString",)"
               R"("fields":[{"name":"Byte","type":"uint8","offset":0}]}]})" )
        .arg( name )
        .toUtf8();
}

QStringList items( const QComboBox* combo )
{
    QStringList result;
    for ( int i = 0; i < combo->count(); ++i )
        result << combo->itemText( i );
    return result;
}

// Opens the cell's editor and returns its drop-down.
QComboBox* editor( QTableWidget* table, int row, int column )
{
    table->setCurrentCell( row, column );
    auto* item = table->item( row, column );
    REQUIRE( item );
    const auto index = table->model()->index( row, column );
    if ( !table->indexWidget( index ) )
        table->editItem( item );
    auto* combo = qobject_cast<QComboBox*>( table->indexWidget( index ) );
    REQUIRE( combo );
    CHECK( combo->objectName() == "decoderRouteEditor" );
    return combo;
}

// Writes `text` into the cell through its editor, as picking or typing a value does.
void commit( QTableWidget* table, int row, int column, const QString& text )
{
    auto* combo = editor( table, row, column );
    combo->setCurrentText( text );
    const auto index = table->model()->index( row, column );
    table->itemDelegate()->setModelData( combo, table->model(), index );
    table->closePersistentEditor( table->item( row, column ) );
}
} // namespace

TEST_CASE( "Lua Proto declarations give the dissector names", "[previewroutes]" )
{
    SECTION( "declarations in either quote style, Proto.new, without comments and strings" )
    {
        CHECK( previewroutes::luaProtoNames( QString::fromUtf8( SyntheticLua ) )
               == QStringList{ "alpha", "beta_x", "gamma.v2" } );
    }
    SECTION( "several declarations on one line and an unterminated string" )
    {
        CHECK( previewroutes::luaProtoNames(
                   "local a, b = Proto(\"one\", \"1\"), Proto('two', '2') local c = \"x" )
               == QStringList{ "one", "two" } );
    }
    SECTION( "escapes in the name, as Lua reads them" )
    {
        CHECK( previewroutes::luaProtoNames( "local a = Proto(\"foo\\x2ebar\", \"x\")\n"
                                             "local b = Proto('a\\098c', 'x')\n"
                                             "local c = Proto(\"q\\u{72}s\", 'x')\n"
                                             "local d = Proto(\"bad\\q\", 'x')\n"
                                             "local e = Proto(\"z\\z   .name\", 'x')\n" )
               == QStringList{ "foo.bar", "abc", "qrs", "z.name" } );
    }
    SECTION( "thousands of declarations, in order and once each" )
    {
        QString source;
        QStringList expected;
        for ( int i = 0; i < 5000; ++i ) {
            source += QStringLiteral( "local p%1 = Proto('proto_%1', 'x')\n" ).arg( i );
            expected << QStringLiteral( "proto_%1" ).arg( i );
        }
        source += QStringLiteral( "local again = Proto('proto_7', 'x')\n" );
        CHECK( previewroutes::luaProtoNames( source ) == expected );
    }
    SECTION( "carriage returns end lines" )
    {
        CHECK( previewroutes::luaProtoNames(
                   "-- a comment\rlocal p = Proto('cr_only', 'x')\r"
                   "local s = 'unterminated\rlocal q = Proto(\"after_cr\", 'y')\r" )
               == QStringList{ "cr_only", "after_cr" } );
    }
    SECTION( "comments between the declaration's tokens" )
    {
        CHECK( previewroutes::luaProtoNames(
                   "local p = Proto( -- the name\n  \"foo\", \"Foo\")\n"
                   "local q = Proto --[[ a ]] . --[==[ b ]==] new ( 'bar', 'Bar' )" )
               == QStringList{ "foo", "bar" } );
    }
    SECTION( "strings continued on the next line" )
    {
        // A backslash before a Windows line end, and `\z`, continue a short string.
        CHECK( previewroutes::luaProtoNames(
                   "local s = \"a\\\r\nProto('in_crlf', 'x')\" local p = Proto('real', 'x')" )
               == QStringList{ "real" } );
        CHECK( previewroutes::luaProtoNames(
                   "local s = 'a\\z\r\n   Proto(\"in_z\", \"x\")' local p = Proto('real2', 'x')" )
               == QStringList{ "real2" } );
    }
    SECTION( "nothing declared" )
    {
        CHECK( previewroutes::luaProtoNames( "print(\"hello\")" ).isEmpty() );
        CHECK( previewroutes::luaProtoNames( "Proto(name, \"desc\")" ).isEmpty() );
    }
    SECTION( "a file, and a file that cannot be read" )
    {
        QTemporaryDir dir;
        REQUIRE( dir.isValid() );
        const auto path = writeFile( dir, "synthetic.lua", SyntheticLua );
        CHECK( previewroutes::luaProtoNamesInFile( path )
               == QStringList{ "alpha", "beta_x", "gamma.v2" } );
        CHECK( previewroutes::luaProtoNamesInFile( dir.filePath( "missing.lua" ) ).isEmpty() );
    }
}

TEST_CASE( "Collected Lua names follow the file's changes", "[previewroutes]" )
{
    // The names are read once per version of a file (path, size and time), not on each collect.
    QTemporaryDir dir;
    REQUIRE( dir.isValid() );
    const auto path = writeFile( dir, "changing.lua", "local a = Proto('first', 'x')\n" );
    // The selected files come first, before any enabled pack's.
    const auto names = [ & ] { return previewroutes::collect( { path } ).lua.front().names; };
    CHECK( names() == QStringList{ "first" } );
    CHECK( names() == QStringList{ "first" } );
    writeFile( dir, "changing.lua",
               "local a = Proto('second', 'x')\nlocal b = Proto('third_one', 'y')\n" );
    CHECK( names() == QStringList{ "second", "third_one" } );

    // An edit that keeps the size and, within the file system's time granularity, the time:
    // forgetting the read names (the dialog does on opening and on a settings change) reads it.
    const auto modified = QFileInfo( path ).lastModified();
    writeFile( dir, "changing.lua",
               "local a = Proto('fourth', 'x')\nlocal b = Proto('fifth_one', 'y')\n" );
    {
        QFile file( path );
        REQUIRE( file.open( QIODevice::ReadWrite ) );
        REQUIRE( file.setFileTime( modified, QFileDevice::FileModificationTime ) );
    }
    REQUIRE( QFileInfo( path ).lastModified() == modified );
    previewroutes::forgetLuaNames();
    CHECK( names() == QStringList{ "fourth", "fifth_one" } );
}

TEST_CASE( "TShark's folders prove the plugin isolation", "[previewroutes]" )
{
    const auto root = QDir::cleanPath( QDir::tempPath() + QStringLiteral( "/isolation-root" ) );
    const auto native = QDir::toNativeSeparators( root );
    const auto folders = [ & ]( const QString& globalLua ) {
        return QStringLiteral( "Temp:\t/tmp\n"
                               "Personal configuration:\t%1/config\n"
                               "Personal Plugins:\t%1/config/plugins/4.6\n"
                               "Global Plugins:\t%1/plugins/4.6\n"
                               "Personal Lua Plugins:\t%1/config/plugins\n"
                               "Global Lua Plugins:\t%2\n" )
            .arg( native, globalLua )
            .toUtf8();
    };
    // The native separator: a backslash names a folder only on Windows.
    CHECK( previewroutes::tsharkFoldersIsolated(
        folders( native + QDir::separator() + QStringLiteral( "plugins" ) ), root ) );
    CHECK( previewroutes::tsharkFoldersIsolated( folders( root + QStringLiteral( "/plugins" ) ),
                                                 root ) );
    // Outside the root, through `..`, or a sibling that only shares the root's name.
    CHECK_FALSE( previewroutes::tsharkFoldersIsolated(
        folders( QStringLiteral( "/usr/lib/wireshark/plugins" ) ), root ) );
    CHECK_FALSE( previewroutes::tsharkFoldersIsolated(
        folders( root + QStringLiteral( "/../plugins" ) ), root ) );
    CHECK_FALSE( previewroutes::tsharkFoldersIsolated(
        folders( root + QStringLiteral( "-other/plugins" ) ), root ) );
    // A folder TShark does not report.
    CHECK_FALSE( previewroutes::tsharkFoldersIsolated(
        QStringLiteral( "Personal configuration:\t%1/config\n" ).arg( native ).toUtf8(), root ) );
}

TEST_CASE( "TShark's protocol list gives its filter names", "[previewroutes]" )
{
    const QByteArray output = "Data\tData\tdata\tT\tT\tF\r\n"
                              "JavaScript Object Notation\tJSON\tjson\tT\tT\tT\n"
                              "29West Protocol\t29West\t29west\tT\tT\tT\n"
                              "a line without tabs\n"
                              "Lua Dissection\tLua Dissection\t_ws.lua\tT\tT\tT\n";
    // Names the settings could not take (a leading digit or underscore) are left out.
    CHECK( previewroutes::tsharkProtocolNames( output ) == QStringList{ "data", "json" } );
    CHECK( previewroutes::tsharkProtocolNames( {} ).isEmpty() );
}

TEST_CASE( "Apply warns about dissectors nothing declares", "[previewroutes]" )
{
    previewroutes::Choices choices;
    choices.lua = { { "C:/lua/my_proto.lua", { "my_proto" }, {} },
                    { "C:/lua/other_file.lua", { "other", "other_extra" }, {} },
                    // Declares its name through a variable: nothing to read.
                    { "C:/lua/dynamic.lua", {}, {} } };
    choices.python = { "python:org.example.alpha/summary" };
    choices.pythonModules = { "python:org.example.alpha/summary" };
    choices.tshark = { "data", "json" };
    choices.tsharkLoaded = true;
    QVariantMap configuration{
        { "defaultDissector", "data" },
        { "previewRoutes",
          QVariantMap{ { "Declared", QVariantMap{ { "dissector", "my_proto" } } },
                       { "File name", QVariantMap{ { "dissector", "my_proto.lua" } } },
                       { "Other file", QVariantMap{ { "dissector", "OTHER_FILE.LUA" } } },
                       { "Dynamic file", QVariantMap{ { "dissector", "dynamic.lua" } } },
                       { "Upper case", QVariantMap{ { "dissector", "MY_PROTO" } } },
                       { "TShark", QVariantMap{ { "dissector", "json" } } },
                       { "Unknown", QVariantMap{ { "dissector", "nowhere" } } },
                       { "Python", QVariantMap{ { "python", "org.example.alpha/summary" } } },
                       { "Gone", QVariantMap{ { "python", "org.example.alpha/missing" } } } } },
        { "protocolRoutes",
          QVariantMap{ { "EHCI", QVariantMap{ { "dissector", "stale.lua" } } } } } };

    const auto warnings = previewroutes::check( configuration, choices );
    QMap<QString, previewroutes::Warning> byName;
    for ( const auto& warning : warnings )
        byName.insert( warning.name, warning );
    CHECK( byName.keys()
           == QStringList{ "MY_PROTO", "OTHER_FILE.LUA", "dynamic.lua", "my_proto.lua", "nowhere",
                           "org.example.alpha/missing", "stale.lua" } );

    const auto file = byName.value( "my_proto.lua" );
    CHECK( file.suggestion == "my_proto" );
    CHECK( file.field.contains( "File name" ) );
    CHECK( file.text.contains( "looks like a file name" ) );
    CHECK( file.text.contains( "registers `my_proto`" ) );
    // A file that declares several dissectors suggests its first and names them all.
    const auto other = byName.value( "OTHER_FILE.LUA" );
    CHECK( other.suggestion == "other" );
    CHECK( other.text.contains( "`other`, `other_extra`" ) );
    // The selected file's name, but no declaration could be read from it.
    const auto dynamic = byName.value( "dynamic.lua" );
    CHECK( dynamic.suggestion.isEmpty() );
    CHECK( dynamic.text.contains( "looks like a file name" ) );
    CHECK( dynamic.text.contains( "Proto(\"<name>\", ...)" ) );
    CHECK( byName.value( "MY_PROTO" ).suggestion == "my_proto" );
    CHECK( byName.value( "MY_PROTO" ).text.contains( "lower case" ) );
    CHECK( byName.value( "nowhere" ).suggestion.isEmpty() );
    CHECK( byName.value( "nowhere" ).text.contains( "TShark does not list it" ) );
    CHECK( byName.value( "nowhere" ).text.contains( "may still be a dissector name" ) );
    CHECK( byName.value( "stale.lua" ).suggestion.isEmpty() );
    CHECK( byName.value( "stale.lua" ).field.contains( "EHCI" ) );
    CHECK( byName.value( "stale.lua" ).text.contains( "looks like a file name" ) );
    CHECK( byName.value( "org.example.alpha/missing" ).text.contains( "no enabled pack" ) );

    SECTION( "without TShark's list a dissector only Lua could declare is reported as unchecked" )
    {
        choices.tshark.clear();
        choices.tsharkLoaded = false;
        const auto unchecked = previewroutes::check( configuration, choices );
        bool data = false;
        for ( const auto& warning : unchecked ) {
            if ( warning.name == "data" ) {
                data = true;
                CHECK( warning.text.contains( "TShark's protocol list is not loaded" ) );
                CHECK( warning.suggestion.isEmpty() );
            }
        }
        CHECK( data );
        // Why the list is missing is part of the warning.
        choices.tsharkFailure = "timed out";
        bool reason = false;
        for ( const auto& warning : previewroutes::check( configuration, choices ) )
            reason = reason || ( warning.name == "data" && warning.text.contains( "(timed out)" ) );
        CHECK( reason );
    }
    SECTION( "while TShark's list loads, only what it cannot settle is reported" )
    {
        choices.tshark.clear();
        choices.tsharkLoaded = false;
        choices.tsharkPending = true;
        QStringList names;
        for ( const auto& warning : previewroutes::check( configuration, choices ) )
            names << warning.name;
        CHECK_FALSE( names.contains( "data" ) );
        CHECK_FALSE( names.contains( "json" ) );
        CHECK_FALSE( names.contains( "nowhere" ) );
        // A Lua file's base name may also be a TShark protocol: it waits for the list too.
        CHECK_FALSE( names.contains( "MY_PROTO" ) );
        CHECK( names.contains( "my_proto.lua" ) );
        CHECK( names.contains( "stale.lua" ) );
        CHECK( names.contains( "org.example.alpha/missing" ) );
    }
    SECTION( "with TShark disabled, only what does not need its list is reported" )
    {
        choices.tshark.clear();
        choices.tsharkLoaded = false;
        choices.tsharkDisabled = true;
        QStringList names;
        for ( const auto& warning : previewroutes::check( configuration, choices ) )
            names << warning.name;
        CHECK_FALSE( names.contains( "data" ) );
        CHECK_FALSE( names.contains( "nowhere" ) );
        CHECK( names.contains( "MY_PROTO" ) );
        CHECK( names.contains( "my_proto.lua" ) );
        CHECK( names.contains( "org.example.alpha/missing" ) );
    }
    SECTION( "a module its pack lists is not reported, even one not offered as a decoder" )
    {
        // Routing runs every listed module; Python's check only decides what is offered (its
        // reasons show in the route's tooltip), and a decode() bound at run time still works.
        choices.pythonModules = { "python:org.example.alpha/summary",
                                  "python:org.example.alpha/helper" };
        configuration[ "protocolRoutes" ] = QVariantMap{
            { "EHCI", QVariantMap{ { "python", "org.example.alpha/helper" } } } };
        QStringList names;
        for ( const auto& warning : previewroutes::check( configuration, choices ) )
            names << warning.name;
        CHECK_FALSE( names.contains( "org.example.alpha/helper" ) );
        CHECK( names.contains( "org.example.alpha/missing" ) );
    }
    SECTION( "nothing to report" )
    {
        CHECK( previewroutes::check( { { "defaultDissector", "my_proto" } }, choices ).isEmpty() );
        CHECK( previewroutes::check( {}, choices ).isEmpty() );
    }
}

TEST_CASE( "Decoder settings offer the known route values", "[previewroutes]" )
{
    // The folder outlives the restored settings: deleting a watched Lua file's folder would
    // change the settings revision later, in another test.
    QTemporaryDir dir;
    REQUIRE( dir.isValid() );
    RestoreState restore;
    const auto userLua = writeFile( dir, "user_file.lua",
                                    "local p = Proto(\"user_proto\", \"User protocol\")\n" );
    const auto packLua = writeFile( dir, "pack_file.lua",
                                    "local p = Proto('pack_proto', 'Pack protocol')\n" );

    auto& manager = PreviewManager::instance();
    manager.clearAll();
    {
        QTemporaryFile file;
        REQUIRE( file.open() );
        const auto json = previewsJson( "User carrier" );
        REQUIRE( file.write( json ) == json.size() );
        REQUIRE( file.flush() );
        REQUIRE( manager.importFromFile( file.fileName() ).ok );
    }
    const auto parsed = PreviewConfigParser().parseJson( previewsJson( "Pack carrier" ) );
    REQUIRE( parsed.errors.isEmpty() );
    manager.setPackPreviews(
        { PreviewPackSource{ "org.example.alpha", "Alpha pack", parsed.previews, parsed.blocks } } );
    PreviewDecoderPacks packs;
    packs.lua = { QVariantMap{ { "id", "org.example.alpha" },
                               { "files", QStringList{ packLua } } } };
    // Two listed modules; Python's check (E16b) found decode() in `summary` only, `common` is a
    // helper and is not offered.
    packs.python = { QVariantMap{
        { "id", "org.example.alpha" },
        { "root", dir.path() },
        { "decoders",
          QVariantList{ QVariantMap{ { "id", "summary" }, { "module", "summary.py" } },
                        QVariantMap{ { "id", "common" }, { "module", "common.py" } } } } } };
    packs.pythonEntries = { { "org.example.alpha", QStringList{ "summary" } } };
    packs.key = "previewroutes-test";
    PreviewDecoderSettings::instance().setPacks( packs );
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "lua", QVariantList{ userLua } },
          { "inputEncoding", "hex" },
          { "previewRoutes",
            QVariantMap{ { "User carrier", QVariantMap{ { "dissector", "user_proto" } } } } },
          { "protocolRoutes",
            QVariantMap{ { "EHCI", QVariantMap{ { "dissector", "pack_proto" },
                                                { "protocol", "pack_proto" } } } } } } ) );

    PreviewDecoderSettingsDialog dialog;
    auto* previews = dialog.findChild<QTableWidget*>( "decoderPreviewRoutes" );
    auto* protocols = dialog.findChild<QTableWidget*>( "decoderProtocolRoutes" );
    REQUIRE( previews );
    REQUIRE( protocols );
    REQUIRE( previews->rowCount() == 1 );
    REQUIRE( protocols->rowCount() == 1 );

    SECTION( "previews, assembled protocols, dissectors and encodings" )
    {
        CHECK( items( editor( previews, 0, 0 ) ) == QStringList{ "User carrier", "Pack carrier" } );
        const auto dissectors = items( editor( previews, 0, 1 ) );
        CHECK( dissectors.mid( 0, 3 )
               == QStringList{ "user_proto", "pack_proto", "python:org.example.alpha/summary" } );
        CHECK_FALSE( dissectors.contains( "python:org.example.alpha/common" ) );
        CHECK( editor( previews, 0, 1 )->isEditable() );
        // The PDML protocol offers the row's dissector first, and no Python decoder.
        const auto pdml = items( editor( previews, 0, 2 ) );
        CHECK( pdml.value( 0 ) == "user_proto" );
        CHECK( pdml.contains( "pack_proto" ) );
        CHECK_FALSE( pdml.contains( "python:org.example.alpha/summary" ) );
        CHECK( items( editor( protocols, 0, 0 ) ).contains( "EHCI" ) );
        auto* encoding = editor( protocols, 0, 3 );
        CHECK( items( encoding ) == QStringList{ "utf8", "hex", "base64" } );
        CHECK_FALSE( encoding->isEditable() );
        auto* fallback = dialog.findChild<QComboBox*>( "decoderDefaultDissector" );
        REQUIRE( fallback );
        CHECK( fallback->isEditable() );
        CHECK( fallback->currentText().isEmpty() );
        // The default is TShark's: no Python decoder (and no TShark configured here).
        CHECK( items( fallback ) == QStringList{ "user_proto", "pack_proto" } );
        auto* status = dialog.findChild<QLabel*>( "decoderChoicesStatus" );
        REQUIRE( status );
        CHECK( status->text().contains( "2 from 2 Lua files" ) );
        CHECK( status->text().contains( "1 Python decoder" ) );
    }
    SECTION( "typed text is kept, and the PDML protocol follows the dissector" )
    {
        commit( previews, 0, 0, "Typed preview" );
        CHECK( previews->item( 0, 0 )->text() == "Typed preview" );
        // The empty PDML protocol takes the chosen dissector's name.
        CHECK( previews->item( 0, 2 )->text().isEmpty() );
        commit( previews, 0, 1, "pack_proto" );
        CHECK( previews->item( 0, 2 )->text() == "pack_proto" );
        commit( previews, 0, 1, "user_proto" );
        CHECK( previews->item( 0, 2 )->text() == "user_proto" );
        // One the user chose stays...
        commit( previews, 0, 2, "custom" );
        commit( previews, 0, 1, "pack_proto" );
        CHECK( previews->item( 0, 2 )->text() == "custom" );
        // ...but a Python decoder takes none: the settings would refuse the route.
        commit( previews, 0, 1, "python:org.example.alpha/summary" );
        CHECK( previews->item( 0, 2 )->text().isEmpty() );
        // A typed dissector nothing declares may not name a PDML protocol: every decoded
        // protocol keeps showing.
        commit( previews, 0, 1, "typed_unknown" );
        CHECK( previews->item( 0, 2 )->text().isEmpty() );
        commit( previews, 0, 1, "pack_proto" );
        CHECK( previews->item( 0, 2 )->text() == "pack_proto" );
        commit( previews, 0, 1, "typed_unknown" );
        CHECK( previews->item( 0, 2 )->text().isEmpty() );
    }
    SECTION( "refreshing the lists keeps the default dissector being typed" )
    {
        auto* fallback = dialog.findChild<QComboBox*>( "decoderDefaultDissector" );
        auto* remove = dialog.findChild<QPushButton*>( "decoderRemoveLua" );
        auto* scripts = dialog.findChild<QListWidget*>( "decoderLuaScripts" );
        REQUIRE( fallback );
        REQUIRE( remove );
        REQUIRE( scripts );
        fallback->setEditText( "user_pr" );
        fallback->lineEdit()->setSelection( 1, 3 );
        // Removing the user's Lua file takes its dissector out of the list: the list is refilled,
        // and the text being typed keeps its selection (and so its cursor).
        scripts->setCurrentRow( 0 );
        remove->click();
        // The pack's Lua file stays listed (#258), read-only.
        REQUIRE( scripts->count() == 1 );
        CHECK( scripts->item( 0 )->text().startsWith( "pack_file.lua (pack " ) );
        CHECK( items( fallback ) == QStringList{ "pack_proto" } );
        CHECK( fallback->currentText() == "user_pr" );
        CHECK( fallback->lineEdit()->selectedText() == "ser" );
        CHECK( fallback->lineEdit()->cursorPosition() == 4 );
    }
    SECTION( "an empty encoding stays empty when its drop-down is only visited" )
    {
        protocols->item( 0, 3 )->setText( {} );
        auto* encoding = editor( protocols, 0, 3 );
        CHECK( encoding->currentIndex() == -1 );
        const auto index = protocols->model()->index( 0, 3 );
        protocols->itemDelegate()->setModelData( encoding, protocols->model(), index );
        CHECK( protocols->item( 0, 3 )->text().isEmpty() );
        encoding->setCurrentIndex( encoding->findText( "base64" ) );
        protocols->itemDelegate()->setModelData( encoding, protocols->model(), index );
        CHECK( protocols->item( 0, 3 )->text() == "base64" );
    }
    SECTION( "moving the current cell opens no drop-down" )
    {
        // A drop-down would take the arrow keys and change the cell instead of moving.
        dialog.show();
        previews->setCurrentCell( 0, 1 );
        CHECK_FALSE( previews->indexWidget( previews->model()->index( 0, 1 ) ) );
    }
    SECTION( "a preview added while the dialog is open is offered" )
    {
        QTemporaryFile file;
        REQUIRE( file.open() );
        const auto json = previewsJson( "Added later" );
        REQUIRE( file.write( json ) == json.size() );
        REQUIRE( file.flush() );
        REQUIRE( manager.importFromFile( file.fileName() ).ok );
        CHECK( items( editor( previews, 0, 0 ) ).contains( "Added later" ) );
    }
    SECTION( "a new route row is filled through the same drop-downs" )
    {
        auto* add = dialog.findChild<QPushButton*>( "decoderAddPreviewRoute" );
        REQUIRE( add );
        add->click();
        REQUIRE( previews->rowCount() == 2 );
        commit( previews, 1, 0, "Pack carrier" );
        commit( previews, 1, 1, "pack_proto" );
        CHECK( previews->item( 1, 2 )->text() == "pack_proto" );
    }
}

TEST_CASE( "The Lua list shows the enabled packs' Lua files read-only", "[previewroutes]" )
{
    // Issue #258: an enabled pack's Lua (content.lua in the pack store) was loaded and counted
    // but not listed. The folder outlives the restored settings (see above).
    QTemporaryDir dir;
    REQUIRE( dir.isValid() );
    RestoreState restore;
    const auto first = writeFile( dir, "content.lua",
                                  "local a = Proto('pack_one', 'One')\n"
                                  "local b = Proto('pack_two', 'Two')\n" );
    const auto second = writeFile( dir, "extra.lua", "local c = Proto('pack_three', 'Three')\n" );
    const auto userLua = writeFile( dir, "mine.lua", "local p = Proto('mine', 'Mine')\n" );
    PreviewManager::instance().setPackPreviews( {} );
    PreviewDecoderPacks packs;
    packs.lua = { QVariantMap{ { "id", "org.example.luapack" },
                               { "files", QStringList{ first, second } } } };
    packs.luaPacks = { { "org.example.luapack",
                         QVariantMap{ { "name", "Lua Pack" }, { "version", "1.2.3" } } } };
    packs.key = "previewroutes-pack-lua-test";
    PreviewDecoderSettings::instance().setPacks( packs );

    SECTION( "with an empty user list, the pack's rows are listed, counted and not removable" )
    {
        REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
            { { "lua", QVariantList{} },
              { "previewRoutes",
                QVariantMap{ { "Frame", QVariantMap{ { "dissector", "pack_two" } } } } } } ) );
        PreviewDecoderSettingsDialog dialog;
        auto* scripts = dialog.findChild<QListWidget*>( "decoderLuaScripts" );
        auto* remove = dialog.findChild<QPushButton*>( "decoderRemoveLua" );
        auto* status = dialog.findChild<QLabel*>( "decoderChoicesStatus" );
        auto* previews = dialog.findChild<QTableWidget*>( "decoderPreviewRoutes" );
        REQUIRE( scripts );
        REQUIRE( remove );
        REQUIRE( status );
        REQUIRE( previews );
        REQUIRE( scripts->count() == 2 );
        CHECK( scripts->item( 0 )->text() == "content.lua (pack Lua Pack 1.2.3, read-only)" );
        CHECK( scripts->item( 1 )->text() == "extra.lua (pack Lua Pack 1.2.3, read-only)" );
        const auto tip = scripts->item( 0 )->toolTip();
        CHECK( tip.contains( QDir::toNativeSeparators( first ).toHtmlEscaped() ) );
        CHECK( tip.contains( "It registers: pack_one, pack_two." ) );
        CHECK( tip.contains( "Plugins and Packs" ) );
        // The footer counts the rows shown.
        CHECK( status->text().contains( "3 from 2 Lua files" ) );
        // Remove selected is disabled for a pack's row, and does nothing if clicked anyway.
        scripts->setCurrentRow( 0 );
        CHECK_FALSE( remove->isEnabled() );
        remove->click();
        CHECK( scripts->count() == 2 );
        // The route's dissector shows the pack file it comes from, in the cell and the drop-down.
        CHECK( previews->item( 0, 1 )->toolTip().contains( "Lua Pack 1.2.3" ) );
        CHECK( previews->item( 0, 1 )->toolTip().contains( "content.lua" ) );
        auto* combo = editor( previews, 0, 1 );
        const auto index = combo->findText( "pack_three" );
        REQUIRE( index >= 0 );
        CHECK( combo->itemData( index, Qt::ToolTipRole ).toString().contains( "extra.lua" ) );
        CHECK( combo->itemData( index, Qt::ToolTipRole ).toString().contains( "Lua Pack" ) );
        // Apply saves no pack file as the user's.
        auto* buttons = dialog.findChild<QDialogButtonBox*>();
        REQUIRE( buttons );
        buttons->button( QDialogButtonBox::Apply )->click();
        CHECK( PreviewDecoderSettings::instance().configuration().value( "lua" ).toList().isEmpty() );
        CHECK( scripts->count() == 2 );
    }
    SECTION( "the user's rows come first and stay removable" )
    {
        REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
            { { "lua", QVariantList{ userLua } } } ) );
        PreviewDecoderSettingsDialog dialog;
        auto* scripts = dialog.findChild<QListWidget*>( "decoderLuaScripts" );
        auto* remove = dialog.findChild<QPushButton*>( "decoderRemoveLua" );
        auto* status = dialog.findChild<QLabel*>( "decoderChoicesStatus" );
        REQUIRE( scripts );
        REQUIRE( remove );
        REQUIRE( status );
        REQUIRE( scripts->count() == 3 );
        CHECK( scripts->item( 0 )->text() == userLua );
        CHECK( status->text().contains( "4 from 3 Lua files" ) );
        scripts->setCurrentRow( 2 );
        CHECK_FALSE( remove->isEnabled() );
        scripts->setCurrentRow( 0 );
        CHECK( remove->isEnabled() );
        remove->click();
        REQUIRE( scripts->count() == 2 );
        CHECK( status->text().contains( "3 from 2 Lua files" ) );
        auto* buttons = dialog.findChild<QDialogButtonBox*>();
        REQUIRE( buttons );
        buttons->button( QDialogButtonBox::Apply )->click();
        CHECK( PreviewDecoderSettings::instance().configuration().value( "lua" ).toList().isEmpty() );
    }
}

TEST_CASE( "TShark's Lua errors are matched to the Lua file they name", "[previewroutes]" )
{
    // #290: the worker loads the user's n-th file as <workspace>/preview-<random>/selected-<n>.lua
    // and a pack's file as exactly <pack-id>/<file name>; TShark names only the copy.
    const QStringList userLua{ "C:/lua/first.lua", "C:/lua/second.lua" };
    const QVector<previewroutes::LuaFile> lua{
        { "C:/lua/first.lua", {}, {} },
        { "C:/store/luapack/content.lua", {}, "org.example.luapack" },
        { "C:/store/luapack/extra.lua", {}, "org.example.luapack" },
        { "C:/store/luapack/My Decoder.LUA", {}, "org.example.luapack" },
        { "C:/store/luapack/selected-0.lua", {}, "org.example.luapack" },
        { "C:/store/other/content.lua", {}, "org.example.other" },
        { "C:/store/twins/a/same.lua", {}, "org.example.twins" },
        { "C:/store/twins/b/same.lua", {}, "org.example.twins" },
        { "C:/store/ab/shared.lua", {}, "org.one.ab" },
        { "C:/store/cab/shared.lua", {}, "org.two.cab" } };
    SECTION( "a user file, by its index, from TShark's temporary path" )
    {
        const auto found = previewroutes::luaFailures(
            "Lua: Error during loading:\n"
            " C:\\Users\\me\\AppData\\Local\\Temp\\preview-1a2b\\selected-1.lua:3: "
            "unexpected symbol near 'x'",
            userLua, lua );
        REQUIRE( found.size() == 1 );
        CHECK( found.value( "C:/lua/second.lua" )
               == QStringList{ "line 3: unexpected symbol near 'x'" } );
        // Lua cut the long path, Linux separators.
        CHECK( previewroutes::luaFailures( "...e/work/preview-k2j3h4g5/selected-0.lua:4: e",
                                           userLua, lua )
                   .keys()
               == QStringList{ "C:/lua/first.lua" } );
    }
    SECTION( "a pack file, by pack ID and file name, keeping the whole error" )
    {
        const auto found = previewroutes::luaFailures(
            " org.example.luapack/content.lua:2: Proto_new: there cannot be two protocols with "
            "the same description",
            userLua, lua );
        REQUIRE( found.keys() == QStringList{ "C:/store/luapack/content.lua" } );
        CHECK( found.first()
               == QStringList{ "line 2: Proto_new: there cannot be two protocols with the same "
                               "description" } );
    }
    SECTION( "a pack file name with a space and an upper-case extension" )
    {
        CHECK( previewroutes::luaFailures( "org.example.luapack/My Decoder.LUA:5: boom", userLua,
                                           lua )
                   .keys()
               == QStringList{ "C:/store/luapack/My Decoder.LUA" } );
    }
    SECTION( "a pack file called selected-0.lua is the pack's, not the user's first file" )
    {
        CHECK( previewroutes::luaFailures( "org.example.luapack/selected-0.lua:3: boom", userLua,
                                           lua )
                   .keys()
               == QStringList{ "C:/store/luapack/selected-0.lua" } );
        // selected-<n>.lua outside a preview session folder is no user file.
        CHECK( previewroutes::luaFailures( "C:\\elsewhere\\selected-0.lua:3: boom", userLua, lua )
                   .isEmpty() );
    }
    SECTION( "a pack file whose name Lua shortened" )
    {
        const auto found = previewroutes::luaFailures( "...ample.luapack/extra.lua:7: boom",
                                                       userLua, lua );
        CHECK( found.keys() == QStringList{ "C:/store/luapack/extra.lua" } );
        // A file name longer than Lua's 56-character tail loses the ID and the slash too.
        const QString longName = QString( 60, QLatin1Char( 'a' ) ) + ".lua";
        auto withLong = lua;
        withLong.append( { "C:/store/luapack/" + longName, {}, "org.example.luapack" } );
        const auto tail = "..." + longName.right( 56 ) + ":3: boom";
        CHECK( previewroutes::luaFailures( tail, userLua, withLong ).value(
                   "C:/store/luapack/" + longName )
               == QStringList{ "line 3: boom" } );
    }
    SECTION( "a line that fits two files marks neither" )
    {
        // Two files called same.lua in one pack: the chunk name holds only the file name.
        CHECK( previewroutes::luaFailures( "org.example.twins/same.lua:1: e", userLua, lua )
                   .isEmpty() );
        // A cut ID that ends both org.one.ab and org.two.cab.
        CHECK( previewroutes::luaFailures( "...ab/shared.lua:1: e", userLua, lua ).isEmpty() );
        // The same cut name with more of the ID left is unique again.
        CHECK( previewroutes::luaFailures( "...o.cab/shared.lua:1: e", userLua, lua ).keys()
               == QStringList{ "C:/store/cab/shared.lua" } );
    }
    SECTION( "nothing known: an index past the list, an unknown pack, no file at all" )
    {
        CHECK( previewroutes::luaFailures( "x\\preview-1a2b\\selected-5.lua:1: e\n"
                                           "org.example.missing/content.lua:1: e\n"
                                           "Lua Error: private source\n",
                                           userLua, lua )
                   .isEmpty() );
    }
    SECTION( "the same line twice is listed once; two lines of a file are both listed" )
    {
        const auto found = previewroutes::luaFailures( "y\\preview-1a2b\\selected-0.lua:1: a\n"
                                                       "y\\preview-1a2b\\selected-0.lua:1: a\n"
                                                       "y\\preview-1a2b\\selected-0.lua:9: b",
                                                       userLua, lua );
        CHECK( found.value( "C:/lua/first.lua" ) == QStringList{ "line 1: a", "line 9: b" } );
    }
}

TEST_CASE( "The Lua list marks the file TShark reported a Lua error for", "[previewroutes]" )
{
    // #290: a warning icon and the error on the failing file's row, for the current settings only.
    QTemporaryDir dir;
    REQUIRE( dir.isValid() );
    RestoreState restore;
    const auto packLua = writeFile( dir, "content.lua", "local a = Proto('pack_one', 'One')\n" );
    const auto userLua = writeFile( dir, "mine.lua", "local p = Proto('mine', 'Mine')\n" );
    PreviewManager::instance().setPackPreviews( {} );
    PreviewDecoderPacks packs;
    packs.lua = { QVariantMap{ { "id", "org.example.luapack" },
                               { "files", QStringList{ packLua } } } };
    packs.luaPacks = { { "org.example.luapack",
                         QVariantMap{ { "name", "Lua Pack" }, { "version", "1.2.3" } } } };
    packs.key = "previewroutes-lua-failure-test";
    auto& settings = PreviewDecoderSettings::instance();
    settings.setPacks( packs );
    REQUIRE( settings.setConfiguration( { { "lua", QVariantList{ userLua } } } ) );
    PreviewDecoderSettingsDialog dialog;
    auto* scripts = dialog.findChild<QListWidget*>( "decoderLuaScripts" );
    REQUIRE( scripts );
    REQUIRE( scripts->count() == 2 );
    // Marked means the style's warning icon, not just any icon.
    const auto warning
        = dialog.style()->standardIcon( QStyle::SP_MessageBoxWarning ).pixmap( 16 ).toImage();
    const auto marked = [ & ]( int row ) {
        const auto icon = scripts->item( row )->icon();
        return !icon.isNull() && icon.pixmap( 16 ).toImage() == warning;
    };
    CHECK_FALSE( marked( 0 ) );
    CHECK_FALSE( marked( 1 ) );

    SECTION( "a failure of an older revision is ignored" )
    {
        settings.noteLuaFailure( "an-older-revision", "t\\preview-1a2b\\selected-0.lua:2: boom" );
        CHECK( settings.luaFailure().isEmpty() );
        CHECK_FALSE( marked( 0 ) );
    }
    SECTION( "the user's file: icon and error, until the settings change" )
    {
        settings.noteLuaFailure( settings.revision(),
                                 "Lua: Error during loading:\n"
                                 " t\\preview-1a2b\\selected-0.lua:2: '=' expected" );
        CHECK( marked( 0 ) );
        CHECK_FALSE( marked( 1 ) );
        CHECK( scripts->item( 0 )->toolTip().contains( "line 2: '=' expected" ) );
        // The same settings applied again change nothing: the error still applies.
        REQUIRE( settings.setConfiguration( { { "lua", QVariantList{ userLua } } } ) );
        CHECK( marked( 0 ) );
        // Another Lua file is a new revision: the error belongs to the old one.
        const auto second = writeFile( dir, "second.lua", "local q = Proto('second', 'Second')\n" );
        REQUIRE( settings.setConfiguration( { { "lua", QVariantList{ userLua, second } } } ) );
        CHECK( settings.luaFailure().isEmpty() );
        CHECK_FALSE( marked( 0 ) );
        CHECK( scripts->item( 0 )->toolTip().isEmpty() );
    }
    SECTION( "the pack's file: icon and error after its description, until the packs change" )
    {
        settings.noteLuaFailure( settings.revision(),
                                 "org.example.luapack/content.lua:4: attempt to call a nil value" );
        CHECK_FALSE( marked( 0 ) );
        CHECK( marked( 1 ) );
        const auto tip = scripts->item( 1 )->toolTip();
        CHECK( tip.contains( "Lua Pack 1.2.3" ) );
        CHECK( tip.contains( "line 4: attempt to call a nil value" ) );
        // The pack's update brings another Lua file: a new revision.
        const auto extra = writeFile( dir, "extra.lua", "local c = Proto('pack_three', 'Three')\n" );
        packs.key = "previewroutes-lua-failure-test-2";
        packs.lua = { QVariantMap{ { "id", "org.example.luapack" },
                                   { "files", QStringList{ packLua, extra } } } };
        settings.setPacks( packs );
        CHECK( settings.luaFailure().isEmpty() );
        REQUIRE( scripts->count() == 3 );
        CHECK_FALSE( marked( 1 ) );
    }
}

TEST_CASE( "Apply saves, warns and offers the declared name", "[previewroutes]" )
{
    // The folder outlives the restored settings (see above).
    QTemporaryDir dir;
    REQUIRE( dir.isValid() );
    RestoreState restore;
    const auto lua = writeFile( dir, "my_proto.lua",
                                "local my_proto = Proto(\"my_proto\", \"Synthetic protocol\")\n" );
    PreviewManager::instance().clearAll();
    PreviewDecoderSettings::instance().setPacks( {} );
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "lua", QVariantList{ lua } },
          { "previewRoutes",
            QVariantMap{ { "Carrier", QVariantMap{ { "dissector", "my_proto.lua" } } } } } } ) );

    PreviewDecoderSettingsDialog dialog;
    auto* buttons = dialog.findChild<QDialogButtonBox*>();
    REQUIRE( buttons );
    auto* warnings = dialog.findChild<QLabel*>( "decoderRouteWarnings" );
    auto* useDeclared = dialog.findChild<QPushButton*>( "decoderUseDeclaredNames" );
    auto* status = dialog.findChild<QLabel*>( "decoderValidationError" );
    REQUIRE( warnings );
    REQUIRE( useDeclared );
    REQUIRE( status );
    // The dialog checks the saved routes when it opens.
    CHECK( warnings->text().contains( "`my_proto.lua` looks like a file name" ) );
    CHECK_FALSE( useDeclared->isHidden() );
    auto* routesTable = dialog.findChild<QTableWidget*>( "decoderPreviewRoutes" );
    REQUIRE( routesTable );
    const auto savedDissector = [] {
        return PreviewDecoderSettings::instance()
            .configuration()
            .value( "previewRoutes" )
            .toMap()
            .value( "Carrier" )
            .toMap()
            .value( "dissector" )
            .toString();
    };

    SECTION( "Apply saves as typed, warns, and the declared name replaces the file name" )
    {
        // Spaces around a typed dissector are not part of it.
        routesTable->item( 0, 1 )->setText( "  my_proto.lua " );
        buttons->button( QDialogButtonBox::Apply )->click();
        // The warning does not block the save.
        CHECK( status->text() == "Settings applied." );
        CHECK( savedDissector() == "my_proto.lua" );
        CHECK( warnings->text().contains( "`my_proto.lua` looks like a file name" ) );
        CHECK( warnings->text().contains( "registers `my_proto`" ) );
        CHECK_FALSE( useDeclared->isHidden() );

        useDeclared->click();
        CHECK( routesTable->item( 0, 1 )->text() == "my_proto" );
        CHECK( savedDissector() == "my_proto" );
        CHECK( status->text() == "Settings applied." );
        CHECK( warnings->text().isEmpty() );
        CHECK( useDeclared->isHidden() );
    }
    SECTION( "OK saves and stays open once to show new warnings" )
    {
        routesTable->item( 0, 1 )->setText( "my_proto" );
        buttons->button( QDialogButtonBox::Apply )->click();
        CHECK( warnings->text().isEmpty() );
        dialog.show();
        routesTable->item( 0, 1 )->setText( "my_proto.lua" );
        buttons->button( QDialogButtonBox::Ok )->click();
        CHECK( savedDissector() == "my_proto.lua" );
        CHECK( dialog.isVisible() );
        CHECK( warnings->text().contains( "looks like a file name" ) );
        // The same warnings again: OK closes.
        buttons->button( QDialogButtonBox::Ok )->click();
        CHECK_FALSE( dialog.isVisible() );
    }
    SECTION( "the saved routes are checked against the saved Lua files" )
    {
        // A Lua file removed from the list but not applied yet still declares the saved
        // routes' dissector: a later check (here, showing the dialog) keeps its suggestion.
        auto* scripts = dialog.findChild<QListWidget*>( "decoderLuaScripts" );
        REQUIRE( scripts );
        scripts->setCurrentRow( 0 );
        dialog.findChild<QPushButton*>( "decoderRemoveLua" )->click();
        REQUIRE( scripts->count() == 0 );
        dialog.show();
        CHECK( warnings->text().contains( "registers `my_proto`" ) );
        CHECK_FALSE( useDeclared->isHidden() );
    }
    SECTION( "warnings the dialog already showed do not hold OK" )
    {
        dialog.show();
        buttons->button( QDialogButtonBox::Ok )->click();
        CHECK_FALSE( dialog.isVisible() );
        // Opened again, it shows them again.
        dialog.reload();
        CHECK( warnings->text().contains( "looks like a file name" ) );
    }
}

// Captures the dialog for the docs and reviews: run with `-platform windows` and
// CILOGG_PREVIEW_ROUTES_SCREENSHOTS set to a folder.
TEST_CASE( "Decoder settings route drop-downs screenshots", "[.][previewroutesscreenshots]" )
{
    const auto folder = qEnvironmentVariable( "CILOGG_PREVIEW_ROUTES_SCREENSHOTS" );
    REQUIRE_FALSE( folder.isEmpty() );
    REQUIRE( QDir().mkpath( folder ) );
    QTemporaryDir dir;
    REQUIRE( dir.isValid() );
    RestoreState restore;
    const auto lua = writeFile( dir, "my_proto.lua",
                                "local my_proto = Proto(\"my_proto\", \"Synthetic protocol\")\n"
                                "local other = Proto.new('My_Other', \"Another protocol\")\n" );
    PreviewManager::instance().clearAll();
    PreviewDecoderSettings::instance().setPacks( {} );
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "lua", QVariantList{ lua } },
          { "previewRoutes",
            QVariantMap{ { "My carrier", QVariantMap{ { "dissector", "my_proto.lua" } } } } },
          { "protocolRoutes",
            QVariantMap{ { "EHCI", QVariantMap{ { "dissector", "my_proto" },
                                                { "protocol", "my_proto" } } } } } } ) );
    PreviewDecoderSettingsDialog dialog;
    dialog.resize( 900, 760 );
    dialog.show();
    REQUIRE( QTest::qWaitForWindowExposed( &dialog ) );
    const auto shoot = [ & ]( const QString& name ) {
        QTest::qWait( 300 );
        const auto frame = dialog.frameGeometry();
        auto* screen = dialog.screen();
        REQUIRE( screen );
        // Only the dialog's frame: the open drop-down lies within it.
        REQUIRE( screen->grabWindow( 0, frame.x(), frame.y(), frame.width(), frame.height() )
                     .save( QDir( folder ).filePath( name ) ) );
    };
    dialog.findChild<QDialogButtonBox*>()->button( QDialogButtonBox::Apply )->click();
    shoot( "route-warnings.png" );
    auto* previews = dialog.findChild<QTableWidget*>( "decoderPreviewRoutes" );
    auto* combo = editor( previews, 0, 1 );
    combo->showPopup();
    shoot( "route-dissector-dropdown.png" );
    combo->hidePopup();
}

// A fake TShark (the preview decoder fixture, see previewdecoder_fixture.cpp) answers `-G folders`
// and `-G protocols`; each call is logged.
TEST_CASE( "The dialog lists the saved TShark's protocols once it proves its isolation",
           "[previewroutes]" )
{
    QTemporaryDir dir;
    REQUIRE( dir.isValid() );
    RestoreState restore;
    struct RestoreFakeTshark {
        ~RestoreFakeTshark()
        {
            qunsetenv( "CILOGG_FAKE_TSHARK_MODE" );
            qunsetenv( "CILOGG_FAKE_TSHARK_LOG" );
            previewroutes::forgetTsharkProtocols();
        }
    } fakeTshark;
    const auto fake = QString::fromUtf8( PREVIEW_DECODER_FIXTURE_PATH );
    REQUIRE( QFileInfo( fake ).isExecutable() );
    const auto log = dir.filePath( "tshark.log" );
    qputenv( "CILOGG_FAKE_TSHARK_LOG", log.toUtf8() );
    qunsetenv( "CILOGG_FAKE_TSHARK_MODE" );
    previewroutes::forgetTsharkProtocols();
    PreviewManager::instance().clearAll();
    PreviewDecoderSettings::instance().setPacks( {} );
    REQUIRE( PreviewDecoderSettings::instance().setConfiguration(
        { { "enabled", true },
          { "tshark", fake },
          { "text2pcap", fake },
          { "previewRoutes",
            QVariantMap{ { "Carrier", QVariantMap{ { "dissector", "fake_tshark_proto" } } } } } } ) );
    const auto calls = [ & ] {
        QFile file( log );
        return file.open( QIODevice::ReadOnly )
                   ? QString::fromUtf8( file.readAll() ).split( '\n', Qt::SkipEmptyParts )
                   : QStringList{};
    };

    PreviewDecoderSettingsDialog dialog;
    auto* previews = dialog.findChild<QTableWidget*>( "decoderPreviewRoutes" );
    auto* status = dialog.findChild<QLabel*>( "decoderChoicesStatus" );
    auto* warnings = dialog.findChild<QLabel*>( "decoderRouteWarnings" );
    auto* note = dialog.findChild<QLabel*>( "decoderValidationError" );
    auto* buttons = dialog.findChild<QDialogButtonBox*>();
    REQUIRE( previews );
    REQUIRE( status );
    REQUIRE( warnings );
    REQUIRE( note );
    REQUIRE( buttons );
    const auto listed = [ & ] { return status->text().contains( "2 TShark protocols" ); };

    SECTION( "listed once per file, and an Apply does not list it again" )
    {
        dialog.show();
        REQUIRE( QTest::qWaitFor( listed, 10000 ) );
        CHECK( calls() == QStringList{ "folders", "protocols" } );
        CHECK( items( editor( previews, 0, 1 ) ).contains( "fake_tshark_proto" ) );
        CHECK( warnings->text().isEmpty() );
        previews->item( 0, 1 )->setText( "nowhere_at_all" );
        buttons->button( QDialogButtonBox::Apply )->click();
        // The unchanged TShark keeps its list: the unknown name is reported at once.
        CHECK( warnings->text().contains( "TShark does not list it" ) );
        dialog.hide();
        dialog.reload();
        dialog.show();
        QTest::qWait( 200 );
        CHECK( listed() );
        CHECK( calls().size() == 2 );
    }
    SECTION( "OK waits for a list being read, and stays open for a new warning" )
    {
        qputenv( "CILOGG_FAKE_TSHARK_MODE", "slow" );
        dialog.show();
        previews->item( 0, 1 )->setText( "nowhere_at_all" );
        buttons->button( QDialogButtonBox::Ok )->click();
        CHECK( dialog.isVisible() );
        CHECK( note->text().contains( "Checking the routes" ) );
        REQUIRE( QTest::qWaitFor( listed, 10000 ) );
        CHECK( dialog.isVisible() );
        CHECK( warnings->text().contains( "`nowhere_at_all`" ) );
        // The same warnings again: OK closes.
        buttons->button( QDialogButtonBox::Ok )->click();
        CHECK_FALSE( dialog.isVisible() );
    }
    SECTION( "OK waits for a list being read, and closes when nothing is new" )
    {
        qputenv( "CILOGG_FAKE_TSHARK_MODE", "slow" );
        dialog.show();
        buttons->button( QDialogButtonBox::Ok )->click();
        CHECK( dialog.isVisible() );
        REQUIRE( QTest::qWaitFor( [ & ] { return !dialog.isVisible(); }, 10000 ) );
        CHECK( warnings->text().isEmpty() );
    }
    SECTION( "OK waiting for a list that no longer comes decides at once" )
    {
        qputenv( "CILOGG_FAKE_TSHARK_MODE", "slow" );
        dialog.show();
        buttons->button( QDialogButtonBox::Ok )->click();
        CHECK( dialog.isVisible() );
        CHECK( note->text().contains( "Checking the routes" ) );
        // The decoder disabled elsewhere while TShark lists: that list is dropped, nothing is
        // left to wait for, and with nothing new to show OK closes.
        auto config = PreviewDecoderSettings::instance().configuration();
        config.insert( "enabled", false );
        REQUIRE( PreviewDecoderSettings::instance().setConfiguration( config ) );
        CHECK_FALSE( dialog.isVisible() );
        CHECK( warnings->text().isEmpty() );
    }
    SECTION( "nothing is listed unless the isolation is proven" )
    {
        qputenv( "CILOGG_FAKE_TSHARK_MODE", "unisolated" );
        dialog.show();
        REQUIRE( QTest::qWaitFor(
            [ & ] { return status->text().contains( "plugin isolation unverified" ); }, 10000 ) );
        CHECK( calls() == QStringList{ "folders" } );
        previews->item( 0, 1 )->setText( "nowhere_at_all" );
        buttons->button( QDialogButtonBox::Apply )->click();
        CHECK( warnings->text().contains( "(plugin isolation unverified)" ) );
    }
    SECTION( "a failed listing is reported" )
    {
        qputenv( "CILOGG_FAKE_TSHARK_MODE", "fail" );
        dialog.show();
        REQUIRE( QTest::qWaitFor( [ & ] { return status->text().contains( "exit code 3" ); },
                                  10000 ) );
        CHECK( calls() == QStringList{ "folders", "protocols" } );
    }
}
