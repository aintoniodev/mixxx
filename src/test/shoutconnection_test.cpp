#include "engine/sidechain/shoutconnection.h"

#include <gtest/gtest.h>
#include <shoutidjc/shout.h>

#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>

#include "broadcast/defs_broadcast.h"
#include "control/controlobject.h"
#include "engine/sidechain/enginenetworkstream.h"
#include "errordialoghandler.h"
#include "recording/defs_recording.h"
#include "test/mixxxtest.h"
#include "util/fifo.h"

namespace {

// Only limits how long a broken implementation can hang a test
constexpr int kTimeoutMillis = 30000;
// Far beyond kTimeoutMillis, so only an interrupted wait can pass
constexpr double kLongDelaySeconds = 600;

class ShoutConnectionTest : public MixxxTest {
  protected:
    ShoutConnectionTest()
            : m_broadcastEnabled(ConfigKey(BROADCAST_PREF_KEY, "enabled")),
              m_sampleRate(ConfigKey("[App]", "samplerate")),
              m_stream(2, 0) {
        m_broadcastEnabled.set(1);
        m_sampleRate.set(44100);
        ErrorDialogHandler::setEnabled(false);
        shout_init();

        QObject::connect(&m_server, &QTcpServer::newConnection, &m_server, [this] {
            QTcpSocket* pSocket = m_server.nextPendingConnection();
            m_pSocket = pSocket;
            QObject::connect(pSocket, &QTcpSocket::readyRead, pSocket, [this, pSocket] {
                const QByteArray data = pSocket->readAll();
                if (m_serverAnswers && data.contains("\r\n\r\n")) {
                    pSocket->write("HTTP/1.0 200 OK\r\n\r\n");
                }
            });
        });
        EXPECT_TRUE(m_server.listen(QHostAddress::LocalHost));
        m_port = m_server.serverPort();

        m_pProfile = BroadcastProfilePtr::create(QStringLiteral("test"));
        m_pProfile->setHost(QStringLiteral("127.0.0.1"));
        m_pProfile->setPort(m_port);
        m_pProfile->setServertype(BROADCAST_SERVER_ICECAST2);
        m_pProfile->setMountPoint(QStringLiteral("/test"));
        m_pProfile->setLogin(QStringLiteral("source"));
        m_pProfile->setPassword(QStringLiteral("test"));
        m_pProfile->setFormat(ENCODING_MP3);
        m_pProfile->setReconnectFirstDelay(kLongDelaySeconds);
        m_pProfile->setReconnectPeriod(kLongDelaySeconds);
        m_pProfile->setEnabled(true);

        m_pConnection = ShoutConnectionPtr::create(m_pProfile, config());
        m_stream.addOutputWorker(m_pConnection);
    }

    ~ShoutConnectionTest() override {
        destroyConnection();
        ErrorDialogHandler::setEnabled(true);
    }

    void destroyConnection() {
        if (m_pConnection) {
            m_stream.removeOutputWorker(m_pConnection);
            m_pConnection.reset();
        }
    }

    bool waitForStatus(int status) {
        return QTest::qWaitFor(
                [this, status] { return m_pProfile->connectionStatus() == status; },
                kTimeoutMillis);
    }

    bool connectToServer() {
        return m_pConnection->serverConnect() &&
                waitForStatus(BroadcastProfile::STATUS_CONNECTED);
    }

    // Feeds audio like the sound device thread does until the condition is met.
    template<typename Condition>
    bool streamUntil(Condition condition) {
        const std::vector<CSAMPLE> buffer(8192, 0.5f);
        return QTest::qWaitFor(
                [this, &buffer, &condition] {
                    const auto pFifo = m_pConnection->getOutputFifo();
                    const int count = std::min(pFifo->writeAvailable(),
                            static_cast<int>(buffer.size()));
                    if (m_pConnection->threadWaiting() && count > 0) {
                        pFifo->write(buffer.data(), count);
                        m_pConnection->outputAvailable();
                    }
                    return condition();
                },
                kTimeoutMillis);
    }

    // Takes the server down and waits until the connection is in its retry wait
    bool loseServer() {
        m_server.close();
        m_pSocket->abort();
        return streamUntil([this] {
            return m_pProfile->connectionStatus() == BroadcastProfile::STATUS_FAILURE;
        });
    }

    ControlObject m_broadcastEnabled;
    ControlObject m_sampleRate;
    QTcpServer m_server;
    QTcpSocket* m_pSocket = nullptr;
    bool m_serverAnswers = true;
    int m_port = 0;
    BroadcastProfilePtr m_pProfile;
    EngineNetworkStream m_stream;
    ShoutConnectionPtr m_pConnection;
};

TEST_F(ShoutConnectionTest, DisablingBroadcastingInterruptsReconnectWait) {
    ASSERT_TRUE(connectToServer());
    ASSERT_TRUE(loseServer());

    // As BroadcastManager does
    m_broadcastEnabled.set(0);
    m_pConnection->wake();

    EXPECT_TRUE(m_pConnection->wait(kTimeoutMillis));
    EXPECT_EQ(BroadcastProfile::STATUS_UNCONNECTED, m_pProfile->connectionStatus());
}

TEST_F(ShoutConnectionTest, DisablingProfileInterruptsReconnectWait) {
    ASSERT_TRUE(connectToServer());
    ASSERT_TRUE(loseServer());

    m_pProfile->setEnabled(false);

    EXPECT_TRUE(m_pConnection->wait(kTimeoutMillis));
    EXPECT_EQ(BroadcastProfile::STATUS_UNCONNECTED, m_pProfile->connectionStatus());
}

TEST_F(ShoutConnectionTest, ProfileCanBeEnabledAgainRightAfterDisabling) {
    ASSERT_TRUE(connectToServer());
    ASSERT_TRUE(loseServer());
    ASSERT_TRUE(m_server.listen(QHostAddress::LocalHost, m_port));
    m_pProfile->setReconnectFirstDelay(0);

    // The thread has no chance to end in between. It must not resume the old
    // reconnect wait, but start over with the new settings.
    m_pProfile->setEnabled(false);
    m_pProfile->setEnabled(true);
    m_pConnection->applySettings();

    EXPECT_TRUE(waitForStatus(BroadcastProfile::STATUS_CONNECTED));
    EXPECT_TRUE(m_pConnection->isRunning());
}

TEST_F(ShoutConnectionTest, ProfileDisabledAgainStaysDisconnected) {
    ASSERT_TRUE(connectToServer());

    m_pProfile->setEnabled(false);
    m_pProfile->setEnabled(true);
    m_pConnection->applySettings();
    m_pProfile->setEnabled(false);

    ASSERT_TRUE(m_pConnection->wait(kTimeoutMillis));
    // Deliver finished(), which must not start the thread again
    QCoreApplication::processEvents();
    EXPECT_FALSE(m_pConnection->isRunning());
    EXPECT_EQ(BroadcastProfile::STATUS_UNCONNECTED, m_pProfile->connectionStatus());
}

TEST_F(ShoutConnectionTest, DestroyedWhileWaitingToReconnect) {
    ASSERT_TRUE(connectToServer());
    ASSERT_TRUE(loseServer());

    destroyConnection();
}

TEST_F(ShoutConnectionTest, DestroyedWhileConnectionIsPending) {
    m_serverAnswers = false;
    ASSERT_TRUE(m_pConnection->serverConnect());
    ASSERT_TRUE(QTest::qWaitFor([this] { return m_pSocket != nullptr; }, kTimeoutMillis));

    destroyConnection();
}

TEST_F(ShoutConnectionTest, ReconnectWhileStreamingKeepsFifoConsistent) {
    m_pProfile->setReconnectFirstDelay(0);
    ASSERT_TRUE(connectToServer());
    const QTcpSocket* pFirstSocket = m_pSocket;

    // Only the stream breaks, the server accepts the reconnect
    m_pSocket->abort();
    const auto pFifo = m_pConnection->getOutputFifo();
    ASSERT_TRUE(streamUntil([this, pFirstSocket] {
        return m_pSocket != pFirstSocket &&
                m_pProfile->connectionStatus() == BroadcastProfile::STATUS_CONNECTED;
    }));
    // Give the thread the time to finish the interrupted iteration
    int chunks = 0;
    streamUntil([&chunks, &pFifo] {
        EXPECT_GE(pFifo->writeAvailable(), 0);
        return ++chunks > 100;
    });
}

} // namespace
