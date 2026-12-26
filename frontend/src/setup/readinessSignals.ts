import { loadConfig, type ConfigMap } from './configApi';
import {
  fetchGitIdentityReady,
  fetchHostCount,
  fetchProjectCount,
  fetchSetupAccountStatus,
  type SetupAccountStatus,
} from './setupSignals';

export interface SetupReadinessSignals {
  config: ConfigMap;
  account: SetupAccountStatus;
  projectCount: number;
  hostCount: number;
  gitIdentityReady: boolean;
}

export async function fetchSetupReadinessSignals(): Promise<SetupReadinessSignals> {
  const [config, account, projectCount, hostCount, gitIdentityReady] = await Promise.all([
    loadConfig(),
    fetchSetupAccountStatus(),
    fetchProjectCount(),
    fetchHostCount(),
    fetchGitIdentityReady(),
  ]);
  return { config, account, projectCount, hostCount, gitIdentityReady };
}
