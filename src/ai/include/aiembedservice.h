#pragma once

// Semantic search with local embeddings (#351): the vector index of each file, built in the
// background (read and group the lines off the GUI thread, embed the groups in batches, write the
// index), and similar-lines queries kept in the AI history as kind "similar". Nothing is sent
// unless an embedding model is set; with private mode on, only to a loopback address.

#include "aiembed.h"
#include "aiprovider.h"

#include <QElapsedTimer>
#include <QMap>
#include <QObject>
#include <QPointer>

#include <atomic>
#include <functional>
#include <memory>

namespace cilogg::ai {

class AiEmbeddings final : public QObject {
    Q_OBJECT
public:
    static AiEmbeddings& instance();

    static constexpr int BatchSize = 32;
    static constexpr quint64 ReadChunkLines = 5000;
    static constexpr int DefaultLimit = 50;
    // Every hit is kept in the history with its text: the limit bounds what an entry stores.
    static constexpr int MaxLimit = 200;
    static constexpr int MaxHitLines = 20;
    // A longer query text is refused, not cut: redaction runs on the GUI thread, and a cut before
    // it could split a secret so that only its start is masked.
    static constexpr int MaxQueryChars = 64 * 1024;

    // Raw bytes one read may take: a reader returns fewer lines than asked to stay within it.
    static constexpr qint64 ReadChunkBytes = 8 * 1024 * 1024;

    // Reads up to `count` lines from the 0-based line `first` (at least one while lines are
    // left), on a worker thread. A null string stands for a record larger than ReadChunkBytes:
    // it is not read and is left out of the index. No lines: the file has fewer lines than asked.
    using LineSource = std::function<std::vector<QString>( quint64 first, quint64 count )>;
    struct Source {
        QString path;
        QString fileKey;
        quint64 lineCount = 0;
        LineSource read;
        // The build stops when this object (the tab) is destroyed.
        QPointer<QObject> owner;
    };

    // Where indexes are kept: <application data>/vector-index unless set (tests).
    QString indexDirectory() const;
    void setIndexDirectory( const QString& directory );
    // Tests: fewer distinct texts per index.
    void setMaxGroups( int maxGroups )
    {
        maxGroups_ = maxGroups;
    }

    // state: none, building (phase reading / embedding / writing), ready, stale, failed or
    // cancelled, with the counts, timing and the reason of a failure or staleness.
    QVariantMap status( const QString& path, const QString& fileKey );
    // Starts a build; false with a reason code (embeddings_disabled, never_send, empty_source,
    // index_building) when it cannot.
    bool startBuild( Source source, QString* error );
    bool cancelBuild( const QString& path );
    bool deleteIndex( const QString& path, QString* error );
    // Stops every build and deletes every stored index; the number deleted.
    int deleteAll();

    struct Query {
        QString path;
        QString fileKey;
        QString tabId;
        QString tabName;
        QString sourceId;
        quint64 sourceGeneration = 0;
        QString text;   // what to find lines similar to
        QString origin; // "line <n>" or "text"
        int limit = DefaultLimit;
    };
    // Records a running "similar" history entry and embeds the query; the hits are stored when it
    // answers. Fails (empty id) with a reason code: embeddings_disabled, text_required,
    // never_send, index_missing, index_stale, index_building.
    QString startSimilar( const Query& query, QString* error );
    bool cancelSimilar( const QString& id );
    bool isRunning( const QString& id ) const
    {
        return queries_.contains( id );
    }

Q_SIGNALS:
    void indexChanged( const QString& path );

private:
    AiEmbeddings() = default;

    struct Build {
        quint64 id = 0;
        QString phase; // reading, embedding, writing
        QString fileKey;
        QString model;
        QString destination;
        EmbeddingPrefixes prefixes;
        quint64 totalLines = 0;
        quint64 scannedLines = 0;
        quint64 groupedLines = 0;
        quint64 skippedLines = 0;
        quint64 oversizedLines = 0;
        std::vector<LineGroup> groups;
        std::vector<QuantizedVector> vectors;
        int dimension = 0;
        QElapsedTimer timer;
        std::shared_ptr<std::atomic_bool> cancelled = std::make_shared<std::atomic_bool>( false );
        Cancel cancelCall;
    };
    struct Outcome {
        QString state; // failed or cancelled
        QString error;
        QString fileKey;
    };

    QString indexPath( const QString& path ) const;
    // A build writes here first; the index replaces the stored one only once the build is kept.
    QString stagingPath( const QString& path ) const;
    // The stored index's header (no entries) or the whole index when it is in memory; read from
    // the file once per version of it (a missing or unusable file too), so status checks stay
    // cheap on the GUI thread.
    std::shared_ptr<const VectorIndex> indexHeader( const QString& path );
    void forgetIndex( const QString& path );
    void finishReading( const QString& path, quint64 id, std::vector<LineGroup> groups,
                        quint64 groupedLines, quint64 skippedLines, quint64 oversizedLines,
                        quint64 scannedLines );
    void keepLoaded( const QString& path, std::shared_ptr<const VectorIndex> index );
    void embedNext( const QString& path, quint64 id );
    void finishBuild( const QString& path, quint64 id, std::shared_ptr<VectorIndex> index,
                      const QString& error );
    void failBuild( const QString& path, const QString& state, const QString& error );
    void progress( const QString& path, quint64 id, quint64 scannedLines );
    void finishQuery( const QString& id, const EmbedResult& result, const QString& path,
                      std::shared_ptr<const VectorIndex> header, int limit );
    void storeQuery( const QString& id, const QString& state, const QString& error,
                     const QVariantMap& similar, int inputTokens );

    QString directory_;
    int maxGroups_ = LineGrouper::DefaultMaxGroups;
    quint64 nextBuildId_ = 1;
    QMap<QString, Build> builds_;
    QMap<QString, Outcome> outcomes_;
    QMap<QString, std::shared_ptr<const VectorIndex>> loaded_;
    struct Header {
        QDateTime modified;
        qint64 size = -1;
        std::shared_ptr<const VectorIndex> index; // null: no usable index in that file
    };
    QMap<QString, Header> headers_;
    struct Running {
        Cancel cancel;
        QElapsedTimer sent;
        QVariantMap similar;
    };
    QMap<QString, Running> queries_;
};

} // namespace cilogg::ai
