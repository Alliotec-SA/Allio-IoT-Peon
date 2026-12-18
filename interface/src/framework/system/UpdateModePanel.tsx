import { FC, useCallback, useEffect, useRef, useState } from 'react';
import { Button } from '@mui/material';

import * as SystemApi from '../../api/system';
import { MessageBox } from '../../components';

const POLL_INTERVAL_MS = 5000;
const POLL_TIMEOUT_MS = 2000;
const RESTART_TIMEOUT_MS = 2 * 60 * 1000;

/** Enter or leave update mode: a restart that runs only the web interface, so a firmware upload
 *  gets the device to itself. The device leaves it on its own after 10 idle minutes. */
const UpdateModePanel: FC = () => {
  const [status, setStatus] = useState<SystemApi.UpdateModeStatus>();
  const [waitingFor, setWaitingFor] = useState<boolean>();
  const [error, setError] = useState<string>();
  const pollTimer = useRef<NodeJS.Timeout>();
  const deadline = useRef(0);

  const poll = useCallback(async () => {
    try {
      const response = await SystemApi.readUpdateMode(POLL_TIMEOUT_MS);
      setStatus(response.data);
      if (waitingFor !== undefined && response.data.active !== waitingFor) {
        throw new Error('still restarting');
      }
      setWaitingFor(undefined);
    } catch {
      if (waitingFor === undefined) {
        return;
      }
      if (Date.now() > deadline.current) {
        setWaitingFor(undefined);
        setError('The device did not come back. Reload the page in a minute.');
        return;
      }
      pollTimer.current = setTimeout(poll, POLL_INTERVAL_MS);
    }
  }, [waitingFor]);

  useEffect(() => {
    poll();
    return () => pollTimer.current && clearTimeout(pollTimer.current);
  }, [poll]);

  const restartInto = async (active: boolean) => {
    setError(undefined);
    try {
      await (active ? SystemApi.enterUpdateMode() : SystemApi.exitUpdateMode());
      deadline.current = Date.now() + RESTART_TIMEOUT_MS;
      setWaitingFor(active);
    } catch {
      setError('The device refused the request.');
    }
  };

  if (waitingFor !== undefined) {
    return <MessageBox my={2} level="info" message="Device restarting, please wait…" />;
  }
  if (!status) {
    return null;
  }
  return (
    <>
      {error && <MessageBox my={2} level="error" message={error} />}
      {status.active ? (
        <MessageBox
          my={2}
          level="warning"
          message={'Update mode: only the web interface is running. No readings or LoRaWAN/HTTP messages. '
            + `Back to normal in ${Math.ceil((status.remaining_s ?? 0) / 60)} min, or now:`}
        >
          <Button variant="outlined" onClick={() => restartInto(false)}>Leave update mode</Button>
        </MessageBox>
      ) : (
        <MessageBox
          my={2}
          level="info"
          message="If uploads fail, restart in update mode first: the device runs only the web interface until the upload, for up to 10 minutes."
        >
          <Button variant="outlined" onClick={() => restartInto(true)}>Restart in update mode</Button>
        </MessageBox>
      )}
    </>
  );
};

export default UpdateModePanel;
