<!--
  - Copyright (c) 2026 Alice-Trade Inc.
  - SPDX-License-Identifier: GPL-3.0-or-later
  -->

<script setup lang="ts">
import { computed, onMounted, onUnmounted, reactive, ref } from 'vue';
import axios from 'axios';
import { api, clearAuth, getErrorMessage, setAuth } from '../api';
import { useTheme } from '../composables/useTheme';
import { toast } from '../composables/useToast';
import type { ConfigData } from '../types';
import AppIcon from './ui/AppIcon.vue';

const props = defineProps<{
  networkType: string;
}>();

const emit = defineEmits<{
  logout: [];
  completed: [];
}>();

const { isDark, toggleTheme } = useTheme();

const isEthernet = computed(() => props.networkType === 'Ethernet');
const step = ref<1 | 2>(isEthernet.value ? 2 : 1);
const loading = ref(true);
const saving = ref(false);
const submitted = ref(false);
const showWifiPass = ref(false);
const showMqttPass = ref(false);
const advancedOpen = ref(false);
const loadedHttpUser = ref('');
const certInput = ref<HTMLInputElement | null>(null);
const errors = reactive<Record<string, string>>({});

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
  buses: [{ enabled: true, rx_pin: -1, tx_pin: -1 }],
  hass_discovery_enabled: true,
  hass_discovery_prefix: 'homeassistant',
});

const clearErrors = () => {
  for (const key of Object.keys(errors)) {
    delete errors[key];
  }
};

const loadDefaults = async () => {
  loading.value = true;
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
  } catch (err) {
    toast.error(getErrorMessage(err, 'Failed to load defaults'));
  } finally {
    loading.value = false;
  }
};

const validateStep1 = (): boolean => {
  clearErrors();
  if (!isEthernet.value && !config.value.wifi_ssid.trim()) {
    errors.wifi_ssid = 'Required';
    return false;
  }
  return true;
};

const validateStep2 = (): boolean => {
  clearErrors();
  let ok = true;

  const uri = config.value.mqtt_uri.trim();
  if (!uri) {
    errors.mqtt_uri = 'Required';
    ok = false;
  } else if (!/^(mqtt|mqtts|ssl|ws|wss):\/\/.+/i.test(uri)) {
    errors.mqtt_uri = 'Use mqtt:// or mqtts:// scheme';
    ok = false;
  }

  if (!config.value.client_id.trim()) {
    errors.client_id = 'Required';
    advancedOpen.value = true;
    ok = false;
  }

  if (!config.value.http_user.trim()) {
    errors.http_user = 'Required';
    advancedOpen.value = true;
    ok = false;
  }

  const bus0 = config.value.buses?.[0];
  if (bus0?.enabled) {
    if (!Number.isInteger(bus0.rx_pin) || bus0.rx_pin < -1 || bus0.rx_pin > 48) {
      errors.rx_pin = 'GPIO -1..48';
      advancedOpen.value = true;
      ok = false;
    }
    if (!Number.isInteger(bus0.tx_pin) || bus0.tx_pin < -1 || bus0.tx_pin > 48) {
      errors.tx_pin = 'GPIO -1..48';
      advancedOpen.value = true;
      ok = false;
    }
  }

  return ok;
};

const goNext = () => {
  if (validateStep1()) {
    step.value = 2;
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
        emit('logout');
        return;
      }
      // Still rebooting
    }
    if (isMounted) scheduleOnlinePoll(2500);
  }, delayMs);
};

const pollUntilOnline = () => {
  scheduleOnlinePoll(2500);
};

const handleSave = async () => {
  if (!validateStep1()) {
    step.value = 1;
    return;
  }
  if (!validateStep2()) return;

  saving.value = true;
  const payload: Partial<ConfigData> = {
    ...config.value,
    wifi_ssid: config.value.wifi_ssid.trim(),
    mqtt_uri: config.value.mqtt_uri.trim(),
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

  try {
    await api.saveConfig(payload);

    const userChanged = payload.http_user !== loadedHttpUser.value;
    const passChanged = Boolean(payload.http_pass);
    if (passChanged && payload.http_user) {
      const token = setAuth(payload.http_user, payload.http_pass!);
      localStorage.setItem('auth', token);
    } else if (userChanged) {
      clearAuth();
      localStorage.removeItem('auth');
    }

    submitted.value = true;
    if (isEthernet.value) {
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
        <span class="brand-mark">
          <AppIcon name="bulb" :size="16" />
        </span>
        <strong>DALI2MQTT</strong>
        <span class="badge">Setup</span>
      </div>
      <div class="row">
        <button
            type="button"
            class="btn btn-ghost btn-icon btn-sm"
            :title="isDark ? 'Light theme' : 'Dark theme'"
            @click="toggleTheme"
        >
          <AppIcon :name="isDark ? 'sun' : 'moon'" :size="15" />
        </button>
        <button
            type="button"
            class="btn btn-ghost btn-icon btn-sm"
            title="Sign out"
            @click="emit('logout')"
        >
          <AppIcon name="logout" :size="15" />
        </button>
      </div>
    </header>

    <main class="setup-main">
      <div v-if="submitted" class="panel panel-pad setup-done">
        <span class="done-icon">
          <AppIcon name="check" :size="20" />
        </span>
        <h2>Configuration saved</h2>
        <p v-if="!isEthernet" class="secondary-text">
          Bridge is restarting and connecting to <strong>{{ config.wifi_ssid }}</strong>.
          Reconnect to your network and open:
        </p>
        <p v-else class="secondary-text">
          Bridge is restarting. Waiting for reconnect…
        </p>
        <code class="mono">http://{{ config.http_domain || 'dalimqtt' }}.local</code>
      </div>

      <div v-else class="panel setup-card">
        <div v-if="!isEthernet" class="stepper">
          <button
              type="button"
              class="step-item"
              :class="{ active: step === 1, done: step > 1 }"
              @click="step = 1"
          >
            <span class="step-num">1</span>
            <span>Wi-Fi</span>
          </button>
          <span class="step-line" />
          <button
              type="button"
              class="step-item"
              :class="{ active: step === 2 }"
              :disabled="!config.wifi_ssid.trim()"
              @click="goNext"
          >
            <span class="step-num">2</span>
            <span>MQTT</span>
          </button>
        </div>

        <div v-if="loading" class="empty">
          <AppIcon name="refresh" :size="18" class="spin" />
        </div>

        <form v-else class="setup-form" novalidate @submit.prevent="step === 1 ? goNext() : handleSave()">
          <template v-if="step === 1 && !isEthernet">
            <div class="field">
              <label class="label" for="setup-ssid">Wi-Fi SSID <span class="req">*</span></label>
              <input
                  id="setup-ssid"
                  v-model="config.wifi_ssid"
                  type="text"
                  class="input"
                  :class="{ invalid: errors.wifi_ssid }"
                  placeholder="2.4 GHz network name"
                  autocomplete="off"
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
                    :placeholder="config.has_wifi_pass ? 'Unchanged' : 'Optional for open network'"
                    autocomplete="new-password"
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
            </div>

            <div class="setup-actions">
              <span class="spacer" />
              <button type="submit" class="btn btn-primary">
                <span>Continue</span>
                <AppIcon name="chevron-right" :size="14" />
              </button>
            </div>
          </template>

          <template v-else>
            <div class="field">
              <label class="label" for="setup-uri">Broker URI <span class="req">*</span></label>
              <input
                  id="setup-uri"
                  v-model="config.mqtt_uri"
                  type="text"
                  class="input mono"
                  :class="{ invalid: errors.mqtt_uri }"
                  placeholder="mqtt://192.168.1.10:1883"
                  autocomplete="off"
              />
              <span v-if="errors.mqtt_uri" class="error-text">{{ errors.mqtt_uri }}</span>
            </div>

            <div class="field-grid">
              <div class="field">
                <label class="label" for="setup-muser">Username</label>
                <input id="setup-muser" v-model="config.mqtt_user" type="text" class="input" autocomplete="off" />
              </div>
              <div class="field">
                <label class="label" for="setup-mpass">Password</label>
                <div class="pass-wrap">
                  <input
                      id="setup-mpass"
                      v-model="config.mqtt_pass"
                      :type="showMqttPass ? 'text' : 'password'"
                      class="input pass-input"
                      :placeholder="config.has_mqtt_pass ? 'Unchanged' : ''"
                      autocomplete="new-password"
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
              </div>
            </div>

            <div class="field">
              <label class="label" for="setup-topic">Base Topic</label>
              <input id="setup-topic" v-model="config.mqtt_base_topic" type="text" class="input mono" placeholder="dali_bridge" />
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
                <div class="field-grid">
                  <div class="field">
                    <label class="label" for="setup-cid">Client ID <span class="req">*</span></label>
                    <input
                        id="setup-cid"
                        v-model="config.client_id"
                        type="text"
                        class="input input-sm mono"
                        :class="{ invalid: errors.client_id }"
                    />
                    <span v-if="errors.client_id" class="error-text">{{ errors.client_id }}</span>
                  </div>
                  <div class="field">
                    <label class="label" for="setup-mdns">mDNS Domain</label>
                    <input id="setup-mdns" v-model="config.http_domain" type="text" class="input input-sm mono" />
                  </div>
                </div>

                <div class="field-grid">
                  <div class="field">
                    <label class="label" for="setup-huser">WebUI User <span class="req">*</span></label>
                    <input
                        id="setup-huser"
                        v-model="config.http_user"
                        type="text"
                        class="input input-sm"
                        :class="{ invalid: errors.http_user }"
                    />
                  </div>
                  <div class="field">
                    <label class="label" for="setup-hpass">WebUI Password</label>
                    <input
                        id="setup-hpass"
                        v-model="config.http_pass"
                        type="password"
                        class="input input-sm"
                        placeholder="Unchanged"
                        autocomplete="new-password"
                    />
                  </div>
                </div>

                <div v-if="config.buses && config.buses[0]" class="field-grid">
                  <div class="field">
                    <label class="label" for="setup-rx">DALI RX GPIO</label>
                    <input id="setup-rx" v-model.number="config.buses[0].rx_pin" type="number" min="-1" max="48" class="input input-sm mono" :class="{ invalid: errors.rx_pin }" />
                    <span v-if="errors.rx_pin" class="error-text">{{ errors.rx_pin }}</span>
                  </div>
                  <div class="field">
                    <label class="label" for="setup-tx">DALI TX GPIO</label>
                    <input id="setup-tx" v-model.number="config.buses[0].tx_pin" type="number" min="-1" max="48" class="input input-sm mono" :class="{ invalid: errors.tx_pin }" />
                    <span v-if="errors.tx_pin" class="error-text">{{ errors.tx_pin }}</span>
                  </div>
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
                      :placeholder="config.has_mqtt_ca_cert ? 'Installed (leave blank to keep)' : '-----BEGIN CERTIFICATE-----'"
                  />
                </div>
              </div>
            </details>

            <div class="setup-actions">
              <button v-if="!isEthernet" type="button" class="btn" :disabled="saving" @click="step = 1">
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

.brand-mark {
  width: 28px;
  height: 28px;
  border-radius: var(--radius-sm);
  background: var(--accent-soft);
  color: var(--accent);
  display: inline-flex;
  align-items: center;
  justify-content: center;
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

.step-item:disabled {
  cursor: not-allowed;
  opacity: 0.5;
}

.step-item.active {
  color: var(--text);
}

.step-item.done {
  color: var(--accent);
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
  color: var(--accent);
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