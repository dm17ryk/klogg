// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The parts of Configuration that need Qt Gui or Widgets: the main font, the search highlight
// colours and the style. They live in klogg_settings_gui so that configuration.cpp, and with it
// the command-line cilogg_grep, needs only Qt Core (#295). Configuration stores the font as
// family and point size and the colours as "#AARRGGBB", which is also how they are saved.

#include <mutex>

#include <QColor>
#include <QFont>
#include <QFontInfo>

#include "configuration.h"
#include "log.h"
#include "styles.h"

namespace {
std::once_flag fontInitFlag;

QColor colorFromName( const QString& name )
{
#if QT_VERSION <= QT_VERSION_CHECK( 6, 4, 0 )
    QColor color;
    color.setNamedColor( name );
    return color;
#else
    return QColor::fromString( name );
#endif
}
} // namespace

QFont Configuration::mainFont() const
{
    QFont font( mainFontFamily_, mainFontSize_ );
    font.setStyleHint( QFont::Courier, QFont::PreferOutline );

    std::call_once( fontInitFlag, [ &font ]() {
        QFontInfo fi( font );
        LOG_INFO << "DefaultConfiguration font is " << fi.family().toStdString() << ": "
                 << fi.pointSize();
    } );

    return font;
}

void Configuration::setMainFont( QFont newFont )
{
    LOG_DEBUG << "Configuration::setMainFont";

    // What saveToStorage() has always written: the family and size the font resolves to.
    const QFontInfo fi( newFont );
    mainFontFamily_ = fi.family();
    mainFontSize_ = fi.pointSize();
}

QColor Configuration::mainSearchBackColor() const
{
    return colorFromName( mainSearchBackColor_ );
}

void Configuration::setMainSearchBackColor( QColor color )
{
    mainSearchBackColor_ = color.name( QColor::HexArgb );
}

QColor Configuration::qfBackColor() const
{
    return colorFromName( qfBackColor_ );
}

void Configuration::setQfBackColor( QColor color )
{
    qfBackColor_ = color.name( QColor::HexArgb );
}

QString Configuration::style() const
{
    const auto styles = StyleManager::availableStyles();
    if ( styles.contains( style_ ) ) {
        return style_;
    }
    const auto platformStyle = StyleManager::defaultPlatformStyle();
    if ( styles.contains( platformStyle ) || styles.isEmpty() ) {
        return platformStyle;
    }
    return styles.front();
}
