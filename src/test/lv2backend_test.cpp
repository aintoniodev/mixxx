#include "effects/backends/lv2/lv2backend.h"

#include <gtest/gtest.h>

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "test/mixxxtest.h"

namespace {

const QString kPrefixes = QStringLiteral(
        "@prefix lv2: <http://lv2plug.in/ns/lv2core#> .\n"
        "@prefix dman: <http://lv2plug.in/ns/ext/dynmanifest#> .\n"
        "@prefix doap: <http://usefulinc.com/ns/doap#> .\n"
        "@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .\n");

// Both have the same length
const QString kRequiredFeature = QStringLiteral("lv2:requiredFeature");
const QString kOptionalFeature = QStringLiteral("lv2:optionalFeature");

QString uriOf(const QString& name) {
    return QStringLiteral("urn:mixxx:test:") + name;
}

QString featureStatement(const QString& name, const QString& predicate) {
    return QStringLiteral("<%1> %2 <urn:mixxx:test:feature> .\n").arg(uriOf(name), predicate);
}

QString description(const QString& name, int numChannels = 2) {
    QString ttl = QStringLiteral("<%1> a lv2:Plugin ; doap:name \"%2\" .\n")
                          .arg(uriOf(name), name);
    int index = 0;
    for (const auto* pDirection : {"Input", "Output"}) {
        for (int i = 0; i < numChannels; ++i) {
            ttl += QStringLiteral(
                    "<%1> lv2:port [ a lv2:AudioPort , lv2:%2Port ; lv2:index %3 ;"
                    " lv2:symbol \"p%3\" ; lv2:name \"p%3\" ] .\n")
                           .arg(uriOf(name), QLatin1String(pDirection))
                           .arg(index++);
        }
    }
    return ttl;
}

class LV2BackendTest : public MixxxTest {
  protected:
    void SetUp() override {
        m_oldLv2Path = qgetenv("LV2_PATH");
        ASSERT_TRUE(getTestDataDir().mkdir(QStringLiteral("lv2")));
        m_lv2Dir = QDir(getTestDataDir().filePath(QStringLiteral("lv2")));
        qputenv("LV2_PATH", m_lv2Dir.path().toLocal8Bit());
        m_cacheFile = getTestDataDir().filePath(QStringLiteral("rejected.json"));
    }

    void TearDown() override {
        if (m_oldLv2Path.isNull()) {
            qunsetenv("LV2_PATH");
        } else {
            qputenv("LV2_PATH", m_oldLv2Path);
        }
    }

    QString bundleFile(const QString& name, const QString& fileName) const {
        return m_lv2Dir.filePath(name + QStringLiteral(".lv2/") + fileName);
    }

    void writeFile(const QString& path, const QString& content) {
        QFile file(path);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        const QByteArray data = (kPrefixes + content).toUtf8();
        ASSERT_EQ(data.size(), file.write(data));
    }

    void addBundle(const QString& name,
            const QString& pluginTtl,
            const QString& manifestExtra = QString()) {
        ASSERT_TRUE(m_lv2Dir.mkpath(name + QStringLiteral(".lv2")));
        writeFile(bundleFile(name, QStringLiteral("manifest.ttl")),
                QStringLiteral("<%1> a lv2:Plugin ; lv2:binary <x.so> ;"
                               " rdfs:seeAlso <plugin.ttl> .\n")
                                .arg(uriOf(name)) +
                        manifestExtra);
        writeFile(bundleFile(name, QStringLiteral("plugin.ttl")), pluginTtl);
    }

    /// Simulates a new session of Mixxx
    QStringList availablePlugins() const {
        QStringList ids = LV2Backend(m_cacheFile).getEffectIds();
        ids.sort();
        return ids;
    }

    QJsonObject readCache() const {
        QFile file(m_cacheFile);
        if (!file.open(QIODevice::ReadOnly)) {
            return {};
        }
        return QJsonDocument::fromJson(file.readAll()).object();
    }

    QStringList cachedPlugins() const {
        return readCache()
                .value(QStringLiteral("rejected_plugins"))
                .toVariant()
                .toStringList();
    }

    void writeCache(const QByteArray& content) {
        QFile file(m_cacheFile);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_EQ(content.size(), file.write(content));
    }

    /// Marks a supported plugin as rejected. It disappears for as long as the
    /// cache is considered valid, which makes the use of the cache observable.
    void forgeRejection(const QString& name) {
        QJsonObject cache = readCache();
        ASSERT_FALSE(cache.isEmpty());
        QJsonArray plugins = cache.value(QStringLiteral("rejected_plugins")).toArray();
        plugins.append(uriOf(name));
        cache.insert(QStringLiteral("rejected_plugins"), plugins);
        writeCache(QJsonDocument(cache).toJson());
    }

    /// One supported plugin that is marked as rejected, and one that really is
    void setUpForgedCache() {
        addBundle(QStringLiteral("good"), description(QStringLiteral("good")));
        addBundle(QStringLiteral("mono"), description(QStringLiteral("mono"), 1));
        ASSERT_EQ(QStringList{uriOf(QStringLiteral("good"))}, availablePlugins());
        forgeRejection(QStringLiteral("good"));
        ASSERT_EQ(QStringList{}, availablePlugins());
    }

    QDir m_lv2Dir;
    QString m_cacheFile;

  private:
    QByteArray m_oldLv2Path;
};

TEST_F(LV2BackendTest, OnlyRejectedPluginsAreRemembered) {
    addBundle(QStringLiteral("good"), description(QStringLiteral("good")));
    addBundle(QStringLiteral("mono"), description(QStringLiteral("mono"), 1));
    addBundle(QStringLiteral("feature"),
            description(QStringLiteral("feature")) +
                    featureStatement(QStringLiteral("feature"), kRequiredFeature));

    const QStringList expected{uriOf(QStringLiteral("good"))};
    for (int session = 0; session < 3; ++session) {
        EXPECT_EQ(expected, availablePlugins());
        EXPECT_EQ((QStringList{uriOf(QStringLiteral("feature")),
                          uriOf(QStringLiteral("mono"))}),
                cachedPlugins());
    }
}

TEST_F(LV2BackendTest, RejectedPluginsStayAccessible) {
    addBundle(QStringLiteral("good"), description(QStringLiteral("good")));
    addBundle(QStringLiteral("mono"), description(QStringLiteral("mono"), 1));
    const QString mono = uriOf(QStringLiteral("mono"));

    for (int session = 0; session < 2; ++session) {
        const LV2Backend backend(m_cacheFile);
        EXPECT_EQ((QSet<QString>{mono, uriOf(QStringLiteral("good"))}),
                backend.getDiscoveredPluginIds());
        EXPECT_FALSE(backend.canInstantiateEffect(mono));
        const auto pManifest = backend.getLV2Manifest(mono);
        ASSERT_TRUE(pManifest);
        EXPECT_EQ(pManifest, backend.getManifest(mono));
        EXPECT_EQ(LV2Manifest::IO_NOT_STEREO, pManifest->getStatus());
        EXPECT_EQ(EffectBackendType::LV2, pManifest->backendType());
        EXPECT_QSTRING_EQ(QStringLiteral("mono"), pManifest->name());
        EXPECT_EQ(2, backend.getManifests().size());
        EXPECT_FALSE(backend.canInstantiateEffect(mono));
        EXPECT_EQ(QList<QString>{uriOf(QStringLiteral("good"))}, backend.getEffectIds());
        EXPECT_FALSE(backend.getManifest(QStringLiteral("urn:unknown")));
    }
}

TEST_F(LV2BackendTest, ChangedContentWithSameSizeAndTime) {
    const QString name = QStringLiteral("plugin");
    addBundle(name, description(name) + featureStatement(name, kRequiredFeature));
    ASSERT_EQ(QStringList{}, availablePlugins());
    ASSERT_EQ(QStringList{uriOf(name)}, cachedPlugins());

    const QString path = bundleFile(name, QStringLiteral("plugin.ttl"));
    const QFileInfo before(path);
    const qint64 size = before.size();
    const QDateTime modified = before.lastModified();
    writeFile(path, description(name) + featureStatement(name, kOptionalFeature));
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::ReadWrite));
    ASSERT_TRUE(file.setFileTime(modified, QFileDevice::FileModificationTime));
    file.close();
    const QFileInfo after(path);
    ASSERT_EQ(size, after.size());
    ASSERT_EQ(modified, after.lastModified());

    EXPECT_EQ(QStringList{uriOf(name)}, availablePlugins());
}

TEST_F(LV2BackendTest, ChangedManifest) {
    const QString name = QStringLiteral("plugin");
    addBundle(name, description(name), featureStatement(name, kRequiredFeature));
    ASSERT_EQ(QStringList{}, availablePlugins());
    ASSERT_EQ(QStringList{}, availablePlugins());

    addBundle(name, description(name), featureStatement(name, kOptionalFeature));
    EXPECT_EQ(QStringList{uriOf(name)}, availablePlugins());
}

TEST_F(LV2BackendTest, ReferencedFileOutsideOfTheBundle) {
    const QString name = QStringLiteral("plugin");
    // The file with the second channel does not exist yet
    addBundle(name,
            description(name, 1),
            QStringLiteral("<%1> rdfs:seeAlso <../../extra.ttl> .\n").arg(uriOf(name)));
    ASSERT_EQ(QStringList{}, availablePlugins());
    ASSERT_EQ(QStringList{}, availablePlugins());

    writeFile(getTestDataDir().filePath(QStringLiteral("extra.ttl")),
            QStringLiteral("<%1> lv2:port"
                           " [ a lv2:AudioPort , lv2:InputPort ; lv2:index 2 ;"
                           " lv2:symbol \"a\" ; lv2:name \"a\" ] ,"
                           " [ a lv2:AudioPort , lv2:OutputPort ; lv2:index 3 ;"
                           " lv2:symbol \"b\" ; lv2:name \"b\" ] .\n")
                    .arg(uriOf(name)));
    EXPECT_EQ(QStringList{uriOf(name)}, availablePlugins());
}

TEST_F(LV2BackendTest, AddedBundleInvalidatesCache) {
    setUpForgedCache();
    addBundle(QStringLiteral("new"), description(QStringLiteral("new")));
    EXPECT_EQ((QStringList{uriOf(QStringLiteral("good")), uriOf(QStringLiteral("new"))}),
            availablePlugins());
}

TEST_F(LV2BackendTest, RemovedBundleInvalidatesCache) {
    setUpForgedCache();
    ASSERT_TRUE(QDir(m_lv2Dir.filePath(QStringLiteral("mono.lv2"))).removeRecursively());
    EXPECT_EQ(QStringList{uriOf(QStringLiteral("good"))}, availablePlugins());
}

TEST_F(LV2BackendTest, MovedBundleInvalidatesCache) {
    setUpForgedCache();
    ASSERT_TRUE(m_lv2Dir.rename(QStringLiteral("mono.lv2"), QStringLiteral("moved.lv2")));
    EXPECT_EQ(QStringList{uriOf(QStringLiteral("good"))}, availablePlugins());
}

TEST_F(LV2BackendTest, OtherFingerprintInvalidatesCache) {
    // This is what happens after an update of Mixxx
    setUpForgedCache();
    QJsonObject cache = readCache();
    cache.insert(QStringLiteral("fingerprint"), QStringLiteral("0123"));
    writeCache(QJsonDocument(cache).toJson());
    EXPECT_EQ(QStringList{uriOf(QStringLiteral("good"))}, availablePlugins());
    EXPECT_EQ(QStringList{uriOf(QStringLiteral("mono"))}, cachedPlugins());
}

TEST_F(LV2BackendTest, CorruptCacheIsReplaced) {
    setUpForgedCache();
    QFile file(m_cacheFile);
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    const QByteArray valid = file.readAll();
    file.close();
    for (const QByteArray& content : {QByteArray(),
                 valid.left(valid.size() / 2),
                 valid.left(valid.size() - 3),
                 QByteArray("\0\xff\x01garbage", 10),
                 QByteArray("[]"),
                 QByteArray("{\"fingerprint\": 1, \"rejected_plugins\": 2}")}) {
        writeCache(content);
        EXPECT_EQ(QStringList{uriOf(QStringLiteral("good"))}, availablePlugins());
        EXPECT_EQ(QStringList{uriOf(QStringLiteral("mono"))}, cachedPlugins());
    }
}

TEST_F(LV2BackendTest, UnwritableCache) {
    addBundle(QStringLiteral("good"), description(QStringLiteral("good")));
    addBundle(QStringLiteral("mono"), description(QStringLiteral("mono"), 1));
    m_cacheFile = getTestDataDir().filePath(QStringLiteral("missing/rejected.json"));
    EXPECT_EQ(QStringList{uriOf(QStringLiteral("good"))}, availablePlugins());
    EXPECT_EQ(QStringList{uriOf(QStringLiteral("good"))}, availablePlugins());
    // Neither readable nor writable as a file
    m_cacheFile = getTestDataDir().path();
    EXPECT_EQ(QStringList{uriOf(QStringLiteral("good"))}, availablePlugins());
}

TEST_F(LV2BackendTest, UnparsablePluginIsNotRemembered) {
    addBundle(QStringLiteral("broken"), QStringLiteral("this is not Turtle"));
    addBundle(QStringLiteral("mono"), description(QStringLiteral("mono"), 1));
    EXPECT_EQ(QStringList{}, availablePlugins());
    EXPECT_EQ(QStringList{uriOf(QStringLiteral("mono"))}, cachedPlugins());
}

TEST_F(LV2BackendTest, UnreadableFileDisablesCache) {
    const QString name = QStringLiteral("plugin");
    addBundle(name, description(name));
    addBundle(QStringLiteral("mono"), description(QStringLiteral("mono"), 1));
    const QString path = bundleFile(name, QStringLiteral("plugin.ttl"));
    ASSERT_TRUE(QFile::setPermissions(path, QFileDevice::Permissions()));
    if (QFile(path).open(QIODevice::ReadOnly)) {
        GTEST_SKIP() << "Permissions are not enforced for this user";
    }
    EXPECT_EQ(QStringList{}, availablePlugins());
    EXPECT_FALSE(QFileInfo::exists(m_cacheFile));

    ASSERT_TRUE(QFile::setPermissions(path, QFileDevice::ReadOwner));
    EXPECT_EQ(QStringList{uriOf(name)}, availablePlugins());
}

TEST_F(LV2BackendTest, UnpredictablePluginsDisableCache) {
    addBundle(QStringLiteral("mono"),
            description(QStringLiteral("mono"), 1),
            QStringLiteral("<urn:mixxx:test:dynamic> a dman:DynManifest ; lv2:binary <x.so> .\n"));
    EXPECT_EQ(QStringList{}, availablePlugins());
    EXPECT_FALSE(QFileInfo::exists(m_cacheFile));

    addBundle(QStringLiteral("mono"),
            description(QStringLiteral("mono"), 1),
            QStringLiteral("<%1> lv2:prototype <urn:mixxx:test:prototype> .\n")
                    .arg(uriOf(QStringLiteral("mono"))));
    EXPECT_EQ(QStringList{}, availablePlugins());
    EXPECT_FALSE(QFileInfo::exists(m_cacheFile));

    addBundle(QStringLiteral("mono"), description(QStringLiteral("mono"), 1));
    EXPECT_EQ(QStringList{}, availablePlugins());
    EXPECT_TRUE(QFileInfo::exists(m_cacheFile));
}

} // namespace
