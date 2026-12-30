<script lang="ts">
  import { onMount } from 'svelte';

  type Boot = { partition: string; boot: string };
  type Firmware = Boot & { version: string; pending: boolean; busy: boolean; maxBytes: number };
  const endpoint = '/api/firmware';
  const storageKey = 'firmware.awaiting';
  const errors: Record<string, string> = {
    'lan-only': '请连回打印盒所在的路由器，再打开局域网管理地址。',
    key: '更新密钥不正确。',
    busy: '打印盒正在处理作业或更新，请等它空闲后重试。',
    size: '文件大小不符，请选择这块板子的 OTA 应用包。',
    'wrong-image': '这个文件不适用于当前打印盒。请选择对应的 OTA 应用包。',
    'invalid-image': '固件校验失败，请重新获取完整的 OTA 应用包。',
    interrupted: '上传中断，请确认网络稳定后重试。',
    flash: '写入或选定固件失败，请刷新状态后再试。',
    memory: '打印盒当前资源不足，请等待它空闲后再试。',
  };

  let current = $state<Firmware | null>(null);
  let file = $state<File | null>(null);
  let key = $state('');
  let uploading = $state(false);
  let percent = $state(0);
  let awaiting = $state<(Boot & { until: number }) | null>(null);
  let notice = $state('');
  let failure = $state('');
  let alive = true;
  let checking = false;

  function watchBoot(boot: Boot | null) {
    awaiting = boot ? { ...boot, until: Date.now() + 225_000 } : null;
    try {
      if (awaiting) sessionStorage.setItem(storageKey, JSON.stringify(awaiting));
      else sessionStorage.removeItem(storageKey);
    } catch { /* the status can still be checked in this tab */ }
  }

  async function refresh() {
    if (!alive || checking) return;
    checking = true;
    if (awaiting && Date.now() > awaiting.until) {
      failure = '暂未确认新版。检查打印盒是否在线，再核对固件版本。';
      watchBoot(null);
    }
    const abort = new AbortController();
    const timer = setTimeout(() => abort.abort(), 4000);
    try {
      const response = await fetch(endpoint, { cache: 'no-store', signal: abort.signal });
      if (!response.ok) throw new Error(response.status === 403 ? errors['lan-only'] : '暂时读不到固件状态。');
      const state: Firmware = await response.json();
      if (!alive) return;
      current = state;
      if (awaiting && state.boot !== awaiting.boot) {
        if (state.partition !== awaiting.partition) {
          failure = '新版未通过启动检查，已回到上一版。';
          watchBoot(null);
        } else if (!state.pending) {
          notice = '更新成功，新版已通过启动检查。';
          failure = '';
          watchBoot(null);
        }
      }
    } catch (e) {
      current = null;
      if (!awaiting && !uploading && !failure) failure = (e as Error).message;
    } finally {
      clearTimeout(timer);
      checking = false;
    }
  }

  onMount(() => {
    try {
      const saved = sessionStorage.getItem(storageKey);
      if (saved) awaiting = JSON.parse(saved);
    } catch { /* refresh works without session storage */ }
    void refresh();
    const tick = setInterval(refresh, 2500);
    return () => { alive = false; clearInterval(tick); };
  });

  function upload(file: File, key: string): Promise<Boot> {
    return new Promise((resolve, reject) => {
      const xhr = new XMLHttpRequest();
      xhr.open('POST', endpoint);
      xhr.timeout = 175_000;
      xhr.responseType = 'json';
      xhr.setRequestHeader('Authorization', `Bearer ${key}`);
      xhr.setRequestHeader('Content-Type', 'application/octet-stream');
      xhr.upload.onprogress = (e) => { percent = Math.min(100, Math.round(e.loaded * 100 / file.size)); };
      xhr.onload = () => {
        if (xhr.status === 202 && xhr.response?.partition) resolve(xhr.response);
        else reject(new Error(errors[xhr.response?.error] || '未能提交更新。'));
      };
      xhr.onerror = xhr.ontimeout = () => reject(new Error('连接中断，请先刷新固件状态。'));
      xhr.send(file);
    });
  }

  async function submit(event: SubmitEvent) {
    event.preventDefault();
    if (!current || !file || uploading || awaiting || current.pending || current.busy) return;
    const release = file;
    notice = '';
    failure = '';
    if (release.size < 4096 || release.size > current.maxBytes) {
      failure = errors.size;
      return;
    }
    uploading = true;
    percent = 0;
    try {
      const result = upload(release, key.trim());
      key = '';
      watchBoot(await result);
      file = null;
    } catch (e) {
      failure = (e as Error).message;
    } finally {
      uploading = false;
      void refresh();
    }
  }
</script>

<section class="card card-pad firmware">
  <h2>固件更新</h2>
  <div class="row wrap status">
    {#if current}<span>当前版本 <strong>{current.version}</strong></span>{/if}
    <button class="btn" onclick={() => { failure = ''; void refresh(); }}>刷新状态</button>
  </div>

  {#if uploading}
    <div role="status">
      <p>{percent >= 100 ? '正在校验并写入固件…' : `正在上传 ${percent}%`}</p>
      <progress value={percent} max="100" aria-label="固件上传进度"></progress>
    </div>
  {:else if awaiting || current?.pending}
    <p role="status">{current?.pending ? '新版已启动，正在确认路由器连接和打印服务…' : '打印盒正在重启，等待它重新联网…'}</p>
  {:else if current}
    <form onsubmit={submit}>
      <label>OTA 应用包 (.bin)
        <input type="file" accept=".bin" required onchange={(e) => (file = e.currentTarget.files?.[0] ?? null)} />
      </label>
      <label>更新密钥
        <input type="password" autocomplete="off" spellcheck="false" required pattern={'[0-9a-fA-F]{32,64}'} bind:value={key} />
      </label>
      <p class="muted small">提交后会重启，保留 Wi‑Fi 设置。更新期间请保持供电。</p>
      {#if current.busy}<p class="muted small">打印盒忙，请等待作业结束。</p>{/if}
      <button class="btn primary" type="submit" disabled={!file || !key || current.busy}>上传并更新</button>
    </form>
  {/if}
  {#if notice}<p role="status">{notice}</p>{/if}
  {#if failure}<p class="err" role="alert">{failure}</p>{/if}
</section>

<style>
  .firmware { max-width: 580px; }
  .status { margin-bottom: 12px; }
  form, label { display: grid; gap: 8px; }
  form { gap: 14px; }
  input[type='password'] {
    width: 100%;
    padding: 9px 10px;
    background: var(--bg);
    color: var(--text);
    border: 1px solid var(--border);
    border-radius: 8px;
  }
  progress { width: 100%; }
  [role='alert'], [role='status'] { margin-top: 8px; }
</style>
