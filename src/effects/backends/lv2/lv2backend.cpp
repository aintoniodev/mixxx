#include "effects/backends/lv2/lv2backend.h"

#include <lv2/units/units.h>

#include "effects/backends/lv2/lv2effectprocessor.h"
#include "effects/backends/lv2/lv2manifest.h"
#include "effects/backends/lv2/lv2rejectedpluginscache.h"

LV2Backend::LV2Backend(const QString& rejectedPluginsFilePath) {
    m_pWorld = lilv_world_new();
    initializeProperties();
    lilv_world_load_all(m_pWorld);
    enumeratePlugins(rejectedPluginsFilePath);
}

LV2Backend::~LV2Backend() {
    for (LilvNode* node : std::as_const(m_properties)) {
        lilv_node_free(node);
    }
    lilv_world_free(m_pWorld);
    m_registeredEffects.clear();
}

void LV2Backend::enumeratePlugins(const QString& rejectedPluginsFilePath) {
    const LilvPlugins* plugs = lilv_world_get_all_plugins(m_pWorld);
    if (lilv_plugins_size(plugs) == 0) {
        return;
    }

    const LV2RejectedPluginsCache cache(rejectedPluginsFilePath);
    const QByteArray fingerprint = LV2RejectedPluginsCache::calculateFingerprint(m_pWorld);
    const QSet<QString> knownRejectedPlugins = cache.load(fingerprint);
    QSet<QString> rejectedPlugins;
    LILV_FOREACH(plugins, i, plugs) {
        const LilvPlugin* plug = lilv_plugins_get(plugs, i);
        if (lilv_plugin_is_replaced(plug)) {
            continue;
        }
        const QString id = lilv_node_as_string(lilv_plugin_get_uri(plug));
        if (knownRejectedPlugins.contains(id)) {
            m_knownRejectedPlugins.insert(id, plug);
            rejectedPlugins.insert(id);
            continue;
        }
        const auto lv2Manifest = createManifest(plug);
        m_registeredEffects.insert(lv2Manifest->id(), lv2Manifest);
        // A plugin without ports could not be parsed. Try again next time.
        if (!lv2Manifest->isValid() && lilv_plugin_get_num_ports(plug) > 0) {
            rejectedPlugins.insert(id);
        }
    }

    if (!fingerprint.isEmpty() && rejectedPlugins != knownRejectedPlugins) {
        cache.save(fingerprint, rejectedPlugins);
    }
}

LV2EffectManifestPointer LV2Backend::createManifest(const LilvPlugin* pPlugin) const {
    auto lv2Manifest = LV2EffectManifestPointer::create(m_pWorld, pPlugin, m_properties);
    lv2Manifest->setBackendType(getType());
    return lv2Manifest;
}

void LV2Backend::initializeProperties() {
    m_properties["audio_port"] = lilv_new_uri(m_pWorld, LV2_CORE__AudioPort);
    m_properties["input_port"] = lilv_new_uri(m_pWorld, LV2_CORE__InputPort);
    m_properties["output_port"] = lilv_new_uri(m_pWorld, LV2_CORE__OutputPort);
    m_properties["control_port"] = lilv_new_uri(m_pWorld, LV2_CORE__ControlPort);
    m_properties["button_port"] = lilv_new_uri(m_pWorld, LV2_CORE__toggled);
    m_properties["integer_port"] = lilv_new_uri(m_pWorld, LV2_CORE__integer);
    m_properties["enumeration_port"] = lilv_new_uri(m_pWorld, LV2_CORE__enumeration);
    m_properties["unit"] = lilv_new_uri(m_pWorld, LV2_UNITS__unit);
    m_properties["unit_prefix"] = lilv_new_uri(m_pWorld, LV2_UNITS_PREFIX);
    m_properties["unit_symbol"] = lilv_new_uri(m_pWorld, LV2_UNITS__symbol);
}

const QList<QString> LV2Backend::getEffectIds() const {
    QList<QString> availableEffects;
    for (const auto& lv2Manifest : std::as_const(m_registeredEffects)) {
        if (lv2Manifest->isValid()) {
            availableEffects.append(lv2Manifest->id());
        }
    }
    return availableEffects;
}

const QSet<QString> LV2Backend::getDiscoveredPluginIds() const {
    QSet<QString> pluginIds;
    for (auto it = m_registeredEffects.constBegin();
            it != m_registeredEffects.constEnd();
            ++it) {
        pluginIds.insert(it.key());
    }
    for (auto it = m_knownRejectedPlugins.constBegin();
            it != m_knownRejectedPlugins.constEnd();
            ++it) {
        pluginIds.insert(it.key());
    }
    return pluginIds;
}

bool LV2Backend::canInstantiateEffect(const QString& effectId) const {
    if (m_registeredEffects.contains(effectId) &&
            m_registeredEffects[effectId]->isValid()) {
        return true;
    }
    return false;
}

EffectManifestPointer LV2Backend::getManifest(const QString& effectId) const {
    return getLV2Manifest(effectId);
}

const QList<EffectManifestPointer> LV2Backend::getManifests() const {
    QList<EffectManifestPointer> list;
    const QSet<QString> pluginIds = getDiscoveredPluginIds();
    for (const auto& pluginId : pluginIds) {
        list.append(getLV2Manifest(pluginId));
    }
    return list;
}

std::unique_ptr<EffectProcessor> LV2Backend::createProcessor(
        const EffectManifestPointer pManifest) const {
    LV2EffectManifestPointer pLV2Manifest = getLV2Manifest(pManifest->id());
    VERIFY_OR_DEBUG_ASSERT(pLV2Manifest) {
        return nullptr;
    }
    return std::make_unique<LV2EffectProcessor>(pLV2Manifest);
}

LV2EffectManifestPointer LV2Backend::getLV2Manifest(const QString& effectId) const {
    const auto it = m_registeredEffects.constFind(effectId);
    if (it != m_registeredEffects.constEnd()) {
        return it.value();
    }
    const LilvPlugin* pPlugin = m_knownRejectedPlugins.value(effectId);
    if (!pPlugin) {
        return {};
    }
    const auto pManifest = createManifest(pPlugin);
    m_registeredEffects.insert(effectId, pManifest);
    return pManifest;
}
