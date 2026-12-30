<!--
  - Copyright (c) 2026 Alice-Trade Inc.
  - SPDX-License-Identifier: GPL-3.0-or-later
  -->

<script setup lang="ts">
import { computed, onMounted, onUnmounted, reactive, ref, watch } from 'vue';
import axios from 'axios';
import { api, clearAuth, getErrorMessage, setAuth } from '../api';
import { toast } from '../composables/useToast';
import type { ConfigData } from '../types';
import {
  FIELD_LIMITS,
  checkMaxBytes,
  validateGpio,
  validateMdnsDomain,
  validateMqttUri,
  validateTopic,
} from '../validation';
import AppIcon from './ui/AppIcon.vue';
import BrandLogo from './ui/BrandLogo.vue';

type WizardStep = 1 | 2 | 3;
const props = defineProps<{
  networkType: string;
}>();

const emit = defineEmits<{
  logout: [notice?: string];
  completed: [];
}>();

const isEthernet = computed(() => props.networkType === 'Ethernet');
const step = ref<WizardStep>(isEthernet.value ? 2 : 1);
const loading = ref(true);
const loadError = ref('');
const saving = ref(false);
const submitted = ref(false);
const manualReconnect = ref(false);
const showWifiPass = ref(false);
const showMqttPass = ref(false);
const showHttpPass = ref(false);
const advancedOpen = ref(false);
const loadedHttpUser = ref('');
const loadedHttpDomain = ref('dalimqtt');
const certInput = ref<HTMLInputElement | null>(null);
const errors = reactive<Record<string, string>>({});

watch(isEthernet, (eth) => {
  if (eth && step.value === 1) {
    step.value = 2;
  }
});

const steps = computed<{ id: WizardStep; num: number; label: string }[]>(() =>
    isEthernet.value
        ? [
          { id: 2, num: 1, label: 'MQTT' },
          { id: 3, num: 2, label: 'DALI & System' },
        ]
        : [
          { id: 1, num: 1, label: 'Wi-Fi' },
          { id: 2, num: 2, label: 'MQTT' },
          { id: 3, num: 3, label: 'DALI & System' },
        ],
);

let reconnectTimer: ReturnType<typeof setTimeout> | null = null;
let isMounted = true;

const config = ref<ConfigData>({
  wifi_ssid: '',
  wifi_password: '',
  mqtt_uri: '',
  mqtt_user: '',
  mqtt_pass: '',
  mqtt_ca_cert: '',
  client_id: '',
  mqtt_base_topic: 'dali_bridge',
  http_domain: 'dalimqtt',
  http_user: 'admin',
  http_pass: '',
  dali_poll_interval_ms: 300000,
  buses: [{ enabled: true, rx_pin: -1, tx_pin: -1, invert_rx: true, invert_tx: false }],
  hass_discovery_enabled: true,
  hass_discovery_prefix: 'homeassistant',
});

const targetUrl = computed(
    () => `http://${config.value.http_domain.trim() || 'dalimqtt'}.local`,
);

const clearError = (key: string) => {
  delete errors[key];
};

const clearStepErrors = (keys: string[]) => {
  for (const key of keys) {
    delete errors[key];
  }
};

const isStepDisabled = (target: WizardStep): boolean => {
  if (target === 1) return false;
  if (!isEthernet.value && !config.value.wifi_ssid.trim()) return true;
  if (target === 3 && !config.value.mqtt_uri.trim()) return true;
  return false;
};

const loadDefaults = async () => {
  loading.value = true;
  loadError.value = '';
  try {
    const res = await api.getConfig();
    config.value = {
      ...config.value,
      ...res.data,
      wifi_password: '',
      mqtt_pass: '',
      http_pass: '',
      mqtt_ca_cert: '',
    };
    loadedHttpUser.value = res.data.http_user || 'admin';
    loadedHttpDomain.value = (res.data.http_domain || 'dalimqtt').trim();
  } catch (err) {
    const msg = getErrorMessage(err, 'Failed to load defaults');
    loadError.value = msg;
    toast.error(msg);
  } finally {
    loading.value = false;
  }
};

const validateStep1 = (): boolean => {
  clearStepErrors(['wifi_ssid', 'wifi_password']);
  if (isEthernet.value) return true;

  let ok = true;
  const ssid = config.value.wifi_ssid.trim();
  if (!ssid) {
    errors.wifi_ssid = 'Required';
    ok = false;
  } else {
    const ssidErr = checkMaxBytes(ssid, FIELD_LIMITS.wifi_ssid);
    if (ssidErr) {
      errors.wifi_ssid = ssidErr;
      ok = false;
    }
  }
  const passErr = checkMaxBytes(config.value.wifi_password, FIELD_LIMITS.wifi_password);
  if (passErr) {
    errors.wifi_password = passErr;
    ok = false;
  }
  return ok;
};

const validateStep2 = (): boolean => {
  clearStepErrors(['mqtt_uri', 'mqtt_user', 'mqtt_pass', 'mqtt_base_topic', 'client_id', 'mqtt_ca_cert']);
  let ok = true;
  let openAdv = false;

  const setErr = (key: string, msg: string | null, isAdv = false) => {
    if (!msg) return;
    errors[key] = msg;
    ok = false;
    if (isAdv) openAdv = true;
  };

  setErr('mqtt_uri', validateMqttUri(config.value.mqtt_uri));
  setErr('mqtt_user', checkMaxBytes(config.value.mqtt_user?.trim(), FIELD_LIMITS.mqtt_user));
  setErr('mqtt_pass', checkMaxBytes(config.value.mqtt_pass, FIELD_LIMITS.mqtt_pass));
  setErr('mqtt_base_topic', validateTopic(config.value.mqtt_base_topic, FIELD_LIMITS.mqtt_base_topic));

  const cid = config.value.client_id.trim();
  setErr('client_id', !cid ? 'Required' : checkMaxBytes(cid, FIELD_LIMITS.client_id), true);
  setErr('mqtt_ca_cert', checkMaxBytes(config.value.mqtt_ca_cert, FIELD_LIMITS.mqtt_ca_cert), true);

  if (openAdv) advancedOpen.value = true;
  return ok;
};

const validateStep3 = (): boolean => {
  clearStepErrors(['rx_pin', 'tx_pin', 'http_domain', 'http_user', 'http_pass']);
  let ok = true;

  const setErr = (key: string, msg: string | null) => {
    if (!msg) return;
    errors[key] = msg;
    ok = false;
  };

  const bus0 = config.value.buses?.[0];
  if (bus0?.enabled) {
    setErr('rx_pin', validateGpio(bus0.rx_pin));
    const txErr =
        validateGpio(bus0.tx_pin) ||
        (bus0.rx_pin >= 0 && bus0.rx_pin === bus0.tx_pin ? 'Must differ from RX' : null);
    setErr('tx_pin', txErr);
  }

  setErr('http_domain', validateMdnsDomain(config.value.http_domain));

  const huser = config.value.http_user.trim();
  setErr('http_user', !huser ? 'Required' : checkMaxBytes(huser, FIELD_LIMITS.http_user));
  setErr('http_pass', checkMaxBytes(config.value.http_pass, FIELD_LIMITS.http_pass));

  return ok;
};

const goToStep = (target: WizardStep) => {
  if (target === step.value) return;
  if (target < step.value) {
    step.value = target;
    return;
  }
  if (step.value === 1 && !validateStep1()) {
    return;
  }
  if (target === 3 && !validateStep2()) {
    step.value = 2;
    return;
  }
  step.value = target;
};

const handleStepSubmit = () => {
  if (step.value === 1) {
    goToStep(2);
  } else if (step.value === 2) {
    goToStep(3);
  } else {
    void handleSave();
  }
};

const handleCertSelect = (event: Event) => {
  const input = event.target as HTMLInputElement;
  const file = input.files?.[0];
  if (!file) return;
  const reader = new FileReader();
  reader.onload = () => {
    if (typeof reader.result === 'string') {
      config.value.mqtt_ca_cert = reader.result;
      clearError('mqtt_ca_cert');
    }
  };
  reader.readAsText(file);
  input.value = '';
};

const scheduleOnlinePoll = (delayMs: number) => {
  if (reconnectTimer) clearTimeout(reconnectTimer);
  reconnectTimer = setTimeout(async () => {
    reconnectTimer = null;
    if (!isMounted) return;
    try {
      const res = await api.getInfo(4000);
      if (!isMounted) return;
      if (res.data.configured) {
        emit('completed');
        return;
      }
    } catch (err) {
      if (!isMounted) return;
      if (axios.isAxiosError(err) && err.response?.status === 401) {
        emit('logout', 'Username updated — sign in again');
        return;
      }
      // Still rebooting
    }
    if (isMounted) scheduleOnlinePoll(2500);
  }, delayMs);
};

const pollUntilOnline = () => {
  scheduleOnlinePoll(3000);
};

const handleSave = async () => {
  if (!validateStep1()) {
    step.value = 1;
    return;
  }
  if (!validateStep2()) {
    step.value = 2;
    return;
  }
  if (!validateStep3()) {
    step.value = 3;
    return;
  }

  saving.value = true;
  const payload: Partial<ConfigData> = {
    ...config.value,
    wifi_ssid: config.value.wifi_ssid.trim(),
    mqtt_uri: config.value.mqtt_uri.trim(),
    mqtt_user: (config.value.mqtt_user || '').trim(),
    mqtt_base_topic: config.value.mqtt_base_topic.trim() || 'dali_bridge',
    client_id: config.value.client_id.trim(),
    http_domain: config.value.http_domain.trim() || 'dalimqtt',
    http_user: config.value.http_user.trim(),
  };

  if (!payload.wifi_password) delete payload.wifi_password;
  if (!payload.mqtt_pass) delete payload.mqtt_pass;
  if (!payload.http_pass) delete payload.http_pass;
  if (!payload.mqtt_ca_cert && config.value.has_mqtt_ca_cert) {
    delete payload.mqtt_ca_cert;
  }

  const userChanged = payload.http_user !== loadedHttpUser.value;
  const passChanged = Boolean(payload.http_pass);
  const domainChanged = payload.http_domain !== loadedHttpDomain.value;

  try {
    await api.saveConfig(payload);

    if (passChanged && payload.http_user) {
      const token = setAuth(payload.http_user, payload.http_pass!);
      localStorage.setItem('auth', token);
    } else if (userChanged) {
      clearAuth();
      localStorage.removeItem('auth');
    }

    manualReconnect.value = !isEthernet.value || domainChanged;
    submitted.value = true;
    if (!manualReconnect.value) {
      pollUntilOnline();
    }
  } catch (err) {
    toast.error(getErrorMessage(err, 'Failed to save configuration'));
  } finally {
    saving.value = false;
  }
};

onMounted(loadDefaults);

onUnmounted(() => {
  isMounted = false;
  if (reconnectTimer) clearTimeout(reconnectTimer);
});
</script>

<template>
  <div class="setup-shell">
    <header class="setup-top">
      <div class="row">
        <BrandLogo :size="28" />
        <strong>DALI2MQTT</strong>
        <span class="badge">Setup</span>
      </div>
      <button
          type="button"
          class="btn btn-ghost btn-icon btn-sm"
          title="Sign out"
          aria-label="Sign out"
          @click="emit('logout')"
      >
        <AppIcon name="logout" :size="15" />
      </button>
    </header>

    <main class="setup-main">
      <div v-if="submitted" class="panel panel-pad setup-done">
        <span class="done-icon">
          <AppIcon name="check" :size="20" />
        </span>
        <h2>Configuration saved</h2>
        <p v-if="!isEthernet" class="secondary-text">
          Bridge is restarting and connecting to <strong>{{ config.wifi_ssid.trim() }}</strong>.
          Reconnect to your network and open:
        </p>
        <p v-else-if="manualReconnect" class="secondary-text">
          Bridge is restarting with the new domain. Open:
        </p>
        <p v-else class="secondary-text">
          Bridge is restarting. Waiting for reconnect…
        </p>
        <a :href="targetUrl" class="mono">{{ targetUrl }}</a>
      </div>

      <div v-else class="panel setup-card">
        <div class="stepper">
          <template v-for="(s, idx) in steps" :key="s.id">
            <span v-if="idx > 0" class="step-line" />
            <button
                type="button"
                class="step-item"
                :class="{ active: step === s.id, done: step > s.id }"
                :disabled="saving || isStepDisabled(s.id)"
                @click="goToStep(s.id)"
            >
              <span class="step-num">{{ s.num }}</span>
              <span>{{ s.label }}</span>
            </button>
          </template>
        </div>

        <div v-if="loading" class="empty">
          <AppIcon name="refresh" :size="18" class="spin" />
        </div>

        <div v-else-if="loadError" class="panel-pad">
          <div class="banner banner-danger">
            <span>{{ loadError }}</span>
            <button type="button" class="btn btn-sm" @click="loadDefaults">Retry</button>
          </div>
        </div>

        <form v-else class="setup-form" novalidate @submit.prevent="handleStepSubmit">
          <template v-if="step === 1 && !isEthernet">
            <div class="field">
              <label class="label" for="setup-ssid">Wi-Fi SSID <span class="req">*</span></label>
              <input
                  id="setup-ssid"
                  v-model="config.wifi_ssid"
                  type="text"
                  class="input"
                  :class="{ invalid: errors.wifi_ssid }"
                  :maxlength="FIELD_LIMITS.wifi_ssid"
                  placeholder="2.4 GHz network name"
                  autocomplete="off"
                  @input="clearError('wifi_ssid')"
              />
              <span v-if="errors.wifi_ssid" class="error-text">{{ errors.wifi_ssid }}</span>
            </div>

            <div class="field">
              <label class="label" for="setup-wpass">Password</label>
              <div class="pass-wrap">
                <input
                    id="setup-wpass"
                    v-model="config.wifi_password"
                    :type="showWifiPass ? 'text' : 'password'"
                    class="input pass-input"
                    :class="{ invalid: errors.wifi_password }"
                    :maxlength="FIELD_LIMITS.wifi_password"
                    :placeholder="config.has_wifi_pass ? 'Unchanged' : 'Optional for open network'"
                    autocomplete="new-password"
                    @input="clearError('wifi_password')"
                />
                <button
                    type="button"
                    class="pass-toggle"
                    :aria-label="showWifiPass ? 'Hide password' : 'Show password'"
                    @click="showWifiPass = !showWifiPass"
                >
                  <AppIcon :name="showWifiPass ? 'eye-off' : 'eye'" :size="15" />
                </button>
              </div>
              <span v-if="errors.wifi_password" class="error-text">{{ errors.wifi_password }}</span>
            </div>

            <div class="setup-actions">
              <span class="spacer" />
              <button type="submit" class="btn btn-primary">
                <span>Continue</span>
                <AppIcon name="chevron-right" :size="14" />
              </button>
            </div>
          </template>

          <template v-else-if="step === 2">
            <div class="field">
              <label class="label" for="setup-uri">Broker URI <span class="req">*</span></label>
              <input
                  id="setup-uri"
                  v-model="config.mqtt_uri"
                  type="text"
                  class="input mono"
                  :class="{ invalid: errors.mqtt_uri }"
                  :maxlength="FIELD_LIMITS.mqtt_uri"
                  placeholder="mqtt://192.168.1.10:1883"
                  autocomplete="off"
                  @input="clearError('mqtt_uri')"
              />
              <span v-if="errors.mqtt_uri" class="error-text">{{ errors.mqtt_uri }}</span>
            </div>

            <div class="field-grid">
              <div class="field">
                <label class="label" for="setup-muser">Username</label>
                <input
                    id="setup-muser"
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
                <label class="label" for="setup-mpass">Password</label>
                <div class="pass-wrap">
                  <input
                      id="setup-mpass"
                      v-model="config.mqtt_pass"
                      :type="showMqttPass ? 'text' : 'password'"
                      class="input pass-input"
                      :class="{ invalid: errors.mqtt_pass }"
                      :maxlength="FIELD_LIMITS.mqtt_pass"
                      :placeholder="config.has_mqtt_pass ? 'Unchanged' : ''"
                      autocomplete="new-password"
                      @input="clearError('mqtt_pass')"
                  />
                  <button
                      type="button"
                      class="pass-toggle"
                      :aria-label="showMqttPass ? 'Hide password' : 'Show password'"
                      @click="showMqttPass = !showMqttPass"
                  >
                    <AppIcon :name="showMqttPass ? 'eye-off' : 'eye'" :size="15" />
                  </button>
                </div>
                <span v-if="errors.mqtt_pass" class="error-text">{{ errors.mqtt_pass }}</span>
              </div>
            </div>

            <div class="field">
              <label class="label" for="setup-topic">Base Topic</label>
              <input
                  id="setup-topic"
                  v-model="config.mqtt_base_topic"
                  type="text"
                  class="input mono"
                  :class="{ invalid: errors.mqtt_base_topic }"
                  :maxlength="FIELD_LIMITS.mqtt_base_topic"
                  placeholder="dali_bridge"
                  @input="clearError('mqtt_base_topic')"
              />
              <span v-if="errors.mqtt_base_topic" class="error-text">{{ errors.mqtt_base_topic }}</span>
            </div>

            <label class="switch">
              <input v-model="config.hass_discovery_enabled" type="checkbox" />
              <span>Home Assistant Discovery</span>
            </label>

            <details class="disclosure" :open="advancedOpen" @toggle="advancedOpen = ($event.target as HTMLDetailsElement).open">
              <summary>
                <span>Advanced</span>
                <AppIcon :name="advancedOpen ? 'chevron-down' : 'chevron-right'" :size="14" />
              </summary>

              <div class="adv-body">
                <div class="field">
                  <label class="label" for="setup-cid">Client ID <span class="req">*</span></label>
                  <input
                      id="setup-cid"
                      v-model="config.client_id"
                      type="text"
                      class="input input-sm mono"
                      :class="{ invalid: errors.client_id }"
                      :maxlength="FIELD_LIMITS.client_id"
                      @input="clearError('client_id')"
                  />
                  <span v-if="errors.client_id" class="error-text">{{ errors.client_id }}</span>
                </div>

                <div class="field">
                  <div class="row">
                    <label class="label" for="setup-cert">TLS CA Cert (PEM)</label>
                    <span class="spacer" />
                    <input ref="certInput" type="file" accept=".pem,.crt,.cer" class="sr-only" @change="handleCertSelect" />
                    <button type="button" class="btn btn-ghost btn-sm" @click="certInput?.click()">
                      <AppIcon name="upload" :size="13" />
                      <span>Load file</span>
                    </button>
                  </div>
                  <textarea
                      id="setup-cert"
                      v-model="config.mqtt_ca_cert"
                      rows="3"
                      class="textarea mono cert-box"
                      :class="{ invalid: errors.mqtt_ca_cert }"
                      :placeholder="config.has_mqtt_ca_cert ? 'Installed (leave blank to keep)' : '-----BEGIN CERTIFICATE-----'"
                      @input="clearError('mqtt_ca_cert')"
                  />
                  <span v-if="errors.mqtt_ca_cert" class="error-text">{{ errors.mqtt_ca_cert }}</span>
                </div>
              </div>
            </details>

            <div class="setup-actions">
              <button v-if="!isEthernet" type="button" class="btn" @click="step = 1">
                Back
              </button>
              <span class="spacer" />
              <button type="submit" class="btn btn-primary">
                <span>Continue</span>
                <AppIcon name="chevron-right" :size="14" />
              </button>
            </div>
          </template>

          <template v-else>
            <template v-if="config.buses && config.buses[0]">
              <span class="section-title">DALI Bus</span>

              <div class="field-grid">
                <div class="field">
                  <label class="label" for="setup-rx">RX GPIO</label>
                  <input
                      id="setup-rx"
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
                  <label class="label" for="setup-tx">TX GPIO</label>
                  <input
                      id="setup-tx"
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

              <div class="field-grid">
                <label class="switch">
                  <input v-model="config.buses[0].invert_rx" type="checkbox" />
                  <span>Invert RX</span>
                </label>
                <label class="switch">
                  <input v-model="config.buses[0].invert_tx" type="checkbox" />
                  <span>Invert TX</span>
                </label>
              </div>

              <div class="divider" />
            </template>

            <span class="section-title">WebUI &amp; REST API</span>

            <div class="field">
              <label class="label" for="setup-mdns">mDNS Domain</label>
              <input
                  id="setup-mdns"
                  v-model="config.http_domain"
                  type="text"
                  class="input mono"
                  :class="{ invalid: errors.http_domain }"
                  :maxlength="FIELD_LIMITS.http_domain"
                  @input="clearError('http_domain')"
              />
              <span v-if="errors.http_domain" class="error-text">{{ errors.http_domain }}</span>
              <span v-else class="hint mono">{{ targetUrl }}</span>
            </div>

            <div class="field-grid">
              <div class="field">
                <label class="label" for="setup-huser">Username <span class="req">*</span></label>
                <input
                    id="setup-huser"
                    v-model="config.http_user"
                    type="text"
                    class="input"
                    :class="{ invalid: errors.http_user }"
                    :maxlength="FIELD_LIMITS.http_user"
                    autocomplete="off"
                    @input="clearError('http_user')"
                />
                <span v-if="errors.http_user" class="error-text">{{ errors.http_user }}</span>
              </div>
              <div class="field">
                <label class="label" for="setup-hpass">Password</label>
                <div class="pass-wrap">
                  <input
                      id="setup-hpass"
                      v-model="config.http_pass"
                      :type="showHttpPass ? 'text' : 'password'"
                      class="input pass-input"
                      :class="{ invalid: errors.http_pass }"
                      :maxlength="FIELD_LIMITS.http_pass"
                      placeholder="Unchanged"
                      autocomplete="new-password"
                      @input="clearError('http_pass')"
                  />
                  <button
                      type="button"
                      class="pass-toggle"
                      :aria-label="showHttpPass ? 'Hide password' : 'Show password'"
                      @click="showHttpPass = !showHttpPass"
                  >
                    <AppIcon :name="showHttpPass ? 'eye-off' : 'eye'" :size="15" />
                  </button>
                </div>
                <span v-if="errors.http_pass" class="error-text">{{ errors.http_pass }}</span>
              </div>
            </div>

            <div class="setup-actions">
              <button type="button" class="btn" :disabled="saving" @click="step = 2">
                Back
              </button>
              <span class="spacer" />
              <button type="submit" class="btn btn-primary" :disabled="saving">
                <AppIcon v-if="saving" name="refresh" :size="14" class="spin" />
                <span>{{ saving ? 'Saving…' : 'Save & Connect' }}</span>
              </button>
            </div>
          </template>
        </form>
      </div>
    </main>
  </div>
</template>

<style scoped>
.setup-shell {
  min-height: 100dvh;
  display: flex;
  flex-direction: column;
}

.setup-top {
  height: var(--header-h);
  max-width: 560px;
  width: 100%;
  margin: 0 auto;
  padding: 0 16px;
  display: flex;
  align-items: center;
  justify-content: space-between;
}

.setup-main {
  flex: 1;
  display: flex;
  align-items: flex-start;
  justify-content: center;
  padding: 20px 16px 32px;
}

.setup-card,
.setup-done {
  width: min(500px, 100%);
}

.stepper {
  display: flex;
  align-items: center;
  gap: 10px;
  padding: 12px 18px;
  border-bottom: 1px solid var(--border);
}

.step-item {
  display: inline-flex;
  align-items: center;
  gap: 8px;
  border: 0;
  background: transparent;
  padding: 0;
  color: var(--text-muted);
  font: 500 0.8125rem/1 var(--font-sans);
  cursor: pointer;
}

.step-item:focus-visible {
  outline: none;
  border-radius: var(--radius-sm);
  box-shadow: 0 0 0 2px var(--ring);
}

.step-item:disabled {
  cursor: not-allowed;
  opacity: 0.5;
}

.step-item.active {
  color: var(--text);
}

.step-item.done {
  color: var(--accent-text);
}

.step-num {
  width: 20px;
  height: 20px;
  border-radius: 50%;
  display: inline-flex;
  align-items: center;
  justify-content: center;
  font-size: 0.75rem;
  border: 1px solid var(--border-strong);
}

.step-item.active .step-num {
  background: var(--accent);
  border-color: var(--accent);
  color: var(--accent-fg);
}

.step-item.done .step-num {
  background: var(--accent-soft);
  border-color: transparent;
  color: var(--accent-text);
}

.step-line {
  flex: 1;
  height: 1px;
  background: var(--border);
}

.setup-form {
  padding: 18px;
  display: flex;
  flex-direction: column;
  gap: 14px;
}

.section-title {
  font-size: 0.75rem;
  font-weight: 600;
  letter-spacing: 0.04em;
  text-transform: uppercase;
  color: var(--text-muted);
}

.divider {
  height: 1px;
  background: var(--border);
}

.pass-wrap {
  position: relative;
}

.pass-input {
  padding-right: 36px;
}

.pass-toggle {
  position: absolute;
  top: 50%;
  right: 6px;
  transform: translateY(-50%);
  display: inline-flex;
  align-items: center;
  justify-content: center;
  width: 26px;
  height: 26px;
  border: 0;
  border-radius: var(--radius-sm);
  background: transparent;
  color: var(--text-muted);
  cursor: pointer;
}

.pass-toggle:hover {
  color: var(--text);
}

.pass-toggle:focus-visible {
  outline: none;
  box-shadow: 0 0 0 2px var(--ring);
}

.adv-body {
  padding: 14px;
  display: flex;
  flex-direction: column;
  gap: 12px;
}

.cert-box {
  font-size: 0.75rem;
  white-space: pre;
}

.setup-actions {
  display: flex;
  align-items: center;
  gap: 8px;
  padding-top: 6px;
}

.setup-done {
  text-align: center;
  display: flex;
  flex-direction: column;
  align-items: center;
  gap: 10px;
  padding: 28px 20px;
}

.done-icon {
  width: 40px;
  height: 40px;
  border-radius: 50%;
  background: var(--ok-soft);
  color: var(--ok);
  display: inline-flex;
  align-items: center;
  justify-content: center;
}
</style>