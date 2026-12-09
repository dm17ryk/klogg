// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "pluginnotices.h"

#include "pluginfeatures.h"
#include <QDir>
#include <QJsonArray>
#include <QRegularExpression>
#include <cmath>

namespace cilogg::plugins {
namespace {
// An optional text property: absent or null gives `fallback`, anything but a string is an error.
bool optionalText( const QJsonObject& params, const char* key, int maximum, QString* text,
                   const QString& fallback = {} )
{
    const auto value = params.value( QLatin1String( key ) );
    if ( value.isUndefined() || value.isNull() ) {
        *text = fallback;
        return true;
    }
    if ( !value.isString() ) {
        return false;
    }
    *text = value.toString().left( maximum );
    return true;
}

bool isActionId( const QString& id )
{
    static const QRegularExpression pattern(
        QRegularExpression::anchoredPattern( "[A-Za-z0-9][A-Za-z0-9_.-]*" ) );
    return id.size() <= MaxNotificationActionChars && pattern.match( id ).hasMatch()
           && id != QLatin1String( "closed" ) && id != QLatin1String( "timed_out" );
}
} // namespace

const QStringList& fileDialogModes()
{
    static const QStringList modes{ QStringLiteral( "open" ), QStringLiteral( "open_many" ),
                                    QStringLiteral( "save" ), QStringLiteral( "directory" ) };
    return modes;
}

const QStringList& messageInputKinds()
{
    static const QStringList kinds{ QStringLiteral( "text" ), QStringLiteral( "secret" ),
                                    QStringLiteral( "choice" ), QStringLiteral( "multiline" ) };
    return kinds;
}

QString checkNotification( const QJsonObject& params, QJsonObject* normalized )
{
    QString title;
    QString text;
    QString tone;
    if ( !optionalText( params, "title", MaxNotificationTitleChars, &title )
         || !optionalText( params, "text", MaxNotificationTextChars, &text )
         || !optionalText( params, "tone", 16, &tone, QStringLiteral( "normal" ) ) ) {
        return QStringLiteral( "A notification's title, text and tone are text." );
    }
    if ( title.trimmed().isEmpty() && text.trimmed().isEmpty() ) {
        return QStringLiteral( "A notification needs a title or a text." );
    }
    if ( !toneNames().contains( tone ) ) {
        return QStringLiteral( "Unknown notification tone: %1" ).arg( tone );
    }
    QJsonObject result{ { "title", title }, { "text", text }, { "tone", tone } };
    const auto icon = params.value( "icon" );
    if ( !icon.isUndefined() && !icon.isNull() ) {
        const auto error = validateIconReference( icon );
        if ( !error.isEmpty() ) {
            return error;
        }
        result.insert( "icon", icon );
    }
    const auto timeout = params.value( "timeout_ms" );
    qint64 timeoutMs = DefaultNotificationTimeoutMs;
    if ( !timeout.isUndefined() && !timeout.isNull() ) {
        const auto value = timeout.toDouble( -1 );
        if ( !timeout.isDouble() || !std::isfinite( value ) || value < 0
             || value > MaxNoticeTimeoutMs || std::floor( value ) != value ) {
            return QStringLiteral( "timeout_ms is 0 (until closed) or a whole number of "
                                   "milliseconds up to 24 hours." );
        }
        timeoutMs = static_cast<qint64>( value );
    }
    result.insert( "timeout_ms", timeoutMs );
    const auto actions = params.value( "actions" );
    if ( !actions.isUndefined() && !actions.isNull()
         && ( !actions.isArray() || actions.toArray().size() > MaxNotificationActions ) ) {
        return QStringLiteral( "actions is a list of at most %1 {id, label} objects." )
            .arg( MaxNotificationActions );
    }
    QJsonArray kept;
    QStringList ids;
    for ( const auto& value : actions.toArray() ) {
        const auto action = value.toObject();
        const auto id = action.value( "id" ).toString();
        const auto label = action.value( "label" ).toString();
        if ( !value.isObject() || !action.value( "id" ).isString() || !isActionId( id )
             || ids.contains( id ) || !action.value( "label" ).isString()
             || label.trimmed().isEmpty() ) {
            return QStringLiteral( "Each notification action needs a unique id (not closed or "
                                   "timed_out) and a label." );
        }
        ids.append( id );
        kept.append(
            QJsonObject{ { "id", id }, { "label", label.left( MaxNotificationActionChars ) } } );
    }
    result.insert( "actions", kept );
    *normalized = result;
    return {};
}

QString checkMessageExtras( const QJsonObject& params, QJsonObject* message )
{
    QString details;
    if ( !optionalText( params, "details", MaxMessageDetailsChars, &details ) ) {
        return QStringLiteral( "details is text." );
    }
    if ( !details.isEmpty() ) {
        message->insert( "details", details );
    }
    const auto checkbox = params.value( "checkbox" );
    if ( !checkbox.isUndefined() && !checkbox.isNull() ) {
        const auto box = checkbox.toObject();
        const auto checked = box.value( "checked" );
        const auto text = box.value( "text" ).toString().left( MaxMessageLabelChars );
        if ( !checkbox.isObject() || !box.value( "text" ).isString() || text.trimmed().isEmpty()
             || ( !checked.isUndefined() && !checked.isBool() ) ) {
            return QStringLiteral( "checkbox is {text, checked}." );
        }
        message->insert( "checkbox",
                         QJsonObject{ { "text", text }, { "checked", checked.toBool( false ) } } );
    }
    const auto input = params.value( "input" );
    if ( input.isUndefined() || input.isNull() ) {
        return {};
    }
    const auto object = input.toObject();
    QString kind;
    QString value;
    QString placeholder;
    if ( !input.isObject() || !optionalText( object, "kind", 16, &kind, QStringLiteral( "text" ) )
         || !messageInputKinds().contains( kind ) ) {
        return QStringLiteral( "input is {kind: text|secret|choice|multiline, value, choices, "
                               "placeholder}." );
    }
    const auto limit
        = kind == QLatin1String( "multiline" ) ? MaxMessageInputChars : MaxMessageLineChars;
    if ( !optionalText( object, "value", limit, &value )
         || !optionalText( object, "placeholder", MaxMessageLabelChars, &placeholder ) ) {
        return QStringLiteral( "An input's value and placeholder are text." );
    }
    QJsonObject normalized{ { "kind", kind }, { "value", value } };
    if ( !placeholder.isEmpty() ) {
        normalized.insert( "placeholder", placeholder );
    }
    if ( kind == QLatin1String( "choice" ) ) {
        const auto choices = object.value( "choices" ).toArray();
        if ( !object.value( "choices" ).isArray() || choices.isEmpty()
             || choices.size() > MaxMessageChoices ) {
            return QStringLiteral( "A choice input needs 1 to %1 choices." )
                .arg( MaxMessageChoices );
        }
        QJsonArray kept;
        for ( const auto& choice : choices ) {
            if ( !choice.isString() ) {
                return QStringLiteral( "Choices are text." );
            }
            kept.append( choice.toString().left( MaxMessageLabelChars ) );
        }
        if ( value.isEmpty() ) {
            normalized.insert( "value", kept.first() );
        }
        else if ( !kept.contains( value ) ) {
            return QStringLiteral( "A choice input's value must be one of its choices." );
        }
        normalized.insert( "choices", kept );
    }
    message->insert( "input", normalized );
    return {};
}

QString checkFileDialog( const QJsonObject& params, QJsonObject* normalized )
{
    QString mode;
    QString title;
    QString filter;
    QString directory;
    QString name;
    if ( !optionalText( params, "mode", 16, &mode, QStringLiteral( "open" ) )
         || !fileDialogModes().contains( mode ) ) {
        return QStringLiteral( "mode is open, open_many, save or directory." );
    }
    if ( !optionalText( params, "title", MaxNotificationTitleChars, &title )
         || !optionalText( params, "filter", MaxFileDialogFilterChars + 1, &filter )
         || !optionalText( params, "directory", 4096, &directory )
         || !optionalText( params, "suggested_name", MaxFileDialogNameChars, &name ) ) {
        return QStringLiteral( "title, filter, directory and suggested_name are text." );
    }
    if ( filter.size() > MaxFileDialogFilterChars ) {
        return QStringLiteral( "filter is at most %1 characters." ).arg( MaxFileDialogFilterChars );
    }
    if ( !directory.isEmpty() && !QDir::isAbsolutePath( directory ) ) {
        return QStringLiteral( "directory must be an absolute path." );
    }
    if ( name.contains( QLatin1Char( '/' ) ) || name.contains( QLatin1Char( '\\' ) ) ) {
        return QStringLiteral( "suggested_name is a file name without a folder." );
    }
    *normalized = { { "mode", mode },
                    { "title", title },
                    { "filter", filter },
                    { "directory", QDir::fromNativeSeparators( directory ) },
                    { "suggested_name", name } };
    return {};
}
} // namespace cilogg::plugins
