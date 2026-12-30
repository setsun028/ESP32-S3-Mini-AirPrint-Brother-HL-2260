<script lang="ts">
  import { device, refresh, visiblePrinters, type Job } from '../lib/device.svelte';
  import ServiceHealth from './ServiceHealth.svelte';

  const printers = $derived(visiblePrinters());
  const checkedTime = $derived(device.checkedAt ? new Date(device.checkedAt).toLocaleTimeString() : '');
  const jobLabels: Record<Job['state'], [string, string]> = {
    pending: ['等待手机传输文件', 'busy'],
    held: ['作业暂停', 'warn'],
    processing: ['正在处理并发送', 'busy'],
    completed: ['已发送至打印机', 'ok'],
    canceled: ['已取消', ''],
    aborted: ['发送失败', 'err'],
  };
  const failureReasons: Record<string, string> = {
    'printer-stopped': '请检查小票机电源、纸张和 USB 连接。',
    'document-format-error': '无法读取打印数据，请重新提交。',
    'document-unprintable-error': '无法处理打印文件，请重新提交。',
  };
</script>

<section class="card card-pad status-card" aria-label="打印盒状态">
  <div class="row wrap head">
    <h2 class="grow">打印盒状态</h2>
    <button class="btn" onclick={refresh}>刷新状态</button>
  </div>
  <div role="status">
    <div class="row wrap server">
      <span class="pill {device.online ? 'ok' : device.unavailable ? 'err' : 'busy'}">
        <span class="dot"></span>
        {device.online ? '打印服务器在线' : device.unavailable ? '无法连接打印盒' : '正在检查连接'}
      </span>
      {#if checkedTime}<span class="muted small">上次响应 {checkedTime}</span>{/if}
    </div>
    {#if device.unavailable}
      <p class="muted small">请检查打印盒电源，确认手机还在同一路由器的 Wi-Fi 下。页面会自动重试。</p>
    {:else if device.online}
      {#each printers as printer (printer.id)}
        {@const job = printer.jobs[0]}
        {@const [jobText, jobTone] = job ? jobLabels[job.state] : ['', '']}
        <div class="queue">
          <div class="row wrap">
            <strong class="grow">{printer.name || printer.device || printer.model}</strong>
            <span class="pill {!printer.connected || !printer.supported ? 'warn' : 'ok'}">
              {!printer.supported ? '未适配此打印机' : printer.connected ? 'USB 已连接' : 'USB 未连接'}
            </span>
          </div>
          {#if printer.supported && !printer.connected}
            <p class="muted small">请打开打印机电源并检查 USB 线和 OTG 转接头。</p>
          {:else if printer.state === 'stopped' || printer.reasons.some(reason => reason.endsWith('-error'))}
            <p class="err small">打印机暂停{printer.message ? ` · ${printer.message}` : ''}</p>
          {/if}
          {#if job}
            <div class="row wrap job">
              <span class="grow">作业 #{job.id} · {job.name}</span>
              <span class="pill {jobTone}">{jobText}</span>
            </div>
            {#if job.state === 'completed'}
              <p class="muted small">打印盒已发完数据，请查看是否出纸。</p>
            {:else if job.state === 'aborted' && failureReasons[job.reason]}
              <p class="err small">{failureReasons[job.reason]}</p>
            {/if}
          {:else if printer.supported}
            <p class="muted small">本次开机后还没有收到打印作业。</p>
          {/if}
        </div>
      {:else}
        <p class="muted small">当前没有可用的打印队列。</p>
      {/each}
    {/if}
  </div>
  {#if device.healthCheck}<ServiceHealth />{/if}
</section>

<style>
  .status-card {
    margin-bottom: 14px;
  }
  .head {
    margin-bottom: 10px;
  }
  .head h2 {
    margin: 0;
  }
  .queue {
    border-top: 1px solid var(--border);
    padding-top: 10px;
    margin-top: 10px;
  }
  .job, p {
    margin-top: 6px;
  }
  .job span {
    overflow-wrap: anywhere;
  }
</style>
