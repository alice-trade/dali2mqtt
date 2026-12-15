/*
 * Copyright (c) 2026 Alice-Trade Inc.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

export const FIELD_LIMITS = {
    wifi_ssid: 32,
    wifi_password: 64,
    mqtt_uri: 128,
    mqtt_user: 32,
    mqtt_pass: 64,
    mqtt_base_topic: 64,
    client_id: 32,
    mqtt_ca_cert: 2048,
    http_domain: 32,
    http_user: 32,
    http_pass: 64,
    syslog_server: 64,
    hass_discovery_prefix: 32,
} as const;

const encoder = new TextEncoder();

export function utf8Bytes(value: string): number {
    return encoder.encode(value).length;
}

export function checkMaxBytes(value: string | undefined, max: number): string | null {
    if (!value) return null;
    return utf8Bytes(value) > max ? `Max ${max} bytes` : null;
}

export function validateMqttUri(raw: string): string | null {
    const uri = raw.trim();
    if (!uri) return 'Required';
    if (!/^(mqtt|mqtts|ssl|ws|wss):\/\/.+/i.test(uri)) return 'Use mqtt:// or mqtts:// scheme';
    return checkMaxBytes(uri, FIELD_LIMITS.mqtt_uri);
}

export function validateTopic(raw: string | undefined, max: number): string | null {
    const val = (raw || '').trim();
    if (!val) return null;
    if (/[+#\s]/.test(val) || val.startsWith('/') || val.endsWith('/')) {
        return 'Invalid MQTT topic';
    }
    return checkMaxBytes(val, max);
}

export function validateMdnsDomain(raw: string | undefined): string | null {
    const val = (raw || '').trim();
    if (!val) return null;
    if (!/^[a-zA-Z0-9]([a-zA-Z0-9-]*[a-zA-Z0-9])?$/.test(val)) {
        return 'Letters, digits, and hyphens only';
    }
    return checkMaxBytes(val, FIELD_LIMITS.http_domain);
}

export function validateGpio(pin: number): string | null {
    return !Number.isInteger(pin) || pin < -1 || pin > 48 ? 'GPIO -1..48' : null;
}