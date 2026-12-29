#pragma once

#include <lilv/lilv.h>

#include "effects/backends/effectsbackend.h"
#include "effects/backends/lv2/lv2manifest.h"
#include "effects/defs.h"

/// Refer to EffectsBackend for documentation
class LV2Backend : public EffectsBackend {
  public:
    /// The file at rejectedPluginsFilePath is used to remember between sessions
    /// which plugins are not supported.
    explicit LV2Backend(const QString& rejectedPluginsFilePath);
    virtual ~LV2Backend();

    EffectBackendType getType() const {
        return EffectBackendType::LV2;
    };

    const QList<QString> getEffectIds() const;
    const QSet<QString> getDiscoveredPluginIds() const;
    EffectManifestPointer getManifest(const QString& effectId) const;
    const QList<EffectManifestPointer> getManifests() const;
    LV2EffectManifestPointer getLV2Manifest(const QString& effectId) const;
    std::unique_ptr<EffectProcessor> createProcessor(
            const EffectManifestPointer pManifest) const;
    bool canInstantiateEffect(const QString& effectId) const;

  private:
    void enumeratePlugins(const QString& rejectedPluginsFilePath);
    LV2EffectManifestPointer createManifest(const LilvPlugin* pPlugin) const;
    void initializeProperties();
    LilvWorld* m_pWorld;
    // Not modified after construction, but LV2Manifest takes a non-const reference
    mutable QHash<QString, LilvNode*> m_properties;
    // The manifests of plugins that are known to be unsupported are only
    // created when they are requested, see getLV2Manifest()
    mutable QHash<QString, LV2EffectManifestPointer> m_registeredEffects;
    QHash<QString, const LilvPlugin*> m_knownRejectedPlugins;

    QString debugString() const {
        return "LV2Backend";
    }
};
