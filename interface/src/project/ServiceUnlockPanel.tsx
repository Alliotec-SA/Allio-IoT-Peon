import { FC, useCallback, useEffect, useState } from 'react';

import { Box, Button, MenuItem, TextField, Typography } from '@mui/material';
import LockOpenIcon from '@mui/icons-material/LockOpen';
import RefreshIcon from '@mui/icons-material/Refresh';

import { ButtonRow, MessageBox } from '../components';
import { extractErrorMessage } from '../utils';

import * as DeviceApi from './api';

interface ServiceUnlockPanelProps {
  onUnlocked: () => void;
}

/**
 * Technician unlock for Diagnostics. The device shows a one-time challenge; the technician computes
 * the 8-digit answer with tools/service_code.py and enters it here.
 */
const ServiceUnlockPanel: FC<ServiceUnlockPanelProps> = ({ onUnlocked }) => {
  const [keyId, setKeyId] = useState<number>(1);
  const [challenge, setChallenge] = useState<string>('');
  const [code, setCode] = useState<string>('');
  const [message, setMessage] = useState<string>();
  const [working, setWorking] = useState<boolean>(false);

  const loadChallenge = useCallback(async (key: number) => {
    try {
      const { data } = await DeviceApi.readServiceChallenge(key);
      setChallenge(data.challenge);
      setMessage(data.locked ? `Too many wrong codes. Try again in ${data.retry_in_s ?? 300} s.` : undefined);
    } catch (error: any) {
      setMessage(extractErrorMessage(error, 'Problem loading the challenge'));
    }
  }, []);

  useEffect(() => {
    loadChallenge(keyId);
  }, [keyId, loadChallenge]);

  const unlock = async () => {
    setWorking(true);
    try {
      const { data } = await DeviceApi.unlockService(challenge, code.trim());
      DeviceApi.setServiceToken(data.token);
      onUnlocked();
    } catch (error: any) {
      const status = error?.response?.status;
      setMessage(status === 429 ? 'Too many wrong codes. Wait 5 minutes and try again.'
        : status === 403 ? 'Wrong code. A new challenge was generated.'
          : extractErrorMessage(error, 'Problem unlocking'));
      setCode('');
      // Each challenge accepts a single answer, so always show a fresh one.
      loadChallenge(keyId);
    } finally {
      setWorking(false);
    }
  };

  return (
    <Box maxWidth={520}>
      <Typography variant="h6" gutterBottom>Technician access</Typography>
      <Typography variant="body2" gutterBottom>
        Diagnostics is for technical support. Run tools/service_code.py with this challenge and enter the 8-digit code.
      </Typography>
      {message && <MessageBox my={2} level="warning" message={message} />}
      <TextField
        select
        label="Key"
        value={keyId}
        onChange={(e) => setKeyId(Number(e.target.value))}
        margin="normal"
        sx={{ minWidth: 120 }}
      >
        <MenuItem value={1}>K1</MenuItem>
        <MenuItem value={2}>K2</MenuItem>
      </TextField>
      <TextField
        label="Challenge"
        value={challenge}
        fullWidth
        margin="normal"
        InputProps={{ readOnly: true }}
        onFocus={(e) => e.target.select()}
        helperText="Select and copy it (the page is plain HTTP, so there is no copy button)."
      />
      <TextField
        label="Code"
        value={code}
        onChange={(e) => setCode(e.target.value.replace(/\D/g, '').slice(0, 8))}
        fullWidth
        margin="normal"
        inputProps={{ inputMode: 'numeric' }}
      />
      <ButtonRow mt={1}>
        <Button
          startIcon={<LockOpenIcon />}
          variant="contained"
          onClick={unlock}
          disabled={working || code.length !== 8 || !challenge}
        >
          Unlock
        </Button>
        <Button startIcon={<RefreshIcon />} variant="outlined" onClick={() => loadChallenge(keyId)}>
          New challenge
        </Button>
      </ButtonRow>
    </Box>
  );
};

export default ServiceUnlockPanel;
