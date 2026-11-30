#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <QSysInfo>
#include <optional>

namespace cilogg::plugins {
// One repository's plugins.json (schema 1). docs/plugin-repositories.md sections 3.2 and 3.4.
constexpr int MaxCatalogEntries = 1000;
constexpr int MaxCatalogWarnings = 50;

struct CatalogRead {
    // Entries usable on this host, each with the host's `entry_id`, `repository` and `kind`.
    QJsonArray entries;
    // Entries for this platform that this host cannot use: {id, version, reason}.
    QJsonArray hidden;
    // Invalid entries, each left out on its own; the rest of the catalog still loads.
    QStringList warnings;
    // The catalog as a whole is unreadable (bad JSON, wrong schema, too many entries).
    QString error;
};

QString platformName();
// `kind` of a catalog entry or a plugin.json; "process" when absent.
QString packageKind( const QJsonObject& json );
// Kinds this host installs. Configuration packs (`config-pack`) come with E16.
bool supportedKind( const QString& kind );
// A hash of the entry as published (without `entry_id`) and of the repository that lists it, so
// the same package in two repositories gives two entries.
QString catalogEntryId( const QJsonObject& entry, const QString& repositoryId );
// Orders host versions such as 26.04.2.1078 (`min_host_version`); nullopt for unreadable text.
std::optional<int> compareHostVersions( const QString& a, const QString& b );
// The newest entry by Semantic Versioning; the first one listed wins a tie. Empty for no entries.
QJsonObject newestEntry( const QList<QJsonObject>& entries );

// Where a configuration pack is authored (E16e, docs/plugin-repositories.md 4.8): the catalog
// entry's optional `source_repository`, {url, path, branch}. `url` is the HTTPS address of the Git
// repository (for example https://github.com/<owner>/<repo> or
// https://dev.azure.com/<organization>/<project>/_git/<repo>), `path` the pack's folder in it
// (relative, "" for the root) and `branch` the branch it is authored on.
struct SourceRepository {
    QString url;
    QString path;
    QString branch;
};
// Why a `source_repository` value is not one, or "".
QString sourceRepositoryError( const QJsonValue& value );
// The entry's source repository, or nothing when it has none (or an invalid one).
std::optional<SourceRepository> sourceRepository( const QJsonObject& entry );

CatalogRead readCatalog( const QByteArray& bytes, const QString& repositoryId,
                         const QString& hostVersion, const QString& os = platformName(),
                         const QString& arch = QSysInfo::buildCpuArchitecture() );
} // namespace cilogg::plugins
