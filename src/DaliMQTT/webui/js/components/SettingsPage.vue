<!--
  - Copyright (c) 2026 Alice-Trade Inc.
  - SPDX-License-Identifier: GPL-3.0-or-later
  -->

<script setup lang="ts">
import { computed, onMounted, onUnmounted, reactive, ref, watch } from 'vue';
import axios from 'axios';
import { api, clearAuth, getErrorMessage, setAuth } from '../api';
import { confirmDialog } from '../composables/useConfirm';
import { toast } from '../composables/useToast';
import type { ConfigData, OtaInfo, SystemInfo } from '../types';
import AppIcon from './ui/AppIcon.vue';
import OtaMaintenancePanel from './OtaMaintenancePanel.vue';

const emit = defineEmits<{
  dirty: [value: boolean];
  logout: [notice: string];
  'info-updated': [info: SystemInfo];
}>();

type SettingsTab = 'network' | 'mqtt' | 'dali' | 'system';

const TABS: { id: SettingsTab; label: string }[] = [
  { id: 'network', label: 'Network' },
  { id: 'mqtt', label: 'MQTT & HA' },
  { id: 'dali', label: 'DALI Bus' },
  { id: 'system', label: 'System & OTA' },
];

const activeTab = ref<SettingsTab>('network');
const networkType = ref('Wi-Fi');
const otaInfo = ref<OtaInfo | undefined>(undefined);

const loading = ref(true);
const saving = ref(false);
const rebootNotice = ref('');
const certMarkedForRemoval = ref(false);
const certInput = ref<HTMLInputElement | null>(null);
const errors = reactive<Record<string, string>>({});

let reconnectTimer: ReturnType<typeof setTimeout> | null = null;
let isMounted = true;

const emptyConfig = (): ConfigData => ({
  wifi_ssid: '',
  wifi_password: '',
  has_wifi_pass: false,
  mqtt_uri: '',
  mqtt_user: '',
  mqtt_pass: '',
  has_mqtt_pass: false,
  mqtt_ca_cert: '',
  has_mqtt_ca_cert: false,
  client_id: '',
  mqtt_base_topic: '',
  http_domain: '',
  http_user: '',
  http_pass: '',
  has_http_pass: false,
  syslog_server: '',
  syslog_enabled: false,
  dali_poll_interval_ms: 300000,
  buses: [{ enabled: true, rx_pin: -1, tx_pin: -1 }],
  hass_discovery_enabled: false,
  hass_discovery_prefix: 'homeassistant',
  raw_monitor_enabled: false,
});

const config = ref<ConfigData>(emptyConfig());
const pristine = ref<ConfigData>(emptyConfig());
const pollSeconds = ref(300);
const pristinePollSeconds = ref(300);

const cloneConfig = (src: ConfigData): ConfigData => ({
  ...src,
  buses: src.buses ? src.buses.map((b) => ({ ...b })) : [{ enabled: false, rx_pin: -1, tx_pin: -1 }],
});

const isEthernet = computed(() => networkType.value === 'Ethernet');

const willReboot = computed(() => {
  const c = config.value;
  const p = pristine.value;
  if (!isEthernet.value && (c.wifi_ssid !== p.wifi_ssid || Boolean(c.wifi_password))) return true;
  if (
      c.mqtt_uri !== p.mqtt_uri ||
      (c.mqtt_user || '') !== (p.mqtt_user || '') ||
      Boolean(c.mqtt_pass) ||
      c.mqtt_base_topic !== p.mqtt_base_topic ||
      c.client_id !== p.client_id ||
      Boolean(c.mqtt_ca_cert) ||
      certMarkedForRemoval.value ||
      c.http_domain !== p.http_domain ||
      (c.syslog_server || '') !== (p.syslog_server || '') ||
      Boolean(c.syslog_enabled) !== Boolean(p.syslog_enabled) ||
      (c.hass_discovery_prefix || '') !== (p.hass_discovery_prefix || '') ||
      Boolean(c.raw_monitor_enabled) !== Boolean(p.raw_monitor_enabled)
  ) {
    return true;
  }
  const cb = c.buses?.[0];
  const pb = p.buses?.[0];
  return !!(cb && pb && (cb.enabled !== pb.enabled || cb.rx_pin !== pb.rx_pin || cb.tx_pin !== pb.tx_pin));
  
});

const isDirty = computed(() => {
  if (willReboot.value) return true;
  const c = config.value;
  const p = pristine.value;
  return (
      c.http_user !== p.http_user ||
      Boolean(c.http_pass) ||
      Boolean(c.hass_discovery_enabled) !== Boolean(p.hass_discovery_enabled) ||
      Math.round(pollSeconds.value * 1000) !== Math.round(pristinePollSeconds.value * 1000)
  );
});

watch(isDirty, (val) => emit('dirty', val), { immediate: true });

const clearErrors = () => {
  for (const k of Object.keys(errors)) delete errors[k];
};

const loadConfig = async () => {
  loading.value = true;
  clearErrors();
  try {
    const [cfgRes, infoRes] = await Promise.all([api.getConfig(), api.getInfo()]);
    const loaded: ConfigData = {
      ...emptyConfig(),
      ...cfgRes.data,
      wifi_password: '',
      mqtt_pass: '',
      http_pass: '',
      mqtt_ca_cert: '',
    };
    config.value = cloneConfig(loaded);
    pristine.value = cloneConfig(loaded);
    certMarkedForRemoval.value = false;

    pollSeconds.value = (loaded.dali_poll_interval_ms || 300000) / 1000;
    pristinePollSeconds.value = pollSeconds.value;

    networkType.value = infoRes.data.network_type || 'Wi-Fi';
    otaInfo.value = infoRes.data.ota;
    emit('info-updated', infoRes.data);
  } catch (err) {
    toast.error(getErrorMessage(err, 'Failed to load settings'));
  } finally {
    loading.value = false;
  }
};

const handleCertUpload = (e: Event) => {
  const input = e.target as HTMLInputElement;
  const file = input.files?.[0];
  if (!file) return;
  const reader = new FileReader();
  reader.onload = () => {
    if (typeof reader.result === 'string') {
      config.value.mqtt_ca_cert = reader.result;
      certMarkedForRemoval.value = false;
    }
  };
  reader.readAsText(file);
  input.value = '';
};

const validate = (): boolean => {
  clearErrors();
  if (!isEthernet.value && !config.value.wifi_ssid.trim()) {
    errors.wifi_ssid = 'Required';
    activeTab.value = 'network';
    return false;
  }
  const uri = config.value.mqtt_uri.trim();
  if (!uri) {
    errors.mqtt_uri = 'Required';
    activeTab.value = 'mqtt';
    return false;
  } else if (!/^(mqtt|mqtts|ssl|ws|wss):\/\/.+/i.test(uri)) {
    errors.mqtt_uri = 'Use mqtt:// or mqtts:// scheme';
    activeTab.value = 'mqtt';
    return false;
  }
  if (!config.value.client_id.trim()) {
    errors.client_id = 'Required';
    activeTab.value = 'mqtt';
    return false;
  }
  const bus0 = config.value.buses?.[0];
  if (bus0?.enabled) {
    if (!Number.isInteger(bus0.rx_pin) || bus0.rx_pin < -1 || bus0.rx_pin > 48) {
      errors.rx_pin = 'GPIO -1..48';
      activeTab.value = 'dali';
      return false;
    }
    if (!Number.isInteger(bus0.tx_pin) || bus0.tx_pin < -1 || bus0.tx_pin > 48) {
      errors.tx_pin = 'GPIO -1..48';
      activeTab.value = 'dali';
      return false;
    }
  }
  if (!Number.isFinite(pollSeconds.value) || pollSeconds.value < 0.5) {
    errors.poll = 'Min 0.5 s';
    activeTab.value = 'dali';
    return false;
  }
  if (!config.value.http_user.trim()) {
    errors.http_user = 'Required';
    activeTab.value = 'system';
    return false;
  }
  if (config.value.syslog_enabled && !config.value.syslog_server?.trim()) {
    errors.syslog_server = 'Required';
    activeTab.value = 'system';
    return false;
  }
  return true;
};

const scheduleReconnectPoll = (delayMs: number) => {
  if (reconnectTimer) clearTimeout(reconnectTimer);
  reconnectTimer = setTimeout(async () => {
    reconnectTimer = null;
    if (!isMounted) return;
    try {
      await api.getInfo(4000);
      if (isMounted) window.location.reload();
    } catch (err) {
      if (!isMounted) return;
      if (axios.isAxiosError(err) && err.response?.status === 401) {
        window.location.reload();
        return;
      }
      scheduleReconnectPoll(2500);
    }
  }, delayMs);
};

const waitForReconnect = () => {
  scheduleReconnectPoll(2000);
};

const handleDiscard = () => {
  config.value = cloneConfig(pristine.value);
  pollSeconds.value = pristinePollSeconds.value;
  certMarkedForRemoval.value = false;
  clearErrors();
};

const handleSave = async () => {
  if (!validate()) return;

  if (willReboot.value) {
    const ok = await confirmDialog({
      title: 'Save & reboot',
      message: 'These changes require a device restart to take effect.',
      confirmText: 'Save & Reboot',
    });
    if (!ok) return;
  }

  saving.value = true;
  const payload: Partial<ConfigData> = {
    ...config.value,
    wifi_ssid: config.value.wifi_ssid.trim(),
    mqtt_uri: config.value.mqtt_uri.trim(),
    mqtt_base_topic: config.value.mqtt_base_topic.trim() || 'dali_bridge',
    client_id: config.value.client_id.trim(),
    http_domain: config.value.http_domain.trim() || 'dalimqtt',
    http_user: config.value.http_user.trim(),
    syslog_server: (config.value.syslog_server || '').trim(),
    hass_discovery_prefix: (config.value.hass_discovery_prefix || '').trim() || 'homeassistant',
    dali_poll_interval_ms: Math.round(pollSeconds.value * 1000),
  };

  if (!payload.wifi_password) delete payload.wifi_password;
  if (!payload.mqtt_pass) delete payload.mqtt_pass;
  if (!payload.http_pass) delete payload.http_pass;

  if (certMarkedForRemoval.value) {
    payload.mqtt_ca_cert = '';
  } else if (!payload.mqtt_ca_cert && config.value.has_mqtt_ca_cert) {
    delete payload.mqtt_ca_cert;
  }

  const userChanged = payload.http_user !== pristine.value.http_user;
  const passChanged = Boolean(config.value.http_pass);
  const domainChanged = payload.http_domain !== pristine.value.http_domain;
  const wifiChanged = !isEthernet.value && payload.wifi_ssid !== pristine.value.wifi_ssid;

  try {
    const res = await api.saveConfig(payload);

    if (passChanged) {
      const token = setAuth(payload.http_user!, config.value.http_pass!);
      localStorage.setItem('auth', token);
    } else if (userChanged) {
      clearAuth();
      localStorage.removeItem('auth');
    }

    if (res.data.reboot) {
      emit('dirty', false);
      if (domainChanged || wifiChanged) {
        rebootNotice.value = `Rebooting. Open http://${payload.http_domain}.local once online.`;
      } else {
        rebootNotice.value = 'Settings saved. Waiting for device reboot…';
        waitForReconnect();
      }
      return;
    }

    if (userChanged && !passChanged) {
      emit('dirty', false);
      emit('logout', 'Username updated — sign in again');
      return;
    }

    toast.success('Settings saved');
    await loadConfig();
  } catch (err) {
    toast.error(getErrorMessage(err, 'Failed to save settings'));
  } finally {
    saving.value = false;
  }
};

onMounted(() => void loadConfig());

onUnmounted(() => {
  isMounted = false;
  if (reconnectTimer) clearTimeout(reconnectTimer);
  emit('dirty', false);
});
</script>

<template>
  <section class="page">
    <div class="page-head">
      <h1>Settings</h1>
    </div>

    <div v-if="rebootNotice" class="panel panel-pad row">
      <AppIcon name="refresh" :size="16" class="spin" />
      <span>{{ rebootNotice }}</span>
    </div>

    <div v-else-if="loading" class="panel empty">
      <AppIcon name="refresh" :size="18" class="spin" />
    </div>

    <div v-else class="settings-layout">
      <nav class="settings-nav" aria-label="Settings sections">
        <button
            v-for="t in TABS"
            :key="t.id"
            type="button"
            class="settings-tab"
            :class="{ active: activeTab === t.id }"
            @click="activeTab = t.id"
        >
          {{ t.label }}
        </button>
      </nav>

      <div class="settings-body">
        <form class="panel" novalidate @submit.prevent="handleSave">
          <div v-show="activeTab === 'network'" class="panel-pad section-fields">
            <template v-if="!isEthernet">
              <div class="field">
                <label class="label" for="cfg-ssid">Wi-Fi SSID <span class="req">*</span></label>
                <input id="cfg-ssid" v-model="config.wifi_ssid" type="text" class="input" :class="{ invalid: errors.wifi_ssid }" />
                <span v-if="errors.wifi_ssid" class="error-text">{{ errors.wifi_ssid }}</span>
              </div>

              <div class="field">
                <label class="label" for="cfg-wpass">Wi-Fi Password</label>
                <input
                    id="cfg-wpass"
                    v-model="config.wifi_password"
                    type="password"
                    class="input"
                    :placeholder="config.has_wifi_pass ? 'Unchanged' : 'Enter password'"
                    autocomplete="new-password"
                />
              </div>
            </template>

            <div v-else class="banner">
              <span class="secondary-text">Interface: Ethernet (DHCP)</span>
            </div>

            <div class="field">
              <label class="label" for="cfg-mdns">mDNS Domain</label>
              <input id="cfg-mdns" v-model="config.http_domain" type="text" class="input mono" />
              <span class="hint mono">http://{{ config.http_domain || 'dalimqtt' }}.local</span>
            </div>
          </div>

          <div v-show="activeTab === 'mqtt'" class="panel-pad section-fields">
            <div class="field">
              <label class="label" for="cfg-uri">Broker URI <span class="req">*</span></label>
              <input
                  id="cfg-uri"
                  v-model="config.mqtt_uri"
                  type="text"
                  class="input mono"
                  :class="{ invalid: errors.mqtt_uri }"
                  placeholder="mqtts://host:8883"
              />
              <span v-if="errors.mqtt_uri" class="error-text">{{ errors.mqtt_uri }}</span>
            </div>

            <div class="field-grid">
              <div class="field">
                <label class="label" for="cfg-muser">Username</label>
                <input id="cfg-muser" v-model="config.mqtt_user" type="text" class="input" autocomplete="off" />
              </div>
              <div class="field">
                <label class="label" for="cfg-mpass">Password</label>
                <input
                    id="cfg-mpass"
                    v-model="config.mqtt_pass"
                    type="password"
                    class="input"
                    :placeholder="config.has_mqtt_pass ? 'Unchanged' : ''"
                    autocomplete="new-password"
                />
              </div>
            </div>

            <div class="field-grid">
              <div class="field">
                <label class="label" for="cfg-topic">Base Topic</label>
                <input id="cfg-topic" v-model="config.mqtt_base_topic" type="text" class="input mono" />
              </div>
              <div class="field">
                <label class="label" for="cfg-cid">Client ID <span class="req">*</span></label>
                <input id="cfg-cid" v-model="config.client_id" type="text" class="input mono" :class="{ invalid: errors.client_id }" />
                <span v-if="errors.client_id" class="error-text">{{ errors.client_id }}</span>
              </div>
            </div>

            <div class="field">
              <div class="row">
                <label class="label" for="cfg-cert">TLS CA Certificate (PEM)</label>
                <span class="spacer" />
                <input ref="certInput" type="file" accept=".pem,.crt,.cer" class="sr-only" @change="handleCertUpload" />
                <button type="button" class="btn btn-ghost btn-sm" @click="certInput?.click()">
                  <AppIcon name="upload" :size="13" />
                  <span>Load file</span>
                </button>
              </div>

              <div v-if="config.has_mqtt_ca_cert && !config.mqtt_ca_cert" class="banner">
                <div class="row">
                  <AppIcon name="shield" :size="14" />
                  <span v-if="certMarkedForRemoval" class="error-text">Certificate will be removed on save</span>
                  <span v-else class="secondary-text">CA certificate installed</span>
                </div>
                <button
                    type="button"
                    class="btn btn-sm"
                    @click="certMarkedForRemoval = !certMarkedForRemoval"
                >
                  {{ certMarkedForRemoval ? 'Keep' : 'Remove' }}
                </button>
              </div>

              <textarea
                  id="cfg-cert"
                  v-model="config.mqtt_ca_cert"
                  rows="3"
                  class="textarea mono cert-box"
                  :placeholder="config.has_mqtt_ca_cert ? 'Paste new PEM to replace' : '-----BEGIN CERTIFICATE-----'"
                  @input="certMarkedForRemoval = false"
              />
            </div>

            <div class="divider" />

            <label class="switch">
              <input v-model="config.hass_discovery_enabled" type="checkbox" />
              <span>Home Assistant Discovery</span>
            </label>

            <div v-if="config.hass_discovery_enabled" class="field">
              <label class="label" for="cfg-haprefix">Discovery Prefix</label>
              <input id="cfg-haprefix" v-model="config.hass_discovery_prefix" type="text" class="input mono" placeholder="homeassistant" />
            </div>
          </div>

          <div v-show="activeTab === 'dali'" class="panel-pad section-fields">
            <template v-if="config.buses && config.buses[0]">
              <label class="switch">
                <input v-model="config.buses[0].enabled" type="checkbox" />
                <span>Enable DALI Driver 0</span>
              </label>

              <div v-if="config.buses[0].enabled" class="field-grid">
                <div class="field">
                  <label class="label" for="cfg-rx">RX GPIO</label>
                  <input id="cfg-rx" v-model.number="config.buses[0].rx_pin" type="number" min="-1" max="48" class="input mono" :class="{ invalid: errors.rx_pin }" />
                  <span v-if="errors.rx_pin" class="error-text">{{ errors.rx_pin }}</span>
                </div>
                <div class="field">
                  <label class="label" for="cfg-tx">TX GPIO</label>
                  <input id="cfg-tx" v-model.number="config.buses[0].tx_pin" type="number" min="-1" max="48" class="input mono" :class="{ invalid: errors.tx_pin }" />
                  <span v-if="errors.tx_pin" class="error-text">{{ errors.tx_pin }}</span>
                </div>
              </div>
            </template>

            <div class="field">
              <label class="label" for="cfg-poll">Poll Interval (seconds) <span class="req">*</span></label>
              <input
                  id="cfg-poll"
                  v-model.number="pollSeconds"
                  type="number"
                  min="0.5"
                  step="0.1"
                  class="input mono"
                  :class="{ invalid: errors.poll }"
              />
              <span v-if="errors.poll" class="error-text">{{ errors.poll }}</span>
            </div>

            <div class="divider" />

            <div class="field">
              <label class="switch">
                <input v-model="config.raw_monitor_enabled" type="checkbox" />
                <span>Raw Bus Monitor</span>
              </label>
              <span class="hint">
                Publishes frames to <code>{{ config.mqtt_base_topic || 'dali_bridge' }}/raw/monitor</code>
              </span>
            </div>
          </div>

          <div v-show="activeTab === 'system'" class="panel-pad section-fields">
            <div class="field-grid">
              <div class="field">
                <label class="label" for="cfg-huser">WebUI Username <span class="req">*</span></label>
                <input id="cfg-huser" v-model="config.http_user" type="text" class="input" :class="{ invalid: errors.http_user }" />
                <span v-if="errors.http_user" class="error-text">{{ errors.http_user }}</span>
              </div>
              <div class="field">
                <label class="label" for="cfg-hpass">WebUI Password</label>
                <input
                    id="cfg-hpass"
                    v-model="config.http_pass"
                    type="password"
                    class="input"
                    :placeholder="config.has_http_pass ? 'Unchanged' : 'Enter password'"
                    autocomplete="new-password"
                />
              </div>
            </div>

            <div class="divider" />

            <label class="switch">
              <input v-model="config.syslog_enabled" type="checkbox" />
              <span>Remote Syslog</span>
            </label>

            <div class="field">
              <label class="label" for="cfg-syslog">Syslog Server</label>
              <input
                  id="cfg-syslog"
                  v-model="config.syslog_server"
                  type="text"
                  class="input mono"
                  :class="{ invalid: errors.syslog_server }"
                  placeholder="192.168.1.100"
                  :disabled="!config.syslog_enabled"
              />
              <span v-if="errors.syslog_server" class="error-text">{{ errors.syslog_server }}</span>
              <span class="hint">UDP 514 (RFC 5424)</span>
            </div>
          </div>

          <div class="panel-footer form-foot">
            <span v-if="isDirty && willReboot" class="badge badge-warn">Reboot required</span>
            <span class="spacer" />
            <button v-if="isDirty" type="button" class="btn btn-sm" :disabled="saving" @click="handleDiscard">
              Discard
            </button>
            <button type="submit" class="btn btn-primary btn-sm" :disabled="!isDirty || saving">
              <AppIcon v-if="saving" name="refresh" :size="13" class="spin" />
              <span>{{ saving ? 'Saving…' : willReboot ? 'Save & Reboot' : 'Save' }}</span>
            </button>
          </div>
        </form>

        <OtaMaintenancePanel v-show="activeTab === 'system'" :ota-info="otaInfo" />
      </div>
    </div>
  </section>
</template>

<style scoped>
.settings-layout {
  display: grid;
  grid-template-columns: 200px minmax(0, 1fr);
  gap: 20px;
  align-items: start;
}

.settings-nav {
  display: flex;
  flex-direction: column;
  gap: 2px;
}

.settings-tab {
  width: 100%;
  text-align: left;
  padding: 9px 14px;
  border: 0;
  border-radius: var(--radius);
  background: transparent;
  color: var(--text-secondary);
  font: 500 0.875rem/1.3 var(--font-sans);
  cursor: pointer;
  white-space: nowrap;
  transition: background var(--ease), color var(--ease);
}

.settings-tab:hover {
  background: var(--bg-subtle);
  color: var(--text);
}

.settings-tab.active {
  background: var(--bg-elevated);
  color: var(--text);
  box-shadow: inset 0 0 0 1px var(--border);
}

.settings-body {
  display: flex;
  flex-direction: column;
  gap: 14px;
}

.section-fields {
  display: flex;
  flex-direction: column;
  gap: 16px;
}

.divider {
  height: 1px;
  background: var(--border);
  margin: 2px 0;
}

.cert-box {
  font-size: 0.75rem;
  white-space: pre;
}

.form-foot {
  justify-content: flex-start;
}

@media (max-width: 720px) {
  .settings-layout {
    grid-template-columns: 1fr;
    gap: 12px;
  }

  .settings-nav {
    flex-direction: row;
    overflow-x: auto;
    padding-bottom: 2px;
    gap: 4px;
  }

  .settings-tab {
    width: auto;
    padding: 7px 12px;
  }
}
</style>