// dm17ryk/klogg#229: an instance started by the updater inherits the environment of the
// instance it replaces. When its TEMP differed from that of later starts, every later start
// (a second GUI start, a Commander or MCP client) missed it and became a second primary.

#include <catch2/catch.hpp>

#include <QByteArray>
#include <QDir>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QUuid>

#include <atomic>
#include <memory>

#include <kdsingleapplication.h>

#ifdef Q_OS_WIN

namespace {

// Points TMP and TEMP (what QDir::tempPath() follows on Windows) at `path`; restores both.
class ScopedTempEnvironment {
  public:
    ScopedTempEnvironment()
        : tmp_( qgetenv( "TMP" ) )
        , temp_( qgetenv( "TEMP" ) )
        , hadTmp_( qEnvironmentVariableIsSet( "TMP" ) )
        , hadTemp_( qEnvironmentVariableIsSet( "TEMP" ) )
    {
    }

    ~ScopedTempEnvironment()
    {
        restore( "TMP", hadTmp_, tmp_ );
        restore( "TEMP", hadTemp_, temp_ );
    }

    ScopedTempEnvironment( const ScopedTempEnvironment& ) = delete;
    ScopedTempEnvironment& operator=( const ScopedTempEnvironment& ) = delete;

    static void point( const QString& path )
    {
        const auto native = QDir::toNativeSeparators( path ).toLocal8Bit();
        qputenv( "TMP", native );
        qputenv( "TEMP", native );
    }

  private:
    static void restore( const char* name, bool wasSet, const QByteArray& value )
    {
        if ( wasSet ) {
            qputenv( name, value );
        }
        else {
            qunsetenv( name );
        }
    }

    QByteArray tmp_;
    QByteArray temp_;
    bool hadTmp_;
    bool hadTemp_;
};

bool sameDirectory( const QString& left, const QString& right )
{
    return QFileInfo( left ).canonicalFilePath().compare( QFileInfo( right ).canonicalFilePath(),
                                                           Qt::CaseInsensitive )
           == 0;
}

// The already running instance: it owns its event loop, as the real primary does, so the
// test's own thread can play the second start and block in sendMessage().
class PrimaryInstanceThread : public QThread {
  public:
    explicit PrimaryInstanceThread( QString name )
        : name_( std::move( name ) )
    {
    }

    // A failed assertion unwinds through here: stop the event loop first, as destroying a
    // running QThread aborts the whole test process.
    ~PrimaryInstanceThread() override
    {
        quit();
        wait();
    }

    PrimaryInstanceThread( const PrimaryInstanceThread& ) = delete;
    PrimaryInstanceThread& operator=( const PrimaryInstanceThread& ) = delete;

    void waitUntilElected()
    {
        elected_.acquire();
    }

    bool isPrimary() const
    {
        return isPrimary_.load();
    }

    QByteArray received() const
    {
        QMutexLocker lock( &mutex_ );
        return received_;
    }

  protected:
    void run() override
    {
        KDSingleApplication instance( name_ );
        isPrimary_ = instance.isPrimaryInstance();
        QObject::connect(
            &instance, &KDSingleApplication::messageReceived, &instance,
            [ this ]( const QByteArray& message ) {
                QMutexLocker lock( &mutex_ );
                received_ = message;
            },
            Qt::DirectConnection );
        elected_.release();
        exec();
    }

  private:
    QString name_;
    QSemaphore elected_;
    std::atomic<bool> isPrimary_{ false };
    mutable QMutex mutex_;
    QByteArray received_;
};

} // namespace

TEST_CASE( "A later start reaches the running instance whatever TEMP it was started with",
           "[singleinstance][updater]" )
{
    QTemporaryDir updaterTemp;
    QTemporaryDir laterStartTemp;
    REQUIRE( updaterTemp.isValid() );
    REQUIRE( laterStartTemp.isValid() );

    // A name of its own: never the running CILogg's "cilogg.exe".
    const auto name = QStringLiteral( "cilogg-test-229-%1.exe" )
                          .arg( QUuid::createUuid().toString( QUuid::WithoutBraces ) );

    ScopedTempEnvironment environment;

    // The updater relaunches CILogg with the environment of the instance it replaced.
    ScopedTempEnvironment::point( updaterTemp.path() );
    REQUIRE( sameDirectory( QDir::tempPath(), updaterTemp.path() ) );

    PrimaryInstanceThread running( name );
    running.start();
    running.waitUntilElected();
    REQUIRE( running.isPrimary() );

    // A start from Explorer, a Commander CLI or an MCP client has a different TEMP.
    ScopedTempEnvironment::point( laterStartTemp.path() );
    REQUIRE( sameDirectory( QDir::tempPath(), laterStartTemp.path() ) );

    {
        KDSingleApplication laterStart( name );
        CHECK_FALSE( laterStart.isPrimaryInstance() );
        if ( !laterStart.isPrimaryInstance() ) {
            const QByteArray message( "hand over to the running instance" );
            REQUIRE( laterStart.sendMessageWithTimeout( message, 5000 ) );
            CHECK( QTest::qWaitFor( [ & ] { return running.received() == message; }, 5000 ) );
        }
    }

    running.quit();
    REQUIRE( running.wait( 5000 ) );
}

#endif
