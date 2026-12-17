import { AxiosPromise } from "axios";

import { AXIOS } from "../api/endpoints";
import { LightMqttSettings, LightState, DeviceSettings, DeviceLoRaWanSettings, DeviceInformation, Diagnostics, ServiceChallenge, ServiceUnlock } from "./types";

export function readLightState(): AxiosPromise<LightState> {
  return AXIOS.get('/lightState');
}

export function updateLightState(lightState: LightState): AxiosPromise<LightState> {
  return AXIOS.post('/lightState', lightState);
}

export function readBrokerSettings(): AxiosPromise<LightMqttSettings> {
  return AXIOS.get('/brokerSettings');
}

export function updateBrokerSettings(lightMqttSettings: LightMqttSettings): AxiosPromise<LightMqttSettings> {
  return AXIOS.post('/brokerSettings', lightMqttSettings);
}

export function readDeviceSettings(): AxiosPromise<DeviceSettings> {
  return AXIOS.get('/deviceSettings');
}

export function updateDeviceSettings(lightMqttSettings: DeviceSettings): AxiosPromise<DeviceSettings> {
  return AXIOS.post('/deviceSettings', lightMqttSettings);
}

export function readDeviceLoRaWanSettings(): AxiosPromise<DeviceLoRaWanSettings> {
  return AXIOS.get('/deviceLoraWanSettings');
}

export function updateDeviceLoRaWanSettings(lightMqttSettings: DeviceLoRaWanSettings): AxiosPromise<DeviceLoRaWanSettings> {
  return AXIOS.post('/deviceLoraWanSettings', lightMqttSettings);
}

export function readDeviceInfo(): AxiosPromise<DeviceInformation> {
  return AXIOS.get('/deviceState');
}

export function updateDeviceInfo(deviceInfo: DeviceInformation): AxiosPromise<DeviceInformation> {
  return AXIOS.post('/deviceState', deviceInfo);
}

// Technician unlock for Diagnostics. Kept in sessionStorage so it ends with the browser tab.
const SERVICE_TOKEN_KEY = 'service_token';

export const getServiceToken = () => sessionStorage.getItem(SERVICE_TOKEN_KEY) || '';
export const setServiceToken = (token: string) => sessionStorage.setItem(SERVICE_TOKEN_KEY, token);
export const clearServiceToken = () => sessionStorage.removeItem(SERVICE_TOKEN_KEY);

const serviceHeaders = () => ({ headers: { 'X-Service-Token': getServiceToken() } });

export function readDiagnostics(): AxiosPromise<Diagnostics> {
  return AXIOS.get('/diagnostics', serviceHeaders());
}

export function requestPulseProbe(): AxiosPromise<void> {
  return AXIOS.post('/diagnostics/pulse-probe', undefined, serviceHeaders());
}

export function readServiceChallenge(key: number): AxiosPromise<ServiceChallenge> {
  return AXIOS.get(`/service/challenge?key=${key}`);
}

export function unlockService(challenge: string, response: string): AxiosPromise<ServiceUnlock> {
  return AXIOS.post('/service/unlock', { challenge, response });
}
