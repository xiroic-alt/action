<template>
  <div class="pg">
    <div class="bar">
      <text class="title">执行记录</text>
      <div class="btn" @click="goBack"><text class="btntext">返回</text></div>
    </div>

    <scroller class="body">
      <div class="empty" v-if="!rows.length">
        <text class="emptytext">还没有执行过命令。网页控制台或 AI 工具下发命令后会出现在这里。</text>
      </div>
      <div class="item" v-for="(row, i) in rows" :key="i">
        <div class="itemhead">
          <text class="cmd" :class="row.code === 0 ? 'cmdok' : 'cmdbad'">$ {{ row.cmd }}</text>
          <text class="meta">exit {{ row.code }} · {{ row.elapsedMs }}ms</text>
        </div>
        <text class="out">{{ row.stdout || row.stderr || '(无输出)' }}</text>
      </div>
    </scroller>

    <div class="footbar">
      <text class="foottext">只保留本机最近 {{ rows.length }} 条；完整记录在服务器审计日志里</text>
    </div>
  </div>
</template>

<script>
import { BasePage } from '../../base-page.js'
import { history } from '../../services/bridge.js'

export default {
  name: 'tasks',
  extends: BasePage,
  data() {
    return { rows: [] }
  },
  onShow() {
    this.rows = history.slice(0, 50)
  },
  methods: {
    goBack() {
      this.$page.finish()
    }
  }
}
</script>

<style>
.pg { width: 100%; height: 100%; background-color: #0b0c0e; flex-direction: column; }
.bar {
  width: 100%; min-height: 48px; background-color: #14161a; flex-direction: row;
  align-items: center; justify-content: space-between; padding-left: 14px; padding-right: 10px;
}
.title { color: #f2f4f8; font-size: 16px; font-weight: bold; }
.btn {
  background-color: #1a1d22; border-radius: 8px; padding: 8px 14px;
  border-width: 1px; border-color: #24272e;
}
.btntext { color: #d7dde6; font-size: 13px; }
.body { flex-grow: 1; padding: 10px; }
.empty { padding: 20px; }
.emptytext { color: #6b7480; font-size: 13px; }
.item {
  background-color: #14161a; border-radius: 8px; padding: 10px; margin-bottom: 8px;
  border-width: 1px; border-color: #24272e;
}
.itemhead { flex-direction: row; align-items: center; justify-content: space-between; }
.cmd { font-size: 13px; }
.cmdok { color: #4c9aff; }
.cmdbad { color: #e5484d; }
.meta { color: #6b7480; font-size: 11px; }
.out { color: #9aa4b2; font-size: 12px; margin-top: 6px; line-height: 17px; }
.footbar {
  width: 100%; min-height: 26px; background-color: #101216; align-items: center;
  justify-content: center; padding-left: 12px; padding-right: 12px;
}
.foottext { color: #6b7480; font-size: 11px; }
</style>
