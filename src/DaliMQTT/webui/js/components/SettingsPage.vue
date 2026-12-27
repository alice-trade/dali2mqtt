<!--
  - Copyright (c) 2026 Alice-Trade Inc.
  - SPDX-License-Identifier: GPL-3.0-or-later
  -->

<script setup lang="ts">
import {computed, onMounted, onUnmounted, reactive, ref, watch} from 'vue';
import axios from 'axios';
import {api, clearAuth, getErrorMessage, setAuth} from '../api';
import {confirmDialog} from '../composables/useConfirm';
import {toast} from '../composables/useToast';
import type {ConfigData, OtaInfo, SystemInfo} from '../types';
import {
  FIELD_LIMITS,
  checkMaxBytes,
  validateGpio,
  validateMdnsDomain,
  validateMqttUri,
  validateTopic,
} from '../validation';
import AppIcon from './ui/AppIcon.vue';
import OtaMaintenancePanel from './OtaMaintenancePanel.vue';

const emit = defineEmits<{
  dirty: [value: boolean];
  'ota-busy': [value: boolean];
  logout: [notice: string];
  'info-updated': [info: SystemInfo];
}>();

type SettingsTab = 'network' | 'mqtt' | 'dali' | 'system';

const TABS: { id: SettingsTab; label: string }[] = [
  {id: 'network', label: 'Network'},
  {id: 'mqtt', label: 'MQTT & HA'},
  {id: 'dali', label: 'DALI Bus'},
  {id: 'system', label: 'System & OTA'},
];

const EXTERNAL_LINKS: { label: string; href: string }[] = [
  {label: 'Documentation', href: 'https://alice-trade.github.io/dali2mqtt/'},
  {label: 'Source Code', href: 'https://github.com/alice-trade/dali2mqtt'},
];

const TAB_FIELDS: Record<SettingsTab, string[]> = {
  network: ['wifi_ssid', 'wifi_password', 'http_domain'],
  mqtt: ['mqtt_uri', 'mqtt_user', 'mqtt_pass', 'mqtt_base_topic', 'client_id', 'mqtt_ca_cert', 'hass_discovery_prefix'],
  dali: ['rx_pin', 'tx_pin', 'poll'],
  system: ['http_user', 'http_pass', 'syslog_server', 'telemetry_interval_sec'],
};

const activeTab = ref<SettingsTab>('network');
const networkType = ref('Wi-Fi');
const otaInfo = ref<OtaInfo | undefined>(undefined);

const loading = ref(true);
const loaded = ref(false);
const loadError = ref('');
const saving = ref(false);
const rebootState = ref<'idle' | 'waiting' | 'redirect'>('idle');
const rebootTargetUrl = ref('');
const otaBusy = ref(false);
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
  telemetry_interval_sec: 60,
  buses: [{enabled: true, rx_pin: -1, tx_pin: -1, invert_rx: true, invert_tx: false}],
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
  buses: src.buses ? src.buses.map((b) => ({...b})) : [{enabled: false, rx_pin: -1, tx_pin: -1, invert_rx: true, invert_tx: false}],
});

const isEthernet = computed(() => networkType.value === 'Ethernet');

const norm = (v?: string): string => (v || '').trim();

const willReboot = computed(() => {
  const c = config.value;
  const p = pristine.value;
  if (!isEthernet.value && (norm(c.wifi_ssid) !== norm(p.wifi_ssid) || Boolean(c.wifi_password))) return true;
  if (
      norm(c.mqtt_uri) !== norm(p.mqtt_uri) ||
      norm(c.mqtt_user) !== norm(p.mqtt_user) ||
      Boolean(c.mqtt_pass) ||
      (norm(c.mqtt_base_topic) || 'dali_bridge') !== (norm(p.mqtt_base_topic) || 'dali_bridge') ||
      norm(c.client_id) !== norm(p.client_id) ||
      Boolean(c.mqtt_ca_cert) ||
      certMarkedForRemoval.value ||
      (norm(c.http_domain) || 'dalimqtt') !== (norm(p.http_domain) || 'dalimqtt') ||
      norm(c.syslog_server) !== norm(p.syslog_server) ||
      Boolean(c.syslog_enabled) !== Boolean(p.syslog_enabled) ||
      (c.telemetry_interval_sec ?? 60) !== (p.telemetry_interval_sec ?? 60) ||
      Boolean(c.hass_discovery_enabled) !== Boolean(p.hass_discovery_enabled) ||
      (norm(c.hass_discovery_prefix) || 'homeassistant') !== (norm(p.hass_discovery_prefix) || 'homeassistant') ||
      Boolean(c.raw_monitor_enabled) !== Boolean(p.raw_monitor_enabled)
  ) {
    return true;
  }
  const cb = c.buses?.[0];
  const pb = p.buses?.[0];
  return !!(
      cb &&
      pb &&
      (cb.enabled !== pb.enabled ||
          cb.rx_pin !== pb.rx_pin ||
          cb.tx_pin !== pb.tx_pin ||
          cb.invert_rx !== pb.invert_rx ||
          cb.invert_tx !== pb.invert_tx)
  );

});

const isDirty = computed(() => {
  if (!loaded.value) return false;
  if (willReboot.value) return true;
  const c = config.value;
  const p = pristine.value;
  return (
      norm(c.http_user) !== norm(p.http_user) ||
      Boolean(c.http_pass) ||
      Math.round(pollSeconds.value * 1000) !== Math.round(pristinePollSeconds.value * 1000)
  );
});

watch(isDirty, (val) => emit('dirty', val), {immediate: true});

const tabHasError = (tab: SettingsTab): boolean =>
    TAB_FIELDS[tab].some((field) => Boolean(errors[field]));

const clearError = (key: string) => {
  delete errors[key];
};

const clearErrors = () => {
  for (const k of Object.keys(errors)) delete errors[k];
};

const loadConfig = async () => {
  loading.value = true;
  loadError.value = '';
  clearErrors();
  try {
    const [cfgRes, infoRes] = await Promise.all([api.getConfig(), api.getInfo()]);
    const data: ConfigData = {
      ...emptyConfig(),
      ...cfgRes.data,
      wifi_password: '',
      mqtt_pass: '',
      http_pass: '',
      mqtt_ca_cert: '',
    };
    config.value = cloneConfig(data);
    pristine.value = cloneConfig(data);
    certMarkedForRemoval.value = false;

    pollSeconds.value = (data.dali_poll_interval_ms || 300000) / 1000;
    pristinePollSeconds.value = pollSeconds.value;

    networkType.value = infoRes.data.network_type || 'Wi-Fi';
    otaInfo.value = infoRes.data.ota;
    loaded.value = true;
    emit('info-updated', infoRes.data);
  } catch (err) {
    loaded.value = false;
    const msg = getErrorMessage(err, 'Failed to load settings');
    loadError.value = msg;
    toast.error(msg);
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
      clearError('mqtt_ca_cert');
    }
  };
  reader.readAsText(file);
  input.value = '';
};

const validate = (): boolean => {
  clearErrors();

  const setErr = (key: string, msg: string | null) => {
    if (!msg) return;
    errors[key] = msg;
  };

  if (!isEthernet.value) {
    const ssid = norm(config.value.wifi_ssid);
    setErr('wifi_ssid', !ssid ? 'Required' : checkMaxBytes(ssid, FIELD_LIMITS.wifi_ssid));
    setErr('wifi_password', checkMaxBytes(config.value.wifi_password, FIELD_LIMITS.wifi_password));
  }
  setErr('http_domain', validateMdnsDomain(config.value.http_domain));

  setErr('mqtt_uri', validateMqttUri(config.value.mqtt_uri));
  setErr('mqtt_user', checkMaxBytes(norm(config.value.mqtt_user), FIELD_LIMITS.mqtt_user));
  setErr('mqtt_pass', checkMaxBytes(config.value.mqtt_pass, FIELD_LIMITS.mqtt_pass));
  setErr('mqtt_base_topic', validateTopic(config.value.mqtt_base_topic, FIELD_LIMITS.mqtt_base_topic));

  const cid = norm(config.value.client_id);
  setErr('client_id', !cid ? 'Required' : checkMaxBytes(cid, FIELD_LIMITS.client_id));
  setErr('mqtt_ca_cert', checkMaxBytes(config.value.mqtt_ca_cert, FIELD_LIMITS.mqtt_ca_cert));
  setErr('hass_discovery_prefix', validateTopic(config.value.hass_discovery_prefix, FIELD_LIMITS.hass_discovery_prefix));

  const bus0 = config.value.buses?.[0];
  if (bus0?.enabled) {
    setErr('rx_pin', validateGpio(bus0.rx_pin));
    const txErr =
        validateGpio(bus0.tx_pin) ||
        (bus0.rx_pin >= 0 && bus0.rx_pin === bus0.tx_pin ? 'Must differ from RX' : null);
    setErr('tx_pin', txErr);
  }
  if (!Number.isFinite(pollSeconds.value) || pollSeconds.value < 0.5 || pollSeconds.value > 86400) {
    setErr('poll', '0.5–86400 s');
  }

  const huser = norm(config.value.http_user);
  setErr('http_user', !huser ? 'Required' : checkMaxBytes(huser, FIELD_LIMITS.http_user));
  setErr('http_pass', checkMaxBytes(config.value.http_pass, FIELD_LIMITS.http_pass));

  const syslogSrv = norm(config.value.syslog_server);
  if (config.value.syslog_enabled && !syslogSrv) {
    setErr('syslog_server', 'Required');
  } else {
    setErr('syslog_server', checkMaxBytes(syslogSrv, FIELD_LIMITS.syslog_server));
  }

  const telemSec = config.value.telemetry_interval_sec;
  if (
      typeof telemSec !== 'number' ||
      !Number.isInteger(telemSec) ||
      (telemSec !== 0 && (telemSec < 10 || telemSec > 86400))
  ) {
    setErr('telemetry_interval_sec', '0 or 10–86400 s');
  }

  const firstErrorTab = TABS.find((t) => tabHasError(t.id))?.id ?? null;
  if (firstErrorTab) activeTab.value = firstErrorTab;
  return firstErrorTab === null;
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
  scheduleReconnectPoll(3000);
};

const handleDiscard = () => {
  config.value = cloneConfig(pristine.value);
  pollSeconds.value = pristinePollSeconds.value;
  certMarkedForRemoval.value = false;
  clearErrors();
};

const onOtaBusy = (busy: boolean) => {
  otaBusy.value = busy;
  emit('ota-busy', busy);
};

const onOtaBeforeReload = () => {
  emit('dirty', false);
  emit('ota-busy', false);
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
    wifi_ssid: norm(config.value.wifi_ssid),
    mqtt_uri: norm(config.value.mqtt_uri),
    mqtt_user: norm(config.value.mqtt_user),
    mqtt_base_topic: norm(config.value.mqtt_base_topic) || 'dali_bridge',
    client_id: norm(config.value.client_id),
    http_domain: norm(config.value.http_domain) || 'dalimqtt',
    http_user: norm(config.value.http_user),
    syslog_server: norm(config.value.syslog_server),
    hass_discovery_prefix: norm(config.value.hass_discovery_prefix) || 'homeassistant',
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

  const userChanged = payload.http_user !== norm(pristine.value.http_user);
  const passChanged = Boolean(config.value.http_pass);
  const domainChanged = payload.http_domain !== (norm(pristine.value.http_domain) || 'dalimqtt');
  const wifiChanged = !isEthernet.value && payload.wifi_ssid !== norm(pristine.value.wifi_ssid);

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
      emit('ota-busy', false);
      if (domainChanged || wifiChanged) {
        rebootTargetUrl.value = `http://${payload.http_domain}.local`;
        rebootState.value = 'redirect';
      } else {
        rebootState.value = 'waiting';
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
  emit('ota-busy', false);
});
</script>

<template>
  <section class="page">
    <div class="page-head">
      <h1>Settings</h1>
    </div>

    <div v-if="rebootState === 'waiting'" class="panel panel-pad row">
      <AppIcon name="refresh" :size="16" class="spin"/>
      <span>Settings saved. Waiting for device reboot…</span>
    </div>

    <div v-else-if="rebootState === 'redirect'" class="panel panel-pad row-wrap">
      <AppIcon name="check" :size="16" class="ok-icon"/>
      <span>
        Settings saved. Rebooting — open
        <a :href="rebootTargetUrl" class="mono">{{ rebootTargetUrl }}</a>
        once online.
      </span>
    </div>

    <div v-else-if="loading" class="panel empty">
      <AppIcon name="refresh" :size="18" class="spin"/>
    </div>

    <div v-else-if="loadError" class="panel panel-pad">
      <div class="banner banner-danger">
        <span>{{ loadError }}</span>
        <button type="button" class="btn btn-sm" @click="loadConfig">Retry</button>
      </div>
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
          <span>{{ t.label }}</span>
          <span v-if="tabHasError(t.id)" class="dot dot-danger"/>
        </button>

        <div class="settings-nav-divider" aria-hidden="true"/>

        <a
            v-for="link in EXTERNAL_LINKS"
            :key="link.href"
            :href="link.href"
            target="_blank"
            rel="noopener noreferrer"
            class="settings-tab settings-link"
        >
          <span>{{ link.label }}</span>
          <AppIcon name="external-link" :size="14" class="link-icon"/>
        </a>
      </nav>

      <div class="settings-body">
        <form class="panel" novalidate @submit.prevent="handleSave">
          <div v-show="activeTab === 'network'" class="panel-pad section-fields">
            <template v-if="!isEthernet">
              <div class="field">
                <label class="label" for="cfg-ssid">Wi-Fi SSID <span class="req">*</span></label>
                <input
                    id="cfg-ssid"
                    v-model="config.wifi_ssid"
                    type="text"
                    class="input"
                    :class="{ invalid: errors.wifi_ssid }"
                    :maxlength="FIELD_LIMITS.wifi_ssid"
                    @input="clearError('wifi_ssid')"
                />
                <span v-if="errors.wifi_ssid" class="error-text">{{ errors.wifi_ssid }}</span>
              </div>

              <div class="field">
                <label class="label" for="cfg-wpass">Wi-Fi Password</label>
                <input
                    id="cfg-wpass"
                    v-model="config.wifi_password"
                    type="password"
                    class="input"
                    :class="{ invalid: errors.wifi_password }"
                    :maxlength="FIELD_LIMITS.wifi_password"
                    :placeholder="config.has_wifi_pass ? 'Unchanged' : 'Enter password'"
                    autocomplete="new-password"
                    @input="clearError('wifi_password')"
                />
                <span v-if="errors.wifi_password" class="error-text">{{ errors.wifi_password }}</span>
              </div>
            </template>

            <div v-else class="banner">
              <span class="secondary-text">Interface: Ethernet (DHCP)</span>
            </div>

            <div class="field">
              <label class="label" for="cfg-mdns">mDNS Domain</label>
              <input
                  id="cfg-mdns"
                  v-model="config.http_domain"
                  type="text"
                  class="input mono"
                  :class="{ invalid: errors.http_domain }"
                  :maxlength="FIELD_LIMITS.http_domain"
                  @input="clearError('http_domain')"
              />
              <span v-if="errors.http_domain" class="error-text">{{ errors.http_domain }}</span>
              <span v-else class="hint mono">http://{{ norm(config.http_domain) || 'dalimqtt' }}.local</span>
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
                  :maxlength="FIELD_LIMITS.mqtt_uri"
                  placeholder="mqtts://host:8883"
                  @input="clearError('mqtt_uri')"
              />
              <span v-if="errors.mqtt_uri" class="error-text">{{ errors.mqtt_uri }}</span>
            </div>

            <div class="field-grid">
              <div class="field">
                <label class="label" for="cfg-muser">Username</label>
                <input
                    id="cfg-muser"
                    v-model="config.mqtt_user"
                    type="text"
                    class="input"
                    :class="{ invalid: errors.mqtt_user }"
                    :maxlength="FIELD_LIMITS.mqtt_user"
                    autocomplete="off"
                    @input="clearError('mqtt_user')"
                />
                <span v-if="errors.mqtt_user" class="error-text">{{ errors.mqtt_user }}</span>
              </div>
              <div class="field">
                <label class="label" for="cfg-mpass">Password</label>
                <input
                    id="cfg-mpass"
                    v-model="config.mqtt_pass"
                    type="password"
                    class="input"
                    :class="{ invalid: errors.mqtt_pass }"
                    :maxlength="FIELD_LIMITS.mqtt_pass"
                    :placeholder="config.has_mqtt_pass ? 'Unchanged' : ''"
                    autocomplete="new-password"
                    @input="clearError('mqtt_pass')"
                />
                <span v-if="errors.mqtt_pass" class="error-text">{{ errors.mqtt_pass }}</span>
              </div>
            </div>

            <div class="field-grid">
              <div class="field">
                <label class="label" for="cfg-topic">Base Topic</label>
                <input
                    id="cfg-topic"
                    v-model="config.mqtt_base_topic"
                    type="text"
                    class="input mono"
                    :class="{ invalid: errors.mqtt_base_topic }"
                    :maxlength="FIELD_LIMITS.mqtt_base_topic"
                    @input="clearError('mqtt_base_topic')"
                />
                <span v-if="errors.mqtt_base_topic" class="error-text">{{ errors.mqtt_base_topic }}</span>
              </div>
              <div class="field">
                <label class="label" for="cfg-cid">Client ID <span class="req">*</span></label>
                <input
                    id="cfg-cid"
                    v-model="config.client_id"
                    type="text"
                    class="input mono"
                    :class="{ invalid: errors.client_id }"
                    :maxlength="FIELD_LIMITS.client_id"
                    @input="clearError('client_id')"
                />
                <span v-if="errors.client_id" class="error-text">{{ errors.client_id }}</span>
              </div>
            </div>

            <div class="field">
              <div class="row">
                <label class="label" for="cfg-cert">TLS CA Certificate (PEM)</label>
                <span class="spacer"/>
                <input ref="certInput" type="file" accept=".pem,.crt,.cer" class="sr-only" @change="handleCertUpload"/>
                <button type="button" class="btn btn-ghost btn-sm" @click="certInput?.click()">
                  <AppIcon name="upload" :size="13"/>
                  <span>Load file</span>
                </button>
              </div>

              <div v-if="config.has_mqtt_ca_cert && !config.mqtt_ca_cert" class="banner">
                <div class="row">
                  <AppIcon name="shield" :size="14"/>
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
                  :class="{ invalid: errors.mqtt_ca_cert }"
                  :placeholder="config.has_mqtt_ca_cert ? 'Paste new PEM to replace' : '-----BEGIN CERTIFICATE-----'"
                  @input="certMarkedForRemoval = false; clearError('mqtt_ca_cert')"
              />
              <span v-if="errors.mqtt_ca_cert" class="error-text">{{ errors.mqtt_ca_cert }}</span>
            </div>

            <div class="divider"/>

            <label class="switch">
              <input v-model="config.hass_discovery_enabled" type="checkbox" @change="clearError('hass_discovery_prefix')"/>
              <span>Home Assistant Discovery</span>
            </label>

            <div class="field">
              <label class="label" for="cfg-haprefix">Discovery Prefix</label>
              <input
                  id="cfg-haprefix"
                  v-model="config.hass_discovery_prefix"
                  type="text"
                  class="input mono"
                  :class="{ invalid: errors.hass_discovery_prefix }"
                  :maxlength="FIELD_LIMITS.hass_discovery_prefix"
                  placeholder="homeassistant"
                  :disabled="!config.hass_discovery_enabled"
                  @input="clearError('hass_discovery_prefix')"
              />
              <span v-if="errors.hass_discovery_prefix" class="error-text">{{ errors.hass_discovery_prefix }}</span>
            </div>
          </div>

          <div v-show="activeTab === 'dali'" class="panel-pad section-fields">
            <template v-if="config.buses && config.buses[0]">
              <label class="switch">
                <input v-model="config.buses[0].enabled" type="checkbox" @change="clearError('rx_pin'); clearError('tx_pin')"/>
                <span>Enable DALI Driver 0</span>
              </label>

              <div v-if="config.buses[0].enabled" class="field-grid">
                <div class="field">
                  <label class="label" for="cfg-rx">RX GPIO</label>
                  <input
                      id="cfg-rx"
                      v-model.number="config.buses[0].rx_pin"
                      type="number"
                      min="-1"
                      max="48"
                      class="input mono"
                      :class="{ invalid: errors.rx_pin }"
                      @input="clearError('rx_pin'); clearError('tx_pin')"
                  />
                  <span v-if="errors.rx_pin" class="error-text">{{ errors.rx_pin }}</span>
                </div>
                <div class="field">
                  <label class="label" for="cfg-tx">TX GPIO</label>
                  <input
                      id="cfg-tx"
                      v-model.number="config.buses[0].tx_pin"
                      type="number"
                      min="-1"
                      max="48"
                      class="input mono"
                      :class="{ invalid: errors.tx_pin }"
                      @input="clearError('tx_pin')"
                  />
                  <span v-if="errors.tx_pin" class="error-text">{{ errors.tx_pin }}</span>
                </div>
              </div>

              <div v-if="config.buses[0].enabled" class="field-grid">
                <label class="switch">
                  <input v-model="config.buses[0].invert_rx" type="checkbox"/>
                  <span>Invert RX</span>
                </label>
                <label class="switch">
                  <input v-model="config.buses[0].invert_tx" type="checkbox"/>
                  <span>Invert TX</span>
                </label>
              </div>
            </template>

            <div class="field">
              <label class="label" for="cfg-poll">Poll Interval (seconds) <span class="req">*</span></label>
              <input
                  id="cfg-poll"
                  v-model.number="pollSeconds"
                  type="number"
                  min="0.5"
                  max="86400"
                  step="0.1"
                  class="input mono"
                  :class="{ invalid: errors.poll }"
                  @input="clearError('poll')"
              />
              <span v-if="errors.poll" class="error-text">{{ errors.poll }}</span>
            </div>

            <div class="divider"/>

            <div class="field">
              <label class="switch">
                <input v-model="config.raw_monitor_enabled" type="checkbox"/>
                <span>Raw Bus Monitor</span>
              </label>
              <span class="hint">
                Publishes frames to <code>{{ norm(config.mqtt_base_topic) || 'dali_bridge' }}/raw/monitor</code>
              </span>
            </div>
          </div>

          <div v-show="activeTab === 'system'" class="panel-pad section-fields">
            <div class="field-grid">
              <div class="field">
                <label class="label" for="cfg-huser">WebUI Username <span class="req">*</span></label>
                <input
                    id="cfg-huser"
                    v-model="config.http_user"
                    type="text"
                    class="input"
                    :class="{ invalid: errors.http_user }"
                    :maxlength="FIELD_LIMITS.http_user"
                    @input="clearError('http_user')"
                />
                <span v-if="errors.http_user" class="error-text">{{ errors.http_user }}</span>
              </div>
              <div class="field">
                <label class="label" for="cfg-hpass">WebUI Password</label>
                <input
                    id="cfg-hpass"
                    v-model="config.http_pass"
                    type="password"
                    class="input"
                    :class="{ invalid: errors.http_pass }"
                    :maxlength="FIELD_LIMITS.http_pass"
                    :placeholder="config.has_http_pass ? 'Unchanged' : 'Enter password'"
                    autocomplete="new-password"
                    @input="clearError('http_pass')"
                />
                <span v-if="errors.http_pass" class="error-text">{{ errors.http_pass }}</span>
              </div>
            </div>

            <div class="divider"/>

            <label class="switch">
              <input v-model="config.syslog_enabled" type="checkbox" @change="clearError('syslog_server')"/>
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
                  :maxlength="FIELD_LIMITS.syslog_server"
                  placeholder="192.168.1.100"
                  :disabled="!config.syslog_enabled"
                  @input="clearError('syslog_server')"
              />
              <span v-if="errors.syslog_server" class="error-text">{{ errors.syslog_server }}</span>
              <span class="hint">UDP 514 (RFC 5424)</span>
            </div>

            <div class="divider"/>

            <div class="field">
              <label class="label" for="cfg-telem">Telemetry Interval (seconds)</label>
              <input
                  id="cfg-telem"
                  v-model.number="config.telemetry_interval_sec"
                  type="number"
                  min="0"
                  max="86400"
                  step="1"
                  class="input mono"
                  :class="{ invalid: errors.telemetry_interval_sec }"
                  @input="clearError('telemetry_interval_sec')"
              />
              <span v-if="errors.telemetry_interval_sec" class="error-text">{{ errors.telemetry_interval_sec }}</span>
              <span v-else class="hint">10–86400 s, or 0 to disable</span>
            </div>
          </div>

          <div class="panel-footer form-foot">
            <span v-if="isDirty && willReboot" class="badge badge-warn">Reboot required</span>
            <span class="spacer"/>
            <button v-if="isDirty" type="button" class="btn btn-sm" :disabled="saving || otaBusy"
                    @click="handleDiscard">
              Discard
            </button>
            <button type="submit" class="btn btn-primary btn-sm" :disabled="!isDirty || saving || otaBusy">
              <AppIcon v-if="saving" name="refresh" :size="13" class="spin"/>
              <span>{{ saving ? 'Saving…' : willReboot ? 'Save & Reboot' : 'Save' }}</span>
            </button>
          </div>
        </form>

        <OtaMaintenancePanel
            v-show="activeTab === 'system'"
            :ota-info="otaInfo"
            :has-unsaved-settings="isDirty"
            @busy="onOtaBusy"
            @before-reload="onOtaBeforeReload"
        />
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
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: 8px;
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

.settings-tab:focus-visible {
  outline: none;
  box-shadow: 0 0 0 2px var(--ring);
}

.settings-tab.active {
  background: var(--bg-elevated);
  color: var(--text);
  box-shadow: inset 0 0 0 1px var(--border);
}

.settings-nav-divider {
  height: 1px;
  background: var(--border);
  margin: 6px 0;
}

.settings-link,
.settings-link:hover {
  text-decoration: none;
}

.link-icon {
  color: var(--text-muted);
  flex-shrink: 0;
  transition: color var(--ease);
}

.settings-link:hover .link-icon {
  color: var(--text-secondary);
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

.ok-icon {
  color: var(--ok);
  flex-shrink: 0;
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
    flex-shrink: 0;
  }

  .settings-nav-divider {
    width: 1px;
    height: auto;
    align-self: stretch;
    margin: 4px 2px;
    flex-shrink: 0;
  }
}
</style>