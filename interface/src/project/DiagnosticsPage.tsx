import { FC, useCallback, useEffect, useState } from 'react';

import {
  Box, Button, Checkbox, FormControlLabel, Grid, Table, TableBody, TableCell, TableHead, TableRow, Typography
} from '@mui/material';
import RefreshIcon from '@mui/icons-material/Refresh';
import DownloadIcon from '@mui/icons-material/Download';

import { ButtonRow, FormLoader, MessageBox, SectionContent, useLayoutTitle } from '../components';
import { extractErrorMessage } from '../utils';

import * as DeviceApi from './api';
import ServiceUnlockPanel from './ServiceUnlockPanel';
import { Diagnostics, DiagnosticsEvent, UplinkStats } from './types';

/** Polling is opt-in and slow on purpose: every request costs the device a few KB of heap. */
const AUTO_REFRESH_MS = 15000;
// Probe listens 12 s; a little margin for the device to start it and finish.
const PULSE_PROBE_WAIT_MS = 14000;

const formatDuration = (totalSeconds?: number): string => {
  if (totalSeconds === undefined) {
    return '-';
  }
  const days = Math.floor(totalSeconds / 86400);
  const hours = Math.floor((totalSeconds % 86400) / 3600);
  const minutes = Math.floor((totalSeconds % 3600) / 60);
  const seconds = totalSeconds % 60;
  const hms = [hours, minutes, seconds].map((n) => n.toString().padStart(2, '0')).join(':');
  return days > 0 ? `${days}d ${hms}` : hms;
};

const ago = (uptimeNow: number, at?: number): string => (
  at === undefined ? '-' : `${formatDuration(Math.max(0, uptimeNow - at))} ago`
);

const eventTime = (event: DiagnosticsEvent, uptimeNow: number): string => (
  event.epoch ? new Date(event.epoch * 1000).toLocaleString() : ago(uptimeNow, event.t)
);

const yesNo = (value?: boolean): string => (value === undefined ? '-' : value ? 'yes' : 'no');

const HTTP_PSEUDO_CODES: { [code: number]: string } = {
  0: 'not attempted',
  [-100]: 'no WiFi',
  [-101]: 'connection setup failed',
};

const httpCode = (code: number): string => (HTTP_PSEUDO_CODES[code] ? `${code} (${HTTP_PSEUDO_CODES[code]})` : `${code}`);

const download = (fileName: string, content: string, mimeType: string) => {
  const url = URL.createObjectURL(new Blob([content], { type: mimeType }));
  const link = document.createElement('a');
  link.href = url;
  link.download = fileName;
  document.body.appendChild(link);
  link.click();
  document.body.removeChild(link);
  URL.revokeObjectURL(url);
};

const csvCell = (value: string | number): string => `"${String(value).replace(/"/g, '""')}"`;

const exportFileStem = (firmwareVersion?: string) => (
  `peon-diagnostics-v${firmwareVersion || 'unknown'}-${new Date().toISOString().replace(/[:.]/g, '-')}`
);

interface Row {
  label: string;
  value: string | number;
}

const KeyValueTable: FC<{ rows: Row[] }> = ({ rows }) => (
  <Table size="small">
    <TableBody>
      {rows.map((row) => (
        <TableRow key={row.label}>
          <TableCell sx={{ width: '55%' }}>{row.label}</TableCell>
          <TableCell>{row.value}</TableCell>
        </TableRow>
      ))}
    </TableBody>
  </Table>
);

const uplinkRows = (name: string, stats: UplinkStats, uptimeNow: number): Row[] => [
  { label: `${name}: ok / fail`, value: `${stats.ok} / ${stats.fail}` },
  { label: `${name}: last result`, value: stats.last_ok === undefined ? '-' : stats.last_ok ? 'OK' : 'FAILED' },
  { label: `${name}: last attempt`, value: ago(uptimeNow, stats.last_at_s) },
  { label: `${name}: last module response`, value: stats.last_response || '-' },
];

/** Only conclusions the counters support directly; anything deeper needs the serial log. */
const buildHints = (d: Diagnostics): string[] => {
  const hints: string[] = [];
  const { telemetry, heartbeat } = d.lorawan;
  if (d.cycle.lora_unresponsive) {
    hints.push('The LoRaWAN module is not answering at all. The firmware resets it automatically'
      + (d.cycle.lora_next_reset_in_s !== undefined ? `; next reset in ${formatDuration(d.cycle.lora_next_reset_in_s)}.` : '.'));
  }
  if ((d.lorawan.module_resets ?? 0) > 0) {
    hints.push(`The LoRaWAN module stopped answering and was reset ${d.lorawan.module_resets} time(s)`
      + ` (${d.lorawan.module_reset_failures ?? 0} reset(s) could not verify it).`);
  }
  if (d.lorawan.last_reset_fixed) {
    hints.push(`After the last reset the module's configuration differed from the saved one and was rewritten: ${d.lorawan.last_reset_fixed}.`);
  }
  const upload = d.firmware_upload;
  if (upload && upload.result !== 'ok') {
    const reasons: Record<string, string> = {
      failed: `the device refused it (${upload.error})`,
      client_disconnected: 'the browser connection dropped',
      stalled: 'nothing arrived for 2 minutes',
      interrupted: 'the device restarted in the middle of it',
    };
    hints.push(`The last firmware upload did not complete: ${reasons[upload.result] ?? upload.result}, `
      + `after ${upload.received} of ${upload.expected} bytes. The previous firmware kept running.`);
  }
  const boot = d.boot;
  if (boot && [1, 2, 3].includes(boot.reset_code)) {
    hints.push(`The previous run ended in a ${boot.reset_code === 2 ? 'crash (exception)' : 'watchdog reset'}`
      + (boot.prev_op && boot.prev_op !== 'none' ? ` while in "${boot.prev_op}" at ${boot.prev_op_at_s}s.` : ' outside any tracked operation.'));
  }
  if (boot && !boot.rak_responded) {
    hints.push('At boot the LoRaWAN module did not answer the wake-up AT probe.');
  }
  if (boot && !boot.adc_ok) {
    hints.push('At boot the ADS1115 did not answer on I2C: voltage readings are not reliable.');
  }
  if (boot && boot.lora_sync_ok === false) {
    hints.push(`At boot the LoRaWAN configuration check did not complete (${boot.lora_sync_failed_field || '?'}).`);
  }
  if ((d.lorawan.telemetry_rejected ?? 0) > 0) {
    hints.push(`The LoRaWAN module refused telemetry ${d.lorawan.telemetry_rejected} time(s) while answering. `
      + `It was on data rate "${d.lorawan.rejected_data_rate}" with a ${d.lorawan.rejected_payload_bytes}-byte frame `
      + '(US915 DR0 carries at most 11 bytes).');
  }
  if ((d.system.max_loop_ms ?? 0) >= 10000) {
    hints.push(`The main loop was blocked for ${((d.system.max_loop_ms ?? 0) / 1000).toFixed(1)} s, mostly in "${d.system.max_loop_op}".`);
  }
  if (telemetry.fail > 0 && heartbeat.ok > 0) {
    hints.push('LoRaWAN telemetry is failing while heartbeats get through. Compare both "last module response" '
      + 'values: a parameter or length error on telemetry only points to the payload size at the current data rate.');
  }
  if (d.lorawan.join_failures > 0) {
    hints.push(`LoRaWAN join failed ${d.lorawan.join_failures} time(s).`);
  }
  if (d.lorawan.uplink_timeouts > 0) {
    hints.push(`The LoRaWAN module did not confirm ${d.lorawan.uplink_timeouts} uplink(s) in time.`);
  }
  if (d.reading.timeouts > 0) {
    hints.push(`Signal read timed out ${d.reading.timeouts} time(s): ${d.reading.timeouts_no_first_falling} without any pulse, `
      + `${d.reading.timeouts_no_rising} without the rising edge, ${d.reading.timeouts_no_second_falling} without the second pulse.`);
  }
  if ((d.reading.timeouts_with_isr_pulses ?? 0) > 0) {
    hints.push(`In ${d.reading.timeouts_with_isr_pulses} timed-out read(s) the interrupt counter did see fence pulses: `
      + 'the pulses reach the pin but the polled measurement missed their edges.');
  }
  if (d.reading.timeouts > 0 && (d.reading.isr_pulses_total ?? 0) === 0 && d.reading.last_attempt) {
    hints.push('No pulse reached the signal pin in any read, not even on the interrupt counter. '
      + 'Check whether the fence is pulsing and the signal conditioning circuit.');
  }
  if (d.cycle.battery_low) {
    hints.push(`Electrifier battery is low (${(d.cycle.battery_v ?? 0).toFixed(2)} V). Most energizers stop pulsing `
      + 'below about 10.5-11 V, so reads will time out until it is charged.');
  }
  if ((d.reading.late_pulses_total ?? 0) > 0) {
    hints.push(`${d.reading.late_pulses_total} pulse(s) were noticed by the loop more than 1.2 ms late `
      + `(worst ${((d.reading.worst_pulse_lateness_us ?? 0) / 1000).toFixed(1)} ms): their voltage may read low.`);
  }
  if ((d.reading.isr_saturated_attempts ?? 0) > 0) {
    hints.push(`The interrupt counter was flooded by noise in ${d.reading.isr_saturated_attempts} read(s) and was switched off for those.`);
  }
  if (d.reading.analyzer_serial_cancels > 0) {
    hints.push(`A read was interrupted ${d.reading.analyzer_serial_cancels} time(s) by data arriving from the LoRaWAN module.`);
  }
  if (d.lorawan.give_ups > 0 || d.http.give_ups > 0) {
    hints.push(`Readings abandoned without delivery: LoRaWAN ${d.lorawan.give_ups}, HTTP ${d.http.give_ups}.`);
  }
  return hints;
};

const DiagnosticsPage: FC = () => {
  useLayoutTitle('Diagnostics');

  const [data, setData] = useState<Diagnostics>();
  const [errorMessage, setErrorMessage] = useState<string>();
  const [loading, setLoading] = useState<boolean>(false);
  const [autoRefresh, setAutoRefresh] = useState<boolean>(false);
  const [busy, setBusy] = useState<boolean>(false);
  const [locked, setLocked] = useState<boolean>(false);
  // When the shown snapshot was actually read from the device; exports can happen much later.
  const [fetchedAt, setFetchedAt] = useState<Date>();

  // Keeps the previous snapshot on screen while refreshing, unlike useRest which clears it.
  const loadData = useCallback(async () => {
    setLoading(true);
    try {
      setData((await DeviceApi.readDiagnostics()).data);
      setLocked(false);
      setFetchedAt(new Date());
      setErrorMessage(undefined);
      setBusy(false);
    } catch (error: any) {
      if (error?.response?.status === 403) {
        // Technician unlock missing or expired.
        DeviceApi.clearServiceToken();
        setLocked(true);
        setErrorMessage(undefined);
      } else if (error?.response?.status === 503) {
        // The device declines while it measures the signal, so the request cannot disturb the reading.
        setBusy(true);
        setErrorMessage(undefined);
      } else {
        setErrorMessage(extractErrorMessage(error, 'Problem loading diagnostics'));
      }
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    loadData();
  }, [loadData]);

  useEffect(() => {
    if (!autoRefresh) {
      return;
    }
    const interval = setInterval(loadData, AUTO_REFRESH_MS);
    return () => clearInterval(interval);
  }, [autoRefresh, loadData]);

  const exportJson = () => {
    if (!data) {
      return;
    }
    const payload = {
      firmware_version: data.system.firmware_version,
      exported_at: new Date().toISOString(),
      fetched_at: fetchedAt?.toISOString(),
      device_host: window.location.host,
      diagnostics: data,
    };
    download(`${exportFileStem(data.system.firmware_version)}.json`, JSON.stringify(payload, null, 2), 'application/json');
  };

  // The device starts the probe as soon as no reading is running; results are fetched after it ends.
  const runPulseProbe = async () => {
    try {
      await DeviceApi.requestPulseProbe();
      setErrorMessage(undefined);
      setTimeout(loadData, PULSE_PROBE_WAIT_MS);
    } catch (error: any) {
      if (error?.response?.status === 403) {
        DeviceApi.clearServiceToken();
        setLocked(true);
      } else {
        setErrorMessage(extractErrorMessage(error, 'Problem starting the pulse test'));
      }
    }
  };

  const exportEventsCsv = () => {
    if (!data) {
      return;
    }
    const header = ['uptime_s', 'epoch', 'local_time', 'type', 'detail'].map(csvCell).join(',');
    const lines = data.events.map((event) => [
      event.t,
      event.epoch ?? '',
      event.epoch ? new Date(event.epoch * 1000).toISOString() : '',
      event.type,
      event.detail,
    ].map(csvCell).join(','));
    download(`${exportFileStem(data.system.firmware_version)}-events.csv`, [header, ...lines].join('\n'), 'text/csv');
  };

  const busyMessage = (
    <MessageBox my={2} level="info" message="The device is measuring the signal right now. Try again in a few seconds.">
      <Button startIcon={<RefreshIcon />} variant="contained" onClick={loadData} disabled={loading}>
        Retry
      </Button>
    </MessageBox>
  );

  const content = () => {
    if (locked) {
      return <ServiceUnlockPanel onUnlocked={() => { setLocked(false); loadData(); }} />;
    }
    if (!data) {
      return busy ? busyMessage : <FormLoader onRetry={loadData} errorMessage={errorMessage} />;
    }
    const now = data.system.uptime_s;
    const hints = buildHints(data);

    return (
      <>
        <ButtonRow mb={2}>
          <Button startIcon={<RefreshIcon />} variant="contained" onClick={loadData} disabled={loading}>
            Refresh
          </Button>
          <Button startIcon={<DownloadIcon />} variant="outlined" onClick={exportJson}>
            Export JSON
          </Button>
          <Button startIcon={<DownloadIcon />} variant="outlined" onClick={exportEventsCsv}>
            Export events CSV
          </Button>
          <Button variant="outlined" onClick={runPulseProbe} disabled={data.pulse_probe?.running}>
            {data.pulse_probe?.running ? 'Pulse test running...' : 'Run pulse test (12 s)'}
          </Button>
          <FormControlLabel
            sx={{ ml: 1 }}
            control={<Checkbox checked={autoRefresh} onChange={(e) => setAutoRefresh(e.target.checked)} />}
            label="Auto refresh (15 s)"
          />
        </ButtonRow>

        {busy && busyMessage}
        {errorMessage && <MessageBox my={2} level="error" message={errorMessage} />}
        {data.complete !== true && (
          <MessageBox my={2} level="warning" message="The device response was truncated; some values may be missing." />
        )}
        <MessageBox
          my={2}
          level="info"
          message="Diagnostics are kept in RAM only: they reset on reboot and on deep sleep. Export them before restarting the device."
        />
        {hints.map((hint) => <MessageBox key={hint} my={1} level="warning" message={hint} />)}

        <Grid container spacing={2}>
          <Grid item xs={12} md={6}>
            <Typography variant="subtitle1" mt={2}>System</Typography>
            <KeyValueTable rows={[
              { label: 'Snapshot taken at', value: fetchedAt ? fetchedAt.toLocaleString() : '-' },
              { label: 'Uptime', value: formatDuration(now) },
              { label: 'Device time', value: data.system.epoch ? new Date(data.system.epoch * 1000).toLocaleString() : 'not synced (NTP)' },
              { label: 'Last reset reason', value: data.system.reset_reason || '-' },
              { label: 'Firmware', value: data.system.firmware_version || '-' },
              { label: 'Free heap / max block (bytes)', value: `${data.system.free_heap} / ${data.system.max_alloc_heap ?? '-'}` },
              { label: 'Lowest free heap / max block seen', value: data.system.min_free_heap === undefined ? '-' : `${data.system.min_free_heap} / ${data.system.min_max_alloc_heap}` },
              { label: 'Longest loop pass', value: data.system.max_loop_ms === undefined ? '-' : `${data.system.max_loop_ms} ms (${data.system.max_loop_op}, at ${data.system.max_loop_at_s}s)` },
              { label: 'Loop passes over 1 s', value: data.system.slow_loops ?? '-' },
              { label: 'WiFi', value: data.system.wifi_connected ? `connected (${data.system.wifi_rssi} dBm)` : 'disconnected' },
            ]} />

            {data.boot && (
              <>
                <Typography variant="subtitle1" mt={2}>Boot</Typography>
                <KeyValueTable rows={[
                  { label: 'Boots since power on', value: data.boot.boot_count },
                  { label: 'Reset code', value: data.boot.reset_code },
                  { label: 'Exception cause / PC / address', value: data.boot.exc_cause === undefined ? '-' : `${data.boot.exc_cause} / ${data.boot.exc_epc1} / ${data.boot.exc_vaddr}` },
                  { label: 'Previous run was in', value: data.boot.prev_trail_valid ? `${data.boot.prev_op} (at ${data.boot.prev_op_at_s}s)` : 'unknown (power loss)' },
                  { label: 'LoRaWAN wake-up AT', value: data.boot.rak_responded ? `answered after ${data.boot.rak_at_tries} failed probe(s), first byte ${data.boot.rak_first_byte}` : `no answer (${data.boot.rak_at_tries} probes)` },
                  { label: 'ADS1115', value: data.boot.adc_ok ? 'OK' : 'NOT RESPONDING' },
                  { label: 'LoRaWAN config check', value: data.boot.lora_sync_ok === undefined ? '-' : data.boot.lora_sync_ok ? 'completed' : 'stopped' },
                  { label: 'Config check: failed read', value: data.boot.lora_sync_failed_field ? `${data.boot.lora_sync_failed_field} / ${data.boot.lora_sync_failed_response}` : '-' },
                  { label: 'Config check: rewritten', value: data.boot.lora_sync_fixed || '-' },
                  { label: 'Boot heartbeat', value: data.boot.heartbeat === -1 ? 'skipped' : data.boot.heartbeat ? 'sent' : 'FAILED' },
                  { label: 'Setup duration', value: `${(data.boot.setup_ms / 1000).toFixed(1)} s` },
                ]} />
              </>
            )}

            {data.firmware_upload && (
              <>
                <Typography variant="subtitle1" mt={2}>Last firmware upload</Typography>
                <KeyValueTable rows={[
                  { label: 'Result', value: data.firmware_upload.result + (data.firmware_upload.error ? `: ${data.firmware_upload.error}` : '') },
                  { label: 'Bytes received', value: `${data.firmware_upload.received} of ${data.firmware_upload.expected}` },
                  { label: 'When', value: data.firmware_upload.boots_ago === 0 ? 'this run' : `${data.firmware_upload.boots_ago} boot(s) ago` },
                ]} />
              </>
            )}

            <Typography variant="subtitle1" mt={2}>Current cycle</Typography>
            <KeyValueTable rows={[
              { label: 'Electrifier output (relay)', value: data.cycle.electrifier_on === undefined ? '-' : data.cycle.electrifier_on ? 'ON' : 'OFF' },
              { label: 'Battery (last reading)', value: data.cycle.battery_v === undefined ? '-' : `${data.cycle.battery_v.toFixed(2)} V (${data.cycle.battery_percent}%)${data.cycle.battery_low ? ' LOW' : ''}, ${data.cycle.voltages_age_s} s ago` },
              { label: 'Solar panel / own battery', value: data.cycle.solar_v === undefined ? '-' : `${data.cycle.solar_v.toFixed(2)} V / ${(data.cycle.own_battery_v ?? 0).toFixed(2)} V` },
              { label: 'Electrifier changes since boot', value: data.electrifier_changes ?? '-' },
              { label: 'LoRaWAN module answering', value: data.cycle.lora_unresponsive === undefined ? '-' : data.cycle.lora_unresponsive ? 'NO' : 'yes' },
              { label: 'LoRaWAN commands without reply (streak)', value: data.cycle.lora_no_response_streak ?? '-' },
              { label: 'Analyzer running', value: yesNo(data.cycle.analyzer_running) },
              { label: 'Read attempts this cycle', value: data.cycle.reading_tries ?? '-' },
              { label: 'Reading pending delivery', value: yesNo(data.cycle.has_value) },
              { label: 'LoRaWAN delivered / skipped', value: yesNo(data.cycle.lora_sent) },
              { label: 'HTTP delivered / skipped', value: yesNo(data.cycle.http_sent) },
              { label: 'Read sequence counter', value: data.cycle.read_secuence_counter ?? '-' },
              { label: 'Sequence of last reading since boot', value: data.cycle.read_secuence ?? '-' },
              { label: 'Time waiting for delivery', value: formatDuration(data.cycle.send_cycle_age_s) },
              { label: 'Next scheduled read in', value: formatDuration(data.cycle.next_interval_read_in_s) },
            ]} />

            <Typography variant="subtitle1" mt={2}>Configuration</Typography>
            <KeyValueTable rows={[
              { label: 'LoRaWAN enabled', value: yesNo(data.config.lorawan_enabled) },
              { label: 'HTTP enabled', value: yesNo(data.config.http_enabled) },
              { label: 'Ultra energy saving', value: yesNo(data.config.ultra_energy_saving) },
              { label: 'LoRaWAN class / band / sub-band', value: `${data.config.lorawan_class ?? '-'} / ${data.config.lorawan_band ?? '-'} / ${data.config.lorawan_sub_band ?? '-'}` },
              { label: 'LoRaWAN OTAA', value: yesNo(data.config.lorawan_otaa) },
              { label: 'LoRaWAN ADR', value: yesNo(data.config.lorawan_adr) },
              { label: 'LoRaWAN data rate (configured)', value: data.config.lorawan_data_rate_configured ?? '-' },
              { label: 'LoRaWAN confirmed uplinks', value: yesNo(data.config.lorawan_confirm_mode) },
            ]} />
          </Grid>

          <Grid item xs={12} md={6}>
            <Typography variant="subtitle1" mt={2}>Signal reading</Typography>
            <KeyValueTable rows={[
              { label: 'Read cycles started', value: data.reading.cycles },
              { label: 'Successful reads', value: data.reading.ok },
              { label: 'Timeouts', value: data.reading.timeouts },
              { label: 'Timeouts: no pulse at all', value: data.reading.timeouts_no_first_falling },
              { label: 'Timeouts: no rising edge', value: data.reading.timeouts_no_rising },
              { label: 'Timeouts: no second pulse', value: data.reading.timeouts_no_second_falling },
              { label: 'Manual reads blocked (cooldown)', value: data.reading.manual_blocked },
              { label: 'ADC samples dropped', value: data.reading.adc_failures },
              { label: 'Reads interrupted by LoRaWAN serial', value: data.reading.analyzer_serial_cancels },
              { label: 'Pulses seen by interrupt (total)', value: data.reading.isr_pulses_total ?? '-' },
              { label: 'Timeouts where interrupt saw pulses', value: data.reading.timeouts_with_isr_pulses ?? '-' },
              { label: 'Last read', value: ago(now, data.reading.last_at_s) },
              { label: 'Last read timed out', value: yesNo(data.reading.last_timeout) },
              { label: 'Last period (ms) / peak (V)', value: `${data.reading.last_period_ms ?? '-'} / ${data.reading.last_signal_voltage ?? '-'}` },
            ]} />

            {data.reading.last_attempt && (
              <>
                <Typography variant="subtitle1" mt={2}>Last read attempt (detail)</Typography>
                <KeyValueTable rows={[
                  { label: 'Attempt / result', value: `${data.reading.last_attempt.attempt} / ${data.reading.last_attempt.timeout ? 'TIMEOUT' : 'OK'}` },
                  { label: 'Interrupt: pulses / raw edges', value: `${data.reading.last_attempt.isr_pulses} / ${data.reading.last_attempt.isr_edges}${data.reading.last_attempt.isr_saturated ? ' (flooded, switched off)' : ''}` },
                  { label: 'Interrupt: interval between last pulses', value: data.reading.last_attempt.isr_interval_ms ? `${data.reading.last_attempt.isr_interval_ms} ms` : '-' },
                  { label: 'ADC peak (fence volts)', value: Math.round(data.reading.last_attempt.peak_fence_v) },
                  { label: 'ADC min / max (input volts)', value: `${data.reading.last_attempt.adc_min_v.toFixed(4)} / ${data.reading.last_attempt.adc_max_v.toFixed(4)}` },
                  { label: 'ADC min / max (fence volts)', value: data.reading.last_attempt.adc_max_fence_v === undefined ? '-' : `${Math.round(data.reading.last_attempt.adc_min_fence_v ?? 0)} / ${Math.round(data.reading.last_attempt.adc_max_fence_v)}` },
                  { label: 'ADC mode', value: data.reading.last_attempt.adc_continuous === undefined ? '-' : data.reading.last_attempt.adc_continuous ? 'continuous' : 'single-shot' },
                  { label: 'Period: polled / interrupt-timed', value: data.reading.last_attempt.isr_first_interval_us
                    ? `${data.reading.last_attempt.timeout ? '-' : `${data.reading.last_period_ms ?? '-'} ms`} / ${(data.reading.last_attempt.isr_first_interval_us / 1000).toFixed(3)} ms`
                    : '-' },
                  { label: 'Period error (polled - interrupt)', value: data.reading.last_attempt.period_error_ms === undefined ? '-' : `${data.reading.last_attempt.period_error_ms.toFixed(3)} ms` },
                  { label: 'Worst loop pause during read', value: data.reading.last_attempt.max_sample_gap_us === undefined ? '-' : `${(data.reading.last_attempt.max_sample_gap_us / 1000).toFixed(2)} ms` },
                  { label: 'Worst pulse lateness / late pulses', value: data.reading.last_attempt.max_pulse_lateness_us === undefined ? '-' : `${(data.reading.last_attempt.max_pulse_lateness_us / 1000).toFixed(2)} ms / ${data.reading.last_attempt.late_pulses ?? 0}` },
                  { label: 'Polling: samples / LOW samples', value: `${data.reading.last_attempt.samples} / ${data.reading.last_attempt.low_samples}` },
                  { label: 'Polling: time between samples', value: data.reading.last_attempt.samples > 0 ? `${(data.reading.last_attempt.duration_ms / data.reading.last_attempt.samples).toFixed(2)} ms` : '-' },
                  { label: 'Attempt duration', value: `${data.reading.last_attempt.duration_ms} ms` },
                ]} />
              </>
            )}

            <Typography variant="subtitle1" mt={2}>LoRaWAN</Typography>
            <KeyValueTable rows={[
              ...uplinkRows('Telemetry', data.lorawan.telemetry, now),
              { label: 'Module firmware', value: data.lorawan.module_version ?? '-' },
              ...uplinkRows('Heartbeat', data.lorawan.heartbeat, now),
              ...uplinkRows('Command ACK', data.lorawan.ack, now),
              { label: 'Telemetry refused by module', value: data.lorawan.telemetry_rejected ?? '-' },
              { label: 'Data rate when refused / frame size', value: data.lorawan.rejected_data_rate ? `${data.lorawan.rejected_data_rate} / ${data.lorawan.rejected_payload_bytes} bytes` : '-' },
              { label: 'Uplink timing: OK / TX_DONE (last, ms)', value: data.lorawan.uplink_timing ? `${data.lorawan.uplink_timing.ok_ms} / ${data.lorawan.uplink_timing.done_ms} (max ${data.lorawan.uplink_timing.done_ms_max}) over ${data.lorawan.uplink_timing.n} uplinks` : '-' },
              { label: 'Downlinks before TX_DONE / in the 2.5 s wait after it', value: data.lorawan.uplink_timing ? `${data.lorawan.uplink_timing.rx_before_done} / ${data.lorawan.uplink_timing.rx_in_post_wait}` : '-' },
              { label: 'Bytes received during the wait after TX_DONE', value: data.lorawan.uplink_timing ? `${data.lorawan.uplink_timing.post_wait_bytes}${data.lorawan.uplink_timing.rx_in_post_wait ? `, latest downlink ${data.lorawan.uplink_timing.rx_after_done_ms_max} ms after TX_DONE` : ''}` : '-' },
              { label: 'Uplink timeouts', value: data.lorawan.uplink_timeouts },
              { label: 'AT handshakes / retried / failed', value: data.lorawan.handshakes === undefined ? '-' : `${data.lorawan.handshakes} / ${data.lorawan.handshake_retries} / ${data.lorawan.handshake_failures}` },
              { label: 'Join attempts / failures', value: `${data.lorawan.join_attempts} / ${data.lorawan.join_failures}` },
              { label: 'Last join', value: data.lorawan.last_join_ok === undefined ? '-' : data.lorawan.last_join_ok ? 'OK' : 'FAILED' },
              { label: 'Readings abandoned', value: data.lorawan.give_ups },
              { label: 'Module resets / failed resets', value: `${data.lorawan.module_resets ?? 0} / ${data.lorawan.module_reset_failures ?? 0}` },
              { label: 'Last module reset', value: ago(now, data.lorawan.last_module_reset_at_s) },
              {
                label: 'Last reset result',
                value: data.lorawan.last_reset_responding === undefined ? '-'
                  : !data.lorawan.last_reset_responding ? 'No OK to AT'
                    : data.lorawan.last_reset_verified ? 'Verified' : 'Verification stopped',
              },
              {
                label: 'Last reset: failed command / reply',
                value: data.lorawan.last_reset_failed_step ? `${data.lorawan.last_reset_failed_step} / ${data.lorawan.last_reset_failed_response}` : '-',
              },
              { label: 'Last reset: parameters rewritten', value: data.lorawan.last_reset_fixed || '-' },
              { label: 'Downlinks received', value: data.lorawan.downlinks ?? 0 },
              { label: 'Last downlink', value: ago(now, data.lorawan.last_downlink_at_s) },
              {
                label: 'Last downlink RSSI / SNR',
                value: data.lorawan.last_downlink_rssi === undefined ? '-' : `${data.lorawan.last_downlink_rssi} dBm / ${data.lorawan.last_downlink_snr} dB`,
              },
            ]} />

            <Typography variant="subtitle1" mt={2}>HTTP</Typography>
            <KeyValueTable rows={[
              { label: 'Telemetry ok / fail', value: `${data.http.data_ok} / ${data.http.data_fail}` },
              { label: 'Telemetry last code', value: httpCode(data.http.data_last_code) },
              { label: 'Command ACK ok / fail', value: `${data.http.ack_ok} / ${data.http.ack_fail}` },
              { label: 'Command ACK last code', value: httpCode(data.http.ack_last_code) },
              { label: 'Command polling ok / fail', value: `${data.http.commands_ok} / ${data.http.commands_fail}` },
              { label: 'Command polling last code', value: httpCode(data.http.commands_last_code) },
              { label: 'Readings abandoned', value: data.http.give_ups },
              { label: 'Completed cycles', value: data.cycles_done },
            ]} />
          </Grid>
        </Grid>

        {data.pulse_probe?.pulses && (
          <>
            <Typography variant="subtitle1" mt={3}>
              Pulse test: {data.pulse_probe.pulses.length} pulses, {data.pulse_probe.raw_edges} raw edges in {data.pulse_probe.duration_ms} ms
              {data.pulse_probe.aborted ? ' (aborted by a reading)' : ''}
            </Typography>
            <Box sx={{ overflowX: 'auto' }}>
              <Table size="small">
                <TableHead>
                  <TableRow>
                    <TableCell>#</TableCell>
                    <TableCell>Time (ms)</TableCell>
                    <TableCell>Interval from previous (ms)</TableCell>
                    <TableCell>Peak (fence volts)</TableCell>
                  </TableRow>
                </TableHead>
                <TableBody>
                  {data.pulse_probe.pulses.map((pulse, index) => (
                    <TableRow key={index}>
                      <TableCell>{index + 1}</TableCell>
                      <TableCell>{pulse.t_ms.toFixed(1)}</TableCell>
                      <TableCell>{pulse.interval_ms === undefined ? '-' : pulse.interval_ms.toFixed(3)}</TableCell>
                      <TableCell>{pulse.peak_fence_v === null ? 'not sampled (loop busy)' : pulse.peak_fence_v}</TableCell>
                    </TableRow>
                  ))}
                </TableBody>
              </Table>
            </Box>
          </>
        )}

        {data.ops && data.ops.length > 0 && (
          <>
            <Typography variant="subtitle1" mt={3}>Blocking operations (setup and loop)</Typography>
            <Box sx={{ overflowX: 'auto' }}>
              <Table size="small">
                <TableHead>
                  <TableRow>
                    <TableCell>Operation</TableCell>
                    <TableCell>Times</TableCell>
                    <TableCell>Longest (ms)</TableCell>
                    <TableCell>Total (s)</TableCell>
                  </TableRow>
                </TableHead>
                <TableBody>
                  {data.ops.map((op) => (
                    <TableRow key={op.op}>
                      <TableCell>{op.op}</TableCell>
                      <TableCell>{op.n}</TableCell>
                      <TableCell>{op.max_ms}</TableCell>
                      <TableCell>{(op.total_ms / 1000).toFixed(1)}</TableCell>
                    </TableRow>
                  ))}
                </TableBody>
              </Table>
            </Box>
          </>
        )}

        <Typography variant="subtitle1" mt={3}>
          Recent events (newest first{data.events_dropped > 0 ? `, ${data.events_dropped} older dropped` : ''})
        </Typography>
        <Box sx={{ overflowX: 'auto' }}>
          <Table size="small">
            <TableHead>
              <TableRow>
                <TableCell>When</TableCell>
                <TableCell>Type</TableCell>
                <TableCell>Detail</TableCell>
              </TableRow>
            </TableHead>
            <TableBody>
              {[...data.events].reverse().map((event, index) => (
                <TableRow key={`${event.t}-${index}`}>
                  <TableCell sx={{ whiteSpace: 'nowrap' }}>{eventTime(event, now)}</TableCell>
                  <TableCell sx={{ whiteSpace: 'nowrap' }}>{event.type}</TableCell>
                  <TableCell>{event.detail}</TableCell>
                </TableRow>
              ))}
            </TableBody>
          </Table>
        </Box>
      </>
    );
  };

  return (
    <SectionContent title="Diagnostics" titleGutter>
      {content()}
    </SectionContent>
  );
};

export default DiagnosticsPage;
