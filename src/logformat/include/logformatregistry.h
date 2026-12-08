// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// F02: the profiles known to one application. Every put publishes a new immutable revision; a
// caller that holds a revision (a running job's frozen definition) keeps it unchanged however the
// profile is edited later. A key built from (id, revision) changes with every edit, so derived
// caches keyed by it are invalidated by construction.

#include "logformatdefinition.h"
#include <QByteArray>
#include <QMutex>
#include <deque>
#include <map>
#include <memory>

namespace cilogg::logformat {

struct ProfileRevision {
    QString id;
    quint64 revision = 0;
};

class LogFormatRegistry {
public:
    static constexpr int MaxProfiles = 256;
    // Older revisions beyond this are dropped from the registry (holders keep theirs).
    static constexpr int MaxRetainedRevisions = 64;
    // Encoded bytes of all older (not latest) revisions together; the oldest are dropped first.
    static constexpr qint64 MaxHistoryBytes = 64LL * 1024 * 1024;

    // Publishes a definition after validateFormatDefinition. Without expectedRevision the id must be
    // new; with it the id must exist at exactly that latest revision (compare-and-swap), else
    // revision_conflict. A definition equal to the latest revision is not republished: the
    // latest revision is returned unchanged. The incoming definition's own revision is ignored.
    DataResult<ProfileRevision> put( const LogFormatDefinition& definition,
                                     std::optional<quint64> expectedRevision );

    // Republishes a stored definition at the revision it carries (at least 1), so revision numbers
    // survive a restart. The id must not be registered yet (profile_exists otherwise).
    DataResult<ProfileRevision> restore( const LogFormatDefinition& definition );

    std::shared_ptr<const LogFormatDefinition> find( const QString& id, quint64 revision ) const;
    std::shared_ptr<const LogFormatDefinition> latest( const QString& id ) const;
    // The latest revision of every profile, ordered by name, then id.
    std::vector<std::shared_ptr<const LogFormatDefinition>> list() const;

private:
    struct Revision {
        std::shared_ptr<const LogFormatDefinition> definition;
        qint64 bytes = 0; // encoded size, for the history budget
    };
    struct Profile {
        std::map<quint64, Revision> revisions; // never empty
        QByteArray latestContent; // canonical JSON of the latest revision, revision left out
    };
    void dropOldHistory(); // with mutex_ held
    mutable QMutex mutex_;
    std::map<QString, Profile> profiles_;
    // Older revisions in the order they stopped being latest, and their total encoded bytes.
    std::deque<std::pair<QString, quint64>> history_;
    qint64 historyBytes_ = 0;
};

} // namespace cilogg::logformat
