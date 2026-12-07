// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QFileSystemWatcher>
#include <QObject>
#include <QTimer>
#include <QVariantMap>

struct PreviewDecoderSnapshot {
    QVariantMap configuration;
    QString revision;
};

// What the enabled configuration packs add to the decoder (docs/plugin-repositories.md 4.3, 4.4):
// their Lua files, as `{id, files}` in pack ID order, their Python decoder modules, as
// `{id, root, decoders: [{id, module}]}` in pack ID order (MD03b), and their routes. Never saved.
struct PreviewDecoderPacks {
    QVariantList lua;
    QVariantList python;
    QVariantMap previewRoutes;
    QVariantMap protocolRoutes;
    // The packs' stream carriers for message assembly (`assemblyCarriers` items), in pack order.
    QVariantList assemblyCarriers;
    // The packs' versions and file states: a new version whose Lua keeps its file names still
    // changes it, so sessions restart. Never sent to the worker.
    QString key;
    // E16b: the name of each pack in `python` (pack ID -> name), for the places that show a
    // pack's decoders. Never sent to the worker. A pack's name comes from its plugin.json, whose
    // version and modification time are part of `key`, so comparing it here restarts no session
    // that would not restart anyway.
    QVariantMap pythonNames;
    // #258: the name and version of each pack in `lua` (pack ID -> {name, version}), for the
    // decoder settings' list of the Lua files TShark loads. Never sent to the worker; both come
    // from the pack's plugin.json, whose state is part of `key`.
    QVariantMap luaPacks;
    // E16b: what Python's parser found in the packs' modules (PreviewPackRegistry checks them
    // when the packs change, PythonEntriesClient). For each checked pack in `python`, the IDs of
    // its decoders (pack ID -> string list): the modules where `decode` may be callable after the
    // top level; the others are helpers a pack lists so the worker copies them, or modules Python
    // refuses. Why each other module is not a decoder (pack ID -> {module ID -> {reason, line,
    // detail}}, reasons as message_decoder_python_entries.py gives them). Never sent to the
    // worker, and no session restarts for them.
    QVariantMap pythonEntries;
    QVariantMap pythonNotes;
    // Where that check is: "done", "checking", or why it failed for the packs not checked yet
    // ("python_unavailable" when no Python interpreter was found, "timeout", ...).
    QString pythonCheck = QStringLiteral( "done" );

    // Whether the packs give sessions the same configuration (everything but the check).
    bool sameSessions( const PreviewDecoderPacks& other ) const
    {
        return lua == other.lua && python == other.python && previewRoutes == other.previewRoutes
               && protocolRoutes == other.protocolRoutes
               && assemblyCarriers == other.assemblyCarriers && key == other.key
               && pythonNames == other.pythonNames && luaPacks == other.luaPacks;
    }
    bool operator==( const PreviewDecoderPacks& other ) const
    {
        return sameSessions( other ) && pythonEntries == other.pythonEntries
               && pythonNotes == other.pythonNotes && pythonCheck == other.pythonCheck;
    }
};

// Trusted native application configuration. Never populated from preview definitions.
class PreviewDecoderSettings : public QObject {
    Q_OBJECT
public:
    // The profile limit (design 4.3): the user's 8 scripts and the packs' files together.
    static constexpr int ProfileLuaLimit = 32;
    // The Python decoder modules of all enabled packs together, copied when a session starts.
    static constexpr int ProfilePythonLimit = 64;
    static constexpr int PreviewRouteLimit = 128;
    static constexpr int ProtocolRouteLimit = 32;
    // #291: a route's own budget, optional: its `timeoutMs` and `resultLimitKiB` take the bounds of
    // a request's (PreviewService::evaluate). Without one, the request's value applies.
    static constexpr int RouteTimeoutMinMs = 100;
    static constexpr int RouteTimeoutMaxMs = 10000;
    static constexpr int RouteResultLimitMinKiB = 128;
    static constexpr int RouteResultLimitMaxKiB = 4096;
    // The route keys that hold a budget, and whether `value` is a valid one for `key` (an integer,
    // or a JSON number with no fraction, within the bounds above).
    static bool isRouteBudgetKey( const QString& key );
    static bool isRouteBudget( const QString& key, const QVariant& value );

    static PreviewDecoderSettings& instance();
    // Whether `value` can be a route's named dissector or the default one: a letter, then up to
    // 127 letters, digits, `_`, `.` or `-`.
    static bool isDissectorName( const QString& value );
    // The user's saved configuration, without pack contributions.
    QVariantMap configuration() const;
    bool setConfiguration( const QVariantMap& configuration, QString* error = nullptr );
    // Whether setConfiguration would take `configuration`, without saving it.
    bool check( const QVariantMap& configuration, QString* error = nullptr ) const;
    QString revision() const;
    // The configuration a session uses: the user's, with the packs' routes merged below the
    // user's routes, the packs' Lua under `packLua` and their Python modules under `packPython`.
    PreviewDecoderSnapshot snapshot() const;
    PreviewDecoderPacks packs() const;
    // The effective stream carriers (snapshot()'s `assemblyCarriers`): the user's, then the
    // packs' valid ones whose names the user's do not take, up to MaxAssemblyCarriers.
    QVariantList assemblyCarriers() const;
    // Replaces the pack contributions; a change discards the warm TShark sessions (changed()). A
    // change of the Python check's results alone restarts nothing (pythonChecked()).
    void setPacks( const PreviewDecoderPacks& packs );
    // E16b: the name of the enabled pack whose Python decoder `decoder` ("<pack-id>/<decoder-id>")
    // is, or an empty string when no enabled pack has that decoder.
    QString pythonDecoderPack( const QString& decoder ) const;
    // #290: the diagnostics of the last TShark Lua failure of the current revision ('' when none),
    // for the TShark / Lua dialog to mark the failing file. noteLuaFailure() ignores a failure of
    // an older revision; any change of the settings, packs or watched files clears it.
    QString luaFailure() const;
    void noteLuaFailure( const QString& revision, const QString& diagnostics );
Q_SIGNALS:
    void changed();
    // E16b: only the Python check's results in packs() changed.
    void pythonChecked();
    void luaFailureChanged();

private:
    PreviewDecoderSettings();
    void invalidate();
    void watchFiles();
    QString luaFailure_;
    PreviewDecoderPacks packs_;
    QVariantMap configuration_;
    QVariantMap fileMetadata_;
    QStringList watchedFiles_;
    QString revision_;
    QFileSystemWatcher watcher_;
    QTimer debounce_;
};
