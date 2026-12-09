// SPDX-License-Identifier: GPL-3.0-or-later
// A program for the response process step tests (#259b). Its arguments run in order:
//   --record <path>  writes every argument it got (a JSON array) to <path>
//   --print <text>   writes the line <text> to stdout
//   --stderr <text>  writes the line <text> to stderr
//   --sleep <ms>     waits
//   --wait-file <path>  waits until <path> exists (the test makes it), at most WaitFileLimitMs,
//                    then exits with 91 if it never came
//   --exit <code>    exits with <code> at once
// Anything else is only recorded. It exits with 0 at the end.
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStringList>
#include <QThread>
#include <cstdio>

namespace {
// How long --wait-file waits at most, so a test that fails never leaves the program behind.
constexpr qint64 WaitFileLimitMs = 60000;
constexpr unsigned long WaitFilePollMs = 20;
} // namespace

int main( int argc, char** argv )
{
    QCoreApplication app( argc, argv );
    const auto arguments = QCoreApplication::arguments().mid( 1 );
    for ( int index = 0; index < arguments.size(); ++index ) {
        const auto& option = arguments.at( index );
        const auto value = index + 1 < arguments.size() ? arguments.at( index + 1 ) : QString{};
        if ( option == QLatin1String( "--record" ) ) {
            QFile file( value );
            if ( !file.open( QIODevice::WriteOnly ) ) {
                return 90;
            }
            file.write( QJsonDocument( QJsonArray::fromStringList( arguments ) ).toJson() );
            ++index;
        }
        else if ( option == QLatin1String( "--print" ) || option == QLatin1String( "--stderr" ) ) {
            const auto line = ( value + QLatin1Char( '\n' ) ).toLocal8Bit();
            auto* stream = option == QLatin1String( "--print" ) ? stdout : stderr;
            std::fwrite( line.constData(), 1, static_cast<size_t>( line.size() ), stream );
            std::fflush( stream );
            ++index;
        }
        else if ( option == QLatin1String( "--sleep" ) ) {
            QThread::msleep( value.toULong() );
            ++index;
        }
        else if ( option == QLatin1String( "--wait-file" ) ) {
            QElapsedTimer waited;
            waited.start();
            while ( !QFileInfo::exists( value ) ) {
                if ( waited.elapsed() > WaitFileLimitMs ) {
                    return 91;
                }
                QThread::msleep( WaitFilePollMs );
            }
            ++index;
        }
        else if ( option == QLatin1String( "--exit" ) ) {
            return value.toInt();
        }
    }
    return 0;
}
