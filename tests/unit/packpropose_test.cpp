// Propose Changes, slice E16e (docs/plugin-repositories.md 4.8).
#include <catch2/catch.hpp>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "plugincatalog.h"

using namespace cilogg::plugins;

namespace {
QJsonObject packEntry( const QJsonValue& sourceRepository = QJsonValue::Undefined,
                       const QString& id = QStringLiteral( "org.example.pack" ) )
{
    QJsonObject entry{ { "id", id },
                       { "name", "Example pack" },
                       { "version", "1.0.0" },
                       { "protocol_version", 1 },
                       { "kind", "config-pack" },
                       { "url", "https://example.com/packages/org.example.pack-1.0.0.zip" },
                       { "sha256", QString( 64, QLatin1Char( 'a' ) ) },
                       { "os", "any" },
                       { "arch", "any" } };
    if ( !sourceRepository.isUndefined() ) {
        entry.insert( "source_repository", sourceRepository );
    }
    return entry;
}

CatalogRead readEntries( const QJsonArray& entries )
{
    const QJsonObject document{ { "schema_version", 1 }, { "plugins", entries } };
    return readCatalog( QJsonDocument( document ).toJson(), "team", "26.5" );
}
} // namespace

TEST_CASE( "A pack's catalog entry names where it is authored", "[plugins][E16][E16e]" )
{
    const QJsonObject github{ { "url", "https://github.com/example/packs" },
                              { "path", "packs/example" },
                              { "branch", "main" } };
    const auto read
        = readEntries( { packEntry( github ), packEntry( QJsonValue::Undefined, "org.example.plain" ) } );
    REQUIRE( read.error.isEmpty() );
    REQUIRE( read.entries.size() == 2 );
    const auto authored = sourceRepository( read.entries.at( 0 ).toObject() );
    REQUIRE( authored );
    CHECK( authored->url == "https://github.com/example/packs" );
    CHECK( authored->path == "packs/example" );
    CHECK( authored->branch == "main" );
    CHECK( !sourceRepository( read.entries.at( 1 ).toObject() ) );
    // The root of the repository, and an Azure DevOps repository.
    CHECK( sourceRepositoryError( QJsonObject{
               { "url", "https://dev.azure.com/org/proj/_git/packs" }, { "path", "" }, { "branch", "release/2.0" } } )
               .isEmpty() );
}

TEST_CASE( "A catalog entry with an unusable source_repository is left out", "[plugins][E16][E16e]" )
{
    const QJsonObject good{ { "url", "https://github.com/example/packs" },
                            { "path", "packs/example" },
                            { "branch", "main" } };
    const auto with = [ &good ]( const QString& key, const QJsonValue& value ) {
        auto changed = good;
        if ( value.isUndefined() ) {
            changed.remove( key );
        }
        else {
            changed.insert( key, value );
        }
        return changed;
    };
    const QList<QJsonValue> bad{
        QJsonValue( "https://github.com/example/packs" ),
        with( "url", "http://github.com/example/packs" ),
        with( "url", "https://user@github.com/example/packs" ),
        with( "url", "https://github.com/example/packs?x=1" ),
        with( "url", "https://github.com/example/packs#top" ),
        with( "path", "../outside" ),
        with( "path", "/packs" ),
        with( "path", "packs/" ),
        with( "path", "packs//x" ),
        with( "path", "packs\\x" ),
        with( "branch", "has space" ),
        with( "branch", "a..b" ),
        with( "branch", "-leading" ),
        with( "branch", "topic.lock" ),
        with( "branch", ".hidden" ),
        with( "branch", "x@{1}" ),
        with( "branch", "" ),
        with( "branch", QJsonValue::Undefined ),
        with( "branch", 7 ),
        with( "extra", "x" ),
    };
    for ( const auto& value : bad ) {
        INFO( QJsonDocument( QJsonObject{ { "v", value } } ).toJson( QJsonDocument::Compact ).toStdString() );
        CHECK( !sourceRepositoryError( value ).isEmpty() );
        const auto read = readEntries( { packEntry( value ) } );
        CHECK( read.entries.isEmpty() );
        CHECK( read.warnings.size() == 1 );
        CHECK( read.warnings.first().contains( "source_repository" ) );
    }
}
