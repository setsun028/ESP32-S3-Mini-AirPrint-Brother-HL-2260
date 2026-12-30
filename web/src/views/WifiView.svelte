<script lang="ts">
  import { onMount } from 'svelte';

  type WifiStatus = { setup: boolean; ip: string; ssid?: string; state: string; token?: string };
  type Network = { ssid: string; rssi: number; secured: boolean };

  let wifi = $state<WifiStatus | null>(null);
  let networks = $state<Network[]>([]);
  let ssid = $state('');
  let password = $state('');
  let scanning = $state(false);
  let submitting = $state(false);
  let scanned = $state(false);
  let error = $state('');
  let refreshing = false;
  const connecting = $derived(submitting || wifi?.state === 'connecting');
  const selected = $derived(networks.find(n => n.ssid === ssid));

  async function refresh() {
    if (refreshing) return;
    refreshing = true;
    try {
      const response = await fetch('/api/wifi/status', { cache: 'no-store' });
      if (!response.ok) throw new Error();
      wifi = await response.json();
    } catch {
      if (!wifi) error = '暂时读不到网络状态，请确认手机已连上打印盒热点后重试。';
    } finally {
      refreshing = false;
    }
  }

  onMount(() => {
    void refresh();
    const poll = setInterval(refresh, 1800);
    return () => clearInterval(poll);
  });

  async function scan() {
    scanning = true;
    error = '';
    try {
      const response = await fetch('/api/wifi/scan', { cache: 'no-store' });
      if (!response.ok) throw new Error(response.status === 409 ? '正在连接，请稍等再扫描。' : '扫描失败，请重试。');
      networks = await response.json();
      scanned = true;
    } catch (e) {
      error = (e as Error).message;
    } finally {
      scanning = false;
    }
  }

  async function join(event: SubmitEvent) {
    event.preventDefault();
    if (!wifi?.token || !ssid || connecting) return;
    submitting = true;
    error = '';
    try {
      const response = await fetch('/api/wifi/connect', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ token: wifi.token, ssid, password }),
      });
      if (!response.ok) throw new Error(response.status === 409 ? '正在连接，请稍后重试。' : '请检查 Wi‑Fi 名称和密码。');
      password = '';
      wifi = { ...wifi, state: 'connecting' };
      void refresh();
    } catch (e) {
      error = (e as Error).message;
    } finally {
      submitting = false;
    }
  }
</script>

<section class="card wifi">
  <h2>连接路由器</h2>
  {#if wifi?.ip}
    <div class="network" role="status">
      <strong>已连接{wifi.ssid ? `到 ${wifi.ssid}` : '路由器'}</strong>
      <span>局域网地址 <a href={'http://' + wifi.ip + '/'}>{wifi.ip}</a></span>
      {#if wifi.state === 'save-failed'}
        <p class="err">本次联网已成功，配置保存失败，重启后需要重新配网。</p>
      {:else}
        <p>把手机切回同一路由器的 Wi‑Fi，再从系统「打印」里选择打印机。</p>
      {/if}
    </div>
  {/if}

  {#if wifi?.setup}
    {#if !wifi.ip}<p class="muted">选择路由器的 2.4 GHz Wi‑Fi，连接成功后这里会显示局域网地址。</p>{/if}
    <button class="btn" onclick={scan} disabled={scanning || connecting}>
      {scanning ? '正在扫描…' : '扫描附近 Wi‑Fi'}
    </button>
    {#if scanned && !networks.length}<p>暂未找到 Wi‑Fi，也可以手动输入名称。</p>{/if}
    <form onsubmit={join}>
      {#if networks.length}
        <label>附近的 Wi‑Fi
          <select value={selected?.ssid ?? ''} onchange={e => { ssid = e.currentTarget.value; }}>
            <option value="">请选择</option>
            {#each networks as network (network.ssid)}
              <option value={network.ssid}>{network.ssid} · {network.rssi} dBm</option>
            {/each}
          </select>
        </label>
      {/if}
      <label>Wi‑Fi 名称
        <input bind:value={ssid} required maxlength="32" autocomplete="off" disabled={connecting} />
      </label>
      <label>Wi‑Fi 密码
        <input type="password" bind:value={password} autocomplete="new-password" minlength="8" maxlength="63"
          required={selected?.secured ?? false} disabled={connecting} placeholder="开放网络留空" />
      </label>
      <button class="btn primary" type="submit" disabled={scanning || connecting}>
        {connecting ? '正在连接…' : '连接'}
      </button>
    </form>
    {#if wifi.state === 'failed'}
      <p class="err" role="alert">刚才的连接失败。请核对密码，确认路由器已开启 2.4 GHz，再重试。</p>
    {/if}
  {:else if wifi && !wifi.ip}
    <p>手机连到打印盒的配网热点，再打开 <a href="http://192.168.4.1/#/wifi">192.168.4.1</a>。</p>
  {:else if !wifi && !error}
    <p role="status">正在读取网络状态…</p>
  {/if}
  {#if error}<p class="err" role="alert">{error}</p>{/if}
</section>

<style>
  .wifi { max-width: 520px; padding: 20px; display: grid; gap: 14px; align-items: start; }
  h2, p { margin: 0; }
  form, label, .network { display: grid; gap: 8px; }
  form { gap: 12px; }
  input, select { min-width: 0; padding: 10px; color: var(--text); background: var(--surface);
    border: 1px solid var(--border); border-radius: 8px; font: inherit; }
  .network { padding: 12px; border-radius: 8px; background: var(--surface-2); }
  .btn { justify-self: start; }
</style>
