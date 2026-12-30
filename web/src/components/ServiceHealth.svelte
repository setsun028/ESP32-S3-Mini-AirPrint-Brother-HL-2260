<script lang="ts">
  import { onMount } from 'svelte';

  const phases: Record<string, string> = {
    checking: '正在检查', 'waiting-job': '等待作业结束', recovering: '正在尝试恢复', cooldown: '重启限频中',
  };
  const faults: Record<string, string> = {
    ipp: 'IPP 打印服务无响应', 'usb-task': 'USB 任务无响应',
    'usb-transfer': 'USB 传输超时', 'usb-disconnect': 'USB 断开后清理超时',
  };
  const actions: Record<string, string> = {
    repair: '尝试恢复', recovered: '已自动恢复', restart: '恢复超时，已触发重启',
  };
  type Health = {
    phase: string; fault: string; waitingPrinter: boolean;
    lastAction: string; lastFault: string; lastAt: number;
  };
  let health = $state<Health | null>(null);
  let reachable = $state(true);

  onMount(() => {
    let closed = false;
    let running = false;
    async function refresh() {
      if (closed || running || document.visibilityState === 'hidden') return;
      running = true;
      const abort = new AbortController();
      const timeout = setTimeout(() => abort.abort(), 3500);
      try {
        const response = await fetch('/api/health', { cache: 'no-store', signal: abort.signal });
        if (!response.ok) throw new Error();
        const data: Health = await response.json();
        if (!closed) {
          health = data;
          reachable = true;
        }
      } catch {
        if (!closed) reachable = false;
      } finally {
        clearTimeout(timeout);
        running = false;
      }
    }
    void refresh();
    const period = setInterval(refresh, 5000);
    return () => { closed = true; clearInterval(period); };
  });
</script>

<div class="health">
  <div class="row wrap">
    <strong class="grow">打印服务自检</strong>
    {#if !reachable}
      <span class="pill warn">暂时读不到自检状态</span>
    {:else if !health}
      <span class="pill busy">正在检查</span>
    {:else if health.phase === 'monitoring'}
      <span class="pill ok">{health.waitingPrinter ? '正常，等待打印机开机' : '正常'}</span>
    {:else}
      <span class="pill warn">{phases[health.phase] || '正在检查'}</span>
    {/if}
  </div>
  {#if reachable && health && faults[health.fault]}
    <p class="muted small">当前异常 · {faults[health.fault]}</p>
  {/if}
  {#if health && actions[health.lastAction]}
    <p class="muted small">上次处理 · {faults[health.lastFault] || '打印服务异常'} · {actions[health.lastAction]}
      {#if health.lastAt} · {new Date(health.lastAt * 1000).toLocaleString()}{/if}
    </p>
  {/if}
</div>

<style>
  .health {
    border-top: 1px solid var(--border);
    padding-top: 10px;
    margin-top: 10px;
  }
  p { margin-top: 6px; }
</style>
