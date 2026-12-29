#include "effects/backends/lv2/lv2rejectedpluginscache.h"

#include <lv2/core/lv2.h>
#include <lv2/dynmanifest/dynmanifest.h>

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStringList>
#include <QtDebug>
#include <memory>
#include <utility>

#include "effects/backends/lv2/lv2manifest.h"
#include "util/versionstore.h"

namespace {

const QString kFingerprintKey = QStringLiteral("fingerprint");
const QString kRejectedPluginsKey = QStringLiteral("rejected_plugins");
constexpr auto kHashAlgorithm = QCryptographicHash::Sha256;

struct LilvNodeDeleter {
    void operator()(LilvNode* pNode) const {
        lilv_node_free(pNode);
    }
};
using LilvNodePointer = std::unique_ptr<LilvNode, LilvNodeDeleter>;

/// Adds the size as well, so that adjacent fields can not be confused.
void addField(QCryptographicHash* pHash, const QByteArray& data) {
    pHash->addData(QByteArray::number(data.size()));
    pHash->addData(QByteArrayLiteral(":"));
    pHash->addData(data);
}

/// The descriptions of these plugins do not only depend on their own files.
bool hasUnpredictablePlugins(LilvWorld* pWorld) {
    const LilvNodePointer pType(lilv_new_uri(pWorld, LILV_NS_RDF "type"));
    const LilvNodePointer pDynManifest(
            lilv_new_uri(pWorld, LV2_DYN_MANIFEST_PREFIX "DynManifest"));
    if (lilv_world_ask(pWorld, nullptr, pType.get(), pDynManifest.get())) {
        return true;
    }
    const LilvNodePointer pPrototype(lilv_new_uri(pWorld, LV2_CORE__prototype));
    const LilvPlugins* pPlugins = lilv_world_get_all_plugins(pWorld);
    LILV_FOREACH(plugins, i, pPlugins) {
        const LilvNode* pUri = lilv_plugin_get_uri(lilv_plugins_get(pPlugins, i));
        if (lilv_world_ask(pWorld, pUri, pPrototype.get(), nullptr)) {
            return true;
        }
    }
    return false;
}

QString localPathFromUri(const QString& uri) {
    char* pPath = lilv_file_uri_parse(uri.toUtf8().constData(), nullptr);
    const QString path = QString::fromUtf8(pPath);
    lilv_free(pPath);
    return path;
}

} // anonymous namespace

LV2RejectedPluginsCache::LV2RejectedPluginsCache(const QString& filePath)
        : m_filePath(filePath) {
}

QSet<QString> LV2RejectedPluginsCache::load(const QByteArray& fingerprint) const {
    if (fingerprint.isEmpty()) {
        return {};
    }
    QFile file(m_filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        // Expected on the first start
        return {};
    }
    // This is an empty object if the file is corrupt
    const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
    if (root.value(kFingerprintKey).toString() != QString::fromLatin1(fingerprint)) {
        return {};
    }
    QSet<QString> pluginUris;
    const QJsonArray rejectedPlugins = root.value(kRejectedPluginsKey).toArray();
    for (const auto& pluginUri : rejectedPlugins) {
        pluginUris.insert(pluginUri.toString());
    }
    return pluginUris;
}

void LV2RejectedPluginsCache::save(
        const QByteArray& fingerprint, const QSet<QString>& pluginUris) const {
    QStringList sortedUris(pluginUris.constBegin(), pluginUris.constEnd());
    sortedUris.sort();
    const QJsonObject root{
            {kFingerprintKey, QString::fromLatin1(fingerprint)},
            {kRejectedPluginsKey, QJsonArray::fromStringList(sortedUris)}};
    QSaveFile file(m_filePath);
    if (!file.open(QIODevice::WriteOnly) ||
            file.write(QJsonDocument(root).toJson()) < 0 ||
            !file.commit()) {
        qWarning() << "Could not save the list of unsupported LV2 plugins to"
                   << m_filePath << file.errorString();
    }
}

// static
QByteArray LV2RejectedPluginsCache::calculateFingerprint(LilvWorld* pWorld) {
    if (hasUnpredictablePlugins(pWorld)) {
        return {};
    }

    QCryptographicHash hash(kHashAlgorithm);
    addField(&hash, VersionStore::version().toUtf8());
    addField(&hash, VersionStore::gitVersion().toUtf8());
    addField(&hash, QByteArray::number(LV2Manifest::kRequirementsVersion));

    // The iteration order of lilv collections can change between sessions, so
    // everything has to be sorted. URIs can not contain line breaks.
    QStringList pluginDescriptions;
    // Plugins can share files, read each of them only once
    QSet<QString> dataUris;
    const LilvPlugins* pPlugins = lilv_world_get_all_plugins(pWorld);
    LILV_FOREACH(plugins, i, pPlugins) {
        const LilvPlugin* pPlugin = lilv_plugins_get(pPlugins, i);
        QStringList pluginDataUris;
        // This includes the manifest.ttl of the bundle
        const LilvNodes* pDataUris = lilv_plugin_get_data_uris(pPlugin);
        LILV_FOREACH(nodes, j, pDataUris) {
            const QString dataUri = QString::fromUtf8(
                    lilv_node_as_string(lilv_nodes_get(pDataUris, j)));
            pluginDataUris.append(dataUri);
            dataUris.insert(dataUri);
        }
        pluginDataUris.sort();
        pluginDescriptions.append(
                QString::fromUtf8(lilv_node_as_string(lilv_plugin_get_uri(pPlugin))) +
                QChar('\n') +
                QString::fromUtf8(lilv_node_as_string(lilv_plugin_get_bundle_uri(pPlugin))) +
                QChar('\n') + pluginDataUris.join(QChar('\n')));
    }
    pluginDescriptions.sort();
    for (const QString& pluginDescription : std::as_const(pluginDescriptions)) {
        addField(&hash, pluginDescription.toUtf8());
    }

    QStringList sortedDataUris(dataUris.constBegin(), dataUris.constEnd());
    sortedDataUris.sort();
    for (const QString& dataUri : std::as_const(sortedDataUris)) {
        const QString path = localPathFromUri(dataUri);
        if (path.isEmpty() || !QFileInfo(path).isFile()) {
            // Not a local file or missing, lilv can not read it either
            addField(&hash, QByteArray());
            continue;
        }
        QFile file(path);
        QCryptographicHash fileHash(kHashAlgorithm);
        if (!file.open(QIODevice::ReadOnly) || !fileHash.addData(&file)) {
            // This may be a temporary problem
            return {};
        }
        addField(&hash, fileHash.result());
    }
    return hash.result().toHex();
}
