/*
 * Copyright (c) 2026 Alice-Trade Inc.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

export type BusHealth = 'ok' | 'short_circuit';
export type BusOperationState = 'idle' | 'scanning' | 'initializing' | 'refreshing_groups';
export type OtaStatus = 'idle' | 'in_progress' | 'success' | 'failed';
export type AppRoute = 'overview' | 'devices' | 'groups' | 'settings';

export interface OtaInfo {
  installed_version: string;
  running_partition?: string;
  pending_verify?: boolean;
  is_updating: boolean;
  status: OtaStatus;
  percentage: number;
  last_error?: string;
}

export interface BusStats {
  tx_frames: number;
  rx_frames: number;
  collisions: number;
  noise_corrupted: number;
  timeouts: number;
  tx_retries: number;
}

export interface SystemInfo {
  version: string;
  chip_model: string;
  chip_cores: number;
  firmware_verbosity_level: number;
  free_heap: number;
  uptime_seconds: number;
  ip: string;
  network_type: 'Wi-Fi' | 'Ethernet' | string;
  mqtt_status: 'Connected' | 'Disconnected' | string;
  net_status: 'Connected' | 'Disconnected' | string;
  dali_status: 'Idle' | 'Scanning' | 'Initializing' | 'Busy' | string;
  bus_health: BusHealth;
  bus_stats?: BusStats;
  gears_count: number;
  inputs_count: number;
  fault_count: number;
  offline_count: number;
  configured: boolean;
  ota?: OtaInfo;
}

export interface DaliDevice {
  long_address: string;
  driverId?: number;
  short_address: number;
  type: 'gear' | 'input';
  available: boolean;
  gtin?: string;
  level?: number;
  lamp_failure?: boolean;
  dt?: number | null;
  min?: number;
  max?: number;
  on_level?: number;
  fail_level?: number;
  supports_tc?: boolean;
  supports_rgb?: boolean;
}

export interface DaliBusConfig {
  enabled: boolean;
  rx_pin: number;
  tx_pin: number;
  invert_rx: boolean;
  invert_tx: boolean;
}

export interface ConfigData {
  wifi_ssid: string;
  wifi_password?: string;
  has_wifi_pass?: boolean;
  mqtt_uri: string;
  mqtt_user?: string;
  mqtt_pass?: string;
  has_mqtt_pass?: boolean;
  mqtt_ca_cert?: string;
  has_mqtt_ca_cert?: boolean;
  client_id: string;
  mqtt_base_topic: string;
  http_domain: string;
  http_user: string;
  http_pass?: string;
  has_http_pass?: boolean;
  syslog_server?: string;
  syslog_enabled?: boolean;
  dali_poll_interval_ms?: number;
  telemetry_interval_sec?: number;
  buses?: DaliBusConfig[];
  hass_discovery_enabled?: boolean;
  hass_discovery_prefix?: string;
  raw_monitor_enabled?: boolean;
}

export interface SaveConfigResponse {
  status: string;
  reboot?: boolean;
  message?: string;
}

export interface ControlResponse {
  status: string;
  level: number;
}

export interface SceneData {
  scene_id: number;
  levels: Record<string, number>;
}

export type DeviceNames = Record<string, string>;
export type GroupAssignments = Record<string, number[]>;
export type PowerState = 'ON' | 'OFF';