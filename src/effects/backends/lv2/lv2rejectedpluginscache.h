#pragma once

#include <lilv/lilv.h>

#include <QByteArray>
#include <QSet>
#include <QString>

/// Remembers between sessions which of the installed LV2 plugins Mixxx does not
/// support.
///
/// Finding out whether a plugin is supported requires parsing all its Turtle
/// files, which is slow. The result can only change if the plugins or Mixxx
/// change, so the cache is stored together with a fingerprint of both and it is
/// ignored if that fingerprint differs.
class LV2RejectedPluginsCache {
  public:
    explicit LV2RejectedPluginsCache(const QString& filePath);

    /// Reads the URIs of the plugins that have been rejected for the given
    /// fingerprint. Returns an empty set if there is no usable cache file.
    QSet<QString> load(const QByteArray& fingerprint) const;
    void save(const QByteArray& fingerprint, const QSet<QString>& pluginUris) const;

    /// Calculates a hash of everything that decides whether the plugins in
    /// pWorld are supported: the version of Mixxx, the set of discovered
    /// plugins and the contents of all files that describe them. File contents
    /// are used instead of modification times, because some package managers
    /// set the same modification time for all versions of a file.
    ///
    /// Does not make lilv parse the plugins. Returns an empty QByteArray if the
    /// result can not be predicted from these files and must not be cached.
    static QByteArray calculateFingerprint(LilvWorld* pWorld);

  private:
    const QString m_filePath;
};
