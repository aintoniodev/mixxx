#include "library/browse/browsethread.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QStandardItem>
#include <QTemporaryDir>
#include <functional>
#include <memory>

#include "library/browse/browsetablemodel.h"
#include "library/proxytrackmodel.h"
#include "mixer/playerinfo.h"
#include "test/librarytest.h"

namespace {

// Only an upper bound that keeps a broken test from running forever
constexpr qint64 kTimeoutMillis = 60000;

class BrowseThreadTest : public LibraryTest {
  protected:
    BrowseThreadTest() {
        PlayerInfo::create();
        m_pModel = std::make_unique<BrowseTableModel>(
                nullptr, trackCollectionManager(), nullptr);
        const auto pThread = BrowseThread::getInstanceRef();
        QObject::connect(pThread.data(),
                &BrowseThread::clearModel,
                m_pModel.get(),
                [this] {
                    m_started = true;
                    m_batches = 0;
                });
        QObject::connect(pThread.data(),
                &BrowseThread::rowsAppended,
                m_pModel.get(),
                [this] { ++m_batches; });
    }
    ~BrowseThreadTest() override {
        m_pModel.reset();
        PlayerInfo::destroy();
    }

    // The files are empty, i.e. their metadata cannot be read, but they must
    // be listed nevertheless.
    static QSet<QString> createFiles(const QString& dir, const QString& prefix, int count) {
        QSet<QString> names;
        for (int i = 0; i < count; ++i) {
            const QString name = QStringLiteral("%1%2.mp3").arg(prefix).arg(i, 4, 10, QChar('0'));
            QFile file(QDir(dir).filePath(name));
            EXPECT_TRUE(file.open(QIODevice::WriteOnly));
            names.insert(name);
        }
        return names;
    }

    bool processEventsUntil(const std::function<bool()>& condition) {
        QElapsedTimer timer;
        timer.start();
        while (!condition()) {
            if (timer.elapsed() > kTimeoutMillis) {
                return false;
            }
            application()->processEvents(QEventLoop::AllEvents, 10);
        }
        return true;
    }

    // Returns after the thread has started to read the folder. A request is
    // ignored if the thread is not waiting for one yet, then try again.
    bool open(const QString& dir) {
        m_started = false;
        return processEventsUntil([&] {
            m_pModel->setPath(mixxx::FileAccess(mixxx::FileInfo(dir)));
            QElapsedTimer timer;
            timer.start();
            while (!m_started && timer.elapsed() < 500) {
                application()->processEvents(QEventLoop::AllEvents, 10);
            }
            return m_started;
        });
    }

    QSet<QString> listedNames() const {
        QSet<QString> names;
        for (int row = 0; row < m_pModel->rowCount(); ++row) {
            names.insert(m_pModel->index(row, COLUMN_FILENAME).data().toString());
        }
        return names;
    }

    std::unique_ptr<BrowseTableModel> m_pModel;
    bool m_started = false;
    int m_batches = 0;
};

TEST_F(BrowseThreadTest, listsEveryFileOnceInFewBatches) {
    QTemporaryDir dir;
    const auto names = createFiles(dir.path(), "a", 995);
    QFile textFile(QDir(dir.path()).filePath("notes.txt"));
    ASSERT_TRUE(textFile.open(QIODevice::WriteOnly));

    // Every batch makes the GUI repaint the table. No matter how fast the files
    // are read, there must not be more than one batch each 200 ms, in addition
    // to the first and the last one.
    QElapsedTimer timer;
    timer.start();
    ASSERT_TRUE(open(dir.path()));
    ASSERT_TRUE(processEventsUntil([&] { return m_pModel->rowCount() >= names.size(); }));
    EXPECT_LE(m_batches, 2 + timer.elapsed() / 200);

    application()->processEvents();
    EXPECT_EQ(names.size(), m_pModel->rowCount());
    EXPECT_EQ(names, listedNames());
}

TEST_F(BrowseThreadTest, changeFolderMidway) {
    QTemporaryDir first;
    QTemporaryDir second;
    createFiles(first.path(), "a", 1000);
    const auto names = createFiles(second.path(), "b", 25);

    ASSERT_TRUE(open(first.path()));
    ASSERT_TRUE(processEventsUntil([&] { return m_pModel->rowCount() > 0; }));
    ASSERT_TRUE(open(second.path()));
    ASSERT_TRUE(processEventsUntil([&] { return listedNames() == names; }));
    EXPECT_EQ(names.size(), m_pModel->rowCount());
}

TEST_F(BrowseThreadTest, stopMidway) {
    QTemporaryDir dir;
    createFiles(dir.path(), "a", 1000);
    ASSERT_TRUE(open(dir.path()));
    ASSERT_TRUE(processEventsUntil([&] { return m_pModel->rowCount() > 0; }));
    // Joins the thread if this is the last reference, must not wait for
    // the event loop of this thread.
    m_pModel->releaseBrowseThread();
    const int rowCount = m_pModel->rowCount();
    EXPECT_GE(rowCount, 1);
    EXPECT_LE(rowCount, 1000);
}

TEST_F(BrowseThreadTest, emptyFolderClearsTheTable) {
    QTemporaryDir full;
    QTemporaryDir empty;
    createFiles(full.path(), "a", 5);
    ASSERT_TRUE(open(full.path()));
    ASSERT_TRUE(processEventsUntil([&] { return m_pModel->rowCount() == 5; }));

    ASSERT_TRUE(open(empty.path()));
    ASSERT_TRUE(processEventsUntil([&] { return m_batches > 0; }));
    EXPECT_EQ(0, m_pModel->rowCount());
}

TEST_F(BrowseThreadTest, sortWhileLoading) {
    QTemporaryDir dir;
    const auto names = createFiles(dir.path(), "a", 500);
    ProxyTrackModel proxy(m_pModel.get());
    proxy.setSortRole(Qt::UserRole);
    proxy.setDynamicSortFilter(true);
    proxy.sort(COLUMN_FILENAME, Qt::AscendingOrder);

    ASSERT_TRUE(open(dir.path()));
    ASSERT_TRUE(processEventsUntil([&] { return m_pModel->rowCount() > 0; }));
    proxy.sort(COLUMN_FILENAME, Qt::DescendingOrder);
    ASSERT_TRUE(processEventsUntil([&] { return m_pModel->rowCount() >= names.size(); }));

    ASSERT_EQ(names.size(), proxy.rowCount());
    for (int row = 1; row < proxy.rowCount(); ++row) {
        EXPECT_GT(proxy.index(row - 1, COLUMN_FILENAME).data().toString(),
                proxy.index(row, COLUMN_FILENAME).data().toString());
    }
}

} // namespace
