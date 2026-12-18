export interface DeviceSettings {
  dev_eui: string;
  token: string;
  server: string;
  path: string;
  enabled: boolean;
}

export interface DeviceInformation {
  last_checked?: string;
  signal_voltage?: string;
  signal_period?: string;
  battery_voltage?: string;
  solar_voltage?: string;
  battery?: string;
  timeout?: string;
  is_running_analyzing_process?: boolean;
  is_turned_on?: boolean;
  is_ultra_energy_saving_mode?: boolean;
  start_analyzing_process?: boolean;
}

export interface DeviceLoRaWanSettings {
  use_otaa: boolean;
  dev_eui: string;
  app_eui: string;
  app_key: string;
  net_key: string;
  dev_address: string;
  nets_key: string;
  apps_key: string;
  enabled: boolean;
  class_mode: string;
  band: number;
  sub_band: number;
  data_rate: number;
  rx2_dr: number;
  rx2_freq_hz: number;
  adr: boolean;
  confirm_mode: boolean;
}

export interface LightState {
  led_on: boolean;
}

export interface LightMqttSettings {
  unique_id: string;
  name: string;
  mqtt_path: string;
}

export interface UplinkStats {
  ok: number;
  fail: number;
  last_ok?: boolean;
  last_at_s?: number;
  last_response?: string;
}

export interface DiagnosticsEvent {
  t: number;
  epoch?: number;
  type: string;
  detail: string;
}

export interface DiagnosticsOp {
  op: string;
  n: number;
  max_ms: number;
  total_ms: number;
}

export interface Diagnostics {
  system: {
    uptime_s: number;
    epoch: number;
    reset_reason: string;
    free_heap: number;
    max_alloc_heap?: number;
    heap_fragmentation?: number;
    firmware_version?: string;
    wifi_connected: boolean;
    wifi_rssi?: number;
    min_free_heap?: number;
    min_max_alloc_heap?: number;
    max_loop_ms?: number;
    max_loop_op?: string;
    max_loop_at_s?: number;
    slow_loops?: number;
  };
  firmware_upload?: {
    result: 'ok' | 'failed' | 'client_disconnected' | 'stalled' | 'interrupted' | 'unknown';
    received: number;
    expected: number;
    error?: string;
    boots_ago: number;
  };
  boot?: {
    boot_count: number;
    reset_code: number;
    exc_cause?: number;
    exc_epc1?: string;
    exc_vaddr?: string;
    prev_trail_valid: boolean;
    prev_op?: string;
    prev_op_at_s?: number;
    rak_at_tries: number;
    rak_responded: boolean;
    rak_first_byte: number;
    adc_ok: boolean;
    lora_sync_ok?: boolean;
    lora_sync_failed_field?: string;
    lora_sync_failed_response?: string;
    lora_sync_fixed?: string;
    heartbeat: number;
    setup_ms: number;
  };
  ops?: DiagnosticsOp[];
  cycle: {
    analyzer_running?: boolean;
    reading_tries?: number;
    has_value?: boolean;
    lora_sent?: boolean;
    http_sent?: boolean;
    read_secuence?: number;
    read_secuence_counter?: number;
    electrifier_on?: boolean;
    battery_v?: number;
    battery_percent?: number;
    solar_v?: number;
    own_battery_v?: number;
    battery_low?: boolean;
    voltages_age_s?: number;
    lora_no_response_streak?: number;
    lora_unresponsive?: boolean;
    lora_next_reset_in_s?: number;
    send_cycle_age_s?: number;
    next_interval_read_in_s?: number;
  };
  config: {
    lorawan_enabled?: boolean;
    http_enabled?: boolean;
    ultra_energy_saving?: boolean;
    lorawan_class?: string;
    lorawan_band?: number;
    lorawan_sub_band?: number;
    lorawan_otaa?: boolean;
    lorawan_adr?: boolean;
    lorawan_data_rate_configured?: number;
    lorawan_confirm_mode?: boolean;
  };
  reading: {
    cycles: number;
    ok: number;
    timeouts: number;
    timeouts_no_first_falling: number;
    timeouts_no_rising: number;
    timeouts_no_second_falling: number;
    manual_blocked: number;
    adc_failures: number;
    analyzer_serial_cancels: number;
    last_analyzer_serial_cancel_at_s?: number;
    last_at_s?: number;
    last_timeout?: boolean;
    last_period_ms?: number;
    last_signal_voltage?: number;
    last_attempt?: {
      attempt: number;
      timeout: boolean;
      timeout_stage: number;
      duration_ms: number;
      samples: number;
      low_samples: number;
      adc_min_v: number;
      adc_max_v: number;
      peak_fence_v: number;
      adc_failures: number;
      isr_edges: number;
      isr_pulses: number;
      isr_interval_ms: number;
      isr_saturated: boolean;
      adc_min_fence_v?: number;
      adc_max_fence_v?: number;
      adc_continuous?: boolean;
      max_sample_gap_us?: number;
      max_pulse_lateness_us?: number;
      late_pulses?: number;
      isr_first_interval_us?: number;
      period_error_ms?: number;
    };
    late_pulses_total?: number;
    worst_sample_gap_us?: number;
    worst_pulse_lateness_us?: number;
    isr_pulses_total?: number;
    timeouts_with_isr_pulses?: number;
    isr_saturated_attempts?: number;
  };
  lorawan: {
    telemetry: UplinkStats;
    heartbeat: UplinkStats;
    ack: UplinkStats;
    other?: UplinkStats;
    telemetry_rejected?: number;
    rejected_data_rate?: string;
    rejected_payload_bytes?: number;
    uplink_timing?: {
      n: number;
      ok_ms: number;
      done_ms: number;
      done_ms_max: number;
      rx_before_done: number;
      rx_in_post_wait: number;
      post_wait_bytes: number;
      rx_after_done_ms_max: number;
    };
    uplink_timeouts: number;
    handshakes?: number;
    handshake_retries?: number;
    handshake_failures?: number;
    join_attempts: number;
    join_failures: number;
    last_join_ok?: boolean;
    give_ups: number;
    module_version?: string;
    module_resets?: number;
    module_reset_failures?: number;
    last_module_reset_at_s?: number;
    last_reset_responding?: boolean;
    last_reset_verified?: boolean;
    last_reset_failed_step?: string;
    last_reset_failed_response?: string;
    last_reset_fixed?: string;
    downlinks?: number;
    last_downlink_at_s?: number;
    last_downlink_rssi?: number;
    last_downlink_snr?: number;
  };
  http: {
    data_ok: number;
    data_fail: number;
    data_last_code: number;
    ack_ok: number;
    ack_fail: number;
    ack_last_code: number;
    commands_ok: number;
    commands_fail: number;
    commands_last_code: number;
    give_ups: number;
  };
  pulse_probe?: {
    running: boolean;
    started_at_s?: number;
    done_at_s?: number;
    aborted?: boolean;
    duration_ms?: number;
    raw_edges?: number;
    samples?: number;
    low_samples?: number;
    adc_failures?: number;
    pulses?: { t_ms: number; interval_ms?: number; peak_fence_v: number | null }[];
  };
  cycles_done: number;
  electrifier_changes?: number;
  events_dropped: number;
  events: DiagnosticsEvent[];
  complete?: boolean;
}

export interface ServiceChallenge {
  challenge: string;
  locked: boolean;
  retry_in_s?: number;
}

export interface ServiceUnlock {
  token: string;
  expires_in_s: number;
}
