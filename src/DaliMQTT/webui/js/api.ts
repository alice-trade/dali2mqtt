/*
 * Copyright (c) 2026 Alice-Trade Inc.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

import axios from 'axios';
import type {
  BusOperationState,
  ConfigData,
  ControlResponse,
  DaliDevice,
  DeviceNames,
  GroupAssignments,
  PowerState,
  SaveConfigResponse,
  SceneData,
  SystemInfo,
} from './types';

const apiClient = axios.create({
  baseURL: '/',
  timeout: 30000,
});

type UnauthorizedHandler = () => void;
let unauthorizedHandler: UnauthorizedHandler | null = null;
let hasActiveAuth = false;

function encodeBase64Utf8(input: string): string {
  const bytes = new TextEncoder().encode(input);
  let binary = '';
  for (let i = 0; i < bytes.length; i++) {
    binary += String.fromCharCode(bytes[i]);
  }
  return btoa(binary);
}

export function onUnauthorized(handler: UnauthorizedHandler | null): void {
  unauthorizedHandler = handler;
}

export function setAuth(user: string, pass: string): string {
  const token = encodeBase64Utf8(`${user}:${pass}`);
  apiClient.defaults.headers.common['Authorization'] = `Basic ${token}`;
  hasActiveAuth = true;
  return token;
}

export function setAuthToken(token: string): void {
  apiClient.defaults.headers.common['Authorization'] = `Basic ${token}`;
  hasActiveAuth = true;
}

export function clearAuth(): void {
  delete apiClient.defaults.headers.common['Authorization'];
  hasActiveAuth = false;
}

export function getErrorMessage(err: unknown, fallback = 'Request failed'): string {
  if (axios.isAxiosError(err)) {
    const data = err.response?.data as { message?: string } | string | undefined;
    if (typeof data === 'string' && data.trim()) return data.trim();
    if (data && typeof data === 'object' && typeof data.message === 'string' && data.message.trim()) {
      return data.message;
    }
    if (err.code === 'ECONNABORTED') return 'Request timed out';
    if (!err.response) return 'Device unreachable';
  }
  return fallback;
}

apiClient.interceptors.response.use(
    (response) => response,
    (error) => {
      if (axios.isAxiosError(error) && error.response?.status === 401) {
        const wasAuthed = hasActiveAuth;
        clearAuth();
        localStorage.removeItem('auth');
        if (wasAuthed && unauthorizedHandler) {
          unauthorizedHandler();
        }
      }
      return Promise.reject(error);
    },
);

export const api = {
  getConfig() {
    return apiClient.get<ConfigData>('/api/config');
  },
  saveConfig(configData: Partial<ConfigData>) {
    return apiClient.post<SaveConfigResponse>('/api/config', configData);
  },
  getInfo(timeoutMs?: number) {
    return apiClient.get<SystemInfo>('/api/info', timeoutMs ? { timeout: timeoutMs } : undefined);
  },
  reboot() {
    return apiClient.post<SaveConfigResponse>('/api/system/reboot');
  },
  getDaliDevices() {
    return apiClient.get<DaliDevice[]>('/api/dali/devices');
  },
  controlDevice(address: string, level?: number, state?: PowerState) {
    return apiClient.post<ControlResponse>('/api/dali/device/control', { address, level, state });
  },
  removeDevice(address: string) {
    return apiClient.post<{ status: string; address: string }>('/api/dali/device/remove', { address });
  },
  daliScan() {
    return apiClient.post('/api/dali/scan');
  },
  getDaliStatus(timeoutMs?: number) {
    return apiClient.get<{ status: BusOperationState }>('/api/dali/status', timeoutMs ? { timeout: timeoutMs } : undefined);
  },
  daliInitialize() {
    return apiClient.post('/api/dali/initialize');
  },
  daliInitializeControlDevices() {
    return apiClient.post('/api/dali/initialize-cd');
  },
  getDaliNames() {
    return apiClient.get<DeviceNames>('/api/dali/names');
  },
  saveDaliNames(names: DeviceNames) {
    return apiClient.post('/api/dali/names', names);
  },
  getDaliGroups() {
    return apiClient.get<GroupAssignments>('/api/dali/groups');
  },
  saveDaliGroups(assignments: GroupAssignments) {
    return apiClient.post('/api/dali/groups', assignments);
  },
  daliRefreshGroups() {
    return apiClient.post('/api/dali/groups/refresh');
  },
  controlGroup(groupId: number, level?: number, state?: PowerState) {
    return apiClient.post<ControlResponse>('/api/dali/group/control', { group_id: groupId, level, state });
  },
  saveDaliScene(payload: SceneData) {
    return apiClient.post('/api/dali/scenes', payload);
  },
  getDaliScene(sceneId: number) {
    return apiClient.get<SceneData>(`/api/dali/scenes?id=${sceneId}`);
  },
  uploadFirmware(file: File, onProgress?: (percent: number) => void, sha256?: string) {
    const headers: Record<string, string> = {
      'Content-Type': 'application/octet-stream',
    };
    if (sha256 && sha256.trim()) {
      headers['X-Firmware-SHA256'] = sha256.trim();
    }
    return apiClient.post<SaveConfigResponse>('/api/ota/upload', file, {
      timeout: 0,
      headers,
      onUploadProgress: (evt) => {
        if (onProgress && evt.total) {
          const pct = Math.min(100, Math.round((evt.loaded * 100) / evt.total));
          onProgress(pct);
        }
      },
    });
  },
};